#include "contracts/log_domain.h"
#include "host.h"

#include <cstddef>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <chrono>

#include "../../../contracts/ui.h"
#include "../ui_confirmation.h"

namespace qol::features::core_ui {
namespace {

PopupHost* g_dispatch_host = nullptr;
void sdk_log(void* context, int32_t level, const char* message);

bool sdk_popup_resolve(void* context, const char* symbol, contracts::QolPopupStateEntry* entry) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    return sdk != nullptr && sdk->hooks.popup_resolve != nullptr &&
        contracts::succeeded(sdk->hooks.popup_resolve(symbol, entry));
}
bool sdk_popup_acquire(void* context, contracts::QolPopupStateEntry* entry,
                       const contracts::QolPopupStateHooks* hooks) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    return sdk != nullptr && sdk->hooks.popup_acquire != nullptr &&
        contracts::succeeded(sdk->hooks.popup_acquire(entry, hooks));
}
bool sdk_popup_restore(void* context, contracts::QolPopupStateEntry* entry) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    return sdk != nullptr && sdk->hooks.popup_restore != nullptr &&
        contracts::succeeded(sdk->hooks.popup_restore(entry));
}
bool sdk_set_process_info(void* context, int32_t process, int32_t state_id) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    return sdk != nullptr && sdk->ui != nullptr && sdk->ui->set_popup_process_info != nullptr &&
        contracts::succeeded(sdk->ui->set_popup_process_info(process, state_id));
}
bool sdk_popup_stack_snapshot(void* context, uint32_t* count, uintptr_t* top_enter_vma) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->popup_stack_snapshot == nullptr) return false;
    const QolResult result = sdk->ui->popup_stack_snapshot(count, top_enter_vma);
    if (!contracts::succeeded(result) && result.message != nullptr) {
        char message[320]{};
        std::snprintf(message, sizeof(message), "snapshot seam game=%.*s",
                      static_cast<int>(result.message_len), result.message);
        sdk_log(context, 1, message);
    }
    return contracts::succeeded(result);
}
bool sdk_popup_stack_rows(void* context, uintptr_t* rows, uint32_t capacity, uint32_t* count) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->popup_stack_rows == nullptr) return false;
    if (sdk->ui->major != contracts::kUiAdapterMajor || sdk->ui->minor < 42 ||
        sdk->ui->size < offsetof(contracts::QolUiAdapter, popup_stack_rows) +
                            sizeof(sdk->ui->popup_stack_rows)) {
        return false;
    }
    return contracts::succeeded(sdk->ui->popup_stack_rows(rows, capacity, count));
}
bool sdk_begin_overlay_scope(void* context, uint64_t token, const void* provider,
                             uint64_t generation) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    if (sdk == nullptr || sdk->ui == nullptr ||
        sdk->ui->major != contracts::kUiAdapterMajor || sdk->ui->minor < 28 ||
        sdk->ui->size < offsetof(contracts::QolUiAdapter, begin_overlay_scope) +
                            sizeof(sdk->ui->begin_overlay_scope) ||
        sdk->ui->begin_overlay_scope == nullptr) {
        return false;
    }
    return contracts::succeeded(sdk->ui->begin_overlay_scope(token, provider, generation));
}
void sdk_end_overlay_scope(void* context) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    if (sdk != nullptr && sdk->ui != nullptr &&
        sdk->ui->major == contracts::kUiAdapterMajor && sdk->ui->minor >= 28 &&
        sdk->ui->size >= offsetof(contracts::QolUiAdapter, end_overlay_scope) +
                            sizeof(sdk->ui->end_overlay_scope) &&
        sdk->ui->end_overlay_scope != nullptr) {
        (void)sdk->ui->end_overlay_scope();
    }
}
void sdk_log(void* context, int32_t level, const char* message) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    if (sdk == nullptr || sdk->log.write == nullptr || message == nullptr) return;
    (void)sdk->log.write(level, static_cast<int32_t>(QolDomain::kUi), "core.custom_ui/panels/host", message,
                         static_cast<uint32_t>(std::strlen(message)));
}
int32_t sdk_debug_enabled(void* context) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    return sdk != nullptr && sdk->log.debug_enabled != nullptr && sdk->log.debug_enabled() != 0 ? 1 : 0;
}
// close 等待的墙钟预算时钟：SDK 表没有时钟面，插件侧直接取单调时钟。
// 返回 0 表示不可用（不启用墙钟预算，仅按帧泵停滞看门狗收敛）。
uint64_t sdk_now_millis(void*) {
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    return millis > 0 ? static_cast<uint64_t>(millis) : 0;
}
void sdk_save_lcd(void* context) {
    const auto* sdk = static_cast<const contracts::QolHostSdk*>(context);
    if (sdk == nullptr || sdk->ui == nullptr || sdk->ui->major != contracts::kUiAdapterMajor ||
        sdk->ui->minor < 31 ||
        sdk->ui->size < offsetof(contracts::QolUiAdapter, save_lcd) +
                            sizeof(sdk->ui->save_lcd) ||
        sdk->ui->save_lcd == nullptr) {
        return;
    }
    (void)sdk->ui->save_lcd();
}

void dispatch_enter() { if (g_dispatch_host != nullptr) g_dispatch_host->dispatch_enter(); }
void dispatch_process() { if (g_dispatch_host != nullptr) g_dispatch_host->dispatch_process(); }
void dispatch_f3() { if (g_dispatch_host != nullptr) g_dispatch_host->dispatch_f3(); }
void dispatch_f4() { if (g_dispatch_host != nullptr) g_dispatch_host->dispatch_f4(); }
uint32_t dispatch_event(uint64_t a, uint64_t b, uint64_t c) {
    return g_dispatch_host == nullptr ? 0 : g_dispatch_host->dispatch_event(a, b, c);
}

const contracts::QolPopupStateHooks kDispatchers{
    dispatch_enter, dispatch_process, dispatch_f3, dispatch_f4, dispatch_event};

bool has_callbacks(const contracts::PanelProviderSpec& provider) {
    const auto* callbacks = provider.callbacks;
    return callbacks != nullptr && (callbacks->enter != nullptr || callbacks->process != nullptr ||
        callbacks->f3 != nullptr || callbacks->f4 != nullptr || callbacks->event != nullptr);
}

}  // namespace

PopupHost::PopupHost(const char* popup_symbol, PopupHostHooks hooks)
    : popup_symbol_(popup_symbol), hooks_(hooks) {
    g_dispatch_host = this;
    popup_entry_.state_id = -1;
}

PopupHost::PopupHost(const char* popup_symbol, const contracts::QolHostSdk* sdk)
    : PopupHost(popup_symbol, {const_cast<contracts::QolHostSdk*>(sdk), sdk_popup_resolve,
                               sdk_popup_acquire, sdk_popup_restore, sdk_set_process_info,
                               sdk_popup_stack_snapshot, sdk_popup_stack_rows, sdk_log,
                               sdk_begin_overlay_scope, sdk_end_overlay_scope, sdk_save_lcd,
                               sdk_debug_enabled, sdk_now_millis}) {}

PopupHost::~PopupHost() {
    if (g_dispatch_host == this) g_dispatch_host = nullptr;
}

bool PopupHost::ensure_popup(const contracts::PanelProviderSpec& provider) {
    if (acquired_) return true;
    if (!has_callbacks(provider)) return true;
    if (popup_symbol_ == nullptr || hooks_.resolve == nullptr || hooks_.acquire == nullptr ||
        hooks_.restore == nullptr || hooks_.set_process_info == nullptr) {
        log_open_failure(provider, "popup_hooks_unavailable");
        return false;
    }
    // 重置同时清掉上一轮 acquire 的身份代：popup_entry_.generation 只能来自本次
    // acquire（宿主 hooks 层在成功时写入），是 close 收敛 restore 的身份依据。
    popup_entry_ = {};
    popup_entry_.state_id = -1;
    const bool resolved = hooks_.resolve(hooks_.context, popup_symbol_, &popup_entry_) &&
                          popup_entry_.slot != nullptr;
    if (!resolved) {
        log_open_failure(provider, "popup_resolve_failed");
        popup_entry_ = {};
        popup_entry_.state_id = -1;
        return false;
    }
    const bool acquired = hooks_.acquire(hooks_.context, &popup_entry_, &kDispatchers);
    if (!acquired) {
        log_open_failure(provider, "popup_acquire_failed");
        popup_entry_ = {};
        popup_entry_.state_id = -1;
        return false;
    }
    acquired_ = true;
    return true;
}

uintptr_t PopupHost::our_enter() const {
    return reinterpret_cast<uintptr_t>(kDispatchers.enter);
}

PopupHost::RowView PopupHost::scan_rows() {
    RowView view;
    uintptr_t rows[40]{};
    uint32_t count = 0;
    if (hooks_.popup_stack_rows != nullptr &&
        hooks_.popup_stack_rows(hooks_.context, rows,
                                static_cast<uint32_t>(sizeof(rows) / sizeof(rows[0])), &count)) {
        view.available = true;
        view.count = count;
        const uintptr_t ours = our_enter();
        // 扫描全部行，取最后一个匹配：重复自有行时只要顶部是自有行就不算被原生弹窗覆盖。
        for (uint32_t i = 0; i < count; ++i) {
            if (rows[i] == ours) view.our_index = static_cast<int32_t>(i);
        }
        view.our_top = view.our_index >= 0 &&
            static_cast<uint32_t>(view.our_index + 1) == count;
        return view;
    }
    uint32_t snapshot_count = 0;
    uintptr_t snapshot_top = 0;
    if (snapshot(&snapshot_count, &snapshot_top)) {
        view.available = true;
        view.count = snapshot_count;
        // 旧 adapter/测试桩没有行扫描：用“当前 count 是否高于打开前基线”近似判断
        // 我们的行是否存在。生产路径始终走 popup_stack_rows，不使用该回退。
        if (acquired_ && snapshot_count > original_popup_count_) {
            view.our_index = static_cast<int32_t>(snapshot_count - 1);
            view.our_top = true;
        }
    }
    return view;
}

bool PopupHost::enqueue_push() {
    if (popup_entry_.state_id < 0 || hooks_.set_process_info == nullptr) return false;
    if (push_pending_) return true;
    // 先置位再发命令：游戏可能在 set_process_info 内同步回调 enter，enter 末尾的
    // settle 不能再补发一次 push。
    push_pending_ = true;
    // pop 已排队时使用 process=2（push+process）：游戏的 UI_SetPopupProcessInfo 对
    // 队首同 state 的 process=1 会去重；若旧 push 还在队首，再用 process=1 的 push
    // 会被静默丢掉，导致 pop 后不重新打开。process=2 不与队首 process=1 相同，
    // 因而能稳定排在 pop 之后。
    const int32_t process = pop_pending_ ? 2 : 1;
    if (!hooks_.set_process_info(hooks_.context, process, popup_entry_.state_id)) {
        push_pending_ = false;
        return false;
    }
    push_wanted_ = false;
    return true;
}

bool PopupHost::enqueue_pop() {
    if (hooks_.set_process_info == nullptr) return false;
    if (pop_pending_) return true;
    // 调用失败不得破坏调用前状态（close_deferred/push_pending 由调用方重试）。
    const bool was_close_deferred = close_deferred_;
    const bool was_push_pending = push_pending_;
    pop_pending_ = true;
    if (!hooks_.set_process_info(hooks_.context, 3, 0)) {
        pop_pending_ = false;
        close_deferred_ = was_close_deferred;
        push_pending_ = was_push_pending;
        return false;
    }
    close_deferred_ = false;
    // 任何在 pop 之前排队的 push 都会被这次 pop 抵消；若 open 在 pop 之后发生，
    // 它会重新 enqueue_push 并把 push_pending 置回 true。
    push_pending_ = false;
    pop_issued_ = true;
    return true;
}

void PopupHost::release_lease_if_safe(const char* reason) {
    if (!acquired_ || restore_failed_ || stack_size_ != 0 || push_pending_ || pop_pending_ ||
        push_wanted_) {
        return;
    }
    const RowView rows = scan_rows();
    // 只要求“我们的行已不在栈里”；下方仍有游戏面板不影响 restore 自己的 state 行。
    if (!rows.available || rows.our_index >= 0) return;
    if (popup_entry_.slot == nullptr || hooks_.restore == nullptr) return;
    if (!hooks_.restore(hooks_.context, &popup_entry_)) {
        // 身份失配/行已不属于本模块：不再写回，也不重试；deactivate 前保持 lease。
        restore_failed_ = true;
        log_message_level(2,
                          "restore rejected panel_lease retained reason=%s slot=0x%lx generation=%llu",
                          reason == nullptr ? "unknown" : reason,
                          static_cast<unsigned long>(
                              reinterpret_cast<uintptr_t>(popup_entry_.slot)),
                          static_cast<unsigned long long>(popup_entry_.generation));
        return;
    }
    acquired_ = false;
    close_pending_ = false;
    pop_pending_ = false;
    push_pending_ = false;
    push_wanted_ = false;
    original_popup_snapshot_valid_ = false;
    owned_popup_snapshot_valid_ = false;
    pop_issued_ = false;
    pending_provider_ = nullptr;
    log_message("restore complete internal_stack=0 via=%s",
                reason == nullptr ? "none" : reason);
}

void PopupHost::settle() {
    const RowView rows = scan_rows();
    if (!rows.available) return;

    bool pop_completed = false;
    if (pop_pending_) {
        // 只有自有行确实消失才算 pop 落地；旧行仍在不能证明 pop 已被游戏处理，
        // 此时不得清 push_pending（否则 open 会误以为 pop 已落地而复用旧行）。
        if (rows.our_index < 0) {
            pop_pending_ = false;
            pop_completed = true;
        }
    } else if (push_pending_ && rows.our_index >= 0) {
        push_pending_ = false;
    }

    if (stack_size_ == 0) {
        if (rows.our_index >= 0 && rows.our_top && close_deferred_ &&
            !pop_pending_ && !push_pending_) {
            // 关闭时我们的行被游戏 popup 压住，现在回到栈顶：补发 pop。
            // enqueue_pop 失败时保持 close_deferred_ 为 true，下一帧继续重试。
            if (!enqueue_pop()) close_deferred_ = true;
        } else if (pop_completed) {
            // 只有我们主动发出的 pop 已落地才归还 lease；单纯“行暂时不在”可能只是
            // push 命令尚未被游戏处理，提前 restore 会让后续 push 打开原版面板。
            release_lease_if_safe("pop_complete");
        }
        return;
    }

    // 游戏在我们的行存在时清掉了它：desired=Open 仍成立，重新 push。
    if (rows.our_index < 0 && !push_pending_ && !pop_pending_ && acquired_) {
        if (!enqueue_push()) push_wanted_ = true;
    }
}

bool PopupHost::open(const contracts::PanelProviderSpec& provider, bool main_thread) {
    const OpenOutcome outcome = open_ex(provider, main_thread);
    return outcome == OpenOutcome::kOpened || outcome == OpenOutcome::kQueued;
}

PopupHost::OpenOutcome PopupHost::open_ex(const contracts::PanelProviderSpec& provider,
                                          bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread || deactivating_ || restore_failed_ || provider.panel_id == nullptr ||
        provider.open == nullptr || provider.close == nullptr) {
        log_open_failure(provider, restore_failed_ ? "lease_restore_failed"
                                                   : "open_precondition_rejected");
        return OpenOutcome::kFailed;
    }

    // 不清 close_deferred_：原有关闭意图必须在本次打开失败/延后时保留。
    const RowView rows = scan_rows();
    if (acquired_ && !rows.available) {
        // 可靠快照不可用：无法确认自有行是否被覆盖，保留意图等下帧重试。
        log_open_deferred(provider, "game_ui_state_unavailable");
        return OpenOutcome::kRetryable;
    }
    const bool row_present = rows.available && rows.our_index >= 0;
    const bool row_top = row_present && rows.our_top;
    if (row_present && !row_top) {
        log_open_deferred(provider, "game_ui_occupied");
        return OpenOutcome::kRetryable;
    }

    if (stack_size_ >= kStackCapacity) {
        log_open_failure(provider, "stack_capacity");
        return OpenOutcome::kFailed;
    }

    // 无 callbacks 的 provider 不占用 native popup 行：只维护内部栈。
    if (!has_callbacks(provider)) {
        stack_[stack_size_] = {&provider, allocate_open_generation()};
        ++stack_size_;
        if (!provider.open()) {
            --stack_size_;
            stack_[stack_size_] = {};
            log_open_failure(provider, "provider_rejected");
            return OpenOutcome::kFailed;
        }
        close_deferred_ = false;
        push_wanted_ = false;
        last_open_deferred_reason_ = nullptr;
        log_message("panel open panel=%s owner=%s result=content",
                    provider.panel_id, provider.owner == nullptr ? "none" : provider.owner);
        return OpenOutcome::kOpened;
    }

    // 同一个 provider 已在栈顶且 active：幂等。active=false 说明是游戏已销毁的残留记录。
    if (stack_size_ > 0 &&
        std::strcmp(stack_[stack_size_ - 1].provider->panel_id, provider.panel_id) == 0) {
        const auto* top = stack_[stack_size_ - 1].provider;
        if (top->active == nullptr || top->active()) {
            close_deferred_ = false;
            last_open_deferred_reason_ = nullptr;
            return OpenOutcome::kOpened;
        }
        --stack_size_;
        stack_[stack_size_] = {};
        if (stack_size_ == 0) push_wanted_ = false;
    }

    const uint64_t open_generation = allocate_open_generation();
    if (open_generation == 0) {
        log_open_failure(provider, "generation_unavailable");
        return OpenOutcome::kFailed;
    }

    const contracts::PanelProviderSpec* previous =
        stack_size_ == 0 ? nullptr : stack_[stack_size_ - 1].provider;

    // pop 已排队但游戏还没处理：不能复用旧行，必须在队列里追加 push，由游戏按
    // pop → push 顺序执行。否则旧 pop 会迟到弹掉刚恢复的面板。
    if (row_top && !pop_pending_) {
        if (!ensure_popup(provider)) return OpenOutcome::kFailed;
        stack_[stack_size_] = {&provider, open_generation};
        ++stack_size_;
        if (!provider.open()) {
            log_open_failure(provider, "provider_rejected");
            --stack_size_;
            stack_[stack_size_] = {};
            if (previous != nullptr && has_callbacks(*previous)) invoke_enter(*previous);
            return OpenOutcome::kFailed;
        }
        // 同一行内复用/嵌套：游戏不会再次 enter，必须同步调用。
        if (has_callbacks(provider)) invoke_enter(provider);
        if (provider.active != nullptr && !provider.active()) {
            log_open_failure(provider, "provider_inactive_after_enter");
            provider.close();
            --stack_size_;
            stack_[stack_size_] = {};
            if (previous != nullptr && has_callbacks(*previous)) invoke_enter(*previous);
            return OpenOutcome::kFailed;
        }
        close_deferred_ = false;
        push_wanted_ = false;
        last_open_deferred_reason_ = nullptr;
        log_message("panel open panel=%s owner=%s result=reused",
                    provider.panel_id, provider.owner == nullptr ? "none" : provider.owner);
        return OpenOutcome::kOpened;
    }

    // 行不存在，或旧 pop 仍在队列中：需要一次新的 native push。
    if (!ensure_popup(provider)) return OpenOutcome::kFailed;
    if (stack_size_ == 0) {
        original_popup_count_ = rows.available ? rows.count : 0;
        original_popup_top_vma_ = 0;
        original_popup_snapshot_valid_ = true;
        char message[160]{};
        std::snprintf(message, sizeof(message), "open-baseline count=%u pop_pending=%d",
                      original_popup_count_, pop_pending_ ? 1 : 0);
        log_message_level(0, message);
    }
    stack_[stack_size_] = {&provider, open_generation};
    ++stack_size_;
    if (!provider.open()) {
        log_open_failure(provider, "provider_rejected");
        --stack_size_;
        stack_[stack_size_] = {};
        if (stack_size_ == 0) release_lease_if_safe("open_failed");
        return OpenOutcome::kFailed;
    }
    if (pop_pending_) {
        // 旧 pop 仍在队列：不能本帧追加 native push（会被旧 pop 迟到抵消）。
        // 交 settle 在 pop 落地后的下一帧补发 push。
        push_wanted_ = true;
        if (stack_size_ == 1 && hooks_.save_lcd != nullptr) hooks_.save_lcd(hooks_.context);
        close_deferred_ = false;
        last_open_deferred_reason_ = nullptr;
        log_message("panel open panel=%s owner=%s result=queued push_deferred=1 pop_pending=%d",
                    provider.panel_id, provider.owner == nullptr ? "none" : provider.owner,
                    pop_pending_ ? 1 : 0);
        return OpenOutcome::kQueued;
    }
    if (!enqueue_push()) {
        log_open_failure(provider, "push_queue_rejected");
        provider.close();
        --stack_size_;
        stack_[stack_size_] = {};
        if (stack_size_ == 0) release_lease_if_safe("open_failed");
        return OpenOutcome::kFailed;
    }
    // 新行首次出现时保存当前画面，供 RestoreLCD 首帧使用。
    if (stack_size_ == 1 && hooks_.save_lcd != nullptr) hooks_.save_lcd(hooks_.context);
    close_deferred_ = false;
    last_open_deferred_reason_ = nullptr;
    log_message("panel open panel=%s owner=%s result=queued pop_pending=%d",
                provider.panel_id, provider.owner == nullptr ? "none" : provider.owner,
                pop_pending_ ? 1 : 0);
    return OpenOutcome::kQueued;
}

bool PopupHost::owns_callbacks(const contracts::PanelProviderSpec& provider) const {
    return has_callbacks(provider);
}

bool PopupHost::top_is(const char* panel_id) const {
    return stack_size_ > 0 && panel_id != nullptr &&
           stack_[stack_size_ - 1].provider != nullptr &&
           stack_[stack_size_ - 1].provider->panel_id != nullptr &&
           std::strcmp(stack_[stack_size_ - 1].provider->panel_id, panel_id) == 0;
}

bool PopupHost::is_opening(const char* panel_id) const {
    return (push_pending_ || push_wanted_) && top_is(panel_id);
}

bool PopupHost::close(const char* panel_id, bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread || panel_id == nullptr || stack_size_ == 0) return false;
    if (std::strcmp(stack_[stack_size_ - 1].provider->panel_id, panel_id) != 0) return false;

    const contracts::PanelProviderSpec* removed = stack_[--stack_size_].provider;
    stack_[stack_size_] = {};
    // 待补 push 只属于被移除的栈顶。
    push_wanted_ = false;
    if (removed != nullptr && removed->close != nullptr) removed->close();

    if (stack_size_ > 0) {
        const contracts::PanelProviderSpec* parent = stack_[stack_size_ - 1].provider;
        if (!reopen_item(stack_size_ - 1)) return false;
        if (parent != nullptr && has_callbacks(*parent)) invoke_enter(*parent);
        return true;
    }

    push_wanted_ = false;
    const RowView rows = scan_rows();
    if (rows.available && rows.our_index >= 0 && rows.our_top) {
        if (!enqueue_pop()) close_deferred_ = true;
    } else if (rows.available && rows.our_index < 0) {
        if (push_pending_ || pop_pending_ || push_wanted_) {
            // 关闭发生在 push 命令落地前：等行出现后由 settle 补 pop，避免孤儿行。
            close_deferred_ = true;
        } else {
            release_lease_if_safe("close_no_row");
        }
    } else {
        close_deferred_ = true;
    }
    return true;
}

bool PopupHost::deactivate_provider(const char* owner, bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread || owner == nullptr || owner[0] == '\0') return false;

    bool removed_any = false;
    bool removed_top = false;
    for (int i = 0; i < stack_size_;) {
        const contracts::PanelProviderSpec* provider = stack_[i].provider;
        if (provider != nullptr && provider->owner != nullptr &&
            std::strcmp(provider->owner, owner) == 0) {
            removed_top = removed_top || i == stack_size_ - 1;
            if (provider->close != nullptr) provider->close();
            for (int j = i; j + 1 < stack_size_; ++j) stack_[j] = stack_[j + 1];
            stack_[--stack_size_] = {};
            removed_any = true;
        } else {
            ++i;
        }
    }
    if (!removed_any) return true;
    if (removed_top) push_wanted_ = false;

    if (stack_size_ > 0) {
        const contracts::PanelProviderSpec* parent = stack_[stack_size_ - 1].provider;
        if (removed_top) {
            if (!reopen_item(stack_size_ - 1)) return false;
            if (parent != nullptr && has_callbacks(*parent)) invoke_enter(*parent);
        }
        return true;
    }

    push_wanted_ = false;
    const RowView rows = scan_rows();
    if (rows.available && rows.our_index >= 0 && rows.our_top) {
        if (!enqueue_pop()) close_deferred_ = true;
    } else if (rows.available && rows.our_index < 0) {
        if (push_pending_ || pop_pending_ || push_wanted_) close_deferred_ = true;
        else release_lease_if_safe("deactivate_no_row");
    } else {
        close_deferred_ = true;
    }
    return true;
}

void PopupHost::deactivate(bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread || deactivating_) return;
    deactivating_ = true;
    while (stack_size_ > 0) {
        const contracts::PanelProviderSpec* provider = stack_[--stack_size_].provider;
        stack_[stack_size_] = {};
        if (provider != nullptr && provider->close != nullptr) provider->close();
    }
    push_wanted_ = false;
    const RowView rows = scan_rows();
    if (rows.available && rows.our_index >= 0 && rows.our_top) {
        if (!enqueue_pop()) close_deferred_ = true;
    } else if (rows.available && rows.our_index < 0) {
        if (push_pending_ || pop_pending_ || push_wanted_) close_deferred_ = true;
        else release_lease_if_safe("deactivate");
    } else {
        close_deferred_ = true;
    }
}

bool PopupHost::try_complete_close_now() {
    settle();
    return !pop_pending_ && !push_pending_;
}

// restore 收尾：写回 0x40 快照并清空 close 状态机。宿主 SDK restore 带 identity 守卫
// （generation 失配被拒），这里把失败/被拒转为 dangling 隔离而不是静默清状态。
bool PopupHost::pump(bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread) return false;
    settle();
    return true;
}

bool PopupHost::snapshot(uint32_t* count, uintptr_t* top_enter_vma) {
    if (!main_thread_ || count == nullptr || top_enter_vma == nullptr ||
        hooks_.popup_stack_snapshot == nullptr) {
        if (!last_snapshot_log_valid_ || last_snapshot_log_ok_) {
            log_message_level(0, "popup snapshot unavailable main_thread=%d hook=%d",
                        main_thread_ ? 1 : 0, hooks_.popup_stack_snapshot != nullptr ? 1 : 0);
        }
        last_snapshot_log_valid_ = true;
        last_snapshot_log_ok_ = false;
        return false;
    }
    const bool ok = hooks_.popup_stack_snapshot(hooks_.context, count, top_enter_vma);
    const uint32_t logged_count = ok ? *count : 0;
    const uintptr_t logged_top = ok ? *top_enter_vma : 0;
    if (!last_snapshot_log_valid_ || last_snapshot_log_ok_ != ok ||
        last_snapshot_log_count_ != logged_count || last_snapshot_log_top_vma_ != logged_top) {
        log_message_level(0, "popup snapshot result=%s count=%u top=0x%lx", ok ? "ok" : "failed",
                    logged_count, static_cast<unsigned long>(logged_top));
    }
    last_snapshot_log_valid_ = true;
    last_snapshot_log_ok_ = ok;
    last_snapshot_log_count_ = logged_count;
    last_snapshot_log_top_vma_ = logged_top;
    return ok;
}

void PopupHost::log_snapshot(const char* event, uint32_t count, uintptr_t top_enter_vma) {
    if (hooks_.log == nullptr || event == nullptr) return;
    if (count == last_logged_popup_count_ && top_enter_vma == last_logged_popup_top_vma_ &&
        std::strcmp(event, "open-baseline") != 0 && std::strcmp(event, "pop-issued") != 0) return;
    last_logged_popup_count_ = count;
    last_logged_popup_top_vma_ = top_enter_vma;
    char message[192]{};
    std::snprintf(message, sizeof(message),
                  "%s internal_stack=%d game_popup_count=%u top_enter_vma=0x%lx target_count=%u target_top_vma=0x%lx",
                  event, stack_size_, count, static_cast<unsigned long>(top_enter_vma),
                  original_popup_count_, static_cast<unsigned long>(original_popup_top_vma_));
    hooks_.log(hooks_.context, 1, message);
}

void PopupHost::log_message_level(int32_t level, const char* format, ...) {
    if (hooks_.log == nullptr || format == nullptr) return;
    char message[192]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    hooks_.log(hooks_.context, level, message);
}

void PopupHost::log_debug(const char* format, ...) {
    if (hooks_.log == nullptr || format == nullptr) return;
    // 先判开关再格式化：debug 关闭时不得产生 vsnprintf 开销。
    if (!debug_enabled()) return;
    char message[192]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    hooks_.log(hooks_.context, 0, message);
}

bool PopupHost::debug_enabled() const {
    return hooks_.debug_enabled != nullptr && hooks_.debug_enabled(hooks_.context) != 0;
}

void PopupHost::log_message(const char* format, ...) {
    if (hooks_.log == nullptr || format == nullptr) return;
    char message[192]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    hooks_.log(hooks_.context, 1, message);
}

void PopupHost::log_open_failure(const contracts::PanelProviderSpec& provider,
                                 const char* reason) {
    log_message_level(2, "open panel=%s owner=%s result=failed reason=%s",
                      provider.panel_id == nullptr ? "none" : provider.panel_id,
                      provider.owner == nullptr ? "none" : provider.owner,
                      reason == nullptr ? "unknown" : reason);
}

void PopupHost::log_open_deferred(const contracts::PanelProviderSpec& provider,
                                  const char* reason) {
    if (reason == nullptr) reason = "unknown";
    if (last_open_deferred_reason_ != nullptr &&
        std::strcmp(last_open_deferred_reason_, reason) == 0) {
        return;
    }
    last_open_deferred_reason_ = reason;
    log_message_level(0, "open deferred panel=%s owner=%s reason=%s",
                      provider.panel_id == nullptr ? "none" : provider.panel_id,
                      provider.owner == nullptr ? "none" : provider.owner, reason);
}

const contracts::PanelCallbacks* PopupHost::current_callbacks() const {
    return stack_size_ == 0 ? nullptr : stack_[stack_size_ - 1].provider->callbacks;
}

void PopupHost::invoke_enter(const contracts::PanelProviderSpec& provider) {
    const auto* cb = provider.callbacks;
    if (cb == nullptr || cb->enter == nullptr) return;
    ++dispatch_depth_;
    cb->enter();
    --dispatch_depth_;
}

void PopupHost::dispatch_enter() {
    if (deactivating_ || !main_thread_) return;
    // dangling 隔离：restore 失败/被拒后 game 表指向未定，不再向 provider 转发输入。
    if (dangling_dispatch_) return;
    log_message_level(0, "dispatch enter panel=%s main_thread=%d count=%u",
                current_panel_for_test() == nullptr ? "none" : current_panel_for_test(),
                main_thread_ ? 1 : 0, process_dispatch_count_);
    ++dispatch_depth_;
    if (stack_size_ > 0 && !original_popup_snapshot_valid_) {
        uint32_t baseline_count = 0;
        uintptr_t baseline_top_vma = 0;
        if (snapshot(&baseline_count, &baseline_top_vma)) {
            original_popup_count_ = baseline_count;
            original_popup_top_vma_ = baseline_top_vma;
            original_popup_snapshot_valid_ = true;
            log_snapshot("open-baseline-recovered", baseline_count, baseline_top_vma);
        }
    }
    const auto* cb = current_callbacks(); if (cb != nullptr && cb->enter != nullptr) cb->enter();
    --dispatch_depth_;
    if (stack_size_ > 0 && current_callbacks() != nullptr) {
        // enter 期间游戏可能才把本面板压栈：该点与 capture(phase=enter) 的差值决定
        // 后续 restore 能否匹配自有快照（失配会挂起并触发 stall 收尾）。
        // 仅 debug 开启时读快照，避免为诊断增加常态开销。
        if (debug_enabled()) {
            uint32_t post_count = 0;
            uintptr_t post_top_vma = 0;
            if (snapshot(&post_count, &post_top_vma)) {
                const contracts::PanelProviderSpec* top = stack_[stack_size_ - 1].provider;
                log_debug("dispatch post-enter panel=%s count=%u top=0x%lx",
                          top != nullptr && top->panel_id != nullptr ? top->panel_id : "none",
                          post_count, static_cast<unsigned long>(post_top_vma));
            }
        }
    }
    if (stack_size_ > 0) {
        const auto* provider = stack_[stack_size_ - 1].provider;
        if (provider->active != nullptr && !provider->active()) {
            // enter 失败时不能留下不可见但吞输入的栈顶。
            log_message_level(2, "dispatch enter inactive; closing panel=%s", provider->panel_id);
            (void)close(provider->panel_id, true);
        }
    }
    settle();
}
void PopupHost::dispatch_process() {
    if (deactivating_ || !main_thread_ || dangling_dispatch_) return;
    ++process_dispatch_count_;
    if (process_dispatch_count_ == 1 || process_dispatch_count_ % 120u == 0) {
        log_message_level(0, "dispatch process panel=%s main_thread=%d count=%u",
                    current_panel_for_test() == nullptr ? "none" : current_panel_for_test(),
                    main_thread_ ? 1 : 0, process_dispatch_count_);
    }
    const auto* cb = current_callbacks();
    const contracts::PanelProviderSpec* provider =
        stack_size_ == 0 ? nullptr : stack_[stack_size_ - 1].provider;
    const uint64_t open_generation =
        stack_size_ == 0 ? 0 : stack_[stack_size_ - 1].open_generation;
    ++dispatch_depth_;

    uint64_t token = 0;
    bool scope_armed = false;
    if (cb != nullptr && cb->process != nullptr && provider != nullptr &&
        open_generation != 0 && ui_confirmation_modal_overlay_token(&token) &&
        hooks_.begin_overlay_scope != nullptr) {
        scope_armed = hooks_.begin_overlay_scope(hooks_.context, token, provider,
                                                 open_generation);
    }
    const uint64_t scope_owner = scope_armed
        ? ui_confirmation_overlay_scope_begin(token) : 0;
    struct DispatchCleanup {
        uint32_t* depth;
        PopupHostHooks* hooks;
        void* context;
        bool* armed;
        uint64_t token;
        uint64_t scope_owner;
        bool outermost;
        bool completed = false;
        void finish() {
            if (completed) return;
            completed = true;
            if (*armed) {
                const bool adapter_ended = scope_owner != 0 &&
                    ui_confirmation_overlay_scope_finish(scope_owner);
                if (!adapter_ended && hooks->end_overlay_scope != nullptr) {
                    hooks->end_overlay_scope(context);
                }
                if (scope_owner != 0) ui_confirmation_overlay_scope_release(scope_owner);
            }
            if (*armed && outermost) ui_confirmation_overlay_scope_finished(token);
            --*depth;
        }
        ~DispatchCleanup() { finish(); }
    } cleanup{&dispatch_depth_, &hooks_, hooks_.context, &scope_armed, token, scope_owner,
              dispatch_depth_ == 1};

    if (cb != nullptr && cb->process != nullptr) cb->process();
    cleanup.finish();
    settle();
}
void PopupHost::dispatch_f3() {
    if (deactivating_ || !main_thread_ || dangling_dispatch_) return;
    if (ui_confirmation_cancel_for_return()) return;
    if (ui_confirmation_consume_return_suppression()) return;
    ++dispatch_depth_;
    const auto* cb = current_callbacks(); if (cb != nullptr && cb->f3 != nullptr) cb->f3();
    --dispatch_depth_;
    if (stack_size_ > 0) {
        const auto* provider = stack_[stack_size_ - 1].provider;
        if (provider->active != nullptr && !provider->active())
            (void)close(provider->panel_id, true);
    }
    settle();
}
void PopupHost::dispatch_f4() {
    if (deactivating_ || !main_thread_ || dangling_dispatch_) return;
    if (ui_confirmation_modal_input_active()) return;
    ++dispatch_depth_;
    const auto* cb = current_callbacks(); if (cb != nullptr && cb->f4 != nullptr) cb->f4();
    --dispatch_depth_;
    settle();
}
uint32_t PopupHost::dispatch_event(uint64_t a, uint64_t b, uint64_t c) {
    if (deactivating_ || !main_thread_ || dangling_dispatch_) return 0;
    if (ui_confirmation_modal_input_active()) {
        return ui_confirmation_dispatch_custom_event(a, b, c);
    }
    ++dispatch_depth_;
    const auto* cb = current_callbacks();
    const uint32_t result = cb != nullptr && cb->event != nullptr ? cb->event(a, b, c) : 0;
    --dispatch_depth_;
    settle();
    return result;
}

const contracts::QolPopupStateHooks* PopupHost::dispatchers_for_test() const { return &kDispatchers; }
const char* PopupHost::current_panel_for_test() const {
    return stack_size_ == 0 ? nullptr : stack_[stack_size_ - 1].provider->panel_id;
}
bool PopupHost::close_pending_for_test() const {
    return pop_pending_ || push_pending_ || close_deferred_;
}
bool PopupHost::dangling_dispatch_for_test() const { return restore_failed_; }
bool PopupHost::pending_deactivate_for_owner(const char* owner) const {
    return owner != nullptr && pending_deactivate_owner_ != nullptr &&
           std::strcmp(owner, pending_deactivate_owner_) == 0;
}
bool PopupHost::active_for_test() const { return stack_size_ != 0; }
uint64_t PopupHost::top_open_generation_for_test() const {
    return stack_size_ == 0 ? 0 : stack_[stack_size_ - 1].open_generation;
}
bool PopupHost::overlay_scope_matches(const void* provider, uint64_t generation) const {
    return !deactivating_ && stack_size_ > 0 &&
        stack_[stack_size_ - 1].provider == provider &&
        stack_[stack_size_ - 1].open_generation == generation;
}
bool PopupHost::custom_backend_active_for_confirmation() const {
    if (deactivating_ || stack_size_ == 0) return false;
    const contracts::PanelProviderSpec* provider = stack_[stack_size_ - 1].provider;
    return provider != nullptr && (provider->active == nullptr || provider->active());
}
bool PopupHost::custom_overlay_scope_identity(const void** provider, uint64_t* generation) const {
    if (provider == nullptr || generation == nullptr || deactivating_ || stack_size_ == 0) {
        return false;
    }
    const contracts::PanelProviderSpec* top = stack_[stack_size_ - 1].provider;
    if (top == nullptr || top->callbacks == nullptr || top->callbacks->process == nullptr ||
        (top->active != nullptr && !top->active()) ||
        stack_[stack_size_ - 1].open_generation == 0) {
        return false;
    }
    *provider = top;
    *generation = stack_[stack_size_ - 1].open_generation;
    return true;
}

bool PopupHost::has_original_popup_baseline() const {
    // 打开模块面板前的游戏 popup 栈基线：>0 表示模块面板叠在原生面板之上。
    return original_popup_count_ > 0;
}

uint64_t PopupHost::allocate_open_generation() {
    if (open_generation_counter_ == UINT64_MAX) return 0;
    return ++open_generation_counter_;
}

bool PopupHost::reopen_item(int index) {
    if (index < 0 || index >= stack_size_) return false;
    StackItem& item = stack_[index];
    if (item.provider == nullptr) return false;
    const uint64_t generation = allocate_open_generation();
    if (generation == 0) return false;
    item.open_generation = generation;
    return item.provider->open == nullptr || item.provider->open();
}

bool ui_panels_overlay_scope_matches(const void* provider, uint64_t generation) {
    return g_dispatch_host != nullptr &&
        g_dispatch_host->overlay_scope_matches(provider, generation);
}

bool ui_panels_custom_backend_active() {
    return g_dispatch_host != nullptr &&
        g_dispatch_host->custom_backend_active_for_confirmation();
}

bool ui_panels_custom_overlay_scope_identity(const void** provider, uint64_t* generation) {
    return g_dispatch_host != nullptr &&
        g_dispatch_host->custom_overlay_scope_identity(provider, generation);
}

bool ui_panels_has_original_popup_baseline() {
    return g_dispatch_host != nullptr && g_dispatch_host->has_original_popup_baseline();
}

}  // namespace qol::features::core_ui
