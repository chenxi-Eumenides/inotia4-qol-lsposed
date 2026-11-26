package com.inotia4.qol

import android.content.Context
import android.os.SystemClock
import java.io.File
import org.json.JSONObject

/**
 * raw 静态数据游戏帧准备（Phase 1 表/文本/eventdata，Phase 2B maps 与 native root）。
 *
 * 由 [StaticDataFrames.onGameFrame]（native `infra::scheduler` logic-pre 点位）每帧转发
 * 驱动；启动后台线程与 HTTP 线程不做任何游戏 LZMA 解码。每帧软预算 [FRAME_BUDGET_MS]，
 * LZMA 解码是原子步骤允许超出预算（game.dat 单次约 90ms）；切表/写图/native root 落盘
 * 可跨帧。
 *
 * 阶段：
 * - CHECK：变体 manifest 已登记全部表/文本/eventdata 时跳过解码阶段直达 MAPS
 *   （同变体重启的常态，LZMA 只发生在变体首次准备）。
 * - GAME / TEXT_ZH / TEXT_EN / EVENT：解码 game.dat、memorytext、eventdata 并登记。
 *   每帧最多执行一个 LZMA 原子阶段：原子解码成功即返回，下一帧再进入下一阶段。
 * - TABLES：逐帧切表（游标推进，只写 raw blob + manifest，不解析 JSON），容器由
 *   GAME 阶段产物在帧驱动侧持有，阶段结束释放，不设进程级常驻。
 * - MAPS：逐帧准备全部地图 raw qmap（manifest 条目 container_hash 命中直接复用，
 *   基线命中不解码，变体变化才解码一次），结束统一 persistActive 一次；变体首装时
 *   单帧多次小图解码受 [FRAME_BUDGET_MS] 预算约束（单图约 2-10ms，预算内 3-8 张）。
 * - NATIVE_FILES：把已准备 raw materialize 到 `raw/native/`（tables/<NAME>.bin、
 *   text/zh-Hans.bin、maps/m<id>.qmap），`.files.json` 记录 relPath→hash；marker 与
 *   文件都命中时零重写（同变体重启快路径）。
 * - NATIVE_ACTIVATE：调用 `NativeBridge.nativeSetStaticRawRoot` 激活 native static.data；
 *   失败记日志并按帧重试。
 *
 * 单步失败按 [RETRY_FRAMES] 帧重试（decodedSource 另有 5s 解码冷却窗口）；
 * 单表/单文件连续失败超过 [MAX_STEP_ATTEMPTS] 次跳过（其余继续，该条 HTTP 返回 not ready）。
 *
 * 返回值是里程碑位（每次各触发一次）：[PROGRESS_TABLES] 表/文本准备刚完成，调用方须在该
 * 帧刷新 map names / item / quest 派生数据；[PROGRESS_ALL] 全部就绪且 native root 已激活。
 */
internal object RawStaticDataFrames {
    private const val FRAME_BUDGET_MS = 25L
    private const val RETRY_FRAMES = 300L
    private const val MAX_STEP_ATTEMPTS = 8

    /** native root 落盘清单 marker（relPath → 期望 hash）。 */
    private const val NATIVE_MARKER = ".files.json"
    private val MAP_ID_FILE = Regex("""^m(\d+)\.dat\.jpg$""")

    internal const val PROGRESS_NONE = 0
    /** 表/文本准备刚完成：派生数据（map names/item/quest）须在该帧刷新。 */
    internal const val PROGRESS_TABLES = 1
    /** 全部 raw 就绪且 native static_raw root 已激活。 */
    internal const val PROGRESS_ALL = 2

    private enum class Stage {
        CHECK, GAME, TEXT_ZH, TEXT_EN, EVENT, TABLES, MAPS_LIST, MAPS,
        NATIVE_FILES, NATIVE_ACTIVATE, DONE,
    }

    @Volatile private var stage = Stage.CHECK
    private val tables get() = RawStaticData.TABLE_INDEX.keys.toList()
    private var tablePos = 0
    private val tableAttempts = HashMap<String, Int>()
    /** GAME 阶段解码的 game.dat 容器，TABLES 阶段切片用，阶段结束释放（不常驻）。 */
    private var gameContainer: ByteArray? = null
    private val mapIds = ArrayList<Int>()
    private var mapPos = 0
    private var nativeEntries: LinkedHashMap<String, String>? = null
    private var nativePaths: List<String>? = null
    private var nativeMarker: MutableMap<String, String>? = null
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
                    if (RawStaticData.preparedFastPath(context)) {
                        // 免解码快路径：表/文本/eventdata 已就绪，直接进入地图复验
                        // （MAPS 对未变地图只做 manifest/container hash 校验，不解码）。
                        stage = Stage.MAPS_LIST
                        return PROGRESS_TABLES
                    }
                    stage = Stage.GAME
                }
                Stage.GAME -> {
                    val container = RawStaticData.decodeGameContainer(context)
                    if (container == null) {
                        deferRetry(frame)
                        return PROGRESS_NONE
                    }
                    // LZMA 原子步骤完成即返回：每帧最多一个原子解码阶段。
                    gameContainer = container
                    tablePos = 0
                    tableAttempts.clear()
                    stage = Stage.TEXT_ZH
                    return PROGRESS_NONE
                }
                Stage.TEXT_ZH -> {
                    if (RawStaticData.textBlob(context, "zh-Hans") == null) {
                        deferRetry(frame)
                        return PROGRESS_NONE
                    }
                    stage = Stage.TEXT_EN
                    return PROGRESS_NONE
                }
                Stage.TEXT_EN -> {
                    if (RawStaticData.textBlob(context, "en") == null) {
                        deferRetry(frame)
                        return PROGRESS_NONE
                    }
                    stage = Stage.EVENT
                    return PROGRESS_NONE
                }
                Stage.EVENT -> {
                    if (RawStaticData.eventData(context) == null) {
                        deferRetry(frame)
                        return PROGRESS_NONE
                    }
                    stage = Stage.TABLES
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
                        stage = Stage.NATIVE_FILES
                    } else {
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
                        stage = Stage.NATIVE_FILES
                    } else {
                        return PROGRESS_NONE
                    }
                }
                Stage.NATIVE_FILES -> {
                    if (!stepNativeFiles(context, frame, deadline)) return PROGRESS_NONE
                    stage = Stage.NATIVE_ACTIVATE
                }
                Stage.NATIVE_ACTIVATE -> {
                    val root = RawStaticData.nativeRootDir(context)
                    if (root == null) {
                        deferRetry(frame)
                        return PROGRESS_NONE
                    }
                    if (NativeBridge.nativeSetStaticRawRoot(root.absolutePath)) {
                        LogFile.info(LogDomain.HTTP, "static raw root activated: ${root.absolutePath}")
                        stage = Stage.DONE
                        return PROGRESS_ALL
                    }
                    LogFile.warn(LogDomain.HTTP, "static raw root activate failed, retry")
                    deferRetry(frame)
                    return PROGRESS_NONE
                }
                Stage.DONE -> return PROGRESS_NONE
            }
        }
    }

    /**
     * 帧内推进 native root 文件落盘。返回 true=清单全部就绪（含 marker 更新）；
     * false=预算用尽或需按帧重试。快路径：marker 哈希与清单一致且文件齐全时零写盘。
     */
    private fun stepNativeFiles(context: Context, frame: Long, deadline: Long): Boolean {
        if (nativeEntries == null) {
            nativeEntries = RawStaticData.nativeRootEntries(context)
            nativePaths = nativeEntries!!.keys.toList()
            nativeMarker = readNativeMarker(context)
            nativePos = 0
        }
        val entries = nativeEntries ?: return true
        val paths = nativePaths ?: return true
        val root = RawStaticData.nativeRootDir(context) ?: run {
            deferRetry(frame)
            return false
        }
        val marker = nativeMarker ?: HashMap<String, String>().also { nativeMarker = it }

        // 快路径：清单条目数一致、每条 hash 命中且文件存在 → 零写盘。
        if (nativePos == 0 && marker.size == entries.size &&
            paths.all { marker[it] == entries[it] && File(root, it).isFile }
        ) {
            return true
        }
        while (nativePos < paths.size && SystemClock.uptimeMillis() < deadline) {
            val relPath = paths[nativePos]
            val expected = entries[relPath].orEmpty()
            if (marker[relPath] != expected || !File(root, relPath).isFile) {
                val blob = RawStaticData.nativeRootBlob(context, relPath)
                if (blob == null || !RawStaticDataIo.atomicWrite(File(root, relPath), blob)) {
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
                marker[relPath] = expected
            }
            nativePos++
        }
        if (nativePos < paths.size) return false
        // 全部落盘后更新 marker（原子写）。写失败不阻塞激活：下次启动快路径不命中，
        // 按清单重写一遍（幂等）。
        val markerJson = JSONObject()
        for ((key, value) in marker) markerJson.put(key, value)
        if (!RawStaticDataIo.atomicWrite(
                File(root, NATIVE_MARKER),
                markerJson.toString().toByteArray(Charsets.UTF_8),
            )
        ) {
            LogFile.warn(LogDomain.HTTP, "raw native marker write failed")
        }
        return true
    }

    /** 读取上一次 materialize 的 marker；缺失/损坏返回空表（全量重写）。 */
    private fun readNativeMarker(context: Context): MutableMap<String, String> {
        val out = HashMap<String, String>()
        val root = RawStaticData.nativeRootDir(context) ?: return out
        val file = File(root, NATIVE_MARKER)
        if (!file.isFile) return out
        val obj = try {
            JSONObject(file.readText(Charsets.UTF_8))
        } catch (_: Throwable) {
            return out
        }
        for (key in obj.keys()) out[key] = obj.optString(key)
        return out
    }

    private fun deferRetry(frame: Long) {
        retryFrame = frame + RETRY_FRAMES
    }
}
