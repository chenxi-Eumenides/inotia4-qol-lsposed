# 静态数据 raw 基线方案（实施契约）

状态：实施中。替代 `dynamic/` 的整表 JSON 懒解析。

## 目标

- 不引入 SQLite。
- 原版预解析为 raw 基线；变体按内容哈希复用，变化资源才解析。
- 内部游戏主线程领取表时直接读取；HTTP 单表只返回 ticket，解析由游戏帧票据任务执行。
- 帧队列只服务批量任务：全量 maps、events、可选全量文本。
- 旧 JSON 仍是读取方兼容层，按需生成，不再全量导入 native。

## 存储布局

### 模块内置基线

```
module/app/src/main/assets/static-raw/base/
  manifest.json
  tables/<TABLE>.bin        # 游戏原始表 blob：u32 count + u16 size + body
  text/zh-Hans.bin          # 解码后的 memorytext 原始 blob
  text/en.bin
  maps/m<id>.qmap           # QMAP1
  maps/index.bin            # QMIX1：416 图偏移索引，主读取路径
  eventdata.bin             # 解码后的 eventdata 原始 blob
```

`maps/index.bin`：`QMIX1` + u32 count + count×{u32 map_id,u32 offset,u32 size} + QMAP1 拼接；
manifest 的每个地图条目带 `index_offset/index_size`，并新增 `maps_index` hash 条目。

`manifest.json`：

```json
{
  "schema": 1,
  "base": "original-v1.3.2",
  "assets": {
    "tables/ITEMDATABASE": {
      "hash": "<sha256(table blob)>",
      "table_index": 13,
      "record_count": 1018,
      "record_size": 0
    },
    "text/zh-Hans": {"hash": "<sha256(text blob)>", "count": 0},
    "maps/m0": {
      "hash": "<sha256(qmap)>",
      "source_hash": "<sha256(decoded map source)>",
      "container_hash": "<sha256(compressed map asset)>",
      "width": 0, "height": 0, "blocking_count": 0, "exit_count": 0
    },
    "eventdata": {"hash": "<sha256(eventdata blob)>", "record_count": 0, "record_size": 10}
  }
}
```

### 运行时

```
qol/static-data/raw/
  active.json               # 当前变体 manifest（原子 rename）
  variants/<variant>.json   # 变体 manifest
  blobs/<sha256>            # 变体独有 raw blob
  decoded/<source-sha>      # 解码后的 game/text/event/map 源缓存
  json/<blob-sha>/...       # JSON 投影缓存
```

`active.json` / `variants/*.json`：

```json
{
  "schema": 1,
  "variant": "<sha256(game+zh+en+eventdata 源)>",
  "series": "unknown",
  "assets": {
    "tables/ITEMDATABASE": {
      "hash": "<sha256>",
      "source": "variant",
      "table_index": 13,
      "record_count": 1024,
      "record_size": 23
    },
    "tables/MONDATABASE": {"hash": "...", "source": "base"},
    "maps/m0": {"hash": "...", "source": "base", "source_hash": "..."}
  }
}
```

- `hash` 是复用依据；`source` 只做统计。
- 变体 blob 写 `blobs/<hash>`；基线 blob 直接读 assets。
- 变体 manifest 缺失时按请求资产懒建；写入临时文件后 rename。
- 覆盖安装其他变体时，已有 hash 直接复用。

## 读取语义

### 单张表（HTTP 票据）

```
GET /api/system/tables/NAME
  -> {"ok":true,"ticket":N}（HTTP 线程只登记，不解析）
  -> 游戏帧 TicketTask: RawStaticData.tableJson / 缓存 + native 注入
  -> GET /api/system/tickets/N -> state=done, result=表 JSON
```

内部 Kotlin 读取（`StaticData.read`，游戏主线程）仍可直接生成：

```
StaticData.read("tables/NAME.json")
  -> json/<hash>/tables/NAME.json 命中：返回
  -> active manifest 查 NAME
  -> 缺失：解码 game.dat，切出 table blob，算 hash
       hash 在 base manifest：source=base，不复制
       否则：写 blobs/<hash>，source=variant
  -> 只生成这一张表的 JSON
  -> 写 json/<hash>/tables/NAME.json
  -> nativeCoreDataSetAsset("tables/NAME.json", payload)
  -> 返回 payload
```

- 内部调用线程直接读取；HTTP 路径使用票据，不在此同步执行。
- 表 JSON schema 与现有 `static-data/tables/<NAME>.json` 完全一致。
- JSON 生成时按既有 `TEXT_ID_FIELDS` 注入 `text_<offset>`。

### 文本

- `text/<lang>.bin` 是原始 memorytext blob（u32 count + count*3 offsets + UTF-8）。
- `textJson(lang)` 直接按需生成 `text/<lang>.json`，缓存到 `json/<hash>/text/<lang>.json`。
- 文本 hash 与基线相同则直接读基线 blob。
- 启动期仅 `MAPINFOBASE` 一张表用于 map names 回退；`static-fallback/` 只保留
  `tables/MAPINFOBASE.json` 与 `tables/QUESTS.json`，其余旧 JSON 已删除。

### 地图

- 单地图 raw 为 `QMAP1`：

```
magic "QMAP1" (5 bytes)
u8 width
u8 height
u16 blocking_count
u8 matrix[4096]
u16 exit_count
exit_count * { u8 x, u8 y, u8 target_x, u8 target_y, u8 target_map_id }
```

- 单地图按 `container_hash`（assets 压缩文件）先行复用；未命中才解码并计算
  `source_hash`。`maps/tiles.json`、`maps/exits.json` 只作为全量投影，由帧任务生成。
- 单地图读取不生成全量 maps JSON。

### 事件

- `eventdata.bin` 原始 blob；事件 JSON 仍由 `EventParser` 生成。
- `reverse/events.json` 属于批量投影，帧任务生成；HTTP 首请求返回 ticket，完成经 tickets 回取。
- 事件 raw 的 hash 与基线相同则复用基线 blob，不重复解码。

## 变体复用

- 变体身份：`sha256(game.dat 源 + memorytext_zhhans 源 + memorytext_en 源 + eventdata 源)`，不解码。
- 资源复用：表/地图/文本按各自 hash；不是按变体整体。
- 表级变化：新 hash、新 blob；未变表继续指向基线。
- 地图按单图 hash；文本按整 blob；事件按 eventdata hash。
- decoded 源按源 hash 缓存，切换变体可复用。

## 组件边界

- `RawStaticData`：raw manifest/blob/JSON 投影、直接表/文本读取、变体懒建。
- `DynamicStaticData`：帧驱动、票据任务与批量任务（maps/events）；HTTP 单表通过 `StaticDataTicketStore` 投递到帧队列。
- `StaticData`：读取入口，优先 `RawStaticData`，最后才回退内置 JSON。
- `CoreDataAssets`：只初始化 native catalog（begin 0/0 + finish），导入 `manifest.json`；不再全量导入。
- 运行时 `static-data/raw/.schema` 做一次性升级迁移；旧 maps/events 缓存带 `.variant` 标记，
  进程重启/变体切换时只重新注入 native 或重新生成，不把旧文件误判 ready。
- `DynamicStaticData.start` 启动帧驱动，MAPINFOBASE 失败后每 120 帧重试（最多 8 次）；
  缓存 maps 且变体一致时 `restoreCachedMaps` 在 native catalog 初始化后恢复 tiles/exits，
  不等待 HTTP 首次请求。
- `DataController`：所有静态数据读请求立即返回 ticket；生成/注入由帧票据任务或批任务完成。
- `ModuleRuntimeBootstrap`：调用 `RawStaticData.start`；启动期只尝试 MAPINFOBASE（map names 回退/重试），不解析全量表。

## 删除/迁移

- 删除 `DynamicStaticData` 的 BaseTask/TableTask/LazyTableTask/TextTask 与懒组。
- 删除 `.ready`/`.ready-maps`/`.ready-events` 整体签名逻辑。
- 删除 `CoreDataAssets` 的全量资产遍历导入。
- `StaticData` 不再依赖 `DynamicStaticData.read` 的表队列。
- 保留 `MapParser`、`EventParser` 作为 JSON 投影器。
- 旧 `apk/static-data/json` 仅作为离线参考，不再作为运行时必需输入。

## 验收

- 冷启动不解析全量表；仅 native catalog 初始化 + MAPINFOBASE 例外（失败回退内置 JSON）。
- 单表 HTTP 立即返回 ticket；票据 done 后 result 为完整 JSON，不再使用 HTTP pending 语义。
- 变体相同表/地图/文本复用基线，不写新 blob。
- 变体变化表只生成新 blob，不重写其他资源。
- maps/events 批量生成，首请求返回 ticket，完成经 tickets 回取。
- `static-data` 运行时缓存不再需要 16MB 全量 JSON 导入。
