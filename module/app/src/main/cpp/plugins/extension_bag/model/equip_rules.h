#pragma once

#include <cstdint>

#include "contracts/item_type.h"

// 扩展背包装备/合成控制事件纯谓词（D2c-2b-2 由 plugins/inventory_hooks/inventory_hook_stage4
// 迁入 EB：均为 EB 语义、仅 EB 使用；POD 输入，header-only 供 Host 断言）。
//
// 迁移动因：切断 EB → inventory_hooks 的最后一条 include 边（stage4 头）；谓词本体即
// EB 的装备槽事件/apply 准入/finish 出口决策，归 EB 本地。

// 可作用到装备上的材料：宝石/强化卷轴，monster 变体的宝石拆卸器，
// 以及 C18Q 等变体的 apply 材料（保养套装/前缀书/强化卷轴等）与
// C18Q 宝石强化卷轴（目标是散装宝石）。
// 拆卸器不消耗自身，消费语义由 extension_bag_item_type_consumes_on_apply 区分。
inline bool extension_bag_item_type_is_apply_material(qol::contracts::QolItemType type) {
    using qol::contracts::QolItemType;
    return type == QolItemType::kJewel || type == QolItemType::kEnchantScroll ||
           type == QolItemType::kGemRemover || type == QolItemType::kApplyMaterial ||
           type == QolItemType::kGemEnhanceScroll;
}

// 原生 apply 成功后材料是否被消耗（拆卸器为永久道具，取出宝石后仍保留）。
inline bool extension_bag_item_type_consumes_on_apply(qol::contracts::QolItemType type) {
    return type != qol::contracts::QolItemType::kGemRemover;
}

// 只有拖放事件（0x04）的扩展 apply 材料源落到装备槽才进入装备槽事件适配；其余源必须 backup。
inline bool extension_bag_is_equip_control_source(uint64_t event, bool extension_source,
                                                  bool source_is_apply_material,
                                                  bool target_is_equip_slot) {
    return event == 0x04 && extension_source && source_is_apply_material && target_is_equip_slot;
}

// S-03 apply 准入判据（R-50）：同袋 + 扩展 apply 材料源（宝石/强化卷轴/拆卸器/
// 应用材料/宝石强化卷轴）+ 原生 IsApplyStuff 判真。目标是否可作用（装备、
// 散装宝石或变体新组合）完全由原生 can_apply_stuff 判定，模块只负责
// 同袋 + 材料源 + 原生判真的放行，不判断目标类型。
inline bool extension_bag_is_apply_candidate(bool same_bag, bool source_is_apply_material,
                                             bool apply_stuff_allowed) {
    return same_bag && source_is_apply_material && apply_stuff_allowed;
}

// finish 失败后必须进入 abort/isolation 出口；finished=true 时 token 已由 finish 收尾。
inline bool extension_bag_finish_requires_abort(bool finished) {
    return !finished;
}
