#include "host/frame_source.h"

// 帧源实现（见 host/frame_source.h）。两条锚点作为声明式 kCallPatch 资源安装：
//  1) GAMESTATE_DrawPlay +0x20 的 bl MAP_DrawBase → frame_render_pre_wrapper：
//     先 scheduler_dispatch(kRenderPre)，再复刻 fn_map_drawbase()。
//  2) MainProcess +0x40 的 bl STATE_NextStartProcess → frame_logic_pre_wrapper：
//     先 scheduler_dispatch(kLogicPre)，再复刻 fn_state_next_start_process()。
// 两条锚点全成或全退；安装永久生效，不做运行期卸载；幂等。

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "contracts/plugin.h"
#include "contracts/runtime_hooks.h"
#include "core/native/game_cache.h"
#include "infra/capabilities.h"
#include "infra/frame/transition_dispatch.h"
#include "patch/save_enter.h"
#include "patch/call_patch.h"
#include "infra/log/qol_log.h"
#include "game/access/patches.h"
#include "game/access/game_access.h"
#include "game/access/save.h"
#include "game/access/save_transaction.h"
#include "game/adapter_ports/game_host_port.h"
#include "hooks/registry.h"
#include "infra/runtime.h"
#include "infra/scheduler.h"
#include "patch/instr_patch.h"
#include "host/plugin_registry.h"
#include "host/save_route.h"
#include "host/module_health.h"
#include "game/state/game_state.h"

namespace qol::host {
namespace {

constexpr const char* kOwner = "core";
constexpr const char* kRenderClaimId = "patch:GAMESTATE_DrawPlay+0x20";
constexpr const char* kLogicClaimId = "patch:MainProcess+0x40";

std::atomic<bool> g_frame_source_installed{false};
std::atomic<bool> g_frame_source_installing{false};

bool cache_reader_is_game_main_thread() { return qol::game::game_host_is_main_thread(); }

// 替换原 BL MAP_DrawBase：先派发调度器，再复刻原调用。
void frame_render_pre_wrapper() {
    qol::infra::scheduler_dispatch(qol::infra::FramePoint::kRenderPre);
    if (fn_map_drawbase != nullptr) fn_map_drawbase();
}

// 替换原 BL STATE_NextStartProcess：先派发调度器，再刷新缓存，再复刻原调用。
// 消费点位于帧计数自增与 Draw 之前。
void frame_logic_pre_wrapper() {
    // The logic hook runs on the game's logic thread; bootstrap may run on Android's app thread.
    qol::game::game_host_mark_main_thread();
    module_health_observe_main_menu(qol::game::ui_main_menu_state_observed());
    qol::infra::scheduler_dispatch(qol::infra::FramePoint::kLogicPre);
    // 缓存刷新必须在所有 owner 回调之后：回调内刚构建/失效的槽由这里统一补刷，
    // 否则同一帧会对同一槽重复构建。
    frame_cache_logic_step(qol::infra::frame_count());
    if (fn_state_next_start_process != nullptr) fn_state_next_start_process();
}

// 两条常驻资源声明（owner="core"，gate=nullptr 表示无开关、常驻）。
const contracts::ResourceClaim kClaims[] = {
    {
        kRenderClaimId,             // id
        "P_GAMESTATE_DRAWPLAY_DRAWBASE",  // symbol：patch 点登记名
        contracts::ResourceMechanism::kCallPatch,
        contracts::ResourcePolicy::kPrivate,
        contracts::ResourceRequirement::kRequired,
        contracts::ResourceFailure::kFailClosed,
        true,                       // resumable
        kOwner,                     // owner
        "渲染开始前帧锚点：DrawPlay 内联 bl 调用点，无函数指针槽可挂",  // reason
        nullptr,                    // gate：常驻
        120,                        // step_budget
        reinterpret_cast<void*>(&frame_render_pre_wrapper),  // handler（BL 目标）
    },
    {
        kLogicClaimId,
        "P_MAINPROCESS_NEXT_STATE",
        contracts::ResourceMechanism::kCallPatch,
        contracts::ResourcePolicy::kPrivate,
        contracts::ResourceRequirement::kRequired,
        contracts::ResourceFailure::kFailClosed,
        true,
        kOwner,
        "逻辑帧开始前帧锚点：MainProcess 内联 bl 调用点，无函数指针槽可挂",
        nullptr,
        120,
        reinterpret_cast<void*>(&frame_logic_pre_wrapper),
    },
};
static_assert(kFrameSourceClaimCount == (sizeof(kClaims) / sizeof(kClaims[0])),
              "frame source claim count mismatch");

// 解析站点并物理安装；成功后登记运行期地址（供回滚/诊断）。
bool install_frame_claim(const contracts::ResourceClaim& claim) {
    qol::game::PatchSite site{};
    if (!qol::game::patch_site(claim.symbol, &site)) {
        QOL_LOG_WARN(QolDomain::kCore, "frame_source: site not found %s", claim.symbol);
        return false;
    }
    const qol::patch::Outcome outcome = qol::patch::install_claim(claim, site.addr);
    if (outcome.ok != 0) {
        QOL_LOG_WARN(QolDomain::kCore, "frame_source: install failed %s: %s", claim.id,
                      outcome.error != nullptr ? outcome.error : "?");
        return false;
    }
    // 物理安装成功 → 登记表状态置 live（与事务引擎对非入口机制的语义一致；gate=nullptr 常驻）。
    hooks::set_state(claim.id, contracts::ResourceState::kLive);
    hooks::runtime_set(claim.id, site.addr, nullptr);
    return true;
}

}  // namespace

bool frame_source_install() {
    frame_cache_set_main_thread_gate(&cache_reader_is_game_main_thread);
    if (g_frame_source_installed.load(std::memory_order_acquire)) {
        module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, true, false);
        return true;
    }
    // exchange 抢占安装权：并发重复调用时后到者直接返回当前状态（幂等）。
    if (g_frame_source_installing.exchange(true, std::memory_order_acq_rel)) {
        return g_frame_source_installed.load(std::memory_order_acquire);
    }

    // patch 原语注入：帧源在 nativeInit 早段、assembly 装配前被调用，须自包含。
    // assembly 亦注入同一组指针（P5 原语迁入 patch/ 后两处一并改指）。
    patch::set_primitives(qol::patch::Primitives{
        &call_patch_install_bl,
        &call_patch_revert_bl,
        &call_patch_install_word,
        &call_patch_revert_word,
    });

    if (!bridge_ready() || g_base == 0) {
        g_frame_source_installing.store(false, std::memory_order_release);
        module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, false, false);
        return false;  // 未就绪：不改写字节，允许后续重试
    }

    module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, false, false);
    if (fn_map_drawbase == nullptr || fn_state_next_start_process == nullptr) {
        g_frame_source_installing.store(false, std::memory_order_release);
        module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, true, true);
        return false;
    }

    for (const contracts::ResourceClaim& claim : kClaims) {
        if (!hooks::register_claim(claim)) {
            QOL_LOG_WARN(QolDomain::kCore, "frame_source: claim registration failed %s", claim.id);
            g_frame_source_installing.store(false, std::memory_order_release);
            module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, true, true);
            return false;
        }
    }

    // 全成或全退：第二条失败时回滚第一条（fail-closed，禁止半装）。
    if (!install_frame_claim(kClaims[0])) {
        g_frame_source_installing.store(false, std::memory_order_release);
        module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, true, true);
        return false;
    }
    if (!install_frame_claim(kClaims[1])) {
        const contracts::ResourceClaim& first = kClaims[0];
        qol::game::PatchSite site{};
        if (qol::game::patch_site(first.symbol, &site)) {
            qol::patch::release_claim(first, site.addr);
            hooks::set_state(first.id, contracts::ResourceState::kFree);
            hooks::runtime_clear(first.id);
        }
        g_frame_source_installing.store(false, std::memory_order_release);
        module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, true, true);
        return false;
    }

    g_frame_source_installed.store(true, std::memory_order_release);
    g_frame_source_installing.store(false, std::memory_order_release);
    module_health_set_fact(contracts::QolModuleHealthBit::kFrameHooks, true, false);
    QOL_LOG_INFO(QolDomain::kCore, "frame_source install result=ok anchors=render,logic");
    return true;
}

bool frame_source_installed() {
    return g_frame_source_installed.load(std::memory_order_acquire);
}

}  // namespace qol::host

// ---------------------------------------------------------------------------
// T2l-rh：过渡注入面（contracts/runtime_hooks.h）的 host 定义。
// 语义与 infra 原语逐字等价：POD body/ctx 与 infra 的 std::function/std::string 只在本文件
// 包装内部转换；host→infra 允许。表为静态常量（装配前即可用，无「未注入」窗口）。
// ---------------------------------------------------------------------------
namespace qol::contracts {
namespace {

constexpr uint32_t kHostRuntimeBodyCapacity = 4096;

// POD 转换体 → infra std::function 包装：body 写定长缓冲，再转 std::string。
std::string run_transition_body(QolRuntimeTransitionBodyFn fn, void* ctx) {
    char buf[kHostRuntimeBodyCapacity]{};
    uint32_t n = 0;
    fn(ctx, buf, static_cast<uint32_t>(sizeof(buf)), &n);
    const uint32_t size = n <= sizeof(buf) ? n : static_cast<uint32_t>(sizeof(buf));
    return std::string(buf, size);
}

// 输出拷贝：out/out_len 校验 → 容量不足 blocked；返回是否成功拷贝。
QolResult copy_transition_out(const std::string& result, char* out, uint32_t capacity,
                              uint32_t* out_len) {
    if (out == nullptr || out_len == nullptr) {
        return error(kQolErrInvalidArgument, "out and out_len required", 24);
    }
    *out_len = 0;
    if (result.size() > capacity) {
        return error(kQolErrBlocked, "transition output exceeds capacity", 33);
    }
    if (!result.empty()) std::memcpy(out, result.data(), result.size());
    *out_len = static_cast<uint32_t>(result.size());
    return ok();
}

QolResult host_transition_run(QolRuntimeTransitionBodyFn fn, void* ctx, int32_t timeout_ms,
                              char* out, uint32_t capacity, uint32_t* out_len) {
    if (fn == nullptr) return error(kQolErrInvalidArgument, "fn required", 11);
    std::string result;
    const bool executed = transition_run(
        [fn, ctx](std::string* r) { *r = run_transition_body(fn, ctx); }, timeout_ms, &result);
    const QolResult copied = copy_transition_out(result, out, capacity, out_len);
    if (!succeeded(copied)) return copied;
    // false = busy/超时（result 为纯文本）；由调用方决定文案（与迁移前调用点语义一致）。
    return executed ? ok() : error(kQolErrTimeout, out, *out_len);
}

QolResult host_transition_run_inline(QolRuntimeTransitionBodyFn fn, void* ctx, char* out,
                                     uint32_t capacity, uint32_t* out_len) {
    if (fn == nullptr) return error(kQolErrInvalidArgument, "fn required", 11);
    std::string result;
    const bool executed = transition_run_inline(
        [fn, ctx](std::string* r) { *r = run_transition_body(fn, ctx); }, &result);
    const QolResult copied = copy_transition_out(result, out, capacity, out_len);
    if (!succeeded(copied)) return copied;
    return executed ? ok() : error(kQolErrBlocked, out, *out_len);
}

// 帧任务桥：infra 回调只带一个 ctx，用 trampoline + id→ctx 表承载用户 fn/ctx。
// 注销后上下文保留在 retired 列表（不释放），避免「remove 后仍有在途回调」的 UAF；
// 过渡期帧任务数量极小，内存可忽略。
struct HostFrameTaskCtx {
    QolRuntimeFrameTaskFn fn = nullptr;
    void* ctx = nullptr;
};

std::mutex g_host_frame_task_mtx;
std::unordered_map<uint64_t, std::shared_ptr<HostFrameTaskCtx>> g_host_frame_tasks;
std::vector<std::shared_ptr<HostFrameTaskCtx>> g_host_frame_tasks_retired;

bool host_frame_task_trampoline(int64_t frame, void* ctx) {
    auto* slot = static_cast<HostFrameTaskCtx*>(ctx);
    return slot->fn(frame, slot->ctx) != 0;
}

uint64_t host_scheduler_add(int32_t point, QolRuntimeFrameTaskFn fn, void* ctx, int32_t interval,
                            int32_t count) {
    if (fn == nullptr || point < kQolRuntimeFramePointRenderPre ||
        point > kQolRuntimeFramePointLogicPre) {
        return 0;
    }
    auto slot = std::make_shared<HostFrameTaskCtx>();
    slot->fn = fn;
    slot->ctx = ctx;
    const uint64_t id =
        qol::infra::scheduler_add(static_cast<qol::infra::FramePoint>(point),
                                  &host_frame_task_trampoline, slot.get(), interval, count);
    if (id == 0) return 0;
    std::lock_guard<std::mutex> lock(g_host_frame_task_mtx);
    g_host_frame_tasks.emplace(id, std::move(slot));
    return id;
}

bool host_scheduler_remove(uint64_t id) {
    const bool removed = qol::infra::scheduler_remove(id);
    std::lock_guard<std::mutex> lock(g_host_frame_task_mtx);
    const auto it = g_host_frame_tasks.find(id);
    if (it != g_host_frame_tasks.end()) {
        g_host_frame_tasks_retired.push_back(std::move(it->second));
        g_host_frame_tasks.erase(it);
    }
    return removed;
}

const void* host_capability_require(const char* id, uint16_t major, uint16_t min_minor) {
    if (id == nullptr) return nullptr;
    return qol::infra::require_capability(id, QolVersionRange{major, min_minor});
}

// P3c：读档/新档发起 thunk。patch/game 层只有槽号，宿主按插件 id 定位 core.save
// owner 后经 save_route 转接其 native_call（begin_transition），领域时序留在 core.save。
// 准入关闭（prepare_detach 拒绝/槽健康阻断/转换在途）时 core.save 返回非 ok，
// 此处映射为 false，调用方不得继续原版转换。
bool host_save_transition_begin_thunk(int32_t kind, int32_t target_slot,
                                      uint64_t* out_transition) {
    if (out_transition != nullptr) *out_transition = 0;
    if (target_slot < 0 || target_slot > 2 || kind < 0 || kind > 1) return false;
    contracts::QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(kind == 0 ? contracts::QolSaveCallKind::kResume
                                                : contracts::QolSaveCallKind::kBeginNew);
    call.target_slot = target_slot;
    call.class_index = -1;
    call.origin = static_cast<uint32_t>(contracts::QolSaveOrigin::kOrdinary);
    contracts::QolSaveDomainStatus status{};
    status.size = sizeof(status);
    const QolResult result =
        qol::host::save_route::dispatch_native_call_for_plugin("core.save", &call, &status);
    if (out_transition != nullptr) *out_transition = status.transition;
    return contracts::succeeded(result);
}

// P3c：取消未决转换。经 save_route 转接 core.save 的 kCancelTransition；无 binding 时静默
// 返回（模块未参与，无可取消 token）。仅供 Game 层的「原版未启动/明确失败」出口调用。
void host_save_transition_cancel_thunk(uint64_t transition) {
    if (transition == 0) return;
    contracts::QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(contracts::QolSaveCallKind::kCancelTransition);
    call.target_slot = -1;
    call.class_index = -1;
    call.origin = static_cast<uint32_t>(contracts::QolSaveOrigin::kOrdinary);
    call.transition = transition;
    contracts::QolSaveDomainStatus status{};
    status.size = sizeof(status);
    (void)qol::host::save_route::dispatch_native_call_for_plugin("core.save", &call, &status);
}

// ---- 同帧读档确认（save-serial-confirm）----

// kPendingInfo 派发体：core pending 只读查询（transition=token、slot=target、
// reserved=kind、state=kDone/kPending）。宿主 thunk 与确认门共用，避免双份派发代码。
bool core_save_pending_info(uint64_t* out_token, int32_t* out_slot, uint32_t* out_kind) {
    if (out_token != nullptr) *out_token = 0;
    if (out_slot != nullptr) *out_slot = -1;
    if (out_kind != nullptr) *out_kind = 0;
    contracts::QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(contracts::QolSaveCallKind::kPendingInfo);
    call.target_slot = -1;
    call.class_index = -1;
    call.origin = static_cast<uint32_t>(contracts::QolSaveOrigin::kOrdinary);
    contracts::QolSaveDomainStatus status{};
    status.size = sizeof(status);
    const QolResult result =
        qol::host::save_route::dispatch_native_call_for_plugin("core.save", &call, &status);
    if (out_token != nullptr) *out_token = status.transition;
    if (out_slot != nullptr) *out_slot = status.slot;
    if (out_kind != nullptr) *out_kind = status.reserved;
    return contracts::succeeded(result) &&
           status.state == static_cast<uint32_t>(contracts::QolSaveState::kDone);
}

// 只读查询 core 未决转换：patch/game 层重试与 bypass scope 的输入；core pending 是
// 唯一真相（不依赖会被清空的 game 层 g_pending_transition 镜像）。
bool host_save_pending_info(uint64_t* out_token, int32_t* out_slot, uint32_t* out_kind) {
    return core_save_pending_info(out_token, out_slot, out_kind);
}

// 原版 ProcessMapChange（含 SetState(0)/EnterPlay）返回后的同帧确认门：无 pending kResume
// 时直接 Idle（不派发）；对象有效性（主控/背包必要对象）是 game 层事实，经 call.class_index
// 携带给 core.save 门裁决（缺失同样落「门已运行」标记，settle 时同帧 cancel）。
uint32_t host_save_try_confirm_on_play_entry() {
    uint64_t pending_token = 0;
    int32_t pending_target = -1;
    uint32_t pending_kind = 0;
    if (!core_save_pending_info(&pending_token, &pending_target, &pending_kind) ||
        pending_kind != static_cast<uint32_t>(contracts::QolSaveTransitionKind::kResume)) {
        return contracts::kQolPlayConfirmIdle;
    }
    contracts::QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(contracts::QolSaveCallKind::kTryConfirmOnPlay);
    call.target_slot = pending_target;
    // kTryConfirmOnPlay 借用 class_index 携带 game 层对象有效性（1=就绪）。
    call.class_index = qol::game::save_play_objects_ready() ? 1 : 0;
    call.origin = static_cast<uint32_t>(contracts::QolSaveOrigin::kOrdinary);
    contracts::QolSaveDomainStatus status{};
    status.size = sizeof(status);
    const QolResult result =
        qol::host::save_route::dispatch_native_call_for_plugin("core.save", &call, &status);
    if (!contracts::succeeded(result) ||
        status.state == static_cast<uint32_t>(contracts::QolSaveState::kFailed))
        return contracts::kQolPlayConfirmFailed;
    return status.state;  // kPending→Idle / kDone→Done（值域对齐）。
}

// 原版 `GAMESTATE_SetState(0)` 的复刻点（game 域写原语）。SetState(0) 调用点 call patch
// 已移除，本入口仅为 ABI 兼容保留，当前无生产调用者。
void host_gamestate_set_state_0() {
    if (fn_gamestate_set_state != nullptr) fn_gamestate_set_state(0);
}

// W31：contracts 帧点位常量必须与 infra scheduler 同值（0=渲染前、1=逻辑前）。
static_assert(kQolRuntimeFramePointRenderPre ==
                  static_cast<int32_t>(qol::infra::FramePoint::kRenderPre),
              "frame point drift");
static_assert(kQolRuntimeFramePointLogicPre ==
                  static_cast<int32_t>(qol::infra::FramePoint::kLogicPre),
              "frame point drift");

const QolRuntimeHooksApi kQolRuntimeHooksApi{
    kQolRuntimeHooksVersion,    &host_transition_run,
    &host_transition_run_inline,
    &host_scheduler_add,
    &host_scheduler_remove,
    &host_capability_require,
    &host_save_transition_begin_thunk,
    &host_save_transition_cancel_thunk,
    &qol::game::save_load_bypass_begin,
    &qol::game::save_load_bypass_end,
    &qol::game::save_has_unready_load_transition,
    &host_save_pending_info,
    &host_save_try_confirm_on_play_entry,
    &host_gamestate_set_state_0,
};

}  // namespace

const QolRuntimeHooksApi& qol_runtime_hooks() { return kQolRuntimeHooksApi; }

}  // namespace qol::contracts
