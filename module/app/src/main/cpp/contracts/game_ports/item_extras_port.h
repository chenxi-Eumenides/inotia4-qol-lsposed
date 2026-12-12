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
    // 变体符文判定；out_is_rune=1 表示该物品属于变体符文系统。
    QolResult (*rune_query)(void* item, int32_t* out_is_rune);
};

struct QolItemExtrasPort {
    QolVersion abi_version;
    QolItemExtrasReadApi read;
};

}  // namespace qol::contracts
