# 变体拖动应用桥（extension bag → variant apply）

## 目标

让扩展背包内的物品→物品拖动进入变体/原版自己的 apply 判定与应用代码；模块不实现物品语义路由。

## 现状

- 扩展背包内部 apply 已调用 `character_extras.read.can_apply_stuff` 与
  `extension_bag_write_port.equipment.apply_stuff`，最终落到原生
  `UIEquip_IsApplyStuff` / `UIEquip_ApplyStuff`。
- C18Q v1.52 的原生 apply 判定仍按 10-bit 类别：
  - 只认强化卷 16–25、946/947，宝石 28–32、1035，混沌恢复 944；
  - 新物品 1018–1104 基本不命中；
  - 符文 1040–1049、1052–1056 的低 10 位与强化卷/基础宝石碰撞，会被误用。
- 变体 `libi4lua2.so` 已有自己的前缀原语：
  - `i4mod_prefix_query` / `i4mod_prefix_apply`
  - `i4mod_prefix_clean` / `i4mod_prefix_break`

## 实现

新增 `game/variants/variant_apply.{h,cpp}`，在 `character_extras_port` 与
`extension_bag_write_port` 中作为**前置桥**：

- `variant_apply_can_apply(target, material)`：
  - 通过 `resolve_variant_apply_route(item_id)` 查当前 `VariantProfile`，不再按 `GameSeries` 写分支；
  - 先用 `VariantProfile` 的 `kItemSemanticJewelRune` 判断符文；符文一律返回“不可 apply”，让拖动退回移动/交换。`i4mod_rune_query` 不是布尔判定（会对任意物品合成记录并返回 1），不能用来识别宝石/符文；
  - 路由表放在 `VariantProfile` 内，apply 桥只查 profile；
  - 前缀类调用 `i4mod_prefix_query` 读目标状态：空前缀才可应用，非空才可清洗/破限；
  - 保养套装只要求目标为真实装备。
- `variant_apply_apply(target, material)`：
  - 调用变体自己的 `i4mod_prefix_apply` / `_clean` / `_break` / 随机前缀；
  - 保养套装调用原版 `ITEMSYSTEM_ApplyDurability`；该函数返回值不是成功布尔（原版 CreateItem 也忽略），调用完成即视为动作执行；
  - 1021 先 `i4x_gemremove_preflight`，再调 `i4x_gemremove_apply` 取实际结果；拆卸器不消耗；
  - 1096/1097 先由 `i4gem_drag_match` 判目标宝石，`i4gem_ensure` 建/取 sidecar，再调 `i4gem_strengthen_apply`；只有返回 1 才消耗卷轴，0/-1 不消耗；
  - 上述成功消耗均经 `INVEN_ConsumeItem`。
- 未命中路由、变体接口不可用、非 C18Q：返回 false，调用方回退原生。
- 扩展背包的 save/token/consume 协调不变；模块不新增物品效果判断。
- 新增 `plugins/apply_stuff`：以入口 hook 桥接原生 `UIEquip_IsApplyStuff` / `UIEquip_ApplyStuff`，未命中变体路由时调用 backup。原版袋和扩展袋因此走同一份变体分支。
- 插件不直接依赖 game 层：`QOL_PORT_ITEM_EXTRAS` 追加 `variant_apply_can/apply`，由 game adapter 转发到 `variant_apply`。

## 路由表

表位于 `game/variants/item_rules.cpp` 的 C18Q `VariantProfile`，由
`resolve_variant_apply_route` 查询；`variant_apply` 不含 C18Q 分支。

| ID | 入口 | 参数 |
|---|---|---|
| 1018–1020 | `ITEMSYSTEM_ApplyDurability` | 0/1/2 |
| 1022–1034 | `i4mod_prefix_apply` | 1..13（0 表示随机，仅 1098 使用） |
| 1098 | 随机前缀（`i4mod_prefix_apply` + `MATH_GetRandom(0,12)`） | -1 |
| 1102 | `i4mod_prefix_clean` | — |
| 1103 | `i4mod_prefix_break` | — |
| 1021 | `i4x_gemremove_preflight` / `i4x_gemremove_apply` | 取实际拆卸结果；拆卸器不消耗 |
| 1096/1097 | `i4gem_ensure` / `i4gem_strengthen_apply` | 目标为宝石；outcome=1 才消耗卷轴 |

未列出：1035、1036–1095、1104，保持原版/交换。

## 版本门控

`item_extras_port.cpp` 经 `game/symbols/module_symbol_registry` 的
`module_function("libi4lua2.so", name)` 解析具名动态符号：

- `i4mod_prefix_apply`
- `i4mod_prefix_query`
- `i4mod_prefix_clean`
- `i4mod_prefix_break`
- `i4x_gemremove_preflight` / `i4x_gemremove_apply`（1021）
- `i4gem_drag_match` / `i4x_gem_drag_apply`（目标匹配）
- `i4gem_ensure` / `i4gem_strengthen_apply`（1096/1097）

不写版本偏移，也不校验函数序言；符号缺失、非 STT_FUNC 或库未加载时返回
Unsupported，桥回退原生。未加载时不缓存否定结果，后续调用重试。

## 生效范围与条件

- 原版袋/装备槽：经 `apply_stuff` 插件的原生 `UIEquip_*` 入口 hook；
- 扩展背包内部同袋物品→物品 apply；
- 扩展背包源→外部目标/装备槽 apply；
- 前置条件沿用扩展背包：同袋、源为 apply 材料、句柄/控件一致、`can_apply_stuff` 为真、
  save OK、token 可取；
- 原版背包/装备槽拖动不受影响（仍走原生 `UIEquip_*`）。

## 验证

- `variant_apply_tests`：前缀空/非空、清洗、破限、随机、符文拦截、保养、非 C18Q、变体失败不消耗。
- `host_adapter_tests` 构建通过；运行期既有 panels 断言失败与本次无关。
- `scripts/build-debug.sh` 通过；真机待验收。
