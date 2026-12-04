#pragma once

#include <cstdint>

#include "../../../contracts/item_handle.h"
#include "../../../contracts/result.h"

// `custom_recipe` 内部结果层与 UI 子层之间的 typed contract。
// 不经 capability registry 对外提供。
namespace qol::features::custom_recipe::result {

enum class PlaceOutcome : uint8_t {
    kNotMine = 0,
    kPlaced = 1,
    kAlreadyPlaced = 2,
    kNotEnoughHeld = 3,
    kWriteFailed = 4,
};

enum class PrepareOutcome : uint8_t {
    kNotMine = 0,
    kNoMatch = 1,
    kConfirmPending = 2,
    // 尾追加：配方已匹配，但读取槽位身份/类别等上下文失败（非「配方不匹配」）。
    kUnavailable = 3,
};

enum class CraftOutcome : uint8_t {
    kOk = 0,
    kStaleSlots = 1,
    kNotEnoughHeld = 2,
    kNoBagSpace = 3,
};

enum class CraftExecuteResult : uint8_t {
    kOk = 0,
    kStaleSlots = 1,
    kNotEnoughHeld = 2,
    kNoBagSpace = 3,
    kAborted = 4,
    kPrecheckFailed = 5,
    kProductPrepareFailed = 6,
    kMaterialRemoveFailed = 7,
    kMaterialObservationFailed = 8,
    kProductSaveFailed = 9,
    kOkDelegated = 10,  // 三同类档位宝石三合一 → 已推导原版 mixType，调用方委托 UIMix_StartMix
};

enum class CraftGate : uint8_t {
    kPass = 0,
    kNotJewel = 1,
    kAlreadyGold = 2,
    kUnavailable = 3,
    kNoUpgradableAffix = 4,
};

struct CraftPlaceInput {
    int64_t slot_index;
    contracts::QolItemHandle item;
    bool item_stackable;
    uint16_t item_category;
    int placed_same_object;
    int same_category_placed;
    int category_held_count;
};

struct CraftPrepareInput {
    uint16_t slot_categories[3];
};

struct CraftExecuteInput {
    uint16_t slot_categories[3];
    contracts::QolItemHandle items[3];
    int held_counts[3];
};

struct CraftMaterialNeedInput {
    uint32_t mix_type;
    contracts::QolItemHandle item;
    int character_level;
};

struct CraftMaterialNeedOutput {
    int needs[8];
    // 预定义材料条目的 itemId（与 needs 同下标）；供升阶页材料槽显示与写入使用。
    // 插件内部 POD，非跨进程 ABI。
    uint32_t item_ids[8];
    int count;
};

struct CraftMakeItemInput {
    uint32_t mix_type;
    contracts::QolItemHandle item;
    QolResult (*rand_inclusive)(int32_t lo, int32_t hi, int32_t* out);
};

struct CraftResultApi {
    bool (*enabled)();
    bool (*three_slot_mode_active)(uint32_t mix_type);
    bool (*is_tier_up_recipe)(uint32_t mix_type);
    int64_t (*form_ui_type_for_mix_type)(uint32_t mix_type);
    CraftGate (*craft_gate)(contracts::QolItemHandle target_item);
    bool (*is_jewel_item)(contracts::QolItemHandle item);
    PlaceOutcome (*place)(const CraftPlaceInput* input);
    PrepareOutcome (*prepare)(const CraftPrepareInput* input);
    CraftExecuteResult (*execute)(const CraftExecuteInput* input, uint32_t* delegated_mix_type);
    void (*material_needs)(const CraftMaterialNeedInput* input,
                           CraftMaterialNeedOutput* output);
    int32_t (*make_item)(const CraftMakeItemInput* input);
    bool (*desc_should_replace)(uint32_t mix_type, const char* text);
    // C18Q 变体原生三格配方（3×混沌宝石、同套 3 符文）；命中时应转调原版 UIMix，
    // 不在模块三格表里伪造产物。其它变体恒 false。
    bool (*is_c18q_native_three_slot)(const uint16_t slots[3]);
    // 随机抽取一条三材料配方（优先动态配方），输出 3 个具体材料 item_id。
    // 没有可用配方时返回 false，不产生副作用。
    bool (*random_recipe_hint)(uint16_t out_items[3]);
    // 真实游戏闭区间随机；供界面侧 5% 提示等表现决策使用。
    QolResult (*random_inclusive)(int32_t lo, int32_t hi, int32_t* out);
};

}  // namespace qol::features::custom_recipe::result
