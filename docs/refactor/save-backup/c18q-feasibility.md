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
