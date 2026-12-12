# 文档导航

本文说明 `docs/` 内文档的目录、职责和阅读入口。目标架构见根目录 `ARCHITECTURE.md`。

## 按任务查找

| 任务 | 首选文档 | 相关文档 |
|---|---|---|
| 了解模块、安装和基本使用 | 根目录 `README.md` | `guides/game-guide.md` |
| 使用 HTTP API | `reference/api-reference.md` | `guides/game-guide.md` |
| 理解 API 服务开关与 OP 权限边界 | `refactor/api-optional-op-design.md` | `reference/api-reference.md` §7.6/§8、`reference/plugins/core.api.md` |
| 构建、部署与设备验收 | `guides/build-and-deploy.md` | `reference/api-reference.md`（涉及 API 验收时）、`reference/logging.md`（崩溃取证） |
| 排查崩溃、读日志与符号化 | `reference/logging.md` | `reference/logging-standards.md`（记录规范）、`guides/build-and-deploy.md` §3.3/§3.3.1 |
| 写日志或审计日志 | `reference/logging-standards.md` | `reference/logging.md`（格式与文件契约）、`refactor/plugin-audit-playbook.md` |
| 修改源码或设计边界 | 根目录 `ARCHITECTURE.md` | `refactor/`、相关 `reference/plugins/` |
| 入口 hook 原语 / hook 库选型 | `refactor/hook-engine-decision.md` | `ARCHITECTURE.md` §3.2、`patch/`、`hooks/` |
| 插件审计 | `refactor/plugin-audit-playbook.md` | `refactor/audits/`、`refactor/issues.md` |
| 插件重构架构指导 | `refactor/plugin-architecture-guide.md` | `refactor/extension-bag/final-architecture.md` |
| 配置 `enable` 与插件生命周期方案评审 | `refactor/config-enable-lifecycle-proposal.md` | `ARCHITECTURE.md` §7.2/§8.2、`reference/api-reference.md` §7.6 |
| 查询验证标准和当前欠账 | `refactor/verification.md` | `refactor/verification/`、`refactor/slot-data-contract.md` |
| 理解原版游戏机制 | `reference/game/` | `archive/` 中相关历史记录仅用于追溯 |
| 了解原版 so 结构、函数族与可替换边界 | `reference/game/native-binary.md` | `reference/game/runtime.md`、`reference/game/game-systems.md` |

## 目录职责

### `reference/`：稳定参考资料

保存当前可复用的事实和契约。

- `api-reference.md`：HTTP API 路径、方法、参数、响应和状态码的唯一权威。
- `logging.md`：日志行格式、级别与域、文件清单与保留/轮转策略、`qol-crash.log`/`java-crash.log` 格式契约与符号化用法的唯一权威。
- `logging-standards.md`：日志等级语义、重试分级、正文结构、频率与去重责任、审计流程与验收指标的当前权威；写日志和审计日志都以它为准。
- `capacity.md`：模块固定容量、派生关系、编译期断言与扩容规则。
- `game/`：原版游戏系统与逆向结论。
- `game/attributes.md`：角色属性体系——主属性、attr 0-31、隐藏扩展区、面板可见集合与不属于属性的全局加成。
- `game/item-equipment-limits.md`：装备字段位宽、前缀→品质映射、附魔/强化/孔位上限及原生限制与系统安全限制的区分。
- `game/cooldown.md`：技能、药水与道具冷却的运行时结构、时长公式、tick 时间基准、复活卷轴与 monster v29 变体差异、符号地址。
- `game/runtime.md`：单线程主循环、固定 60ms 逻辑帧、全局 tick、主循环入口与帧锚点、主菜单/世界状态机。
- `game/native-binary.md`：原版 v1.3.2 解包位置、`libgame.so` ELF 指标、函数族构成、调用/全局状态耦合与替换边界分层。
- `game/equipment.md`：群友推荐的可获得与不可获得装备清单。
- `plugins/`：官方插件当前职责与实现参考。

插件参考：[`core.world`](reference/plugins/core.world.md)、[`core.item`（对外契约）](reference/plugins/core.item.md)、[`core.item-internals`](reference/plugins/core.item-internals.md)（core.item 内部实现参考）、[`better_move`（对外契约）](reference/plugins/better_move.md)、[`better_move-internals`](reference/plugins/better_move-internals.md)（内部实现参考）、[`combat_move`（对外契约）](reference/plugins/combat_move.md)、[`combat_move-internals`](reference/plugins/combat_move-internals.md)（内部实现参考）、[`core.character`](reference/plugins/core.character.md)、[`core.quest`](reference/plugins/core.quest.md)、[`core.system`](reference/plugins/core.system.md)、[`core.feature`（对外契约）](reference/plugins/core.feature.md)、[`core.feature-internals`](reference/plugins/core.feature-internals.md)（内部实现参考）、[`core.craft`](reference/plugins/core.craft.md)、[`craft_lottery`](reference/plugins/craft_lottery.md)、[`core.save`](reference/plugins/core.save.md)、[`settings`](reference/plugins/settings.md)、[`core.api`](reference/plugins/core.api.md)、[`core.custom_ui`](reference/plugins/core.custom_ui.md)、[`core.data`](reference/plugins/core.data.md)、[`core.ui_state`](reference/plugins/core.ui_state.md)、[`module_health`](reference/plugins/module_health.md)、[`attribute_quality`](reference/plugins/attribute_quality.md)、[`autosell`（对外契约）](reference/plugins/autosell.md)、[`autosell-internals`](reference/plugins/autosell-internals.md)（内部实现参考）、[`custom_recipe`](reference/plugins/custom_recipe.md)、[`attribute_range_display`](reference/plugins/attribute_range_display.md)、[`character_panel`](reference/plugins/character_panel.md)、[`push_all`](reference/plugins/push_all.md)、[`world_teleport`](reference/plugins/world_teleport.md)、[`custom_map`](reference/plugins/custom_map.md)、[`stack_limit`](reference/plugins/stack_limit.md)、[`extension_bag`](reference/plugins/extension_bag.md)、[`save_backup`](reference/plugins/save_backup.md)、[`special_equip`](reference/plugins/special_equip.md)、[`world_tuning`](reference/plugins/world_tuning.md)、[`popup_blocker`](reference/plugins/popup_blocker.md)、[`damage_widen`（对外契约）](reference/plugins/damage_widen.md)、[`damage_widen-internals`](reference/plugins/damage_widen-internals.md)（内部实现参考）。

插件参考还包括：[`item_editor`](reference/plugins/item_editor.md)。

模块平台兜底提示（非业务插件）：[`module_error_dialog`](reference/plugins/module_error_dialog.md)。

### `guides/`：操作指南

说明读者如何完成一项任务，重点是步骤和操作结果。

- `game-guide.md`：游戏及模块 API 的使用流程。
- `build-and-deploy.md`：开发环境、构建、设备部署和验收流程。
- `plugin-docs.md`：插件权威文档写作规范（对外契约 + 内部实现两份、职责不重叠、代理执行清单）。

### `refactor/`：当前重构、审计与验证材料

这里是仍在使用和维护的执行材料，新审计记录和验证证据写入此目录，不写入 `archive/`。

- `verification.md`：验证规则、验收矩阵与活跃债务唯一登记处。
- `variant-item-rules.md`：多变体物品规则与 item_editor 扩展物品支持方案（显式 ID 集合、能力位、item port 5.8）。
- `variant-apply-bridge.md`：扩展背包拖动→变体/原版 apply 的薄桥；C18Q 前缀/保养入口、符文拦截与版本门控。
- `verification/`：具体阶段或验收批次的验证记录及证据。
- `audits/`：插件审计记录与对应证据；后续审计沿用此目录。
- `issues.md`：已确认问题台账。
- `plugin-audit-playbook.md`：审计、修复、测试闭环流程。
- `hook-engine-decision.md`：入口 hook 原语现状、4 字节短补丁边界、第三方 hook 库对比与选型结论。
- `config-enable-lifecycle-proposal.md`：已被实现模型取代（superseded）；现行契约见 ARCHITECTURE §8.2 与 API 参考 §7.6。
- `event-state-mechanism-proposal.md`：事件状态（event state）机制提案：存档就绪等高频事实由所有者声明状态、宿主统一派发；含契约、生命周期、迁移路径与使用者清单（未实现）。
- `baseline.md`：脚本生成的结构基线。
- `map.md`：脚本生成的当前源码结构统计；不定义目标架构。
- `api-route-map.md`：API 路由核对材料。
- `api-optional-op-design.md`：API 服务归属、可选 HTTP 接线和通用 OP 授权合同。
- `plugin-architecture-guide.md`：从 extension_bag 重构沉淀的通用分层/线程/数据/迁移准则，供其他插件参照。
- `custom-recipe/refactor-plan.md`：custom_recipe 整改方案（表槽位地址下沉到 game 端口、目录分层、主线程契约；含提交切分与验证矩阵）。
- `extension-bag/refactor-plan.md`：扩展背包插件分层与内部组件重构方案（执行契约、组件边界、分阶段迁移）。
- `audits/performance-20261028/analysis.md`：真机性能采样（simpleperf/perfetto）结论、热点根因与分阶段优化方案。
- `audits/infrastructure-20261013/inspection.md`：近址 thunk mmap 检查与验证证据状态。
- `audits/ui-handle-lifecycle-20261021/delete-path-audit.md`：游戏控件删除路径审计（C 方案：`TouchHandle_DeleteControl` 不递归、推荐 `ControlObject_Delete` 入口；袋容器子树释放链 UNPROVEN）。
- `audits/plugin-audit/attribute-quality-20261014/verification-log.md`、`audits/plugin-audit/attribute-quality-20261014/design-card.md`：attribute_quality v2.0 审计登记与 VM-AQ-01 验收卡。
- `audits/plugin-audit/custom-recipe-20261014/`：custom_recipe 单 owner 合并的设计/实施记录（`design-card.md`）、静态 finding（`static-audit.md`）与审阅登记（`verification-log.md`）；合并验收卡 VM-CR-MERGE-01 仍 `NOT_ACCEPTED`。
- `audits/plugin-audit/device-probe-export-failure-20261016/verification-log.md`：Debug-only 探针 `device_probe_export_failure` 审阅与删除登记（零消费者、无独占断言覆盖面；探针能力保留在 host 侧 `probe_entry_export_resolution()`）；真机 probe 行为 `NOT_ACCEPTED`。
- `audits/plugin-audit/simple-mode-20261022/verification-log.md`：旧 `simple_mode`（已改名为 `world_tuning`）审阅登记（12 findings、5 项用户裁决、Host 153/153 与构建证据；设备面 `NOT_ACCEPTED`）。
- `slot-data-contract.md`：Slot data 当前契约与状态。
- `extension-bag/rulebook.md`、`extension-bag/verification-matrix.md`：扩展背包当前规则和操作验收卡。
- `extension-bag/display-hook.md`：装备页/商店/合成投影读取虚拟化（`ControlItem_SetItem/GetItem`、`INVEN_GetBagSize` hooks；不写 `INVEN_pItem` 或容量字）。
- `custom-ui/refactor-plan.md`：`core.custom_ui` 局部拆分方案（Debug 编译门、形状绘制抽离、确认框 overlay 可选拆分；不做 L0–L6 全量重构）。
- `core-item/item-type-and-use-paths.md`：`item.facts` 4.0 权威物品类型、原生使用路径、`ITEMDATABASE_IsUse` 边界与 EB 迁移规则。
- `core-item/item-lifecycle-capability.md`：物品生成/落位/释放能力方案（`inventory.action` v3.3 的 `create`/`place`/`discard_handle` 与端口层 detached 释放口）。
- `core-item/hard-constraints.md`：core.item 硬约束（游戏原生 ABI/索引域、S2、裸指针生命周期、存档两段式调用、正确性不变量；不含空间袋号/pending/import-remove 等设计选择）。
- `core-item/three-plugin-architecture.md`：core.item 三插件架构（方案 A：inventory 被动存储、item 动作调用 inventory、extension_bag 负责 UI 投影/刷新/拖拽合并；含调用链、数据流、权责矩阵）。
- `core-item/bag-system-design.md`：背包系统设计（原生袋/C18/多袋源统一指针槽表、分层职责与层间调用、函数级 hook 接入矩阵、预检后单次写、不流转 ItemData/payload、无回滚/无 pending）。
- `core-item/payload-replace-interface.md`：物品内容更新与槽位替换接口方案（`item.payload` 部分/全面更新与结构校验、`inventory.transfer.replace_item`、provider replace、handle/UID/UI 语义；代码已实现，真机待验）。
- `handoff-extension-bag-20261028.md`：扩展背包当前交接：礼盒 924、拾取 SaveItem/FindSaveSlot、扩展袋背包装备优先级的未完成问题与排查入口。
- `core-character/architecture.md`：`core.character` 收敛方案（写面判定单点化、路由表 drift 防护、解析器合并、快照只读视图；不做 L0–L6 全量重构）。
- `eight-way-move/design.md`：触屏方向摇杆八向/全向移动设计与原型记录（历史材料；当前对外契约为 `better_move`，动态候选点与步长档位见 `docs/reference/plugins/better_move-internals.md`）。
- `adr/`：架构决策记录。

### `archive/`：只读历史归档

保存已退役的开发资料、阶段记录、实验、交接、日志和证据。归档材料用于追溯，不作为当前规则或状态依据；**不得在此新建审计、验证或执行记录**。

## 文档权威关系

- 项目介绍与玩家入口：根目录 `README.md`。
- 目标架构及依赖边界：根目录 `ARCHITECTURE.md`。
- API 契约：`reference/api-reference.md`。
- 原版游戏机制事实：`reference/game/`。
- 当前问题、审计和验收状态：`refactor/`。
- 已结束的过程与历史证据：`archive/`，不覆盖当前文档。
