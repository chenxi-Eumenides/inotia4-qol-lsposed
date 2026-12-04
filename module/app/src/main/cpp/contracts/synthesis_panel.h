#pragma once

// 通用合成面板组件契约。
//
// 组件只负责页面编排、固定布局策略、输入事件路由和业务回调分发；不实现配方、
// 材料数量、扣料或产物规则。原生槽位输入与右侧背包由 SynthesisHostPort 的实现
// 负责，组件不创建这两类控件。
//
// 跨插件 ABI 约束：POD、固定宽度字段、struct_size 校验、只允许尾追加。
// 所有 UI 与回调仅允许游戏主线程调用。

#include "contracts/result.h"

#include <cstdint>

namespace qol::contracts {

constexpr const char* kSynthesisPanelCapabilityId = "synthesis_panel";
constexpr uint16_t kSynthesisPanelVersionMajor = 1;
constexpr uint16_t kSynthesisPanelVersionMinor = 1;

constexpr uint32_t kSynthesisMaxPages = 4;
constexpr uint32_t kSynthesisMaxSlots = 8;
constexpr uint32_t kSynthesisMaxMaterialNeeds = 8;

// opaque session；由 provider 创建和销毁，调用方不得解引用。
using SynthesisSession = void*;

enum class SynthesisPageKind : uint32_t {
    // 三材料合成：原生三个材料槽，无目标槽。
    kThreeMaterialCraft = 0,
    // 宝石升阶：原生目标槽 + 固定材料槽；材料数量由调用方回调给出。
    kJewelTierUp = 1,
    // 装备升阶：布局与宝石升阶相同，业务回调不同。
    kEquipmentTierUp = 2,
};

enum class SynthesisSlotRole : uint32_t {
    kMaterial = 0,
    kTarget = 1,
    // 由组件按 material_needs 写入的固定需求材料（例如卓越灵药）。
    kRequiredMaterial = 2,
};

enum class SynthesisPointerEvent : uint32_t {
    kDown = 0,
    kMove = 1,
    kUp = 2,
};

struct SynthesisPageDesc {
    uint32_t struct_size;
    uint32_t page_id;  // session 内唯一，非 0
    SynthesisPageKind kind;
    const char* title;         // 组件在 start 时复制
    const char* action_label;  // 组件在 start 时复制；位置由组件固定
    uint32_t flags;            // v1.0 必须为 0
};

struct SynthesisPanelDesc {
    uint32_t struct_size;
    const SynthesisPageDesc* pages;
    uint32_t page_count;  // 1..kSynthesisMaxPages
    uint32_t initial_page_id;
    uint32_t flags;  // v1.0 必须为 0
};

struct SynthesisSlotState {
    uint32_t struct_size;
    uint32_t page_id;
    uint32_t slot_id;  // 页面内稳定 ID，由调用方定义
    SynthesisSlotRole role;
    int32_t item_id;   // <0 表示空
    int32_t count;     // -1 表示不展示
    int32_t required;  // -1 表示无需求
    uint64_t identity;  // 业务侧防陈旧标识；不得是地址
};

struct SynthesisMaterialNeed {
    uint32_t slot_id;
    int32_t item_id;
    int32_t required_count;
};

// 返回本页当前材料需求。不得产生副作用。
using SynthesisMaterialNeedsFn = QolResult (*)(
    void* user, uint32_t page_id,
    const SynthesisSlotState* slots, uint32_t slot_count,
    SynthesisMaterialNeed* out_needs, uint32_t capacity, uint32_t* out_count);

// 返回本页动作是否可用；可为空，空表示始终可用。
using SynthesisActionEnabledFn = QolResult (*)(
    void* user, uint32_t page_id, uint8_t* out_enabled);

// 执行本页完整业务动作：配方判定、扣料、产物创建/保存均由调用方完成。
// native_context 是触发本次动作的原生控件指针，可为空；组件不解释其内容。
using SynthesisCreateProductFn = QolResult (*)(
    void* user, uint32_t page_id,
    const SynthesisSlotState* slots, uint32_t slot_count,
    void* native_context);

using SynthesisPageChangedFn = void (*)(void* user, uint32_t page_id);

struct SynthesisPanelCallbacks {
    uint32_t struct_size;
    SynthesisMaterialNeedsFn material_needs;
    SynthesisActionEnabledFn action_enabled;  // 可选
    SynthesisCreateProductFn create_product;
    SynthesisPageChangedFn page_changed;  // 可选
    void* user;
};

// 原生宿主端口。实现方负责所有游戏控件访问；组件不出现裸 VMA/符号。
// generation 在每次原生面板重建/切页后由端口更新；旧 generation 的写入必须失败。
struct SynthesisHostPort {
    uint32_t struct_size;
    uint16_t major;
    uint16_t minor;
    void* host;

    QolResult (*open)(void* host, uint32_t initial_page_id, uint64_t* out_generation);
    QolResult (*close)(void* host, uint64_t generation);

    QolResult (*switch_page)(void* host, uint64_t generation, uint32_t page_id,
                             uint64_t* out_new_generation);

    // 把 page_ids 映射为原生两行/多行列表；row_text_ids 与 page_ids 同序。
    QolResult (*prepare_rows)(void* host, uint64_t generation,
                              const uint32_t* page_ids, uint32_t page_count,
                              uint32_t* out_row_text_ids);

    QolResult (*toggle_rows)(void* host, uint64_t generation, uint8_t open);
    QolResult (*end_rows)(void* host, uint64_t generation);

    // 返回命中的 page_id；未命中返回 kQolErrNotFound。
    QolResult (*row_hit)(void* host, uint64_t generation, int64_t x, int64_t y,
                         uint32_t* out_page_id);
    QolResult (*row_control_hit)(void* host, uint64_t generation, void* control,
                                 uint32_t* out_page_id);

    // 只写组件需要的展示/需求状态；原生槽位的放入/移除仍由原生路径完成。
    QolResult (*write_slot)(void* host, uint64_t generation,
                            const SynthesisSlotState* slot);

    QolResult (*set_action_enabled)(void* host, uint64_t generation, uint8_t enabled);
    QolResult (*set_action_label)(void* host, uint64_t generation, uint32_t page_id,
                                  const char* label);

    // 组件固定布局策略：主按钮居中、副按钮隐藏；调用方不可配置。
    QolResult (*apply_fixed_layout)(void* host, uint64_t generation, uint32_t page_id);
    QolResult (*restore_fixed_layout)(void* host, uint64_t generation);

    // generation==0 表示 open 之前读取当前袋；实现不得按 generation 拒绝这一项。
    QolResult (*capture_bag)(void* host, uint64_t generation, int32_t* out_bag);
    QolResult (*restore_bag)(void* host, uint64_t generation, int32_t bag);
};

struct SynthesisPanelApi {
    uint32_t size;
    uint16_t major;
    uint16_t minor;

    QolResult (*start)(const SynthesisPanelDesc* desc,
                       const SynthesisPanelCallbacks* callbacks,
                       const SynthesisHostPort* port,
                       SynthesisSession* out_session);
    QolResult (*update)(SynthesisSession session,
                        const SynthesisSlotState* slots, uint32_t slot_count);
    QolResult (*on_action)(SynthesisSession session, void* native_context);
    QolResult (*on_row_control)(SynthesisSession session, void* control,
                                uint8_t* out_consumed);
    QolResult (*on_pointer)(SynthesisSession session, SynthesisPointerEvent event,
                            int64_t x, int64_t y, uint8_t* out_consumed);
    QolResult (*process)(SynthesisSession session);
    // 业务动作完成后重新应用固定布局/页面列表/材料状态缓存，供下一次 update 重写原生槽。
    // 只允许在 UIMix_Process 安全点调用。
    QolResult (*refresh)(SynthesisSession session);
    QolResult (*stop)(SynthesisSession session);

    // 组件内部行文本替换查询；未命中返回 0。
    uint8_t (*text_lookup)(SynthesisSession session, uint32_t text_id,
                           const char** out_text);

    uint8_t (*active)(SynthesisSession session);
    uint32_t (*current_page)(SynthesisSession session);
};

}  // namespace qol::contracts
