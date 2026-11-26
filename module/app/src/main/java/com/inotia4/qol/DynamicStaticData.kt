package com.inotia4.qol

import android.content.Context
import android.os.SystemClock
import com.inotia4.qol.dynamic.MapParser
import com.inotia4.qol.service.info.NativeHttpQuery
import java.io.File

/**
 * 帧驱动入口与 maps 批量投影（Phase 1 保留，Phase 2 迁移 raw 直读）。
 *
 * JNI 契约：native `nativeDynamicFrameStart` 固定绑定
 * `com/inotia4/qol/DynamicStaticData#onGameFrame(J)V`（gamebridge_core_data.cpp），
 * 类名与静态签名不能改。onGameFrame 每帧先驱动 [RawStaticDataFrames] 完成
 * 表/文本/eventdata 的解码与切表（启动后台线程不做游戏 LZMA 解码），准备完成当帧
 * 在帧内刷新 map names / item / quest 派生数据；随后推进 maps 批量投影队列
 * （tiles/exits + 票据回取，Phase 2 再迁移）。
 *
 * 旧 EventTask / events 票据 / `reverse/events.json` 缓存已删除：story-events 由
 * `RawStaticData.eventsJson` 在 HTTP 线程直接生成。单表/文本不进帧队列。
 */
object DynamicStaticData {
    private const val ROOT = "static-data"
    private const val MAP_ASSET_DIR = "common/game_res"
    private val MAP_ID_FILE = Regex("""^m(\d+)\.dat\.jpg$""")
    private const val FRAME_BUDGET_MS = 25L
    private const val MAPS_PER_STEP = 1
    private const val MAPS_VARIANT = "maps/.variant"

    @Volatile private var appContext: Context? = null
    @Volatile private var driverActive = false
    private val lock = Any()
    private val queue = ArrayDeque<StepTask>()
    private var active: StepTask? = null
    private var mapsQueued = false
    private var mapsInjected = false
    // deferred 票据（maps tiles/exits）：批任务完成后在帧内回取响应写回票据。
    private val mapsDeferredTickets = ArrayList<Pair<Long, String>>()

    fun cacheDir(context: Context): File? {
        val root = QolPaths.root(context) ?: File(context.filesDir, "qol")
        val dir = File(root, ROOT)
        return if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) dir else null
    }

    fun cacheFile(context: Context, path: String): File? {
        val dir = cacheDir(context) ?: return null
        val file = File(dir, path)
        return if (file.isFile) file else null
    }

    /**
     * maps 批量投影产物读取（`maps/` 前缀）；产物缺失时触发帧任务并返回 null。
     * 单表/文本由 RawStaticData JSON 直读（StaticData.read 前置路径），不经此队列。
     */
    fun read(context: Context?, path: String): String? {
        if (context == null || !path.startsWith("maps/")) return null
        val file = cacheFile(context, path) ?: run {
            requestMaps()
            return null
        }
        // 磁盘文件存在不代表属于当前变体；标记不一致时按未就绪处理并重新生成，
        // 避免 Kotlin 读取旧变体的 maps 投影。
        if (!mapsMarkerMatches(context)) {
            requestMaps()
            return null
        }
        return try {
            file.readText(Charsets.UTF_8)
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic static-data read failed: $path")
            null
        }
    }

    /**
     * API 触发批量投影：全量地图。
     *
     * 进程重启后 native core.data 是空目录，磁盘上的 maps JSON 不能直接算 ready；
     * 变体标记命中时只重新注入 native（不重新解析），否则清掉旧投影并重新生成。
     */
    fun requestMaps() {
        val app = appContext ?: return
        synchronized(lock) { requestMapsLocked(app) }
        ensureDriver()
    }

    /**
     * deferred 票据入口（HTTP 线程只调用本方法）：登记票据并排队分派任务；帧线程内
     * 若投影已 ready 直接回取响应完成票据，否则挂到当前/下一次 [MapTask]，任务完成
     * 注入 native 后在帧内统一回取。多个并发请求按 (id, path) 列表收尾，
     * requestMapsLocked 的 queued/injected 判重保证不重复生成。
     */
    fun requestMapsForTicket(path: String): Long {
        val id = StaticDataTicketStore.register()
        synchronized(lock) {
            queue.addLast(TicketTask(id) { dispatchMapsTicket(id, path) })
        }
        ensureDriver()
        return id
    }

    /** 帧线程：投影 ready 则直接回取响应；否则挂 deferred 并触发批任务，返回 null 挂起票据。 */
    private fun dispatchMapsTicket(id: Long, path: String): String? {
        val app = appContext ?: throw IllegalStateException("module context not attached")
        if (isMapsReady()) return NativeHttpQuery.get(path)
        synchronized(lock) {
            mapsDeferredTickets.add(id to path)
            requestMapsLocked(app)
            if (mapsInjected && isMapsReadyLocked(app)) {
                mapsDeferredTickets.remove(id to path)
                return NativeHttpQuery.get(path)
            }
        }
        return null
    }

    /**
     * 批任务完成后帧内回取 deferred 响应（maps tiles/exits，经 native query 读取）。
     */
    private fun completeDeferredTickets(list: List<Pair<Long, String>>) {
        for ((id, path) in list) {
            try {
                StaticDataTicketStore.complete(id, NativeHttpQuery.get(path))
            } catch (t: Throwable) {
                LogFile.warn(LogDomain.HTTP, "deferred static-data ticket $id failed: $path")
                StaticDataTicketStore.fail(id, t.message?.takeIf { it.isNotEmpty() } ?: "batch result unavailable")
            }
        }
    }

    private fun failDeferredTickets(list: List<Pair<Long, String>>, message: String) {
        for ((id, _) in list) StaticDataTicketStore.fail(id, message)
    }

    private fun requestMapsLocked(app: Context) {
        if (mapsQueued || mapsInjected) return
        val cache = cacheDir(app) ?: return
        val tiles = File(cache, "maps/tiles.json")
        val exits = File(cache, "maps/exits.json")
        if (tiles.isFile && exits.isFile) {
            val expected = RawStaticData.currentVariantId(app)
            if (expected != null && readMarker(cache, MAPS_VARIANT) == expected) {
                if (injectCachedMaps(tiles, exits)) {
                    mapsInjected = true
                    return
                }
            }
            File(cache, "maps").deleteRecursively()
        } else if (tiles.exists() || exits.exists()) {
            // 只有半套产物时不能留下旧 ready 文件，否则 API 会跳过 pending。
            File(cache, "maps").deleteRecursively()
        }
        mapsQueued = true
        queue.addLast(MapTask(app))
    }

    /**
     * 把票据 action 投递到现有帧队列（复用 [onGameFrame]/`infra::scheduler`，不新建
     * 线程或定时器）。action 在游戏主线程执行，返回结果 JSON 则票据 done；返回 null
     * 表示 deferred（票据由批任务收尾）；抛异常则票据 failed。
     */
    fun enqueueTicket(id: Long, action: () -> String) {
        synchronized(lock) { queue.addLast(TicketTask(id, action)) }
        ensureDriver()
    }

    /**
     * 启动期恢复已落盘且变体一致的 maps 投影到 native core.data：进程重启后 native
     * catalog 为空，若只在 HTTP 首次请求时注入，world_teleport 等 native 消费方会先
     * 看到 not_found。只读缓存、不解析；标记不一致时留给首次请求重新生成。
     */
    fun restoreCachedMaps(context: Context) {
        val app = context.applicationContext ?: context
        synchronized(lock) {
            if (mapsInjected) return
            val cache = cacheDir(app) ?: return
            val tiles = File(cache, "maps/tiles.json")
            val exits = File(cache, "maps/exits.json")
            if (!tiles.isFile || !exits.isFile) return
            val expected = RawStaticData.currentVariantId(app) ?: return
            if (readMarker(cache, MAPS_VARIANT) != expected) return
            if (injectCachedMaps(tiles, exits)) mapsInjected = true
        }
    }

    private fun injectCachedMaps(tiles: File, exits: File): Boolean = try {
        val tilesBytes = tiles.readBytes()
        val exitsBytes = exits.readBytes()
        NativeBridge.nativeCoreDataSetAsset("maps/tiles.json", tilesBytes) &&
            NativeBridge.nativeCoreDataSetAsset("maps/exits.json", exitsBytes)
    } catch (t: Throwable) {
        LogFile.warn(LogDomain.HTTP, "dynamic maps cache inject failed")
        false
    }

    private fun readMarker(cache: File, path: String): String? = try {
        val file = File(cache, path)
        if (file.isFile) file.readText(Charsets.UTF_8).trim() else null
    } catch (_: Throwable) {
        null
    }

    private fun writeMarker(cache: File, path: String, variant: String?): Boolean {
        val file = File(cache, path)
        return try {
            val parent = file.parentFile
            if (parent != null && !parent.isDirectory && !parent.mkdirs() && !parent.isDirectory) return false
            file.writeText(variant.orEmpty(), Charsets.UTF_8)
            true
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic marker write failed: $path")
            false
        }
    }

    /** maps 批量投影产物是否完整且属于当前变体，供 API 首请求返回 pending 而非旧数据。 */
    fun isMapsReady(): Boolean {
        val app = appContext ?: return false
        return isMapsReadyLocked(app)
    }

    private fun isMapsReadyLocked(app: Context): Boolean {
        val cache = cacheDir(app) ?: return false
        if (!File(cache, "maps/tiles.json").isFile || !File(cache, "maps/exits.json").isFile) return false
        return mapsMarkerMatches(app)
    }

    private fun mapsMarkerMatches(context: Context): Boolean {
        val cache = cacheDir(context) ?: return false
        val expected = RawStaticData.currentVariantId(context) ?: return false
        return readMarker(cache, MAPS_VARIANT) == expected
    }

    /**
     * 挂载 context 并启动帧驱动：raw 准备（表/文本/eventdata）与 maps 批投影都在
     * 游戏帧内执行，本函数只注册 native 帧回调。
     */
    fun start(context: Context) {
        appContext = context.applicationContext ?: context
        ensureDriver()
    }

    /** native 帧调度器回调；先驱动 raw 准备，再在本帧预算内推进一个 maps 队列任务。 */
    @JvmStatic
    fun onGameFrame(frame: Long) {
        val app = appContext ?: return
        if (RawStaticDataFrames.onFrame(app, frame)) {
            // raw 准备刚完成：派生数据必须在帧内刷新，不在后台/HTTP 线程调用；
            // StaticData.invalidate 释放早期构建的空派生缓存（map names 等）。
            StaticData.invalidate()
            queue.addLast(ConsumerTask("map_names") { ModuleRuntimeBootstrap.refreshMapNames() })
            queue.addLast(ConsumerTask("item_static") { ModuleRuntimeBootstrap.refreshItemStatic() })
            queue.addLast(ConsumerTask("quest_static") { ModuleRuntimeBootstrap.refreshQuestStatic() })
        }
        val deadline = SystemClock.uptimeMillis() + FRAME_BUDGET_MS
        while (SystemClock.uptimeMillis() < deadline) {
            val task = synchronized(lock) {
                active ?: queue.removeFirstOrNull()?.also { active = it }
            } ?: return
            val started = SystemClock.uptimeMillis()
            val done = try {
                task.step(deadline)
            } catch (t: Throwable) {
                LogFile.error(LogDomain.HTTP, "dynamic frame task ${task.javaClass.simpleName} failed", t)
                synchronized(lock) {
                    if (task is MapTask) {
                        mapsQueued = false
                        // 批任务失败：挂起的 deferred 票据转 failed，避免永久 pending。
                        failDeferredTickets(mapsDeferredTickets.toList(), "maps projection failed")
                        mapsDeferredTickets.clear()
                    }
                }
                true
            }
            val elapsed = SystemClock.uptimeMillis() - started
            if (elapsed > 30) {
                LogFile.warn(LogDomain.HTTP, "dynamic frame task ${task.javaClass.simpleName} took ${elapsed}ms")
            }
            if (!done) return
            // 锁序约束：DynamicStaticData.lock 内不得请求 StaticData 锁
            // （StaticData 消费方经 read → requestMaps 反向持锁），invalidate 在锁外执行。
            var deferredMaps: List<Pair<Long, String>>? = null
            synchronized(lock) {
                active = null
                if (task is MapTask) {
                    mapsQueued = false
                    mapsInjected = true
                    queue.addLast(ConsumerTask("map_names") { ModuleRuntimeBootstrap.refreshMapNames() })
                    if (mapsDeferredTickets.isNotEmpty()) {
                        deferredMaps = mapsDeferredTickets.toList()
                        mapsDeferredTickets.clear()
                    }
                }
            }
            // deferred 票据回取放下一帧 ConsumerTask，不占用本帧预算。
            deferredMaps?.let {
                if (it.isNotEmpty()) queue.addLast(ConsumerTask("maps_tickets") { completeDeferredTickets(it) })
            }
            if (task is MapTask) StaticData.invalidate()
        }
        // No explicit wakeup: the native frame task stays registered and is cheap when idle.
    }

    private fun ensureDriver() {
        if (driverActive) return
        if (NativeBridge.nativeDynamicFrameStart()) driverActive = true
    }

    // ---------------------------------------------------------------------
    // frame tasks
    // ---------------------------------------------------------------------

    private interface StepTask {
        /** @return true = 完成；false = 本帧预算已用尽或需等待下一帧。 */
        fun step(deadline: Long): Boolean
    }

    private class ConsumerTask(
        private val label: String,
        private val action: () -> Unit,
    ) : StepTask {
        override fun step(deadline: Long): Boolean {
            val started = SystemClock.uptimeMillis()
            try {
                action()
            } catch (t: Throwable) {
                LogFile.error(LogDomain.HTTP, "dynamic consumer $label failed", t)
            }
            val elapsed = SystemClock.uptimeMillis() - started
            if (elapsed > 30) LogFile.warn(LogDomain.HTTP, "dynamic consumer $label took ${elapsed}ms")
            return true
        }
    }

    /**
     * HTTP 提交的票据任务：[id] 由 StaticDataTicketStore 分配，[action] 只在游戏主线程
     * 帧内执行。返回结果 JSON → 票据 done；返回 null → deferred（批任务收尾）；
     * 抛异常 → 票据 failed。无法拆分的 action 允许单步完成，仍受本帧 deadline 约束。
     */
    private class TicketTask(
        private val id: Long,
        private val action: () -> String?,
    ) : StepTask {
        override fun step(deadline: Long): Boolean {
            val result = try {
                action()
            } catch (t: Throwable) {
                LogFile.error(LogDomain.HTTP, "dynamic ticket $id action failed", t)
                StaticDataTicketStore.fail(id, t.message?.takeIf { it.isNotEmpty() } ?: "ticket action failed")
                return true
            }
            if (result != null) StaticDataTicketStore.complete(id, result)
            return true
        }
    }

    /** 全量地图投影：`maps/tiles.json` 与 `maps/exits.json`，逐图走 [RawStaticData.map]
     *  的 raw QMAP1（基线 container_hash 命中直接复用，变体图才解码）。 */
    private class MapTask(private val context: Context) : StepTask {
        private enum class Stage {
            LIST, MAPS, WRITE_TILES, INJECT_TILES, WRITE_TILES_FILE,
            WRITE_EXITS, INJECT_EXITS, WRITE_EXITS_FILE, DONE,
        }
        private var stage = Stage.LIST
        private val mapIds = ArrayList<Int>()
        private var pos = 0
        // 流式 JSON 投影：JSONObject.toString 对 2.4MB 全量输出是单帧长耗时的主因，
        // 逐图 StringBuilder 追加把 stringify 成本摊进 MAPS 各帧。
        private val tiles = StringBuilder()
        private val exits = StringBuilder()
        private var tilesPayload: String? = null
        private var exitsPayload: String? = null

        override fun step(deadline: Long): Boolean {
            val cache = DynamicStaticData.cacheDir(context) ?: return true
            when (stage) {
                Stage.LIST -> {
                    val listed = try {
                        context.assets.list(MAP_ASSET_DIR)?.toList().orEmpty()
                    } catch (_: Throwable) {
                        emptyList()
                    }
                    for (name in listed) {
                        MAP_ID_FILE.matchEntire(name)?.let { mapIds.add(it.groupValues[1].toInt()) }
                    }
                    mapIds.sort()
                    if (mapIds.isEmpty()) return true
                    stage = Stage.MAPS
                    return false
                }
                Stage.MAPS -> {
                    var parsed = 0
                    while (pos < mapIds.size && parsed < MAPS_PER_STEP &&
                        SystemClock.uptimeMillis() < deadline
                    ) {
                        val mapId = mapIds[pos++]
                        // persist=false：批量期间只更新内存 manifest，结束统一落盘一次。
                        val raw = RawStaticData.map(context, mapId, persist = false) ?: continue
                        val data = MapParser.decodeQmap(raw.blob)
                        if (data == null) {
                            LogFile.warn(LogDomain.HTTP, "raw qmap decode failed: m$mapId")
                            continue
                        }
                        MapParser.appendParsed(mapId, data, tiles, exits)
                        parsed++
                    }
                    if (pos >= mapIds.size) {
                        RawStaticData.persistActive(context)
                        stage = Stage.WRITE_TILES
                    }
                }
                // tiles/exits 投影较大（全量 416 图 tiles.json ≈ 2.4MB）：stringify+写盘与
                // native 注入拆帧执行，避免单帧长耗时。
                Stage.WRITE_TILES -> {
                    tilesPayload = "{$tiles}"
                    stage = Stage.INJECT_TILES
                    return false
                }
                Stage.INJECT_TILES -> {
                    if (!NativeBridge.nativeCoreDataSetAsset(
                            "maps/tiles.json", tilesPayload!!.toByteArray(Charsets.UTF_8),
                        )
                    ) {
                        throw IllegalStateException("maps/tiles.json native inject failed")
                    }
                    stage = Stage.WRITE_TILES_FILE
                    return false
                }
                Stage.WRITE_TILES_FILE -> {
                    // 先注入 native 再写 ready 文件：isMapsReady 以文件为准，避免文件已存在
                    // 但 native 尚未拿到资产时 API 返回 404。
                    if (!writeJson(cache, "maps/tiles.json", tilesPayload!!)) {
                        throw IllegalStateException("maps/tiles.json write failed")
                    }
                    tilesPayload = null
                    stage = Stage.WRITE_EXITS
                    return false
                }
                Stage.WRITE_EXITS -> {
                    exitsPayload = "{$exits}"
                    stage = Stage.INJECT_EXITS
                    return false
                }
                Stage.INJECT_EXITS -> {
                    if (!NativeBridge.nativeCoreDataSetAsset(
                            "maps/exits.json", exitsPayload!!.toByteArray(Charsets.UTF_8),
                        )
                    ) {
                        throw IllegalStateException("maps/exits.json native inject failed")
                    }
                    stage = Stage.WRITE_EXITS_FILE
                    return false
                }
                Stage.WRITE_EXITS_FILE -> {
                    if (!writeJson(cache, "maps/exits.json", exitsPayload!!)) {
                        throw IllegalStateException("maps/exits.json write failed")
                    }
                    exitsPayload = null
                    if (!writeMarker(cache, MAPS_VARIANT, RawStaticData.currentVariantId(context))) {
                        throw IllegalStateException("maps variant marker write failed")
                    }
                    stage = Stage.DONE
                    return true
                }
                Stage.DONE -> return true
            }
            return false
        }

        private fun writeJson(cache: File, path: String, payload: String): Boolean = try {
            val dir = File(cache, path.substringBeforeLast('/'))
            if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) {
                File(dir, path.substringAfterLast('/')).writeText(payload, Charsets.UTF_8)
                true
            } else {
                false
            }
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic json write failed: $path")
            false
        }
    }
}
