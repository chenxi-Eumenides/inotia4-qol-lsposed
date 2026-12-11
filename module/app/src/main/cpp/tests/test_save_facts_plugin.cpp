#include "contracts/save_facts.h"
#include "contracts/save_pre_save.h"
#include "contracts/game_ports/ports.h"
#include "contracts/game_ports/save_port.h"
#include "contracts/game_ports/save_transaction_port.h"
#include "contracts/game_ports/save_write_port.h"
#include "contracts/host_sdk.h"
#include "contracts/http.h"
#include "contracts/result.h"
#include "contracts/runtime_hooks.h"
#include "contracts/slot_data.h"
#include "contracts/slot_operation.h"
#include "host/owner_identity.h"
#include "host/save_route.h"
#include "plugins/core.save/plugin.h"
#include "plugins/core.save/save_transition.h"
#include "plugins/core.save/slot_data_provider.h"
#include "patch/save_enter.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace qol::features::core_save {
std::size_t transition_ticket_context_count_for_test();
#if defined(QOL_SAVE_FACTS_PLUGIN_TEST_SEAMS)
void save_map_change_begin_for_test();
void save_map_change_settle_for_test();
void save_load_file_begin_for_test();
void save_load_file_result_for_test(int result);
bool save_load_characters_candidate_for_test();
void* save_map_load_for_test(int32_t map_id, int32_t flag);
bool save_load_candidate_exists_for_test();
#endif
}

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(condition) do { \
    if (condition) ++g_pass; \
    else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } \
} while (0)

// 测试专用 runtime_hooks 表（生产实现 host/frame_source.cpp 不在本 target）：
// thunk 缝复用宿主 dispatch 语义（按 owner token → save_route → core.save native_call）。
namespace qol::features {
using QolOwnerToken = qol::contracts::QolOwnerToken;
QolOwnerToken g_test_core_save_owner = 0;
QolOwnerToken core_save_test_owner_token() { return g_test_core_save_owner; }
}  // namespace qol::features

namespace qol::contracts {
namespace {
bool fake_begin_thunk(int32_t kind, int32_t target_slot, uint64_t* out_transition) {
    if (out_transition != nullptr) *out_transition = 0;
    QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(kind == 0 ? QolSaveCallKind::kResume
                                                : QolSaveCallKind::kBeginNew);
    call.target_slot = target_slot;
    call.class_index = -1;
    call.origin = static_cast<uint32_t>(QolSaveOrigin::kOrdinary);
    QolSaveDomainStatus status{};
    status.size = sizeof(status);
    // token 查询缝未注入：直接用测试持有的 owner token 派发。
    const QolResult result = qol::host::save_route::dispatch_native_call(
        qol::features::core_save_test_owner_token(), &call, &status);
    if (out_transition != nullptr) *out_transition = status.transition;
    return succeeded(result);
}

// ---- save-serial-confirm 测试缝：与宿主 thunk 同构（对象有效性由测试注入）----
bool g_gate_objects_valid = true;
bool g_setstate0_called = false;
uint32_t g_hook_seq = 0;       // 共享序号轴：验证原版 SetState(0) 先完整返回，再 confirm。
uint32_t g_confirm_seq = 0;
uint32_t g_setstate0_seq = 0;
// SetState(0) 执行期间的 sidecar 事实：confirm 排在原版返回之后，故执行点 session
// 必须尚未 ready（provider 查询失败同样视为非 ready）。
bool g_session_ready_during_setstate = false;
bool g_session_queried_during_setstate = false;
// loading bypass scope 缝：true=可取得（返回非 0 id），false=占用/拒绝（返回 0）。
//（hooks 表字段为冻结 ABI；core.save 读档链已不 entry-hook，本缝仅由 save_transaction
// 语义保留。）
bool g_bypass_scope_available = true;
bool g_bypass_scope_open = false;
uint64_t g_bypass_scope_id = 0;

uint64_t fake_load_bypass_begin(uint64_t, int32_t, uint32_t) {
    if (!g_bypass_scope_available || g_bypass_scope_open) return 0;
    g_bypass_scope_open = true;
    return ++g_bypass_scope_id;
}

void fake_load_bypass_end(uint64_t id) {
    if (id == g_bypass_scope_id) g_bypass_scope_open = false;
}

bool fake_pending_info_thunk(uint64_t* out_token, int32_t* out_slot, uint32_t* out_kind) {
    if (out_token != nullptr) *out_token = 0;
    if (out_slot != nullptr) *out_slot = -1;
    if (out_kind != nullptr) *out_kind = 0;
    QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(QolSaveCallKind::kPendingInfo);
    call.target_slot = -1;
    call.class_index = -1;
    call.origin = static_cast<uint32_t>(QolSaveOrigin::kOrdinary);
    QolSaveDomainStatus status{};
    status.size = sizeof(status);
    const QolResult result = qol::host::save_route::dispatch_native_call(
        qol::features::core_save_test_owner_token(), &call, &status);
    if (out_token != nullptr) *out_token = status.transition;
    if (out_slot != nullptr) *out_slot = status.slot;
    if (out_kind != nullptr) *out_kind = status.reserved;
    return succeeded(result) && status.state == static_cast<uint32_t>(QolSaveState::kDone);
}

uint32_t fake_try_confirm_on_play_thunk() {
    uint64_t pending_token = 0;
    int32_t pending_target = -1;
    uint32_t pending_kind = 0;
    if (!fake_pending_info_thunk(&pending_token, &pending_target, &pending_kind) ||
        pending_kind != static_cast<uint32_t>(qol::contracts::QolSaveTransitionKind::kResume)) {
        return kQolPlayConfirmIdle;
    }
    QolSaveNativeCall call{};
    call.size = sizeof(call);
    call.kind = static_cast<uint32_t>(QolSaveCallKind::kTryConfirmOnPlay);
    call.target_slot = pending_target;
    call.class_index = g_gate_objects_valid ? 1 : 0;  // 对象有效性事实随派发携带。
    call.origin = static_cast<uint32_t>(QolSaveOrigin::kOrdinary);
    QolSaveDomainStatus status{};
    status.size = sizeof(status);
    g_confirm_seq = ++g_hook_seq;
    const QolResult result = qol::host::save_route::dispatch_native_call(
        qol::features::core_save_test_owner_token(), &call, &status);
    if (!succeeded(result) ||
        status.state == static_cast<uint32_t>(QolSaveState::kFailed)) {
        return kQolPlayConfirmFailed;
    }
    return status.state;
}

void fake_gamestate_set_state_0_thunk() {
    g_setstate0_called = true;
    g_setstate0_seq = ++g_hook_seq;
    contracts::QolSlotSession session{-1, 0, 0};
    g_session_queried_during_setstate =
        succeeded(qol::features::core_save::slot_data_api().session(&session));
    g_session_ready_during_setstate =
        g_session_queried_during_setstate &&
        session.state == static_cast<uint32_t>(QolSlotSessionState::kReady);
}

const QolRuntimeHooksApi kTestHooks{
    {1, 0},
    nullptr,  // transition_run
    nullptr,  // transition_run_inline
    nullptr,  // scheduler_add
    nullptr,  // scheduler_remove
    nullptr,  // capability_require
    &fake_begin_thunk,
    nullptr,  // save_transition_cancel_thunk
    &fake_load_bypass_begin,
    &fake_load_bypass_end,
    nullptr,  // save_has_unready_load_transition
    &fake_pending_info_thunk,
    &fake_try_confirm_on_play_thunk,
    &fake_gamestate_set_state_0_thunk,
};
}  // namespace
const QolRuntimeHooksApi& qol_runtime_hooks() { return kTestHooks; }
}  // namespace qol::contracts

namespace {

using namespace qol::contracts;

struct TestSaveWritePayload {
    int32_t kind;
    int32_t slot;
    int32_t class_idx;
    uint64_t request_sequence;
};

QolTypedResultCommandHandler g_result_handler = nullptr;
uint32_t g_attempt = 0;
int g_deferred = 0;
QolCommandTicket g_ticket = 0;
TestSaveWritePayload g_posted_payload{};
uint64_t g_last_transition_token = 0;
uint64_t g_next_lease_id = 0;
bool g_fail_save_write = false;
bool g_fail_ensure_in_operation = false;
bool g_fail_logic_scheduler = false;
uint64_t g_next_scheduler_task = 1;
struct ScheduledTask { int32_t point; QolFrameHandler handler; void* ctx; uint64_t id; };
std::vector<ScheduledTask> g_scheduled_tasks;
int32_t g_adapter_world_ready = 0;

QolResult save_slot_state(int32_t, int32_t* out) { *out = 0; return ok(); }
QolResult save_slot_exists(int32_t, int32_t* out) { *out = 1; return ok(); }
QolResult save_load_data(int32_t, void** out, int32_t* size) {
    *out = nullptr;
    *size = 0;
    return ok();
}
QolResult save_slot_times(int32_t slot, uint64_t* out_creation_time_ms,
                          uint64_t* out_save_time_ms) {
    if (slot < 0 || out_creation_time_ms == nullptr || out_save_time_ms == nullptr)
        return error(kQolErrInvalidArgument, "invalid argument", 16);
    *out_creation_time_ms = 1234567890123ULL;
    *out_save_time_ms = 2345678901234ULL;
    return ok();
}
QolResult save_is_ok(int32_t* out) { *out = 1; return ok(); }
QolResult save_current_slot(int32_t* out) { *out = 1; return ok(); }

QolResult save_write(int32_t kind, int32_t slot, int32_t, uint32_t attempt, char* out,
                     uint32_t capacity, uint32_t* out_size) {
    if (g_fail_save_write) {
        const char* body = "{\"ok\":false,\"error\":\"sidecar: io_error\"}";
        const uint32_t size = static_cast<uint32_t>(std::strlen(body));
        std::memcpy(out, body, size);
        *out_size = size;
        return error(kQolErrInternal, "write failed", 12);
    }
    if (kind != kQolSaveWriteSave && attempt == 0) {
        const auto& hooks = qol_runtime_hooks();
        uint64_t token = 0;
        const int32_t transition_kind = kind == kQolSaveWriteEnterSlot ? 0 : 1;
        if (hooks.save_transition_begin_thunk == nullptr ||
            !hooks.save_transition_begin_thunk(transition_kind, slot, &token)) {
            const char* body = "{\"ok\":false,\"error\":\"slot transition not confirmed\"}";
            const uint32_t size = static_cast<uint32_t>(std::strlen(body));
            if (capacity < size) return error(kQolErrInvalidArgument, "tiny", 4);
            std::memcpy(out, body, size);
            *out_size = size;
            return error(kQolErrInternal, "transition begin failed", 23);
        }
        g_last_transition_token = token;
        *out_size = 0;
        return error(kQolErrNotReady, "world pending", 13);
    }
    const char* body = "{\"ok\":true,\"state\":{\"hp\":1}}";
    const uint32_t size = static_cast<uint32_t>(std::strlen(body));
    if (capacity < size) return error(kQolErrInvalidArgument, "tiny", 4);
    std::memcpy(out, body, size);
    *out_size = size;
    return ok();
}

QolResult post_typed(uint32_t, const void* payload, uint32_t size, QolCommandTicket* out) {
    if (payload == nullptr || size != sizeof(g_posted_payload))
        return error(kQolErrInvalidArgument, "bad typed payload", 18);
    std::memcpy(&g_posted_payload, payload, size);
    *out = ++g_ticket;
    return ok();
}
QolResult register_result(uint32_t, QolTypedResultCommandHandler handler, void*) {
    g_result_handler = handler;
    return ok();
}
QolResult unregister_result(uint32_t) {
    g_result_handler = nullptr;
    return ok();
}
uint32_t current_attempt() { return g_attempt; }
QolResult defer_result() { ++g_deferred; return ok(); }
QolResult scheduler_add(int32_t point, QolFrameHandler handler, void* ctx, int32_t, int32_t,
                        uint64_t* out_id) {
    if (point == kQolRuntimeFramePointLogicPre && g_fail_logic_scheduler)
        return error(kQolErrInternal, "logic scheduler failure", 23);
    *out_id = g_next_scheduler_task++;
    g_scheduled_tasks.push_back(ScheduledTask{point, handler, ctx, *out_id});
    return ok();
}
QolResult scheduler_remove(uint64_t id) {
    for (auto it = g_scheduled_tasks.begin(); it != g_scheduled_tasks.end(); ++it) {
        if (it->id == id) {
            g_scheduled_tasks.erase(it);
            break;
        }
    }
    return ok();
}

int32_t is_main_thread() { return 1; }

// ---- P3c install 面：owner 身份 + save_route 授权 + 完整 ABI 缝 ----
using namespace qol::contracts;
struct OwnerIdentityAnchor { int anchor = 0; } g_owner_identity;
QolOwnerToken g_owner_token = 0;

QolResult stub_ok_result(QolOwnerToken, int32_t) { return ok(); }
QolResult stub_remove_section(QolOwnerToken, int32_t, const char*) { return ok(); }
QolResult stub_read(QolOwnerToken, int32_t, const char*, uint8_t*, uint64_t, uint64_t*,
                    uint16_t*) {
    return error(kQolErrNotFound, "missing", 7);
}
QolResult stub_write(QolOwnerToken, int32_t, const char*, uint16_t, const uint8_t*, uint64_t) {
    return ok();
}
QolResult stub_replace_sections(QolOwnerToken, int32_t, const QolStoreSection*, uint32_t,
                                const char* const*, uint32_t) {
    return ok();
}
QolResult stub_inspect(QolOwnerToken, int32_t, QolOwnerStoreSlotState* out) {
    out->size = sizeof(*out);
    out->state = static_cast<uint32_t>(QolOwnerStoreState::kAbsent);
    out->generation = 0;
    out->encoded_bytes = 0;
    out->reservation = QolOwnerStoreReservation{};
    out->reservation.size = sizeof(QolOwnerStoreReservation);
    return ok();
}
QolResult stub_preflight(QolOwnerToken, int32_t, const QolOwnerStoreCandidate*, uint32_t,
                         uint64_t* out_lengths) {
    if (out_lengths != nullptr) *out_lengths = 64;
    return ok();
}
QolResult stub_reserve(QolOwnerToken, int32_t, const QolOwnerStoreCandidate*, uint32_t,
                       QolOwnerStoreReservation* out) {
    out->size = sizeof(*out);
    return error(kQolErrNotReady, "no reservation", 16);
}
QolResult stub_release(QolOwnerToken, QolOwnerStoreReservation) { return ok(); }
QolResult stub_write_reserved(QolOwnerToken, int32_t, QolOwnerStoreReservation*, const char*,
                              uint16_t, const uint8_t*, uint64_t) {
    return ok();
}
QolResult stub_remove_reserved(QolOwnerToken, int32_t, QolOwnerStoreReservation*, const char*) {
    return ok();
}
QolResult stub_replace_reserved(QolOwnerToken, int32_t, QolOwnerStoreReservation*,
                                const QolStoreSection*, uint32_t, const char* const*, uint32_t) {
    return ok();
}
QolResult stub_set_referenced(QolOwnerToken, int32_t, QolOwnerStoreReservation*, uint32_t) {
    return ok();
}
QolResult stub_reserve_in_operation(QolOwnerToken, const QolSlotOperationLease*, int32_t,
                                    const QolOwnerStoreCandidate*, uint32_t,
                                    QolOwnerStoreReservation* out) {
    out->size = sizeof(*out);
    return error(kQolErrNotReady, "no reservation", 16);
}
QolResult stub_ensure_in_operation(QolOwnerToken, const QolSlotOperationLease*, int32_t) {
    if (g_fail_ensure_in_operation) return error(kQolErrInternal, "ensure failed", 13);
    return ok();
}
QolResult stub_reset_in_operation(QolOwnerToken, const QolSlotOperationLease*, int32_t) {
    return ok();
}

QolResult stub_acquire(void*, QolOwnerToken owner, uint32_t mask, QolSlotOperationLease* out) {
    if (out == nullptr || mask == 0) return error(kQolErrInvalidArgument, "bad lease", 9);
    out->size = sizeof(*out);
    out->slot_mask = mask;
    out->id = ++g_next_lease_id;
    out->owner = owner;
    out->revision = 1;
    out->referenced = 0;
    return ok();
}
QolResult stub_set_ref(void*, QolOwnerToken, QolSlotOperationLease*, uint32_t) { return ok(); }
QolResult stub_refresh(void*, QolOwnerToken, uint64_t, QolSlotOperationLease*) { return ok(); }
QolResult stub_release_lease(void*, QolOwnerToken, const QolSlotOperationLease*) { return ok(); }

// Adapter fake：未绑定 backup（本测试不触发原版调用面）。
QolResult adapter_read_state(void*, QolSaveAdapterState* out) {
    out->size = sizeof(*out);
    out->current_slot = 1;
    out->world_ready = static_cast<uint32_t>(g_adapter_world_ready);
    out->new_game_flag = 0;
    return ok();
}
QolResult adapter_bind_backup(void*, uint32_t, void*) { return ok(); }
QolResult adapter_call_save(void*, const QolSlotOperationLease*, int32_t,
                            QolSaveOriginalResult* out) {
    out->size = sizeof(*out);
    out->invoked = 0;
    out->result_valid = 0;
    out->original_result = 0;
    return error(kQolErrNotReady, "backup not bound", 17);
}
QolResult adapter_read_evidence(void*, const QolSlotOperationLease*, int32_t,
                                QolSaveFileEvidence*) {
    return error(kQolErrNotReady, "platform unavailable", 17);
}

// 领域回调捕获：SAVE_Save wrapper / thunk 的派发在 save_route 真表上转回 core.save。
QolResult verify_owner(QolOwnerToken token) {
    return token == g_owner_token && g_owner_token != 0
               ? ok()
               : error(kQolErrBlocked, "invalid token", 13);
}

// 事件状态 stub：core.save 现在以 event state 发布存档就绪；本测试只关心 ready/slot。
bool g_event_declared = false;
bool g_event_ready = false;
int32_t g_event_slot = -1;

QolResult es_declare(QolOwnerToken owner, const EventStateDescriptor* descriptor) {
    if (descriptor == nullptr) return error(kQolErrInvalidArgument, "bad descriptor", 14);
    if (g_owner_token == 0 || owner != g_owner_token)
        return error(kQolErrBlocked, "invalid token", 13);
    if (descriptor->event_id != kEventStateSaveReady)
        return error(kQolErrNotFound, "unknown event", 13);
    g_event_declared = true;
    return ok();
}
QolResult es_set(QolOwnerToken owner, const EventStateValue* value) {
    if (value == nullptr) return error(kQolErrInvalidArgument, "bad value", 9);
    if (g_owner_token == 0 || owner != g_owner_token || !g_event_declared)
        return error(kQolErrBlocked, "invalid owner", 13);
    if (value->availability == static_cast<uint8_t>(EventStateAvailability::kUnavailable)) {
        g_event_ready = false;
        g_event_slot = -1;
        return ok();
    }
    g_event_ready = value->value != 0;
    g_event_slot = value->slot;
    return ok();
}
QolResult es_read(uint32_t event_id, EventStateValue* out) {
    if (out == nullptr) return error(kQolErrInvalidArgument, "bad output", 10);
    if (event_id != kEventStateSaveReady || !g_event_declared)
        return error(kQolErrNotReady, "not published", 13);
    out->size = sizeof(*out);
    out->event_id = event_id;
    out->schema_version = kEventStateSaveReadySchema;
    out->availability = static_cast<uint8_t>(EventStateAvailability::kAvailable);
    out->value = g_event_ready ? 1 : 0;
    out->slot = g_event_slot;
    out->revision = 1;
    return ok();
}
QolResult es_subscribe(uint32_t, QolEventStateHandler, void*, uint64_t*) {
    return error(kQolErrUnsupported, "unused", 6);
}
QolResult es_unsubscribe(uint64_t) { return ok(); }
const QolEventStateApi kEventStateStub{
    sizeof(QolEventStateApi), &es_declare, &es_set, &es_read, &es_subscribe, &es_unsubscribe};

QolResult dispatch(uint32_t route, const char* path, const char* body, char* output,
                   uint32_t capacity, uint32_t* output_size) {
    HttpReq request{HttpMethod::kPost, path, static_cast<uint32_t>(std::strlen(path)),
                    reinterpret_cast<const uint8_t*>(body),
                    static_cast<uint32_t>(std::strlen(body)), nullptr, 0, nullptr, 0};
    HttpRes response{reinterpret_cast<uint8_t*>(output), capacity, 0, 0};
    const auto& descriptor = qol::features::core_save::plugin_descriptor();
    const QolResult result = descriptor.http_endpoints[route].command_handler(
        &request, &response, descriptor.http_endpoints[route].ctx);
    *output_size = response.body_size;
    return result;
}

}  // namespace

int main() {
    const auto& descriptor = qol::features::core_save::plugin_descriptor();
    CHECK(std::strcmp(save_enter_detail::kNewGameConfirmBinding.callsite_symbol,
                      "F_SELECTCHAR_BUTTON_START_EXE_VMA") == 0);
    CHECK(std::strcmp(save_enter_detail::kNewGameConfirmBinding.target_symbol,
                      "F_SELECT_CHARACTER_START_GAME_VMA") == 0);
    CHECK(save_enter_detail::kNewGameConfirmBinding.original_call == 0x97ffffea);
    CHECK(std::strcmp(descriptor.id, "core.save") == 0);
    CHECK(std::strcmp(descriptor.version, "0.1.0") == 0);
    CHECK(descriptor.requires_count == 0 && descriptor.optional_count == 2);
    CHECK(descriptor.optional_requires != nullptr);
    CHECK(std::strcmp(descriptor.optional_requires[0].id,
                      qol::contracts::kHttpRegistryCapabilityId) == 0);
    CHECK(std::strcmp(descriptor.optional_requires[1].id,
                      qol::contracts::kHttpDispatchCapabilityId) == 0);
    CHECK(descriptor.provides_count == 3 && descriptor.provides != nullptr);
    CHECK(std::strcmp(descriptor.provides[0].id, qol::contracts::kSaveFactsCapabilityId) == 0);
    CHECK(descriptor.provides[0].version.major == 1 && descriptor.provides[0].version.minor == 1);
    CHECK(descriptor.provides[0].iface != nullptr);
    CHECK(std::strcmp(descriptor.provides[1].id, kQolSlotDataCapabilityId) == 0);
    CHECK(descriptor.provides[1].version.major == 1 && descriptor.provides[1].version.minor == 0);
    CHECK(descriptor.provides[1].iface != nullptr);
    CHECK(std::strcmp(descriptor.provides[2].id, qol::contracts::kSavePreSaveCapabilityId) == 0);
    CHECK(descriptor.provides[2].version.major == 1 && descriptor.provides[2].version.minor == 0);
    CHECK(descriptor.provides[2].iface != nullptr);
    CHECK(descriptor.port_count == 3 && descriptor.ports != nullptr);
    CHECK(descriptor.ports[0].id == qol::contracts::QolPortId::QOL_PORT_SAVE);
    CHECK(descriptor.ports[1].id == qol::contracts::QolPortId::QOL_PORT_SAVE_WRITE);
    CHECK(descriptor.ports[2].id == qol::contracts::QolPortId::QOL_PORT_SAVE_TRANSACTION);
    // P3c 资源声明：SAVE_Save 完整入口 + 继续存档统一入口 + 新档边界 + 选角取消 +
    // 同帧读档确认链（SAVE_Load+0x74 MAP_Load 调用点 call patch / ProcessMapChange
    // 外层 wrapper 为 kEntryHook；SetState(0) 确认门为 kCallPatch），均 Required+FailClosed。
    // SAVE_Load/SAVE_LoadFile/SAVE_LoadCharacterAll 均 entry-hook 不做：c18q i4 在
    // LoadFile 与 CharacterAll 上有 diamond pair capture hook，no-op entry hook（只调
    // backup）也会破坏 capture（真机 A/B：no-op 仍 pair=0；MAP_Load 调用点观测后
    // pair=1/phase=2/钻石 200）。
    CHECK(descriptor.resources_count == 7 && descriptor.resources != nullptr);
    for (uint32_t i = 0; i < descriptor.resources_count; ++i) {
        const auto& claim = descriptor.resources[i];
        CHECK(claim.requirement == qol::contracts::ResourceRequirement::kRequired);
        CHECK(claim.failure == qol::contracts::ResourceFailure::kFailClosed);
        CHECK(claim.handler != nullptr);
        CHECK(claim.mechanism == ((i == 4 || i == 6)
                                      ? qol::contracts::ResourceMechanism::kCallPatch
                                      : qol::contracts::ResourceMechanism::kEntryHook));
    }
    CHECK(std::strcmp(descriptor.resources[0].id, "hook:SAVE_Save") == 0);
    CHECK(std::strcmp(descriptor.resources[0].symbol, "F_SAVE_VMA") == 0);
    CHECK(std::strcmp(descriptor.resources[1].id, "hook:GAME_StartResumeGame") == 0);
    CHECK(std::strcmp(descriptor.resources[2].id, "hook:SaveSlot_GoToNewGame") == 0);
    CHECK(std::strcmp(descriptor.resources[3].id, "hook:SelectCharacter_ButtonBackExe") == 0);
    CHECK(std::strcmp(descriptor.resources[4].id, "patch:SAVE_LOAD_MAP_LOAD") == 0);
    CHECK(std::strcmp(descriptor.resources[4].symbol, "P_SAVE_LOAD_MAP_LOAD") == 0);
    CHECK(std::strcmp(descriptor.resources[5].id, "hook:GAMESTATE_ProcessMapChange") == 0);
    CHECK(std::strcmp(descriptor.resources[6].id, "patch:GAMESTATE_PROCESS_MAP_CHANGE+0x198") == 0);
    CHECK(std::strcmp(descriptor.resources[6].symbol, "P_GAMESTATE_PROCESS_MAP_CHANGE_SETSTATE") ==
          0);
    // 写面（阶段 5 票据契约）由同域 owner 声明式提供 3 条 POST。
    CHECK(descriptor.http_query_count == 0 && descriptor.http_queries == nullptr);
    CHECK(descriptor.http_endpoint_count == 3 && descriptor.http_endpoints != nullptr);
    CHECK(descriptor.http_route_metadata_count == 0 && descriptor.http_route_metadata == nullptr);
    for (uint32_t i = 0; i < descriptor.http_endpoint_count; ++i) {
        const auto& endpoint = descriptor.http_endpoints[i];
        CHECK(endpoint.method == qol::contracts::HttpMethod::kPost);
        CHECK(endpoint.kind == qol::contracts::HttpHandlerKind::kCommand);
        CHECK(endpoint.op_required == 0 && endpoint.lease_required == 1);
        CHECK(endpoint.query_handler == nullptr && endpoint.command_handler != nullptr);
    }

    const auto* api = static_cast<const qol::contracts::SaveFactsApi*>(descriptor.provides[0].iface);
    CHECK(api->slot_state != nullptr);
    CHECK(api->slot_exists != nullptr);
    CHECK(api->slot_hero_index != nullptr);
    CHECK(api->hero_level != nullptr);
    CHECK(api->hero_class != nullptr);
    CHECK(api->load_data != nullptr);
    CHECK(api->hub_key != nullptr);
    CHECK(api->map_id != nullptr);
    CHECK(api->current_slot != nullptr);
    CHECK(api->is_ok != nullptr);
    CHECK(api->slot_times != nullptr);

    // owner 身份：真实注册 + save_route 授权（bind 的授权面在宿主侧）。
    CHECK(qol::host::owner_register(&g_owner_identity));
    CHECK(qol::host::owner_bind_save_route(&g_owner_identity));
    CHECK(qol::host::owner_bind_slot_operation(&g_owner_identity));
    uint64_t generation = 0;
    CHECK(qol::contracts::succeeded(
        qol::host::owner_identity_api().query(&g_owner_identity, &g_owner_token, &generation)));

    QolSavePortReadApi save_read{};
    save_read.slot_state = &save_slot_state;
    save_read.slot_exists = &save_slot_exists;
    save_read.load_data = &save_load_data;
    save_read.slot_times = &save_slot_times;
    save_read.is_ok = &save_is_ok;
    save_read.current_slot = &save_current_slot;
    const QolSavePort save_port{kQolPortSaveVersion, save_read};
    const QolSaveWritePort save_write_port{kQolPortSaveWriteVersion, {&save_write}};
    const qol::contracts::QolSaveTransactionPort save_tx_port{
        {sizeof(qol::contracts::QolSaveTransactionPort),
         qol::contracts::kQolPortSaveTransactionVersion.major,
         qol::contracts::kQolPortSaveTransactionVersion.minor},
        nullptr, &adapter_read_state, &adapter_bind_backup, &adapter_call_save, nullptr,
        &adapter_read_evidence, nullptr};
    const void* ports[] = {&save_port, &save_write_port, &save_tx_port};
    QolHostSdk sdk{};
    sdk.abi = {sizeof(QolHostSdk), kHostSdkMajor, kHostSdkMinor};
    sdk.scheduler = {&scheduler_add, &scheduler_remove};
    sdk.commands.post_typed = &post_typed;
    sdk.ticket_result.register_typed_result_handler = &register_result;
    sdk.ticket_result.unregister_typed_result_handler = &unregister_result;
    sdk.ticket_result.current_attempt = &current_attempt;
    sdk.ticket_result.defer_current_result = &defer_result;
    // 完整 ABI 尾部的最小 stub：install 只验证可装配性；行为面由 save_transition/coordinator
    // 专属测试覆盖。
    const QolOwnerStoreApi owner_store{
        {sizeof(QolOwnerStoreApi), 1, 0}, &stub_ok_result, &stub_ok_result, &stub_read,
        &stub_write, &stub_remove_section, &stub_replace_sections, &stub_inspect,
        &stub_preflight, &stub_reserve, &stub_release, &stub_write_reserved,
        &stub_remove_reserved, &stub_replace_reserved, &stub_set_referenced,
        &stub_reserve_in_operation, &stub_ensure_in_operation, &stub_reset_in_operation};
    static const qol::contracts::QolSlotOperationApi kOperation{
        {sizeof(qol::contracts::QolSlotOperationApi), 1, 0}, nullptr, &stub_acquire, &stub_set_ref,
        &stub_refresh, &stub_release_lease, nullptr, nullptr, nullptr};
    sdk.owner_verify_token = &verify_owner;
    sdk.owner_store = &owner_store;
    sdk.slot_operation = &kOperation;
    sdk.save_route = &qol::host::save_route::save_route_api();
    sdk.event_state = &kEventStateStub;
    QolGameHost game{};
    game.thread.is_main_thread = &is_main_thread;
    PluginContext context{};
    context.struct_size = sizeof(PluginContext);
    context.sdk_major = kHostSdkMajor;
    context.sdk_minor = kHostSdkMinor;
    context.sdk = &sdk;
    context.ports = ports;
    context.port_count = 3;
    context.game = &game;
    context.owner_token = g_owner_token;
    qol::features::g_test_core_save_owner = g_owner_token;
    g_fail_logic_scheduler = true;
    CHECK(descriptor.install(context) != 0);
    CHECK(g_result_handler == nullptr);  // R4：LogicPre 缺失时完整回滚 install。
    g_fail_logic_scheduler = false;
    CHECK(descriptor.install(context) == 0);
    CHECK(g_result_handler != nullptr);
    uint64_t creation_time_ms = 0;
    uint64_t save_time_ms = 0;
    CHECK(api->slot_times(1, &creation_time_ms, &save_time_ms).ok == kQolOk);
    CHECK(creation_time_ms == 1234567890123ULL && save_time_ms == 2345678901234ULL);
    descriptor.on_enabled(context);

    // F6: LogicPre advances timeout only; kResume confirmation is the serial play gate
    // (ProcessMapChange SetState(0)), RenderPre 只保留观测与诊断，不再确认读档。
    const auto find_task = [](int32_t point) -> const ScheduledTask* {
        for (const auto& task : g_scheduled_tasks)
            if (task.point == point) return &task;
        return nullptr;
    };
    const ScheduledTask* logic_task = find_task(kQolRuntimeFramePointLogicPre);
    const ScheduledTask* render_task = find_task(kQolRuntimeFramePointRenderPre);
    CHECK(logic_task != nullptr && logic_task->handler != nullptr);
    CHECK(render_task != nullptr && render_task->handler != nullptr);
    const auto& transition_hooks = qol_runtime_hooks();
    uint64_t frame_transition = 0;
    CHECK(transition_hooks.save_transition_begin_thunk != nullptr &&
          transition_hooks.save_transition_begin_thunk(0, 1, &frame_transition));
    CHECK(!g_event_ready);
    CHECK(logic_task->handler(1, logic_task->ctx) != 0);
    CHECK(!g_event_ready);  // LogicPre cannot publish ready.
    g_adapter_world_ready = 1;
    CHECK(render_task->handler(2, render_task->ctx) != 0);
    CHECK(!g_event_ready);  // RenderPre 不再确认 kResume（同帧串行门接管）。
    qol::features::core_save::TransitionResult still_pending{};
    CHECK(qol::features::core_save::save_transition_query(frame_transition, &still_pending).ok ==
          kQolOk);
    CHECK(still_pending.state == qol::features::core_save::TransitionResultState::kInProgress);
    // ---- save-serial-confirm（插件面）：pending_info / 确认门 / SetState(0) 先后 ----
    {
        uint64_t pending_token = 0;
        int32_t pending_slot = -1;
        uint32_t pending_kind = 99;
        CHECK(transition_hooks.save_pending_info != nullptr);
        CHECK(transition_hooks.save_pending_info(&pending_token, &pending_slot, &pending_kind));
        CHECK(pending_token == frame_transition && pending_slot == 1 && pending_kind == 0);
        g_adapter_world_ready = 0;
        // 确认门：无读档成功候选 → Failed（原版 SetState(0) 继续，外层同帧收敛）。
        CHECK(transition_hooks.save_try_confirm_on_play_entry() ==
              qol::contracts::kQolPlayConfirmFailed);
        CHECK(qol::features::core_save::save_transition_cancel(frame_transition).ok == kQolOk);
        // 无 pending：门 Idle；pending_info false。
        CHECK(transition_hooks.save_pending_info(&pending_token, &pending_slot, &pending_kind) ==
              false);
        CHECK(transition_hooks.save_try_confirm_on_play_entry() ==
              qol::contracts::kQolPlayConfirmIdle);
    }
    // ---- MAP_Load 调用点 call patch：候选在原版地图加载返回后建立，+0x198 门同帧确认
    //（原版 SetState(0) 先完整返回，再 confirm）----
    // 生产常态（无 file attempt）：读档链不 entry-hook，save_map_load_for_test 模拟
    // SAVE_Load+0x74 调用点：候选由 pending 的 id/target_slot 直接建立。
    {
        g_setstate0_called = false;
        g_hook_seq = 0;
        g_confirm_seq = 0;
        g_setstate0_seq = 0;
        uint64_t direct_token = 0;
        CHECK(transition_hooks.save_transition_begin_thunk(0, 1, &direct_token) &&
              direct_token != 0);
        // 不记录 file attempt（save_load_file_*_for_test 不调用）：调用点直接建候选。
        qol::features::core_save::save_map_load_for_test(0, 1);
        CHECK(qol::features::core_save::save_load_candidate_exists_for_test());
        const auto play_gate_direct = reinterpret_cast<void (*)()>(
            qol::features::core_save::plugin_descriptor().resources[6].handler);
        play_gate_direct();
        CHECK(g_setstate0_called);
        qol::features::core_save::TransitionResult settled{};
        CHECK(qol::features::core_save::save_transition_query(direct_token, &settled).ok == kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kReady);
        CHECK(g_event_ready);  // 无 file attempt 的生产路径同帧确认 ready。
    }
    // file attempt 兼容分支：候选链路经过 SAVE_LoadFile 两相标记（transition API 测试缝）
    // 与 MAP_Load 调用点（候选）。
    {
        g_setstate0_called = false;
        g_hook_seq = 0;
        g_confirm_seq = 0;
        g_setstate0_seq = 0;
        g_session_ready_during_setstate = false;
        g_session_queried_during_setstate = false;
        uint64_t gate_token = 0;
        CHECK(transition_hooks.save_transition_begin_thunk(0, 1, &gate_token) && gate_token != 0);
        // 兼容链：LoadFile 入口标记 → 返回 1 → MAP_Load 调用点建立候选。
        qol::features::core_save::save_load_file_begin_for_test();
        qol::features::core_save::save_load_file_result_for_test(1);
        qol::features::core_save::save_map_load_for_test(0, 1);
        CHECK(qol::features::core_save::save_load_candidate_exists_for_test());
        const auto play_gate = reinterpret_cast<void (*)()>(
            qol::features::core_save::plugin_descriptor().resources[6].handler);
        play_gate();
        CHECK(g_setstate0_called);
        CHECK(g_setstate0_seq != 0 && g_setstate0_seq < g_confirm_seq);  // 原版 SetState(0) 先完整返回，再 confirm。
        CHECK(g_session_queried_during_setstate);
        CHECK(!g_session_ready_during_setstate);  // SetState 执行期间 sidecar 尚未 ready（confirm 在其后）。
        qol::features::core_save::TransitionResult settled{};
        CHECK(qol::features::core_save::save_transition_query(gate_token, &settled).ok == kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kReady);
        CHECK(g_event_ready);  // 同帧确认发布 ready。
        // 无 pending（普通切图语境）：MAP_Load 调用点透传不建候选；settle 无 pending 不
        // 取消，上一转换的 ready 不被扰动。
        CHECK(qol::features::core_save::save_map_load_for_test(0, 1) == nullptr);
        CHECK(!qol::features::core_save::save_load_candidate_exists_for_test());
        qol::features::core_save::save_map_change_begin_for_test();
        qol::features::core_save::save_map_change_settle_for_test();
        CHECK(g_event_ready);
        // 对象缺失（宿主 thunk 随派发携带 class_index=0）：门拒绝、pending 保留；
        // 外层 wrapper 按真实时序（entry → 门 → settle）收敛取消。
        uint64_t missing_token = 0;
        CHECK(transition_hooks.save_transition_begin_thunk(0, 1, &missing_token) &&
              missing_token != 0);
        qol::features::core_save::save_load_file_begin_for_test();
        qol::features::core_save::save_load_file_result_for_test(1);
        CHECK(qol::features::core_save::save_load_characters_candidate_for_test());
        g_gate_objects_valid = false;
        CHECK(transition_hooks.save_try_confirm_on_play_entry() ==
              qol::contracts::kQolPlayConfirmFailed);
        qol::features::core_save::save_transition_query(missing_token, &settled);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kInProgress);
        qol::features::core_save::save_map_change_begin_for_test();  // 外层 entry 快照。
        CHECK(transition_hooks.save_try_confirm_on_play_entry() ==
              qol::contracts::kQolPlayConfirmFailed);  // 门（+0x198 wrapper 内）再拒绝。
        g_gate_objects_valid = true;
        qol::features::core_save::save_map_change_settle_for_test();  // 外层返回：同帧 cancel。
        CHECK(qol::features::core_save::save_transition_query(missing_token, &settled).ok ==
              kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kCancelled);
        CHECK(!g_event_ready);
        // LoadFile 返回 0（已知失败，普通返回）→ 紧随 settle 同帧 cancel，门不确认。
        uint64_t file_failed_token = 0;
        CHECK(transition_hooks.save_transition_begin_thunk(0, 1, &file_failed_token) &&
              file_failed_token != 0);
        qol::features::core_save::save_load_file_begin_for_test();
        qol::features::core_save::save_load_file_result_for_test(0);
        qol::features::core_save::save_transition_query(file_failed_token, &settled);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kInProgress);
        qol::features::core_save::save_map_change_begin_for_test();
        qol::features::core_save::save_map_change_settle_for_test();
        CHECK(qol::features::core_save::save_transition_query(file_failed_token, &settled).ok ==
              kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kCancelled);
        CHECK(!g_event_ready);
        // LoadFile 成功但 CharacterAll 未调用 → 候选缺失 → 门 Failed → settle 同帧 cancel。
        uint64_t no_characters_token = 0;
        CHECK(transition_hooks.save_transition_begin_thunk(0, 1, &no_characters_token) &&
              no_characters_token != 0);
        qol::features::core_save::save_load_file_begin_for_test();
        qol::features::core_save::save_load_file_result_for_test(1);
        qol::features::core_save::save_map_change_begin_for_test();
        CHECK(transition_hooks.save_try_confirm_on_play_entry() ==
              qol::contracts::kQolPlayConfirmFailed);  // 候选缺失：门拒绝。
        qol::features::core_save::save_map_change_settle_for_test();
        CHECK(qol::features::core_save::save_transition_query(no_characters_token, &settled).ok ==
              kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kCancelled);
        // 未过门的 invocation（entry → settle，无门；file 已加载未失败）：不 cancel。
        uint64_t unconfirmed_token = 0;
        CHECK(transition_hooks.save_transition_begin_thunk(0, 1, &unconfirmed_token) &&
              unconfirmed_token != 0);
        qol::features::core_save::save_load_file_begin_for_test();
        qol::features::core_save::save_load_file_result_for_test(1);
        CHECK(qol::features::core_save::save_load_characters_candidate_for_test());
        qol::features::core_save::save_map_change_begin_for_test();
        qol::features::core_save::save_map_change_settle_for_test();
        CHECK(qol::features::core_save::save_transition_query(unconfirmed_token, &settled).ok ==
              kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kInProgress);
        CHECK(qol::features::core_save::save_transition_cancel(unconfirmed_token).ok == kQolOk);
        // 无 pending：file 两相标记 no-op、characters 候选拒绝、settle 无取消。
        qol::features::core_save::save_load_file_begin_for_test();
        qol::features::core_save::save_load_file_result_for_test(0);
        CHECK(!qol::features::core_save::save_load_characters_candidate_for_test());
        qol::features::core_save::save_map_change_begin_for_test();
        qol::features::core_save::save_map_change_settle_for_test();
        CHECK(!g_event_ready);
        // ---- catch-up：cancel 后 session 非 ready、屏障已设；离开世界解除屏障后，
        // 世界就绪的 RenderPre 同帧 begin + confirm 补加载。----
        g_adapter_world_ready = 0;
        CHECK(render_task->handler(20, render_task->ctx) != 0);  // 离开世界：屏障解除。
        g_adapter_world_ready = 1;
        CHECK(render_task->handler(21, render_task->ctx) != 0);
        CHECK(g_event_ready);  // catch-up 同帧确认（session 回 ready）。
        // 已确认的 invocation：wrapper（entry → backup → settle）返回无取消。
        const auto map_change = reinterpret_cast<void (*)()>(
            qol::features::core_save::plugin_descriptor().resources[5].handler);
        uint64_t done_token = 0;
        CHECK(transition_hooks.save_transition_begin_thunk(0, 1, &done_token) && done_token != 0);
        qol::features::core_save::save_load_file_begin_for_test();
        qol::features::core_save::save_load_file_result_for_test(1);
        CHECK(qol::features::core_save::save_load_characters_candidate_for_test());
        play_gate();
        CHECK(qol::features::core_save::save_transition_query(done_token, &settled).ok == kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kReady);
        map_change();
        CHECK(qol::features::core_save::save_transition_query(done_token, &settled).ok == kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kReady);
    }
    g_adapter_world_ready = 0;
    g_hook_seq = 0;
    g_confirm_seq = 0;
    g_setstate0_seq = 0;

    char output[4096]{};
    uint32_t output_size = 0;
    CHECK(dispatch(0, "/api/system/save", "{}", output, sizeof(output),
                   &output_size).code == kQolOk);
    CHECK(std::string(output, output_size) == "{\"ok\":true,\"ticket\":1}");
    // P3c：kSave 走唯一联合协调器结算。session 未就绪（无 ready session）时事务不发起，
    // 票据失败终态携带错误体——不再回落到旧 module_save 参与者序（已退役）。
    const TestSaveWritePayload save_payload{kQolSaveWriteSave, -1, -1};
    if (g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&save_payload),
                         sizeof(save_payload), output, sizeof(output), &output_size)) {
        std::printf("DBG handler returned true body=[%s]\n",
                    std::string(output, output_size).c_str());
    }
    CHECK(!g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&save_payload),
                            sizeof(save_payload), output, sizeof(output), &output_size));
    CHECK(std::string(output, output_size).find("{\"ok\":false") == 0);

    const auto begin_http_transition = [&](uint32_t route, const char* path, const char* body) {
        CHECK(dispatch(route, path, body, output, sizeof(output), &output_size).code == kQolOk);
        const TestSaveWritePayload payload = g_posted_payload;
        CHECK(payload.request_sequence != 0);
        g_attempt = 0;
        const int deferred_before = g_deferred;
        CHECK(g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&payload),
                               sizeof(payload), output, sizeof(output), &output_size));
        CHECK(g_deferred == deferred_before + 1);
        CHECK(g_last_transition_token != 0);
        return payload;
    };
    // R3a: only the bound token reaching ready on its requested slot completes the ticket.
    const auto matching_payload = begin_http_transition(
        1, "/api/system/enter_slot", "{\"slot\":2}");
    const uint64_t matching_token = g_last_transition_token;
    CHECK(qol::features::core_save::save_transition_confirm(matching_token, 2).ok == kQolOk);
    g_attempt = 1;
    CHECK(g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&matching_payload),
                           sizeof(matching_payload), output, sizeof(output), &output_size));
    CHECK(std::string(output, output_size) == "{\"ok\":true,\"slot\":2,\"entered\":true}");

    // R3b: another completed transition cannot complete a ticket bound to a cancelled token.
    const auto cancelled_payload = begin_http_transition(
        1, "/api/system/enter_slot", "{\"slot\":2}");
    const uint64_t cancelled_token = g_last_transition_token;
    g_attempt = 1;
    const int pending_deferred_before = g_deferred;
    CHECK(g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&cancelled_payload),
                           sizeof(cancelled_payload), output, sizeof(output), &output_size));
    CHECK(g_deferred == pending_deferred_before + 1); // token 仍在进行时票据继续 pending。
    CHECK(qol::features::core_save::save_transition_cancel(cancelled_token).ok == kQolOk);
    uint64_t unrelated_token = 0;
    CHECK(qol::features::core_save::save_transition_begin(
              static_cast<uint32_t>(qol::features::core_save::TransitionKind::kResume), 0,
              &unrelated_token).ok == kQolOk);
    CHECK(qol::features::core_save::save_transition_confirm(unrelated_token, 0).ok == kQolOk);
    g_attempt = 2;
    CHECK(!g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&cancelled_payload),
                            sizeof(cancelled_payload), output, sizeof(output), &output_size));
    CHECK(std::string(output, output_size) ==
          "{\"ok\":false,\"error\":\"slot transition not confirmed\"}");

    // F2: retain unpolled terminal contexts only up to the private bounded window.
    TestSaveWritePayload oldest_payload{};
    for (int i = 0; i < 20; ++i) {
        const int slot = i % 3;
        char body[64]{};
        std::snprintf(body, sizeof(body), "{\"slot\":%d}", slot);
        CHECK(dispatch(1, "/api/system/enter_slot", body, output, sizeof(output),
                       &output_size).code == kQolOk);
        const TestSaveWritePayload ticket_payload = g_posted_payload;
        if (i == 0) oldest_payload = ticket_payload;
        g_attempt = 0;
        CHECK(g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&ticket_payload),
                               sizeof(ticket_payload), output, sizeof(output), &output_size));
        CHECK(qol::features::core_save::save_transition_confirm(g_last_transition_token, slot).ok ==
              kQolOk);
        CHECK(qol::features::core_save::transition_ticket_context_count_for_test() <= 16);
    }
    g_attempt = 1;
    CHECK(!g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&oldest_payload),
                            sizeof(oldest_payload), output, sizeof(output), &output_size));
    CHECK(std::string(output, output_size) ==
          "{\"ok\":false,\"error\":\"slot transition not confirmed\"}");

    // R3c: slot identity is checked against the ticket's transition token.
    const auto mismatched_payload = begin_http_transition(
        2, "/api/system/create_slot", "{\"slot\":1,\"class_idx\":1}");
    const uint64_t mismatched_token = g_last_transition_token;
    CHECK(qol::features::core_save::save_transition_confirm(mismatched_token, 1).ok == kQolOk);
    auto wrong_slot_payload = mismatched_payload;
    wrong_slot_payload.slot = 2;
    g_attempt = 1;
    CHECK(!g_result_handler(nullptr, reinterpret_cast<const uint8_t*>(&wrong_slot_payload),
                            sizeof(wrong_slot_payload), output, sizeof(output), &output_size));
    CHECK(std::string(output, output_size) ==
          "{\"ok\":false,\"error\":\"slot transition not confirmed\"}");

    CHECK(dispatch(1, "/api/system/enter_slot", "{\"slot\":3}",
                   output, sizeof(output), &output_size).code == kQolErrInvalidArgument);
    CHECK(std::string(output, output_size) ==
          "{\"ok\":false,\"error\":\"slot required (0-2)\"}");
    CHECK(dispatch(2, "/api/system/create_slot", "{\"slot\":1}", output, sizeof(output),
                   &output_size).code == kQolErrInvalidArgument);
    CHECK(std::string(output, output_size) ==
          "{\"ok\":false,\"error\":\"class_idx required (0-5)\"}");
    // ---- P3c：SAVE_Save 入口 wrapper（经 descriptor 资源 handler）----
    // 激活 provider（on_enabled → slot_data available）；无 session、无读档转换时
    // wrapper fail-closed 返回 0（invoked=0，不执行原版）。
    {
        const auto save_save = reinterpret_cast<int (*)()>(
            qol::features::core_save::plugin_descriptor().resources[0].handler);
        CHECK(save_save() == 0);  // session 非 ready 且无旁路凭据。
        // begin thunk（host 缝的真实现经 save_route 派发）：成功取得 lease 后取消，
        // 确认序前 maintenance 探针保持 Blocked。
        const auto& hooks = qol_runtime_hooks();
        if (hooks.save_transition_begin_thunk != nullptr && sdk.event_state != nullptr) {
            uint64_t transition = 0;
            CHECK(hooks.save_transition_begin_thunk(0, 1, &transition) && transition != 0);
            CHECK(qol::features::core_save::save_transition_cancel(transition).ok == kQolOk);
            CHECK(!g_event_ready);  // 确认序未完成：事件状态保持未就绪。
        }
        // native_call（kSave）：经真 save_route 派发回 core.save，session 未 ready 时
        // 事务失败（kFailed，不调用原版）。
        qol::contracts::QolSaveNativeCall call{};
        call.size = sizeof(call);
        call.kind = static_cast<uint32_t>(qol::contracts::QolSaveCallKind::kSave);
        call.target_slot = 1;
        call.origin = static_cast<uint32_t>(qol::contracts::QolSaveOrigin::kOrdinary);
        qol::contracts::QolSaveDomainStatus status{};
        status.size = sizeof(status);
        const QolResult routed = qol::host::save_route::dispatch_native_call(
            g_owner_token, &call, &status);
        CHECK(routed.code == kQolErrBlocked);
        CHECK(status.original.invoked == 0);
        qol::features::core_save::plugin_descriptor().on_disabled(context);
    }

    // F7: confirm 永久失败 → 超时 cancel → 后续 begin 可成功。
    // 确认窗口只开一次（elapsed 不被每帧重置），ensure 持续失败时计时器持续推进，
    // 600 帧后超时 cancel 收敛 pending；同槽 catch-up 被封锁不再自动 begin，
    // 显式读档 begin（经 save_route 全路径）恢复可用并解除封锁。
    {
        descriptor.on_enabled(context);
        g_adapter_world_ready = 0;
        const auto& hooks = qol_runtime_hooks();
        uint64_t hang_token = 0;
        CHECK(hooks.save_transition_begin_thunk(0, 1, &hang_token) && hang_token != 0);
        g_fail_ensure_in_operation = true;
        g_adapter_world_ready = 1;
        // 首次 RenderPre：打开确认窗口并尝试 confirm（ensure 失败），窗口只开一次。
        CHECK(render_task->handler(10, render_task->ctx) != 0);
        qol::features::core_save::TransitionResult in_flight{};
        CHECK(qol::features::core_save::save_transition_query(hang_token, &in_flight).ok == kQolOk);
        CHECK(in_flight.state == qol::features::core_save::TransitionResultState::kInProgress);
        // LogicPre 推进确认期限：600 帧后超时 cancel。
        for (uint64_t f = 11; f <= 700; ++f)
            CHECK(logic_task->handler(static_cast<int64_t>(f), logic_task->ctx) != 0);
        qol::features::core_save::TransitionResult settled{};
        CHECK(qol::features::core_save::save_transition_query(hang_token, &settled).ok == kQolOk);
        CHECK(settled.state == qol::features::core_save::TransitionResultState::kCancelled);
        CHECK(!g_event_ready);
        // 超时收敛后同槽 catch-up 不再自动 begin（封锁生效，无新 pending 抖动）。
        CHECK(render_task->handler(701, render_task->ctx) != 0);
        uint64_t orphan_token = 0;
        int32_t orphan_target = -1;
        CHECK(!qol::features::core_save::save_transition_pending_observation(&orphan_token,
                                                                            &orphan_target));
        // 显式读档 begin 恢复可用，同时解除补加载封锁。
        uint64_t next_token = 0;
        CHECK(hooks.save_transition_begin_thunk(0, 1, &next_token) && next_token != 0);
        CHECK(qol::features::core_save::save_transition_cancel(next_token).ok == kQolOk);
        g_fail_ensure_in_operation = false;
        g_adapter_world_ready = 0;
        descriptor.on_disabled(context);
    }

    // 新档 SAVE_Save 内联确认：RenderPre 暂停（菜单/教程战斗）时，保存入口必须
    // 同步补一次 kBeginNew confirm，否则 pending 永远不收敛、save 被 bypass 拒绝。
    {
        descriptor.on_enabled(context);
        g_adapter_world_ready = 1;
        const auto& hooks = qol_runtime_hooks();
        uint64_t new_token = 0;
        CHECK(hooks.save_transition_begin_thunk(1, 1, &new_token) && new_token != 0);
        qol::features::core_save::TransitionResult before{};
        CHECK(qol::features::core_save::save_transition_query(new_token, &before).ok == kQolOk);
        CHECK(before.state == qol::features::core_save::TransitionResultState::kInProgress);
        const auto save_save = reinterpret_cast<int (*)()>(
            qol::features::core_save::plugin_descriptor().resources[0].handler);
        // 不跑 render_task：模拟 RenderPre 暂停；save 入口内联确认后仍因 fake
        // adapter 未绑定原版而返回 0。
        CHECK(save_save() == 0);
        qol::features::core_save::TransitionResult after{};
        CHECK(qol::features::core_save::save_transition_query(new_token, &after).ok == kQolOk);
        CHECK(after.state == qol::features::core_save::TransitionResultState::kReady);
        QolSlotSession confirmed_session{-1, 0, 0};
        CHECK(succeeded(qol::features::core_save::slot_data_api().session(&confirmed_session)));
        CHECK(confirmed_session.state ==
              static_cast<uint32_t>(QolSlotSessionState::kReady));
        g_adapter_world_ready = 0;
        descriptor.on_disabled(context);
    }

    descriptor.deactivate(context);
    CHECK(g_result_handler == nullptr);
    qol::host::owner_identity_reset_for_test();
    qol::host::save_route::reset_for_test();
    CHECK(g_fail == 0);
    std::printf("save_facts_plugin: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
