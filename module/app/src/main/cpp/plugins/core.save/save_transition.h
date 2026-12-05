#pragma once

#include <cstdint>

#include "contracts/host_sdk.h"

namespace qol::features::core_save {

// ---- 选角/进档转换状态机（读档/新档发起经宿主 save_route 转接 native_call）----
// 读档（kResume）确认走同帧串行门：SAVE_Load 内 bl MAP_Load 调用点（call patch）
// 在原版地图加载返回后建立成功候选，
// ProcessMapChange 的 SetState(0) 调用点前同步 confirm，外层 wrapper 返回仍未确认则
// 同帧 cancel；RenderPre 观测只保留 catch-up 补加载、新档 selection 确认与漏钩诊断，
// 超时仅作长 deadline 看门狗。
enum class TransitionKind : uint32_t { kResume = 0, kBeginNew = 1 };
enum class TransitionPhase : uint32_t {
    kDetached = 0,       // 旧 session 准入已撤销，等待选角。
    kSelecting = 1,      // 选角界面（API 路径同相位）。
    kExecuting = 2,      // 原版转换执行中。
    kAwaitingWorld = 3,  // 原版完成，等待 RenderPre 观测世界就绪。
    kConfirming = 4,     // 确认序执行中。
    kTerminal = 5,
};
enum class TransitionResultState : uint32_t { kInProgress = 0, kReady = 1, kFailed = 2, kCancelled = 3 };
struct TransitionResult {
    TransitionResultState state = TransitionResultState::kFailed;
    int32_t target_slot = -1;
    uint64_t begin_epoch = 0;
    uint64_t epoch = 0;
};
enum class TransitionTimeoutTick : uint32_t { kWaiting = 0, kRebased = 1, kExpired = 2 };

QolResult save_transition_initialize(contracts::QolOwnerToken owner,
                                     contracts::QolOwnerVerifyTokenFn verify,
                                     const contracts::QolOwnerStoreApi* backend,
                                     const contracts::QolSlotOperationApi* operation,
                                     int32_t (*is_main_thread)());
void save_transition_shutdown();
// 领域健康缝（协调器注入）：pending/degraded 槽拒绝开始转换；未注入视为允许。
void save_transition_set_transition_gate(bool (*allowed)(int32_t slot, void* ctx), void* ctx);
// journal 分派缝（协调器注入）：confirm 序对未决 journal 的严格分派；返回非 ok 即阻断
// 且不消费 pending。未注入时任何未决 journal 均阻断（保守，不抹证据）。
void save_transition_set_journal_verdict(QolResult (*verdict)(int32_t slot, const contracts::QolSlotOperationLease* lease, void* ctx), void* ctx);

// requested_slot 是已校验的请求槽（API 读档/建档直接采用，不读 current_slot 代替）。
// begin 原子取得覆盖 old+target 两槽的 operation lease；关闭旧 session 准入；
// prepare_detach 在全部基础设施锁之外执行。同槽重入分配新 token 与新 epoch。
QolResult save_transition_begin(uint32_t kind, int32_t requested_slot, uint64_t* out_token);
// RenderPre 确认序：按 token id 显式复用（禁止按槽相同查找）；验证 token+观测槽 →
// 新档 reset / 读档 ensure + 未决 journal 严格分派 → 新 epoch → session_ready 通知 →
// SessionBound 加载 / Immediate 排空 → ready 发布。任一步失败不消费 pending、不派发
// 后续回调/事件、保持阻断。
QolResult save_transition_confirm(uint64_t token_id, int32_t observed_slot);
// 取消选角：只释放 token 与 lease，不伪装恢复已删 dat。
QolResult save_transition_cancel(uint64_t token_id, const char* load_result = "cancelled",
                                 const char* reason = "transition_cancelled");
// 私有结果查询：只按 token 身份查询，不依赖全局 ready 或当前槽。
QolResult save_transition_query(uint64_t token_id, TransitionResult* out);
// 确认序成功发布 ready 之后才发布事件状态 ready；新转换开始即撤销。
bool save_transition_ready_for_save_enter();
// 事件状态发布缝：插件 install 注入（owner/sdk 就绪后），deactivate 置空。
// save_transition 自身不持有 Host SDK，测试目标无需链接插件实现。
void save_transition_set_state_publisher(void (*publisher)(bool ready, int32_t slot));
void publish_save_ready(bool ready, int32_t slot);
// 确认序观测面（RenderPre 帧驱动）：存在等待确认的转换时返回其 token 与 target 槽。
// phase 已进入确认中/终态时返回 false（不重复确认）。
bool save_transition_pending_observation(uint64_t* out_token, int32_t* out_target);
// 只读 pending 查询（同帧串行确认与 bypass scope 的输入；kResume/kBeginNew 均可查）。
// phase 已进入确认中/终态时返回 false。out_kind 为 TransitionKind 值域。
bool save_transition_pending_info(uint64_t* out_token, int32_t* out_slot, uint32_t* out_kind);
// ---- 同帧读档确认（save-serial-confirm；调用方限游戏主线程 hook wrapper）----
// 加载尝试标记（兼容/测试分支；生产不 hook SAVE_Load/SAVE_LoadFile）：pending kResume
// 且 token/slot 匹配时记录 attempt 并清 file_loaded/load_failed；无 pending/异槽/新档
// 不记录。SAVE_LoadFile 失败是普通返回（w0==0），不依赖 SAVE_Load 的失败尾跳。
bool save_transition_note_load_file_begin(uint64_t token, int32_t slot, uint64_t frame);
// SAVE_LoadFile 正常返回（w0==1 / w0==0）：仅当 attempt 已记录时更新标记。
void save_transition_note_load_file_result(bool loaded);
// SAVE_Load 正常返回非 1（文件成功但挂接/地图阶段失败等已知失败）：标记 load_failed，
// 紧随的 ProcessMapChange settle 同帧收敛；attempt 未记录（加载早期失败）时不标记。
void save_transition_note_load_attempt_failed();
// 成功候选（SAVE_Load+0x74 MAP_Load 调用点 call patch）：读档链三函数均不 entry-hook
//（c18q i4 在 SAVE_LoadFile/SAVE_LoadCharacterAll 上有 diamond pair capture hook，
// no-op entry hook 覆盖也会破坏 capture）。无 file attempt 时直接用 pending kResume 的
// id/target_slot 建候选（生产常态）；有 file attempt 时保持两相校验（file_loaded +
// token/slot 匹配）。
bool save_transition_note_load_characters_begin(uint64_t frame);
// SAVE_Load 正常返回 1：pending kResume 且 token/slot 匹配时记录成功候选（覆盖旧候选）。
// 生产路径已由 note_load_characters_begin 承接；本入口保留为候选原语与测试缝。
bool save_transition_note_load_success(uint64_t token, int32_t slot, uint64_t frame);
// 成功候选只读查询（漏钩诊断用）：存在且未消费时返回 true。
bool save_transition_load_candidate(uint64_t* out_token, int32_t* out_slot, uint64_t* out_frame);
// ProcessMapChange 外层 wrapper entry：记录本次 invocation 的 pending kResume token
//（无则 0）并重置确认门标记；返回该 token。
uint64_t save_transition_map_change_entry();
// SetState(0) 确认门已运行标记（含门拒绝结果）：外层 wrapper 返回时据此决定同帧 cancel，
// 防止跨 invocation 的切图状态机在中间态（如 SAVE_Load 所在 invocation）被误判未确认。
void save_transition_note_play_gate_ran();
// SetState(0) 前的同步确认门：pending kResume + token/slot 匹配 + 成功候选三重门控后
// 同步 save_transition_confirm。返回 kQolPlayConfirm*（contracts/runtime_hooks.h 同值域）：
// kIdle=无可确认转换；kDone=已确认（pending 已消费）；kFailed=不确认（外层 wrapper 返回
// 时经 save_transition_fail_load_attempt 同帧 cancel）。对象有效性由调用链上游
// （game 层事实）前置校验，不在本函数裁决范围。
uint32_t save_transition_try_confirm_on_play();
// ProcessMapChange 外层 wrapper 返回：本次 invocation 已过确认门且 attempt token 对应的
// kResume pending 仍未确认时，同帧 cancel（释放 token/lease，provider 撤销 transitioning，
// session 回 Unavailable）。返回被取消的 target 槽（-1 = 无取消）。
int32_t save_transition_fail_load_attempt();
// SAVE_Save loading 旁路探针的凭据：未决读档转换的 lease（覆盖 target 槽）。
// 无未决转换返回 false（调用方对 SAVE_Save fail-closed）。
bool save_transition_bypass_lease(contracts::QolSlotOperationLease* out_lease,
                                  int32_t* out_target);
// 宿主生命周期停用前置：存在未决转换或未决事务时 Busy。
QolResult save_transition_prepare_stop();
// 确认节流纯判定：仅当同一 token 且距上次实际执行不足 window 帧时跳过。last_frame==0
//（尚未执行）或 token 变化（新转换）一律放行，保证首次失败后可继续重试。
bool save_transition_confirm_throttled(uint64_t last_token, uint64_t token, uint64_t last_frame,
                                       uint64_t now, uint64_t window);
TransitionTimeoutTick save_transition_timeout_tick(bool timer_started, uint64_t* elapsed_frames,
                                                   uint64_t* last_frame,
                                                   uint64_t* backward_window_begin,
                                                   uint32_t* backward_count, uint64_t now,
                                                   uint64_t timeout, uint32_t backward_limit);
void save_transition_reset_for_test();

}  // namespace qol::features::core_save
