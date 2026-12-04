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

    // 延迟关闭/还原停滞的逃生上限（按帧泵帧数计）：快照持续失配时守卫会无限重排队，
    // 停滞连续超过该帧数即强制走完关闭（关 provider + 确认栈顶后才补 pop + 清空 close
    // 状态机）。仅作最后看门狗，不是正式收敛路径。
    static constexpr uint32_t kCloseStallFrameLimit = 120;

    // close 等待的墙钟预算（ms）：游戏栈变化可重置帧停滞进度但不能无限延长等待；
    // 超时即走 force_complete_close。时钟钩子不可用时不启用。
    static constexpr uint64_t kCloseWallClockBudgetMs = 5000;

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
    bool snapshot(uint32_t* count, uintptr_t* top_enter_vma);
    // phase 标记本次捕获发生在打开/进入/重开，用于定位自有快照与游戏栈不一致的时机。
    bool capture_owned_popup(const char* phase);
    void log_pop_issued();
    void log_snapshot(const char* event, uint32_t count, uintptr_t top_enter_vma);
    void log_message_level(int32_t level, const char* format, ...);
    void log_debug(const char* format, ...);
    bool debug_enabled() const;
    void log_message(const char* format, ...);
    void log_open_failure(const contracts::PanelProviderSpec& provider, const char* reason);
    const contracts::PanelCallbacks* current_callbacks() const;
    bool close_top();
    void restore_if_idle();
    // 嵌套逻辑切换：不触发游戏 popup 转换，手动调用新顶层的 enter 回调。
    void invoke_enter(const contracts::PanelProviderSpec& provider);
    uint64_t allocate_open_generation();
    bool reopen_item(int index);

    // close 收敛判定：以一次游戏栈快照的 count/top 对照基线/自有快照分类。
    // 机制独立于历史基线：count ≤ 基线深度即自有 popup 必已退出（游戏只能从栈顶弹，
    // 不可能跳过它）；count 相同且 top 与 owned/baseline 都不同视为游戏已接管（启发式）。
    enum class CloseVerdict {
        kHold,            // 自有 popup 仍可能在栈顶：等待 pop 提交
        kRestoreBaseline, // 精确回基线：按既有节奏确认 2 帧后 restore
        kRestoreExited,   // 自有 popup 已退出但上下文已变：立即 restore，不补 pop
        kSuperseded,      // 游戏已接管栈（count 增大或同深换面）：立即 restore，不补 pop
    };
    CloseVerdict classify_close(uint32_t count, uintptr_t top) const;
    // restore 收尾：身份核对交给宿主 SDK 守卫（generation 失配被拒）。失败/被拒不静默
    // 清状态：保留 close_pending_ 与 dangling 标记，等帧泵/看门狗重试。
    bool complete_close_restore(uint32_t game_count, uintptr_t game_top_vma, const char* via);
    // restore 失败/被拒后的隔离标记：记录 entry/state_id/generation/最后 count/top，
    // 并禁用 provider 输入（game 表可能已指向别处，转发有误路由风险）。
    void latch_dangling(uint32_t count, uintptr_t top, const char* reason);
    // 一次 close 周期只武装一次墙钟预算；进度重置不延长（dequeue/close 各等待阶段共用）。
    void arm_close_deadline();
    // 自有 popup 是否仍确认在栈顶（count 与 top 都等于 owned 快照）。snapshot 不可读
    // 或快照失配都返回 false：只能以正向证据补 pop，不盲弹。
    bool own_popup_confirmed_top(uint32_t* count, uintptr_t* top);

    // close 管线本帧末的可观察进度快照：帧泵间完全不变 = 停滞（供逃生路径计数）。
    struct CloseProgress {
        int stack_size;
        uint32_t idle_baseline_pumps;
        bool close_pending;
        bool retry_close_top;
        bool pop_issued;
        bool differs_from(const CloseProgress& other) const {
            return stack_size != other.stack_size ||
                   idle_baseline_pumps != other.idle_baseline_pumps ||
                   close_pending != other.close_pending ||
                   retry_close_top != other.retry_close_top || pop_issued != other.pop_issued;
        }
    };
    // 每次帧泵末调用：close 管线在途且墙钟超预算，或可观察进度连续
    // kCloseStallFrameLimit 帧无变化时强制收尾（force_complete_close）；进度变化只清帧
    // 停滞计数，不延长墙钟预算。
    void track_close_stall();
    // 逃生收尾：补 close 内部栈残留 provider、仅在自有 popup 确认仍在栈顶时补发 pop
    // （pop_issued_ 已发不重复；目标不是栈顶则进入隔离态不误弹游戏 popup）、
    // 身份核对后尽力释放 popup entry、清空全部 close 状态机并记录超限原因与上限值。
    void force_complete_close(const char* reason);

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
    bool close_pending_ = false;
    bool original_popup_snapshot_valid_ = false;
    bool owned_popup_snapshot_valid_ = false;
    bool pop_issued_ = false;
    bool retry_close_top_ = false;
    const char* pending_deactivate_owner_ = nullptr;
    bool pumping_ = false;
    uint32_t idle_baseline_pumps_ = 0;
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
    uint32_t close_stall_frames_ = 0;
    CloseProgress close_stall_progress_{};
    // restore 失败/被拒后的隔离标记：不清状态、禁用 provider 输入，等待身份恢复后重试。
    bool dangling_dispatch_ = false;
    // 墙钟预算截止时刻（now_millis 单调毫秒）；0 = 未武装/时钟不可用。
    uint64_t close_deadline_ms_ = 0;
};

bool ui_panels_overlay_scope_matches(const void* provider, uint64_t generation);
bool ui_panels_custom_backend_active();
bool ui_panels_custom_overlay_scope_identity(const void** provider, uint64_t* generation);
// 无 PopupHost（未绑定/已解绑）时返回 false。
bool ui_panels_has_original_popup_baseline();
}  // namespace qol::features::core_ui
