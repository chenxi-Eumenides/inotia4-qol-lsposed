# 多变体物品规则与编辑器支持方案

状态：实施中。

## 1. 问题

C18Q v1.52 的 `ITEMDATABASE` 从原版 1018 条扩到 4096 条，并新增 84 条有效物品。新增物品不保证连续：

- 1018–1034：应用材料
- 1035：究极宝石（静态表 class=24，但语义是宝石）
- 1036–1095：符文（6 组 × 10，效果由物品 ID 决定）
- 1096–1097：宝石强化卷
- 1098：随机前缀书
- 1102–1104：清洗书 / 前缀破限书 / 符文拆卸器
- 1099–1101、1105–4095：`text_id=0` 的填充行

这些物品的类别是 12-bit：`I_TYPE` bits6–15 是低 10 位，bits0–1 是高 2 位。现有模块大量位置按 10-bit 读取/写入，item_editor 也按 class 推断类型，因此只能正确覆盖 1018–1023。

本方案的约束：

1. 同一类型的物品不保证连续，必须支持任意 ID 集合。
2. 机制必须适用于所有变体和所有物品，不只 C18Q。
3. 本轮只有 C18Q profile 增加行为；其他变体逐字节保持现状。
4. 现有 10-bit 类别读写、物品变体分支、类型白名单全部迁移，不保留并行实现。
5. item_editor 只消费能力/规则，不识别变体身份。

## 2. 核心抽象

### 2.1 显式 ID 集合

规则的数据源是**严格升序、去重的显式 ID 数组**；profile 初始化时展平为排序的 `(id, rule_index)` 表，查询用二分。

不把区间作为运行期匹配语义。区间只允许出现在数据生成/宏输入阶段，最终产物必须是显式 ID 表，避免「同类型必然连续」的隐式假设。

```cpp
struct ItemIdSet {
    const uint16_t* ids;   // 严格升序、去重
    uint32_t count;
};
```

4096 条规模下二分成本可忽略；比 bitmap/perfect hash 更易审阅、增量维护和冲突检查。

### 2.2 规则字段与 presence bits

规则是「可选覆盖」，不是完整替换。用 presence bits 区分「未声明」和「显式关闭」。

```cpp
enum QolItemRuleField : uint32_t {
    kRuleHasTypeOverride    = 1u << 0,
    kRuleHasSemantics       = 1u << 1,
    kRuleHasPayloadDefaults = 1u << 2,
    kRuleHasEditPolicy      = 1u << 3,
    kRuleHasPlacement       = 1u << 4,
    kRuleHasUiText          = 1u << 5,
};

enum QolItemSemantic : uint32_t {
    kSemanticApplyMaterial    = 1u << 0,
    kSemanticJewelBody        = 1u << 1,
    kSemanticJewelRune        = 1u << 2,
    kSemanticGemEnhanceScroll = 1u << 3,
    kSemanticGemRemover       = 1u << 4,
    kSemanticConsumeOnApply   = 1u << 5,
};

struct QolItemRuleView {
    uint32_t fields;                 // QolItemRuleField
    QolItemType type_override;       // 仅 fields 含 kRuleHasTypeOverride 时有效
    uint32_t semantics;              // QolItemSemantic

    uint32_t payload_valid;          // 逐字段 presence
    int32_t default_jewel_type;
    int32_t default_jewel_value;
    int32_t default_count;

    uint32_t edit_policy;            // e.g. kJewelEditable
    uint32_t placement_flags;

    const char* ui_label;            // 静态字符串，nullptr = 未提供
    const char* ui_hint;
};
```

### 2.3 变体 profile

```cpp
struct QolItemVariantProfile {
    QolItemCategoryCodec category;
    uint8_t enchant_id_bits;        // C18=4，其余=5
    uint8_t enchant_level_bits;     // C18=6，其余=5
    uint8_t option_id_max;          // 88
    uint8_t option_map_kind;        // 0=原始，1=C18 37..88 映射
    uint8_t prefix_table_kind;      // 0=原版，1=C18
    uint8_t jewel_value_level_arg;  // 1=C18Q 的 GetJewelOptionValue 传等级
    const ItemRuleDef* rules;
    uint32_t rule_count;
};
```

规则定义：

```cpp
struct ItemRuleDef {
    ItemIdSet ids;
    QolItemRuleView view;
};
```

profile 初始化时：

1. 校验 codec 位宽合法、低/高位不重叠。
2. 校验 ID 升序/去重/越界。
3. 展平为 `ItemRuleEntry { uint16_t id; uint16_t rule_index; }`，按 id 排序。
4. 同一 ID 同一字段冲突直接初始化失败，profile 不可用。
5. 查询无命中返回 `fields=0`，表示沿用原生逻辑。

## 3. 类别 codec

```cpp
struct QolItemCategoryCodec {
    uint32_t struct_size;
    uint8_t category_bits;  // 总位宽
    uint8_t low_bits;
    uint8_t low_shift;
    uint8_t high_bits;
    uint8_t high_shift;
    uint8_t reserved[3];
};
```

解码：

```cpp
category = ((flags >> low_shift) & low_mask)
         | (((flags >> high_shift) & high_mask) << low_bits);
```

编码：

```cpp
flags = (preserved_flags & ~category_field_mask)
      | ((category & low_mask) << low_shift)
      | (((category >> low_bits) & high_mask) << high_shift);
```

要求：

- `category >= (1 << category_bits)` 返回 `InvalidArgument`，不静默截断。
- 编码必须保留品质 bits2–5 等非类别位；`preserved_flags` 由调用方传入。
- baseline：`low_bits=10, low_shift=6, high_bits=0`。
- C18/C18Q：`low_bits=10, low_shift=6, high_bits=2, high_shift=0`。

## 4. C18Q profile（显式 ID 集合）

```cpp
constexpr uint16_t kC18QApplyMaterialIds[] = {
    1018,1019,1020,1021,1022,1023,1024,1025,1026,1027,1028,1029,1030,1031,1032,1033,1034,
    1098,1102,1103,1104,
};
constexpr uint16_t kC18QJewelIds[] = {
    1035,
    1036,1037,1038,1039,1040,1041,1042,1043,1044,1045,
    1046,1047,1048,1049,1050,1051,1052,1053,1054,1055,
    1056,1057,1058,1059,1060,1061,1062,1063,1064,1065,
    1066,1067,1068,1069,1070,1071,1072,1073,1074,1075,
    1076,1077,1078,1079,1080,1081,1082,1083,1084,1085,
    1086,1087,1088,1089,1090,1091,1092,1093,1094,1095,
};
constexpr uint16_t kC18QJewelRuneIds[] = { /* 1036..1095，同上但去掉 1035 */ };
constexpr uint16_t kC18QGemEnhanceIds[] = {1096, 1097};
```

规则：

| 规则 | ID 集合 | 类型 | 语义 |
|---|---|---|---|
| 应用材料 | 1018–1034, 1098, 1102–1104 | `kApplyMaterial` | `kSemanticApplyMaterial | kSemanticConsumeOnApply` |
| 究极宝石 | 1035 | `kJewel` | `kSemanticJewelBody`，默认 jewel 0/0，可编辑 |
| 符文 | 1036–1095 | `kJewel` | `kSemanticJewelRune`，默认 jewel 0/0，不可编辑，`place_flags=0` |
| 宝石强化卷 | 1096–1097 | `kGemEnhanceScroll` | `kSemanticGemEnhanceScroll | kSemanticConsumeOnApply` |

1099–1101、1105–4095 不注册规则；静态数据按 `text_id=0` 过滤。

其他变体：

- C18：12-bit codec、4-bit enchant id、6-bit enchant level、C18 option map、C18 prefix table；规则表本轮为空（后续可加）。
- Monster：10-bit；1018 宝石拆卸器规则（`kGemRemover`，不消耗）。
- Rampage：10-bit；944 宝石拆卸器规则。
- Original / Overhaul / 未知：baseline 10-bit，空规则。

## 5. item port 5.8

`QOL_PORT_ITEM` 升至 `{5, 8}`，只尾部追加，旧消费者不受影响。

```cpp
struct QolItemPortRulesApi {
    uint32_t struct_size;
    QolResult (*category_codec)(QolItemCategoryCodec* out);
    QolResult (*decode_category)(uint16_t flags, uint16_t* out_category);
    QolResult (*encode_category)(uint16_t preserved_flags, uint16_t category,
                                 uint16_t* out_flags);
    QolResult (*resolve_item_rule)(uint16_t item_id, QolItemRuleView* out_rule);
    QolResult (*is_static_item_candidate)(uint16_t item_id, int32_t* out_enabled);
    QolResult (*variant_profile)(QolItemVariantView* out_profile);
};
```

`QolItemVariantView` 暴露 enchant 位宽、option/prefix 类型、规则查询等只读字段。字符串为静态字面量，生命周期至进程结束。

版本校验：

- `qol_item_port_rules_size_valid(port)` 检查 `struct_size` 覆盖新增尾字段。
- 旧消费者只读旧前缀。
- item_editor 在 12-bit 变体上若 rules API 不可用，禁用写入动作并提示，不静默按 10-bit 截断。

## 6. 消费端改造

### 6.1 game 层

所有类别 raw 位域读写统一走 `game/item_category_codec`：

- `game/adapter_ports/item_port.cpp`：view/category/type/stats
- `game/adapter_ports/game_host_port.cpp`：`read_item_category` 及 0x3FF 上界
- `game/access/attr_range_ui.cpp`：`attr_item_category`、C18 jewel range
- `game/access/item_class.cpp`：category、bounds、use type、count encoding
- `game/read/item_class.h/.cpp`：`item_category_matches_type_flags`
- `game/ops/item_inventory_state_write.cpp`：`gained.category`、scroll category、replace guard
- `game/ops/character_state_read.cpp`
- `game/state/game_state.cpp`
- `game_system.cpp`
- `game/access/shop.cpp`
- `game/access/inventory_legacy_read.cpp`
- `core/native/inventory_trade.cpp`
- `host/legacy_json_builders.h`

上界统一由 profile `category_max` 提供。

### 6.2 core.item

`read_item_type`：

1. 先解码 category。
2. `resolve_item_rule(category)`；`fields & kRuleHasTypeOverride` 时返回 `type_override`。
3. 否则走现有原生判定。

`is_gem_remover_category` 改为 profile 语义查询；monster/rampage 规则迁移到 profile。

### 6.3 item_editor

- `draft` 持有 `QolItemRuleView` 与 `QolItemVariantView`，不把 `variant_series` 作为业务分支。
- `action_payload_header`：
  - 用 `variant.encode_category(preserved_flags, item_id, &type_flags)`。
  - `preserved_flags` 只包含非类别位（raw rarity 等）。
- 类型：`rule.type_override` 优先，class 映射只作 fallback。
- 宝石/符文：
  - `kSemanticJewelBody` → 宝石 UI，允许编辑（若 `edit_policy` 允许）。
  - `kSemanticJewelRune` → 符文 UI，显示 `ui_hint`，禁用宝石属性编辑。
- payload 默认值：`rule.default_jewel_type/value`；未提供时保持现有默认。
- 落位：`rule.placement_flags` 优先；符文等 `place_flags=0`，禁止合并。
- 附魔：`variant.enchant_id_bits/enchant_level_bits` 替代 `variant_series == 4`。
- 前缀：`variant.prefix_table_kind` 替代 `variant_series == 4`。
- 词条提示/映射：`variant.option_map_kind`、`jewel_value_level_arg` 替代 C18/C18Q 分支。

### 6.4 静态数据

`StaticData.buildItemStaticData` 在 class 分组前过滤 `u16[0] == 0` 的记录；`buildItemNames`、`buildItemIdToIndex` 同步跳过 `u16[0] <= 0`。这是数据有效性规则，不依赖变体身份。

## 7. 迁移清单

必须迁移：

1. 类别解码/编码：explorer 清单第 1 组全部。
2. 类型/语义：item_port `read_item_type`、`contracts/item_type.h` 消费点、extension_bag/custom_recipe/attribute_quality/autosell 的宝石/拆卸器/应用材料判断。
3. item_editor：`actions.h`、`actions.cpp`、`enchant_card.cpp`、`numeric_card.cpp`、`prefix_card.cpp`、`option_card.cpp`、`draft.cpp`、`panel.cpp` 中所有 `variant_series == 4` 与宝石 class 分支。
4. 测试：`test_item_facts_dispatch.cpp`、`test_item_editor_draft.cpp`、`test_inventory_hook_stage4.cpp`、`test_game_variant.cpp`、`test_infra_data.cpp`。
5. 文档：`docs/reference/game/bag.md`、`docs/reference/plugins/item_editor.md`、`docs/reference/plugins/core.item.md` 相关段落。

可后续：`tools/web/qol-bak-export.html`（存档导出工具）、纯诊断 JSON。

## 8. 测试与验收

Host：

- 13-bit 假 profile：`low_bits=10, low_shift=6, high_bits=3, high_shift=0`，往返 0/8191，8192 拒绝；不引用 C18Q。
- C18Q：1018/1023/1024/1035/1036/1095/1096/1104 的 codec/type/semantics/defaults。
- 非连续集合：1035、1036、1095、1099、1104、1105 命中/不命中。
- 原版/Monster/Rampage：10-bit 往返、宝石拆卸器语义。
- replace guard：1036 vs 12 不同类。
- 静态数据：混合有效/填充行，输出只保留有效记录且次序不变。

真机（C18Q v1.52）：

- 短剑 37、卷轴 40、宝石 65，无填充项。
- 生成 1018/1024/1035/1036/1104，名称/图标/类型/语义正确。
- 1036 符文被 `i4mod_rune_query` 识别，存档往返。
- 1096 放入背包不与低 10 位相同物品错误合并。
- 已装备物品替换为 1036 被拒绝，不崩溃。
- 原版/Monster 冒烟与改动前一致。

验收红线：

- 物品业务路径不再出现 10-bit 类别掩码。
- 不再按 `series ==` 选择物品语义。
- 不再有变体物品 ID 白名单。
- 13-bit 假 profile 测试独立通过。

## 9. 提交切分

1. `feat(contracts): 变体物品规则契约与 item port 5.8`
2. `refactor(game): 类别 codec 全路径迁移`
3. `feat(core.item): profile 驱动的物品类型/语义`
4. `feat(static-data): 过滤零名称物品填充行`
5. `feat(item_editor): 规则/能力驱动编辑器`
6. `test/docs: 多变体物品规则矩阵`

每提交不改变版本号；真机行为未验收时只能标记 `NOT_ACCEPTED`。
