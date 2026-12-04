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
                               sdk_popup_stack_snapshot, sdk_log, sdk_begin_overlay_scope,
                               sdk_end_overlay_scope, sdk_save_lcd, sdk_debug_enabled,
                               sdk_now_millis}) {}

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

bool PopupHost::open(const contracts::PanelProviderSpec& provider, bool main_thread) {
    main_thread_ = main_thread;
    if (last_open_main_thread_ != main_thread || last_open_deactivating_ != deactivating_ ||
        last_open_close_pending_ != close_pending_ || last_open_stack_size_ != stack_size_) {
        char message[144]{};
        std::snprintf(message, sizeof(message),
                      "open conditions main_thread=%d deactivating=%d close_pending=%d stack_size=%d",
                      main_thread ? 1 : 0, deactivating_ ? 1 : 0, close_pending_ ? 1 : 0,
                      stack_size_);
        log_message_level(0, message);
        last_open_main_thread_ = main_thread;
        last_open_deactivating_ = deactivating_;
        last_open_close_pending_ = close_pending_;
        last_open_stack_size_ = stack_size_;
    }
    if (!main_thread || deactivating_ || provider.panel_id == nullptr || provider.open == nullptr ||
        provider.close == nullptr || close_pending_) {
        log_open_failure(provider, "open_precondition_rejected");
        return false;
    }
    if (stack_size_ > 0 && std::strcmp(stack_[stack_size_ - 1].provider->panel_id,
                                       provider.panel_id) == 0) {
        const auto* top = stack_[stack_size_ - 1].provider;
        if (top->active == nullptr || top->active()) return true;
        // Provider 已失效但宿主栈仍残留：先移除不可见栈顶，再允许本次重新打开。
        if (stack_size_ != 1 || !close_top() || close_pending_) return false;
    }
    if (stack_size_ >= kStackCapacity) {
        log_open_failure(provider, "stack_capacity");
        return false;
    }
    const uint64_t open_generation = allocate_open_generation();
    if (open_generation == 0) {
        log_open_failure(provider, "generation_unavailable");
        return false;
    }
    if (!acquired_) {
        original_popup_snapshot_valid_ = snapshot(&original_popup_count_, &original_popup_top_vma_);
        if (!original_popup_snapshot_valid_) {
            log_open_failure(provider, "baseline_snapshot_unavailable");
            return false;
        }
        log_snapshot("open-baseline", original_popup_count_, original_popup_top_vma_);
    }
    if (!ensure_popup(provider)) {
        if (!acquired_) original_popup_snapshot_valid_ = false;
        return false;
    }

    const contracts::PanelProviderSpec* previous = stack_size_ == 0 ? nullptr : stack_[stack_size_ - 1].provider;
    stack_[stack_size_].provider = &provider;
    stack_[stack_size_].open_generation = open_generation;
    ++stack_size_;
    if (!provider.open()) {
        log_open_failure(provider, "provider_rejected");
        if (provider.active != nullptr && provider.active()) provider.close();
        --stack_size_;
        stack_[stack_size_] = {};
        if (previous != nullptr) (void)reopen_item(stack_size_ - 1);
        if (stack_size_ == 0 && acquired_) {
            close_pending_ = true;
            pending_provider_ = &provider;
            arm_close_deadline();
        }
        restore_if_idle();
        return false;
    }
    if (stack_size_ == 1 && has_callbacks(provider) &&
        !hooks_.set_process_info(hooks_.context, 1, popup_entry_.state_id)) {
        log_open_failure(provider, "process_info_rejected");
        if (provider.close != nullptr) provider.close();
        --stack_size_;
        stack_[stack_size_] = {};
        if (previous != nullptr) {
            stack_[stack_size_++].provider = previous;
            (void)reopen_item(stack_size_ - 1);
            if (has_callbacks(*previous)) {
                (void)hooks_.set_process_info(hooks_.context, 1, popup_entry_.state_id);
            }
        } else if (acquired_) {
            close_pending_ = true;
            pending_provider_ = &provider;
            arm_close_deadline();
        }
        restore_if_idle();
        return false;
    }
    // 嵌套：共享的原始 popup 不转换，手动进入新顶层，父面板保持原状。
    if (stack_size_ > 1 && has_callbacks(provider)) {
        invoke_enter(provider);
        // 嵌套 enter 是同步的：失败时（如组件回调内创建被拒）不得把非激活面板留在栈顶，
        // 否则它会吞掉输入并让界面看似卡死。顶层面板的 enter 由游戏稍后回调，不能在此判活。
        if (provider.active != nullptr && !provider.active()) {
            log_open_failure(provider, "provider_inactive_after_enter");
            if (provider.close != nullptr) provider.close();
            --stack_size_;
            stack_[stack_size_] = {};
            if (previous != nullptr) {
                (void)reopen_item(stack_size_ - 1);
                if (has_callbacks(*previous)) invoke_enter(*previous);
            }
            return false;
        }
    }
    if (has_callbacks(provider) && !capture_owned_popup("open")) {
        log_open_failure(provider, "owned_snapshot_unavailable");
        provider.close();
        --stack_size_;
        stack_[stack_size_] = {};
        close_pending_ = true;
        pending_provider_ = &provider;
        arm_close_deadline();
        log_message("owned popup snapshot unavailable; restore held pending");
        return false;
    }
    // Newly opened panel: snapshot the pre-panel screen so its first RestoreLCD frame shows it.
    if (hooks_.save_lcd != nullptr) hooks_.save_lcd(hooks_.context);
    log_message("panel open panel=%s owner=%s result=opened",
                provider.panel_id, provider.owner == nullptr ? "none" : provider.owner);
    return true;
}

bool PopupHost::close_top() {
    if (stack_size_ == 0) return false;
    const contracts::PanelProviderSpec* previous = stack_[stack_size_ - 1].provider;
    uint32_t current_count = 0;
    uintptr_t current_top_vma = 0;
    if (has_callbacks(*previous) && original_popup_snapshot_valid_ && stack_size_ == 1 &&
        (!snapshot(&current_count, &current_top_vma) || !owned_popup_snapshot_valid_ ||
         current_count != owned_popup_count_ || current_top_vma != owned_popup_top_vma_)) {
        close_pending_ = true;
        retry_close_top_ = true;
        pending_provider_ = previous;
        arm_close_deadline();
        log_message("close queued panel=%s snapshot_valid=%d owned_valid=%d current=%u/0x%lx owned=%u/0x%lx",
                    previous->panel_id, original_popup_snapshot_valid_ ? 1 : 0,
                    owned_popup_snapshot_valid_ ? 1 : 0, current_count,
                    static_cast<unsigned long>(current_top_vma), owned_popup_count_,
                    static_cast<unsigned long>(owned_popup_top_vma_));
        return true;
    }
    if (previous->close != nullptr) previous->close();
    stack_[--stack_size_] = {};
    if (stack_size_ > 0) {
        const contracts::PanelProviderSpec* restored = stack_[stack_size_ - 1].provider;
        if (!reopen_item(stack_size_ - 1)) return false;
        if (has_callbacks(*restored)) (void)capture_owned_popup("reopen");
        // 逻辑回到父面板：不 pop 游戏栈，手动重新进入父面板刷新其状态。
        if (has_callbacks(*restored)) invoke_enter(*restored);
    } else if (acquired_) {
        close_pending_ = true;
        pending_provider_ = previous;
        idle_baseline_pumps_ = 0;
        arm_close_deadline();
        // 关闭真正的收尾是让游戏 pop 掉本面板。旧实现把 pop 留到下一帧 pump 的
        // restore_if_idle；若游戏在加载/转场中忽略了一次帧泵调用，栈顶就一直留着，
        // open 因 close_pending_ 被拒，只能等 stall 超时。这里在 f3/back/close 的
        // 同一输入调用栈内直接发 pop，保证关闭在该事件内生效。
        // 到达此分支时快照必与 owned 一致（失配已在上方排队），即自有 popup 确认在栈顶，
        // 补 pop 不会误弹他方面板。
        if (hooks_.set_process_info != nullptr &&
            hooks_.set_process_info(hooks_.context, 3, 0)) {
            pop_issued_ = true;
            log_message("close pop issued panel=%s owner=%s",
                        previous != nullptr && previous->panel_id != nullptr
                            ? previous->panel_id : "none",
                        previous != nullptr && previous->owner != nullptr
                            ? previous->owner : "none");
        } else {
            log_message_level(2, "close pop rejected panel=%s owner=%s reason=process_info_rejected",
                              previous != nullptr && previous->panel_id != nullptr
                                  ? previous->panel_id : "none",
                              previous != nullptr && previous->owner != nullptr
                                  ? previous->owner : "none");
        }
    }
    return true;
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

bool PopupHost::close(const char* panel_id, bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread || panel_id == nullptr || stack_size_ == 0 || deactivating_) return false;
    if (std::strcmp(stack_[stack_size_ - 1].provider->panel_id, panel_id) != 0) return false;
    return close_top();
}

bool PopupHost::deactivate_provider(const char* owner, bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread || owner == nullptr || owner[0] == '\0' || deactivating_) return false;

    int first_index = -1;
    bool removes_top = false;
    for (int i = 0; i < stack_size_; ++i) {
        const contracts::PanelProviderSpec* provider = stack_[i].provider;
        if (provider != nullptr && provider->owner != nullptr &&
            std::strcmp(provider->owner, owner) == 0) {
            if (first_index < 0) first_index = i;
            removes_top = i == stack_size_ - 1;
        }
    }
    if (first_index < 0) {
        restore_if_idle();
        return !close_pending_;
    }

    const contracts::PanelProviderSpec* removed = stack_[stack_size_ - 1].provider;
    if (removes_top && stack_size_ == 1 && has_callbacks(*removed) && original_popup_snapshot_valid_) {
        uint32_t current_count = 0;
        uintptr_t current_top_vma = 0;
        if (!snapshot(&current_count, &current_top_vma) || !owned_popup_snapshot_valid_ ||
            current_count != owned_popup_count_ || current_top_vma != owned_popup_top_vma_) {
            close_pending_ = true;
            pending_deactivate_owner_ = owner;
            pending_provider_ = removed;
            arm_close_deadline();
            log_message("deactivate queued snapshot unavailable owner=%s panel=%s",
                        owner, removed->panel_id);
            return true;
        }
    }
    if (removes_top && removed->close != nullptr && removed->active != nullptr && removed->active()) {
        removed->close();
    }

    for (int i = 0; i < stack_size_;) {
        const contracts::PanelProviderSpec* provider = stack_[i].provider;
        if (provider != nullptr && provider->owner != nullptr &&
            std::strcmp(provider->owner, owner) == 0) {
            for (int j = i; j + 1 < stack_size_; ++j) stack_[j] = stack_[j + 1];
            stack_[--stack_size_] = {};
        } else {
            ++i;
        }
    }

    if (removes_top && stack_size_ > 0) {
        const contracts::PanelProviderSpec* restored = stack_[stack_size_ - 1].provider;
        if (!reopen_item(stack_size_ - 1)) return false;
        if (has_callbacks(*restored)) (void)capture_owned_popup("reopen");
        if (has_callbacks(*restored)) invoke_enter(*restored);
        return true;
    }
    if (removes_top && acquired_) {
        close_pending_ = true;
        pending_provider_ = removed;
        idle_baseline_pumps_ = 0;
        arm_close_deadline();
        return true;
    }
    restore_if_idle();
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
    if (acquired_) {
        close_pending_ = true;
        pending_provider_ = nullptr;
        arm_close_deadline();
    }
    restore_if_idle();
}

bool PopupHost::try_complete_close_now() {
    if (!close_pending_ || stack_size_ != 0 || !pop_issued_ || !original_popup_snapshot_valid_) {
        return false;
    }
    if (pending_provider_ != nullptr && pending_provider_->active != nullptr &&
        pending_provider_->active()) {
        return false;
    }
    uint32_t game_count = 0;
    uintptr_t game_top_vma = 0;
    if (!snapshot(&game_count, &game_top_vma)) return false;
    // 不再要求历史基线是唯一出口：自有 popup 已确认退出（count ≤ 基线深度 / count 归零）
    // 或游戏已接管栈（count 增大 / 同深换面）时同样立即收尾，避免 close 不收敛让
    // open 永远排队。kHold（pop 尚未提交）保持等待。
    if (classify_close(game_count, game_top_vma) == CloseVerdict::kHold) return false;
    return complete_close_restore(game_count, game_top_vma, "open_flush");
}

// restore 收尾：写回 0x40 快照并清空 close 状态机。宿主 SDK restore 带 identity 守卫
// （generation 失配被拒），这里把失败/被拒转为 dangling 隔离而不是静默清状态。
bool PopupHost::complete_close_restore(uint32_t game_count, uintptr_t game_top_vma,
                                       const char* via) {
    if (popup_entry_.slot == nullptr || hooks_.restore == nullptr ||
        !hooks_.restore(hooks_.context, &popup_entry_)) {
        latch_dangling(game_count, game_top_vma, "restore_refused");
        return false;
    }
    dangling_dispatch_ = false;
    if (hooks_.log != nullptr) {
        char message[192]{};
        std::snprintf(message, sizeof(message),
                      "restore complete internal_stack=%d game_popup_count=%u top_enter_vma=0x%lx via=%s",
                      stack_size_, game_count, static_cast<unsigned long>(game_top_vma),
                      via == nullptr ? "none" : via);
        hooks_.log(hooks_.context, 1, message);
    }
    acquired_ = false;
    close_pending_ = false;
    original_popup_snapshot_valid_ = false;
    owned_popup_snapshot_valid_ = false;
    pop_issued_ = false;
    pending_provider_ = nullptr;
    idle_baseline_pumps_ = 0;
    close_stall_frames_ = 0;
    close_stall_progress_ = CloseProgress{};
    close_deadline_ms_ = 0;
    popup_entry_ = {};
    popup_entry_.state_id = -1;
    return true;
}

void PopupHost::latch_dangling(uint32_t count, uintptr_t top, const char* reason) {
    dangling_dispatch_ = true;
    // 不静默清状态：保留 acquired_/close_pending_/popup_entry_，帧泵与看门狗会以新的
    // 预算窗口重试。W 级带 entry 身份与最后快照，供真机取证。
    log_message_level(2, "fail restore panel=%s reason=%s state_id=%d gen=%llu count=%u top=0x%lx baseline=%u/0x%lx",
                      pending_provider_ != nullptr && pending_provider_->panel_id != nullptr
                          ? pending_provider_->panel_id : "none",
                      reason == nullptr ? "unknown" : reason,
                      popup_entry_.state_id,
                      static_cast<unsigned long long>(popup_entry_.generation),
                      count, static_cast<unsigned long>(top),
                      original_popup_count_, static_cast<unsigned long>(original_popup_top_vma_));
}

void PopupHost::arm_close_deadline() {
    // 一次 close 周期只武装一次：游戏栈变化可重置帧停滞进度，但不能无限延长等待。
    if (close_deadline_ms_ != 0 || hooks_.now_millis == nullptr) return;
    const uint64_t now = hooks_.now_millis(hooks_.context);
    if (now == 0) return;
    close_deadline_ms_ = now + kCloseWallClockBudgetMs;
}

bool PopupHost::own_popup_confirmed_top(uint32_t* count, uintptr_t* top) {
    uint32_t current_count = 0;
    uintptr_t current_top_vma = 0;
    if (count != nullptr) *count = current_count;
    if (top != nullptr) *top = current_top_vma;
    if (!owned_popup_snapshot_valid_ || !snapshot(&current_count, &current_top_vma)) return false;
    if (count != nullptr) *count = current_count;
    if (top != nullptr) *top = current_top_vma;
    // 只有 count 与 top 都等于 owned 快照才认定自有 popup 仍在栈顶：补 pop 只能以
    // 正向证据为前提，否则会把游戏自有面板误弹掉。
    return current_count == owned_popup_count_ && current_top_vma == owned_popup_top_vma_;
}

PopupHost::CloseVerdict PopupHost::classify_close(uint32_t count, uintptr_t top) const {
    const uint32_t baseline_count = original_popup_count_;
    const uintptr_t baseline_top = original_popup_top_vma_;
    // count 归零：栈已空，自有 popup 必已退出（基线非空时属于上下文变更）。
    if (count == 0 && top == 0 && baseline_count != 0) return CloseVerdict::kRestoreExited;
    // 精确回基线：既有收敛节奏（连续 2 帧确认后 restore）。
    if (count == baseline_count && top == baseline_top) return CloseVerdict::kRestoreBaseline;
    // count ≤ 基线深度：游戏只能从栈顶弹，不可能跳过自有 popup → 它必已退出。
    // 基线深度但 top 已换 = 游戏在下层换了自己的面板：不等历史基线，立即收尾。
    if (count <= baseline_count) return CloseVerdict::kRestoreExited;
    if (owned_popup_snapshot_valid_) {
        // count 增大：游戏在自有 popup 之上/同深开了新 popup，已接管上下文（启发式）。
        if (count > owned_popup_count_) return CloseVerdict::kSuperseded;
        // count 相同且 top 与 owned/baseline 都不同：同深换面，自有 popup 已不在（启发式）。
        if (count == owned_popup_count_ && top != owned_popup_top_vma_ && top != baseline_top) {
            return CloseVerdict::kSuperseded;
        }
    }
    // 其余情况（count/top 均等于 owned 等）：自有 popup 仍可能在栈顶，等待 pop 提交。
    return CloseVerdict::kHold;
}

bool PopupHost::pump(bool main_thread) {
    main_thread_ = main_thread;
    if (!main_thread) return false;
    if (pending_deactivate_owner_ != nullptr) {
        const char* owner = pending_deactivate_owner_;
        pending_deactivate_owner_ = nullptr;
        close_pending_ = false;
        pending_provider_ = nullptr;
        (void)deactivate_provider(owner, true);
    } else if (retry_close_top_) {
        retry_close_top_ = false;
        close_pending_ = false;
        pending_provider_ = nullptr;
        (void)close_top();
    }
    pumping_ = true;
    restore_if_idle();
    pumping_ = false;
    track_close_stall();
    return true;
}

void PopupHost::track_close_stall() {
    const bool close_in_flight = close_pending_ || retry_close_top_;
    if (!close_in_flight) {
        close_stall_frames_ = 0;
        close_stall_progress_ = CloseProgress{};
        return;
    }
    // 墙钟预算：游戏栈变化可重置下面的帧停滞进度，但不能无限延长 close 等待。
    if (close_deadline_ms_ != 0 && hooks_.now_millis != nullptr) {
        const uint64_t now = hooks_.now_millis(hooks_.context);
        if (now != 0 && now >= close_deadline_ms_) {
            force_complete_close("wall_clock_deadline");
            return;
        }
    }
    const CloseProgress current{stack_size_, idle_baseline_pumps_, close_pending_,
                                retry_close_top_, pop_issued_};
    if (current.differs_from(close_stall_progress_)) {
        // 任一可观察进度变化（关闭完成、pop 发出、基线确认帧推进等）→ 重计停滞。
        close_stall_progress_ = current;
        close_stall_frames_ = 0;
        return;
    }
    if (++close_stall_frames_ < kCloseStallFrameLimit) return;
    force_complete_close("stall_timeout");
}

void PopupHost::force_complete_close(const char* reason) {
    const contracts::PanelProviderSpec* pending = pending_provider_;
    char panel_name[64] = "none";
    if (pending != nullptr && pending->panel_id != nullptr) {
        std::snprintf(panel_name, sizeof(panel_name), "%s", pending->panel_id);
    }
    // 内部栈残留的 provider 一律补 close（close 约定幂等）；此时游戏栈状态不可信，
    // 不能再等快照一致。
    while (stack_size_ > 0) {
        const contracts::PanelProviderSpec* provider = stack_[--stack_size_].provider;
        stack_[stack_size_] = {};
        if (provider != nullptr && provider->close != nullptr) provider->close();
    }
    // pop 只补发一次：restore 阶段已发过的（pop_issued_）不重复。未发过时必须确认
    // 自有 popup 仍在栈顶才补发；否则进入隔离态（不 pop），避免把游戏自有面板误弹掉。
    bool popped = pop_issued_;
    if (!pop_issued_) {
        if (own_popup_confirmed_top(nullptr, nullptr)) {
            popped = hooks_.set_process_info != nullptr &&
                     hooks_.set_process_info(hooks_.context, 3, 0);
        } else {
            uint32_t current_count = 0;
            uintptr_t current_top_vma = 0;
            (void)snapshot(&current_count, &current_top_vma);
            log_message_level(2, "close quarantine panel=%s reason=pop_target_not_top current=%u/0x%lx owned=%u/0x%lx baseline=%u/0x%lx",
                              panel_name, current_count,
                              static_cast<unsigned long>(current_top_vma),
                              owned_popup_count_,
                              static_cast<unsigned long>(owned_popup_top_vma_),
                              original_popup_count_,
                              static_cast<unsigned long>(original_popup_top_vma_));
        }
        pop_issued_ = true;  // 已发或隔离：都不再重试 pop
    }
    // popup entry 释放走带 identity 守卫的 restore：身份失配被拒时保留状态不静默清，
    // dangling 标记隔离 provider 输入，等下一个预算窗口重试。
    if (acquired_ && popup_entry_.slot != nullptr && hooks_.restore != nullptr &&
        !hooks_.restore(hooks_.context, &popup_entry_)) {
        latch_dangling(original_popup_count_, original_popup_top_vma_, "force_restore_refused");
        idle_baseline_pumps_ = 0;
        close_stall_frames_ = 0;
        close_stall_progress_ = CloseProgress{};
        arm_close_deadline();
        return;
    }
    dangling_dispatch_ = false;
    const char* owner = pending != nullptr && pending->owner != nullptr ? pending->owner :
        (pending_deactivate_owner_ != nullptr ? pending_deactivate_owner_ : "none");
    log_message_level(2, "close force-complete panel=%s stall_frames=%u limit=%u pop=%d owner=%s reason=%s",
                      panel_name, close_stall_frames_, kCloseStallFrameLimit,
                      popped ? 1 : 0, owner, reason == nullptr ? "stall_timeout" : reason);
    acquired_ = false;
    close_pending_ = false;
    retry_close_top_ = false;
    original_popup_snapshot_valid_ = false;
    owned_popup_snapshot_valid_ = false;
    pop_issued_ = false;
    pending_provider_ = nullptr;
    pending_deactivate_owner_ = nullptr;
    idle_baseline_pumps_ = 0;
    close_stall_frames_ = 0;
    close_stall_progress_ = CloseProgress{};
    close_deadline_ms_ = 0;
    popup_entry_ = {};
    popup_entry_.state_id = -1;
}

void PopupHost::restore_if_idle() {
    if (!pumping_ || !close_pending_ || dispatch_depth_ != 0) return;
    if (stack_size_ != 0) return;
    if (pending_provider_ != nullptr && pending_provider_->active != nullptr &&
        pending_provider_->active()) return;
    if (!original_popup_snapshot_valid_) {
        const contracts::PanelProviderSpec* pending = pending_provider_;
        log_message_level(2, "restore held pending reason=baseline_snapshot_unavailable panel=%s owner=%s",
                          pending != nullptr && pending->panel_id != nullptr ? pending->panel_id : "none",
                          pending != nullptr && pending->owner != nullptr ? pending->owner :
                              (pending_deactivate_owner_ != nullptr ? pending_deactivate_owner_ : "none"));
        return;
    }
    uint32_t game_count = 0;
    uintptr_t game_top_vma = 0;
    if (!snapshot(&game_count, &game_top_vma)) {
        idle_baseline_pumps_ = 0;
        return;
    }
    switch (classify_close(game_count, game_top_vma)) {
        case CloseVerdict::kHold: {
            idle_baseline_pumps_ = 0;
            if (pop_issued_) return;
            // pop 尚未发出：仅在自有 popup 确认仍在栈顶时发（deactivate 路径不直接发 pop）。
            if (owned_popup_snapshot_valid_ && game_count == owned_popup_count_ &&
                game_top_vma == owned_popup_top_vma_) {
                pop_issued_ = hooks_.set_process_info != nullptr &&
                              hooks_.set_process_info(hooks_.context, 3, 0);
                if (!pop_issued_) return;
                idle_baseline_pumps_ = 0;
                log_message_level(0, "pop issued; restore deferred to a later frame");
            } else {
                const contracts::PanelProviderSpec* pending = pending_provider_;
                log_message_level(2, "restore held pending reason=game_stack_unexpected current=%u/0x%lx owned_valid=%d owned=%u/0x%lx baseline=%u/0x%lx panel=%s owner=%s",
                            game_count, static_cast<unsigned long>(game_top_vma),
                            owned_popup_snapshot_valid_ ? 1 : 0, owned_popup_count_,
                            static_cast<unsigned long>(owned_popup_top_vma_),
                            original_popup_count_, static_cast<unsigned long>(original_popup_top_vma_),
                            pending != nullptr && pending->panel_id != nullptr ? pending->panel_id : "none",
                            pending != nullptr && pending->owner != nullptr ? pending->owner :
                                (pending_deactivate_owner_ != nullptr ? pending_deactivate_owner_ : "none"));
            }
            return;
        }
        case CloseVerdict::kRestoreBaseline:
            if (++idle_baseline_pumps_ < 2) return;
            break;
        case CloseVerdict::kRestoreExited:
            // 自有 popup 已退出但上下文已变（游戏在下层换了面板/清栈）：基线不可达，
            // 不等历史基线、不补 pop，立即收尾。
            pop_issued_ = true;
            log_message_level(2, "restore exited-context current=%u/0x%lx baseline=%u/0x%lx panel=%s",
                              game_count, static_cast<unsigned long>(game_top_vma),
                              original_popup_count_,
                              static_cast<unsigned long>(original_popup_top_vma_),
                              pending_provider_ != nullptr && pending_provider_->panel_id != nullptr
                                  ? pending_provider_->panel_id : "none");
            break;
        case CloseVerdict::kSuperseded:
            // 自定义面板关闭后，游戏可能先打开新的自有 popup（商店/设置等）。此时 owned 快照
            // 已不可能回到基线；继续挂起会吞掉输入并让界面看似卡死。放弃 restore 等待，
            // 不补 pop（新 popup 保持打开），立即收尾。
            pop_issued_ = true;
            log_message_level(2, "restore superseded by game popup current=%u/0x%lx owned=%u/0x%lx baseline=%u/0x%lx panel=%s",
                              game_count, static_cast<unsigned long>(game_top_vma),
                              owned_popup_count_,
                              static_cast<unsigned long>(owned_popup_top_vma_),
                              original_popup_count_,
                              static_cast<unsigned long>(original_popup_top_vma_),
                              pending_provider_ != nullptr && pending_provider_->panel_id != nullptr
                                  ? pending_provider_->panel_id : "none");
            break;
    }
    complete_close_restore(game_count, game_top_vma, "frame_pump");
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

bool PopupHost::capture_owned_popup(const char* phase) {
    const char* phase_name = phase == nullptr ? "none" : phase;
    owned_popup_snapshot_valid_ = snapshot(&owned_popup_count_, &owned_popup_top_vma_);
    if (owned_popup_snapshot_valid_) {
        log_debug("capture owner=popup phase=%s count=%u top=0x%lx baseline=%u/0x%lx",
                  phase_name, owned_popup_count_,
                  static_cast<unsigned long>(owned_popup_top_vma_), original_popup_count_,
                  static_cast<unsigned long>(original_popup_top_vma_));
        pop_issued_ = false;
        log_snapshot("owned-entry", owned_popup_count_, owned_popup_top_vma_);
    } else {
        // 打开路径的捕获失败已由 log_open_failure 记录；其余路径由 restore 的 W 汇总，
        // 这里只留 D 级定位信息，避免同一失败出现两个等级。
        log_debug("fail capture owner=popup phase=%s reason=snapshot_unavailable", phase_name);
    }
    return owned_popup_snapshot_valid_;
}

void PopupHost::log_pop_issued() {
    uint32_t count = original_popup_count_;
    uintptr_t top_vma = original_popup_top_vma_;
    (void)snapshot(&count, &top_vma);
    log_snapshot("pop-issued", count, top_vma);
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
    if (stack_size_ > 0 && current_callbacks() != nullptr && current_callbacks()->enter != nullptr) {
        (void)capture_owned_popup("enter");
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
            (void)close_top();
        }
    }
    restore_if_idle();
}
void PopupHost::dispatch_process() {
    if (deactivating_ || !main_thread_ || dangling_dispatch_) return;
    if (stack_size_ > 0 && current_callbacks() != nullptr && original_popup_snapshot_valid_ &&
        owned_popup_snapshot_valid_ && owned_popup_count_ == original_popup_count_ &&
        owned_popup_top_vma_ == original_popup_top_vma_) {
        uint32_t current_count = 0;
        uintptr_t current_top_vma = 0;
        if (snapshot(&current_count, &current_top_vma) &&
            (current_count != original_popup_count_ ||
             current_top_vma != original_popup_top_vma_)) {
            owned_popup_count_ = current_count;
            owned_popup_top_vma_ = current_top_vma;
            pop_issued_ = false;
            log_snapshot("owned-entry", owned_popup_count_, owned_popup_top_vma_);
        }
    }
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
    restore_if_idle();
    // restore 可能因游戏 popup 变化而挂起；每帧推进 stall 计数，避免没有下一次
    // dispatch_enter 时 close_pending_ 永久不收敛（表现为关闭自定义面板后输入被吞）。
    track_close_stall();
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
        if (provider->active != nullptr && !provider->active()) (void)close_top();
    }
    restore_if_idle();
}
void PopupHost::dispatch_f4() {
    if (deactivating_ || !main_thread_ || dangling_dispatch_) return;
    if (ui_confirmation_modal_input_active()) return;
    ++dispatch_depth_;
    const auto* cb = current_callbacks(); if (cb != nullptr && cb->f4 != nullptr) cb->f4();
    --dispatch_depth_;
    restore_if_idle();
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
    restore_if_idle();
    return result;
}

const contracts::QolPopupStateHooks* PopupHost::dispatchers_for_test() const { return &kDispatchers; }
const char* PopupHost::current_panel_for_test() const {
    return stack_size_ == 0 ? nullptr : stack_[stack_size_ - 1].provider->panel_id;
}
bool PopupHost::close_pending_for_test() const { return close_pending_; }
bool PopupHost::dangling_dispatch_for_test() const { return dangling_dispatch_; }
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
