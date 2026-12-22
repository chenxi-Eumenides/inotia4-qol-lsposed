// infra/scheduler.h host 单测：
// 覆盖注册/注销/容量/空 handler、interval 归一与 count 递减、按帧去重、
// handler 返回 false 自动注销、注册顺序派发、点位隔离、reset、未注入帧号跳过。

#include "infra/scheduler.h"
#include "infra/runtime.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    if (cond) ++g_pass; \
    else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

using qol::infra::FramePoint;
using qol::infra::FrameTaskId;
using qol::infra::scheduler_add;
using qol::infra::scheduler_dispatch;
using qol::infra::scheduler_remove;
using qol::infra::scheduler_reset_for_test;
using qol::infra::scheduler_task_count;

namespace {

int64_t g_frame = -1;
int64_t fake_clock() { return g_frame; }

void reset_all(int64_t frame) {
    scheduler_reset_for_test();
    g_frame = frame;
    qol::infra::runtime_init(qol::infra::Clock{&fake_clock});
}

int g_calls = 0;
int64_t g_last_frame = 0;

bool counting_handler(int64_t frame, void* ctx) {
    (void)ctx;
    ++g_calls;
    g_last_frame = frame;
    return true;
}

bool once_handler(int64_t frame, void* ctx) {
    (void)frame;
    (void)ctx;
    ++g_calls;
    return false;
}

char g_order[16] = {};
int g_order_n = 0;

void push_order(char c) {
    if (g_order_n < 15) g_order[g_order_n++] = c;
    g_order[g_order_n] = '\0';
}

bool order_a(int64_t, void*) { push_order('A'); return true; }
bool order_b(int64_t, void*) { push_order('B'); return true; }
bool order_c(int64_t, void*) { push_order('C'); return true; }
bool order_d(int64_t, void*) { push_order('D'); return true; }

int g_render_calls = 0;
int g_logic_calls = 0;
bool render_handler(int64_t, void*) { ++g_render_calls; return true; }
bool logic_handler(int64_t, void*) { ++g_logic_calls; return true; }

int g_rb_i1 = 0;
int g_rb_i4 = 0;
int g_rb_finite = 0;
int g_rb_logic = 0;
bool rb_interval1(int64_t, void*) { ++g_rb_i1; return true; }
bool rb_interval4(int64_t, void*) { ++g_rb_i4; return true; }
bool rb_finite(int64_t, void*) { ++g_rb_finite; return true; }
bool rb_logic(int64_t, void*) { ++g_rb_logic; return true; }

void test_add_remove_and_invalid() {
    reset_all(1);
    CHECK(scheduler_add(FramePoint::kRenderPre, nullptr, nullptr, 1, 0) == 0);
    CHECK(scheduler_add(static_cast<FramePoint>(7), counting_handler, nullptr, 1, 0) == 0);

    const FrameTaskId id = scheduler_add(FramePoint::kRenderPre, counting_handler, nullptr, 1, 0);
    CHECK(id != 0);
    CHECK(scheduler_task_count(FramePoint::kRenderPre) == 1);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 0);

    CHECK(scheduler_remove(id));
    CHECK(!scheduler_remove(id));  // 已注销
    CHECK(!scheduler_remove(0));   // 无效 id
    CHECK(scheduler_task_count(FramePoint::kRenderPre) == 0);
}

void test_capacity_128() {
    reset_all(-1);
    FrameTaskId ids[128] = {};
    for (uint32_t i = 0; i < 128; ++i) {
        ids[i] = scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 1, 0);
        CHECK(ids[i] != 0);
    }
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 128);
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 1, 0) == 0);  // 满
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 128);
    // 释放一个后可以再注册。
    CHECK(scheduler_remove(ids[64]));
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 127);
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 1, 0) != 0);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 128);
}

void test_interval_and_frame_dedupe() {
    reset_all(-1);
    g_calls = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 3, 0) != 0);

    // 未注入帧号（-1）与帧号 0：跳过派发。
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 0);
    g_frame = 0;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 0);

    // 首个派发周期必触发；同一帧号不重复派发。
    g_frame = 1;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 1);
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 1);

    // interval=3：下一次到期为 1+3=4。
    g_frame = 2;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 1);
    g_frame = 3;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 1);
    g_frame = 4;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 2);
    CHECK(g_last_frame == 4);

    // interval 归一：0/负值视为 1（每帧）。
    reset_all(-1);
    g_calls = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 0, 0) != 0);
    g_frame = 1;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 1);
    g_frame = 2;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 2);

    reset_all(-1);
    g_calls = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, -5, 0) != 0);
    g_frame = 1;
    scheduler_dispatch(FramePoint::kLogicPre);
    g_frame = 2;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 2);
}

void test_count_decrement_and_auto_remove() {
    reset_all(-1);
    g_calls = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 1, 2) != 0);

    g_frame = 1;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 1);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 1);

    g_frame = 2;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 2);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 0);  // count 耗尽自动注销

    g_frame = 3;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 2);
}

void test_handler_false_auto_remove() {
    reset_all(-1);
    g_calls = 0;
    CHECK(scheduler_add(FramePoint::kRenderPre, once_handler, nullptr, 1, 0) != 0);
    g_frame = 1;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_calls == 1);
    CHECK(scheduler_task_count(FramePoint::kRenderPre) == 0);

    g_frame = 2;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_calls == 1);
}

void test_dispatch_order_is_registration_order() {
    reset_all(-1);
    g_order[0] = '\0';
    g_order_n = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, order_a, nullptr, 1, 0) != 0);
    const FrameTaskId b = scheduler_add(FramePoint::kLogicPre, order_b, nullptr, 1, 0);
    CHECK(scheduler_add(FramePoint::kLogicPre, order_c, nullptr, 1, 0) != 0);

    g_frame = 1;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(std::strcmp(g_order, "ABC") == 0);

    // 删除中间任务后补一个：保序，新任务排在末尾。
    CHECK(scheduler_remove(b));
    CHECK(scheduler_add(FramePoint::kLogicPre, order_d, nullptr, 1, 0) != 0);
    g_order[0] = '\0';
    g_order_n = 0;
    g_frame = 2;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(std::strcmp(g_order, "ACD") == 0);
}

void test_point_isolation() {
    reset_all(-1);
    g_render_calls = 0;
    g_logic_calls = 0;
    CHECK(scheduler_add(FramePoint::kRenderPre, render_handler, nullptr, 1, 0) != 0);
    CHECK(scheduler_add(FramePoint::kLogicPre, logic_handler, nullptr, 1, 0) != 0);
    CHECK(scheduler_task_count(FramePoint::kRenderPre) == 1);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 1);

    g_frame = 1;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_render_calls == 1);
    CHECK(g_logic_calls == 0);

    g_frame = 2;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_logic_calls == 1);
    CHECK(g_render_calls == 1);

    scheduler_dispatch(static_cast<FramePoint>(9));  // 越界点位：无副作用
    CHECK(g_render_calls == 1);
    CHECK(g_logic_calls == 1);
}

void test_frame_rollback_rebase() {
    // interval=1 与 interval=4 推进到稳态（4690 时 interval=4 的 next_frame=4693）后回退到 4623。
    reset_all(-1);
    g_rb_i1 = 0;
    g_rb_i4 = 0;
    CHECK(scheduler_add(FramePoint::kRenderPre, rb_interval1, nullptr, 1, 0) != 0);
    CHECK(scheduler_add(FramePoint::kRenderPre, rb_interval4, nullptr, 4, 0) != 0);

    g_frame = 4685;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 1);
    CHECK(g_rb_i4 == 1);  // 首个派发周期必触发，interval=4 next=4689

    for (int64_t f = 4686; f <= 4689; ++f) {
        g_frame = f;
        scheduler_dispatch(FramePoint::kRenderPre);
    }
    CHECK(g_rb_i1 == 5);
    CHECK(g_rb_i4 == 2);  // 4689 触发，next=4693

    g_frame = 4690;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 6);
    CHECK(g_rb_i4 == 2);

    // 回退到 4623：interval=1 在首个有效帧运行一次；重复同帧不重复运行。
    g_frame = 4623;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 7);
    CHECK(g_rb_i4 == 2);
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 7);
    CHECK(g_rb_i4 == 2);

    // interval=4 保留剩余 3 帧等待：4623 计第 1、4625 计第 3。
    g_frame = 4624;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 8);
    CHECK(g_rb_i4 == 2);

    g_frame = 4625;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 9);
    CHECK(g_rb_i4 == 3);

    // 回退后继续递增：next_frame 正常重置为 4625+4=4629。
    for (int64_t f = 4626; f <= 4628; ++f) {
        g_frame = f;
        scheduler_dispatch(FramePoint::kRenderPre);
    }
    CHECK(g_rb_i4 == 3);
    g_frame = 4629;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i4 == 4);
    CHECK(g_rb_i1 == 13);
}

void test_frame_rollback_finite_count() {
    reset_all(-1);
    g_rb_finite = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, rb_finite, nullptr, 1, 2) != 0);

    g_frame = 100;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_rb_finite == 1);

    g_frame = 90;  // 回退后首个有效帧仍触发第二次并自动注销
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_rb_finite == 2);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 0);

    g_frame = 91;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_rb_finite == 2);
}

void test_frame_rollback_point_isolation() {
    reset_all(-1);
    g_rb_i1 = 0;
    g_rb_logic = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, rb_logic, nullptr, 24, 0) != 0);
    CHECK(scheduler_add(FramePoint::kRenderPre, rb_interval1, nullptr, 1, 0) != 0);

    // kLogicPre 在 4600 启动（next=4624）；kRenderPre 在 4690 启动后回退。
    g_frame = 4600;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_rb_logic == 1);
    g_frame = 4690;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 1);
    g_frame = 4623;
    scheduler_dispatch(FramePoint::kRenderPre);
    CHECK(g_rb_i1 == 2);
    CHECK(g_rb_logic == 1);

    // kRenderPre 的回退不重基准 kLogicPre：4623 不触发，4624 才触发。
    g_frame = 4623;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_rb_logic == 1);
    g_frame = 4624;
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_rb_logic == 2);
}

void test_reset_for_test() {
    reset_all(1);
    CHECK(scheduler_add(FramePoint::kRenderPre, counting_handler, nullptr, 1, 0) != 0);
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 1, 0) != 0);
    CHECK(scheduler_task_count(FramePoint::kRenderPre) == 1);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 1);

    scheduler_reset_for_test();
    CHECK(scheduler_task_count(FramePoint::kRenderPre) == 0);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 0);
}

void test_no_clock_injected_skips_dispatch() {
    scheduler_reset_for_test();
    qol::infra::runtime_init(qol::infra::Clock{nullptr});  // 未注入
    CHECK(qol::infra::frame_count() == -1);
    g_calls = 0;
    CHECK(scheduler_add(FramePoint::kLogicPre, counting_handler, nullptr, 1, 0) != 0);
    scheduler_dispatch(FramePoint::kLogicPre);
    CHECK(g_calls == 0);
    CHECK(scheduler_task_count(FramePoint::kLogicPre) == 1);  // 任务保留，待时钟就绪
}

}  // namespace

int main() {
    test_add_remove_and_invalid();
    test_capacity_128();
    test_interval_and_frame_dedupe();
    test_count_decrement_and_auto_remove();
    test_handler_false_auto_remove();
    test_dispatch_order_is_registration_order();
    test_point_isolation();
    test_frame_rollback_rebase();
    test_frame_rollback_finite_count();
    test_frame_rollback_point_isolation();
    test_reset_for_test();
    test_no_clock_injected_skips_dispatch();
    std::printf("infra_scheduler: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
