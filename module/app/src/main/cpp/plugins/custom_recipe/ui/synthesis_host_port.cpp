#include "synthesis_host_port.h"

#include <cstring>

#include "../../../contracts/result.h"
#include "../../../contracts/ui.h"
#include "feature.h"

// contracts::SynthesisHostPort 的 native 实现清单（custom_recipe 插件）。
// 只依赖 ui/feature.h 与 contracts（无私有游戏符号；plugin 边界不允许 include game 层）。

namespace qol::features::custom_recipe::ui {
namespace {

using contracts::QolUiHandle;
using contracts::SynthesisHostPort;
using contracts::SynthesisSlotRole;
using contracts::SynthesisSlotState;
using contracts::UiRect;
// QolResult 是 extern "C" 全局类型（contracts/result.h），不在 qol::contracts 命名空间。

// 页面约定（与组件调用方一致）：1=合成页（native type 1）、2=升阶页（native type 3）。
constexpr uint32_t kPageCraft = 1;
constexpr uint32_t kPageUpgrade = 2;
constexpr int64_t kNativeTypeCraft = 1;
constexpr int64_t kNativeTypeUpgrade = 3;

// 组件固定布局策略（调用方不可配置）：主按钮在面板宽 0x1ce 内水平居中、副按钮隐藏。
// 主按钮 rect 来自原生布局实测：y=0x188、尺寸 0xcd×0x40（与 overlay 布局常量同源）。
constexpr UiRect kFixedMainRect{134, 0x188, 0xcd, 0x40};  // 面板局部居中右移 5px

// 0 = 未打开；open/switch_page 成功后递增。
uint64_t g_generation = 0;
uint32_t g_current_page = 0;
bool g_action_enabled = true;
// 原生配方列表状态：prepare_rows 成功后 ready；展开/收起只经 toggle_rows 管理，
// open/switch_page（原生 enter_view 关闭列表）与 end_rows 后复位为收起。
bool g_rows_ready = false;
uint32_t g_page_ids[contracts::kSynthesisMaxPages] = {0, 0, 0, 0};
uint32_t g_page_count = 0;

// 固定布局备份：同一 generation 第一次 apply 前读取主/副按钮的 rect/show/active。
// 副按钮可选（原生 type1 可能没有副按钮）：存在且可读才备份，无效项 restore 跳过。
// adapter 没有 show 读取接口：apply 前原生按钮处于 enter_view 后的可见态，show 按 1 备份。
struct LayoutBackup {
    bool captured = false;
    bool valid = false;  // 主按钮 rect/active 备份成功
    bool secondary_valid = false;
    uint64_t generation = 0;
    UiRect main_rect{};
    int32_t main_active = 0;
    UiRect secondary_rect{};
    int32_t secondary_active = 0;
};
LayoutBackup g_layout;

QolResult port_error(int32_t code, const char* message) {
    return contracts::error(code, message, static_cast<uint32_t>(std::strlen(message)));
}

// 旧 generation 的写入必须失败（contracts/synthesis_panel.h 契约注释）。
QolResult check_generation(uint64_t generation) {
    if (g_generation == 0 || generation != g_generation) {
        return port_error(kQolErrConflict, "synthesis host port: stale generation");
    }
    return contracts::ok();
}

const contracts::QolUiAdapter* ui_api() {
    const auto* sdk = host_sdk();
    return sdk == nullptr ? nullptr : sdk->ui;
}

QolUiHandle find_root(contracts::QolUiRootKind kind) {
    const auto* ui = ui_api();
    if (ui == nullptr || ui->find_root == nullptr) return nullptr;
    QolUiHandle root = nullptr;
    if (!contracts::succeeded(ui->find_root(kind, &root))) return nullptr;
    return root;
}

bool native_type_for_page(uint32_t page_id, int64_t* out_type) {
    if (page_id == kPageCraft) {
        *out_type = kNativeTypeCraft;
        return true;
    }
    if (page_id == kPageUpgrade) {
        *out_type = kNativeTypeUpgrade;
        return true;
    }
    return false;
}

// 原生配方组第 index 行的绝对矩形（与 overlay 的行命中同源：child_at + 绝对矩形，
// 不使用固定屏幕坐标）。
bool page_row_rect(int32_t index, UiRect* out) {
    const auto* ui = ui_api();
    QolUiHandle group = find_root(contracts::QolUiRootKind::kMixRecipeGroup);
    if (ui == nullptr || ui->child_at == nullptr || ui->control_absolute_rect == nullptr ||
        group == nullptr) {
        return false;
    }
    QolUiHandle row = nullptr;
    if (!contracts::succeeded(ui->child_at(group, static_cast<uint32_t>(index), &row)) ||
        row == nullptr) {
        return false;
    }
    return contracts::succeeded(ui->control_absolute_rect(row, out));
}

void reset_rows_state() {
    g_rows_ready = false;
    g_page_count = 0;
    for (uint32_t& page : g_page_ids) page = 0;
}

void clear_all_state() {
    g_generation = 0;
    g_current_page = 0;
    g_action_enabled = true;
    reset_rows_state();
    g_layout = {};
}

// ---- SynthesisHostPort 实现 ----

QolResult port_open(void* host, uint32_t initial_page_id, uint64_t* out_generation) {
    (void)host;
    if (out_generation == nullptr) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: out_generation is null");
    }
    int64_t native_type = 0;
    if (!native_type_for_page(initial_page_id, &native_type)) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: unknown page id");
    }
    const auto* port = write_port();
    if (port == nullptr || port->enter_view == nullptr) {
        return port_error(kQolErrNotReady, "synthesis host port: enter_view unavailable");
    }
    if (!contracts::succeeded(port->enter_view(native_type))) {
        return port_error(kQolErrNotReady, "synthesis host port: enter_view failed");
    }
    ++g_generation;
    g_current_page = initial_page_id;
    reset_rows_state();  // 原生 enter_view 关闭配方列表
    *out_generation = g_generation;
    return contracts::ok();
}

QolResult port_close(void* host, uint64_t generation) {
    (void)host;
    (void)generation;
    // 不关闭游戏面板；只清理本 port 的 generation/列表/page_ids/布局备份状态。
    clear_all_state();
    return contracts::ok();
}

QolResult port_switch_page(void* host, uint64_t generation, uint32_t page_id,
                           uint64_t* out_new_generation) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    if (out_new_generation == nullptr) {
        return port_error(kQolErrInvalidArgument,
                          "synthesis host port: out_new_generation is null");
    }
    int64_t native_type = 0;
    if (!native_type_for_page(page_id, &native_type)) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: unknown page id");
    }
    const auto* port = write_port();
    if (port == nullptr || port->enter_view == nullptr) {
        return port_error(kQolErrNotReady, "synthesis host port: enter_view unavailable");
    }
    if (!contracts::succeeded(port->enter_view(native_type))) {
        // 失败不改 generation、不更新当前页。
        return port_error(kQolErrNotReady, "synthesis host port: enter_view failed");
    }
    ++g_generation;
    g_current_page = page_id;
    reset_rows_state();  // 原生 enter_view 关闭配方列表
    *out_new_generation = g_generation;
    return contracts::ok();
}

QolResult port_prepare_rows(void* host, uint64_t generation, const uint32_t* page_ids,
                            uint32_t page_count, uint32_t* out_row_text_ids) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    if (page_ids == nullptr || out_row_text_ids == nullptr || page_count == 0 ||
        page_count > contracts::kSynthesisMaxPages) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: bad rows arguments");
    }
    if (!craft_prepare_page_recipe_list(page_count, out_row_text_ids, page_count)) {
        return port_error(kQolErrNotReady, "synthesis host port: prepare page list failed");
    }
    for (uint32_t i = 0; i < page_count; ++i) g_page_ids[i] = page_ids[i];
    g_page_count = page_count;
    g_rows_ready = true;
    return contracts::ok();
}

QolResult port_toggle_rows(void* host, uint64_t generation, uint8_t open) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    // 幂等强制开合（craft_ui_write_port v1.6）：open=0 时已收起则无操作，不产生反向 toggle。
    if (!craft_set_page_recipe_list_open(open != 0)) {
        return port_error(kQolErrNotReady,
                          "synthesis host port: recipe list control unavailable");
    }
    return contracts::ok();
}

QolResult port_end_rows(void* host, uint64_t generation) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    craft_end_page_recipe_list();
    g_rows_ready = false;
    return contracts::ok();
}

QolResult port_row_hit(void* host, uint64_t generation, int64_t x, int64_t y,
                       uint32_t* out_page_id) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    if (out_page_id == nullptr) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: out_page_id is null");
    }
    // 只在列表展开且行已 prepare 时命中；展开状态必须读原生 IsOn，因为箭头仍是原生控件。
    if (!g_rows_ready || g_page_count == 0 || !craft_page_recipe_list_is_open()) {
        return port_error(kQolErrNotFound, "synthesis host port: rows not hit");
    }
    for (uint32_t i = 0; i < g_page_count; ++i) {
        UiRect rect{};
        if (!page_row_rect(static_cast<int32_t>(i), &rect)) continue;
        if (x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h) {
            *out_page_id = g_page_ids[i];
            return contracts::ok();
        }
    }
    return port_error(kQolErrNotFound, "synthesis host port: rows not hit");
}

QolResult port_row_control_hit(void* host, uint64_t generation, void* control,
                               uint32_t* out_page_id) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    if (control == nullptr || out_page_id == nullptr) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: bad row control");
    }
    int32_t index = -1;
    if (!craft_page_recipe_row_index(control, &index)) {
        return port_error(kQolErrNotFound, "synthesis host port: not a page row");
    }
    if (index < 0 || static_cast<uint32_t>(index) >= g_page_count) {
        return port_error(kQolErrNotFound, "synthesis host port: row index out of pages");
    }
    *out_page_id = g_page_ids[static_cast<uint32_t>(index)];
    return contracts::ok();
}

QolResult port_write_slot(void* host, uint64_t generation, const SynthesisSlotState* slot) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    if (slot == nullptr || slot->struct_size != sizeof(SynthesisSlotState)) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: bad slot state");
    }
    // 只写组件需要的固定需求材料展示；原生槽位的放入/移除仍由原生路径完成。
    if (slot->role != SynthesisSlotRole::kRequiredMaterial) return contracts::ok();
    if (g_current_page != kPageUpgrade) return contracts::ok();
    if (slot->item_id < 0 || slot->required < 0 || slot->required > 0xffff) {
        return port_error(kQolErrInvalidArgument,
                          "synthesis host port: bad required material arguments");
    }
    log_message(kLogDebug, "synthesis host slot write page=%u slot=%u item=%d need=%d",
                slot->page_id, slot->slot_id, slot->item_id, slot->required);
    if (!craft_set_upgrade_material_slot(static_cast<uint32_t>(slot->item_id),
                                         static_cast<uint16_t>(slot->required))) {
        return port_error(kQolErrNotReady,
                          "synthesis host port: set upgrade material slot failed");
    }
    return contracts::ok();
}

QolResult port_set_action_enabled(void* host, uint64_t generation, uint8_t enabled) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    // v1 只记录状态；原生按钮 active 由组件经 apply_fixed_layout/原生路径管理。
    g_action_enabled = enabled != 0;
    return contracts::ok();
}

QolResult port_set_action_label(void* host, uint64_t generation, uint32_t page_id,
                                const char* label) {
    (void)host;
    (void)page_id;  // 标签写在唯一的主按钮上，页面由组件语义决定。
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    if (label == nullptr) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: label is null");
    }
    // 标签是可选文本：主按钮缺失/写入失败都不阻塞 start，按 Ok 返回。
    const auto* ui = ui_api();
    QolUiHandle main_btn = find_root(contracts::QolUiRootKind::kMixCraftButton);
    if (ui == nullptr || ui->set_text == nullptr || main_btn == nullptr) {
        return contracts::ok();
    }
    (void)ui->set_text(main_btn, label);
    return contracts::ok();
}

QolResult port_apply_fixed_layout(void* host, uint64_t generation, uint32_t page_id) {
    (void)host;
    (void)page_id;  // 固定策略与页无关：两页都是主按钮居中、副按钮隐藏。
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    const auto* ui = ui_api();
    if (ui == nullptr || ui->find_root == nullptr || ui->set_rect == nullptr ||
        ui->get_rect == nullptr || ui->control_absolute_rect == nullptr ||
        ui->set_control_show == nullptr || ui->set_control_active == nullptr ||
        ui->control_active == nullptr) {
        return port_error(kQolErrNotReady, "synthesis host port: ui adapter incomplete");
    }
    // 主按钮必须存在；副按钮可选（原生 type1 可能没有副按钮）。
    QolUiHandle main_btn = find_root(contracts::QolUiRootKind::kMixCraftButton);
    if (main_btn == nullptr) {
        return port_error(kQolErrNotReady, "synthesis host port: craft button not found");
    }
    QolUiHandle secondary = find_root(contracts::QolUiRootKind::kMixSecondaryButton);
    if (!g_layout.captured || g_layout.generation != generation) {
        UiRect main_rect{};
        int32_t main_active = 0;
        if (!contracts::succeeded(ui->get_rect(main_btn, &main_rect)) ||
            !contracts::succeeded(ui->control_active(main_btn, &main_active))) {
            return port_error(kQolErrNotReady, "synthesis host port: layout backup unavailable");
        }
        g_layout.captured = true;
        g_layout.valid = true;
        g_layout.generation = generation;
        g_layout.main_rect = main_rect;
        g_layout.main_active = main_active;
        g_layout.secondary_valid = false;
        if (secondary != nullptr) {
            UiRect secondary_rect{};
            int32_t secondary_active = 0;
            if (contracts::succeeded(ui->get_rect(secondary, &secondary_rect)) &&
                contracts::succeeded(ui->control_active(secondary, &secondary_active))) {
                g_layout.secondary_valid = true;
                g_layout.secondary_rect = secondary_rect;
                g_layout.secondary_active = secondary_active;
            }
        }
    }
    // 原生按钮的父容器不一定是面板根：直接写局部 x=129 会相对父容器偏移，
    // 真机出现 abs.x 远小于面板中心。用「当前局部 rect + 当前 abs 原点」换算到
    // 面板坐标系的目标绝对位置，再写回局部 rect。
    UiRect main_rect{};
    UiRect main_abs{};
    UiRect panel_abs{};
    UiRect menu_abs{};
    const QolUiHandle panel = find_root(contracts::QolUiRootKind::kMixPanelRoot);
    const QolUiHandle menu = find_root(contracts::QolUiRootKind::kMixMenuRoot);
    const bool have_panel =
        panel != nullptr &&
        contracts::succeeded(ui->control_absolute_rect(panel, &panel_abs));
    const bool have_menu =
        menu != nullptr &&
        contracts::succeeded(ui->control_absolute_rect(menu, &menu_abs));
    const bool have_current =
        contracts::succeeded(ui->get_rect(main_btn, &main_rect)) &&
        contracts::succeeded(ui->control_absolute_rect(main_btn, &main_abs));
    // 原生按钮父容器是 UIGameMenu 根，不是左侧面板；但它的局部 x=129 对应左侧
    // 合成面板的居中位置。此前按 absolute rect 反算会把按钮推到整个界面中心；
    // 真机截图已确认，这里直接写原生面板局部布局，不再做 abs→parent 反算。
    UiRect target = kFixedMainRect;
    log_message(kLogDebug,
                "synthesis host layout geom panel=%lld,%lld,%lld,%lld "
                "menu=%lld,%lld,%lld,%lld main_local=%lld,%lld main_abs=%lld,%lld "
                "target=%lld,%lld",
                static_cast<long long>(panel_abs.x), static_cast<long long>(panel_abs.y),
                static_cast<long long>(panel_abs.w), static_cast<long long>(panel_abs.h),
                static_cast<long long>(menu_abs.x), static_cast<long long>(menu_abs.y),
                static_cast<long long>(menu_abs.w), static_cast<long long>(menu_abs.h),
                static_cast<long long>(main_rect.x), static_cast<long long>(main_rect.y),
                static_cast<long long>(main_abs.x), static_cast<long long>(main_abs.y),
                static_cast<long long>(target.x), static_cast<long long>(target.y));
    if (!contracts::succeeded(ui->set_rect(main_btn, target)) ||
        !contracts::succeeded(ui->set_control_show(main_btn, 1)) ||
        !contracts::succeeded(ui->set_control_active(main_btn, 1))) {
        return port_error(kQolErrNotReady, "synthesis host port: fixed layout write failed");
    }
    if (secondary != nullptr) {
        (void)ui->set_control_show(secondary, 0);
        (void)ui->set_control_active(secondary, 0);
    }
    UiRect actual{};
    if (ui->control_absolute_rect != nullptr &&
        contracts::succeeded(ui->control_absolute_rect(main_btn, &actual))) {
        log_message(kLogDebug, "synthesis host layout main abs=%lld,%lld,%lld,%lld secondary=%d",
                    static_cast<long long>(actual.x), static_cast<long long>(actual.y),
                    static_cast<long long>(actual.w), static_cast<long long>(actual.h),
                    secondary != nullptr ? 1 : 0);
    }
    return contracts::ok();
}

QolResult port_restore_fixed_layout(void* host, uint64_t generation) {
    (void)host;
    if (!g_layout.captured) return contracts::ok();
    // 旧 generation / 无效备份：只清备份，不写控件。
    if (g_layout.generation != generation || !g_layout.valid) {
        g_layout = {};
        return contracts::ok();
    }
    const auto* ui = ui_api();
    if (ui == nullptr || ui->find_root == nullptr || ui->set_rect == nullptr ||
        ui->set_control_show == nullptr || ui->set_control_active == nullptr) {
        g_layout = {};
        return contracts::ok();
    }
    QolUiHandle main_btn = find_root(contracts::QolUiRootKind::kMixCraftButton);
    const bool secondary_valid = g_layout.secondary_valid;
    const UiRect main_rect = g_layout.main_rect;
    const UiRect secondary_rect = g_layout.secondary_rect;
    const auto main_active = static_cast<uint8_t>(g_layout.main_active);
    const auto secondary_active = static_cast<uint8_t>(g_layout.secondary_active);
    g_layout = {};  // 本 generation 的恢复只执行一次
    if (main_btn == nullptr) {
        // 主按钮已重建/不可证明：跳过，不写猜测地址。
        return contracts::ok();
    }
    // show 备份为 1（无 show 读取接口；apply 前原生按钮处于 enter_view 后的可见态）。
    (void)ui->set_rect(main_btn, main_rect);
    (void)ui->set_control_show(main_btn, 1);
    (void)ui->set_control_active(main_btn, main_active);
    if (secondary_valid) {
        QolUiHandle secondary = find_root(contracts::QolUiRootKind::kMixSecondaryButton);
        if (secondary != nullptr) {
            (void)ui->set_rect(secondary, secondary_rect);
            (void)ui->set_control_show(secondary, 1);
            (void)ui->set_control_active(secondary, secondary_active);
        }
    }
    return contracts::ok();
}

QolResult port_capture_bag(void* host, uint64_t generation, int32_t* out_bag) {
    (void)host;
    // start 流程允许在 open 之前读袋（此时 generation==0）：仅非零 generation 校验新旧。
    if (generation != 0) {
        const QolResult gen = check_generation(generation);
        if (!contracts::succeeded(gen)) return gen;
    }
    if (out_bag == nullptr) {
        return port_error(kQolErrInvalidArgument, "synthesis host port: out_bag is null");
    }
    if (!craft_read_current_bag(out_bag)) {
        return port_error(kQolErrNotReady, "synthesis host port: read current bag failed");
    }
    return contracts::ok();
}

QolResult port_restore_bag(void* host, uint64_t generation, int32_t bag) {
    (void)host;
    const QolResult gen = check_generation(generation);
    if (!contracts::succeeded(gen)) return gen;
    if (!craft_set_current_bag(bag)) {
        return port_error(kQolErrNotReady, "synthesis host port: set current bag failed");
    }
    craft_refresh_inventory_preserving_bag();
    return contracts::ok();
}

constexpr SynthesisHostPort make_port() {
    SynthesisHostPort port{};
    port.struct_size = sizeof(SynthesisHostPort);
    port.major = contracts::kSynthesisPanelVersionMajor;
    port.minor = contracts::kSynthesisPanelVersionMinor;
    port.host = nullptr;
    port.open = &port_open;
    port.close = &port_close;
    port.switch_page = &port_switch_page;
    port.prepare_rows = &port_prepare_rows;
    port.toggle_rows = &port_toggle_rows;
    port.end_rows = &port_end_rows;
    port.row_hit = &port_row_hit;
    port.row_control_hit = &port_row_control_hit;
    port.write_slot = &port_write_slot;
    port.set_action_enabled = &port_set_action_enabled;
    port.set_action_label = &port_set_action_label;
    port.apply_fixed_layout = &port_apply_fixed_layout;
    port.restore_fixed_layout = &port_restore_fixed_layout;
    port.capture_bag = &port_capture_bag;
    port.restore_bag = &port_restore_bag;
    return port;
}

constexpr SynthesisHostPort g_port = make_port();

constexpr bool port_pointers_complete(const SynthesisHostPort& port) {
    return port.struct_size == sizeof(SynthesisHostPort) && port.open != nullptr &&
           port.close != nullptr && port.switch_page != nullptr &&
           port.prepare_rows != nullptr && port.toggle_rows != nullptr &&
           port.end_rows != nullptr && port.row_hit != nullptr &&
           port.row_control_hit != nullptr && port.write_slot != nullptr &&
           port.set_action_enabled != nullptr && port.set_action_label != nullptr &&
           port.apply_fixed_layout != nullptr && port.restore_fixed_layout != nullptr &&
           port.capture_bag != nullptr && port.restore_bag != nullptr &&
           port.major == contracts::kSynthesisPanelVersionMajor &&
           port.minor == contracts::kSynthesisPanelVersionMinor;
}

static_assert(port_pointers_complete(g_port),
              "synthesis host port: all function pointers must be set");

}  // namespace

const contracts::SynthesisHostPort* synthesis_host_port() { return &g_port; }

void reset_synthesis_host_port() { clear_all_state(); }

}  // namespace qol::features::custom_recipe::ui
