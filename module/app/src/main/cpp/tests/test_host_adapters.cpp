#include <cassert>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "contracts/panels.h"
#include "contracts/ui.h"
#include "game/variants/game_variant.h"
#include "game/access/game_access.h"
#include "game/variants/variant_apply.h"
#include "game/symbols/module_locator.h"
#include "game/symbols/module_symbol_registry.h"
#include "game/access/item_handle_registry.h"
#include "game/access/item_pool.h"
#include "game/access/attr_range_ui.h"
#include "game/access/char.h"
#include "game/access/craft.h"
#include "game/access/quest.h"
#include "game/access/save.h"
#include "game/access/symbols.h"
#include "game/access/qol_log_seam.h"
#include "game/access/world.h"
#include "game/symbols/game_symbols.h"
#include "game/adapter_ports/character_port.h"
#include "game/state/game_state.h"
#include "core/native/game_cache.h"
#include "game/adapter_ports/character_extras_port.h"
#include "game/adapter_ports/craft_port.h"
#include "game/adapter_ports/craft_ui_write_port.h"
#include "game/adapter_ports/custom_recipe_write_port.h"
#include "game/adapter_ports/choice_port.h"
#include "game/adapter_ports/game_host_port.h"
#include "game/adapter_ports/ui_write_port.h"
#include "game/adapter_ports/extension_bag_write_port.h"
#include "game/adapter_ports/item_port.h"
#include "game/adapter_ports/move_merge_port.h"
#include "game/adapter_ports/item_count_facade.h"
#include "game/adapter_ports/item_extras_port.h"
#include "game/adapter_ports/inventory_extras_port.h"
#include "game/adapter_ports/quest_port.h"
#include "game/adapter_ports/save_call_port.h"
#include "game/adapter_ports/save_port.h"
#include "game/adapter_ports/world_port.h"
#include "game/clock.h"
#include "host/adapters.h"
#include "host/item_inventory_state_write_port.h"
#include "infra/capabilities.h"
#include "infra/command_queue.h"
#include "infra/events.h"
#include "infra/runtime.h"
#include "infra/scheduler.h"
#include "infra/store.h"
#include "host/owner_identity.h"
#include "host/ui_adapter.h"
#include <sys/stat.h>
#include <unistd.h>
#include "infra/text_scope.h"

// game_host_port 的 main_stat 走 game/state 的 char_stat_total；本 target 不链接 game_state.cpp。
int32_t char_stat_total(const void*, int) { return 0; }

// item_inventory_state_write.cpp 只在未执行到的背包操作里引用 game_state / game_cache 符号；
// 本 target 不链接 game_state.cpp、game_cache.cpp，这些路径在 host_adapter_tests 中不执行。
bool find_inventory_item_ref(int, InventoryItemRef*) { return false; }
void* inventory_item_at(int, int) { return nullptr; }
void* member_or_null(int) { return nullptr; }
const char* ui_blocked() { return nullptr; }
void frame_cache_force_refresh() {}

extern int g_host_ui_step_calls;
extern int g_host_ui_cancel_calls;
extern int g_host_ui_not_ready_reads;
extern std::string g_host_ui_snapshot;
MemoryTextGetTextEFn fn_memorytext_get_text_e = nullptr;
CalCalculateFn fn_cal_calculate = nullptr;

namespace qol::game {
void test_desc_hook_set_target(void* button, void* data, void** execute_slot,
                               void* original_proc);
void test_desc_hook_set_other_identity(void* button, void* data, void** execute_slot);
}  // namespace qol::game

static_assert(offsetof(qol::contracts::QolMoveMergePort, move_item) ==
              ((sizeof(QolVersion) + alignof(void*) - 1) / alignof(void*)) * alignof(void*));
static_assert(offsetof(qol::contracts::QolMoveMergePort, current_bag) ==
              offsetof(qol::contracts::QolMoveMergePort, move_item) +
                  sizeof(qol::contracts::QolMoveMergePort::move_item));
static_assert(offsetof(qol::contracts::QolMoveMergePort, validate_native_item) ==
              offsetof(qol::contracts::QolMoveMergePort, current_bag) +
                  sizeof(qol::contracts::QolMoveMergePort::current_bag));

uintptr_t g_base = 0;
std::array<uint8_t, 0x304a80> g_move_merge_fake_memory{};
bool g_move_merge_fake_memory_enabled = false;
void* g_active_quest = nullptr;
qol::contracts::QolItemHandle g_inventory_item_handle{};
static int32_t g_test_char_party_index = 0;
void* g_inven = reinterpret_cast<void*>(1);
std::array<uint8_t, 0x200> g_inventory_physical_item{};
std::array<uint8_t, 0x200> g_inventory_new_item{};
void* g_raw_inventory_item = reinterpret_cast<void*>(0x9);
int g_craft_stuff_item_object = 0;
int g_craft_target_item_object = 0;
int g_craft_selected_inventory_object = 0;
std::array<int, 3> g_craft_control_objects{};
uint8_t g_craft_panel_state = 1;
void* g_craft_set_target_item = nullptr;
std::array<void*, 3> g_craft_set_stuff_items{};
void* g_craft_created_item = nullptr;
void* g_craft_saved_item = nullptr;
void* g_craft_freed_item = nullptr;
bool g_craft_handle_was_stale_at_free = false;

std::string op_ok() { return "{\"ok\":true}"; }
std::string op_err(const char* message) {
    return std::string("{\"ok\":false,\"error\":\"") + message + "\"}";
}

enum class FakeInventoryMode { kReady, kEmpty, kNotReady };
FakeInventoryMode g_inventory_mode = FakeInventoryMode::kReady;
int g_world_game_state_gate = 0;

decltype(fn_get_rarity) fn_get_rarity = nullptr;
decltype(fn_get_damage) fn_get_damage = nullptr;
decltype(fn_get_defense) fn_get_defense = nullptr;
decltype(fn_item_get_ability_level) fn_item_get_ability_level = nullptr;
decltype(fn_item_is_no_sell) fn_item_is_no_sell = nullptr;
decltype(fn_is_dice) fn_is_dice = nullptr;
decltype(fn_get_cumulate_count) fn_get_cumulate_count = nullptr;
decltype(fn_get_bit) fn_get_bit = nullptr;
decltype(fn_control_object_get_cursor_index) fn_control_object_get_cursor_index = nullptr;
decltype(fn_inven_remove_item_data) fn_inven_remove_item_data = nullptr;
decltype(fn_remove_item) fn_remove_item = nullptr;
decltype(fn_item_create_perfect_item) fn_item_create_perfect_item = nullptr;
decltype(fn_create_item) fn_create_item = nullptr;
decltype(fn_mapitem_add) fn_mapitem_add = nullptr;
decltype(fn_inven_save_item) fn_inven_save_item = nullptr;
decltype(fn_inven_save_item_on_empty) fn_inven_save_item_on_empty = nullptr;
decltype(fn_save_save_item) fn_save_save_item = nullptr;
decltype(fn_save_load_item) fn_save_load_item = nullptr;
decltype(fn_allocate_item_uid) fn_allocate_item_uid = nullptr;
decltype(fn_itempool_free) fn_itempool_free = nullptr;
decltype(fn_inven_move_item) fn_inven_move_item = nullptr;
int g_move_item_calls = 0;
void* g_move_item_source = nullptr;
int32_t g_move_item_count = 0;
int32_t g_move_item_bag = 0;
int32_t g_move_item_slot = 0;
int32_t g_move_item_return = 0;

int32_t fake_move_item(void* source, int32_t count, int32_t bag, int32_t slot) {
    ++g_move_item_calls;
    g_move_item_source = source;
    g_move_item_count = count;
    g_move_item_bag = bag;
    g_move_item_slot = slot;
    return g_move_item_return;
}
void* fake_craft_create_perfect_item(int32_t) {
    g_craft_created_item = g_move_merge_fake_memory.data() + 0x100;
    return g_craft_created_item;
}
int fake_craft_save_item(void* item, void* param) {
    g_craft_saved_item = item;
    return item == g_craft_created_item && param == nullptr ? 1 : 0;
}
void fake_craft_free_item(void* item) {
    g_craft_freed_item = item;
    g_craft_handle_was_stale_at_free = qol::game::lookup_item(item).slot == 0;
}
void fake_control_item_set_item(void*, void*) {}
decltype(fn_equip_item_from_inven_to_slot) fn_equip_item_from_inven_to_slot = nullptr;
// item_inventory_state_write.cpp 引用这些 game_access 符号槽；host_adapter_tests 用桩替代
// game_access.cpp，且只执行 apply_payload_mutation，故其余符号槽保持空。
decltype(fn_can_unequip) fn_can_unequip = nullptr;
decltype(fn_dealsystem_clear_item) fn_dealsystem_clear_item = nullptr;
decltype(fn_enchant_item) fn_enchant_item = nullptr;
decltype(fn_equip_item) fn_equip_item = nullptr;
decltype(fn_get_money) fn_get_money = nullptr;
decltype(fn_get_stat_base) fn_get_stat_base = nullptr;
decltype(fn_is_jewel) fn_is_jewel = nullptr;
decltype(fn_release_sealed) fn_release_sealed = nullptr;
decltype(fn_status_dice_roll) fn_status_dice_roll = nullptr;
decltype(fn_unequip) fn_unequip = nullptr;
decltype(fn_ui_equip_apply_stuff) fn_ui_equip_apply_stuff = nullptr;
decltype(fn_char_use_item_ex) fn_char_use_item_ex = nullptr;
decltype(fn_mercenary_make_mercenary) fn_mercenary_make_mercenary = nullptr;
decltype(fn_minus_money) fn_minus_money = nullptr;
decltype(fn_ui_equip_refresh_item_area) fn_ui_equip_refresh_item_area = nullptr;
decltype(fn_ui_equip_refresh_bag_area) fn_ui_equip_refresh_bag_area = nullptr;
decltype(fn_ui_store_refresh_inven_bag) fn_ui_store_refresh_inven_bag = nullptr;
decltype(fn_ui_store_refresh_inven_item) fn_ui_store_refresh_inven_item = nullptr;
decltype(fn_sound_system_play) fn_sound_system_play = nullptr;
decltype(fn_uimix_init_mixing_state) fn_uimix_init_mixing_state = nullptr;
decltype(fn_uimix_reset_stuff_item_control) fn_uimix_reset_stuff_item_control = nullptr;
decltype(fn_ui_mix_refresh_inven_item) fn_ui_mix_refresh_inven_item = nullptr;
decltype(fn_ui_equip_update_char_equip) fn_ui_equip_update_char_equip = nullptr;
decltype(fn_uimix_set_type) fn_uimix_set_type = nullptr;
decltype(fn_popup_create_ok_from_textdata) fn_popup_create_ok_from_textdata = nullptr;
decltype(fn_ui_desc_set_off) fn_ui_desc_set_off = nullptr;
decltype(fn_popup_create_yesno_from_textdata) fn_popup_create_yesno_from_textdata = nullptr;
decltype(fn_control_object_get_cursor) fn_control_object_get_cursor = nullptr;
decltype(fn_control_object_get_data) fn_control_object_get_data = nullptr;
decltype(fn_control_item_get_item) fn_control_item_get_item = nullptr;
decltype(fn_control_item_set_item) fn_control_item_set_item = nullptr;
decltype(fn_can_equip) fn_can_equip = nullptr;
decltype(fn_find_equip_slot) fn_find_equip_slot = nullptr;
decltype(fn_get_equip_item) fn_get_equip_item = nullptr;
decltype(fn_char_reset_equip_item) fn_char_reset_equip_item = nullptr;
decltype(fn_set_equip_item) fn_set_equip_item = nullptr;
decltype(fn_put_jewel) fn_put_jewel = nullptr;
decltype(fn_ui_desc_get_data) fn_ui_desc_get_data = nullptr;
decltype(fn_ui_equip_inven_item_control_event_proc)
    fn_ui_equip_inven_item_control_event_proc = nullptr;
decltype(fn_mercenary_is_empty_manager_slot) fn_mercenary_is_empty_manager_slot = nullptr;
decltype(fn_is_enchant_scroll) fn_is_enchant_scroll = nullptr;
decltype(fn_is_mercenary_seal) fn_is_mercenary_seal = nullptr;
decltype(fn_is_sealed) fn_is_sealed = nullptr;
decltype(fn_is_item_box) fn_is_item_box = nullptr;
decltype(fn_is_pack_item) fn_is_pack_item = nullptr;
decltype(fn_is_use_after_confirm) fn_is_use_after_confirm = nullptr;
decltype(fn_is_use) fn_is_use = nullptr;
decltype(fn_save_is_ok) fn_save_is_ok = nullptr;
decltype(fn_get_bag_size) fn_get_bag_size = nullptr;
decltype(fn_is_empty_bag) fn_is_empty_bag = nullptr;
decltype(fn_get_empty_bag_slot) fn_get_empty_bag_slot = nullptr;
decltype(fn_open_item_box) fn_open_item_box = nullptr;
decltype(fn_process_unpack) fn_process_unpack = nullptr;
decltype(fn_consume_item) fn_consume_item = nullptr;
decltype(fn_is_having_empty_slot) fn_is_having_empty_slot = nullptr;
decltype(fn_inven_find_save_slot) fn_inven_find_save_slot = nullptr;

int tutorial_state() { return 0; }
void tutorial_cancel() {}

int fake_item_rarity(void*) { return 9; }
int fake_item_no_sell(int32_t) { return 0; }
int fake_item_dice(int32_t) { return 0; }
int fake_item_cumulate_count(void*) { return 6; }
bool overflow_result(void*, char*, uint32_t capacity, uint32_t* out_size) {
    *out_size = capacity + 1;
    return false;
}
int fake_can_equip(void*, void*) { return 1; }
int fake_find_equip_slot(void*, void*) { return 2; }
void* fake_get_equip_item(void*, int32_t) { return reinterpret_cast<void*>(0xA); }
int fake_empty_mercenary_slot() { return 1; }
int fake_is_enchant_scroll(int32_t) { return 1; }
int fake_is_mercenary_seal(int32_t) { return 1; }
int fake_is_use(int32_t) { return 1; }
int fake_save_is_ok() { return 1; }
int fake_get_bag_size(int bag) { return bag + 4; }
int fake_is_empty_bag(int) { return 0; }
// 原生 INVEN_FindSaveSlot 返回非 0 表示找到；输出字节按无符号解码。
int g_fake_save_slot_byte = 3;
int fake_find_save_slot(void*, int8_t* out_slot) {
    if (out_slot != nullptr) *out_slot = static_cast<int8_t>(g_fake_save_slot_byte);
    return 1;
}

uintptr_t fn_resolve(const char*, uintptr_t vma) { return vma; }

const void* g_test_extra_readable = nullptr;
size_t g_test_extra_readable_size = 0;

bool game_memory_accessible(const void* address, size_t size, char) {
    if (address == nullptr || size == 0) return false;
    const auto in_range = [&](const auto& storage) {
        const uintptr_t begin = reinterpret_cast<uintptr_t>(storage.data());
        const uintptr_t target = reinterpret_cast<uintptr_t>(address);
        return target >= begin && target - begin <= storage.size() &&
               size <= storage.size() - (target - begin);
    };
    if (in_range(g_inventory_new_item) || in_range(g_inventory_physical_item)) return true;
    if (g_test_extra_readable != nullptr) {
        const uintptr_t begin = reinterpret_cast<uintptr_t>(g_test_extra_readable);
        const uintptr_t target = reinterpret_cast<uintptr_t>(address);
        if (target >= begin && target - begin <= g_test_extra_readable_size &&
            size <= g_test_extra_readable_size - (target - begin)) return true;
    }
    if (!g_move_merge_fake_memory_enabled) return false;
    return in_range(g_move_merge_fake_memory);
}

namespace qol {
namespace {
GameVariant g_test_variant{GameSeries::kOriginal, "test", kCapWarehouse, {}, true};
}

bool game_variant_init() { return true; }
const GameVariant& game_variant() { return g_test_variant; }
bool c18_gem_table_available() { return false; }
const char* game_series_name(GameSeries series) {
    switch (series) {
        case GameSeries::kOriginal: return "original";
        case GameSeries::kOverhaul: return "overhaul";
        case GameSeries::kMonster: return "monster";
        case GameSeries::kC18: return "c18";
        case GameSeries::kC18Q: return "c18q";
        case GameSeries::kFantasy: return "fantasy";
        case GameSeries::kRampage: return "rampage";
        case GameSeries::kUnknown: return "unknown";
    }
    return "unknown";
}
}  // namespace qol

namespace qol::game {
extern int32_t g_test_craft_apply_stuff_result;

bool g_item_class_table_ready = true;

int char_type(const void*) { return 2; }
bool char_faction_deps_ready() { return true; }
bool char_active_group_resolved() { return true; }
bool char_party_index_resolved() { return true; }
bool char_summoner_resolved() { return true; }
bool char_is_active_player_group(void*) { return true; }
bool char_is_party_member(void*) { return true; }
void* char_get_summoner(void*) { return nullptr; }
int char_party_index(const void*) { return ::g_test_char_party_index; }
int char_level(const void*) { return 10; }
bool level_cap_ready() { return true; }
bool level_cap_get(int32_t* out) {
    if (out != nullptr) *out = 105;
    return out != nullptr;
}
bool level_cap_set(int32_t) { return true; }
int char_merc_slot(const void*) { return 0; }
bool char_can_change_equip_resolved() { return true; }
bool char_can_change_equip(const void*) { return true; }
bool char_can_equip(const void*, const void*) { return true; }
bool char_can_equip_resolved() { return true; }
int char_find_equip_slot(const void*, const void*) { return 2; }
bool char_find_equip_slot_resolved() { return true; }
void* char_equipped_item(const void*, int) { return reinterpret_cast<void*>(0xA); }
bool char_equipped_item_resolved() { return true; }
int char_has_empty_mercenary_slot() { return 1; }
bool char_has_empty_mercenary_slot_resolved() { return true; }
bool char_menu_character_resolved() { return true; }
void* char_menu_character() { return reinterpret_cast<void*>(0x2); }
bool char_pool_slot(const void*, int* out) {
    if (out != nullptr) *out = 0;
    return out != nullptr;
}
bool char_read_max_hp(const void*, int32_t* out) {
    if (out != nullptr) *out = 100;
    return out != nullptr;
}
bool char_read_hp(const void*, int32_t* out) {
    if (out != nullptr) *out = 80;
    return out != nullptr;
}
bool char_write_max_hp(void*, int32_t) { return true; }
bool char_write_hp(void*, int32_t) { return true; }
int attr_item_category(const void*) { return 4; }
bool attr_is_jewel_category(int) { return true; }
int attr_ability_level(const void*) { return 3; }
int item_enchant_remaining(const void*) { return g_item_class_table_ready ? 7 : -1; }
int item_socket_filled(const void*) { return g_item_class_table_ready ? 2 : -1; }
int item_socket_total(const void*) { return g_item_class_table_ready ? 5 : -1; }
int item_jewel_value(const void*) { return 321; }
int item_jewel_attribute_type(const void*) { return 17; }
int item_is_enchant_scroll(int) { return 1; }
int item_is_mercenary_seal(int) { return 1; }
int item_is_usable(int) { return 1; }
bool item_class_table_ready() { return g_item_class_table_ready; }
bool item_is_backpack_category(int category) {
    return g_item_class_table_ready && category == 4;
}
int item_use_type(int) { return 0; }
bool attr_call_option_value(int, int, int, void*, int* out_value) {
    *out_value = 3;
    return true;
}
bool attr_call_jewel_value(int, void*, int* out_value) {
    *out_value = 4;
    return true;
}
QolResult attr_c18_jewel_generation_range(const void*, int32_t, int32_t* out_min,
                                          int32_t* out_max) {
    *out_min = 1;
    *out_max = 2;
    return contracts::ok();
}
QolResult attr_item_uses_fixed_option_table(int32_t, int32_t* out_uses) {
    if (out_uses == nullptr) {
        return contracts::error(kQolErrInvalidArgument, "invalid argument", 16);
    }
    *out_uses = 0;
    return contracts::ok();
}
QolResult attr_fixed_option_percent_pair(int32_t, int32_t, int32_t*, int32_t*) {
    return contracts::error(kQolErrNotReady, "not ready", 9);
}
bool attr_insert_value_color(char*, char*, char) { return true; }
bool item_equip_primitives_ready() { return true; }
bool item_is_real_equip_resolved() { return true; }
bool item_equip_level_resolved() { return true; }
bool item_is_real_equip(const void*) { return true; }
int item_equip_level(const void*) { return 12; }
void* item_class_record(uint16_t) { return reinterpret_cast<void*>(0x8); }
bool item_class_no_equip_bit(const void*) { return false; }
int equip_desc_role_type() { return 0; }
int64_t craft_ui_type() { return 1; }
int64_t craft_get_ui_type() { return 1; }
uint8_t craft_panel_state() { return g_craft_panel_state; }
uint32_t craft_mix_type() { return 3; }
int64_t craft_selected_stuff_index() { return 0; }
// F1 夹具：可控「控件存在但槽内无物品」（正常空槽）与「控件缺失」。
int g_craft_empty_stuff_slot = -1;
int g_craft_missing_control_slot = -1;
void* craft_stuff_item(size_t index) {
    if (static_cast<int>(index) == g_craft_empty_stuff_slot) return nullptr;
    return &g_craft_stuff_item_object;
}
void* craft_stuff_slot_control(size_t index) {
    if (static_cast<int>(index) == g_craft_missing_control_slot) return nullptr;
    return index < g_craft_control_objects.size() ? &g_craft_control_objects[index] : nullptr;
}
void* craft_target_slot_control() { return reinterpret_cast<void*>(0x4); }
void* craft_target_slot_item() { return &g_craft_target_item_object; }
void* craft_selected_inven_item() { return &g_craft_selected_inventory_object; }
int64_t craft_selected_recipe_at(int64_t) { return 0; }
uint32_t craft_stuff_slot_count() { return 3; }
int craft_category_held_count(uint16_t) { return 5; }
int craft_character_level() { return 10; }
void craft_write_stuff_need(size_t, uint16_t) {}
void craft_set_stuff_item(size_t index, void* item) {
    if (index < g_craft_set_stuff_items.size()) g_craft_set_stuff_items[index] = item;
}
void craft_set_target_slot_item(void* item) { g_craft_set_target_item = item; }
void craft_set_cost_zero() {}
bool craft_delegate_start_mix(uint32_t) { return true; }
bool craft_delegate_start_mix_with_cost(uint32_t, int64_t) { return true; }
void craft_set_selected_recipe_at(int64_t, int64_t) {}
void craft_init_mixing_state() {}
void craft_reset_stuff_item_control() {}
void craft_refresh_inven_items() {}
int craft_select_first_empty_stuff_slot() { return 1; }
void craft_set_ui_type(int64_t) {}
bool craft_enter_type_view(int64_t) { return true; }
bool craft_set_left_controls_visible(bool) { return true; }
void craft_play_sound(int16_t) {}
void craft_show_text(uint32_t) {}
// 忠实 yesno 夹具：可注入创建失败；成功路径仍由 adapter 保证两个回调非空。
bool g_popup_create_result = true;
void fake_popup_ok() {}
void fake_popup_cancel() {}
bool craft_show_yesno_from_textdata(uint32_t, void*, void*) { return g_popup_create_result; }
void craft_desc_set_off() {}
void* save_slot_struct(int32_t) { return reinterpret_cast<void*>(0x1); }
bool save_slot_exists(const void*) { return true; }
bool save_slot_meta_deps_ready() { return true; }
void save_slots_refresh_if_stale() {}
int save_slot_hero_index(const void*) { return 0; }
void* save_slot_hero(void*) { return reinterpret_cast<void*>(0x5); }
int save_slot_map_id(const void*) { return 1; }
int save_hero_level(const void*) { return 10; }
int save_hero_class(const void*) { return 2; }
std::vector<uint8_t> g_save_load_plain(29, 0);
bool g_save_load_dependencies_ready = true;
bool g_save_load_succeeds = true;
bool g_save_load_returns_buffer_on_failure = false;
int g_save_load_reported_length = -1;
int g_save_load_calls = 0;
int g_save_mem_free_calls = 0;
bool save_load_deps_ready() { return g_save_load_dependencies_ready; }
int save_load_data(int32_t, void** out_buf, int* out_len) {
    ++g_save_load_calls;
    if (out_buf == nullptr || out_len == nullptr) return 0;
    *out_buf = nullptr;
    *out_len = 0;
    if (g_save_load_succeeds || g_save_load_returns_buffer_on_failure) {
        *out_buf = g_save_load_plain.data();
        *out_len = g_save_load_reported_length >= 0
                       ? g_save_load_reported_length
                       : static_cast<int>(g_save_load_plain.size());
    }
    return g_save_load_succeeds ? 1 : 0;
}
void save_mem_free(void* buffer) {
    if (buffer != nullptr) ++g_save_mem_free_calls;
}
const char* save_hub_get_key() { return "test-key"; }
bool save_encrypt_available() { return true; }
int save_encrypt_process2(void*, int, int, const char*) { return 1; }
void save_slots_mark_stale() {}
int save_current_slot() { return -1; }
int save_is_ok() { return 1; }
int world_state() { return 7; }
int world_game_state_gate() { return g_world_game_state_gate; }
bool world_ready() { return true; }
int world_map_record_count() { return 3; }
int world_current_map_id() { return 1; }
const char* world_map_name(int) { return "test-map"; }
int world_active_player_direction() { return 2; }
// character_extras_port 的派生读面在 host 测试里不触碰真实世界状态：返回空/NOT_READY 桩。
void* world_active_player() { return nullptr; }
bool world_read_cooltime_now(int64_t*) { return false; }
bool world_read_potion_tick(int64_t*) { return false; }
bool world_write_potion_tick(int64_t) { return false; }
bool world_create_yesno_ready() { return true; }
bool world_create_yesno(const char*, uint32_t, void*, void*, void*) { return true; }
bool world_money_ready() { return true; }
int64_t world_money() { return 1000; }
bool world_minus_money(int64_t) { return true; }
bool world_map_change_ready() { return true; }
void world_request_map_change(int, int, int, int) {}
bool world_close_popup_process() { return true; }
void world_restore_hud_gate() {}
bool world_show_banner(const char*) { return true; }
uint32_t quest_active_slot_count() { return 1; }
bool quest_active_slot_id(uint32_t, uint16_t* out) {
    if (out != nullptr) *out = 7;
    return out != nullptr;
}
uint16_t quest_total_count() { return 10; }
int32_t quest_state(uint16_t) { return 1; }
bool quest_is_complete(uint16_t) { return true; }
bool quest_set_state(uint16_t, int32_t) { return true; }
int ui_choice_state_id() { return 42; }
bool ui_choice_write_items(const char* const*, uint32_t) { return true; }
bool ui_choice_write_title(const char*) { return true; }
bool ui_choice_write_focus(int32_t) { return true; }
bool ui_choice_push() { return true; }
bool ui_choice_close_popup() { return true; }
bool ui_choice_play_sound(int32_t) { return true; }
bool ui_choice_selected_index(int32_t* out) {
    if (out != nullptr) *out = 0;
    return out != nullptr;
}
bool ui_choice_text_owns(const char* const*, uint32_t) { return true; }
bool ui_choice_refresh_pending(bool* out) {
    if (out != nullptr) *out = false;
    return true;
}
bool ui_choice_save_lcd() { return true; }
bool ui_choice_clear_refresh_flag() { return true; }
bool ui_choice_begin_frame() { return true; }
bool ui_choice_draw() { return true; }
bool ui_choice_end_frame() { return true; }
int64_t frame_count() { return 99; }

#ifndef QOL_HOST_ADAPTER_REAL_INVENTORY
QolResult inventory_item_ref_at(int32_t bag, int32_t slot,
                                contracts::QolInventoryItemRef* out) {
    if (out == nullptr || bag < 0 || bag > 10 || slot < 0 || slot >= 16) {
        return contracts::error(kQolErrInvalidArgument, "invalid argument", 17);
    }
    if (g_inventory_mode == FakeInventoryMode::kNotReady) {
        return contracts::error(kQolErrNotReady, "inventory not ready", 20);
    }
    if (g_inventory_mode == FakeInventoryMode::kEmpty) {
        return contracts::error(kQolErrNotFound, "inventory slot is empty", 24);
    }
    *out = {static_cast<int32_t>(contracts::QolInventoryItemKind::kOriginal), bag, slot, 28, 4,
            g_inventory_item_handle};
    return contracts::ok();
}

QolResult for_each_bag_slot(contracts::QolInventoryBagSlotFn callback, void* ctx) {
    if (callback == nullptr) return contracts::error(kQolErrInvalidArgument, "invalid argument", 17);
    if (g_inventory_mode == FakeInventoryMode::kNotReady) {
        return contracts::error(kQolErrNotReady, "inventory not ready", 20);
    }
    if (g_inventory_mode == FakeInventoryMode::kEmpty) return contracts::ok();
    const contracts::QolInventoryItemRef ref{
        static_cast<int32_t>(contracts::QolInventoryItemKind::kOriginal), 1, 2, 28, 4,
        g_inventory_item_handle};
    (void)callback(&ref, ctx);
    return contracts::ok();
}

QolResult bag_size(int32_t bag, int32_t* out_size) {
    if (out_size == nullptr) return contracts::error(kQolErrInvalidArgument, "invalid argument", 17);
    *out_size = bag + 4;
    return contracts::ok();
}

QolResult is_empty_bag(int32_t, int32_t* out_empty) {
    if (out_empty == nullptr) return contracts::error(kQolErrInvalidArgument, "invalid argument", 17);
    *out_empty = 0;
    return contracts::ok();
}

QolResult find_save_slot(const void* item, int32_t* out_slot) {
    if (item == nullptr || out_slot == nullptr) {
        return contracts::error(kQolErrInvalidArgument, "invalid argument", 17);
    }
    *out_slot = 3;
    return contracts::ok();
}
#endif

}  // namespace qol::game

// T2h-B3#2：本 target 链接 game/read/item_class.cpp，其 debug raw 原语引用全局
// inventory_item_ref_at（与 qol::game 下的 port 版同名不同签名）；本测试不触发该路径，
// stub 仅满足链接。
bool inventory_item_ref_at(int bag, int slot, InventoryItemRef* out) {
    if (out == nullptr || bag < 0 || bag > 10 || slot < 0 || slot >= 16 ||
        g_inventory_mode != FakeInventoryMode::kReady) return false;
    *out = {InventoryItemKind::kOriginal, bag, slot, 28, 4, g_raw_inventory_item};
    return true;
}

void for_each_bag_slot(BagSlotFn callback, void* ctx) {
    if (callback == nullptr || g_inven == nullptr ||
        g_inventory_mode != FakeInventoryMode::kReady) return;
    (void)callback(g_raw_inventory_item, 1, 2, ctx);
}

namespace {

int64_t g_frame = 1;
int g_event_calls = 0;
int g_desc_original_calls = 0;
void* g_desc_original_button = nullptr;

void desc_original_callback(void* button) {
    ++g_desc_original_calls;
    g_desc_original_button = button;
}

void desc_replacement_callback(void*) {}
void desc_replacement_callback_two(void*) {}

int64_t fake_frame_count() { return g_frame; }

void event_handler(void*, const void*) { ++g_event_calls; }

int32_t scheduler_handler(int64_t frame, void* ctx) {
    assert(frame == g_frame);
    ++*static_cast<int*>(ctx);
    return 0;
}

int32_t inventory_callback(const qol::contracts::QolInventoryItemRef* ref, void* ctx) {
    assert(ref != nullptr);
    assert(ref->kind == static_cast<int32_t>(qol::contracts::QolInventoryItemKind::kOriginal));
    assert(ref->category == 28 && ref->count == 6);
    ++*static_cast<int*>(ctx);
    return 0;
}

bool panel_open() { return true; }
void panel_close() {}
bool panel_active() { return true; }
const char* panel_block_reason() { return nullptr; }

int g_find_item_mode = 0;
int g_find_item_category = 28;
int g_find_item_backup_calls = 0;
int g_find_item_item = 0;
qol::contracts::QolItemHandle g_find_item_handle{};

void* fake_find_item_backup(int32_t category) {
    ++g_find_item_backup_calls;
    return g_find_item_mode == 1 && category == g_find_item_category ? &g_find_item_item : nullptr;
}

int fake_find_item_slot(void* item, int8_t* out_slot) {
    if (item != &g_find_item_item || out_slot == nullptr) return 0;
    *out_slot = static_cast<int8_t>((2 << 5) | 7);
    return 1;
}

struct FakeInventoryOptionNode {
    uint16_t index;
    int16_t value;
    uint32_t reserved;
    FakeInventoryOptionNode* next;
};

static_assert(offsetof(FakeInventoryOptionNode, next) == O_NEXT,
              "fake option-node next pointer must match the game layout");

void test_inventory_option_view_completeness(
    const qol::contracts::QolItemPort& port, qol::contracts::QolItemHandle handle,
    std::array<uint8_t, 0x200>& item) {
    std::array<FakeInventoryOptionNode,
               qol::contracts::kQolItemInventoryOptionCapacity + 1> nodes{};
    g_test_extra_readable = nodes.data();
    g_test_extra_readable_size = sizeof(nodes);
    constexpr uint32_t kOptionType = 0;
    const uint32_t lengths[] = {0, 31, 32, 33};
    for (const uint32_t length : lengths) {
        for (uint32_t i = 0; i < length; ++i) {
            nodes[i].index = static_cast<uint16_t>((kOptionType << 13) | (i & 0x7Fu));
            nodes[i].value = static_cast<int16_t>(500 + i);
            nodes[i].next = i + 1 < length ? &nodes[i + 1] : nullptr;
        }
        const auto* head = length == 0 ? nullptr : &nodes[0];
        std::memcpy(item.data() + I_OPTION_LIST, &head, sizeof(head));

        qol::contracts::QolItemInventoryView view{};
        assert(port.read.inventory_item_view(handle, &view).ok == kQolOk);
        const uint32_t expected_count = std::min(
            length, qol::contracts::kQolItemInventoryOptionCapacity);
        assert(view.native_option_count == expected_count);
        assert((view.fields & qol::contracts::kQolItemInventoryHasOptionCompleteness) != 0);
        const bool truncated =
            (view.fields & qol::contracts::kQolItemInventoryOptionsTruncated) != 0;
        assert(truncated == (length > qol::contracts::kQolItemInventoryOptionCapacity));
        if (expected_count != 0) {
            assert(view.native_options[0].id == 0);
            assert(view.native_options[0].type == static_cast<int32_t>(kOptionType));
            assert(view.native_options[0].value == 500);
            const uint32_t last = expected_count - 1;
            assert(view.native_options[last].id == static_cast<int32_t>(last & 0x7Fu));
            assert(view.native_options[last].type == static_cast<int32_t>(kOptionType));
            assert(view.native_options[last].value == 500 + static_cast<int32_t>(last));
        }
        assert(view.jewel_option_count == 0);
        assert(view.enchant_option_count == 0);
        assert((view.fields & qol::contracts::kQolItemInventoryHasNativeOptions) != 0);
        assert((view.fields & qol::contracts::kQolItemInventoryHasJewelOptions) != 0);
        assert((view.fields & qol::contracts::kQolItemInventoryHasEnchantOptions) == 0);
    }

    // 混合 type：原生/宝石/附魔列表分别按 type 投影。
    constexpr uint32_t kMixedLength = 4;
    constexpr int32_t kMixedTypes[kMixedLength] = {0, 1, 2, 0};
    for (uint32_t i = 0; i < kMixedLength; ++i) {
        nodes[i].index = static_cast<uint16_t>((kMixedTypes[i] << 13) | (i & 0x7Fu));
        nodes[i].value = static_cast<int16_t>(600 + i);
        nodes[i].next = i + 1 < kMixedLength ? &nodes[i + 1] : nullptr;
    }
    const auto* mixed_head = &nodes[0];
    std::memcpy(item.data() + I_OPTION_LIST, &mixed_head, sizeof(mixed_head));
    qol::contracts::QolItemInventoryView mixed_view{};
    assert(port.read.inventory_item_view(handle, &mixed_view).ok == kQolOk);
    assert(mixed_view.native_option_count == 2);
    assert(mixed_view.native_options[0].type == 0 && mixed_view.native_options[0].id == 0 &&
           mixed_view.native_options[0].value == 600);
    assert(mixed_view.native_options[1].type == 0 && mixed_view.native_options[1].id == 3 &&
           mixed_view.native_options[1].value == 603);
    assert(mixed_view.jewel_option_count == 1);
    assert(mixed_view.jewel_options[0].type == 1 && mixed_view.jewel_options[0].id == 1 &&
           mixed_view.jewel_options[0].value == 601);
    assert(mixed_view.enchant_option_count == 1);
    assert(mixed_view.enchant_options[0].type == 2 && mixed_view.enchant_options[0].id == 2 &&
           mixed_view.enchant_options[0].value == 602);
    assert((mixed_view.fields & qol::contracts::kQolItemInventoryHasNativeOptions) != 0);
    assert((mixed_view.fields & qol::contracts::kQolItemInventoryHasJewelOptions) != 0);
    assert((mixed_view.fields & qol::contracts::kQolItemInventoryHasEnchantOptions) != 0);
    for (uint32_t i = 0; i < mixed_view.native_option_count; ++i) {
        assert(mixed_view.native_options[i].type == 0);
    }
    for (uint32_t i = 0; i < mixed_view.jewel_option_count; ++i) {
        assert(mixed_view.jewel_options[i].type == 1);
    }
    const FakeInventoryOptionNode* empty = nullptr;
    std::memcpy(item.data() + I_OPTION_LIST, &empty, sizeof(empty));
    g_test_extra_readable = nullptr;
    g_test_extra_readable_size = 0;
}

void test_ui_result_snapshot_retry_does_not_repeat_write() {
    qol::game::game_host_mark_main_thread();
    const auto& port = qol::game::ui_write_port();
    char out[512]{};
    uint32_t out_size = 0;
    const int writes_before = g_host_ui_step_calls;
    g_host_ui_not_ready_reads = 1;
    QolResult result = port.read.step(900, 0, qol::contracts::kQolUiWritePanelOpen, "inventory",
                                      out, sizeof(out), &out_size);
    assert(result.code == kQolErrNotReady && out_size == 0);
    assert(g_host_ui_step_calls == writes_before + 1);

    g_host_ui_snapshot = "{\"screen\":\"world\",\"version\":2}";
    result = port.read.step(900, 1, qol::contracts::kQolUiWritePanelOpen, "inventory", out,
                            sizeof(out), &out_size);
    assert(qol::contracts::succeeded(result));
    assert(std::string(out, out_size) ==
           "{\"ok\":true,\"state\":{\"screen\":\"world\",\"version\":2}}");
    assert(g_host_ui_step_calls == writes_before + 1);

    g_host_ui_not_ready_reads = 1;
    result = port.read.step(901, 0, qol::contracts::kQolUiWritePanelOpen, "inventory", out,
                            sizeof(out), &out_size);
    assert(result.code == kQolErrNotReady);
    assert(qol::contracts::succeeded(port.read.cancel_pending(901)));
    assert(g_host_ui_cancel_calls == 1);
}

void test_extension_bag_write_result_channels() {
    const auto& port = qol::game::extension_bag_write_port();
    int item = 0;
    int32_t game_result = -1;

    fn_inven_move_item = &fake_move_item;
    g_move_item_calls = 0;
    g_move_item_return = 0;
    QolResult adapter_result = port.inventory.move_item(&item, 1, 0, 0, &game_result);
    assert(qol::contracts::succeeded(adapter_result));
    assert(game_result == 0 && g_move_item_calls == 1);

    g_move_item_return = -7;
    game_result = 0;
    adapter_result = port.inventory.move_item(&item, 2, 1, 3, &game_result);
    assert(qol::contracts::succeeded(adapter_result));
    assert(game_result == -7 && g_move_item_calls == 2);

    fn_inven_move_item = nullptr;
    game_result = 42;
    adapter_result = port.inventory.move_item(&item, 1, 0, 0, &game_result);
    assert(adapter_result.code == kQolErrNotReady);
    assert(game_result == 42 && g_move_item_calls == 2);

    fn_inven_move_item = &fake_move_item;
    adapter_result = port.inventory.move_item(nullptr, 1, 0, 0, &game_result);
    assert(adapter_result.code == kQolErrInvalidArgument);
    assert(game_result == 42 && g_move_item_calls == 2);
    fn_inven_move_item = nullptr;
}

void test_desc_hook_v2(const qol::contracts::QolHostSdk& sdk) {
    using namespace qol::contracts;
    const QolDescHookApi* api = desc_hook_v2_if_available(&sdk);
    assert(api != nullptr);

    int button = 0;
    int data = 0;
    int other_button = 0;
    int other_data = 0;
    void* original = reinterpret_cast<void*>(&desc_original_callback);
    void* execute_proc = original;
    void* other_execute_proc = original;
    qol::game::test_desc_hook_set_target(&button, &data, &execute_proc, original);
    qol::game::test_desc_hook_set_other_identity(&other_button, &other_data, &other_execute_proc);

    QolDescButtonTarget target{};
    assert(api->resolve(0, nullptr).code == kQolErrInvalidArgument);
    assert(api->resolve(11, &target).code == kQolErrInvalidArgument);
    assert(api->resolve(0, &target).ok == kQolOk);
    assert(target.button == &button && target.data == &data &&
           target.execute_slot == &execute_proc && target.original_proc == original);

    uint64_t id = 0;
    assert(api->bind(0, nullptr, &desc_replacement_callback, &id).code == kQolErrInvalidArgument);
    assert(api->bind(0, &target, nullptr, &id).code == kQolErrInvalidArgument);
    assert(api->bind(0, &target, &desc_replacement_callback, nullptr).code ==
           kQolErrInvalidArgument);
    assert(api->bind(11, &target, &desc_replacement_callback, &id).code ==
           kQolErrInvalidArgument);
    assert(api->bind(0, &target, &desc_replacement_callback, &id).ok == kQolOk);
    assert(id != 0 && execute_proc == reinterpret_cast<void*>(&desc_replacement_callback));

    QolDescButtonTarget current{};
    int32_t matches = -1;
    assert(api->validate(id, &button, &current, &matches).ok == kQolOk);
    assert(matches == 1 && current.button == &button && current.data == &data &&
           current.execute_slot == &execute_proc && current.original_proc == original);
    assert(api->validate(id, nullptr, &current, &matches).code == kQolErrInvalidArgument);
    assert(api->validate(id, &button, nullptr, nullptr).code == kQolErrInvalidArgument);
    assert(api->validate(0, &button, &current, &matches).code == kQolErrInvalidArgument);

    assert(api->validate(id, &other_button, &current, &matches).ok == kQolOk);
    assert(matches == 0 && current.button == &other_button && current.data == &other_data &&
           current.execute_slot == &other_execute_proc && current.original_proc == original);
    int32_t original_match = 0;
    assert(api->original_matches(id, "test.desc.button", &original_match).ok == kQolOk);
    assert(original_match == 1);
    assert(api->original_matches(id, nullptr, &original_match).code == kQolErrInvalidArgument);
    const int original_calls_before = g_desc_original_calls;
    assert(api->call_original(id, &button).ok == kQolOk);
    assert(g_desc_original_calls == original_calls_before + 1 && g_desc_original_button == &button);
    assert(api->call_original(id, nullptr).code == kQolErrInvalidArgument);

    QolDescButtonTarget alias_target{};
    uint64_t alias_id = 0;
    assert(api->resolve(1, &alias_target).ok == kQolOk);
    assert(alias_target.execute_slot == target.execute_slot);
    assert(api->bind(1, &alias_target, &desc_replacement_callback_two, &alias_id).code ==
           kQolErrConflict);
    assert(alias_id == 0 && execute_proc == reinterpret_cast<void*>(&desc_replacement_callback));

    assert(api->unbind(id).ok == kQolOk);
    assert(execute_proc == original);
    assert(api->unbind(id).code == kQolErrNotFound);
    QolDescButtonTarget tampered = target;
    tampered.button = &other_button;
    uint64_t rejected_id = 99;
    assert(api->bind(0, &tampered, &desc_replacement_callback, &rejected_id).code ==
           kQolErrConflict);
    assert(rejected_id == 0 && execute_proc == original);
    assert(api->unbind(0).code == kQolErrInvalidArgument);
}

std::string g_seam_log;
QolResult seam_log_write(int32_t, int32_t, const char*, const char* message,
                         uint32_t message_len) {
    if (message != nullptr) g_seam_log.append(message, message_len);
    g_seam_log.push_back('\n');
    return qol::contracts::ok();
}

}  // namespace

// ITEMPOOL 用量读取：用假 g_base 映射变量槽与整池，验证占用位统计与失败语义。
void test_item_pool_usage_fake_pool() {
    const uintptr_t saved_base = g_base;
    const uintptr_t saved_readable = reinterpret_cast<uintptr_t>(g_test_extra_readable);
    const size_t saved_readable_size = g_test_extra_readable_size;

    // 变量槽与池放在同一块假映射内（测试 stub 的可读区只有一个）。
    constexpr size_t kPoolOffset = ITEMPOOL_POOL_VAR_VMA + 0x1000;
    constexpr size_t kPoolBytes = static_cast<size_t>(ITEMPOOL_CAPACITY) * ITEMPOOL_OBJECT_STRIDE;
    std::vector<uint8_t> image(kPoolOffset + kPoolBytes, 0);
    uint8_t* pool = image.data() + kPoolOffset;
    *reinterpret_cast<void**>(image.data() + ITEMPOOL_POOL_VAR_VMA) = pool;
    g_base = reinterpret_cast<uintptr_t>(image.data());
    g_test_extra_readable = image.data();
    g_test_extra_readable_size = image.size();

    for (size_t i = 0; i < 3; ++i) {
        pool[i * ITEMPOOL_OBJECT_STRIDE + ITEMPOOL_USED_FLAG_OFFSET] = 1;
    }
    // 相邻字节的非 bit0 位不得计入占用。
    pool[3 * ITEMPOOL_OBJECT_STRIDE + ITEMPOOL_USED_FLAG_OFFSET] = 0xfe;
    uint32_t used = 0;
    uint32_t capacity = 0;
    assert(qol::game::item_pool_usage(&used, &capacity));
    assert(used == 3 && capacity == ITEMPOOL_CAPACITY);

    // 池变量为空：失败且输出归零，调用方按“未知”处理。
    *reinterpret_cast<void**>(image.data() + ITEMPOOL_POOL_VAR_VMA) = nullptr;
    used = 7;
    capacity = 7;
    assert(!qol::game::item_pool_usage(&used, &capacity));
    assert(used == 0 && capacity == 0);
    assert(!qol::game::item_pool_usage(nullptr, &capacity));

    g_base = saved_base;
    g_test_extra_readable = reinterpret_cast<const void*>(saved_readable);
    g_test_extra_readable_size = saved_readable_size;
}

int main() {
    test_item_pool_usage_fake_pool();
    const auto set_u16_le = [](size_t offset, uint16_t value) {
        qol::game::g_save_load_plain[offset] = static_cast<uint8_t>(value & 0xffu);
        qol::game::g_save_load_plain[offset + 1] = static_cast<uint8_t>(value >> 8);
    };
    const auto set_u64_le = [](size_t offset, uint64_t value) {
        for (size_t i = 0; i < sizeof(value); ++i) {
            qol::game::g_save_load_plain[offset + i] =
                static_cast<uint8_t>(value >> (i * 8));
        }
    };
    qol::game::g_save_load_plain.assign(29, 0);
    set_u16_le(8, 0);  // block0 = 8 + u16(plain + 8)
    set_u64_le(8 + 0x05, 0x0123456789abcdefULL);
    set_u64_le(8 + 0x0d, 0xfedcba9876543210ULL);

    // 声明式资源按名解析必须先登记到 game/access/symbols 的 hook 入口表：漏登记会让
    // entry-hook 资源静默返回 0，fail-closed 插件整体安装失败（依赖它的 settings 被 blocked）。
    {
        std::vector<uint8_t> fake_game(F_TUTORIAL_DESCRIPTION_VMA + 16, 0);
        const uintptr_t saved_base = g_base;
        g_base = reinterpret_cast<uintptr_t>(fake_game.data());
        assert(qol::game::resolve_hook_entry("F_SCENE_DRAW_POPUP_SC_CHOICE_VMA", nullptr) ==
               g_base + 0x14a6d8);
        assert(qol::game::resolve_hook_entry("F_TUTORIAL_DESCRIPTION_VMA", nullptr) ==
               g_base + F_TUTORIAL_DESCRIPTION_VMA);

        qol::contracts::QolHostSdk seam_sdk{};
        seam_sdk.log.write = &seam_log_write;
        qol::game::qol_seam_bind_host_sdk(&seam_sdk);
        g_seam_log.clear();
        assert(qol::game::resolve_hook_entry("F_NOT_REGISTERED_VMA", nullptr) == 0);
        assert(g_seam_log.find("reason=not registered in game/access/symbols") !=
               std::string::npos);
        qol::game::qol_seam_bind_host_sdk(nullptr);
        g_base = saved_base;
    }
    // 符号注册表（X-macro）必须把新面板 getter 映射到正确的 libgame 导出名；
    // 名字错/漏登记会让 fn_resolve 永久回退 VMA，换版本即漂移。
    {
        bool hit_rate_mapped = false;
        bool evasion_mapped = false;
        bool damage_reduce_mapped = false;
#define SYM(macro_name, symbol_name)                                                   \
    do {                                                                               \
        const char* test_macro = #macro_name;                                          \
        if (std::strcmp(test_macro, "F_CHAR_GET_HIT_RATE_1000_VMA") == 0) {            \
            assert(std::strcmp(#symbol_name, "CHAR_GetHitRate1000") == 0);             \
            hit_rate_mapped = true;                                                    \
        } else if (std::strcmp(test_macro, "F_CHAR_GET_NORMAL_EVASION_RATE_1000_VMA") == 0) { \
            assert(std::strcmp(#symbol_name, "CHAR_GetNormalEvasionRate1000") == 0);   \
            evasion_mapped = true;                                                     \
        } else if (std::strcmp(test_macro, "F_CHAR_GET_DISPLAY_DAMAGE_REDUCE_RATE_VMA") == 0) { \
            assert(std::strcmp(#symbol_name, "CHAR_GetDisplayDamageReduceRate") == 0); \
            damage_reduce_mapped = true;                                               \
        }                                                                              \
    } while (false);
#include "game/symbols/symbol_registry.h"
#undef SYM
        assert(hit_rate_mapped && evasion_mapped && damage_reduce_mapped);
    }
    test_ui_result_snapshot_retry_does_not_repeat_write();
    test_extension_bag_write_result_channels();
    fn_get_rarity = &fake_item_rarity;
    fn_item_is_no_sell = &fake_item_no_sell;
    fn_is_dice = &fake_item_dice;
    fn_get_cumulate_count = &fake_item_cumulate_count;
    fn_can_equip = &fake_can_equip;
    fn_find_equip_slot = &fake_find_equip_slot;
    fn_get_equip_item = &fake_get_equip_item;
    fn_mercenary_is_empty_manager_slot = &fake_empty_mercenary_slot;
    fn_is_enchant_scroll = &fake_is_enchant_scroll;
    fn_is_mercenary_seal = &fake_is_mercenary_seal;
    fn_is_use = &fake_is_use;
    fn_save_is_ok = &fake_save_is_ok;
    fn_get_bag_size = &fake_get_bag_size;
    fn_is_empty_bag = &fake_is_empty_bag;
    fn_inven_find_save_slot = &fake_find_save_slot;
    qol::infra::command_queue_reset_for_test();
    const qol::infra::CommandTicket overflow_ticket = qol::infra::post(
        qol::infra::Command{"host_adapter_overflow", nullptr, nullptr, false,
                            &overflow_result});
    assert(overflow_ticket != 0 && qol::infra::drain() == 1);
    assert(qol::infra::ticket_state(overflow_ticket) == qol::infra::CommandState::kFailed);
    assert(qol::infra::ticket_result_overflowed(overflow_ticket));
    qol::infra::command_queue_reset_for_test();
    const qol::contracts::QolHostSdk& sdk = qol::host::g_host_sdk;
    assert(sdk.abi.size == sizeof(qol::contracts::QolHostSdk));
    assert(sdk.abi.major == qol::contracts::kHostSdkMajor);
    assert(sdk.abi.minor == 32);
    assert(qol::contracts::kHostSdkMinor == 32);
    assert(sdk.desc_hook_v2 != nullptr);
    assert(sdk.desc_hook_v2->struct_size == sizeof(qol::contracts::QolDescHookApi));
    assert(qol::contracts::desc_hook_v2_if_available(&sdk) == sdk.desc_hook_v2);
    assert(sdk.runtime_effects != nullptr);
    assert(sdk.security != nullptr);
    assert(qol::contracts::module_health_if_available(&sdk) == sdk.module_health);
    assert(sdk.module_health->struct_size == sizeof(qol::contracts::QolHostModuleHealthFactsApi));
    assert(sdk.module_health->read != nullptr);
    assert(sdk.module_version != nullptr);
    static_assert(offsetof(qol::contracts::QolHostSdk, snapshot_create) ==
                      offsetof(qol::contracts::QolHostSdk, item_handle) +
                          sizeof(qol::contracts::QolItemHandleApi),
                  "snapshot fields must be tail extensions");
    constexpr std::size_t kLegacyKnownSize =
        offsetof(qol::contracts::QolHostSdk, snapshot_create);
    constexpr std::size_t kSnapshotApiEnd =
        offsetof(qol::contracts::QolHostSdk, snapshot_release) +
        sizeof(sdk.snapshot_release);
    assert(kLegacyKnownSize < kSnapshotApiEnd);
    assert(sdk.abi.size >= kSnapshotApiEnd);
    assert(sdk.ui == nullptr);
    assert(sdk.config.get_bool != nullptr);
    assert(sdk.scheduler.add != nullptr);
    assert(sdk.events.subscribe != nullptr);
    assert(sdk.hooks.intercept_blocks != nullptr);
    assert(sdk.store.read_container != nullptr);
    assert(sdk.store.import_container != nullptr);
    assert(sdk.store.delete_slot != nullptr);
    assert(sdk.store.register_participant != nullptr);
    assert(sdk.store.save_game != nullptr);
    assert(sdk.item_handle.register_item != nullptr);
    assert(sdk.item_handle.lookup_item != nullptr);
    static_assert(sizeof(qol::contracts::QolItemHandleApi) == sizeof(void*) * 6,
                  "plugin handle API must not expose object resolution");
    assert(sdk.item_handle.invalidate_item != nullptr);
    assert(sdk.item_handle.rebind_item != nullptr);
    assert(sdk.item_handle.begin_invalidation != nullptr);
    assert(sdk.item_handle.finish_invalidation != nullptr);
    assert(sdk.snapshot_create != nullptr);
    assert(sdk.snapshot_destroy != nullptr);
    assert(sdk.snapshot_publish != nullptr);
    assert(sdk.snapshot_acquire != nullptr);
    assert(sdk.snapshot_release != nullptr);
    const uint32_t snapshot_source[] = {0x12345678u, 0xABCDEF01u};
    qol::contracts::QolSnapshotHandle snapshot = sdk.snapshot_create(sizeof(snapshot_source));
    assert(snapshot != nullptr);
    const void* snapshot_data = reinterpret_cast<const void*>(0x1);
    uint32_t snapshot_size = 99;
    qol::contracts::QolSnapshotToken snapshot_token = reinterpret_cast<void*>(0x2);
    assert(!sdk.snapshot_acquire(snapshot, &snapshot_data, &snapshot_size, &snapshot_token));
    assert(snapshot_data == reinterpret_cast<const void*>(0x1));
    assert(snapshot_size == 99);
    assert(snapshot_token == reinterpret_cast<void*>(0x2));
    assert(!sdk.snapshot_publish(snapshot, snapshot_source, sizeof(snapshot_source) - 1));
    assert(sdk.snapshot_publish(snapshot, snapshot_source, sizeof(snapshot_source)));
    assert(sdk.snapshot_acquire(snapshot, &snapshot_data, &snapshot_size, &snapshot_token));
    assert(snapshot_size == sizeof(snapshot_source));
    assert(std::memcmp(snapshot_data, snapshot_source, sizeof(snapshot_source)) == 0);
    sdk.snapshot_destroy(snapshot);
    assert(std::memcmp(snapshot_data, snapshot_source, sizeof(snapshot_source)) == 0);
    sdk.snapshot_release(snapshot_token);
    assert(sdk.desc_button.bind != nullptr);
    assert(sdk.desc_button.unbind != nullptr);
    assert(sdk.desc_button.current_proc != nullptr);
    assert(sdk.desc_button.original_matches != nullptr);
    assert(sdk.desc_button.call_original != nullptr);
    void* desc_original = nullptr;
    assert(sdk.desc_button.bind(11, nullptr, &desc_original).code == kQolErrInvalidArgument);
    assert(sdk.desc_button.unbind(11).code == kQolErrInvalidArgument);
    assert(sdk.desc_button.current_proc(0, nullptr).code == kQolErrInvalidArgument);
    assert(sdk.desc_button.original_matches(nullptr, "symbol", nullptr).code ==
           kQolErrInvalidArgument);
    assert(sdk.desc_button.call_original(nullptr, nullptr).code == kQolErrInvalidArgument);
    test_desc_hook_v2(sdk);

    static_assert(sizeof(qol::contracts::QolStoreApi) == sizeof(void*) * 9,
                  "store ABI member count changed");

    uint32_t container_size = 0;
    assert(sdk.store.read_container(0, nullptr, 0, &container_size).code == kQolErrNotReady);
    assert(sdk.store.read_container(-1, nullptr, 0, &container_size).code ==
           kQolErrInvalidArgument);
    assert(sdk.store.read_container(0, nullptr, 0, nullptr).code == kQolErrInvalidArgument);
    assert(sdk.store.import_container(0, nullptr, 1).code == kQolErrInvalidArgument);
    assert(sdk.store.delete_slot(-1).code == kQolErrInvalidArgument);
    assert(sdk.store.register_participant(nullptr).code == kQolErrInvalidArgument);
    assert(sdk.store.save_game().code == kQolErrNotReady);

    qol::infra::store::init(".");
    assert(sdk.store.delete_slot(0).ok == kQolOk);
    assert(sdk.store.delete_slot(1).ok == kQolOk);

    const uint8_t section_data[] = {0x11, 0x22, 0x33, 0x44};
    assert(sdk.store.write(0, "adapter", 1, section_data, sizeof(section_data)).ok == kQolOk);

    uint8_t tiny_container[1] = {};
    container_size = 0;
    assert(sdk.store.read_container(0, tiny_container, sizeof(tiny_container), &container_size).code ==
           kQolErrInvalidArgument);
    assert(container_size > sizeof(tiny_container));

    std::vector<uint8_t> container(container_size);
    assert(sdk.store.read_container(0, container.data(), static_cast<uint32_t>(container.size()),
                                    &container_size)
               .ok == kQolOk);
    assert(container_size == container.size());
    assert(sdk.store.import_container(1, container.data(), container_size).ok == kQolOk);

    uint8_t section_out[sizeof(section_data)] = {};
    qol::contracts::QolStoreBuffer section_buffer{section_out, 0, sizeof(section_out)};
    uint16_t section_version = 0;
    assert(sdk.store.read(1, "adapter", &section_buffer, &section_version).ok == kQolOk);
    assert(section_version == 1 && section_buffer.size == sizeof(section_data));
    assert(std::equal(std::begin(section_data), std::end(section_data), section_out));
    assert(sdk.store.delete_slot(1).ok == kQolOk);
    assert(sdk.store.read(1, "adapter", &section_buffer, &section_version).code == kQolErrNotFound);

    {
        using namespace qol::contracts;
        int identity = 0, stranger = 0;
        assert(qol::host::owner_register(&identity));
        assert(qol::host::owner_register(&stranger));
        assert(qol::host::owner_bind_store(&identity, "module-saves"));
        QolOwnerToken owner = 0, unauthorized = 0;
        uint64_t generation = 0;
        assert(qol::host::owner_identity_api().query(&identity, &owner, &generation).ok == kQolOk);
        assert(qol::host::owner_identity_api().query(&stranger, &unauthorized, &generation).ok == kQolOk);
        const auto& backend = *sdk.owner_store;
        assert(backend.remove_section(owner, 0, "module.save.journal").code == kQolErrBlocked);
        const QolStoreSection journal{"module.save.journal", 2, section_data, sizeof(section_data)};
        const QolOwnerStoreCandidate candidate{sizeof(QolOwnerStoreCandidate),0,nullptr,0,nullptr,&journal};
        QolOwnerStoreReservation reservation{};
        reservation.size = sizeof(reservation);
        assert(backend.reserve(unauthorized,0,&candidate,1,&reservation).code == kQolErrBlocked);
        assert(backend.reserve(owner,0,&candidate,1,&reservation).ok == kQolOk);
        assert(backend.write_section(owner,0,"other",1,nullptr,0).code == kQolErrBusy);
        assert(backend.reset_slot(owner,0).code == kQolErrBusy);
        assert(backend.ensure_slot(owner,0).code == kQolErrBusy);
        assert(backend.replace_sections(owner,0,nullptr,0,nullptr,0).code == kQolErrBusy);
        uint64_t read_size = 0;
        assert(backend.read_section(owner,0,"adapter",section_out,sizeof(section_out),&read_size,&section_version).ok == kQolOk);
        auto bad=reservation; ++bad.generation;
        assert(backend.replace_reserved(owner,0,&bad,&journal,1,nullptr,0).code == kQolErrBusy);
        bad=reservation; bad.owner=unauthorized;
        assert(backend.replace_reserved(owner,0,&bad,&journal,1,nullptr,0).code == kQolErrInvalidArgument);
        bad=reservation; bad.slot=1;
        assert(backend.replace_reserved(owner,0,&bad,&journal,1,nullptr,0).code == kQolErrInvalidArgument);
        const auto unreferenced=reservation;
        assert(backend.set_referenced(owner,0,&reservation,1).ok == kQolOk);
        assert(reservation.generation==unreferenced.generation && reservation.revision>unreferenced.revision);
        assert(backend.release(owner,unreferenced).code == kQolErrBusy);
        bad=unreferenced;
        assert(backend.set_referenced(owner,0,&bad,0).code == kQolErrBusy);
        assert(backend.write_reserved(owner,0,&reservation,journal.name,journal.version,journal.data,journal.size).ok == kQolOk);
        const auto prepared=reservation;
        assert(backend.write_reserved(owner,0,&reservation,journal.name,journal.version,journal.data,journal.size).ok == kQolOk);
        assert(backend.release(owner,prepared).code == kQolErrBusy);
        bad=reservation; bad.retain=0;
        assert(backend.write_reserved(owner,0,&bad,journal.name,journal.version,journal.data,journal.size).ok == kQolOk);
        assert(bad.retain==1);
        reservation=bad;
        const auto before_rebound=reservation;
        qol::host::owner_suspend(&identity);
        assert(sdk.owner_verify_token(owner).code == kQolErrBlocked);
        assert(sdk.store.write(0,"other",1,nullptr,0).code == kQolErrBusy);
        assert(qol::host::owner_resume(&identity));
        assert(qol::host::owner_identity_api().query(&identity,&owner,&generation).ok == kQolOk);
        QolOwnerStoreSlotState inspected{}; inspected.size=sizeof(inspected);
        assert(backend.inspect_slot(owner,0,&inspected).ok == kQolOk);
        reservation=inspected.reservation;
        assert(reservation.owner==owner && reservation.retain==1);
        assert(reservation.generation==before_rebound.generation && reservation.revision>before_rebound.revision);
        bad=before_rebound; bad.owner=owner;
        assert(backend.release(owner,bad).code == kQolErrBusy);
        assert(backend.set_referenced(owner,0,&bad,0).code == kQolErrBusy);
        assert(backend.remove_reserved(owner,0,&reservation,"module.save.journal").ok == kQolOk);
        assert(backend.release(owner,reservation).ok == kQolOk);
        assert(backend.release(owner,reservation).code == kQolErrNotFound);
        assert(backend.write_reserved(owner,0,&reservation,"a",1,nullptr,0).code == kQolErrBusy);
        assert(backend.write_section(owner,0,"a",1,nullptr,0).ok == kQolOk);
        // prepared IO 失败且无在途引用，释放预约，不阻塞后续请求。
        reservation.size=sizeof(reservation);
        assert(backend.reserve(owner,0,&candidate,1,&reservation).ok == kQolOk);
        assert(::mkdir("saves/slot-0.qol-save.tmp",0755)==0);
        assert(backend.write_reserved(owner,0,&reservation,journal.name,2,journal.data,journal.size).code == kQolErrInternal);
        assert(::rmdir("saves/slot-0.qol-save.tmp")==0);
        assert(backend.write_section(owner,0,"a",1,nullptr,0).ok == kQolOk);
    }

    {
        using namespace qol::contracts;
        static int save_identity=0, backup_identity=0, stranger_identity=0;
        assert(qol::host::owner_register(&save_identity));
        assert(qol::host::owner_register(&backup_identity));
        assert(qol::host::owner_register(&stranger_identity));
        assert(qol::host::owner_bind_store(&save_identity,"module-saves"));
        assert(qol::host::owner_bind_slot_operation(&save_identity));
        assert(qol::host::owner_bind_slot_operation(&backup_identity));
        QolOwnerToken save=0, backup=0, stranger=0; uint64_t generation=0;
        auto& identities=qol::host::owner_identity_api();
        assert(identities.query(&save_identity,&save,&generation).ok==kQolOk);
        assert(identities.query(&backup_identity,&backup,&generation).ok==kQolOk);
        assert(identities.query(&stranger_identity,&stranger,&generation).ok==kQolOk);
        const auto& api=*sdk.slot_operation;
        QolSlotOperationLease lease{}; lease.size=sizeof(lease);
        assert(api.acquire(api.host_ctx,stranger,1,&lease).code==kQolErrBlocked);
        assert(api.acquire(api.host_ctx,save,1,&lease).ok==kQolOk);
        QolSlotOperationLease other{}; other.size=sizeof(other);
        assert(api.acquire(api.host_ctx,save,1,&other).code==kQolErrBusy);
        assert(sdk.store.write(0,"other",1,nullptr,0).code==kQolErrBusy);
        assert(sdk.store.import_container(0,nullptr,0).code==kQolErrBusy);
        assert(sdk.store.delete_slot(0).code==kQolErrBusy);
        assert(sdk.owner_store->ensure_in_operation(save,&lease,0).ok==kQolOk);
        QolStoreSection section{"operation.data",1,section_data,sizeof(section_data)};
        QolOwnerStoreCandidate candidate{sizeof(candidate),1,&section,0,nullptr,nullptr};
        QolOwnerStoreReservation reservation{}; reservation.size=sizeof(reservation);
        assert(sdk.owner_store->reserve_in_operation(save,&lease,0,&candidate,1,&reservation).ok==kQolOk);
        assert(reservation.operation==lease.id);
        assert(api.release(api.host_ctx,save,&lease).code==kQolErrBusy);
        assert(api.refresh(api.host_ctx,backup,lease.id,&other).code==kQolErrBlocked);
        assert(api.set_referenced(api.host_ctx,save,&lease,1).ok==kQolOk);
        qol::host::owner_suspend(&save_identity);
        assert(sdk.store.write(0,"other",1,nullptr,0).code==kQolErrBusy);
        assert(qol::host::owner_resume(&save_identity));
        assert(identities.query(&save_identity,&save,&generation).ok==kQolOk);
        assert(api.refresh(api.host_ctx,save,lease.id,&other).ok==kQolOk);
        QolOwnerStoreSlotState state{}; state.size=sizeof(state);
        assert(sdk.owner_store->inspect_slot(save,0,&state).ok==kQolOk);
        assert(state.reservation.owner==save && state.reservation.operation==other.id);
        assert(sdk.owner_store->release(save,state.reservation).ok==kQolOk);
        assert(api.release(api.host_ctx,save,&other).ok==kQolOk);
        assert(api.acquire(api.host_ctx,backup,1,&lease).ok==kQolOk);
        assert(sdk.owner_store->ensure_in_operation(backup,&lease,0).code==kQolErrBlocked);
        assert(api.set_referenced(api.host_ctx,backup,&lease,1).ok==kQolOk);
        std::vector<uint8_t> original(4096); uint32_t count=0;
        assert(sdk.store.read_container(0,original.data(),original.size(),&count).ok==kQolOk);
        QolSlotOperationApply apply{sizeof(apply),99};
        assert(::mkdir("saves/slot-0.qol-save.last-good.tmp",0755)==0);
        assert(api.import_container(api.host_ctx,backup,&lease,0,original.data(),count,&apply).code==kQolErrInternal);
        assert(apply.apply==static_cast<uint32_t>(QolSlotOperationApplyState::kPrimaryApplied));
        assert(::rmdir("saves/slot-0.qol-save.last-good.tmp")==0);
        assert(api.import_container(api.host_ctx,backup,&lease,0,original.data(),count,&apply).ok==kQolOk);
        assert(apply.apply==static_cast<uint32_t>(QolSlotOperationApplyState::kFullyApplied));
        qol::host::owner_suspend(&backup_identity);
        assert(qol::host::owner_resume(&backup_identity));
        assert(identities.query(&backup_identity,&backup,&generation).ok==kQolOk);
        assert(api.refresh(api.host_ctx,backup,lease.id,&other).ok==kQolOk);
        // delete_container 与 import 同走 lease 校验：mask 外与跨 owner 凭据拒绝。
        assert(api.delete_container(api.host_ctx,backup,&other,1).code==kQolErrInvalidArgument);
        assert(api.delete_container(api.host_ctx,save,&other,0).code==kQolErrInvalidArgument);
        assert(api.delete_container(api.host_ctx,backup,&other,0).ok==kQolOk);
        assert(api.release(api.host_ctx,backup,&other).ok==kQolOk);
    }

    int32_t value = 0;
    assert(sdk.config.set_bool("adapter.test", 1).code == kQolErrUnsupported);
    assert(sdk.config.get_bool("adapter.test", 0, &value).ok == kQolOk);
    assert(value == 0);

    uint64_t subscription = 0;
    assert(sdk.events.subscribe(1, &event_handler, nullptr, &subscription).ok == kQolOk);
    assert(subscription != 0);
    assert(qol::infra::publish(1, nullptr) == 1);
    assert(g_event_calls == 1);
    assert(sdk.events.unsubscribe(subscription).ok == kQolOk);

    static int capability = 7;
    assert(qol::infra::register_capability(
               qol::infra::CapabilityProvision{"adapter.capability", QolVersion{1, 0},
                                                &capability}));
    const void* iface = nullptr;
    assert(sdk.capabilities.require("adapter.capability", QolVersionRange{1, 0}, &iface).ok ==
           kQolOk);
    assert(iface == &capability);
    uint64_t lease = 0;
    assert(sdk.capabilities.lease_enter("adapter.capability", QolVersionRange{1, 0}, &lease).ok ==
           kQolOk);
    assert(sdk.capabilities.lease_leave(lease).ok == kQolOk);
    assert(qol::infra::unregister_capability("adapter.capability"));

    qol::infra::runtime_init(qol::infra::Clock{&fake_frame_count});
    int scheduler_calls = 0;
    uint64_t task = 0;
    assert(sdk.scheduler.add(0, &scheduler_handler, &scheduler_calls, 1, 1, &task).ok == kQolOk);
    qol::infra::scheduler_dispatch(qol::infra::FramePoint::kRenderPre);
    assert(scheduler_calls == 1);
    assert(sdk.scheduler.remove(task).ok != kQolOk);

    assert(sdk.text_scope.push(static_cast<int32_t>(qol::infra::TextScope::kCharacterPanel)).ok ==
           kQolOk);
    assert(qol::infra::active_text_scope() == qol::infra::TextScope::kCharacterPanel);
    assert(sdk.text_scope.pop().ok == kQolOk);
    assert(qol::infra::active_text_scope() == qol::infra::TextScope::kNone);

    static const qol::contracts::PanelProviderSpec provider{
        "adapter.panel", "adapter.test", &panel_open, &panel_close, &panel_active,
        &panel_block_reason};
    assert(sdk.panels.register_provider(&provider).ok == kQolOk);
    int32_t active = 0;
    assert(sdk.panels.open("adapter.panel").ok == kQolOk);
    assert(sdk.panels.active("adapter.panel", &active).ok == kQolOk);
    assert(active == 1);
    assert(sdk.panels.close("adapter.panel").ok == kQolOk);
    assert(sdk.panels.unregister_owner("adapter.test").ok == kQolOk);

    const qol::contracts::QolGameHost& game = qol::host::g_game_host;
    const auto& character_port_api = qol::game::character_port();
    const auto& character_extras_api = qol::game::character_extras_port();
    const auto& item_port_api = qol::game::item_port();
    const auto& item_extras_api = qol::game::item_extras_port();
    const auto& inventory_extras_api = qol::game::inventory_extras_port();
    const auto& world_port_api = qol::game::world_port();
    const auto& save_port_api = qol::game::save_port();
    const auto& save_call_port_api = qol::game::save_call_port();
    const auto& craft_port_api = qol::game::craft_port();
    const auto& choice = qol::game::choice_port();
    assert(game.abi.size == sizeof(qol::contracts::QolGameHost));
    assert(game.abi.major == 2);
    assert(game.target.query_variant != nullptr);
    qol::contracts::QolTargetVariant variant{};
    assert(game.target.query_variant(&variant).ok == kQolOk);
    assert(variant.id == static_cast<uint32_t>(qol::GameSeries::kOriginal));
    assert(variant.capabilities == qol::kCapWarehouse);
    assert(game.abi.minor == qol::contracts::kGameHostMinor);
    assert(qol::contracts::kGameHostMajor == 2 && qol::contracts::kGameHostMinor == 16);
    // 人物属性面板/总览使用的只读面：主属性、面板派生 getter 与属性读取全部就绪。
    assert(game.character_read.attr != nullptr);
    assert(game.character_read.physical_defense_calculate != nullptr);
    assert(game.character_read.main_stat != nullptr);
    assert(game.character_read.normal_damage != nullptr);
    assert(game.character_read.normal_magic_damage != nullptr);
    assert(game.character_read.hit_rate_1000 != nullptr);
    assert(game.character_read.evasion_rate_1000 != nullptr);
    assert(game.character_read.display_damage_reduce_rate != nullptr);
    assert(game.character_read.group_skill_learned != nullptr);
    assert(game.item_pool.usage != nullptr);
    assert(game.drop_pickup.reap_stale_event != nullptr);
    assert(game.attr_range_c18.jewel_generation_range != nullptr);
    static_assert(std::is_standard_layout<qol::contracts::QolReadOnlyApi>::value,
                  "read-only face must remain standard layout");
    static_assert(offsetof(qol::contracts::QolGameHost, read_only) ==
                      offsetof(qol::contracts::QolGameHost, item_count) +
                          sizeof(qol::contracts::QolItemCountApi),
                  "read-only face must follow item-count face");
    qol::host::game_host_mark_main_thread();
    assert(game.thread.is_main_thread() == 1);
    assert(game.item_abi.find_item_wrapper != nullptr);
    assert(game.item_abi.bind_find_item_backup != nullptr);
    assert(game.item_abi.original_find_item_slot != nullptr);
    assert(game.item_abi.item_identity_at != nullptr);
    assert(game.item_abi.native_item_at != nullptr);
    assert(game.item_abi.native_item_for_handle != nullptr);
    assert(game.item_abi.bind_find_item_backup(&fake_find_item_backup).ok == kQolOk);
    g_find_item_handle = qol::game::register_item(
        &g_find_item_item, qol::contracts::kQolItemHandleOwnerProvider);
    assert(g_find_item_handle.slot != 0 && g_find_item_handle.generation != 0);
    assert(item_port_api.read.quote != nullptr);
    qol::contracts::QolSaleQuote quote{};
    assert(item_port_api.read.quote(g_find_item_handle, qol::contracts::kDetailSell,
                                   &quote).ok == kQolOk);
    assert(quote.struct_size == sizeof(quote));
    assert(quote.unit_price == 10 && quote.count == 99 && quote.price == 990);
    g_find_item_mode = 1;
    g_find_item_backup_calls = 0;
    assert(game.item_abi.find_item_wrapper(g_find_item_category) == &g_find_item_item);
    assert(g_find_item_backup_calls == 1);
    g_find_item_mode = 0;
    assert(game.item_abi.find_item_wrapper(g_find_item_category) == nullptr);
    assert(g_find_item_backup_calls == 2);
    game.item_abi.begin_original_only();
    assert(game.item_abi.find_item_wrapper(g_find_item_category) == nullptr);
    assert(g_find_item_backup_calls == 3);
    game.item_abi.end_original_only();
    fn_inven_find_item_slot = &fake_find_item_slot;
    int32_t found_bag = -1;
    int32_t found_slot = -1;
    assert(game.item_abi.original_find_item_slot(g_find_item_handle, &found_bag,
                                                  &found_slot).ok == kQolOk);
    assert(found_bag == 2 && found_slot == 7);
    qol::contracts::QolItemHandle slot_identity{};
    g_raw_inventory_item = g_inventory_physical_item.data();
    assert(game.item_abi.item_identity_at(1, 2, &slot_identity).ok == kQolOk);
    assert(slot_identity.slot != 0 && slot_identity.generation != 0);
    void* native_item = nullptr;
    assert(game.item_abi.native_item_for_handle(slot_identity, &native_item).ok == kQolOk);
    assert(native_item == g_inventory_physical_item.data());
    g_raw_inventory_item = reinterpret_cast<void*>(0x9);
    fn_inven_find_item_slot = nullptr;
    int handle_item = 0;
    qol::contracts::QolItemHandle injected_handle{};
    assert(sdk.item_handle.register_item(
               &handle_item, qol::contracts::kQolItemHandleOwnerGame,
               &injected_handle) == qol::contracts::kQolItemHandleStatusOk);
    uint32_t registered_provider = UINT32_MAX;
    qol::contracts::QolItemHandle looked_up{};
    assert(sdk.item_handle.lookup_item(&handle_item, &looked_up, &registered_provider) ==
           qol::contracts::kQolItemHandleStatusOk);
    assert(looked_up.slot == injected_handle.slot &&
           registered_provider == qol::contracts::kQolItemHandleOwnerGame);
    assert(sdk.item_handle.rebind_item(
               &handle_item, qol::contracts::kQolItemHandleOwnerProvider) ==
           qol::contracts::kQolItemHandleStatusOk);
    qol::contracts::QolItemHandle removal_checkpoint{};
    assert(sdk.item_handle.begin_invalidation(
               &handle_item, qol::contracts::kQolItemHandleOwnerAny,
               &removal_checkpoint) == qol::contracts::kQolItemHandleStatusOk);
    assert(sdk.item_handle.finish_invalidation(
               removal_checkpoint, 0) == qol::contracts::kQolItemHandleStatusOk);
    assert(sdk.item_handle.begin_invalidation(
               &handle_item, qol::contracts::kQolItemHandleOwnerAny,
               &removal_checkpoint) == qol::contracts::kQolItemHandleStatusOk);
    assert(sdk.item_handle.finish_invalidation(
               removal_checkpoint, 1) == qol::contracts::kQolItemHandleStatusOk);
    assert(game.thread.frame_count() == 99);
    const auto& extension_bag_write = qol::game::extension_bag_write_port();
    assert(extension_bag_write.inventory.save_item_on_empty != nullptr);
    assert(extension_bag_write.inventory.serialize_item != nullptr);
    assert(extension_bag_write.inventory.load_item != nullptr);
    assert(extension_bag_write.equipment.equip_from_inventory != nullptr);
    assert(extension_bag_write.equipment.add_money != nullptr);
    assert(extension_bag_write.ui.refresh_item_area != nullptr);
    int32_t write_result = 0;
    assert(extension_bag_write.inventory.save_item_on_empty(nullptr, 0, &write_result).code ==
           kQolErrInvalidArgument);
    assert(extension_bag_write.equipment.add_money(-1, &write_result).code ==
           kQolErrInvalidArgument);
    void* created_item = nullptr;
    assert(extension_bag_write.inventory.create_item(-1, 0, 0, 0, &created_item).code ==
           kQolErrInvalidArgument);
    assert(game.character_write.max_hp != nullptr);
    assert(game.inventory_write.create_item != nullptr);
    assert(game.world_action.request_map_change != nullptr);
    assert(game.character_write.max_hp(nullptr, 1).code == kQolErrInvalidArgument);
    assert(game.inventory_write.remove_item(qol::contracts::kInvalidItemHandle).code ==
           kQolErrInvalidArgument);
    assert(game.world_action.minus_money(-1).code == kQolErrInvalidArgument);

    // 窄 move_merge port：typed source 校验 + 主线程纪律 + 参数边界；失败不得调用底层。
    const auto& move_merge = qol::game::move_merge_port();
    assert(move_merge.abi_version.major == qol::contracts::kQolMoveMergePortVersion.major &&
           move_merge.abi_version.minor == qol::contracts::kQolMoveMergePortVersion.minor);
    assert(move_merge.move_item != nullptr);
    assert(move_merge.current_bag != nullptr);
    assert(move_merge.validate_native_item != nullptr);
    const uintptr_t saved_base = g_base;
    g_base = reinterpret_cast<uintptr_t>(g_move_merge_fake_memory.data());
    auto* fake_current_bag = reinterpret_cast<uint8_t*>(
        g_move_merge_fake_memory.data() + G_UIEQUIP_CUR_BAG_VMA);
    auto* fake_panel_control = reinterpret_cast<void**>(
        g_move_merge_fake_memory.data() + G_UIEQUIP_PANEL_CTRL_VMA);
    *fake_current_bag = 4;
    *fake_panel_control = g_move_merge_fake_memory.data();
    g_move_merge_fake_memory_enabled = true;
    int32_t queried_bag = -1;
    assert(move_merge.current_bag(&queried_bag).ok == kQolOk && queried_bag == 4);
    assert(move_merge.current_bag(nullptr).code == kQolErrInvalidArgument);
    queried_bag = 23;
    g_move_merge_fake_memory_enabled = false;
    assert(move_merge.current_bag(&queried_bag).code == kQolErrNotReady);
    assert(queried_bag == 23);
    g_move_merge_fake_memory_enabled = true;
    *fake_current_bag = 18;
    assert(move_merge.current_bag(&queried_bag).code == kQolErrInvalidArgument);
    assert(queried_bag == 23);
    *fake_current_bag = 2;
    int32_t wrong_thread_bag = 29;
    QolResult wrong_thread_result{};
    std::thread current_bag_worker([&] {
        wrong_thread_result = move_merge.current_bag(&wrong_thread_bag);
    });
    current_bag_worker.join();
    assert(wrong_thread_result.code == kQolErrBlocked && wrong_thread_bag == 29);
    g_move_merge_fake_memory_enabled = false;
    g_base = saved_base;
    fn_inven_move_item = &fake_move_item;
    g_move_item_return = 1;
    int32_t move_result = -1;
    int move_game_item = 0;
    qol::contracts::QolItemHandle move_game_handle{};
    assert(qol::game::register_item(&move_game_item, qol::contracts::kQolItemHandleOwnerGame,
                                    nullptr).slot != 0);
    move_game_handle = qol::game::lookup_item(&move_game_item);
    assert(move_game_handle.slot != 0);
    assert(move_merge.validate_native_item(move_game_handle).ok == kQolOk);
    assert(move_merge.validate_native_item(g_find_item_handle).code != kQolOk);
    qol::contracts::QolItemHandle stale_move_handle{
        move_game_handle.slot, move_game_handle.generation + 1};
    assert(move_merge.validate_native_item(stale_move_handle).code != kQolOk);
    QolResult wrong_thread_native_result{};
    std::thread native_validation_worker([&] {
        wrong_thread_native_result = move_merge.validate_native_item(move_game_handle);
    });
    native_validation_worker.join();
    assert(wrong_thread_native_result.code == kQolErrBlocked);
    g_move_item_calls = 0;
    assert(move_merge.move_item(move_game_handle, 2, 1, 3, &move_result).ok == kQolOk);
    assert(g_move_item_calls == 1 && g_move_item_source == &move_game_item);
    assert(g_move_item_count == 2 && g_move_item_bag == 1 && g_move_item_slot == 3);
    assert(move_result == 1);
    // 底层真实失败（0=失败）也必须原样保留。
    g_move_item_return = 0;
    move_result = -1;
    g_move_item_calls = 0;
    assert(move_merge.move_item(move_game_handle, 1, 0, 0, &move_result).ok == kQolOk);
    assert(g_move_item_calls == 1 && move_result == 0);
    g_move_item_return = 1;
    // 参数校验失败：count<=0 / out 空 / 越界 bag/slot，均不调用 native。
    g_move_item_calls = 0;
    assert(move_merge.move_item(move_game_handle, 0, 1, 3, &move_result).ok != kQolOk);
    assert(move_merge.move_item(move_game_handle, 1, 1, 3, nullptr).ok != kQolOk);
    assert(move_merge.move_item(move_game_handle, 1, -1, 3, &move_result).ok != kQolOk);
    assert(move_merge.move_item(move_game_handle, 1, 18, 3, &move_result).ok != kQolOk);
    assert(move_merge.move_item(move_game_handle, 1, 1, -1, &move_result).ok != kQolOk);
    assert(move_merge.move_item(move_game_handle, 1, 1, 16, &move_result).ok != kQolOk);
    assert(g_move_item_calls == 0);
    // 坏 handle（generation 错）/未登记 handle：fail-closed 且不调用 native。
    g_move_item_calls = 0;
    qol::contracts::QolItemHandle wrong_generation{move_game_handle.slot,
                                                   move_game_handle.generation + 1};
    assert(move_merge.move_item(wrong_generation, 1, 0, 0, &move_result).ok != kQolOk);
    assert(move_merge.move_item(qol::contracts::kInvalidItemHandle, 1, 0, 0, &move_result).ok !=
           kQolOk);
    assert(g_move_item_calls == 0);
    // foreign provider handle：拒绝且不调用 native（EB item 不注册为游戏 owner）。
    assert(move_merge.move_item(g_find_item_handle, 1, 0, 0, &move_result).ok != kQolOk);
    assert(g_move_item_calls == 0);
    // 底层符号未就绪：not ready，且不写 out_result。
    fn_inven_move_item = nullptr;
    int32_t missing_result = 7;
    assert(move_merge.move_item(move_game_handle, 1, 0, 0, &missing_result).ok != kQolOk);
    assert(g_move_item_calls == 0 && missing_result == 7);
    assert(qol::game::invalidate_item(&move_game_item) == true);
    int32_t character_type = -1;
    assert(character_port_api.read.type(reinterpret_cast<void*>(0x1), &character_type).ok == kQolOk);
    assert(character_type == 2);
    int32_t party_member = 0;
    assert(character_extras_api.read.is_party_member(reinterpret_cast<void*>(0x1), &party_member).ok ==
           kQolOk);
    assert(party_member == 1);
    int32_t max_hp = 0;
    assert(character_extras_api.read.max_hp(reinterpret_cast<void*>(0x1), &max_hp).ok == kQolOk);
    assert(max_hp == 100);
    int32_t item_level = 0;
    assert(game.read_only.item.equip_level(reinterpret_cast<void*>(0x1), &item_level).ok == kQolOk);
    assert(item_level == 12);
    int32_t map_count = 0;
    assert(world_port_api.read.map_record_count(&map_count).ok == kQolOk);
    assert(map_count == 3);
    const char* map_name = nullptr;
    assert(world_port_api.read.map_name(1, &map_name).ok == kQolOk);
    assert(map_name != nullptr);
    int32_t hero_level = 0;
    assert(save_port_api.read.hero_level(0, &hero_level).ok == kQolOk);
    assert(hero_level == 10);
    const auto& quest = qol::game::quest_port();
    uint32_t quest_count = 0;
    assert(quest.read.active_slot_count(&quest_count).ok == kQolOk);
    assert(quest_count == 1);
    uint16_t active_quest_storage = 0x1234;
    g_active_quest = &active_quest_storage;
    int32_t active_quest_id = -1;
    assert(quest.read.active_quest_id(&active_quest_id).ok == kQolOk);
    assert(active_quest_id == 0x1234);
    g_active_quest = nullptr;
    assert(quest.read.active_quest_id(&active_quest_id).ok == kQolOk);
    assert(active_quest_id == -1);
    assert(quest.write.set_state(7, 2).ok == kQolOk);
    int32_t choice_state = -1;
    assert(choice.read.state_id(&choice_state).ok == kQolOk);
    assert(choice_state == 42);
    assert(choice.read.state_id != nullptr);
    assert(choice.read.selected_index != nullptr);
    assert(choice.read.text_owns != nullptr);
    assert(choice.write.write_items != nullptr);
    assert(choice.write.write_title != nullptr);
    assert(choice.write.write_focus != nullptr);
    assert(choice.write.push != nullptr);
    assert(choice.write.close_popup != nullptr);
    assert(choice.write.play_sound != nullptr);
    assert(character_port_api.read.type(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 2);
    assert(character_port_api.read.is_active_player_group(reinterpret_cast<void*>(0x1), &value).ok ==
           kQolOk);
    assert(value == 1);
    assert(character_extras_api.read.party_index(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 0);
    g_test_char_party_index = -1;
    assert(character_extras_api.read.party_index(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == -1);
    g_test_char_party_index = 0;
    assert(character_extras_api.read.is_party_member(reinterpret_cast<void*>(0x1), &value).ok ==
           kQolOk);
    assert(value == 1);
    void* pointer_value = nullptr;
    assert(character_extras_api.read.summoner(reinterpret_cast<void*>(0x1), &pointer_value).ok ==
           kQolOk);
    assert(character_extras_api.read.level(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 10);
    assert(character_extras_api.read.merc_slot(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(character_extras_api.read.can_change_equip(reinterpret_cast<void*>(0x1), &value).ok ==
           kQolOk);
    assert(value == 1);
    assert(character_extras_api.read.menu_character(&pointer_value).ok == kQolOk);
    assert(pointer_value == reinterpret_cast<void*>(0x2));
    assert(character_extras_api.read.pool_slot(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(character_extras_api.read.max_hp(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 100);
    assert(character_extras_api.read.hp(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 80);
    assert(character_extras_api.read.can_equip(reinterpret_cast<void*>(0x1),
                                              reinterpret_cast<void*>(0x2), &value)
               .ok == kQolOk);
    assert(value == 1);
    assert(character_extras_api.read.find_equip_slot(reinterpret_cast<void*>(0x1),
                                                    reinterpret_cast<void*>(0x2), &value)
               .ok == kQolOk);
    assert(value == 2);
    assert(character_extras_api.read.equipped_item(reinterpret_cast<void*>(0x1), 2,
                                                  &pointer_value)
               .ok == kQolOk);
    assert(pointer_value == reinterpret_cast<void*>(0xA));
    assert(character_extras_api.read.has_empty_mercenary_slot(&value).ok == kQolOk);
    assert(value == 1);

    g_inventory_item_handle = qol::game::register_item(
        reinterpret_cast<void*>(0x9), qol::contracts::kQolItemHandleOwnerGame);
    assert(g_inventory_item_handle.slot != 0 && g_inventory_item_handle.generation != 0);
    const auto provider_material = qol::game::register_item(
        reinterpret_cast<void*>(0xA), qol::contracts::kQolItemHandleOwnerProvider);
    assert(provider_material.slot != 0 && provider_material.generation != 0);
    qol::game::g_test_craft_apply_stuff_result = 2;
    int32_t apply_allowed = -1;
    assert(character_extras_api.read.can_apply_stuff_items(
               g_inventory_item_handle, provider_material, &apply_allowed).ok == kQolOk);
    assert(apply_allowed == 2);
    qol::game::g_test_craft_apply_stuff_result = -1;
    apply_allowed = 123;
    assert(character_extras_api.read.can_apply_stuff_items(
               g_inventory_item_handle, provider_material, &apply_allowed).code == kQolErrNotReady);
    assert(apply_allowed == 123);
    assert(character_extras_api.read.can_apply_stuff_items(
               qol::contracts::kInvalidItemHandle, provider_material, &apply_allowed).code != kQolOk);
    assert(apply_allowed == 123);
    qol::game::g_test_craft_apply_stuff_result = 2;
    assert(item_port_api.read.category(g_inventory_item_handle, &value).ok == kQolOk);
    assert(value == 4);
    qol::contracts::QolItemType item_type = qol::contracts::QolItemType::kUnknown;
    assert(item_port_api.read.item_type(g_inventory_item_handle, &item_type).ok == kQolOk);
    assert(item_type == qol::contracts::QolItemType::kBackpack);
    assert(item_extras_api.read.ability_level(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 3);
    assert(game.read_only.item.rarity(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(game.read_only.item.equip_level(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 12);
    assert(item_port_api.read.is_no_sell(4, &value).ok == kQolOk);
    assert(game.read_only.item.is_dice(4, &value).ok == kQolOk);
    assert(item_port_api.read.cumulate_count(g_inventory_item_handle, &value).ok == kQolOk);
    // Host 常驻 item_count facade：用带类别表的假 g_base 驱动真实 S2 codec 与模式策略。
    static std::array<uint8_t, 23 * 16> g_fake_class_table{};
    static uint8_t* g_fake_class_table_slot = nullptr;
    static uint8_t g_fake_class_stride = 23;
    static std::array<uint8_t, 0x40> g_count_item{};
    const uintptr_t saved_count_base = g_base;
    g_base = reinterpret_cast<uintptr_t>(g_move_merge_fake_memory.data());
    // Production follows the GOT pointer slot once more to reach ITEMCLASSBASE data.
    g_fake_class_table_slot = g_fake_class_table.data();
    *reinterpret_cast<void**>(g_move_merge_fake_memory.data() + G_ITEMCLASS_DATA_GOT_VMA) =
        &g_fake_class_table_slot;
    *reinterpret_cast<uint8_t**>(g_move_merge_fake_memory.data() + G_ITEMCLASS_SIZE_GOT_VMA) =
        &g_fake_class_stride;
    g_fake_class_table[12 * 23 + 6] = 1;  // category 12 = count-encoded
    *reinterpret_cast<uint16_t*>(g_count_item.data() + I_TYPE) = static_cast<uint16_t>(12 << 6);
    // S2 a=2、b=44 → canonical 300。
    *reinterpret_cast<uint32_t*>(g_count_item.data() + I_COUNT) = (2u << 22) | (44u << 25);
    const qol::contracts::QolItemHandle count_handle = qol::game::register_item(
        g_count_item.data(), qol::contracts::kQolItemHandleOwnerGame);
    assert(count_handle.slot != 0 && count_handle.generation != 0);

    qol::game::item_count_set_extended_mode(qol::game::ItemCountExtendedMode::kOff);
    value = -1;
    assert(item_port_api.read.cumulate_count(count_handle, &value).ok == kQolOk);
    assert(value == 6);  // 关闭态：原版 getter
    value = -1;
    assert(item_port_api.read.effective_cumulate_count(count_handle, &value).ok == kQolOk);
    assert(value == 44);  // 关闭态：b 段视图 clamp 99
    qol::contracts::QolItemCountEncoding queried_encoding =
        qol::contracts::QolItemCountEncoding::kUnknown;
    assert(item_port_api.read.count_encoding(count_handle, &queried_encoding).ok == kQolOk);
    assert(queried_encoding == qol::contracts::QolItemCountEncoding::kEncoded);
    uint32_t count_limit = 0;
    assert(item_port_api.read.count_limit(count_handle, &count_limit).ok == kQolOk);
    assert(count_limit == 99);

    qol::game::item_count_set_extended_mode(qol::game::ItemCountExtendedMode::kApplied);
    value = -1;
    assert(item_port_api.read.cumulate_count(count_handle, &value).ok == kQolOk);
    assert(value == 300);  // 应用态：canonical 128a+b
    value = -1;
    assert(item_port_api.read.effective_cumulate_count(count_handle, &value).ok == kQolOk);
    assert(value == 300);
    assert(item_port_api.read.count_limit(count_handle, &count_limit).ok == kQolOk);
    assert(count_limit == 999);

    // NotReady = 请求已开但资源组未落地：读侧 NotReady，unmask 后的视图仍按关闭态上限。
    qol::game::item_count_set_extended_mode(qol::game::ItemCountExtendedMode::kNotReady);
    value = -1;
    assert(item_port_api.read.effective_cumulate_count(count_handle, &value).code ==
           kQolErrNotReady);
    assert(item_port_api.read.count_limit(count_handle, &count_limit).ok == kQolOk);
    assert(count_limit == 99);
    count_limit = 777;
    assert(item_port_api.read.count_limit(qol::contracts::kInvalidItemHandle, &count_limit).code !=
           kQolOk);
    assert(count_limit == 777);
    qol::game::item_count_set_extended_mode(qol::game::ItemCountExtendedMode::kOff);
    g_base = saved_count_base;
    assert(game.read_only.item.class_no_equip_bit(4, &value).ok == kQolOk);
    assert(game.read_only.item.equip_desc_role_type(&value).ok == kQolOk);
    assert(game.read_only.item.enchant_remaining(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 7);
    assert(game.read_only.item.socket_filled(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 2);
    assert(game.read_only.item.socket_total(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 5);
    assert(game.read_only.item.is_backpack_category(4, &value).ok == kQolOk && value == 1);
    assert(game.read_only.item.jewel_value(reinterpret_cast<void*>(0x1), &value).ok == kQolOk);
    assert(value == 321);
    assert(game.read_only.item.jewel_attribute_type(reinterpret_cast<void*>(0x1), &value).ok ==
           kQolOk);
    assert(value == 17);
    assert(game.read_only.item.is_enchant_scroll(4, &value).ok == kQolOk && value == 1);
    assert(game.read_only.item.is_mercenary_seal(4, &value).ok == kQolOk && value == 1);
    assert(game.read_only.item.is_usable(4, &value).ok == kQolOk && value == 1);
    assert(game.read_only.item.jewel_value(nullptr, &value).code == kQolErrInvalidArgument);
    assert(game.read_only.item.is_backpack_category(0x400, &value).code ==
           kQolErrInvalidArgument);
    assert(game.read_only.item.enchant_remaining(nullptr, &value).code == kQolErrInvalidArgument);
    qol::game::g_item_class_table_ready = false;
    assert(game.read_only.item.enchant_remaining(reinterpret_cast<void*>(0x1), &value).code ==
           kQolErrNotReady);
    assert(game.read_only.item.is_backpack_category(4, &value).code == kQolErrNotReady);
    qol::game::g_item_class_table_ready = true;

    assert(world_port_api.read.state(&value).ok == kQolOk && value == 7);
    assert(world_port_api.read.map_record_count(&value).ok == kQolOk && value == 3);
    assert(world_port_api.read.current_map_id(&value).ok == kQolOk && value == 1);
    assert(world_port_api.read.map_name(1, &map_name).ok == kQolOk);
    assert(world_port_api.read.active_player_direction(&value).ok == kQolOk && value == 2);
    assert(world_port_api.read.game_state_gate(&value).ok == kQolOk && value == 1);

    uint32_t u32_value = 0;
    int64_t i64_value = 0;
    const void* previous_raw_inventory = g_raw_inventory_item;
    g_inventory_mode = FakeInventoryMode::kReady;
    g_inven = reinterpret_cast<void*>(1);
    g_raw_inventory_item = &g_craft_selected_inventory_object;
    const qol::contracts::QolItemHandle craft_material_handle = qol::game::register_item(
        &g_craft_stuff_item_object, qol::contracts::kQolItemHandleOwnerProvider);
    const qol::contracts::QolItemHandle craft_target_handle = qol::game::register_item(
        &g_craft_target_item_object, qol::contracts::kQolItemHandleOwnerGame);
    assert(craft_material_handle.slot != 0 && craft_target_handle.slot != 0);
    assert(craft_port_api.read.ui_type(&u32_value).ok == kQolOk && u32_value == 1);
    assert(craft_port_api.read.panel_state(&value).ok == kQolOk && value == 1);
    assert(craft_port_api.read.mix_type(&u32_value).ok == kQolOk && u32_value == 3);
    assert(craft_port_api.read.selected_stuff_index(&i64_value).ok == kQolOk && i64_value == 0);
    qol::contracts::QolItemHandle craft_handle{};
    assert(craft_port_api.read.selected_stuff_item(&craft_handle).ok == kQolOk);
    assert(craft_handle.slot == craft_material_handle.slot &&
           craft_handle.generation == craft_material_handle.generation);
    assert(craft_port_api.read.stuff_item(0, &craft_handle).ok == kQolOk);
    assert(craft_handle.slot == craft_material_handle.slot &&
           craft_handle.generation == craft_material_handle.generation);
    int32_t craft_wrong_thread_code = kQolOk;
    std::thread craft_wrong_thread([&] {
        qol::contracts::QolItemHandle thread_handle{};
        craft_wrong_thread_code = craft_port_api.read.stuff_item(0, &thread_handle).code;
    });
    craft_wrong_thread.join();
    assert(craft_wrong_thread_code == kQolErrBlocked);
    assert(craft_port_api.read.category_held_count(4, &value).ok == kQolOk && value == 5);
    assert(craft_port_api.read.character_level(&value).ok == kQolOk && value == 10);
    assert(craft_port_api.read_only.get_ui_type(&u32_value).ok == kQolOk && u32_value == 1);
    assert(craft_port_api.read_only.stuff_slot_available(0, &value).ok == kQolOk && value == 1);
    assert(craft_port_api.read_only.target_slot_item(&craft_handle).ok == kQolOk);
    assert(craft_handle.slot == craft_target_handle.slot &&
           craft_handle.generation == craft_target_handle.generation);
    assert(craft_port_api.read_only.selected_inventory_item(&craft_handle).ok == kQolOk);
    assert(craft_handle.slot != 0 && craft_handle.generation != 0);
    uint32_t owner = qol::contracts::kQolItemHandleOwnerAny;
    const auto selected_inventory_handle = qol::game::lookup_item(
        &g_craft_selected_inventory_object, &owner);
    assert(selected_inventory_handle.slot == craft_handle.slot &&
           selected_inventory_handle.generation == craft_handle.generation &&
           owner == qol::contracts::kQolItemHandleOwnerGame);

    fn_control_item_set_item = &fake_control_item_set_item;
    fn_itempool_free = &fake_craft_free_item;
    const auto& craft_ui_write = qol::game::craft_ui_write_port();
    assert(craft_ui_write.set_target_slot_item(craft_material_handle).ok == kQolOk);
    assert(g_craft_set_target_item == &g_craft_stuff_item_object);
    assert(craft_ui_write.set_target_slot_item({0xFFFFFFFEu, 1}).code == kQolErrNotFound);
    assert(g_craft_set_target_item == &g_craft_stuff_item_object);
    assert(craft_ui_write.set_target_slot_item(qol::contracts::kInvalidItemHandle).ok == kQolOk);
    assert(g_craft_set_target_item == nullptr);
    const auto& custom_recipe_write = qol::game::custom_recipe_write_port();
    assert(custom_recipe_write.set_stuff_item(0, craft_material_handle).ok == kQolOk);
    assert(g_craft_set_stuff_items[0] == &g_craft_stuff_item_object);
    assert(custom_recipe_write.set_stuff_item(0, {0xFFFFFFFEu, 1}).code == kQolErrNotFound);
    assert(g_craft_set_stuff_items[0] == &g_craft_stuff_item_object);
    assert(custom_recipe_write.set_stuff_item(0, qol::contracts::kInvalidItemHandle).ok == kQolOk);
    assert(g_craft_set_stuff_items[0] == nullptr);

    // yesno 契约（真实 adapter）：任一回调为空 → InvalidArgument（弹窗不会创建）；
    // 两个有效回调 → 交给 UI 端口；底层创建失败 → NotReady（调用方据此提示并作废确认）。
    assert(craft_ui_write.show_yesno_from_text(0x12, nullptr, &qol::game::fake_popup_cancel).code ==
           kQolErrInvalidArgument);
    assert(craft_ui_write.show_yesno_from_text(0x12, &qol::game::fake_popup_ok, nullptr).code ==
           kQolErrInvalidArgument);
    assert(craft_ui_write.show_yesno_from_text(0x12, nullptr, nullptr).code ==
           kQolErrInvalidArgument);
    assert(craft_ui_write.show_yesno_from_text(0x12, &qol::game::fake_popup_ok, &qol::game::fake_popup_cancel).ok ==
           kQolOk);
    qol::game::g_popup_create_result = false;
    assert(craft_ui_write.show_yesno_from_text(0x12, &qol::game::fake_popup_ok, &qol::game::fake_popup_cancel).code ==
           kQolErrNotReady);
    qol::game::g_popup_create_result = true;
    assert(qol::game::lookup_item(&g_craft_stuff_item_object).slot == craft_material_handle.slot);

    int32_t craft_control_slot = -1;
    assert(qol::game::craft_stuff_slot_index(&g_craft_control_objects[1],
                                              &craft_control_slot).ok ==
           kQolOk && craft_control_slot == 1);
    g_craft_panel_state = 0;
    assert(qol::game::craft_stuff_slot_index(&g_craft_control_objects[1],
                                              &craft_control_slot).code ==
           kQolErrNotFound);
    assert(item_port_api.read.category(selected_inventory_handle, &value).ok == kQolOk &&
           value == 4);
    g_craft_panel_state = 1;

    g_move_merge_fake_memory_enabled = true;
    fn_item_create_perfect_item = &fake_craft_create_perfect_item;
    fn_inven_save_item = &fake_craft_save_item;
    fn_itempool_free = &fake_craft_free_item;
    uint32_t* product_count = reinterpret_cast<uint32_t*>(g_move_merge_fake_memory.data() + 0x100 + I_COUNT);
    uint8_t* product_socket = g_move_merge_fake_memory.data() + 0x100 + I_SOCKET;
    uint16_t* product_enchant = reinterpret_cast<uint16_t*>(
        g_move_merge_fake_memory.data() + 0x100 + I_ENCHANT);
    *product_count = 0x12345678u;
    *product_socket = 0x03;
    *product_enchant = 0x0002;
    const qol::contracts::QolItemHandle product_handle = qol::game::register_item(
        g_move_merge_fake_memory.data() + 0x100, qol::contracts::kQolItemHandleOwnerGame);
    g_craft_created_item = g_move_merge_fake_memory.data() + 0x100;
    assert(product_handle.slot != 0 && product_handle.generation != 0);
    int32_t off_thread_result = kQolOk;
    std::thread craft_off_thread([&] {
        uint32_t ignored_word = 0;
        off_thread_result = custom_recipe_write.read_jewel_word(product_handle, &ignored_word).code;
    });
    craft_off_thread.join();
    assert(off_thread_result == kQolErrBlocked);
    assert(custom_recipe_write.read_jewel_word(product_handle, &u32_value).ok == kQolOk &&
           u32_value == 0x12345678u);
    const auto& state_write = qol::host::item_inventory_state_write_port();
    qol::contracts::QolItemPayloadMutation jewel_mutation{
        static_cast<int32_t>(qol::contracts::QolItemPayloadMutationKind::kJewelWord), 0,
        0x87654321u};
    assert(state_write.apply_payload_mutation(product_handle, &jewel_mutation).ok == kQolOk);
    assert(*product_count == 0x87654321u);
    qol::contracts::QolItemPayloadMutation socket_mutation{
        static_cast<int32_t>(qol::contracts::QolItemPayloadMutationKind::kSocketLevel), 0, 15};
    // 旧 set_max_socket_enchant 把 I_ENCHANT bit2-5 写满（剩余附魔），对应 kEnchantRemaining；
    // 下面的 0x003E / 0x123C 期望值即该位域。kEnchantLevel 位于 bit6-10，语义不同。
    qol::contracts::QolItemPayloadMutation enchant_mutation{
        static_cast<int32_t>(qol::contracts::QolItemPayloadMutationKind::kEnchantRemaining), 0,
        15};
    assert(state_write.apply_payload_mutation(product_handle, &socket_mutation).ok == kQolOk);
    assert(state_write.apply_payload_mutation(product_handle, &enchant_mutation).ok == kQolOk);
    assert(*product_socket == 0xF3 && *product_enchant == 0x003Eu);
    uint8_t* provider_item = g_move_merge_fake_memory.data() + 0x300;
    uint32_t* provider_count = reinterpret_cast<uint32_t*>(provider_item + I_COUNT);
    uint8_t* provider_socket = provider_item + I_SOCKET;
    uint16_t* provider_enchant = reinterpret_cast<uint16_t*>(provider_item + I_ENCHANT);
    *provider_count = 0xA1B2C3D4u;
    *provider_socket = 0x05;
    *provider_enchant = 0x1234;
    const auto provider_item_handle = qol::game::register_item(
        provider_item, qol::contracts::kQolItemHandleOwnerProvider);
    assert(provider_item_handle.slot != 0 && provider_item_handle.generation != 0);
    // Provider 自管对象与 detached 产物都是合法写入目标。
    jewel_mutation.value = 0x01020304u;
    assert(state_write.apply_payload_mutation(provider_item_handle, &jewel_mutation).ok == kQolOk);
    assert(*provider_count == 0x01020304u);
    assert(state_write.apply_payload_mutation(provider_item_handle, &socket_mutation).ok == kQolOk);
    assert(state_write.apply_payload_mutation(provider_item_handle, &enchant_mutation).ok == kQolOk);
    assert(*provider_socket == 0xF5 && *provider_enchant == 0x123Cu);
    assert(qol::game::invalidate_item(provider_item_handle));
    assert(state_write.apply_payload_mutation(provider_item_handle, &jewel_mutation).code ==
           kQolErrNotFound);
    assert(*provider_count == 0x01020304u && *provider_socket == 0xF5 &&
           *provider_enchant == 0x123Cu);
    // inventory.action.create 的 detached 产物（loaded owner）在 place 前必须可写数据面。
    const auto detached_write_handle = qol::game::register_item(
        provider_item, qol::game::kQolLoadedItemHandleOwner);
    assert(detached_write_handle.slot != 0);
    jewel_mutation.value = 0x0A0B0C0Du;
    assert(state_write.apply_payload_mutation(detached_write_handle, &jewel_mutation).ok ==
           kQolOk);
    assert(*provider_count == 0x0A0B0C0Du);
    assert(qol::game::invalidate_item(detached_write_handle));
    // 产物句柄仍可直接按游戏所有权操作数据面写入口；生命周期入口已迁至 inventory.action。
    assert(qol::game::invalidate_item(product_handle));
    assert(custom_recipe_write.read_jewel_word(product_handle, &u32_value).code ==
           kQolErrNotFound);
    fn_item_create_perfect_item = nullptr;
    fn_inven_save_item = nullptr;
    fn_itempool_free = nullptr;
    g_move_merge_fake_memory_enabled = false;

    const qol::contracts::QolItemHandle saved_material_handle = craft_material_handle;
    assert(qol::game::invalidate_item(saved_material_handle));
    assert(craft_port_api.read.stuff_item(0, &craft_handle).code == kQolErrNotReady);
    assert(craft_handle.slot == 0 && craft_handle.generation == 0);
    assert(qol::game::lookup_item(&g_craft_stuff_item_object).slot == 0);
    g_raw_inventory_item = const_cast<void*>(previous_raw_inventory);
    assert(craft_port_api.read_only.selected_recipe(0, &i64_value).ok == kQolOk);
    assert(craft_port_api.read_only.stuff_slot_count(&u32_value).ok == kQolOk && u32_value == 3);

    // F1：真实 adapter 的空槽身份语义。
    // 控件存在但槽内无物品 = 正常空槽 → OK + 无效 handle（界面据此判定「该格为空」）；
    // 控件缺失 → NotReady；非空但 handle 失效 → 明确失败，绝不返回伪造 identity。
    {
        qol::contracts::QolItemHandle slot_handle{};
        qol::game::g_craft_empty_stuff_slot = 1;
        assert(craft_port_api.read.stuff_item(1, &slot_handle).ok == kQolOk);
        assert(slot_handle.slot == 0 && slot_handle.generation == 0);
        assert(craft_port_api.read_only.stuff_slot_available(1, &value).ok == kQolOk && value == 1);
        qol::game::g_craft_empty_stuff_slot = -1;

        qol::game::g_craft_missing_control_slot = 2;
        assert(craft_port_api.read.stuff_item(2, &slot_handle).code == kQolErrNotReady);
        assert(slot_handle.slot == 0 && slot_handle.generation == 0);
        int32_t availability = 1;
        assert(craft_port_api.read_only.stuff_slot_available(2, &availability).code ==
               kQolErrNotReady);
        qol::game::g_craft_missing_control_slot = -1;

        // index 0 的非空对象在 1526 行已被 invalidate：读取必须失败且 handle 保持无效。
        assert(craft_port_api.read.stuff_item(0, &slot_handle).code != kQolOk);
        assert(slot_handle.slot == 0 && slot_handle.generation == 0);
    }

    assert(save_port_api.read.slot_state(0, &value).ok == kQolOk && value == 1);
    assert(save_port_api.read.slot_exists(0, &value).ok == kQolOk && value == 1);
    assert(save_port_api.read.slot_hero_index(0, &value).ok == kQolOk && value == 0);
    assert(save_port_api.read.hero_level(0, &value).ok == kQolOk && value == 10);
    assert(save_port_api.read.hero_class(0, &value).ok == kQolOk && value == 2);
    int32_t data_size = 0;
    assert(save_port_api.read.load_data(0, &pointer_value, &data_size).ok == kQolOk);
    uint64_t creation_time_ms = 0;
    uint64_t save_time_ms = 0;
    const int frees_before_times = qol::game::g_save_mem_free_calls;
    assert(save_port_api.read.slot_times(0, &creation_time_ms, &save_time_ms).ok == kQolOk);
    assert(creation_time_ms == 0x0123456789abcdefULL);
    assert(save_time_ms == 0xfedcba9876543210ULL);
    assert(qol::game::g_save_mem_free_calls == frees_before_times + 1);

    creation_time_ms = 11;
    save_time_ms = 22;
    int loads_before_invalid_slot = qol::game::g_save_load_calls;
    assert(save_port_api.read.slot_times(3, &creation_time_ms, &save_time_ms).code ==
           kQolErrInvalidArgument);
    assert(qol::game::g_save_load_calls == loads_before_invalid_slot);
    assert(creation_time_ms == 11 && save_time_ms == 22);
    assert(save_port_api.read.slot_times(0, nullptr, &save_time_ms).code ==
           kQolErrInvalidArgument);

    qol::game::g_save_load_dependencies_ready = false;
    assert(save_port_api.read.slot_times(0, &creation_time_ms, &save_time_ms).code ==
           kQolErrNotReady);
    assert(creation_time_ms == 11 && save_time_ms == 22);
    qol::game::g_save_load_dependencies_ready = true;

    set_u16_le(8, 0xffff);
    const int frees_before_bad_block = qol::game::g_save_mem_free_calls;
    assert(save_port_api.read.slot_times(0, &creation_time_ms, &save_time_ms).code ==
           kQolErrInternal);
    assert(qol::game::g_save_mem_free_calls == frees_before_bad_block + 1);
    assert(creation_time_ms == 11 && save_time_ms == 22);
    set_u16_le(8, 0);

    set_u16_le(8, 12);  // block0 在缓冲区内，但时间字段未完整落入明文范围。
    const int frees_before_truncated_block = qol::game::g_save_mem_free_calls;
    assert(save_port_api.read.slot_times(0, &creation_time_ms, &save_time_ms).code ==
           kQolErrInternal);
    assert(qol::game::g_save_mem_free_calls == frees_before_truncated_block + 1);
    assert(creation_time_ms == 11 && save_time_ms == 22);
    set_u16_le(8, 0);

    qol::game::g_save_load_reported_length = 9;
    const int frees_before_short_data = qol::game::g_save_mem_free_calls;
    assert(save_port_api.read.slot_times(0, &creation_time_ms, &save_time_ms).code ==
           kQolErrInternal);
    assert(qol::game::g_save_mem_free_calls == frees_before_short_data + 1);
    qol::game::g_save_load_reported_length = -1;

    qol::game::g_save_load_succeeds = false;
    qol::game::g_save_load_returns_buffer_on_failure = true;
    const int frees_before_failed_load = qol::game::g_save_mem_free_calls;
    assert(save_port_api.read.slot_times(0, &creation_time_ms, &save_time_ms).code ==
           kQolErrInternal);
    assert(qol::game::g_save_mem_free_calls == frees_before_failed_load + 1);
    assert(creation_time_ms == 11 && save_time_ms == 22);
    qol::game::g_save_load_succeeds = true;
    qol::game::g_save_load_returns_buffer_on_failure = false;

    assert(save_port_api.read.hub_key(&map_name).ok == kQolOk);
    assert(save_port_api.read.is_ok(&value).ok == kQolOk && value == 1);
    assert(save_port_api.read.current_slot(&value).code == kQolErrNotReady);
    assert(save_port_api.read.map_id(0, &value).ok == kQolOk && value == 1);
    assert(save_call_port_api.write.free_data(nullptr).code == kQolErrInvalidArgument);
    assert(save_call_port_api.write.encrypt(nullptr, 1, 0, "key", &value).code ==
           kQolErrInvalidArgument);
    assert(save_call_port_api.write.mark_stale().ok == kQolOk);

    assert(quest.read.state(&value).code == kQolErrUnsupported);
    assert(quest.read.active_slot_count(&u32_value).ok == kQolOk && u32_value == 1);
    assert(quest.read.active_slot_id(0, &u32_value).ok == kQolOk && u32_value == 7);
    assert(quest.read.total_count(&u32_value).ok == kQolOk && u32_value == 10);
    assert(quest.read.quest_state(7, &value).ok == kQolOk && value == 1);
    assert(quest.read.is_complete(7, &value).ok == kQolOk && value == 1);
    assert(choice.read.state_id(&value).ok == kQolOk && value == 42);
    assert(choice.read.selected_index(&value).ok == kQolOk && value == 0);
    const char* choice_items[] = {"a"};
    assert(choice.read.text_owns(choice_items, 1, &value).ok == kQolOk && value == 1);
    assert(choice.read.selected_index(nullptr).code == kQolErrInvalidArgument);
    assert(choice.write.write_items(nullptr, 1).code == kQolErrInvalidArgument);
    assert(choice.write.write_title(nullptr).code == kQolErrInvalidArgument);
    assert(choice.write.write_focus(-1).code == kQolErrInvalidArgument);
    qol::contracts::QolInventoryItemRef inventory_ref{};
    assert(item_port_api.read.item_ref_at(1, 2, &inventory_ref).ok == kQolOk);
    assert(inventory_ref.bag == 1 && inventory_ref.slot == 2 &&
           inventory_ref.item.slot != 0 && inventory_ref.item.generation != 0);
    const qol::contracts::QolItemHandle saved_inventory_handle = g_inventory_item_handle;
    g_inventory_item_handle = qol::contracts::kInvalidItemHandle;
    g_raw_inventory_item = g_inventory_new_item.data();
    qol::contracts::QolInventoryItemRef newly_registered_ref{};
    assert(item_port_api.read.item_ref_at(4, 7, &newly_registered_ref).ok == kQolOk);
    assert(newly_registered_ref.item.slot != 0 && newly_registered_ref.item.generation != 0);
    qol::contracts::QolItemInventoryView physical_view{};
    assert(item_port_api.read.inventory_item_view(newly_registered_ref.item, &physical_view).ok ==
           kQolOk);
    test_inventory_option_view_completeness(item_port_api, newly_registered_ref.item,
                                            g_inventory_new_item);
    g_raw_inventory_item = g_inventory_physical_item.data();
    QolResult off_thread_ref_result{};
    std::thread off_thread_reader([&]() {
        qol::contracts::QolInventoryItemRef off_thread_ref{};
        off_thread_ref_result = item_port_api.read.item_ref_at(4, 8, &off_thread_ref);
    });
    off_thread_reader.join();
    assert(off_thread_ref_result.code == kQolErrBlocked);
    g_raw_inventory_item = reinterpret_cast<void*>(0x9);
    g_inventory_item_handle = saved_inventory_handle;
    assert(item_port_api.read.item_ref_at(1, 2, nullptr).code == kQolErrInvalidArgument);
    g_inventory_mode = FakeInventoryMode::kEmpty;
    assert(item_port_api.read.item_ref_at(1, 2, &inventory_ref).code == kQolErrNotFound);
    g_inventory_mode = FakeInventoryMode::kNotReady;
    g_inven = nullptr;
    assert(item_port_api.read.item_ref_at(1, 2, &inventory_ref).code == kQolErrNotReady);
    g_inven = reinterpret_cast<void*>(1);
    int inventory_callback_calls = 0;
    g_inventory_mode = FakeInventoryMode::kReady;
    assert(inventory_extras_api.read.for_each_bag_slot(&inventory_callback,
                                                      &inventory_callback_calls)
               .ok == kQolOk);
    assert(inventory_callback_calls == 1);
    assert(inventory_extras_api.read.for_each_bag_slot(nullptr, nullptr).code ==
           kQolErrInvalidArgument);
    assert(inventory_extras_api.read.bag_size(2, &value).ok == kQolOk && value == 6);
    assert(inventory_extras_api.read.is_empty_bag(2, &value).ok == kQolOk && value == 0);
    assert(inventory_extras_api.read.find_save_slot(reinterpret_cast<void*>(0x1), &value).ok ==
           kQolOk);
    assert(value == 3);
    // 袋 4 起编码最高位为 1，必须按无符号字节解码，不得判负为“未找到”。
    g_fake_save_slot_byte = 0x80;
    assert(inventory_extras_api.read.find_save_slot(reinterpret_cast<void*>(0x1), &value).ok ==
               kQolOk &&
           value == 0x80);
    g_fake_save_slot_byte = 0x60;
    assert(inventory_extras_api.read.find_save_slot(reinterpret_cast<void*>(0x1), &value).ok ==
               kQolOk &&
           value == 0x60);
    g_fake_save_slot_byte = 3;
    g_inventory_mode = FakeInventoryMode::kNotReady;
    g_inven = nullptr;
    assert(inventory_extras_api.read.for_each_bag_slot(&inventory_callback,
                                                      &inventory_callback_calls)
                .code == kQolErrNotReady);
    g_inventory_mode = FakeInventoryMode::kReady;
    g_inven = reinterpret_cast<void*>(1);
    assert(world_port_api.read.game_state_gate(nullptr).code == kQolErrInvalidArgument);
    g_world_game_state_gate = -1;
    assert(world_port_api.read.game_state_gate(&value).code == kQolErrNotReady);
    g_world_game_state_gate = 0;
    return 0;
}


namespace qol::game {
// host adapter 测试只验证端口转发；变体桥由 variant_apply_tests 覆盖。
bool variant_apply_can_apply(const void*, const void*, int32_t*) { return false; }
bool variant_apply_apply(void*, void*, int32_t*) { return false; }
}  // namespace qol::game

ApplyDurabilityFn fn_item_system_apply_durability = nullptr;

namespace qol::game::symbols {
bool find_loaded_module(const char*, LoadedModule* out) {
    if (out != nullptr) *out = LoadedModule{};
    return false;
}
uintptr_t module_function(const char*, const char*) { return 0; }
}  // namespace qol::game::symbols
