#include "stack.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>

#include "../../../contracts/ui.h"
#include "../ui_components.h"
#include "contracts/log_domain.h"
#include "host.h"

namespace qol::features::core_ui {
namespace {

const contracts::QolHostSdk* g_sdk = nullptr;
const contracts::QolHostSdk* g_pending_sdk = nullptr;
std::unique_ptr<PopupHost> g_popup_host;
const char* g_stack[kPanelStackDepth] = {};
const contracts::PanelProviderSpec* g_stack_providers[kPanelStackDepth] = {};
int g_depth = 0;
uint64_t g_pump_task = 0;
uint64_t g_panel_snapshot_sequence = 0;
bool g_unbind_pending = false;
bool g_unbind_host_deactivate_started = false;
bool g_back_requested = false;
// 组件回调内请求的面板打开：延迟到帧安全点执行（回调内创建组件会被拒绝）。
const char* g_open_requested = nullptr;
// 可重试 open 的首次阻塞日志去重：同一请求持续阻塞时不逐帧刷屏。
bool g_open_retry_logged = false;
// 意图序号：同一帧内 open/back/close 的先后由序号决定，后到者胜；close 不再吞掉
// 更晚的 open。
uint64_t g_intent_seq = 0;
uint64_t g_open_seq = 0;
uint64_t g_back_seq = 0;
uint64_t next_intent_seq() { return ++g_intent_seq; }

// 面板栈状态变化日志（等级与正文遵循 docs/reference/logging-standards.md）。
void log_stack_event(int32_t level, const char* format, ...) {
    if (g_sdk == nullptr || g_sdk->log.write == nullptr) return;
    char message[128]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    (void)g_sdk->log.write(level, static_cast<int32_t>(QolDomain::kUi),
                           "core.custom_ui/panels/stack", message,
                           static_cast<uint32_t>(std::strlen(message)));
}

void remove_pump_task() {
    if (g_pump_task != 0 && g_sdk != nullptr && g_sdk->scheduler.remove != nullptr) {
        (void)g_sdk->scheduler.remove(g_pump_task);
    }
    g_pump_task = 0;
}

// 帧泵注册统一入口：scheduler.add 失败不静默（W 级日志），g_pump_task 保持 0，
// 供 ui_panels_bind_sdk 在同一宿主上重试；已有任务时不重加。
void register_pump_task(const contracts::QolHostSdk* sdk) {
    if (sdk == nullptr || sdk->scheduler.add == nullptr || g_pump_task != 0) return;
    uint64_t task = 0;
    if (!contracts::succeeded(sdk->scheduler.add(1, &ui_panels_frame_pump, nullptr, 1, 0, &task))) {
        log_stack_event(2, "pump register failed");
        g_pump_task = 0;
        return;
    }
    g_pump_task = task;
}

const contracts::PanelProviderSpec* provider_of(const char* panel_id) {
    if (g_sdk == nullptr || g_sdk->panels.find == nullptr) return nullptr;
    const contracts::PanelProviderSpec* provider = nullptr;
    if (!contracts::succeeded(g_sdk->panels.find(panel_id, &provider))) return nullptr;
    return provider;
}

const contracts::PanelProviderSpec* provider_at(int index) {
    if (index < 0 || index >= g_depth) return nullptr;
    if (g_stack_providers[index] != nullptr) return g_stack_providers[index];
    return provider_of(g_stack[index]);
}

// 真实主线程判定：以 host UI 适配表为准，取代编译期常量，避免绕过 adapter 的 pthread 门。
// 适配表未提供该字段（旧宿主/测试桩）时回退为调用方保证。
bool main_thread_now() {
    if (g_sdk == nullptr || g_sdk->ui == nullptr || g_sdk->ui->is_main_thread == nullptr) return true;
    return g_sdk->ui->is_main_thread() != 0;
}

bool active_of(const char* panel_id) {
    const contracts::PanelProviderSpec* provider = provider_of(panel_id);
    return provider != nullptr && provider->active != nullptr && provider->active();
}

int stack_index_of(const char* panel_id) {
    for (int i = 0; i < g_depth; ++i) {
        if (std::strcmp(g_stack[i], panel_id) == 0) return i;
    }
    return -1;
}

void publish_stack_snapshot() {
    if (g_depth < 0 || g_depth > kPanelStackDepth) return;
    char copied_ids[kPanelStackDepth][contracts::kUiStateMaxPanelIdBytes]{};
    const char* panel_ids[kPanelStackDepth]{};
    for (int i = 0; i < g_depth; ++i) {
        if (g_stack[i] == nullptr ||
            std::strlen(g_stack[i]) >= contracts::kUiStateMaxPanelIdBytes) return;
        std::snprintf(copied_ids[i], sizeof(copied_ids[i]), "%s", g_stack[i]);
        panel_ids[i] = copied_ids[i];
    }
    const uint64_t sequence = ++g_panel_snapshot_sequence;
    if (g_sdk == nullptr || g_sdk->capabilities.require == nullptr) return;
    const void* iface = nullptr;
    if (!contracts::succeeded(g_sdk->capabilities.require(
            contracts::kUiStateCapabilityId,
            {contracts::kUiStateVersionMajor, contracts::kUiStateVersionMinor}, &iface)) ||
        iface == nullptr) return;
    const auto* api = static_cast<const contracts::UiStateApi*>(iface);
    if (api->publish_custom_panels == nullptr) return;
    const contracts::UiCustomPanelsSnapshot snapshot{
        sequence, static_cast<uint32_t>(g_depth), g_depth > 0 ? panel_ids : nullptr};
    (void)api->publish_custom_panels(&snapshot);
}

bool push(const contracts::PanelProviderSpec* provider) {
    if (provider == nullptr || provider->panel_id == nullptr) return false;
    if (g_depth >= kPanelStackDepth) return false;
    g_stack[g_depth] = provider->panel_id;
    g_stack_providers[g_depth] = provider;
    ++g_depth;
    publish_stack_snapshot();
    return true;
}

void drop_top() {
    if (g_depth > 0) {
        --g_depth;
        g_stack[g_depth] = nullptr;
        g_stack_providers[g_depth] = nullptr;
        publish_stack_snapshot();
    }
}

// 关闭栈顶：provider.close 只销毁内容；native pop 由 PopupHost 以命令队列发出，
// 不在这里等待 restore。逻辑栈立即回落，ui.state 反映真实可见状态。
bool close_top() {
    if (g_depth == 0) return false;
    const contracts::PanelProviderSpec* provider = provider_at(g_depth - 1);
    if (provider == nullptr || provider->close == nullptr) return false;
    if (g_popup_host != nullptr && g_popup_host->owns_callbacks(*provider)) {
        (void)g_popup_host->close(provider->panel_id, main_thread_now());
    } else {
        provider->close();
    }
    drop_top();
    return true;
}

// provider 可能自行关闭（游戏内返回键）：只丢记录，不再补 close。
void prune_inactive_top() {
    while (g_depth > 0) {
        const contracts::PanelProviderSpec* provider = provider_at(g_depth - 1);
        if (provider == nullptr) break;
        const bool opening = g_popup_host != nullptr && provider->panel_id != nullptr &&
                             g_popup_host->is_opening(provider->panel_id);
        if (opening || provider->active == nullptr || provider->active()) break;
        drop_top();
    }
}

bool drain_stack_for_unbind() {
    while (g_depth > 0) {
        if (!close_top()) return false;
    }
    if (g_popup_host != nullptr && !g_unbind_host_deactivate_started) {
        g_popup_host->deactivate(main_thread_now());
        g_unbind_host_deactivate_started = true;
    }
    // pop/restore 由后续帧泵推进；解绑本身不再等待 close 收敛。
    return true;
}

void initialize_sdk(const contracts::QolHostSdk* sdk) {
    g_sdk = sdk;
    g_unbind_pending = false;
    g_unbind_host_deactivate_started = false;
    g_pending_sdk = nullptr;
    if (sdk == nullptr) return;
    // 使用 INAPP_GOODS 死条目，不再占用 INAPP_GEMSHOP（C18Q 等变体可能重新启用该商店页）。
    g_popup_host = std::make_unique<PopupHost>("F_PANEL_UNK2_ENTER", sdk);
    register_pump_task(sdk);
    publish_stack_snapshot();
}

void finish_unbind() {
    const contracts::QolHostSdk* next_sdk = g_pending_sdk;
    remove_pump_task();
    g_popup_host.reset();
    g_sdk = nullptr;
    g_open_requested = nullptr;
    g_back_requested = false;
    g_open_retry_logged = false;
    initialize_sdk(next_sdk);
}

// probe 之后的实际打开逻辑，行为与日志与原 ui_panels_open_ex 完全一致。
// 帧泵复用本函数：帧泵运行在逻辑帧安全点，probe 只用于拦截组件回调栈内的直接调用，
// 在安全点再次被陈旧 depth 拒绝会形成永久排队。
struct OpenDirectOutcome {
    contracts::PanelOpenResult result;
    bool retryable;
};

OpenDirectOutcome open_direct_ex(const char* panel_id) {
    const contracts::PanelProviderSpec* provider = provider_of(panel_id);
    if (provider == nullptr || provider->open == nullptr)
        return {contracts::PanelOpenResult::kRejected, false};
    prune_inactive_top();
    const int existing_index = stack_index_of(panel_id);
    if (existing_index >= 0 && g_stack_providers[existing_index] != provider) {
        while (g_depth > existing_index) {
            if (!close_top()) return {contracts::PanelOpenResult::kRejected, false};
        }
    }
    if (g_depth > 0 && std::strcmp(g_stack[g_depth - 1], panel_id) == 0 &&
        g_stack_providers[g_depth - 1] == provider) {
        return {contracts::PanelOpenResult::kOpened, false};  // 已在栈顶且 active（prune 已保证）
    }
    if (provider->active != nullptr && provider->active()) {
        return {push(provider) ? contracts::PanelOpenResult::kOpened
                               : contracts::PanelOpenResult::kRejected, false};
    }
    if (g_depth >= kPanelStackDepth && !close_top())
        return {contracts::PanelOpenResult::kRejected, false};
    if (g_popup_host != nullptr && g_popup_host->owns_callbacks(*provider)) {
        const PopupHost::OpenOutcome outcome =
            g_popup_host->open_ex(*provider, main_thread_now());
        if (outcome == PopupHost::OpenOutcome::kRetryable)
            return {contracts::PanelOpenResult::kRejected, true};
        if (outcome == PopupHost::OpenOutcome::kFailed)
            return {contracts::PanelOpenResult::kRejected, false};
    } else if (!provider->open()) {
        return {contracts::PanelOpenResult::kRejected, false};
    }
    if (!push(provider)) return {contracts::PanelOpenResult::kRejected, false};
    const bool active = provider->active != nullptr && provider->active();
    return {active ? contracts::PanelOpenResult::kOpened
                   : contracts::PanelOpenResult::kQueued, false};
}

contracts::PanelOpenResult open_direct(const char* panel_id) {
    return open_direct_ex(panel_id).result;
}

}  // namespace

void ui_panels_bind_sdk(const contracts::QolHostSdk* sdk) {
    if (g_unbind_pending) {
        g_pending_sdk = sdk;
        return;
    }
    if (g_sdk == nullptr) {
        initialize_sdk(sdk);
        return;
    }
    if (g_sdk == sdk) {
        // scheduler.add 一次失败会让 g_pump_task 停在 0：这里重试注册一次，
        // 避免帧泵永久缺失后 defer 的 open 意图无人消费。
        register_pump_task(sdk);
        return;
    }

    g_pending_sdk = sdk;
    g_unbind_pending = true;
    g_unbind_host_deactivate_started = false;
    if (drain_stack_for_unbind()) finish_unbind();
}

int32_t ui_panels_frame_pump(int64_t, void*) {
    // 帧泵存活诊断，限频防刷屏：首帧一条，此后每 600 帧一条。
    // 只在游戏主线程执行，静态计数无锁问题。
    static uint64_t pump_ticks = 0;
    if (pump_ticks == 0) {
        log_stack_event(0, "pump first tick task=%llu",
                        static_cast<unsigned long long>(g_pump_task));
    } else if (pump_ticks % 600 == 0) {
        log_stack_event(0, "pump tick task=%llu pending=%d depth=%u unbind=%d",
                        static_cast<unsigned long long>(g_pump_task),
                        g_open_requested != nullptr ? 1 : 0, static_cast<uint32_t>(g_depth),
                        g_unbind_pending ? 1 : 0);
    }
    ++pump_ticks;
    prune_inactive_top();
    if (g_unbind_pending) {
        if (drain_stack_for_unbind()) finish_unbind();
        return 1;
    }
    // 先推进 pop/restore/孤儿行，再消费 open intent：本帧 close 完成可以本帧 open。
    if (g_popup_host != nullptr) (void)g_popup_host->pump(main_thread_now());
    if (g_open_requested != nullptr && g_open_seq > g_back_seq) {
        const char* requested = g_open_requested;
        g_back_requested = false;  // 更早的 back 已被更晚的 open 取代
        if (!g_open_retry_logged) {
            log_stack_event(0, "pump consume open panel=%s depth=%u g_sdk=%d", requested,
                            static_cast<uint32_t>(g_depth), g_sdk != nullptr ? 1 : 0);
        }
        // 直接走 open_direct：帧泵处于逻辑帧安全点，不经 probe（见 open_direct 注释）。
        const OpenDirectOutcome outcome = open_direct_ex(requested);
        if (outcome.retryable) {
            // 宿主快照不可用/自有行被遮挡：保留意图与序号，下一帧继续重试。
            if (!g_open_retry_logged) {
                g_open_retry_logged = true;
                log_stack_event(0, "deferred open retry pending panel=%s reason=host_not_ready",
                                requested);
            }
        } else {
            g_open_requested = nullptr;
            g_open_retry_logged = false;
            if (outcome.result == contracts::PanelOpenResult::kRejected) {
                log_stack_event(2, "deferred_open_failed panel=%s reason=open_rejected",
                                requested);
            }
        }
    } else if (g_back_requested) {
        g_back_requested = false;
        g_open_requested = nullptr;  // 更早的 open 已被更晚的 back 取代
        (void)ui_panels_back();
    }
    prune_inactive_top();
    return 1;
}

contracts::PanelOpenResult ui_panels_open_ex(const char* panel_id) {
    if (g_unbind_pending || panel_id == nullptr || panel_id[0] == '\0')
        return contracts::PanelOpenResult::kRejected;
    // 组件回调内不能创建面板控件：记录意图，由帧泵在安全点执行。
    if (ui_panels_components_callback_probe != nullptr &&
        ui_panels_components_callback_probe()) {
        g_open_requested = panel_id;
        g_open_seq = next_intent_seq();
        g_open_retry_logged = false;
        log_stack_event(0, "defer open panel=%s callback_depth=%u seq=%llu", panel_id,
                        ui_components_callback_depth(),
                        static_cast<unsigned long long>(g_open_seq));
        return contracts::PanelOpenResult::kQueued;
    }
    const OpenDirectOutcome outcome = open_direct_ex(panel_id);
    if (outcome.retryable) {
        // 宿主暂时不可用（快照不可用/自有行被遮挡）：保留打开意图，帧泵重试。
        g_open_requested = panel_id;
        g_open_seq = next_intent_seq();
        g_open_retry_logged = false;
        log_stack_event(0, "defer open panel=%s reason=host_not_ready seq=%llu", panel_id,
                        static_cast<unsigned long long>(g_open_seq));
        return contracts::PanelOpenResult::kQueued;
    }
    return outcome.result;
}

bool ui_panels_open(const char* panel_id) {
    return ui_panels_open_ex(panel_id) != contracts::PanelOpenResult::kRejected;
}

void ui_panels_close(const char* panel_id) {
    if (panel_id == nullptr || panel_id[0] == '\0') return;
    const uint64_t close_seq = next_intent_seq();
    // 只取消同一面板的 pending open；关闭其它面板不得丢弃无关的打开意图。
    if (g_open_requested != nullptr && g_open_seq < close_seq &&
        std::strcmp(g_open_requested, panel_id) == 0) {
        g_open_requested = nullptr;
        g_open_retry_logged = false;
    }
    if (g_back_seq < close_seq) g_back_requested = false;
    const int index = stack_index_of(panel_id);
    if (index >= 0) {
        // 关闭该面板及其之上的全部面板（保持与 UI 栈一致）。
        while (g_depth > index && close_top()) {}
        return;
    }
    const contracts::PanelProviderSpec* provider = provider_of(panel_id);
    if (provider != nullptr && provider->close != nullptr && provider->active != nullptr &&
        provider->active()) {
        if (g_popup_host != nullptr && g_popup_host->owns_callbacks(*provider)) {
            (void)g_popup_host->close(provider->panel_id, main_thread_now());
        } else {
            provider->close();
        }
    }
}

bool ui_panels_back() {
    const uint64_t back_seq = next_intent_seq();
    if (g_open_seq < back_seq) {
        g_open_requested = nullptr;
        g_open_retry_logged = false;
    }
    if (g_back_seq < back_seq) g_back_requested = false;
    prune_inactive_top();
    return close_top();
}

void ui_panels_request_back() {
    g_back_requested = true;
    g_back_seq = next_intent_seq();
}


bool ui_panels_deactivate_owner(const char* owner) {
    if (owner == nullptr || owner[0] == '\0') return false;
    if (g_popup_host != nullptr) {
        (void)g_popup_host->deactivate_provider(owner, main_thread_now());
    }
    if (g_open_requested != nullptr) {
        const contracts::PanelProviderSpec* pending = provider_of(g_open_requested);
        if (pending != nullptr && pending->owner != nullptr &&
            std::strcmp(pending->owner, owner) == 0) {
            g_open_requested = nullptr;
            g_open_retry_logged = false;
        }
    }

    bool changed = false;
    for (int i = 0; i < g_depth;) {
        const contracts::PanelProviderSpec* provider = provider_at(i);
        if (provider != nullptr && provider->owner != nullptr &&
            std::strcmp(provider->owner, owner) == 0) {
            if (provider->close != nullptr &&
                (g_popup_host == nullptr || !g_popup_host->owns_callbacks(*provider))) {
                provider->close();
            }
            for (int j = i; j + 1 < g_depth; ++j) {
                g_stack[j] = g_stack[j + 1];
                g_stack_providers[j] = g_stack_providers[j + 1];
            }
            g_stack[--g_depth] = nullptr;
            g_stack_providers[g_depth] = nullptr;
            changed = true;
        } else {
            ++i;
        }
    }
    if (changed) publish_stack_snapshot();
    return true;
}

bool ui_panels_active(const char* panel_id) {
    if (panel_id == nullptr || panel_id[0] == '\0') return false;
    return active_of(panel_id);
}

const char* ui_panels_block_reason() {
    // 栈顶优先：嵌套时报告最上层占用（备份面板在设置页之上）。
    for (int i = g_depth - 1; i >= 0; --i) {
        const contracts::PanelProviderSpec* provider = provider_at(i);
        if (provider == nullptr || provider->active == nullptr || !provider->active()) continue;
        if (provider->block_reason != nullptr) {
            const char* reason = provider->block_reason();
            if (reason != nullptr) return reason;
        }
    }
    return nullptr;
}

void ui_panels_reset_for_test() {
    g_depth = 0;
    for (const char*& panel_id : g_stack) panel_id = nullptr;
    for (const contracts::PanelProviderSpec*& provider : g_stack_providers) provider = nullptr;
    g_open_requested = nullptr;
    g_back_requested = false;
    g_open_retry_logged = false;
    g_open_seq = g_back_seq = g_intent_seq = 0;
    // 每个测试用例重建宿主，避免上一用例的 lease/pending 命令泄漏到下一用例。
    if (g_sdk != nullptr) {
        g_popup_host = std::make_unique<PopupHost>("F_PANEL_UNK2_ENTER", g_sdk);
    }
    publish_stack_snapshot();
}

int ui_panels_depth_for_test() {
    return g_depth;
}

int ui_panels_depth() {
    return g_depth;
}

void ui_panels_set_depth_for_test(int depth) {
    if (depth >= 0 && depth <= kPanelStackDepth) g_depth = depth;
}

}  // namespace qol::features::core_ui
