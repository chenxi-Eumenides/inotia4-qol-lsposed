// P3b-3：core.save 转换状态机（fake backend + 真 operation gate）。
// 覆盖：begin 原子两槽 lease、prepare_detach 锁外拒绝、确认序成功/失败不消费、
// 观测槽校验、token id 显式复用（禁止槽相同复用）、同槽重入新 epoch、取消不恢复 dat、
// journal 严格分派（stage0 恒阻断 / stage1 经协调器 verdict）、prepare_stop。
#include "contracts/slot_data.h"
#include "contracts/runtime_hooks.h"
#include "host/owner_identity.h"
#include "infra/slot_operation_gate.h"
#include "plugins/core.save/save_journal.h"
#include "plugins/core.save/save_transition.h"
#include "plugins/core.save/slot_data_provider.h"

#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

using namespace qol::contracts;
using namespace qol::features::core_save;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {
const auto g_main_thread = std::this_thread::get_id();
int32_t is_main() { return std::this_thread::get_id() == g_main_thread; }

// ---- fake backend：ensure/reset 可注入失败，read_section 注入 journal ----
int g_ensure_fail = 0;
int g_reset_calls = 0;
int g_ensure_calls = 0;
std::vector<uint8_t> g_journal_bytes;
uint16_t g_journal_version = 2;
QolResult backend_reset(QolOwnerToken token, int32_t slot) {
    ++g_reset_calls;
    if (g_ensure_fail) return error(kQolErrInternal, "reset failed", 11);
    if (!succeeded(qol::host::owner_authorize_store(token, "module-saves")))
        return error(kQolErrBlocked, "unauthorized", 12);
    (void)slot;
    return ok();
}
QolResult backend_ensure(QolOwnerToken token, int32_t slot) {
    ++g_ensure_calls;
    if (g_ensure_fail) return error(kQolErrInternal, "ensure failed", 13);
    if (!succeeded(qol::host::owner_authorize_store(token, "module-saves")))
        return error(kQolErrBlocked, "unauthorized", 12);
    (void)slot;
    return ok();
}
QolResult backend_read_section(QolOwnerToken token, int32_t slot, const char* name, uint8_t* out,
                               uint64_t capacity, uint64_t* size, uint16_t* version) {
    if (!succeeded(qol::host::owner_authorize_store(token, "module-saves")))
        return error(kQolErrBlocked, "unauthorized", 12);
    if (std::strcmp(name, "module.save.journal") != 0 || g_journal_bytes.empty())
        return error(kQolErrNotFound, "missing", 7);
    (void)slot;
    if (g_journal_bytes.size() > capacity) return error(kQolErrInvalidArgument, "large", 5);
    std::memcpy(out, g_journal_bytes.data(), g_journal_bytes.size());
    *size = g_journal_bytes.size();
    *version = g_journal_version;
    return ok();
}
QolResult backend_write_stub(QolOwnerToken, int32_t, const char*, uint16_t, const uint8_t*,
                             uint64_t) {
    return ok();
}
// 确认路径必须持 transition lease 走带凭据入口；这里计数带凭据调用，证明 ensure/reset
// 不再走无凭据入口（B1 回归）。
int g_ensure_in_op_calls = 0;
int g_reset_in_op_calls = 0;
QolResult backend_ensure_in_operation(QolOwnerToken token, const QolSlotOperationLease* lease,
                                      int32_t slot) {
    if (lease == nullptr || lease->size < sizeof(*lease))
        return error(kQolErrInvalidArgument, "lease required", 12);
    ++g_ensure_in_op_calls;
    return backend_ensure(token, slot);
}
QolResult backend_reset_in_operation(QolOwnerToken token, const QolSlotOperationLease* lease,
                                     int32_t slot) {
    if (lease == nullptr || lease->size < sizeof(*lease))
        return error(kQolErrInvalidArgument, "lease required", 12);
    ++g_reset_in_op_calls;
    return backend_reset(token, slot);
}
const QolOwnerStoreApi kBackend{{sizeof(QolOwnerStoreApi), 1, 0}, &backend_ensure, &backend_reset,
                                &backend_read_section, &backend_write_stub, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, &backend_ensure_in_operation, &backend_reset_in_operation};

// ---- provider 参与者 ----
struct Consumer {
    int ready = 0, loads = 0, captures = 0, completes = 0, detaches = 0;
    QolSlotDataHandle handle = 0;
};
QolResult on_detach(void* user, const QolSlotSession*, uint32_t) {
    ++static_cast<Consumer*>(user)->detaches;
    return ok();
}
QolResult on_ready(void* user, const QolSlotDataContext*) {
    ++static_cast<Consumer*>(user)->ready;
    return ok();
}
QolResult on_load(void* user, const QolSlotDataContext*, uint32_t, uint32_t, const uint8_t*,
                  uint64_t) {
    ++static_cast<Consumer*>(user)->loads;
    return ok();
}
QolResult on_capture(void* user, const QolSlotDataContext*, uint8_t* out, uint64_t, uint64_t* size) {
    ++static_cast<Consumer*>(user)->captures;
    out[0] = 1;
    *size = 1;
    return ok();
}
void on_complete(void* user, const QolSlotDataContext*, uint32_t) {
    ++static_cast<Consumer*>(user)->completes;
}
QolSlotDataSpec consumer_spec(QolOwnerToken token, Consumer* c) {
    return {sizeof(QolSlotDataSpec), token, "transition.data", 1,
            static_cast<uint32_t>(QolSlotDataReadPolicy::kSessionBound),
            static_cast<uint32_t>(QolSlotDataWritePolicy::kSlotBound),
            c, &on_detach, &on_ready, &on_load, &on_capture, &on_complete};
}

int g_verdict_slot = -1;
const QolSlotOperationLease* g_verdict_lease = nullptr;
QolResult allow_verdict(int32_t slot, const QolSlotOperationLease* lease, void*) {
    g_verdict_slot = slot;
    g_verdict_lease = lease;
    return ok();
}

// operation 表：authorize（owner_identity）+ 真 gate（与 host_sdk 同构）。
QolResult op_acquire(void*, QolOwnerToken owner, uint32_t mask, QolSlotOperationLease* out) {
    if (!succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::slot_operation::acquire(owner, mask, out);
}
QolResult op_set_referenced(void*, QolOwnerToken owner, QolSlotOperationLease* lease,
                            uint32_t referenced) {
    if (!succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::slot_operation::set_referenced(owner, lease, referenced);
}
QolResult op_release(void*, QolOwnerToken owner, const QolSlotOperationLease* lease) {
    if (!succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::slot_operation::release(owner, lease);
}
const QolSlotOperationApi kOperation{{sizeof(QolSlotOperationApi), 1, 0}, nullptr, &op_acquire,
                                     &op_set_referenced, nullptr, &op_release, nullptr, nullptr,
                                     nullptr};
}  // namespace

int main() {
    int provider_identity = 0, consumer_identity = 0, stranger_identity = 0;
    CHECK(qol::host::owner_register(&provider_identity));
    CHECK(qol::host::owner_register(&consumer_identity));
    CHECK(qol::host::owner_register(&stranger_identity));
    CHECK(qol::host::owner_bind_store(&provider_identity, "module-saves"));
    CHECK(qol::host::owner_bind_slot_operation(&provider_identity));
    CHECK(qol::host::owner_bind_slot_operation(&stranger_identity));
    auto& identities = qol::host::owner_identity_api();
    QolOwnerToken provider = 0, consumer = 0, stranger = 0;
    uint64_t generation = 0;
    CHECK(succeeded(identities.query(&provider_identity, &provider, &generation)));
    CHECK(succeeded(identities.query(&consumer_identity, &consumer, &generation)));
    CHECK(succeeded(identities.query(&stranger_identity, &stranger, &generation)));
    CHECK(succeeded(slot_data_initialize(provider, &qol::host::owner_verify_token, &kBackend, &is_main)));
    slot_data_set_available(true);
    CHECK(succeeded(save_transition_initialize(provider, &qol::host::owner_verify_token, &kBackend,
                                               &kOperation, &is_main)));
    CHECK(!save_transition_ready_for_save_enter());

    // ---- begin：无旧 session，原子取得单槽 lease；pending 互斥 ----
    Consumer consumer_state;
    QolSlotDataRequest initial = 0;
    auto spec = consumer_spec(consumer, &consumer_state);
    CHECK(succeeded(slot_data_api().register_section(&spec, &consumer_state.handle, &initial)));
    uint64_t token = 0;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1, &token)));
    CHECK(token != 0);
    TransitionResult transition_result{};
    CHECK(succeeded(save_transition_query(token, &transition_result)));
    CHECK(transition_result.state == TransitionResultState::kInProgress &&
          transition_result.target_slot == 1);
    CHECK(save_transition_prepare_stop().code == kQolErrBusy);
    uint64_t second = 0;
    CHECK(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1, &second).code ==
          kQolErrBusy);
    // lease 已持有：他人 acquire 同槽 Busy。
    QolSlotOperationLease probe{};
    probe.size = sizeof(probe);
    CHECK(qol::infra::slot_operation::acquire(stranger, 1u << 1, &probe).code == kQolErrBusy);
    CHECK(!save_transition_ready_for_save_enter());

    // ---- 观测槽不匹配：Conflict 且 pending 保留 ----
    CHECK(save_transition_confirm(token, 0).code == kQolErrConflict);
    CHECK(save_transition_prepare_stop().code == kQolErrBusy);
    CHECK(consumer_state.ready == 0);

    // ---- confirm 成功（resume）：ensure 走带凭据入口、epoch 生成、session_ready、SessionBound load ----
    const auto in_op_before = g_ensure_in_op_calls;
    CHECK(succeeded(save_transition_confirm(token, 1)));
    CHECK(succeeded(save_transition_query(token, &transition_result)));
    CHECK(transition_result.state == TransitionResultState::kReady &&
          transition_result.target_slot == 1 &&
          transition_result.epoch > transition_result.begin_epoch);
    CHECK(g_ensure_in_op_calls == in_op_before + 1);  // B1：确认序持 lease 调带凭据 ensure。
    CHECK(save_transition_ready_for_save_enter());
    CHECK(save_transition_prepare_stop().ok == kQolOk);
    CHECK(consumer_state.ready == 1 && consumer_state.loads == 1);
    QolSlotSession session{-1, 0, 0};
    CHECK(succeeded(slot_data_api().session(&session)));
    CHECK(session.slot == 1 && session.state == static_cast<uint32_t>(QolSlotSessionState::kReady));
    CHECK(session.epoch == 1);  // 旧 epoch 0（无 session）→ 确认序生成新 epoch 1。
    // lease 已释放：他人可 acquire。
    CHECK(succeeded(qol::infra::slot_operation::acquire(stranger, 1u << 1, &probe)));
    CHECK(succeeded(qol::infra::slot_operation::release(stranger, &probe)));

    // ---- 确认失败不消费 pending：ensure 失败保留 token，恢复后同 token 重试成功 ----
    const auto epoch_after_first = session.epoch;
    uint64_t reentry = 0;
    // 同槽重入：old slot=1 + target slot=1 → mask 单槽；新 token + 新 epoch。
    g_ensure_fail = 1;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1, &reentry)));
    CHECK(reentry > token);
    CHECK(save_transition_confirm(reentry, 1).code == kQolErrInternal);
    CHECK(!save_transition_ready_for_save_enter());  // 失败不发布 ready、不派发后续。
    CHECK(save_transition_prepare_stop().code == kQolErrBusy);
    g_ensure_fail = 0;
    CHECK(succeeded(save_transition_confirm(reentry, 1)));  // 同 token 显式复用重试。
    CHECK(save_transition_ready_for_save_enter());
    CHECK(succeeded(slot_data_api().session(&session)));
    CHECK(session.epoch > epoch_after_first);  // 同槽重入新 epoch。

    // ---- token id 显式复用：cancel 后同槽新 begin 是新 token；旧 id confirm NotFound ----
    uint64_t cancelled = 0;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1, &cancelled)));
    CHECK(succeeded(save_transition_cancel(cancelled)));
    CHECK(succeeded(save_transition_query(cancelled, &transition_result)));
    CHECK(transition_result.state == TransitionResultState::kCancelled);
    CHECK(save_transition_prepare_stop().ok == kQolOk);
    CHECK(save_transition_confirm(cancelled, 1).code == kQolErrNotFound);
    uint64_t renewed = 0;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1, &renewed)));
    CHECK(renewed > cancelled);
    CHECK(save_transition_confirm(renewed, 1).ok == kQolOk);

    // ---- bypass lease：kResume 未决期间提供读档旁路凭据；kBeginNew selection 不提供 ----
    {
        uint64_t resume = 0;
        CHECK(succeeded(
            save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1, &resume)));
        QolSlotOperationLease bypass{};
        bypass.size = sizeof(bypass);
        int32_t bypass_target = -1;
        CHECK(save_transition_bypass_lease(&bypass, &bypass_target));
        CHECK(bypass_target == 1 && bypass.slot_mask == (1u << 1) && bypass.owner == provider);
        CHECK(succeeded(save_transition_cancel(resume)));
        uint64_t selection = 0;
        CHECK(succeeded(
            save_transition_begin(static_cast<uint32_t>(TransitionKind::kBeginNew), 1, &selection)));
        CHECK(!save_transition_bypass_lease(&bypass, &bypass_target));
        CHECK(succeeded(save_transition_cancel(selection)));
    }

    // ---- cancel 不触碰磁盘：reset/ensure 计数为 0 ----
    const auto resets_before = g_reset_calls;
    const auto ensures_before = g_ensure_calls;
    uint64_t abandoned = 0;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 2, &abandoned)));
    CHECK(succeeded(save_transition_cancel(abandoned)));
    CHECK(g_reset_calls == resets_before && g_ensure_calls == ensures_before);
    CHECK(succeeded(slot_data_api().session(&session)));
    CHECK(session.state == static_cast<uint32_t>(QolSlotSessionState::kUnavailable));
    CHECK(!save_transition_ready_for_save_enter());

    // ---- begin_new：confirm 走 reset（provider confirm 内部不再重复 ensure）----
    uint64_t fresh = 0;
    const auto resets_before_new = g_reset_calls;
    const auto reset_in_op_before = g_reset_in_op_calls;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kBeginNew), 2, &fresh)));
    CHECK(succeeded(save_transition_confirm(fresh, 2)));
    CHECK(g_reset_calls == resets_before_new + 1);
    CHECK(g_reset_in_op_calls == reset_in_op_before + 1);  // B1：新档 reset 走带凭据入口。

    // ---- journal 严格分派：stage0 恒阻断（不消费 pending）；stage1 需协调器 verdict ----
    SaveJournal prepared{77, 0, 5, JournalStage::kPrepared, {}, {}};
    std::vector<uint8_t> prepared_bytes;
    CHECK(encode_save_journal(prepared, &prepared_bytes));
    g_journal_bytes = prepared_bytes;
    uint64_t with_journal = 0;
    const auto ready_before = consumer_state.ready;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 0, &with_journal)));
    CHECK(save_transition_confirm(with_journal, 0).code == kQolErrBlocked);
    CHECK(consumer_state.ready == ready_before);  // 确认序未推进。
    CHECK(save_transition_prepare_stop().code == kQolErrBusy);
    // stage1 + verdict 注入：放行；无 verdict 阻断。
    SaveJournal confirmed{78, 0, 5, JournalStage::kOriginalConfirmed, {7, {1, 2, 3}}, {}};
    std::vector<uint8_t> confirmed_bytes;
    CHECK(encode_save_journal(confirmed, &confirmed_bytes));
    g_journal_bytes = confirmed_bytes;
    CHECK(save_transition_confirm(with_journal, 0).code == kQolErrBlocked);
    save_transition_set_journal_verdict(&allow_verdict, nullptr);
    CHECK(succeeded(save_transition_confirm(with_journal, 0)));
    CHECK(g_verdict_slot == 0);
    // B1：journal 分派收到未决转换的 transition lease（协调器恢复复用该 operation）。
    CHECK(g_verdict_lease != nullptr && (g_verdict_lease->slot_mask & (1u << 0)) != 0 &&
          g_verdict_lease->owner == provider);

    // ---- 协调器健康 gate：拒绝转换开始 ----
    save_transition_set_transition_gate([](int32_t, void*) { return false; }, nullptr);
    uint64_t blocked = 0;
    CHECK(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1, &blocked).code ==
          kQolErrBusy);
    save_transition_set_transition_gate(nullptr, nullptr);

    // ---- 未注册 token 的 confirm 与未授权 owner ----
    CHECK(save_transition_confirm(999999, 0).code == kQolErrNotFound);
    CHECK(succeeded(save_transition_query(999999, &transition_result)));
    CHECK(transition_result.state == TransitionResultState::kFailed);

    // ---- B2：确认节流只在实际执行后生效；首次失败可立即重试、新 token 独立放行 ----
    CHECK(!save_transition_confirm_throttled(0, 5, 0, 100, 30));   // 尚未执行：放行。
    CHECK(!save_transition_confirm_throttled(5, 5, 100, 0, 30));   // 帧号回绕：放行。
    CHECK(!save_transition_confirm_throttled(5, 5, UINT64_MAX - 2, 1, 30)); // 回绕差值安全。
    CHECK(save_transition_confirm_throttled(5, 5, 100, 110, 30));  // 同 token 窗口内：跳过。
    CHECK(!save_transition_confirm_throttled(5, 5, 100, 130, 30)); // 窗口届满：放行。
    CHECK(!save_transition_confirm_throttled(5, 6, 100, 101, 30)); // 新 token：独立放行。
    uint64_t elapsed_frames = 0;
    uint64_t timeout_last_frame = 0;
    uint64_t backward_window_begin = 0;
    uint32_t backward_count = 0;
    CHECK(save_transition_timeout_tick(false, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 601, 600, 3) ==
          TransitionTimeoutTick::kWaiting);
    elapsed_frames = 0;
    timeout_last_frame = 0;
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 599, 600, 3) ==
          TransitionTimeoutTick::kWaiting);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 600, 600, 3) ==
          TransitionTimeoutTick::kExpired); // accumulated forward frames reach timeout.

    // 短暂乱序帧重置基准但保留 token 与其 operation lease。
    uint64_t delayed_token = 0;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 0,
                                          &delayed_token)));
    elapsed_frames = 0;
    timeout_last_frame = 100;
    backward_window_begin = 0;
    backward_count = 0;
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 99, 600, 3) ==
          TransitionTimeoutTick::kRebased);
    CHECK(elapsed_frames == 0 && timeout_last_frame == 99 &&
          backward_window_begin == 99 && backward_count == 1);
    CHECK(succeeded(save_transition_query(delayed_token, &transition_result)) &&
          transition_result.state == TransitionResultState::kInProgress);
    CHECK(qol::infra::slot_operation::acquire(stranger, 1u << 0, &probe).code == kQolErrBusy);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 109, 600, 3) ==
          TransitionTimeoutTick::kWaiting);
    CHECK(elapsed_frames == 10);
    CHECK(succeeded(save_transition_confirm(delayed_token, 0)));

    // Two sparse reversals stay below the anomaly threshold, but forward time still expires.
    elapsed_frames = 0;
    timeout_last_frame = 100;
    backward_window_begin = 0;
    backward_count = 0;
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin, &backward_count, 99, 600, 3) ==
          TransitionTimeoutTick::kRebased);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin, &backward_count, 299, 600, 3) ==
          TransitionTimeoutTick::kWaiting);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin, &backward_count, 298, 600, 3) ==
          TransitionTimeoutTick::kRebased);
    CHECK(backward_count == 2 && elapsed_frames == 200);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin, &backward_count, 698, 600, 3) ==
          TransitionTimeoutTick::kExpired);
    CHECK(elapsed_frames == 600); // backward rebases cannot restart the timeout clock.

    // 接近 UINT64_MAX 的真实回绕先重基准；连续倒退达到阈值才走取消分支。
    uint64_t wrapped_token = 0;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 2,
                                          &wrapped_token)));
    elapsed_frames = 0;
    timeout_last_frame = UINT64_MAX - 2;
    backward_window_begin = 0;
    backward_count = 0;
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 1, 600, 3) ==
          TransitionTimeoutTick::kRebased);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 2, 600, 3) ==
          TransitionTimeoutTick::kWaiting);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 1, 600, 3) ==
          TransitionTimeoutTick::kRebased);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 2, 600, 3) ==
          TransitionTimeoutTick::kWaiting);
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 1, 600, 3) ==
          TransitionTimeoutTick::kExpired);
    CHECK(succeeded(save_transition_cancel(wrapped_token)));
    CHECK(succeeded(qol::infra::slot_operation::acquire(stranger, 1u << 2, &probe)));
    CHECK(succeeded(qol::infra::slot_operation::release(stranger, &probe)));

    // 正常前进超过窗口仍由现有取消路径释放 lease。
    uint64_t normal_timeout_token = 0;
    CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 2,
                                          &normal_timeout_token)));
    elapsed_frames = 0;
    timeout_last_frame = 100;
    backward_window_begin = 0;
    backward_count = 0;
    CHECK(save_transition_timeout_tick(true, &elapsed_frames, &timeout_last_frame,
                                       &backward_window_begin,
                                       &backward_count, 700, 600, 3) ==
          TransitionTimeoutTick::kExpired);
    CHECK(succeeded(save_transition_cancel(normal_timeout_token)));
    CHECK(succeeded(qol::infra::slot_operation::acquire(stranger, 1u << 2, &probe)));
    CHECK(succeeded(qol::infra::slot_operation::release(stranger, &probe)));

    // ---- 同帧读档确认（save-serial-confirm）：候选 / 确认门 / attempt 同帧收敛 ----
    {
        g_journal_bytes.clear();  // 清除 journal 分派节的残留字节，确认序不被旧 journal 阻断。
        const uint32_t kIdle = qol::contracts::kQolPlayConfirmIdle;
        const uint32_t kDone = qol::contracts::kQolPlayConfirmDone;
        const uint32_t kFailed = qol::contracts::kQolPlayConfirmFailed;
        uint64_t ptoken = 7;
        int32_t pslot = -1;
        uint32_t pkind = 99;
        uint64_t ctoken = 7;
        int32_t cslot = -1;
        uint64_t cframe = 9;
        // 无 pending：候选拒绝、pending 查询 false、门 Idle、attempt 快照 0、收敛无取消。
        CHECK(!save_transition_note_load_success(12345, 1, 100));
        CHECK(!save_transition_pending_info(&ptoken, &pslot, &pkind));
        CHECK(ptoken == 0 && pslot == -1 && pkind == 0);
        CHECK(save_transition_try_confirm_on_play() == kIdle);
        CHECK(save_transition_map_change_entry() == 0);
        CHECK(save_transition_fail_load_attempt() == -1);

        // pending kResume：候选记录门控（错 token / 错槽一律拒绝且清旧候选）。
        uint64_t resume = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &resume)));
        CHECK(save_transition_pending_info(&ptoken, &pslot, &pkind));
        CHECK(ptoken == resume && pslot == 1 &&
              pkind == static_cast<uint32_t>(TransitionKind::kResume));
        CHECK(!save_transition_note_load_success(resume + 1, 1, 100));
        CHECK(!save_transition_load_candidate(&ctoken, &cslot, &cframe));
        CHECK(ctoken == 0 && cslot == -1 && cframe == 0);
        CHECK(!save_transition_note_load_success(resume, 0, 100));
        CHECK(!save_transition_load_candidate(&ctoken, &cslot, &cframe));
        CHECK(save_transition_note_load_success(resume, 1, 100));
        CHECK(save_transition_load_candidate(&ctoken, &cslot, &cframe));
        CHECK(ctoken == resume && cslot == 1 && cframe == 100);

        // 外层 wrapper entry 快照 attempt；未过门的返回不做同帧 cancel。
        CHECK(save_transition_map_change_entry() == resume);
        CHECK(save_transition_fail_load_attempt() == -1);
        CHECK(succeeded(save_transition_query(resume, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kInProgress);

        // 门：候选 + token/slot 匹配 → 同步 confirm（pending 消费、候选清空、无取消）。
        CHECK(save_transition_try_confirm_on_play() == kDone);
        CHECK(succeeded(save_transition_query(resume, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kReady);
        CHECK(!save_transition_load_candidate(&ctoken, &cslot, &cframe));
        CHECK(save_transition_fail_load_attempt() == -1);

        // 无候选（SAVE_Load 失败/尾跳未回）→ 门 Failed；外层 wrapper 返回同帧 cancel。
        uint64_t failed = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 2,
                                              &failed)));
        CHECK(save_transition_map_change_entry() == failed);
        CHECK(save_transition_try_confirm_on_play() == kFailed);
        CHECK(save_transition_fail_load_attempt() == 2);
        CHECK(succeeded(save_transition_query(failed, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kCancelled);
        CHECK(!save_transition_load_candidate(&ctoken, &cslot, &cframe));

        // 门未过（patch 缺失/切图中间态）：entry 快照后直接返回不 cancel（看门狗收敛）。
        uint64_t unconfirmed = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 0,
                                              &unconfirmed)));
        CHECK(save_transition_map_change_entry() == unconfirmed);
        CHECK(save_transition_fail_load_attempt() == -1);
        CHECK(succeeded(save_transition_query(unconfirmed, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kInProgress);
        CHECK(succeeded(save_transition_cancel(unconfirmed)));

        // 新档 selection pending：门 Idle（三重门控含 kind）、候选拒绝、attempt 不快照。
        uint64_t selection = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kBeginNew), 1,
                                              &selection)));
        CHECK(save_transition_map_change_entry() == 0);
        CHECK(!save_transition_note_load_success(selection, 1, 200));
        CHECK(save_transition_try_confirm_on_play() == kIdle);
        CHECK(save_transition_fail_load_attempt() == -1);
        CHECK(succeeded(save_transition_query(selection, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kInProgress);
        CHECK(succeeded(save_transition_cancel(selection)));
    }

    // ---- SAVE_LoadFile 两相标记与同帧失败收敛（候选不再依赖 SAVE_Load 入口 hook）----
    {
        const uint32_t kDone = qol::contracts::kQolPlayConfirmDone;
        const uint32_t kFailed = qol::contracts::kQolPlayConfirmFailed;
        uint64_t ctoken = 0;
        int32_t cslot = -1;
        uint64_t cframe = 0;
        // 无 pending：attempt 拒绝、result/failed 标记 no-op、settle 无取消。
        CHECK(!save_transition_note_load_file_begin(999, 1, 10));
        save_transition_note_load_file_result(false);
        save_transition_note_load_attempt_failed();
        CHECK(save_transition_fail_load_attempt() == -1);

        // 异槽：attempt 不记录。
        uint64_t wrong_slot = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &wrong_slot)));
        CHECK(!save_transition_note_load_file_begin(wrong_slot, 0, 10));
        save_transition_note_load_file_result(false);
        CHECK(save_transition_map_change_entry() == wrong_slot);
        CHECK(save_transition_fail_load_attempt() == -1);  // 未记录：不 cancel。
        CHECK(succeeded(save_transition_query(wrong_slot, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kInProgress);
        CHECK(succeeded(save_transition_cancel(wrong_slot)));

        // SAVE_LoadFile 返回 0（普通返回，已知失败）→ 紧随 settle 同帧 cancel，无门参与。
        uint64_t file_failed = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &file_failed)));
        CHECK(save_transition_note_load_file_begin(file_failed, 1, 10));
        save_transition_note_load_file_result(false);
        CHECK(save_transition_map_change_entry() == file_failed);
        CHECK(save_transition_fail_load_attempt() == 1);
        CHECK(succeeded(save_transition_query(file_failed, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kCancelled);

        // SAVE_Load 返回非 1（文件成功但挂接/地图阶段失败）→ 同帧收敛。
        uint64_t load_failed = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &load_failed)));
        CHECK(save_transition_note_load_file_begin(load_failed, 1, 11));
        save_transition_note_load_file_result(true);
        save_transition_note_load_attempt_failed();
        CHECK(save_transition_map_change_entry() == load_failed);
        CHECK(save_transition_fail_load_attempt() == 1);
        CHECK(succeeded(save_transition_query(load_failed, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kCancelled);

        // 新链：LoadFile 成功 → CharacterAll 入口建立候选 → 门同步 confirm。
        uint64_t full = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &full)));
        CHECK(save_transition_note_load_file_begin(full, 1, 12));
        save_transition_note_load_file_result(true);
        CHECK(save_transition_note_load_characters_begin(12));
        CHECK(save_transition_load_candidate(&ctoken, &cslot, &cframe));
        CHECK(ctoken == full && cslot == 1 && cframe == 12);
        CHECK(save_transition_map_change_entry() == full);
        CHECK(save_transition_try_confirm_on_play() == kDone);
        CHECK(succeeded(save_transition_query(full, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kReady);
        CHECK(!save_transition_load_candidate(&ctoken, &cslot, &cframe));

        // LoadFile 成功但 CharacterAll 未调用 → 候选缺失 → 门 Failed → settle 同帧 cancel。
        uint64_t no_characters = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &no_characters)));
        CHECK(save_transition_note_load_file_begin(no_characters, 1, 13));
        save_transition_note_load_file_result(true);  // CharacterAll 未被调用：候选不建立。
        CHECK(save_transition_map_change_entry() == no_characters);
        CHECK(save_transition_try_confirm_on_play() == kFailed);
        CHECK(save_transition_fail_load_attempt() == 1);
        CHECK(succeeded(save_transition_query(no_characters, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kCancelled);

        // begin 重入清空 attempt 标记：上次 load_failed 不泄漏到下一次加载。
        uint64_t retry = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &retry)));
        CHECK(save_transition_note_load_file_begin(retry, 1, 14));
        save_transition_note_load_file_result(false);
        CHECK(succeeded(save_transition_cancel(retry)));  // 清 attempt 标记。
        uint64_t fresh_attempt = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kResume), 1,
                                              &fresh_attempt)));
        CHECK(save_transition_map_change_entry() == fresh_attempt);
        CHECK(save_transition_fail_load_attempt() == -1);  // load_failed 已随 cancel/begin 清空。
        CHECK(succeeded(save_transition_query(fresh_attempt, &transition_result)));
        CHECK(transition_result.state == TransitionResultState::kInProgress);
        CHECK(succeeded(save_transition_cancel(fresh_attempt)));

        // 新档 selection pending：file attempt 不记录、characters 候选拒绝、settle 无取消。
        uint64_t selection2 = 0;
        CHECK(succeeded(save_transition_begin(static_cast<uint32_t>(TransitionKind::kBeginNew), 1,
                                              &selection2)));
        CHECK(!save_transition_note_load_file_begin(selection2, 1, 15));
        save_transition_note_load_file_result(true);
        CHECK(!save_transition_note_load_characters_begin(15));
        CHECK(save_transition_map_change_entry() == 0);
        CHECK(save_transition_fail_load_attempt() == -1);
        CHECK(succeeded(save_transition_cancel(selection2)));
    }
    save_transition_reset_for_test();
    slot_data_set_available(false);
    save_transition_shutdown();
    std::printf("save_transition: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
