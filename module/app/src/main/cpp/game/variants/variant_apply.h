#pragma once

#include <cstdint>

// 变体物品 → 变体应用原语的薄适配层。
//
// 只做三件事：按物品类别找到变体入口、调用变体自己的查询/应用函数、
// 在变体成功时按原版语义消耗材料。目标是否可作用、前缀状态是否合法、
// 符文是否属于变体系统，均由 libi4lua2.so 的 i4mod_* 返回值决定。
//
// 返回 false 表示“本层不处理”，调用方必须回退到原生 UIEquip_*/can_apply_stuff。
namespace qol::game {

// 成功处理时写 out_allowed 并返回 true；不处理返回 false。
bool variant_apply_can_apply(const void* target, const void* material, int32_t* out_allowed);

// 成功处理时写 out_ok 并返回 true；不处理返回 false。
// out_ok=1 时已按原版 ApplyStuff 语义消耗材料。
bool variant_apply_apply(void* target, void* material, int32_t* out_ok);

}  // namespace qol::game
