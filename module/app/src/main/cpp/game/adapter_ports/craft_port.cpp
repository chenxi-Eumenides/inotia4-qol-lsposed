#include "game/adapter_ports/craft_port.h"
#include "game/adapter_ports/craft_ui_write_port.h"
#include "game/adapter_ports/custom_recipe_write_port.h"

#include <climits>
#include <cstring>

#include "game/access/attr_range_ui.h"
#include "game/access/craft.h"
#include "game/access/game_access.h"
#include "game/access/inventory.h"
#include "game/access/item_class.h"
#include "game/access/item_handle_registry.h"
#include "game/access/qol_log_seam.h"
#include "game/adapter_ports/game_host_port.h"

namespace qol::game {
namespace {

using QolResult = ::QolResult;

QolResult invalid_argument() {
    return contracts::error(kQolErrInvalidArgument, "invalid argument", 16);
}

QolResult not_ready() { return contracts::error(kQolErrNotReady, "not ready", 9); }

QolResult not_found() { return contracts::error(kQolErrNotFound, "not found", 9); }

QolResult wrong_thread() { return contracts::error(kQolErrBlocked, "wrong thread", 12); }

QolResult handle_for_craft_item(void* item, contracts::QolItemHandle* out_handle) {
    if (item == nullptr || out_handle == nullptr) return invalid_argument();
    *out_handle = contracts::kInvalidItemHandle;
    if (!game_host_is_main_thread()) return wrong_thread();
    uint32_t owner = contracts::kQolItemHandleOwnerAny;
    const contracts::QolItemHandle registered = lookup_item(item, &owner);
    if (registered.slot != 0 && registered.generation != 0) {
        if (owner != contracts::kQolItemHandleOwnerGame &&
            owner != contracts::kQolItemHandleOwnerProvider) {
            return contracts::error(kQolErrConflict, "craft item owner unavailable", 29);
        }
        *out_handle = registered;
        return contracts::ok();
    }

    // An unregistered control item is registered as Game-owned only after a physical slot match.
    for (int32_t bag = 0; bag < 6; ++bag) {
        for (int32_t slot = 0; slot < 16; ++slot) {
            void* physical_item = nullptr;
            if (!contracts::succeeded(physical_item_at(bag, slot, &physical_item)) ||
                physical_item != item) continue;
            ItemHandleError error = ItemHandleError::kNone;
            const contracts::QolItemHandle handle = register_item(
                item, contracts::kQolItemHandleOwnerGame, &error);
            if (handle.slot == 0 || handle.generation == 0) return not_ready();
            *out_handle = handle;
            return contracts::ok();
        }
    }
    return not_ready();
}

QolResult resolve_craft_item(contracts::QolItemHandle handle, void** out_item) {
    if (out_item == nullptr || handle.slot == 0 || handle.generation == 0) {
        return invalid_argument();
    }
    *out_item = nullptr;
    const ItemHandleResolution resolved = item_handle_registry().resolve_item(
        handle, contracts::kQolItemHandleOwnerAny);
    if (resolved.error == ItemHandleError::kWrongThread) {
        return contracts::error(kQolErrBlocked, "wrong thread", 12);
    }
    if (resolved.error == ItemHandleError::kType) {
        return contracts::error(kQolErrConflict, "craft item owner mismatch", 25);
    }
    if (resolved.error != ItemHandleError::kNone || resolved.item == nullptr) return not_found();
    *out_item = resolved.item;
    return contracts::ok();
}

QolResult read_item_handle(void* item, contracts::QolItemHandle* out_item) {
    if (out_item == nullptr) return invalid_argument();
    *out_item = contracts::kInvalidItemHandle;
    if (item == nullptr) return not_ready();
    return handle_for_craft_item(item, out_item);
}

QolResult read_ui_type(uint32_t* out) {
    if (out == nullptr) return invalid_argument();
    const int64_t value = craft_ui_type();
    if (value < 0) return not_ready();
    *out = static_cast<uint32_t>(value);
    return contracts::ok();
}

QolResult read_get_ui_type(uint32_t* out) {
    if (out == nullptr) return invalid_argument();
    const int64_t value = craft_get_ui_type();
    if (value < 0) return not_ready();
    *out = static_cast<uint32_t>(value);
    return contracts::ok();
}

QolResult read_panel_state(int32_t* out) {
    if (out == nullptr) return invalid_argument();
    *out = static_cast<int32_t>(craft_panel_state());
    return contracts::ok();
}

QolResult read_mix_type(uint32_t* out) {
    if (out == nullptr) return invalid_argument();
    *out = craft_mix_type();
    return contracts::ok();
}

QolResult read_selected_stuff_index(int64_t* out) {
    if (out == nullptr) return invalid_argument();
    *out = craft_selected_stuff_index();
    return contracts::ok();
}

QolResult read_selected_stuff_item(contracts::QolItemHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = contracts::kInvalidItemHandle;
    const int64_t index = craft_selected_stuff_index();
    if (index < 0 || index >= static_cast<int64_t>(kCraftStuffSlotCount)) return not_ready();
    return read_item_handle(craft_stuff_item(static_cast<size_t>(index)), out);
}

// 严格身份语义：控件存在但槽内无物品是正常空槽 → OK + 无效 handle；控件缺失 → NotReady；
// 非空对象仍走登记/resolve，保留原错误。不得把 read_item_handle(nullptr) 整体改成 OK：
// selected/target 等调用点的 null 表示未就绪。
QolResult read_stuff_item(uint32_t index, contracts::QolItemHandle* out) {
    if (out == nullptr || index >= kCraftStuffSlotCount) return invalid_argument();
    *out = contracts::kInvalidItemHandle;
    if (!game_host_is_main_thread()) return wrong_thread();
    if (craft_stuff_slot_control(index) == nullptr) return not_ready();
    void* item = craft_stuff_item(index);
    if (item == nullptr) return contracts::ok();
    return handle_for_craft_item(item, out);
}

QolResult read_category_held_count(int32_t category, int32_t* out) {
    if (category < 0 || out == nullptr) return invalid_argument();
    *out = craft_category_held_count(static_cast<uint16_t>(category));
    return contracts::ok();
}

QolResult read_character_level(int32_t* out) {
    if (out == nullptr) return invalid_argument();
    *out = craft_character_level();
    return contracts::ok();
}

QolResult read_stuff_slot_available(uint32_t index, int32_t* out_available) {
    if (out_available == nullptr || index >= kCraftStuffSlotCount) return invalid_argument();
    if (!game_host_is_main_thread()) return wrong_thread();
    *out_available = craft_stuff_slot_control(index) != nullptr ? 1 : 0;
    return *out_available != 0 ? contracts::ok() : not_ready();
}

QolResult read_target_slot_item(contracts::QolItemHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = contracts::kInvalidItemHandle;
    return read_item_handle(craft_target_slot_item(), out);
}

QolResult read_selected_inventory_item(contracts::QolItemHandle* out) {
    if (out == nullptr) return invalid_argument();
    *out = contracts::kInvalidItemHandle;
    return read_item_handle(craft_selected_inven_item(), out);
}

QolResult read_selected_recipe(int32_t type, int64_t* out) {
    if (type < 0 || type > 4 || out == nullptr) return invalid_argument();
    *out = craft_selected_recipe_at(type);
    return contracts::ok();
}

QolResult read_stuff_slot_count(uint32_t* out) {
    if (out == nullptr) return invalid_argument();
    *out = craft_stuff_slot_count();
    return contracts::ok();
}

QolResult call_init_mixing_state() {
    if (fn_uimix_init_mixing_state == nullptr) return not_ready();
    craft_init_mixing_state();
    return contracts::ok();
}

QolResult call_reset_stuff_item_control() {
    if (fn_uimix_reset_stuff_item_control == nullptr) return not_ready();
    craft_reset_stuff_item_control();
    return contracts::ok();
}

QolResult call_refresh_inventory_items() {
    if (fn_ui_mix_refresh_inven_item == nullptr) return not_ready();
    craft_refresh_inven_items();
    return contracts::ok();
}

QolResult call_select_first_empty_stuff_slot(int32_t* out) {
    if (out == nullptr) return invalid_argument();
    *out = craft_select_first_empty_stuff_slot();
    return contracts::ok();
}

QolResult call_set_ui_type(int64_t type) {
    if (type < 0 || type > 4) return invalid_argument();
    if (fn_uimix_set_type == nullptr) return not_ready();
    craft_set_ui_type(type);
    return contracts::ok();
}

QolResult call_set_selected_recipe(int32_t type, int64_t recipe) {
    if (type < 0 || type > 4 || recipe < -1) return invalid_argument();
    if (craft_ui_type() < 0) return not_ready();
    craft_set_selected_recipe_at(type, recipe);
    return contracts::ok();
}

QolResult call_play_sound(int32_t sound_id) {
    if (sound_id < INT16_MIN || sound_id > INT16_MAX) return invalid_argument();
    if (fn_sound_system_play == nullptr) return not_ready();
    craft_play_sound(static_cast<int16_t>(sound_id));
    return contracts::ok();
}

QolResult call_show_text(uint32_t text_id) {
    if (fn_popup_create_ok_from_textdata == nullptr) return not_ready();
    craft_show_text(text_id);
    return contracts::ok();
}

QolResult call_show_yesno_from_text(uint32_t text_id, contracts::QolCraftPopupCallback ok,
                                    contracts::QolCraftPopupCallback cancel) {
    if (ok == nullptr || cancel == nullptr) return invalid_argument();
    return craft_show_yesno_from_textdata(text_id, reinterpret_cast<void*>(ok),
                                          reinterpret_cast<void*>(cancel))
               ? contracts::ok()
               : not_ready();
}

QolResult call_set_target_slot_item(contracts::QolItemHandle handle) {
    if (craft_target_slot_control() == nullptr || fn_control_item_set_item == nullptr) {
        return not_ready();
    }
    void* item = nullptr;
    if (handle.slot != 0 || handle.generation != 0) {
        const QolResult resolved = resolve_craft_item(handle, &item);
        if (!contracts::succeeded(resolved)) return resolved;
    }
    craft_set_target_slot_item(item);
    return contracts::ok();
}

QolResult call_set_cost_zero() {
    craft_set_cost_zero();
    return contracts::ok();
}

QolResult call_delegate_start_mix(uint32_t mix_type) {
    return craft_delegate_start_mix(mix_type) ? contracts::ok() : not_ready();
}

QolResult call_delegate_start_mix_with_cost(uint32_t mix_type, int64_t cost) {
    return craft_delegate_start_mix_with_cost(mix_type, cost) ? contracts::ok() : not_ready();
}

QolResult call_enter_view(int64_t type) {
    if (type < 0 || type > 4) return invalid_argument();
    return craft_enter_type_view(type) ? contracts::ok() : not_ready();
}

QolResult call_set_left_controls_visible(uint8_t visible) {
    if (visible > 1) return invalid_argument();
    return craft_set_left_controls_visible(visible != 0) ? contracts::ok() : not_ready();
}

QolResult call_prepare_page_recipe_list(uint32_t visible_count, uint32_t* out_text_ids,
                                        uint32_t capacity) {
    if (out_text_ids == nullptr || capacity == 0) return invalid_argument();
    return craft_prepare_page_recipe_list(visible_count, out_text_ids, capacity)
               ? contracts::ok()
               : not_ready();
}

QolResult call_toggle_page_recipe_list() {
    return craft_toggle_page_recipe_list() ? contracts::ok() : not_ready();
}

QolResult call_set_page_recipe_list_open(uint8_t open) {
    if (open > 1) return invalid_argument();
    return craft_set_page_recipe_list_open(open != 0) ? contracts::ok() : not_ready();
}

QolResult call_page_recipe_list_is_open(uint8_t* out_open) {
    if (out_open == nullptr) return invalid_argument();
    *out_open = craft_page_recipe_list_is_open() ? 1 : 0;
    return contracts::ok();
}

QolResult call_set_mix_type(uint32_t mix_type) {
    return craft_set_mix_type(mix_type) ? contracts::ok() : not_ready();
}



QolResult call_set_upgrade_material_slot(uint32_t item_id, uint32_t need) {
    // stuffList +6 是 u16 域；超出 u16 属调用方错误，fail-closed 不 clamp。
    if (need > UINT16_MAX) return invalid_argument();
    return craft_set_upgrade_material_slot(item_id, need) ? contracts::ok() : not_ready();
}

QolResult call_page_recipe_row_index(void* control, int32_t* out_index) {
    if (control == nullptr || out_index == nullptr) return invalid_argument();
    return craft_page_recipe_row_index(control, out_index) ? contracts::ok() : not_found();
}

QolResult call_end_page_recipe_list() {
    craft_end_page_recipe_list();
    return contracts::ok();
}

QolResult call_read_current_bag(int32_t* out_bag) {
    if (out_bag == nullptr) return invalid_argument();
    // 直接转调 inventory 访问层：错误码与语义（含 bag 域校验）由该层统一裁定。
    return current_bag(out_bag);
}

QolResult call_set_current_bag(int32_t bag) {
    return set_current_bag(bag);
}

QolResult call_capture_native_chrome() {
    if (g_uimix == nullptr) return not_ready();
    craft_capture_native_chrome();
    return contracts::ok();
}

QolResult call_restore_native_chrome() {
    // 幂等：未 capture 时游戏层为无操作（end_page_recipe_list 同口径，恒 ok）。
    craft_restore_native_chrome();
    return contracts::ok();
}

QolResult call_read_jewel_word(contracts::QolItemHandle handle, uint32_t* out_word) {
    if (out_word == nullptr) return invalid_argument();
    void* item = nullptr;
    const QolResult resolved = resolve_craft_item(handle, &item);
    if (!contracts::succeeded(resolved)) return resolved;
    auto* word = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(item) + I_COUNT);
    if (!game_memory_accessible(word, sizeof(*word), 'r')) return not_ready();
    *out_word = *word;
    return contracts::ok();
}

QolResult call_random_inclusive(int32_t lo, int32_t hi, int32_t* out) {
    if (out == nullptr) return invalid_argument();
    *out = 0;
    if (!game_host_is_main_thread()) return wrong_thread();
    if (lo > hi) return invalid_argument();
    if (fn_math_get_random == nullptr) return not_ready();

    const int64_t span = static_cast<int64_t>(hi) - lo;
    if (span > INT_MAX) {
        static constexpr char kSpanTooWide[] = "random range span exceeds INT_MAX";
        return contracts::error(kQolErrInvalidArgument, kSpanTooWide,
                                sizeof(kSpanTooWide) - 1);
    }
    const int value = fn_math_get_random(static_cast<int>(lo), static_cast<int>(hi));
    if (value < lo || value > hi) {
        static constexpr char kRandomOutOfRange[] = "random result out of range";
        return contracts::error(kQolErrInternal, kRandomOutOfRange,
                                sizeof(kRandomOutOfRange) - 1);
    }
    *out = static_cast<int32_t>(value);
    return contracts::ok();
}

QolResult call_write_stuff_need(uint32_t index, int32_t category, int32_t count) {
    if (category < 0 || count < 0 || count > UINT16_MAX) return invalid_argument();
    void* item = craft_stuff_item(index);
    if (item != nullptr && attr_item_category(item) != category) {
        return contracts::error(kQolErrConflict, "category mismatch", 17);
    }
    craft_write_stuff_need(index, static_cast<uint16_t>(count));
    return contracts::ok();
}

QolResult call_set_stuff_item(uint32_t index, contracts::QolItemHandle handle) {
    if (index >= kCraftStuffSlotCount) return invalid_argument();
    if (craft_stuff_slot_control(index) == nullptr || fn_control_item_set_item == nullptr) {
        return not_ready();
    }
    void* item = nullptr;
    if (handle.slot != 0 || handle.generation != 0) {
        const QolResult resolved = resolve_craft_item(handle, &item);
        if (!contracts::succeeded(resolved)) return resolved;
    }
    craft_set_stuff_item(index, item);
    return contracts::ok();
}

QolResult call_description_set_off() {
    if (fn_ui_desc_set_off == nullptr) return not_ready();
    craft_desc_set_off();
    return contracts::ok();
}

// 特殊装备没有静态词条时，原生 MakeOption/GetOptionValue 在部分 C18Q 变体上会过滤掉
// 全部候选。这里按 ITEMOPTINFOBASE 的类别掩码/等级门限手动选 6 条，并用原生
// GetOptionValue 求值，保证数值口径仍与同类装备一致。已有静态词条的物品不追加。
bool add_special_equipment_options(void* item, uint32_t want) {
    if (item == nullptr || g_base == 0 || fn_item_add_option_ex == nullptr ||
        fn_math_get_random == nullptr) {
        return false;
    }
    if (*reinterpret_cast<void* const*>(static_cast<const uint8_t*>(item) + I_OPTION_LIST) !=
        nullptr) {
        return false;  // 静态词条类别：保留原生链表，不叠加。
    }
    auto** item_data_slot = reinterpret_cast<void**>(g_base + G_ITEMDATABASE_DATA_VMA);
    auto* item_size_slot = reinterpret_cast<uint8_t*>(g_base + G_ITEMDATABASE_N_RECORD_SIZE_VMA);
    auto* item_count_slot = reinterpret_cast<uint16_t*>(g_base + G_ITEMDATABASE_N_RECORD_COUNT_VMA);
    if (item_data_slot == nullptr || *item_data_slot == nullptr || item_size_slot == nullptr ||
        item_count_slot == nullptr) {
        return false;
    }
    const int category = item_class_category(item);
    const uint8_t item_stride = *item_size_slot;
    if (category < 0 || category >= *item_count_slot || item_stride < 3) return false;
    const uint8_t* item_record = static_cast<const uint8_t*>(*item_data_slot) +
                                 static_cast<size_t>(category) * item_stride;
    const uint32_t item_class = item_record[2];
    const int level = attr_ability_level(item);
    if (level < 0) return false;

    // C18Q ITEMOPTINFOBASE 的 GOT 读取在不同注入时序下不稳定；这里按已核对的
    // ITEMOPTINFOBASE 行号固化各 class 的合法通用词条集合（+2 kind=1 且 +8 掩码命中）。
    // 行号来自 37 行静态表；仍用原生 GetOptionValue 按当前等级求值。
    static constexpr uint16_t kClass1[] = {5, 6, 11, 15, 16, 17, 18, 19, 20, 21, 22, 25, 27, 29};
    static constexpr uint16_t kClass4[] = {5, 6, 11, 15, 16, 17, 18, 19, 20, 21, 22, 23, 25, 27, 29};
    static constexpr uint16_t kClass6[] = {5, 6, 11, 12, 15, 16, 17, 18, 19, 20, 21, 22, 25, 27, 29};
    static constexpr uint16_t kClass12[] = {6, 7, 8, 9, 11, 12, 13, 14, 24, 29, 30, 32, 34};
    const uint16_t* option_ids = kClass4;
    uint32_t option_total = sizeof(kClass4) / sizeof(kClass4[0]);
    if (item_class == 1) {
        option_ids = kClass1;
        option_total = sizeof(kClass1) / sizeof(kClass1[0]);
    } else if (item_class == 6) {
        option_ids = kClass6;
        option_total = sizeof(kClass6) / sizeof(kClass6[0]);
    } else if (item_class == 12) {
        option_ids = kClass12;
        option_total = sizeof(kClass12) / sizeof(kClass12[0]);
    }
    uint16_t candidates[64]{};
    uint32_t candidate_count = 0;
    for (uint32_t i = 0; i < option_total && candidate_count < 64; ++i) {
        candidates[candidate_count++] = option_ids[i];
    }
    if (candidate_count < want) {
        QOL_LOG_SEAM_INFO(kQolLogDomainCatalog,
                          "equipment manual options category=%d class=%u level=%d wanted=%u "
                          "candidates=%u result=insufficient",
                          category, item_class, level, want, candidate_count);
        return false;
    }

    // Fisher-Yates 随机打乱，保证 6 条互不重复。
    for (uint32_t i = candidate_count; i > 1; --i) {
        const int pick = fn_math_get_random(0, static_cast<int>(i - 1));
        if (pick < 0 || pick >= static_cast<int>(i)) continue;
        const uint16_t tmp = candidates[i - 1];
        candidates[i - 1] = candidates[pick];
        candidates[pick] = tmp;
    }
    uint32_t added = 0;
    for (uint32_t i = 0; i < candidate_count && added < want; ++i) {
        const uint16_t chosen = candidates[i];
        int value = 0;
        if (!attr_call_option_value(chosen, level, 1, item, &value)) continue;
        if (value <= 0) value = 1;
        if (fn_item_add_option_ex(item, 0, chosen, value) == 0) break;
        ++added;
    }
    QOL_LOG_SEAM_INFO(kQolLogDomainCatalog,
                      "equipment manual options category=%d class=%u level=%d wanted=%u "
                      "candidates=%u added=%u",
                      category, item_class, level, want, candidate_count, added);
    return added == want;
}

// v1.6：三格特殊装备产物补随机装备词条。优先按 ITEMOPTINFOBASE 手动补 6 条；
// 失败时才回退原生 MakeOption/MakeOptionEx。静态词条类别保持原生链表不动。
QolResult call_roll_equipment_options(contracts::QolItemHandle handle) {
    if (!game_host_is_main_thread()) return wrong_thread();
    void* item = nullptr;
    const QolResult resolved = resolve_craft_item(handle, &item);
    if (!contracts::succeeded(resolved)) return resolved;
    const bool manual = add_special_equipment_options(item, 6);
    int native_result = 0;
    int fallback_result = 0;
    if (!manual) {
        if (fn_item_system_make_option != nullptr) native_result = fn_item_system_make_option(item);
        const auto* head = *reinterpret_cast<void* const*>(
            static_cast<const uint8_t*>(item) + I_OPTION_LIST);
        if (head == nullptr && fn_item_system_make_option_ex != nullptr) {
            fallback_result = fn_item_system_make_option_ex(item, 6, -1);
        }
    }
    const auto* final_head = *reinterpret_cast<void* const*>(
        static_cast<const uint8_t*>(item) + I_OPTION_LIST);
    QOL_LOG_SEAM_INFO(kQolLogDomainCatalog,
                      "equipment options apply handle=%u.%u manual=%d native=%d fallback=%d "
                      "head_after=%p",
                      static_cast<uint32_t>(handle.slot),
                      static_cast<uint32_t>(handle.generation), manual ? 1 : 0, native_result,
                      fallback_result, final_head);
    return contracts::ok();
}

const contracts::QolCraftPort kCraftPort{
    contracts::kQolPortCraftVersion,
    {&read_ui_type, &read_panel_state, &read_mix_type, &read_selected_stuff_index,
     &read_selected_stuff_item, &read_stuff_item, &read_category_held_count, &read_character_level},
     {&read_ui_type, &read_get_ui_type, &read_panel_state, &read_mix_type,
      &read_selected_stuff_index, &read_selected_stuff_item, &read_stuff_item,
      &read_category_held_count, &read_character_level, &read_stuff_slot_available,
      &read_target_slot_item, &read_selected_inventory_item, &read_selected_recipe,
     &read_stuff_slot_count},
};

const contracts::QolCraftUiWritePort kCraftUiWritePort{
    contracts::kQolPortCraftUiWriteVersion,
    &call_init_mixing_state,
    &call_reset_stuff_item_control,
    &call_refresh_inventory_items,
    &call_select_first_empty_stuff_slot,
    &call_set_ui_type,
    &call_set_selected_recipe,
    &call_play_sound,
    &call_show_text,
    &call_show_yesno_from_text,
    &call_set_target_slot_item,
    &call_set_cost_zero,
    &call_delegate_start_mix,
    &call_delegate_start_mix_with_cost,
    &call_enter_view,
    &call_set_left_controls_visible,
    &call_prepare_page_recipe_list,
    &call_toggle_page_recipe_list,
    &call_set_upgrade_material_slot,
    &call_page_recipe_row_index,
    &call_end_page_recipe_list,
    &call_read_current_bag,
    &call_set_current_bag,
    &call_capture_native_chrome,
    &call_restore_native_chrome,
    &call_set_page_recipe_list_open,
    &call_page_recipe_list_is_open,
    &call_set_mix_type,
};

const contracts::QolCustomRecipeWritePort kCustomRecipeWritePort{
    contracts::kQolPortCustomRecipeWriteVersion,
    &call_write_stuff_need,
    &call_set_stuff_item,
    &call_description_set_off,
    &call_read_jewel_word,
    &call_random_inclusive,
    &call_roll_equipment_options,
};

QolResult craft_stuff_slot_index_impl(void* transient_control, int32_t* out_index) {
    if (transient_control == nullptr || out_index == nullptr) return invalid_argument();
    *out_index = -1;
    if (!game_host_is_main_thread()) return wrong_thread();
    // Compare against the current panel children on every call; no native control address is cached.
    if (craft_panel_state() != 1) return not_found();
    for (uint32_t index = 0; index < kCraftStuffSlotCount; ++index) {
        const void* current = craft_stuff_slot_control(index);
        if (current != nullptr && current == transient_control) {
            *out_index = static_cast<int32_t>(index);
            return contracts::ok();
        }
    }
    return not_found();
}

}  // namespace

const contracts::QolCraftPort& craft_port() { return kCraftPort; }

const contracts::QolCraftUiWritePort& craft_ui_write_port() { return kCraftUiWritePort; }

const contracts::QolCustomRecipeWritePort& custom_recipe_write_port() {
    return kCustomRecipeWritePort;
}

QolResult craft_stuff_slot_index(void* transient_control, int32_t* out_index) {
    return craft_stuff_slot_index_impl(transient_control, out_index);
}

}  // namespace qol::game
