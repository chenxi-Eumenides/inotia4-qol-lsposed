#include "overlay.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../../contracts/synthesis_panel.h"
#include "../../../contracts/ui.h"
#include "../result/feature.h"
#include "feature.h"
#include "runtime.h"
#include "synthesis_host_port.h"

namespace qol::features::custom_recipe::ui {
namespace {

constexpr uint32_t kPageCraft = 1;
constexpr uint32_t kPageUpgrade = 2;
// 原生 type1 的三格配方记录；进入 QoL 合成页时把 mixType 归到这个中性记录，
// 避免沿用原生符文/快捷锻造变体配方（其弹窗和描述会继续按变体逻辑生效）。
constexpr uint32_t kNeutralCraftMixType = 12;
// UIMix 的 [+0x100+type*8] 是“配方行索引”，不是 RECIPEBASE 记录号。
// type1 行序表第 0 行对应记录 12；把 12 当行号写入会让原生菜单查表越界。
constexpr int64_t kNeutralCraftRecipeRow = 0;

QolResult callback_error(int32_t code, const char* message) {
    return contracts::error(code, message, static_cast<uint32_t>(std::strlen(message)));
}

contracts::QolUiHandle g_entry_view = nullptr;
contracts::UiRect g_entry_rect{};
bool g_entry_down = false;
bool g_pending_start = false;
bool g_active = false;
bool g_action_dirty = false;
contracts::SynthesisSession g_session = nullptr;
char g_desc_text[512] = {};
// 入口绑定记录：创建时的合成界面 type 与挂载根句柄。type 或挂载根变化说明入口
// 已不属于当前界面，必须先销毁再按条件重建；不能只依赖 stale 检查（旧句柄可能
// 仍存活，但语义上属于上一个界面的入口）。
int64_t g_entry_type = -1;
contracts::QolUiHandle g_entry_root = nullptr;
uint32_t g_entry_generation = 0;
// 覆盖页进入前的 type1 标量快照：只在会话内首次进入合成页时记录一次。之后当前值
// 都是覆盖页写入值，重拍会把快照污染成自己的写入值，退出恢复就失去意义。
bool g_scalar_saved = false;
int64_t g_saved_type1_row = 0;
uint32_t g_saved_mix_type = 0;

const contracts::QolUiComponents* components() {
    const auto* sdk = host_sdk();
    if (sdk == nullptr || sdk->capabilities.require == nullptr) return nullptr;
    const void* iface = nullptr;
    if (!contracts::succeeded(sdk->capabilities.require(
            contracts::kUiComponentsCapabilityId,
            {contracts::kUiContractMajor, contracts::kUiContractMinor}, &iface))) {
        return nullptr;
    }
    return static_cast<const contracts::QolUiComponents*>(iface);
}

const contracts::SynthesisPanelApi* synthesis_api() {
    static const contracts::SynthesisPanelApi* cached = nullptr;
    if (cached != nullptr) return cached;
    const auto* sdk = host_sdk();
    if (sdk == nullptr || sdk->capabilities.require == nullptr) return nullptr;
    const void* iface = nullptr;
    if (!contracts::succeeded(sdk->capabilities.require(
            contracts::kSynthesisPanelCapabilityId,
            {contracts::kSynthesisPanelVersionMajor, contracts::kSynthesisPanelVersionMinor},
            &iface)) ||
        iface == nullptr) {
        return nullptr;
    }
    cached = static_cast<const contracts::SynthesisPanelApi*>(iface);
    return cached;
}

const contracts::QolUiAdapter* ui_api() {
    const auto* sdk = host_sdk();
    return sdk == nullptr ? nullptr : sdk->ui;
}

contracts::QolUiHandle find_root(contracts::QolUiRootKind kind) {
    const auto* sdk = host_sdk();
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->find_root == nullptr) return nullptr;
    contracts::QolUiHandle root = nullptr;
    if (!contracts::succeeded(sdk->ui->find_root(kind, &root))) return nullptr;
    return root;
}

bool control_abs(contracts::QolUiHandle handle, contracts::UiRect* out) {
    const auto* sdk = host_sdk();
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->control_absolute_rect == nullptr) {
        return false;
    }
    return contracts::succeeded(sdk->ui->control_absolute_rect(handle, out));
}

bool handle_is_child(contracts::QolUiRootKind root_kind, contracts::QolUiHandle handle) {
    if (handle == nullptr) return false;
    const auto* sdk = host_sdk();
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->child_count == nullptr ||
        sdk->ui->child_at == nullptr) {
        return false;
    }
    contracts::QolUiHandle parent = find_root(root_kind);
    if (parent == nullptr) return false;
    uint32_t count = 0;
    if (!contracts::succeeded(sdk->ui->child_count(parent, &count)) || count > 4096) return false;
    for (uint32_t i = 0; i < count; ++i) {
        contracts::QolUiHandle child = nullptr;
        if (!contracts::succeeded(sdk->ui->child_at(parent, i, &child))) return false;
        if (child == handle) return true;
    }
    return false;
}

void entry_action(void*, uint32_t) {
    log_message(1, "overlay entry clicked");
    g_pending_start = true;
}

bool point_in_entry(int64_t x, int64_t y) {
    return x >= g_entry_rect.x && x < g_entry_rect.x + g_entry_rect.w &&
           y >= g_entry_rect.y && y < g_entry_rect.y + g_entry_rect.h;
}

// 入口只在 type1（宝石合成）与 type3（混沌合成；升阶借用其布局）菜单提供。
// type0 药水、type2 装备继承、type4 传说装备与未知值必须完全隔离：不给变体自带
// 合成界面注入 QoL 入口，也不让入口事件/绘制链被变体流程触发。
bool entry_type_supported(int64_t type) { return type == 1 || type == 3; }

bool entry_view_is_live() {
    // 入口可能挂在 kMixPanelRoot（面板局部坐标）或旧的 kUiRoot；两处都查，
    // 否则父级切换后会被误判为 stale，每帧重建且不绘制。
    return handle_is_child(contracts::QolUiRootKind::kMixPanelRoot, g_entry_view) ||
           handle_is_child(contracts::QolUiRootKind::kUiRoot, g_entry_view);
}

void destroy_entry(const char* reason) {
    if (g_entry_view == nullptr) {
        g_entry_type = -1;
        g_entry_root = nullptr;
        return;
    }
    // 入口销毁是一次界面状态转换（打开合成视图/切 type/停用），不是逐帧事件；
    // 记录转换时的 type、panel_state 与原因供日志回放。
    log_message(kLogInfo, "uninstall entry type=%lld panel_state=%d reason=%s",
                static_cast<long long>(g_entry_type), craft_panel_state(), reason);
    const auto* c = components();
    if (c != nullptr) {
        // 菜单组销毁/重建后旧句柄可能已被游戏释放；只有仍在本组子链表里才允许 delete。
        if (!entry_view_is_live()) {
            if (c->forget_native != nullptr) (void)c->forget_native(g_entry_view);
        } else if (c->view_destroy != nullptr) {
            (void)c->view_destroy(g_entry_view);
        }
    }
    g_entry_view = nullptr;
    g_entry_down = false;
    g_entry_type = -1;
    g_entry_root = nullptr;
}

bool ensure_entry(int64_t ui_type) {
    // 防御性复查：调用方（overlay_process_impl）已按 type/开关门控，这里兜底
    // type0/2/4、未知值与功能关闭，防止新增调用路径绕过门控注入入口。
    if (!entry_type_supported(ui_type)) return false;
    const auto* c = components();
    if (c == nullptr || c->view_create == nullptr || !enabled()) return false;
    // 入口锚定主面板右上角：蓝框为手绘观感，只需位于界面内且与面板和谐对称。
    // 不能挂 kMixMenuRoot：入口在菜单组矩形上方，TouchHandle 不会递归到组外子控件。
    contracts::QolUiHandle panel = find_root(contracts::QolUiRootKind::kMixPanelRoot);
    if (panel == nullptr) return false;
    if (g_entry_view != nullptr) {
        if (g_entry_type != ui_type || g_entry_root != panel) {
            // type 或挂载根变化：入口语义已不属于当前界面，先销毁；条件仍满足时
            // 下一行 ensure 重建（create 路径在函数尾部）。
            destroy_entry("binding_changed");
        } else if (entry_view_is_live()) {
            return true;
        } else {
            // 面板关闭/重建后旧控件可能已由游戏释放：只注销记录，绝不 delete。
            log_message(kLogInfo, "uninstall entry type=%lld panel_state=%d reason=stale",
                        static_cast<long long>(g_entry_type), craft_panel_state());
            if (c->forget_native != nullptr) (void)c->forget_native(g_entry_view);
            g_entry_view = nullptr;
            g_entry_down = false;
            g_entry_type = -1;
            g_entry_root = nullptr;
        }
    }
    contracts::QolUiHandle parent = panel;
    contracts::UiRect panel_abs{};
    if (!control_abs(panel, &panel_abs)) return false;
    // 标题框高 55（菜单组 y=55），右缘按可见描边内缩 22。入口按用户口径：
    // 左 = 「融合器」文字右缘 +5，右 = 标题框右缘 -3，上 = 标题框顶 +2。
    const int64_t frame_h = 55;
    int32_t title_width = 0;
    const auto* sdk = host_sdk();
    if (sdk != nullptr && sdk->ui != nullptr && sdk->ui->text_width != nullptr &&
        sdk->ui->minor >= 40) {
        (void)sdk->ui->text_width("融合器", 1, &title_width);
    }
    if (title_width <= 0 || title_width > 200) title_width = 78;  // 3 字默认宽度回退
    const int64_t title_right_local = panel_abs.w / 2 + title_width / 2;
    const int64_t x_local = title_right_local + 5;
    // 右边界让开原生下拉箭头：入口覆盖箭头会吞掉其点击。箭头缺失时退回标题框内缩。
    int64_t right_limit = panel_abs.w - 25;
    contracts::UiRect arrow_abs{};
    contracts::QolUiHandle arrow = find_root(contracts::QolUiRootKind::kMixArrowButton);
    if (arrow != nullptr && control_abs(arrow, &arrow_abs)) {
        const int64_t arrow_left_local = arrow_abs.x - panel_abs.x;
        if (arrow_left_local > x_local + 60) right_limit = arrow_left_local - 5;
    }
    const int64_t entry_w = right_limit - x_local;
    const int64_t y_local = 2;
    const int64_t entry_h = frame_h - 4;
    if (entry_w <= 0 || entry_h <= 0) return false;
    // 文本用「QoL」：当前字体下「QoL合成」会截断；decorated 需要标签区同时容纳
    // 3 个字宽与一行字高，150×48 以下在部分机型会 font does not fit。
    // flags bit2 = decorated：core.custom_ui 绘制原生外观并严格填满 rect。
    const contracts::UiViewNode node{
        1, contracts::UiViewNodeKind::kAction,
        {0, 0, entry_w, entry_h}, "QoL", 0xFFF2E8D5u, 2,
        -1, -1, -1, 4, 1, 1};
    contracts::UiViewDesc desc{};
    desc.struct_size = sizeof(desc);
    desc.rect = {x_local, y_local, entry_w, entry_h};
    g_entry_rect = {panel_abs.x + x_local, panel_abs.y + y_local, entry_w, entry_h};
    desc.panel_color = 0;
    desc.nodes = &node;
    desc.node_count = 1;
    desc.on_action = &entry_action;
    static bool ensure_logged = false;
    if (!ensure_logged) {
        ensure_logged = true;
        log_message(1,
                    "overlay entry ensure begin parent=panel local=%lld,%lld size=%lldx%lld "
                    "panel=%lld,%lld,%lld,%lld title_w=%d",
                    static_cast<long long>(desc.rect.x), static_cast<long long>(desc.rect.y),
                    static_cast<long long>(entry_w), static_cast<long long>(entry_h),
                    static_cast<long long>(panel_abs.x), static_cast<long long>(panel_abs.y),
                    static_cast<long long>(panel_abs.w), static_cast<long long>(panel_abs.h),
                    title_width);
    }
    const QolResult ensured = c->view_create(&desc, parent, &g_entry_view);
    if (!contracts::succeeded(ensured) || g_entry_view == nullptr) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            log_message(2, "overlay entry ensure failed code=%d reason=%s",
                        static_cast<int>(ensured.code),
                        ensured.message != nullptr ? ensured.message : "unknown");
        }
        g_entry_view = nullptr;
        return false;
    }
    g_entry_type = ui_type;
    g_entry_root = panel;
    ++g_entry_generation;
    contracts::UiRect actual{};
    const auto* ui = sdk == nullptr ? nullptr : sdk->ui;
    if (ui != nullptr && ui->control_absolute_rect != nullptr &&
        contracts::succeeded(ui->control_absolute_rect(g_entry_view, &actual))) {
        log_message(kLogInfo,
                    "install entry type=%lld panel_state=%d root=panel actual=%lld,%lld,%lld,%lld",
                    static_cast<long long>(ui_type), craft_panel_state(),
                    static_cast<long long>(actual.x), static_cast<long long>(actual.y),
                    static_cast<long long>(actual.w), static_cast<long long>(actual.h));
    } else {
        log_message(kLogInfo, "install entry type=%lld panel_state=%d root=panel actual=unknown",
                    static_cast<long long>(ui_type), craft_panel_state());
    }
    return true;
}

void draw_entry() {
    const auto* c = components();
    if (c == nullptr || c->view_draw == nullptr || g_entry_view == nullptr) return;
    if (!entry_view_is_live()) return;
    (void)c->view_draw(g_entry_view);
}

void build_desc_text(uint32_t page_id);

// ---- 组件回调 ----

QolResult material_needs_cb(void*, uint32_t page_id, const contracts::SynthesisSlotState* slots,
                            uint32_t slot_count, contracts::SynthesisMaterialNeed* out_needs,
                            uint32_t capacity, uint32_t* out_count) {
    (void)slots;
    (void)slot_count;
    if (out_count == nullptr) {
        return callback_error(kQolErrInvalidArgument, "out_count is null");
    }
    *out_count = 0;
    if (page_id != kPageUpgrade) return contracts::ok();
    const result::CraftResultApi& api = craft_result_api();
    result::CraftMaterialNeedInput in{};
    in.mix_type = craft_mix_type();
    in.item = craft_target_slot_item();
    in.character_level = craft_character_level();
    result::CraftMaterialNeedOutput out{};
    api.material_needs(&in, &out);
    if (out.count <= 0 || out.item_ids[0] == 0) return contracts::ok();
    if (out_needs == nullptr || capacity < 1) {
        return callback_error(kQolErrInvalidArgument, "need capacity is zero");
    }
    out_needs[0].slot_id = 0;
    out_needs[0].item_id = static_cast<int32_t>(out.item_ids[0]);
    out_needs[0].required_count = out.count > 0 ? out.needs[0] : 1;
    *out_count = 1;
    return contracts::ok();
}

QolResult action_enabled_cb(void*, uint32_t, uint8_t* out_enabled) {
    if (out_enabled == nullptr) {
        return callback_error(kQolErrInvalidArgument, "enabled out is null");
    }
    *out_enabled = 1;
    return contracts::ok();
}

QolResult create_product_cb(void*, uint32_t, const contracts::SynthesisSlotState*, uint32_t,
                            void* native_context) {
    execute_primary(native_context);
    return contracts::ok();
}

void page_changed_cb(void*, uint32_t page_id) {
    set_ui_mode(page_id == kPageUpgrade ? UiMode::kUpgrade : UiMode::kCraft);
    bool wrote_neutral = false;
    if (page_id != kPageUpgrade && craft_ui_type() == 1) {
        // 原生 enter_view 只切 type，不重置 mixType/材料格；从符文/快捷锻造切回来时
        // 变体仍会把当前界面识别为自己的配方。先把选中行归到记录 12 对应的行 0，
        // 再写 mixType 并重算；顺序反了会按上一页的 mixType 初始化出错误费用/材料。
        // 只有已实际切到 type1 才写：selected_recipe 虽按 type 分数组，但 mixType 是
        // 全局单值，type 未生效时写会污染当前类型（尤其 type2 装备继承）的合成状态；
        // 对 type1 选中行的改写先快照进入前值，退出时按条件恢复（见 stop_overlay）。
        if (!g_scalar_saved) {
            g_scalar_saved = true;
            g_saved_type1_row = craft_selected_recipe_at(1);
            g_saved_mix_type = craft_mix_type();
        }
        craft_set_selected_recipe_at(1, kNeutralCraftRecipeRow);
        craft_set_mix_type(kNeutralCraftMixType);
        craft_init_mixing_state();
        craft_reset_stuff_item_control();
        select_on_view_enter();
        wrote_neutral = true;
    }
    build_desc_text(page_id);
    log_message(kLogInfo,
                "open overlay page=%u type=%lld write=%d saved_row=%lld saved_mix=%u "
                "desc_hint=%d",
                page_id, craft_ui_type(), wrote_neutral ? 1 : 0,
                static_cast<long long>(g_saved_type1_row), g_saved_mix_type,
                std::strstr(g_desc_text, "&N") != nullptr ? 1 : 0);
}

void build_slots_and_update(const contracts::SynthesisPanelApi* api) {
    if (api == nullptr || g_session == nullptr) return;
    const uint32_t page_id = api->current_page(g_session);
    contracts::SynthesisSlotState slots[contracts::kSynthesisMaxSlots]{};
    uint32_t count = 0;
    if (page_id == kPageCraft) {
        uint16_t categories[3] = {0, 0, 0};
        if (contracts::succeeded(craft_read_stuff_categories(categories))) {
            for (uint32_t i = 0; i < 3; ++i) {
                slots[count].struct_size = sizeof(slots[count]);
                slots[count].page_id = page_id;
                slots[count].slot_id = i;
                slots[count].role = contracts::SynthesisSlotRole::kMaterial;
                slots[count].item_id = static_cast<int32_t>(categories[i]);
                slots[count].count = 1;
                slots[count].required = -1;
                slots[count].identity = 0;
                ++count;
            }
        }
    } else if (page_id == kPageUpgrade) {
        const contracts::QolItemHandle target = craft_target_slot_item();
        int32_t category = -1;
        const auto* facts = item_facts();
        if (target.slot != 0 && target.generation != 0 && facts != nullptr &&
            facts->category != nullptr) {
            (void)facts->category(target, &category);
        }
        slots[count].struct_size = sizeof(slots[count]);
        slots[count].page_id = page_id;
        slots[count].slot_id = 0;
        slots[count].role = contracts::SynthesisSlotRole::kTarget;
        slots[count].item_id = category;
        slots[count].count = 1;
        slots[count].required = -1;
        slots[count].identity = (static_cast<uint64_t>(target.slot) << 32) | target.generation;
        ++count;
    }
    const QolResult updated = api->update(g_session, slots, count);
    if (!contracts::succeeded(updated)) {
        log_message(kLogDebug, "overlay component update failed code=%d", updated.code);
    }
}

// 原生描述最终串仍由游戏文本控制绘制；这里只准备替换字符串。每次进入/切回合成页
// 都独立掷一次 5% 随机；命中后把动态配方提示作为第二行追加到同一字符串。
void build_desc_text(uint32_t page_id) {
    g_desc_text[0] = '\0';
    if (page_id != kPageCraft || craft_panel_state() != 1) return;
    std::snprintf(g_desc_text, sizeof(g_desc_text), "%s", kModuleRecipeDesc);

    const result::CraftResultApi& api = craft_result_api();
    int32_t roll = 100;
    bool hit = false;
    if (api.random_inclusive != nullptr &&
        contracts::succeeded(api.random_inclusive(0, 99, &roll)) && roll < 5) {
        uint16_t items[3] = {0, 0, 0};
        if (api.random_recipe_hint != nullptr && api.random_recipe_hint(items)) {
            const auto* facts = item_facts();
            char names[3][64] = {};
            for (int i = 0; i < 3; ++i) {
                uint32_t len = 0;
                if (facts == nullptr || facts->display_name == nullptr ||
                    !contracts::succeeded(facts->display_name(
                        items[i], names[i], sizeof(names[i]), &len)) ||
                    names[i][0] == '\0') {
                    std::snprintf(names[i], sizeof(names[i]), "#%u", items[i]);
                }
            }
            char hint[192] = {};
            std::snprintf(hint, sizeof(hint), "落叶捎来消息，%s+%s+%s", names[0], names[1],
                          names[2]);
            // &N 是游戏文本域的换行标记；'\n' 不会被 X_TEXTCTRL 当作换行。
            std::snprintf(g_desc_text, sizeof(g_desc_text), "%s&N%s", kModuleRecipeDesc, hint);
            hit = true;
        }
    }
    log_message(kLogInfo, "overlay desc hint roll=%d hit=%d", roll, hit ? 1 : 0);
}

void start_overlay() {
    if (g_active) return;
    const auto* api = synthesis_api();
    const auto* port = synthesis_host_port();
    if (api == nullptr || port == nullptr) {
        log_message(kLogWarn, "overlay start failed reason=component_unavailable");
        return;
    }
    const contracts::SynthesisPageDesc pages[2] = {
        {sizeof(contracts::SynthesisPageDesc), kPageCraft,
         contracts::SynthesisPageKind::kThreeMaterialCraft, "合成", "组合", 0},
        {sizeof(contracts::SynthesisPageDesc), kPageUpgrade,
         contracts::SynthesisPageKind::kJewelTierUp, "升阶", "组合", 0},
    };
    const contracts::SynthesisPanelDesc desc{
        sizeof(contracts::SynthesisPanelDesc), pages, 2, kPageCraft, 0};
    const contracts::SynthesisPanelCallbacks callbacks{
        sizeof(contracts::SynthesisPanelCallbacks),
        &material_needs_cb,
        &action_enabled_cb,
        &create_product_cb,
        &page_changed_cb,
        nullptr,
    };
    // 新会话：在 api->start 之前重置快照标记。page_changed_cb（首次进入合成页）
    // 在 start 期间同步回调，快照必须先于它清零；放在 start 之后会把刚建立的
    // 快照标记误清，退出恢复就永远不触发。
    g_scalar_saved = false;
    set_ui_mode(UiMode::kCraft);
    contracts::SynthesisSession session = nullptr;
    const QolResult result = api->start(&desc, &callbacks, port, &session);
    if (!contracts::succeeded(result) || session == nullptr) {
        log_message(kLogWarn, "overlay start failed code=%d", result.code);
        set_ui_mode(UiMode::kNone);
        return;
    }
    g_session = session;
    g_active = true;
    g_action_dirty = false;
    select_on_view_enter();
    log_message(kLogInfo, "overlay active mode=craft layout=left panel");
}

void stop_overlay() {
    if (!g_active) return;
    // 条件恢复：只处理覆盖页明确临时改写过、且当前值仍是覆盖页写入值的标量
    //（type1 选中行 / 全局 mixType）。材料格与目标格 handle 不恢复：恢复会把覆盖页
    // 的填入状态回灌原生链，c18q 变体（尤其 type2 装备继承）依赖目标格语义，不能猜。
    // 只在当前仍是 type1 时处理：selected_recipe 虽按 type 分数组，但 mixType 是全局
    // 单值，跨 type 写会污染当前类型的合成状态；type != 1 时放弃恢复，type1 行保持
    // 覆盖页写入的中性行（与修复前行为一致，只是不再跨 type 补写）。
    if (g_scalar_saved) {
        if (craft_ui_type() == 1) {
            const bool row_ours = craft_selected_recipe_at(1) == kNeutralCraftRecipeRow;
            const bool mix_ours = craft_mix_type() == kNeutralCraftMixType;
            if (row_ours && g_saved_type1_row != kNeutralCraftRecipeRow) {
                craft_set_selected_recipe_at(1, g_saved_type1_row);
            }
            if (mix_ours && g_saved_mix_type != kNeutralCraftMixType) {
                craft_set_mix_type(g_saved_mix_type);
            }
            if (row_ours || mix_ours) {
                log_message(kLogInfo, "restore type1 row=%lld mix=%u reason=overlay_exit",
                            static_cast<long long>(g_saved_type1_row), g_saved_mix_type);
            }
        } else {
            log_message(kLogInfo, "skip restore type1 reason=type_changed type=%lld",
                        craft_ui_type());
        }
    }
    g_scalar_saved = false;
    const auto* api = synthesis_api();
    if (api != nullptr && g_session != nullptr) {
        const QolResult result = api->stop(g_session);
        if (!contracts::succeeded(result)) {
            log_message(kLogWarn, "overlay stop component code=%d", result.code);
        }
    }
    g_desc_text[0] = '\0';
    g_session = nullptr;
    g_active = false;
    g_action_dirty = false;
    set_ui_mode(UiMode::kNone);
}

void overlay_process_impl() {
    // 入口 type 门控依据每帧读取一次：type0 药水、type2 装备继承、type4 传说装备、
    // 未知值与功能关闭不注入入口并销毁既有入口，保证变体自带合成界面完全隔离。
    const int64_t ui_type = craft_ui_type();
    if (craft_panel_state() == 0) {
        if (g_active) {
            log_message(kLogWarn, "overlay state0 without terminate reason=state0_without_terminate action=stop");
            stop_overlay();
        }
        if (g_pending_start) {
            g_pending_start = false;
            log_message(1, "overlay pending start");
            start_overlay();
        }
        if (!enabled()) {
            destroy_entry("feature_disabled");
            return;
        }
        if (!entry_type_supported(ui_type)) {
            destroy_entry("type_unsupported");
            return;
        }
        (void)ensure_entry(ui_type);
        return;
    }
    // 进入合成视图后入口按钮不再需要；保留会继续占用原生菜单组底部的触摸区。
    destroy_entry("view_open");
    if (!g_active) return;
    const auto* api = synthesis_api();
    if (api == nullptr || g_session == nullptr) return;
    const QolResult processed = api->process(g_session);
    if (!contracts::succeeded(processed)) {
        log_message(kLogDebug, "overlay component process code=%d", processed.code);
    }
    // 业务动作（StartMix/RefreshInvenItem）会重置原生材料组和按钮布局；下一帧安全点
    // 重新应用固定布局/列表，并让 update 强制重写材料需求。
    if (g_action_dirty) {
        g_action_dirty = false;
        const QolResult refreshed = api->refresh(g_session);
        if (!contracts::succeeded(refreshed)) {
            log_message(kLogDebug, "overlay component refresh code=%d", refreshed.code);
        }
    }
    build_slots_and_update(api);
}

}  // namespace

bool overlay_entry_event(uint64_t event, uint64_t param) {
    if (craft_panel_state() != 0 || g_entry_view == nullptr || !entry_view_is_live()) return false;
    constexpr uint64_t kPress = 0x17;
    constexpr uint64_t kRelease = 0x18;
    constexpr uint64_t kMove = 0x19;
    if (event != kPress && event != kRelease && event != kMove) return false;
    const auto* sdk = host_sdk();
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->touch_coordinates == nullptr) return false;
    int64_t x = 0;
    int64_t y = 0;
    if (!contracts::succeeded(sdk->ui->touch_coordinates(param, &x, &y))) return false;
    const bool inside = point_in_entry(x, y);
    if (event == kPress) {
        if (!inside) return false;
        g_entry_down = true;
        return true;
    }
    if (event == kMove) {
        if (!inside) g_entry_down = false;
        return g_entry_down;
    }
    if (g_entry_down) {
        g_entry_down = false;
        if (inside) g_pending_start = true;
        return true;
    }
    return false;
}

void overlay_process() { overlay_process_impl(); }

bool overlay_page_list_event(uint64_t event, uint64_t param) {
    if (!g_active || g_session == nullptr) return false;
    // 只有原生列表展开时才需要坐标命中；否则不解析 Scene_Event 的 param（它不保证是触摸点）。
    if (!craft_page_recipe_list_is_open()) return false;
    constexpr uint64_t kPress = 0x17;
    constexpr uint64_t kRelease = 0x18;
    constexpr uint64_t kMove = 0x19;
    const auto* api = synthesis_api();
    if (api == nullptr) return false;
    const auto* sdk = host_sdk();
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->touch_coordinates == nullptr) return false;
    int64_t x = 0;
    int64_t y = 0;
    if (!contracts::succeeded(sdk->ui->touch_coordinates(param, &x, &y))) return false;
    uint8_t consumed = 0;
    contracts::SynthesisPointerEvent pointer{};
    if (event == kPress) {
        pointer = contracts::SynthesisPointerEvent::kDown;
    } else if (event == kRelease) {
        pointer = contracts::SynthesisPointerEvent::kUp;
    } else if (event == kMove) {
        pointer = contracts::SynthesisPointerEvent::kMove;
    } else {
        return false;
    }
    const QolResult result = api->on_pointer(g_session, pointer, x, y, &consumed);
    return contracts::succeeded(result) && consumed != 0;
}

bool overlay_on_action(void* native_context) {
    if (!g_active || g_session == nullptr) return false;
    const auto* api = synthesis_api();
    if (api == nullptr) return false;
    const QolResult result = api->on_action(g_session, native_context);
    if (!contracts::succeeded(result)) {
        log_message(kLogWarn, "overlay component action code=%d", result.code);
    }
    g_action_dirty = true;
    return true;
}

bool overlay_on_row_control(void* control) {
    if (!g_active || g_session == nullptr) return false;
    const auto* api = synthesis_api();
    if (api == nullptr) return false;
    uint8_t consumed = 0;
    const QolResult result = api->on_row_control(g_session, control, &consumed);
    return contracts::succeeded(result) && consumed != 0;
}

bool overlay_text_lookup(uint32_t text_id, const char** out_text) {
    if (!g_active || g_session == nullptr) return false;
    const auto* api = synthesis_api();
    if (api == nullptr) return false;
    return api->text_lookup(g_session, text_id, out_text) != 0;
}

const char* overlay_description_text() { return g_desc_text; }

void overlay_mark_action_dirty() {
    if (g_active) g_action_dirty = true;
}

void overlay_draw() {
    if (craft_panel_state() == 0) draw_entry();
}

void overlay_terminate() {
    // 在原生 Scene_Terminate_POPUP_SC_MIX 之前调用：控件树仍存活，先停止组件
    // （恢复本代固定布局/袋选），再删除模块入口，避免游戏销毁子树后句柄悬垂。
    stop_overlay();
    destroy_entry("scene_terminate");
    g_pending_start = false;
    g_entry_down = false;
}

void overlay_clear() {
    stop_overlay();
    destroy_entry("clear");
    g_pending_start = false;
    g_entry_down = false;
}

bool overlay_entry_installed() { return g_entry_view != nullptr; }

uint32_t overlay_entry_generation() { return g_entry_generation; }

int64_t overlay_entry_bound_type() { return g_entry_type; }

bool overlay_session_active() { return g_active; }

}  // namespace qol::features::custom_recipe::ui
