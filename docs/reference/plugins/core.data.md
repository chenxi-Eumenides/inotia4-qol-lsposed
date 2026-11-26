# `core.data` 插件

## 1. 作用与 owner 定位

`core.data` 是静态地图数据 provider 插件，注册 ID 为 `core.data`、版本 `0.1.0`；只提供窄 `static.data` capability（地图名、出口、地图宽高、64×64 通行矩阵）。Phase 2C 起插件没有 HTTP endpoints，也不持有任何 JSON 资产 catalog：静态数据的 HTTP 读端点由 Kotlin `DataController` 在 HTTP 线程从已准备 raw 直接投影返回，插件数据源是 Kotlin `RawStaticDataFrames` materialize 并经 `nativeSetStaticRawRoot` 激活的 raw root（`module/app/src/main/cpp/plugins/core.data/plugin.cpp`；`module/app/src/main/cpp/plugins/core.data/static_raw.h`）。

## 2. 功能面

descriptor 不注册任何 HTTP route（`http_endpoint_count=0`，`routes.inc` 路由事实已删除）；feature 面保留一个 hidden toggle（`core.data.catalog`，生命周期占位，callback 恒 ok）。对外只 provides `static.data` 1.1（`QolStaticDataApi`）：

| 函数 | 语义 |
|---|---|
| `map_name(map_id, out, capacity, out_size)` | MAPINFOBASE raw 记录 → zh-Hans 文本名（UTF-8，无 NUL 结尾） |
| `map_exits(map_id, out, capacity, out_count)` | qmap 出口区（`{x, y, target_map_id, target_x, target_y}`） |
| `map_info(map_id, out)` | 逻辑宽高（瓦片列数/行数） |
| `map_tiles(map_id, out_tiles, capacity, out_size)` | 4096 字节 64×64 通行矩阵（`kStaticMapTileDim=64`，bit3=不可通行） |

错误归类（`contracts/result.h`）：输出指针/容量非法 → `kQolErrInvalidArgument`；raw root 未激活（Kotlin 帧准备尚未完成）→ `kQolErrNotReady`；root 已激活但该地图缺失或解析失败 → `kQolErrNotFound`；出口命中但容量不足 → `kQolErrBlocked` 并写回实际出口数（`plugin.cpp` 的 static API 实现；`static_raw.cpp`）。

## 3. 数据源与激活时机

- 唯一数据源是 raw root：`<root>/tables/MAPINFOBASE.bin`、`<root>/text/zh-Hans.bin`、`<root>/maps/m<id>.qmap`，布局见 `static_raw.h`（docs/refactor/static-data-raw.md §存储布局）。
- Kotlin 侧 `RawStaticDataFrames` 在游戏帧内完成 raw 准备后 materialize 到 `qol/static-data/raw/native/` 并调用 `nativeSetStaticRawRoot` 激活；`set_root` 清空 native 缓存，激活前所有 static.data 读取返回 NotReady（`bridge/native/gamebridge_core_data.cpp`；`RawStaticDataFrames`）。
- 插件不再读取任何 JSON 资产：`g_assets` catalog、`begin/finish/cancel/set_asset` 导入 API、`maps/tiles.json` 兼容回退与 map cache 均已删除（Phase 2C）。

## 4. 使用的模块功能与消费者

- **Requires**：无 requires、无 optional requires（无 HTTP endpoints 后不再依赖 `http.registry`/`http.dispatch`）。
- **Ports**：无 Game Host port requirement。
- **Consumers**：`world_teleport`（required，用 `map_info`/`map_tiles` 选落点）与 `custom_map`（optional require，用 `map_name` 显示地图名）经 capability registry 消费 `static.data`（`plugins/world_teleport/plugin.cpp`；`plugins/custom_map/plugin.cpp`、`plugins/custom_map/ui/panel.cpp`）。
- HTTP 静态数据读端点（maps list/detail/tiles/exits、tables、text、story-events）owner 是 Kotlin `DataController`：raw 帧准备未完成返回 503 `static data not ready`，未知表/语言/地图 404（`module/app/src/main/java/com/inotia4/qol/api/controller/DataController.kt`；API 契约见 [API 参考 §3.3、§7.4–§7.5](../../reference/api-reference.md)）。

## 5. 职责范围与边界

- `core.data` 只拥有静态地图 raw 读取能力；实时地图事实及移动归 `core.world`，`core.data` 不读取 live 游戏状态（目标归属见 `ARCHITECTURE.md` §5.2）。
- 本插件不拥有静态数据资产的原始 APK 来源，也不做解码、切表或 JSON 投影；HTTP response schema 归 [API 参考](../../reference/api-reference.md)。

## 6. 生命周期

`plugin_install` 发布 `static.data` API；`plugin_deactivate` 清空 sdk 指针。raw root 的准备/激活与插件生命周期解耦：`nativeSetStaticRawRoot` 由 Kotlin 帧驱动调用，不经过插件 install/deactivate。

## 7. 文件地图

| 子职责 | 文件 | 关键事实 |
|---|---|---|
| descriptor、static.data 实现、生命周期 | `module/app/src/main/cpp/plugins/core.data/plugin.cpp` | 错误归类与四个 static API；install/deactivate/status；无 HTTP endpoints |
| raw root 读取器 | `module/app/src/main/cpp/plugins/core.data/static_raw.cpp`、`static_raw.h` | root 布局、懒加载缓存、set_root 清缓存 |
| 静态数据 capability contract | `module/app/src/main/cpp/contracts/static_data.h` | capability/version、瓦片常量与 map_name/map_exits/map_info/map_tiles API |
| JNI 激活/解码/帧驱动 | `module/app/src/main/cpp/bridge/native/gamebridge_core_data.cpp` | `nativeSetStaticRawRoot`、`nativeDecodeGameResource`、`nativeDynamicFrameStart/Stop` |
| raw 定位与帧准备（Kotlin） | `module/app/src/main/java/com/inotia4/qol/RawStaticData.kt`、`RawStaticDataFrames` | raw manifest/blob、native root materialize 清单 |
| HTTP 直读投影 | `module/app/src/main/java/com/inotia4/qol/api/controller/DataController.kt`、`raw/RawStaticDataJson.kt`、`raw/RawMapJson.kt` | 静态数据读端点 raw 直读，503/404 归类 |
| API schema 权威 | `docs/reference/api-reference.md` | 静态地图 §3.3、静态表与占位端点 §7.4–§7.5 |
