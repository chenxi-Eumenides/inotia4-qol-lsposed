# `save_backup` 插件（唯一权威文档）

> 本文是 `save_backup` 的设计、架构、能力、职责、数据与验收的唯一权威来源。
> 代码路径：`module/app/src/main/cpp/plugins/save_backup/`。
> 文档中的行号/文件名只在需要定位实现时使用；行为以本文为准。

## 1. 定位与职责

`save_backup`（插件 ID `save_backup`，版本 `0.1.0`）是存档备份管理插件：把原版 `save{slot}.dat` 的明文、模块 sidecar 与元信息打包为自包含 `.qol.bak`，并负责列出、导入、删除、自动备份和游戏内备份面板。插件无配置项；`g_active` 只用于状态上报，不门控 HTTP 或 UI。

**属于本插件：**

- `.qol.bak` bundle 格式、编解码、CRC32 与 checksum。
- `externalFilesDir/qol/backups/` 目录、去重、导出/导入/删除、自动备份。
- 旧备份 `.qol_save` 的读取/导入/删除兼容。
- 旧 metaJson 的职业/等级回填（只改 meta 段）。
- 游戏内备份面板、设置页「存档备份」入口。
- 游戏内存档面板删档后的 sidecar/wh4 清理 GOT wrapper。
- 面板槽卡的文件级状态判定（空/损坏/有效）。

**不属于本插件：**

- 存档槽事实、`save`/`enter_slot`/`create_slot` 写路由（`core.save`）。
- sidecar MSAV 容器的实际读写/原子写/last-good/quarantine（native `infra/store`）。
- 面板栈、PopupState、控件绘制（`core.custom_ui` / `ui_panels`）。
- HTTP 路由注册/墓碑/dispatch（`core.api` / 宿主）。
- 游戏明文格式的逆向定义（见 `docs/reference/game/save.md`）。

## 2. 分层架构

只允许高层 include 低层。`feature.cpp` 是公共 API facade，不是业务实现。

| 层 | 目录/文件 | 职责 |
|---|---|---|
| L0 | `model/types.h`、`bundle.*`、`backup_files.*`、`rollback.h` | 结果/错误类型、bundle 纯逻辑、快照收集、回滚结果 |
| L1 | `state/state.*` | 运行期上下文、map names 快照、槽元数据快照、职业名表 |
| L2 | `persistence/persistence.*`、`port/save_port.*`、`port/i4save_port.*` | 文件原语/目录/bundle 枚举；游戏 load/encrypt/free/stale 端口；c18q i4save 原生包端口 |
| L3 | `transaction/transactions.*` | 导入事务、删除事务、回滚、trash 恢复、槽操作门 |
| L4 | `usecases/backup_usecases.*`、`usecases/meta_backfill.*` | 导出/列表/条目/导入/删除/自动备份/回填用例 |
| L6 | `plugin.cpp`、`api/commands.h`、`api/json_codec.*`、`ui/*`、`feature.cpp/h`、`settings_contribution.*` | 生命周期、HTTP、typed command、JSON、面板、公共 API 适配 |

依赖方向：

```text
plugin / api / ui
        ↓
     usecases
        ↓
   transaction
    ↓        ↓
persistence  port
    ↓        ↓
   state → model / contracts
bundle / backup_files → model
```

关键约束：

- L1–L4 不出现 UI 控件、rect、JSON 字符串或 `_bridge`。
- `bundle`/`backup_files` 不依赖 Android/游戏运行时。
- 游戏原生函数只经 `port`/`state` 的窄接口进入；插件业务代码不出现裸地址。
- `api/json_codec` 是唯一拼 HTTP JSON 的地方。

## 3. 能力、端口、资源与入口

### 3.1 required capabilities

| 能力 | 版本 | 用途 |
|---|---|---|
| `ui_components` | 1.22 | 面板控件创建/绘制/事件 |
| `ui_panels` | 1.3 | 面板 provider 注册、嵌套打开 |
| `save.facts` | 1.1 | 明文读取、槽事实、map id/current slot |
| `save.pre_save` | 1.0 | 保存前自动备份观察者 |
| `world.facts` | 2.0 | 主菜单判定（import 门禁） |
| `ui_confirmation` | 1.1 | 面板内确认框 |

### 3.2 optional capabilities

- `http.registry`、`http.dispatch`：由 descriptor 的 `http_endpoints` 声明四条路由，宿主负责注册/墓碑。

### 3.3 ports

- `QOL_PORT_SAVE_CALL` 1.0：`free_data`/`encrypt`/`mark_stale`；wh4 解密/加密也走该端口。

### 3.4 resources

| 资源 | 机制 | 语义 |
|---|---|---|
| `ptrslot:SAVESLOT_DELETE_GOT` | `kPtrSlot` | private/required/fail-closed/resumable；`step_budget=120`；wrapper 先回调原 `SaveSlot_Delete`，再删该槽 sidecar/wh4 |

`on_resource_ready` 只缓存原函数入口，常数时间、无资源操作。

### 3.5 装配与 ABI 门禁

`plugin_install` 要求：

- `ctx.sdk->abi.size >= sizeof(QolHostSdk)` 且 `ctx.sdk->abi.minor >= 9`。
- `ctx.sdk->ticket_result.register_typed_result_handler` / `unregister_typed_result_handler` 非空。
- 六个 required capability、一个 save-call port、全部必需函数指针可用。
- 失败即 fail-closed：解绑上下文并返回 1。

注册/注销：

- install 注册 3 个 typed result handler（export/import/delete）；失败时逆序注销并回滚 context/provider/pre_save。
- deactivate 注销命令、panel provider、pre_save observer、帧任务，并解绑 context。
- enabled/disabled 只翻转 `g_active`；不改变已注册命令。

### 3.6 面板与功能入口

- panel provider：`panel_id="save_backup"`、owner=`save_backup`；install 注册，deactivate 撤销。
- feature entry：`save_backup.open_manager`（Tools/entry，标题「存档备份」，priority `-2`），经 `UiPanelsApi::open("save_backup")` 打开。
- 面板由 `core.custom_ui` 的 PopupHost 托管，插件只提供回调与绘制。

## 4. HTTP 面

| 方法 | 路径 | 模式 | 校验/结果 |
|---|---|---|---|
| GET | `/api/system/backup/list` | 同步 | 目录不可用/不可读返回 `{"ok":true,"backups":[]}`；逐 bundle 校验 CRC |
| POST | `/api/system/backup/export` | 票据 | `slot∈[0,2]`；native 返回 `{"ok":true,"ticket":N}`；result 为原 `BackupMeta` JSON（去重时带 `deduplicated:true`） |
| POST | `/api/system/backup/import` | 票据 | `checksum ^[0-9a-f]{12}$`、`slot∈[0,2]`；result 为原 `BackupMeta` JSON |
| POST | `/api/system/backup/delete` | 票据 | `checksum` 校验；result 为 `{"ok":true}` |

### 4.1 票据链路

```text
Kotlin SaveController
  → NativeHttpCommand.post(路径, body)
  → nativeHttpDispatch
  → save_backup plugin sb_http_handler
  → 参数校验
  → QolCommands::post_typed(命令 id, payload)
  → 返回 {"ok":true,"ticket":N}
Kotlin postAndAwait
  → NativeBridge.nativeTicketStateJson(ticket) 轮询
  → state=done/failed 时取 result 原样返回
```

- 命令 id/payload：`api/commands.h`（`kCmdExport=0x53420101`、`kCmdImport=0x53420102`、`kCmdDelete=0x53420103`）。
- 命令在主线程执行；result 由 `QolTypedResultCommandHandler` 写入票据。
- 对外 `POST backup/{export,import,delete}` 的 **JSON 形状保持原同步响应**；票据是内部实现细节。
- list 仍同步；面板列表/条目/auto 直接调用 typed usecase，导出/导入/删除调用公共 API 适配（内部仍走同一 usecase），均不经 HTTP/票据。

### 4.2 参数与错误语义

- 参数错误 → 400：`bad slot`、`bad checksum`。
- 业务失败 → HTTP 200 + `{"ok":false,"error":"..."}`（由 `api/json_codec` 组装）。
- 命令不可用/票据异常 → 500 `command unavailable` 或 Kotlin 503 `ticket unavailable/timeout`。
- import 非主菜单 → `import requires main menu`；槽事实不可读 → `save state unavailable`。
- 具体导出/导入/删除错误见 §8。

## 5. 数据模型与存储

### 5.1 原版存档

- 文件：`save{slot}.dat`（slot 0/1/2）。
- 目录：应用私有 files 下的 32 位小写 hex 子目录（游戏用设备唯一 ID 的 MD5）。模块按“含 `save*.dat` 的子目录”扫描定位，找不到时退回 `hex(MD5(HubSave 密钥))`。
- monster 个人仓库伴生文件：`save{slot}.dat.wh4-<16hex>`，可带 `.bak`；与 dat 同密钥，跨设备不可直接解密。

### 5.2 模块 sidecar

- 目录：`<externalFilesDir>/qol/saves/`。
- `slot-{N}.qol-save`：primary MSAV 容器。
- `slot-{N}.qol-save.last-good`：上次有效副本。
- `slot-{N}.qol-save.unresolved-corrupt`：坏容器隔离标记。
- sidecar 由 native `infra/store` 读写；本插件只经 Host SDK store 面操作，不自行拼路径。

### 5.3 备份 bundle

- 目录：`<externalFilesDir>/qol/backups/`。
- 手动导出：`<yyyyMMdd-HHmmss>_s<slot>_<checksum>.qol.bak`；同名冲突追加 `_1.._99`。
- 旧版 `.qol_save` 继续列出、解析、导入、删除、去重命中。
- 自动备份：`<externalFilesDir>/qol/backups/autobackup/autosave_s<N>.qol.bak` + `autosave_s<N>.fingerprint`；旧 `.qol_save` 回退读取。
- 回滚副本：手动 `backups/.rollback/`、自动 `autobackup/.rollback/`。
- 删除事务中间态：`qol/saves/.sb-trash-<id>/`、`qol/backups/.trash-<id>.index`。

### 5.4 bundle 格式

- 大端分段，magic `QSB1`，当前 v6；解析兼容 v1–v5。
- v3：`header | origLen | origPlain | moduleLen | module | warehouseLen | warehouseBlob | metaLen | metaJson | crc32`。warehouse 段即 monster 个人仓库（wh4 格式；rampage 复用同格式）。
- v4：在 v3 warehouse 段后增加 `c18Len | normalizedC18Image`，再接 `metaLen | metaJson | crc32`；无 C18 image 时 `c18Len=0`。
- v5：在 C18 段后增加固定的 C18Q 伴生段（历史遗留）：
  `u8 flags | u8[3] reserved | u32 i4sumLen | i4sum | u32 gemsLen | gems | u32 prefixCount | [u16 nameLen | name | u32 dataLen | data]...`
  再接 `metaLen | metaJson | crc32`。c18q 改走 i4save 后导出恒写 canonical 空结构（flags=0、三段空）；旧 v5 备份的该段解析只消费字节供 checksum，**内容不再导入**（不做旧 v5 C18Q 兼容）。
- v6：在 C18Q 段后追加 i4save 原生包段（c18q 专用，opaque 原始字节）：`u32 i4saveLen | i4saveBytes`；`i4saveLen=0` 表示无包。i4save 段不加加密标志，导入原样交给 `i4transfer_import`。
- C18 normalized image 保存 source version label、source slot、96/192 source record_count、header `+0x10..+0x12` 保留字节和 opaque records；其他原生 header 字段在导入时按目标重建，不保存另一文件族副本。
- v2：warehouse 段无 flags；v1：无 warehouse 段；v1–v5 的分段字节布局与 checksum 公式保持兼容。
- `checksum`：v2 起 `sha256(origPlain ‖ module ‖ warehouseBlob)[0:12]`（v2 引入仓库段时即如此，v3 只改段内编码）；v1 无仓库段（空 blob，等价旧公式）；v4 再追加 `normalizedC18Image`；v5 再追加 C18Q 段原始字节；v6 再追加 i4save 段原始字节。
- `metaJson` 字段：`source_slot`、`export_time`、`map_id`、`hero_level`、`hero_index`、`save_version`、`save_time`、`original_sha256`、`module_sha256`、`checksum`、`class_idx`、`class_name`、`warehouse_count`、`warehouse_sha256`、`module_state`。主档解密失败降级导出时追加 `dat_cipher:1`（`origPlain` 为原始密文字节）；c18q 导出始终追加 `i4save_state`（`packaged`/`empty_normal`/`empty_degraded`）与 `i4save_reason`，携带 i4save 包时再追加 `i4save_source_slot` 与 `i4save_orig_sha256`（同快照凭证）；非 c18q 导出不写这三个 i4save 字段。
- 原版明文块 0/1/2：块表、Information、Player、CharacterInfo；主角等级/职业取 CharacterInfo 第 0 条记录。

## 6. 业务流程

### 6.1 导出

1. 取槽明文（`save.facts.load_data`）、sidecar、monster（wh4 格式）伴生文件；C18 image 只看文件是否存在：per-slot `C18Lwh{N}.dat`/`C18Lbag{N}.dat` 存在即收集（`C18Lwh` 优先），都不存在时回退 shared `C18Lbag.dat`；不看游戏变体/版本标签，布局由文件头 record count 决定；source version 标签由 record count 合成（192→`v507`，96→`v521`）。c18q 变体不收集 C18Q 散文件（`.i4sum`/gems/prefix 已退出本模块管理）。主档解密读取失败时降级导出 `save{N}.dat` 原始密文字节并置 `dat_cipher:1`（WARN），不整次失败；原始字节也读不到才失败。
2. 有外部 wh4 时尝试剥离 block3 内嵌 `WH96v002` 段。
3. C18 文件严格校验 magic/version/count/slot/精确长度；记录体保持 opaque。C18 image 按原始文件字节读取，不调用会 `system()` 复制文件的游戏 selector，也不调用 `SAVE_Save` / C18 helper 改写当前槽；C18 文件无设备密钥加密证据，不做加解密。
4. 计算 checksum、构造 meta/bundle、CRC32。
5. 按内部 checksum 去重；命中返回既有 entry + `deduplicated:true`。
6. 取 slot operation lease；`.tmp-<id>` 原子写后 rename。
7. 返回 `BackupMeta`；不触发游戏保存。

### 6.2 导入

1. 主菜单门禁（`world.facts.state==4`，失败回退 `current_slot`）。
2. 按内部 checksum 定位 bundle；校验 payload checksum、`module_state`；meta `dat_cipher=1`（主档为密文的降级导出）时整包拒绝，不做任何写入/回滚。
3. 读取当前 `game_identity` 判定目标 C18 文件族：目标是 C18 且布局已知时，带 C18 image 的备份按目标布局转换。目标不是 C18、身份不可读或 C18 版本布局未知时，跳过 C18 数据（无法确定 `C18Lbag/C18Lwh` 目标路径，WARN 后不写 C18 文件，目标已有 C18 文件保持原字节）并继续导入。bundle 没有 C18 image 且目标为已知 C18 布局时，删除目标 per-slot C18 文件（槽内只留 bundle 内容；共享 `C18Lbag.dat` fallback 不删；identity/布局未知保持现状）。变体/版本差异本身不导致导入失败；C18 转换、清理或写盘失败仍按事务回滚报错。
4. 取目标槽 lease；预加密 dat；bundle 携带 monster（wh4 格式）仓库段时逐项预加密（补目标槽、重算 wh4 `+0x38`、往返自检），以段内每项 flags 为准，不按目标 `warehouse_companion_file_state` gate；单项重加密失败或密文本机解不开时跳过该文件并 WARN（decrypt_failed），不整包失败。
5. 目标槽现存 dat/sidecar/C18 活动文件复制或快照到 `.rollback/`；c18q 目标另将全部 i4 散文件（含主 dat）整体移入同 FS `.i4save-target-<tx_id>/`（见 6.2.2）。
6. 原子写 dat → sidecar → wh4 → C18 活动文件。仓库类为**非 additive**：写回 bundle 内文件后，删除目标槽 bundle 未列出的 wh4（无仓库段的 bundle 删除全部目标 wh4）；删除项同样有 `.rollback/` 副本。失败按逆序回滚，C18/wh4 回滚记录包含原文件存在状态与原字节；c18q 目标的 dat 恢复由 i4 移动备份负责（`restore_dat=false`，保留 xattr 的原档移回），其余变体由 `.rollback/` dat 副本恢复。
7. 成功后清理回滚副本；c18q 目标无 i4save 时丢弃 i4 移动备份（旧散文件永久清除，目标槽只留本次导入内容）；`save_backup::port::mark_stale()`；返回 `BackupMeta`。

### 6.2.1 C18 native bag 版本转换

- 文件位于 Native init 传入的动态 `data_dir` 根目录。slot 0/1/2 对应后缀 N=1/2/3。布局按版本号动态判定：首个 192 条版本为 v507，低于它的所有版本（含 v0.2/v0.38）无 native bag；v507–v520 使用 `C18Lbag{N}.dat`，每槽 192 条、每条 `0x230` bytes；v521 及更高版本（含 v586/v588）使用 `C18Lwh{N}.dat`，每槽 96 条。边界由 `kC18LegacyBagFirstVersion` 定义，证据更新时只改该常量。
- 两族使用相同 `C18BAG01` magic、20-byte header 和记录 schema；header count 是一致性字段，loader 的循环数由目标版本代码固定，不由 header count 决定，因此必须写完整目标数量记录。
- 导入旧目标时，96 条源记录后补 96 条全零；导入新目标时，192 条源记录只取前 96 条，尾部直接丢弃且不另存。bundle 源 image 不变；导入只覆盖目标版本活动文件，不写 shared fallback，也不写另一族副本。
- 历史 v514/v520→v586 未发现 `bagN`→`whN` 游戏迁移；此备份行为是用户确认的单 image 规范化策略，不表示游戏本身会迁移。
- `data_dir/C18Lbag.dat` 只作为 primary 缺失时的只读 shared fallback，fallback header 可为 96 或 192 条；导入时 materialize 到目标版本 per-slot primary。目标不是 C18 或布局未知时整段跳过，不写任何 C18 文件；目标已有文件保持原字节。导出时 primary 与 shared 都不存在时该槽不产生 C18 image（不报错）；文件存在但损坏（magic/count/长度不符或非普通文件）时导出失败。导入旧备份（bundle 无 image）且目标为已知 C18 布局时，删除目标 per-slot C18 文件（rb 副本可回滚；槽内不留旧背包，游戏保存时自建），不生成空背包文件；identity/布局未知时保持现状。

### 6.2.2 c18q i4save 原生包

- c18q 变体只走 i4save 原生路径：导出调 `libi4ext` 的 `i4transfer_export` 生成 opaque 原始包放入 v6 段；**文件名按临时目录实际产出的 `.i4save` 发现**（旧版 `export_slot{N+1}.i4save`，1.59 `slot{N+1}.i4save`），不按版本/变体猜名字。`.i4sum`/`i4_gems_N.dat`/`prefixN.*` 散文件不再导出/导入（已退出本模块管理）。其他变体忽略 i4save 段，散文件逻辑不变。
- 导出时机（全部满足才尝试 native package）：源变体 c18q、`libi4ext` 已加载且 ABI 可解析、主菜单 state==4、不在 `main_menu_save_slot` 页。`screen_name` 查询失败或入口缺失时不误拒（与导入门禁一致），只有明确查到 `main_menu_save_slot` 才跳过；world facts 缺失/状态读取失败不能确认时机，归 `empty_degraded`/`timing_unavailable`。主菜单下 `current_slot` 可能保留上次槽号，不作为安全时机判据。拿不到包不使导出失败，但 meta 记状态与原因：正常跳过记 `empty_normal`（`unsafe_timing`），真实异常记 `empty_degraded`（`port_unavailable`/`timing_unavailable`/`external_dir_unavailable`/`save_dir_unavailable`/`dat_read_failed`/`tmpdir_unavailable`/`native_export_failed`/`package_missing`/`package_ambiguous`/`package_unreadable`/`package_empty`/`dat_changed`）；成功时记 `i4save_state=packaged`、`i4save_reason=exported`。
- i4save 与 orig 同快照：导出前后各取一次 `save{N}.dat` 密文文件 hash，不一致则 i4save 作废（`empty_degraded`/`dat_changed`）；成功时 meta 记 `i4save_source_slot` 与 `i4save_orig_sha256`（orig_plain 摘要）作为同快照凭证。
- 导入（仅 c18q 目标 + v6 i4save 段非空）按「空槽 MAIN_ABSENT」处理，i4save 导入最先执行（在 sidecar/monster/C18 写入之前）：任何 dat 写入之前，先把目标槽全部 i4 文件（`save{N}.dat`、`save{N}.dat.i4sum`、`save{N}.dat.tmp-*`、`.i4gem-{N}-*`、`i4_gems_{N}.dat`、`prefix{N}.*`、`i4_store_purchase_{N}.wal`、`i4_hud_dmg_{N}.dat`、`i4_monster_{N}.dat`）在同文件系统内 rename 到 `save_dir/.i4save-target-<tx_id>/`（rename 优先保 xattr；EXDEV 即 `data_dir` 与 `save_dir` 跨文件系统时退化为 copy+unlink 并 WARN `exdev_copy`，备份名带全局序号前缀，两目录同名 i4 文件互不覆盖），使 `i4transfer_import` 内 `i4snp_capture_at` 对目标 `saveN.dat` 返回 MAIN_ABSENT，跳过旧快照 capture 直接按空槽 apply。orig 明文 dat 不写、也不用 orig 覆盖 i4 写出的 dat（`kOriginalDat` 类别在 native_import 时跳过）；移动阶段失败返回 `i4save target backup failed`（不进入 i4 import，目标保持原状）。`import_file_names(slot)` 同时生成 `slot{N+1}.i4save`（1.59）与 `import_slot{N+1}.i4save`（旧版）两个候选文件，同一份 payload 写入全部候选，由 `i4transfer_import` 读取自身实现期望的那个名字；不按版本/变体分流，临时目录整体清理。调用 `i4transfer_import`（key=`HubSave_GetKey()`，len=strnlen(key,64)；空/0/≥64 前置拒绝 `i4save key unavailable`）。apply 成功即删除备份目录，继续 sidecar/monster/C18 写入；apply 前失败（临时目录/包落盘）或 apply 失败把目标文件逆序移回、目标回到导入前状态，返回 `i4save import failed`；移回失败保留备份目录与回滚副本作为证据并 WARN。sidecar/monster/C18 失败回滚保留 i4 已写的 dat（`restore_from_rollback` 以 `restore_dat=false` 跳过 dat 还原并视为已恢复），只回滚 sidecar/monster/C18。成功后清 `libi4ext` restart flag（由 `i4transfer_require_restart` 派生地址，只写该字节），清失败返回 `i4save flag clear failed`。凭证校验（sha256(orig_plain)==`i4save_orig_sha256` 且 `i4save_source_slot`==bundle 头槽位）不匹配时跳过 i4save 并 WARN，只用 orig。
- 旧备份（v1–v5，无 i4save 段或凭证不匹配）导入 c18q：不调 native。目标槽全部 i4 散文件（含主 dat）先移入备份目录，orig dat/sidecar/monster 照常写入；成功后备份**丢弃**——旧 C18Q 散文件对应版本从未发布，直接清除，目标槽只留本次导入内容（干净老存档，不生成 xattr/blob/prefix，变体按老存档继承并发放初始资源）；失败整体移回，目标回到导入前状态。导出侧旧散文件同样不进入 bundle（`diag export c18q loose ignored`，限频一次）。
- ABI：`i4transfer_export`/`i4transfer_import` 经 `QOL_PORT_MODULE_SYMBOL` 按 soname（`libi4ext.so`）+ ELF 导出名解析绝对地址，不持任何版本偏移（v1.45 的 `0xf154c`/`0xf1cc8` 在 v1.52 已漂移）；restart flag 无导出符号名，由 `i4transfer_require_restart` 的 `adrp+strb` 写入指令派生地址并校验归属该模块。解析失败一律返回 false/不可用，不回退旧偏移。函数本体不做时机检查，调用方必须检查。

### 6.3 删除

- 删备份：checksum 定位 → 重算 payload checksum → `unlink` 单文件。
- 删槽：dat、sidecar、wh4、c18q/i4 散文件（`.i4sum`、`.i4gem-{N}-*`、`i4_gems_{N}.dat`、`prefix{N}.*`、`i4_store_purchase_{N}.wal`、`i4_hud_dmg_{N}.dat`、`i4_monster_{N}.dat`；主 `save{N}.dat` 不在此列，dat 有独立条目）、该槽 per-slot C18 文件分别移入同文件系统 `.sb-trash-<id>/`，写 `.trash-<id>.index`，全部成功后统一 unlink；失败移回；启动时 `save_backup_recover_deletes` 恢复。共享 `data_dir/C18Lbag.dat` 不属于单槽（游戏 selector 的全局 fallback），不删除。i4 散文件按存在性参与删除（所有变体），只有散文件没有 dat 也算槽存在。
- 游戏内删档 hook：原函数返回后调用 `save_backup_slot_deleted_sync`，清理该槽 sidecar/wh4/i4 散文件/per-slot C18 文件并 `mark_stale`。

### 6.4 自动备份

- `save.pre_save` 观察者在保存写盘前触发。
- 以 dat/sidecar/wh4、C18 per-slot 文件的 size+mtime 指纹判断是否跳过；无 per-slot 文件时以 shared `C18Lbag.dat` 的 size+mtime 参与指纹。C18Q 散文件不参与指纹（已退出本模块管理）。
- 每槽一份 `autosave_sN.qol.bak` 原子覆盖；失败只记 WARN，不阻断保存。
- 自动备份不进入 `backups/` 顶层列表、去重、导入、删除扫描。

### 6.5 旧 meta 回填

- 触发：`list_backup_files`/`describe_backup`/`auto_entry`/`import` 解析到 meta。
- 从明文块 2 第 0 条主角记录取 level/class；与 meta 不一致时重建 metaJson。
- 只替换 meta 段；bundle 版本、checksum、其余分段逐字节保留；CRC32 重算；`.tmp-<id>` + rename 原子写。
- `persistence::file_mutex` 串行 bundle 读改写；失败只记 WARN，下次再试。

### 6.6 面板

- 打开：设置页「存档备份」→ `ui_panels.open("save_backup")` → provider 回调。
- 左栏三槽：以 `save{slot}.dat` 是否可读判定有效/损坏/空；有效槽从明文解析职业/等级/地图；不再使用运行期槽状态。
- 右栏：手动备份列表（每页 5 项，逐帧增量解析）+ `auto` 卡片。解析走 `describe_backup_for_panel`：仓库密文项（`flags=0`）用本机密钥试解，任一项解不开（典型为跨设备 v2 备份）时把该行时间文本标红，提示该备份在本机不可导入。
- 操作：导出/删除/导入；导入/删除弹确认框；列表/条目/auto 直接消费 typed usecase，导出/导入/删除经公共 API 适配；面板不解析 JSON。
- 屏幕最右列：两个独立按钮，不属于三栏布局，按钮尺寸为中列 `OPS_BTN_*` 的 70%（`0x4E×0x43`，间距 `0x0B`），x 由 `ROOT_W + panel_root_rect().x - 0x08 - SIDE_BTN_W` 推出（落在 root 之外、屏幕右侧留白），y 以 `CONTENT_MID_Y` 为中线上下居中。上箭头＝导出到公共 Download（action 403，需已选备份，弹确认框），下箭头＝从文件导入（action 404，拉起系统文件选择器）。图标为 `fill_rect` 手绘，不使用游戏图集资源。
- 屏幕左下角：只读标注当前设备密钥（`HubSave_GetKey` 原串，enter 时在游戏线程读取并缓存值拷贝），屏幕绝对坐标 `(8, ROOT_H-0x12)`（x 与左上角返回按钮同一条屏幕边、允许落在面板 root 之外；y 贴屏幕底缘、内容框之外）。`draw_control_text` 偏移相对 g_root 绝对原点，绘制偏移按 `8 - panel_root_rect().x`（x 为负是预期）与 `panel_root_rect().y + ROOT_H-0x12` 换算。font 0 最小字号、深灰低对比；不创建控件、不参与命中与三栏布局，密钥不可得时不绘制。
- 面板状态（选中、页码、缓存）只在 `ui/panel.cpp`，不进入核心层。

### 6.7 与公共存储交换

- 导出：面板确认后用 `describe_backup`/自动备份路径解析出的绝对路径调用 `QolPublicExportApi::export_backup`；Host 转 JNI 到 Kotlin，复制到 `Download/qol/backups/<原文件名>`（同名覆盖，不产生 `(1)` 副本）。调用只入队，面板不等待结果。
- 导入：`QolPublicExportApi::pick_import_file` 拉起系统选择器——常规机型用 `ACTION_OPEN_DOCUMENT`（`type="*/*"`，起始目录 `Download`，不设 `EXTRA_MIME_TYPES`）；华为/荣耀（EMUI、HarmonyOS）的 DocumentsUI 只有图片/视频/音频根、没有文件系统入口，这类机型改用 `ACTION_GET_CONTENT` 交给文件管理器，两者互为兜底。宿主 `onActivityResult` 取回 URI 后由 Kotlin 流式复制到 `qol/backups/.incoming/`，校验 magic `QSB1`、版本 v1–v4 与尾部 CRC32，通过后原子移入 `qol/backups/` 并调用 `nativeSaveBackupUiRefresh()` 刷新列表。**不自动导入**，仍需用户选中条目后走 6.2 的导入流程。
- 设置页「基础设置 → 导出日志」导出上一会话的四件套：`qol.log.prev`、`qol.log.prev.1`、`qol-crash.log.prev`、`java-crash.log.prev`，目标同为 `Download/qol/`。
- 两条链路都不需要任何存储权限；`Download/` 写入走 `MediaStore.Downloads`（API 29+），低于 API 29 直接失败。

## 7. 线程、快照与锁

- **查询**（list/entry/list_files/auto_entry）：任意线程；只读文件 + `state` 快照，不调用游戏。
- **面板条目探测**（`describe_backup_for_panel`）：在 `describe_backup` 基础上用游戏密钥/`ENCRYPT_Process2` 试解 warehouse 密文项，因此只能在游戏主线程调用（面板逐帧解析路径）；HTTP 的 entry 接口不探测。
- **写/游戏读取**（export/import/delete/delete_slot/auto_backup/slot_summary）：游戏主线程；HTTP 写经 typed command 投递，面板直接调用。
- **state 快照**：`state::Context`、map names、槽元数据用不可变 `shared_ptr` 发布；RenderPre 每 30 帧刷新槽元数据，HTTP/绘制线程只读快照。
- **file_mutex**：只保护 bundle 读改写（回填/删除/导入定位），不承载业务状态。
- **slot_operation lease**：导出/导入/删槽按槽串行，与游戏保存/删档互斥。
- **锁序**：`slot_lease → file_mutex → store`；不用 `recursive_mutex`，不用 `try_lock` 做重入检测。
- **公共存储交换**：`export_backup`/`pick_import_file` 只做 JNI 入队，拷贝在 Kotlin 的 `qol-public-export` / `qol-saf-import` 单线程 executor；`nativeSaveBackupUiRefresh()` 必须由 Kotlin 主线程调用，未打开面板时直接返回、不刷新。
- 无全局业务互斥量 `g_sb_mtx`。

## 8. 错误语义

| 错误串 | 场景 |
|---|---|
| `bad slot` | slot 缺失/非整数/越界（400） |
| `bad checksum` | checksum 非 `^[0-9a-f]{12}$`（400） |
| `backup not found` | 目录/文件/自动备份不存在 |
| `backup unreadable or corrupt` | bundle 解析/CRC 失败 |
| `backup checksum mismatch` | 内部 checksum 与 payload 不一致 |
| `slot operation unavailable` | 槽被保存/导入/删档占用 |
| `import requires main menu` | 非主菜单导入 |
| `save state unavailable` | current_slot 读取失败 |
| `encrypt failed` | 目标槽 dat 预加密失败 |
| `save file write failed` | dat 写盘失败 |
| `module container import failed` | sidecar 导入失败 |
| `module container unreadable` | sidecar 损坏/不可读 |
| `bundle write failed` | 备份落盘失败 |
| `backup name collision` | `_1.._99` 用尽 |
| `warehouse read failed` / `warehouse file too large` / `warehouse limit exceeded` | wh4 收集/容量失败 |
| `warehouse cleanup failed` | 导入删除 bundle 未列出的目标 wh4 失败（已删除项与写入项回滚） |
| `C18 stale file cleanup failed` | bundle 缺 C18 image 时删除目标 per-slot C18 失败（已删除项回滚） |
| `load failed` | 明文读取失败（降级读原始字节也失败时导出报此错误） |
| `save data decrypt failed` | 导入 meta `dat_cipher=1` 的降级导出 bundle（主档为密文，整包拒绝） |
| `i4save key unavailable` | c18q 原生包导入时 Hub key 缺失/长度非法 |
| `i4save target backup failed` | 目标槽 i4 文件移入备份目录失败（未进入 i4 import，目标保持原状） |
| `i4save temp dir unavailable` | external_dir/qol/.i4save-tmp 不可建 |
| `i4save temp write failed` | 候选包文件（`slot{N}.i4save`/`import_slot{N}.i4save`）落盘失败 |
| `i4save import failed` | i4transfer_import 返回非 1（目标 i4 文件已移回导入前状态，orig 不写） |
| `i4save flag clear failed` | libi4ext restart flag 清零失败 |
| `game identity unavailable` / `C18 game version unsupported` | 导入时目标身份不可读、非 C18 或布局未知导致 C18 段拒绝（导出侧不再产生这两个错误；导出按文件存在驱动） |
| `C18 data directory unavailable` | 导入写 C18 活动文件时无法从 Native init 的动态 `data_dir` 定位 |
| `C18 bag file unreadable or corrupt` | 导出收集到的 C18 文件非普通文件或 header/count/长度不符合证据（per-slot 与 shared 都不存在时不报错、不产生 image） |
| `C18 bag image invalid` / `C18 bag file write failed` | normalized image 转换失败或活动 per-slot 文件写入失败 |
| `command unavailable` | typed command 未注册/post 失败 |
| `ticket unavailable` / `ticket timeout` | Kotlin 票据回取失败/超时 |

目标变体不支持的 C18 image 与解不开的 wh4 密文项属于跳过项，不是错误：导入仍成功返回 `BackupMeta`，只写日志说明跳过原因（C18 image 缺失但目标为已知布局记 `stale_cleanup` 并删除目标 per-slot 旧文件；identity/布局未知记跳过并保持现状；解密失败记 `decrypt_failed`，该 suffix 对应目标文件按 bundle 已列出处理、不删）。i4save 快照凭证不匹配同样跳过（WARN `i4save_snapshot_mismatch`，只用 orig，目标槽旧 i4 散文件仍按 6.2.2 清理）。

L4 用 `Outcome<T>`/`BackupError`；`api/json_codec` 负责映射到上述文案与 HTTP 形状。

## 9. 测试与验收

当前基线（2026-12-05；备份文件策略阶段 A——文件存在即备份、逐级降级、缺失 auto_create）：

- `save_backup_gate_tests`：**688 passed / 0 failed**（含 L6 typed command payload/票据 ACK 契约、跨版本变体数据跳过用例、主档 raw 降级导出/导入拒绝、wh4 写回与删除失败回滚、c18q i4save 原生包导出/空槽 MAIN_ABSENT 导入/失败移回/备份移动失败/同快照凭证、1.59 flat 命名导出发现与导入候选双写、screen_name 不可用不误拒时机、导出状态分级、c18q 旧散文件清理丢弃与 v5 非空 C18Q 段兼容、删槽 i4 散文件清理与失败回滚）。
- `host_tests`：**7640 passed / 0 failed**。
- `save_warehouse_validate_tests`：**306 passed / 0 failed**；`save_backup_rollback_tests` 通过。
- `check_arch`：layers/offsets/jni/resources/symbols/http_routes/log_policy 全绿。
- Android Debug：`scripts/build-debug.sh` 成功（2026-12-05，APK `output/inotia4_qol_lsposed_debug_2612051804_84b6dbc9f8b9.apk`）。

**禁止真机验证**：当前策略要求多代理不得同时使用一台真机；本文不把真机证据作为本次重构的完成条件。后续如获授权，按以下清单复跑：

1. v514/v520 对应游戏版本安装集成包；确认模块加载、`/api/health` ready。
2. 主菜单导出 → list → 导入到另一槽 → `enter_slot` 成功；确认对外仍返回 `BackupMeta` 而非 ticket。
3. 删除备份、删槽、启动后 trash 恢复。
4. auto backup 生成/指纹跳过/源变化重导。
5. 旧 `.qol_save` 列表/导入/删除；旧 meta 回填后条目显示职业/等级。
6. 面板空/损坏/有效槽显示；导入后左栏立即刷新。

**C18 native bag 设备证据未覆盖**：本实现尚未进行设备 A/B。Host 逻辑测试不能证明 v520/v586 loader 接受重建后的文件；不得将 C18 行为标记为真机通过。需获授权后分别验证 v520 192-record 写入、v586 96-record 写入、跨槽 slot header、96→192 补零与 192→96 有意截断。

## 10. 文件地图与扩展点

| 子职责 | 文件 |
|---|---|
| descriptor、capabilities/ports/resources、typed command 注册、HTTP handler、生命周期、panel provider、帧任务 | `plugin.cpp` |
| 公共 API facade（40 行）、测试 seam | `feature.cpp`、`feature.h` |
| 结果/错误/请求响应类型 | `model/types.h` |
| bundle 编解码、checksum、明文摘要、warehouse 编解码/重加密 | `bundle.*` |
| 槽快照收集（dat/sidecar/wh4/C18） | `backup_files.*` |
| c18q i4save 原生包导出/导入时机与事务 | `usecases/backup_usecases.cpp`、`transaction/transactions.cpp` |
| 上下文/快照/map names/槽元数据/职业名 | `state/state.*` |
| 文件原语/目录定位/bundle 枚举/自动备份路径 | `persistence/persistence.*` |
| 游戏 load/encrypt/free/stale/warehouse helpers | `port/save_port.*` |
| 导入/删除/回滚/trash 恢复/槽操作门 | `transaction/transactions.*`、`rollback.h` |
| 导出/列表/条目/导入/删除/自动备份用例 | `usecases/backup_usecases.*` |
| 旧 meta 回填 | `usecases/meta_backfill.*` |
| typed command id/payload/票据 ACK | `api/commands.h` |
| JSON 组装 | `api/json_codec.*` |
| 面板 provider/状态/绘制/事件 | `ui/panel.*`、`ui/panel.inc`、`ui/render.inc`、`ui/injection.inc` |
| 空 settings catalog | `settings_contribution.*` |
| 路由静态清单 | `routes.inc` |
| host 测试 | `tests/test_save_backup_gate.cpp`、`test_save_warehouse_validate.cpp`、`test_host.cpp`（bundle 纯逻辑） |

**新增能力的顺序**：`model` 类型 → `usecases` 用例 → `api/commands`（如写端点）→ `plugin.cpp` handler/descriptor → Kotlin/文档 → host 测试。不要从 UI 反向 include 业务实现。

## 11. 设计决策与非目标

- **票据化写端点**：export/import/delete 用 `post_typed` 回主线程；Kotlin 隐藏票据，对外 JSON 不变。list 保持同步。
- **`.qol.bak` 命名**：新导出统一 `.qol.bak`；旧 `.qol_save` 永久读取兼容，避免升级丢备份。
- **文件级槽状态**：面板不看运行期槽状态，按 `save{slot}.dat` 可读性判定，避免导入后槽结构未重载时误报损坏。
- **明文优先**：等级/职业/地图从存档明文解析，运行期槽结构只作回退；避免世界内槽结构指向受控佣兵或已释放对象。
- **meta 回填**：只修复旧备份的职业/等级，不改 checksum/版本/其他段。
- **非目标**：不重写游戏存档格式；不做跨设备 dat 解密；不把 sidecar 存储实现搬回 Kotlin；不为了 UI 便利在 L1–L4 引入 JSON/控件依赖。
