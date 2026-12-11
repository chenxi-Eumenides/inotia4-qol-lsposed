#include "game/access/ui_state.h"
#include "game/access/world.h"

#include "game/access/game_access.h"

#include "contracts/popup_enter_alias.h"
#include "contracts/runtime_hooks.h"
#include "contracts/game_ports/ui_write_port.h"
#include "game/adapter_ports/lifecycle_participant_facade.h"
#include "game/access/save.h"
#include "game/json/game_json.h"
#include "contracts/game_cache.h"
#include "game/ops/game_ops_common.h"
#include "game/state/game_state.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace qol::game {
namespace {

thread_local char g_popup_snapshot_failure[256]{};

enum class UiWriteStage : uint8_t {
    kIdle,
    kWaitingForPopupEmpty,
};

struct ActiveUiWrite {
    uint64_t operation_id = 0;
    int32_t kind = -1;
    UiWriteStage stage = UiWriteStage::kIdle;
    int32_t state_id = -1;
    uintptr_t target_vma = 0;
    char panel[64]{};
};

ActiveUiWrite g_active_ui_write{};

constexpr uint32_t kUiWriteMaxAttempts = 60;

// 栈顶 enter VMA 是否为「模块可安全 Pop 的面板」（栏位与 ui_panel_close 一致）。
bool popup_vma_is_panel(uintptr_t vma) {
    switch (vma) {
        case F_PANEL_CHARACTER_INFO_ENTER: case F_PANEL_CHOICE_ENTER: case F_PANEL_INVENTORY_ENTER: case F_PANEL_INPUT_COUNT_ENTER:
        case F_PANEL_MERCENARY_ENTER: case F_PANEL_CRAFT_ENTER: case F_PANEL_NPC_ENTER: case F_PANEL_NPC_QUEST_ENTER:
        case F_PANEL_NPC_REST_ENTER: case F_PANEL_NPC_REVIVE_ENTER: case F_PANEL_OPTIONS_ENTER: case F_PANEL_QUESTS_ENTER:
        case F_PANEL_SAVE_SLOT_ENTER: case F_PANEL_CHAR_SELECT_ENTER: case F_PANEL_SHORTCUT_ENTER: case F_PANEL_SKILLS_ENTER:
        case F_PANEL_SHOP_ENTER: case F_PANEL_SETTINGS_ENTER: case F_PANEL_WIPEOUT_ENTER: case F_PANEL_WORLD_MAP_ENTER:
        case F_PANEL_IN_APP_ENTER: case F_PANEL_DAILY_REWARD_ENTER:
        case F_PANEL_UNK1_ENTER: case F_PANEL_UNK2_ENTER: case F_PANEL_UNK3_ENTER:
        case F_PANEL_UNK4_ENTER: case F_PANEL_UNK5_ENTER:
            return true;
        default:
            return false;
    }
}

uint32_t popup_stack_count() {
    if (g_popup_stack == nullptr) return 0;
    return *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(g_popup_stack) + 8);
}

UiWriteResult pack_result(const std::string& body) {
    UiWriteResult out{};
    const size_t size = body.size() < sizeof(out.text) ? body.size() : sizeof(out.text);
    if (size > 0) std::memcpy(out.text, body.data(), size);
    out.size = static_cast<uint32_t>(size);
    return out;
}

bool is_switchable_panel_vma(uintptr_t vma) {
    switch (vma) {
        case F_PANEL_CHARACTER_INFO_ENTER: case F_PANEL_INVENTORY_ENTER:
        case F_PANEL_MERCENARY_ENTER: case F_PANEL_QUESTS_ENTER:
        case F_PANEL_CRAFT_ENTER: case F_PANEL_NPC_REST_ENTER:
        case F_PANEL_NPC_REVIVE_ENTER: case F_PANEL_OPTIONS_ENTER:
        case F_PANEL_SAVE_SLOT_ENTER: case F_PANEL_CHAR_SELECT_ENTER:
        case F_PANEL_SHORTCUT_ENTER: case F_PANEL_SKILLS_ENTER:
        case F_PANEL_SHOP_ENTER: case F_PANEL_SETTINGS_ENTER:
        case F_PANEL_WORLD_MAP_ENTER: case F_PANEL_IN_APP_ENTER:
        case F_PANEL_DAILY_REWARD_ENTER:
        case F_PANEL_UNK1_ENTER: case F_PANEL_UNK2_ENTER:
        case F_PANEL_UNK3_ENTER: case F_PANEL_UNK4_ENTER:
        case F_PANEL_UNK5_ENTER:
            return true;
        default:
            return false;
    }
}

void restore_hud_after_pop() {
    if (g_base == 0) return;
    uint8_t** hud_gate = reinterpret_cast<uint8_t**>(g_base + G_HUD_GATE_GOT_VMA);
    if (hud_gate != nullptr && *hud_gate != nullptr) **hud_gate = 1;
}

QolResult write_body(const std::string& body, int32_t result_code, char* out,
                     uint32_t capacity, uint32_t* out_size) {
    if (out == nullptr || out_size == nullptr || body.size() > capacity) {
        return contracts::error(kQolErrInternal, "UI write result buffer too small", 32);
    }
    if (!body.empty()) std::memcpy(out, body.data(), body.size());
    *out_size = static_cast<uint32_t>(body.size());
    if (result_code == kQolOk) return contracts::ok();
    const char* message = result_code == kQolErrTimeout ? "panel close pending" : "ui write failed";
    return contracts::error(result_code, message, static_cast<uint32_t>(std::strlen(message)));
}

QolResult finish_ui_write(uint64_t operation_id, const UiWriteResult& result, char* out,
                          uint32_t capacity, uint32_t* out_size) {
    const std::string body = result.str();
    const bool succeeded = body.find("\"ok\":false") == std::string::npos;
    if (g_active_ui_write.operation_id == operation_id) g_active_ui_write = ActiveUiWrite{};
    return write_body(body, succeeded ? kQolOk : kQolErrInternal, out, capacity, out_size);
}

QolResult wait_for_popup_step(uint64_t operation_id, uint32_t attempt, char* out,
                              uint32_t capacity, uint32_t* out_size) {
    if (popup_stack_count() == 0) return contracts::ok();
    if (attempt < kUiWriteMaxAttempts - 1) {
        return contracts::error(kQolErrNotReady, "panel close pending", 19);
    }
    if (g_active_ui_write.operation_id == operation_id) g_active_ui_write = ActiveUiWrite{};
    return write_body(op_err("panel close pending"), kQolErrTimeout, out, capacity, out_size);
}

const char* resolve_open_panel(const std::string& panel, int32_t* out_state_id,
                               uintptr_t* out_target) {
    if (!game_in_world()) return "not in game";
    if (fn_ui_set_popup_process_info == nullptr) return "symbol not resolved";
    if (g_base == 0) return "libgame not ready";
    if (out_state_id == nullptr || out_target == nullptr) return "invalid output";
    std::string name = panel;
    // Accept both bare names and the panel_ form returned by the screen query.
    if (name.rfind("panel_", 0) == 0) name = name.substr(6);
    uintptr_t target = 0;
    if (name == "character_info") target = F_PANEL_CHARACTER_INFO_ENTER;
    else if (name == "choice") target = F_PANEL_CHOICE_ENTER;
    else if (name == "inventory") target = F_PANEL_INVENTORY_ENTER;
    else if (name == "input_count") target = F_PANEL_INPUT_COUNT_ENTER;
    else if (name == "mercenary") target = F_PANEL_MERCENARY_ENTER;
    else if (name == "craft") target = F_PANEL_CRAFT_ENTER;
    else if (name == "npc") target = F_PANEL_NPC_ENTER;
    else if (name == "npc_quest") target = F_PANEL_NPC_QUEST_ENTER;
    else if (name == "npc_rest") target = F_PANEL_NPC_REST_ENTER;
    else if (name == "npc_revive") target = F_PANEL_NPC_REVIVE_ENTER;
    else if (name == "options") target = F_PANEL_OPTIONS_ENTER;
    else if (name == "quests") target = F_PANEL_QUESTS_ENTER;
    else if (name == "save_slot") target = F_PANEL_SAVE_SLOT_ENTER;
    else if (name == "character_select") target = F_PANEL_CHAR_SELECT_ENTER;
    else if (name == "shortcut") target = F_PANEL_SHORTCUT_ENTER;
    else if (name == "skills") target = F_PANEL_SKILLS_ENTER;
    else if (name == "shop") target = F_PANEL_SHOP_ENTER;
    else if (name == "settings") target = F_PANEL_SETTINGS_ENTER;
    else if (name == "wipeout") target = F_PANEL_WIPEOUT_ENTER;
    else if (name == "world_map") target = F_PANEL_WORLD_MAP_ENTER;
    else if (name == "in_app") target = F_PANEL_IN_APP_ENTER;
    else if (name == "daily_reward") target = F_PANEL_DAILY_REWARD_ENTER;
    else return "unknown panel";

    // Direct Push is limited to panels independent of other game context. Other panels can
    // dereference missing NPC, item, or main-menu state; event-owned dialogs/maps stay closed.
    const bool openable = name == "character_info" || name == "inventory" ||
                          name == "mercenary" || name == "quests" || name == "settings" ||
                          name == "skills";
    if (!openable) return "panel requires in-game context";
    uint8_t* list = *reinterpret_cast<uint8_t**>(g_base + G_POPUP_STATE_LIST_GOT_VMA);
    if (list == nullptr) return "state list not ready";
    int32_t state_id = -1;
    if (name == "inventory") state_id = lifecycle_participant_inventory_state_id();
    for (int i = 0; state_id < 0 && i < 27; ++i) {
        const uintptr_t enter = *reinterpret_cast<uintptr_t*>(
            list + i * POPUP_ENTRY_SIZE + POPUP_ENTRY_ENTER);
        if (enter == g_base + target) {
            state_id = i;
            break;
        }
    }
    if (state_id < 0) return "panel state not found";
    *out_state_id = state_id;
    *out_target = target;
    return nullptr;
}

// 转场结果渲染：executed=true 时 out 为完整 op JSON；false 时为 busy/超时纯文本
//（迁移前调用点 `return op_err(result.c_str())`，空串同样进 error 字段，逐字保持）。
std::string render_transition(const QolResult& result, const char* body, uint32_t size) {
    const std::string text(body, size);
    if (!contracts::succeeded(result)) return op_err(text.c_str());
    return text;
}

void main_menu_body(void*, char* out, uint32_t capacity, uint32_t* out_len) {
    fn_gamestate_set_state(4);
    const std::string body = op_ok();
    const size_t size = body.size() < capacity ? body.size() : capacity;
    if (size > 0) std::memcpy(out, body.data(), size);
    *out_len = static_cast<uint32_t>(size);
}

}  // namespace

uintptr_t popup_enter_vma(uintptr_t enter) {
    if (g_base == 0) return 0;
    if (lifecycle_participant_is_inventory_enter(enter)) {
        return F_PANEL_INVENTORY_ENTER;
    }
    const uintptr_t aliased = popup_enter_alias_resolve(enter);
    if (aliased != kPopupEnterAliasNone) return aliased;
    return enter > g_base ? enter - g_base : 0;
}

uintptr_t popup_top_vma() {
    if (g_popup_stack == nullptr || g_base == 0) return 0;
    uint8_t* stk = reinterpret_cast<uint8_t*>(g_popup_stack);
    uint32_t count = *reinterpret_cast<uint32_t*>(stk + POPUP_STACK_COUNT);
    if (count == 0 || count > 27) return 0;
    uint64_t data = *reinterpret_cast<uint64_t*>(stk + POPUP_STACK_DATA);
    if (data == 0) return 0;
    uint8_t* top = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(data)) + (count - 1) * POPUP_ENTRY_SIZE;
    const uintptr_t enter = *reinterpret_cast<uintptr_t*>(top + POPUP_ENTRY_ENTER);
    return popup_enter_vma(enter);
}

bool popup_stack_snapshot(uint32_t* out_count, uintptr_t* out_top_enter_vma) {
    g_popup_snapshot_failure[0] = '\0';
    if (out_count == nullptr || out_top_enter_vma == nullptr || g_popup_stack == nullptr || g_base == 0) {
        std::snprintf(g_popup_snapshot_failure, sizeof(g_popup_snapshot_failure),
                      "g_base=0x%lx g_popup_stack=0x%lx output_valid=%d",
                      static_cast<unsigned long>(g_base),
                      static_cast<unsigned long>(reinterpret_cast<uintptr_t>(g_popup_stack)),
                      out_count != nullptr && out_top_enter_vma != nullptr ? 1 : 0);
        return false;
    }
    auto* stack = reinterpret_cast<uint8_t*>(g_popup_stack);
    const bool count_readable = game_memory_accessible(stack + POPUP_STACK_COUNT,
                                                       sizeof(uint32_t), 'r');
    const bool data_readable = game_memory_accessible(stack + POPUP_STACK_DATA,
                                                      sizeof(uint64_t), 'r');
    if (!count_readable || !data_readable) {
        std::snprintf(g_popup_snapshot_failure, sizeof(g_popup_snapshot_failure),
                      "g_base=0x%lx g_popup_stack=0x%lx count_readable=%d data_readable=%d",
                      static_cast<unsigned long>(g_base),
                      static_cast<unsigned long>(reinterpret_cast<uintptr_t>(g_popup_stack)),
                      count_readable ? 1 : 0, data_readable ? 1 : 0);
        return false;
    }
    const uint32_t count = *reinterpret_cast<uint32_t*>(stack + POPUP_STACK_COUNT);
    if (count > 27) {
        std::snprintf(g_popup_snapshot_failure, sizeof(g_popup_snapshot_failure),
                      "g_base=0x%lx g_popup_stack=0x%lx count=%u upper_bound=27",
                      static_cast<unsigned long>(g_base),
                      static_cast<unsigned long>(reinterpret_cast<uintptr_t>(g_popup_stack)), count);
        return false;
    }
    if (count == 0) {
        *out_count = 0;
        *out_top_enter_vma = 0;
        return true;
    }
    const uint64_t data = *reinterpret_cast<uint64_t*>(stack + POPUP_STACK_DATA);
    if (data == 0) {
        std::snprintf(g_popup_snapshot_failure, sizeof(g_popup_snapshot_failure),
                      "g_base=0x%lx g_popup_stack=0x%lx count=%u data=0",
                      static_cast<unsigned long>(g_base),
                      static_cast<unsigned long>(reinterpret_cast<uintptr_t>(g_popup_stack)), count);
        return false;
    }
    auto* top = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(data)) +
                (count - 1) * POPUP_ENTRY_SIZE;
    const bool top_readable = game_memory_accessible(top + POPUP_ENTRY_ENTER,
                                                      sizeof(uintptr_t), 'r');
    if (!top_readable) {
        std::snprintf(g_popup_snapshot_failure, sizeof(g_popup_snapshot_failure),
                      "g_base=0x%lx g_popup_stack=0x%lx count=%u data=0x%lx top_readable=0",
                      static_cast<unsigned long>(g_base),
                      static_cast<unsigned long>(reinterpret_cast<uintptr_t>(g_popup_stack)), count,
                      static_cast<unsigned long>(data));
        return false;
    }
    const uintptr_t enter = *reinterpret_cast<uintptr_t*>(top + POPUP_ENTRY_ENTER);
    *out_count = count;
    *out_top_enter_vma = popup_enter_vma(enter);
    return true;
}

bool popup_stack_rows(uintptr_t* out_rows, uint32_t capacity, uint32_t* out_count) {
    if (out_count != nullptr) *out_count = 0;
    if (out_rows == nullptr || out_count == nullptr || g_popup_stack == nullptr || g_base == 0)
        return false;
    auto* stack = reinterpret_cast<uint8_t*>(g_popup_stack);
    if (!game_memory_accessible(stack + POPUP_STACK_COUNT, sizeof(uint32_t), 'r') ||
        !game_memory_accessible(stack + POPUP_STACK_DATA, sizeof(uint64_t), 'r')) {
        return false;
    }
    const uint32_t count = *reinterpret_cast<uint32_t*>(stack + POPUP_STACK_COUNT);
    if (count > POPUP_STATE_COUNT || count > capacity) return false;
    if (count == 0) {
        *out_count = 0;
        return true;
    }
    const uint64_t data = *reinterpret_cast<uint64_t*>(stack + POPUP_STACK_DATA);
    if (data == 0) return false;
    auto* rows = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(data));
    if (!game_memory_accessible(rows, count * POPUP_ENTRY_SIZE, 'r')) return false;
    for (uint32_t i = 0; i < count; ++i) {
        out_rows[i] = *reinterpret_cast<uintptr_t*>(rows + i * POPUP_ENTRY_SIZE +
                                                    POPUP_ENTRY_ENTER);
    }
    *out_count = count;
    return true;
}

const char* popup_stack_snapshot_failure() {
    return g_popup_snapshot_failure;
}

const char* top_panel_name() {
    uintptr_t vma = popup_top_vma();
    switch (vma) {
        case F_PANEL_CHARACTER_INFO_ENTER: return "character_info";
        case F_PANEL_CHOICE_ENTER: return "choice";
        case F_PANEL_INVENTORY_ENTER: return "inventory";
        case F_PANEL_INPUT_COUNT_ENTER: return "input_count";
        case F_PANEL_MERCENARY_ENTER: return "mercenary";
        case F_PANEL_CRAFT_ENTER: return "craft";
        case F_PANEL_NPC_ENTER: return "npc";
        case F_PANEL_NPC_QUEST_ENTER: return "npc_quest";
        case F_PANEL_NPC_REST_ENTER: return "npc_rest";
        case F_PANEL_NPC_REVIVE_ENTER: return "npc_revive";
        case F_PANEL_OPTIONS_ENTER: return "options";
        case F_PANEL_QUESTS_ENTER: return "quests";
        case F_PANEL_SAVE_SLOT_ENTER: return "save_slot";
        case F_PANEL_CHAR_SELECT_ENTER: return "character_select";
        case F_PANEL_SHORTCUT_ENTER: return "shortcut";
        case F_PANEL_SKILLS_ENTER: return "skills";
        case F_PANEL_SHOP_ENTER: return "shop";
        case F_PANEL_SETTINGS_ENTER: return "settings";
        case F_PANEL_WIPEOUT_ENTER: return "wipeout";
        case F_PANEL_WORLD_MAP_ENTER: return "world_map";
        case F_PANEL_IN_APP_ENTER:
        case F_PANEL_UNK1_ENTER:
        case F_PANEL_UNK2_ENTER:
        case F_PANEL_UNK3_ENTER:
        case F_PANEL_UNK4_ENTER:
        case F_PANEL_UNK5_ENTER: return "in_app";
        case F_PANEL_DAILY_REWARD_ENTER: return "daily_reward";
        default: return nullptr;
    }
}

UiWriteResult ui_main_menu(bool direct) {
    if (!game_in_world()) return pack_result(op_err("not in game"));
    if (fn_gamestate_set_state == nullptr || fn_ui_set_popup_process_info == nullptr) {
        return pack_result(op_err("symbol not resolved"));
    }
    if (g_base == 0 || g_popup_stack == nullptr) return pack_result(op_err("libgame not ready"));
    // 面板守卫：带着面板切 GAME_Exit 会触发游戏「terminate 面板后又画一帧」的空指针崩溃
    // （ControlItem_Draw(NULL) ← UIEquip_DrawEquip）。栈顶是面板则先走官方 Pop；
    // 非面板弹窗（对话/剧情/数量输入等脚本态）fail-closed，不由模块代关。
    const uintptr_t top = popup_top_vma();
    if (top != 0) {
        if (!popup_vma_is_panel(top)) return pack_result(op_err("ui occupied: close current dialog first"));
        fn_ui_set_popup_process_info(3, 0);
        restore_hud_after_pop();
        if (popup_stack_count() != 0) return pack_result(op_err("panel close pending"));
    }
    // 旧同步入口无法安全等待逻辑帧；owner 票据路径使用 direct=true 的帧内联转换。
    if (!direct) return pack_result(op_err("panel close pending"));
    // 扩展背包清理保持原调用时机（切换前）；游戏状态机切换走逻辑帧点。
    // 无可用参与者等同旧“能力缺失”，跳过清理放行。
    if (!lifecycle_participant_prepare_main_menu()) {
        return pack_result(op_err("extension bag cleanup failed; main menu transition blocked"));
    }
    // 游戏状态机切换（GAMESTATE_SetState -> GAME_Exit）必须在游戏主线程的逻辑帧点执行；
    // HTTP worker 线程直调会与渲染线程并发破坏游戏内存分配器（见 transition_dispatch.h）。
    char body[256]{};
    uint32_t size = 0;
    const QolResult result = contracts::qol_runtime_hooks().transition_run_inline(
        &main_menu_body, nullptr, body, sizeof(body), &size);
    return pack_result(render_transition(result, body, size));
}

UiWriteResult ui_panel_close() {
    if (!game_in_world()) return pack_result(op_err("not in game"));
    if (fn_ui_set_popup_process_info == nullptr) return pack_result(op_err("symbol not resolved"));
    // 前置：栈顶必须是面板（enter 匹配 PANELS），非空弹窗栈或弹窗（G_POPUP_ON）不处理
    if (g_base == 0 || g_popup_stack == nullptr) return pack_result(op_err("libgame not ready"));
    uint8_t* stk = reinterpret_cast<uint8_t*>(g_popup_stack);
    uint32_t count = *reinterpret_cast<uint32_t*>(stk + POPUP_STACK_COUNT);
    if (count == 0 || count > 27) return pack_result(op_err("no panel open"));
    uint64_t data = *reinterpret_cast<uint64_t*>(stk + POPUP_STACK_DATA);
    if (data == 0) return pack_result(op_err("no panel open"));
    uint8_t* top = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(data)) + (count - 1) * POPUP_ENTRY_SIZE;
    const uintptr_t enter = *reinterpret_cast<uintptr_t*>(top + POPUP_ENTRY_ENTER);
    const uintptr_t vma = popup_enter_vma(enter);
    if (!popup_vma_is_panel(vma)) return pack_result(op_err("top of stack is not a panel"));
    // 官方 ButtonBackExe 链：SOUNDSYSTEM_Play(0) + 流程3 + HUD 开关恢复
    fn_ui_set_popup_process_info(3, 0);
    uint8_t** hud_gate = reinterpret_cast<uint8_t**>(g_base + G_HUD_GATE_GOT_VMA);
    if (hud_gate != nullptr && *hud_gate != nullptr) **hud_gate = 1;
    return pack_result(op_ok());
}

UiWriteResult ui_panel_open(const std::string& panel) {
    int state_id = -1;
    uintptr_t target = 0;
    const char* resolve_error = resolve_open_panel(panel, &state_id, &target);
    if (resolve_error != nullptr) return pack_result(op_err(resolve_error));

    // UI_SetPopupProcessInfo(1, id) 是 Push，不会替换已有栈顶。相同面板直接幂等返回；
    // 切换面板先走官方 Pop；异步 owner 命令会逐帧等栈清空，旧同步入口只检查一次。
    uintptr_t top = popup_top_vma();
    if (top != 0) {
        if (top == target) return pack_result(op_ok());
        if (!is_switchable_panel_vma(top)) return pack_result(op_err("top of stack is not a panel"));
        fn_ui_set_popup_process_info(3, 0);
        restore_hud_after_pop();
        if (popup_stack_count() != 0) return pack_result(op_err("panel close pending"));
    }
    fn_ui_set_popup_process_info(1, state_id);
    return pack_result(op_ok());
}

QolResult ui_state_write_step(uint64_t operation_id, uint32_t attempt, int32_t kind,
                              const char* panel, char* out, uint32_t capacity,
                              uint32_t* out_size) {
    if (out_size != nullptr) *out_size = 0;
    if (operation_id == 0 || out == nullptr || out_size == nullptr || capacity == 0) {
        return contracts::error(kQolErrInvalidArgument, "invalid UI write request", 25);
    }
    if (g_active_ui_write.operation_id != 0 &&
        g_active_ui_write.operation_id != operation_id) {
        if (attempt >= kUiWriteMaxAttempts - 1) {
            return write_body(op_err("panel close pending"), kQolErrTimeout, out, capacity,
                              out_size);
        }
        return contracts::error(kQolErrNotReady, "another UI write is pending", 27);
    }

    if (g_active_ui_write.operation_id == 0) {
        g_active_ui_write = ActiveUiWrite{};
        g_active_ui_write.operation_id = operation_id;
        g_active_ui_write.kind = kind;
        if (panel != nullptr) {
            const size_t panel_size = std::strlen(panel);
            if (panel_size >= sizeof(g_active_ui_write.panel)) {
                g_active_ui_write = ActiveUiWrite{};
                return write_body(op_err("panel required"), kQolErrInvalidArgument, out,
                                  capacity, out_size);
            }
            std::memcpy(g_active_ui_write.panel, panel, panel_size + 1);
        }
    } else if (g_active_ui_write.kind != kind ||
               std::strcmp(g_active_ui_write.panel, panel != nullptr ? panel : "") != 0) {
        g_active_ui_write = ActiveUiWrite{};
        return write_body(op_err("invalid UI write operation"), kQolErrInvalidArgument, out,
                          capacity, out_size);
    }

    if (kind == contracts::kQolUiWriteMainMenu) {
        if (g_active_ui_write.stage == UiWriteStage::kIdle) {
            if (!game_in_world()) {
                return finish_ui_write(operation_id, pack_result(op_err("not in game")), out,
                                       capacity, out_size);
            }
            if (fn_gamestate_set_state == nullptr || fn_ui_set_popup_process_info == nullptr) {
                return finish_ui_write(operation_id, pack_result(op_err("symbol not resolved")),
                                       out, capacity, out_size);
            }
            if (g_base == 0 || g_popup_stack == nullptr) {
                return finish_ui_write(operation_id, pack_result(op_err("libgame not ready")),
                                       out, capacity, out_size);
            }
            const uintptr_t top = popup_top_vma();
            if (top != 0) {
                if (!popup_vma_is_panel(top)) {
                    return finish_ui_write(
                        operation_id,
                        pack_result(op_err("ui occupied: close current dialog first")), out,
                        capacity, out_size);
                }
                fn_ui_set_popup_process_info(3, 0);
                restore_hud_after_pop();
                g_active_ui_write.stage = UiWriteStage::kWaitingForPopupEmpty;
            }
        }
        if (g_active_ui_write.stage == UiWriteStage::kWaitingForPopupEmpty) {
            const QolResult waiting = wait_for_popup_step(operation_id, attempt, out, capacity,
                                                          out_size);
            if (!contracts::succeeded(waiting)) return waiting;
            g_active_ui_write.stage = UiWriteStage::kIdle;
        }
        return finish_ui_write(operation_id, ui_main_menu(true), out, capacity, out_size);
    }

    if (kind == contracts::kQolUiWritePanelOpen) {
        int32_t state_id = g_active_ui_write.state_id;
        uintptr_t target = g_active_ui_write.target_vma;
        if (g_active_ui_write.stage == UiWriteStage::kIdle) {
            const char* resolve_error = resolve_open_panel(g_active_ui_write.panel, &state_id,
                                                           &target);
            if (resolve_error != nullptr) {
                return finish_ui_write(operation_id, pack_result(op_err(resolve_error)), out,
                                       capacity, out_size);
            }
            g_active_ui_write.state_id = state_id;
            g_active_ui_write.target_vma = target;
            const uintptr_t top = popup_top_vma();
            if (top == target) {
                return finish_ui_write(operation_id, pack_result(op_ok()), out, capacity,
                                       out_size);
            }
            if (top != 0) {
                if (!is_switchable_panel_vma(top)) {
                    return finish_ui_write(operation_id,
                                           pack_result(op_err("top of stack is not a panel")),
                                           out, capacity, out_size);
                }
                fn_ui_set_popup_process_info(3, 0);
                restore_hud_after_pop();
                g_active_ui_write.stage = UiWriteStage::kWaitingForPopupEmpty;
            }
        }
        if (g_active_ui_write.stage == UiWriteStage::kWaitingForPopupEmpty) {
            const QolResult waiting = wait_for_popup_step(operation_id, attempt, out, capacity,
                                                          out_size);
            if (!contracts::succeeded(waiting)) return waiting;
        }
        fn_ui_set_popup_process_info(1, g_active_ui_write.state_id);
        return finish_ui_write(operation_id, pack_result(op_ok()), out, capacity, out_size);
    }

    if (kind == contracts::kQolUiWritePanelClose) {
        return finish_ui_write(operation_id, ui_panel_close(), out, capacity, out_size);
    }
    return finish_ui_write(operation_id, pack_result(op_err("unsupported UI write kind")), out,
                           capacity, out_size);
}

QolResult ui_state_write_cancel_pending(uint64_t operation_id) {
    if (operation_id == 0 || g_active_ui_write.operation_id == operation_id) {
        g_active_ui_write = ActiveUiWrite{};
    }
    return contracts::ok();
}


// ---------------------------------------------------------------------------
// T2l-d：对话写原语（迁自 game_dialog_operations.inc）。story 判定用本文件本地直读
// （等价原 data_story_active：g_gamestate==1）。
// ---------------------------------------------------------------------------
namespace {

DialogWriteResult pack_dialog(const std::string& body) {
    DialogWriteResult out{};
    const size_t size = body.size() < sizeof(out.text) ? body.size() : sizeof(out.text);
    if (size > 0) std::memcpy(out.text, body.data(), size);
    out.size = static_cast<uint32_t>(size);
    return out;
}

}  // namespace

DialogWriteResult npc_interact() {
    if (!game_in_world()) return pack_dialog(op_err("not in game"));
    if (const char* ui = ui_blocked()) {
        std::string err = "ui occupied: ";
        err += ui;
        return pack_dialog(op_err(err.c_str()));
    }
    if (fn_player_check_near_npc == nullptr || fn_uinpc_init == nullptr ||
        fn_check_function_display == nullptr)
        return pack_dialog(op_err("symbol not resolved"));
    fn_player_check_near_npc();
    void* near_npc = *reinterpret_cast<void**>(g_base + G_PLAYER_NEAR_NPC_VMA);
    // v0.4.52：NearNPC 空时模拟触摸交互链——扫描角色池找玩家面前/附近的 type==2 可交互物
    // （路障/宝箱）。官方触摸链不经过 NearNPC 24px 检测，直接检测点击处对象；玩家距路障 32px
    // 超阈值但触摸可交互（b54 真机：手动点击成功建立路障对话）。这里放宽到 3 格（48px）且朝向匹配。
    if (near_npc == nullptr && g_base != 0) {
        void* hero = lead_member();
        if (hero != nullptr) {
            int hx = *reinterpret_cast<int16_t*>(reinterpret_cast<uint8_t*>(hero) + C_POS_X);
            int hy = *reinterpret_cast<int16_t*>(reinterpret_cast<uint8_t*>(hero) + C_POS_Y);
            int hdir = *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(hero) + C_DIRECTION);
            uint8_t* pool = *reinterpret_cast<uint8_t**>(g_base + G_CHAR_POOL_VMA);
            if (pool != nullptr) {
                int best_dist = 60, best_slot = -1;
                for (int i = 0; i < C_CHARSYSTEM_POOL_SLOTS; ++i) {
                    uint8_t* obj = pool + i * C_OBJ_SIZE;
                    int16_t x = *reinterpret_cast<int16_t*>(obj + C_POS_X);
                    int16_t y = *reinterpret_cast<int16_t*>(obj + C_POS_Y);
                    int type = static_cast<int>(reinterpret_cast<int8_t*>(obj)[C_TYPE]);
                    if (type != 2) continue;
                    if (x <= 0 || x >= 1500 || y <= 0 || y >= 1500) continue;
                    int dx = x - hx, dy = y - hy;
                    int dist = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                    if (dist > 60) continue;
                    // 朝向匹配：dir 0=下 1=左 2=上 3=右（dx/dy 符号对应）
                    bool facing = (hdir == 3 && dx > 0) || (hdir == 1 && dx < 0) ||
                                  (hdir == 0 && dy > 0) || (hdir == 2 && dy < 0);
                    if (!facing) continue;
                    if (dist < best_dist) { best_dist = dist; best_slot = i; }
                }
                if (best_slot >= 0) {
                    near_npc = pool + best_slot * C_OBJ_SIZE;
                    *reinterpret_cast<void**>(g_base + G_PLAYER_NEAR_NPC_VMA) = near_npc;
                }
            }
        }
        if (near_npc == nullptr) {
            if (fn_evtsystem_do_check_all_event == nullptr) return pack_dialog(op_err("no npc nearby"));
            fn_evtsystem_do_check_all_event(2);
            return pack_dialog(op_ok());
        }
    }
    // 官方交互链（GAMESTATE_PressKeyPlay 交互分支）：读 npc+0xa u16 funcDisplay，
    // NPCSYSTEM_CheckFunctionDisplay 返回 0=弹 UI / 1=直接执行任务 / 2=不可交互。
    uint16_t func_display = *reinterpret_cast<uint16_t*>(reinterpret_cast<uint8_t*>(near_npc) + C_FUNC_DISPLAY);
    int fd = fn_check_function_display(static_cast<int32_t>(func_display));
    if (fd > 1) return pack_dialog(op_err("not interactable"));
    uint8_t r = fn_uinpc_init();
    if (!r) return pack_dialog(op_err("interact failed"));
    frame_cache_force_refresh();
    if (fd == 0) {
        int state_id = -1;
        uint8_t* list = *reinterpret_cast<uint8_t**>(g_base + G_POPUP_STATE_LIST_GOT_VMA);
        if (list != nullptr) {
            for (int i = 0; i < 27; ++i) {
                uintptr_t enter = *reinterpret_cast<uintptr_t*>(list + i * POPUP_ENTRY_SIZE + POPUP_ENTRY_ENTER);
                if (enter == g_base + F_PANEL_NPC_ENTER) { state_id = i; break; }
            }
        }
        if (state_id < 0) return pack_dialog(op_err("npc panel state not found"));
        if (fn_ui_set_popup_process_info == nullptr) return pack_dialog(op_err("symbol not resolved"));
        fn_ui_set_popup_process_info(1, state_id);
        return pack_dialog("{\"ok\":true,\"result\":\"dialog_shown\"}");
    }
    if (fn_uinpc_exe_current_task == nullptr) return pack_dialog(op_err("symbol not resolved"));
    fn_uinpc_exe_current_task();
    return pack_dialog("{\"ok\":true,\"result\":\"task_executed\"}");
}

DialogWriteResult npc_dialog_select(int index) {
    if (!game_in_world()) return pack_dialog(op_err("not in game"));
    if (fn_uinpc_exe_current_task == nullptr) return pack_dialog(op_err("symbol not resolved"));
    uint8_t count = *reinterpret_cast<uint8_t*>(g_base + G_NPCTASKLIST_COUNT_VMA);
    if (index < 0 || index >= count) return pack_dialog(op_err("bad index"));
    *reinterpret_cast<uint8_t*>(g_base + G_NPCTASKLIST_INDEX_VMA) = static_cast<uint8_t>(index);
    fn_uinpc_exe_current_task();
    return pack_dialog(op_ok());
}

DialogWriteResult dialog_select(const std::string& action, int index) {
    if (!game_in_world()) return pack_dialog(op_err("not in game"));
    // 先按当前态确定合法 action 集合（与 dialog content 判定一致：popup 最优先）
    if (popup_top_vma() == F_PANEL_WIPEOUT_ENTER) {
        // wipeout 的专用场景处理不兼容通用 popup 按钮执行函数。
        if (action != "game_over") return pack_dialog(op_err("no such option in wipeout"));
    } else if (g_popup_on != nullptr && *reinterpret_cast<uint8_t*>(g_popup_on)) {
        if (action != "ok" && action != "cancel") return pack_dialog(op_err("no such option in popup"));
    } else if (story_active()) {
        if (action != "next" && action != "skip") return pack_dialog(op_err("no such option in story"));
    } else if (popup_top_vma() == F_PANEL_NPC_QUEST_ENTER) {
        // npc_quest 面板：仅接受 complete（完成任务）/ close（关闭面板）
        if (action != "complete" && action != "close") return pack_dialog(op_err("no such option in npc_quest"));
    } else if (g_base != 0 &&
               (*reinterpret_cast<uint8_t*>(g_base + G_UICHOICE_COUNT_VMA) > 0 ||
                *reinterpret_cast<uint8_t*>(g_base + G_NPCTASKLIST_COUNT_VMA) > 0)) {
        if (action != "next" && action != "close" && index < 0) return pack_dialog(op_err("no such option in npc"));
    } else if (top_panel_name() != nullptr) {
        // 面板态（v0.5.6 U1）：save_slot 接受 save/close，其余面板仅 close（panel/close 官方流程3）
        if (action != "close" && !(action == "save" && strcmp(top_panel_name(), "save_slot") == 0)) {
            std::string err = "no such option in ";
            err += top_panel_name();
            return pack_dialog(op_err(err.c_str()));
        }
    } else {
        return pack_dialog(op_err("no dialog"));
    }
    if (action == "next") {
        if (story_active()) return story_next();
        // 非 story 的 next（NPC/任务列表对话）：用与 get-content 同源的安全文本读取
        // （G_NPCTASKLIST_DESCTEXT_VMA 指向当前对话文本），避免 fn_npctasklist_make_dlg
        // 对非 NPC 对象（如路障交互）返回悬垂指针导致 json_escape 越界崩溃（v0.4.48 修复）
        char* desc = nullptr;
        if (g_base != 0) desc = *reinterpret_cast<char**>(g_base + G_NPCTASKLIST_DESCTEXT_VMA);
        if (desc == nullptr || desc[0] == 0) return pack_dialog(op_err("no dialog"));
        return pack_dialog("{\"ok\":true,\"text\":\"" + json_escape(desc) + "\"}");
    }
    if (action == "skip") {
        if (!story_active()) return pack_dialog(op_err("no story"));
        return story_skip();
    }
    if (action == "ok") return dialog_ok();
    if (action == "cancel") return dialog_cancel();
    // npc_quest 面板动作（v0.4.55）：complete=完成任务（UINpcQuest_ButtonOKExe 官方链：
    // questIdx→stateTbl 判定→完成态走 UI_SetPopupProcessInfo(3,0)+ChangeQuestState+DoCheckAllEvent），
    // close=复用面板关闭（panel/close 官方流程3）。
    if (popup_top_vma() == F_PANEL_NPC_QUEST_ENTER) {
        if (action == "complete") {
            if (fn_uinpc_quest_button_ok_exe == nullptr) return pack_dialog(op_err("symbol not resolved"));
            fn_uinpc_quest_button_ok_exe();
            return pack_dialog(op_ok());
        }
        if (action == "close") return pack_dialog(ui_panel_close().str());
    }
    // wipeout 死亡面板动作：仅接受 game_over（revive/special_revive 走网络链，离线无作用，已移除）。
    if (action == "game_over") {
        if (popup_top_vma() != F_PANEL_WIPEOUT_ENTER) return pack_dialog(op_err("not in wipeout"));
        if (fn_wipeout_button_gameover == nullptr) return pack_dialog(op_err("symbol not resolved"));
        fn_wipeout_button_gameover();
        return pack_dialog(op_ok());
    }
    if (action == "close") return pack_dialog(ui_panel_close().str());
    if (index >= 0) return npc_dialog_select(index);
    // 面板态动作（v0.5.6 U1）：save=存档落盘、close=关闭面板（panel/close 官方流程3）
    if (top_panel_name() != nullptr) {
        if (action == "save") return pack_dialog(save_game().str());
        if (action == "close") return pack_dialog(ui_panel_close().str());
    }
    return pack_dialog(op_err("bad action"));
}

DialogWriteResult dialog_ok() {
    if (g_base == 0) return pack_dialog(op_err("libgame not loaded"));
    if (popup_top_vma() == F_PANEL_WIPEOUT_ENTER)
        return pack_dialog(op_err("no such option in wipeout"));
    if (*reinterpret_cast<uint8_t*>(g_base + G_POPUP_ON_VMA) == 0) return pack_dialog(op_err("no dialog"));
    reinterpret_cast<void (*)()>(g_base + F_BUTTON_OK_EXE_VMA)();
    return pack_dialog(op_ok());
}

DialogWriteResult dialog_cancel() {
    if (g_base == 0) return pack_dialog(op_err("libgame not loaded"));
    if (popup_top_vma() == F_PANEL_WIPEOUT_ENTER)
        return pack_dialog(op_err("no such option in wipeout"));
    if (*reinterpret_cast<uint8_t*>(g_base + G_POPUP_ON_VMA) == 0) return pack_dialog(op_err("no dialog"));
    reinterpret_cast<void (*)()>(g_base + F_BUTTON_CANCEL_EXE_VMA)();
    return pack_dialog(op_ok());
}

DialogWriteResult story_next() {
    if (g_base == 0) return pack_dialog(op_err("not in game"));
    if (fn_event_button_ok_exe == nullptr) return pack_dialog(op_err("symbol not resolved"));
    fn_event_button_ok_exe();
    return pack_dialog(op_ok());
}

DialogWriteResult story_skip() {
    if (g_base == 0) return pack_dialog(op_err("not in game"));
    if (fn_event_button_skip_exe == nullptr) return pack_dialog(op_err("symbol not resolved"));
    fn_event_button_skip_exe();
    return pack_dialog(op_ok());
}

std::string npc_dialog_options_json() {
    if (!game_in_world()) return "{\"error\":\"not in game\"}";
    std::string out = "{\"count\":" +
        std::to_string(static_cast<int>(*reinterpret_cast<uint8_t*>(g_base + G_UICHOICE_COUNT_VMA)));
    out += ",\"focus\":" +
        std::to_string(static_cast<int>(*reinterpret_cast<uint8_t*>(g_base + G_UICHOICE_FOCUS_VMA)));
    out += ",\"options\":[";
    void** texts = reinterpret_cast<void**>(g_base + G_UICHOICE_ITEMTEXT_VMA);
    for (int i = 0; i < 6; ++i) {
        if (i > 0) out += ",";
        char* t = reinterpret_cast<char*>(texts[i]);
        if (t != nullptr) {
            out += "\"" + json_escape(t) + "\"";
        } else {
            out += "null";
        }
    }
    out += "]}";
    return out;
}

namespace {

constexpr size_t kNpcTaskSlotSize = 16;

// 游戏侧文本指针（NPC 槽 +8、NPCTASKLIST_pDescText、fn_get_name 返回值）在对话结束后
// 会随 NPC 面板释放/复用；解引用前必须确认可读，否则游戏主循环线程直接 SIGSEGV。
bool game_text_readable(const char* text) {
    return text != nullptr && game_memory_accessible(text, 1, 'r');
}

}  // namespace

std::string dialog_content_json() {
    // 弹窗最优先（v0.4.39 修复）：剧情段结束弹任务简报时 gs=1 残留但 UIPopupMsg 激活，
    // 若 story 优先会遮蔽弹窗 → select ok 无法确认任务简报。弹窗会阻塞一切下层交互。
    if (g_base != 0 && g_popup_on != nullptr && *reinterpret_cast<uint8_t*>(g_popup_on)) {
        std::string out = "{\"type\":\"popup\"";
        uint8_t* pt = *reinterpret_cast<uint8_t**>(g_base + G_POPUP_TEXT_VMA);
        if (pt != nullptr) {
            std::string dtext;
            for (int i = 0; i < 256 && pt[i] != 0; ++i) dtext += static_cast<char>(pt[i]);
            out += ",\"text\":\"" + json_escape(dtext.c_str()) + "\"";
        }
        bool has_ok = *reinterpret_cast<uint64_t*>(g_base + G_POPUP_FPOK_VMA) != 0;
        bool has_cancel = *reinterpret_cast<uint64_t*>(g_base + G_POPUP_FPCANCEL_VMA) != 0;
        out += ",\"options\":[";
        bool first = true;
        if (has_ok) { out += "{\"id\":\"ok\",\"label\":\"确认\"}"; first = false; }
        if (has_cancel) { if (!first) out += ","; out += "{\"id\":\"cancel\",\"label\":\"取消\"}"; }
        out += "]}";
        return out;
    }
    if (!game_in_world()) return "{\"error\":\"not in game\"}";
    if (story_active()) {
        // story 态：统一 type 字段 + 剧情推进/跳过作为选项暴露（v0.4.31 修复）
        std::string sj = story_json();
        if (sj.size() > 1 && sj[0] == '{') {
            sj.insert(1, "\"type\":\"story\",\"options\":[{\"id\":\"next\",\"label\":\"下一句\"},{\"id\":\"skip\",\"label\":\"跳过\"}],");
        }
        return sj;
    }
    if (g_base == 0) return "{\"type\":\"none\",\"options\":[]}";
    // NPC 对话（UICHOICE 选项优先）
    uint8_t choice_count = *reinterpret_cast<uint8_t*>(g_base + G_UICHOICE_COUNT_VMA);
    uint8_t task_count = *reinterpret_cast<uint8_t*>(g_base + G_NPCTASKLIST_COUNT_VMA);
    // wipeout 死亡面板（v0.4.35）：栈顶 enter == F_PANEL_WIPEOUT_ENTER 时优先于 NPC 对话报告
    uintptr_t top_vma = qol::game::popup_top_vma();
    if (top_vma == F_PANEL_WIPEOUT_ENTER) {
        // 仅暴露「游戏结束」（game_over）一项：revive/special_revive 走网络链
        // （CS_netGetActiveNetwork），离线/无网络时无作用，故不再作为可选项提供。
        std::string out = "{\"type\":\"wipeout\",\"options\":["
                          "{\"id\":\"game_over\",\"label\":\"游戏结束\"}]}";
        return out;
    }
    // NPC 任务完成面板（v0.4.55）：栈顶 enter == F_PANEL_NPC_QUEST_ENTER（npc_quest）时报告任务完成态，
    // 选项 complete=完成任务（UINpcQuest_ButtonOKExe 官方链）close=关闭面板（panel/close）。
    if (top_vma == F_PANEL_NPC_QUEST_ENTER) {
        std::string out = "{\"type\":\"npc_quest\"";
        int quest_id = -1;
        if (g_base != 0) {
            uint8_t** idx_ptr = reinterpret_cast<uint8_t**>(g_base + G_NPC_QUEST_IDX_GOT_VMA);
            if (idx_ptr != nullptr && *idx_ptr != nullptr)
                quest_id = *reinterpret_cast<int16_t*>(*idx_ptr);
        }
        out += ",\"quest_id\":" + std::to_string(quest_id);
        uint8_t state = 0xFF;
        if (g_base != 0 && quest_id >= 0) {
            uint8_t*** st_got = reinterpret_cast<uint8_t***>(g_base + G_NPC_QUEST_STATE_GOT_VMA);
            if (st_got != nullptr && *st_got != nullptr)
                state = (**st_got)[quest_id];
        }
        out += ",\"state\":" + std::to_string(static_cast<int>(state));
        out += ",\"options\":[{\"id\":\"complete\",\"label\":\"完成任务\"},"
               "{\"id\":\"close\",\"label\":\"关闭\"}]}";
        return out;
    }
    // NPC 对话数据（UICHOICE / NPCTASKLIST）的生命期归游戏：槽数组由 UINpc_InitNPC 按当次
    // 任务数分配，面板关闭后释放或复用，而 nCount 可能残留非 0。玩家此时可能已打开背包等
    // 面板；若仍按 NPC 分支裸读槽数组，就会解引用悬垂指针在主循环线程上崩溃（真机 c18 v603：
    // SIGSEGV @ json_escape，槽 +8 读到 0x3100000021）。因此仅在「栈顶就是对话类面板」或
    // 「栈空的数据态（start_interact 前的数据已建立）」下进入，且逐项校验指针可读。
    const bool npc_dialog_top = top_vma == F_PANEL_NPC_ENTER || top_vma == F_PANEL_CHOICE_ENTER;
    const bool npc_data_without_panel = top_vma == 0;
    if ((npc_dialog_top || npc_data_without_panel) && (choice_count > 0 || task_count > 0)) {
        std::string out = "{\"type\":\"npc\"";
        // displayed：区分「UI 对话框已显示」（popup 栈顶 npc 面板）vs「数据已建立但未渲染」
        // （如 start_interact 前的数据态、路过不可交互装饰物残留的 NEAR_NPC 数据）。
        out += ",\"displayed\":" + std::string(top_vma == F_PANEL_NPC_ENTER ? "true" : "false");
        void* near_npc = *reinterpret_cast<void**>(g_base + G_PLAYER_NEAR_NPC_VMA);
        if (near_npc != nullptr && fn_get_name != nullptr) {
            char* nm = fn_get_name(near_npc);
            if (game_text_readable(nm)) out += ",\"speaker\":\"" + json_escape(nm) + "\"";
        }
        char* desc = *reinterpret_cast<char**>(g_base + G_NPCTASKLIST_DESCTEXT_VMA);
        if (game_text_readable(desc) && desc[0] != 0) {
            out += ",\"text\":\"" + json_escape(desc) + "\"";
        }
        out += ",\"options\":[";
        if (choice_count > 0) {
            void** texts = reinterpret_cast<void**>(g_base + G_UICHOICE_ITEMTEXT_VMA);
            for (int i = 0; i < choice_count && i < 6; ++i) {
                if (i > 0) out += ",";
                char* t = reinterpret_cast<char*>(texts[i]);
                if (!game_text_readable(t)) t = nullptr;
                out += "{\"id\":\"" + std::to_string(i) + "\",\"label\":" +
                       (t != nullptr ? "\"" + json_escape(t) + "\"" : "\"\"") + "}";
            }
        } else if (task_count > 0) {
            // NPC 选项列表（NPCTASKLIST 槽数组：32×16B，+0 type/+2 id/+8 文本指针）。
            // 选择框型 NPC（如商人）选项在此，非线性 next（v0.6.6 修复：原误判为 next）。
            void* slots = *reinterpret_cast<void**>(g_base + G_NPCTASKLIST_PDATA_VMA);
            const int slot_limit = task_count < 32 ? static_cast<int>(task_count) : 32;
            // 计数与槽数组可能不同步：整段不可读时按无选项处理，逐项再校验 +8 文本指针。
            const bool slots_readable =
                slots != nullptr &&
                game_memory_accessible(slots, static_cast<size_t>(slot_limit) * kNpcTaskSlotSize, 'r');
            bool first = true;
            for (int i = 0; i < slot_limit; ++i) {
                char* label = slots_readable
                    ? *reinterpret_cast<char**>(reinterpret_cast<uint8_t*>(slots) +
                                                i * kNpcTaskSlotSize + 8)
                    : nullptr;
                if (!game_text_readable(label)) label = nullptr;
                if (!first) out += ",";
                out += "{\"id\":\"" + std::to_string(i) + "\",\"label\":" +
                       (label != nullptr ? "\"" + json_escape(label) + "\"" : "\"\"") + "}";
                first = false;
            }
            if (!first) out += ",";
            out += "{\"id\":\"close\",\"label\":\"关闭\"}";
        }
        out += "]}";
        return out;
    }
    // 面板态（v0.5.6 U1）：无弹窗/剧情/死亡/NPC 对话时，若栈顶是面板则报面板类型 + 动作。
    // save_slot 额外暴露 save（存档落盘，官方 save 链）；其余面板仅 close（panel/close 官方流程3）。
    const char* pname = qol::game::top_panel_name();
    if (pname != nullptr) {
        std::string out = "{\"type\":\"" + std::string(pname) + "\",\"options\":[";
        if (strcmp(pname, "save_slot") == 0)
            out += "{\"id\":\"save\",\"label\":\"存档\"},";
        out += "{\"id\":\"close\",\"label\":\"关闭\"}]}";
        return out;
    }
    return "{\"type\":\"none\",\"options\":[]}";
}


}  // namespace qol::game
