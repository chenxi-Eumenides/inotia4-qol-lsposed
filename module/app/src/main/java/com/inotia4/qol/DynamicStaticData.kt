package com.inotia4.qol

import android.content.Context
import android.os.SystemClock
import com.inotia4.qol.dynamic.EventParser
import com.inotia4.qol.dynamic.MapParser
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.security.MessageDigest

/**
 * 运行时静态数据生成器。
 *
 * 调度：复用 host/infra 已有的帧调度器（`infra::scheduler` 的 logic-pre 点位），
 * 由 native 每帧回调 [onGameFrame]；不创建线程、不使用 sleep/Handler/Executor。
 *
 * 解析：全部在游戏 logic 线程分帧分页执行，单帧预算 [FRAME_BUDGET_MS]；
 * 表记录、文本记录、地图、事件都按块推进，避免一帧长时间占用。
 *
 * 读取方仍使用 `static-data/` JSON schema；生成完成一个文件后用
 * `nativeCoreDataSetAsset` 单条注入 native core.data，不做全量重导入。
 */
object DynamicStaticData {
    private const val ROOT = "static-data"
    private const val READY = ".ready"
    private const val MAP_READY = ".ready-maps"
    private const val EVENT_READY = ".ready-events"
    private const val GAME_RES = "common/game_res"
    private const val GAME_DAT = "game.dat.jpg"
    private const val TEXT_ZH = "memorytext_zhhans.dat.jpg"
    private const val TEXT_EN = "memorytext_en.dat.jpg"
    private const val EVENT_DATA = "eventdata.dat.jpg"
    private const val MAP_ASSET_DIR = "common/game_res"
    private const val FRAME_BUDGET_MS = 25L
    private const val TABLE_RECORDS_PER_STEP = 8
    private const val TEXT_RECORDS_PER_STEP = 100
    private const val MAPS_PER_STEP = 4

    private val TABLE_INDEX = linkedMapOf(
        "CHARCLASSBASE" to 0, "ATTRINITBASE" to 4, "MAXLEVELBASE" to 82,
        "ITEMDATABASE" to 13, "ITEMCLASSBASE" to 14, "ITEMSTATICBASE" to 20,
        "ITEMDESCBASE" to 88, "ITEMRARITYGRADEBASE" to 17, "ITEMGRADEBASE" to 18,
        "ITEMENCHANTBASE" to 19, "ITEMSTATICOPTBASE" to 24, "SKILLDESCBASE" to 34,
        "SKILLTRAINBASE" to 36, "SKILLTRAINPOINTBASE" to 35, "MERCENARYINFOBASE" to 91,
        "MERCENARYSKILLBASE" to 92, "MERCENARYGROUPSKILLBASE" to 93, "MAPINFOBASE" to 58,
        "MAPFEATUREINFOBASE" to 56, "PORTALINFOBASE" to 87, "MONDATABASE" to 47,
        "MONSKILLBASE" to 46, "MONSTERDROPBASE" to 75, "MONAIINFOBASE" to 48,
        "QUESTINFOBASE" to 65, "QUESTGROUPBASE" to 64, "QUESTREWARDBASE" to 70,
        "NPCINFOBASE" to 51, "NPCDESCBASE" to 53, "ITEMOPTINFOBASE" to 23,
    )

    private val TEXT_ID_FIELDS = mapOf(
        "CHARCLASSBASE" to intArrayOf(2),
        "ITEMDATABASE" to intArrayOf(0),
        "SKILLDESCBASE" to intArrayOf(2),
        "MERCENARYINFOBASE" to intArrayOf(2),
        "MAPINFOBASE" to intArrayOf(0),
        "MONDATABASE" to intArrayOf(0),
        "QUESTINFOBASE" to intArrayOf(2, 14, 16, 18),
        "NPCINFOBASE" to intArrayOf(0),
        "NPCDESCBASE" to intArrayOf(1),
        "ITEMDESCBASE" to intArrayOf(2),
    )

    private val MAP_FILE = Regex("""^m\d+\.dat\.jpg$""")
    private val hex = "0123456789abcdef".toCharArray()

    /** 启动期必需表：物品/角色/等级/地图名。其余表按首访问懒解析。 */
    private val HOT_TABLES = listOf(
        "CHARCLASSBASE", "ATTRINITBASE", "MAXLEVELBASE",
        "ITEMDATABASE", "ITEMCLASSBASE", "ITEMSTATICBASE", "ITEMRARITYGRADEBASE",
        "ITEMGRADEBASE", "ITEMENCHANTBASE", "ITEMSTATICOPTBASE", "MAPINFOBASE",
    )

    private val LAZY_GROUPS = linkedMapOf(
        "item_desc" to listOf("ITEMDESCBASE", "ITEMOPTINFOBASE"),
        "skill" to listOf("SKILLDESCBASE", "SKILLTRAINBASE", "SKILLTRAINPOINTBASE"),
        "merc" to listOf("MERCENARYINFOBASE", "MERCENARYSKILLBASE", "MERCENARYGROUPSKILLBASE"),
        "quest" to listOf("QUESTINFOBASE", "QUESTGROUPBASE", "QUESTREWARDBASE"),
        "npc" to listOf("NPCINFOBASE", "NPCDESCBASE"),
        "monster" to listOf("MONDATABASE", "MONSKILLBASE", "MONSTERDROPBASE", "MONAIINFOBASE"),
        "map_detail" to listOf("MAPFEATUREINFOBASE", "PORTALINFOBASE"),
    )

    private val TABLE_GROUP = HashMap<String, String>().apply {
        for ((group, names) in LAZY_GROUPS) for (name in names) put(name, group)
    }

    @Volatile private var baseReady = false
    @Volatile private var cachedGameBlob: ByteArray? = null
    @Volatile private var cachedText: List<String>? = null
    private val pendingLazyGroups = LinkedHashSet<String>()

    @Volatile private var appContext: Context? = null
    @Volatile private var driverActive = false
    private val lock = Any()
    private val queue = ArrayDeque<StepTask>()
    private var active: StepTask? = null
    private var mapsQueued = false
    private var eventsQueued = false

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

    fun read(context: Context?, path: String): String? {
        if (context == null) return null
        val file = cacheFile(context, path) ?: run {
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

    /** API/读取方触发懒解析：地图。 */
    fun requestMaps() {
        val app = appContext ?: return
        synchronized(lock) { requestForPathLocked(app, "maps/tiles.json") }
        ensureDriver()
    }

    /** API/读取方触发懒解析：事件数据集。 */
    fun requestEvents() {
        val app = appContext ?: return
        synchronized(lock) { requestForPathLocked(app, "reverse/events.json") }
        ensureDriver()
    }

    /** API/读取方触发懒解析：单张表所属分组。 */
    fun requestTable(name: String) {
        val app = appContext ?: return
        synchronized(lock) { requestForPathLocked(app, "tables/${name.uppercase()}.json") }
        ensureDriver()
    }

    /** 懒解析结果是否已落盘，供 API 首请求返回 pending 而非旧数据。 */
    fun isPathReady(path: String): Boolean {
        val app = appContext ?: return false
        return cacheFile(app, path) != null
    }

    /** 启动帧驱动；只排队，不做任何解析。 */
    fun start(context: Context) {
        val app = context.applicationContext ?: context
        synchronized(lock) {
            appContext = app
            if (queue.none { it is BaseTask } && active !is BaseTask) {
                queue.addLast(BaseTask(app))
            }
        }
        ensureDriver()
    }

    /** native 帧调度器回调；只在本帧预算内推进一个任务。 */
    @JvmStatic
    fun onGameFrame(frame: Long) {
        val app = appContext ?: return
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
                        is MapTask -> mapsQueued = false
                        is EventTask -> eventsQueued = false
                    }
                }
                true
            }
            val elapsed = SystemClock.uptimeMillis() - started
            if (elapsed > 30) {
                LogFile.warn(LogDomain.HTTP, "dynamic frame task ${task.javaClass.simpleName} took ${elapsed}ms")
            }
            if (!done) return
            synchronized(lock) {
                active = null
                if (task is BaseTask && task.ready) {
                    LogFile.info(LogDomain.HTTP, "dynamic base ready")
                    baseReady = true
                    cachedGameBlob = task.gameBlob
                    cachedText = task.zhText
                    for (group in pendingLazyGroups.toList()) requestLazyGroupLocked(app, group)
                    pendingLazyGroups.clear()
                    queue.addLast(ConsumerTask("map_names") { ModuleRuntimeBootstrap.refreshMapNames() })
                }
                if (task is TableTask) {
                    StaticData.invalidate()
                }
                if (task is MapTask) {
                    queue.addLast(ConsumerTask("map_names") { ModuleRuntimeBootstrap.refreshMapNames() })
                }
            }
        }
        // No explicit wakeup: the native frame task stays registered and is cheap when idle.
    }

    private fun ensureDriver() {
        if (driverActive) return
        if (NativeBridge.nativeDynamicFrameStart()) driverActive = true
    }

    private fun requestForPath(context: Context, path: String) {
        synchronized(lock) { requestForPathLocked(context, path) }
    }

    private fun requestForPathLocked(context: Context, path: String) {
        when {
            path.startsWith("maps/") -> {
                if (mapsQueued || cacheFile(context, path) != null) return
                mapsQueued = true
                queue.addLast(MapTask(context))
            }
            path == "reverse/events.json" -> {
                if (eventsQueued || cacheFile(context, path) != null) return
                eventsQueued = true
                queue.addLast(EventTask(context))
            }
            path.startsWith("tables/") -> {
                val name = path.removePrefix("tables/").removeSuffix(".json")
                val group = TABLE_GROUP[name] ?: return
                if (cacheFile(context, path) != null) return
                requestLazyGroupLocked(context, group)
            }
        }
    }

    private fun requestLazyGroupLocked(context: Context, group: String) {
        if (!baseReady) {
            pendingLazyGroups.add(group)
            return
        }
        val names = LAZY_GROUPS[group] ?: return
        if (names.none { cacheFile(context, "tables/$it.json") == null && it in TABLE_INDEX }) return
        val cache = cacheDir(context) ?: return
        val game = cachedGameBlob
        val text = cachedText
        if (game != null && text != null) {
            queue.addLast(TableTask(context, cache, game, text, names, group))
        } else {
            queue.addLast(LazyTableTask(context, cache, names, group))
        }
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

    private class BaseTask(private val context: Context) : StepTask {
        private enum class Stage { SOURCE, DECODE_GAME, DECODE_ZH, DECODE_EN, TABLES, TEXT_ZH, TEXT_EN, DONE }
        private var stage = Stage.SOURCE
        private var gameDat: ByteArray? = null
        private var zhDat: ByteArray? = null
        private var enDat: ByteArray? = null
        var gameBlob: ByteArray? = null
            private set
        var zhText: List<String>? = null
            private set
        private var enText: List<String>? = null
        private var tableTask: TableTask? = null
        private var textTask: TextTask? = null
        private var signature = ""
        var ready = false
            private set

        override fun step(deadline: Long): Boolean {
            val cache = DynamicStaticData.cacheDir(context) ?: return true
            when (stage) {
                Stage.SOURCE -> {
                    gameDat = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.GAME_DAT}") ?: return true
                    zhDat = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.TEXT_ZH}") ?: return true
                    enDat = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.TEXT_EN}")
                    signature = DynamicStaticData.signature(gameDat, zhDat, enDat)
                    if (File(cache, DynamicStaticData.READY).takeIf { it.isFile }?.readText() == signature &&
                        File(cache, "tables/ITEMDATABASE.json").isFile &&
                        File(cache, "text/zh-Hans.json").isFile
                    ) {
                        StaticData.invalidate()
                        ready = true
                        stage = Stage.DONE
                        return true
                    }
                    stage = Stage.DECODE_GAME
                }
                Stage.DECODE_GAME -> {
                    gameBlob = NativeBridge.nativeDecodeGameResource(gameDat!!) ?: return false
                    stage = Stage.DECODE_ZH
                }
                Stage.DECODE_ZH -> {
                    val blob = NativeBridge.nativeDecodeGameResource(zhDat!!) ?: return false
                    zhText = DynamicStaticData.parseMemoryText(blob)
                    stage = Stage.DECODE_EN
                }
                Stage.DECODE_EN -> {
                    enText = enDat?.let {
                        NativeBridge.nativeDecodeGameResource(it)?.let(::parseMemoryText)
                    }
                    stage = Stage.TABLES
                }
                Stage.TABLES -> {
                    val task = tableTask ?: TableTask(context, cache, gameBlob!!, zhText!!, DynamicStaticData.HOT_TABLES, "").also { tableTask = it }
                    if (task.step(deadline)) {
                        tableTask = null
                        stage = Stage.TEXT_ZH
                    }
                }
                Stage.TEXT_ZH -> {
                    val task = textTask ?: TextTask(cache, "zh-Hans", zhText!!).also { textTask = it }
                    if (task.step(deadline)) {
                        textTask = null
                        stage = Stage.TEXT_EN
                    }
                }
                Stage.TEXT_EN -> {
                    val text = enText
                    if (text == null) {
                        File(cache, DynamicStaticData.READY).writeText(signature, Charsets.UTF_8)
                        StaticData.invalidate()
                        ready = true
                        stage = Stage.DONE
                        return true
                    }
                    val task = textTask ?: TextTask(cache, "en", text).also { textTask = it }
                    if (task.step(deadline)) {
                        textTask = null
                        File(cache, DynamicStaticData.READY).writeText(signature, Charsets.UTF_8)
                        StaticData.invalidate()
                        ready = true
                        stage = Stage.DONE
                        return true
                    }
                }
                Stage.DONE -> return true
            }
            return false
        }
    }

    private class LazyTableTask(
        private val context: Context,
        private val cache: File,
        private val names: List<String>,
        private val group: String,
    ) : StepTask {
        private enum class Stage { SOURCE, DECODE_GAME, DECODE_ZH, TABLE, DONE }
        private var stage = Stage.SOURCE
        private var gameDat: ByteArray? = null
        private var zhDat: ByteArray? = null
        private var gameBlob: ByteArray? = null
        private var text: List<String>? = null
        private var tableTask: TableTask? = null

        override fun step(deadline: Long): Boolean {
            when (stage) {
                Stage.SOURCE -> {
                    gameDat = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.GAME_DAT}") ?: return true
                    zhDat = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.TEXT_ZH}") ?: return true
                    stage = Stage.DECODE_GAME
                }
                Stage.DECODE_GAME -> {
                    gameBlob = NativeBridge.nativeDecodeGameResource(gameDat!!) ?: return false
                    stage = Stage.DECODE_ZH
                }
                Stage.DECODE_ZH -> {
                    text = DynamicStaticData.parseMemoryText(NativeBridge.nativeDecodeGameResource(zhDat!!) ?: return false)
                    DynamicStaticData.cachedGameBlob = gameBlob
                    DynamicStaticData.cachedText = text
                    stage = Stage.TABLE
                }
                Stage.TABLE -> {
                    val task = tableTask ?: TableTask(context, cache, gameBlob!!, text!!, names, group).also { tableTask = it }
                    if (task.step(deadline)) {
                        StaticData.invalidate()
                        stage = Stage.DONE
                        return true
                    }
                }
                Stage.DONE -> return true
            }
            return false
        }
    }

    private class TableTask(
        private val context: Context,
        private val cache: File,
        private val gameBlob: ByteArray,
        private val text: List<String>,
        private val names: List<String>,
        val group: String,
    ) : StepTask {
        private val tables = DynamicStaticData.parseExcelTables(gameBlob)
        private var namePos = 0
        private var tableName: String? = null
        private var recordCount = 0
        private var recordSize = 0
        private var body = ByteArray(0)
        private var recordPos = 0
        private val json = StringBuilder()

        override fun step(deadline: Long): Boolean {
            while (SystemClock.uptimeMillis() < deadline) {
                val name = tableName
                if (name == null) {
                    if (namePos >= names.size) return true
                    if (!startTable(names[namePos])) {
                        namePos++
                        continue
                    }
                    continue
                }
                val end = minOf(recordCount, recordPos + DynamicStaticData.TABLE_RECORDS_PER_STEP)
                val offsets = DynamicStaticData.TEXT_ID_FIELDS[name!!] ?: intArrayOf()
                while (recordPos < end) {
                    if (recordPos > 0) json.append(',')
                    json.append('{').append("\"hex\":\"")
                    json.append(DynamicStaticData.toHex(body, recordPos * recordSize, (recordPos + 1) * recordSize))
                    json.append("\",\"u16\":[")
                    var p = recordPos * recordSize
                    var first = true
                    while (p + 1 < (recordPos + 1) * recordSize) {
                        if (!first) json.append(',')
                        first = false
                        json.append(DynamicStaticData.readU16(body, p))
                        p += 2
                    }
                    json.append(']')
                    val start = recordPos * recordSize
                    for (field in offsets) {
                        val pos = start + field
                        if (pos + 1 >= start + recordSize) continue
                        val textId = DynamicStaticData.readU16(body, pos)
                        if (textId in text.indices && text[textId].isNotEmpty()) {
                            json.append(",\"text_").append(field).append("\":")
                            DynamicStaticData.appendQuoted(json, text[textId])
                        }
                    }
                    json.append('}')
                    recordPos++
                }
                if (recordPos >= recordCount) {
                    json.append(']').append('}')
                    val payload = json.toString()
                    val dir = File(cache, "tables")
                    if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) {
                        File(dir, "$name.json").writeText(payload, Charsets.UTF_8)
                    }
                    NativeBridge.nativeCoreDataSetAsset(
                        "tables/$name.json",
                        payload.toByteArray(Charsets.UTF_8),
                    )
                    namePos++
                    tableName = null
                }
            }
            return false
        }

        private fun startTable(name: String): Boolean {
            val index = DynamicStaticData.TABLE_INDEX[name] ?: return false
            if (index >= tables.size) return false
            val parsed = DynamicStaticData.parseTableRecords(tables[index]) ?: return false
            tableName = name
            recordCount = parsed.first
            recordSize = parsed.second
            body = parsed.third
            recordPos = 0
            json.clear()
            json.append("{\"table\":")
            DynamicStaticData.appendQuoted(json, name)
            json.append(",\"index\":").append(DynamicStaticData.TABLE_INDEX[name] ?: -1)
            json.append(",\"record_count\":").append(recordCount)
            json.append(",\"record_size\":").append(recordSize)
            json.append(",\"records\":[")
            return true
        }
    }

    private class TextTask(
        private val cache: File,
        private val lang: String,
        private val text: List<String>,
    ) : StepTask {
        private var pos = 0
        private val json = StringBuilder()

        override fun step(deadline: Long): Boolean {
            if (json.isEmpty()) json.append('[')
            while (SystemClock.uptimeMillis() < deadline && pos < text.size) {
                val end = minOf(text.size, pos + DynamicStaticData.TEXT_RECORDS_PER_STEP)
                while (pos < end) {
                    if (pos > 0) json.append(',')
                    DynamicStaticData.appendQuoted(json, text[pos])
                    pos++
                }
            }
            if (pos < text.size) return false
            json.append(']')
            val payload = json.toString()
            val dir = File(cache, "text")
            if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) {
                File(dir, "$lang.json").writeText(payload, Charsets.UTF_8)
            }
            NativeBridge.nativeCoreDataSetAsset("text/$lang.json", payload.toByteArray(Charsets.UTF_8))
            return true
        }
    }

    private class MapTask(private val context: Context) : StepTask {
        private enum class Stage { LIST, HASH, DECODE, WRITE_TILES, WRITE_EXITS, DONE }
        private var stage = Stage.LIST
        private val sources = LinkedHashMap<String, ByteArray>()
        private val names = ArrayList<String>()
        private var listedNames: List<String> = emptyList()
        private var hashPos = 0
        private var digest: MessageDigest? = null
        private var pos = 0
        private val tiles = JSONObject()
        private val exits = JSONObject()
        private var signature = ""

        override fun step(deadline: Long): Boolean {
            val cache = DynamicStaticData.cacheDir(context) ?: return true
            when (stage) {
                Stage.LIST -> {
                    val listed = try {
                        context.assets.list(DynamicStaticData.MAP_ASSET_DIR)?.toList().orEmpty()
                    } catch (_: Throwable) {
                        emptyList()
                    }
                    listedNames = listed.filter { DynamicStaticData.MAP_FILE.matches(it) }.sorted()
                    if (listedNames.isEmpty()) return true
                    digest = MessageDigest.getInstance("SHA-256")
                    hashPos = 0
                    stage = Stage.HASH
                    return false
                }
                Stage.HASH -> {
                    var count = 0
                    while (hashPos < listedNames.size && count < 64 &&
                        SystemClock.uptimeMillis() < deadline
                    ) {
                        val name = listedNames[hashPos++]
                        val source = DynamicStaticData.readAsset(
                            context, "${DynamicStaticData.MAP_ASSET_DIR}/$name",
                        ) ?: continue
                        sources[name] = source
                        names.add(name)
                        digest!!.update(name.toByteArray(Charsets.UTF_8))
                        digest!!.update(source)
                        count++
                    }
                    if (hashPos < listedNames.size) return false
                    signature = digest!!.digest().joinToString("") { "%02x".format(it) }
                    if (File(cache, DynamicStaticData.MAP_READY).takeIf { it.isFile }?.readText() == signature &&
                        File(cache, "maps/tiles.json").isFile && File(cache, "maps/exits.json").isFile
                    ) return true
                    stage = Stage.DECODE
                }
                Stage.DECODE -> {
                    var parsed = 0
                    while (pos < names.size && parsed < DynamicStaticData.MAPS_PER_STEP &&
                        SystemClock.uptimeMillis() < deadline
                    ) {
                        val name = names[pos++]
                        val blob = NativeBridge.nativeDecodeGameResource(sources[name]!!) ?: continue
                        MapParser.appendOne(name.removeSuffix(".jpg"), blob, tiles, exits)
                        parsed++
                    }
                    if (pos >= names.size) stage = Stage.WRITE_TILES
                }
                Stage.WRITE_TILES -> {
                    val tilesJson = tiles.toString()
                    val dir = File(cache, "maps")
                    if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) {
                        File(dir, "tiles.json").writeText(tilesJson, Charsets.UTF_8)
                        NativeBridge.nativeCoreDataSetAsset(
                            "maps/tiles.json", tilesJson.toByteArray(Charsets.UTF_8),
                        )
                    }
                    stage = Stage.WRITE_EXITS
                    return false
                }
                Stage.WRITE_EXITS -> {
                    val exitsJson = exits.toString()
                    val dir = File(cache, "maps")
                    if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) {
                        File(dir, "exits.json").writeText(exitsJson, Charsets.UTF_8)
                        NativeBridge.nativeCoreDataSetAsset(
                            "maps/exits.json", exitsJson.toByteArray(Charsets.UTF_8),
                        )
                    }
                    File(cache, DynamicStaticData.MAP_READY).writeText(signature, Charsets.UTF_8)
                    StaticData.invalidate()
                    stage = Stage.DONE
                    return true
                }
                Stage.DONE -> return true
            }
            return false
        }
    }

    private class EventTask(private val context: Context) : StepTask {
        private enum class Stage { SOURCE, DECODE_GAME, DECODE_EVENT, DECODE_ZH, PARSE, WRITE, DONE }
        private var stage = Stage.SOURCE
        private var game: ByteArray? = null
        private var event: ByteArray? = null
        private var zh: ByteArray? = null
        private var gameBlob: ByteArray? = null
        private var eventBlob: ByteArray? = null
        private var text: List<String>? = null
        private var session: EventParser.Session? = null
        private var signature = ""

        override fun step(deadline: Long): Boolean {
            val cache = DynamicStaticData.cacheDir(context) ?: return true
            when (stage) {
                Stage.SOURCE -> {
                    game = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.GAME_DAT}") ?: return true
                    event = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.EVENT_DATA}") ?: return true
                    zh = DynamicStaticData.readAsset(context, "${DynamicStaticData.GAME_RES}/${DynamicStaticData.TEXT_ZH}") ?: return true
                    signature = DynamicStaticData.signature(game, event, zh)
                    if (File(cache, DynamicStaticData.EVENT_READY).takeIf { it.isFile }?.readText() == signature &&
                        File(cache, "reverse/events.json").isFile
                    ) return true
                    stage = Stage.DECODE_GAME
                }
                Stage.DECODE_GAME -> {
                    gameBlob = NativeBridge.nativeDecodeGameResource(game!!) ?: return false
                    stage = Stage.DECODE_EVENT
                }
                Stage.DECODE_EVENT -> {
                    eventBlob = NativeBridge.nativeDecodeGameResource(event!!) ?: return false
                    stage = Stage.DECODE_ZH
                }
                Stage.DECODE_ZH -> {
                    val blob = NativeBridge.nativeDecodeGameResource(zh!!) ?: return false
                    text = DynamicStaticData.parseMemoryText(blob)
                    session = EventParser.Session.create(gameBlob!!, eventBlob!!, text!!)
                    stage = Stage.PARSE
                }
                Stage.PARSE -> {
                    val task = session ?: return true
                    if (task.step(deadline)) stage = Stage.WRITE
                }
                Stage.WRITE -> {
                    val json = session!!.result()
                    val dir = File(cache, "reverse")
                    if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) {
                        File(dir, "events.json").writeText(json, Charsets.UTF_8)
                    }
                    NativeBridge.nativeCoreDataSetAsset("reverse/events.json", json.toByteArray(Charsets.UTF_8))
                    File(cache, DynamicStaticData.EVENT_READY).writeText(signature, Charsets.UTF_8)
                    StaticData.invalidate()
                    stage = Stage.DONE
                    return true
                }
                Stage.DONE -> return true
            }
            return false
        }
    }

    // ---------------------------------------------------------------------
    // byte/JSON helpers
    // ---------------------------------------------------------------------

    private fun readAsset(context: Context, path: String): ByteArray? {
        try {
            context.assets.open(path).use { return it.readBytes() }
        } catch (_: Throwable) {
            // LSPatch 集成包可能把原始 APK 放在 assets/lspatch/origin.apk；改用 zip 读取。
        }
        val apps = buildList {
            context.applicationInfo.sourceDir?.let { add(File(it)) }
            context.applicationInfo.splitSourceDirs?.forEach { add(File(it)) }
        }
        for (app in apps) readZipEntry(app, "assets/$path")?.let { return it }
        for (app in apps) readNestedApkEntry(app, "assets/lspatch/origin.apk", "assets/$path")?.let { return it }
        LogFile.warn(LogDomain.HTTP, "dynamic static-data asset missing: $path")
        return null
    }

    private fun readZipEntry(file: File, entry: String): ByteArray? {
        if (!file.isFile) return null
        return try {
            java.util.zip.ZipFile(file).use { zip ->
                val item = zip.getEntry(entry) ?: return null
                zip.getInputStream(item).use { it.readBytes() }
            }
        } catch (_: Throwable) {
            null
        }
    }

    private fun readNestedApkEntry(file: File, inner: String, entry: String): ByteArray? {
        if (!file.isFile) return null
        return try {
            java.util.zip.ZipFile(file).use { zip ->
                val item = zip.getEntry(inner) ?: return null
                java.util.zip.ZipInputStream(zip.getInputStream(item)).use { stream ->
                    var next = stream.nextEntry
                    while (next != null) {
                        if (next.name == entry) return stream.readBytes()
                        next = stream.nextEntry
                    }
                }
            }
            null
        } catch (_: Throwable) {
            null
        }
    }

    private fun signature(vararg blobs: ByteArray?): String {
        val digest = MessageDigest.getInstance("SHA-256")
        for (blob in blobs) {
            if (blob == null) {
                digest.update(0.toByte())
            } else {
                digest.update(1.toByte())
                digest.update(byteArrayOf(
                    (blob.size ushr 24).toByte(),
                    (blob.size ushr 16).toByte(),
                    (blob.size ushr 8).toByte(),
                    blob.size.toByte(),
                ))
                digest.update(blob)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    private fun parseMemoryText(blob: ByteArray): List<String> {
        require(blob.size >= 4) { "memorytext too small" }
        val count = readU32(blob, 0)
        require(count in 1..1_000_000) { "memorytext count $count" }
        val tableEnd = 4 + count * 3
        require(tableEnd <= blob.size) { "memorytext table overflow" }
        val out = ArrayList<String>(count)
        for (i in 0 until count) {
            val offset = readU24(blob, 4 + i * 3)
            require(offset in 0 until blob.size) { "memorytext offset $offset" }
            var end = offset
            while (end < blob.size && blob[end] != 0.toByte()) end++
            out.add(String(blob, offset, end - offset, Charsets.UTF_8))
        }
        return out
    }

    private fun parseExcelTables(blob: ByteArray): Array<ByteArray> {
        require(blob.size >= 5) { "excel blob too small" }
        val tableCount = readU16(blob, 0)
        val headerSize = 2 + (tableCount + 1) * 3
        require(headerSize <= blob.size) { "excel header overflow" }
        val offsets = IntArray(tableCount + 1) { readU24(blob, 2 + it * 3) }
        require(offsets[0] == 0) { "excel offsets not zero-based" }
        return Array(tableCount) { index ->
            val from = headerSize + offsets[index]
            val to = headerSize + offsets[index + 1]
            blob.copyOfRange(from.coerceIn(0, blob.size), to.coerceIn(from, blob.size))
        }
    }

    private fun parseTableRecords(tableBlob: ByteArray): Triple<Int, Int, ByteArray>? {
        if (tableBlob.size < 6) return null
        val recordCount = readU32(tableBlob, 0)
        val recordSize = readU16(tableBlob, 4)
        if (recordCount == 0 || recordSize == 0) return null
        val body = tableBlob.copyOfRange(6, tableBlob.size)
        val actual = minOf(recordCount, body.size / recordSize)
        return Triple(actual, recordSize, body)
    }

    private fun appendQuoted(out: StringBuilder, value: String) {
        out.append('"')
        for (ch in value) {
            when (ch) {
                '"' -> out.append("\\\"")
                '\\' -> out.append("\\\\")
                '\n' -> out.append("\\n")
                '\r' -> out.append("\\r")
                '\t' -> out.append("\\t")
                else -> if (ch < ' ') out.append("\\u%04x".format(ch.code)) else out.append(ch)
            }
        }
        out.append('"')
    }

    private fun toHex(blob: ByteArray, start: Int, end: Int): String {
        val out = CharArray((end - start) * 2)
        var o = 0
        for (i in start until end) {
            val v = blob[i].toInt() and 0xFF
            out[o++] = hex[v ushr 4]
            out[o++] = hex[v and 0x0F]
        }
        return String(out)
    }

    private fun readU16(blob: ByteArray, offset: Int): Int =
        (blob[offset].toInt() and 0xFF) or ((blob[offset + 1].toInt() and 0xFF) shl 8)

    private fun readU24(blob: ByteArray, offset: Int): Int =
        (blob[offset].toInt() and 0xFF) or
            ((blob[offset + 1].toInt() and 0xFF) shl 8) or
            ((blob[offset + 2].toInt() and 0xFF) shl 16)

    private fun readU32(blob: ByteArray, offset: Int): Int =
        (blob[offset].toInt() and 0xFF) or
            ((blob[offset + 1].toInt() and 0xFF) shl 8) or
            ((blob[offset + 2].toInt() and 0xFF) shl 16) or
            ((blob[offset + 3].toInt() and 0xFF) shl 24)
}
