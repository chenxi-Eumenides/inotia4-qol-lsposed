#pragma once

#include <cstdint>

#include "../result.h"
#include "../version.h"

namespace qol::contracts {

struct QolItemExtrasReadApi {
    QolResult (*ability_level)(const void* item, int32_t* out_level);
    // C18Q 前缀/保养应用入口。item 为游戏物品对象指针；out_ok 为 0/1。
    // out_prefix_id/out_level：0 表示该物品可进入前缀系统；查询失败返回 NotReady。
    QolResult (*prefix_query)(void* item, int32_t* out_prefix_id, int32_t* out_level);
    QolResult (*prefix_apply)(void* item, int32_t prefix_id, int32_t* out_ok);
    QolResult (*prefix_random)(void* item, int32_t* out_ok);
    QolResult (*prefix_clean)(void* item, int32_t* out_ok);
    QolResult (*prefix_break)(void* item, int32_t* out_ok);
    QolResult (*apply_durability)(void* item, int32_t* out_ok);
    // INVEN_ConsumeItem：按物品指针消耗 1 个（与原版 ApplyStuff 同路）。
    QolResult (*consume_item)(void* item);
    // libi4ext 宝石拖动：只查询/应用，不复制宝石规则。
    QolResult (*gem_remove_preflight)(void* target, void* material, int32_t* out_allowed);
    QolResult (*gem_drag_match)(int32_t target_id, int32_t material_id, int32_t* out_match);
    QolResult (*gem_drag_apply)(void* target, void* material, int32_t* out_ok);
    QolResult (*gem_remove_apply)(void* target, void* material, int32_t* out_ok);
    // 1=强化成功，0=失败掷骰，-1=拒绝；只有 1 才允许消耗卷轴。
    QolResult (*gem_strengthen_apply)(void* target, void* material, int32_t* out_outcome);
    // 变体 apply 统一桥；未处理返回 kQolErrNotFound，调用方回退原生。
    QolResult (*variant_apply_can)(const void* target, const void* material, int32_t* out_allowed);
    QolResult (*variant_apply_apply)(void* target, void* material, int32_t* out_ok);
};

struct QolItemExtrasPort {
    QolVersion abi_version;
    QolItemExtrasReadApi read;
};

}  // namespace qol::contracts
