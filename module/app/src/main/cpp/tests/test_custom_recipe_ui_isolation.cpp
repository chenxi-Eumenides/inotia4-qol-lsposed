// custom_recipe UI 隔离 host 测试：入口显示条件/生命周期与跨 type 标量写入。
//
// 验收口径（c18q 合成菜单：type0 药水 / type1 宝石 / type2 装备继承 / type3 混沌合成
// （升阶借用其布局）/ type4 传说装备）：
//   · 菜单态（state=0）+ 功能启用时入口对所有 type 显示（含越界值与读取失败的 -1）：
//     UIMix type 是菜单按钮点击后才写入的视图属性，菜单态尚未写入，不参与门控；
//     type 只用于日志/绑定信息；
//   · 单纯 type 变化只刷新绑定记录，不销毁/重建；挂载根变化销毁/重建（不依赖 stale 检查）；
//   · 功能关闭不注入，且销毁已注入的入口；进入原生合成视图（state!=0）入口销毁；
//   · 覆盖页进入只在已实际切到 type1 时改写 type1 标量（先快照进入前值再写中性值）；
//     type 未生效（enter_view 未落）时绝不写；退出按「当前值仍是覆盖页写入值」条件
//     恢复；升阶页（type3）退出不跨 type 写 type1。
//
// 不做材料格/目标格 handle 快照（验收约束）：恢复只针对标量。

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "contracts/craft_facts.h"
#include "contracts/game_ports/craft_ui_write_port.h"
#include "contracts/game_ports/custom_recipe_write_port.h"
#include "contracts/game_ports/recipe_table_port.h"
#include "contracts/host_sdk.h"
#include "contracts/item_facts.h"
#include "contracts/plugin.h"
#include "contracts/synthesis_panel.h"
#include "contracts/ui.h"
#include "plugins/custom_recipe/result/feature.h"
#include "plugins/custom_recipe/ui/feature.h"
#include "plugins/custom_recipe/ui/overlay.h"
#include "plugins/custom_recipe/ui/runtime.h"

// table.cpp 在 host 只编译纯构造器；表注入面由测试替身提供（与 owner fixture 同口径）。
namespace custom_recipe {

void set_context(const qol::contracts::QolGameHost*, const qol::contracts::QolHostSdk*) {}

void table_bind_port(const qol::contracts::QolRecipeTablePort*) {}

QolResult custom_recipe_table_acquire() { return qol::contracts::ok(); }

bool custom_recipe_table_ensure() { return true; }

void custom_recipe_table_deactivate() {}

}  // namespace custom_recipe

namespace {

using namespace qol::contracts;
using qol::features::custom_recipe::set_enabled;
using qol::features::custom_recipe::set_ui_mode;
using qol::features::custom_recipe::ui::overlay_clear;
using qol::features::custom_recipe::ui::overlay_entry_bound_type;
using qol::features::custom_recipe::ui::overlay_entry_event;
using qol::features::custom_recipe::ui::overlay_entry_generation;
using qol::features::custom_recipe::ui::overlay_entry_installed;
using qol::features::custom_recipe::ui::overlay_process;
using qol::features::custom_recipe::ui::overlay_session_active;

// ===========================================================================
// 可变游戏状态替身（craft facts 读取源）
// ===========================================================================
int32_t g_ui_type = 1;            // craft_ui_type 读取值
bool g_ui_type_read_fails = false;  // true 模拟 ui_type 读取失败（未知值）
int32_t g_panel_state = 0;
int32_t g_mix_type = 77;            // 预置非中性 mixType（变体值）
int64_t g_selected_recipe[5] = {0, 5, 0, 0, 0};  // type1 预置选中行 5（变体行）
bool g_enter_view_applies = true;   // false 模拟 enter_view 调用成功但未生效

QolResult fake_ui_type(uint32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    if (g_ui_type_read_fails) return error(kQolErrNotReady, nullptr, 0);
    *out = static_cast<uint32_t>(g_ui_type);
    return ok();
}

QolResult fake_panel_state(int32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = g_panel_state;
    return ok();
}

QolResult fake_mix_type(uint32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = static_cast<uint32_t>(g_mix_type);
    return ok();
}

QolResult fake_selected_recipe(int32_t type, int64_t* out) {
    if (out == nullptr || type < 0 || type > 4) {
        return error(kQolErrInvalidArgument, nullptr, 0);
    }
    *out = g_selected_recipe[type];
    return ok();
}

QolResult fake_selected_index(int64_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 0;
    return ok();
}

QolResult fake_stuff_item(uint32_t index, QolItemHandle* out) {
    if (out == nullptr || index >= 3) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = kInvalidItemHandle;
    return ok();
}

QolResult fake_category_held(int32_t, int32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 0;
    return ok();
}

QolResult fake_character_level(int32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 50;
    return ok();
}

QolResult fake_stuff_slot_available(uint32_t, int32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 1;
    return ok();
}

QolResult fake_selected_inventory_item(QolItemHandle* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = kInvalidItemHandle;
    return ok();
}

QolResult fake_target_slot_item(QolItemHandle* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = kInvalidItemHandle;
    return ok();
}

QolResult fake_stuff_slot_count(uint32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 3;
    return ok();
}

CraftFactsApi make_craft_facts() {
    CraftFactsApi api{};
    api.read.ui_type = &fake_ui_type;
    api.read.panel_state = &fake_panel_state;
    api.read.mix_type = &fake_mix_type;
    api.read.selected_stuff_index = &fake_selected_index;
    api.read.stuff_item = &fake_stuff_item;
    api.read.category_held_count = &fake_category_held;
    api.read.character_level = &fake_character_level;
    api.read_only.ui_type = &fake_ui_type;
    api.read_only.get_ui_type = &fake_ui_type;
    api.read_only.panel_state = &fake_panel_state;
    api.read_only.mix_type = &fake_mix_type;
    api.read_only.selected_stuff_index = &fake_selected_index;
    api.read_only.stuff_item = &fake_stuff_item;
    api.read_only.category_held_count = &fake_category_held;
    api.read_only.character_level = &fake_character_level;
    api.read_only.stuff_slot_available = &fake_stuff_slot_available;
    api.read_only.target_slot_item = &fake_target_slot_item;
    api.read_only.selected_inventory_item = &fake_selected_inventory_item;
    api.read_only.selected_recipe = &fake_selected_recipe;
    api.read_only.stuff_slot_count = &fake_stuff_slot_count;
    return api;
}

QolResult fake_item_category(QolItemHandle, int32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    return error(kQolErrNotFound, nullptr, 0);
}

ItemFactsApi make_item_facts() {
    ItemFactsApi api{};
    api.category = &fake_item_category;
    return api;
}

// ===========================================================================
// 写端口记录替身
// ===========================================================================
struct RowWrite {
    int32_t type;
    int64_t value;
};
std::vector<RowWrite> g_row_writes;
std::vector<uint32_t> g_mix_writes;
std::vector<int64_t> g_enter_view_writes;
int g_select_first_calls = 0;
int g_reset_calls = 0;
int g_init_mixing_calls = 0;

QolResult rec_set_selected_recipe(int32_t type, int64_t value) {
    if (type < 0 || type > 4) return error(kQolErrInvalidArgument, nullptr, 0);
    g_row_writes.push_back({type, value});
    g_selected_recipe[type] = value;
    return ok();
}

QolResult rec_set_mix_type(uint32_t value) {
    g_mix_writes.push_back(value);
    g_mix_type = static_cast<int32_t>(value);
    return ok();
}

QolResult rec_enter_view(int64_t type) {
    g_enter_view_writes.push_back(type);
    if (g_enter_view_applies) g_ui_type = static_cast<int32_t>(type);
    return ok();
}

QolResult rec_select_first_empty(int32_t* out) {
    ++g_select_first_calls;
    if (out != nullptr) *out = 0;
    return ok();
}

QolResult rec_reset_stuff() {
    ++g_reset_calls;
    return ok();
}

QolResult rec_init_mixing() {
    ++g_init_mixing_calls;
    return ok();
}

QolResult stub_ok() { return ok(); }
QolResult stub_ok_i32(int32_t) { return ok(); }
QolResult stub_ok_int64(int64_t) { return ok(); }
QolResult stub_ok_u32(uint32_t) { return ok(); }
QolResult stub_ok_u32_u32(uint32_t, uint32_t) { return ok(); }
QolResult stub_ok_u32_i64(uint32_t, int64_t) { return ok(); }
QolResult stub_ok_u32_i32_i32(uint32_t, int32_t, int32_t) { return ok(); }
QolResult stub_ok_u32_p(uint32_t, uint32_t*, uint32_t) { return ok(); }
QolResult stub_ok_row_index(void*, int32_t* out) {
    if (out != nullptr) *out = -1;
    return ok();
}
QolResult stub_ok_u8(uint8_t) { return ok(); }
QolResult stub_ok_handle_u32(uint32_t, QolItemHandle) { return ok(); }
QolResult stub_ok_handle(QolItemHandle) { return ok(); }
QolResult stub_play_sound(int32_t) { return ok(); }
QolResult stub_word_read(QolItemHandle, uint32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 0;
    return ok();
}
QolResult stub_random(int32_t lo, int32_t, int32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = lo;
    return ok();
}
QolResult stub_is_open(uint8_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 0;
    return ok();
}
QolResult stub_read_current_bag(int32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = 0;
    return ok();
}
// 契约忠实：ok/cancel 任一为空即 InvalidArgument（弹窗不创建）。
QolResult stub_yesno(uint32_t, QolCraftPopupCallback ok_cb, QolCraftPopupCallback cancel_cb) {
    if (ok_cb == nullptr || cancel_cb == nullptr) {
        return error(kQolErrInvalidArgument, "null popup callback", 19);
    }
    return ok();
}

QolCraftUiWritePort make_ui_write_port() {
    QolCraftUiWritePort port{};
    port.abi_version = kQolPortCraftUiWriteVersion;
    port.init_mixing_state = &rec_init_mixing;
    port.reset_stuff_item_control = &rec_reset_stuff;
    port.refresh_inventory_items = &stub_ok;
    port.select_first_empty_stuff_slot = &rec_select_first_empty;
    port.set_ui_type = &stub_ok_int64;
    port.set_selected_recipe = &rec_set_selected_recipe;
    port.play_sound = &stub_play_sound;
    port.show_text = &stub_ok_u32;
    port.show_yesno_from_text = &stub_yesno;
    port.set_target_slot_item = &stub_ok_handle;
    port.set_cost_zero = &stub_ok;
    port.delegate_start_mix = &stub_ok_u32;
    port.delegate_start_mix_with_cost = &stub_ok_u32_i64;
    port.enter_view = &rec_enter_view;
    port.set_left_controls_visible = &stub_ok_u8;
    port.prepare_page_recipe_list = &stub_ok_u32_p;
    port.toggle_page_recipe_list = &stub_ok;
    port.set_upgrade_material_slot = &stub_ok_u32_u32;
    port.page_recipe_row_index = &stub_ok_row_index;
    port.end_page_recipe_list = &stub_ok;
    port.read_current_bag = &stub_read_current_bag;
    port.set_current_bag = &stub_ok_i32;
    port.capture_native_chrome = &stub_ok;
    port.restore_native_chrome = &stub_ok;
    port.set_page_recipe_list_open = &stub_ok_u8;
    port.page_recipe_list_is_open = &stub_is_open;
    port.set_mix_type = &rec_set_mix_type;
    return port;
}

QolCustomRecipeWritePort make_recipe_write_port() {
    QolCustomRecipeWritePort port{};
    port.abi_version = kQolPortCustomRecipeWriteVersion;
    port.write_stuff_need = &stub_ok_u32_i32_i32;
    port.set_stuff_item = &stub_ok_handle_u32;
    port.description_set_off = &stub_ok;
    port.read_jewel_word = &stub_word_read;
    port.random_inclusive = &stub_random;
    port.roll_equipment_options = &stub_ok_handle;
    return port;
}

// ===========================================================================
// UI 组件/适配器替身：假面板树（view_create 的句柄挂到面板根子链表）
// ===========================================================================
constexpr uintptr_t kFakePanelRoot = 0x21;
uintptr_t g_panel_root_id = kFakePanelRoot;
// 假控件树按根记录子链表：child_count/child_at 只命中同根子控件，
// 换根后旧根的子控件按 stale 处理（与真实控件树语义一致）。
std::vector<std::pair<uintptr_t, void*>> g_tree_children;
int g_view_create_calls = 0;
int g_view_destroy_calls = 0;
int g_forget_native_calls = 0;
int64_t g_touch_x = 0;
int64_t g_touch_y = 0;

void remove_child(QolUiHandle handle) {
    for (size_t i = 0; i < g_tree_children.size(); ++i) {
        if (g_tree_children[i].second == handle) {
            g_tree_children.erase(g_tree_children.begin() + static_cast<long>(i));
            return;
        }
    }
}

QolResult fake_view_create(const UiViewDesc*, QolUiHandle parent, QolUiHandle* out) {
    if (out == nullptr || parent == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    ++g_view_create_calls;
    QolUiHandle handle = reinterpret_cast<QolUiHandle>(
        static_cast<uintptr_t>(0x1000 + g_view_create_calls));
    g_tree_children.push_back({reinterpret_cast<uintptr_t>(parent), handle});
    *out = handle;
    return ok();
}

QolResult fake_view_destroy(QolUiHandle view) {
    ++g_view_destroy_calls;
    remove_child(view);
    return ok();
}

QolResult fake_forget_native(QolUiHandle handle) {
    ++g_forget_native_calls;
    remove_child(handle);
    return ok();
}

QolResult fake_view_draw(QolUiHandle) { return ok(); }

QolUiComponents make_components() {
    QolUiComponents c{};
    c.size = sizeof(QolUiComponents);
    c.major = kUiContractMajor;
    c.minor = kUiContractMinor;
    c.view_create = &fake_view_create;
    c.view_draw = &fake_view_draw;
    c.view_destroy = &fake_view_destroy;
    c.forget_native = &fake_forget_native;
    return c;
}

QolResult fake_find_root(QolUiRootKind kind, QolUiHandle* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    if (kind == QolUiRootKind::kMixPanelRoot) {
        *out = reinterpret_cast<QolUiHandle>(g_panel_root_id);
        return ok();
    }
    return error(kQolErrNotFound, nullptr, 0);
}

QolResult fake_child_count(QolUiHandle parent, uint32_t* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    const uintptr_t root_id = reinterpret_cast<uintptr_t>(parent);
    uint32_t count = 0;
    for (const auto& child : g_tree_children) {
        if (child.first == root_id) ++count;
    }
    *out = count;
    return ok();
}

QolResult fake_child_at(QolUiHandle parent, uint32_t index, QolUiHandle* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    const uintptr_t root_id = reinterpret_cast<uintptr_t>(parent);
    uint32_t seen = 0;
    for (const auto& child : g_tree_children) {
        if (child.first != root_id) continue;
        if (seen++ == index) {
            *out = child.second;
            return ok();
        }
    }
    return error(kQolErrNotFound, nullptr, 0);
}

// 面板绝对矩形：入口局部布局按此推导（x_local = w/2 + 78/2 + 5 = 284，
// y_local = 6 - 48/2 = -18，尺寸 150x48）。
constexpr UiRect kPanelRect{100, 200, 480, 320};

QolResult fake_control_abs(QolUiHandle, UiRect* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *out = kPanelRect;
    return ok();
}

QolResult fake_touch_coordinates(uint64_t, int64_t* x, int64_t* y) {
    if (x == nullptr || y == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    *x = g_touch_x;
    *y = g_touch_y;
    return ok();
}

// minor < 40：ensure_entry 跳过 text_width，走 3 字默认标题宽 78。
QolUiAdapter make_ui_adapter() {
    QolUiAdapter ui{};
    ui.size = sizeof(QolUiAdapter);
    ui.major = kUiAdapterMajor;
    ui.minor = 30;
    ui.find_root = &fake_find_root;
    ui.child_count = &fake_child_count;
    ui.child_at = &fake_child_at;
    ui.control_absolute_rect = &fake_control_abs;
    ui.touch_coordinates = &fake_touch_coordinates;
    return ui;
}

// ===========================================================================
// 合成面板组件替身：start 按组件契约先走宿主端口 open（触发 enter_view），
// 再回调 page_changed；记录 callbacks 供测试模拟切页。
// ===========================================================================
const SynthesisPanelCallbacks* g_last_callbacks = nullptr;
// start 传入的 callbacks 指向调用方栈对象，start 返回后悬垂；组件语义是内部持有
// 拷贝，替身同样拷贝到静态存储，模拟切页时才能安全回调。
SynthesisPanelCallbacks g_last_callbacks_copy{};

QolResult fake_synth_start(const SynthesisPanelDesc* desc, const SynthesisPanelCallbacks* cb,
                           const SynthesisHostPort* port, SynthesisSession* out) {
    if (cb != nullptr) {
        g_last_callbacks_copy = *cb;
        g_last_callbacks = &g_last_callbacks_copy;
    }
    if (out != nullptr) *out = reinterpret_cast<SynthesisSession>(static_cast<uintptr_t>(0x77));
    if (port != nullptr && port->open != nullptr && desc != nullptr) {
        uint64_t generation = 0;
        const QolResult opened = port->open(port->host, desc->initial_page_id, &generation);
        if (!succeeded(opened)) return opened;  // open 失败 → start 失败（组件契约）
    }
    if (cb != nullptr && cb->page_changed != nullptr && desc != nullptr) {
        cb->page_changed(cb->user, desc->initial_page_id);
    }
    return ok();
}

QolResult fake_synth_update(SynthesisSession, const SynthesisSlotState*, uint32_t) { return ok(); }
QolResult fake_synth_action(SynthesisSession, void*) { return ok(); }
QolResult fake_synth_row(SynthesisSession, void*, uint8_t* out) {
    if (out != nullptr) *out = 0;
    return ok();
}
QolResult fake_synth_pointer(SynthesisSession, SynthesisPointerEvent, int64_t, int64_t,
                             uint8_t* out) {
    if (out != nullptr) *out = 0;
    return ok();
}
QolResult fake_synth_process(SynthesisSession) { return ok(); }
QolResult fake_synth_refresh(SynthesisSession) { return ok(); }
QolResult fake_synth_stop(SynthesisSession) { return ok(); }
uint8_t fake_synth_text(SynthesisSession, uint32_t, const char**) { return 0; }
uint8_t fake_synth_active(SynthesisSession) { return 0; }
uint32_t fake_synth_page(SynthesisSession) { return 0; }

const SynthesisPanelApi kSynthesisPanelApi{
    sizeof(SynthesisPanelApi),
    kSynthesisPanelVersionMajor,
    kSynthesisPanelVersionMinor,
    &fake_synth_start,
    &fake_synth_update,
    &fake_synth_action,
    &fake_synth_row,
    &fake_synth_pointer,
    &fake_synth_process,
    &fake_synth_refresh,
    &fake_synth_stop,
    &fake_synth_text,
    &fake_synth_active,
    &fake_synth_page,
};

// ===========================================================================
// Host SDK 组装
// ===========================================================================
const QolUiComponents g_components = make_components();
const QolUiAdapter g_ui_adapter = make_ui_adapter();
const ItemFactsApi g_item_facts = make_item_facts();

QolResult fake_require(const char* id, QolVersionRange, const void** out_iface) {
    if (id == nullptr || out_iface == nullptr) return error(kQolErrInvalidArgument, nullptr, 0);
    if (std::strcmp(id, kUiComponentsCapabilityId) == 0) {
        *out_iface = &g_components;
        return ok();
    }
    if (std::strcmp(id, kSynthesisPanelCapabilityId) == 0) {
        *out_iface = &kSynthesisPanelApi;
        return ok();
    }
    return error(kQolErrNotFound, nullptr, 0);
}

int g_log_lines = 0;

QolResult fake_log_write(int32_t, int32_t, const char*, const char*, uint32_t) {
    ++g_log_lines;
    return ok();
}

// ===========================================================================
// 状态复位与辅助
// ===========================================================================
void reset_counters() {
    g_row_writes.clear();
    g_mix_writes.clear();
    g_enter_view_writes.clear();
    g_select_first_calls = 0;
    g_reset_calls = 0;
    g_init_mixing_calls = 0;
    g_view_create_calls = 0;
    g_view_destroy_calls = 0;
    g_forget_native_calls = 0;
}

void reset_game_state() {
    g_ui_type = 1;
    g_ui_type_read_fails = false;
    g_panel_state = 0;
    g_mix_type = 77;
    g_selected_recipe[0] = 0;
    g_selected_recipe[1] = 5;
    g_selected_recipe[2] = 0;
    g_selected_recipe[3] = 0;
    g_selected_recipe[4] = 0;
    g_enter_view_applies = true;
    g_panel_root_id = kFakePanelRoot;
    g_tree_children.clear();
}

// 入口几何与 ensure_entry 布局一致：panel_abs + 局部 (284,-18) 尺寸 150x48
//（panel 480x320、minor<40 → 标题宽回退 78：x_local = 240+39+5 = 284；标题行
// 中心线 = 面板顶 +6，入口 150x48 → y_local = 6 - 24 = -18）。
void click_entry() {
    assert(overlay_entry_installed());
    g_touch_x = kPanelRect.x + kPanelRect.w / 2 + 78 / 2 + 5 + 150 / 2;
    g_touch_y = kPanelRect.y + 6;
    constexpr uint64_t kPress = 0x17;
    constexpr uint64_t kRelease = 0x18;
    assert(overlay_entry_event(kPress, 0));
    assert(overlay_entry_event(kRelease, 0));
}

// 菜单态（panel_state=0）按当前 g_ui_type 推进一帧。
void frame_menu() {
    g_panel_state = 0;
    overlay_process();
}

// ===========================================================================
// 用例
// ===========================================================================

// 菜单态（state=0）对所有 type 都注入入口：type 只用于日志/绑定信息，不门控。
void test_entry_visible_for_all_menu_types() {
    set_enabled(true);
    for (int type : {0, 1, 2, 3, 4, 7}) {  // 7 = 越界未知值
        overlay_clear();
        reset_game_state();
        reset_counters();
        g_ui_type = type;
        frame_menu();
        assert(overlay_entry_installed());
        assert(g_view_create_calls == 1);
        assert(overlay_entry_bound_type() == type);
        assert(g_view_destroy_calls == 0 && g_forget_native_calls == 0);
    }
    // 读取失败（craft_ui_type() == -1）同样注入，绑定为 -1。
    overlay_clear();
    reset_game_state();
    reset_counters();
    g_ui_type_read_fails = true;
    frame_menu();
    assert(overlay_entry_installed());
    assert(g_view_create_calls == 1);
    assert(overlay_entry_bound_type() == -1);
    assert(g_view_destroy_calls == 0 && g_forget_native_calls == 0);
    g_ui_type_read_fails = false;
}

// 单纯 type 变化只刷新绑定记录；挂载根变化销毁/重建；视图打开销毁。
void test_entry_type_switch_rebuild() {
    overlay_clear();
    reset_game_state();
    reset_counters();
    set_enabled(true);
    set_ui_mode(qol::features::custom_recipe::UiMode::kNone);
    g_ui_type = 1;
    frame_menu();
    assert(overlay_entry_installed() && overlay_entry_bound_type() == 1);
    assert(g_view_create_calls == 1);
    const uint32_t gen1 = overlay_entry_generation();

    // type1 → type3 → type0 → 读取失败：入口始终安装，不销毁/重建，只更新绑定 type。
    g_ui_type = 3;
    frame_menu();
    assert(overlay_entry_installed() && overlay_entry_bound_type() == 3);
    assert(overlay_entry_generation() == gen1);
    assert(g_view_destroy_calls == 0 && g_view_create_calls == 1);

    g_ui_type = 0;
    frame_menu();
    assert(overlay_entry_installed() && overlay_entry_bound_type() == 0);
    assert(overlay_entry_generation() == gen1);
    assert(g_view_destroy_calls == 0 && g_view_create_calls == 1);

    g_ui_type_read_fails = true;
    frame_menu();
    assert(overlay_entry_installed() && overlay_entry_bound_type() == -1);
    assert(overlay_entry_generation() == gen1);
    assert(g_view_destroy_calls == 0 && g_view_create_calls == 1);
    g_ui_type_read_fails = false;

    // 挂载根变化：旧入口不在新根子链表 → stale 注销 + 重建。
    g_ui_type = 3;
    frame_menu();
    assert(overlay_entry_installed() && overlay_entry_bound_type() == 3);
    const uint32_t gen_before_root_change = overlay_entry_generation();
    g_panel_root_id = kFakePanelRoot + 1;  // 面板组重建
    frame_menu();
    assert(overlay_entry_installed() && overlay_entry_bound_type() == 3);
    assert(overlay_entry_generation() == gen_before_root_change + 1);
    assert(g_forget_native_calls == 1);  // 旧根已换：只注销记录，不 delete
    assert(g_view_destroy_calls == 0);   // 换根路径不得走 view_destroy
    assert(g_view_create_calls == 2);

    // 视图打开（panel_state!=0）：入口销毁。
    g_panel_state = 1;
    overlay_process();
    assert(!overlay_entry_installed());
    assert(g_view_destroy_calls == 1);
    set_ui_mode(qol::features::custom_recipe::UiMode::kNone);
}

// 功能关闭不注入；关闭时销毁既有入口。
void test_entry_feature_gate() {
    overlay_clear();
    reset_game_state();
    reset_counters();
    g_ui_type = 1;
    set_enabled(false);
    frame_menu();
    assert(!overlay_entry_installed() && g_view_create_calls == 0);

    set_enabled(true);
    frame_menu();
    assert(overlay_entry_installed());

    set_enabled(false);
    frame_menu();
    assert(!overlay_entry_installed());
    assert(g_view_destroy_calls == 1);
    set_enabled(true);
}

// 跨 type 不写 type1：进入/退出的标量改写与条件恢复。
void test_cross_type_scalar_writes() {
    // ---- 场景 A：type1 正常进入 → 快照 (5,77) → 中性写入；退出恢复 (5,77)。----
    overlay_clear();
    reset_game_state();
    reset_counters();
    set_enabled(true);
    set_ui_mode(qol::features::custom_recipe::UiMode::kNone);
    frame_menu();
    assert(overlay_entry_installed());
    click_entry();
    frame_menu();  // 消费 pending start → start_overlay → enter_view(1) → page_changed(1)
    assert(overlay_session_active());
    assert(g_ui_type == 1);
    assert(g_row_writes.size() == 1 && g_row_writes[0].type == 1 && g_row_writes[0].value == 0);
    assert(g_mix_writes.size() == 1 && g_mix_writes[0] == 12);
    assert(g_selected_recipe[1] == 0 && g_mix_type == 12);
    assert(g_enter_view_writes.size() == 1 && g_enter_view_writes[0] == 1);

    g_panel_state = 1;
    overlay_process();  // 视图打开：入口销毁、组件 process
    assert(!overlay_entry_installed());
    reset_counters();

    g_panel_state = 0;
    overlay_process();  // state0 without terminate → stop → 条件恢复
    assert(!overlay_session_active());
    assert(g_row_writes.size() == 1 && g_row_writes[0].type == 1 && g_row_writes[0].value == 5);
    assert(g_mix_writes.size() == 1 && g_mix_writes[0] == 77);
    assert(g_selected_recipe[1] == 5 && g_mix_type == 77);

    // ---- 场景 B：enter_view 调用成功但 type 未生效（仍是 type3）→ 绝不写 type1。----
    overlay_clear();
    reset_game_state();
    reset_counters();
    g_ui_type = 3;
    g_enter_view_applies = false;
    frame_menu();
    assert(overlay_entry_installed());  // type3 菜单允许注入入口
    click_entry();
    frame_menu();  // start：enter_view(1) 未生效 → page_changed(1) 时 type 仍为 3
    assert(overlay_session_active());
    assert(g_ui_type == 3);
    assert(g_row_writes.empty());   // 不跨 type 改写 type1 选中行
    assert(g_mix_writes.empty());   // 不写全局 mixType（type2 装备继承共用单值）
    assert(g_selected_recipe[1] == 5 && g_mix_type == 77);

    g_panel_state = 1;
    overlay_process();
    reset_counters();
    g_panel_state = 0;
    overlay_process();  // 退出：未快照（未写过）→ 不写
    assert(!overlay_session_active());
    assert(g_row_writes.empty() && g_mix_writes.empty());
    assert(g_selected_recipe[1] == 5 && g_mix_type == 77);
    g_enter_view_applies = true;

    // ---- 场景 C：升阶页（type3）退出 → 不跨 type 写 type1。----
    overlay_clear();
    reset_game_state();
    reset_counters();
    frame_menu();
    assert(overlay_entry_installed());
    click_entry();
    frame_menu();  // 进入合成页（type1，写中性值）
    assert(g_selected_recipe[1] == 0 && g_mix_type == 12);
    g_panel_state = 1;
    overlay_process();
    // 模拟组件切到升阶页：enter_view(3) 生效后组件回调 page_changed(2)。
    g_ui_type = 3;
    assert(g_last_callbacks != nullptr && g_last_callbacks->page_changed != nullptr);
    g_last_callbacks->page_changed(g_last_callbacks->user, 2);
    assert(qol::features::custom_recipe::ui_mode() ==
           qol::features::custom_recipe::UiMode::kUpgrade);
    reset_counters();
    g_panel_state = 0;
    overlay_process();  // 升阶页退出：type != 1 → 放弃恢复，不写
    assert(!overlay_session_active());
    assert(g_row_writes.empty() && g_mix_writes.empty());
    // type1 标量保持覆盖页写入的中性行（退出时不跨 type 补写）。
    assert(g_selected_recipe[1] == 0 && g_mix_type == 12);

    // ---- 场景 D：退出前用户/变体已改写（当前值不是覆盖页写入值）→ 不覆盖。----
    overlay_clear();
    reset_game_state();
    reset_counters();
    frame_menu();
    click_entry();
    frame_menu();  // 写中性值，快照 (5,77)
    assert(g_selected_recipe[1] == 0 && g_mix_type == 12);
    g_selected_recipe[1] = 9;  // 模拟覆盖页存活期间外部改动
    g_mix_type = 66;
    reset_counters();
    g_panel_state = 0;
    overlay_process();
    assert(!overlay_session_active());
    assert(g_row_writes.empty() && g_mix_writes.empty());  // 值不是本插件写入 → 不猜
    assert(g_selected_recipe[1] == 9 && g_mix_type == 66);
}

// 补选首空槽的受支持模式判定（reset/menu hook 门控共用）。
void test_reselect_mode_gate() {
    set_ui_mode(qol::features::custom_recipe::UiMode::kNone);
    set_enabled(false);
    assert(!qol::features::custom_recipe::ui::craft_reselect_mode_active());

    set_enabled(true);
    assert(!qol::features::custom_recipe::ui::craft_reselect_mode_active());  // kNone

    set_ui_mode(qol::features::custom_recipe::UiMode::kCraft);
    assert(qol::features::custom_recipe::ui::craft_reselect_mode_active());
    set_ui_mode(qol::features::custom_recipe::UiMode::kUpgrade);
    assert(qol::features::custom_recipe::ui::craft_reselect_mode_active());

    // 关闭功能即回 kNone：门控随之关闭（set_enabled(false) 内部同步）。
    set_enabled(false);
    assert(!qol::features::custom_recipe::ui::craft_reselect_mode_active());
    set_ui_mode(qol::features::custom_recipe::UiMode::kNone);
    set_enabled(true);
}

}  // namespace

int main() {
    static QolHostSdk sdk{};
    sdk.abi = QolAbiHeader{sizeof(QolHostSdk), kHostSdkMajor, kHostSdkMinor};
    sdk.log.write = &fake_log_write;
    sdk.capabilities.require = &fake_require;
    sdk.ui = &g_ui_adapter;

    static CraftFactsApi craft_facts = make_craft_facts();
    static QolCraftUiWritePort ui_port = make_ui_write_port();
    static QolCustomRecipeWritePort recipe_port = make_recipe_write_port();

    PluginContext ctx{};
    ctx.struct_size = sizeof(PluginContext);
    ctx.sdk = &sdk;

    qol::features::custom_recipe::set_context(ctx);
    qol::features::custom_recipe::set_craft_facts(&craft_facts);
    qol::features::custom_recipe::set_write_port(&recipe_port);
    // bind 需要 item_facts 非空；text_api 为空时不订阅文本消费者。
    assert(qol::features::custom_recipe::ui::bind(ctx, &g_item_facts, &craft_facts, &recipe_port,
                                                  &ui_port, nullptr));

    reset_game_state();

    test_entry_visible_for_all_menu_types();
    std::puts("ui_isolation: entry visible for all menu types 0/1/2/3/4/unknown");
    test_entry_type_switch_rebuild();
    std::puts("ui_isolation: type change keeps entry, root change rebuild, view open destroy");
    test_entry_feature_gate();
    std::puts("ui_isolation: feature off -> no entry injection, existing entry destroyed");
    test_cross_type_scalar_writes();
    std::puts("ui_isolation: cross-type scalar writes gated, conditional restore");
    test_reselect_mode_gate();
    std::puts("ui_isolation: reselect mode gate (ui_mode based)");

    overlay_clear();
    set_ui_mode(qol::features::custom_recipe::UiMode::kNone);
    std::puts("custom_recipe_ui_isolation_tests: pass");
    return 0;
}
