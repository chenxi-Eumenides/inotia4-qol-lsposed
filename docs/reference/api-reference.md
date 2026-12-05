# API 参考手册

> **本文档 = API 规格（面向调用方）**：每个 API 的路径、用途、请求格式、返回格式与注意事项。
> 技术实现细节（VMA/函数签名/调用链/游戏内机制）：目标架构见根目录 `ARCHITECTURE.md`；历史实现细节见 `docs/archive/development/`（已归档，仅供参考，不得作为落地依据）。
> 状态：**v0.5.13 + 配置 `enable`/`features`/`selections`/`config` 收口**。本文档为唯一权威路由来源；当前 native/Kotlin 路由校验基线为 145 条。配置契约见 §7.6。
> 架构重构不改变既有路径与 HTTP 方法；已迁移的写端点按 §7.10 返回票据，操作结果由 §7.9 回取。内置插件 id 不映射为 URL 前缀。外部插件路由另限定在 `/api/ext/<插件id>/...`，不得占用本文档命名空间。
> UI 状态查询迁移：旧路由 `/api/ui`、`/api/ui/screen`、`/api/ui/panel`、`/api/ui/dialog` 已移除，由 `GET /api/ui/state` 与 `GET /api/ui/state/table` 替代；五个 UI POST action 保持不变。
>
> 通用约定：
> - 服务地址：`http://<设备IP>:8088`（局域网，模块监听 0.0.0.0）
> - 请求/响应均为 JSON；写操作（POST）的 body 是 JSON 字符串
> - `role` = 出战槽位 0..2；`bag` = 背包袋 0..5 + 扩展逻辑袋 6..10（`extension_bag.extended_bag=true` 时并入读取与移动，见 §4.1/§4.2）；`slot` = 袋内槽位 0..15
> - 未迁移的同步写操作成功返回 `{"ok":true,...}`；票据化写操作立即返回 `{"ok":true,"ticket":N}`，操作成功/失败结果由 §7.9 的 `result` 回取。错误信封格式 A（v0.5.45 统一）。
> - **错误信封与 HTTP 状态码（v0.5.45 统一）**：所有错误响应统一 `{"ok":false,"error":"<原因>"}` + 语义状态码——**400** 参数错误（路由参数解析异常/body 解析失败/参数校验不过）、**403** 权限不足（OP 门禁未开启 `op disabled`）、**404** 未找到、**500** 内部错误、**501** 未实现（OP 占位端点）、**503** 未就绪（native 初始化中）。实现机制：controller 抛 `ApiException(code,msg)` → `GlobalExceptionResolver`（@Resolver）统一转响应
> - 票据 `result` 由 §7.10 按写操作定义；结果瘦身路由返回操作相关字段/槽位差量，不保证包含完整 `state` 快照。整数 path/body 输入的收紧规则见 §7.10。

---

## 0. 分组总览

> API 按游戏实体/领域分 7 组，不再按读写性质划分（info/data/action 前缀已废弃）：
> 每组内 GET（读）与 POST（写）混合，读写同域，GET/POST 由 HTTP 方法区分。OP（越权操作）独立保留。
>
> **character 域端点按实体化重设计**（第二章为设计草案，代码待实现；其余域为现状）。

| 分组 | 顶层路径 | 覆盖实体 | 端点数 |
|---|---|---|---|
| **character**（角色与队伍） | `/api/character/*` | 出战角色 party、佣兵 mercenary、战斗 combat、角色成长 grow | 29 |
| **world**（地图与移动） | `/api/world/*` | 当前地图 map、移动操作 movement、静态地图 maps（含瓦片矩阵） | 15 |
| **item**（物品与背包） | `/api/item/*` | 背包 inventory、商店 shop | 17 |
| **quest**（任务） | `/api/quest/*` | 任务 | 6 |
| **ui**（界面与对话） | `/api/ui/*` | 统一界面状态与对话/面板操作 | 7 |
| **system**（系统与会话） | `/api/system/*` | 游戏整体 game、事件流 events、存档 save、静态数据表 tables（含 text/story-events）、帮助文档 help | 16 |
| **config**（模块配置） | `/api/config/*` | registered plugin 对象投影与单 key feature/config/desired 提交、receipt 回取（list/set/receipt） | 2 |
| **op**（越权操作） | `/api/op/*` | 改数据/强行操作（全局开关门禁，默认关闭，见 §8） | 10 已实现 + 11 定稿 |
| debug（调试） | `/api/debug/*` | 开发期调试（含扩展背包视图/状态，见 §九） | 8 |
| health（顶层） | `/api/health` | 服务健康检查 | 1 |

> 当前冻结路由验证基线 = 145。本文的
> method/path 集合由 controller 注解与下文补充端点共同组成；重构只迁移 owner，不改变既有
> URL、HTTP 方法与成功响应。

---

## 一、数据模型

各端点返回的 JSON 结构引用以下数据模型。

### Player（玩家）

```json
{
  "money": 72503,
  "map_id": 30,
  "x": 304,
  "y": 376,
  "active_quest": 0,
  "leader_slot": 0,
  "party_count": 2
}
```

| 字段 | 说明 |
|---|---|
| `money` | 金币（实时） |
| `map_id` | 实时地图 ID（MAPINFOBASE 记录下标，0-415） |
| `x`/`y` | 玩家实时坐标（**瓦片索引**；全 API 坐标统一瓦片，像素 = tile×16+8） |
| `active_quest` | 当前激活任务 ID |
| `leader_slot` | 当前主控角色对应出战槽 |
| `party_count` | 出战人数 |

> 写操作票据可仅返回 `player` 的部分字段（例如 `leader_slot` 或实际变化的 `hp`/`mp`），也可能不返回 `player`；不要将其当作完整 Player 模型。精确 result 形状见 §7.10。

### Role（出战角色）

> `character.state` v2.0 起，角色对象不再包含 `stats` 字段；attr 0..114 请使用 `/api/character/party/{slot}/attributes`。

> 字段呈现顺序：可读字段在前（name/type_name/class_name/血量/魔力/经验/主属性），原始字段归尾部（type/class_idx/name_id/stats）。`main_stats` 为结构化列表（`stat_name`/`base_stat`/`additional_stat`，additional=总属性-基础属性，F_GET_STAT=Base+Main+Bonus+Sub）。

```json
{
  "name": "凯恩",
  "type_name": "主角",
  "class_name": "忍者",
  "level": 27,
  "hp": 10598, "max_hp": 10664,
  "mp": 200, "max_mp": 250,
  "exp": 12000, "exp_next": 15000,
  "main_stats": [
    { "stat_name": "力量", "base_stat": 9, "additional_stat": 87 },
    { "stat_name": "敏捷", "base_stat": 15, "additional_stat": 124 },
    { "stat_name": "体力", "base_stat": 11, "additional_stat": 90 },
    { "stat_name": "智力", "base_stat": 7, "additional_stat": 47 },
    { "stat_name": "精力", "base_stat": 5, "additional_stat": 33 }
  ],
  "status_point": 78,
  "equipment": [
    { "slot": 0, "name": "光荣的火冠", "category": 333, "count": 1, "item_type": "equipment",
      "need_level": 5, "rarity": 3, "rarity_tier": "紫",
      "prefix": 3, "prefix_tier": "太古的 ",
      "base": { "damage": 0, "defense": 37, "magic_rate": 0.0 },
      "bonus": [ { "id": 1, "name": "敏捷", "value": 18 } ],
      "gem": { "total_slots": 1, "slots": [] },
      "chaos": { "is_chaos": false, "level": null, "rate": null },
      "position": "头环", "enchant": [] },
    null
  ],
  "type": 0,
  "class_idx": 1,
  "name_id": 2210
}
```

| 字段 | 说明 |
|---|---|
| `name` | 角色名（CHAR_GetName） |
| `type` | 角色类型（`[ch+0x09]` int8）：0=英雄（主控） 1=佣兵（非英雄成员）；地图单位上下文另有 2=装饰/场景单位（见第二章 units 模型） |
| `type_name` | 角色类型名（service 层注入：0→主角 1→佣兵；type==2 装饰物不注入） |
| `class_idx` | 职业索引 0-5（`[ch+0x0D]` int8，CHARCLASSBASE 记录下标；`type==2` 装饰物该字段存 type 值非职业索引） |
| `class_name` | 职业名（service 层注入，`class_idx` → CHARCLASSBASE 联查：黑暗骑士/忍者/黑魔导/祭司/暗影猎手/狂战士；仅 `class_idx∈[0,5]` 时注入） |
| `level` | 等级 |
| `hp`/`max_hp`/`mp`/`max_mp` | 当前血量魔力 + 最大血量魔力。`max_hp`/`max_mp` **直读属性缓存字段 `[ch+0x9c]`/`[ch+0xa0]`**（`char_max_hp`/`char_max_mp`），不调用 `CHAR_GetAttr(0x1e/0x1f)`——其 0x1e 分支在 HP>上限时会写回 HP，离线程调用会与游戏主线程属性重算竞争钳低 HP（见 `docs/archive/hp-clamp-offthread-incident.md`）；缓存值 ≤0 时回退当前 `hp`/`mp` |
| `exp`/`exp_next` | 当前经验/升级所需经验。`exp` 直读 `[ch+0x318]`（等价 `CHAR_GetExperience` 纯读）；`exp_next` 取自**游戏线程帧缓存**（`char_next_exp_cached`，`kFramePointLogicPre` 每帧对 3 名队员缓存 `CHAR_GetNextExperience` 结果，见 `docs/archive/development/features/frame-dispatch-host.md`），未命中缓存时回退直读游戏自身惰性缓存 `[ch+0x320]` |
| `main_stats` | 主属性列表（0-4=力量/敏捷/体力/智力/精力），每项 `{stat_name, base_stat, additional_stat}`；`base_stat`=基础属性（[ch+0x250+i] s8），`additional_stat`=总属性-基础（含分配/加成/动态）。总属性由 `char_stat_total` **直读 `C_STAT_BASE/MAIN/BONUS/SUB` 求和**（= `CHAR_GetStat` 的 Base+Main+Bonus+Sub，无 clamp），不调用 `CHAR_GetStat`（经 `CHAR_GetStatSub` 在动态派生脏位置位时会重算写回角色对象） |
| `status_point` | 剩余能力点 |
| `equipment` | 10 装备槽数组（每件为物品统一结构：`slot`/`name`/`category`/`item_type`/`need_level`/`rarity`/`rarity_tier`/`base`/`bonus`/`gem`/`chaos`/`enchant`，见 Inventory 段物品字段表），空槽为 `null`；位置映射见第二章 |
| `name_id` | 角色名字文本 ID |

### Inventory（背包）

```json
{
  "bags": [
    { "bag": 0, "items": [
      { "slot": 3, "name": "生锈的 基础短剑", "category": 462, "count": 1, "item_type": "equipment",
        "need_level": 1, "rarity": 0, "rarity_tier": "白",
        "prefix": 0, "prefix_tier": "生锈的 ",
        "base": { "damage": 5, "defense": 0, "magic_rate": 1.1 },
        "bonus": [ { "id": 3, "name": "力量", "value": 18 } ],
        "gem": { "total_slots": 0, "slots": [] },
        "chaos": { "is_chaos": false, "level": null, "rate": null },
        "position": "短剑", "enchant": [] }
    ], "capacity": 16, "occupied_slots": 13 }
  ]
}
```

**物品字段（读端点统一结构）**：

| 字段 | 说明 |
|---|---|
| `slot` | 槽位（背包槽 0-15 / 装备槽 0-9） |
| `name` | 物品名；背包/写结果包含品级前缀，角色装备接口仅返回 ITEMDATABASE 名称（不含前缀） |
| `category` | 类别索引 = ITEMDATABASE 记录下标（`UTIL_GetBitValue(flags,15,6)`；物品 id = category+30） |
| `count` | 数量（`ITEM_GetCumulateCount`：可堆叠读 bit22-31 实际数量，装备返回 1） |
| `item_type` | 物品类型五类（ITEMDATABASE +2 字节用途类型）：`equipment`（0-21 装备）/ `potion`（药水）/ `scroll`（卷轴）/ `gem`（宝石）/ `consumable`（其余消耗/材料/任务/货币） |
| `position` | 装备位置名（ITEMCLASSBASE 文本 ID 联查）；无静态文本时为 `null` |
| `need_level` | 所需等级（`ITEM_GetAbilityLevel`(0x1091f4)：读 ITEMCLASSBASE 记录 +3 int8；无等级概念的消耗品归 0） |
| `rarity` | 稀有度档位 0-4（GetRarity，白绿蓝黄紫） |
| `rarity_tier` | 档位名（白/绿/蓝/黄/紫，Kotlin 注入） |
| `prefix` | `I_TYPE` bits 2-5 的原始稀有度档（0-15；未知时为 `null`），与 `rarity` 同为数值 |
| `prefix_tier` | 按变体、类别 class bits 与 `prefix` 档选择的名称前缀；不适用时为空字符串，与 `rarity_tier` 同为名称 |
| `base` | 基础属性对象：`{damage 物攻, defense 物防, magic_rate 魔法伤害倍率}`；`magic_rate` 为原始值/100 显示（110 → 1.1） |
| `bonus` | 词缀列表（type==0 节点，ITEMOPTINFOBASE 联查）：每项 `{id 词缀索引, name 词缀名, value 词缀值, percent 是否百分比}` |
| `gem` | 宝石对象：`{total_slots 总槽位(插槽等级), slots[{id, name, value, percent}] 已镶宝石}`（type==1 节点） |
| `chaos` | 混沌对象：`{is_chaos, level, rate}`。`is_chaos` 对应 `I_ENCHANT` bit0（混沌材料标记）或 bit1（混沌道具本体）；`level` 为混沌等级（有符号低字节），`rate` 为混沌数值率，默认 100，游戏按 `属性值 × rate / 100` 应用，不是成功率。非混沌物品 level=0、rate=100 |
| `enchant` | Monster（variant 3）附魔数组：只包含 option 链表 type=2 节点，每项 `{id, value, percent, effect}`；`value` 为节点原始值，`percent` 为是否按百分比显示（true 时游戏按 0.1% 单位显示，如 `182` → `18.2%`；false 时按整数显示），`effect` 通过 ITEMOPTINFOBASE 联查。C18（variant 4）及其他变体固定为 `[]`。标量 `I_ENCHANT` 的 id/level 不属于可见附魔行，不输出。 |

> 物品对象为统一结构（装备/消耗品/材料同构）：**缺失的标量字段置 `null`，列表字段恒为数组（无内容时空列表）**；`base`/`bonus`/`gem`/`chaos`/`enchant` 为重组后的可读数据；`capacity` 袋容量 16 格；`occupied_slots` 占用数。`bonus`/`gem.slots` 的 `percent` 与 `enchant.percent` 同口径：true 时原始值按 0.1% 单位显示（如 `182` → `18.2%`），false 时按整数显示。C18（variant 4）的 ITEMOPTINFOBASE 新增词条 37..88 复用同名基础词条的显示名与百分比口径；Monster 及其他变体不解析这些 C18 词条。任何变体查不到名称的词条统一输出 `未知`。

> 写操作 result 中的 `slots[].item`、`equipment.item`、`inventory[].item` 复用上述完整 Item 结构或 `null`；外层只包含本次写入涉及或实测发生变化的槽，不是完整 Inventory/Party 快照。

### Skills（角色技能）

> 直接提供技能列表，每项技能带名称与最大等级。

```json
{
  "skills": [
    { "action_id": 3, "name": "血之复仇", "level": 1, "max_level": 10 },
    { "action_id": 5, "name": "致命一击", "level": 3, "max_level": 10 }
  ],
  "unlock_bitmap": 65535,
  "active_skill_id": 3
}
```

- 来源：技能链表（`[ch+0x2A0]`，节点 `action_id`/`level`）、+0x2B0 解锁位图、+0x280 当前技能
- `name` 由 SKILLDESCBASE 联查（该表 `[0]`=action_id、`[3]` 起为技能名文本）
- `max_level` **不在链表节点、不在 SKILLDESCBASE**：来源为技能信息表 `*(0x2f4000+0x9e0)` 记录 +0x1D → 角色 +0x2B2 打包 nibble 数组解码（`CHAR_GetActMaxLevel` 0xe9560）。**等级规则**：常规最高 **4 级**，使用技能书（CHAR_ProcessSkillBook 0xe2488）可提升至最高 **8 级**。**API 当前未输出该字段，待实现**

### Mercenaries（全部佣兵）

```json
[
  { "slot": 0, "type": 0, "flags": 219, "in_party": true,
    "name": "凯恩", "level": 27, "x": 320, "y": 480 },
  { "slot": 1, "type": 2, "flags": 77, "in_party": false,
    "name": "西雷斯", "level": 26, "x": 2048, "y": 2048 }
]
```

- `flags` bit0=占用 bit1=在队伍；未上场佣兵坐标 2048 = 未激活哨兵

### Path（寻路）

```json
{ "target": { "x": 600, "y": 400 },
  "start": { "x": 40, "y": 168 },
  "in_map": true,
  "found": true,
  "distance": 72,
  "nearest": null,
  "path": [ { "x": 40, "y": 168 }, ... ] }
```

- 自研 BFS 导航（v0.4.29，替代游戏 CHAR_SearchPath）：瓦片矩阵（bit3=阻挡 bit7=出口）+ 单位占用（NPC/怪物不可穿越，v0.4.30）
- `found=false` 时返回 `nearest`（最近可达 tile）与最近可达路径；路径节点 = tile 中心像素（tile×16+8）

### UI State（统一界面状态）

`GET /api/ui/state` 返回唯一的当前顶层状态：

```json
{
  "name": "game_story",
  "type": 4,
  "source": 1,
  "info": {
    "title": "凯恩",
    "content": "……"
  },
  "options": [
    {"id": "next", "label": "下一句"},
    {"id": "skip", "label": "跳过"}
  ]
}
```

| 字段 | 说明 |
|---|---|
| `name` | 稳定状态名，也是状态主键；不另设 per-state `id`。例如 `world`、`game_story`、`game_wipeout`、`panel_inventory`、`android_agreement`。 |
| `type` | `0` unknown / `1` boot / `2` menu / `3` world / `4` dialog / `5` panel。 |
| `source` | `0` unknown / `1` native / `2` module / `3` external / `4` android。 |
| `info` | 状态数据对象，仅允许 `title`、`content`；不适用时为 `{}`。 |
| `options` | 当前状态可执行动作数组，元素为 `{id,label}`；无动作时为 `[]`，动作通过对应 POST action 执行。 |

`info` 与 `options` 同级；dialog 状态的标题/正文位于 `info.title` / `info.content`，动作位于 `options`。旧 `GameState` / `DialogContent` GET 响应模型及其 `screen`、`panel`、`dialog`、`active`、`text`、`speaker` 等字段不再是 UI 状态 API 契约。

`type` 与 `name` 一起用于识别具体场景：例如世界操作前要求 `type=3` 且 `name="world"`；死亡弹窗为 `type=4` 且 `name="game_wipeout"`；启动同意页为 `type=4` 且 `name="android_agreement"`。不得再按 `screen` 前缀判断 UI 占据。

UI 状态表 `GET /api/ui/state/table` 返回当前可用状态名及来源。`module_panel_*` 只列**当前可用**的面板 provider（插件已启用且未在停用中）；provider 声明在装配期固定，停用/启用只改变是否出现在本表：

```json
{
  "states": [
    {"name": "world", "type": 3, "source": 1, "stability": "static"},
    {"name": "module_panel_autosell", "type": 5, "source": 2, "stability": "static"},
    {"name": "ext_panel_vendor_inventory", "type": 5, "source": 3, "stability": "session"}
  ]
}
```

`stability` 为 `static`（原生/内置模块，跨构建不变）或 `session`（外部插件，仅本进程）。

> 世界操作（移动、战斗、交互、物品使用、传送）在 UI 占据时仍由服务端守卫，失败返回 `ui occupied: <状态名>`；调用方可先读取 `/api/ui/state` 判断当前 `type` 与 `name`。面板内操作、对话选择及菜单操作依各自 action 守卫执行。

### Snapshot（快速状态快照）

```json
{
  "frame": 12345,
  "screen": "world",
  "money": 72503,
  "map_id": 30, "x": 304, "y": 376,
  "leader_slot": 0,
  "party": [ { "type": 1, "type_name": "佣兵", "class_idx": 1, "class_name": "忍者",
    "level": 27, "hp": 10598, "mp": 200,
    "max_hp": 10664, "max_mp": 250, "main_stats": [96, 139, 101, 54, 38],
    "name": "凯恩" } ]
}
```

一站式聚合：UI 状态 + 玩家全局 + 队伍摘要（角色类型/职业/等级/HP MP/主属性/角色名）。**不含装备明细（party 每角色无 equipment 字段）与佣兵列表**——装备明细走 `GET /api/character/party/{slot}/equipment`，佣兵走 `GET /api/character/mercenary`。party 角色含 `class_idx`/`class_name`（职业索引/职业名注入）与 `type_name`（0 主角/1 佣兵）；不含 `party_count`（出战人数走 `GET /api/character/party/count`）。

### Dialog / panel content（旧 DialogContent 的替代）

UI 状态查询不再返回 `DialogContent` 对象；统一从 `GET /api/ui/state` 读取：

| 旧字段 | 新位置 |
|---|---|
| `type` | `name`（如 `game_popup`、`game_story`、`game_npc_dialog`、`module_dialog_*`） |
| `title` / `speaker` | `info.title`（若存在） |
| `text` | `info.content`（若存在） |
| `options` | `options: [{id,label}]`，供 `POST /api/ui/dialog/select` 选择 |
| `active` | 状态存在即活动；未知/未就绪为 `name="unknown"` |

`options` 的 `id` 是动作标识（`ok`/`cancel`/`next`/`skip`/`game_over`/`complete`/`close` 或具体选项）。

### 静态数据表

每条记录结构见 `apk/static-data/json/tables/<表名>.json`（离线样本，非运行时依赖；运行时由 raw 基线直读生成同 schema JSON），已验证主要表：
- **ITEMDATABASE**（物品，1,018 条）：记录 = `{ "hex", "u16", "text_0" }`，+0 名称 text_id
- **MONDATABASE**（怪物，553 条）：+0 名称、+0x0f~0x14 六项成长属性、+0x22 技能起点、+0x23 技能数
- **QUESTINFOBASE**（任务，507 条）：+0 u16[0] **任务链/组 ID**（非 quest_id！如 13=导入战斗链[19/20/21/22/381]、21=突破军用仓库链[61/62]）、+2 标题、+6 高字节 bit5=任务菜单隐藏（战斗/教学任务）、+12 职业需求、+14 详情、+16 接取后对话、+18 交付对话、+26/+28 奖励起止；**任务真实标识 = 记录下标（0-506），运行时 QUESTSYSTEM 槽数组 questId 即按下标索引**（2026-08-16 定案）；**主线/支线判定见 QUESTGROUPBASE**
- **QUESTREWARDBASE**（任务奖励，394 条）：+0 item_id、+2 数量、+4 职业掩码
- **MAPINFOBASE**（地图，416 条）：+0 地图 ID（text_id 3513-3928）、名称
- **CHARCLASSBASE**（职业，6 条）：+2 描述文本
- **SKILLDESCBASE**（技能，114 条）：+2 技能文本

> ⚠️ 两套地图编号：静态表 MAPINFOBASE 的 `map_id` 是 **text_id**（3513-3928）；运行时 `/api/world/map/id` 返回 **MAPINFOBASE 记录下标**（0-415，如 30=影子丛林1）。`/api/world/maps/{map_id}` 对 0-415 按下标查询，其余按 text_id 兼容。

---

## 二、character（角色与队伍）— GET/POST /api/character/*

> ⚠️ **本节为设计草案（文档先行，代码待实现）**。实现后按本节验收，本节端点与当前代码不一致属预期。

**角色实体全生命周期**：出战角色（party）状态与操控、佣兵（mercenary）管理、战斗行为（combat）、角色成长（grow）。

**命名约定**：
- POST 动作用「动词+宾语」两词组合命名（如 `set_auto_attack`、`cast_skill`）
- 静态数据中有名称的字段一律注入名称（职业名 `id_name`、角色名 `name`、装备名、属性名、技能名）
- 单值端点「请求什么，返回的主字段就是什么」，可附加名称字段（如 `id` + `id_name`）

### 2.1 出战角色 party

#### 出战角色复合

`GET /api/character/party`

**用途**：获取 3 槽出战角色完整状态（含职业名/装备名/技能名注入）。

**返回格式**：`[ <Role>, <Role>, ... ]`（Role 模型数组，空槽为 `null`）

#### 出战人数

`GET /api/character/party/count`

**用途**：获取出战人数。

**返回格式**：`{ "count": 2 }`

#### 主控角色

`GET /api/character/leader`

**用途**：获取当前主控角色（转发到 party 中正在操控的那个角色，`leader_slot` 对应出战槽）。

**返回格式**：`<Role 模型>` 或 `{"error":"not found"}`


#### 指定出战槽

`GET /api/character/party/{slot}`

**用途**：获取指定出战槽（0..2）完整状态。

**返回格式**：`<Role 模型>` 或 `{"error":"not found"}`

#### 角色类型

`GET /api/character/party/{slot}/id`

**用途**：获取指定出战槽角色类型（职业索引）。

**返回格式**：`{ "id": 1, "id_name": "忍者" }`

**注意**：返回 `id`（职业索引 0-5）+ `id_name`（职业名，CHARCLASSBASE 记录 +0x00 文本联查：0 黑暗骑士 / 1 忍者 / 2 黑魔导 / 3 祭司 / 4 暗影猎手 / 5 狂战士）。

#### 角色名

`GET /api/character/party/{slot}/name`

**用途**：获取指定出战槽角色名。

**返回格式**：`{ "name": "凯恩" }`

#### 等级

`GET /api/character/party/{slot}/level`

**用途**：获取指定出战槽等级。

**返回格式**：`{ "level": 27 }`

#### 状态聚合

`GET /api/character/party/{slot}/status`

**用途**：获取指定出战槽基本状态聚合（血量/魔力/经验/技能点/能力点）。

**返回格式**：

```json
{
  "status": {
    "hp": 10598, "max_hp": 10664,
    "mp": 200, "max_mp": 250,
    "exp": 12000, "exp_next": 15000,
    "skill_points": 6,
    "attribute_points": 78
  }
}
```

#### 战斗属性全量

`GET /api/character/party/{slot}/attributes`

**用途**：读取指定出战槽的完整属性（主属性 + attr 0..114 全量 + 每槽有效标志），数据来自 `character.attributes` 的 `snapshot({party,slot})`。

**返回格式**：

```json
{
  "attributes": {
    "role": 0,
    "present": 1,
    "main_stats": [120, 80, 95, 40, 35],
    "attrs": [60, 0, 0, 400, 300, "…共 115 项，按 id 0..114 升序…"],
    "attr_valid": [1, 1, 1, "…共 115 项，1=有效 0=无效…"]
  }
}
```

| 字段 | 说明 |
|---|---|
| `role` | 出战槽 0..2 |
| `present` | 1=当前存在可读角色；0=无角色（当前实现空槽直接返回 `attributes:null`） |
| `main_stats` | 5 项主属性：力量/敏捷/体力/智力/精力 |
| `attrs` | attr 0..114 原值（整数数组，固定升序） |
| `attr_valid` | 与 `attrs` 等长，0/1 表示该槽本次读取是否有效 |

- 空槽或 slot 越界：`{"attributes":null}`（HTTP 200）。
- 能力不可用：HTTP 503 `{"ok":false,"error":"attributes unavailable"}`。
- `attr30`（HP 上限）/`attr31`（MP 上限）由能力层直读 `C_MAX_HP`/`C_MAX_MP` 缓存，不调用 `CHAR_GetAttr`，避免 HP/MP 钳制写回。
- 旧 `/api/character/party/{slot}/stats` 已删除（`character.state` v2.0 移除 party `stats` 字段），调用方改用本端点。

#### 装备列表

`GET /api/character/party/{slot}/equipment`

**用途**：获取指定出战槽装备列表（每件含位置与名称注入）。

**返回格式**：`{ "equipment": [ <Item 对象>, null, ... ] }`（10 槽，空槽 `null`）

**装备位置映射**（每件装备含 `position` 字段。依据：CHAR_FindEquipSlot(0xe4fd0) 反汇编 + ITEMCLASSBASE 记录 +4 字节槽位表）：

| slot | position | 位置 | 物品类别（ITEMCLASSBASE 类名） |
|---|---|---|---|
| 0 | `head` | 头部 | 帽子/头盔/头环/黄金之冠 |
| 1 | `glove` | 护手 | 护手 |
| 2 | `cloak` | 斗篷 | 斗篷 |
| 3 | `armor` | 铠甲 | 布甲/皮甲/板甲 |
| 4 | `boots` | 鞋 | 鞋 |
| 5 | `weapon1` | 武器·主手 | 短剑/长剑/斧头/钝器/双手武器/水晶球/法杖/弓/弩 |
| 6 | `weapon2` | 武器·副手 | 盾牌；忍者/狂战士（职业 1/5）双持副手武器 |
| 7 | `necklace` | 项链 | 项链 |
| 8 | `ring` | 戒指 | 戒指 |
| 9 | `unused` | 未使用 | 无任何装备类映射（保留槽） |

**注意**：游戏只分配 1 个戒指槽（slot 8），无第二戒指槽；槽位由静态表驱动而非固定约定，slot 9 预留无装备可穿。

#### 指定装备槽

`GET /api/character/party/{slot}/equipment/{equip_slot}`

**用途**：获取指定出战槽指定装备（0..9）。

**返回格式**：`<Item 对象>`（含 position/name）或 `null`

#### 技能列表

`GET /api/character/party/{slot}/skills`

**用途**：获取指定出战槽技能列表。

**返回格式**：

```json
{
  "skills": [
    { "action_id": 3, "name": "血之复仇", "level": 1, "max_level": 10 },
    { "action_id": 5, "name": "致命一击", "level": 3, "max_level": 10 }
  ],
  "unlock_bitmap": 65535,
  "active_skill_id": 3
}
```

**注意**：`skill_points` 已移入 status 聚合；`name` 由 SKILLDESCBASE 联查；`max_level` 来源为技能信息表 `*(0x2f4000+0x9e0)` 记录 +0x1D → 角色 +0x2B2 打包 nibble 数组解码（CHAR_GetActMaxLevel 0xe9560），常规最高 4 级、技能书可提升至 8 级，**API 当前未输出该字段，待实现**。

#### 佣兵入队

`POST /api/character/party/include`

**用途**：把待命佣兵编入出战队伍（MERCENARYSYSTEM_IncludeParty）。

**请求格式**：`{ "mercenary_slot": 1 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 尽力返回实际变化的 party 槽差量，读面不可用时退化为 `{"ok":true}`。

**注意**：已在队→`already in party`；满员→`party full`。⚠️ 参数索引见 2.2「两套索引」说明。

#### 佣兵离队

`POST /api/character/party/exclude`

**用途**：把出战佣兵移回待命（MERCENARYSYSTEM_ExcludeParty）。

**请求格式**：`{ "mercenary_slot": 1 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 尽力返回实际变化的 party 槽差量，读面不可用时退化为 `{"ok":true}`。

**注意**：主控→`cannot exclude leader`；任务 NPC→`cannot exclude quest npc`。

#### 佣兵遣散

`POST /api/character/party/discharge`

**用途**：遣散佣兵（MERCENARYSYSTEM_Release）。

**请求格式**：`{ "mercenary_slot": 27 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 尽力返回实际变化的 party 槽差量，读面不可用时退化为 `{"ok":true}`。

**注意**：无该槽角色→`mercenary not found`；主控/任务 NPC→不可遣散。

#### 取出佣兵装备

`POST /api/character/party/withdraw`

**用途**：取出佣兵指定装备槽到背包（CHAR_UnequipItemToInven）。

**请求格式**：`{ "mercenary_slot": 0, "equip_slot": 3 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；result 返回目标佣兵装备槽清空摘要，并在 item.state 前后快照可读时附 `inventory` 槽差量（背包读面不可用时省略该字段）。

**注意**：无佣兵→`mercenary not found`；装备槽越界→`bad slot`。

### 2.2 佣兵 mercenary

#### 全部佣兵

`GET /api/character/mercenary`

**用途**：获取全部佣兵（含未上场）。

**返回格式**：`[ <Mercenary>... ]`（Mercenaries 模型数组）

#### 佣兵槽列表

`GET /api/character/mercenary/list`

**用途**：获取非空佣兵槽 id 列表。

**返回格式**：`{ "slots": [0, 1, 3] }`

#### 指定佣兵槽

`GET /api/character/mercenary/{slot}`

**用途**：获取指定佣兵槽信息。

**返回格式**：`<Mercenary 对象>` 或 `{"error":"not found"}`

#### ⚠️ 两套索引说明

`GET /mercenary*` 端点返回的 `slot` 与 `POST /party/include|exclude|discharge|withdraw` 请求中的 `mercenary_slot` **不是同一套索引**：

| 概念 | 值示例 | 来源 |
|---|---|---|
| 读端点 `slot`（槽数组索引） | 27/32/58 | 佣兵槽数组 `MERCENARYSYSTEM_pSlotList` 下标（每槽 20B 记录，G_MERC_SLOTLIST_GOT_VMA） |
| 写参数 `mercenary_slot`（角色槽 ID） | 0/1/255 | 角色对象 +0x352 字段（角色池中标记归属槽） |

**为什么会这样**：游戏内部有两套并行的佣兵管理机制——佣兵**记录**存于槽数组（管理占用/在队状态），佣兵**角色对象**在角色池中用 +0x352 字段标记归属槽。API 读端点直接暴露槽数组下标，写端点则透传角色槽 ID 参数（凯恩 +0x352=0，其余角色 +0x352=255 无效），两套编号自然对不上。

**如何改进（待实现）**：API 层统一为「槽数组索引」一套编号——写操作也接收读端点返回的 `slot`，模块内部完成 槽数组索引 ↔ +0x352 槽 ID 的映射转换后再调用底层；`mercenary_slot` 参数改名 `slot` 与读端点对齐。

### 2.3 战斗 combat

> 战斗动作统一「动词+宾语」两词命名：`set_auto_attack` / `set_skill_usage` / `switch_player` / `cast_skill` / `attack_target` / `stop_combat`。

#### 切换主控

`POST /api/character/combat/switch_player`

**用途**：切换主控角色到指定出战槽（PARTY_SetActivePlayer 0x11f584）。

**请求格式**：`{ "slot": 1 }`（目标出战槽 0/1/2）

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 尽力返回 `{"ok":true,"player":{"leader_slot":N}}`，玩家状态读面不可用时退化为 `{"ok":true}`。

**注意**：目标槽越界/不可切换→`switch failed`；主控切换后 `/api/character/leader` 返回相应角色。

#### 自动反击开关

`POST /api/character/combat/{role}/set_auto_attack`

**用途**：开关指定出战槽的**自动反击**（CHAR_SetAutoAttack 写 [ch+0x3a0] bit7-10）。

**请求格式**：`{ "on": true }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；result 为 `{"ok":true,"role":{"role":R,"auto_attack":B}}`，其中 `B` 为请求的 `on` 值。

**注意**：⚠️ 此开关只控制「**被怪物攻击后的自动反击**」——角色受击后自动还击；**不是**自动攻击附近怪物的挂机行为，角色不会主动索敌。开启后仍需先通过 `attack_target` 进入战斗。

#### 技能使用开关

`POST /api/character/combat/{role}/set_skill_usage`

**实现状态**：端点尚未实现，由开发迁移期临时插件 `core.feature` 持有占位 handler；插件不属于最终发布插件，端点实现后迁入对应领域。Kotlin 仅透传请求，不解析请求体、不投递票据。

**请求格式**：`{ "action_id": 3, "mode": "normal" }`

**返回格式**：`{"ok":false,"error":"not implemented"}`（HTTP 501；无票据）

**请求格式仅作规划文档**：`action_id` / `mode` 目前不解析；规划中的 `mode` 值为 `off` / `normal` / `high`。

**注意**：无论请求内容如何，当前固定返回 HTTP 501 `{"ok":false,"error":"not implemented"}`。

#### 释放技能

`POST /api/character/combat/{role}/cast_skill`

**用途**：指定出战槽立即释放技能（CHAR_GetEnemyTarget + CHAR_SetActionID）。

**请求格式**：`{ "action_id": 5 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；result 尽力返回 `{"ok":true,"role":{"role":R,"active_skill_id":N}}`；技能读面不可用时退化为 `{"ok":true}`。

**注意**：当前校验 = 技能链表成员资格（未学→`skill not learned`）。⚠️ 0-7 基础动作（普攻）也在技能链表中，`cast 5` = 普攻（2026-08-09 真机实测 -403 伤害）；「真技能 vs 基础动作」白名单与 MP 校验待实现（见 backlog 攻击/cast 校验条目）。无目标→`no target`。

#### 攻击目标

`POST /api/character/combat/{role}/attack_target`

**用途**：指定出战槽**进入战斗状态并对指定目标开始自动普攻**（CHAR_SetTarget + CHAR_MakeDefaultAttack）。

**请求格式**：`{ "target_slot": 5 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；仅读面确认目标和战斗状态时 result 含 `role.target_slot`/`role.combat:true`；当前读面不提供这两项，实际 result 退化为 `{"ok":true}`，表示操作已受理，不声称已确认目标终态。

**注意**：目标无效→`target not found`；缺参→`target_slot required`。此操作使角色进入战斗姿态，随后持续普攻该目标直至目标死亡/离开/`stop_combat`。

#### 停止战斗

`POST /api/character/combat/{role}/stop_combat`

**用途**：停止指定出战槽战斗（CHAR_StopCombat）。

**请求格式**：无 body

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；result 为 `{"ok":true,"role":{"role":R,"combat":false}}`。

**注意**：非战斗态调用安全（清标志幂等）。

### 2.4 角色成长 grow

> grow 下直接四个动词动作：`add_skill` / `add_stat` / `reset_skill` / `reset_stat`。

#### 技能加点

`POST /api/character/grow/add_skill`

**用途**：主角学习/升级技能（CHAR_LearnAction，消耗技能点）。

**请求格式**：`{ "action_id": 3, "level": 1 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 返回目标技能 `{action_id,level}` 与 `skill_points`；技能读面不可用或目标技能未能读回时退化为 `{"ok":true}`。

**注意**：主角专用，无 role 路径段。

#### 属性加点

`POST /api/character/grow/{role}/add_stat`

**用途**：指定出战槽分配属性点（属性+1/能力点-1，StatDivide 语义）。

**请求格式**：

```json
{ "attrs": { "strength": 1, "agility": 2 } }
```

`attrs` 为字典：字段名=主属性英文名（`strength`/`agility`/`vitality`/`intelligence`/`spirit`，对应索引 0=力量/1=敏捷/2=体力/3=智力/4=精力，**可只传部分**），值为分配数量。

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 保留 `applied` 数组，并在角色状态读写前后均可读时追加本次变化的 `role.main_stats` 与 `role.status_point`。逐点首次失败即停止，ticket `failed` 且 result 保留首次原错误体；已执行点不回滚。

**注意**：⚠️ 分配数量只能为正整数；属性名非法→HTTP 400 `bad attr`。各属性分配数量**总和不能超过剩余能力点**：HTTP 层只校验请求格式并照常返回 `ticket`，点数判定在主线程执行，票据终态 `failed`，result 为 `{"ok":false,"error":"no status point"}`，不产生任何属性变更。

#### 属性重置

`POST /api/character/grow/reset_stat`

**用途**：重置主角分配属性（CHAR_InitializeStatus：分配点归零+能力点按公式还原）。

**请求格式**：无 body

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 返回主角 `role.main_stats` 五项与 `status_point`；读面不可用时退化为 `{"ok":true}`。

**注意**：⚠️ 只能对主角使用，无 role 路径段。

#### 技能重置

`POST /api/character/grow/reset_skill`

**用途**：重置主角技能（CHAR_InitializeSkill：移除非基础技能+技能点还原）。

**请求格式**：无 body

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；终态 result 为 `{"ok":true,"skill_points":N}`（重置后仅返回剩余技能点——其余技能字段重置后均为默认值，不回传）；读面不可用时退化为 `{"ok":true}`。

**注意**：⚠️ 只能对主角使用，无 role 路径段。

### 2.5 待补齐数据（逆向/探索缺口）

> 本节罗列 character 域设计草案中**尚缺的数据**：实现上述端点前需补齐的逆向结论与代码能力。按「运行时逆向 / 静态数据资产 / 文档修正」三类组织。

#### 运行时逆向缺口

> ✅ **v0.5.1 实机 frida 验证已全部闭环**（2026-08-13 真机，证据见 `docs/archive/development/planning/backlog.md` 对应条目）。

| # | 缺口 | 状态与结论 |
|---|---|---|
| R1 | stats 属性名 22 项 | ✅ 已确认 15 项（见第二章属性映射表：新增 11 魔法抵抗/14 命中基数/15 命中率/18 物理减伤/20 副手攻击/28 等级驱动），其余 12 项 LV1 实测全 0 暂占位 |
| R2 | skill max_level 权威来源 | ✅ 技能信息表 `*(0x2f4000+0x9e0)` 记录 +0x1D int16（负=无）→ 表2 `*(0x2f3758)` +9 角色偏移 → `[ch+0x2B2]` **bit1-4**（4 位）= 最终 max_level（常规 4 / 技能书 8，实测切换） |
| R3 | set_skill_usage 单技能档位编码 | ✅ 修正：`CHAR_SetSkillUsage` 写 [ch+0x3a0] **bit0-3**（非 bit0-2）；技能链表节点 +0x07=1 恒为激活标志，**native 无单技能档位**，只有全局位域 |
| R4 | merc 两套索引映射规则 | ✅ 槽数 = **21**（data-sources 88 为 GOT 双层误读）；读=槽数组下标、写=+0x352，经 CHARSYSTEM_FindAsMercenarySlot(0xf4254) 匹配 |
| R5 | 装备槽位表运行时验证 | ✅ 实机确认：基础法杖→主手槽5、漆黑之皮甲→身体槽3，与 equipment 数组一致；槽位 = ITEMCLASSBASE+2 → 槽位表+4 |

#### 静态数据资产缺口

| # | 缺口 | 状态与结论 |
|---|---|---|
| S1 | ITEMOPTINFOBASE.json 未打包 | ✅ **已修复并复验**（v0.5.1）：`package_assets.py` INCLUDE_TABLES 加 ITEMOPTINFOBASE → 重打包 → option_names 非空（实测 `["敏捷","体力","瞬间恢复","武器格挡率"]` 等） |
| S2 | className 联查缺失 | ✅ 实现依据：CHARCLASSBASE u16[0]=职业名 text_id=class_idx×2；StaticData.kt 待实现 `className()` |
| S3 | skillName / skillMaxLevel 联查缺失 | ✅ 权威路径修正（非 SKILLDESCBASE）：技能信息表 recN↔action N，技能名 = rec+0 u16 text_id（=1220+rec），max_level = 角色 +0x2B2 bit1-4；StaticData.kt 待实现 |
| S4 | 佣兵名联查缺失 | ✅ 实现依据：MERCENARYINFOBASE +0x04=佣兵名 text_id（35752+idx）；name=null 槽成因 = 无联查函数 |

#### 文档修正项

| # | 缺口 | 状态与结论 |
|---|---|---|
| D1 | static-data.md §7.2 职业名字段错误 | ✅ 修正：+0x00=职业名（u16[0]，text_id=class_idx×2），已修 static-data.md |
| D2 | backlog L63「修复 buildOptionNames 恒空」与资产包矛盾 | ✅ 由 S1 修复消除（v0.5.1 打包 ITEMOPTINFOBASE） |
| D3 | backlog merc 两套索引条目对齐 | ✅ 槽数 21 实测确认，data-sources 88 误读已修正 |

---

## 三、world（地图与移动）— GET/POST /api/world/*

**空间实体**：当前地图感知（map）、移动操作（movement）、静态地图查询（maps，含静态瓦片矩阵）。位置感知与位置操作一体。

**命名约定**：POST 动作用「动词+宾语」两词命名（`move_to`/`walk_dir`/`stop_move`/`interact_with`）；静态数据中有名称的字段注入名称（地图名）。

### 3.1 当前地图 map

#### 地图 ID

`GET /api/world/map/id`

**用途**：获取当前地图 ID 与地图名。

**返回格式**：`{ "id": 30, "id_name": "影子丛林1" }`（`id_name` 由 MAPINFOBASE 联查，与 character `id`+`id_name` 规则一致）

#### 出口区域

`GET /api/world/map/exits`

**用途**：获取当前地图出口区域。旧全局 exits.json 注入数据源已随静态数据 raw 收口删除，本端点恒返回空出口数组（无注入时原行为即如此）；指定图的静态出口（含目标地图 id 与目标点）由 raw qmap 提供，见 §3.3 `/api/world/maps/{map_id}/exits` 与 `/api/world/map`（当前图瓦片 bit7 扫描出口坐标）。

**返回格式**：`{ "exits": [] }`

#### 场景单位

`GET /api/world/map/units`

**用途**：获取当前地图全部场景单位（队伍/NPC/怪物/装饰物，含 level/hp/mp/name）。type 0=队伍 1=怪物/NPC 2=装饰物（路障/宝箱/火把/出口等）。过滤全部在 native 层完成（type 0-2 / status≤2 / 坐标范围）。

**返回格式**：
```json
{ "units": [ { "slot": 0, "status": 1, "type": 1, "level": 27, "hp": 10598, "mp": 200,
  "x": 20, "y": 30, "name": "凯恩", "distance": 0, "nearest_distance": -1 },
  { "slot": 7, "status": 2, "type": 2, "level": 1, "hp": 792, "mp": 200,
  "x": 19, "y": 9, "name": "路障", "func_display": 120, "interactable": true, "distance": 1 }, ... ] }
```

**注意**：
- `x`/`y` 为**瓦片索引**（全 API 坐标统一瓦片；像素 = tile×16+8）。
- `distance` = 玩家到「能紧贴该对象的相邻可达格」的最短 BFS 路径长度（对象自身 tile 被单位阻挡标记恒不可达，故取上下左右 4 邻格中可达者的最小深度）；4 邻格全部不可达 → `distance=-1` 且附 `nearest_distance`（最近可达点距离）。
- type==2 装饰物额外输出 `func_display`（npc+0xa u16，NPCSYSTEM_CheckFunctionDisplay 入参）+ `interactable`（funcDisplay 非不可交互，即 CheckFunctionDisplay≠2）。可交互装饰物如路障（120）/宝箱（36）；纯装饰如火把（127）/地图出口（371）/巨石。

#### 敌人/召唤物

`GET /api/world/map/enemies`

**用途**：获取当前地图敌人/召唤物（native 独立构建，过滤 type==1，v0.5.35 起由 Java 过滤下沉 native）。

**返回格式**：`{ "units": [ ... ] }`

#### 可交互对象

`GET /api/world/map/interactives`

**用途**：获取当前地图可交互对象（native 独立构建，过滤 type==2 且 `interactable==true`，v0.5.35 起由 Java 过滤下沉 native）。

**返回格式**：`{ "units": [ ... ] }`

#### 掉落物

`GET /api/world/map/drops`

**用途**：掉落物列表。

**返回格式**：`{ "drops": [] }`

**注意**：数据源未探索，恒返回空数组（⏳ 占位，见 backlog P2 掉落物条目）。

#### 寻路距离

`GET /api/world/map/distance?tx=600&ty=400`

**用途**：玩家→目标的 BFS 距离（只计算不移动）。

**返回格式**：
```json
{ "target": { "x": 600, "y": 400 }, "start": { "x": 40, "y": 168 },
  "in_map": true, "found": true, "distance": 72, "nearest": null }
```

### 3.2 移动操作 movement

> 动作统一「动词+宾语」两词命名。`move_to`/`walk_dir` 均为**正常走路**（后台线程逐帧移动，非瞬移），到达出口区域自动切图。

#### 寻路移动

`POST /api/world/movement/move_to`

**用途**：寻路移动玩家到目标瓦片坐标（自研 BFS 导航，后台线程逐帧移动，正常走路非瞬移）。`x`/`y` 为**瓦片索引**（全 API 坐标统一瓦片；native 寻路内部以 tile 中心像素 tile×16+8 为目标）。

**请求格式**：
```json
{ "x": 600, "y": 400 }
```

**返回格式**：立即返回票据 ACK `{"ok":true,"ticket":N}`；终态 result 为 `{"ok":true,"player":{"map_id":N,"x":N,"y":N}}`，坐标是当时实际位置，不承诺已到达请求目的地。失败仍回原错误体。

**注意**：
- 目标不可达时走到最近可达点并转身面向目标（face-target）
- 单位/墙阻挡自动绕行；到达出口区域自动切图
- 剧情/切图状态（GAMESTATE_nState!=0）时操作自终止

#### 持续移动

`POST /api/world/movement/walk_dir`

**用途**：方向键持续移动（后台线程每帧 CHAR_Move，正常走路）。

**请求格式**：`{ "direction": 1 }`（0=下 1=左 2=上 3=右）

**返回格式**：立即返回票据 ACK `{"ok":true,"ticket":N}`；终态 result 为 `{"ok":true,"player":{"map_id":N,"x":N,"y":N}}`，坐标是当时实际位置，不承诺已到达请求目的地。失败仍回原错误体。

**注意**：撞墙即停；direction 越界返回 `direction 0-3 required`；持续移动到达出口区域自动切图。

#### 停止移动

`POST /api/world/movement/stop_move`

**用途**：停止所有移动（停后台线程+清路径）。

**请求格式**：无 body

**返回格式**：立即返回票据 ACK `{"ok":true,"ticket":N}`；成功 result 为原始 op JSON `{"ok":true}`，失败仍回原错误体。

#### 场景交互

`POST /api/world/movement/interact_with`

**用途**：场景交互/攻击键（复现官方 EVTSYSTEM_DoCheckAllEvent(2) 事件触发链）。

**请求格式**：无 body

**返回格式**：立即返回票据 ACK `{"ok":true,"ticket":N}`；终态 result 为 `{"ok":true,"player":{"map_id":N,"x":N,"y":N}}`，坐标是交互完成时实际位置。失败仍回原错误体。

**注意**：与 `start_interact` 等价（内部同链）。

### 3.3 静态地图 maps

> 静态数据查询域：地图信息与静态瓦片矩阵（416 图）。**瓦片数据只从静态数据获取，不再从运行时内存读取**；原运行时端点 `/api/world/map/tile`（单格瓦片）与 `/api/world/map/tiles`（矩阵）已移除。
>
> Phase 2B 起本节四条路由由 Kotlin 从已准备 raw（qmap/MAPINFOBASE）直接生成响应：
> 帧准备未完成返回 503 `static data not ready`；未知 map id 返回 404（旧全局
> `maps/tiles.json`/`maps/exits.json` 不再生成）。路径、方法和响应 schema 不变；
> native `static.data` 消费方（world_teleport 等）经 static_raw root 读取同一 raw。

#### 地图列表

`GET /api/world/maps/list`

**用途**：获取地图列表（id+名称）。

**返回格式**：`{ "maps": [ { "map_id": 3513, "name": "黑暗骑士团营地" }, ... ] }`

#### 指定地图

`GET /api/world/maps/{map_id}`

**用途**：获取指定地图静态信息。

**返回格式**：
```json
{ "map_id": 30, "text_id": 3513, "name": "影子丛林1", "raw": { "u16": [...], "text_0": "..." } }
```

**注意**：0-415 按下标查询（text_id 为对应 text_id）；其他值按 text_id 反向匹配（兼容旧语义）。

#### 地图瓦片矩阵

`GET /api/world/maps/{map_id}/tiles`

**用途**：获取指定地图完整瓦片矩阵（寻路/切图判定用），数据源为已准备 raw qmap。

**返回格式**：
```json
{ "map_id": 30, "src": "static", "width": 64, "height": 64, "size": 64,
  "encoding": "array", "tiles": [ [0, 64, 0, ...64 列...], ...64 行 ] }
```

**注意**：
- `tiles` 为**双层数组**（64×64），每个元素为 1 字节瓦片值（0-255），已解码：
  - **bit6 (0x40)**：阻挡（不可通行）
  - **bit7 (0x80)**：出口（切图区域）
  - 其余 bit：瓦片类型（`byte1 >> 4`）
- `width`/`height` 为该地图实际有效尺寸（有效区域外的瓦片值为 0）
- 瓦片数据只从静态数据获取，地图未知时 404、raw 未准备时 503（Phase 2B 起不再返回 `{"error":"no tiles"}`）；由原 `/api/world/map/tiles` 移入本端点（v0.5.24 起由 base64 改为双层数组）

#### 地图出口

`GET /api/world/maps/{map_id}/exits`

**用途**：获取指定地图全部出口区域（**静态数据源**：raw qmap 出口表；旧全局 exits.json 的 387 图/3077 出口与其同源）。

**返回格式**：
```json
{ "map_id": 30, "src": "static", "exits": [ { "x": 24, "y": 19, "targetMapId": 30, "targetX": 2, "targetY": 10 }, ... ] }
```

**字段**：`x`/`y` = 出口瓦片坐标（全 API 坐标统一瓦片；像素 = tile×16+8）；`targetMapId` = 目标地图 id（MAPINFOBASE 记录下标）；`targetX`/`targetY` = 目标点瓦片坐标。

**注意**：出口条目 6 字节逆向完成（2026-08-16）：byte5=目标地图 ID、byte2-3=目标点坐标；当前地图出口坐标见 §3.1 `/api/world/map`（瓦片 bit7 扫描，不含目标图信息）。
---

## 四、item（物品与背包）— GET/POST /api/item/*

**物品实体全生命周期**：背包读写（inventory）、商店交易（shop）。物品从获得到消耗/处置全在一个组；穿脱装备/镶嵌宝石属于物品操作，保留在本域。

**命名约定**：POST 动作用「动词+宾语」两词命名（`use_item`/`discard_item`/`sell_item`/`equip_item`/`put_jewel`/`buy_item` 等）；静态数据中有名称的字段一律注入名称（物品名、词缀名经 `bonus[].name`）。

### 4.1 背包读 inventory

> **三空间编号**：
>
> | 空间 | `space` | 空间内 `bag` 索引 | 来源 |
> |---|---:|---|---|
> | 原版 | 0 | 0..5 | 索引固定；袋 5 为任务袋，只可作为读取来源，不得作为移动源或目标 |
> | 改版（C18 追加袋） | 1 | 0..c−1 | 动态探测；原生袋号为 `6 + bag` |
> | 扩展 | 2 | 0..e−1 | 注册袋源 |
>
> 各空间内的 `bag` 索引均从 0 开始。扁平袋号按「原版 → 改版 → 注册源」连接；注册源之间的顺序不保证。扁平袋号仅为便利入口，不可持久化、用作跨请求稳定标识或排序键；排序与游标使用 `(space, bag, slot)`。

> 本节 5 条 GET 的 route owner 为 `core.inventory`（逻辑帧快照读面）；§4.2 写端点 owner 为 `core.item`。

#### 背包复合

`GET /api/item/inventory?space=&bag=&cursor=&limit=`

**用途**：按空间、袋筛选并分页获取袋元数据与物品列表，物品含名称注入。

**返回格式**：

```text
{"bags":[{space,bag,capacity,occupied_slots}],"items":[{space,bag,slot,<item fields>}],"next_cursor":"S:B:K"|null,"has_more":bool}
```

`bags` 返回快照中的袋元数据；`items` 按游标分页。查询参数 `space`、`bag`、`cursor`、`limit` 均可选；指定 `space` 时 `bag` 是该空间内索引，未指定 `space` 时 `bag` 是扁平袋号；只指定 `space` 时筛选该空间。扁平袋号或空间内袋索引无法解析时返回 HTTP 404 `bag not found`。

#### 金币

`GET /api/item/inventory/money`

**用途**：获取当前金币。

**返回格式**：`{ "money": 72503 }`

#### 全部物品展平

`GET /api/item/inventory/items?space=&bag=&cursor=&limit=`

**用途**：按空间、袋筛选并分页获取物品展平列表。

**返回格式**：`{"items":[{space,bag,slot,<item fields>}],"next_cursor":"S:B:K"|null,"has_more":bool}`（不含 `bags`）

**分页规则（以上两条列表端点）**：`limit` 默认 100、最大 500，限制每页物品数；无效值返回 HTTP 400 `bad limit`。游标格式为 `<space>:<bag>:<slot>`，无效游标返回 HTTP 400 `bad cursor`。物品按 `(space,bag,slot)` 排序，`next_cursor` 指向当前页最后一件物品；没有后续页时为 `null`。不返回总数；分页期间袋发生变化时，后续页可能跳过或重复物品。

#### 袋信息

`GET /api/item/inventory/bag/{bag}/info?space=`

**用途**：获取指定袋的容量与占用数。指定 `space` 时 `{bag}` 是空间内索引；省略时 `{bag}` 是扁平袋号；无效袋返回 HTTP 404 `bag not found`。

**返回格式**：`{"space":S,"bag":B,"capacity":C,"occupied_slots":N}`

#### 袋内指定槽

`GET /api/item/inventory/bag/{bag}/{slot}?space=`

**用途**：获取指定袋内指定槽物品（**按 `slot` 字段匹配，不跳过空格**）。`{bag}` 按袋信息端点的规则解析；无效袋返回 HTTP 404 `bag not found`，越界槽返回 HTTP 404 `slot not found`。

**返回格式**：`<Item 对象>`（含 `space`、`bag`、`slot` 和既有 Item 字段）或 `null`（有效范围内的空槽）

**注意**：按实际格号（物品的 `slot` 字段）匹配，不做数组下标偏移——native 输出跳过空格后数组下标 ≠ 实际格号，查询以 `slot` 为准。

### 4.2 背包操作 inventory

> 写操作统一「动词+宾语」两词命名。涉及背包位置的请求可带 `space`，省略时 `bag` 按扁平袋号解析；移动请求的目标可带 `to_space`，省略时 `to_bag` 按扁平袋号解析。提供 `space` / `to_space` 时，对应的 `bag` / `to_bag` 为该空间内索引。

**数字字段错误**：body 数字字段缺失时返回该端点原有的 `... required` 错误；字段存在但不是有效 int32 整数（包括小数、指数、前导 `+`、超 int32 或超长数字）时返回 HTTP 400 `{"ok":false,"error":"bad value for <field>"}`。整包 JSON 语法非法或 body 不是对象时仍返回 `bad request`。适用于本节中的 `bag`、`space`、`slot`、`count`、`to_bag`、`to_space`、`to_slot`、`category`、`equip_slot`，以及 OP add 的 `socket`/`enhanceRemaining`/`rarity` 和 OP money 的 `money`。

空间 1 中对应原生袋号（`6 + bag`）已被扩展 provider 认领时，写入返回 HTTP 409 `{"ok":false,"error":"c18 bag write requires host arbitration"}`。成功结果中 `slots[]` / `inventory[]` 的槽条目以 `space` 为首字段，后续为 `bag`、`slot`、`item`；`gained[]` 条目也以 `space` 为首字段，后续为 `bag`、`slot`、`category`、`count`。

#### 使用物品

`POST /api/item/inventory/use_item`

**用途**：使用指定背包物品。按物品类别分派四条路径：骰子（STATUSDICE 掷骰）/ 解封（ReleaseSealed）/ 开箱（OpenItemBox）/ 常规物品（CHAR_UseItemEx 效果链：药水回血、卷轴、技能书、佣兵卡等，内部成功时自动消耗）。

**请求格式**：`{ "bag": 0, "slot": 3 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；result 含实际变化槽的 `slots`，有获得物品时另含 `gained`（位置条目均带 `space`），且只有当前主控 HP/MP 发生变化时才附对应 `player` 字段。

**注意**：骰子→掷骰预览返回 `base/pending/delta`（不应用，由 `accept_dice`/`reject_dice` 处理）；非消耗品→`item not usable`；常规物品冷却中/状态不符→`on cooldown`（不消耗）。

#### 接受掷骰

`POST /api/item/inventory/accept_dice`

**用途**：接受未确认的掷骰结果（应用 pending 到基础属性）。

**请求格式**：无 body

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；result 保留 `base`、`applied`、`delta`，并以 `player.main_stats` 返回实际变化属性 `{attr,value}` 列表及更新后的 `status_point`。

**注意**：无未确认结果→`no dice result pending`。

#### 拒绝掷骰

`POST /api/item/inventory/reject_dice`

**用途**：拒绝掷骰结果（仅清 flag，骰子不退回）。

**请求格式**：无 body

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原始 op JSON 经 §7.9 回取，不附 state。

**注意**：无未确认结果→`no dice result pending`。

#### 丢弃物品

`POST /api/item/inventory/discard_item`

**用途**：丢弃指定背包物品。

**请求格式**：`{ "bag": 0, "slot": 5 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；result 为 `{"ok":true,"slots":[{"space":S,"bag":B,"slot":K,"item":null},…]}`，列出源槽与其他实际变化槽。

**注意**：按槽位清空判定成功。

#### 移动/整理物品

`POST /api/item/inventory/move_item`

**用途**：在背包空间之间移动物品或堆叠合并；源、目标通过 `space` / `to_space` 与对应袋索引确定，省略空间时使用扁平袋号。

**请求格式**：`{ "bag": 0, "slot": 3, "count": 1, "to_bag": 0, "to_slot": 4 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；成功 result 为 `{"ok":true,"slots":[{"space":S,"bag":B,"slot":K,"item":<Item|null>},…]}`，列出源/目标槽及其他实际变化槽，重复槽去重；失败返回对应错误。

**注意**：
- 源空槽→`slot empty`；count≤0→参数错；同槽→`same slot`；目标越界→`bad target`。
- 任务袋 `(space=0, bag=5)` 不得作为移动源或目标，返回 `task bag excluded`。

#### 出售物品

`POST /api/item/inventory/sell_item`

**用途**：出售指定背包物品（价格=ITEM_GetSellPrice × 详情出售倍率）。

**请求格式**：`{ "bag": 0, "slot": 5 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；成功 result 为 `{"ok":true,"price":N,"slots":[…],"money":N}`，包含变化槽差量和更新后的金币，不含完整 Inventory。

**注意**：空槽→`slot empty`；任务袋 `(space=0, bag=5)` 拒绝；倍率按游戏变体：original/unknown/fantasy 0%、overhaul/monster 70%、c18 85%。原价（100%）仅用于商店手动出售，不用于本 API。

#### 穿装备

`POST /api/item/inventory/{role}/equip_item`

**用途**：指定出战槽穿上装备（背包位置或类别；装备操作为物品操作，保留在本域）。

**请求格式**（二选一）：
```json
{ "bag": 0, "slot": 3 }
```
或
```json
{ "category": 512 }
```

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；成功 result 为 `{"ok":true,"equipment":{"role":R,"slot":E,"item":<Item|null>},"inventory":[…]}`；category 未找到时 ticket 为 `failed`，result 为 `{"ok":false,"error":"item not found"}`。

**注意**：目标槽占用自动替换（先卸后穿）；不可装备（等级/职业/类型不符）按 CHAR_CanEquipItem 校验失败。

#### 脱装备

`POST /api/item/inventory/{role}/unequip_item`

**用途**：指定出战槽脱下装备。

**请求格式**：`{ "slot": 2 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；成功 result 为 `{"ok":true,"equipment":{"role":R,"slot":E,"item":null},"inventory":[…]}`，背包数组只列实际变化槽。

**注意**：空槽返回 `unequip failed`。

#### 镶嵌宝石

`POST /api/item/inventory/{role}/put_jewel`

**用途**：把背包宝石镶嵌到指定装备槽（ITEMSYSTEM_PutJewel）。

**请求格式**：`{ "bag": 0, "slot": 3, "equip_slot": 3 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；成功 result 含目标 `equipment` 对象及背包 `inventory` 槽差量，不附完整 Party。

**注意**：无孔→`no socket`；非宝石→`not jewel`；空装备槽→`equip slot empty`；**镶嵌后自动消耗背包宝石（防刷）**。

#### 强化装备

`POST /api/item/inventory/{role}/enchant`

**用途**：用背包中的强化卷轴强化指定装备槽（v0.5.12，复现 UIEquip_ApplyStuff 成功分支：ITEMSYSTEM_EnchantItem 0x10b330 + 成功消耗 INVEN_ConsumeItem 0x1047bc）。

**请求格式**：`{ "bag": 0, "slot": 3, "equip_slot": 5 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；成功 result 只含目标 `equipment` 对象，不附完整 Party 或 Inventory。

**注意**：装备槽空→`equip slot empty`；背包物品非强化卷轴→`not enchant scroll`（IsEnchantScroll 0x10b2f0：武器卷轴 16-20/946、防具卷轴 21-25/947）；不可强化装备→`cannot enchant`（ITEMCLASSBASE bit1/bit2）；失败→`enchant failed`；成功写回 +0x1A bit6-10 新等级且消耗卷轴 1 张（防刷）。

### 4.3 商店 shop

#### 商店商品列表

`GET /api/item/shop/items`

**用途**：获取当前商店商品列表。

**返回格式**：`{ "items": [ { "slot": 0, "category": 5, "count": 1, "price": 15, "name": "恢复药水" }, ... ] }`

**注意**：price = ITEM_GetBuyPrice。

#### 购买商品

`POST /api/item/shop/buy_item`

**用途**：购买当前商店指定商品（绕过 cursor：DEALSYSTEM 表定位 + ITEM_GetBuyPrice + INVEN_SaveItem + MinusMoney）。

**请求格式**：`{ "slot": 0 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；成功 result 形状为 `{"ok":true,"price":N,"money":N,"slots":[…]}`，不附完整 Inventory。

**注意**：金币不足→`not enough money`；无商品→`item not found`。
---

## 五、quest（任务）— GET/POST /api/quest/*

**任务链路**：接受→进度→交付→放弃。静态数据（QUESTINFOBASE）提供任务文本，动态数据（QUESTSYSTEM）提供接受/进度/完成状态。

#### 任务复合

`GET /api/quest`

**用途**：获取任务信息复合（active/details/completed）。

**返回格式**：`{ "active": [ ... ], "details": [ ... ], "completed": [] }`（active/details/completed 结构见下）

#### 已接任务（active）

`GET /api/quest/active`

**用途**：获取**所有已接任务**（含进度与主线/支线判定）。v0.5.37 起数据源为 QUESTS.json 解析产物（文本已去色）；**v0.5.38 起默认排除游戏面板不显示的任务**（QUESTS.json `hidden=true`，战斗/教学类，与游戏任务面板可见性一致）。

**返回格式**：
```json
{
  "quests": [
    { "slot": 3, "quest_id": 6, "state": 2, "id_name": "去找费罗赛普妮", "name": "去找费罗赛普妮",
      "group_id": 4, "detail": "……", "is_mainline": true, "is_side": false },
    { "slot": 4, "quest_id": 181, "state": 1, "id_name": "弱化的原因", "name": "弱化的原因",
      "group_id": 196, "detail": "黑魔法师卡茵委托你去消灭5只刀针蚊子。……", "is_mainline": false, "is_side": true }
  ]
}
```

**字段说明**：
- `quest_id`：QUESTINFOBASE 记录下标（运行时索引）
- `deliverable`：**可交付判定（v0.5.40）**——`G_NPC_QUEST_STATE[quest_id]==2`（可完成/可交付）为 true，否则 false（0 未接/1 进行/3 已完成均 false，实时读取）；原 `state` 字段 v0.5.40 起不再暴露
- `group_id`：任务组 ID（QUESTGROUPBASE 下标）；`name`/`detail`：任务名/详情（去色文本）
- `is_mainline`：**主线判定（✅ 2026-08-16 定案）** = 任务组 QUESTGROUPBASE 记录 +2 字节 bit0（1=主线，面板显示 main 标识）；`is_side` = 非主线（含支线/重复任务）
- **过滤规则（v0.5.38）**：`hidden=true`（QUESTS.json，= QUESTINFOBASE u16[6] 高字节 bit5，游戏任务面板跳过显示）的任务从结果中剔除
- ⏳ `progress.detail` 进度详情字段**待逆向**（见 backlog Q2）

#### 已接受任务详情（details）

`GET /api/quest/details`（v0.5.41 起，原 `/api/quest/list` 已弃用）

**用途**：获取已接受任务**全量静态字段 + 可交付判定**（QUESTSYSTEM 槽数组 + G_NPC_QUEST_STATE + QUESTS.json 解析产物，v0.5.39 起；v0.5.40 起以 `deliverable` 替代 `state`）。与 `active` 对照：active=面板可见+精简字段，details=全部已接受+完整静态数据。

**返回格式**：`{ "quests": [ { "slot", "quest_id", "deliverable", "group_id", "group_name", "name", "detail", "accepted_dialog", "delivered_dialog", "class_req", "reward_hint", "rewards", "is_mainline", "is_side", "hidden" }, ... ] }`

**字段说明**：
- `deliverable`：**可交付判定**（`G_NPC_QUEST_STATE[quest_id]==2` 为 true，实时读取；v0.5.40 起不再暴露原始 state）
- `group_name`：任务链标题（面板实际显示名，游戏面板按组显示）
- `accepted_dialog`：**接取后对话**（原「进度」text_16）；`delivered_dialog`：**交付对话**（原「完成」text_18）——2026-08-16 定案命名
- `rewards`：奖励数组 `[{item_id, item_name, quantity, class_mask}]`（仅含静态奖励，支线/重复任务奖励多来自事件/其他机制，见 quest.md §2.2）
- `hidden`：任务菜单隐藏标志（u16[6] 高字节 bit5，战斗/教学任务不显示在面板）

**注意**：`quest_id` 为 QUESTINFOBASE **记录下标**（0-506，2026-08-16 定案）；⚠️ 勿与静态表 u16[0] 字段（任务链 ID）混淆——P0 误报即源于此（见 quest.md §2.1/§2.2）；`/api/quest/details` 优先于 `/api/quest/{id}` 匹配。

#### 任务详情（静态）

`GET /api/quest/{id}`

**用途**：获取指定任务**静态数据**（QUESTS.json 解析产物）。只提供可能的静态数据，不提供动态完成状态/进度（动态见 active）。

**返回格式**：
```json
{ "quest_id": 181, "group_id": 196, "group_name": "弱化的原因", "name": "弱化的原因", "detail": "……",
  "accepted_dialog": "……", "delivered_dialog": "……", "rewards": [...], "is_mainline": false, "is_side": true }
```

**注意**：⏳ 当前为 NOT_FOUND 占位（未接线，见 backlog）；数据源已就绪（QUESTS.json）。

#### 已完成任务

`GET /api/quest/completed`

**用途**：获取**所有已完成**任务列表（状态表 state==3 过滤 + QUESTS.json 字段注入，v0.5.37 起）。

**返回格式**：`{ "quests": [ { "quest_id": 181, "name": "弱化的原因", "group_id": 196, "detail": "……", "is_mainline": false, "is_side": true }, ... ] }`

#### 放弃任务

`POST /api/quest/quit_quest`

**用途**：放弃指定任务（QUESTSYSTEM_Find + RemoveSlot）。阶段 5 批 5-3 起为 owner（`quest`）命令，游戏写在主线程执行。

**请求格式**：`{ "quest_id": 381 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原结果经 `GET /api/system/tickets/{id}` 回取：成功时 `result` 为 `{"ok":true,"state":<Player 模型>}`，失败时 `result` 为 `{"ok":false,"error":...}` 且票据 `state=failed`。

**注意**：缺/负 `quest_id` → 400 `questId required`（校验在投递前）；无任务→ `quest not found`（在票据 `result` 中）。该路由此前被 `/api/quest/{id}` 通配遮蔽而恒返回 405，本批一并修复（校验通过即投递）。
---

## 六、ui（界面与对话）— GET/POST /api/ui/*

**界面交互**：通过统一状态快照读取当前顶层 UI；状态由 `type`、`name`、`source` 识别，`info` 提供可选文本，`options` 提供当前动作。状态表可用于枚举可用状态名。五个 POST action 保持既有路径、参数与响应/票据契约。

### 6.1 统一状态查询

#### 当前状态

`GET /api/ui/state`

**用途**：获取当前唯一的顶层 UI 状态。

**返回格式**：`{name,type,source,info,options}`（完整字段和类型说明见 [UI State 模型](#ui-state统一界面状态)）。`info` 仅包含 `title`、`content`；`options` 为 `[{id,label}]`。

#### 可用状态表

`GET /api/ui/state/table`

**用途**：枚举当前可用状态名及其类型、来源和稳定性；未安装的插件状态不出现。

**返回格式**：`{"states":[{"name":"world","type":3,"source":1,"stability":"static"}]}`。

### 6.2 对话与弹窗 action

`type=4` 的 dialog 状态通过 `/api/ui/state` 返回；具体状态由 `name` 标识，标题/正文（若存在）位于 `info.title` / `info.content`，可执行动作由 `options` 给出。

**支持类型**（options 随状态给出；✅ v0.5.6 实机验证，面板态已纳入）：

| `name` | 场景 | options 示例 |
|---|---|---|
| `game_popup` | 普通原生弹窗 | `[ok 确认, cancel 取消]` |
| `android_agreement` | Android 同意页（主菜单前，Java 层） | `[ok 同意]` |
| `game_story` | 剧情对话 | `[next 下一句, skip 跳过]` |
| `game_npc_dialog` | 商人/村民对话 | NPC 选项与 `close`（具体动作由状态提供） |
| `game_npc_quest` | NPC 任务完成面板 | `[complete 完成任务, close 关闭]` |
| `game_wipeout` | 死亡面板 | `[game_over 游戏结束]`（`revive`/`special_revive` 走网络链，离线无作用，不再提供） |
| `game_choice` / `game_input_count` | 事件选择 / 数量输入 | 由当前状态提供 |
| `panel_*` / `main_menu_*` | 原生面板或主菜单面板 | 面板动作由状态提供，例如 `close`、存档槽面板的 `save` |
| `module_dialog_*` / `ext_dialog_*` | 模块或外部插件对话 | 由对应状态提供 |

**注意**：动作 id 以 `/api/ui/state` 当前响应的 `options` 为准；面板态关闭走对应的 `/api/ui/close_panel` 官方流程。

#### 选择选项

`POST /api/ui/dialog/select`

**用途**：从 `GET /api/ui/state` 返回的 `options` 中选择一项（**唯一选择端点**，替代确认/取消/按钮/选项选择全部逻辑）。

**请求格式**：`{ "action": "close" }`（`action` 取 `/api/ui/state` 当前 `options` 中的一项 id；`index` 可选，NPC 对话选项用 `{"index":n}`）

**返回格式**：`{"ok":true}` 或 `{"ok":false,"error":<原因>}`

**支持动作**（✅ v0.5.6 实机验证）：
- Agreement（Java 层同意页，主菜单前；状态名 `android_agreement`）：`ok`（同意——反射走 SDK 自身的放行分支关闭同意页且**不结束游戏**，返回 `{"ok":true,"result":"close_dispatched"}`；关闭异步生效，随后轮询 `GET /api/ui/state` 直到 `name="main_menu"`；同意页开场动画期间模块在主线程等待就绪后自动关闭（最多约 3s），调用方在页面刚可见时立刻调用也能一次成功；仅当同意页结构不可用时返回 `{"ok":false,"error":"agreement window unavailable"}`）；其他动作→`no such option in agreement`
- `game_popup`：`ok`/`cancel`（UIPopupMsg 官方按钮）
- `game_story`：`next`（下一句）/`skip`（跳过）
- `game_npc_dialog`：NPC 选项（`index`）/线性对话（`next`）/`close`（关闭对话框，v0.6.6）
- `game_npc_quest`：`complete`（完成任务）/`close`（关闭）
- `game_wipeout`：`game_over`（仅此一项；`revive`/`special_revive` 走网络链，离线无作用，已移除）
- panel 状态：`close`（关闭面板，panel/close 官方流程3）；`panel_save_slot` 另接受 `save`（存档落盘）

**注意**：`action` 必须匹配当前状态的 options（不匹配→`no such option in <type>`）；无对话→`no dialog`；当前状态为 `name="android_agreement"` 时走 Agreement 分支，不进入 native 检测。

#### 开始交互

`POST /api/ui/start_interact`

**用途**：复现官方触摸交互链（v0.5.31）：PLAYER_DoCheckNearNPC 设 NearNPC（空时 type==2 装饰物 fallback 扫描）→ 读 npc+0xa funcDisplay → NPCSYSTEM_CheckFunctionDisplay（>1 报不可交互）→ UINpc_InitNPC → 分支：普通功能（返回值 0）弹 npc 对话框 / 任务交付接取（返回值 1）直接执行。

**请求格式**：无 body

**返回格式**：
- 弹 UI 对象（普通 NPC/商店等）：`{"ok":true,"result":"dialog_shown"}`
- 直接执行对象（路障/宝箱等）：`{"ok":true,"result":"task_executed"}`
- 不可交互对象（火把/出口等纯装饰）：`{"ok":false,"error":"not interactable"}`

**注意**：无 NPC 附近→`no npc nearby`；切图触发的剧情对话无需 interact（自动激活）。路障类「直接执行」对象交互后立即打开 npc_quest 面板（无需再 select index=0）；宝箱类单步直接开箱。

### 6.3 界面操作

#### 回到主菜单

`POST /api/ui/go_main_menu`

**用途**：从世界回到主菜单（GAMESTATE_SetState(4) 正规状态切换）。

**请求格式**：无 body

**返回格式**：`{"ok":true,"ticket":N}`（owner 命令 + 票据契约，ADR 0001 第 4 批；owner 为 `core.ui_state`，路径与 POST 方法不变）

**结果回取**：经 `GET /api/system/tickets/{id}` 的 `result` 取原响应 `{"ok":true,"state":<Player 模型>}`（失败时为原错误体，如 `not in game`）。

**注意**：非 world→票据结果 `not in game`。**UI 守卫（2026-09-14）**：栈顶是面板时模块先走官方 Pop 关闭并等栈清空再切换；栈顶是非面板弹窗（对话/剧情/数量输入等脚本态）→ `ui occupied: close current dialog first`（fail-closed，不由模块代关）；面板关闭未完成→`panel close pending`。带面板直接切换会触发游戏 `ControlItem_Draw(NULL)` 崩溃，故必须走守卫。命令在主线程逻辑帧内联执行切换（不得改用会跨帧同步等待的 `transition_run`，否则自阻塞超时）。

#### 打开面板

`POST /api/ui/open_panel`

**用途**：打开指定面板（UI_SetPopupProcessInfo(1,id) 官方流程1 Push）。

**请求格式**：`{ "panel": "inventory" }`（v0.5.42 起兼容裸名与 `panel_` 前缀，如 `"panel_inventory"`，与统一状态 `name` 对称）

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原结果经 `GET /api/system/tickets/{id}` 的 `result` 回取，成功为 `{"ok":true,"state":<action state>}`，失败为原 op 错误体。

**注意**：面板白名单（character_info/choice/inventory/mercenary/quests/settings/skills/wipeout/world_map）真机验证；需游戏内上下文的面板→`panel requires in-game context`。

#### 关闭面板

`POST /api/ui/close_panel`

**用途**：关闭当前面板（UI_SetPopupProcessInfo(3,0) 官方流程3 Pop）。

**请求格式**：无 body

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原结果经 `GET /api/system/tickets/{id}` 的 `result` 回取，成功为 `{"ok":true,"state":<action state>}`，失败为原 op 错误体。
---

## 七、system（系统与会话）— GET/POST /api/system/*

**会话/进程级能力**：游戏整体快照、事件流通知、存档（会话持久化）、静态知识库查询（tables，含 text/story-events）、帮助文档。与具体游戏系统解耦；服务健康检查为顶层 `/api/health`。

### 7.0 服务健康 health（顶层）

`GET /api/health`

**用途**：模块服务存活检查。v0.5.8 起只返回 `ok`，其余属性收编入 `/api/system/info`；P1 诊断加法扩展 `ready` 与 `variant`。

**返回格式**：

```json
{
  "ok": true,
  "ready": true,
  "variant": { "series": "monster", "version": "v27", "known": true, "capabilities": 3 }
}
```

**字段说明**：

- `ok`：服务存活，恒为 `true`（原有字段，语义不变）。
- `ready`：native 侧 `NativeBridge.ready`。该端点经 `ControllerGuard` 校验后就绪才返回 200，因此成功响应中恒为 `true`，属诚实上报。
- `variant`：当前 libgame.so 的变体查表结果（`{"series","version","known","capabilities"}`）。
  - `series`：`unknown` / `original` / `overhaul` / `monster` / `c18` / `fantasy`。
  - `version`：变体表内静态版本标签，可能为空串 `""`。
  - `known`：是否命中变体表。
  - `capabilities`：能力位十进制整数（bit0 隐藏段、bit1 WH4JRN01 仓库容器、bit2 内嵌 WH96v002 仓库段）。
  - 未命中变体表时为 `{"series":"unknown","version":"","known":false,"capabilities":0}`；native 未就绪时 `variant` 为 `null`（此时端点由 `ControllerGuard` 返回 503）。

> **注意**：version/game/base 等属性在 `/api/system/info` 提供（见下）；`version` 跟随构建版本（BuildConfig.VERSION_NAME）。

### 7.1 游戏整体 game

#### 游戏复合

`GET /api/system/game`

**用途**：获取游戏整体信息（snapshot+info）。

**返回格式**：`{ "snapshot": <Snapshot 模型>, "info": <info 对象> }`

#### 全量快照

`GET /api/system/snapshot`

**用途**：获取局内全量快照（含 name 注入）。

**返回格式**：`<Snapshot 模型>`

#### 帧计数

`GET /api/system/game_frame`（v0.5.42 起，原 `/api/system/game/frame` 已迁移）

**用途**：获取游戏帧计数（每帧 +1）。

**返回格式**：`{ "frame": 12345 }`

**注意**：源 [0x2f5648] GOT 槽 u64。

#### 软件信息

`GET /api/system/info`（v0.5.42 起，原 `/api/system/game/info` 已迁移）

**用途**：获取模块/软件信息。

**返回格式**：
```json
{ "version": "0.5.8", "game": "world", "package_name": "com.com2us.inotia4...", "base": 532410707968,
  "save_slots": [{ "slot": 0, "exists": true, "hero_level": 1, "hero_index": 0 }, ...],
  "current_save_slot": 0 }
```

**注意**：`version` 跟随构建版本（BuildConfig.VERSION_NAME）；`game` 为当前 UI 状态（loading/main_menu/world/story）；`save_slots` 为各槽存在性+英雄等级；`current_save_slot`（Int）当前加载存档槽（未加载 -1）。

### 7.2 事件流 events

`GET /api/system/events`

**用途**：轮询获取游戏事件（差异检测，零 hook）。

**返回格式**：
```json
{ "events": [
  { "type": "money", "old": 100, "new": 150 },
  { "type": "hp", "role": 0, "old": 10598, "new": 8000 },
  { "type": "level_up", "role": 1, "old": 10, "new": 11 },
  { "type": "inventory", "old": 13, "new": 12 }
] }
```

**注意**：事件类型 `money`/`hp`/`mp`/`exp`/`level_up`/`move`/`inventory`；需周期性轮询（500ms-1s）；首次调用仅建立基线返回空列表。

### 7.3 存档 save

#### 手动存档

`POST /api/system/save`

**用途**：手动保存当前游戏（SAVE_Save 无参静默保存：SV 校验→全量序列化）。

**请求格式**：无 body

**返回格式**：立即返回票据 ACK `{"ok":true,"ticket":N}`；终态 result 为 `{"ok":true,"slot":S,"sidecar":"ensured"}`。

**注意**：非 world→`not in game`。

#### 进入存档槽

`POST /api/system/enter_slot`

**用途**：直接进入指定存档槽（复现 SaveSlot_SlotButtonExe 链；进入/读档合一）。

**请求格式**：`{ "slot": 0 }`（0/1/2）

**返回格式**：立即返回票据 ACK `{"ok":true,"ticket":N}`；进入及世界态提交完成后 result 为 `{"ok":true,"slot":S,"entered":true}`。延迟结算期间票据仍为 pending。

**注意**：非 world 才可调（world 中→`already in game`）；原生 `UIPopupMsg` 弹窗存在时返回 `ui occupied: dialog_popup`，Android 同意页（screen=`agreement`）存在时返回 `ui occupied: agreement`，需先 `dialog/select {"action":"ok"}` 关闭同意页或处理弹窗；进档流程期间（调用后 15s 宽限）同意页启动会被模块拦截，不会打断读档；UI 状态检测失败时 fail-closed 返回 `ui state unavailable`；slot 越界→`bad slot`；空槽、损坏或不兼容存档会在进入前由内部完整性门禁拦截，返回结构化错误，不触发原版进档崩溃路径。当前没有独立的存档预检 HTTP API。

#### 创建新存档

`POST /api/system/create_slot`

**用途**：创建新角色存档并自动进初始营地（复现 SaveSlot_GoToNewGame + SelectCharacter_ButtonStartExe 链）。

**请求格式**：`{ "slot": 1, "class_idx": 2 }`（slot 0/1/2；class_idx 0-5）

**返回格式**：立即返回票据 ACK `{"ok":true,"ticket":N}`；新档创建及世界态提交完成后 result 为 `{"ok":true,"slot":S,"created":true}`。延迟结算期间票据仍为 pending。

**注意**：创建后自动进初始营地（map_id=0）+ 剧情对话激活（dialog type=story，可 skip）；职业映射 0=黑暗骑士 1=忍者 2=黑魔导法师 3=祭司 4=暗影射手 5=狂战士；新档未保存前槽区 exists=false；与 enter_slot 相同的同意页/弹窗门禁（`ui occupied: agreement` / `ui occupied: dialog_popup` / `ui state unavailable`）及 15s 进档宽限拦截；损坏槽可直接 create_slot 重建覆盖（2026-08-28 save1 实测）。

#### 存档备份（导出 / 列表 / 导入 / 删除）

> 存档管理器：把「原版 `save{slot}.dat` 解密明文 + 模块 sidecar」打包为自包含 `.qol.bak` 备份（旧 `.qol_save` 继续识别/导入），可还原到任意槽位（原版 + 模块一起）。备份目录 `getExternalFilesDir(null)/qol/backups/`。
>
> **备份标识 = `checksum`**：覆盖全部可还原内容段——bundle v2+ 为 `sha256(origPlain ‖ module ‖ warehouseBlob)`（v2 引入仓库段时即如此，v3 只改段内编码），v1 旧备份为 `sha256(origPlain ‖ module)`（无仓库段，空 blob 等价）；取前 12 位小写 hex，即备份文件名 `<yyyyMMdd-HHmmss>_s<slot>_<checksum>.qol.bak` 的末段。同一内容的备份 `checksum` 恒相同；导入/删除均按 `checksum` 定位备份，不再使用文件名，并在写盘/删除前按 bundle 内实际 payload 重算校验。
>
> 导入仅在主菜单允许（`save.facts.current_slot == -1`）；导出任意时刻可调。模块保证原子写、CRC 校验与内容完整。

##### 导出备份

`POST /api/system/backup/export`

**用途**：把指定槽导出为 `.qol.bak` 备份（原版存档解密为明文 + 模块 sidecar 原始字节 + 元数据 + CRC32）。旧版 `.qol_save` 备份继续可列出/导入/删除。

**请求格式**：`{ "slot": 0 }`（0/1/2）

**返回格式**：

```json
{ "ok": true, "backup": <BackupMeta> }
```

去重命中（同 `checksum` 备份已存在）时不写新文件，返回既有备份的 meta 并附加 `"deduplicated":true`：

```json
{ "ok": true, "backup": <BackupMeta>, "deduplicated": true }
```

**注意**：先算出 `checksum`，再扫描 `qol/backups/*.qol.bak` 与旧 `*.qol_save`：任一既有备份的**内部 `checksum`（bundle metaJson 字段）**与新算值相同 → 不写入新文件直接返回；同 `checksum` 判定不依赖文件名，被重命名或带浏览器重名后缀（如 `(1)`）的副本同样命中（命中项的 payload 也会按上述规则重算校验）。不存在 → 按命名规则写入 `.qol.bak`。读取已落盘的 `save{slot}.dat` 与 sidecar，**不触发游戏保存**，任意时刻可调；备份内原版明文的槽位字段归一化为 `0xFF`，导入时写入目标槽。导出持该槽的 slot operation lease，被占用→`slot operation unavailable`；sidecar 损坏/不可读→`module container unreadable`（不再生成“仅原版”备份）；warehouse 单文件读失败→`warehouse read failed`、单项超 4 MiB→`warehouse file too large`、数量/总量超 64 项/8 MiB→`warehouse limit exceeded`。slot 越界→`bad slot`；槽为空或读取失败→`load failed`；写盘失败→`bundle write failed`。

##### 备份列表

`GET /api/system/backup/list`

**用途**：列出 `qol/backups/` 下全部备份，按导出时间倒序。

**返回格式**：`{"ok":true,"backups":[<BackupMeta>,...]}`

**注意**：逐个完整读取并校验 CRC32 后取元数据（损坏文件跳过并记日志）；单文件超过 64 MiB 跳过，单次扫描累计超过 512 MiB 停止返回已解析结果。`checksum` 从 bundle 的 metaJson 读取（文件名解析兜底）。

##### 导入备份

`POST /api/system/backup/import`

**用途**：把备份还原到指定槽位：原版存档按目标槽改写槽位字段并重加密写回 `save{slot}.dat`，模块 sidecar 一并写入。

**请求格式**：`{ "checksum": "8f03df248aec", "slot": 1 }`

**返回格式**：`{"ok":true,"backup":<BackupMeta>}`

**注意**：**仅在主菜单允许**（`current_slot == -1`，否则 `import requires main menu`；槽状态读取失败→`save state unavailable`，fail-closed）。按 bundle **内部 `checksum`（metaJson 字段）**定位——目录下全部 `*.qol.bak` 与旧 `*.qol_save` 均为候选，逐个完整解析（含 CRC32 校验）后比对内部值，文件名不参与匹配（浏览器重名后缀 `(1)`、任意重命名均可导入）；仅 `metaJson` 缺失 `checksum` 字段的旧备份退回文件名 `_<checksum>.qol.bak`/`.qol_save` 后缀。写入前按 bundle 版本重算 payload checksum，不一致→`backup checksum mismatch`；校验值非法→`bad checksum`；无此备份→`backup not found`；文件损坏→`backup unreadable or corrupt`；重加密失败→`encrypt failed`；原版写盘失败→`save file write failed`；sidecar 导入失败→`module container import failed`。备份标记 `module_state=0`（无 sidecar）时按完整替换语义清除目标槽现存 sidecar；`module_state=1` 时写入并覆盖。目标变体/版本与备份不同不导致导入失败：备份带 C18 背包镜像但目标不是 C18（或 C18 版本布局未知）时跳过 C18 数据；目标不具备 wh4 仓库能力（非 monster）时跳过 warehouse 伴生文件；被跳过的目标文件保持原字节，dat 与 sidecar 仍按事务导入。写入前把目标槽现存原版文件与 sidecar 复制到 `qol/backups/.rollback/`（事务 id 命名），任一步失败自动还原，成功后清理回滚副本；导入不自动刷新游戏内存态，主菜单下一次 `enter_slot`/`system/info` 会重载。

##### 删除备份

`POST /api/system/backup/delete`

**用途**：按 `checksum` 删除备份文件（bundle 自包含，删除单文件即同时移除原版 + 模块两部分）。

**请求格式**：`{ "checksum": "8f03df248aec" }`

**返回格式**：`{"ok":true}`

**注意**：定位规则与导入一致（内部 `checksum` 匹配，文件名不参与），删除前同样按 payload 重算，不一致→`backup checksum mismatch`。校验值非法→`bad checksum`；无此备份→`backup not found`；删除 IO 失败→`delete failed`（记日志）。

**BackupMeta 字段**：`file_name`（含导出时间与 `checksum` 前缀）、`size_bytes`、`source_slot`（导出源槽）、`export_time`（ms）、`map_id`、`map_name`、`hero_level`、`hero_index`、`class_idx`、`class_name`、`save_version`、`save_time`、`original_sha256`、`module_sha256`、`checksum`（备份标识，12 位小写 hex）；bundle 内 metaJson 另含 `module_state`（0=无 sidecar，1=有 sidecar）。

### 7.4 静态数据表 tables

> 静态知识库：游戏静态表 + 多语言文本（text）+ 剧情事件（story-events）统一作为 table 查询。
>
> v0.8 起静态数据改为 raw 基线与按需投影。Phase 2B 起全部静态数据读端点（单表、text、maps/list、maps/{id}、tiles、exits、story-events）在 HTTP 线程从已准备 raw 直接生成响应并同步返回：不再登记票据，不再生成/读取全局 `maps/tiles.json`、`maps/exits.json`。raw 帧准备未完成时返回 503 `static data not ready`；未知表/语言/地图返回 404。`GET /api/system/tickets/{id}` 只服务 native 命令票据。

#### 静态表列表

`GET /api/system/tables`

**用途**：获取可用静态表列表。

**返回格式**：`{ "tables": [ "ITEMDATABASE", "MONDATABASE", "TEXT", "STORY-EVENTS", ... ] }`

#### 指定静态表

`GET /api/system/tables/{table}`

**用途**：获取任意静态表全量数据（表名大写，如 `ITEMDATABASE`；catalog 为基线 manifest 全部 100 张 raw 表，QUESTS 为离线派生数据不在 catalog）。

**返回格式**：`{ "records": [ <表记录>... ] }`

**注意**：表名自动转大写；未知表 404 `not found`，raw 未准备 503 `static data not ready`；特殊表 `text`（需 lang 参数）与 `story-events`。

#### 表内搜索

`GET /api/system/tables/{table}/search?q=治疗`

**用途**：表内名称模糊搜索。

**返回格式**：`{ "items": [ { "index": 788, "name": "鑫迪的治疗药", "raw": { "u16": [818, ...], "text_0": "鑫迪的治疗药" } } ] }`

**注意**：参数 `q` 必填；搜索字段为表记录名称字段（text_0）。

#### 下载静态表

`GET /api/system/tables/{table}/download`

**用途**：下载静态数据表文件（原始 JSON，供离线使用）。

**返回格式**：静态表 JSON 文件内容

**注意**：⏳ 占位（暂不实现，与 /api/system/download 一致）。

#### 多语言文本

`GET /api/system/tables/text?lang=zh-Hans`

**用途**：获取指定语言的全部文本（text 作为 table 一员）。

**返回格式**：`<text/{lang}.json 内容>`

**注意**：参数 `lang` 必填；支持 `zh-Hans`/`en`。

#### 剧情事件

`GET /api/system/tables/story-events`

**用途**：获取剧情事件静态数据（命令/条件/文本，story-events 作为 table 一员）。

**返回格式**：`<events.json 内容>`（608 事件 + 28598 命令）

### 7.5 帮助文档 help

> 两条占位路由自 Phase 2C 起由 Kotlin `DataController` 直接返回 HTTP 501 `{"ok":false,"error":"not implemented"}`（原 native `core.data` 占位 handler 已随静态数据 HTTP 路由一并删除）。`core.data` 插件仅提供 `static.data` capability，不再拥有 HTTP 路由。

#### 帮助文档

`GET /api/system/help`

**用途**：获取模块使用帮助文档（API 概览/示例）。

**返回格式**：`{ "help": "……" }`

**注意**：⏳ 占位（帮助文档内容待提供）。

#### 下载帮助文档

`GET /api/system/download`

**用途**：下载帮助文档文件。

**返回格式**：帮助文档文件

**注意**：⏳ 占位（帮助文档内容待提供）。

### 7.6 插件对象配置与 lifecycle 控制 config

配置唯一持久化来源是 native Host 常驻管理设施持有的外部 `config.json`。schema、Store、读写与管理 API 全部由 Host 常驻设施持有，与任何插件（含设置页）生命周期分离。Kotlin HTTP controller 只传递 raw body/response，不读取、解析、缓存或写配置。每个注册 plugin 对象含 `enable`、`features`、`selections`、`config` 四部分。

四个控制端点由 Host 常驻管理设施直接处理（`host/features/http_control.cpp`，装配期绑定为 resident route，先于 HTTP registry 接受态与 op 门控执行）；它们不属于任何普通插件的生命周期，settings 插件停用也不影响。`GET /api/config/list` 按实际已注册的 plugin ID 投影；未注册 namespace 和未知 root 不显示在响应中，也不会因此从磁盘删除。

三条 `/api/config/*` 路由（list、set、receipt）的 native route metadata owner 字面量为 `settings`，与配置 namespace `core.settings` 不同。该 owner 标签不把 Host resident handler 转为插件 handler，也不要求 settings 插件 active。

#### 磁盘 schema

磁盘顶层结构为 `plugin_id → JSON object`，每个对象是四部分模型：

磁盘写入采用 2 空格缩进的多行 JSON（顶层 plugin 键排序、未知项保持原顺序）；读取同时接受紧凑与格式化 JSON，启动时若磁盘格式不匹配会按语义读入后重写为规范格式。仅支持标准 JSON（不支持注释）；整份文档解析失败时按默认值重置。

```json
{
  "settings": {
    "enable": true,
    "features": { "page": true },
    "selections": {},
    "config": {}
  },
  "autosell": {
    "enable": true,
    "features": { "autosell.auto_sell": false },
    "selections": {},
    "config": { "slot0": { "rules": [] } }
  }
}
```

- `enable`（bool）：Host 独占的 lifecycle 期望状态。普通插件不可读写；显式 deactivate 写 `false`。
- `features`（object）：当前注册 feature 的布尔值由注册元数据 default 补齐，已有值优先；启动 seed 遇到持久化值类型不符时自动修复为注册默认值并回写。历史或其他未注册 feature 键可继续保留在存储投影中，但不成为可写 feature 或 lifecycle 聚合成员。
- `selections`（object）：choice feature 的稳定 value，键为 feature id。关闭时删除该键；没有键表示关闭。label 不持久化。启动 seed 遇到已注册 choice 的未知/非法 value 时删除该键并把 `features[id]` 修复为 `false`；缺 selection 也修复为关闭，不从 boolean 推导默认选项。非 choice feature 遗留的 selection 会被删除，并将该 feature 重置为注册默认值。未知 feature 的 selection 键保留但不会执行。
- `config`（object）：插件业务自由键值，值可为任意合法 JSON。启动 seed 时插件 `validate_config` 拒绝的键会被删除，同插件其他合法键保留；未知键仍保留。

注册元数据（`feature_id`、`default`、`category`(`kGeneral`|`kGameplay`|`kTools`|`kHidden`|`kBasicOptimization`，后者数值为 4)、`type`(`kToggle`|`kEntry`)、`name`、`description`、`callback`、可选 `action_label`）由插件 descriptor 静态提供、**不持久化**；禁止零 feature 插件；`entry` 与 toggle 同样有布尔状态并参与运行判定。`FeatureDefinition` 在 `on_entry` 后追加 `const char* action_label = nullptr`；`QolFeatureCatalogItem` 在 `description` 后有同样的可选尾随字段，Host 将注册值复制到该 native catalog view。非空时该文案用于 entry 按钮，空值表示未提供显式文案。此字段不属于配置 schema，不写入 `config.json`，也不出现在 `GET /api/config/list` 的 JSON 投影中。旧平铺字段不是当前 schema；Host 仅按已实现的 owner 迁移规则导入受支持的 API、OP 与 listener 配置遗留值，其他未知 root 与未注册 plugin 原样保留在磁盘。

choice 扩展注册类型为 `kChoice`，不改变既有 `kToggle=0`、`kEntry=1` 数值或行为。choice 必须 `default_enabled=0`、至少提供一个非空且唯一的稳定 `value`/显示 `label`、并提供必需 `on_choice` 回调；toggle/entry callback 不得混用。catalog 的 JSON 形式为 `type="choice"`，并带 `choices:[{"value":"...","label":"..."}]`。Host SDK ABI minor 为 30，choice read/write 函数仅追加在 `QolFeatureApi`、`QolFeatureControlApi` 的尾部，旧函数表前缀仍按 `struct_size` 检查。`read_choice` 将 UTF-8 value 原始字节写入 buffer，`out_size` 不含 NUL；关闭返回长度 0，`request_set_choice` 的空字符串或空指针表示关闭。二进制 stride 风险：`FeatureDefinition` 和 Host catalog 的 `QolFeatureCatalogItem` 都是嵌入式数组元素且没有单元素 size 字段；旧二进制插件 descriptor 与旧 catalog 消费者仍可能按旧 stride 访问，本扩展不宣称旧二进制数组兼容。

**运行时 hooks 契约（native）**：`QolRuntimeHooksApi` 版本为 1.4；minor 4 在尾部追加 `save_pending_info`、`save_try_confirm_on_play_entry`、`gamestate_set_state_0`。前者只读查询 core 未决转换的 token/slot/kind；第二项在 `GAMESTATE_ProcessMapChange+0x198` 的 `SetState(0)` 前同步尝试确认，返回 0=idle、1=done、2=failed；第三项复刻原版 `GAMESTATE_SetState(0)` 调用。`QolSaveCallKind` 保留既有 0–5 值，新增 `kTryConfirmOnPlay=6`、`kPendingInfo=7`。

相关符号解析项为 `SAVE_LoadCharacterAll`、`GAMESTATE_ProcessMapChange`、`GAMESTATE_EnterPlay`、`MAP_Load`（`0x1149d4`）；另在 `ProcessMapChange+0x198` 与 `SAVE_Load+0x74`（原字 `0x97ffa770 bl MAP_Load`）安装 call patch。读档链 `SAVE_Load`/`SAVE_LoadFile`/`SAVE_LoadCharacterAll` 不做 entry hook 也不 patch 其调用点：c18q i4 框架在其上有 diamond pair capture hook，no-op 入口 hook 也会触发钻石 quarantine（SAV-05）。

`QolPopupStateEntry` 与 hooks 层 `PopupStateEntry` 均含 `uint64_t generation` 身份代；acquire 成功写入非零代次，restore 后归零。restore 按身份代校验当前占用，不匹配时拒绝写回，防止延迟 pop/restore 覆盖已重新占用的表项。

#### lifecycle 语义

- `want_run = enable && any(当前注册 feature=true)`；`enable=false` 优先。choice 的 bool 仅表示是否有 selection，其 stable value 存于 `selections[id]`。
- 每次 feature/choice 值写入成功持久化后（包括重复值），Host 都根据更新后的全部已注册 feature 布尔值重算 `enable`：任一为 true 则写 `true`，全为 false 则写 `false`；toggle、entry 与 choice 均计入。choice 的 selection、bool 投影和派生 `enable` 在同一 Store 事务内持久化。
- 持久化失败时 selection、feature bool 与派生 `enable` 都不进入内存投影、不增加 Host revision，也不派发运行时 effects；receipt 为 `persistence="failed"`。因此失败不会产生部分成功的状态。
- 对普通插件，全部 feature=false 时 `want_run=false`，Host reconciler 会推进完整 deactivate；在 feature 写入路径上 `enable` 同时派生为 false。启动 seed 和显式 `desired`/lifecycle 写入不做归一化，故其后可能存在 `enable` 与 feature 聚合不一致，直到下一次 feature 值提交。
- `enable=false` 时 feature 置 true、重复写入相同值均会按 feature 集合修复 `enable=true`；反之，全 false 时重复写入 false 会修复为 `enable=false`。依赖级联与激活失败不改 desired；常驻需求用 default true 的 hidden feature 表达。
- entry invocation 不是 feature 值修改，不会改写 feature 或 `enable`。`core.api` 注册 General、默认开启的 `api.enabled` feature（Debug/Release 设置页均显示，Release 只过滤 Hidden 分类）；Kotlin listener adapter 仅在 runtime effect 的 actual、desired 均启用且配置有效时启动 listener，desired 关闭时立即停止 listener。category 与描述只影响设置页显示，不改变 listener/API 服务行为。`module.platform` 只注册 `debug.logging`；`module.security` 注册 Hidden、默认关闭的 `op.enabled`，Hidden 项在 Debug 显示、Release 过滤。OP feature 独立控制 endpoint 声明的 OP 授权；API 服务关闭不会改写 OP 值，API 服务开启也不会自动授权 OP。旧 `module.platform.features.api.enabled`、`core.api.features.core.api.http_registry` 与平铺 root `apiEnabled` 按 Host Store 的 API 迁移规则归一为 `core.api.features.api.enabled`；两个旧 namespace feature 同时存在时采用 AND，缺失按 true，root 字段仅在旧 `module.platform` feature 缺失时作为 fallback。已有新目标值（包括 false）优先。OP 只导入明确保存的旧 `module.platform.features.op.enabled`、root `opEnabled` 或 `core.settings.config.opEnabled` 值（false 保留），不从 API 状态推导。该 Host owner 的 `enable` 不控制常驻 Host 服务或管理路由。
- 实际状态（actual）受依赖、版本、安装结果约束，与 desired（`enable`/feature 期望）分开报告。
- `custom_recipe.recipes`（唯一可见开关，default `false`）级联启停该 owner 的 UIMix UI 子层与资源；级联不改 desired。原独立 `craft_ui` 插件与 hidden `craft_ui.custom_crafting` 已删除：UI 子层并入 `custom_recipe`，`craft_result` 内化为 owner 内部调用面（不再作为 capability 提供或被依赖）。Store 中旧 key 残留不参与注册投影或运行。
- `item_count` 的数量解释归 Host 常驻 Adapter；`stack_limit` 的 999 数量策略通过其 `stack_limit.limit_999`（default `false`）feature 与资源 lifecycle 表达。本文不展开扩展数量读取接口。

#### 读取配置投影

`GET /api/config/list`

**用途**：读取 Host 实际注册 plugin 的配置投影。

**返回格式**：顶层键为已注册 `plugin_id`，值为 `{"enable":bool,"features":{...},"selections":{...},"config":{...}}`。键序与磁盘 schema 一致（`enable,features,selections,config`），`enable` 置于最前。`features`/`selections`/`config` 为持久值，`enable` 为 Host desired lifecycle 值。只读 projection，不含未知 root、未注册 plugin 或状态包装；对象成员保持存储 JSON 类型。

native 未就绪时返回 HTTP 503 `{"ok":false,"error_code":3}`。

#### 提交单 key feature / choice / config / desired

`POST /api/config/set`

**请求格式**：请求体必须恰为四个成员（不接受 body 自报 caller）：

```json
{ "plugin_id": "autosell", "field": "feature", "key": "autosell.auto_sell", "value": true }
```

- `field="feature"`：`value` 必须为布尔，写入 `features[key]`；`key` 必须是该 plugin 已注册的 feature id，否则 404。成功持久化时，在同一 Store 事务内根据全部更新后注册 feature 值派生该 plugin 的 `enable`（任一 true→true，全 false→false；entry 也计入，重复值提交也重算）。
- `field="choice"`：只用于已注册的 choice feature；`value` 为注册的稳定 option value 字符串，`null` 或空字符串表示关闭。未知 feature 返回 404，未注册 option 或把 choice 当普通 boolean `field="feature"` 提交返回 400。成功时单一 Store 事务同时更新/删除 `selections[key]`、写 `features[key]` bool 投影并重算 `enable`；关闭时删除 selection 键。choice 变化即使 bool 保持 true，也以一个 revision 经现有 runtime effects/reconciler 管道应用。
- `field="config"`：`value` 为任意合法 JSON，写入 `config[key]`；`key` 为非空字符串。
- `field="desired"` 且 `key="enable"`：`value` 必须为布尔，写入 desired `enable`。
- 其他 `field`/类型组合（如 `field="enable"`）一律 400。

成功返回 admission receipt（见下）；feature 或 choice 值及其派生 `enable` 在 Host 单一 Store transaction 中完成 durable write 与内存提交，不形成第二套 writer。任一持久化失败时事务不提交 selection、feature bool、`enable`、revision 或运行时 effects。

#### 提交 desired lifecycle

`POST /api/op/features/lifecycle`

**请求格式**：恰为两个成员：

```json
{ "id": "world_teleport", "action": "activate" }
```

`action` 为 `activate`（写 `enable=true`）或 `deactivate`（写 `enable=false`）；其他值或成员数不符为 400。

#### 回取异步 receipt

`GET /api/config/receipt/{id}`

`{id}` 为 `request_id`（十进制 uint64）。成功返回：

```json
{ "ok": true, "request_id": 12, "revision": 7, "admission": "admitted",
  "persistence": "pending", "actual": "not_submitted", "error_code": 0 }
```

- `admission`：`admitted`（请求已入队）；若 admission 阶段即失败，`POST` 直接返回错误状态与错误体，不产生 receipt。
- `persistence`：`pending`（worker 未完成）→ `persisted` 或 `failed`；`failed` 时 `error_code` 为 Store 错误码，且不会产生新的 Host revision（`revision` 保留当前已提交 revision）。
- `actual`：仅表达命令提交态 `not_submitted`/`pending`，不表示 lifecycle 实际运行结果；实际状态查 `/api/system/features`（§7.7）。
- `id` 非法（非十进制）→ 400；未知/已淘汰 receipt → 404。

请求写入是异步的：`POST` 立即返回 receipt，需轮询 receipt 直到 `persistence` 不再是 `pending`。

#### 错误响应

所有四个端点共用错误映射：请求体/字段非法或未注册 plugin → 400，未注册 feature 或 receipt 不存在 → 404，native 未就绪 → 503，队列已满 → 429，内部失败 → 500；错误体为：

```json
{ "ok": false, "error_code": 1 }
```

`error_code` 取 `kQolErr*` 数值（`1` invalid argument、`2` not found、`3` not ready、`9` blocked、`10` busy）。成功响应体不含 `plugin_id`/`key`/`value` 回显，只有 receipt 对象。

durable persistence 确认后的 runtime projection/effects 按 Host revision 串行处理。游戏资源 gate 仍经主线程命令；API listener 与 watermark 类效果由 revision 通知处理。`core.api.features.api.enabled=false` 会停止 HTTP listener，但不写入 `module.security.features.op.enabled`；恢复 API service 也不会开启 OP。`module.security.features.op.enabled=false` 时，dispatcher 对声明 OP 的 handler 独立 fail-closed 并返回 403；未声明 OP 的路由不受该值影响。上述 feature 写入不关闭游戏内 settings UI 的配置写入/恢复通道，路由 owner 的 lease 与操作自身校验保持不变。hard-I/O degraded 遵循 Host Store 默认读写语义并由状态/错误字段诊断；`ReadyUnpersisted` 表示当前进程可用但 durable persistence 尚未确认，不是 hard failure，也不能描述为已持久提交。

### 7.7a 路由登记诊断 routes（P5）

`GET /api/system/routes`

**用途**：获取 native `core.api` 登记的冻结路由、API owner、OP 门控和 route lease 标记，
并返回登记表自检结果。该端点只读取登记数据，不执行任何 Kotlin controller 业务。

### 7.7 功能诊断 features（v0.8.0 起；P2 起追加 resources/requires/provides/degraded）

`GET /api/system/features`

**用途**：获取原生功能（feature）状态汇总，用于最小诊断。

**返回格式**：
```json
{ "ok": true, "features": [
  { "id": "core", "state": "enabled", "enabled": true, "error": null, "version": "0.1.0",
    "resource_count": 0, "resources": [], "requires": [], "provides": [], "degraded": false },
  { "id": "world_tuning", "state": "enabled", "enabled": true, "error": null, "version": "0.1.0",
    "resource_count": 0,
    "resources": [ { "id": "hook:CHAR_AddDamage", "state": "live" },
                   { "id": "hook:CHAR_UpdateAttrFromMonster", "state": "live" } ],
    "requires": [ { "id": "character.facts", "major": 1, "minor": 0 } ],
    "provides": [], "degraded": false }
] }
```

**字段说明**：
- `state`：状态机英文枚举名（`registered`/`resolving`/`blocked`/`unsupported`/`invalid`/`installed_disabled`/`enabled`/`deactivating`/`inactive`/`failed`）。
- `enabled`：宿主按门禁判定的运行时启用态；开关关闭（含资源已装但门禁关）时为 `false`。
- `error`：失败/阻断的静态错误文本，无错误为 `null`（资源安装失败时含失败资源 id）。
- `resource_count`：infra 状态登记表计数（P2 恒 `0`）；资源明细以 `resources[]` 为准。
- `resources`：该插件 `owner` 的资源声明明细，`state` 取资源登记表占用状态（`free`/`disabled`/`live`/`tombstone`/`skipped`）。`skipped` 表示该资源声明了「只守卫游戏原版入口」，而解析到的入口已被变体改写成无条件 `b` 跳板（变体自建路径），因此按声明不安装、不重试，并保持变体原路径。
- `requires` / `provides`：描述符声明的能力需求/提供，仅输出 `{id, major, minor}`（接口指针不外泄）。
- 当前 native provider 例：`attribute_quality` 声明提供 `attribute.quality` 2.0、required `item.facts` 3.6；此处只反映 descriptor 版本声明，不表示能力当前可用或暴露接口指针。原生接口见 [`attribute_quality` 插件参考](plugins/attribute_quality.md)。
- `degraded`：正交健康标记（非生命周期态，§3.2）；`optional_requires` 缺失/可选依赖失效时置 `true`，插件继续工作（通常 `state` 仍为 `enabled`）。

**注意**：响应体由 native `nativeFeatureStatusJson()` 原样透传，Kotlin 侧不做字段加工；native 未就绪经 ControllerGuard 返回 503（`{"ok":false,"error":"not ready"}`）。
---

### 7.8 资源诊断 resources（v0.8.0 起，P3 落地）

`GET /api/system/resources`

**用途**：资源登记表全量导出，用于诊断资源占用/在途/隔离状态（ARCHITECTURE.md §9.1 P3）。

**返回格式**：
```json
{ "ok": true, "resources": [
  { "id": "hook:CHAR_AddDamage", "owner": "world_tuning", "mechanism": "entry_hook",
    "policy": "private", "state": "live", "in_flight": 0, "isolated": false },
  { "id": "hook:CHAR_UpdateAttrFromMonster", "owner": "world_tuning", "mechanism": "entry_hook",
    "policy": "private", "state": "live", "in_flight": 0, "isolated": false }
] }
```

**字段说明**：
- `owner`：资源所有者插件 id（共享资源为资源层 owner）。
- `mechanism`：`entry_hook`/`call_patch`/`ptr_slot`/`ownership`。
- `policy`：`private`/`shared`。
- `state`：占用状态 `free`/`disabled`/`live`/`tombstone`（`disabled` = 已装但门禁关闭的空转透传）。
- `in_flight`：该资源当前在途回调数（跨帧等待归零的依据）。
- `isolated`：进程级隔离标记；`true` 表示禁止重试直到进程重启（物理归还未完成或声明不可还原）。

**注意**：响应体由 native `nativeSystemResourcesJson()` 原样透传，Kotlin 侧不做字段加工；native 未就绪经 ControllerGuard 返回 503（`{"ok":false,"error":"not ready"}`）。
---

### 7.9 命令票据 tickets（v0.8.0 P3 起；阶段 5 扩展为结果回取端点）

`GET /api/system/tickets/{id}`

**用途**：查询命令票据状态，并回取该命令的**操作结果**。所有返回票据的写端点（见 §7.10）由客户端轮询本端点取得该端点定义的 result；部分 owner 已改为操作差量，不一定与迁移前完整 state 响应相同（ARCHITECTURE.md §8.1）。

**返回格式**：
```json
{ "ok": true, "ticket": 7, "state": "done", "result": {"ok":true,"player":{"leader_slot":1}}, "result_retained": true }
```

**字段说明**：
- `ticket`：路径参数回显（`id` 为十进制票据号）。
- `state`：`pending`（排队/执行中）/ `done`（成功）/ `failed`（命令执行失败）/ `cancelled`（已取消）/ `unknown`（票据不存在）/ `expired`（状态记录已被有界窗口淘汰，结果不可判定）。**`unknown`/`expired` 与 `failed` 语义不同，调用方必须区分**。
- `result`：正常保留时为该写操作定义的完整结果 JSON；单结果超过上限时，返回合成摘要 `{"ok":true,"truncated":true,"reason":"result_limit_exceeded"}`（操作成功）或 `{"ok":false,"truncated":true,"reason":"result_limit_exceeded"}`（操作失败）。不返回被截断的原始前缀。若无结果或结果已被预算淘汰，则不出现该字段。
- `result_retained`：`true` 表示 owner handler 生成的完整 result JSON 被票据保留；`false` 表示无结果、原 result 超单结果上限（此时摘要仍可能作为 `result` 返回）或原 result 已被总预算淘汰。若超限摘要本身随后被总预算淘汰，`result` 也不出现。

**结果保留为明确尽力语义**（不承诺必然可取回）：单结果上限 **16 KiB（16,384 字节）**；保留结果总预算 **512 KiB（524,288 字节）**；终态票据状态窗口最近 1024 条。单结果超限时，票据仍按操作执行结果结算（成功 `done`、失败 `failed`），原始结果被丢弃并以对应 `ok` 值的完整合成摘要替代；不会返回截断前缀。总预算超限时从最旧开始淘汰结果文本但保留票据状态。**单结果上限待逐路由真机量测后另批定值**。客户端应在命令终态后及时轮询。

**注意**：`id` 为 0 → `{"ok":false,"error":"invalid ticket"}`。响应体由 native `nativeTicketStateJson()` 原样透传，Kotlin 侧不做字段加工；native 未就绪经 ControllerGuard 返回 503（`{"ok":false,"error":"not ready"}`）。

### 7.10 写端点的票据契约（阶段 5）

带游戏内存写入的写端点按 ARCHITECTURE.md §7.1 迁移为 owner 命令：请求立即返回票据，操作在主线程执行，当前 result schema 经 §7.9 回取；是否返回完整 state 以本节实际形状为准。

**响应**：
```json
{ "ok": true, "ticket": 12 }
```

**受影响端点**：逐条迁移时在本节登记（迁移前保持原同步响应；迁移后列出，附参数校验错误码不变说明）。已迁移：
- `POST /api/op/features/lifecycle`（P3 起即为票据语义）。
- `/api/debug/extension_bag/` 下 7 条 POST 调试端点（`enter_view`、`exit_view`、`unequip`、`select_bag`、`click_item`、`equip`、`item`；阶段 5 批 5-2 回补为主线程 owner command）。
- 世界写 5 条（`routes.inc` 中 owner `core.world`）：`/api/world/movement/` 下 `move_to`、`walk_dir`、`stop_move`、`interact_with` 四个 POST，以及 `/api/op/movement/teleport`（op 门控，403 信封同旧）。字段范围校验仍在投递前执行且文本不变（`x/y required`、`direction 0-3 required`、`map_id/x/y required`；非法 body → 400 `bad request`）。`move_to`/`walk_dir`/`interact_with` 成功 result 为 `{"ok":true,"player":{"map_id":N,"x":N,"y":N}}`；这是命令结束时读取的当前位置（像素坐标右移 4 位转 tile），不承诺已到达目标。失败保留原错误体；`stop_move` 成功 result 为 `{"ok":true}`，teleport 保留原始 op JSON。`teleport` 为真实切图（owner 命令在逻辑相位内联执行）。
- 存档备份写 3 条（owner `save_backup`）：`POST /api/system/backup/export`、`POST /api/system/backup/import`、`POST /api/system/backup/delete`。参数校验不变（`bad slot`/`bad checksum` → 400）；native 立即返回 `{"ok":true,"ticket":N}`，原 `BackupMeta` 响应经 §7.9 `result` 回取。Kotlin `SaveController` 内部轮询票据并保持对外同步 JSON 形状；`GET /api/system/backup/list` 仍同步。
- `POST /api/system/save`、`POST /api/system/enter_slot`、`POST /api/system/create_slot`（owner `core.save`）。`enter_slot`/`create_slot` 为转场类写：结果在**游戏世界态提交后**结算；结算前票据保持 `pending`（最长约 2s，超限以 `result:{"ok":false,"error":"settlement timeout"}` 失败，不提前报告 done）；`save` 不涉转场，当帧结算。参数校验不变（`slot` ∉ [0,2] → 400 `slot required (0-2)`；非法/空 body → 400 `bad request`）。成功 result 分别为 `{"ok":true,"slot":S,"sidecar":"ensured"}`、`{"ok":true,"slot":S,"entered":true}`、`{"ok":true,"slot":S,"created":true}`；不返回 Player 快照。失败仍为原错误体，包括 sidecar 错误。
- `POST /api/quest/quit_quest`（阶段 5 批 5-3；owner `quest`）。缺/负 `quest_id` → 400 `questId required`（投递前校验，与迁移前一致）；成功 `{"ok":true,"ticket":N}`，`result` 为 `{"ok":true,"state":<Player>}`；无任务 → 票据 `state=failed` 且 `result={"ok":false,"error":"quest not found"}`。
- 对话写 2 条（阶段 5 批 5-7a 迁移；批 5-8a 起 owner 为 `core.ui_state`）：`/api/ui/dialog/select`、`/api/ui/start_interact`。`dialog/select` 缺 `action` 且 `index<0` → 400 `action or index required`（投递前校验，与迁移前一致）；非法 body → 400 `bad request`。原响应为**原始 op JSON**（如成功 `{"ok":true,"result":"dialog_shown"}`、无对话 `{"ok":false,"error":"no dialog"}`），经票据 `result` 回取。**同意页（Java 窗口）分支仍留在 Kotlin 传输层**（`UiActivityTracker` 平台检测，JVM-only）：该分支不经票据，直接返回 `{"ok":true,"result":"close_dispatched"}` 或 `agreement window unavailable` / `no such option in agreement`。
- 面板写 2 条（阶段 5 批 5-8a 并入 `core.ui_state`）：`/api/ui/open_panel`、`/api/ui/close_panel`。`open_panel` 缺 `panel` → 400 `panel required`（投递前校验，与迁移前一致）。原响应为 `{"ok":true,"state":<gamestate JSON>}`（同迁移前 `attachUi` 键序），经票据 `result` 回取；失败为原 op 错误体。**注意**：以 API 打开游戏面板会使游戏帧计数暂停，同进程后续命令（含 `close_panel`）要等面板关闭或帧恢复后才能执行。
- 回主菜单 1 条（阶段 5 ADR 0001 第 4 批迁入 `core.ui_state`；路径与 POST 方法不变）：`/api/ui/go_main_menu`。无 body；原响应为 `{"ok":true,"state":<Player 模型>}`（失败为原错误体，如 `not in game`），经票据 `result` 回取。命令在主线程**逻辑帧内联**执行状态机切换（同 `data_op_main_menu` 的面板守卫与扩展背包清理），以保证不阻塞命令排空。`core.save` 继续负责进档/建档。

**物品与角色写端点（阶段 5 P4b；33 条票据化路由 + 1 条保留 501 占位）**：`routes.inc` 中 item 13 条、character 20 条，33 是 ticketed endpoint 数，并非结果 schema 改动数量。请求校验仍在投递前执行，错误码/错误体与原路由保持一致；校验通过后 POST 返回 §7.10 票据 ACK，终态通过 §7.9 回取。owner 为 `core.item` / `core.character`；OP 路由仍受 `op_gated` 403 门禁。core.item 的 JSON 数值 token 使用整数文法：小数/指数形式或超出 int32 的数字使整个 body 解析失败（400 `bad request`）；部分数值字段仍兼容数字字符串并沿用既有窄化。core.character 的数值 body 字段保留 Android `JSONObject` 转换语义，合法小数/指数及可转换数字字符串可经 Double 向零窄化；不要把 core.item 的词法限制套用到 character。两 owner 的数字 path 参数只接受最多 10 位 ASCII 十进制数字且不得超过 INT32_MAX；字段业务范围另行校验。

> `core.item` 的 `slots`/`inventory` 差量来自操作前后快照。当前实现忽略操作前快照读取失败，仍会继续操作；若事后快照成功，此时差量比较以空快照为基线，数组可能包含更多已占用槽，而不仅是实际变化槽。操作后快照不可读时，result 返回 `inventory state unavailable` 错误。

- `POST /api/item/inventory/use_item`（`core.item`，`kUseItem`）：缺失/负 `bag` 或 `slot` → 400 `bag/slot required`；非法 JSON → 400 `bad request`。成功 result 顺序为 `ok`、可选 `gained:[{bag,slot,category,count}]`、`slots:[{bag,slot,item:<Item|null>},…]`、可选 `player:{hp?,mp?}`。`slots` 强制包括源槽和获得物品槽，并补充实际变化槽；`player` 只在主控血量/魔力确实变化时出现。
- `POST /api/item/inventory/accept_dice`（`core.item`，`kAcceptDice`）：无 body 字段校验。成功 result 顺序为 `base`、`applied`、`delta`、`player:{main_stats:[{attr,value},…],status_point}`；主属性只列本次变化项，status_point 为操作后值；失败为原 op 错体。
- `POST /api/item/inventory/reject_dice`（`core.item`，`kRejectDice`）：无 body 字段校验；result 保持原 op JSON（成功 `{"ok":true}`），不附状态。
- `POST /api/item/inventory/discard_item`（`core.item`，`kDiscardItem`）：缺失/负 `bag` 或 `slot` → 400 `bag/slot required`；非法 JSON → 400 `bad request`。成功 result 为 `{"ok":true,"slots":[{"bag":B,"slot":S,"item":null},…]}`，包括源槽与其他实际变化槽。
- `POST /api/item/inventory/sell_item`（`core.item`，`kSellItem`）：缺失/负 `bag` 或 `slot` → 400 `bag/slot required`；非法 JSON → 400 `bad request`。成功 result 顺序为 `ok`、`price`、`slots:[{bag,slot,item:<Item|null>},…]`、`money`；失败为原 op 错体。
- `POST /api/item/inventory/move_item`（`core.inventory`，`kMoveItem`）：字段为 `bag`、`slot`、`count`、`to_bag`、`to_slot`；范围校验失败 → 400 `bag/slot/count/to_bag/to_slot required (bag 0-10, 5=task bag excluded for extension)`；非法 JSON → 400 `bad request`。原版与扩展袋成功均返回 `{"ok":true,"slots":[{"bag":B,"slot":S,"item":<Item|null>},…]}`，包含请求源/有效目标槽及其他实际变化槽，重复槽去重；不附完整 Inventory/扩展状态。扩展袋失败仍透传原错误 JSON。
- `POST /api/item/inventory/{role}/put_jewel`（`core.item`，`kPutJewel`）：缺失/负 `bag`、`slot` 或 `equip_slot` → 400 `bag/slot/equip_slot required`；非法 JSON → 400 `bad request`。成功 result 为 `{"ok":true,"equipment":{"role":R,"slot":E,"item":<Item|null>},"inventory":[{bag,slot,item:<Item|null>},…]}`。
- `POST /api/item/inventory/{role}/enchant`（`core.item`，`kEnchant`）：缺失/负 `bag`、`slot` 或 `equip_slot` → 400 `bag/slot/equip_slot required`；非法 JSON → 400 `bad request`。成功 result 仅含 `equipment:{role,slot,item:<Item|null>}`，不附完整 Party 或背包。
- `POST /api/item/inventory/{role}/equip_item`（`core.item`，`kEquipItem`）：`category>=0` 优先；否则须有非负 `bag` 与 `slot`，校验失败 → 400 `bag+slot or category required`；非法 JSON → 400 `bad request`。成功 result 为 `{"ok":true,"equipment":{"role":R,"slot":E,"item":<Item|null>},"inventory":[{bag,slot,item:<Item|null>},…]}`；装备槽由操作前后状态比较确定。category 找不到对应物品时票据为 `failed`，result=`{"ok":false,"error":"item not found"}`。
- `POST /api/item/inventory/{role}/unequip_item`（`core.item`，`kUnequipItem`）：负/缺失 `slot` → 400 `slot required`；非法 JSON → 400 `bad request`。成功 result 为 `{"ok":true,"equipment":{"role":R,"slot":E,"item":null},"inventory":[{bag,slot,item:<Item|null>},…]}`。
- `POST /api/item/shop/buy_item`（`core.item`，`kShopBuy`）：负/缺失 `slot` → 400 `slot required`；非法 JSON → 400 `bad request`。成功 result 形状/键序为 `{"ok":true,"price":N,"money":N,"slots":[{bag,slot,item:<Item|null>},…]}`。
- `POST /api/op/inventory/add`（`core.item`，`kAddItem`）：`category` 必须非负，否则 400 `category required`；非法 JSON → 400 `bad request`。请求字段为 `category`、`count`（默认 1）、`socket`（默认 0）、`enhanceRemaining`（默认 0）、`rarity`（默认 -1）；其余可选值由 native 钳制。result 保持 `{"ok":true}`。
- `POST /api/op/inventory/money`（`core.inventory`，`kSetMoney`）：负/缺失 `money` → 400 `money required`；非法 JSON → 400 `bad request`。result 保持 `{"ok":true}`。
- `POST /api/character/grow/add_skill`（`core.character`，`kLearnAction`）：负/缺失 `action_id` → 400 `action_id required`；非法 JSON → 400 `bad request`。技能状态可读时 result 为 `{"ok":true,"skills":[{"action_id":A,"level":N}],"skill_points":N}`；未能读回时退化为 `{"ok":true}`。
- `POST /api/character/grow/{role}/add_stat`（`core.character`，`kAddStat`）：`attrs` 非 object/缺失 → 400 `attrs required (object: strength/agility/vitality/intelligence/spirit 或 0-4 → 数量)`；未知 key → 400 `bad attr: $k (0-4 或 strength/agility/vitality/intelligence/spirit)`；非正 value → 400 `bad value for $k (must be positive)`；非整数 value（含小数部分，如 `1.5`）→ 400 `bad value for $k (must be integer)`；空对象 → 400 `attrs empty`；非法 JSON → 400 `bad request`。剩余能力点不足**不属 HTTP 层校验**：请求照常受理为 `{"ok":true,"ticket":N}`，终态 `failed` 且 result 为 `{"ok":false,"error":"no status point"}`，不产生属性变更。成功 result 保留 `applied:[{"attr":idx},…]`，且角色状态前后快照可读时附 `role:{role,main_stats:[{"attr":idx,"value":N},…],status_point:N}`。逐点首次失败即停止，ticket `failed` 且 result 保留首次原错误体；已执行点不回滚。
- `POST /api/character/grow/reset_stat`（`core.character`，`kStatReset`）：无 body 字段校验；成功且状态可读时 result 为 `{"ok":true,"role":{"role":0,"main_stats":[N,N,N,N,N],"status_point":N}}`；读面不可用时为 `{"ok":true}`。
- `POST /api/character/grow/reset_skill`（`core.character`，`kSkillReset`）：无 body 字段校验；成功且技能读面可用时 result 为 `{"ok":true,"skill_points":N}`（仅剩余技能点，重置后其余字段为默认不回传）；读面不可用时为 `{"ok":true}`。
- `POST /api/character/combat/{role}/set_auto_attack`（`core.character`，`kSetAutoAttack`）：缺少 `on` → 400 `on required`；非法 JSON → 400 `bad request`。成功 result 为 `{"ok":true,"role":{"role":R,"auto_attack":B}}`，`B` 是请求值，不是读回状态。
- `POST /api/character/combat/switch_player`（`core.character`，`kSwitchPlayer`）：`slot` 不在 0..2 → 400 `slot required (0-2)`；非法 JSON → 400 `bad request`。主控状态可读时 result 为 `{"ok":true,"player":{"leader_slot":R}}`；读面不可用时退化为 `{"ok":true}`。
- `POST /api/character/combat/{role}/cast_skill`（`core.character`，`kCastSkill`）：负/缺失 `action_id` → 400 `action_id required`；非法 JSON → 400 `bad request`。技能状态可读时 result 为 `{"ok":true,"role":{"role":R,"active_skill_id":N}}`；读面不可用时为 `{"ok":true}`。
- `POST /api/character/combat/{role}/attack_target`（`core.character`，`kAttackTarget`）：负/缺失 `target_slot` → 400 `target_slot required`；非法 JSON → 400 `bad request`。仅读面确实能确认目标与战斗状态时 result 附 `role:{role,target_slot,combat:true}`；当前读面不提供这两项，实际 fallback 为 `{"ok":true}`，只表示操作已受理。
- `POST /api/character/combat/{role}/stop_combat`（`core.character`，`kStopCombat`）：无 body 字段校验；成功 result 为 `{"ok":true,"role":{"role":R,"combat":false}}`。
- `POST /api/op/character/{role}/status-point`（`core.character`，`kSetStatusPoint`）：负/缺失 `points` → 400 `points required`；非法 JSON → 400 `bad request`。成功 result 保持 `{"ok":true}`。
- `POST /api/op/character/{role}/hp`（`core.character`，`kSetHp`）：负/缺失 `hp` → 400 `hp required`；非法 JSON → 400 `bad request`。成功 result 保持 `{"ok":true}`。
- `POST /api/op/character/{role}/mp`（`core.character`，`kSetMp`）：负/缺失 `mp` → 400 `mp required`；非法 JSON → 400 `bad request`。成功 result 保持 `{"ok":true}`。
- `POST /api/op/character/{role}/experience`（`core.character`，`kSetExperience`）：负/缺失 `exp` → 400 `exp required`；非法 JSON → 400 `bad request`。成功 result 保持 `{"ok":true}`。
- `POST /api/op/character/{role}/level`（`core.character`，`kSetLevel`）：缺 `level` → 400 `level required`；`force=false` 且等级不在 1..105 → 400 `level 1-105 (game max); force=true 跳过限制`；非法 JSON → 400 `bad request`。成功 result 保持 `{"ok":true}`。
- `POST /api/op/character/{role}/set_attr`（`core.character`，`kSetAttr`）：`stats` 非 object/缺失 → 400 `stats required (object: 属性名/索引 → 值)`；未知 key → 400 `bad attr: $k (0-4 或 strength/agility/vitality/intelligence/spirit)`；value 不在 0..255 → 400 `bad value for $k (0-255)`；非整数 value（含小数部分，如 `1.5`）→ 400 `bad value for $k (must be integer)`；空对象 → 400 `stats empty`；非法 JSON → 400 `bad request`。成功 result 保持 `{"ok":true,"set":[{"attr":idx,"value":value},…]}`；首项失败即停止，ticket `failed` 且 result 包装为 `{"ok":false,"error":"set attr <idx> failed"}`，已执行项不回滚。
- `POST /api/op/party/swap`（`core.character`，`kPartySwap`）：缺 `a` / `b` 或任一为负数 → 400 `a and b required`；非法 JSON → 400 `bad request`。成功 result 保持 `{"ok":true}`。
- `POST /api/character/party/include`（`core.character`，`kPartyInclude`）：负/缺失 `mercenary_slot` → 400 `mercenary_slot required`；非法 JSON → 400 `bad request`。成功时 result 尽力为 `{"ok":true,"party":[{"slot":S,"member":<Role|null>},…]}`，只列变化槽；快照不可用时退化为 `{"ok":true}`。失败原 op 错体。
- `POST /api/character/party/exclude`（`core.character`，`kPartyExclude`）：负/缺失 `mercenary_slot` → 400 `mercenary_slot required`；非法 JSON → 400 `bad request`。成功时 result 尽力返回实际变化的 party 槽差量；快照不可用时退化为 `{"ok":true}`。失败原 op 错体。
- `POST /api/character/party/discharge`（`core.character`，`kPartyDischarge`）：负/缺失 `mercenary_slot` → 400 `mercenary_slot required`；非法 JSON → 400 `bad request`。成功时 result 尽力返回实际变化的 party 槽差量；快照不可用时退化为 `{"ok":true}`。失败原 op 错体。
- `POST /api/character/party/withdraw`（`core.character`，`kPartyWithdraw`）：负/缺失 `mercenary_slot` 或 `equip_slot` → 400 `mercenarySlot/equip_slot required`；非法 JSON → 400 `bad request`。成功 result 总含目标佣兵装备槽清空摘要；item.state 前后快照可读时另含 `inventory` 槽差量，否则省略 `inventory`。失败原 op 错体。

**未实现占位路由**（阶段 5 批 5-6e 将 owner 归位到领域插件；业务仍未实现，调用方不应依赖）：
- `POST /api/op/quest/accept`、`POST /api/op/quest/complete`（owner `core.quest`）→ 501 `not implemented`
- `POST /api/op/character/{role}/skill-point`、`POST /api/op/character/{role}/skill-level`（owner `core.character`）→ 501
- `POST /api/op/combat/{role}/heal`、`POST /api/op/combat/{role}/rest`、`POST /api/op/combat/{role}/revive`、`POST /api/op/combat/{role}/hate`（owner `core.character`）→ 501
- `POST /api/op/inventory/set-slot`（owner `core.inventory`）、`POST /api/op/inventory/set-equip`（owner `core.item`）→ 501
- `POST /api/character/combat/{role}/set_skill_usage`（临时 owner `core.feature`）→ HTTP 501 `not implemented`；不解析请求体、不投递命令。`core.feature` 仅用于开发迁移期，端点实现并迁入领域 owner 后移除。
- `POST /api/op/craft/mix-direct`（owner `core.craft`）→ 501
- `GET /api/quest/{id}`（owner `core.quest`）→ 404 `not found`

**处理器仍在 Kotlin 的路由**（owner 已归位、仅表示领域归属；实现仍为 Kotlin 传输适配，未迁 native owner）：
- `GET /api/system/events`（owner `core.system`）：请求驱动有状态 diff（nativeGetEventsJson）。
- `GET /api/ui/state`、`GET /api/ui/state/table` 的路由 owner 为 `core.ui_state`，由 Kotlin `NativeHttpQuery` 透传至 native `core.ui_state` query handlers。`android_agreement` 由 Kotlin `UiActivityTracker` 优先检测并返回，不进入 native screen；自定义 panel/dialog 在统一状态中分别映射为 `module_panel_<panel_id>` / `module_dialog_<type_id>` 并标注 `source=2`。

**调用方迁移指引**：轮询 `GET /api/system/tickets/{id}`，在 `state` 非 `pending` 后按 §7.10 解析对应操作的 `result`。若 `result_retained=false` 且 `result.truncated=true`，这是单结果超限摘要，`state` 仍反映操作成功/失败；若 `result` 字段缺失，则没有可回取结果（无结果命令或结果文本已被总预算淘汰），不可把两者混为一类。
---

## 八、op（越权操作）— POST /api/op/*

游戏内做不到的操作（改数据/强行操作）。**OP 授权门禁**：由 `module.security.features.op.enabled` 控制，Hidden、默认关闭；关闭时已进入 Host dispatcher 且标记 OP 的 handler 返回 **403 + `{"ok":false,"error":"op disabled"}`**。HTTP listener 的启停由 `core.api.features.api.enabled` 独立控制；listener 关闭时不会接收 HTTP 请求，也不会修改 OP 值。开启 API 不等于授权 OP，关闭 API 也不级联关闭或重置 OP。门禁由 dispatcher 根据 endpoint 元数据执行，Controller 校验仍在投递前完成；授权不会绕过路由 lease、owner 权限或操作自身校验。OP 端点与合法操作物理隔离。

### 8.1 已实现

#### 设置血量

`POST /api/op/character/{role}/hp`

**请求格式**：`{ "hp": 8000 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：截断到 0..max_hp。

#### 设置魔力

`POST /api/op/character/{role}/mp`

**请求格式**：`{ "mp": 200 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：截断到 0..max_mp。

#### 设置经验

`POST /api/op/character/{role}/experience`

**请求格式**：`{ "exp": 12000 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：CHAR_SetExperience 直接写经验，不触发升级结算。

#### 设置等级

`POST /api/op/character/{role}/level`

**请求格式**：`{ "level": 30 }` 或 `{ "level": 200, "force": true }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：CHAR_SetLevel 完整升级结算（写等级+重算 nextExp+InitializeFromLevel+升级加点+回满血蓝）；降级→`level down not allowed`。
- **默认校验 1-105**（游戏等级上限，EXP 表 105 级；超出报 `level 1-105`）
- **`force:true` 跳过校验**（v0.5.11）：⚠️ 等级存储字段 `[ch+0xe]` 是 **s8（int8）**，>127 会溢出为负（实测 200 → -56）；force 只放开校验，溢出结果由调用方自担

#### 批量设置基础属性

`POST /api/op/character/{role}/set_attr`

**请求格式**：`{ "stats": { "strength": 10, "agility": 7 } }` 或 `{ "stats": { "0": 10, "3": 7 } }`（键可用主属性英文名 `strength`/`agility`/`vitality`/`intelligence`/`spirit` 或索引 0-4，**可只传部分**）

**迁移前成功结果**：`{"ok":true,"set":[{"attr":1,"value":12},{"attr":4,"value":15}]}`

**票据响应**（阶段 5 写面迁移）：HTTP 立即返回 `{"ok":true,"ticket":N}`；该 `set` 结果及失败包装体经 §7.9 回取，详见 §7.10。

**注意**：v0.5.8 由 `/attr/{index}` 单值端点改版；CHAR_SetStatBase 直写基础属性（0..255，骰子同路径，持久化已验证）；总属性 = 基础+分配+加成+动态；非法键/越界值报 `bad attr`/`bad value`。

#### 添加物品

`POST /api/op/inventory/add`

**请求格式**：`{ "category": 1, "count": 5 }` 或 `{ "category": 1, "count": 1, "socket": 3, "enhanceRemaining": 5, "rarity": 4 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：ITEMSYSTEM_CreateItem + INVEN_SaveItem；`stack_limit.limit_999` feature 关闭时可堆叠上限 99，开启时上限 999；两种状态都使用固定 bit22-31 格式；背包满→`inventory full`。
- `socket`/`enhanceRemaining` 可选（缺省 0；CreateItem 产物恒 0，缺省写 0 等价不写）：`socket`=`I_SOCKET` bits4-7 总孔数（0..15），`enhanceRemaining`=`I_ENCHANT` bits2-5 剩余强化次数（0..15，**写 0 会导致强化时提示耐久不足**），用于构造带孔位/强化耐久的测试装备以验证自动出售筛选；越界钳制到区间（负值按 0）。**已强化次数（bits6-10）/已镶嵌数（bits0-3）/强化 ID（bits11-15）由游戏维护，本接口不设置**（人工写入会造成游戏内不可能状态：实测已强化=2 且强化 ID=0 时 `ITEMSYSTEM_EnchantItem` 弹「与一般的强化卷轴不同」；首次强化游戏自写强化 ID、镶嵌自写已镶数）。只传 `{category,count}` 时行为不变。
- `rarity` 可选（缺省 -1）：指定品质档位写入 `I_TYPE` bits2-5（raw grade，读改写保留 bits0-1 与 bits6-15 类别位），0..4 = 白/绿/蓝/黄/紫，用于验证自动出售「品质」筛选；-1 = 保留 CreateItem 的随机掷级。档位→raw 映射取 `{0,4,7,10,11}`，**待真机核实**，档位不符时调整 `game_inventory_basic.inc` 的 `kRarityRawForGroup` 表即可；越界钳制到 [-1,4]（负值视同 -1）。

#### 修改金币

`POST /api/op/inventory/money`

**请求格式**：`{ "money": 99999 }`（绝对值设置，非增量）

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：经 owner 命令直写金币绝对值；Kotlin 侧 JNI 直连入口已删除，统一走 HTTP dispatch。

#### 设置属性点

`POST /api/op/character/{role}/status-point`

**请求格式**：`{ "points": 5 }`

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：经 owner 命令直写可分配属性点；Kotlin 侧 JNI 直连入口已删除，统一走 HTTP dispatch。

#### 队伍换位

`POST /api/op/party/swap`

**请求格式**：`{ "a": 0, "b": 1 }`（两个队伍槽位）

**返回格式**（票据契约，§7.10）：`{"ok":true,"ticket":N}`；原同步结果 `{"ok":true}` 经 §7.9 回取。

**注意**：经 owner 命令交换两槽位角色；Kotlin 侧 JNI 直连入口已删除，统一走 HTTP dispatch。

#### 传送/切图

`POST /api/op/movement/teleport`

**请求格式**：`{ "map_id": 20, "x": 15, "y": 10 }`（可选 `"force": true`）

**返回格式**：`{"ok":true,"state":<Map 模型>}`；落点被拒时 `{"ok":false,"error":"tile (x,y) out of map bounds WxH (force to override)"}` 或 `"tile (x,y) not walkable (force to override)"`。

**注意**：经 owner 命令传送至指定地图坐标（经 MAPCHANGE_Set + GAMESTATE_SetState(MAP_CHANGE) 官方切图状态机，在游戏主线程发起；旧的 fn_change_map 直调与 fn_set_position 同图瞬移因镜头体系断裂已废弃）。`force` 缺省为 `false`。`map_id`/`x`/`y` 均必填。**坐标语义（全 API 坐标统一瓦片）**：`x`/`y` 为**瓦片索引**；`map_id>0` 传送至目标图，`map_id=0` 表示当前图（同图重入）。

**落点校验**：默认校验落点，`force: true` 跳过。
- 地界：目标图越出静态数据 `width`/`height` 直接拒绝（引擎不校验地界，越界会把角色放到地图数据之外，表现为角色不出现且不可操作，需重进档恢复）。
- 阻挡：静态瓦片矩阵 `TILE_BLOCK_BIT`（bit3，与寻路同口径）置位时拒绝。
- 目标图静态矩阵缺失时无法校验，放行。

#### 功能生命周期

`POST /api/op/features/lifecycle`

**请求格式**：恰两个成员 `{ "id": "world_tuning", "action": "deactivate" }`；`action` 仅接受 `activate`/`deactivate`。

**返回格式**：该端点由 Host 常驻 lifecycle 控制设施以 resident route 直接处理（见 §7.6），先于 HTTP registry 接受态与 op 门控执行。成功返回 receipt：

```json
{"ok":true,"request_id":N,"revision":R,"admission":"admitted","persistence":"pending","actual":"not_submitted","error_code":0}
```

按 `GET /api/config/receipt/{id}` 轮询至 `persistence` 为 `persisted`/`failed`。成员数/字段非法 → 400 `{"ok":false,"error_code":1}`；native 未就绪 → 503；队列满 → 429；内部失败 → 500。

**注意**：`action` 写入 Host 独占的 desired `enable`（`activate`→`true`，`deactivate`→`false`），此显式写入不根据 feature 值归一化；实际 lifecycle 由 Host reconciler 在主线程帧步进推进，`api.enabled` 门禁不作用于该 resident 端点。**desired 与实际分离**：普通插件的 `want_run = enable && any(当前注册 feature=true)`；全 feature=false 时 `want_run=false` 并推进完整 deactivate，但只有一次 feature 值提交会同时派生 `enable=false`。启动 seed 与显式 lifecycle 写入可保留 `enable=true` 且全 feature=false 的状态，直到下一次 feature 提交。依赖级联/激活失败不改 `enable`。状态查询走 `GET /api/system/features`，资源占用/在途/隔离走 `GET /api/system/resources`。状态机（ARCHITECTURE.md §6.2）：

- `deactivate`：`enabled`/`installed_disabled → deactivating`，调用插件自身 `deactivate` 清理、逆序还原资源（含物理 unhook、在途归零）→ `inactive`；资源状态可在 `GET /api/system/resources` 观察为 `free`；还原失败 → `failed` + 资源 `tombstone`/隔离；
- `activate`：`inactive → resolving`，调用插件自身 `install` 初始化后按声明顺序安装资源 → 终态按 feature/desired 门禁 `enabled`/`installed_disabled`；安装失败 → `failed`（插件初始化失败不启动事务；安装中途失败逆序回滚已装子集）。

### 8.2 未实现

以下端点结构已定稿，待开发（需权限获取机制 + 端点组）：

| 路径 | 用途 | body |
|---|---|---|
| `POST /api/op/quest/accept` | 接取任务（绕过 NPC） | `{"quest_id","force":false}` |
| `POST /api/op/quest/complete` | 完成任务（无视条件） | `{"quest_id"}` |
| `POST /api/op/character/{role}/skill-point` | 设置技能点 | `{"points":N}` |
| `POST /api/op/character/{role}/skill-level` | 设置技能等级 | `{"action_id","level":N}` |
| `POST /api/op/inventory/set-slot` | 格子设物品+数量 | `{"bag","slot","itemId","count"}` |
| `POST /api/op/inventory/set-equip` | 修改装备属性 | `{"bag","slot"}`+属性参数 |
| `POST /api/op/craft/mix-direct` | 免配方机直合成 | `{"recipeId","resultCount"}` |
| `POST /api/op/combat/{role}/heal` | 回血回蓝 | `{"hp","mp"}` |
| `POST /api/op/combat/{role}/rest` | 休息恢复 | — |
| `POST /api/op/combat/{role}/revive` | 复活 | — |
| `POST /api/op/combat/{role}/hate` | 仇恨操作 | `{"targetId","value"}` |

---

## 九、debug（调试）

> **端点下线（D1-c0）**：ui-exp 实验端点 `/api/debug/exp/status`、`/api/debug/exp/1..5`、`/api/debug/exp/restore` 与其 native/Kotlin 实现、`custom`（商店返回键调试）面板面已整体删除，不再属于路由面。以下仅列当前有效路由。

`GET /api/debug/ui`

**用途**：获取调试用 UI 状态原始 JSON。

**返回格式**：`<原始 gamestate JSON>`（含全部 native 字段）

**注意**：DebugController，不走 ControllerGuard（native 未就绪时直接返回原始数据）。

---

`GET /api/debug/path?tx=&ty=`

**用途**：直接调用 `nav_bfs` 返回玩家到目标 tile 的**完整寻路结果 + 阻挡信息**（排查 BFS 导航/尸体阻挡/模块瓦片建模 vs 引擎碰撞差异的观测手段）。

**参数**：`tx`/`ty` 为目标 **tile 坐标**（非像素；tile = 像素 ÷ 16）。

**返回格式**：

```json
{ "start": { "tx": 7, "ty": 19, "x": 120, "y": 312 },
  "target": { "tx": 30, "ty": 30, "x": 488, "y": 488 },
  "found": true,
  "distance": 23,
  "path": [ { "tx": 8, "ty": 19, "dir": 3 }, "..." ],
  "nearest": { "tx": 24, "ty": 19, "distance": 18 },
  "unit_blocks": [ { "tx": 10, "ty": 19, "slot": 9, "type": 1, "hp": 0 }, "..." ],
  "static_block_count": 123 }
```

- `path`：路径 tile 序列（含每步方向 `dir`，0=下 1=左 2=上 3=右）
- `nearest`：不可达时的最近可达 tile（`found=false` 时非 null，供排查重规划 resume 格）
- `unit_blocks`：被单位占用的 tile 列表（`hp=0` 为尸体，供排查尸体阻挡）
- `static_block_count`：静态瓦片阻挡总数（全量 4096 tile 不逐一输出）

**注意**：DebugController，不走 ControllerGuard。

---

`GET /api/debug/item/raw?bag=&slot=`

**用途**（仅测试/调试）：读取槽位物品的**原始字节 + 位分解**，用于位级 A/B 实测（如一件强化、另一件镶宝石后观察哪一位段变化）。纯读取，不写任何游戏内存。

**参数**：`bag` 0..10（6..10 为扩展袋，经稳定端口 `inventory_item_ref_at` 取物）、`slot` 0..15。

**返回格式**：

```json
{"ok":true,"bag":0,"slot":14,"kind":"original","category":4,"count":1,
 "type_raw":"0x0f01","raw_grade":0,
 "count_raw":"0x00000001",
 "socket_raw":"0x24","socket_total":2,"socket_filled":4,
 "enchant_raw":"0x00c0","enchant_count":3,"enhance_low4":0,"enchant_id":0,"chaos":0,
 "note":"raw fields for bit-level verification"}
```

- `type_raw`/`count_raw`/`socket_raw`/`enchant_raw`：`I_TYPE`(0x08,u16)/`I_COUNT`(0x10,u32)/`I_SOCKET`(0x19,u8)/`I_ENCHANT`(0x1A,u16) 原始值（hex）
- 位分解：`raw_grade`=`I_TYPE` bits2-5（品质原始档）；`socket_total`/`socket_filled`=`I_SOCKET` bits4-7/bits0-3；`enchant_count`（bits6-10）/`enhance_low4`（bits2-5，**语义待实测**）/`enchant_id`（bits11-15）/`chaos`（bit0）
- `count` 为归一化数量（getter 语义），堆叠类完整值以 `count_raw` 解码为准；取不到物品→`{"ok":false,"error":"item not found"}`

**注意**：DebugController，走 ControllerGuard；bag/slot 越界→400。

---

#### 扩展背包调试端点（已删除）

> **2026-10 `inventory.bag_source` 1.1 契约迁移后，以下 `/api/debug/extension_bag/*` 与
> POST /api/extension_bag/set_bag_count 已从插件 descriptor 与路由表删除；扩展袋数据统一走
> `/api/item/inventory*`（`space=2`）。本节仅保留迁移前记录。

> 扩展背包**数据与移动**的正式操作面是 §4.1/§4.2 的原版背包 API（bag 6..10 并入）；以下端点仅服务**视图/选中**控制与内部状态诊断（`mode/selected/inspected/pending/recovery_action` 等），供开发期与控制面阶段验收使用，不构成发布操作面。编号约定与原型阶段声明见 §4.1。
> 七条 POST 命令先在 HTTP 线程校验参数；缺失、非 int32 或越界字段返回 HTTP 400。合法请求返回 `ticket`，执行结果（包括业务错误）从该票据回取，不由 HTTP 受理响应表示操作成功。

`POST /api/debug/custom-ui/components`　body `{ "open": true|false, "fill_rgb565"?: 0..65535, "alpha"?: 0..100, "page"?: 0..6, "text_subpage"?: 0|1 }`

**用途**：双面板 Debug Components 演示开关、右侧方框预览样式、左侧分类切换与文本按钮子页切换（仅 Debug 构建注册）。`open` 必填；可选 `fill_rgb565` 接受任意 0..65535 RGB565 整数，`alpha` 接受 0..100 整数，`page` 接受 0..6（当前分类：0 方框、1 文本按钮、2 箭头按钮、3 图标按钮、4 普通控件按钮（仅命中框诊断）、5 返回/导航、6 列表/主菜单专用），`text_subpage` 接受 0（纹理类）或 1（紧凑/平面）。样式、`page` 与 `text_subpage` 仅允许与 `open:true` 同发，例如 `{"open":true,"page":1,"text_subpage":1}`、`{"open":true,"fill_rgb565":63488,"alpha":100}` 或 `{"open":true,"page":1,"text_subpage":1,"fill_rgb565":63488}`；`open:false` 携带任一这些字段返回 HTTP 400。面板未打开时携带 `page`/`text_subpage` 会先排队打开，再在主线程打开后应用；已打开时只更新状态与切页，HTTP 线程不操作 UI。`text_subpage` 作用于文本按钮页：当前正在文本页时下一帧按子页重建；当前不是文本页时先保存，之后进入文本页时生效。左右面板外壳始终为黑色 RGB565 `0x0000`、透明度 60%，样式字段只影响右侧方框预览。首次打开默认分类 0、文本子页 0、`0x0000`/60；关闭后重开恢复分类与样式默认，文本子页在当前进程内保留，除非显式发送；已打开时重复 `open:true` 不带字段不重置当前样式、分类或子页。HTTP 线程仅解析并写入单个原子请求快照（open、样式、page、text_subpage 同一快照），scheduler 主线程负责打开、应用样式、切页与子页重建；多个请求按最后一个有效请求优先。合法请求返回 `{"ok":true,"queued":true}`，不会表示打开、切页或样式绘制已完成；格式/范围/重复字段错误返回 HTTP 400，Debug UI 停用返回 503。

`POST /api/debug/custom-ui/scroll`　body `{ "open": true|false }`

**用途**：独立原生滚动测试面板（owner `core.custom_ui`，仅 Debug 构建注册，Release 不提供面板）。24 行样例使用游戏 `ControlScroll` 的滚动、惯性、裁剪与原生事件树；轻触选中，高亮行附「选中」文字，底部显示原生 offset。`open:false` 或返回按钮关闭。HTTP 线程仅入队，主线程经共享 `ui_panels` 执行；最后一个请求优先。成功返回 `{"ok":true,"queued":true}`；非单字段布尔请求返回 400，插件停用返回 503；响应不表示面板已打开。

`POST /api/debug/custom-ui/help`　body `{ "open": true|false }`

**用途**：独立两栏帮助页样例（provider `debug_help`，owner `core.custom_ui`，仅 Debug 注册，Release 无该面板）。左栏装饰圆角容器内复用原生滚动列表，8 个选项提供选中高亮及「选中」文字；右栏圆角容器显示不同标题、说明和色块，仅绘制、不滚动。`open:false` 或返回按钮关闭；重开默认选中首项。HTTP 线程仅排队，所有 UI 操作在游戏主线程执行，最后一个请求优先。返回 `{"ok":true,"queued":true}` 不表示面板已经打开；仅接受单字段布尔 body（否则 400），插件停用为 503；Release 不注册该 native handler。


**用途**：扩展背包内部状态全量读取（使能/注入/控件旗标、视图模式、全部物品、pending 事务与恢复动作预测）。

**返回格式**：`{ "enabled": bool, "injected": bool, "save_panel_hook": bool, "extension_tab_button": bool, "inventory_frame_active": bool, "recovery_action": "none|complete|rollback", "state": { "mode": "original|module|exiting_module", "selected": -1|0..4, "items": [[{slot,category,count,payload(base64)}]], "pending": {...} } }`；非 world 态 `state:{}`。


**用途**：进入扩展逻辑袋视图（等价点击扩展 tab；要求背包面板已打开）。业务错误：`inventory panel not open` / `already in extension view` / `exit in progress` / `extension bag disabled` / `not in game` / `enter extension view failed`。


**用途**：退回原版背包视图。错误：`not in extension view` / `exit in progress`。

退出会直接恢复原版投影并清理扩展详情状态，不会触发同袋二次点击的袋信息面板路径；退出成功返回原版视图状态。会话未准入时按 `extension bag disabled` / `not in game` 返回业务错误。


**用途**：扩展视图内切换逻辑袋。业务错误：`not in extension view` / `bag already selected` / `select bag failed` / `extension bag disabled` / `not in game`。


**用途**：选中扩展物品并返回信息（含完整 payload）；空槽 → `{"ok":true,"item":null}`。业务错误：`bag not selected` / `not in extension view` / `slot beyond derived capacity` / `extension bag disabled` / `not in game`。


**用途**：开发期测试注入：设置扩展袋装备类型（`set_test_equipped`）。`index`/`bagType` 必填；缺失、非 int32、越界返回 400；会话未准入或当前袋内物品不适配新容量时，票据返回业务错误。


**用途**：开发期测试注入：写入扩展袋测试物品（`set_item`）。四个字段均必填；缺失、非 int32、`index`/`slot`/`category`/`count` 越界返回 400；会话未准入或 slot 超出该袋派生容量时，票据返回业务错误。

---

### 九点一、当前 controller 补充路由

以下端点已由 Kotlin controller 提供，补入冻结集合；业务响应仍以对应 controller/service
实现为准。

`GET /api/feature/autosell/config`

`POST /api/feature/autosell/config`

#### 自动出售配置（autosell）

`GET /api/feature/autosell/config` 返回当前存档配置与运行状态：

```json
{"enabled":false,"rarity":0,"enhance":0,"socket":0,"gemTier":0,"gemRange":0,
 "backpackTier":0,"badgeTier":0,"diceTier":0,"special":[],"sold":0,"failed":0,"lastScanFrame":-1,
 "slot":-1,"loadedSlot":-1,"persisted":false,"hostInstalled":false}
```

- `sold`/`failed`/`lastScanFrame` 为进程内累计值，不按存档槽清零。
- `slot`/`loadedSlot`/`persisted` 反映当前 slot-data session 与最近一次持久化状态；`hostInstalled` 反映主线程扫描宿主状态。

`POST /api/feature/autosell/config` 请求体：

```json
{"enabled":true,"rarity":1,"enhance":0,"socket":0,"gemTier":0,"gemRange":0,
 "backpackTier":0,"badgeTier":0,"diceTier":4,"special":["dice"]}
```

- `enabled` 必须为 JSON boolean；`rarity` 0..5、`enhance` 0..32、`socket` 0..16、`gemTier` 0..5、`gemRange` 0..5、`backpackTier` 0..4、`badgeTier` 0..4、`diceTier` 0..5，存在时必须为整数；`special` 必须为字符串数组，元素仅允许 `backpack`、`normalSeal`、`dice`。字段缺失时按 `false`/`0`/`[]` 处理。
- `backpackTier`/`badgeTier`/`diceTier` 是新的权威分档字段；`special` 仅作旧客户端兼容，缺失 tier 时按 `backpack→4`、`normalSeal→1`、`dice→4` 回退。
- 类型、范围或 `special` 元素非法返回 400；JSON 非法返回 400 `bad request`。
- 当前无活动存档 session 时返回 409 `config rejected (no active save session)`，不修改运行时配置。
- 成功时返回与 GET 相同的状态 JSON；配置立即应用到运行时扫描，并按当前存档 sidecar `autosell` v2 持久化。设置页/游戏内面板的修改走同一提交路径，面板在返回/关闭时提交。

`GET /api/world/map/distance`

`GET /api/system/tables/{table}/search`

`GET /api/system/tables/text`

`GET /api/debug/path`

`GET /api/debug/item/raw`

`POST /api/debug/settings-ui/inject`

`GET /api/debug/settings-ui/status`

`POST /api/debug/settings-ui/restore`

`POST /api/debug/settings-ui/open-option`

`POST /api/debug/settings-ui/open-panel`

> 上述四条 settings-ui POST 端点与 `POST /api/debug/custom-ui/components` 同属调试端点：
> HTTP 线程只把动作入队到游戏主线程帧任务，立即返回 `{"ok":true}`；UI/面板的 open/close/inject
> 与快照一律在游戏线程执行，不返回同步业务结果。


**用途**：卸下指定扩展逻辑袋。`bag` 必填；缺失或超出 6..10 返回 400 `bag required (6-10)`。业务错误：`bag not empty` / `no space` / `persist failed` / `unequip failed` / `bag not equipped` / `extension bag disabled` / `not in game`。

---

## 十、部署形态差异

| 项 | 手机版（LSPosed 模块） | 服务器版（LSPatch 集成） |
|---|---|---|
| 数据获取 | 同进程 Hook | 同进程 Hook（LSPatch 注入） |
| API 访问 | 监听 0.0.0.0，局域网 Wi-Fi IP | Waydroid NAT，需端口转发 |
| minSdk | Android 8.1+（Zygisk-LSPosed；LSPatch/NPatch 集成受加载器自身下限约束，官方为 Android 9+） | 随游戏 targetSdk 29 |
| 静态数据 | JSON 库随模块打包 | JSON 库随集成 APK 打包 |
