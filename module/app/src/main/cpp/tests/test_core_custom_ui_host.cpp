#include "plugins/core.custom_ui/panels/host.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

using qol::contracts::PanelCallbacks;
using qol::contracts::PanelProviderSpec;
using qol::contracts::QolPopupStateEntry;
using qol::contracts::QolPopupStateHooks;
using qol::features::core_ui::PopupHost;

namespace {

int g_resolves = 0;
int g_acquires = 0;
int g_acquire_generation = 0;  // 模拟宿主 popup_state_acquire 写入的身份代
int g_restores = 0;
int g_process_calls = 0;
int g_last_process = -1;
int g_last_state_id = -1;
bool g_acquire_ok = true;
bool g_resolve_ok = true;
bool g_restore_ok = true;  // false = 模拟宿主 identity 守卫拒绝（不消耗、不清条目）
bool g_snapshot_ok = true;
int g_snapshot_reads = 0;
bool g_a_active = false;
bool g_b_active = false;
int g_open_a = 0;
int g_open_b = 0;
int g_close_a = 0;
int g_close_b = 0;
bool g_c_active = false;
int g_open_c = 0;
int g_close_c = 0;
int g_slots[5] = {};
uint32_t g_popup_count = 1;
uintptr_t g_popup_top = 0x1234;
uint32_t g_pending_count = 0;
uintptr_t g_pending_top = 0;
int g_logs = 0;
int g_pop_calls = 0;
char g_last_log[256] = {};
bool g_delay_pop = false;
bool g_sticky_delay_pop = false;  // pop 永不提交（看门狗/墙钟场景）
uint32_t g_event_result = 0;
uint64_t g_now_ms = 1000;  // 模拟单调时钟
const QolPopupStateHooks* g_acquired_hooks = nullptr;
bool g_sync_enter_on_push = false;
PopupHost* g_deactivate_during_event = nullptr;

bool resolve_popup(void*, const char*, QolPopupStateEntry* entry) {
    ++g_resolves;
    if (!g_resolve_ok) return false;
    static uint8_t slot[0x40]{};
    entry->slot = slot;
    entry->state_id = 9;
    return true;
}

bool acquire_popup(void*, QolPopupStateEntry* entry, const QolPopupStateHooks* hooks) {
    ++g_acquires;
    if (!g_acquire_ok) return false;
    assert(hooks != nullptr);
    g_acquired_hooks = hooks;
    ++g_acquire_generation;  // 每次成功占用一代：close/reopen 后身份不同
    if (entry != nullptr) entry->generation = static_cast<uint64_t>(g_acquire_generation);
    return true;
}

// 拒绝路径模拟宿主 SDK restore 的 identity 守卫：不写回、不清条目、不计成功 restore。
bool restore_popup(void*, QolPopupStateEntry* entry) {
    if (!g_restore_ok || entry == nullptr || entry->slot == nullptr) return false;
    ++g_restores;
    entry->slot = nullptr;
    entry->state_id = -1;
    entry->generation = 0;
    return true;
}

uint64_t now_millis(void*) { return g_now_ms; }

bool popup_stack_snapshot(void*, uint32_t* count, uintptr_t* top_enter_vma) {
    ++g_snapshot_reads;
    if (!g_snapshot_ok || count == nullptr || top_enter_vma == nullptr) return false;
    *count = g_popup_count;
    *top_enter_vma = g_popup_top;
    return true;
}

void host_log(void*, int32_t, const char* message) {
    ++g_logs;
    if (message != nullptr) std::snprintf(g_last_log, sizeof(g_last_log), "%s", message);
}

bool set_process_info(void*, int32_t process, int32_t state_id) {
    ++g_process_calls;
    g_last_process = process;
    g_last_state_id = state_id;
    if (process == 1) {
        ++g_popup_count;
        g_popup_top = 0x9999;
    } else if (process == 3) {
        ++g_pop_calls;
        if (g_sticky_delay_pop || g_delay_pop) {
            g_delay_pop = false;  // 粘滞延迟：pop 发出但游戏帧不提交，栈保持 owned 快照
        } else if (g_pending_count != 0) {
            g_popup_count = g_pending_count;
            g_popup_top = g_pending_top;
            g_pending_count = 0;
        } else if (g_popup_count > 0) {
            --g_popup_count;
            if (g_popup_count == 1) g_popup_top = 0x1234;
        }
    }
    if (process == 1 && g_sync_enter_on_push && g_acquired_hooks != nullptr) {
        g_acquired_hooks->enter();
    }
    return true;
}

void a_enter() { ++g_slots[0]; }
void a_process() { ++g_slots[1]; }
void a_f3() { ++g_slots[2]; }
void a_f4() { ++g_slots[3]; }
uint32_t a_event(uint64_t, uint64_t, uint64_t) {
    ++g_slots[4];
    if (g_deactivate_during_event != nullptr) {
        PopupHost* host = g_deactivate_during_event;
        g_deactivate_during_event = nullptr;
        assert(host->deactivate_provider("owner.a", true));
        assert(host->close_pending_for_test());
    }
    return 41;
}
void b_enter() { g_slots[0] += 10; }
void b_process() { g_slots[1] += 10; }
void b_f3() { g_slots[2] += 10; }
void b_f4() { g_slots[3] += 10; }
uint32_t b_event(uint64_t, uint64_t, uint64_t) { g_slots[4] += 10; return 42; }

bool open_a() { ++g_open_a; g_a_active = true; return true; }
bool fail_open() { ++g_open_a; return false; }
bool open_b() { ++g_open_b; g_b_active = true; return true; }
bool open_c() { ++g_open_c; g_c_active = true; return true; }
void close_a() { ++g_close_a; g_a_active = false; }
void close_b() { ++g_close_b; g_b_active = false; }
void close_c() { ++g_close_c; g_c_active = false; }
bool active_a() { return g_a_active; }
bool active_b() { return g_b_active; }
bool active_c() { return g_c_active; }
const char* reason() { return nullptr; }

const PanelCallbacks kCallbacksA{a_enter, a_process, a_f3, a_f4, a_event};
const PanelCallbacks kCallbacksB{b_enter, b_process, b_f3, b_f4, b_event};
const PanelProviderSpec kPanelA{"panel.a", "owner.a", open_a, close_a, active_a, reason, &kCallbacksA};
const PanelProviderSpec kPanelB{"panel.b", "owner.b", open_b, close_b, active_b, reason, &kCallbacksB};
const PanelProviderSpec kPanelC{"panel.c", "owner.c", open_c, close_c, active_c, reason, &kCallbacksB};

void reset_fakes() {
    g_resolves = g_acquires = g_restores = 0;
    g_process_calls = 0;
    g_last_process = g_last_state_id = -1;
    g_acquired_hooks = nullptr;
    g_sync_enter_on_push = false;
    g_deactivate_during_event = nullptr;
    g_acquire_ok = g_resolve_ok = g_restore_ok = true;
    g_snapshot_ok = true;
    g_snapshot_reads = 0;
    g_a_active = g_b_active = g_c_active = false;
    g_popup_count = 1;
    g_popup_top = 0x1234;
    g_pending_count = 0;
    g_pending_top = 0;
    g_logs = 0;
    g_pop_calls = 0;
    g_last_log[0] = '\0';
    g_delay_pop = false;
    g_sticky_delay_pop = false;
    g_now_ms = 1000;
    g_acquire_generation = 0;
    g_open_a = g_open_b = g_open_c = g_close_a = g_close_b = g_close_c = 0;
    std::memset(g_slots, 0, sizeof(g_slots));
}

PopupHost make_host() {
    return PopupHost("TEST_POPUP", {nullptr, resolve_popup, acquire_popup, restore_popup,
                                     set_process_info, popup_stack_snapshot, host_log,
                                     nullptr, nullptr, nullptr, nullptr, now_millis});
}

}  // namespace

int main() {
    reset_fakes();
    auto host = make_host();
    assert(host.open(kPanelA, true));
    assert(host.open(kPanelA, true));
    assert(g_open_a == 1 && g_resolves == 1 && g_acquires == 1);
    assert(g_process_calls == 1 && g_last_process == 1 && g_last_state_id == 9);
    const auto* dispatch = host.dispatchers_for_test();
    dispatch->enter(); dispatch->process(); dispatch->f3(); dispatch->f4();
    assert(dispatch->event(1, 2, 3) == 41);
    assert(g_slots[0] == 1 && g_slots[1] == 1 && g_slots[2] == 1 && g_slots[3] == 1 && g_slots[4] == 1);

    assert(host.open(kPanelB, true));
    assert(g_close_a == 0 && g_open_b == 1 && g_acquires == 1);
    assert(g_popup_count == 2 && g_process_calls == 1);
    assert(g_a_active && g_b_active);
    assert(host.open(kPanelC, true));
    assert(g_close_b == 0 && g_open_c == 1 && host.current_panel_for_test() == "panel.c");
    dispatch->enter();
    assert(g_slots[0] == 31);
    assert(host.close("panel.c", true));
    assert(g_close_c == 1 && g_open_b == 2 && host.current_panel_for_test() == "panel.b");
    assert(host.close("panel.b", true));
    assert(g_close_b == 1 && g_open_a == 2 && host.current_panel_for_test() == "panel.a");
    assert(g_close_a == 0 && g_a_active && g_popup_count == 2 && g_process_calls == 1);

    assert(host.close("panel.a", true));
    assert(!host.close("panel.a", true));
    assert(g_restores == 0 && host.close_pending_for_test());
    assert(host.pump(true));
    assert(g_restores == 0 && g_last_process == 3);
    assert(host.pump(true));
    assert(host.pump(true));
    assert(g_restores == 1 && !host.close_pending_for_test());
    assert(host.open(kPanelA, true) && g_acquires == 2);
    assert(host.close("panel.a", true) && g_restores == 1);
    assert(host.pump(true)); assert(host.pump(true)); assert(host.pump(true));
    assert(host.pump(true));
    assert(g_restores == 2 && !host.close_pending_for_test());

    reset_fakes();
    auto unexpected_stack = make_host();
    assert(unexpected_stack.open(kPanelA, true));
    g_popup_count = 3;
    g_popup_top = 0x7777;
    assert(unexpected_stack.close("panel.a", true));
    assert(unexpected_stack.active_for_test() && g_close_a == 0);
    const int unexpected_process_calls = g_process_calls;
    assert(unexpected_stack.pump(true));
    assert(unexpected_stack.active_for_test() && g_restores == 0);
    assert(g_process_calls == unexpected_process_calls);

    reset_fakes();
    auto baseline_snapshot_failed = make_host();
    g_snapshot_ok = false;
    assert(!baseline_snapshot_failed.open(kPanelA, true));
    assert(!baseline_snapshot_failed.active_for_test());
    assert(g_close_a == 0 && g_restores == 0 && g_process_calls == 0);

    reset_fakes();
    // 非主线程 open 必须失败，且不得读取游戏 popup 栈快照。
    auto off_main = make_host();
    assert(!off_main.open(kPanelA, false));
    assert(!off_main.active_for_test());
    assert(g_snapshot_reads == 0 && g_process_calls == 0 && g_resolves == 0);
    assert(!off_main.close("panel.a", false));
    assert(!off_main.deactivate_provider("owner.a", false));
    assert(g_snapshot_reads == 0);

    reset_fakes();
    auto deactivate_top = make_host();
    assert(deactivate_top.open(kPanelA, true));
    assert(deactivate_top.open(kPanelB, true));
    assert(deactivate_top.deactivate_provider("owner.b", true));
    assert(std::strcmp(deactivate_top.current_panel_for_test(), "panel.a") == 0);
    assert(g_close_b == 1 && g_open_a == 2 && g_restores == 0);

    reset_fakes();
    auto deactivate_non_top = make_host();
    assert(deactivate_non_top.open(kPanelA, true));
    assert(deactivate_non_top.open(kPanelB, true));
    assert(deactivate_non_top.deactivate_provider("owner.a", true));
    assert(std::strcmp(deactivate_non_top.current_panel_for_test(), "panel.b") == 0);
    assert(g_close_b == 0 && g_restores == 0);
    assert(deactivate_non_top.deactivate_provider("owner.a", true));
    assert(deactivate_non_top.current_panel_for_test() != nullptr);

    reset_fakes();
    auto deactivate_last = make_host();
    assert(deactivate_last.open(kPanelA, true));
    assert(deactivate_last.deactivate_provider("owner.a", true));
    assert(!deactivate_last.active_for_test() && deactivate_last.close_pending_for_test());
    assert(deactivate_last.pump(true)); assert(deactivate_last.pump(true));
    assert(deactivate_last.pump(true));
    assert(g_close_a == 1 && g_restores == 1);
    assert(g_popup_count == 1 && g_popup_top == 0x1234);

    reset_fakes();
    auto retry_snapshot_deactivate = make_host();
    assert(retry_snapshot_deactivate.open(kPanelA, true));
    g_snapshot_ok = false;
    assert(retry_snapshot_deactivate.deactivate_provider("owner.a", true));
    assert(retry_snapshot_deactivate.pending_deactivate_for_owner("owner.a"));
    assert(retry_snapshot_deactivate.active_for_test());
    assert(g_close_a == 0 && g_restores == 0);
    g_snapshot_ok = true;
    assert(retry_snapshot_deactivate.pump(true));
    assert(retry_snapshot_deactivate.pump(true));
    assert(retry_snapshot_deactivate.pump(true));
    assert(!retry_snapshot_deactivate.active_for_test());
    assert(!retry_snapshot_deactivate.close_pending_for_test());
    assert(g_close_a == 1 && g_restores == 1);

    reset_fakes();
    auto retry_snapshot_close = make_host();
    assert(retry_snapshot_close.open(kPanelA, true));
    g_snapshot_ok = false;
    assert(retry_snapshot_close.close("panel.a", true));
    assert(retry_snapshot_close.active_for_test());
    assert(g_close_a == 0 && g_restores == 0);
    g_snapshot_ok = true;
    assert(retry_snapshot_close.pump(true));
    assert(retry_snapshot_close.pump(true));
    assert(retry_snapshot_close.pump(true));
    assert(!retry_snapshot_close.active_for_test());
    assert(g_close_a == 1 && g_restores == 1);

    reset_fakes();
    // 原生面板先占一层，模块设置弹层再压在其上；deactivate 只 pop 模块 entry。
    g_popup_count = 2;
    g_popup_top = 0x5678;
    auto native_under_module = make_host();
    assert(native_under_module.open(kPanelA, true));
    assert(g_popup_count == 3 && g_popup_top == 0x9999);
    g_delay_pop = true;
    assert(native_under_module.deactivate_provider("owner.a", true));
    assert(native_under_module.close_pending_for_test() && g_restores == 0);
    assert(g_popup_count == 3 && g_popup_top == 0x9999);
    const int one_pop_only = g_process_calls;
    assert(!native_under_module.deactivate_provider("owner.a", true));
    assert(g_process_calls == one_pop_only && g_restores == 0);
    // 游戏帧提交一次 pop 后，原生面板仍在栈顶，才能还原 host hook。
    g_popup_count = 2;
    g_popup_top = 0x5678;
    assert(native_under_module.pump(true));
    assert(g_restores == 0 && native_under_module.close_pending_for_test());
    assert(native_under_module.pump(true));
    assert(g_restores == 1 && !native_under_module.close_pending_for_test());
    assert(g_popup_count == 2 && g_popup_top == 0x5678);

    reset_fakes();
    auto delayed_pop = make_host();
    assert(delayed_pop.open(kPanelA, true));
    // 模拟一次 pop 已发起但游戏帧尚未提交：旧模块 entry 仍在栈顶。
    g_delay_pop = true;
    assert(delayed_pop.deactivate_provider("owner.a", true));
    assert(g_restores == 0 && delayed_pop.close_pending_for_test());
    assert(g_popup_count == 2 && g_popup_top == 0x9999);
    g_popup_count = 1;
    g_popup_top = 0x1234;
    assert(delayed_pop.pump(true));
    assert(g_restores == 0 && delayed_pop.close_pending_for_test());
    assert(delayed_pop.pump(true));
    assert(g_restores == 1 && !delayed_pop.close_pending_for_test());

    reset_fakes();
    auto strict_snapshot = make_host();
    assert(strict_snapshot.open(kPanelA, true));
    g_delay_pop = true;
    assert(strict_snapshot.close("panel.a", true));
    assert(strict_snapshot.pump(true));
    assert(g_restores == 0 && strict_snapshot.close_pending_for_test());
    g_popup_count = 1;
    g_popup_top = 0x1234;
    assert(strict_snapshot.pump(true));
    assert(g_restores == 0 && strict_snapshot.close_pending_for_test());
    assert(strict_snapshot.pump(true));
    assert(g_restores == 1 && !strict_snapshot.close_pending_for_test());

    reset_fakes();
    // P3b 逃生路径一：close 时游戏栈与 owned 快照持续失配 → close 无限重排队；停滞连续
    // kCloseStallFrameLimit 帧后强制收尾：补 close + 尽力释放 popup entry + 清空状态机。
    // 补 pop 前必须确认自有 popup 仍在栈顶：count>owned（被游戏 popup 覆盖）→ 隔离态
    // 不补 pop，避免把游戏自有面板误弹掉。
    auto stall_escape = make_host();
    assert(stall_escape.open(kPanelA, true));
    g_popup_count = 3;
    g_popup_top = 0x7777;
    assert(stall_escape.close("panel.a", true));
    assert(stall_escape.active_for_test() && g_close_a == 0);
    int stall_pumps = 0;
    while (stall_escape.close_pending_for_test() &&
           stall_pumps < PopupHost::kCloseStallFrameLimit * 2) {
        assert(stall_escape.pump(true));
        ++stall_pumps;
    }
    // 第 1 帧泵记录停滞基线，其后每帧 +1 → 强制发生在第 limit+1 帧（有界，不无限循环）。
    assert(stall_pumps == PopupHost::kCloseStallFrameLimit + 1);
    assert(!stall_escape.active_for_test() && !stall_escape.close_pending_for_test());
    assert(g_close_a == 1);
    assert(g_pop_calls == 0 && g_last_process == 1);  // 目标不是栈顶：不补 pop（隔离态）
    assert(g_restores == 1);                          // popup entry 尽力释放
    assert(std::strstr(g_last_log, "close force-complete") != nullptr &&
           std::strstr(g_last_log, "panel=panel.a") != nullptr &&
           std::strstr(g_last_log, "limit=120") != nullptr &&
           std::strstr(g_last_log, "pop=0") != nullptr);
    // 收尾后状态干净：继续泵帧无额外 close/pop。
    assert(stall_escape.pump(true));
    assert(g_close_a == 1 && g_pop_calls == 0 && !stall_escape.close_pending_for_test());

    reset_fakes();
    // P3b 逃生路径二：pop 已发出但游戏持续不提交（栈一直等于 owned 快照）→ 帧停滞
    // 看门狗强制收尾；pop 已发不重发，entry 释放，状态机清空。
    auto pop_stall = make_host();
    assert(pop_stall.open(kPanelA, true));
    g_sticky_delay_pop = true;
    assert(pop_stall.close("panel.a", true));
    assert(!pop_stall.active_for_test() && pop_stall.close_pending_for_test());
    assert(g_close_a == 1 && g_pop_calls == 1);
    stall_pumps = 0;
    while (pop_stall.close_pending_for_test() &&
           stall_pumps < PopupHost::kCloseStallFrameLimit * 2) {
        assert(pop_stall.pump(true));
        ++stall_pumps;
    }
    assert(stall_pumps == PopupHost::kCloseStallFrameLimit + 1);
    assert(!pop_stall.close_pending_for_test() && g_restores == 1);
    assert(g_pop_calls == 1 && g_last_process == 3);  // pop 恰发一次，不重复
    assert(std::strstr(g_last_log, "close force-complete") != nullptr &&
           std::strstr(g_last_log, "limit=120") != nullptr);
    assert(pop_stall.pump(true));
    assert(g_pop_calls == 1 && !pop_stall.close_pending_for_test());

    reset_fakes();
    auto deactivate_after_close = make_host();
    assert(deactivate_after_close.open(kPanelA, true));
    assert(deactivate_after_close.close("panel.a", true));
    assert(!deactivate_after_close.deactivate_provider("owner.a", true));
    assert(deactivate_after_close.pump(true));
    assert(deactivate_after_close.pump(true));
    assert(deactivate_after_close.pump(true));
    assert(g_close_a == 1 && g_restores == 1);

    reset_fakes();
    auto deactivate_during_callback = make_host();
    assert(deactivate_during_callback.open(kPanelA, true));
    g_deactivate_during_event = &deactivate_during_callback;
    assert(deactivate_during_callback.dispatchers_for_test()->event(0, 0, 0) == 41);
    assert(g_close_a == 1 && g_restores == 0);
    assert(deactivate_during_callback.close_pending_for_test());
    assert(deactivate_during_callback.pump(true));
    assert(deactivate_during_callback.pump(true));
    assert(deactivate_during_callback.pump(true));
    assert(g_restores == 1);

    reset_fakes();
    auto deactivate_host = make_host();
    assert(deactivate_host.open(kPanelA, true));
    deactivate_host.deactivate(true);
    deactivate_host.deactivate(true);
    assert(deactivate_host.pump(true));
    assert(deactivate_host.pump(true)); assert(deactivate_host.pump(true));
    assert(!deactivate_host.active_for_test() && g_close_a == 1 && g_restores == 1);

    reset_fakes();
    auto deactivate_custom_ui = make_host();
    assert(deactivate_custom_ui.open(kPanelA, true));
    assert(deactivate_custom_ui.open(kPanelB, true));
    const int process_calls_before_deactivate = g_process_calls;
    deactivate_custom_ui.deactivate(true);
    assert(deactivate_custom_ui.pump(true));
    assert(g_process_calls == process_calls_before_deactivate + 1);
    assert(g_last_process == 3 && g_popup_count == 1 && g_popup_top == 0x1234);
    assert(deactivate_custom_ui.pump(true));
    assert(deactivate_custom_ui.pump(true));
    assert(g_close_a == 1 && g_close_b == 1 && g_restores == 1);

    reset_fakes();
    auto synchronous = make_host();
    g_sync_enter_on_push = true;
    assert(synchronous.open(kPanelA, true));
    assert(g_slots[0] == 1);

    reset_fakes();
    auto failed = make_host();
    g_acquire_ok = false;
    assert(!failed.open(kPanelA, true));
    assert(g_open_a == 0 && g_restores == 0 && !failed.active_for_test());

    reset_fakes();
    auto ui_failure = make_host();
    const PanelProviderSpec failed_ui{"panel.fail", "owner.fail", fail_open, close_a, active_a,
                                      reason, &kCallbacksA};
    assert(!ui_failure.open(failed_ui, true));
    assert(!ui_failure.active_for_test() && g_restores == 0 && g_close_a == 0);
    assert(ui_failure.pump(true)); assert(ui_failure.pump(true)); assert(ui_failure.pump(true));
    assert(g_restores == 1);

    reset_fakes();
    auto empty = make_host();
    const PanelProviderSpec no_callbacks{"panel.empty", "owner.empty", open_a, close_a, active_a, reason, nullptr};
    assert(empty.open(no_callbacks, true));
    assert(g_resolves == 0 && g_acquires == 0 && g_process_calls == 0);
    empty.dispatchers_for_test()->enter();
    assert(g_slots[0] == 0);
    empty.deactivate(true);
    assert(empty.pump(true));
    assert(g_restores == 0 && !empty.active_for_test());

    // Provider 失效但栈顶仍在：再次 open 必须先移除残留栈顶，不能静默返回。
    reset_fakes();
    auto stale = make_host();
    assert(stale.open(kPanelA, true));
    stale.dispatchers_for_test()->enter();
    g_a_active = false;
    assert(!stale.open(kPanelA, true) && g_close_a == 1);
    for (int i = 0; i < 5 && stale.close_pending_for_test(); ++i) (void)stale.pump(true);
    assert(!stale.close_pending_for_test());
    assert(stale.open(kPanelA, true) && g_open_a == 2);

    // enter 回调未把 provider 置为 active：宿主应关闭该面板，避免不可见面板吞输入。
    reset_fakes();
    auto failed_enter = make_host();
    assert(failed_enter.open(kPanelA, true));
    g_a_active = false;
    failed_enter.dispatchers_for_test()->enter();
    assert(g_close_a == 1 && !failed_enter.active_for_test());

    reset_fakes();
    // 缺陷现场回归（04:47:40 item_editor）：pop 已提交，但游戏在下层换了自己的面板
    // （count==基线深度、top≠基线）。旧实现要求 count+top 精确等于基线 → 120 帧 stall
    // 强制收尾；现在按「自有 popup 已退出」立即 restore，try_complete_close_now 同帧收口。
    auto top_swapped = make_host();
    assert(top_swapped.open(kPanelA, true));
    assert(top_swapped.close("panel.a", true));  // pop 已发并提交：count 2→1
    g_popup_count = 1;
    g_popup_top = 0x14b330;
    assert(top_swapped.try_complete_close_now());
    assert(g_restores == 1 && !top_swapped.close_pending_for_test());
    assert(g_pop_calls == 1);  // 不补发 pop：游戏新面板不被误弹
    assert(g_popup_count == 1 && g_popup_top == 0x14b330);
    assert(top_swapped.open(kPanelA, true));  // 收尾后可立即重开（新 acquire）
    assert(g_acquires == 2);

    reset_fakes();
    // 同一现场的帧泵路径：一次 pump 即收口，不等 120 帧。
    auto top_swapped_pump = make_host();
    assert(top_swapped_pump.open(kPanelA, true));
    assert(top_swapped_pump.close("panel.a", true));
    g_popup_count = 1;
    g_popup_top = 0x14c720;
    assert(top_swapped_pump.pump(true));
    assert(g_restores == 1 && !top_swapped_pump.close_pending_for_test());
    assert(g_pop_calls == 1);

    reset_fakes();
    // close 后游戏开新 popup（superseded 启发式）：count 相同且 top 与 owned/baseline
    // 都不同，或 count 增大 → 立即收尾，不补 pop，游戏新 popup 保持打开。
    auto superseded_same_depth = make_host();
    assert(superseded_same_depth.open(kPanelA, true));
    assert(superseded_same_depth.close("panel.a", true));
    g_popup_count = 2;
    g_popup_top = 0xABCD;
    assert(superseded_same_depth.pump(true));
    assert(g_restores == 1 && !superseded_same_depth.close_pending_for_test());
    assert(g_pop_calls == 1 && g_popup_top == 0xABCD);

    reset_fakes();
    auto superseded_count_grown = make_host();
    assert(superseded_count_grown.open(kPanelA, true));
    assert(superseded_count_grown.close("panel.a", true));
    g_popup_count = 3;
    g_popup_top = 0x7777;
    assert(superseded_count_grown.pump(true));
    assert(g_restores == 1 && !superseded_count_grown.close_pending_for_test());
    assert(g_pop_calls == 1);

    reset_fakes();
    // count 归零（转场清栈）：自有 popup 必已退出，一次 pump 收口。
    auto stack_cleared = make_host();
    assert(stack_cleared.open(kPanelA, true));
    assert(stack_cleared.close("panel.a", true));
    g_popup_count = 0;
    g_popup_top = 0;
    assert(stack_cleared.pump(true));
    assert(g_restores == 1 && !stack_cleared.close_pending_for_test());
    assert(g_pop_calls == 1);

    reset_fakes();
    // restore 失败保留 dangling：不清状态、provider 输入被禁用、失败详情（state_id/
    // generation/count/top）写入 W 日志；恢复后重试收敛并解除隔离。
    auto dangling = make_host();
    assert(dangling.open(kPanelA, true));
    assert(dangling.close("panel.a", true));  // pop 已发并提交
    g_restore_ok = false;
    assert(dangling.pump(true));  // 基线确认第 1 帧（尚未尝试 restore）
    assert(dangling.pump(true));  // 第 2 帧 → restore 被拒 → dangling
    assert(g_restores == 0 && dangling.close_pending_for_test());
    assert(dangling.dangling_dispatch_for_test());
    const int event_slots_before = g_slots[4];
    assert(dangling.dispatchers_for_test()->event(0, 0, 0) == 0);  // 输入被禁用
    assert(g_slots[4] == event_slots_before);
    assert(std::strstr(g_last_log, "fail restore") != nullptr &&
           std::strstr(g_last_log, "state_id=9") != nullptr &&
           std::strstr(g_last_log, "gen=") != nullptr);
    g_restore_ok = true;
    assert(dangling.try_complete_close_now());  // 恢复后立即收口（打开/输入前的快速路径）
    assert(g_restores == 1 && !dangling.close_pending_for_test());
    assert(!dangling.dangling_dispatch_for_test());

    reset_fakes();
    // identity 失效不 restore：宿主守卫一直拒绝时，close_pending_/entry 占用不被静默
    // 清空（fail-closed），看门狗窗口反复重试而不误写回；身份恢复后才能收口。
    auto identity_watchdog = make_host();
    assert(identity_watchdog.open(kPanelA, true));
    g_restore_ok = false;
    assert(identity_watchdog.close("panel.a", true));
    int identity_pumps = 0;
    while (identity_watchdog.close_pending_for_test() &&
           identity_pumps < PopupHost::kCloseStallFrameLimit * 3) {
        assert(identity_watchdog.pump(true));
        ++identity_pumps;
    }
    assert(identity_watchdog.close_pending_for_test() &&
           identity_watchdog.dangling_dispatch_for_test());
    assert(g_restores == 0 && g_popup_count == 1);
    g_restore_ok = true;
    assert(identity_watchdog.try_complete_close_now());
    assert(g_restores == 1 && !identity_watchdog.close_pending_for_test());
    assert(!identity_watchdog.dangling_dispatch_for_test());

    reset_fakes();
    // 墙钟预算：pop 延迟不提交时等待被墙钟截止（游戏栈变化可重置帧停滞进度但不能
    // 无限延长），超时走 force_complete_close 且不重发 pop。
    auto deadline = make_host();
    assert(deadline.open(kPanelA, true));
    g_sticky_delay_pop = true;
    assert(deadline.close("panel.a", true));
    assert(deadline.close_pending_for_test() && g_pop_calls == 1);
    g_now_ms += PopupHost::kCloseWallClockBudgetMs + 1;
    assert(deadline.pump(true));
    assert(!deadline.close_pending_for_test() && g_restores == 1);
    assert(g_pop_calls == 1 && g_last_process == 3);  // 看门狗不重发 pop
    assert(std::strstr(g_last_log, "close force-complete") != nullptr &&
           std::strstr(g_last_log, "wall_clock_deadline") != nullptr);

    reset_fakes();
    // close 后立即 reopen 同一面板：新 acquire 带新身份代，再次 close 正常收敛。
    auto reopen = make_host();
    assert(reopen.open(kPanelA, true));
    assert(reopen.close("panel.a", true));
    assert(reopen.try_complete_close_now());  // pop 提交后立即收尾
    assert(g_restores == 1 && g_acquires == 1);
    assert(reopen.open(kPanelA, true));
    assert(g_acquires == 2 && g_acquire_generation == 2);  // 新占用 = 新身份代
    assert(reopen.close("panel.a", true));
    for (int i = 0; i < 5 && reopen.close_pending_for_test(); ++i) (void)reopen.pump(true);
    assert(!reopen.close_pending_for_test() && g_restores == 2);
    assert(g_pop_calls == 2);

    reset_fakes();
    // 转场中 deactivate 另一 owner：close 在途时只返回未完成，不干扰本 owner 收敛。
    auto cross_owner = make_host();
    assert(cross_owner.open(kPanelA, true));
    assert(cross_owner.close("panel.a", true));  // owner.a 关闭在途（pop 已发）
    assert(!cross_owner.deactivate_provider("owner.b", true));
    assert(cross_owner.close_pending_for_test() && g_close_b == 0);
    for (int i = 0; i < 5 && cross_owner.close_pending_for_test(); ++i) (void)cross_owner.pump(true);
    assert(!cross_owner.close_pending_for_test() && g_restores == 1 && g_close_b == 0);
}
