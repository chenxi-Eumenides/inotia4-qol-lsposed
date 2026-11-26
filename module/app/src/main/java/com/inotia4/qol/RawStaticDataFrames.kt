package com.inotia4.qol

import android.content.Context
import android.os.SystemClock
import java.io.File
import java.security.MessageDigest
import org.json.JSONObject

/**
 * raw 静态数据游戏帧准备（Phase 1 表/文本/eventdata，Phase 2B maps 与 native root）。
 *
 * 由 [StaticDataFrames.onGameFrame]（native `infra::scheduler` logic-pre 点位）每帧转发
 * 驱动；启动后台线程与 HTTP 线程不做任何游戏 LZMA 解码。每帧软预算 [FRAME_BUDGET_MS]，
 * LZMA 解码是原子步骤允许超出预算（game.dat 单次约 90ms）；切表/写图/native root 落盘
 * 可跨帧。变体指纹与 blob 校验按源/按表分帧，不整帧读取。
 *
 * 阶段：
 * - CHECK：轻量推进，不读 blob 内容、不整读变体源。
 * - NATIVE_FILES（第一遍，pass0）：只 materialize 不激活。清单按 active manifest
 *   （只读 peek）优先、基线 manifest 回退：原版/无 active.json 时全部走基线 blob。
 *   变体地图未就绪前不 set_root——native world_teleport 等消费方在此期间读到的
 *   static.data 保持 NotReady，不得回落基线 qmap 冒充变体地图。
 * - VARIANT：变体指纹分帧计算，每帧最多读取一个源（RawStaticData.VARIANT_SOURCES），
 *   不在单帧整读 4 个源；完成后 RawStaticData.storeVariantId 缓存，HTTP 只读路径
 *   （peekActiveManifest）复用同一 id。
 * - FAST_PATH：轻量判定（manifest 登记齐全 + blob 文件存在 stat），不读内容。
 * - VERIFY：快路径分帧校验——逐表/文本/eventdata 读取 blob 并校验 hash；发现损坏
 *   转入解码路径重新准备。非快路径刚写完即校验过，不需要该阶段。
 * - GAME / TEXT_ZH / TEXT_EN / EVENT：变体解码并登记。每帧最多执行一个 LZMA
 *   原子阶段：原子解码成功即返回，下一帧再进入下一阶段。快路径跳过。连续失败
 *   超过 [MAX_STEP_ATTEMPTS] 次记终态错误并跳过该阶段（不再无界重试）。
 * - TABLES：逐帧切表（游标推进，只写 raw blob + manifest，不解析 JSON），容器由
 *   GAME 阶段产物在帧驱动侧持有，阶段结束释放，不设进程级常驻。GAME 终态失败时
 *   跳过（无容器可切，表端点保持 503）。
 * - MAPS：逐帧准备全部地图 raw qmap（manifest 条目 container_hash 命中直接复用，
 *   基线命中不解码，变体变化才解码一次），结束统一 persistActive 一次；变体首装时
 *   单帧多次小图解码受 [FRAME_BUDGET_MS] 预算约束（单图约 2-10ms，预算内 3-8 张）。
 * - NATIVE_FILES / NATIVE_ACTIVATE（第二遍，pass1）：变体条目就绪后按清单增量重写
 *   差异文件，才调用 `nativeSetStaticRawRoot` 激活（set_root 幂等清缓存）。
 *
 * 单步失败按 [RETRY_FRAMES] 帧重试（decodedSource 另有 5s 解码冷却窗口）；单表/
 * 单文件/原子阶段连续失败超过 [MAX_STEP_ATTEMPTS] 次跳过（其余继续，该条 HTTP
 * 返回 not ready）。native root 激活只在 pass1（变体地图批量就绪后）发生一次；
 * materialize/激活失败不阻塞 HTTP（HTTP 只读已准备 raw，与 native root 无关）。
 *
 * 返回值是里程碑位（每次各触发一次）：[PROGRESS_TABLES] 表/文本准备刚完成（快路径
 * 在 VERIFY 校验完成后发出），派生刷新在后台线程执行；[PROGRESS_ALL] 全部就绪且
 * native root 已激活（pass1）。
 */
internal object RawStaticDataFrames {
    private const val FRAME_BUDGET_MS = 25L
    private const val RETRY_FRAMES = 300L
    private const val MAX_STEP_ATTEMPTS = 8

    /** native root 落盘清单 marker（schema 2：hashes + sizes，快路径据此校验文件长度）。 */
    private const val NATIVE_MARKER = ".files.json"
    private val MAP_ID_FILE = Regex("""^m(\d+)\.dat\.jpg$""")

    internal const val PROGRESS_NONE = 0
    /** 表/文本准备刚完成：派生数据（map names/item/quest）须在该帧刷新。 */
    internal const val PROGRESS_TABLES = 1
    /** 全部 raw 就绪且 native static_raw root 已激活（pass1）。 */
    internal const val PROGRESS_ALL = 2

    private enum class Stage {
        CHECK, NATIVE_FILES, VARIANT, FAST_PATH, VERIFY, GAME, TEXT_ZH, TEXT_EN, EVENT,
        TABLES, MAPS_LIST, MAPS, NATIVE_ACTIVATE, DONE,
    }

    /** native root 落盘 marker 读取结果；旧格式（无 schema=2）按空处理触发全量重写。 */
    private class NativeMarker {
        val hashes = HashMap<String, String>()
        val sizes = HashMap<String, Long>()
    }

    @Volatile private var stage = Stage.CHECK
    /** FAST_PATH 判定的免解码快路径（登记齐全且 VERIFY 分帧校验通过）。 */
    private var fastPath = false
    /** GAME 阶段终态失败：跳过 TABLES（无容器可切），表端点保持 503。 */
    private var gameFailed = false
    /** 已完成的 materialize 遍数：0=基线兜底遍（不激活），1=变体就绪遍（激活）。 */
    private var nativePass = 0
    /** GAME/TEXT/EVENT/VARIANT 原子阶段连续失败计数（达到上限转终态跳过）。 */
    private var stageAttempt = 0
    /** 变体指纹分帧状态：每帧最多读取一个源。 */
    private var variantDigest: MessageDigest? = null
    private var variantSourcePos = 0
    /** VERIFY 阶段游标（快路径 blob 逐表 hash 校验）。 */
    private var verifyPos = 0
    private val tables get() = RawStaticData.TABLE_INDEX.keys.toList()
    private var tablePos = 0
    private val tableAttempts = HashMap<String, Int>()
    /** GAME 阶段解码的 game.dat 容器，TABLES 阶段切片用，阶段结束释放（不常驻）。 */
    private var gameContainer: ByteArray? = null
    private val mapIds = ArrayList<Int>()
    private var mapPos = 0
    private var nativeEntries: LinkedHashMap<String, String>? = null
    private var nativePaths: List<String>? = null
    private var nativeMarker: NativeMarker? = null
    private var nativePos = 0
    private val nativeAttempts = HashMap<String, Int>()
    private var retryFrame = 0L

    /**
     * 每帧推进准备状态机（游戏主线程）。
     * @return 里程碑位：本帧刚完成表准备置 [PROGRESS_TABLES]，刚全部就绪置 [PROGRESS_ALL]。
     */
    fun onFrame(context: Context, frame: Long): Int {
        if (stage == Stage.DONE) return PROGRESS_NONE
        if (frame < retryFrame) return PROGRESS_NONE
        val deadline = SystemClock.uptimeMillis() + FRAME_BUDGET_MS
        while (true) {
            when (stage) {
                Stage.CHECK -> {
                    // 首帧轻量推进：不读 blob 内容、不整读变体源（指纹在 VARIANT 分帧）。
                    stage = Stage.NATIVE_FILES
                }
                Stage.NATIVE_FILES -> {
                    if (!stepNativeFiles(context, frame, deadline)) return PROGRESS_NONE
                    stage = if (nativePass == 0) {
                        // pass0 只 materialize 不激活：变体地图就绪前 native static.data
                        // 保持 NotReady（world_teleport 不回落基线 qmap）；pass1 才激活。
                        resetNativeMaterialize()
                        Stage.VARIANT
                    } else {
                        Stage.NATIVE_ACTIVATE
                    }
                }
                Stage.VARIANT -> {
                    if (!stepVariantDigest(context, frame, deadline)) return PROGRESS_NONE
                    stage = Stage.FAST_PATH
                }
                Stage.FAST_PATH -> {
                    // 轻量判定（manifest 登记 + blob 文件存在）；内容校验在 VERIFY 分帧。
                    fastPath = RawStaticData.preparedFastPath(context)
                    stage = if (fastPath) Stage.VERIFY else Stage.GAME
                }
                Stage.VERIFY -> {
                    if (!stepVerifyPrepared(context, deadline)) {
                        if (!fastPath) {
                            // 校验发现损坏 blob（已删除）：回退解码路径重新准备。
                            verifyPos = 0
                            stage = Stage.GAME
                        }
                        return PROGRESS_NONE
                    }
                    verifyPos = 0
                    stage = Stage.MAPS_LIST
                    return PROGRESS_TABLES
                }
                Stage.GAME -> {
                    val container = RawStaticData.decodeGameContainer(context)
                    if (container == null) {
                        if (atomicStageFailed(frame, "GAME")) {
                            // 终态：无容器可切表，跳过 TABLES；text/event/maps 不依赖容器。
                            gameFailed = true
                            stage = Stage.TEXT_ZH
                        }
                        return PROGRESS_NONE
                    }
                    // LZMA 原子步骤完成即返回：每帧最多一个原子解码阶段。
                    stageAttempt = 0
                    gameContainer = container
                    tablePos = 0
                    tableAttempts.clear()
                    stage = Stage.TEXT_ZH
                    return PROGRESS_NONE
                }
                Stage.TEXT_ZH -> {
                    if (RawStaticData.textBlob(context, "zh-Hans") == null) {
                        if (atomicStageFailed(frame, "TEXT_ZH")) stage = Stage.TEXT_EN
                        return PROGRESS_NONE
                    }
                    stageAttempt = 0
                    stage = Stage.TEXT_EN
                    return PROGRESS_NONE
                }
                Stage.TEXT_EN -> {
                    if (RawStaticData.textBlob(context, "en") == null) {
                        if (atomicStageFailed(frame, "TEXT_EN")) stage = Stage.EVENT
                        return PROGRESS_NONE
                    }
                    stageAttempt = 0
                    stage = Stage.EVENT
                    return PROGRESS_NONE
                }
                Stage.EVENT -> {
                    if (RawStaticData.eventData(context) == null) {
                        if (atomicStageFailed(frame, "EVENT")) stage = nextAfterEvent()
                        return PROGRESS_NONE
                    }
                    stageAttempt = 0
                    stage = nextAfterEvent()
                    return PROGRESS_NONE
                }
                Stage.TABLES -> {
                    val names = tables
                    val container = gameContainer
                    while (tablePos < names.size && SystemClock.uptimeMillis() < deadline) {
                        val name = names[tablePos]
                        if (RawStaticData.prepareTableRaw(context, name, container)) {
                            tablePos++
                        } else {
                            val attempts = (tableAttempts[name] ?: 0) + 1
                            tableAttempts[name] = attempts
                            if (attempts >= MAX_STEP_ATTEMPTS) {
                                LogFile.error(LogDomain.HTTP, "raw table prep failed, skip: $name")
                                tablePos++
                            } else {
                                deferRetry(frame)
                                return PROGRESS_NONE
                            }
                        }
                    }
                    if (tablePos >= names.size) {
                        // 切表容器阶段结束即释放，不跨阶段驻留。
                        gameContainer = null
                        stage = Stage.MAPS_LIST
                        return PROGRESS_TABLES
                    }
                    return PROGRESS_NONE
                }
                Stage.MAPS_LIST -> {
                    val listed = try {
                        context.assets.list(RawStaticData.GAME_RES)?.toList().orEmpty()
                    } catch (_: Throwable) {
                        emptyList()
                    }
                    for (name in listed) {
                        MAP_ID_FILE.matchEntire(name)?.let { mapIds.add(it.groupValues[1].toInt()) }
                    }
                    mapIds.sort()
                    if (mapIds.isEmpty()) {
                        // 无地图资产：maps 阶段按空集完成（tiles/exits 全部按未知图 404）。
                        LogFile.warn(LogDomain.HTTP, "raw map list empty")
                        RawStaticData.mapsPrepared = true
                        enterPass1()
                    } else {
                        mapPos = 0
                        stage = Stage.MAPS
                    }
                }
                Stage.MAPS -> {
                    while (mapPos < mapIds.size && SystemClock.uptimeMillis() < deadline) {
                        val mapId = mapIds[mapPos]
                        // persist=false：批量期间只更新内存 manifest，结束统一落盘一次。
                        // 单图失败（源缺失/解码冷却）按旧批任务语义跳过，不阻塞其余图。
                        if (RawStaticData.map(context, mapId, persist = false) == null) {
                            LogFile.warn(LogDomain.HTTP, "raw map prep failed: m$mapId")
                        }
                        mapPos++
                    }
                    if (mapPos >= mapIds.size) {
                        RawStaticData.persistActive(context)
                        RawStaticData.mapsPrepared = true
                        enterPass1()
                    } else {
                        return PROGRESS_NONE
                    }
                }
                Stage.NATIVE_ACTIVATE -> {
                    val root = RawStaticData.nativeRootDir(context)
                    if (root == null) {
                        deferRetry(frame)
                        return PROGRESS_NONE
                    }
                    if (!NativeBridge.nativeSetStaticRawRoot(root.absolutePath)) {
                        LogFile.warn(LogDomain.HTTP, "static raw root activate failed, retry")
                        deferRetry(frame)
                        return PROGRESS_NONE
                    }
                    LogFile.info(
                        LogDomain.HTTP,
                        "static raw root activated pass=$nativePass: ${root.absolutePath}",
                    )
                    stage = Stage.DONE
                    return PROGRESS_ALL
                }
                Stage.DONE -> return PROGRESS_NONE
            }
        }
    }

    /** 变体地图批量就绪（或空集）后进入第二遍 materialize，完成才激活（pass1）。 */
    private fun enterPass1() {
        nativePass = 1
        resetNativeMaterialize()
        stage = Stage.NATIVE_FILES
    }

    /** EVENT 结束后的下一阶段：GAME 终态失败时跳过 TABLES（无容器可切）。 */
    private fun nextAfterEvent(): Stage = if (gameFailed) Stage.MAPS_LIST else Stage.TABLES

    /**
     * GAME/TEXT/EVENT/VARIANT 原子阶段失败计数：达到 [MAX_STEP_ATTEMPTS] 记终态错误并
     * 跳过该阶段（返回 true），否则按帧重试（返回 false，内部已 deferRetry）。
     */
    private fun atomicStageFailed(frame: Long, label: String): Boolean {
        stageAttempt++
        if (stageAttempt < MAX_STEP_ATTEMPTS) {
            deferRetry(frame)
            return false
        }
        LogFile.error(LogDomain.HTTP, "raw stage failed permanently, skip: $label")
        stageAttempt = 0
        return true
    }

    /**
     * 变体指纹分帧计算：每帧最多读取一个源（game.dat 数 MB，单帧整读 4 源会造成
     * 首帧停顿）。返回 false 表示留在本阶段（预算用尽下一帧继续下一源；必需源缺失
     * 按阶段失败重试/终态跳过——无指纹时 peekActiveManifest 恒 null，全部按未准备处理）。
     */
    private fun stepVariantDigest(context: Context, frame: Long, deadline: Long): Boolean {
        val digest = variantDigest ?: RawStaticDataIo.variantDigestInit().also { variantDigest = it }
        while (variantSourcePos < RawStaticData.VARIANT_SOURCES.size) {
            if (!RawStaticData.variantDigestFeed(
                    context, RawStaticData.VARIANT_SOURCES[variantSourcePos], digest,
                )
            ) {
                variantDigest = null
                variantSourcePos = 0
                return !atomicStageFailed(frame, "VARIANT")
            }
            variantSourcePos++
            if (SystemClock.uptimeMillis() >= deadline) return false
        }
        RawStaticData.storeVariantId(RawStaticDataIo.variantDigestHex(digest))
        variantDigest = null
        variantSourcePos = 0
        stageAttempt = 0
        return true
    }

    /**
     * 快路径分帧校验：逐表/文本/eventdata 读取 blob 并校验 hash（preparedTable 等内部
     * 经 blobFor 校验，损坏文件即删除）。发现损坏置 fastPath=false 由调用方转解码路径；
     * 预算用尽返回 false 留在本阶段下一帧继续。
     */
    private fun stepVerifyPrepared(context: Context, deadline: Long): Boolean {
        val names = tables
        while (verifyPos < names.size && SystemClock.uptimeMillis() < deadline) {
            if (RawStaticData.preparedTable(context, names[verifyPos]) == null) {
                LogFile.warn(LogDomain.HTTP, "raw fast path verify failed: ${names[verifyPos]}")
                fastPath = false
                return false
            }
            verifyPos++
        }
        if (verifyPos < names.size) return false
        for (lang in RawStaticData.TEXT_LANG_SOURCES.keys) {
            if (RawStaticData.preparedTextBlob(context, lang) == null) {
                LogFile.warn(LogDomain.HTTP, "raw fast path verify failed: text/$lang")
                fastPath = false
                return false
            }
        }
        if (RawStaticData.preparedEventData(context) == null) {
            LogFile.warn(LogDomain.HTTP, "raw fast path verify failed: eventdata")
            fastPath = false
            return false
        }
        return true
    }

    /**
     * 帧内推进 native root 文件落盘。返回 true=清单全部就绪（含 marker 更新）；
     * false=预算用尽或需按帧重试。快路径：marker 哈希与清单一致、文件存在且长度与
     * marker 记录一致时零写盘（长度校验拦截截断/损坏文件，避免 marker 匹配永久跳过）。
     */
    private fun stepNativeFiles(context: Context, frame: Long, deadline: Long): Boolean {
        if (nativeEntries == null) {
            nativeEntries = RawStaticData.nativeRootEntries(context)
            nativePaths = nativeEntries!!.keys.toList()
            nativeMarker = readNativeMarker(context)
            nativePos = 0
            LogFile.info(LogDomain.HTTP, "static raw root files=${nativePaths!!.size} pass=$nativePass")
        }
        val entries = nativeEntries ?: return true
        val paths = nativePaths ?: return true
        val root = RawStaticData.nativeRootDir(context) ?: run {
            deferRetry(frame)
            return false
        }
        if (paths.isEmpty()) {
            // base 与 active 清单全空（基线 assets 缺失的异常环境）：无文件可 materialize，
            // 激活空目录由消费方按 not-ready 回退。
            LogFile.warn(LogDomain.HTTP, "raw native entries empty, skip materialize")
            return true
        }
        val marker = nativeMarker ?: NativeMarker().also { nativeMarker = it }

        // 快路径：清单条目数一致、每条 hash 命中且文件长度与 marker 记录一致 → 零写盘。
        if (nativePos == 0 && marker.hashes.size == entries.size &&
            paths.all { markerFileCurrent(root, it, marker, entries[it].orEmpty()) }
        ) {
            return true
        }
        while (nativePos < paths.size && SystemClock.uptimeMillis() < deadline) {
            val relPath = paths[nativePos]
            val expected = entries[relPath].orEmpty()
            if (!markerFileCurrent(root, relPath, marker, expected)) {
                val blob = RawStaticData.nativeRootBlob(context, relPath)
                if (blob == null || !RawStaticDataIo.atomicWrite(File(root, relPath), blob)) {
                    if (blob == null) {
                        LogFile.warn(LogDomain.HTTP, "raw native blob missing: $relPath")
                    }
                    val attempts = (nativeAttempts[relPath] ?: 0) + 1
                    nativeAttempts[relPath] = attempts
                    if (attempts >= MAX_STEP_ATTEMPTS) {
                        LogFile.error(LogDomain.HTTP, "raw native file failed, skip: $relPath")
                        nativePos++
                        continue
                    }
                    deferRetry(frame)
                    return false
                }
                marker.hashes[relPath] = expected
                marker.sizes[relPath] = blob.size.toLong()
            }
            nativePos++
        }
        if (nativePos < paths.size) return false
        // 全部落盘后更新 marker（原子写）。写失败不阻塞激活：下次启动快路径不命中，
        // 按清单重写一遍（幂等）。
        val hashes = JSONObject()
        val sizes = JSONObject()
        for ((key, value) in marker.hashes) hashes.put(key, value)
        for ((key, value) in marker.sizes) sizes.put(key, value)
        val markerJson = JSONObject().put("schema", 2).put("hashes", hashes).put("sizes", sizes)
        if (!RawStaticDataIo.atomicWrite(
                File(root, NATIVE_MARKER),
                markerJson.toString().toByteArray(Charsets.UTF_8),
            )
        ) {
            LogFile.warn(LogDomain.HTTP, "raw native marker write failed")
        }
        LogFile.info(LogDomain.HTTP, "static raw root materialized files=${paths.size} pass=$nativePass")
        return true
    }

    /** marker 命中且文件当前：hash 一致、文件存在且长度与 marker 记录一致（不符按损坏重写）。 */
    private fun markerFileCurrent(
        root: File,
        relPath: String,
        marker: NativeMarker,
        expectedHash: String,
    ): Boolean {
        if (marker.hashes[relPath] != expectedHash) return false
        val size = marker.sizes[relPath] ?: return false
        val file = File(root, relPath)
        return file.isFile && file.length() == size
    }

    /** 读取上一次 materialize 的 marker；缺失/损坏/旧格式（无 schema=2）返回空表（全量重写）。 */
    private fun readNativeMarker(context: Context): NativeMarker {
        val out = NativeMarker()
        val root = RawStaticData.nativeRootDir(context) ?: return out
        val file = File(root, NATIVE_MARKER)
        if (!file.isFile) return out
        val obj = try {
            JSONObject(file.readText(Charsets.UTF_8))
        } catch (_: Throwable) {
            return out
        }
        if (obj.optInt("schema", 0) != 2) return out
        val hashes = obj.optJSONObject("hashes") ?: return out
        val sizes = obj.optJSONObject("sizes")
        for (key in hashes.keys()) {
            out.hashes[key] = hashes.optString(key)
            out.sizes[key] = sizes?.optLong(key, -1L) ?: -1L
        }
        return out
    }

    private fun resetNativeMaterialize() {
        nativeEntries = null
        nativePaths = null
        nativeMarker = null
        nativePos = 0
        nativeAttempts.clear()
    }

    private fun deferRetry(frame: Long) {
        retryFrame = frame + RETRY_FRAMES
    }
}
