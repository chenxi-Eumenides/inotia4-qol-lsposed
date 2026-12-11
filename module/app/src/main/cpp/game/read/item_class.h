#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "contracts/game_host.h"
#include "contracts/item_rules.h"

// 数据层物品类别原语：ITEMCLASSBASE 记录 +6 bit0 的可堆叠/装备判定，
// 以及记录 +2 的背包类判定。从 api/native/game_inventory_read.inc 下沉
// （语义与实现零变更，仍读 G_ITEMCLASS_DATA / G_ITEMCLASS_SIZE）。

// 返回物品类别的计数编码；表基址/步长不可用或 item 为空返回 kUnknown，
// 调用方不得按可堆叠处理。
qol::contracts::QolItemCountEncoding item_count_encoding(void* item);

bool item_is_equip(void* item);

// 背包类判定（自动出售阶段 B）：ITEMCLASSBASE 记录 +2 == 0x1f。
// 与扩展背包 category_is_extension_backpack 同口径；category 为 I_TYPE bit6-15。
bool item_is_backpack(int category);

// ITEMCLASSBASE 记录 +0xB 的武器魔法倍率（百分数）；非武器类/表不可用返回 0。
// 武器类 0..8 固定为 110/80/100/110/95/130/130/100/90，防具和物品类为 0。
int32_t item_class_magic_rate(int category);

// ITEMDATABASE/ITEMCLASSBASE 记录 +7 的「NPC 专属保护」位（bit4）：置位 = 不可装备 + 不可脱下
// （`CHAR_CanEquipItem @0xe4f3c` / `CHAR_CanUnequipItem @0xe4e80` 读的是同一位）。
constexpr uint8_t kNoEquipBit = 0x10;
constexpr size_t kNoEquipByteOffset = 7;

// 类别是否带该保护位。全表共 26 条置位（cat 485-506、785-787、948）。
bool category_is_no_equip(int category);

// 纯编码判定（可注入类别表，供 host 单测）：
//   category = I_TYPE bit6-15 解出的类别
//   class_data / stride 同 item_count_encoding_from_flags
// class_data 为空、stride==0 或 category<0 时 fail-closed 返回 false。
inline bool item_is_backpack_from_class_data(int category, const uint8_t* class_data,
                                             uint8_t stride) {
    if (class_data == nullptr || stride == 0 || category < 0) return false;
    return class_data[category * stride + 2] == 0x1f;
}

// 纯编码判定（可注入类别表，供 host 单测）：
//   class_data = ITEMCLASSBASE 表基址，stride = 每条记录步长
// class_data 为空、stride==0 或 category<0 时 fail-closed 返回 false。
inline bool category_is_no_equip_from_class_data(int category, const uint8_t* class_data,
                                                 uint8_t stride) {
    if (class_data == nullptr || stride == 0 || category < 0) return false;
    return (class_data[static_cast<size_t>(category) * stride + kNoEquipByteOffset] &
            kNoEquipBit) != 0;
}

// 纯编码判定（可注入类别表，供 host 单测）：
//   type_flags = I_TYPE 位域（bit6-15 = category）
//   class_data = ITEMCLASSBASE 表基址，stride = 每条记录步长
// class_data 为空或 stride==0 时 fail-closed 返回 kUnknown。
inline qol::contracts::QolItemCountEncoding item_count_encoding_from_flags_variant(
    uint16_t type_flags, const uint8_t* class_data, uint8_t stride,
    const qol::contracts::QolItemCategoryCodec& codec) {
    if (class_data == nullptr || stride == 0 ||
        !qol::contracts::item_category_codec_valid(codec)) {
        return qol::contracts::QolItemCountEncoding::kUnknown;
    }
    const int category = qol::contracts::item_category_decode_with(codec, type_flags);
    return (class_data[category * stride + 6] & 1) == 0
        ? qol::contracts::QolItemCountEncoding::kNotEncoded
        : qol::contracts::QolItemCountEncoding::kEncoded;
}

inline qol::contracts::QolItemCountEncoding item_count_encoding_from_flags(
    uint16_t type_flags, const uint8_t* class_data, uint8_t stride) {
    return item_count_encoding_from_flags_variant(
        type_flags, class_data, stride, qol::contracts::item_category_codec_10bit());
}

// 已装备物品原地覆盖 payload 只允许同类替换：类别 = I_TYPE bits6-15（对物品而言即
// ITEMDATABASE 下标）。换类别会让装备槽按新类别取 costume/sprite，渲染层可能拿到
// 无像素数据的图层，因此按类别精确比较。
inline bool item_category_matches_type_flags_variant(
    uint16_t target_type_flags, uint16_t incoming_type_flags,
    const qol::contracts::QolItemCategoryCodec& codec) {
    return qol::contracts::item_category_decode_with(codec, target_type_flags) ==
           qol::contracts::item_category_decode_with(codec, incoming_type_flags);
}

inline bool item_category_matches_type_flags(uint16_t target_type_flags,
                                             uint16_t incoming_type_flags) {
    return item_category_matches_type_flags_variant(
        target_type_flags, incoming_type_flags,
        qol::contracts::item_category_codec_10bit());
}

// 仅测试/调试（GET /api/debug/item/raw）：读槽位物品原始字节并位分解输出，纯读取不写内存。
// 自 api/native/game_inventory_read.inc 整函数下沉（语义与字节零变更），bridge 直接消费其 JSON。
std::string debug_item_raw_json(int32_t bag, int32_t slot);
