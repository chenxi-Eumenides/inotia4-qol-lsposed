#include "contracts/log_domain.h"
#include "plugin.h"
#include "save_coordinator.h"
#include "save_pre_save.h"
#include "save_transition.h"
#include "slot_data_provider.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <deque>
#include <map>
#include <mutex>
#include <string>

#include "contracts/commands.h"
#include "contracts/events.h"
#include "contracts/game_ports/save_port.h"
#include "contracts/game_ports/save_transaction_port.h"
#include "contracts/game_ports/save_write_port.h"
#include "contracts/http.h"
#include "contracts/save_facts.h"
#include "contracts/save_pre_save.h"
#include "contracts/save_route.h"
#include "contracts/runtime_hooks.h"
#include "plugins/core.save/log.h"

#if defined(__ANDROID__)
// 临时钻石探针的 game 层 extern 面（plugin_boundary 禁止 include game/access；
// 声明与 game/access/save.h 同源，随探针一并移除）。置于文件全局作用域：
// 限定 namespace 扩展写在嵌套命名空间内会被解析成内层新成员，污染 qol 名字查找。
namespace qol::game {
int save_current_slot();
bool save_netstore_gem(int32_t* out);
}  // namespace qol::game
#endif

namespace qol::features::core_save {
namespace {

constexpr const char* kPluginId = "core.save";
constexpr const char* kPluginVersion = "0.1.0";
[[gnu::used]] constexpr char kSaveFactsBuildMarker[] = "save.facts:v1.1";

constexpr contracts::CapabilityRequirement kOptionalHttpRequires[] = {
    {contracts::kHttpRegistryCapabilityId,
     {contracts::kHttpRegistryVersion.major, contracts::kHttpRegistryVersion.minor}},
    {contracts::kHttpDispatchCapabilityId,
     {contracts::kHttpDispatchVersion.major, contracts::kHttpDispatchVersion.minor}},
};

const contracts::QolSavePort* g_port = nullptr;
const contracts::QolHostSdk* g_sdk = nullptr;
const contracts::QolEventStateApi* g_event_state = nullptr;
contracts::QolOwnerToken g_event_owner = 0;
int32_t g_event_slot = -1;

void publish_save_ready_impl(bool ready, int32_t slot) {
    if (g_event_state == nullptr || g_event_owner == 0) return;
    contracts::EventStateValue value{};
    value.size = sizeof(value);
    value.event_id = contracts::kEventStateSaveReady;
    value.schema_version = contracts::kEventStateSaveReadySchema;
    value.availability = static_cast<uint8_t>(contracts::EventStateAvailability::kAvailable);
    value.value = ready ? 1 : 0;
    value.slot = ready ? slot : -1;
    g_event_slot = value.slot;
    (void)g_event_state->set_state(g_event_owner, &value);
}

void publish_save_unavailable_impl() {
    if (g_event_state == nullptr || g_event_owner == 0) return;
    contracts::EventStateValue value{};
    value.size = sizeof(value);
    value.event_id = contracts::kEventStateSaveReady;
    value.schema_version = contracts::kEventStateSaveReadySchema;
    value.availability = static_cast<uint8_t>(contracts::EventStateAvailability::kUnavailable);
    value.value = 0;
    value.slot = -1;
    g_event_slot = -1;
    (void)g_event_state->set_state(g_event_owner, &value);
}

QolResult not_ready() {
    return contracts::error(kQolErrNotReady, "save facts not ready", 20);
}

QolResult pre_save_unavailable() {
    return contracts::error(kQolErrNotReady, "pre_save unavailable", 20);
}

// 保存前观察者只接受已签发 owner token；观察型接口无返回值，注册表本身不做保存阻断。
QolResult pre_save_register(contracts::QolOwnerToken owner,
                            contracts::SavePreSaveObserverFn fn, void* user, uint64_t* out_id) {
    if (g_sdk == nullptr || g_sdk->owner_verify_token == nullptr) return pre_save_unavailable();
    const QolResult allowed = g_sdk->owner_verify_token(owner);
    if (!contracts::succeeded(allowed)) return allowed;
    return save_pre_save::register_observer(owner, fn, user, out_id);
}

QolResult pre_save_unregister(contracts::QolOwnerToken owner, uint64_t id) {
    if (g_sdk == nullptr || g_sdk->owner_verify_token == nullptr) return pre_save_unavailable();
    const QolResult allowed = g_sdk->owner_verify_token(owner);
    if (!contracts::succeeded(allowed)) return allowed;
    return save_pre_save::unregister_observer(owner, id);
}

constexpr contracts::SavePreSaveApi kSavePreSaveApi{
    {sizeof(contracts::SavePreSaveApi), 1, 0},
    &pre_save_register,
    &pre_save_unregister,
};

QolResult slot_state(int32_t slot, int32_t* out_state) {
    if (g_port == nullptr || g_port->read.slot_state == nullptr) return not_ready();
    return g_port->read.slot_state(slot, out_state);
}
QolResult slot_exists(int32_t slot, int32_t* out_exists) {
    if (g_port == nullptr || g_port->read.slot_exists == nullptr) return not_ready();
    return g_port->read.slot_exists(slot, out_exists);
}
QolResult slot_hero_index(int32_t slot, int32_t* out_index) {
    if (g_port == nullptr || g_port->read.slot_hero_index == nullptr) return not_ready();
    return g_port->read.slot_hero_index(slot, out_index);
}
QolResult hero_level(int32_t slot, int32_t* out_level) {
    if (g_port == nullptr || g_port->read.hero_level == nullptr) return not_ready();
    return g_port->read.hero_level(slot, out_level);
}
QolResult hero_class(int32_t slot, int32_t* out_class) {
    if (g_port == nullptr || g_port->read.hero_class == nullptr) return not_ready();
    return g_port->read.hero_class(slot, out_class);
}
QolResult load_data(int32_t slot, void** out_data, int32_t* out_size) {
    if (g_port == nullptr || g_port->read.load_data == nullptr) return not_ready();
    return g_port->read.load_data(slot, out_data, out_size);
}
QolResult hub_key(const char** out_key) {
    if (g_port == nullptr || g_port->read.hub_key == nullptr) return not_ready();
    return g_port->read.hub_key(out_key);
}
QolResult map_id(int32_t slot, int32_t* out_map_id) {
    if (g_port == nullptr || g_port->read.map_id == nullptr) return not_ready();
    return g_port->read.map_id(slot, out_map_id);
}
QolResult current_slot(int32_t* out_slot) {
    if (g_port == nullptr || g_port->read.current_slot == nullptr) return not_ready();
    return g_port->read.current_slot(out_slot);
}
QolResult is_ok(int32_t* out_ok) {
    if (g_port == nullptr || g_port->read.is_ok == nullptr) return not_ready();
    return g_port->read.is_ok(out_ok);
}
QolResult slot_times(int32_t slot, uint64_t* out_creation_time_ms,
                     uint64_t* out_save_time_ms) {
    if (g_port == nullptr || g_port->read.slot_times == nullptr) return not_ready();
    return g_port->read.slot_times(slot, out_creation_time_ms, out_save_time_ms);
}

constexpr contracts::SaveFactsApi kSaveFactsApi{
    &slot_state, &slot_exists, &slot_hero_index, &hero_level, &hero_class,
    &load_data, &hub_key, &map_id, &current_slot, &is_ok, &slot_times,
};

const contracts::CapabilityProvisionRef kProvides[] = {
    {contracts::kSaveFactsCapabilityId, contracts::kSaveFactsVersion, &kSaveFactsApi},
    {contracts::kQolSlotDataCapabilityId, contracts::kQolSlotDataVersion, &slot_data_api()},
    {contracts::kSavePreSaveCapabilityId, contracts::kSavePreSaveVersion, &kSavePreSaveApi},
};

const contracts::QolPortRequirement kPorts[] = {
    {contracts::QolPortId::QOL_PORT_SAVE,
     {contracts::kQolPortSaveVersion.major, contracts::kQolPortSaveVersion.minor}},
    {contracts::QolPortId::QOL_PORT_SAVE_WRITE,
     {contracts::kQolPortSaveWriteVersion.major, contracts::kQolPortSaveWriteVersion.minor}},
    {contracts::QolPortId::QOL_PORT_SAVE_TRANSACTION,
     {contracts::kQolPortSaveTransactionVersion.major,
      contracts::kQolPortSaveTransactionVersion.minor}},
};

void log_message(const contracts::QolHostSdk* sdk, const char* message) {
    if (sdk == nullptr || sdk->log.write == nullptr || message == nullptr) return;
    uint32_t length = 0;
    while (message[length] != '\0') ++length;
    (void)sdk->log.write(1, static_cast<int32_t>(QolDomain::kCore), kPluginId, message, length);
}

// core.save 本地日志 seam 的宿主桥：domain 固定 7（kSave，QolDomain 枚举序）；
// sdk 未装配时丢弃，不落盘。
void core_save_log_bridge(int32_t level, const char* source, const char* message,
                          uint32_t length) {
    if (g_sdk == nullptr || g_sdk->log.write == nullptr) return;
    (void)g_sdk->log.write(level, kCoreSaveLogDomain, source, message, length);
}

bool core_save_log_debug_enabled() {
    return g_sdk != nullptr && g_sdk->log.debug_enabled != nullptr &&
           g_sdk->log.debug_enabled() != 0;
}

// ---- P3c 生产切换：SAVE_Save 入口 / 转换状态机接线 ----
// 全部原版与自动保存经 hook:SAVE_Save 进入唯一联合协调器；读档/新档入口先进入转换
// 状态机（prepare_detach → RenderPre 确认序 → ready）。loading 旁路按 P3b-2 准入矩阵
// 经 Adapter 探针判定，仅在读档转换窗口内放行。

const contracts::QolSaveTransactionPort* g_save_tx = nullptr;
const contracts::QolGameHost* g_game = nullptr;
contracts::QolOwnerToken g_owner = 0;
uint64_t g_save_route_binding = 0;
uint64_t g_slot_data_frame_task = 0;
void bind_transition_ticket_context(uint64_t token, int32_t kind, int32_t slot);

// RenderPre 帧号（确认序观测与恢复重试共用同一帧源）。
std::atomic<uint64_t> g_frame{0};
// LogicPre 帧号：失败等待（读档确认超时）在此持续推进，不依赖仅 world 态执行的 RenderPre。
std::atomic<uint64_t> g_logic_frame{0};
uint64_t g_logic_clock_task = 0;
// 确认序重试节流：上次实际执行 confirm 的帧与 token。
std::atomic<uint64_t> g_last_confirm_attempt{0};
std::atomic<uint64_t> g_last_confirm_token{0};
// 新档 selection token：GoToNewGame 入口 begin 分配，确认序按 token id 复用，取消释放。
std::atomic<uint64_t> g_selection_token{0};
// kResume begin 的帧号（确认超时取消用；读档失败不悬挂 pending 转换）。
std::atomic<uint64_t> g_resume_elapsed_frames{0};
std::atomic<bool> g_resume_timer_started{false};
std::atomic<uint64_t> g_resume_timer_token{0};
std::atomic<uint64_t> g_resume_last_frame{0};
std::atomic<uint64_t> g_resume_clock_backward_window_begin{0};
std::atomic<uint32_t> g_resume_clock_backward_count{0};
// kResume 长 deadline 看门狗：约 10 秒（30fps）。已知失败路径均走同帧收敛（SetState(0)
// 门裁决 + settle，或 SAVE_LoadFile/SAVE_Load 失败标记 + settle）；本期限只兜底「hook
// 完全未命中/失败尾跳未回任何 settle/进程异常」的最后手段，只取消仍 pending 的 token，
// 不是正常收敛路径。
constexpr uint64_t kResumeConfirmTimeoutFrames = 600;
constexpr uint32_t kResumeClockBackwardLimit = 3;
// 确认窗口只开一次：记录已开启确认窗口的 token。observe 每帧不再重置 elapsed，
// confirm 持续失败时计时器持续推进，LogicPre/RenderPre 到期 cancel 收敛悬挂 pending。
std::atomic<uint64_t> g_resume_window_token{0};
// 超时收敛后封锁该槽的 catch-up 补加载重试，避免同世界内 cancel/begin 每帧抖动；
// 用户显式读档/新档 begin 成功或离开世界（world_ready==0）时解除。
std::atomic<int32_t> g_catch_up_blocked_slot{-1};
// 漏钩诊断：同一 token 只告警一次（确认门长期未消费的候选 = 门 patch 未运行）。
std::atomic<uint64_t> g_leak_warned_token{0};
// 候选已记录但确认门仍未运行的诊断窗口：约 5 秒（30fps）。
constexpr uint64_t kResumeLeakDiagFrames = 150;
thread_local const char* g_resume_failure_reason = nullptr;

void resume_timer_arm(uint64_t token) {
    g_resume_elapsed_frames.store(0, std::memory_order_release);
    g_resume_last_frame.store(g_logic_frame.load(), std::memory_order_release);
    g_resume_timer_token.store(token, std::memory_order_release);
    g_resume_clock_backward_window_begin.store(0, std::memory_order_release);
    g_resume_clock_backward_count.store(0, std::memory_order_release);
    g_resume_timer_started.store(true, std::memory_order_release);
}

void resume_timer_disarm() {
    g_resume_elapsed_frames.store(0, std::memory_order_release);
    g_resume_timer_token.store(0, std::memory_order_release);
    g_resume_last_frame.store(0, std::memory_order_release);
    g_resume_timer_started.store(false, std::memory_order_release);
    g_resume_clock_backward_window_begin.store(0, std::memory_order_release);
    g_resume_clock_backward_count.store(0, std::memory_order_release);
    // 计时器只在没有未决转换时拆除，确认窗口标记随之失效。
    g_resume_window_token.store(0, std::memory_order_release);
}

// ---- 资源 handler 的原版 trampoline（on_resource_ready 常数时间绑定）----
using SaveSaveFn = int (*)();
using GoToNewGameFn = void (*)(int32_t);
using SelectCharBackFn = void (*)();
using GameStartResumeGameFn = int (*)(int32_t);
using SaveLoadFn = int (*)();       // int SAVE_Load(void)
using VoidHookFn = void (*)();      // SAVE_LoadCharacterAll / GAMESTATE_ProcessMapChange
SaveSaveFn g_backup_save_save = nullptr;
GoToNewGameFn g_backup_goto_new_game = nullptr;
SelectCharBackFn g_backup_select_back = nullptr;
GameStartResumeGameFn g_backup_game_start_resume_game = nullptr;
SaveLoadFn g_backup_save_load = nullptr;
SaveLoadFn g_backup_save_load_file = nullptr;    // int SAVE_LoadFile(void)
VoidHookFn g_backup_load_character_all = nullptr;
VoidHookFn g_backup_process_map_change = nullptr;

bool main_thread_now() {
    return g_game != nullptr && g_game->thread.is_main_thread != nullptr &&
           g_game->thread.is_main_thread() != 0;
}

// 同帧读档确认门（kTryConfirmOnPlay 桥接体，宿主 save_route 派发）：
// 1) 无 pending / 非 kResume（新档 selection）→ Idle，原版 SetState(0) 照常；
// 2) 对象有效性由宿主 thunk 前置（call.class_index 携带），缺失时不确认；
// 3) 门运行标记在任何 kResume 裁决前落位（外层 wrapper 返回时据此同帧收敛）。
uint32_t cs_try_confirm_on_play(bool world_objects_valid) {
    uint64_t pending_token = 0;
    int32_t pending_target = -1;
    uint32_t pending_kind = 0;
    if (!save_transition_pending_info(&pending_token, &pending_target, &pending_kind) ||
        pending_kind != static_cast<uint32_t>(TransitionKind::kResume)) {
        return contracts::kQolPlayConfirmIdle;
    }
    save_transition_note_play_gate_ran();
    if (!world_objects_valid) {
        // SAVE_Load=1 不保证角色对象有效（game 层事实由宿主 thunk 校验）：不确认，
        // 外层 wrapper 返回时同帧 cancel，session 保持非 ready。
        CS_LOG_WARN(kCoreSaveLogDomain,
                    "reject op=play_confirm token=%llu slot=%d reason=world_objects_missing",
                    static_cast<unsigned long long>(pending_token), pending_target);
        return contracts::kQolPlayConfirmFailed;
    }
    const uint32_t outcome = save_transition_try_confirm_on_play();
    if (outcome == contracts::kQolPlayConfirmDone) resume_timer_disarm();
    return outcome;
}

// ---- save_route 领域回调（宿主锁外、主线程执行）----

QolResult cs_native_call(void* /*user*/, const contracts::QolSaveNativeCall* call,
                         contracts::QolSaveDomainStatus* out) {
    if (call == nullptr || call->size < sizeof(*call))
        return contracts::error(kQolErrInvalidArgument, "invalid native call", 17);
    if (out != nullptr) {
        out->size = sizeof(*out);
        out->state = static_cast<uint32_t>(contracts::QolSaveState::kPending);
        out->outcome = 0;
        out->slot = call->target_slot;
        out->epoch = 0;
        out->transaction = 0;
        out->transition = 0;
        out->original.size = sizeof(out->original);
        out->original.invoked = 0;
        out->original.result_valid = 0;
        out->original.original_result = 0;
    }
    const auto kind = static_cast<contracts::QolSaveCallKind>(call->kind);
    switch (kind) {
        case contracts::QolSaveCallKind::kSave: {
            // 联合保存事务：SAVE_Save 的普通保存路径（session ready）。
            std::string body;
            const auto settled = save_coordinator_save_entry(
                call->target_slot, 0, g_frame.load(), out != nullptr ? &out->original : nullptr,
                &body);
            if (out != nullptr) {
                out->state = static_cast<uint32_t>(
                    settled == qol::features::core_save::SaveSettle::kCommitted
                        ? contracts::QolSaveState::kDone
                        : settled == qol::features::core_save::SaveSettle::kPending
                              ? contracts::QolSaveState::kPending
                              : contracts::QolSaveState::kFailed);
            }
            return settled == qol::features::core_save::SaveSettle::kFailed
                       ? contracts::error(kQolErrBlocked, "save transaction failed", 21)
                       : contracts::ok();
        }
        case contracts::QolSaveCallKind::kResume:
        case contracts::QolSaveCallKind::kBeginNew: {
            // 读档/新档发起：begin_transition（target 为调用方已校验的请求槽）。
            uint64_t token = 0;
            const auto began = save_transition_begin(
                kind == contracts::QolSaveCallKind::kResume
                    ? static_cast<uint32_t>(TransitionKind::kResume)
                    : static_cast<uint32_t>(TransitionKind::kBeginNew),
                call->target_slot, &token);
            if (out != nullptr) out->transition = token;
            if (kind == contracts::QolSaveCallKind::kResume && contracts::succeeded(began)) {
                bind_transition_ticket_context(token, contracts::kQolSaveWriteEnterSlot,
                                               call->target_slot);
                resume_timer_arm(token);
                g_catch_up_blocked_slot.store(-1, std::memory_order_release);
            }
            if (kind == contracts::QolSaveCallKind::kBeginNew && contracts::succeeded(began)) {
                bind_transition_ticket_context(token, contracts::kQolSaveWriteCreateSlot,
                                               call->target_slot);
                g_selection_token.store(token, std::memory_order_release);
                g_catch_up_blocked_slot.store(-1, std::memory_order_release);
            }
            return began;
        }
        case contracts::QolSaveCallKind::kMaintenance:
            // save_enter readiness 探针：确认序发布 ready 后才允许旧回调与事件派发。
            return save_transition_ready_for_save_enter()
                       ? contracts::ok()
                       : contracts::error(kQolErrBlocked, "save enter not ready", 18);
        case contracts::QolSaveCallKind::kCancelTransition:
            // 原版未启动/明确失败的出口取消未决转换（释放 token/lease，不伪装恢复已删 dat）。
            return save_transition_cancel(call->transition);
        case contracts::QolSaveCallKind::kTryConfirmOnPlay: {
            // SetState(0) 前的同帧确认门；call.class_index 携带 game 层对象有效性。
            // out->state 直返裁决：0=kIdle/1=kDone/2=kFailed（QolSaveState 值域对齐）。
            const uint32_t outcome =
                cs_try_confirm_on_play(call->class_index != 0);
            if (out != nullptr) out->state = outcome;
            return outcome == contracts::kQolPlayConfirmFailed
                       ? contracts::error(kQolErrBlocked, "play confirm failed", 18)
                       : contracts::ok();
        }
        case contracts::QolSaveCallKind::kPendingInfo: {
            // 只读查询：out->transition=token、out->slot=target、out->reserved=kind。
            uint64_t pending_token = 0;
            int32_t pending_target = -1;
            uint32_t pending_kind = 0;
            const bool has =
                save_transition_pending_info(&pending_token, &pending_target, &pending_kind);
            if (out != nullptr) {
                out->transition = pending_token;
                out->slot = pending_target;
                out->reserved = pending_kind;
                out->state = static_cast<uint32_t>(
                    has ? contracts::QolSaveState::kDone : contracts::QolSaveState::kPending);
            }
            return contracts::ok();
        }
        default:
            return contracts::error(kQolErrInvalidArgument, "unsupported save call kind", 24);
    }
}

QolResult cs_render_ready(void* /*user*/, uint64_t /*transition*/,
                          const contracts::QolSaveAdapterState* /*state*/,
                          contracts::QolSaveDomainStatus* /*out*/) {
    // Game 层 thunk 目前只经 native_call 派发；render_ready 由 Adapter 观测驱动，
    // core.save 确认序自行读取 Adapter 状态（save_transition_observe），无独立消费者。
    return contracts::error(kQolErrUnsupported, "render ready unused", 18);
}

QolResult cs_prepare_stop(void* /*user*/) {
    // 停用前置（§9）：存在未决转换，或任一槽健康非 healthy（未决事务/降级）时 Busy。
    const auto prepared = save_transition_prepare_stop();
    if (!contracts::succeeded(prepared)) return prepared;
    for (int32_t slot = 0; slot <= 2; ++slot) {
        if (!save_coordinator_permits_transition(slot))
            return contracts::error(kQolErrBusy, "save transaction pending", 22);
    }
    return contracts::ok();
}

// RenderPre 观测面（save-serial-confirm 之后职责收窄）：
// 1) catch-up：session 非 ready 且无未决转换、世界就绪时同帧 begin + confirm 补加载；
//    失败 cancel + 设槽屏障，不逐帧 begin。
// 2) kResume 不再由本观测确认：同帧串行门（ProcessMapChange SetState(0) 前的
//    save_transition_try_confirm_on_play）是唯一确认路径；此处只保留漏钩诊断
//    （候选长期未被门消费 = 门 patch 未运行），不再把 SAVE_IsOK/world_ready 当确认信号。
// 3) kBeginNew（新档 selection）仍由本观测确认：新档世界进入没有 SAVE_Load 成功候选
//    可串行（准入在选角出口），确认序语义与迁移前一致。
void save_transition_observe() {
    const uint64_t now = g_logic_frame.load();
    // 当前 world 的受控 catch-up/重新激活：session 非 ready 且无未决转换、Adapter 观测到
    // 世界就绪时，按当前槽发起 resume 转换（ensure+加载现存 sidecar，不执行新档 reset）。
    // 覆盖「已进档时启用/停用后再启用」的当前档补加载，加载前操作门保持关闭。
    if (g_save_tx != nullptr && g_save_tx->read_state != nullptr) {
        contracts::QolSlotSession current{
            -1, static_cast<uint32_t>(contracts::QolSlotSessionState::kUnavailable), 0};
        if (contracts::succeeded(slot_data_api().session(&current)) &&
            current.state != static_cast<uint32_t>(contracts::QolSlotSessionState::kReady)) {
            uint64_t pending_token = 0;
            int32_t pending_target = -1;
            uint32_t pending_kind = 0;
            if (!save_transition_pending_info(&pending_token, &pending_target, &pending_kind)) {
                contracts::QolSaveAdapterState st{};
                st.size = sizeof(st);
                const auto catch_up_read = g_save_tx->read_state(g_save_tx->adapter_ctx, &st);
                if (contracts::succeeded(catch_up_read) && st.world_ready == 0)
                    g_catch_up_blocked_slot.store(-1, std::memory_order_release);
                if (contracts::succeeded(catch_up_read) && st.world_ready != 0 &&
                    st.current_slot >= 0 && st.current_slot <= 2 &&
                    st.current_slot != g_catch_up_blocked_slot.load(std::memory_order_acquire)) {
                    uint64_t token = 0;
                    const auto began = save_transition_begin(
                        static_cast<uint32_t>(TransitionKind::kResume), st.current_slot, &token);
                    if (contracts::succeeded(began)) {
                        // 世界已就绪：同帧确认补加载，不武装看门狗（失败即同帧收敛）。
                        const auto confirmed = save_transition_confirm(token, st.current_slot);
                        if (contracts::succeeded(confirmed)) {
                            CS_LOG_INFO(kCoreSaveLogDomain,
                                        "op=load result=ready slot=%d token=%llu "
                                        "trigger=catch_up",
                                        st.current_slot,
                                        static_cast<unsigned long long>(token));
                        } else {
                            (void)save_transition_cancel(token, "failed",
                                                         "catch_up_confirm_failed");
                            g_catch_up_blocked_slot.store(st.current_slot,
                                                          std::memory_order_release);
                            CS_LOG_WARN(kCoreSaveLogDomain,
                                        "op=load result=failed slot=%d token=%llu "
                                        "trigger=catch_up code=%d",
                                        st.current_slot,
                                        static_cast<unsigned long long>(token), confirmed.code);
                        }
                    } else {
                        CS_LOG_WARN(kCoreSaveLogDomain,
                                    "catch-up transition begin failed slot=%d code=%d trigger=catch_up",
                                    st.current_slot, began.code);
                    }
                }
            }
        }
    }
    uint64_t token = 0;
    int32_t target = -1;
    uint32_t kind = 0;
    if (!save_transition_pending_info(&token, &target, &kind)) return;
    if (g_save_tx == nullptr || g_save_tx->read_state == nullptr) return;
    const bool resume_like = kind == static_cast<uint32_t>(TransitionKind::kResume);
    // kResume：确认已收口到同帧串行门；这里只做漏钩诊断（候选长期未被门消费说明
    // +0x198 门 patch 未运行），不确认、不重置任何期限。
    if (resume_like) {
        uint64_t candidate_token = 0;
        int32_t candidate_slot = -1;
        uint64_t candidate_frame = 0;
        if (save_transition_load_candidate(&candidate_token, &candidate_slot, &candidate_frame) &&
            candidate_token == token && now > candidate_frame + kResumeLeakDiagFrames &&
            g_leak_warned_token.exchange(token, std::memory_order_acq_rel) != token) {
            CS_LOG_WARN(kCoreSaveLogDomain,
                        "op=load result=unconfirmed token=%llu slot=%d reason=play_gate_missing",
                        static_cast<unsigned long long>(token), candidate_slot);
        }
        return;
    }
    contracts::QolSaveAdapterState state{};
    state.size = sizeof(state);
    const auto read = g_save_tx->read_state(g_save_tx->adapter_ctx, &state);
    if (!contracts::succeeded(read) || state.world_ready == 0 || state.current_slot != target) {
        // world 未就绪或观测槽不匹配：不确认（新档 selection 在 world 就绪前可无限期
        // 等待用户操作，Back/确认结束均走 cancel 出口；不参与读档确认期限）。
        if (contracts::succeeded(read) && state.world_ready == 0)
            g_catch_up_blocked_slot.store(-1, std::memory_order_release);
        return;
    }
    // 节流仅在实际执行 confirm 后更新；首次尝试与新 token 独立放行，首次失败后可立即重试。
    // kBeginNew 无独立期限（看门狗 timer 只武装 kResume begin），确认失败由下一帧重试。
    const uint64_t last_token = g_last_confirm_token.load(std::memory_order_acquire);
    const uint64_t last = g_last_confirm_attempt.load(std::memory_order_acquire);
    if (save_transition_confirm_throttled(last_token, token, last, now, 30))
        return;  // 同一 token 上次实际执行不足 30 帧前。
    g_last_confirm_token.store(token, std::memory_order_release);
    g_last_confirm_attempt.store(now, std::memory_order_release);
    const auto confirmed = save_transition_confirm(token, state.current_slot);
    if (contracts::succeeded(confirmed)) {
        // 只有确认成功才拆计时器与窗口标记；失败保持运行，由超时 cancel 收敛。
        resume_timer_disarm();
        // selection token 按 token compare-exchange 清零（误配/复用防线）。
        uint64_t expected_selection = token;
        (void)g_selection_token.compare_exchange_strong(expected_selection, 0,
                                                        std::memory_order_acq_rel,
                                                        std::memory_order_acquire);
    }
}

void save_transition_timeout_frame(uint64_t now) {
    if (!g_resume_timer_started.load(std::memory_order_acquire)) return;
    uint64_t token = 0;
    int32_t target = -1;
    if (!save_transition_pending_observation(&token, &target) ||
        token != g_resume_timer_token.load(std::memory_order_acquire)) return;
    uint64_t elapsed_frames = g_resume_elapsed_frames.load(std::memory_order_acquire);
    uint64_t last_frame = g_resume_last_frame.load(std::memory_order_acquire);
    uint64_t backward_window_begin =
        g_resume_clock_backward_window_begin.load(std::memory_order_acquire);
    uint32_t backward_count = g_resume_clock_backward_count.load(std::memory_order_acquire);
    const auto timeout = save_transition_timeout_tick(
        true, &elapsed_frames, &last_frame, &backward_window_begin, &backward_count, now,
        kResumeConfirmTimeoutFrames, kResumeClockBackwardLimit);
    g_resume_elapsed_frames.store(elapsed_frames, std::memory_order_release);
    g_resume_last_frame.store(last_frame, std::memory_order_release);
    g_resume_clock_backward_window_begin.store(backward_window_begin, std::memory_order_release);
    g_resume_clock_backward_count.store(backward_count, std::memory_order_release);
    if (timeout != TransitionTimeoutTick::kExpired) return;
    const auto cancelled = save_transition_cancel(token, "cancelled", "timeout");
    if (contracts::succeeded(cancelled)) {
        // 封锁该槽的 catch-up 重试：防止超时 cancel 后同世界内每帧重新 begin 抖动。
        g_catch_up_blocked_slot.store(target, std::memory_order_release);
        resume_timer_disarm();
        // selection token 按 token compare-exchange 清零（看门狗取消同样不悬挂旧 selection）。
        uint64_t expected_selection = token;
        (void)g_selection_token.compare_exchange_strong(expected_selection, 0,
                                                        std::memory_order_acq_rel,
                                                        std::memory_order_acquire);
    } else {
        CS_LOG_WARN(kCoreSaveLogDomain,
                    "op=load result=failed slot=%d token=%llu reason=timeout_cancel_failed code=%d",
                    target, static_cast<unsigned long long>(token), cancelled.code);
    }
}

// ---- 临时钻石诊断探针（只读；确认 c18q slot0/1 钻石报错根因后整体移除）----
// 目的：区分钻石报错属于 i4dr_phase==0（会话未启动）、==4（pair/身份校验失败已
// quarantine）、==2（会话 ready 但 HUD 读的余额源不对）还是 NetworkStore_i32Gem
// 未初始化/异常。每 60 帧一行 INFO（diag diamond ...）；game 层原语不可用
//（g_base 未就绪）时不输出。只读 i4dr_phase/ready/quarantined/balance 与全局
// 余额；不 hook、不调用任何改变状态的函数。
// plugin_boundary 禁止 include game/access、check_offsets 禁止插件引用 g_base：
// 槽号与余额经 qol::game::save_current_slot / save_netstore_gem extern 声明
//（文件头、匿名命名空间外）引用，随探针一并移除。Host 测试无 libgame/libi4ext
// 环境，整段只在 Android 编译。
#if defined(__ANDROID__)
using I4drIntFn = int (*)();
using I4drBalanceFn = int (*)(int*);
// RTLD_NOLOAD 引用：不 dlclose（游戏已加载的库），句柄保留到进程结束；install/
// deactivate 只置空待重新解析。解析失败只记一次 unavailable（复位后允许重记）。
void* g_diamond_dlopen_handle = nullptr;
bool g_diamond_unavailable_logged = false;
uint64_t g_diamond_probe_frames = 0;
I4drIntFn g_fn_i4dr_phase = nullptr;
I4drIntFn g_fn_i4dr_ready = nullptr;
I4drIntFn g_fn_i4dr_quarantined = nullptr;
I4drBalanceFn g_fn_i4dr_balance = nullptr;

void diamond_diag_reset_handles() {
    g_diamond_dlopen_handle = nullptr;
    g_diamond_unavailable_logged = false;
    g_diamond_probe_frames = 0;
    g_fn_i4dr_phase = nullptr;
    g_fn_i4dr_ready = nullptr;
    g_fn_i4dr_quarantined = nullptr;
    g_fn_i4dr_balance = nullptr;
}

bool diamond_diag_resolve() {
    if (g_diamond_dlopen_handle == nullptr) {
        g_diamond_dlopen_handle = dlopen("libi4ext.so", RTLD_NOLOAD | RTLD_LAZY);
        if (g_diamond_dlopen_handle == nullptr) {
            if (!g_diamond_unavailable_logged) {
                g_diamond_unavailable_logged = true;
                CS_LOG_INFO(kCoreSaveLogDomain,
                            "diag diamond unavailable reason=libi4ext_not_loaded");
            }
            return false;
        }
    }
    if (g_fn_i4dr_phase != nullptr) return true;  // 同一批 dlsym，全部就绪即不再解析。
    g_fn_i4dr_phase = reinterpret_cast<I4drIntFn>(dlsym(g_diamond_dlopen_handle, "i4dr_phase"));
    g_fn_i4dr_ready = reinterpret_cast<I4drIntFn>(dlsym(g_diamond_dlopen_handle, "i4dr_ready"));
    g_fn_i4dr_quarantined =
        reinterpret_cast<I4drIntFn>(dlsym(g_diamond_dlopen_handle, "i4dr_quarantined"));
    g_fn_i4dr_balance =
        reinterpret_cast<I4drBalanceFn>(dlsym(g_diamond_dlopen_handle, "i4dr_balance"));
    if (g_fn_i4dr_phase == nullptr || g_fn_i4dr_ready == nullptr ||
        g_fn_i4dr_quarantined == nullptr || g_fn_i4dr_balance == nullptr) {
        g_fn_i4dr_phase = nullptr;
        g_fn_i4dr_ready = nullptr;
        g_fn_i4dr_quarantined = nullptr;
        g_fn_i4dr_balance = nullptr;
        if (!g_diamond_unavailable_logged) {
            g_diamond_unavailable_logged = true;
            CS_LOG_INFO(kCoreSaveLogDomain, "diag diamond unavailable reason=dlsym_failed");
        }
        return false;
    }
    return true;
}

void diamond_diag_probe() {
    ++g_diamond_probe_frames;
    if (g_diamond_probe_frames % 60 != 0) return;
    if (!diamond_diag_resolve()) return;
    // game 层原语内含 g_base 就绪检查：余额不可读（启动早期）即不输出，避免刷屏。
    int32_t netstore_gem = 0;
    if (!qol::game::save_netstore_gem(&netstore_gem)) return;
    const int slot = qol::game::save_current_slot();
    int snapshot = -1;
    const int balance_rc = g_fn_i4dr_balance(&snapshot);
    if (balance_rc != 0) snapshot = -1;  // balance 失败时 snapshot 记 -1。
    CS_LOG_INFO(kCoreSaveLogDomain,
                "diag diamond slot=%d phase=%d ready=%d quarantined=%d balance_rc=%d "
                "snapshot=%d netstore_gem=%d",
                slot, g_fn_i4dr_phase(), g_fn_i4dr_ready(), g_fn_i4dr_quarantined(), balance_rc,
                snapshot, netstore_gem);
}
#endif  // defined(__ANDROID__)

int32_t slot_data_frame(int64_t frame, void*) {
    g_frame.store(static_cast<uint64_t>(frame), std::memory_order_release);
    slot_data_pump();
    save_transition_observe();
    // 生产帧任务推进 hook 入口发起且仍 pending 的保存事务（HTTP 票据不重复推进）。
    save_coordinator_pump(g_frame.load());
    // world 内 RenderPre 也推进确认超时：LogicPre 时钟在部分 world 态不运行时，
    // 确认期限仍能到期（tick 按 now-last_frame 累加，双驱动不重复计时）。
    save_transition_timeout_frame(g_frame.load());
#if defined(__ANDROID__)
    // 临时钻石诊断探针（只读、60 帧限频；随 RenderPre 帧任务推进）。
    diamond_diag_probe();
#endif
    return 1;
}

// LogicPre 时钟：非 world 态（RenderPre 不执行）也持续运行，供确认超时等待。
int32_t logic_clock_frame(int64_t frame, void*) {
    const auto now = static_cast<uint64_t>(frame);
    g_logic_frame.store(now, std::memory_order_release);
    save_transition_timeout_frame(now);
    return 1;
}

// ---- 资源 handler（游戏直接调用；trampoline 为 hook 引擎交还原函数）----

// hook:SAVE_Save handler。游戏可见 int = 原版真实返回（invoked=1）；
// 协调器未执行原版（prepare 失败/旁路拒绝）返回 0（invoked=0，fail-closed）。
int save_save_wrapper() {
    if (!main_thread_now()) {
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=not_main_thread");
        return 0;
    }
    contracts::QolSlotSession session{-1, 0, 0};
    const bool ready = contracts::succeeded(slot_data_api().session(&session)) &&
                       session.state == static_cast<uint32_t>(
                           contracts::QolSlotSessionState::kReady) &&
                       save_coordinator_installed();
    CS_LOG_INFO(kCoreSaveLogDomain, "diag save_enter caller=%p slot=%d state=%u ready=%d",
                __builtin_return_address(0), session.slot, session.state, ready ? 1 : 0);
    if (!ready) {
        // c18q 诊断（DEBUG，默认关闭）：0x129f24 NOP 与源码注释不一致，待确认变体在
        // session 非 ready 时 SAVE_Save 的真实行为。两行区分事实：本行=wrapper 被调用，
        // original=1 行=原版实际执行（缺席即早期返回未执行原版）。logger 按调用点对
        // DEBUG 去重限频，不额外做调用方限频。
        ::qol::features::core_save::core_save_log(
            0, __FILE__, __LINE__, "dispatch op=save_notready slot=%d state=%u", session.slot,
            session.state);
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_notready slot=%d state=%u", session.slot,
                    session.state);
        // session 非 ready：SAVE_Save 只在读档转换窗口内有合法语境（SAVE_LoadCharacterAll
        // 内部 bl）。按 loading 旁路矩阵经 Adapter 探针判定；拒绝/无凭据一律 0。
        if (g_save_tx == nullptr || g_save_tx->probe_loading_bypass == nullptr) {
            CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=probe_api_unavailable");
            return 0;
        }
        contracts::QolSlotOperationLease lease{};
        int32_t target = -1;
        if (!save_transition_bypass_lease(&lease, &target)) {
            CS_LOG_INFO(kCoreSaveLogDomain,
                        "diag save_notready reject reason=bypass_lease_failed");
            CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=bypass_lease_failed");
            return 0;
        }
        uint64_t token = 0;
        (void)save_transition_pending_observation(&token, nullptr);
        contracts::QolSaveOriginalResult original{};
        original.size = sizeof(original);
        const auto probed = g_save_tx->probe_loading_bypass(g_save_tx->adapter_ctx, &lease, target);
        if (!contracts::succeeded(probed)) {
            g_resume_failure_reason = "bypass_probe_failed";
            CS_LOG_INFO(kCoreSaveLogDomain,
                        "diag save_notready reject reason=bypass_probe_failed");
            CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=bypass_probe_failed");
            return 0;
        }
        // 旁路放行：直接经 Adapter trampoline 执行原版（与普通保存共用受控入口；
        // Adapter 在此窗口标记 joint in-flight，拒绝嵌套事务）。
        const auto invoked = g_save_tx->call_original_save(g_save_tx->adapter_ctx, &lease, target,
                                                           &original);
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_original invoked=%d result_valid=%d result=%d",
                    static_cast<int>(original.invoked), static_cast<int>(original.result_valid),
                    original.original_result);
        if (!contracts::succeeded(invoked) || original.invoked == 0) {
            g_resume_failure_reason = "save_not_invoked";
            CS_LOG_INFO(kCoreSaveLogDomain, "diag save_notready reject reason=save_not_invoked");
            CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=save_not_invoked");
            return 0;
        }
        ::qol::features::core_save::core_save_log(
            0, __FILE__, __LINE__, "dispatch op=save_notready slot=%d token=%llu original=1",
            target, static_cast<unsigned long long>(token));
        return original.result_valid != 0 ? original.original_result : 0;
    }
    // 普通保存：经宿主 save_route 派发进入唯一协调器（owner 停用后派发被摘除）。
    if (g_sdk == nullptr || g_sdk->save_route == nullptr ||
        g_sdk->save_route->dispatch == nullptr) {
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=route_unavailable");
        return 0;
    }
    contracts::QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(contracts::QolSaveCallKind::kSave);
    call.target_slot = session.slot;
    call.class_index = -1;
    call.origin = static_cast<uint32_t>(contracts::QolSaveOrigin::kOrdinary);
    contracts::QolSaveDomainStatus status{};
    status.size = sizeof(status);
    const auto routed =
        g_sdk->save_route->dispatch(g_sdk->save_route->host_ctx, g_owner, &call, &status);
    CS_LOG_INFO(kCoreSaveLogDomain, "diag save_route code=%d invoked=%d result_valid=%d result=%d",
                routed.code, static_cast<int>(status.original.invoked),
                static_cast<int>(status.original.result_valid),
                status.original.original_result);
    // 游戏可见 int = 原版真实返回；原版未执行（invoked=0）或派发失败返回 0。
    if (routed.code == kQolErrNotFound) {
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=route_not_bound");
        return 0;  // binding 已摘除：不执行。
    }
    if (status.original.invoked == 0) {
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_return_zero reason=original_not_invoked");
        return 0;
    }
    return status.original.result_valid != 0 ? status.original.original_result : 0;
}

// hook:SaveSlot_GoToNewGame handler：入口 begin（kBeginNew）；准入关闭（槽健康/转换
// 在途/prepare_detach 拒绝）不进入新档流程（fail-closed，不执行删档与状态写）。
// 重入（selection 悬挂后再点空槽）：先取消旧 selection token 再 begin。
void goto_new_game_wrapper(int32_t slot) {
    if (!main_thread_now() || slot < 0 || slot > 2) return;
    uint64_t token = 0;
    auto began = save_transition_begin(static_cast<uint32_t>(TransitionKind::kBeginNew), slot,
                                       &token);
    if (!contracts::succeeded(began)) {
        const uint64_t stale = g_selection_token.exchange(0, std::memory_order_acq_rel);
        if (stale != 0) {
            (void)save_transition_cancel(stale);
            CS_LOG_INFO(kCoreSaveLogDomain,
                         "rejected new game; cancelled stale selection token=%llu", stale);
        }
        began = save_transition_begin(static_cast<uint32_t>(TransitionKind::kBeginNew), slot,
                                      &token);
    }
    if (!contracts::succeeded(began)) {
        log_message(g_sdk, "[core.save] new game begin rejected; original transition blocked");
        return;
    }
    g_selection_token.store(token, std::memory_order_release);
    if (g_backup_goto_new_game != nullptr) g_backup_goto_new_game(slot);
}

// hook:GAME_StartResumeGame handler：所有继续存档入口的统一转换校验。
// 按钮 call patch / API 路径已先 begin；此处按 core pending（唯一真相）裁决：同槽
// kResume 直接透传原版，异槽/新档 selection 拒绝。宽 loading bypass 已收窄到
// SAVE_LoadCharacterAll（见 save_load_character_all_wrapper），本入口不再建 scope。
int save_resume_entry_wrapper(int32_t slot) {
    if (!main_thread_now() || slot < 0 || slot > 2 ||
        g_backup_game_start_resume_game == nullptr) {
        return 0;
    }
    uint64_t pending_token = 0;
    int32_t pending_target = -1;
    uint32_t pending_kind = 0;
    if (save_transition_pending_info(&pending_token, &pending_target, &pending_kind)) {
        if (pending_kind != static_cast<uint32_t>(TransitionKind::kResume) ||
            pending_target != slot) {
            // 异槽/新档在途：拒绝，避免把别的转换上下文套进本次读档。
            CS_LOG_WARN(kCoreSaveLogDomain,
                        "reject resume entry slot=%d pending=%d kind=%u", slot, pending_target,
                        pending_kind);
            return 0;
        }
        // 同槽透传：转换已 begin，确认序由 ProcessMapChange 同帧串行门接管。
        return g_backup_game_start_resume_game(slot);
    }
    // 无未决转换（未覆盖的游戏 UI 入口）：begin 后透传；不建 loading bypass scope。
    uint64_t token = 0;
    const QolResult began = save_transition_begin(
        static_cast<uint32_t>(TransitionKind::kResume), slot, &token);
    if (!contracts::succeeded(began)) {
        CS_LOG_WARN(kCoreSaveLogDomain,
                    "resume entry begin rejected slot=%d code=%d entry=resume", slot, began.code);
        return 0;
    }
    resume_timer_arm(token);
    g_resume_failure_reason = nullptr;
    const int result = g_backup_game_start_resume_game(slot);
    if (result == 0) {
        // 原版未启动/明确失败：释放 token/lease 与确认计时器，且不留下 save_enter pending。
        const char* reason = g_resume_failure_reason != nullptr
                                 ? g_resume_failure_reason : "original_resume_failed";
        (void)save_transition_cancel(token, "failed", reason);
        g_resume_failure_reason = nullptr;
        resume_timer_disarm();
        return 0;
    }
    return result;
}

// hook:SelectCharacter_ButtonBackExe handler：选角取消只释放 selection token/lease
//（已删 dat 不伪装恢复；provider 撤销 transitioning，session 回 Unavailable）。
void select_char_back_wrapper() {
    const uint64_t token = g_selection_token.exchange(0, std::memory_order_acq_rel);
    if (token != 0) (void)save_transition_cancel(token);
    if (g_backup_select_back != nullptr) g_backup_select_back();
}

// ---- 同帧读档确认（save-serial-confirm）的四个 hook handler ----

// hook:SAVE_Load handler：调用 backup 后在正常返回处读 w0。本 hook 降级为诊断与已知
// 失败标记：candidate 由 SAVE_LoadCharacterAll hook 建立（SAVE_Load 在 c18q 为间接调用
// /可能被隐藏段绕过，未命中不得阻断候选）。返回非 1（文件成功但挂接/地图阶段失败等）
// 标记 load_failed，由紧随的 ProcessMapChange settle 同帧收敛；失败尾跳不回本 wrapper
// 时由下一 settle（file attempt 已标记）或看门狗收敛。
int save_load_entry_wrapper() {
    CS_LOG_INFO(kCoreSaveLogDomain, "diag save_load_enter caller=%p",
                __builtin_return_address(0));
    if (g_backup_save_load == nullptr) {
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_load_exit result=0");
        return 0;
    }
    const int result = g_backup_save_load();
    if (result != 1 && main_thread_now()) {
        save_transition_note_load_attempt_failed();
    }
    CS_LOG_INFO(kCoreSaveLogDomain, "diag save_load_exit result=%d", result);
    return result;
}

// ---- SAVE_LoadFile hook（加载尝试两相标记；候选与失败收敛的输入）----
// 入口：pending kResume 且当前槽==目标槽时记录 attempt（清 file_loaded/load_failed）；
// 正常返回：w0==1 → file_loaded、w0==0 → load_failed（普通返回，同帧收敛判据）。
// SAVE_LoadFile 无入参（槽号由其自身从当前槽全局读取，反汇编核实），wrapper 原型
// int(*)(void) 与真实 ABI 一致；无 pending/异槽不记录、不改状态。

void save_load_file_begin_impl() {
    if (!main_thread_now()) return;
    uint64_t pending_token = 0;
    int32_t pending_target = -1;
    uint32_t pending_kind = 0;
    if (!save_transition_pending_info(&pending_token, &pending_target, &pending_kind) ||
        pending_kind != static_cast<uint32_t>(TransitionKind::kResume)) {
        return;
    }
    int32_t current = -1;
    if (g_port == nullptr || g_port->read.current_slot == nullptr ||
        !contracts::succeeded(g_port->read.current_slot(&current)) || current != pending_target) {
        return;  // 异槽/槽不可用：不记录 attempt（不取消、不改状态）。
    }
    (void)save_transition_note_load_file_begin(pending_token, pending_target,
                                               g_logic_frame.load());
}

int save_load_file_return_impl(int result) {
    if (main_thread_now()) save_transition_note_load_file_result(result == 1);
    return result;
}

int save_load_file_wrapper() {
    CS_LOG_INFO(kCoreSaveLogDomain, "diag save_load_file_enter caller=%p",
                __builtin_return_address(0));
    if (g_backup_save_load_file == nullptr) {
        CS_LOG_INFO(kCoreSaveLogDomain, "diag save_load_file_exit result=0");
        return 0;
    }
    save_load_file_begin_impl();
    const int result = save_load_file_return_impl(g_backup_save_load_file());
    CS_LOG_INFO(kCoreSaveLogDomain, "diag save_load_file_exit result=%d", result);
    return result;
}

// hook:SAVE_LoadCharacterAll handler：入口建立成功候选（SAVE_LoadCharacterAll 只在
// SAVE_LoadFile 成功后被 SAVE_Load 直接调用——bl 0x129c98，候选不依赖 SAVE_Load 入口
// hook 命中）；随后建 loading bypass scope（begin→backup→end，覆盖内部唯一
// bl SAVE_Save@0x129f24）。无未决 kResume（新档 selection/普通调用）直接透传；
// scope 占用（重入/嵌套）拒绝执行内部含 SAVE_Save 的加载（fail-closed）。

bool save_load_characters_candidate_impl() {
    if (!main_thread_now()) return false;
    uint64_t pending_token = 0;
    int32_t pending_target = -1;
    uint32_t pending_kind = 0;
    if (!save_transition_pending_info(&pending_token, &pending_target, &pending_kind) ||
        pending_kind != static_cast<uint32_t>(TransitionKind::kResume)) {
        return false;
    }
    // 候选由 transition 层校验 file attempt（attempted && file_loaded && token/slot 匹配）。
    const bool marked =
        save_transition_note_load_characters_begin(g_logic_frame.load());
    if (!marked) {
        CS_LOG_WARN(kCoreSaveLogDomain,
                    "reject op=load_characters token=%llu slot=%d reason=file_load_not_confirmed",
                    static_cast<unsigned long long>(pending_token), pending_target);
    }
    return marked;
}

void save_load_character_all_wrapper() {
    CS_LOG_INFO(kCoreSaveLogDomain, "diag load_characters_enter caller=%p",
                __builtin_return_address(0));
    if (g_backup_load_character_all == nullptr) return;
    if (!main_thread_now()) {
        g_backup_load_character_all();
        return;
    }
    uint64_t pending_token = 0;
    int32_t pending_target = -1;
    uint32_t pending_kind = 0;
    if (!save_transition_pending_info(&pending_token, &pending_target, &pending_kind) ||
        pending_kind != static_cast<uint32_t>(TransitionKind::kResume)) {
        CS_LOG_INFO(kCoreSaveLogDomain,
                    "diag load_characters_passthrough reason=no_pending_resume");
        g_backup_load_character_all();
        return;
    }
    const auto& hooks = qol::contracts::qol_runtime_hooks();
    uint64_t bypass = 0;
    if (hooks.save_load_bypass_begin != nullptr) {
        bypass = hooks.save_load_bypass_begin(
            pending_token, pending_target,
            static_cast<uint32_t>(contracts::QolSaveCallKind::kResume));
    }
    if (bypass == 0) {
        // scope 占用（重入/嵌套）或 hook 缺失：不执行原版挂接，也不建立候选——角色
        // 实际未挂接时置位候选会让 +0x198 门凭旧角色指针假确认。fail-closed：门
        // Failed → 外层 settle 同帧 cancel，不产生假 ready。
        CS_LOG_WARN(kCoreSaveLogDomain,
                    "skip op=load_characters slot=%d token=%llu reason=bypass_scope_occupied",
                    pending_target, static_cast<unsigned long long>(pending_token));
        CS_LOG_INFO(kCoreSaveLogDomain, "diag load_characters_skip reason=bypass_zero");
        return;
    }
    CS_LOG_INFO(kCoreSaveLogDomain, "open bypass scope slot=%d token=%llu entry=load_character_all",
                pending_target, static_cast<unsigned long long>(pending_token));
    g_backup_load_character_all();
    // 成功候选只在原版挂接正常返回后建立（角色已实际挂接）；提前返回/异常不经过此处，
    // 候选不置位（void 返回无法区分内部失败，fail-closed 交给门/settle）。
    const bool candidate_marked = save_load_characters_candidate_impl();
    CS_LOG_INFO(kCoreSaveLogDomain, "diag load_characters_returned candidate=%d",
                candidate_marked ? 1 : 0);
    if (hooks.save_load_bypass_end != nullptr) hooks.save_load_bypass_end(bypass);
    CS_LOG_INFO(kCoreSaveLogDomain, "close bypass scope slot=%d token=%llu entry=load_character_all",
                pending_target, static_cast<unsigned long long>(pending_token));
}

// hook:GAMESTATE_ProcessMapChange handler（外层 wrapper）：entry 快照本次 invocation
// 的 pending kResume token 并复位门标记；backup 返回时若本次 invocation 已过 SetState(0)
// 确认门且 attempt 仍未确认，同帧 cancel（释放 token/lease、session Unavailable、设
// catch-up 屏障）。未过门的 invocation（切图状态机中间态）不 cancel——由看门狗收敛。
void map_change_attempt_begin_impl() {
    if (!main_thread_now()) return;
    (void)save_transition_map_change_entry();
}

void map_change_attempt_settle_impl() {
    if (!main_thread_now()) return;
    const int32_t cancelled_slot = save_transition_fail_load_attempt();
    if (cancelled_slot >= 0) {
        g_catch_up_blocked_slot.store(cancelled_slot, std::memory_order_release);
    }
}

void process_map_change_wrapper() {
    if (!main_thread_now()) {
        if (g_backup_process_map_change != nullptr) g_backup_process_map_change();
        return;
    }
    map_change_attempt_begin_impl();
    if (g_backup_process_map_change != nullptr) g_backup_process_map_change();
    map_change_attempt_settle_impl();
}

// play 顺序诊断（限频：每个转换 token 每相位只记一轮）：只记 token/候选/会话就绪
// 事实，不涉及任何存档内容。INFO 合规：一次读档转换各相位至多一行，次数有限。
std::atomic<uint64_t> g_play_order_logged_enter{0};
std::atomic<uint64_t> g_play_order_logged_exit{0};

void play_order_log_setstate(bool exit_phase, uint64_t token) {
    if (token == 0) return;
    std::atomic<uint64_t>& logged = exit_phase ? g_play_order_logged_exit
                                               : g_play_order_logged_enter;
    const uint64_t prev = logged.exchange(token, std::memory_order_acq_rel);
    if (prev == token) return;  // 同 token 该相位已记过。
    uint64_t candidate_token = 0;
    int32_t candidate_slot = -1;
    uint64_t candidate_frame = 0;
    const int candidate =
        save_transition_load_candidate(&candidate_token, &candidate_slot, &candidate_frame) ? 1
                                                                                            : 0;
    contracts::QolSlotSession session{-1, 0, 0};
    const bool session_ready =
        contracts::succeeded(slot_data_api().session(&session)) &&
        session.state == static_cast<uint32_t>(contracts::QolSlotSessionState::kReady);
    CS_LOG_INFO(kCoreSaveLogDomain, "op=play_order setstate=%s token=%llu candidate=%d session=%s",
                exit_phase ? "exit" : "enter", static_cast<unsigned long long>(token), candidate,
                session_ready ? "ready" : "not_ready");
}

// patch:GAMESTATE_PROCESS_MAP_CHANGE+0x198 handler（SetState(0) 调用点）：先复刻原版
// GAMESTATE_SetState(0)（EnterPlay 在其中完整执行并返回），原版返回后再同帧确认
// （kFailed 由门内记录并交外层 wrapper 同帧 cancel）。不阻止原版 SetState：阻止世界
// 进入会卡死切图状态机；fail-closed 由「session 非 ready → SAVE_Save 被拒」与外层同帧
// cancel 保证。confirm 排在原版返回之后的原因：变体（c18q v1.45）的
// GAMESTATE_EnterPlay 在 SetState(0) 内调用 SV_TSkillPointSet/SV_TStatPointSet，
// SAVE_Save 保存前以 SV_GoldGet/SV_TStatPointGet/SV_TSkillPointGet 校验；confirm
// （sidecar ensure/挂接）排在 EnterPlay 完成之后才与旧版「进入 world 后 confirm」
// 时序一致，先 confirm 会在变体上触发「数据保存异常」。
void process_map_change_setstate0_wrapper() {
    const auto& hooks = qol::contracts::qol_runtime_hooks();
    if (hooks.gamestate_set_state_0 == nullptr) {
        // 原版复刻缺失：顺序前提不成立，不执行 SetState 也不 confirm（世界不进入，
        // settle 的 cancel 条件不满足）——pending 由确认超时看门狗收敛，fail-closed：
        // session 保持非 ready，保存被拒。
        CS_LOG_WARN(kCoreSaveLogDomain,
                    "skip op=setstate_play reason=original_unavailable entry=play_gate");
        CS_LOG_INFO(kCoreSaveLogDomain, "diag play_gate_skip reason=original_unavailable");
        return;
    }
    uint64_t order_token = 0;
    int32_t order_slot = -1;
    uint32_t order_kind = 0;
    if (save_transition_pending_info(&order_token, &order_slot, &order_kind) &&
        order_kind != static_cast<uint32_t>(TransitionKind::kResume)) {
        order_token = 0;  // 新档 selection 不产生 play 顺序日志（门照常调用并回 Idle）。
    }
    CS_LOG_INFO(kCoreSaveLogDomain, "diag play_gate_enter token=%llu slot=%d kind=%u",
                static_cast<unsigned long long>(order_token), order_slot, order_kind);
    play_order_log_setstate(false, order_token);
    hooks.gamestate_set_state_0();
    CS_LOG_INFO(kCoreSaveLogDomain, "diag play_gate_setstate_return token=%llu",
                static_cast<unsigned long long>(order_token));
    play_order_log_setstate(true, order_token);
    if (hooks.save_try_confirm_on_play_entry != nullptr) {
        const uint32_t confirmed = hooks.save_try_confirm_on_play_entry();
        if (order_token != 0) {
            const char* result = confirmed == qol::contracts::kQolPlayConfirmDone  ? "done"
                                 : confirmed == qol::contracts::kQolPlayConfirmFailed
                                     ? "failed"
                                     : "idle";
            CS_LOG_INFO(kCoreSaveLogDomain, "op=play_order confirm=%s code=%u token=%llu", result,
                        confirmed, static_cast<unsigned long long>(order_token));
            CS_LOG_INFO(kCoreSaveLogDomain, "diag play_gate_confirm code=%u token=%llu", confirmed,
                        static_cast<unsigned long long>(order_token));
        }
    }
}

bool save_transition_gate_admits(int32_t slot, void* /*ctx*/) {
    return save_coordinator_permits_transition(slot);
}

QolResult initialize_slot_data(const contracts::PluginContext& ctx) {
    if (ctx.struct_size < sizeof(contracts::PluginContext) || ctx.sdk == nullptr ||
        ctx.sdk->abi.size < sizeof(contracts::QolHostSdk) || ctx.game == nullptr)
        return not_ready();
    return slot_data_initialize(ctx.owner_token, ctx.sdk->owner_verify_token, ctx.sdk->owner_store,
                                ctx.game->thread.is_main_thread);
}

// ---- 存档域写面（阶段 5 票据契约）----
// HTTP 线程只校验并投递票据；游戏写在主线程结果处理器执行（含模块 sidecar 生命周期与
// 转场后的世界态等待），结果经票据回取。owner 与读面同属 core.save（一个领域一个 owner）。
enum class SaveWriteRoute : uint8_t { kSave, kEnterSlot, kCreateSlot };

// typed handler id 为全局空间：core.save 沿用原 save 写 id（随代码从 save_backup 迁入）。
constexpr uint32_t kSaveWriteHandlerId = 0x53420001;

struct SaveWritePayload {
    int32_t kind = 0;  // contracts::kQolSaveWrite*
    int32_t slot = -1;
    int32_t class_idx = -1;
    uint64_t request_sequence = 0;
};

struct SaveTransitionTicketContext {
    int32_t kind = 0;
    int32_t slot = -1;
    uint64_t token = 0;
};
std::mutex g_transition_ticket_mutex;
constexpr std::size_t kTransitionTicketContextLimit = 16;
std::map<uint64_t, SaveTransitionTicketContext> g_transition_ticket_contexts;
std::deque<uint64_t> g_transition_ticket_context_order;
std::atomic<uint64_t> g_next_save_request_sequence{1};
thread_local uint64_t g_active_save_request_sequence = 0;

void bind_transition_ticket_context(uint64_t token, int32_t kind, int32_t slot) {
    const uint64_t sequence = g_active_save_request_sequence;
    if (token == 0 || sequence == 0) return;
    std::lock_guard<std::mutex> lock(g_transition_ticket_mutex);
    if (g_transition_ticket_contexts.find(sequence) != g_transition_ticket_contexts.end()) return;
    g_transition_ticket_contexts.emplace(sequence, SaveTransitionTicketContext{kind, slot, token});
    g_transition_ticket_context_order.push_back(sequence);
    while (g_transition_ticket_context_order.size() > kTransitionTicketContextLimit) {
        g_transition_ticket_contexts.erase(g_transition_ticket_context_order.front());
        g_transition_ticket_context_order.pop_front();
    }
}

bool transition_ticket_context(uint64_t sequence, int32_t kind, int32_t slot,
                                SaveTransitionTicketContext* out) {
    if (sequence == 0 || out == nullptr) return false;
    std::lock_guard<std::mutex> lock(g_transition_ticket_mutex);
    const auto it = g_transition_ticket_contexts.find(sequence);
    if (it == g_transition_ticket_contexts.end() || it->second.kind != kind ||
        it->second.slot != slot) return false;
    *out = it->second;
    return true;
}

void clear_transition_ticket_context(uint64_t sequence) {
    std::lock_guard<std::mutex> lock(g_transition_ticket_mutex);
    g_transition_ticket_contexts.erase(sequence);
    for (auto it = g_transition_ticket_context_order.begin();
         it != g_transition_ticket_context_order.end(); ++it) {
        if (*it == sequence) {
            g_transition_ticket_context_order.erase(it);
            break;
        }
    }
}

void clear_all_transition_ticket_contexts() {
    std::lock_guard<std::mutex> lock(g_transition_ticket_mutex);
    g_transition_ticket_contexts.clear();
    g_transition_ticket_context_order.clear();
}

#if defined(QOL_SAVE_FACTS_PLUGIN_TEST_SEAMS)
std::size_t transition_ticket_context_count_for_test_impl() {
    std::lock_guard<std::mutex> lock(g_transition_ticket_mutex);
    return g_transition_ticket_contexts.size();
}
#endif

const contracts::QolSaveWritePort* g_save_write = nullptr;

QolResult cs_http_error(contracts::HttpRes* response, uint16_t status, const char* message) {
    const std::string body = std::string("{\"ok\":false,\"error\":\"") + message + "\"}";
    if (response == nullptr || response->body == nullptr ||
        response->body_capacity < body.size()) {
        return contracts::error(kQolErrInternal, "http response buffer too small", 31);
    }
    std::memcpy(response->body, body.data(), body.size());
    response->body_size = static_cast<uint32_t>(body.size());
    response->status = status;
    return contracts::error(status == 400 ? kQolErrInvalidArgument : kQolErrInternal, message,
                            static_cast<uint32_t>(std::strlen(message)));
}

QolResult cs_http_body(contracts::HttpRes* response, const std::string& body) {
    if (response == nullptr || response->body == nullptr ||
        response->body_capacity < body.size()) {
        return cs_http_error(response, 500, "http response buffer too small");
    }
    std::memcpy(response->body, body.data(), body.size());
    response->body_size = static_cast<uint32_t>(body.size());
    response->status = 200;
    return contracts::ok();
}

// HttpReq.body 无 null 结尾契约；调用方已拷贝为 std::string，此处只做字段提取。
bool cs_extract_int(const char* body, const char* key, int* out) {
    const std::string pattern = std::string("\"") + key + "\":";
    const char* p = std::strstr(body, pattern.c_str());
    if (p == nullptr) return false;
    p += pattern.size();
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    char* end = nullptr;
    const long value = std::strtol(p, &end, 10);
    if (end == p) return false;
    *out = static_cast<int>(value);
    return true;
}

// 主线程命令体：执行存档写（含模块 sidecar 生命周期），再生成路由专属成功结果。
bool save_write_result_handler(void*, const uint8_t* payload, uint32_t size, char* out,
                               uint32_t capacity, uint32_t* out_size) {
    if (out_size != nullptr) *out_size = 0;
    if (payload == nullptr || size != sizeof(SaveWritePayload) || out == nullptr ||
        out_size == nullptr || g_save_write == nullptr || g_save_write->read.write == nullptr) {
        return false;
    }
    SaveWritePayload p{};
    std::memcpy(&p, payload, size);
    // 命令执行次数（首次 0，延迟重试递增）：端口据此区分「首次发起转换」与「等待世界态就绪」。
    const uint32_t attempt =
        (g_sdk != nullptr && g_sdk->ticket_result.current_attempt != nullptr)
            ? g_sdk->ticket_result.current_attempt()
            : 0;
    const bool transition_write = p.kind == contracts::kQolSaveWriteEnterSlot ||
                                  p.kind == contracts::kQolSaveWriteCreateSlot;
    const auto fail_transition = [&](const char* reason) {
        const std::string body = std::string("{\"ok\":false,\"error\":\"") + reason + "\"}";
        clear_transition_ticket_context(p.request_sequence);
        if (body.size() > capacity) return false;
        std::memcpy(out, body.data(), body.size());
        *out_size = static_cast<uint32_t>(body.size());
        return false;
    };
    const auto defer_transition = [&]() {
        if (g_sdk == nullptr || g_sdk->ticket_result.defer_current_result == nullptr) return false;
        (void)g_sdk->ticket_result.defer_current_result();
        return true;
    };
    SaveTransitionTicketContext transition_context{};
    if (transition_write && attempt != 0) {
        if (!transition_ticket_context(p.request_sequence, p.kind, p.slot, &transition_context))
            return fail_transition("slot transition not confirmed");
        TransitionResult transition_result{};
        (void)save_transition_query(transition_context.token, &transition_result);
        if (transition_result.state == TransitionResultState::kInProgress) {
            return defer_transition();
        }
        if (transition_result.state != TransitionResultState::kReady ||
            transition_result.target_slot != p.slot ||
            transition_result.epoch <= transition_result.begin_epoch)
            return fail_transition("slot transition not confirmed");
    }
    // 联合保存协调器（唯一结算面）：kQolSaveWriteSave 绑定本命令自己的 tx——首次执行
    // 保存，后续 defer 只查询/推进该 tx；sidecar 正式提交确认前票据保持 pending，
    // 耗尽/degraded 给失败终态。kSave 的槽取运行时当前槽（保存写入的就是当前槽）。
    if (p.kind == contracts::kQolSaveWriteSave && save_coordinator_installed()) {
        int32_t slot = -1;
        if (g_port != nullptr && g_port->read.current_slot != nullptr) {
            (void)g_port->read.current_slot(&slot);
        }
        if (slot < 0 || slot > 2) {
            const std::string body = "{\"ok\":false,\"error\":\"save slot unavailable\"}";
            if (body.size() > capacity) return false;
            std::memcpy(out, body.data(), body.size());
            *out_size = static_cast<uint32_t>(body.size());
            return false;
        }
        std::string body;
        const auto settled = save_coordinator_settle(slot, attempt, g_frame.load(), &body);
        if (settled == qol::features::core_save::SaveSettle::kPending) {
            if (g_sdk != nullptr && g_sdk->ticket_result.defer_current_result != nullptr) {
                (void)g_sdk->ticket_result.defer_current_result();
                return true;
            }
            return false;
        }
        if (settled == qol::features::core_save::SaveSettle::kFailed && body.empty())
            body = "{\"ok\":false,\"error\":\"save failed\"}";
        if (!body.empty()) {
            if (body.size() > capacity) return false;
            std::memcpy(out, body.data(), body.size());
            *out_size = static_cast<uint32_t>(body.size());
            return settled == qol::features::core_save::SaveSettle::kCommitted;
        }
    }
    const uint64_t previous_request_sequence = g_active_save_request_sequence;
    g_active_save_request_sequence = transition_write ? p.request_sequence : 0;
    const QolResult result =
        g_save_write->read.write(p.kind, p.slot, p.class_idx, attempt, out, capacity, out_size);
    g_active_save_request_sequence = previous_request_sequence;
    if (result.code == kQolErrNotReady) {
        // 转场后世界态未提交：保持票据 pending，下一帧重试（不提前报告 done）。
        if (transition_write && attempt == 0 &&
            !transition_ticket_context(p.request_sequence, p.kind, p.slot, &transition_context))
            return fail_transition("slot transition not confirmed");
        if (defer_transition()) {
            return true;
        }
        return fail_transition("slot transition not confirmed");
    }
    // 业务失败时端口返回错误，但 out 已携带原错误体（与迁移前响应一致），票据置 failed。
    if (!contracts::succeeded(result) || *out_size == 0) {
        if (transition_write) clear_transition_ticket_context(p.request_sequence);
        return false;
    }

    // The ticket may complete only from its own token, never from global ready state.
    if (transition_write) {
        if (!transition_ticket_context(p.request_sequence, p.kind, p.slot, &transition_context))
            return fail_transition("slot transition not confirmed");
        TransitionResult transition_result{};
        (void)save_transition_query(transition_context.token, &transition_result);
        if (transition_result.state == TransitionResultState::kInProgress) {
            if (defer_transition()) return true;
            return fail_transition("slot transition not confirmed");
        }
        if (transition_result.state != TransitionResultState::kReady ||
            transition_result.target_slot != p.slot ||
            transition_result.epoch <= transition_result.begin_epoch)
            return fail_transition("slot transition not confirmed");
    }

    int32_t slot = p.slot;
    if (p.kind == contracts::kQolSaveWriteSave) {
        if (g_port == nullptr || g_port->read.current_slot == nullptr ||
            !contracts::succeeded(g_port->read.current_slot(&slot))) {
            return false;
        }
    }
    std::string body;
    switch (p.kind) {
        case contracts::kQolSaveWriteSave:
            body = "{\"ok\":true,\"slot\":" + std::to_string(slot) +
                   ",\"sidecar\":\"ensured\"}";
            break;
        case contracts::kQolSaveWriteEnterSlot:
            body = "{\"ok\":true,\"slot\":" + std::to_string(slot) +
                   ",\"entered\":true}";
            break;
        case contracts::kQolSaveWriteCreateSlot:
            body = "{\"ok\":true,\"slot\":" + std::to_string(slot) +
                   ",\"created\":true}";
            break;
        default:
            return false;
    }
    if (body.size() > capacity) return false;
    std::memcpy(out, body.data(), body.size());
    *out_size = static_cast<uint32_t>(body.size());
    if (transition_write) clear_transition_ticket_context(p.request_sequence);
    return true;
}

// 写命令投递：校验与迁移前 Kotlin 一致（slot ∈ [0,2] 否则 400 slot required (0-2)；
// create_slot 另需 class_idx 非负），通过后投递票据并立即返回 {"ok":true,"ticket":N}。
QolResult cs_save_write_command(contracts::HttpRes* response, SaveWriteRoute kind, int32_t slot,
                                int32_t class_idx) {
    if (kind == SaveWriteRoute::kEnterSlot || kind == SaveWriteRoute::kCreateSlot) {
        if (slot < 0 || slot > 2) return cs_http_error(response, 400, "slot required (0-2)");
    }
    if (kind == SaveWriteRoute::kCreateSlot && class_idx < 0) {
        return cs_http_error(response, 400, "class_idx required (0-5)");
    }
    if (g_sdk == nullptr || g_sdk->commands.post_typed == nullptr) {
        return cs_http_error(response, 503, "command port unavailable");
    }
    SaveWritePayload payload{};
    payload.kind = kind == SaveWriteRoute::kSave ? contracts::kQolSaveWriteSave
                   : kind == SaveWriteRoute::kEnterSlot ? contracts::kQolSaveWriteEnterSlot
                                                        : contracts::kQolSaveWriteCreateSlot;
    payload.slot = slot;
    payload.class_idx = class_idx;
    if (kind != SaveWriteRoute::kSave) {
        payload.request_sequence = g_next_save_request_sequence.fetch_add(1, std::memory_order_relaxed);
        if (payload.request_sequence == 0)
            return cs_http_error(response, 503, "command queue unavailable");
    }
    contracts::QolCommandTicket ticket = 0;
    if (!contracts::succeeded(g_sdk->commands.post_typed(kSaveWriteHandlerId, &payload,
                                                         sizeof(payload), &ticket)) ||
        ticket == 0) {
        return cs_http_error(response, 503, "command queue unavailable");
    }
    return cs_http_body(response, std::string("{\"ok\":true,\"ticket\":") +
                                        std::to_string(ticket) + "}");
}

QolResult cs_http_handler(const contracts::HttpReq* request, contracts::HttpRes* response,
                          void* ctx) {
    if (request == nullptr || response == nullptr || ctx == nullptr) {
        return cs_http_error(response, 400, "bad request");
    }
    const SaveWriteRoute kind = *static_cast<const SaveWriteRoute*>(ctx);
    const std::string body_text(
        request->body != nullptr ? reinterpret_cast<const char*>(request->body) : "",
        request->body_len);
    const char* body = body_text.c_str();
    int slot = -1;
    int class_idx = -1;
    switch (kind) {
        case SaveWriteRoute::kSave:
            return cs_save_write_command(response, kind, -1, -1);
        case SaveWriteRoute::kEnterSlot:
            (void)cs_extract_int(body, "slot", &slot);
            return cs_save_write_command(response, kind, slot, -1);
        case SaveWriteRoute::kCreateSlot:
            (void)cs_extract_int(body, "slot", &slot);
            (void)cs_extract_int(body, "class_idx", &class_idx);
            return cs_save_write_command(response, kind, slot, class_idx);
    }
    return cs_http_error(response, 400, "bad request");
}

SaveWriteRoute kSaveWriteRouteKinds[] = {
    SaveWriteRoute::kSave,
    SaveWriteRoute::kEnterSlot,
    SaveWriteRoute::kCreateSlot,
};

const contracts::HttpEndpointDescriptor kSaveWriteEndpoints[] = {
    {contracts::HttpMethod::kPost, "/api/system/save", kPluginId,
     contracts::HttpHandlerKind::kCommand, 0, 1, nullptr, &cs_http_handler,
     &kSaveWriteRouteKinds[0]},
    {contracts::HttpMethod::kPost, "/api/system/enter_slot", kPluginId,
     contracts::HttpHandlerKind::kCommand, 0, 1, nullptr, &cs_http_handler,
     &kSaveWriteRouteKinds[1]},
    {contracts::HttpMethod::kPost, "/api/system/create_slot", kPluginId,
     contracts::HttpHandlerKind::kCommand, 0, 1, nullptr, &cs_http_handler,
     &kSaveWriteRouteKinds[2]},
};

void plugin_deactivate(contracts::PluginContext& ctx);

// ---- 资源声明（P3c）：SAVE_Save 完整入口 + 新档边界 + 选角取消 + 同帧读档确认链
//（SAVE_Load 诊断 / SAVE_LoadFile 加载尝试两相标记 / SAVE_LoadCharacterAll 候选与
// bypass scope / ProcessMapChange 外层 wrapper 与 SetState(0) 确认门 call patch）----

int32_t save_on_resource_ready_trampoline(const char* resource_id, void* backup);

const contracts::ResourceClaim kResources[] = {
    {"hook:SAVE_Save",
     "F_SAVE_VMA",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "SAVE_Save 是全部原版/自动保存的唯一写盘入口；接管后联合保存经协调器执行，"
     "读档期调用走 loading 旁路矩阵",
     nullptr,
     0,
     reinterpret_cast<void*>(&save_save_wrapper)},
    {"hook:GAME_StartResumeGame",
     "F_GAME_START_RESUME_GAME_VMA",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "所有继续存档入口的统一转换/加载通知：已 begin 的路径直接透传，未覆盖的游戏 UI "
     "路径补齐 transition + loading bypass，保证 EB sidecar 随原版清空后重载",
     nullptr,
     0,
     reinterpret_cast<void*>(&save_resume_entry_wrapper)},
    {"hook:SaveSlot_GoToNewGame",
     "F_SAVESLOT_GO_TO_NEW_GAME_VMA",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "新档边界前移：入口 begin transition（准入失败阻断删档与状态写），确认序按 "
     "selection token id 复用",
     nullptr,
     0,
     reinterpret_cast<void*>(&goto_new_game_wrapper)},
    {"hook:SelectCharacter_ButtonBackExe",
     "F_SELECTCHAR_BUTTON_BACK_EXE_VMA",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "选角取消只释放 selection token/lease，不伪装恢复已删 dat",
     nullptr,
     0,
     reinterpret_cast<void*>(&select_char_back_wrapper)},
    // ---- 同帧读档确认（save-serial-confirm）----
    {"hook:SAVE_Load",
     "elf-export:SAVE_Load",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "读档总入口（诊断 + 已知失败标记）：返回非 1 标记 load_failed 供 settle 同帧收敛；"
     "candidate 不依赖本 hook（c18q 为间接调用）；跨变体按 elf-export 名解析，缺符号 "
     "fail-closed",
     nullptr,
     0,
     reinterpret_cast<void*>(&save_load_entry_wrapper)},
    {"hook:SAVE_LoadFile",
     "elf-export:SAVE_LoadFile",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "加载尝试两相标记：入口记录 attempt（pending kResume + 当前槽匹配）、返回落 "
     "file_loaded/load_failed（失败是普通返回，同帧收敛判据）；SAVE_Load 内部唯一 "
     "bl SAVE_LoadFile@0x12abc4，七变体同构",
     nullptr,
     0,
     reinterpret_cast<void*>(&save_load_file_wrapper)},
    {"hook:SAVE_LoadCharacterAll",
     "elf-export:SAVE_LoadCharacterAll",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "成功候选（原版挂接正常返回后才建立）+ loading bypass scope 收窄到本函数入口→返回"
     "（只在 SAVE_LoadFile 成功后被直接调用；覆盖内部唯一 bl SAVE_Save）；scope 占用"
     "（重入/嵌套）拒绝执行且不置位候选",
     nullptr,
     0,
     reinterpret_cast<void*>(&save_load_character_all_wrapper)},
    {"hook:GAMESTATE_ProcessMapChange",
     "elf-export:GAMESTATE_ProcessMapChange",
     contracts::ResourceMechanism::kEntryHook,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "切图状态机外层 wrapper：返回时本次 invocation 已过确认门仍未确认则同帧 cancel "
     "（同帧收敛，不靠超时）",
     nullptr,
     0,
     reinterpret_cast<void*>(&process_map_change_wrapper)},
    {"patch:GAMESTATE_PROCESS_MAP_CHANGE+0x198",
     "P_GAMESTATE_PROCESS_MAP_CHANGE_SETSTATE",
     contracts::ResourceMechanism::kCallPatch,
     contracts::ResourcePolicy::kPrivate,
     contracts::ResourceRequirement::kRequired,
     contracts::ResourceFailure::kFailClosed,
     true,
     "core.save",
     "SetState(0) 调用点确认门：先走同帧确认门再复刻原版调用；原字 0x9402d303 安装前核对",
     nullptr,
     120,
     reinterpret_cast<void*>(&process_map_change_setstate0_wrapper)},
};
static_assert(kResourceCount == (sizeof(kResources) / sizeof(kResources[0])),
              "kResourceCount must match kResources");

int plugin_install(contracts::PluginContext& ctx) {
    clear_all_transition_ticket_contexts();
    g_port = nullptr;
    g_save_write = nullptr;
    g_save_tx = nullptr;
    g_sdk = nullptr;
    g_game = nullptr;
    g_owner = 0;
    g_save_route_binding = 0;
    g_backup_save_save = nullptr;
    g_backup_goto_new_game = nullptr;
    g_backup_select_back = nullptr;
    g_backup_game_start_resume_game = nullptr;
    g_backup_save_load = nullptr;
    g_backup_save_load_file = nullptr;
    g_backup_load_character_all = nullptr;
    g_backup_process_map_change = nullptr;
    g_leak_warned_token.store(0, std::memory_order_release);
#if defined(__ANDROID__)
    diamond_diag_reset_handles();  // 临时钻石探针复位；RTLD_NOLOAD 引用不 dlclose。
#endif
    g_logic_clock_task = 0;
    g_resume_window_token.store(0, std::memory_order_release);
    g_catch_up_blocked_slot.store(-1, std::memory_order_release);
    if (ctx.struct_size < contracts::PLUGIN_CONTEXT_PORTS_STRUCT_SIZE ||
        ctx.sdk_major != contracts::kHostSdkMajor || ctx.sdk == nullptr || ctx.ports == nullptr ||
        ctx.port_count != 3 || ctx.ports[0] == nullptr || ctx.ports[1] == nullptr ||
        ctx.ports[2] == nullptr) {
        return 1;
    }
    g_port = static_cast<const contracts::QolSavePort*>(ctx.ports[0]);
    if (!contracts::satisfies(g_port->abi_version,
                              {contracts::kQolPortSaveVersion.major,
                               contracts::kQolPortSaveVersion.minor}) ||
        g_port->read.slot_state == nullptr || g_port->read.load_data == nullptr ||
        g_port->read.slot_times == nullptr ||
        g_port->read.is_ok == nullptr) {
        g_port = nullptr;
        return 1;
    }
    const auto* save_write = static_cast<const contracts::QolSaveWritePort*>(ctx.ports[1]);
    if (!contracts::satisfies(save_write->abi_version,
                              {contracts::kQolPortSaveWriteVersion.major,
                               contracts::kQolPortSaveWriteVersion.minor}) ||
        save_write->read.write == nullptr || ctx.sdk->abi.size < sizeof(contracts::QolHostSdk) ||
        ctx.sdk->abi.minor < 9 || ctx.sdk->ticket_result.register_typed_result_handler == nullptr) {
        g_port = nullptr;
        return 1;
    }
    g_save_write = save_write;
    // 保存事务 Adapter（P3b-2 面）：受控原版转换/保存/evidence 与 loading 旁路探针。
    g_save_tx = static_cast<const contracts::QolSaveTransactionPort*>(ctx.ports[2]);
    if (!contracts::satisfies(QolVersion{g_save_tx->abi.major, g_save_tx->abi.minor},
                              {contracts::kQolPortSaveTransactionVersion.major,
                               contracts::kQolPortSaveTransactionVersion.minor}) ||
        g_save_tx->read_state == nullptr || g_save_tx->bind_backup == nullptr ||
        g_save_tx->call_original_save == nullptr || g_save_tx->read_evidence == nullptr) {
        g_save_tx = nullptr;
        g_save_write = nullptr;
        g_port = nullptr;
        return 1;
    }
    g_sdk = ctx.sdk;
    // 本地日志 seam 装配：此后 core.save 各 TU 的 CS_LOG_* 经桥落到宿主日志。
    core_save_log_install(&core_save_log_bridge);
    core_save_log_debug_install(&core_save_log_debug_enabled);
    g_game = ctx.game;
    g_owner = ctx.owner_token;
    if (!contracts::succeeded(initialize_slot_data(ctx))) {
        g_save_tx = nullptr;
        g_save_write = nullptr;
        g_sdk = nullptr;
        g_port = nullptr;
        core_save_log_install(nullptr);
        core_save_log_debug_install(nullptr);
        return 1;
    }
    // 转换状态机与联合协调器（P3b-3 面）：本批起生产装配；缝注入后确认序的 journal
    // 分派与槽健康准入归协调器。
    if (!contracts::succeeded(save_transition_initialize(
            g_owner, ctx.sdk->owner_verify_token, ctx.sdk->owner_store, ctx.sdk->slot_operation,
            ctx.game->thread.is_main_thread)) ||
        !contracts::succeeded(save_coordinator_initialize(
            g_owner, ctx.sdk->owner_verify_token, ctx.sdk->owner_store, ctx.sdk->slot_operation,
            g_save_tx, ctx.game->thread.is_main_thread))) {
        save_transition_shutdown();
        save_coordinator_shutdown();
        slot_data_set_available(false);
        g_save_tx = nullptr;
        g_save_write = nullptr;
        g_sdk = nullptr;
        g_port = nullptr;
        core_save_log_install(nullptr);
        core_save_log_debug_install(nullptr);
        return 1;
    }
    save_transition_set_transition_gate(&save_transition_gate_admits, nullptr);
    save_transition_set_journal_verdict(&save_coordinator_journal_verdict, nullptr);
    // save_route 领域回调注册：SAVE_Save wrapper / begin thunk 派发的唯一路由。
    if (ctx.sdk->save_route == nullptr || ctx.sdk->save_route->bind == nullptr) {
        save_transition_shutdown();
        save_coordinator_shutdown();
        slot_data_set_available(false);
        g_save_tx = nullptr;
        g_save_write = nullptr;
        g_sdk = nullptr;
        g_port = nullptr;
        core_save_log_install(nullptr);
        core_save_log_debug_install(nullptr);
        return 1;
    }
    const contracts::QolSaveOwnerCallbacks callbacks{
        {sizeof(contracts::QolSaveOwnerCallbacks), 1, 0}, nullptr, &cs_native_call,
        &cs_render_ready, &cs_prepare_stop};
    if (!contracts::succeeded(ctx.sdk->save_route->bind(ctx.sdk->save_route->host_ctx, g_owner,
                                                        &callbacks, &g_save_route_binding))) {
        g_save_route_binding = 0;
        save_transition_shutdown();
        save_coordinator_shutdown();
        slot_data_set_available(false);
        g_save_tx = nullptr;
        g_save_write = nullptr;
        g_sdk = nullptr;
        g_port = nullptr;
        core_save_log_install(nullptr);
        core_save_log_debug_install(nullptr);
        return 1;
    }
    if (!contracts::succeeded(ctx.sdk->ticket_result.register_typed_result_handler(
            kSaveWriteHandlerId, &save_write_result_handler, nullptr))) {
        if (ctx.sdk->save_route->unbind != nullptr && g_save_route_binding != 0) {
            (void)ctx.sdk->save_route->unbind(ctx.sdk->save_route->host_ctx, g_owner,
                                              g_save_route_binding);
        }
        g_save_route_binding = 0;
        save_transition_shutdown();
        save_coordinator_shutdown();
        slot_data_set_available(false);
        g_save_tx = nullptr;
        g_save_write = nullptr;
        g_sdk = nullptr;
        g_port = nullptr;
        core_save_log_install(nullptr);
        core_save_log_debug_install(nullptr);
        return 1;
    }
    if (ctx.sdk->scheduler.add != nullptr && g_slot_data_frame_task == 0) {
        const auto scheduled = ctx.sdk->scheduler.add(contracts::kQolRuntimeFramePointRenderPre,
            &slot_data_frame, nullptr, 1, 0, &g_slot_data_frame_task);
        if (!contracts::succeeded(scheduled)) {
            (void)ctx.sdk->ticket_result.unregister_typed_result_handler(kSaveWriteHandlerId);
            if (ctx.sdk->save_route->unbind != nullptr && g_save_route_binding != 0) {
                (void)ctx.sdk->save_route->unbind(ctx.sdk->save_route->host_ctx, g_owner,
                                                  g_save_route_binding);
            }
            g_save_route_binding = 0;
            save_transition_shutdown();
            save_coordinator_shutdown();
            slot_data_set_available(false);
            g_save_tx = nullptr;
            g_save_write = nullptr;
            g_sdk = nullptr;
            g_port = nullptr;
            core_save_log_install(nullptr);
            core_save_log_debug_install(nullptr);
            return 1;
        }
    }
    // LogicPre is required: without it a failed load can leave a transition pending forever.
    if (ctx.sdk->scheduler.add == nullptr || g_logic_clock_task != 0) {
        plugin_deactivate(ctx);
        return 1;
    }
    const auto logic_scheduled = ctx.sdk->scheduler.add(
        contracts::kQolRuntimeFramePointLogicPre, &logic_clock_frame, nullptr, 1, 0,
        &g_logic_clock_task);
    if (!contracts::succeeded(logic_scheduled) || g_logic_clock_task == 0) {
        g_logic_clock_task = 0;
        plugin_deactivate(ctx);
        return 1;
    }
    // 事件声明放在全部可失败步骤之后：失败的 install 不得占有事件，否则 owner 仍有效时
    // 宿主 fallback 会视其为活跃声明并停止发布，存档就绪将没有生产者。
    g_event_state = contracts::event_state_if_available(ctx.sdk);
    if (g_event_state == nullptr) {
        plugin_deactivate(ctx);
        return 1;
    }
    g_event_owner = ctx.owner_token;
    contracts::EventStateDescriptor descriptor{sizeof(descriptor),
                                               contracts::kEventStateSaveReady,
                                               contracts::kEventStateSaveReadySchema, 0};
    if (!contracts::succeeded(g_event_state->declare(g_event_owner, &descriptor))) {
        plugin_deactivate(ctx);
        return 1;
    }
    save_transition_set_state_publisher(&publish_save_ready_impl);
    log_message(ctx.sdk, "[core.save] provider install: facts + save writes + save route + hooks");
    return 0;
}
void plugin_deactivate(contracts::PluginContext& ctx) {
    publish_save_unavailable_impl();
    save_transition_set_state_publisher(nullptr);
    // §9 停用顺序：先关准入（拒绝新请求与新转换）→ 摘 save_route 派发 → 收敛未决事务
    //（degraded + 释放凭据）→ 关转换状态机 → 摘帧任务/票据处理器。
    slot_data_set_available(false);
    if (g_sdk != nullptr && g_sdk->save_route != nullptr && g_sdk->save_route->unbind != nullptr &&
        g_save_route_binding != 0) {
        (void)g_sdk->save_route->unbind(g_sdk->save_route->host_ctx, g_owner, g_save_route_binding);
    }
    g_save_route_binding = 0;
    save_coordinator_shutdown();
    save_transition_shutdown();
    clear_all_transition_ticket_contexts();
    if (g_slot_data_frame_task != 0 && g_sdk != nullptr && g_sdk->scheduler.remove != nullptr) {
        (void)g_sdk->scheduler.remove(g_slot_data_frame_task);
        g_slot_data_frame_task = 0;
    }
    if (g_logic_clock_task != 0 && g_sdk != nullptr && g_sdk->scheduler.remove != nullptr) {
        (void)g_sdk->scheduler.remove(g_logic_clock_task);
        g_logic_clock_task = 0;
    }
    // 结果处理器为自注册（不在 descriptor），必须显式注销。
    if (g_sdk != nullptr && g_sdk->ticket_result.unregister_typed_result_handler != nullptr) {
        (void)g_sdk->ticket_result.unregister_typed_result_handler(kSaveWriteHandlerId);
    }
    log_message(ctx.sdk, "[core.save] provider deactivate");
    save_pre_save::unregister_owner(g_owner);
    g_save_tx = nullptr;
    g_save_write = nullptr;
    g_sdk = nullptr;
    g_game = nullptr;
    g_port = nullptr;
    g_event_state = nullptr;
    g_event_owner = 0;
    g_backup_save_load = nullptr;
    g_backup_save_load_file = nullptr;
    g_backup_load_character_all = nullptr;
    g_backup_process_map_change = nullptr;
    g_leak_warned_token.store(0, std::memory_order_release);
#if defined(__ANDROID__)
    diamond_diag_reset_handles();  // 临时钻石探针复位；RTLD_NOLOAD 引用不 dlclose。
#endif
    core_save_log_install(nullptr);
    core_save_log_debug_install(nullptr);
}

void plugin_on_enabled(contracts::PluginContext& ctx) {
    // 停用后重新启用会分配新的 owner token；旧声明已按失效清理，这里用当前 token 重新声明。
    g_event_owner = ctx.owner_token;
    if (g_event_state != nullptr) {
        contracts::EventStateDescriptor descriptor{sizeof(descriptor),
                                                   contracts::kEventStateSaveReady,
                                                   contracts::kEventStateSaveReadySchema, 0};
        (void)g_event_state->declare(g_event_owner, &descriptor);
    }
    publish_save_ready_impl(false, -1);
    slot_data_set_available(contracts::succeeded(initialize_slot_data(ctx)));
    log_message(ctx.sdk, "[core.save] provider enabled: capability published");
}

void plugin_on_disabled(contracts::PluginContext& ctx) {
    publish_save_unavailable_impl();
    slot_data_set_available(false);
    log_message(ctx.sdk, "[core.save] provider disabled: capability withdrawn");
}

void plugin_fill_status(contracts::PluginStatusOut& out) {
    out.enabled = g_port != nullptr;
    out.error = nullptr;
}

// 受限回调（§3.3）：SAVE_Save 的 backup 经 Adapter 常数时间绑定；其余两个入口只缓存
// trampoline。返回非 0 → 宿主按 resource_ready_failed 撤回该资源。
int32_t save_on_resource_ready_impl(const char* resource_id, void* backup) {
    if (resource_id == nullptr) return 1;
    if (std::strcmp(resource_id, "hook:SAVE_Save") == 0) {
        if (backup == nullptr || g_save_tx == nullptr || g_save_tx->bind_backup == nullptr)
            return 1;
        return contracts::succeeded(g_save_tx->bind_backup(
                   g_save_tx->adapter_ctx, contracts::kQolSaveBackupEntrySaveSave, backup))
                   ? 0
                   : 1;
    }
    if (std::strcmp(resource_id, "hook:SaveSlot_GoToNewGame") == 0) {
        if (backup == nullptr) return 1;
        g_backup_goto_new_game = reinterpret_cast<GoToNewGameFn>(backup);
        return 0;
    }
    if (std::strcmp(resource_id, "hook:GAME_StartResumeGame") == 0) {
        if (backup == nullptr) return 1;
        g_backup_game_start_resume_game = reinterpret_cast<GameStartResumeGameFn>(backup);
        return 0;
    }
    if (std::strcmp(resource_id, "hook:SelectCharacter_ButtonBackExe") == 0) {
        if (backup == nullptr) return 1;
        g_backup_select_back = reinterpret_cast<SelectCharBackFn>(backup);
        return 0;
    }
    if (std::strcmp(resource_id, "hook:SAVE_Load") == 0) {
        if (backup == nullptr) return 1;
        g_backup_save_load = reinterpret_cast<SaveLoadFn>(backup);
        return 0;
    }
    if (std::strcmp(resource_id, "hook:SAVE_LoadFile") == 0) {
        if (backup == nullptr) return 1;
        g_backup_save_load_file = reinterpret_cast<SaveLoadFn>(backup);
        return 0;
    }
    if (std::strcmp(resource_id, "hook:SAVE_LoadCharacterAll") == 0) {
        if (backup == nullptr) return 1;
        g_backup_load_character_all = reinterpret_cast<VoidHookFn>(backup);
        return 0;
    }
    if (std::strcmp(resource_id, "hook:GAMESTATE_ProcessMapChange") == 0) {
        if (backup == nullptr) return 1;
        g_backup_process_map_change = reinterpret_cast<VoidHookFn>(backup);
        return 0;
    }
    return 1;
}

int32_t save_on_resource_ready_trampoline(contracts::PluginContext& /*ctx*/,
                                          const char* resource_id, void* backup) {
    return save_on_resource_ready_impl(resource_id, backup);
}

// Feature callback does not replace the existing lifecycle or business controls.
constexpr contracts::FeatureDefinition kFeatures[] = {
    {"core.save.provider", 1, contracts::FeatureCategory::kHidden,
     contracts::FeatureType::kToggle, "存档领域服务", "",
     [](contracts::PluginContext&, uint8_t) -> QolResult { return contracts::ok(); }, nullptr},
};

const contracts::PluginDescriptor kDescriptor = {
    kPluginId, kPluginVersion,
    0, nullptr,
    static_cast<uint32_t>(sizeof(kOptionalHttpRequires) / sizeof(kOptionalHttpRequires[0])),
    kOptionalHttpRequires,
    3, kProvides,
    static_cast<uint32_t>(sizeof(kResources) / sizeof(kResources[0])), kResources,
    0, nullptr,
    &plugin_install, &plugin_deactivate, &plugin_on_enabled, &plugin_on_disabled,
    &plugin_fill_status, &save_on_resource_ready_trampoline,
    kPorts, 3,
    nullptr, 0,
    kFeatures, 1,
    kSaveWriteEndpoints, 3,
    nullptr,
    nullptr, 0,
};

}  // namespace

#if defined(QOL_SAVE_FACTS_PLUGIN_TEST_SEAMS)
std::size_t transition_ticket_context_count_for_test() {
    return transition_ticket_context_count_for_test_impl();
}
// 外层 ProcessMapChange wrapper 的 entry/settle 两半（真实 backup 不可用时按真实时序
// 组合 entry → 确认门 → settle）。
void save_map_change_begin_for_test() { map_change_attempt_begin_impl(); }
void save_map_change_settle_for_test() { map_change_attempt_settle_impl(); }
// SAVE_LoadFile hook 的两相标记（真实 backup 不可用时按真实时序组合入口/返回标记）。
void save_load_file_begin_for_test() { save_load_file_begin_impl(); }
void save_load_file_result_for_test(int result) { (void)save_load_file_return_impl(result); }
// SAVE_LoadCharacterAll hook 的候选建立半（bypass scope 语义由 save_transaction 测试覆盖）。
bool save_load_characters_candidate_for_test() {
    return save_load_characters_candidate_impl();
}
void save_load_character_all_for_test(void (*backup)()) {
    g_backup_load_character_all = backup;
    save_load_character_all_wrapper();
    g_backup_load_character_all = nullptr;
}
bool save_load_candidate_exists_for_test() {
    uint64_t token = 0, frame = 0;
    int32_t slot = -1;
    return save_transition_load_candidate(&token, &slot, &frame);
}
#endif

const contracts::PluginDescriptor& plugin_descriptor() { return kDescriptor; }

}  // namespace qol::features::core_save
