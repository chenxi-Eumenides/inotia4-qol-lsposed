#pragma once

#include <cstdint>

#include "../../../contracts/host_sdk.h"
#include "../../../contracts/panels.h"

namespace qol::features::core_ui {

struct PopupHostHooks {
    void* context;
    bool (*resolve)(void* context, const char* symbol, contracts::QolPopupStateEntry* entry);
    bool (*acquire)(void* context, contracts::QolPopupStateEntry* entry,
                    const contracts::QolPopupStateHooks* hooks);
    bool (*restore)(void* context, contracts::QolPopupStateEntry* entry);
    bool (*set_process_info)(void* context, int32_t process, int32_t state_id);
    bool (*popup_stack_snapshot)(void* context, uint32_t* count, uintptr_t* top_enter_vma);
    bool (*popup_stack_rows)(void* context, uintptr_t* rows, uint32_t capacity,
                             uint32_t* count);
    void (*log)(void* context, int32_t level, const char* message);
    bool (*begin_overlay_scope)(void* context, uint64_t token, const void* provider,
                                uint64_t generation);
    void (*end_overlay_scope)(void* context);
    // Optional proactive LCD snapshot (GRP_SaveLCD) after a new provider enters the stack.
    void (*save_lcd)(void* context);
    // Optional debug gate: 返回非 0 才允许 D 级诊断日志格式化（关闭时零格式化开销）。
    int32_t (*debug_enabled)(void* context);
    // Optional monotonic clock (ms)：close 等待的墙钟预算（kCloseWallClockBudgetMs）。
    // 不可用（nullptr / 返回 0）时只按帧泵停滞看门狗收敛。
    uint64_t (*now_millis)(void* context);
};

class PopupHost {
public:
    static constexpr int kStackCapacity = 8;

    PopupHost(const char* popup_symbol, PopupHostHooks hooks);
    PopupHost(const char* popup_symbol, const contracts::QolHostSdk* sdk);
    ~PopupHost();
    PopupHost(const PopupHost&) = delete;
    PopupHost& operator=(const PopupHost&) = delete;

    enum class OpenOutcome : uint8_t { kFailed = 0, kOpened = 1, kQueued = 2, kRetryable = 3 };
    OpenOutcome open_ex(const contracts::PanelProviderSpec& provider, bool main_thread);
    bool open(const contracts::PanelProviderSpec& provider, bool main_thread);
    bool close(const char* panel_id, bool main_thread);
    bool deactivate_provider(const char* owner, bool main_thread);
    bool owns_callbacks(const contracts::PanelProviderSpec& provider) const;
    void deactivate(bool main_thread);
    // Runs outside popup callbacks; restores only after the current provider is inactive.
    bool pump(bool main_thread);
    // 打开/输入前尝试同步收尾已完成的 close：自有 popup 已确认退出（或游戏栈精确回基线）
    // 且 pop 已发出时，立即释放 popup entry，不再要求历史基线是唯一出口。只做状态收尾，
    // 不创建控件。
    bool try_complete_close_now();

    // 宿主内部栈顶是否仍是该面板：close() 返回 true 但栈顶未变 = 延迟关闭已排队
    // （快照守卫），面板尚未真正关闭；调用方（panels/stack）据此不提前弹自己的栈记录。
    bool top_is(const char* panel_id) const;
    // push 命令仍在队列（或等待 pop 落地后补发 push）、provider 尚未 enter：
    // 逻辑栈不能把它当成 stale provider 剔除。
    bool is_opening(const char* panel_id) const;

    const contracts::QolPopupStateHooks* dispatchers_for_test() const;
    const char* current_panel_for_test() const;
    bool close_pending_for_test() const;
    bool pending_deactivate_for_owner(const char* owner) const;
    bool active_for_test() const;
    // restore 曾失败/被拒（身份失配等）后仍未收敛：provider 输入被禁用，等待重试。
    bool dangling_dispatch_for_test() const;
    uint64_t top_open_generation_for_test() const;
    bool overlay_scope_matches(const void* provider, uint64_t generation) const;
    bool custom_backend_active_for_confirmation() const;
    bool custom_overlay_scope_identity(const void** provider, uint64_t* generation) const;
    // 快照中是否存在原生面板基线（打开模块面板前游戏 popup 栈非空）。原生面板之上打开
    // 模块面板时，nav 的 Auto 模式据此显示返回箭头而不是关闭 X。
    bool has_original_popup_baseline() const;
    void dispatch_enter();
    void dispatch_process();
    void dispatch_f3();
    void dispatch_f4();
    uint32_t dispatch_event(uint64_t a, uint64_t b, uint64_t c);

private:
    struct StackItem {
        const contracts::PanelProviderSpec* provider = nullptr;
        uint64_t open_generation = 0;
    };

    bool ensure_popup(const contracts::PanelProviderSpec& provider);
    struct RowView {
        bool available = false;
        uint32_t count = 0;
        int32_t our_index = -1;
        bool our_top = false;
    };
    RowView scan_rows();
    uintptr_t our_enter() const;
    void settle();
    bool enqueue_push();
    bool enqueue_pop();
    void release_lease_if_safe(const char* reason);
    bool snapshot(uint32_t* count, uintptr_t* top_enter_vma);
    void log_snapshot(const char* event, uint32_t count, uintptr_t top_enter_vma);
    void log_message_level(int32_t level, const char* format, ...);
    void log_debug(const char* format, ...);
    bool debug_enabled() const;
    void log_message(const char* format, ...);
    void log_open_failure(const contracts::PanelProviderSpec& provider, const char* reason);
    void log_open_deferred(const contracts::PanelProviderSpec& provider, const char* reason);
    const contracts::PanelCallbacks* current_callbacks() const;
    // 嵌套逻辑切换：不触发游戏 popup 转换，手动调用新顶层的 enter 回调。
    void invoke_enter(const contracts::PanelProviderSpec& provider);
    uint64_t allocate_open_generation();
    bool reopen_item(int index);

    const char* popup_symbol_;
    PopupHostHooks hooks_;
    contracts::QolPopupStateEntry popup_entry_{};
    const contracts::PanelProviderSpec* pending_provider_ = nullptr;
    StackItem stack_[kStackCapacity]{};
    int stack_size_ = 0;
    uint32_t dispatch_depth_ = 0;
    uint64_t open_generation_counter_ = 0;
    uint32_t original_popup_count_ = 0;
    uintptr_t original_popup_top_vma_ = 0;
    uint32_t owned_popup_count_ = 0;
    uintptr_t owned_popup_top_vma_ = 0;
    uint32_t last_logged_popup_count_ = UINT32_MAX;
    uintptr_t last_logged_popup_top_vma_ = UINTPTR_MAX;
    bool acquired_ = false;
    bool push_pending_ = false;
    bool pop_pending_ = false;
    // 栈中已有 provider 等待 pop 落地后才发 native push。
    bool push_wanted_ = false;
    bool close_deferred_ = false;
    // 可重试 open 原因去重日志：同一原因持续阻塞时不逐帧刷屏。
    const char* last_open_deferred_reason_ = nullptr;
    bool restore_failed_ = false;
    bool close_pending_ = false;
    bool original_popup_snapshot_valid_ = false;
    bool owned_popup_snapshot_valid_ = false;
    bool pop_issued_ = false;
    bool retry_close_top_ = false;
    const char* pending_deactivate_owner_ = nullptr;
    bool pumping_ = false;
    bool deactivating_ = false;
    bool main_thread_ = false;
    uint32_t process_dispatch_count_ = 0;
    int last_open_stack_size_ = -1;
    bool last_open_main_thread_ = false;
    bool last_open_deactivating_ = false;
    bool last_open_close_pending_ = false;
    bool last_snapshot_log_valid_ = false;
    bool last_snapshot_log_ok_ = false;
    uint32_t last_snapshot_log_count_ = 0;
    uintptr_t last_snapshot_log_top_vma_ = 0;
    // restore 失败/被拒后的隔离标记：不清状态、禁用 provider 输入，等待身份恢复后重试。
    bool dangling_dispatch_ = false;
    // 墙钟预算截止时刻（now_millis 单调毫秒）；0 = 未武装/时钟不可用。
};

bool ui_panels_overlay_scope_matches(const void* provider, uint64_t generation);
bool ui_panels_custom_backend_active();
bool ui_panels_custom_overlay_scope_identity(const void** provider, uint64_t* generation);
// 无 PopupHost（未绑定/已解绑）时返回 false。
bool ui_panels_has_original_popup_baseline();
}  // namespace qol::features::core_ui
