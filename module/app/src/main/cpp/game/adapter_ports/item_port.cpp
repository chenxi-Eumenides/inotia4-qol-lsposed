#include "game/adapter_ports/item_port.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "contracts/game_ports/ports.h"
#include "contracts/item_facts.h"
#include "game/access/attr_range_ui.h"
#include "game/access/game_access.h"
#include "game/access/qol_log_seam.h"
#include "game/access/inventory.h"
#include "game/access/item_class.h"
#include "game/access/item_handle_registry.h"
#include "game/access/item_sell_quote.h"
#include "game/adapter_ports/item_count_facade.h"
#include "game/access/shop.h"
#include "game/access/world.h"
#include "game/read/item_class.h"
#include "game/state/game_state.h"
#include "game/variants/game_variant.h"
#include "game/variants/item_rules.h"

// JSON 构造器仍供未迁移的 game-system write/cache 路径使用；core.item owner 不用此入口。
std::string build_inventory_json();

namespace qol::game {
namespace {

using QolResult = ::QolResult;

QolResult error_result(int32_t code, const char* message) {
    return contracts::error(code, message, static_cast<uint32_t>(std::strlen(message)));
}

QolResult not_ready() { return error_result(kQolErrNotReady, "not ready"); }

struct ItemMeta {
    int32_t class_index = -1;
    int32_t ability = 0;
    int32_t stackable = 0;
};

bool read_item_meta(int32_t item_id, ItemMeta* out) {
    if (g_base == 0 || out == nullptr || item_id < 0) return false;
    const auto* count_slot = reinterpret_cast<const uint16_t*>(
        g_base + G_ITEMDATABASE_N_RECORD_COUNT_VMA);
    if (!game_memory_accessible(count_slot, sizeof(*count_slot), 'r') ||
        item_id >= *count_slot) return false;
    auto* data_slot = reinterpret_cast<void**>(g_base + G_ITEMDATABASE_DATA_VMA);
    auto* size_slot = reinterpret_cast<const uint8_t*>(g_base + G_ITEMDATABASE_N_RECORD_SIZE_VMA);
    if (!game_memory_accessible(data_slot, sizeof(*data_slot), 'r') ||
        !game_memory_accessible(size_slot, sizeof(*size_slot), 'r')) return false;
    const auto* data = static_cast<const uint8_t*>(*data_slot);
    const uint8_t record_size = *size_slot;
    if (data == nullptr || record_size < 7) return false;
    const auto* record = data + static_cast<size_t>(item_id) * record_size;
    if (!game_memory_accessible(record, 7, 'r')) return false;
    out->class_index = record[2];
    out->ability = static_cast<int8_t>(record[3]);
    out->stackable = (record[6] & 1u) != 0 ? 1 : 0;
    return true;
}

bool read_class_record(int32_t class_index, uint8_t* out, size_t size) {
    if (g_base == 0 || out == nullptr || class_index < 0 || size == 0) return false;
    const uint8_t* data = *reinterpret_cast<const uint8_t**>(
        *reinterpret_cast<void* const*>(g_base + G_ITEMCLASSBASE_DATA_GOT_VMA));
    const uint8_t* size_ptr = *reinterpret_cast<const uint8_t**>(
        g_base + G_ITEMCLASSBASE_SIZE_GOT_VMA);
    if (data == nullptr || size_ptr == nullptr || *size_ptr < size) return false;
    const auto* record = data + static_cast<size_t>(class_index) * *size_ptr;
    if (!game_memory_accessible(record, size, 'r')) return false;
    std::memcpy(out, record, size);
    return true;
}

bool read_grade_record(int32_t raw_rarity, int32_t* add, int32_t* percent) {
    if (g_base == 0 || raw_rarity < 0 || raw_rarity > 14) return false;
    const uint8_t* data = *reinterpret_cast<const uint8_t**>(
        *reinterpret_cast<void* const*>(g_base + G_ITEMGRADEBASE_DATA_GOT_VMA));
    const uint8_t* size_ptr = *reinterpret_cast<const uint8_t**>(
        g_base + G_ITEMGRADEBASE_SIZE_GOT_VMA);
    if (data == nullptr || size_ptr == nullptr || *size_ptr < 7) return false;
    const auto* record = data + static_cast<size_t>(raw_rarity) * *size_ptr;
    if (!game_memory_accessible(record, 7, 'r')) return false;
    *add = static_cast<int8_t>(record[5]);
    *percent = static_cast<int8_t>(record[6]);
    return true;
}

int32_t class_formula_value(int32_t class_index, size_t formula_offset, int32_t ability) {
    uint8_t record[32]{};
    if (!read_class_record(class_index, record, formula_offset + 2)) return 0;
    uint16_t text_id = 0;
    std::memcpy(&text_id, record + formula_offset, sizeof(text_id));
    if (fn_memorytext_get_text_e == nullptr || fn_cal_calculate == nullptr) return 0;
    const char* formula = fn_memorytext_get_text_e(text_id);
    if (formula == nullptr || formula[0] == '\0') return 0;
    return fn_cal_calculate(formula, &ability, 1);
}

bool read_enchant_values(int32_t enchant_id, int32_t* increment, int32_t* threshold,
                         int32_t* overage) {
    if (increment == nullptr || threshold == nullptr || overage == nullptr) return false;
    *increment = 0;
    *threshold = 0;
    *overage = 0;
    if (enchant_id <= 0 || g_base == 0) return false;
    const uint8_t* data = *reinterpret_cast<const uint8_t**>(
        *reinterpret_cast<void* const*>(g_base + G_ITEMENCHANTBASE_DATA_GOT_VMA));
    const uint8_t* size_ptr = *reinterpret_cast<const uint8_t**>(
        g_base + G_ITEMENCHANTBASE_SIZE_GOT_VMA);
    const auto* count_ptr = *reinterpret_cast<const uint16_t**>(
        g_base + G_ITEMENCHANTBASE_COUNT_GOT_VMA);
    if (data == nullptr || size_ptr == nullptr || count_ptr == nullptr ||
        *size_ptr < 9 || enchant_id > *count_ptr) return false;
    const auto* record = data + static_cast<size_t>(enchant_id - 1) * *size_ptr;
    if (!game_memory_accessible(record, 9, 'r')) return false;
    *increment = record[6];
    *threshold = record[7];
    *overage = record[8];
    return true;
}

int32_t apply_enchant_value(int32_t value, int32_t enchant_id, int32_t level) {
    if (enchant_id <= 0 || value == 0) return value;
    int32_t increment = 0, threshold = 0, overage = 0;
    if (!read_enchant_values(enchant_id, &increment, &threshold, &overage)) return value;
    int32_t result = value + increment * level;
    if (level >= threshold) result += overage * (level - threshold + 1);
    return result;
}

int32_t apply_chaos_value(int32_t value, int32_t rate) {
    const int32_t result = value * rate / 100;
    return result > 0 ? result : 1;
}

QolResult read_item_stats_full(int32_t item_id, int32_t raw_rarity,
                               int32_t enchant_id, int32_t enchant_level,
                               int32_t chaos_flags, int32_t chaos_level,
                               int32_t chaos_rate, contracts::QolItemBaseStats* out);

int32_t calculate_class_stat(const ItemMeta& meta, int32_t raw_rarity, int32_t enchant_id,
                             int32_t enchant_level, int32_t chaos_flags, int32_t chaos_rate,
                             size_t formula_offset, uint8_t required_flag) {
    uint8_t class_record[32]{};
    if (!read_class_record(meta.class_index, class_record, formula_offset + 2)) return 0;
    if ((class_record[2] & required_flag) == 0) return 0;
    int32_t grade_add = 0;
    int32_t grade_percent = 0;
    if (!read_grade_record(raw_rarity, &grade_add, &grade_percent)) return 0;
    const int32_t base = class_formula_value(meta.class_index, formula_offset, meta.ability);
    const int32_t graded =
        class_formula_value(meta.class_index, formula_offset, meta.ability + grade_add);
    int32_t value = graded + base * grade_percent / 100;
    value = apply_enchant_value(value, enchant_id, enchant_level);
    return apply_chaos_value(value, (chaos_flags & 3) != 0 ? chaos_rate : 100);
}

QolResult read_item_base_stats_impl(int32_t item_id, int32_t raw_rarity,
                                    contracts::QolItemBaseStats* out) {
    return read_item_stats_full(item_id, raw_rarity, 0, 0, 0, 0, 100, out);
}

QolResult read_item_base_stats(int32_t item_id, contracts::QolItemBaseStats* out) {
    return read_item_base_stats_impl(item_id, 2, out);
}

QolResult read_item_base_stats_ex(int32_t item_id, int32_t raw_rarity,
                                  contracts::QolItemBaseStats* out) {
    return read_item_base_stats_impl(item_id, raw_rarity, out);
}

QolResult read_item_stats_full(int32_t item_id, int32_t raw_rarity,
                               int32_t enchant_id, int32_t enchant_level,
                               int32_t chaos_flags, int32_t chaos_level,
                               int32_t chaos_rate, contracts::QolItemBaseStats* out) {
    if (out == nullptr || item_id < 0 || raw_rarity < 0 || raw_rarity > 14) {
        return error_result(kQolErrInvalidArgument, "invalid item stats args");
    }
    if (g_base == 0) return not_ready();
    ItemMeta meta{};
    if (!read_item_meta(item_id, &meta)) {
        return error_result(kQolErrInvalidArgument, "item id out of range");
    }
    if (fn_memorytext_get_text_e == nullptr || fn_cal_calculate == nullptr) return not_ready();

    const auto& variant_view = current_item_variant_view();
    const int32_t level_max = (1 << variant_view.enchant_level_bits) - 1;
    const int32_t id_max = (1 << variant_view.enchant_id_bits) - 1;
    const int32_t level = std::clamp(enchant_level, 0, level_max);
    const int32_t id = std::clamp(enchant_id, 0, id_max);
    const int32_t rate = std::clamp(chaos_rate, 0, 255);
    const int32_t flags = chaos_flags & 3;
    const int32_t chaos_level_value = flags != 0 ? std::clamp(chaos_level, 0, 127) : 0;

    out->damage = calculate_class_stat(meta, raw_rarity, id, level, flags, rate, 9, 2);
    out->defense = calculate_class_stat(meta, raw_rarity, id, level, flags, rate, 0x16, 4);
    out->magic_rate = item_class_magic_rate(meta.class_index);
    // ITEMSYSTEM_GetEquipLevel(category) 读的是 ITEMDATABASE 记录 +3，
    // 不是 ITEMCLASSBASE 记录 +3；后者在多数装备类上是 0/1 标志位。
    out->need_level = std::clamp(meta.ability + chaos_level_value, 0, 105);
    out->stackable = meta.stackable;
    (void)read_enchant_values(id, &out->enchant_increment, &out->enchant_threshold,
                              &out->enchant_overage);
    return contracts::ok();
}

QolResult resolve_item_handle(contracts::QolItemHandle handle, void** out_item) {
    if (out_item == nullptr || handle.slot == 0 || handle.generation == 0) {
        return error_result(kQolErrInvalidArgument, "invalid item handle");
    }
    const ItemHandleResolution resolution =
        item_handle_registry().resolve_item(handle, contracts::kQolItemHandleOwnerAny);
    if (resolution.error == ItemHandleError::kWrongThread) {
        return error_result(kQolErrBlocked, "wrong thread");
    }
    if (resolution.error == ItemHandleError::kType) {
        return error_result(kQolErrInvalidArgument, "item handle type mismatch");
    }
    if (resolution.error != ItemHandleError::kNone || resolution.item == nullptr) {
        return error_result(kQolErrNotFound, "stale item handle");
    }
    *out_item = resolution.item;
    return contracts::ok();
}

QolResult read_category(contracts::QolItemHandle handle, int32_t* out) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (item == nullptr || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    const int value = attr_item_category(item);
    if (value < 0) return not_ready();
    *out = value;
    return contracts::ok();
}

QolResult read_item_class_index(contracts::QolItemHandle handle, int32_t* out_index) {
    if (out_index == nullptr) return error_result(kQolErrInvalidArgument, "invalid class output");
    int32_t category = 0;
    const QolResult category_result = read_category(handle, &category);
    if (!contracts::succeeded(category_result)) return category_result;
    if (category < 0 || category > item_category_max_current()) {
        return error_result(kQolErrInvalidArgument, "item category out of range");
    }
    if (g_base == 0) return not_ready();
    auto* data_slot = reinterpret_cast<void**>(g_base + G_ITEMDATABASE_DATA_VMA);
    auto* size_slot = reinterpret_cast<uint8_t*>(g_base + G_ITEMDATABASE_N_RECORD_SIZE_VMA);
    if (!game_memory_accessible(data_slot, sizeof(*data_slot), 'r') ||
        !game_memory_accessible(size_slot, sizeof(*size_slot), 'r')) {
        return not_ready();
    }
    auto* data = static_cast<uint8_t*>(*data_slot);
    const uint32_t record_size = *size_slot;
    if (data == nullptr || record_size < 3) return not_ready();
    auto* record = data + static_cast<uintptr_t>(category) * record_size;
    if (!game_memory_accessible(record, 3, 'r')) return not_ready();
    *out_index = record[2];
    return contracts::ok();
}

QolResult read_item_type(contracts::QolItemHandle handle, contracts::QolItemType* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid item type output");
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    const int category = attr_item_category(item);
    if (category < 0) return not_ready();

    // 变体物品规则优先：宝石拆卸器、C18Q 应用材料/符文/宝石强化卷等
    // 不在 ITEMCLASSBASE 通用判定内的类别，由 profile 的显式 ID 集合提供。
    contracts::QolItemRuleView rule{};
    rule.struct_size = sizeof(rule);
    if (contracts::succeeded(resolve_item_rule_current(static_cast<uint16_t>(category), &rule)) &&
        (rule.fields & contracts::kItemRuleHasTypeOverride) != 0 &&
        rule.type_override != contracts::QolItemType::kUnknown) {
        *out = rule.type_override;
        return contracts::ok();
    }

    // The order encodes precedence: a backpack is not reported as equipment,
    // and a sealed skill book is a skill book rather than a generic item box.
    if (item_is_backpack_category(category)) {
        *out = contracts::QolItemType::kBackpack;
        return contracts::ok();
    }
    if (!item_is_real_equip_resolved()) return not_ready();
    if (item_is_real_equip(item)) {
        *out = contracts::QolItemType::kEquipment;
        return contracts::ok();
    }
    if (attr_is_jewel_category(category)) {
        *out = contracts::QolItemType::kJewel;
        return contracts::ok();
    }
    if (fn_is_enchant_scroll != nullptr && fn_is_enchant_scroll(category) != 0) {
        *out = contracts::QolItemType::kEnchantScroll;
        return contracts::ok();
    }
    if (fn_is_mercenary_seal != nullptr && fn_is_mercenary_seal(category) != 0) {
        *out = contracts::QolItemType::kMercenarySeal;
        return contracts::ok();
    }
    // 0x33 (51) is the normal skill book. Sealed skill books are identified by
    // the game's own ITEMSYSTEM_IsSealed predicate, the same gate used by the
    // release-sealed button; do not infer them from a category range.
    const bool sealed =
        fn_is_sealed != nullptr
            ? fn_is_sealed(category) != 0
            : (category >= 934 && category <= 939);
    if (category == 51 || sealed) {
        *out = contracts::QolItemType::kSkillBook;
        return contracts::ok();
    }
    if ((fn_is_item_box != nullptr && fn_is_item_box(category) != 0) ||
        (fn_is_pack_item != nullptr && fn_is_pack_item(category) != 0)) {
        *out = contracts::QolItemType::kItemBox;
        return contracts::ok();
    }
    if (fn_is_dice != nullptr && fn_is_dice(category) != 0) {
        *out = contracts::QolItemType::kDice;
        return contracts::ok();
    }
    // CHAR_UseItemEx has explicit revive-scroll branches for categories 26/27.
    if (category == 26 || category == 27) {
        *out = contracts::QolItemType::kReviveScroll;
        return contracts::ok();
    }
    // CHAR_UseItemEx has an explicit lamp branch for category 0x3e (62).
    if (category == 62) {
        *out = contracts::QolItemType::kLamp;
        return contracts::ok();
    }
    if (fn_is_use_after_confirm != nullptr && fn_is_use_after_confirm(category) != 0) {
        *out = contracts::QolItemType::kUseAfterConfirm;
        return contracts::ok();
    }
    const int use_type = item_use_type(category);
    // ITEMDATABASE categories 706..717 are the twelve tiered synthesis sets;
    // their ITEMCLASSBASE use-effect id is 0x21. Require both to avoid a
    // category-only false positive.
    if (category >= 706 && category <= 717 && use_type == 0x21) {
        *out = contracts::QolItemType::kSynthSet;
        return contracts::ok();
    }
    if ((fn_is_use != nullptr && fn_is_use(category) != 0) ||
        use_type == 0x16 || use_type == 0x17) {
        *out = contracts::QolItemType::kPotion;
        return contracts::ok();
    }
    // ITEMCLASSBASE +2 is the game's use-effect type. It covers special
    // consumables that ITEMDATABASE_IsUse does not report. Materials have type
    // 0 and remain kOther.
    if (use_type > 0) {
        *out = contracts::QolItemType::kConsumable;
        return contracts::ok();
    }
    *out = contracts::QolItemType::kOther;
    return contracts::ok();
}

QolResult read_no_sell(int32_t category, int32_t* out) {
    if (category < 0 || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    if (fn_item_is_no_sell == nullptr) return not_ready();
    *out = fn_item_is_no_sell(category) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_sell_price(contracts::QolItemHandle handle, int64_t* out) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (item == nullptr || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    const int value = item_sell_price(item);
    if (value < 0) return not_ready();
    *out = value;
    return contracts::ok();
}

QolResult read_quote(contracts::QolItemHandle handle, uint32_t sale_path,
                     contracts::QolSaleQuote* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid quote output");
    *out = {};
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (!item_sell_quote::quote(item, sale_path, qol::game_variant().series, out)) {
        return error_result(kQolErrNotReady, "item quote unavailable");
    }
    return contracts::ok();
}

QolResult read_cumulate_count(contracts::QolItemHandle handle, int32_t* out) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (item == nullptr || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    if (item_count_active()) {
        const contracts::QolItemCountApi* api = item_count_api_if_resident();
        if (api == nullptr || api->canonical == nullptr) return not_ready();
        uint32_t canonical = 0;
        const QolResult result = api->canonical(item, &canonical);
        if (!contracts::succeeded(result)) return result;
        *out = static_cast<int32_t>(canonical);
        return contracts::ok();
    }
    if (fn_get_cumulate_count == nullptr) return not_ready();
    *out = fn_get_cumulate_count(const_cast<void*>(item));
    return contracts::ok();
}

QolResult read_effective_cumulate_count(contracts::QolItemHandle handle, int32_t* out) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (item == nullptr || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    const contracts::QolItemCountApi* api = item_count_api_if_resident();
    if (api == nullptr || api->effective == nullptr) return not_ready();
    uint32_t effective = 0;
    const QolResult result = api->effective(item, &effective);
    if (!contracts::succeeded(result)) return result;
    *out = static_cast<int32_t>(effective);
    return contracts::ok();
}

QolResult read_count_limit(contracts::QolItemHandle handle, uint32_t* out_limit) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (item == nullptr || out_limit == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid count limit args");
    }
    const contracts::QolItemCountApi* api = item_count_api_if_resident();
    if (api == nullptr || api->is_encoded == nullptr || api->view_limit == nullptr) {
        return not_ready();
    }
    contracts::QolItemCountEncoding encoding = contracts::QolItemCountEncoding::kUnknown;
    const QolResult encoding_result = api->is_encoded(item, &encoding);
    if (!contracts::succeeded(encoding_result)) return encoding_result;
    if (encoding == contracts::QolItemCountEncoding::kUnknown) {
        return error_result(kQolErrUnsupported, "item count mode unavailable");
    }
    uint32_t limit = 0;
    const bool extended = encoding == contracts::QolItemCountEncoding::kEncoded && item_count_active();
    const QolResult limit_result = api->view_limit(extended ? 1 : 0, &limit);
    if (!contracts::succeeded(limit_result)) return limit_result;
    *out_limit = limit;
    return contracts::ok();
}

QolResult read_count_encoding(contracts::QolItemHandle handle,
                              contracts::QolItemCountEncoding* out_encoding) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (item == nullptr || out_encoding == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid count encoding args");
    }
    const contracts::QolItemCountApi* api = item_count_api_if_resident();
    if (api == nullptr || api->is_encoded == nullptr) return not_ready();
    contracts::QolItemCountEncoding encoding = contracts::QolItemCountEncoding::kUnknown;
    const QolResult result = api->is_encoded(item, &encoding);
    if (!contracts::succeeded(result)) return result;
    if (encoding != contracts::QolItemCountEncoding::kEncoded &&
        encoding != contracts::QolItemCountEncoding::kNotEncoded) {
        return error_result(kQolErrUnsupported, "item count encoding unavailable");
    }
    *out_encoding = encoding;
    return contracts::ok();
}

QolResult read_item_ref_at(int32_t bag, int32_t slot, contracts::QolInventoryItemRef* out) {
    // Flat lookup resolves native original bags and C18 additions only.
    if (out == nullptr || bag < 0 || slot < 0 || slot >= 16) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    return qol::game::inventory_item_ref_at(bag, slot, out);
}

QolResult read_serialize_item(contracts::QolItemHandle item, uint8_t* out, uint32_t capacity,
                              uint32_t* out_size) {
    return serialize_item(item, out, capacity, out_size);
}

QolResult read_physical_item_at(int32_t bag, int32_t slot, contracts::QolItemHandle* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid item output");
    void* item = nullptr;
    const QolResult result = physical_item_at(bag, slot, &item);
    if (!contracts::succeeded(result)) return result;
    ItemHandleError handle_error = ItemHandleError::kNone;
    contracts::QolItemHandle handle = lookup_item(item);
    if (handle.slot == 0) {
        handle = register_item(item, contracts::kQolItemHandleOwnerGame, &handle_error);
    }
    if (handle.slot == 0) return error_result(kQolErrNotReady, "item handle unavailable");
    *out = handle;
    return contracts::ok();
}

QolResult read_detail_item_context(contracts::QolItemDetailContext* out_context) {
    return qol::game::detail_item_context(out_context);
}

QolResult copy_json(const std::string& json, char* out, uint32_t capacity, uint32_t* out_size) {
    if (out == nullptr || out_size == nullptr || json.size() >= capacity) {
        return error_result(kQolErrInvalidArgument, "invalid json buffer");
    }
    std::memcpy(out, json.data(), json.size());
    out[json.size()] = '\0';
    *out_size = static_cast<uint32_t>(json.size());
    return contracts::ok();
}

QolResult read_inventory_json(char* out, uint32_t capacity, uint32_t* out_size) {
    return copy_json(build_inventory_json(), out, capacity, out_size);
}

QolResult read_inventory_item_view(contracts::QolItemHandle handle,
                                   contracts::QolItemInventoryView* out) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (item == nullptr || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid item view args");
    }
    // A resolved handle can outlive the native item when a lifecycle path fails
    // to invalidate it. Do not dereference an unmapped pointer here; report the
    // stale handle so the caller can skip it instead of taking SIGSEGV.
    if (!game_memory_accessible(item, I_TYPE + sizeof(uint16_t), 'r')) {
        return error_result(kQolErrNotFound, "stale item pointer");
    }
    *out = {};
    out->variant_series = static_cast<int32_t>(qol::game_variant().series);
    const auto* bytes = static_cast<const uint8_t*>(item);
    const uint16_t type_flags = *reinterpret_cast<const uint16_t*>(bytes + I_TYPE);
    out->type_flags = type_flags;
    out->raw_rarity = (type_flags >> 2) & 0x0F;
    out->fields |= contracts::kQolItemInventoryHasCategory;
    out->category = static_cast<int32_t>(item_category_decode_current(type_flags));
    out->count_supported = fn_get_cumulate_count != nullptr ||
                           item_count_api_if_resident() != nullptr;
    if (const contracts::QolItemCountApi* count_api = item_count_api_if_resident();
        count_api != nullptr && count_api->effective != nullptr) {
        uint32_t effective = 0;
        if (contracts::succeeded(count_api->effective(item, &effective))) {
            out->effective_count = static_cast<int32_t>(effective);
        } else {
            out->count_supported = 0;
        }
    } else if (fn_get_cumulate_count != nullptr) {
        out->effective_count = fn_get_cumulate_count(item);
    }
    out->equip = item_is_equip(const_cast<void*>(item)) ? 1 : 0;
    if (fn_get_rarity != nullptr) {
        out->fields |= contracts::kQolItemInventoryHasRarity;
        out->rarity = fn_get_rarity(const_cast<void*>(item));
    }
    if (fn_get_damage != nullptr) {
        out->fields |= contracts::kQolItemInventoryHasDamage;
        out->damage = fn_get_damage(const_cast<void*>(item));
    }
    if (fn_get_defense != nullptr) {
        out->fields |= contracts::kQolItemInventoryHasDefense;
        out->defense = fn_get_defense(const_cast<void*>(item));
    }
    out->magic_rate = bytes[I_MAGIC_RATE];
    if (fn_item_get_ability_level != nullptr) {
        out->fields |= contracts::kQolItemInventoryHasNeedLevel;
        out->need_level = fn_item_get_ability_level(const_cast<void*>(item));
    }
    out->socket = bytes[I_SOCKET];
    out->socket_filled = out->socket & 0x0F;
    out->socket_total = (out->socket >> 4) & 0x0F;
    const uint16_t enchant = *reinterpret_cast<const uint16_t*>(bytes + I_ENCHANT);
    out->enchant = enchant;
    out->enchant_remaining = (enchant >> 2) & 0x0F;
    // 游戏 ITEM_GetChaosValueRate/ITEM_GetChaosLevel 以 I_ENCHANT bit0|bit1 判定混沌；
    // 非混沌物品的 count 位域不是混沌数据，固定返回 level=0 / rate=100。
    out->chaos = (enchant & 0x3u) != 0 ? 1 : 0;
    // 强化位宽由变体 profile 提供：C18 为 6 位等级 / 4 位 ID，其余为 5/5。
    const auto& variant_view = current_item_variant_view();
    out->enchant_level = (enchant >> 6) &
        static_cast<uint16_t>((1u << variant_view.enchant_level_bits) - 1u);
    out->enchant_id = (enchant >> static_cast<uint16_t>(6 + variant_view.enchant_level_bits)) &
        static_cast<uint16_t>((1u << variant_view.enchant_id_bits) - 1u);
    const uint32_t count_field = *reinterpret_cast<const uint32_t*>(bytes + I_COUNT);
    // ITEM_GetChaosLevel 只读 I_COUNT bits0..6（7 位，0..127），不是有符号 byte；
    // 不能按 int8_t 解，否则 bit7 为 1 时会被误报成负数。
    out->chaos_level = out->chaos != 0
        ? static_cast<int32_t>(count_field & 0x7F) : 0;
    out->chaos_rate = out->chaos != 0 ? static_cast<int32_t>((count_field >> 8) & 0xFF) : 100;
    out->jewel_value = static_cast<int32_t>(count_field & 0x7FF);
    out->jewel_attribute_type = static_cast<int32_t>((count_field >> 18) & 0x3F);
    out->fields |= contracts::kQolItemInventoryHasJewelValue |
                   contracts::kQolItemInventoryHasJewelAttributeType;
    const auto* option = *reinterpret_cast<const uint8_t* const*>(bytes + I_OPTION_LIST);
    out->fields |= contracts::kQolItemInventoryHasOptionCompleteness |
                   contracts::kQolItemInventoryHasNativeOptions |
                   contracts::kQolItemInventoryHasJewelOptions;
    // A stale item can still be mapped while its option-list pointer points into
    // a freed allocation. Validate every chain node before dereferencing it.
    const auto option_readable = [](const uint8_t* node) {
        return node == nullptr ||
               game_memory_accessible(node, O_NEXT + sizeof(void*), 'r');
    };
    if (!option_readable(option)) {
        out->fields |= contracts::kQolItemInventoryOptionsTruncated;
        option = nullptr;
    }
    uint32_t enumerated = 0;
    while (option != nullptr && enumerated < contracts::kQolItemInventoryOptionCapacity) {
        if (!option_readable(option)) {
            out->fields |= contracts::kQolItemInventoryOptionsTruncated;
            break;
        }
        const uint16_t index = *reinterpret_cast<const uint16_t*>(option + O_INDEX);
        const contracts::QolItemInventoryOptionView entry{
            *reinterpret_cast<const int16_t*>(option + O_VALUE), index & 0x7F,
            (index >> 13) & 0x7};
        // 分词列表只按已知 type 投影；未知 type 不进入任何列表。32 项枚举上限与
        // 单列表容量一致，因此不会因总量而溢出。
        if (entry.type == static_cast<int32_t>(contracts::QolItemInventoryOptionType::kNative) &&
            out->native_option_count < contracts::kQolItemInventoryNativeOptionCapacity) {
            out->native_options[out->native_option_count++] = entry;
        } else if (entry.type ==
                       static_cast<int32_t>(contracts::QolItemInventoryOptionType::kJewel) &&
                   out->jewel_option_count < contracts::kQolItemInventoryJewelOptionCapacity) {
            out->jewel_options[out->jewel_option_count++] = entry;
        } else if (entry.type ==
                       static_cast<int32_t>(contracts::QolItemInventoryOptionType::kEnchant) &&
                   out->enchant_option_count < contracts::kQolItemInventoryEnchantOptionCapacity) {
            out->enchant_options[out->enchant_option_count++] = entry;
            out->fields |= contracts::kQolItemInventoryHasEnchantOptions;
        }
        ++enumerated;
        const auto* next = *reinterpret_cast<const uint8_t* const*>(option + O_NEXT);
        if (enumerated == contracts::kQolItemInventoryOptionCapacity) {
            if (next != nullptr) {
                out->fields |= contracts::kQolItemInventoryOptionsTruncated;
            }
            break;
        }
        if (!option_readable(next)) {
            out->fields |= contracts::kQolItemInventoryOptionsTruncated;
            break;
        }
        option = next;
    }
    return contracts::ok();
}

QolResult read_money(int64_t* out) {
    if (out == nullptr || !world_money_ready()) return not_ready();
    *out = world_money();
    return contracts::ok();
}

QolResult read_shop_items_json(char* out, uint32_t capacity, uint32_t* out_size) {
    return copy_json(qol::game::shop_items_json(), out, capacity, out_size);
}

QolResult read_in_world(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    *out = game_in_world() ? 1 : 0;
    return contracts::ok();
}

// 启动期下发的静态名称表：只在启动期写入，运行期只读；字符串是 JSON 已转义、不含外层引号
// 的文本，handler 直接拼接即可与既有 Kotlin JSONObject 序列化保持一致。
constexpr uint32_t kTextKindCount = 10;
std::unordered_map<int32_t, std::string> g_item_text[kTextKindCount];
std::mutex g_item_text_mutex;
std::atomic<bool> g_item_text_ready{false};

// C18 的 ITEMOPTINFOBASE 有 89 条；37..88 是新增档位，名称与百分比口径复用
// Monster 的同名基础词条。Monster/其他变体不映射，避免把 C18 词条误解析成已知词条。
constexpr int16_t kC18OptionBaseId[] = {
    12, 13, 13, 14, 15, 15, 15, 16, 16, 16, 16, 17, 17, 17, 18, 19, 20, 20,
    21, 22, 22, 23, 24, 25, 25, 26, 27, 28, 28, 29, 30, 31, 32, 33, 34, 35,
    36, 0, 5, 20, 2, 1, 15, 21, 11, 20, 0, 12, 2, 1, 5, 15};
static_assert(sizeof(kC18OptionBaseId) / sizeof(kC18OptionBaseId[0]) == 52,
              "C18 option table must cover ids 37..88");

int32_t option_static_id(int32_t kind, int32_t id) {
    if ((kind == static_cast<int32_t>(contracts::QolItemStaticTextKind::kOptionName) ||
         kind == static_cast<int32_t>(contracts::QolItemStaticTextKind::kItemOptionPercent)) &&
        current_item_variant_view().option_map_kind == 1 && id >= 37 && id <= 88) {
        return kC18OptionBaseId[id - 37];
    }
    return id;
}

QolResult read_static_text(int32_t kind, int32_t id, const char** out_text) {
    if (out_text == nullptr || kind < 0 || kind >= static_cast<int32_t>(kTextKindCount)) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    *out_text = nullptr;
    std::lock_guard<std::mutex> lock(g_item_text_mutex);
    const auto& table = g_item_text[kind];
    const auto it = table.find(option_static_id(kind, id));
    if (it == table.end()) return error_result(kQolErrNotFound, "text not found");
    *out_text = it->second.c_str();
    return contracts::ok();
}

QolResult read_free_item(void* item) {
    if (item == nullptr) return error_result(kQolErrInvalidArgument, "invalid item");
    if (fn_itempool_free == nullptr) return not_ready();
    (void)invalidate_item(item);
    fn_itempool_free(item);
    return contracts::ok();
}

QolResult read_drop_item(contracts::QolItemHandle item) {
    void* native_item = nullptr;
    const QolResult resolution = resolve_item_handle(item, &native_item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (!game_in_world()) return not_ready();
    void* hero = lead_member();
    if (hero == nullptr || !game_memory_accessible(hero, C_POS_Y + sizeof(int16_t), 'r'))
        return not_ready();
    if (fn_mapitem_add == nullptr) return not_ready();
    const int32_t x = *reinterpret_cast<int16_t*>(static_cast<uint8_t*>(hero) + C_POS_X);
    const int32_t y = *reinterpret_cast<int16_t*>(static_cast<uint8_t*>(hero) + C_POS_Y);
    if (fn_mapitem_add(native_item, x, y) == 0) return error_result(kQolErrInternal, "map add failed");
    // 掉落池接管对象；句柄不能继续指向已转交的物品。
    (void)invalidate_item(item);
    return contracts::ok();
}

QolResult read_native_bag_layout(contracts::QolNativeBagLayout* out) {
    return native_bag_layout_info(out);
}

QolResult read_bag_capacity(const contracts::QolBagRef* ref, int32_t* out_capacity) {
    return native_bag_capacity_ref(ref, out_capacity);
}

QolResult read_slot_occupied(const contracts::QolBagRef* ref, int32_t slot,
                             int32_t* out_occupied) {
    return native_slot_occupied(ref, slot, out_occupied);
}

QolResult read_static_ready(int32_t* out_ready) {
    if (out_ready == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    *out_ready = g_item_text_ready.load() ? 1 : 0;
    return contracts::ok();
}

// 绘制函数由游戏启动期注入，避免 adapter port 直接引用 game_access 全局符号。
ItemDrawIconFn g_draw_icon_fn = nullptr;
ItemDrawIconAddressFn g_draw_icon_address_fn = nullptr;
ItemDrawIconIdFn g_draw_icon_id_fn = nullptr;

QolResult draw_icon(contracts::QolItemHandle handle, int32_t x, int32_t y, int32_t draw_type,
                    int32_t flip) {
    void* item = nullptr;
    const QolResult resolution = resolve_item_handle(handle, &item);
    if (!contracts::succeeded(resolution)) return resolution;
    if (g_draw_icon_fn == nullptr) return not_ready();
    g_draw_icon_fn(item, x, y, draw_type, flip);
    return contracts::ok();
}

QolResult draw_icon_address(uintptr_t item_address, int32_t x, int32_t y, int32_t draw_type,
                            int32_t flip) {
    if (item_address == 0) return error_result(kQolErrInvalidArgument, "invalid item address");
    if (g_draw_icon_address_fn == nullptr) return not_ready();
    g_draw_icon_address_fn(item_address, x, y, draw_type, flip);
    return contracts::ok();
}

QolResult draw_icon_id(int32_t category, int32_t x, int32_t y, int32_t draw_type, int32_t flip) {
    if (category < 0) return error_result(kQolErrInvalidArgument, "invalid item id");
    // x,y 是 64×64 图标左上角。
    // 按 ITEMDATABASE 下标直接走 IMGSYS；不构造临时物品，因此不触发
    // ITEM_IsRealBroken 的损坏图标分支，也不依赖 SNASYS sprite 表。
    if (g_draw_icon_id_fn == nullptr) return not_ready();
    g_draw_icon_id_fn(category, x, y, draw_type, flip);
    return contracts::ok();
}

QolResult read_category_codec(contracts::QolItemCategoryCodec* out_codec) {
    if (out_codec == nullptr) return error_result(kQolErrInvalidArgument, "invalid codec output");
    *out_codec = current_item_category_codec();
    return contracts::ok();
}

QolResult read_decode_category(uint16_t type_flags, uint16_t* out_category) {
    if (out_category == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid category output");
    }
    *out_category = item_category_decode_current(type_flags);
    return contracts::ok();
}

QolResult read_encode_category(uint16_t preserved_flags, uint16_t category,
                               uint16_t* out_type_flags) {
    if (out_type_flags == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid type flags output");
    }
    if (!item_category_encode_current(preserved_flags, category, out_type_flags)) {
        return error_result(kQolErrInvalidArgument, "item category out of range");
    }
    return contracts::ok();
}

QolResult read_resolve_item_rule(uint16_t item_id, contracts::QolItemRuleView* out_rule) {
    return resolve_item_rule_current(item_id, out_rule);
}

QolResult read_is_static_item_candidate(uint16_t item_id, int32_t* out_enabled) {
    if (out_enabled == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid candidate output");
    }
    *out_enabled = 0;
    if (g_base == 0) return not_ready();
    const auto* count_slot = reinterpret_cast<const uint16_t*>(
        g_base + G_ITEMDATABASE_N_RECORD_COUNT_VMA);
    const auto* size_slot = reinterpret_cast<const uint8_t*>(
        g_base + G_ITEMDATABASE_N_RECORD_SIZE_VMA);
    if (!game_memory_accessible(count_slot, sizeof(*count_slot), 'r') ||
        !game_memory_accessible(size_slot, sizeof(*size_slot), 'r')) {
        return not_ready();
    }
    if (item_id >= *count_slot || *size_slot < 2) return contracts::ok();
    auto* data_slot = reinterpret_cast<void**>(g_base + G_ITEMDATABASE_DATA_VMA);
    if (!game_memory_accessible(data_slot, sizeof(*data_slot), 'r')) return not_ready();
    const auto* data = static_cast<const uint8_t*>(*data_slot);
    if (data == nullptr) return not_ready();
    const auto* record = data + static_cast<size_t>(item_id) * *size_slot;
    if (!game_memory_accessible(record, 2, 'r')) return not_ready();
    const uint16_t name_text_id = static_cast<uint16_t>(record[0] | (record[1] << 8));
    *out_enabled = name_text_id != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_variant_profile(contracts::QolItemVariantView* out_profile) {
    if (out_profile == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid variant output");
    }
    *out_profile = current_item_variant_view();
    return contracts::ok();
}

const contracts::QolItemPort kItemPort{
    contracts::kQolPortItemVersion,
    sizeof(contracts::QolItemPort),
    {&read_category, &read_item_type, &read_no_sell, &read_sell_price,
     &read_cumulate_count, &read_item_ref_at, &read_physical_item_at, &read_detail_item_context,
      &read_inventory_json, &read_money, &read_shop_items_json, &read_in_world,
        &read_static_text, &read_static_ready, &read_inventory_item_view,
         &read_effective_cumulate_count, nullptr, &read_count_limit,
           &read_count_encoding, &read_quote, &read_serialize_item,
            &read_free_item, &read_native_bag_layout, &read_bag_capacity,
            &read_slot_occupied, &draw_icon, &draw_icon_address, &draw_icon_id,
            &read_item_class_index, &read_item_base_stats, &read_item_base_stats_ex,
            &read_drop_item, &read_item_stats_full},
    {sizeof(contracts::QolItemPortRulesApi), &read_category_codec, &read_decode_category,
     &read_encode_category, &read_resolve_item_rule, &read_is_static_item_candidate,
     &read_variant_profile},
};

}  // namespace

const contracts::QolItemPort& item_port() { return kItemPort; }

void item_port_bind_draw_icon(ItemDrawIconFn handle_fn, ItemDrawIconAddressFn address_fn,
                              ItemDrawIconIdFn id_fn) {
    g_draw_icon_fn = handle_fn;
    g_draw_icon_address_fn = address_fn;
    g_draw_icon_id_fn = id_fn;
}

// 解析 Kotlin 下发的行式负载：每行 `<kind>\t<id>\t<escaped-text>`；kind 为 N/T/O/E。
// 只按真实制表符与换行切分；文本本身已被 JSON 转义（含 \t/\n 也变成两字符），不含真实控制符。
void item_port_load_static_text(const char* payload) {
    if (payload == nullptr) return;
    std::unordered_map<int32_t, std::string> parsed[kTextKindCount];
    const char* cursor = payload;
    while (*cursor != '\0') {
        const char* line_end = std::strchr(cursor, '\n');
        const size_t line_length = line_end == nullptr ? std::strlen(cursor)
                                                       : static_cast<size_t>(line_end - cursor);
        // 最短合法行 "N\t0\t"（空文本）长度为 4；值本身已 JSON 转义，不含真实制表符/换行。
        if (line_length >= 4 && cursor[1] == '\t') {
            int kind = -1;
            switch (cursor[0]) {
                case 'N': kind = 0; break;
                case 'T': kind = 1; break;
                case 'O': kind = 2; break;
                case 'E': kind = 3; break;
                case 'S': kind = 4; break;
                case 'P': kind = 5; break;
                case 'C': kind = 6; break;
                case 'V': kind = 7; break;
                case 'L': kind = 8; break;
                case 'I': kind = 9; break;
                default: break;
            }
            const char* id_start = cursor + 2;
            const char* id_end = static_cast<const char*>(
                memchr(id_start, '\t', line_length - 2));
            if (kind >= 0 && id_end != nullptr) {
                const int32_t id = static_cast<int32_t>(std::strtol(id_start, nullptr, 10));
                const char* value_start = id_end + 1;
                const size_t value_length = line_length - static_cast<size_t>(value_start - cursor);
                parsed[kind][id] = std::string(value_start, value_length);
            }
        }
        if (line_end == nullptr) break;
        cursor = line_end + 1;
    }
    {
        std::lock_guard<std::mutex> lock(g_item_text_mutex);
        for (uint32_t kind = 0; kind < kTextKindCount; ++kind) {
            g_item_text[kind] = std::move(parsed[kind]);
        }
    }
    g_item_text_ready.store(true);
}

}  // namespace qol::game
