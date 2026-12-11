#include "game/variants/item_rules.h"
#include "game/read/item_class.h"

#include <cstdio>
#include <initializer_list>

using namespace qol::contracts;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(condition) do { \
    if (condition) ++g_pass; \
    else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } \
} while (0)

static QolItemRuleView rule_for(qol::GameSeries series, uint16_t id) {
    QolItemRuleView rule{};
    CHECK(succeeded(qol::game::resolve_item_rule_for(series, id, &rule)));
    return rule;
}

int main() {
    // ---- codec：10 / 12 / 13-bit 都是同一套公式 ----
    const QolItemCategoryCodec base = item_category_codec_10bit();
    const QolItemCategoryCodec c18 = item_category_codec_12bit();
    CHECK(item_category_codec_valid(base));
    CHECK(item_category_codec_valid(c18));

    QolItemCategoryCodec fake13{};
    fake13.struct_size = sizeof(fake13);
    fake13.category_bits = 13;
    fake13.low_bits = 10;
    fake13.low_shift = 6;
    fake13.high_bits = 3;
    fake13.high_shift = 0;
    CHECK(item_category_codec_valid(fake13));

    for (uint16_t id : {0, 1, 12, 1023}) {
        uint16_t flags = 0;
        CHECK(item_category_encode_with(base, 0, id, &flags));
        CHECK(item_category_decode_with(base, flags) == id);
    }
    for (uint16_t id : {0, 12, 1023, 1024, 1035, 1036, 4095}) {
        uint16_t flags = 0;
        CHECK(item_category_encode_with(c18, 0, id, &flags));
        CHECK(item_category_decode_with(c18, flags) == id);
    }
    for (uint16_t id : {0, 1023, 1024, 4095, 4096, 8191}) {
        uint16_t flags = 0;
        CHECK(item_category_encode_with(fake13, 0, id, &flags));
        CHECK(item_category_decode_with(fake13, flags) == id);
    }
    uint16_t invalid = 0;
    CHECK(!item_category_encode_with(c18, 0, 4096, &invalid));
    CHECK(!item_category_encode_with(base, 0, 1024, &invalid));
    CHECK(!item_category_encode_with(fake13, 0, 8192, &invalid));

    // 品质 bits2-5 必须保留，类别高位 bits0-1 不能覆盖它。
    uint16_t flags = 0;
    CHECK(item_category_encode_with(c18, static_cast<uint16_t>(12 << 2), 1036, &flags));
    CHECK(((flags >> 2) & 0xFu) == 12);
    CHECK(item_category_decode_with(c18, flags) == 1036);

    // ---- C18Q：非连续 ID 集合 ----
    const auto c18q = qol::GameSeries::kC18Q;
    for (uint16_t id : {1018, 1023, 1024, 1034, 1098, 1102, 1103, 1104}) {
        const QolItemRuleView rule = rule_for(c18q, id);
        CHECK((rule.fields & kItemRuleHasTypeOverride) != 0);
        CHECK(rule.type_override == QolItemType::kApplyMaterial);
        CHECK((rule.semantics & kItemSemanticApplyMaterial) != 0);
        CHECK((rule.semantics & kItemSemanticConsumeOnApply) != 0);
    }
    {
        const QolItemRuleView rule = rule_for(c18q, 1035);
        CHECK(rule.type_override == QolItemType::kJewel);
        CHECK((rule.semantics & kItemSemanticJewelBody) != 0);
        CHECK((rule.edit_policy & kItemEditJewelAttributes) != 0);
        CHECK(rule.default_jewel_type == 0 && rule.default_jewel_value == 0);
    }
    for (uint16_t id : {1036, 1045, 1056, 1065, 1076, 1085, 1086, 1095}) {
        const QolItemRuleView rule = rule_for(c18q, id);
        CHECK(rule.type_override == QolItemType::kJewel);
        CHECK((rule.semantics & kItemSemanticJewelRune) != 0);
        CHECK((rule.edit_policy & kItemEditJewelAttributes) == 0);
        CHECK((rule.fields & kItemRuleHasPlacement) != 0 && rule.placement_flags == 0);
    }
    for (uint16_t id : {1096, 1097}) {
        const QolItemRuleView rule = rule_for(c18q, id);
        CHECK(rule.type_override == QolItemType::kGemEnhanceScroll);
        CHECK((rule.semantics & kItemSemanticGemEnhanceScroll) != 0);
    }
    // 填充行与未声明 ID 不命中。
    for (uint16_t id : {1099, 1100, 1101, 1105, 2000, 4095}) {
        const QolItemRuleView rule = rule_for(c18q, id);
        CHECK(rule.fields == 0);
    }

    // 已装备替换 guard：12-bit 下 1036 与 12 不同类，不能按低 10 位误判。
    {
        uint16_t a = 0, b = 0;
        CHECK(item_category_encode_with(c18, 0, 12, &a));
        CHECK(item_category_encode_with(c18, 0, 1036, &b));
        CHECK(!item_category_matches_type_flags_variant(a, b, c18));
        CHECK(item_category_matches_type_flags_variant(b, b, c18));
        CHECK(item_category_matches_type_flags_variant(a, a, c18));
    }

    // ---- 其他变体：旧行为迁移到 profile ----
    CHECK(qol::is_gem_remover_category(qol::GameSeries::kMonster, 1018));
    CHECK(!qol::is_gem_remover_category(qol::GameSeries::kMonster, 944));
    CHECK(qol::is_gem_remover_category(qol::GameSeries::kRampage, 944));
    CHECK(!qol::is_gem_remover_category(qol::GameSeries::kRampage, 1018));
    CHECK(!qol::is_gem_remover_category(qol::GameSeries::kC18, 1018));
    CHECK(!qol::is_gem_remover_category(qol::GameSeries::kOriginal, 1018));
    CHECK(qol::game::item_category_decode_for(qol::GameSeries::kOriginal, 0x3FFu << 6) == 1023);
    CHECK(qol::game::item_category_decode_for(qol::GameSeries::kC18Q, 0x3FFu << 6) == 1023);

    std::printf("item_rules_tests pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
