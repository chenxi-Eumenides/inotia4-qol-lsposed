#pragma once

#include <cstdint>

#include "contracts/item_rules.h"
#include "contracts/result.h"
#include "game/variants/game_variant.h"

// 变体物品规则注册表与统一类别 codec。
// 规则数据只在本层存在；插件通过 item port 的 rules API 消费。
namespace qol::game {

// 当前变体的类别 codec / 规则查询。
const contracts::QolItemCategoryCodec& current_item_category_codec();
const contracts::QolItemVariantView& current_item_variant_view();

uint16_t item_category_decode_current(uint16_t type_flags);
bool item_category_encode_current(uint16_t preserved_flags, uint16_t category,
                                  uint16_t* out_flags);
int32_t item_category_max_current();

QolResult resolve_item_rule_current(uint16_t item_id, contracts::QolItemRuleView* out_rule);

// 测试与跨变体查询：不依赖当前游戏实例。
const contracts::QolItemVariantView& item_variant_view_for(GameSeries series);
uint16_t item_category_decode_for(GameSeries series, uint16_t type_flags);
bool item_category_encode_for(GameSeries series, uint16_t preserved_flags, uint16_t category,
                              uint16_t* out_flags);
QolResult resolve_item_rule_for(GameSeries series, uint16_t item_id,
                                contracts::QolItemRuleView* out_rule);

// 变体 apply 入口的薄映射：只描述“物品 ID → 变体原语”，不描述效果规则。
// 数据放在 VariantProfile 内；apply 桥不再按 GameSeries 写分支。
enum class VariantApplyAction : uint8_t {
    kPrefixApply = 0,
    kPrefixRandom,
    kPrefixClean,
    kPrefixBreak,
    kMaintenance,
    kGemRemove,
    kGemEnhance,
};

struct VariantApplyRoute {
    uint16_t item_id;
    VariantApplyAction action;
    int32_t arg;  // prefix_id（1..13）或保养类别 0/1/2；随机前缀为 -1
};

// 当前变体是否声明了该物品的 apply 入口；未声明返回 nullptr。
const VariantApplyRoute* resolve_variant_apply_route(uint16_t item_id);

// 旧谓词入口迁移到 profile：monster 1018 / rampage 944 由规则表提供。
bool is_gem_remover_category(GameSeries series, int category);

}  // namespace qol::game
