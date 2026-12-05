#pragma once

#include <cstdint>
#include <type_traits>

#include "result.h"
#include "version.h"

// 过渡注入面（T2l 授权，v1.0）：game 层域写原语经本表使用 infra 帧/转场/save 机制。
// 语义与 infra 原语逐字等价；表由 host 在装配期静态提供（恒非空），game 层只 include 本头
// （不 include infra/host）。POD 固定宽度、无 STL/异常/RTTI 面，可跨 DSO 传递。
// 本表为迁移期过渡面：各域写原语迁入 game/access 后由本表承接；整目录批清理时随迁移收口。

namespace qol::contracts {

// minor=1：帧任务字段由 legacy frame_task 直通改为 infra::scheduler 直通（同位同签名）。
// minor=3：移除 save-enter pending/ready 两个过渡字段（由事件状态取代）。
// minor=4：同帧读档确认（save-serial-confirm）尾部追加 save_pending_info /
// save_try_confirm_on_play_entry / gamestate_set_state_0 三个 thunk。
constexpr QolVersion kQolRuntimeHooksVersion{1, 4};

// 帧点位（与 infra scheduler 帧点位同值；W31 核验）：0=渲染前、1=逻辑前。
constexpr int32_t kQolRuntimeFramePointRenderPre = 0;
constexpr int32_t kQolRuntimeFramePointLogicPre = 1;

// 转场转换体：在游戏主线程相位执行，把 op JSON 等文本写入调用方缓冲。
// 返回 void；out_len 由 body 写为实际字节数（<= capacity）。
typedef void (*QolRuntimeTransitionBodyFn)(void* ctx, char* out, uint32_t capacity,
                                           uint32_t* out_len);

// 帧任务回调：frame = 当前帧号；返回非 0 = 继续，0 = 任务完成自动注销。
typedef int32_t (*QolRuntimeFrameTaskFn)(int64_t frame, void* ctx);

typedef struct QolRuntimeHooksApi {
    QolVersion abi_version;

    // transition_run：fn 在游戏主线程 kLogicPre 相位执行；同步等待；忙/超时 → 非 ok。
    // 成功时 out/out_len 为 fn 产出文本；超时时 out 为 infra 的纯文本 busy/超时文案。
    QolResult (*transition_run)(QolRuntimeTransitionBodyFn fn, void* ctx, int32_t timeout_ms,
                                char* out, uint32_t capacity, uint32_t* out_len);

    // 逻辑相位内联执行（owner 路径；非逻辑相位调用失败）。
    QolResult (*transition_run_inline)(QolRuntimeTransitionBodyFn fn, void* ctx, char* out,
                                       uint32_t capacity, uint32_t* out_len);

    // 帧任务（直通 infra scheduler_add/remove）；point: 0=kRenderPre、1=kLogicPre。
    uint64_t (*scheduler_add)(int32_t point, QolRuntimeFrameTaskFn fn, void* ctx, int32_t interval,
                              int32_t count);
    bool (*scheduler_remove)(uint64_t id);

    // capability 现取（过渡：game 层无法直接调 infra::require_capability）。
    // 返回 nullptr = 未注册/版本不符；调用方按既有降级语义处理。
    const void* (*capability_require)(const char* id, uint16_t major, uint16_t min_minor);

    // ---- P3c 尾部追加（可空，供 patch/game 层过渡调用 core.save 转换状态机）----

    // 读档/新档发起 thunk：经宿主 save_route 转接 core.save begin_transition
    //（kind: 0=resume 读档、1=begin_new 新档；与 QolSaveTransitionKind 同值）。
    // 准入关闭（prepare_detach 拒绝/槽健康阻断/转换在途）返回 false 且 out_transition=0，
    // 调用方不得继续执行原版转换。out_transition 携带确认序必须复用的 token id。
    bool (*save_transition_begin_thunk)(int32_t kind, int32_t target_slot,
                                        uint64_t* out_transition);

    // 取消未决转换：begin 成功后、原版未启动或明确失败的出口显式释放 token/lease
    // （已删 dat 不伪装恢复；provider 撤销 transitioning，session 回 Unavailable）。
    void (*save_transition_cancel_thunk)(uint64_t transition);

    // ---- 继续存档入口的统一转换上下文（plugin 侧 GAME_StartResumeGame hook 使用）----
    // 读档旁路：设置未就绪 transition 并登记仅本次回调有效的 invocation。
    uint64_t (*save_load_bypass_begin)(uint64_t transition, int32_t target_slot, uint32_t kind);
    void (*save_load_bypass_end)(uint64_t invocation);
    // 已存在未就绪读档转换（API/按钮 wrapper 已 begin）时返回 true，入口 hook 直接透传。
    bool (*save_has_unready_load_transition)(int32_t* out_target);

    // ---- 同帧读档确认（save-serial-confirm，P3c 尾部追加）----
    // 读档确认不再走 RenderPre observe：SAVE_Load 内 bl MAP_Load 调用点（call patch）
    // 在原版地图加载返回后由 core.save 记录「成功候选」，GAMESTATE_ProcessMapChange 的
    // SetState(0) 返回后经 save_try_confirm_on_play_entry 同帧确认；外层
    // ProcessMapChange wrapper 返回时仍未确认则同帧 cancel。

    // 只读查询 core 未决转换（core pending 的唯一真相，不依赖会被清空的 game 层镜像）。
    // 存在返回 true；out_kind 为 QolSaveTransitionKind 值域（0=kResume 1=kBeginNew）。
    bool (*save_pending_info)(uint64_t* out_token, int32_t* out_slot, uint32_t* out_kind);

    // SetState(0) 返回后的同帧确认门：pending kResume + token/slot 匹配 + 读档成功候选
    //（MAP_Load 调用点建立）三重门控后才执行 save_transition_confirm。返回
    // kQolPlayConfirm*；kFailed 时外层
    // ProcessMapChange wrapper 会在本次返回时同帧 cancel（session 保持非 ready、保存被拒）。
    uint32_t (*save_try_confirm_on_play_entry)();

    // ProcessMapChange+0x198 被 call patch 改指 wrapper 后，原版 `GAMESTATE_SetState(0)`
    // 调用的复刻点（game 域写原语；wrapper 先调用它，返回后再走确认门）。
    void (*gamestate_set_state_0)();
} QolRuntimeHooksApi;

// save_try_confirm_on_play_entry 的返回值域（与 core.save 门裁决同值）。
inline constexpr uint32_t kQolPlayConfirmIdle = 0;     // 无可确认转换（普通切图/新档 selection）
inline constexpr uint32_t kQolPlayConfirmDone = 1;     // 已同步确认（save_transition_confirm 成功）
inline constexpr uint32_t kQolPlayConfirmFailed = 2;   // 待确认但门拒绝（无候选/对象未就绪/确认失败）

static_assert(sizeof(QolVersion) == 4, "QolVersion ABI changed");
static_assert(std::is_standard_layout<QolRuntimeHooksApi>::value,
              "QolRuntimeHooksApi must remain standard layout");
static_assert(std::is_trivially_copyable<QolRuntimeHooksApi>::value,
              "QolRuntimeHooksApi must remain trivially copyable");

// 过渡访问器；定义在 host（host/frame_source.cpp），恒返回非空静态表引用。
const QolRuntimeHooksApi& qol_runtime_hooks();

}  // namespace qol::contracts
