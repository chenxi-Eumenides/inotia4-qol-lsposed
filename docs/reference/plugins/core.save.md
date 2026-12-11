# `core.save` 插件

## 1. 作用与 owner 定位

`core.save` 是存档领域的 owner，注册 ID 为 `core.save`、版本 `0.1.0`；负责存档槽事实、slot-bound 数据参与者、原版保存协调与进档/建档转换。它是 `plugins/core.save/` 中可独立启停的普通领域插件，不等同于 `save_backup` 的备份管理功能（descriptor：`module/app/src/main/cpp/plugins/core.save/plugin.cpp:23-28,1058-1077`；领域边界：`ARCHITECTURE.md` §5.2）。

`core.save.provider` 是默认开启的 Hidden feature，服务 lifecycle 管理，不是玩家可见开关或页面入口（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:1058-1063`）。

## 2. 功能面

### HTTP 写路由

descriptor 当前登记三条 POST 路由，均由 `core.save` 处理（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:768-775,1070-1075`）：

| 方法 | 路径 | 用途 |
|---|---|---|
| POST | `/api/system/save` | 保存当前槽 |
| POST | `/api/system/enter_slot` | 进入指定槽 |
| POST | `/api/system/create_slot` | 创建角色存档并进入 |

参数、状态码、响应体及票据终态以 [API 参考 §7.3、§7.9–§7.10](../api-reference.md) 为准；这里不复制完整 HTTP schema。Kotlin `SaveController` 做路由入口校验，`SaveActions` 将请求交给 `NativeHttpCommand`（`module/app/src/main/java/com/inotia4/qol/api/controller/SaveController.kt:17-37`、`module/app/src/main/java/com/inotia4/qol/service/action/SaveActions.kt:18-50`）。`/api/ui/go_main_menu` 由 `core.ui_state` 负责，备份导出、列表、导入、删除由 `save_backup` 负责（API 参考 §7.3、§7.10；`docs/refactor/api-route-map.md:140-146`）。

### Capabilities 与 port 面

| 面 | 版本 | 当前作用 |
|---|---:|---|
| `save.facts` | 1.1 | 提供槽状态/存在性、英雄索引/等级/职业、load data、hub key、map ID、current slot、`is_ok`，以及按槽读取角色创建时间和本次保存时间（毫秒，`u64`）（`module/app/src/main/cpp/contracts/save_facts.h:10-40`）。 |
| `save.slot_data` | 1.0 | 注册按槽隔离的 section participant，并提供 session、load/write request、查询和注销接口；策略及回调契约见 [`slot-data-contract.md`](../../refactor/slot-data-contract.md) 与 `module/app/src/main/cpp/contracts/slot_data.h:11-144`。 |
| `save.pre_save` | 1.0 | 在保存前同步通知观察者，不参与保存阻断（`module/app/src/main/cpp/contracts/save_pre_save.h:12-23`）。 |

descriptor 不声明 required/optional capability；它发布以上三个 capability，并要求 `QOL_PORT_SAVE` 1.1、`QOL_PORT_SAVE_WRITE` 1.0、`QOL_PORT_SAVE_TRANSACTION` 1.0 三个 Game Host ports（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:82-95,1070-1082`；版本定义：`module/app/src/main/cpp/contracts/game_ports/ports.h:49,59,66`）：

| Port | 版本 | 用途 |
|---|---:|---|
| `QOL_PORT_SAVE` | 1.1 | 槽状态与存档事实读取，包括按槽读取角色创建时间和本次保存时间（`module/app/src/main/cpp/contracts/game_ports/save_port.h:12-36`）。 |
| `QOL_PORT_SAVE_WRITE` | 1.0 | 主线程执行 save/enter/create 的 owner 写操作并生成迁移前结果（`module/app/src/main/cpp/contracts/game_ports/save_write_port.h:11-35`）。 |
| `QOL_PORT_SAVE_TRANSACTION` | 1.0 | Adapter 状态、受控原版保存 trampoline、save-file evidence 与 loading bypass 探针（`module/app/src/main/cpp/contracts/game_ports/save_transaction_port.h:18-66`）。 |

### 原版 hooks

`core.save` 登记三条 private、required、fail-closed entry hook 资源（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:783-821`）：

| 资源 | 当前职责 |
|---|---|
| `hook:SAVE_Save` | 拦截普通/自动保存并交由联合保存协调器；读档窗口仅经受控 loading bypass 判定。 |
| `hook:SaveSlot_GoToNewGame` | 在原版新档入口前申请转换准入；准入失败时阻断原版新档流程。 |
| `hook:SelectCharacter_ButtonBackExe` | 取消未决选角转换并释放 token/lease；不伪造恢复已经删除的 dat。 |

该插件不注册 UI panel；存档管理器面板和备份操作属于 `save_backup`（`module/app/src/main/cpp/plugins/save_backup/plugin.cpp:56-64,123-234,338-362`）。

## 3. 使用的模块功能与消费者

- **Host SDK**：使用 owner token 验证与 owner store、slot-operation API、`save_route` bind/dispatch/unbind、typed command、typed ticket result handler、RenderPre/LogicPre scheduler 和日志（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:433-439,567-584,712-733,824-978`）。assembly 将 `core.save` 以 `module-saves` 授权身份注册（`module/app/src/main/cpp/host/assembly.cpp:212-215`）；save write 与 save transaction ports 限定给 `core.save`（`module/app/src/main/cpp/host/plugin_registry.cpp:394-407`）。
- **当前 capability consumers**：`save_backup` required `save.facts`，读取原版存档事实以提供独立备份管理（`module/app/src/main/cpp/plugins/save_backup/plugin.cpp:31-48,347-362`）；`extension_bag` required `save.facts` 和 `save.slot_data`（`module/app/src/main/cpp/plugins/extension_bag/plugin.cpp:174-194,801-815`）；`autosell` required `save.slot_data` 用于按存档保存筛选配置（`module/app/src/main/cpp/plugins/autosell/plugin.cpp:38-49,244-262`）。
- `save_backup` 另使用自己的 `QOL_PORT_SAVE_CALL` 与 `ui_panels`；它拥有的备份面板及 `/api/system/backup/*` 不属于 `core.save`（`module/app/src/main/cpp/plugins/save_backup/plugin.cpp:31-52,56-64,227-235`）。

## 4. 职责边界

- `core.save` 拥有存档事实 capability、进档/建档转换、保存参与者顺序与三条 system save 写路由；低层原版读写通过 Game Host ports/Adapter 完成，不在 HTTP 线程直接写游戏内存（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:153-228,354-397,441-447`）。
- `save.slot_data` 是消费者 section 的会话/保存参与机制，不是 `.qol.bak` 备份管理 API；备份文件格式、外部目录、去重与恢复归 `save_backup`，契约见 API 参考 §7.3 的“存档备份”小节及 `module/app/src/main/cpp/plugins/save_backup/`。
- 回主菜单命令归 `core.ui_state`；Host 管理存储及 Adapter 受控原版 save/evidence 端口是协作边界，不把 `core.save` 描述为 socket、通用路由或配置存储 owner（`ARCHITECTURE.md` §5.2；API 参考 §7.10）。

## 5. 读写线程与生命周期

- **事实读取**：`SaveFactsApi` 函数包装 `QOL_PORT_SAVE` 的槽状态、英雄数据、地图、当前槽与按槽时间读取（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:30-120`）；Game Adapter 的 port 通过 `SAVE_LoadData(slot, &buf, &len)` 读取解密明文并释放游戏堆内存，解析 `block0 = 8 + u16(plain + 8)` 的 `+0x05 u64 LE` 角色创建时间与 `+0x0d u64 LE` 本次保存时间，范围错误明确失败（`module/app/src/main/cpp/game/adapter_ports/save_port.cpp:23-181`）。该面不是新增 HTTP snapshot 路由。
- **slot data**：消费者声明 `read_policy`/`write_policy`；所有消费者回调由 `slot_data_pump` 在游戏主线程执行。SessionBound 在 session ready 后加载，SlotBound 写仅先标 staged/dirty、由原版保存协调器统一 capture/commit（`module/app/src/main/cpp/contracts/slot_data.h:23-31,80-95`；`module/app/src/main/cpp/plugins/core.save/slot_data_provider.cpp:314-379,396-479`）。
- **HTTP 写入**：Kotlin 只做传输/Agreement 前置并投递 native typed command；C++ handler 校验后立即返回 ticket，结果处理器在主线程调用 save write port。`save` 经 `save_coordinator_settle`；`enter_slot`/`create_slot` 通过 Game Host transition operation 执行，等世界态提交后才结算，等待期间 ticket 保持 pending（`module/app/src/main/java/com/inotia4/qol/service/action/SaveActions.kt:18-50`；`module/app/src/main/cpp/plugins/core.save/plugin.cpp:557-733`；`module/app/src/main/cpp/game/access/save.cpp:428-444`；`module/app/src/main/cpp/plugins/core.save/save_coordinator.h:43-54`；API 参考 §7.10）。
- **原版保存与转换**：`SAVE_Save` wrapper 限定游戏主线程；普通保存经 `save_route` 进入同一协调器，session 未就绪时仅经 Adapter bypass 探针准入。新档 hook 先 begin，选角取消释放转换凭据；确认序执行 reset/ensure、journal 检查和 slot-data session 激活（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:153-228,253-347,354-426`；`module/app/src/main/cpp/plugins/core.save/save_transition.cpp:143-249,253-267`）。
- **c18q 保存后验证**：原版 `SAVE_Save` 返回成功不等于钻石快照已落盘。Adapter 在 `call_original_save` 返回后读取 libi4ext 的 `i4dr_phase/i4dr_ready/i4dr_quarantined`；若原版已执行（`invoked=1`）但 i4 会话已进入 quarantine（`phase=4`），本次保存按失败收敛：清理或保留 prepared journal、以 `original_save_failed` 结束 slot-data 捕获、释放凭据，不提交模块 sidecar，也不向游戏透传成功（`game/access/save_transaction.cpp`、`plugins/core.save/save_coordinator.cpp`）。只拦 quarantine，不拦 phase 1/3 的事务中间态，避免读档/新档保存过程中的正常 pending 被误判。
- **新档确认双路径**：`kBeginNew` 通常由 RenderPre 的 `save_transition_observe` 确认；但玩家常在新档后立刻打开游戏菜单点保存，菜单会暂停 RenderPre，确认永远不执行，`SAVE_Save` 被 bypass 拒绝，i4 newrun 也无法落盘。`SAVE_Save` 主线程入口在 session 非 ready 时，若 pending 为 `kBeginNew` 且 Adapter 的 `world_ready!=0`、`current_slot==target`，会同步补一次 `save_transition_confirm`；确认成功后继续本次普通保存。RenderPre 正常运行时该补确认不会重复生效（pending 已被 observe 消费）。
- **生命周期**：install 校验三项 ports、owner-bound store 与 Adapter 接口，初始化 slot-data/transition/coordinator，再绑定 save route、typed result handler 与帧任务。RenderPre 任务推进 slot-data、转换观测和保存协调；LogicPre 时钟推进转换超时。`on_disabled` 关闭 slot-data 准入；deactivate 先关准入，再解绑路由、停协调器/转换、清 transition ticket contexts 并注销 typed handler/帧任务（`module/app/src/main/cpp/plugins/core.save/plugin.cpp:333-347,824-1021`）。
- **临时诊断**：钻石诊断探针（Android-only）随 RenderPre 帧任务每 60 帧只读输出一行 `diag diamond slot=... phase=... ready=... quarantined=... balance_rc=... snapshot=... netstore_gem=...`；libi4ext 由 game 层（`game/access/save.cpp`）经 `game/symbols` 的模块定位（soname → load bias）与 ELF `.dynsym` 按符号名解析 `i4dr_phase`/`i4dr_ready`/`i4dr_quarantined`/`i4dr_balance` 后直调只读 getter——不依赖 soname 的 `dlopen(RTLD_NOLOAD)`（linker namespace 下不可见，c18q 测试7 实证）、不持版本偏移（v1.45 偏移在 v1.52 会落进 `.eh_frame` 并 SIGSEGV）、不 hook、不 dlclose；`NetworkStore_i32Gem` 经 `save_netstore_gem` 只读原语。临时钻石诊断探针，确认 c18q slot0/1 钻石报错根因后移除。

### 读档同帧串行确认

读档确认不再由 RenderPre observe 和跨帧超时驱动，而按本次原版调用链同步收敛：

1. 成功候选由 `SAVE_Load+0x74`（`0x12ac14`，原指令 `0x97ffa770 bl MAP_Load@0x1149d4`，七变体同址同字）的 call patch 建立：原版 `MAP_Load` 完整返回后（SAVE_Load 序列中地图加载在角色挂接之后，候选时点先于确认门）按 pending kResume 的 id/target_slot 记录 candidate。模块对读档链三个函数 `SAVE_Load`/`SAVE_LoadFile`/`SAVE_LoadCharacterAll` 一律不 entry-hook：c18q v1.45 的 i4 框架在 `SAVE_LoadFile` 与 `SAVE_LoadCharacterAll` 上有自己的 diamond pair capture hook（配对进入/返回标记），QoL entry hook 覆盖任一都会使 i4 配对失衡（pair=0）→ i4dr quarantine（phase=4）→ 钻石余额 -2 / 存档 UI「未就绪」；no-op wrapper（只调 backup）同样 pair=0——i4 capture 依赖函数入口静态字节，QoL 的 12 字节入口 patch 本身即破坏 capture。真机 A/B：三函数全不 hook + MAP_Load 调用点观测候选后 `pair=1`、`phase=2`、`snapshot=200`、`netstore_gem=200`（保存后重进、slot1 迁移路径同样通过）。`SAVE_Save` 的 entry hook 不破坏 pair capture，保留；其读档期旁路按 SAVE_Save 旁路矩阵裁决。
2. `GAMESTATE_ProcessMapChange+0x198`（`0x9c984`，原指令 `0x9402d303`）先调用原版 `GAMESTATE_SetState(0)` 并待其完整返回（EnterPlay 执行完毕），同帧在其返回后调用确认门；外层 `ProcessMapChange` wrapper 在本次 invocation 返回时，对已过确认门但未确认的 pending 同帧 cancel。confirm 排在原版返回之后是为避开变体（c18q v1.45）EnterPlay 内 `SV_TSkillPointSet`/`SV_TStatPointSet` 与 `SAVE_Save` 保存前 `SV_GoldGet` 等校验的时序（与旧流程「进入 world 后确认」一致）。

`SAVE_Load`/`SAVE_LoadFile` 的加载尝试两相标记（file attempt）API 保留为兼容/测试路径，生产不再写入。失败收敛不依赖入口 hook：候选缺失/对象缺失由 `+0x198` 门同帧拒绝、外层 wrapper 同帧 cancel；600 帧看门狗仅是 patch 完全未命中或进程异常时的最后兜底，不是正常读档结算机制。影响面与回退：call patch 站点 Required+FailClosed，站点原字已在七变体逐一核对一致；若未来变体在该调用点分叉，安装失败按 fail-closed 降级（session 保持非 ready、保存被拒），回退方案为按变体 gate 恢复旧入口 hook 链（需重新评估 i4 capture 影响）。该实现真机验收以 c18q v1.45 通过（钻石 pair=1/phase=2、读档/保存重进正常），其他变体 **NOT_ACCEPTED**。

## 6. 文件地图

| 子职责 | 文件 | 关键位置/事实 |
|---|---|---|
| descriptor、capability、ports、feature | `module/app/src/main/cpp/plugins/core.save/plugin.cpp`、`module/app/src/main/cpp/contracts/game_ports/ports.h` | plugin ID/version、provides/ports 与 feature：plugin.cpp 26-95、1058-1077；port versions：ports.h 48、58、65 |
| 路由与 hooks | `module/app/src/main/cpp/plugins/core.save/plugin.cpp` | 写路由：768-775；required hooks：783-821；install/lifecycle：824-1021 |
| facts capability | `module/app/src/main/cpp/contracts/save_facts.h`、`module/app/src/main/cpp/contracts/game_ports/save_port.h`、`module/app/src/main/cpp/game/adapter_ports/save_port.cpp` | facts API：save_facts.h 10-40；port 类型：save_port.h 12-36；Adapter 读实现：save_port.cpp 23-181 |
| section participant ABI/provider | `module/app/src/main/cpp/contracts/slot_data.h`、`module/app/src/main/cpp/plugins/core.save/slot_data_provider.h`、`slot_data_provider.cpp` | ABI/policy/callback：slot_data.h 11-144；provider API：slot_data_provider.h 8-40；init/session/pump/save capture：slot_data_provider.cpp 272-479 |
| 保存协调器/journal | `module/app/src/main/cpp/plugins/core.save/save_coordinator.h`、`save_coordinator.cpp`、`save_journal.h`、`save_journal.cpp` | 事务顺序/接口：save_coordinator.h 11-54；settle/hook save/pump：save_coordinator.cpp 580-713；journal section/version：save_journal.h 8-10 |
| 进档/新档状态机 | `module/app/src/main/cpp/plugins/core.save/save_transition.h`、`save_transition.cpp` | 状态/流程契约：save_transition.h 9-63；begin/confirm/cancel：save_transition.cpp 143-267 |
| Host 装配/私有 port | `module/app/src/main/cpp/host/assembly.cpp`、`module/app/src/main/cpp/host/plugin_registry.cpp` | `module-saves` owner 装配：assembly.cpp 212-215；port owner 限定：plugin_registry.cpp 394-407 |
| Kotlin transport | `module/app/src/main/java/com/inotia4/qol/api/controller/SaveController.kt`、`module/app/src/main/java/com/inotia4/qol/service/action/SaveActions.kt`、`ActionApiServiceCore.kt` | endpoints/校验：SaveController.kt 17-37；command/Agreement gate：SaveActions.kt 18-50；service delegation：ActionApiServiceCore.kt 8-15 |
| 相关消费者 | `module/app/src/main/cpp/plugins/save_backup/plugin.cpp`、`module/app/src/main/cpp/plugins/extension_bag/plugin.cpp`、`module/app/src/main/cpp/plugins/autosell/plugin.cpp` | save facts/slot data requires：save_backup 31-48、extension_bag 174-194、autosell 38-49 |
