#include "game/variants/item_rules.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace qol::game {
namespace {

using contracts::ItemIdSet;
using contracts::ItemRuleDef;
using contracts::QolItemCategoryCodec;
using contracts::QolItemRuleView;
using contracts::QolItemSemantic;
using contracts::QolItemType;
using contracts::QolItemVariantView;

// ---- C18Q v1.52 规则数据：显式 ID 表，不依赖连续性 ----

constexpr uint16_t kC18QApplyIds[] = {
    1018, 1019, 1020, 1022, 1023, 1024, 1025, 1026, 1027, 1028,
    1029, 1030, 1031, 1032, 1033, 1034, 1098, 1102, 1103, 1104,
};

constexpr uint16_t kC18QGemRemoverIds[] = {1021};

constexpr uint16_t kC18QJewelBodyIds[] = {1035};

constexpr uint16_t kC18QJewelRuneIds[] = {
    1036, 1037, 1038, 1039, 1040, 1041, 1042, 1043, 1044, 1045,
    1046, 1047, 1048, 1049, 1050, 1051, 1052, 1053, 1054, 1055,
    1056, 1057, 1058, 1059, 1060, 1061, 1062, 1063, 1064, 1065,
    1066, 1067, 1068, 1069, 1070, 1071, 1072, 1073, 1074, 1075,
    1076, 1077, 1078, 1079, 1080, 1081, 1082, 1083, 1084, 1085,
    1086, 1087, 1088, 1089, 1090, 1091, 1092, 1093, 1094, 1095,
};

constexpr uint16_t kC18QGemEnhanceIds[] = {1096, 1097};

constexpr QolItemRuleView kC18QApplyRule{
    sizeof(QolItemRuleView),
    contracts::kItemRuleHasTypeOverride | contracts::kItemRuleHasSemantics |
        contracts::kItemRuleHasPlacement | contracts::kItemRuleHasUiText,
    QolItemType::kApplyMaterial,
    contracts::kItemSemanticApplyMaterial | contracts::kItemSemanticConsumeOnApply,
    -1, 0, 0,
    0,
    0,
    "应用材料",
    nullptr,
};

constexpr QolItemRuleView kC18QGemRemoverRule{
    sizeof(QolItemRuleView),
    contracts::kItemRuleHasTypeOverride | contracts::kItemRuleHasSemantics |
        contracts::kItemRuleHasPlacement | contracts::kItemRuleHasUiText,
    QolItemType::kGemRemover,
    contracts::kItemSemanticGemRemover,
    -1, 0, 0,
    0,
    0,
    "宝石拆卸器",
    nullptr,
};

constexpr QolItemRuleView kC18QJewelBodyRule{
    sizeof(QolItemRuleView),
    contracts::kItemRuleHasTypeOverride | contracts::kItemRuleHasSemantics |
        contracts::kItemRuleHasPayloadDefaults | contracts::kItemRuleHasEditPolicy |
        contracts::kItemRuleHasPlacement | contracts::kItemRuleHasUiText,
    QolItemType::kJewel,
    contracts::kItemSemanticJewelBody,
    0, 0, 0,
    contracts::kItemEditJewelAttributes,
    0,
    "宝石",
    nullptr,
};

constexpr QolItemRuleView kC18QJewelRuneRule{
    sizeof(QolItemRuleView),
    contracts::kItemRuleHasTypeOverride | contracts::kItemRuleHasSemantics |
        contracts::kItemRuleHasPayloadDefaults | contracts::kItemRuleHasPlacement |
        contracts::kItemRuleHasUiText,
    QolItemType::kJewel,
    contracts::kItemSemanticJewelRune,
    0, 0, 0,
    0,
    0,
    "符文",
    "符文效果由物品 ID 决定",
};

constexpr QolItemRuleView kC18QGemEnhanceRule{
    sizeof(QolItemRuleView),
    contracts::kItemRuleHasTypeOverride | contracts::kItemRuleHasSemantics |
        contracts::kItemRuleHasPlacement | contracts::kItemRuleHasUiText,
    QolItemType::kGemEnhanceScroll,
    contracts::kItemSemanticGemEnhanceScroll | contracts::kItemSemanticConsumeOnApply,
    -1, 0, 0,
    0,
    0,
    "宝石强化卷",
    nullptr,
};

constexpr ItemRuleDef kC18QRules[] = {
    {{kC18QApplyIds, static_cast<uint32_t>(sizeof(kC18QApplyIds) /
                                           sizeof(kC18QApplyIds[0]))},
     kC18QApplyRule},
    {{kC18QGemRemoverIds, static_cast<uint32_t>(sizeof(kC18QGemRemoverIds) /
                                                 sizeof(kC18QGemRemoverIds[0]))},
     kC18QGemRemoverRule},
    {{kC18QJewelBodyIds, static_cast<uint32_t>(sizeof(kC18QJewelBodyIds) /
                                               sizeof(kC18QJewelBodyIds[0]))},
     kC18QJewelBodyRule},
    {{kC18QJewelRuneIds, static_cast<uint32_t>(sizeof(kC18QJewelRuneIds) /
                                               sizeof(kC18QJewelRuneIds[0]))},
     kC18QJewelRuneRule},
    {{kC18QGemEnhanceIds, static_cast<uint32_t>(sizeof(kC18QGemEnhanceIds) /
                                                sizeof(kC18QGemEnhanceIds[0]))},
     kC18QGemEnhanceRule},
};

// ---- Monster / Rampage：旧的宝石拆卸器特判迁移为规则 ----

constexpr uint16_t kMonsterGemRemoverIds[] = {1018};
constexpr uint16_t kRampageGemRemoverIds[] = {944};

constexpr QolItemRuleView kGemRemoverRule{
    sizeof(QolItemRuleView),
    contracts::kItemRuleHasTypeOverride | contracts::kItemRuleHasSemantics |
        contracts::kItemRuleHasUiText,
    QolItemType::kGemRemover,
    contracts::kItemSemanticGemRemover,
    -1, 0, 0,
    0,
    0,
    "宝石拆卸器",
    nullptr,
};

constexpr QolItemRuleView kRampageGemRemoverRule{
    sizeof(QolItemRuleView),
    contracts::kItemRuleHasTypeOverride | contracts::kItemRuleHasSemantics |
        contracts::kItemRuleHasUiText,
    QolItemType::kGemRemover,
    contracts::kItemSemanticGemRemover | contracts::kItemSemanticConsumeOnApply,
    -1, 0, 0,
    0,
    0,
    "宝石拆卸器",
    nullptr,
};

constexpr ItemRuleDef kMonsterRules[] = {
    {{kMonsterGemRemoverIds, 1}, kGemRemoverRule},
};
constexpr ItemRuleDef kRampageRules[] = {
    {{kRampageGemRemoverIds, 1}, kRampageGemRemoverRule},
};

// ---- 变体布局 ----

constexpr QolItemVariantView make_variant_view(bool twelve_bit, uint8_t enchant_id_bits,
                                                uint8_t enchant_level_bits,
                                                uint8_t enchant_map_kind,
                                                uint8_t option_map_kind,
                                                uint8_t prefix_table_kind,
                                                uint8_t jewel_value_level_arg,
                                                uint8_t option_value_scaled) {
    QolItemVariantView view{};
    view.struct_size = sizeof(QolItemVariantView);
    view.category = twelve_bit ? contracts::item_category_codec_12bit()
                               : contracts::item_category_codec_10bit();
    view.enchant_id_bits = enchant_id_bits;
    view.enchant_level_bits = enchant_level_bits;
    view.enchant_map_kind = enchant_map_kind;
    view.option_id_max = 88;
    view.option_map_kind = option_map_kind;
    view.prefix_table_kind = prefix_table_kind;
    view.jewel_value_level_arg = jewel_value_level_arg;
    view.option_value_scaled = option_value_scaled;
    return view;
}

constexpr QolItemVariantView kDefaultView = make_variant_view(false, 5, 5, 0, 0, 0, 0, 0);
constexpr QolItemVariantView kC18View = make_variant_view(true, 4, 6, 1, 1, 1, 0, 1);
constexpr QolItemVariantView kC18QView = make_variant_view(true, 5, 5, 0, 0, 0, 1, 0);

constexpr VariantApplyRoute kC18QApplyRoutes[] = {
    {1018, VariantApplyAction::kMaintenance, 0},
    {1019, VariantApplyAction::kMaintenance, 1},
    {1020, VariantApplyAction::kMaintenance, 2},
    {1021, VariantApplyAction::kGemRemove, 0},
    {1022, VariantApplyAction::kPrefixApply, 1},
    {1023, VariantApplyAction::kPrefixApply, 2},
    {1024, VariantApplyAction::kPrefixApply, 3},
    {1025, VariantApplyAction::kPrefixApply, 4},
    {1026, VariantApplyAction::kPrefixApply, 5},
    {1027, VariantApplyAction::kPrefixApply, 6},
    {1028, VariantApplyAction::kPrefixApply, 7},
    {1029, VariantApplyAction::kPrefixApply, 8},
    {1030, VariantApplyAction::kPrefixApply, 9},
    {1031, VariantApplyAction::kPrefixApply, 10},
    {1032, VariantApplyAction::kPrefixApply, 11},
    {1033, VariantApplyAction::kPrefixApply, 12},
    {1034, VariantApplyAction::kPrefixApply, 13},
    {1096, VariantApplyAction::kGemEnhance, 0},
    {1097, VariantApplyAction::kGemEnhance, 0},
    {1098, VariantApplyAction::kPrefixRandom, -1},
    {1102, VariantApplyAction::kPrefixClean, 0},
    {1103, VariantApplyAction::kPrefixBreak, 0},
};

struct VariantProfile {
    QolItemVariantView view;
    const ItemRuleDef* rules;
    uint32_t rule_count;
    const VariantApplyRoute* apply_routes;
    uint32_t apply_route_count;
};

constexpr VariantProfile kDefaultProfile{kDefaultView, nullptr, 0, nullptr, 0};
constexpr VariantProfile kC18Profile{kC18View, nullptr, 0, nullptr, 0};
constexpr VariantProfile kC18QProfile{
    kC18QView, kC18QRules,
    static_cast<uint32_t>(sizeof(kC18QRules) / sizeof(kC18QRules[0])),
    kC18QApplyRoutes,
    static_cast<uint32_t>(sizeof(kC18QApplyRoutes) / sizeof(kC18QApplyRoutes[0]))};
constexpr VariantProfile kMonsterProfile{
    kDefaultView, kMonsterRules,
    static_cast<uint32_t>(sizeof(kMonsterRules) / sizeof(kMonsterRules[0])), nullptr, 0};
constexpr VariantProfile kRampageProfile{
    kDefaultView, kRampageRules,
    static_cast<uint32_t>(sizeof(kRampageRules) / sizeof(kRampageRules[0])), nullptr, 0};

const VariantProfile& profile_for(GameSeries series) {
    switch (series) {
        case GameSeries::kC18: return kC18Profile;
        case GameSeries::kC18Q: return kC18QProfile;
        case GameSeries::kMonster: return kMonsterProfile;
        case GameSeries::kRampage: return kRampageProfile;
        default: return kDefaultProfile;
    }
}

// 规则表展平：显式 ID -> rule index，按 ID 排序后二分。
constexpr uint32_t kMaxRuleIds = 256;
struct RuleEntry {
    uint16_t id;
    uint16_t rule_index;
};
struct RuleTable {
    std::array<RuleEntry, kMaxRuleIds> entries{};
    uint32_t count = 0;
    bool valid = true;
};

RuleTable build_rule_table(const VariantProfile& profile) {
    RuleTable table{};
    if (profile.rule_count > 0 && profile.rules == nullptr) {
        table.valid = false;
        return table;
    }
    for (uint32_t rule_index = 0; rule_index < profile.rule_count; ++rule_index) {
        const ItemRuleDef& rule = profile.rules[rule_index];
        if (rule.ids.count > 0 && rule.ids.ids == nullptr) {
            table.valid = false;
            return table;
        }
        for (uint32_t index = 0; index < rule.ids.count; ++index) {
            const uint16_t id = rule.ids.ids[index];
            if (table.count >= kMaxRuleIds) {
                table.valid = false;
                return table;
            }
            table.entries[table.count++] = RuleEntry{id, static_cast<uint16_t>(rule_index)};
        }
    }
    std::sort(table.entries.begin(), table.entries.begin() + table.count,
              [](const RuleEntry& lhs, const RuleEntry& rhs) { return lhs.id < rhs.id; });
    for (uint32_t index = 1; index < table.count; ++index) {
        if (table.entries[index - 1].id == table.entries[index].id) {
            table.valid = false;
            break;
        }
    }
    return table;
}

struct RuleTables {
    RuleTable base = build_rule_table(kDefaultProfile);
    RuleTable c18 = build_rule_table(kC18Profile);
    RuleTable c18q = build_rule_table(kC18QProfile);
    RuleTable monster = build_rule_table(kMonsterProfile);
    RuleTable rampage = build_rule_table(kRampageProfile);
};

const RuleTables& rule_tables() {
    static const RuleTables tables;
    return tables;
}

const RuleTable& table_for(GameSeries series) {
    const RuleTables& tables = rule_tables();
    switch (series) {
        case GameSeries::kC18: return tables.c18;
        case GameSeries::kC18Q: return tables.c18q;
        case GameSeries::kMonster: return tables.monster;
        case GameSeries::kRampage: return tables.rampage;
        default: return tables.base;
    }
}

const ItemRuleDef* find_rule(const VariantProfile& profile, const RuleTable& table,
                             uint16_t id, uint16_t* out_rule_index) {
    if (!table.valid) return nullptr;
    uint32_t first = 0;
    uint32_t last = table.count;
    while (first < last) {
        const uint32_t mid = first + (last - first) / 2;
        const RuleEntry& entry = table.entries[mid];
        if (entry.id < id) {
            first = mid + 1;
        } else if (entry.id > id) {
            last = mid;
        } else {
            if (out_rule_index != nullptr) *out_rule_index = entry.rule_index;
            return &profile.rules[entry.rule_index];
        }
    }
    return nullptr;
}

GameSeries current_series() {
    qol::game_variant_init();
    return qol::game_variant().series;
}

}  // namespace

const contracts::QolItemVariantView& item_variant_view_for(GameSeries series) {
    return profile_for(series).view;
}

const contracts::QolItemCategoryCodec& current_item_category_codec() {
    return profile_for(current_series()).view.category;
}

const contracts::QolItemVariantView& current_item_variant_view() {
    return profile_for(current_series()).view;
}

uint16_t item_category_decode_for(GameSeries series, uint16_t type_flags) {
    return contracts::item_category_decode_with(profile_for(series).view.category, type_flags);
}

uint16_t item_category_decode_current(uint16_t type_flags) {
    return item_category_decode_for(current_series(), type_flags);
}

bool item_category_encode_for(GameSeries series, uint16_t preserved_flags, uint16_t category,
                              uint16_t* out_flags) {
    return contracts::item_category_encode_with(profile_for(series).view.category,
                                                preserved_flags, category, out_flags);
}

bool item_category_encode_current(uint16_t preserved_flags, uint16_t category,
                                  uint16_t* out_flags) {
    return item_category_encode_for(current_series(), preserved_flags, category, out_flags);
}

int32_t item_category_max_current() {
    const auto& view = current_item_variant_view();
    return static_cast<int32_t>((1u << view.category.category_bits) - 1u);
}

QolResult resolve_item_rule_for(GameSeries series, uint16_t item_id,
                                contracts::QolItemRuleView* out_rule) {
    if (out_rule == nullptr) {
        return contracts::error(kQolErrInvalidArgument, "invalid item rule output", 25);
    }
    *out_rule = QolItemRuleView{};
    out_rule->struct_size = sizeof(QolItemRuleView);

    const VariantProfile& profile = profile_for(series);
    const RuleTable& table = table_for(series);
    if (!table.valid) {
        return contracts::error(kQolErrInternal, "item rule table invalid", 24);
    }
    uint16_t rule_index = 0;
    const ItemRuleDef* rule = find_rule(profile, table, item_id, &rule_index);
    if (rule == nullptr) return contracts::ok();
    *out_rule = rule->view;
    return contracts::ok();
}

QolResult resolve_item_rule_current(uint16_t item_id,
                                    contracts::QolItemRuleView* out_rule) {
    return resolve_item_rule_for(current_series(), item_id, out_rule);
}

bool is_gem_remover_category(GameSeries series, int category) {
    if (category < 0 || category > 0xFFFF) return false;
    QolItemRuleView rule{};
    const QolResult result = resolve_item_rule_for(
        series, static_cast<uint16_t>(category), &rule);
    return contracts::succeeded(result) &&
           (rule.semantics & contracts::kItemSemanticGemRemover) != 0;
}

const VariantApplyRoute* resolve_variant_apply_route(uint16_t item_id) {
    const VariantProfile& profile = profile_for(game_variant().series);
    if (profile.apply_routes == nullptr || profile.apply_route_count == 0) return nullptr;
    size_t lo = 0;
    size_t hi = profile.apply_route_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (profile.apply_routes[mid].item_id < item_id) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < profile.apply_route_count && profile.apply_routes[lo].item_id == item_id) {
        return &profile.apply_routes[lo];
    }
    return nullptr;
}

}  // namespace qol::game

namespace qol {

bool is_gem_remover_category(GameSeries series, int category) {
    return qol::game::is_gem_remover_category(series, category);
}

}  // namespace qol
