// save_enter.cpp —— 读档/新档发起点 wrapper 与声明式 patch 资源。
//
// 发起点：SaveSlot_SlotButtonExe+0x88（读档）与 SelectCharacter_ButtonStartExe+0x10（新档）
// 的 BL，作为两条声明式 kCallPatch 资源（owner="core"）由宿主装配末段安装改指 wrapper；
// wrapper 经 core.save 转换门禁后复刻原调用。存档就绪由 core.save 的事件状态发布。
// 另有同帧读档确认说明：loading bypass scope 已收窄到 SAVE_LoadCharacterAll（由 core.save
// 插件的 hook wrapper 建管），本 TU 的读档 wrapper 不再围绕 GAME_StartResumeGame 建宽
// scope；SetState(0) 确认门 call patch（P_GAMESTATE_PROCESS_MAP_CHANGE_SETSTATE）由
// core.save 插件声明（站点登记见 game/access/patches.cpp）。

#include "patch/save_enter.h"

#include "infra/log/qol_log.h"
#include "contracts/runtime_hooks.h"
#include "contracts/save_route.h"
#include "contracts/game_ports/save_transaction_port.h"
#include "game/access/game_access.h"
#include "game/access/save.h"
#include "game/access/save_transaction.h"
#include "game/state/game_state.h"

namespace {

// 读档 wrapper：先经 core.save begin 转换（kResume；准入关闭时阻断原版转换），成功后
// 直接透传原版。已有未决转换（重试/在途）按 core pending（save_pending_info，唯一真相）
// 裁决：同槽 kResume 透传原版，异槽/新档 selection 拒绝。
void save_load_wrapper(int32_t slot) {
    const auto& hooks = qol::contracts::qol_runtime_hooks();
    uint64_t transition = 0;
    const bool began = hooks.save_transition_begin_thunk != nullptr &&
                       hooks.save_transition_begin_thunk(0, slot, &transition);
    if (!began) {
        uint64_t pending_token = 0;
        int32_t pending_target = -1;
        uint32_t pending_kind = 0;
        if (hooks.save_pending_info == nullptr ||
            !hooks.save_pending_info(&pending_token, &pending_target, &pending_kind) ||
            pending_kind != static_cast<uint32_t>(qol::contracts::QolSaveTransitionKind::kResume) ||
            pending_target != slot) {
            QOL_LOG_WARN(QolDomain::kSave,
                         "save enter blocked by transition gate slot=%d reason=transition_gate", slot);
            return;  // 不消费、不执行原版转换：模块准入失败即阻断（fail-closed）。
        }
        // 同槽重试：复用未决转换透传原版（异槽/新档已在上方拒绝）。
    }
    const int result = fn_game_start_resume_game != nullptr
                           ? fn_game_start_resume_game(slot)
                           : 0;
    if (result == 0) {
        // 原版未启动/明确失败：仅取消本次 begin 的 token（重试路径不动已有 token），
        // 不留下未决转换。
        if (began) {
            const auto& hooks_cancel = qol::contracts::qol_runtime_hooks();
            if (hooks_cancel.save_transition_cancel_thunk != nullptr)
                hooks_cancel.save_transition_cancel_thunk(transition);
        }
        QOL_LOG_WARN(QolDomain::kSave,
                     "save enter original failed slot=%d reason=original_failed", slot);
        return;
    }
}

// 该 patch 精确替换 SelectCharacter_ButtonStartExe+0x10 的原版 BL
// SelectCharacter_StartGame：SaveSlot_GoToNewGame 已创建 selection token 并进入选角页后，
// 此确认入口才启动原版新档流程。它不是带槽位的 begin_new adapter thunk；API 新档由
// save.cpp 经受控转换路径完成，两条入口不能互换。
void save_new_wrapper() {
    if (fn_select_character_start_game == nullptr) {
        QOL_LOG_WARN(QolDomain::kSave,
                     "new game confirmation unavailable; original not invoked reason=confirmation_unavailable");
        return;
    }
    fn_select_character_start_game();
}

// 两个发起点的声明式资源（owner="core"）：站点登记与原指令字见 game/access/patches.cpp
// （P_SAVESLOT_SLOT_BUTTON_EXE_RESUME / P_SELECTCHAR_BUTTON_START_EXE_STARTGAME，原字与
// save_enter_detail binding 同源）。resumable=true 表示安装失败后允许宿主声明式重装。
constexpr const char* kOwner = "core";
const qol::contracts::ResourceClaim kEnterClaims[] = {
    {
        "patch:SAVESLOT_SLOT_BUTTON_EXE+0x88",  // id
        "P_SAVESLOT_SLOT_BUTTON_EXE_RESUME",    // symbol：patch 点登记名
        qol::contracts::ResourceMechanism::kCallPatch,
        qol::contracts::ResourcePolicy::kPrivate,
        qol::contracts::ResourceRequirement::kRequired,
        qol::contracts::ResourceFailure::kFailClosed,
        true,   // resumable
        kOwner,
        "读档发起点：SaveSlot_SlotButtonExe 内联 bl 调用点，无函数指针槽可挂",
        nullptr,  // gate：常驻
        120,      // step_budget
        reinterpret_cast<void*>(&save_load_wrapper),  // handler（BL 目标）
    },
    {
        "patch:SELECTCHAR_BUTTON_START_EXE+0x10",
        "P_SELECTCHAR_BUTTON_START_EXE_STARTGAME",
        qol::contracts::ResourceMechanism::kCallPatch,
        qol::contracts::ResourcePolicy::kPrivate,
        qol::contracts::ResourceRequirement::kRequired,
        qol::contracts::ResourceFailure::kFailClosed,
        true,
        kOwner,
        "新档确认发起点：SelectCharacter_ButtonStartExe 内联 bl 调用点，无函数指针槽可挂",
        nullptr,
        120,
        reinterpret_cast<void*>(&save_new_wrapper),
    },
};
static_assert(::kSaveEnterClaimCount == (sizeof(kEnterClaims) / sizeof(kEnterClaims[0])),
              "save enter claim count mismatch");

}  // namespace

uint32_t save_enter_claim_count() {
    return sizeof(kEnterClaims) / sizeof(kEnterClaims[0]);
}

const qol::contracts::ResourceClaim* save_enter_claims() { return kEnterClaims; }
