# 静态数据 raw 基线方案（实施契约）

状态：Phase 3 完成（最终形态）。raw 表/文本/图/eventdata 为唯一运行时数据源；
HTTP/JSON 仅输出；无票据、无全局 maps/events JSON；旧 JSON 注入 JNI 面已删除。
替代 `dynamic/` 的整表 JSON 懒解析。

## 目标

- 不引入 SQLite。
- 原版预解析为 raw 基线；变体按内容哈希复用，变化资源才解析。
- 内部游戏主线程领取表时直接读取；HTTP 单表/文本/事件/单图在 HTTP 线程从已准备
  raw 直读（无票据，无全局 maps/events JSON）。
- 游戏帧队列只服务帧准备状态机：game/text/event LZMA 原子解码、切表/地图游标
  分片、native root materialize 与激活；无全量投影任务。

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
  native/                   # native static_raw root（materialize 产物，见下）
```

无 `json/` 投影缓存目录：JSON 投影一律由调用线程按需生成，只存内存
（`StaticData.cache` 上限 64 条），不落盘。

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

### 单张表（HTTP 线程直读）

```
GET /api/system/tables/NAME
  -> DataController.table：RawStaticData.preparedTable（manifest 条目 + blob 直读）
  -> RawStaticDataJson.tableJson 生成表 JSON，同步返回
  -> 未准备 503 `static data not ready`；未知表 404
```

内部 Kotlin 读取（`StaticData.read`，调用线程直接生成，不落盘）：

```
StaticData.read("tables/NAME.json")
  -> 内存缓存命中（ConcurrentHashMap，上限 64 条）：返回
  -> RawStaticData.readJson：active/基线 manifest 查 NAME，blob 直读生成 JSON
  -> 只生成这一张表的 JSON；QUESTS 之外无 asset 回退，raw 未准备返回 null
```

- 表 JSON schema 与现有 `static-data/tables/<NAME>.json` 完全一致。
- JSON 生成时按 `TEXT_ID_FIELDS`（18 张表，映射与 `scripts/data/export_tables.py`
  逐项一致，由 `scripts/data/check_text_fields.py` 对拍）注入 `text_<offset>`。

### 文本

- `text/<lang>.bin` 是原始 memorytext blob（u32 count + count*3 offsets + UTF-8）。
- `textJson(lang)` 直接按需生成 `text/<lang>.json`，只在调用线程内存中构建，
  不写任何磁盘缓存。
- 文本 hash 与基线相同则直接读基线 blob。
- 无启动期表回退：`static-fallback/` 仅保留 `tables/QUESTS.json`（QUESTS 是
  Kotlin 派生消费的富化数据，不在 100 表 catalog，raw 无对应切表）；其余路径
  raw 未准备时读取方拿 null，HTTP 端点返回 503 not-ready。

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
  `source_hash`。基线 `container_hash` 命中直接复用基线 qmap，不解码源。
- Phase 2B 起 maps 与 tables/text 同语义：`mapJson`/`mapExitsJson`/`mapListJson`/
  `mapDetailJson` 在 HTTP 线程从已准备 raw（manifest blob）直接生成单图响应；
  `maps/tiles.json`、`maps/exits.json` 全量投影与票据路径删除，不写 `reverse/`
  与任何 map 缓存。未准备返回 503，未知 map id（基线/运行时 manifest 均未登记）
  返回 404。无出口的已准备图返回空 `exits` 数组（旧 exits.json 只收录有出口图，
  该场景旧端点 404）。
- 地图列表/详情从已准备 MAPINFOBASE raw 生成，schema 与旧 native core.data
  响应逐字段一致（list 的 map_id 为 u16[0] 即 text_id；detail 0-415 按记录下标，
  其余按 text_id 反向匹配）。

### native raw root（Phase 2B）

帧准备流程 materialize 到 `qol/static-data/raw/native/` 并激活：

```
qol/static-data/raw/native/
  .files.json               # materialize 清单（relPath → 期望 blob hash）
  tables/<NAME>.bin         # 基线 manifest 全部 100 张 raw 表
  text/zh-Hans.bin
  maps/m<id>.qmap           # 416 图
```

- 数据文件共 517 个：100 表 + text/zh-Hans.bin + 416 图；`.files.json` 为清单
  marker。
- materialize 分两遍（`RawStaticDataFrames.nativePass`，日志 `pass=0/1`）：
  pass 0 基线兜底遍在启动早期即落盘并激活，全部走基线 blob，不依赖任何游戏
  LZMA 解码（native world_teleport 等消费方立即就绪）；pass 1 变体就绪遍在
  变体解码推进后按清单增量重写差异文件并重新激活（set_root 幂等清缓存）。
- 由 `RawStaticDataFrames` 的 NATIVE_FILES/NATIVE_ACTIVATE 阶段在游戏帧内落盘
  （25ms 软预算跨帧）并调用 `nativeSetStaticRawRoot` 激活 native `static.data`；
  失败按帧重试。
- 快路径：`.files.json` 与当前 manifest 哈希一致且文件齐全时零重写；
  激活调用每次进程启动仍执行（native 侧 set_root 清缓存）。
- native 消费方（world_teleport 的 map_info/tiles、save_backup map names）经
  static_raw root 读取；无任何 JSON 注入面（core.data catalog、tiles/exits
  注入缓存均已删除）。

### 事件

- `eventdata.bin` 原始 blob；事件 JSON 仍由 `EventParser` 生成。
- Phase 2B 起 story-events 同样 HTTP 线程直读（`RawStaticData.eventsJson`，
  single-flight 构建一次后复用内存缓存）；不写 `reverse/events.json`，不走票据。
- 事件 raw 的 hash 与基线相同则复用基线 blob，不重复解码。

## 变体复用

- 变体身份：`sha256(game.dat 源 + memorytext_zhhans 源 + memorytext_en 源 + eventdata 源)`，不解码。
- 资源复用：表/地图/文本按各自 hash；不是按变体整体。
- 表级变化：新 hash、新 blob；未变表继续指向基线。
- 地图按单图 hash；文本按整 blob；事件按 eventdata hash。
- decoded 源按源 hash 缓存，切换变体可复用。

## 组件边界

- `RawStaticData`：raw manifest/blob 定位、变体懒建、prepared-only 直读
  （preparedTable/preparedMap/knownMap）与 native root materialize 清单。
- `RawStaticDataFrames`：游戏帧准备状态机——GAME/TEXT/EVENT（每帧至多一个 LZMA
  原子阶段）、TABLES/MAPS 游标分片、native root materialize 与激活；里程碑
  （PROGRESS_TABLES/PROGRESS_ALL）由 `StaticDataFrames` 消费。
- `StaticDataFrames`：native `infra::scheduler` logic-pre 帧驱动入口（JNI 绑定
  `com/inotia4/qol/StaticDataFrames#onGameFrame(J)V`）；onGameFrame 只推进 raw
  准备状态机；表准备里程碑（PROGRESS_TABLES）触发的 map names / item / quest
  派生刷新在后台单线程（`qol-static-derived`）串行执行，不占游戏帧。
- `RawStaticDataJson`/`RawMapJson`：HTTP 线程 JSON 直读投影（tables/text/events/maps），
  只读已准备 raw，不解码、不落盘、不注入 native、不走票据；events 构建有
  single-flight 锁。
- `EventParser`：story-events 投影器，按表序（47/51/59/60/61/63）从 game.dat
  容器单表切片读取，不做全量切表。
- `StaticData`：读取入口，读 `tables/<NAME>.json`、`text/<lang>.json` 与
  QUESTS 派生回退（`static-fallback`）；maps 全局投影读取路径已删除。
- `DataController`：全部静态数据读端点 HTTP 线程直接返回；raw 未准备 503
  `static data not ready`，未知表/语言/地图 404。
- `ModuleRuntimeBootstrap`：调用 `RawStaticData.start` 与 `StaticDataFrames.start`；
  启动后台不做任何解码，不恢复任何缓存。

## 删除/迁移（Phase 2B 完成）

- 删除 `DynamicStaticData`（MapTask、maps deferred 票据、`restoreCachedMaps`、
  injectCachedMaps、`.variant`/ready marker、maps/events 磁盘缓存、requestMaps*）
  与 `StaticDataTicketStore` 静态票据表；帧驱动迁移至 `StaticDataFrames`。
- 删除 maps/reverse/tables/text/json 旧缓存的一次性迁移逻辑与 `.schema` 标记
  （无运行时读取方，旧缓存残留无害）。
- 删除 `ConfigApiService.applyTiles`/`ModuleRuntimeBootstrap.refreshTiles`/
  `refreshWorldMapExits`（全局 tiles/exits JSON 依赖）。
- 保留 QUESTS 派生（`static-fallback/tables/QUESTS.json` + buildQuestStaticData）；
  QUESTS 不在公开 catalog（Phase 2B 起 catalog 为基线 manifest 全部 100 张 raw 表）。
- 保留 `MapParser`、`EventParser` 作为 JSON 投影器。
- 旧 `apk/static-data/json` 仅作为离线参考，不再作为运行时必需输入。

## 删除/迁移（Phase 2C 完成）

- 删除 native `plugins/core.data/plugin.cpp` 的全部 HTTP endpoints（12 条）、JSON
  asset catalog（`g_assets`、begin/finish/cancel/set_asset 导入 API）、
  `maps/tiles.json` 兼容回退与 map cache；插件只剩 `static.data` capability，
  数据源唯一为 raw root。
- 删除 `nativeCoreDataBegin/Asset/Finish/Cancel/SetAsset` JNI 与 Kotlin external
  声明、`CoreDataAssets.kt`、`RawStaticData.ensureCatalog`（raw 不再依赖 native
  catalog manifest 注入）；`json.cpp` 退出生产编译（仅 static_raw_tests 旧 JSON
  对拍使用）。
- 从 native 冻结路由集合删除 core.data 的 12 条路由事实（`core.data/routes.inc`
  删除、同步脚本 counts 更新）；`DataController` 的 help/download/download 占位
  改为 Kotlin 直返 501。

## 删除/迁移（Phase 3 完成，最终形态）

- 删除 `game_tiles` 静态 JSON 缓存整体（`set_static_tiles`/`static_tiles_*` 读取面）、
  `nativeSetTilesData` JNI 与 Kotlin external：`nav_tiles()` 统一回退运行时游戏内存
  （删除前无注入时即此行为，无行为变化）；world teleport 的非 force 落点校验随之
  移除（数据源已不存在，删除前注入缺失时即恒放行），落点合法性由 `world_teleport`
  插件经 `static.data` 选点保证；world_read 的 `build_tiles_json`（无调用方）删除。
- 删除 `nativeSetWorldMapExits` JNI 与 Kotlin external、`world_port_set_map_exits_json`
  注入面：world port 的 `exits_json` 槽保留（契约不变），恒返回空出口数组（删除前
  无注入时即此行为）；指定图静态出口由 raw qmap 承担（`static.data` capability，
  HTTP 侧 `/api/world/maps/{id}/exits`）。
- `TEXT_ID_FIELDS` 补齐至 18 张表（HELPTEXTBASE/TEXTDATABASE/TIPBASE/ACTDATABASE/
  STATUSBASE/CONDITIONBASE/BUFFDATABASE/CHOICEBASE），与 `export_tables.py` 映射
  逐项一致；`scripts/data/check_text_fields.py` 对拍 Kotlin 映射、离线导出映射与
  离线表 JSON 的 `text_<offset>` 内容（raw 重导出逐记录比对）。
- `RawStaticDataFrames` 的 `raw native blob missing` 保持 warn（清单 blob 缺失时
  按帧重试，超限跳过并 error），无调试噪音。

## 验收

- 冷启动只在游戏帧内解码（每帧至多一个 LZMA 原子阶段，切表/地图按游标分片）；
  不解析全量表 JSON，无启动后台解码。
- 单表/文本/story-events/maps（list/detail/tiles/exits）HTTP 直接返回，无 ticket；
  raw 未准备 503 `static data not ready`，未知表/语言/地图 404。
- 变体相同表/地图/文本复用基线，不写新 blob；同变体重启走免解码快路径，
  native root materialize 零重写。
- 变体变化表只生成新 blob，不重写其他资源。
- 帧准备完成后 native root（tables/100 + text/zh-Hans + maps/416，共 517 个数据
  文件）materialize 并调用 `nativeSetStaticRawRoot` 激活；日志可见
  `static raw root activated`（pass=0 基线兜底、pass=1 变体就绪各一次）。
- `static-fallback/` 仅含 `tables/QUESTS.json`；无 MAPINFOBASE 等启动期表回退。
- 不再生成/读取 `maps/tiles.json`、`maps/exits.json`、`reverse/events.json` 文件；
  `static-data` 运行时缓存不再需要 16MB 全量 JSON 导入。
- 无旧 JSON 注入面：`NativeBridge.kt` 无 `nativeSetTilesData`/`nativeSetWorldMapExits`
  死 external，native 无 `set_static_tiles`/`world_port_set_map_exits_json` 注入缓存
  （`check_jni` 通过）。
