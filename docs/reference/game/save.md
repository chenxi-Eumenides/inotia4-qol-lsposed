# 存档系统逆向（SAVE 域）

> 来源：arm64 libgame.so 静态反汇编（2026-08-27，工具链 `tools/ndk/.../llvm-objdump`）。
> 所有 VMA 对应当前游戏版本（盗版大修 20260704）；符号未 strip，换版本按符号名重解析。

## 1. 文件枚举与路径

- 槽位固定 3 个（0/1/2），文件名 `save%d.dat`（`SAVE_GetSaveFileName` 0x125d08：`CS_knlSprintk("save%d.dat", slot)`）。
- 目录 = `CC_MD5(deviceUniqueId)` 16 字节逐字节 `%02x` 拼成 32 字符小写 hex（`HubSave_GetFolderName` 0x90070）。
- 完整路径 = `HubSave_MakeFullName("%s/%s", folder, name)`（0x90178），落在应用私有 files 目录下——即
`/data/data/<pkg>/<32hex>/save{slot}.dat`（目录名随设备/UID 变化，模块侧通过扫描定位）。
- 存在性判定：`FILE_IsExist`（0xa47f8），`SAVE_CheckFile`（0x12a4c8）/ `SAVE_IsExist`（0x128a3c）循环 3 槽调用。

### 1.1 monster 改版个人仓库伴生文件

- monster 改版在同目录新增「个人仓库」（96 格）伴生文件：`save{slot}.dat.wh4-<16位小写hex>`（主文件，整体加密），以及游戏自建的 `save{slot}.dat.wh4-<16hex>.bak` 备份。
- 它们与 `save{slot}.dat` 位于同一存档目录，随存档槽位；文件名后缀为相对 `save{slot}.dat` 的 `.wh4-<hex>`（可带 `.bak`）。
- **容器与密钥与 `save{slot}.dat` 相同**：同为 `payload + sum_cipher + seed + sum_plain`（有效负载长 = 文件长 − 3），密钥同 `HubSave_GetKey`（设备相关）。文件名后缀的 16 位 hex = 仓库 id = 明文 `+0x08` 的 u64。
- **wh4 明文布局**（用游戏自身 `ENCRYPT_Process2(mode=1)` + 本机密钥解密得到）：

  | 偏移 | 类型 | 语义 |
  |---|---|---|
  | +0x00 | char[8] | `"WH4JRN01"` |
  | +0x08 | u64 | 仓库 id（= 文件名后缀） |
  | +0x10 | u32 | 常量 `1` |
  | +0x14 | u32 | **槽位号**（slot0→0 / slot1→1 / slot2→2；受 `+0x38` 的 FNV-1a 64 校验保护，**改写后必须同步重算 `+0x38`** 才能被游戏接受） |
  | +0x18 / +0x20 | u64 ×2 | 哈希（同值） |
  | +0x28 / +0x2c | u32 ×2 | 段长度 |
  | +0x30 | u64 | 0 |
  | +0x38 | u64 | **完整性校验值**（FNV-1a 64，小端；见下） |
  | +0x40 起 | — | 两段 `"WH96v002"` + u32 len + u32 chk + 仓库条目（同一份内容重复两遍） |

- **`+0x38` 完整性校验值（FNV-1a 64，u64 小端）**：`basis=0xCBF29CE484222325`、`prime=0x100000001B3`；覆盖 `plain[0x00..0x38)` 与 `plain[0x40..len)`（`+0x38..+0x40` 自身不参与）：`h = basis; for b in 覆盖区: h = (h ^ b) * prime`；写入 `plain[0x38..0x40) = h`（小端）。反汇编证据：隐藏段 `0x40a4-0x410c`（basis/prime 立即数 + 两段循环 + `cmp x8,x9; b.ne FAIL`）。离线对拍：真机 slot2 样本 `stored == calc == 0x79eb9e70bc54b9bd`。真机 A/B：同槽导入（未改字节）通过；**只改 `+0x14` 未重算 `+0x38`** 被拒 → 进档 SIGSEGV；**补上重算后即可跨槽**（模块已据此支持跨槽迁移）。
- **跨设备不可用**：wh4 用源设备密钥加密，导入端按字节写回后本机无法解密；游戏读档时会因此拒绝整份存档（见 §14）。因此模块导入时必须先按本机密钥校验容器，失败则**不写盘**（`development/features/save-backup.md` §5 第 7 步）。
- 模块不解析其内部业务格式；在 `.qol.bak`（v3，旧 `.qol_save` 兼容，见 `../../development/features/save-backup.md` §3）中随存档整体备份/恢复，可解密时以明文入包，导入端**补目标槽 + 重算 `+0x38` 后整体重加密**（往返自检）。

## 2. 文件容器格式（加密 + 校验和）

`SAVE_LoadDataAsNameAndKey`（0x1290f8）+ `ENCRYPT_Process2`（0xa413c）实证：

```text
文件大小 N（必须 ≥ 3）
├─ ciphertext[0 .. N-3)      有效负载密文，长度 L = N-3
├─ byte[N-3] = sum_cipher    sum(ciphertext[0..L)) & 0xff
├─ byte[N-2] = seed          保存时 MATH_GetRandom 写入的随机种子（0-255）
└─ byte[N-1] = sum_plain     sum(plaintext[0..L)) & 0xff（解密后校验）
```

- 读取：`FILE_Open(name,1,1)` → `FILE_GetSizeFromHandle` → `MEM_Malloc(N)` → `FILE_Read` 必须读满 N 字节（短读=失败）。
- 解密（`ENCRYPT_Process2(buf, L, mode=1, key)`，就地）：
  `i = seed + j`（j ∈ [0,L)）；`plain[j] = cipher[j] XOR (key[i % keylen] + ENCRYPT_GetKey(i & 0xff))`。
- **校验层**：解密前计算 `sum(cipher[0..L)) & 0xff` 与 `cipher[L]` 比对；解密后计算 `sum(plain[0..L)) & 0xff` 与 `cipher[N-1]` 比对。两者都相等才返回 1，任一不等 → 返回 0（加载失败）。
  这是原版唯一的完整性校验——**无魔数、无 CRC32，只有双重 8 位加和校验 + 逐字节 XOR 流加密**。
- 密钥：`HubSave_GetKey`（0x9001c）返回设备相关密钥（`HubSave_LoadKey` 0x8ff1c 在 `[0x2f6000+0x80]==2` 时加载）；
  `SAVE_LoadData`（0x129260）在 `[0x2f6000+0x80]==3` 时用 `CS_hlpGetAppProperty` 取旧版密钥重试（v119  legacy 路径，
  配套 `SAVE_v119FileToBeforeVersion` 0x12aa10 / `SAVE_GetMergeData_v119` / `SAVE_MergeDataDelete_v119`）。
- **密钥设备相关** ⇒ 存档文件不可跨设备直接解密；host 侧不做解密，预检复用游戏自身函数（见 §7）。

## 3. 明文结构（块表）

`SAVE_LoadBlock(data, idx, &out)`（0x125e78）：跳 `(idx+2)*4` 字节 → 读 u16 → `out = data + u16 + 8`。

```text
[0..8)     头部（8 字节，LoadBlock 计算块指针时 +8 跳过）
[8 + i*4)  块 i 目录项（4 字节：u16 offset_rel + u16 标志/长度，写侧 SAVE_SetBlockInfo 0x125f0c 同样 4 字节双 u16）
块 i 数据  = base + u16(offset_rel) + 8
```

- 块 0 = Information（`SAVE_LoadInformation` 0x1271b4，按序读）：
  | 偏移 | 类型 | 去向 | 校验 |
  |---|---|---|---|
  | +0 | u8 | 全局 `[0x2f4000+0x238]` | **必须等于请求的槽位号**（`SAVE_IsValidInformation` 0x125f88） |
  | +1 | u32 | `[0x2f3000+0x870]`（sxtw 存储） | 无 |
  | +5 | u64 | `[0x2f3000+0xea8]` | 无 |
  | +13 | u64 | 读后丢弃 | 无 |
  | +21 | u32 | 读后丢弃 | 无 |
  | +25 | u32 | `[0x2f6000+0x888]` | 无 |
  | +29 | u32 | `[0x2f5000+0x860]` | **版本号，必须 ≤ 5**（IsValidInformation） |
- 块 1 = Player（`SAVE_LoadPlayer` 0x1273e8）。
- 角色：主佣兵槽索引 = `[0x2f6000+0x4f8]` 有符号字节（**必须 ≥ 0**）；3 个角色槽索引来自 `[0x2f4000+0x120]+i`
  有符号字节（<0 跳过），逐个 `SAVE_LoadCharacterDirectEx`（0x128abc）；与主索引相等者写入槽结构 +0x1c。

### 3.1 块 3 = Inventory（monster 改版扩展为个人仓库）

原版/大修 `SAVE_LoadFile` 的块映射：块 3 → `SAVE_LoadInventory`（0x127ea4：先读 u32 金币 `SV_GoldSet`，再循环 `SAVE_LoadItem`（0x1278a0）逐条读道具，按 `item+0x10` 的 bit0x18 数量追加）。即**块 3 是背包/道具块**。

monster 改版把块 3 的加载器**整体替换**为自写实现（libgame 无 section 的隐藏可执行段，vaddr `0x740000`；入口 `0x74462c` → 实现 `0x7413b4`），在其中额外处理 96 格个人仓库：

- 记录仍按"逐条道具"解析（`sub_1764`：首字节 b 需满足 `0x12 ≤ b ≤ 0xFA` 且 `b&3==2`，记录长度 = `b|1`，并用记录内 id 查运行时物品表）。
- 仓库有两种存放方式：**内嵌**在块 3 中的 `WH96v002` 段（新写法），或仅在外部 `.wh4-<id>` 文件（旧写法）。块 3 内嵌该段时读档**不读**外部 wh4；反之必须读，wh4 不可用会让整个 `SAVE_LoadFile` 返回 0（→ 不挂接角色 → `GAMESTATE_EnterPlay` 空指针 SIGSEGV，见 §14）。
- 实测样本：本机 monster v23 的三个槽均内嵌 `WH96v002`；某源设备导出的 Lv105 档（较旧构建）无内嵌段，必须读外部 wh4。
- **跨版本读取兼容性（2026-09-15 实证）**：基础版 `SAVE_LoadItem`/`SAVE_LoadInventory` 在 monster / 原版 / 大修三变体里**逐字节相同**；用游戏自带的原版解析器解析 monster 的记录区（slot2 剥离内嵌段后的 block3）**逐条完全对齐**（`baseLen == monsterLen`，71 条记录精确推进到 0x2ED，尾部零字节两侧都按 1 字节前进）。其余块：`SAVE_LoadInformation` / `SAVE_LoadCharacterInfoBlock` / `SAVE_LoadEvent` / `SAVE_LoadETC` 三变体字节相同；`SAVE_LoadPlayer` / `SAVE_LoadQuest` / `SAVE_LoadCharacter` 字节不同，但 `MEM_Read*` 调用序列与宽度完全一致（差异只在附加校验）。
- ⇒ **剥离内嵌仓库段后的存档，其读取布局与基础版一致**：原版/大修可直接读入（它们没有仓库机制，会忽略 `.wh4-*` 文件）。最终确认仍需基础版实机的端到端读档（未做）。

## 4. 槽结构（内存判决，preflight 的直接依据）

`SAVE_pSaveSlot`（.bss 0x729858，3×0x1d 字节；`SAVE_GetSaveSlot` 0x1289e4：`base + slot*0x1d`，slot>2 返 0）：

| 偏移 | 类型 | 语义 |
|---|---|---|
| +0x00 | u16 | 地图 ID（**仅加载成功时**由 `[0x2f3000+0xca8]` 写入） |
| +0x02 | u8 | **状态：0=缺失/空（文件不存在或未加载），1=加载失败（UI 显示「存档损坏」），2=加载成功** |
| +0x03 | u8 | bits[2:0]=**失败阶段码**，bits[5:3]=槽位号（失败路径 `UTIL_SetBitValue` 写入） |
| +0x04/0x0c/0x14 | ptr×3 | 角色对象指针（`SAVESLOT_Initialize` 清零；失败时保持 null） |
| +0x1c | i8 | 主控角色索引（hero_index） |

> 模块侧备份面板不以运行期槽状态判定有效槽：按 `save{slot}.dat` 是否可读区分有效/损坏/空（`save_backup_slot_file_exists` + `save.facts.load_data`），避免面板打开期间槽结构尚未重载（导入后尤其明显）时把可读存档误报成损坏。导出元数据从存档明文块 2 第 0 条主角记录读取等级/职业，不依赖运行期槽结构。

**失败阶段码**（`SAVE_LoadSaveSlot` 0x1298dc 逐级短路）：

| 码 | 阶段 | 含义 |
|---|---|---|
| 0 | load_data | 文件打开/读取/解密/校验和失败（文件不存在时同时清 b2=0） |
| 1 | block_table | 块 0 目录项不可读 |
| 2 | information | 块 0 解析失败 |
| 3 | validation | **版本 >5 或槽位号不匹配（不兼容）** |
| 4 | block_table | 块 1 目录项不可读 |
| 5 | player | Player 块解析失败 |
| 6 | mercenary_slot | 主佣兵槽索引 <0 |
| 7/8/9 | character | 角色 0/1/2 加载失败（3 位字段对 8/9 截断为 0/1） |

## 5. UI「存档损坏」判定与进档崩溃机制

- **UI 判定**：`SAVESLOT_DrawSlotText`（0x14ce38）`ldrb [slot+2]; cmp #1` → b2==1 分支显示「存档损坏」。
- **原版进档保护**：UI 层只在 b2==2 时放行进档；b2==1 显示损坏不可进入。
- **API 崩溃根因**（2026-08-27 存档 0 事故）：模块旧检查 `b0==0 && b2==0` 把 b2==1（损坏）误判为「存在」，
  直接调 `GAME_StartResumeGame`（0x1002e8：写当前槽全局 + `STATE_Set(5)` + `GAMESTATE_SetState(3)`）。
  状态机推进世界加载时角色指针为 null（Initialize 清零、LoadSaveSlot 失败未回填）→ 空指针解引用 → 进程崩溃。
- **模块预检唯一可靠依据 = 游戏自身判决（b2/b3）**：与 UI 显示严格一致，且经历真实解析全程（解密/校验和/块表/版本/角色），
  任何自研字节级重解析都不如它权威。`SAVE_CreateSaveSlot`（0x129b38）每次调用都会重新加载 3 槽刷新判决。

## 6. 写入路径（非原子，损坏风险来源）

`SAVE_Save`（0x129600，内部先校验 SV_GoldGet/StatPoint/SkillPoint，失败返回 0 不写盘）
→ `SAVE_SaveData`（0x1290c0）→ `SAVE_SaveDataAsKey`（0x129050）→ `SAVE_SaveDataAsNameAndKey`（0x128f50）：

```text
ENCRYPT_Process2(就地加密) → FILE_Open → FILE_Write → FILE_Close
```

**无临时文件、无原子 rename、无备份**——写入中途进程被杀/断电 = 截断或半新半旧文件 → 校验和不匹配或解析失败 → 存档损坏。
这是后续 P1 存档备份设计需要覆盖的原版缺陷。

## 7. 模块预检（`enter_slot` 内部行为）设计依据

- 预检 = `SAVE_CreateSaveSlot()` 刷新判决 + 读槽结构 b2/b3，**对存档文件零写入**（原版加载全程只读文件）。
- 判决映射：b2==0 → `missing`；b2==2 → `valid`；b2==1 且阶段码 3 → `incompatible`；b2==1 其余 → `corrupt`（带阶段名）。
- `enter_slot` 内部硬门禁：仅 `valid` 放行 `GAME_StartResumeGame`；其余返回结构化错误（verdict/stage/enter:false），
  从机制上杜绝 §5 的崩溃路径。

## 8. 模块侧 sidecar 容器级恢复（仅保模块数据，不覆盖原版 save*.dat）

模块侧仅在 `store/ModuleSaveStore.kt` 保留 AtomicFile + last-good 容器级恢复，用于模块自有 section 数据的可靠写入。
原版 `save*.dat` 字节的备份、恢复和导出能力已删除，新的备份设计记录在 `../../development/planning/backlog.md` 的 P1，待后续单独实现。

## 9. 2026-08-27 存档 0 取证

- 真机（`<设备序列号>`）当前原版文件为
  `/data/data/com.com2us.inotia4.normal.freefull.google.global.android.common/fcea920f7412b5da7be0cf42b8c93759/save0.dat`，
  文件大小 3711 字节，拉取副本保存在 `.tmp/save-forensics/save0.dat`。
- 当前文件字节证据：`L=N-3=3708`；`sum(ciphertext[0..L)) & 0xff = 0x75`，文件 checksum 字节为 `0x75`，两者匹配；seed=`0xf9`，尾字节=`0x1a`。
- 部署 v0.6.12 后，主菜单调用 `POST /api/system/enter_slot` 会在内部执行相同完整性检查；原版 `save_slots` 同样报告 slot 0 存在。
- 模块 sidecar `slot-0.module-save` 与 `slot-0.module-save.last-good` 均存在（各 4466 字节）；当前未发现 sidecar 损坏证据。
- 事故期间的 tombstone `tombstone_00`（11:11）、`tombstone_31`（11:09）、`tombstone_30`（11:07）均为：
  `SIGSEGV / fault addr 0xe / MAP_AddNPCItemLocation+232 → MAP_LoadLayer → MAP_Load → SAVE_Load`。
  这证明旧 `enter_slot` 确实把失败进档路径推进到了地图加载空指针崩溃。
- 事故时点的原始存档字节、模块旧日志已被后续运行覆盖，无法仅凭当前 3711 字节文件确认当时失败发生在解密校验、块解析、版本校验或角色解析层；不得对事故原始根因作未经证据支持的归因。
- 当前文件的 container checksum 与游戏预检均通过，因此当前可取得的证据结论是「当前存档有效；历史崩溃调用链已确认；历史损坏层待原始快照或更早日志」。
- 后续真机复测发现：原版槽状态为 `slot_state=2`，但模块同时读取到槽结构原始 `slot+0x04` 指针为 null，`SAVESLOT_GetHero` 也返回 null；原版 UI 因此走 `UNKNOWN` 分支（`SAVESLOT_DrawSlotText` 0x14d0dc）。这确认不是 Getter 计算错位，但 `slot_state=2` 按 `SAVE_LoadSaveSlot` 的控制流又表示角色加载函数已返回成功；因此当前证据只能确定“最终槽结构没有主控对象指针”，还不能区分角色块缺失、角色解析后被清零、或预检刷新后的生命周期覆盖。
- 结合 `SAVESLOT_Initialize`（0x128958）与 `SAVE_LoadSaveSlot`（0x1298dc）完整分支，当前 save0 已通过单槽加载实验确认：`main_merc_slot=0`，Player 块的三个角色索引为 `-1,-1,-1`。负值分支（0x129aa4→0x129b10）写入 null 并继续循环，不会把槽判为失败；而 `SAVESLOT_Initialize` 会把 `slot+0x1c` 默认置为 0。因此 save0 的直接根因是“主佣兵索引存在，但三个队伍角色引用均为空”，形成 `slot_state=2 + hero_index=0 + slot[+0x04]=null`；这不是文件中保存了错误的动态指针。
- v0.6.12 修复后，`POST /api/system/enter_slot` 返回 `corrupt / character / error_code=7 / raw hero pointer is null`，进程保持存活、screen 保持 `main_menu`，不再调用 `GAME_StartResumeGame`。历史 Frida 角色加载阶段探针未作为当前项目脚本保留，尚未取得 `SAVE_LoadCharacterInfoBlock/CHARSYSTEM_Allocate/SAVE_LoadCharacter` 的逐阶段返回值。
- 只读内存验证实验（未写 save0）：临时把 `SAVE_LoadPlayer` 的角色索引写入指令替换为 0，重新调用一次原版加载后，save0 变为 `verdict=valid`、`hero_level=1`、hero 指针非空；但该单条指令实际作用于 3 次循环，Player 索引读回 `0,0,0`、`hero_index=2`，产生三个重复角色槽，未作为修复保留。该结果仅证明角色记录 0 可以被原版解析、分配并挂接；正确修复仍需在 `SAVE_LoadPlayer` 返回后的循环前只修改第 0 项。

## 10. 真机故障注入结果（v0.6.12）

在确认 slot1 原先不存在后，使用与原版文件相同的应用 UID/权限写入测试文件：

| 样本 | preflight | enter_slot | 进程状态 |
|---|---|---|---|
| 32 字节截断文件 | `corrupt / load_data / error_code=0` | `ok=false, slot corrupt` | `/api/health` 仍为 `ok=true` |
| 3711 字节随机密文（校验和不匹配） | `corrupt / load_data / error_code=0` | `ok=false, slot corrupt` | `/api/health` 仍为 `ok=true` |
| 清理测试文件后 | `missing` | `slot empty` | `/api/health` 仍为 `ok=true` |

两种损坏样本均未进入 `GAME_StartResumeGame`，没有产生新的崩溃；测试文件已删除，slot1 恢复为 missing。该结果覆盖了截断、校验失败、拒绝进档和清理恢复，但尚未覆盖版本不兼容、内部块/角色解析失败样本，也未替代真机验证。

## 11. save0 运行时恢复与原生保存修复（2026-08-27）

### 11.1 原始文件保护

- 在任何原生保存操作前，从真机拉取未修改的 save0：
  `.tmp/save-forensics/save0-before-recovery-20260827.dat`。
- 原始文件大小为 3711 字节，SHA-256 为
  `034be740d395db25aaea6e509c0745952956e99f34d26f5409e694b7f9f3c59d`。
- 原生保存前再次从设备校验该 SHA-256，并保存
  `.tmp/save-forensics/save0-pre-native-save-20260827.dat`；哈希仍一致。
- 本轮没有用 save1 覆盖 save0，也没有在原生保存前直接修改 save0 文件。

### 11.2 可逆运行时 patch 试验

1. 仅修复 `SAVE_LoadSaveSlot` 返回后的槽指针：preflight 变为 `valid`、`hero_index=0`，但真实进档仍在 `MAP_AddNPCItemLocation+232` 崩溃。
2. 通过 ELF 反汇编确认崩溃指令为：

   ```asm
   MAP_AddNPCItemLocation+0xe8:
       ldr x0, [PLAYER_pMainPlayer]
       ldr x0, [x0]
       ldrb w0, [x0, #0xe]
   ```

   崩溃现场 `x0=0`，调用链为
   `MAP_AddNPCItemLocation → MAP_LoadLayer → MAP_Load → SAVE_Load`。

3. 随后确认真正的进档链会再次执行 `SAVE_Load → SAVE_LoadCharacterAll`，因此 patch 改为覆盖：
   - `SAVE_LoadSaveSlot+0x1b8/+0x1bc/+0x1c0`：临时把第一个槽挂接为角色 0，并跳过空队友循环；
   - `SAVE_LoadCharacterAll+0x6c`：只将第一个角色索引视为 0；
   - `SAVE_LoadCharacterAll+0x84`：处理第一个角色后跳过两个已知为空的队友槽。
- 该 patch 只改进程内指令，所有指令均先校验原始 opcode，并在实验结束后回退；没有把 patch 作为最终交付逻辑保留。
 - 正确 patch 版本在启动弹窗点击 `(<启动弹窗坐标>)` 后验证成功：
   `screen=world`，主角“凯恩”可读取，等级 1、HP 1672/1672、MP 200/200，`party_count=1`（其余队伍槽为空），进程保持健康。
- 可复用脚本已登记为 `scripts/analysis/frida/save0-repair-patch.js`；执行前必须按当前 `libgame.so` 反汇编核对五个 opcode，成功保存后重启进程移除 patch。

### 11.3 使用游戏自身保存完成文件修复

- 在 `screen=world`、主角和队伍数据可读、且 save0 原始哈希已复核后，只调用一次游戏原生保存接口：
  `POST /api/system/save`。
- 原生保存返回：`ok=true`，`map_id=30`，`x=272`，`y=384`，`leader_slot=0`，`party_count=1`。
- 保存后文件副本：`.tmp/save-forensics/save0-post-native-save-20260827.dat`，大小仍为 3711 字节，SHA-256 为
  `50fab681d7088489b03aae55240507a162a6fcf0abadd13bc166d0f86be7a341`。
- 回到主菜单后再次调用 `enter_slot` 触发内部预检 save0：
  `verdict=valid`、`enter=true`、`slot_state=2`、`map_id=30`、`hero_level=1`、`hero_index=0`，并且 `player_indices=0,-1,-1`。

### 11.4 重启验收

- 移除临时运行时 patch、重新构建并部署模块。
- 重启游戏后按真机既定前置点击启动弹窗 `(<启动弹窗坐标>)`，再调用 `enter_slot {"slot":0}`。
- 无 patch 的最终验收仍为内部 `preflight=valid`，`screen_after=world`，`/api/health={"ok":true}`；主角数据可读。
- 结论：save0 已通过“运行时恢复 → 游戏原生保存 → 回主菜单预检 → 移除 patch 后重启读档”闭环修复。原始备份必须保留，后续若继续做地图、装备或技能完整性研究，应以修复后的 save0 和原始备份对照，禁止覆盖原始备份。

## 12. 2026-08-27 再次修复与查询副作用修复

- save0 再次出现无主角状态后，按 §11.2 的五条加载 patch，并额外在目标槽加载完成后将 `player_indices[0]` 恢复为 `0`；否则内存中虽可进入，原生保存仍会把三个角色索引写回 `-1,-1,-1`。
- patch 下进入 save0 后原生保存返回 `ok=true`、`map_id=30`、`leader_slot=0`、`party_count=1`。
- 移除 patch 并重启，在同意页关闭后无 patch 进入 save0；最终 `/api/ui` 为 `screen=world`，`/api/system/info` 显示 save0 `hero_level=1`、`hero_index=0`，`/api/health` 为 `ok=true`。
- 修复 `data_save_slots_json()`：仅主菜单 `state=4` 调用 `SAVE_CreateSaveSlot()` 刷新槽区；world/启动过渡阶段只读槽结构，避免查询 `/api/system/info` 覆盖角色运行时全局。
- 启动确认弹窗的 native `UIPopupMsg` 现在优先于状态机参与 `screen` 判定；`enter_slot` 检测到活动弹窗返回 `ui occupied: dialog_popup`。Android `AgreementUIActivity` 属于 Java 同意页，不由 native `UIPopupMsg` 表示，独立为 `screen=agreement`（Kotlin 层覆盖，与 native 弹窗以 in_world 守卫分域）；`enter_slot`/`create_slot` 在同意页存在时返回 `ui occupied: agreement`，`dialog/select {"action":"ok"}` 走 `AgreementPopup` 反射放行关闭同意页（见 §15）。

## 13. 2026-08-28 裸窗口损坏实测与同意页启动拦截

- 时序实测（0.6.13）：冷启动 `13.35s main_menu → 14.01s agreement`，存在 ~0.66s「裸窗口」——native 已 `state=4` 且同意页未出现，`enter_slot` 双门禁全放行。
- 损坏复现（save1，用户批准牺牲）：裸窗口内 `enter_slot(1)` 被接受（13.84s ok），同意页 14.35s 弹出打断读档；关闭同意页后 world 出现但角色丢失，退档后 slot1 `hero_level=0`，re-enter 返回 `slot corrupt / stage:character`——与 §12 save0 事故同源。
- 消失窗口实测（良性）：`select ok` 后 tracker 在 pause 瞬间失明（~1.7s），此时抢进 `enter_slot` 成功进 world，主角在场、存档完好；同意动作已完成后进档链与正常流程等价。
- 修复：`patch/AgreementGate.kt` hook `Instrumentation.execStartActivity`（启动点为 `CheckPermission$1/$2` 持 Activity 调 `Activity.startActivity`，必经此路径），`AgreementUIActivity` 启动仅在「native screen=main_menu 且不在进档宽限期」时放行，否则丢弃；`enter_slot`/`create_slot` 调用前设置 15s 宽限（`AgreementGate.beginWorldLoad()`）。探针失败放行（API 层门禁仍 fail-closed）。
- 拦截后验证：裸窗口 `enter_slot(1)` → `14.30s` 直接 `world`（同意页未出现），主角凯恩在场，退档后 save1 `hero_level=1` 完好；正常启动同意页照常弹出（`main_menu` 时放行）。模块日志出现 `blocked AgreementUIActivity launch (outside main menu or world load in progress)`。
- 未联网时同意页不弹出（用户确认），因此不能用「见过 agreement」做门禁；拦截方案不依赖该信号。
- save1 损坏后未修复，直接 `create_slot {"slot":1,"class_idx":0}` 重建，回主菜单后 `hero_level=1` 恢复。

## 14. 跨设备导入崩溃与 wh4 设备密钥（2026-09-15）

- 现象：跨设备导入的 `save1.dat`（Lv105）进档时 SIGSEGV：`CHAR_GetSkillPoint+0`，fault addr `0x328`，线程 `GLThread`。
- 崩溃链：`GAME_Initialize → PLAYER_Initialize` 先把主控指针写 0；随后 `GAMESTATE_ProcessMapChange → SAVE_Load → SAVE_LoadFile` 因**块 3 校验返回 0** 提前返回，未调用 `SAVE_LoadCharacterAll` → 主控指针保持 0 → `GAMESTATE_SetState → GAMESTATE_EnterPlay` 读技能点时空指针崩溃。
- 拦截点：隐藏段的 wh4 读取函数 `sub_3f14`（`0x743f14`）用本机密钥调 `ENCRYPT_Process2(mode=1)` 解密外部 wh4；**双 8 位校验和不匹配 → 返回 -1 → 块 3 校验器 `0x7413b4` 返回 0**。导入的 wh4 由源设备密钥加密，在本机必然失败。
- 缺失容忍：wh4 不存在时 `sub_3f14` 走 ENOENT 分支放行（返回 0），游戏会在下次成功读档后**自行重建**本机可用的同名 wh4（实测：重建版 md5 与导入版不同，且可正常再次进档）。
- 模块对策：导入时按本机密钥逐个校验 wh4 容器，失败者不写盘（`development/features/save-backup.md` §5 第 7 步）；已真机验证"导入同一 bundle → 跳过 2 个 wh4 → `enter_slot(1)` 正常进入世界、角色与三人队伍完整"。
- 变体/能力识别：模块用 `libgame.so` 校验值查离线表（生成脚本 `scripts/maintenance/build_game_variant_table.py` → `game/variants/game_variant_table.inc`），并以 `qol::game_feature_state()` 暴露"该构建是否具备个人仓库 / 内嵌写法 / 伴生文件机制"，供存档处理分支使用。

## 15. 2026-09-15 同意页返回键语义与退出收尾崩溃

结论来源：`apk/decompiled/monster/sources/com/com2us/module/activeuser/useragree/`（jadx），真机 `192.168.3.54:5555`。

- **返回键不是「关闭弹窗」，是「不同意并退出游戏」**：`AgreementUIActivity.onKeyDown` 对 `KEYCODE_BACK` 先 `webView.loadUrl("javascript:backKeyPressed();")`，第一次按下只 `Toast(tm.getBackKeyText())` + 置 `backKeyFlag` + 2s 后复位；第二次才 `closeAgreementUI(destroyParentActivity ? -1 : 0)`，且两种情况都 `return false`（不消费事件）。
- **关页与退游由一个布尔字段解耦**：`AgreementUIActivity.destroyParentActivity` 默认 `true`（`:94`），`onDestroy` 里 `if (destroyParentActivity) UserAgreeManager.getInstance().getActivity().finish();`（`:746-748`）会 finish 掉游戏主 Activity。返回键路径从不把它置 false，故按返回必然带走游戏本体。
- **游戏主 Activity 不处理返回键**：`wrapper/kernel/CWrapperActivity.onKeyDown` 对 `KEYCODE_BACK` 直接 `return false`，无 `onBackPressed` 覆写、无双击退出。因此退出与「返回键落到游戏本体」无关；直接反射调 `AgreementUIActivity.onBackPressed()`（不经任何按键事件）同样导致退出，即为反证。
- **`closeAgreementUI(int)` 参数语义**（`UserAgreeAnimation.closeAgreementUI`，自带 `!isOpened || isAnimation` 守卫）：`-1` = 拒绝/退出；`0` = 跳过放行；`1000` = SDK 自身的「已放行」值（写 `AGREEMENT_PRIVACY_PROPERTY` 并 `setAgreementCountryAndVersionInfo`），`>=0` 才会回调 `onUserAgreeResult` → `ActiveUser.executeModules()`。
- **退出收尾崩溃是游戏自身内存 bug，与模块无关**：同意页 finish 带走主 Activity 后，`CWrapperActivity.onDestroy` → `CWrapperKernel.onDestroy` 并在 500ms 后 `System.exit(0)`；收尾中 `CWrapperData.nativeFinalize` 释放非法指针触发 `Scudo ERROR: invalid chunk state when deallocating` → SIGABRT。用纯 `adb shell input keyevent 4` 连按两次（零模块接口）复现同栈同 abort。
- **模块对策**：`AgreementPopup` 复刻 SDK 自身的「pass Agreement UI」分支（`:344-345` 本地协议数据缺失 + 版本属性存在时的自动放行）——反射置 `destroyParentActivity = false` 后调 `closeAgreementUI(1000)`，同意页正常播完关闭动画并通知 `ActiveUser`，游戏继续停在主菜单；不注入触摸、不依赖 DOM 与 payload。未写 `AGREEMENT_VERSION_PROPERTY`（该属性只在 H5 回调 `c2s://activeuser?agreement=…` 分支写），故下次冷启动同意页仍会弹出，由同一接口再关一次。
- 未开场完成（`isOpened == false` 或 `isAnimation == true`）时 `closeAgreementUI` 会被静默吞掉；`AgreementPopup.dismiss` 因此在主线程按 150ms 间隔轮询就绪（上限 20 次 ≈ 3s）后自行关闭——调用方在同意页刚可见时立刻发 `select ok` 也能一次成功，时序由模块内部消化。
- **同意页弹出条件（本改版）**：原 SDK 的版本/隐私属性比对在 smali 里被两处无条件 `goto` 旁路（`ActiveUser.smali:1986-1991`）成为死代码，只剩一条——`get_agreement` 网关请求（`https://activeuser.qpyou.cn/gateway.php`，`ActiveUser.java:398`）返回非 null 响应对象就每次冷启动必弹；请求失败/离线走 `withoutLocalAgreeShow()`（`:401-412, 506-524`）静默放行，不弹。弹的内容被硬编码为本地 asset `common/ActiveUserAgreement/1417772988_M11_5.html`（CN/460 → version 5）。模块侧另有 `AgreementGate` 在非 `main_menu` 或进档宽限期内丢弃启动。

## 16. 进档流程差异与反复重载的累积失败（2026-09-16，monster v27）

> 工具：`llvm-objdump` 反汇编 `apk/game-apk/Inotia4_v1.3.2_monster_v27.apk` 的 `lib/arm64-v8a/libgame.so`
> （md5 `cc517897dcaae8021e35a2426284c224`；下列 VMA 与该 so 逐条核对，并与 `game_symbols.h` 一致）。

- **游戏自身进档不读档**：`SaveSlot_SlotButtonExe`（0x14cd08）→ `SAVE_GetSaveSlot(slot)`（0x1289e4）→ 写当前槽全局 `[0x2f6000+0xf8]` → `TutorialInit` → **只读槽结构 `ss[2]`（b2）**（0x14cd54）→ `UI_SetPopupProcessInfo(4, 0)` + `[0x2f6000+0x8]=0` → `GAME_StartResumeGame(slot)`（0x1002e8；全 .so 唯一调用点 0x14cd90）。全程不调用 `SAVE_LoadSaveSlot`。
- **槽区判决来自 `SAVE_CreateSaveSlot`**（0x129b38，68 B）：循环 3 槽 `SAVE_GetSaveSlot(i)` → `SAVESLOT_Initialize(ss)` → `SAVE_LoadSaveSlot(i, ss)`。游戏在存档面板初始化 `Scene_Init_POPUP_SC_SAVESLOT`（0x14c720）里**先** `GAME_Initialize`（0x100064，内含 `CHARSYSTEM_Initialize` 0xf32a0 全量复位角色池）**再**调它（0x14c8d8 → 0x14c8dc）。
- **`SAVE_LoadSaveSlot`（0x1298dc）第一件事就是 `SAVESLOT_Initialize`**（0x129924），"外部先清槽"是多余的。失败时按阶段码写 `ss[3]`（0x129968 统一落点）：0 load_data / 1 block_table（0x129958 `SAVE_LoadBlock(buf,0,..)` 返回 0，其判定是入参 data 指针为 null，0x125ea0）/ 2 information / 3 validation / 4 block_table / 5 player / 6 mercenary_slot（0x129b18）/ 7~9 character（0x129b24 / 0x129b2c）。阶段码 7 = `SAVE_LoadCharacterDirectEx(buf, main_merc_slot, 0)`（0x129a88）返回 null；该函数 4 条 null 路径：0x128af4 `SAVE_LoadCharacterInfoBlock` 返回 0（索引 ≥ 块内角色计数，0x125e00）、0x128afc 信息块计数为 0、0x128b08 `CHARSYSTEM_Allocate` 返回 0（固定容量池，0xf33e4 在约 100 个 0x430 步长槽位里线性找空槽，扫到底返回 0）、0x128b1c `SAVE_LoadCharacter` 返回 0。
- **角色对象释放只有一条路径**：`SAVESLOT_Initialize`（0x128958，28 B）只清 `+0x4/+0xc/+0x14` 三个角色指针、`+0x1c` 与 b2=1，**不释放对象**；`SAVESLOT_Unload`（0x128974，b2==2 时对三个指针逐个 `CHARSYSTEM_Free` 0xf3458 后转 `SAVESLOT_Initialize`）全 .so 只被 `SAVE_DestroySaveSlot`（0x128a08）调用（0x128a24），读档链自身不用它；全量复位只有 `GAME_Initialize` 里的 `CHARSYSTEM_Initialize`。`SaveSlot_Delete`（0x14c4e8）删档后正是 `CS_fsRemove` → `SAVE_DestroySaveSlot` → `SAVE_CreateSaveSlot` 的刷新惯用法。
- **反复重载会累积并最终失败**：同一进程内于主菜单反复刷新槽区（`SAVE_DestroySaveSlot` + `SAVE_CreateSaveSlot`）实测约 20 余轮后三槽全部加载失败（`hero_level=0`，进档预检 `corrupt/character/7`，`/api/health` 仍 `ok`），进程重启即恢复；游戏自身每次打开存档面板都先做 `GAME_Initialize`，故不累积。⇒ 槽区重载不得在主菜单停留期内反复发生。
- `SAVE_DestroySaveSlot` / `SAVESLOT_Unload` 在原版、9 个盗版大修版本、7 个 monster 版本中均导出且 VMA 相同（0x128a08 / 0x128974），模块按符号名解析即可跨变体使用。
- 模块侧对策：`game/access/game_access.h` 的 `save_slots_reload()`（先释放再重载）/ `save_slots_refresh_if_stale()`（同一次主菜单停留内只重载一次，文件改动或离开主菜单后重新置脏）/ `save_slots_mark_stale()`（导入、删档、新建档等改动槽文件后置脏）。

## 17. c18q 读档串行确认点（arm64 反汇编）

- `GAME_StartResumeGame` 开始加载时即执行 `STATE_Set(5)`；state 5 只表示加载过程开始，不能当作 world-ready 确认。
- `SAVE_Load` 调用 `SAVE_LoadFile`、`SAVE_LoadCharacterAll` 与 `MAP_Load`；成功返回 1，失败路径尾跳 `0x751a00`。
- `GAMESTATE_ProcessMapChange+0x198` 调用 `GAMESTATE_SetState(0)`。
- 模块同帧确认由 `SAVE_Load+0x74`（原 `bl MAP_Load@0x1149d4`）调用点 call patch 建立候选（读档链 `SAVE_Load`/`SAVE_LoadFile`/`SAVE_LoadCharacterAll` 均 entry-hook 不做：c18q i4 框架在 LoadFile 与 CharacterAll 上有 diamond pair capture hook，no-op 入口 hook 也会破坏 capture，见 `docs/refactor/issues.md` SAV-05），配合 `ProcessMapChange` 的 `SetState(0)` 调用点（原版 `SetState(0)` 完整返回、EnterPlay 执行完毕后同帧 confirm，避开变体 EnterPlay/存档校验时序），不使用 state 5。
