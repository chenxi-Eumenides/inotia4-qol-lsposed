# c18q 备份导入导出可行性说明

状态：前期验证 / 可行性判断；分支 `feat/c18q-backup`；未改生产代码。
设备样本：HUAWEI LYA-AL00 / Android 10，c18q v1.45，slot0 钻石 200。

## 1. 结论摘要

- **主档 `saveN.dat` 跨设备可行**：导出得到明文，导入时用目标设备当前 Hub key 重新加密；只要源端能解密、目标端能取到 key。
- **C18Q 伴生文件当前只是原始字节搬运**：v5 已收集 `.i4sum`、`i4_gems_N.dat`、`prefixN.*`，但不做解密、重加密、内部 CRC/绑定校验。跨设备/跨槽不能仅靠改文件名保证可读。
- **密钥不是单一固定值**：`HubSave_LoadKey` 优先 Hub user id，其次 device id，最后硬编码 `1234567`；`ENCRYPT_Process2` 收到空 key 时用 `"123"`；`SAVE_LoadData` 在 key type 3 时用 device id 重试。没有“校验失败按明文继续”的路径。
- **当前明确缺口**：v1–v4 bundle 没有 C18Q 段；跨槽导入不重写 prefix 文件名；没有 i4 内部格式/绑定校验；旧包导入后可能把新主档与旧伴生混在一起。

## 2. c18q 文件清单与密码学状态

| 文件 | 位置 / 命名 | 当前备份 | 加密 / 校验 | 跨设备 | 跨槽 |
|---|---|---|---|---|---|
| `saveN.dat` | 存档目录，`save{slot}.dat` | 收集为明文 origPlain | Hub key 的 XOR 流 + 尾部 3 字节校验；bundle 另加 CRC32 + sha256 前 12 位 | 可行：导出明文、导入用目标 key 重加密 | 可行：导入改写块 0 槽字节 |
| `saveN.dat.i4sum` | 存档目录 | v5 原始字节 | i4 pair/summary 材料；与主档/角色侧配对；精确布局未完全还原 | 未保证；需 i4 重绑定/重建 | 未保证；内部 token/slot 可能参与 |
| `i4_gems_{slot}.dat` | data_dir | v5 原始字节 | `I4PG` 头、版本、长度、CRC32；固定表 XOR 编码；SHA-256 绑定 `I4-GEM-SAVE-BIND-v1` | 原始字节不保证；需 `i4xfer`/`i4gem_bind` | 原始字节不保证；路径和绑定都含 slot |
| `prefix{slot}.a.dat` / `.b.dat` | data_dir | v5 原始字节（白名单 `.dat`/`.bind`） | 双 generation；`write_binding`/hash；`E_PREFIX_BIND/PAIR/FORMAT/SLOT` | 未保证；需 prefix rebind | 当前只写原名，**不重写 slot**；需改名 + rebind |
| `prefix{slot}.a.bind` / `.b.bind` | data_dir | 同上 | 与 `.dat` 配对、绑定、generation | 未保证 | 同上 |
| `saveN.dat.wh4-*` | 存档目录 | 已有 wh4 处理 | QoL 尝试本机 key 解密/重加密；密文不可解时按策略跳过 | 取决于 wh4 自身 | 目标槽重写 |
| `C18Lbag{slot+1}.dat` / `C18Lwh{slot+1}.dat` | data_dir | v4 起 C18 image | C18 native bag image 格式 | 见 C18 既有路径 | 见 C18 既有路径 |
| QoL sidecar | `qol/saves/slot-{slot}.qol-save` | module 段 | MSAV 容器/CRC | QoL 自有 | 按目标槽 |

说明：c18q 的钻石货币不是 `i4_gems_N.dat` 里的宝石物品；钻石余额在主档/i4 会话路径。当前 slot0 的 `i4_gems_0.dat`、`.i4sum`、prefix 均为 absent，但钻石仍为 200，说明该样本不能用来验证伴生文件。

## 3. 密钥与失败行为

已证实（`libgame.so` v1.45）：

- `HubSave_LoadKey @ 0x8ff1c`：
  - 读 `Hub2uniqueUserId`；读不到时 key type=3。
  - 读 `Hub2uniqueDeviceId`，`atoi > 0` 时作为 key。
  - 否则使用硬编码 `1234567`。
- `HubSave_GetKey @ 0x9001c`：key type==2 且当前 key `atoi==0` 时重新 `HubSave_LoadKey`。
- `ENCRYPT_Process2 @ 0xa413c`：key 指针为空时使用栈上 `"123"`；非空时按 key 长度取模生成 XOR 流；尾部写 3 字节校验/seed。
- `SAVE_LoadData @ 0x129260`：首轮失败且 key type==3 时，用 `Hub2uniqueDeviceId` 再试一次；两轮失败返回 0，没有明文兜底。

对备份的含义：

- 导出：`SAVE_LoadData` 失败则不能导出明文；当前 `load_plain` 直接失败。
- 导入：`hub_key()` 为空时 `encrypt_plain_to_slot` **拒绝**，不会写入用 `"123"` 加密的主档。
- 因此主档跨设备的关键不是固定 key，而是“源端能解密 + 目标端能取 key 并重加密”。如果目标端 key 获取失败，当前实现会明确失败，而不是写一个游戏可能读不了的档。

## 4. 当前 v5 备份覆盖与缺口

已实现：

- v5 段：`flags + reserved + i4sum + gems + prefix[]`；bundle CRC32 覆盖整包；`meta.checksum = sha256(plain‖module‖warehouse‖c18‖c18q)` 前 12 位。
- 导出按 `series_name=="c18q"` 收集 `.i4sum`、`i4_gems_{slot}.dat`、`prefix{slot}.*`（`.dat`/`.bind`，≤16 个，单文件 ≤4MiB）。
- 导入 v5 managed 段：写 `.i4sum`/gems，删除目标多余 prefix，再写 bundle 内 prefix；失败有 rollback。

缺口：

1. **v1–v4 没有 C18Q 段**：导入到 c18q 时跳过伴生，目标旧伴生可能残留，和新主档形成不一致组合。
2. **伴生文件无内部校验**：不检查 `I4PG` magic/CRC、`i4sum` pair、prefix `.bind`/generation，bundle checksum 只能证明字节未变。
3. **prefix 跨槽不重写文件名**：bundle 保存源文件名，导入按原名写入；目标槽清理只枚举 `prefix{target}.*`，源槽名文件可能残留且不属于目标槽。
4. **i4sum 精确布局/重建规则未闭合**：无法仅凭主档重算。
5. **没有非空伴生样本的端到端测试**：当前设备 slot0 的 v5 导出为 `flags=7, i4sum=0, gems=0, prefix=0`；C18 image 107538 字节；需要带宝石物品/prefix 的存档做验证。

## 5. 跨设备 / 跨槽可行性

| 内容 | 同设备同槽 | 同设备跨槽 | 跨设备 |
|---|---|---|---|
| 主档 `saveN.dat` | 可行 | 可行（改槽字节 + 重加密） | 可行（源明文 + 目标 key） |
| `.i4sum` | 原始字节可能可行，需验证 pair | 需重写内部 slot/token 或重建 | 不建议原始搬运；需重建/重绑定 |
| `i4_gems_N.dat` | 原始字节 + CRC/绑定校验后可能可行 | 需 `i4xfer`/`i4gem_bind` 重绑定 | 不建议原始搬运 |
| `prefixN.*` | 原始字节 + `.bind` 校验后可能可行 | 需改名 + prefix rebind | 不建议原始搬运 |

结论：**主档可以跨设备；伴生文件目前只能承诺“同设备同槽原始备份 + 校验后写回”，跨设备/跨槽需要 i4 内部重绑定能力，不能只改文件名。**

## 6. 建议的分阶段方案

### 阶段 1：把“安全边界”做对（低风险）

- c18q 只接受 v5 备份；v1–v4 导入时明确提示/拒绝，或至少不把旧伴生与新主档混用。
- 导入前校验伴生内部格式：
  - gems：`I4PG` magic、版本、长度、CRC32；
  - prefix：`.dat`/`.bind` 成对、generation、槽号；
  - `.i4sum`：至少存在性/长度/与主档 pair 的已知字段。
- 失败即 abort + rollback，不写“半套”伴生。
- prefix 导入按目标槽重写 `prefix{source}.` → `prefix{target}.`，并处理 `.a/.b` generation。
- 补测试：非空 i4sum/gems/prefix、跨槽、损坏 CRC/bind、v4 旧包、rollback。

### 阶段 2：同设备跨槽

- 使用 `i4gem_persist_decode/encode`、`i4gem_bind_save`、`i4prefix_*` 重建绑定；
- 重写 slot/token；用 `i4xfer_encode/decode` 验证是否可作为通用转换入口；
- 导入后由游戏自身读档/保存验证，不只依赖 bundle checksum。

### 阶段 3：跨设备

- 主档沿用明文导出 + 目标 key 重加密；
- 伴生优先调用 i4 transfer/rebind API；如果无法在目标设备重建，则明确标记“仅同设备”，跳过伴生而不是写入不可读数据；
- 需要两台设备或 key 模拟的端到端证据。

## 7. 待验证问题

1. `saveN.dat.i4sum` 的完整字段布局、pair 生成/恢复条件。
2. `i4xfer_encode/decode`、`i4xfer_gem_bind` 是否能完成跨设备/跨槽重绑定，输入输出是否依赖运行时会话。
3. prefix `.a/.b` generation 的切换规则，以及 `.bind` 覆盖哪些身份字段（设备/账号/slot/主档 hash）。
4. 目标设备 `HubSave_GetKey` 实际返回值；key type 3 时 device id 重试是否足以覆盖跨设备主档。
5. 非空 c18q 伴生样本：需要带宝石物品/prefix 的存档，当前 slot0 样本为空。

## 8. 证据

- 代码：`plugins/save_backup/backup_files.cpp:253-303`（C18Q 收集）、`bundle.cpp:755-883`（v5 编解码）、`bundle.cpp:1138-1155`（checksum）、`transactions.cpp:1099-1253`（导入/prefix）、`port/save_port.cpp:30-67`（主档 key/重加密）。
- 反汇编：`HubSave_LoadKey 0x8ff1c`、`HubSave_GetKey 0x9001c`、`ENCRYPT_Process2 0xa413c`、`SAVE_LoadData 0x129260`；`i4gem_persist_encode 0xa2264`、`i4gem_bind_save 0x9ba98`、`i4prefix_save_write 0x8fca0`。
- 设备：v5 bundle `autosave_s0.qol.bak` 解析为 `ver=5, flags=7, i4sum=0, gems=0, prefix=0, c18=107538`；QoL 日志 `diag export c18q slot=0 i4sum=0 gems=0 prefix=0`；slot0 钻石 200。

## 9. 按三条规则的落地设计（2026-12-05 追加）

### 9.1 规则映射

1. **文件存在就备份，不按当前变体过滤**
   - 导出改为“文件注册表”扫描：`save_dir`/`data_dir` 下每个已知文件只要存在就读入，不再看 `series_name`。
   - 导入按注册表把文件写回标准路径；目标目录存在才写，不存在则记录 `path_missing` 并跳过。
   - 跨变体备份允许携带其他变体文件；目标变体不使用的文件保持惰性存在，切回该变体时可用。
2. **逐级降级**
   - 每个文件声明 `crypto` 链：`hub_user` → `hub_device` → `hub_fallback` → `raw`（按可用密钥/API 尝试）。
   - 导出：全部解密失败时仍写入原始字节，置 `decrypt_failed=1`，并 `WARN`。
   - 导入：`decrypt_failed=1` 的文件跳过并 `WARN`；未标记 raw/opaque 的文件按目标 key 重加密后再写。
   - i4 伴生文件没有 Hub key 层；其 `i4dc` 固定表 XOR/CRC/bind 属于格式编码，不是设备密钥。它们按 `opaque` 处理：导出/导入保留原始字节，做格式/CRC/bind 校验；跨设备/跨槽仍需 rebind，不能仅靠重加密。
3. **缺失文件**
   - 注册表为每个文件声明 `auto_create`：
     - 主档 `saveN.dat`：`auto_create=false`，无默认工厂；缺失则导入失败。
     - wh4、C18 bag、C18Q `.i4sum`/gems/prefix：按现有证据标记 `auto_create=true`，缺失时跳过，让游戏保存时创建。
     - 若后续确认某文件不会自行创建，增加 `default_factory`；导入缺失且 `auto_create=false` 时生成默认文件。
   - 默认文件必须是游戏可读的最小合法结构；不能用空文件冒充。

### 9.2 注册表字段

```text
id, variants[], scope(save_dir|data_dir), name_template(slot),
crypto(hub|opaque|c18bag|wh4), validation(magic/crc/bind/pair),
auto_create(bool), default_factory, max_bytes
```

已知条目：`saveN.dat`、`saveN.dat.wh4-*`、`C18Lbag{N}.dat`、`C18Lwh{N}.dat`、`C18Lbag.dat`、`saveN.dat.i4sum`、`i4_gems_N.dat`、`prefixN.{a,b}.{dat,bind}`、QoL sidecar。

### 9.3 兼容与 bundle 版本

- 保留 v1–v5 解析；新增 v6 的通用文件表（`name/flags/data`），每条 flags 含 `plain`、`raw`、`decrypt_failed`、`default`。
- v5 的 C18Q 段在导入时映射到注册表条目，保证旧包仍可读。
- v6 checksum 覆盖主档明文 + module + 全部文件条目；bundle 尾部 CRC 继续覆盖整包。

### 9.4 分阶段

1. **阶段 A（低风险）**：注册表 + v6 + 去掉 C18Q 变体 gate + 主档 raw 失败导出/导入跳过 + prefix 目标槽重命名 + 格式校验 + 日志/测试。
2. **阶段 B**：wh4/C18 逐级解密与默认/跳过策略；i4 伴生 CRC/bind 校验；同设备跨槽 rebind。
3. **阶段 C**：跨设备 i4 rebind/transfer；`i4sum` 布局与重建闭合；端到端双设备验证。

**阶段 A 落地记录（2026-12-05）**：在 v5 格式内完成（未引入 v6）——收集去掉 C18Q 变体 gate（`managed` 由实际收集结果决定）；主档解密失败降级导出 raw + meta `dat_cipher:1`，导入整包拒绝；wh4 写回不再按目标能力 gate，单项解密失败跳过并 WARN；C18/C18Q/wh4 缺失按 auto_create 跳过（不再物化空背包、不再删除目标旧文件）；prefix 跨槽改名。原生能力证据：c18q `libi4ext.so` 导出 `i4transfer_export/import`（v1.45 VMA `0xf154c`/`0xf1cc8`，restart flag `+0x279180`，符号跨版本导出）；c18 libgame 内嵌 tar.gz shell（非导出 API）；其余变体仅 Hub `savedata/upload/download`。

**c18q i4save 原生路径落地（2026-12-05 追加，覆盖阶段 A 部分决策）**：bundle 升 v6（v5 C18Q 段后追加 `u32 i4saveLen | i4saveBytes`）；**C18Q 散文件收集/导入/删槽/指纹全部删除**（不做旧 v5 C18Q 兼容，v5 段只消费字节供 checksum）；c18q 只走 i4save 原生包——导出要求主菜单+无活动槽+非存档选择页，且 `save{N}.dat` 文件 hash 导出前后一致（与 orig 同快照，meta 记 `i4save_source_slot`/`i4save_orig_sha256`）；导入 c18q 先由模块事务覆盖原版文件，再放 `import_slot{N+1}.i4save` 调 `i4transfer_import`（key=HubSave_GetKey，len=strnlen(key,64)），成功清 restart flag；凭证不匹配跳过 i4save 只用 orig，native 失败保留已写原版文件作回退；非 c18q 目标永远忽略 i4save 段。warehouse 段文档统一称 monster 段（wh4 是 monster 格式，rampage 复用）。

### 9.5 待确认

- “都进行导入导出”是否允许把目标变体不使用的文件写到标准路径（本设计按“写，惰性存在”处理）。
- 哪些文件确认不会自行创建，需要默认工厂；当前证据只足以把 wh4/C18/C18Q 标记为自动创建。

## 10. 原生打包备份调查（2026-12-05 追加）

### 10.1 C18 的 `s_latest.tgz`

设备上实际存在 `/sdcard/Android/media/<pkg>/dat/s_latest.tgz`（2.35MB）。成员清单：

```text
C18Lbag.dat
C18Lbag2.dat
C18Lbag3.dat
C18Lwh1.dat
appinfo.dat
envinfo.dat
eventdata.dat
i_mapfeature.dat
i_pack.dat
i_tile.dat
fcea920f7412b5da7be0cf42b8c93759/save0.dat
fcea920f7412b5da7be0cf42b8c93759/save1.dat
fcea920f7412b5da7be0cf42b8c93759/save2.dat
```

结论：

- 包含主档、C18 native bag、部分全局 `.dat`。
- **不包含** `saveN.dat.wh4-*`、`saveN.dat.i4sum`、`i4_gems_N.dat`、`prefixN.*`。
- 主档位于 `MD5(hub_key)` 子目录；跨设备时目标 key 不同，直接解包到源 key 目录后目标游戏通常找不到。
- 因此 C18 tar 是**同设备同槽的原始文件包**，不是跨设备/跨槽的迁移格式。

### 10.2 C18Q 的 `.i4save`

- `libi4ext.so` 的 `i4transfer_export/import` 是原生 transfer 包入口；导入会调用 `i4rb_rebind` 重绑定主档/gems/prefix，成功后要求重启。
- 包涉及 `save{slot}.dat.i4sum`、`i4_gems_{slot}.dat`、`prefix{slot}.*`、`.i4gem-*` 成员；完整成员表和 ABI（参数/结果缓冲区/目录语义/线程/游戏状态）尚未闭合。
- 不能把 `.i4save` 原始字节拆进当前 v5 的 C18Q 段；应作为**独立的 opaque native package** 保存/恢复。

### 10.3 建议

- 保留阶段 A 的逐文件逻辑作为通用底座。
- 新增 v6 `native_artifact` 可选段：保存已存在的 `s_latest.tgz` / `.i4save` 原始字节和相对路径；导入写回原路径，由变体原生 UI/重启流程消费。
- 若后续闭合 `i4transfer_export/import` ABI，再在主线程调用原生 export/import，并把“需要重启”反馈给 UI。

## 11. i4save 导入的重启必要性

静态证据（v1.45 `libi4ext.so`）：

- `i4transfer_import` 在 `i4xt_apply` 返回 1 后调用 `i4transfer_require_restart`（0xf26d8）。
- `i4transfer_require_restart`（0xf2774）只做一件事：把 `libi4ext` 基址 + `0x279180` 的字节置 1。
- `i4transfer_load_gate`（0xf27e8）读取该字节；为 1 时把 `*out=1`、显示字符串 `0x197ea`（restart required）并返回 1，**阻止读档**。
- 未找到清该字节的函数；`i4transfer_init_post` 也不清零它。按原版流程，该标记会一直保留到进程重启。

结论：

- **导出不需要重启**。
- **原生导入按原版流程需要重启**，因为 load gate 会阻止后续读档；这不是纯提示，是硬门。
- 可以不重启的唯一候选路径：主菜单导入成功后，由 QoL 清除 `libi4ext+0x279180`，再调用 `i4transfer_slot_recover(slot)`（或让下一次 load gate 走 flag=0 分支自动 recover），然后强制重新加载存档槽/重进目标槽。这是“软重载”，不是进程重启；但必须真机验证 i4 全局会话/钻石/宝石缓存是否随重载刷新。
- 如果软重载后数据不一致，则 i4save 原生导入与“不重启”约束不兼容，只能退回逐文件导入（主档 + 伴生 + 槽重载）。

待验证：

1. 清除 flag + `i4transfer_slot_recover` + 重进槽后，钻石/gems/prefix 是否正确。
2. 清除 flag 是否会被其他 i4 状态检查拒绝，或造成 save/load 不一致。
3. 如果不清理 flag，是否有官方软重载入口（`i4transfer_init_post`/`i4transfer_slot_recover`）能清标记。

## 12. 空槽 MAIN_ABSENT 导入（2026-12-05 追加）

### 12.1 问题：先写 orig 再导入会 capture 到错误快照

原实现（`feat/c18q-backup` → `410665f8`）导入顺序是「模块事务先写 orig `saveN.dat`/sidecar/wh4/C18，再调 `i4transfer_import`」：

- `i4transfer_import` 内部 `i4snp_capture_at` 在 apply 前对目标槽现存 `saveN.dat` 做 capture；模块刚写入的 orig 密文（不含 i4 属性/xattr）被当作「旧快照」capture 进 rebind 流程。
- i4 apply 成功后主档以 i4save 为准，模块再用 orig 覆盖 i4 写出 dat 的旧逻辑同样破坏 i4 输出；导入先写 orig 使 i4 绑定语义（xattr/属性）从一开始就不成立。

### 12.2 方案：导入前把目标槽 i4 文件整体移走

分支 `fix/c18q-i4save-empty-target` 落地（`transaction/transactions.cpp`）：

- native_import（c18q 目标 + v6 i4save 段非空 + 凭证匹配）校验通过后、任何 dat 写入之前，用 `opendir/readdir` 按槽号精确拼接匹配目标槽全部 i4 文件：`save{N}.dat`、`save{N}.dat.i4sum`、`save{N}.dat.tmp-*`（避免 i4 recover 捡回）、`.i4gem-{N}-*`、`i4_gems_{N}.dat`、`prefix{N}.*`、`i4_store_purchase_{N}.wal`、`i4_hud_dmg_{N}.dat`、`i4_monster_{N}.dat`，逐个 `rename` 到同文件系统备份目录 `save_dir/.i4save-target-<tx_id>/`（rename 优先保 xattr；EXDEV 退化为 copy+unlink 并 WARN `exdev_copy`；备份名带全局序号前缀，`save_dir` 与 `data_dir` 的同名 i4 文件互不覆盖）（QoL sidecar、wh4 `save{N}.dat.wh4-*`、C18 bag 不在移动范围）。
- `i4transfer_import` 随即最先执行（在 sidecar/wh4/C18 写入之前）：目标 `saveN.dat` 不存在，`i4snp_capture_at` 返回 `MAIN_ABSENT (1)`，跳过旧快照 capture 直接按空槽 apply。
- apply 成功：备份文件 unlink、备份目录 rmdir，继续 sidecar/wh4/C18 写入；orig 明文 dat 全程不写（`kOriginalDat` 类别在 native_import 时跳过）。
- apply 前失败（临时目录/包落盘）或 apply 失败：目标文件逆序移回原位，目标槽回到导入前状态，返回 `i4save import failed`；移动阶段失败返回 `i4save target backup failed`（不进入 i4 import）；移回失败保留备份目录与 `.rollback` 副本作为证据并 WARN。
- sidecar/wh4/C18 失败回滚：`restore_from_rollback(..., restore_dat=false)` 跳过 dat 还原并视为已恢复，保留 i4 已写的主档，只回滚 sidecar/wh4/C18。
- 日志：`diag i4save_target_moved slot=%d files=%zu backup=%s`、`diag i4save_target_restored slot=%d files=%zu`、`diag i4save_import_first slot=%d result=...`。

### 12.4 旧散文件丢弃与全变体槽清理（2026-12-06 追加）

- 用户确认：c18q 旧版 C18Q 散文件对应版本从未发布，直接丢弃、当作无备份。导入扩展到所有 c18q 目标（不只 native_import）：目标 i4 文件先移入 `.i4save-target-<tx_id>/`；有 i4save 走 MAIN_ABSENT apply（成功丢弃备份）；无 i4save 只写 orig dat/sidecar/monster，成功后**丢弃**备份（目标槽只留干净老存档，不生成 xattr/blob/prefix）；失败由 RAII guard 析构整体移回（restore 幂等、单点执行，避免双恢复）。导出补 `diag export c18q loose ignored`（限频一次）。
- 扩展到全变体的完整替换语义：导入后槽内只留 bundle 实际包含的内容——warehouse 改为非 additive（bundle 未列出的目标 wh4 删除，无仓库段则全部删除，rb 副本可回滚，错误 `warehouse cleanup failed`）；bundle 缺 C18 image 且目标为已知布局时删除 per-slot C18（共享 `C18Lbag.dat` 不删，错误 `C18 stale file cleanup failed`）；module absent→delete 语义已有。
- 删槽（面板/HTTP 与游戏删档 hook）清理全部已知 per-slot 文件：dat、sidecar、wh4、i4 散文件（不含主 dat）、per-slot C18；共享 `C18Lbag.dat` 不删；只有 i4 散文件也算槽存在；`save slot deleted` 日志的 `c18q=<count>` 修复为实际数量（原实现缺参）。

### 12.3 待真机验证

- 目标 dat 缺失时 `i4snp_capture_at` 是否确实走 `MAIN_ABSENT (1)` 分支且 `i4xt_apply` 接受空槽导入（静态证据支持，未上设备）。
- 空槽 apply 后 gems/prefix/`.i4sum` 是否由包内成员完整重建。
- 与 §11 软重载路径的组合行为。
