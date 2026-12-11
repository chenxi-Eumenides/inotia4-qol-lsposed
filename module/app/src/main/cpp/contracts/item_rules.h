#pragma once

#include <cstdint>
#include <type_traits>

#include "item_type.h"

// 变体物品规则：类别编码布局、物品级覆盖与编辑器能力。
// 这些结构只描述“规则结果”，不包含注册表、容器或游戏地址。
namespace qol::contracts {

// 类别位域布局。编码公式：
//   category = ((flags >> low_shift) & low_mask)
//            | (((flags >> high_shift) & high_mask) << low_bits)
// 编码时必须保留非类别位（品质等），并拒绝超出 category_bits 的 ID。
struct QolItemCategoryCodec {
    uint32_t struct_size;
    uint8_t category_bits;
    uint8_t low_bits;
    uint8_t low_shift;
    uint8_t high_bits;
    uint8_t high_shift;
    uint8_t reserved[3];
};

using QolItemRuleField = uint32_t;
constexpr QolItemRuleField kItemRuleHasTypeOverride = 1u << 0;
constexpr QolItemRuleField kItemRuleHasSemantics = 1u << 1;
constexpr QolItemRuleField kItemRuleHasPayloadDefaults = 1u << 2;
constexpr QolItemRuleField kItemRuleHasEditPolicy = 1u << 3;
constexpr QolItemRuleField kItemRuleHasPlacement = 1u << 4;
constexpr QolItemRuleField kItemRuleHasUiText = 1u << 5;

using QolItemSemantic = uint32_t;
constexpr QolItemSemantic kItemSemanticApplyMaterial = 1u << 0;
constexpr QolItemSemantic kItemSemanticJewelBody = 1u << 1;
constexpr QolItemSemantic kItemSemanticJewelRune = 1u << 2;
constexpr QolItemSemantic kItemSemanticGemEnhanceScroll = 1u << 3;
constexpr QolItemSemantic kItemSemanticGemRemover = 1u << 4;
constexpr QolItemSemantic kItemSemanticConsumeOnApply = 1u << 5;

using QolItemEditPolicy = uint32_t;
constexpr QolItemEditPolicy kItemEditJewelAttributes = 1u << 0;

struct QolItemRuleView {
    uint32_t struct_size;
    QolItemRuleField fields;
    QolItemType type_override;
    QolItemSemantic semantics;

    // 仅当 fields 含 kItemRuleHasPayloadDefaults 时有效。
    int32_t default_jewel_type;
    int32_t default_jewel_value;
    int32_t default_count;

    QolItemEditPolicy edit_policy;
    uint32_t placement_flags;

    // 静态只读字面量；nullptr 表示未提供。
    const char* ui_label;
    const char* ui_hint;
};

// 规则数据源：显式 ID 集合（严格升序、去重）。区间只允许出现在生成阶段，
// 运行期匹配始终是集合。
struct ItemIdSet {
    const uint16_t* ids;
    uint32_t count;
};

struct ItemRuleDef {
    ItemIdSet ids;
    QolItemRuleView view;
};

// 变体级编辑布局。规则查询之外的变体差异（附魔位宽、前缀表、词条映射）
// 由这里提供，业务代码不再判断 GameSeries。
struct QolItemVariantView {
    uint32_t struct_size;
    QolItemCategoryCodec category;
    uint8_t enchant_id_bits;
    uint8_t enchant_level_bits;
    uint8_t enchant_map_kind;  // 0 = 常规；1 = C18 压缩行映射
    uint8_t option_id_max;
    uint8_t option_map_kind;   // 0 = 原始；1 = C18 37..88 映射
    uint8_t prefix_table_kind; // 0 = 原版；1 = C18
    uint8_t jewel_value_level_arg;
    uint8_t option_value_scaled; // 1 = C18L 的 ITEM_GetOptionValue 按倍率缩放
};

constexpr QolItemCategoryCodec item_category_codec_10bit() {
    QolItemCategoryCodec codec{};
    codec.struct_size = sizeof(codec);
    codec.category_bits = 10;
    codec.low_bits = 10;
    codec.low_shift = 6;
    return codec;
}

constexpr QolItemCategoryCodec item_category_codec_12bit() {
    QolItemCategoryCodec codec{};
    codec.struct_size = sizeof(codec);
    codec.category_bits = 12;
    codec.low_bits = 10;
    codec.low_shift = 6;
    codec.high_bits = 2;
    codec.high_shift = 0;
    return codec;
}

constexpr bool item_category_codec_valid(const QolItemCategoryCodec& codec) {
    if (codec.struct_size < sizeof(QolItemCategoryCodec)) return false;
    if (codec.category_bits == 0 || codec.category_bits > 16) return false;
    if (codec.low_bits > 16 || codec.high_bits > 16) return false;
    if (static_cast<uint32_t>(codec.low_bits) + codec.high_bits != codec.category_bits) {
        return false;
    }
    if (codec.low_shift + codec.low_bits > 16) return false;
    if (codec.high_shift + codec.high_bits > 16) return false;
    const uint32_t low_mask = codec.low_bits == 0 ? 0u : ((1u << codec.low_bits) - 1u);
    const uint32_t high_mask = codec.high_bits == 0 ? 0u : ((1u << codec.high_bits) - 1u);
    const uint32_t low_field = low_mask << codec.low_shift;
    const uint32_t high_field = high_mask << codec.high_shift;
    return (low_field & high_field) == 0;
}

constexpr uint16_t item_category_decode_with(const QolItemCategoryCodec& codec,
                                          uint16_t type_flags) {
    if (!item_category_codec_valid(codec)) return 0;
    const uint32_t low_mask = codec.low_bits == 0 ? 0u : ((1u << codec.low_bits) - 1u);
    const uint32_t high_mask = codec.high_bits == 0 ? 0u : ((1u << codec.high_bits) - 1u);
    const uint32_t low = (static_cast<uint32_t>(type_flags) >> codec.low_shift) & low_mask;
    const uint32_t high = (static_cast<uint32_t>(type_flags) >> codec.high_shift) & high_mask;
    return static_cast<uint16_t>(low | (high << codec.low_bits));
}

constexpr bool item_category_encode_with(const QolItemCategoryCodec& codec,
                                      uint16_t preserved_flags, uint16_t category,
                                      uint16_t* out_flags) {
    if (out_flags == nullptr || !item_category_codec_valid(codec)) return false;
    if (category >= (1u << codec.category_bits)) return false;
    const uint32_t low_mask = codec.low_bits == 0 ? 0u : ((1u << codec.low_bits) - 1u);
    const uint32_t high_mask = codec.high_bits == 0 ? 0u : ((1u << codec.high_bits) - 1u);
    const uint32_t category_field = (low_mask << codec.low_shift) |
                                    (high_mask << codec.high_shift);
    uint32_t flags = static_cast<uint32_t>(preserved_flags) & ~category_field;
    flags |= (static_cast<uint32_t>(category) & low_mask) << codec.low_shift;
    flags |= ((static_cast<uint32_t>(category) >> codec.low_bits) & high_mask)
             << codec.high_shift;
    *out_flags = static_cast<uint16_t>(flags);
    return true;
}

constexpr QolItemVariantView item_variant_view_default() {
    QolItemVariantView view{};
    view.struct_size = sizeof(view);
    view.category = item_category_codec_10bit();
    view.enchant_id_bits = 5;
    view.enchant_level_bits = 5;
    view.option_id_max = 88;
    return view;
}

static_assert(std::is_standard_layout<QolItemCategoryCodec>::value,
              "QolItemCategoryCodec must remain standard layout");
static_assert(std::is_trivially_copyable<QolItemCategoryCodec>::value,
              "QolItemCategoryCodec must remain trivially copyable");
static_assert(std::is_standard_layout<QolItemRuleView>::value,
              "QolItemRuleView must remain standard layout");
static_assert(std::is_trivially_copyable<QolItemRuleView>::value,
              "QolItemRuleView must remain trivially copyable");
static_assert(std::is_standard_layout<QolItemVariantView>::value,
              "QolItemVariantView must remain standard layout");
static_assert(std::is_trivially_copyable<QolItemVariantView>::value,
              "QolItemVariantView must remain trivially copyable");

}  // namespace qol::contracts
