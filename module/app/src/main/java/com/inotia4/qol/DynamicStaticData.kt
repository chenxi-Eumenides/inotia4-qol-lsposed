package com.inotia4.qol

import android.content.Context
import android.os.SystemClock
import com.inotia4.qol.dynamic.EventParser
import com.inotia4.qol.dynamic.MapParser
import com.inotia4.qol.service.info.NativeHttpQuery
import java.io.File

/**
 * 运行时批量静态数据任务（maps / events）。
 *
 * 阶段 A 起：单表与文本的读取不再进入帧队列（见 [RawStaticData]，调用线程直接生成），
 * 本对象只保留 native 帧调度驱动（`infra::scheduler` logic-pre 点位每帧回调
 * [onGameFrame]）与批量投影任务：`maps/tiles.json`、`maps/exits.json`、
 * `reverse/events.json`。单帧预算 [FRAME_BUDGET_MS]。
 *
 * 旧的 BaseTask/TableTask/LazyTableTask/TextTask、启动表解析与 `.ready` 整体签名
 * 已随 raw 基线方案删除；decoded 源获取统一走 [RawStaticData.decodedSource]。
 */
object DynamicStaticData {
    private const val ROOT = "static-data"
    private const val MAP_ASSET_DIR = "common/game_res"
    private val MAP_ID_FILE = Regex("""^m(\d+)\.dat\.jpg$""")
    private const val FRAME_BUDGET_MS = 25L
    private const val MAPS_PER_STEP = 1
    private const val MAPS_VARIANT = "maps/.variant"
    private const val EVENTS_VARIANT = "reverse/.variant"

    @Volatile private var appContext: Context? = null
    @Volatile private var driverActive = false
    private val lock = Any()
    private val queue = ArrayDeque<StepTask>()
    private var active: StepTask? = null
    private var mapsQueued = false
    private var eventsQueued = false
    private var mapsInjected = false
    private var eventsInjected = false
    private var mapNamesReady = false
    private var mapNamesRetryFrame = 120L
    private var mapNamesAttempts = 0
    // deferred 票据（maps tiles/exits、events）：批任务完成后在帧内回取响应写回票据。
    private val mapsDeferredTickets = ArrayList<Pair<Long, String>>()
    private val eventsDeferredTickets = ArrayList<Pair<Long, String>>()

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
     * 批量投影产物读取（maps/、reverse/events.json）；产物缺失时触发帧任务并返回
     * null。单表/文本路径由 [RawStaticData.readJson] 直接生成，不经此队列。
     */
    fun read(context: Context?, path: String): String? {
        if (context == null) return null
        val batch = path.startsWith("maps/") || path == "reverse/events.json"
        if (!batch) return null
        val file = cacheFile(context, path) ?: run {
            requestForPath(context, path)
            return null
        }
        // 磁盘文件存在不代表属于当前变体；标记不一致时按未就绪处理并重新生成，
        // 避免 Kotlin 读取旧变体的 maps/events 投影。
        if (!batchMarkerMatches(context, path)) {
            requestForPath(context, path)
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
     * API/读取方触发批量投影：全量地图。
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

    /** 同 [requestMapsForTicket]，事件投影（reverse/events.json）。 */
    fun requestEventsForTicket(path: String): Long {
        val id = StaticDataTicketStore.register()
        synchronized(lock) {
            queue.addLast(TicketTask(id) { dispatchEventsTicket(id, path) })
        }
        ensureDriver()
        return id
    }

    /** 帧线程：投影 ready 则直接回取响应；否则挂 deferred 并触发批任务，返回 null 挂起票据。 */
    private fun dispatchMapsTicket(id: Long, path: String): String? {
        val app = appContext ?: throw IllegalStateException("module context not attached")
        if (isPathReady("maps/tiles.json")) return NativeHttpQuery.get(path)
        synchronized(lock) {
            mapsDeferredTickets.add(id to path)
            requestMapsLocked(app)
            if (mapsInjected && isPathReadyLocked(app, "maps/tiles.json")) {
                mapsDeferredTickets.remove(id to path)
                return NativeHttpQuery.get(path)
            }
        }
        return null
    }

    private fun dispatchEventsTicket(id: Long, path: String): String? {
        val app = appContext ?: throw IllegalStateException("module context not attached")
        if (isPathReady("reverse/events.json")) return NativeHttpQuery.get(path)
        synchronized(lock) {
            eventsDeferredTickets.add(id to path)
            requestEventsLocked(app)
            if (eventsInjected && isPathReadyLocked(app, "reverse/events.json")) {
                eventsDeferredTickets.remove(id to path)
                return NativeHttpQuery.get(path)
            }
        }
        return null
    }

    /**
     * 批任务完成后帧内回取 deferred 响应；events 直接登记已落盘文件，由 HTTP 轮询时
     * 读取，避免 6MB 结果在游戏帧内拷贝/拼装；maps 单图响应较小，仍走 native query。
     */
    private fun completeDeferredTickets(context: Context, list: List<Pair<Long, String>>) {
        for ((id, path) in list) {
            try {
                if (path == "/api/system/tables/story-events") {
                    val file = File(cacheDir(context) ?: throw IllegalStateException("cache unavailable"), "reverse/events.json")
                    if (!file.isFile) throw IllegalStateException("events cache unavailable")
                    StaticDataTicketStore.completeFile(id, file)
                } else {
                    StaticDataTicketStore.complete(id, NativeHttpQuery.get(path))
                }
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

    /** API/读取方触发批量投影：事件数据集。进程重启/变体切换语义同 [requestMaps]。 */
    fun requestEvents() {
        val app = appContext ?: return
        synchronized(lock) { requestEventsLocked(app) }
        ensureDriver()
    }

    private fun requestEventsLocked(app: Context) {
        if (eventsQueued || eventsInjected) return
        val cache = cacheDir(app) ?: return
        val file = File(cache, "reverse/events.json")
        if (file.isFile) {
            val expected = RawStaticData.currentVariantId(app)
            if (expected != null && readMarker(cache, EVENTS_VARIANT) == expected) {
                if (injectCachedEvents(file)) {
                    eventsInjected = true
                    return
                }
            }
            File(cache, "reverse").deleteRecursively()
        }
        eventsQueued = true
        queue.addLast(EventTask(app))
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

    private fun injectCachedEvents(file: File): Boolean = try {
        NativeBridge.nativeCoreDataSetAsset("reverse/events.json", file.readBytes())
    } catch (t: Throwable) {
        LogFile.warn(LogDomain.HTTP, "dynamic events cache inject failed")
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

    /** 批量投影产物是否完整且属于当前变体，供 API 首请求返回 pending 而非旧数据。 */
    fun isPathReady(path: String): Boolean {
        val app = appContext ?: return false
        return isPathReadyLocked(app, path)
    }

    private fun isPathReadyLocked(app: Context, path: String): Boolean {
        if (cacheFile(app, path) == null) return false
        if (path.startsWith("maps/")) {
            val cache = cacheDir(app) ?: return false
            if (!File(cache, "maps/tiles.json").isFile || !File(cache, "maps/exits.json").isFile) return false
        }
        return batchMarkerMatches(app, path)
    }

    /**
     * 挂载 context 并启动帧驱动，用于 MAPINFOBASE 的延迟重试（f=0 时 LZMA 往往未就绪）；
     * 单表/文本仍由调用线程直接读，地图/事件仍只在首次请求时排队。
     */
    fun start(context: Context) {
        appContext = context.applicationContext ?: context
        ensureDriver()
    }

    /** 早期失败后按帧重试 MAPINFOBASE，恢复变体 map names；不阻塞启动帧。 */
    private fun maybeRefreshMapNames(frame: Long) {
        if (mapNamesReady || frame < mapNamesRetryFrame || mapNamesAttempts >= 8) return
        val app = appContext ?: return
        val json = try {
            RawStaticData.tableJson(app, "MAPINFOBASE")
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic MAPINFOBASE retry failed")
            null
        }
        if (json != null) {
            mapNamesReady = true
            ModuleRuntimeBootstrap.refreshMapNames()
        } else {
            mapNamesAttempts++
            mapNamesRetryFrame = frame + 120
        }
    }

    /** native 帧调度器回调；只在本帧预算内推进一个任务。 */
    @JvmStatic
    fun onGameFrame(frame: Long) {
        val app = appContext ?: return
        maybeRefreshMapNames(frame)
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
                    when (task) {
                        is MapTask -> {
                            mapsQueued = false
                            // 批任务失败：挂起的 deferred 票据转 failed，避免永久 pending。
                            failDeferredTickets(mapsDeferredTickets.toList(), "maps projection failed")
                            mapsDeferredTickets.clear()
                        }
                        is EventTask -> {
                            eventsQueued = false
                            failDeferredTickets(eventsDeferredTickets.toList(), "events projection failed")
                            eventsDeferredTickets.clear()
                        }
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
            var completedMaps = false
            var completedEvents = false
            var deferredMaps: List<Pair<Long, String>>? = null
            var deferredEvents: List<Pair<Long, String>>? = null
            synchronized(lock) {
                active = null
                if (task is MapTask) {
                    completedMaps = true
                    mapsQueued = false
                    mapsInjected = true
                    queue.addLast(ConsumerTask("map_names") { ModuleRuntimeBootstrap.refreshMapNames() })
                    if (mapsDeferredTickets.isNotEmpty()) {
                        deferredMaps = mapsDeferredTickets.toList()
                        mapsDeferredTickets.clear()
                    }
                }
                if (task is EventTask) {
                    completedEvents = true
                    eventsQueued = false
                    eventsInjected = true
                    if (eventsDeferredTickets.isNotEmpty()) {
                        deferredEvents = eventsDeferredTickets.toList()
                        eventsDeferredTickets.clear()
                    }
                }
            }
            // deferred 票据回取放下一帧 ConsumerTask，不占用本帧预算（events 6MB 响应拷贝）。
            deferredMaps?.let {
                if (it.isNotEmpty()) queue.addLast(ConsumerTask("maps_tickets") { completeDeferredTickets(app, it) })
            }
            deferredEvents?.let {
                if (it.isNotEmpty()) queue.addLast(ConsumerTask("events_tickets") { completeDeferredTickets(app, it) })
            }
            if (completedMaps || completedEvents) StaticData.invalidate()
        }
        // No explicit wakeup: the native frame task stays registered and is cheap when idle.
    }

    private fun ensureDriver() {
        if (driverActive) return
        if (NativeBridge.nativeDynamicFrameStart()) driverActive = true
    }

    private fun requestForPath(context: Context, path: String) {
        when {
            path.startsWith("maps/") -> requestMaps()
            path == "reverse/events.json" -> requestEvents()
        }
    }

    private fun batchMarkerMatches(context: Context, path: String): Boolean {
        val cache = cacheDir(context) ?: return false
        val expected = RawStaticData.currentVariantId(context) ?: return false
        val marker = if (path.startsWith("maps/")) MAPS_VARIANT else EVENTS_VARIANT
        return readMarker(cache, marker) == expected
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
     *  的 raw QMAP1（基线 source_hash 命中直接复用，变体图才解码），不再逐图 LZMA 解码。 */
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
                // native 注入拆帧执行，避免单帧长耗时（实测 WRITE 合帧 187ms）。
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
                    // 先注入 native 再写 ready 文件：isPathReady 以文件为准，避免文件已存在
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

    /** 全量事件投影：`reverse/events.json`，eventdata 走 [RawStaticData.eventData] raw。 */
    private class EventTask(private val context: Context) : StepTask {
        private enum class Stage { CHECK, DECODE, PARSE, WRITE, DONE }
        private var stage = Stage.CHECK
        private var session: EventParser.Session? = null

        override fun step(deadline: Long): Boolean {
            val cache = DynamicStaticData.cacheDir(context) ?: return true
            when (stage) {
                Stage.CHECK -> {
                    if (cacheFile(cache, "reverse/events.json")) return true
                    stage = Stage.DECODE
                }
                Stage.DECODE -> {
                    val game = RawStaticData.decodedSource(context, "$MAP_ASSET_DIR/game.dat.jpg") ?: return false
                    val event = RawStaticData.eventData(context)?.blob ?: return false
                    val text = RawStaticData.decodedSource(context, "$MAP_ASSET_DIR/memorytext_zhhans.dat.jpg")
                        ?.let { RawStaticDataIo.parseMemoryText(it) } ?: return false
                    session = EventParser.Session.create(game, event, text)
                    stage = Stage.PARSE
                }
                Stage.PARSE -> {
                    val task = session ?: return true
                    if (task.step(deadline)) stage = Stage.WRITE
                }
                Stage.WRITE -> {
                    val json = session!!.result()
                    // 先注入 native 再写 ready 文件：isPathReady 以文件为准，避免文件已存在
                    // 但 native 尚未拿到资产时 API 返回 404。
                    if (!NativeBridge.nativeCoreDataSetAsset("reverse/events.json", json.toByteArray(Charsets.UTF_8))) {
                        throw IllegalStateException("reverse/events.json native inject failed")
                    }
                    val dir = File(cache, "reverse")
                    if (!(dir.isDirectory || dir.mkdirs() || dir.isDirectory)) {
                        throw IllegalStateException("reverse directory unavailable")
                    }
                    File(dir, "events.json").writeText(json, Charsets.UTF_8)
                    if (!writeMarker(cache, EVENTS_VARIANT, RawStaticData.currentVariantId(context))) {
                        throw IllegalStateException("events variant marker write failed")
                    }
                    // 派生缓存失效由 onGameFrame 完成回调统一执行。
                    stage = Stage.DONE
                    return true
                }
                Stage.DONE -> return true
            }
            return false
        }

        private fun cacheFile(cache: File, path: String): Boolean {
            val file = File(cache, path)
            return file.isFile
        }
    }
}
