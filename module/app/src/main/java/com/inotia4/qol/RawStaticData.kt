package com.inotia4.qol

import android.content.Context
import com.inotia4.qol.dynamic.MapParser
import org.json.JSONObject
import java.io.File

/**
 * raw 静态数据读取（docs/refactor/static-data-raw.md）。
 *
 * 存储布局：
 * - 基线：模块 assets `static-raw/base/`（manifest.json，tables/text 的 .bin 与 maps 的 .qmap）。
 * - 运行时：`QolPaths.root()/static-data/raw/`：active.json、variants/<variant>.json、
 *   blobs/<sha256>（变体独有 blob）、decoded/<source-sha>（解码源缓存）、
 *   native/（Phase 2B：materialize 给 native static_raw 的 root，见 RawStaticDataFrames）。
 *
 * 语义：
 * - 变体身份 = sha256(game.dat + memorytext_zhhans + memorytext_en + eventdata 源)，不解码。
 * - 资源按内容 hash 复用：命中基线 hash 时 source=base 不复制；否则写 blobs/<hash>。
 * - 表/文本/eventdata/地图的解码与切表只在游戏帧内执行（RawStaticDataFrames）；
 *   启动后台与 HTTP 线程不做游戏 LZMA 解码。
 * - tableJson/textJson/eventsJson/mapJson 等只从已准备的 raw 产物生成 JSON，调用线程
 *   直接返回，不落盘缓存、不注入 native core.data；未准备时返回 null（HTTP 层转 503）。
 * - HTTP 读取路径一律走只读 peekActiveManifest（不创建、不落盘 manifest，无变体指纹
 *   时直接视为未准备）；会创建/落盘 manifest 的 activeManifest 只允许帧内准备路径
 *   （prepareTableRaw/textBlob/eventData/map）调用。
 * - raw 失败时返回 null 并记 warn。内置 `assets/static-fallback` 仅保留
 *   tables/QUESTS.json（派生任务数据，raw 无对应切表）；其余路径 raw 失败即 null。
 * - start() 每次启动无条件幂等清理旧 JSON 派生缓存（static-data/ 下 maps/reverse/
 *   tables/text、.ready*、.schema 与 raw/json）；不做 .schema 门控（旧安装可能在
 *   marker 后又产生了缓存），这些路径已无运行时读取方，删除安全。
 */
object RawStaticData {
    private const val BASE = "static-raw/base"
    private const val RAW_DIR = "static-data/raw"

    /** 游戏 assets 内地图/容器资源目录（RawStaticDataFrames MAPS 阶段列表地图 id 用）。 */
    internal const val GAME_RES = "common/game_res"
    /** 游戏 assets 内地图容器文件名（m<id>.dat.jpg）→ id 提取；CHECK fastPath 与 MAPS 共用。 */
    internal val MAP_ID_FILE = Regex("""^m(\d+)\.dat\.jpg$""")
    private const val GAME_DAT = "game.dat.jpg"
    private const val TEXT_ZH = "memorytext_zhhans.dat.jpg"
    private const val TEXT_EN = "memorytext_en.dat.jpg"
    private const val EVENT_DATA = "eventdata.dat.jpg"
    private const val DECODE_RETRY_MS = 5_000L

    /**
     * 表名 → excel 容器内切表序号：基线 manifest 的全部 tables/ 条目（100 张），
     * 首次访问时懒加载。基线 manifest 缺失（纯运行时路径）时回退旧 catalog 30 张
     * 硬编码（[FALLBACK_TABLE_INDEX]），保证 HTTP catalog/帧准备仍有可服务集合。
     */
    internal val TABLE_INDEX: Map<String, Int>
        get() = synchronized(lock) {
            tableIndexCache ?: loadTableIndex().also { tableIndexCache = it }
        }

    @Volatile private var tableIndexCache: Map<String, Int>? = null

    /** 基线 manifest 缺失时的回退表集合（旧 catalog 30 张）。 */
    private val FALLBACK_TABLE_INDEX: Map<String, Int> = linkedMapOf(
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

    /** 从基线 manifest 读表集合（表名按 manifest 键序，即离线生成序）。 */
    private fun loadTableIndex(): Map<String, Int> {
        val ctx = appContext ?: return FALLBACK_TABLE_INDEX
        val assets = baseManifest()?.optJSONObject("assets") ?: return FALLBACK_TABLE_INDEX
        val out = LinkedHashMap<String, Int>()
        for (key in assets.keys()) {
            if (!key.startsWith("tables/")) continue
            val entry = assets.optJSONObject(key) ?: continue
            val name = key.removePrefix("tables/")
            val index = entry.optInt("table_index", -1)
            if (name.isNotEmpty() && index >= 0) out[name] = index
        }
        if (out.isEmpty()) return FALLBACK_TABLE_INDEX
        return out
    }

    /** 表名 → 注入 text_<offset> 的记录内 u16 偏移。
     * 与 scripts/data/export_tables.py 的 TEXT_ID_FIELDS 逐项一致（18 张表）；
     * 对齐由 scripts/data/check_text_fields.py 校验。 */
    internal val TEXT_ID_FIELDS = mapOf(
        "CHARCLASSBASE" to intArrayOf(2),
        "ITEMDATABASE" to intArrayOf(0),
        "SKILLDESCBASE" to intArrayOf(2),
        "MERCENARYINFOBASE" to intArrayOf(2),
        "MAPINFOBASE" to intArrayOf(0),
        "MONDATABASE" to intArrayOf(0),
        "QUESTINFOBASE" to intArrayOf(2, 14, 16, 18),
        "NPCINFOBASE" to intArrayOf(0),
        "NPCDESCBASE" to intArrayOf(1),
        "HELPTEXTBASE" to intArrayOf(1),
        "TEXTDATABASE" to intArrayOf(0),
        "TIPBASE" to intArrayOf(1),
        "ITEMDESCBASE" to intArrayOf(2),
        "ACTDATABASE" to intArrayOf(2),
        "STATUSBASE" to intArrayOf(1),
        "CONDITIONBASE" to intArrayOf(1),
        "BUFFDATABASE" to intArrayOf(1),
        "CHOICEBASE" to intArrayOf(0),
    )

    /**
     * catalog 表列表：基线 manifest 的全部 raw 表（TABLE_INDEX 顺序，100 张）。
     * QUESTS 不在其中：它是离线派生富化数据（assets static-fallback），无 raw 切表，
     * 仅供 StaticData 派生任务读取，不再出现在公开 catalog。
     */
    internal val CATALOG_TABLES: List<String>
        get() = TABLE_INDEX.keys.toList()

    /** lang → memorytext 源资产。 */
    internal val TEXT_LANG_SOURCES = mapOf("zh-Hans" to TEXT_ZH, "en" to TEXT_EN)

    @Volatile private var appContext: Context? = null
    private val lock = Any()

    @Volatile private var baseManifest: JSONObject? = null
    @Volatile private var baseManifestAttempted = false
    private var variantId: String? = null
    private var active: JSONObject? = null

    private val textCache = HashMap<String, List<String>>()
    private val decodeFailures = HashMap<String, Long>()
    /** 基线地图单文件索引（避免逐图 assets 打开）；缺省时回退单文件 qmap。 */
    private var baseMapIndex: ByteArray? = null
    private var baseMapIndexAttempted = false
    private val baseMapRanges = HashMap<Int, IntArray>()

    /** 单张表 raw 产物：blob 为 `u32 count + u16 size + body`；body 是去掉 6 字节表头的记录区。 */
    class RawTable(
        val name: String,
        val index: Int,
        val hash: String,
        val blob: ByteArray,
        val body: ByteArray,
        val recordCount: Int,
        val recordSize: Int,
    )

    class RawText(val lang: String, val hash: String, val blob: ByteArray)

    /** 挂载 application context（基线 manifest 懒加载用），并幂等清理旧派生缓存。 */
    fun start(context: Context) {
        val app = context.applicationContext ?: context
        appContext = app
        cleanupDerivedCaches(app)
    }

    /**
     * 旧 JSON 派生缓存无条件幂等清理：`static-data/` 下的 maps/reverse/tables/text、
     * `.ready*` 标记、`.schema`（Phase 1 的一次性迁移标记）与 `raw/json`。这些路径
     * 已无任何运行时读取方，删除是安全幂等操作；不做 `.schema` 门控——旧安装可能
     * 在 marker 写入后产生了新缓存（或更早版本清理列表不全）。清理失败只 warn，
     * 不影响启动；raw/ 的 active/variants/blobs/decoded/native 不动。
     */
    private fun cleanupDerivedCaches(context: Context) {
        val dir = rawDir(context) ?: return
        val root = dir.parentFile ?: return
        val legacy = listOf(
            "maps", "reverse", "tables", "text", ".ready", ".ready-maps", ".ready-events", ".schema",
        )
        var removed = 0
        try {
            for (name in legacy) {
                val target = File(root, name)
                if (target.exists() && (if (target.isDirectory) target.deleteRecursively() else target.delete())) {
                    removed++
                }
            }
            val rawJson = File(dir, "json")
            if (rawJson.exists() && rawJson.deleteRecursively()) removed++
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "legacy derived cache cleanup failed: ${t.message}")
            return
        }
        if (removed > 0) LogFile.info(LogDomain.HTTP, "legacy derived cache cleanup: removed=$removed")
    }

    // -----------------------------------------------------------------
    // 帧准备产物读取（只读已准备 raw，绝不触发解码）
    // -----------------------------------------------------------------

    /** maps 批准备是否已完成（RawStaticDataFrames MAPS 阶段设置；HTTP 404/503 判定用）。 */
    @Volatile internal var mapsPrepared = false

    /** 表名是否属于 raw catalog（未知表 HTTP 应答 404，已知表未准备应答 503）。 */
    internal fun knownTable(nameArg: String): Boolean = nameArg.uppercase() in TABLE_INDEX

    /** lang 是否属于支持的文本语言。 */
    internal fun knownTextLang(lang: String): Boolean = lang in TEXT_LANG_SOURCES

    /** manifest 已登记条目 → blob；未登记或 blob 不可读返回 null（不触发解码、不创建 manifest）。 */
    private fun manifestBlob(context: Context, key: String, baseSuffix: String = ".bin"): Pair<String, ByteArray>? {
        synchronized(lock) {
            val entry = peekActiveManifest(context)?.optJSONObject("assets")?.optJSONObject(key)
                ?: return null
            val hash = entry.optString("hash")
            if (hash.isEmpty()) return null
            val blob = blobFor(context, key, hash, baseSuffix) ?: return null
            return hash to blob
        }
    }

    /** 已准备的单表 raw（帧准备登记过 manifest 且 blob 可读）。 */
    internal fun preparedTable(context: Context, nameArg: String): RawTable? {
        val name = nameArg.uppercase()
        val index = TABLE_INDEX[name] ?: return null
        val (hash, blob) = manifestBlob(context, "tables/$name") ?: return null
        val parsed = RawStaticDataIo.parseTableRecords(blob) ?: run {
            LogFile.warn(LogDomain.HTTP, "raw table records invalid: $name")
            return null
        }
        return RawTable(name, index, hash, blob, parsed.third, parsed.first, parsed.second)
    }

    /** 已准备的 memorytext raw blob。 */
    internal fun preparedTextBlob(context: Context, lang: String): RawText? =
        manifestBlob(context, "text/$lang")?.let { RawText(lang, it.first, it.second) }

    /** 已准备的 eventdata raw blob。 */
    internal fun preparedEventData(context: Context): RawEvent? =
        manifestBlob(context, "eventdata")?.let { RawEvent(it.first, it.second) }

    /**
     * 已准备的单图 raw：只读 manifest 条目 + blob（base 命中读 assets，变体读 blobs），
     * 不读地图源资产、不解码；maps 帧准备未完成或该图失败时返回 null。
     * 与 [map] 不同：本函数绝不触发解码，HTTP 线程可安全调用。
     */
    internal fun preparedMapLocked(context: Context, mapId: Int): RawMap? {
        if (mapId < 0 || !mapsPrepared) return null
        synchronized(lock) {
            val key = "maps/m$mapId"
            val entry = peekActiveManifest(context)?.optJSONObject("assets")?.optJSONObject(key)
                ?: return null
            val hash = entry.optString("hash")
            if (hash.isEmpty()) return null
            val blob = if (baseManifest()?.optJSONObject("assets")?.optJSONObject(key)
                    ?.optString("hash") == hash
            ) {
                readBaseMapBlob(context, mapId, hash)
            } else {
                blobFor(context, key, hash, baseSuffix = ".qmap")
            } ?: return null
            return RawMap(
                mapId, hash, entry.optString("source_hash"), blob,
                entry.optInt("width"), entry.optInt("height"),
                entry.optInt("blocking_count"), entry.optInt("exit_count"),
            )
        }
    }

    /** 地图 id 是否存在（运行时或基线 manifest 登记）；未知 id HTTP 应答 404。 */
    internal fun knownMap(context: Context, mapId: Int): Boolean {
        if (mapId < 0) return false
        val key = "maps/m$mapId"
        synchronized(lock) {
            if (peekActiveManifest(context)?.optJSONObject("assets")?.optJSONObject(key) != null) return true
        }
        return baseManifest()?.optJSONObject("assets")?.optJSONObject(key) != null
    }

    /**
     * native static_raw root 目录（`raw/native/`）；不可用时 null。
     * 目录随返回值创建：materialize 写文件前 root 必须存在。
     */
    internal fun nativeRootDir(context: Context): File? {
        val dir = rawDir(context)?.let { File(it, "native") } ?: return null
        return if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) dir else null
    }

    /**
     * native root materialize 清单：relPath → 期望 blob hash，与 static_raw.h 的
     * root 布局一致；帧驱动 materialize 与快路径校验共用。
     *
     * 条目按 active manifest 优先、基线 manifest 回退：active 缺失（原版 fresh
     * install、变体解码尚未推进）时全部走基线，materialize/激活不依赖游戏 LZMA
     * 解码；变体条目就绪后 NATIVE_FILES 增量重写差异文件并重新激活。
     */
    internal fun nativeRootEntries(context: Context): LinkedHashMap<String, String> {
        synchronized(lock) {
            val out = LinkedHashMap<String, String>()
            val activeAssets = peekActiveManifest(context)?.optJSONObject("assets")
            val baseAssets = baseManifest()?.optJSONObject("assets")
            fun hashFor(key: String): String? {
                activeAssets?.optJSONObject(key)?.optString("hash")?.takeIf { it.isNotEmpty() }
                    ?.let { return it }
                return baseAssets?.optJSONObject(key)?.optString("hash")?.takeIf { it.isNotEmpty() }
            }
            for (name in TABLE_INDEX.keys) {
                hashFor("tables/$name")?.let { out["tables/$name.bin"] = it }
            }
            hashFor("text/zh-Hans")?.let { out["text/zh-Hans.bin"] = it }
            for (assets in listOf(baseAssets, activeAssets)) {
                if (assets == null) continue
                for (key in assets.keys()) {
                    if (!key.startsWith("maps/m")) continue
                    val mapId = key.removePrefix("maps/m").toIntOrNull() ?: continue
                    val hash = assets.optJSONObject(key)?.optString("hash")
                    if (!hash.isNullOrEmpty()) out["maps/m$mapId.qmap"] = hash
                }
            }
            return out
        }
    }

    /**
     * native root 单个 relPath 的 blob：active 条目优先，缺失/不可读时回退基线 blob
     * （materialize 允许基线兜底；变体 blob 就绪后清单 hash 变化会触发重写）。
     * 不影响 HTTP prepared-only 语义（preparedTable 等仍只读 active）。
     * relPath 不在布局内返回 null。
     */
    internal fun nativeRootBlob(context: Context, relPath: String): ByteArray? {
        val key = when {
            relPath.startsWith("tables/") && relPath.endsWith(".bin") ->
                relPath.removeSuffix(".bin")
            relPath == "text/zh-Hans.bin" -> "text/zh-Hans"
            relPath.startsWith("maps/m") && relPath.endsWith(".qmap") ->
                relPath.removePrefix("maps/m").removeSuffix(".qmap").toIntOrNull()
                    ?.let { "maps/m$it" } ?: return null
            else -> return null
        }
        val suffix = if (key.startsWith("maps/")) ".qmap" else ".bin"
        synchronized(lock) {
            val activeHash = peekActiveManifest(context)?.optJSONObject("assets")
                ?.optJSONObject(key)?.optString("hash")
            if (!activeHash.isNullOrEmpty()) {
                blobFor(context, key, activeHash, suffix)?.let { return it }
                if (key.startsWith("maps/")) {
                    val mapId = key.removePrefix("maps/m").toIntOrNull()
                    if (mapId != null &&
                        baseManifest()?.optJSONObject("assets")?.optJSONObject(key)
                            ?.optString("hash") == activeHash
                    ) {
                        readBaseMapBlob(context, mapId, activeHash)?.let { return it }
                    }
                }
                // active 条目明确引用一个非基线 hash 但 blob 不可读：不得静默回退
                // 基线地图，这会让变体 native static.data 错用基础 qmap。
                val baseHash = baseManifest()?.optJSONObject("assets")?.optJSONObject(key)
                    ?.optString("hash")
                if (activeHash != baseHash) {
                    LogFile.warn(LogDomain.HTTP, "raw native active blob unavailable: $key")
                    return null
                }
            }
            val baseHash = baseManifest()?.optJSONObject("assets")?.optJSONObject(key)?.optString("hash")
            if (!baseHash.isNullOrEmpty()) {
                if (key.startsWith("maps/")) {
                    val mapId = key.removePrefix("maps/m").toIntOrNull()
                    if (mapId != null) readBaseMapBlob(context, mapId, baseHash)?.let { return it }
                }
                blobFor(context, key, baseHash, suffix)?.let { return it }
                // base manifest 只证明期望 hash；这里直接读模块资产再校验，避免把
                // 可读的基础 blob 误判为缺失（native root materialize 只允许基线兜底）。
                val bytes = RawStaticDataIo.readAsset(context, "$BASE/$key$suffix")
                if (bytes != null && RawStaticDataIo.sha256Hex(bytes) == baseHash) return bytes
                LogFile.warn(LogDomain.HTTP, "raw native base blob unreadable: $key")
            }
        }
        return null
    }

    /**
     * 解码后的 game.dat 容器缓存（decoded/<source-sha>，不触发解码）。
     * eventsJson 直接投影用；帧准备未完成或缓存缺失时返回 null。
     */
    internal fun decodedGameCached(context: Context): ByteArray? {
        val source = RawStaticDataIo.readAsset(context, "$GAME_RES/$GAME_DAT") ?: return null
        val dir = rawDir(context)?.let { File(it, "decoded") } ?: return null
        val cached = File(dir, RawStaticDataIo.sha256Hex(source))
        if (!cached.isFile) return null
        return try {
            cached.readBytes()
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw decoded game read failed", t)
            null
        }
    }

    /**
     * 免解码快路径判定（轻量、只读、当帧完成，CHECK 判定用）：active.json 已登记全部
     * 表/文本/eventdata 且 maps 条目覆盖全部游戏地图资产，对应 blob 文件存在（stat，
     * 不读内容、不整读变体源、不创建 manifest）。变体归属不在本步校验（指纹分帧在
     * VARIANT），由帧驱动在指纹完成后经 [confirmFastPathVariant] 确认，不符转完整
     * 解码重准备；内容 hash 校验由 VERIFY 阶段分帧执行、blobFor 读取时兜底。
     * 在游戏帧内调用。
     */
    internal fun preparedFastPath(context: Context): Boolean {
        synchronized(lock) {
            val dir = rawDir(context) ?: return false
            val assets = readJsonObject(File(dir, "active.json"))
                ?.optJSONObject("assets") ?: return false
            return isManifestFastPathReady(context, assets, dir)
        }
    }

    /** 表/文本/eventdata 快路径子集，用于 CHECK 立即触发派生刷新，即使 maps 仍待补齐。 */
    internal fun preparedTablesFastPath(context: Context): Boolean {
        synchronized(lock) {
            val dir = rawDir(context) ?: return false
            val assets = readJsonObject(File(dir, "active.json"))
                ?.optJSONObject("assets") ?: return false
            return isTablesFastPathReady(assets, dir)
        }
    }

    /** 指纹完成后确认表/文本/eventdata 仍属于当前变体。 */
    internal fun preparedTablesFastPathConfirmed(context: Context): Boolean {
        synchronized(lock) {
            val assets = peekActiveManifest(context)?.optJSONObject("assets") ?: return false
            val dir = rawDir(context) ?: return false
            return isTablesFastPathReady(assets, dir)
        }
    }

    private fun isTablesFastPathReady(assets: JSONObject, dir: File): Boolean {
        fun registered(key: String): Boolean {
            val hash = assets.optJSONObject(key)?.optString("hash").orEmpty()
            if (hash.isEmpty()) {
                LogFile.info(LogDomain.HTTP, "raw table fast path manifest missing: $key")
                return false
            }
            if (File(File(dir, "blobs"), hash).isFile) return true
            val baseHash = baseManifest()?.optJSONObject("assets")?.optJSONObject(key)
                ?.optString("hash")
            if (baseHash != hash) {
                LogFile.info(LogDomain.HTTP, "raw table fast path blob missing: $key")
                return false
            }
            return true
        }
        return TABLE_INDEX.keys.all { registered("tables/$it") } &&
            TEXT_LANG_SOURCES.keys.all { registered("text/$it") } &&
            registered("eventdata")
    }

    /**
     * FAST_PATH 补判（指纹完成后）：按 peek 严格归属的 active manifest
     * （active.json 优先、variants/<id>.json 兜底）做同一套完整性判定，覆盖
     * active.json 缺失但变体 manifest 文件完整的重装场景。
     */
    internal fun preparedFastPathConfirmed(context: Context): Boolean {
        synchronized(lock) {
            val assets = peekActiveManifest(context)?.optJSONObject("assets") ?: return false
            val dir = rawDir(context) ?: return false
            return isManifestFastPathReady(context, assets, dir)
        }
    }

    /** fastPath 完整性判定：全部表/文本/eventdata + maps 条目登记且 blob 可定位（stat 级）。 */
    private fun isManifestFastPathReady(context: Context, assets: JSONObject, dir: File): Boolean {
        fun registered(key: String): Boolean {
            val entry = assets.optJSONObject(key) ?: return false
            val hash = entry.optString("hash")
            if (hash.isEmpty()) return false
            if (File(File(dir, "blobs"), hash).isFile) return true
            // 基线命中：blobFor 可从 assets 读取（读取时校验 hash）。
            return baseManifest()?.optJSONObject("assets")?.optJSONObject(key)
                ?.optString("hash") == hash
        }
        for (name in TABLE_INDEX.keys) {
            if (!registered("tables/$name")) return false
        }
        for (lang in TEXT_LANG_SOURCES.keys) {
            if (!registered("text/$lang")) return false
        }
        if (!registered("eventdata")) return false
        return activeMapsRegistered(context, assets, dir)
    }

    /**
     * active manifest 的 maps/m<id> 条目是否覆盖全部游戏地图资产且 blob 可定位
     * （stat 级校验）：缺失任一地图即 false——fastPath 不接受缺失 maps 的 manifest。
     * 无地图资产按 MAPS 空集语义视为完整。
     */
    private fun activeMapsRegistered(context: Context, assets: JSONObject, dir: File): Boolean {
        val listed = try {
            context.assets.list(GAME_RES)?.toList().orEmpty()
        } catch (_: Throwable) {
            LogFile.info(LogDomain.HTTP, "raw map fast path asset list unavailable")
            return false
        }
        var checked = 0
        for (name in listed) {
            val id = MAP_ID_FILE.matchEntire(name)?.groupValues?.get(1)?.toIntOrNull() ?: continue
            checked++
            val entry = assets.optJSONObject("maps/m$id") ?: run {
                LogFile.info(LogDomain.HTTP, "raw map fast path manifest missing: m$id")
                return false
            }
            val hash = entry.optString("hash")
            if (hash.isEmpty()) {
                LogFile.info(LogDomain.HTTP, "raw map fast path hash missing: m$id")
                return false
            }
            val baseSource = entry.optString("source") == "base"
            if (!File(File(dir, "blobs"), hash).isFile && !baseSource &&
                baseManifest()?.optJSONObject("assets")?.optJSONObject("maps/m$id")
                    ?.optString("hash") != hash
            ) {
                LogFile.info(LogDomain.HTTP, "raw map fast path blob missing: m$id")
                return false
            }
        }
        if (checked == 0) LogFile.info(LogDomain.HTTP, "raw map fast path found no map assets")
        return true
    }

    /**
     * fastPath 归属确认（指纹完成后调用）：校验 CHECK 判定所依据的 active manifest
     * 是否属于当前变体指纹。variantId 已知后 peek 严格校验归属，null 即不符
     * （游戏数据已更新，manifest 为旧变体）——帧驱动据此转完整解码重准备。
     */
    internal fun confirmFastPathVariant(context: Context): Boolean =
        peekActiveManifest(context) != null

    /**
     * 游戏帧内解码 game.dat 容器（LZMA 原子步骤，约 90ms），decoded/<source-sha> 缓存
     * 写入后返回容器字节。容器由帧驱动持有到 TABLES 阶段结束并释放：不设进程级常驻
     * 字段（全量切表数组约数 MB，长期驻留无消费方）。失败返回 null，帧驱动按帧重试
     * （decodedSource 有 5s 冷却窗口）。
     */
    internal fun decodeGameContainer(context: Context): ByteArray? =
        decodedSource(context, "$GAME_RES/$GAME_DAT")

    /**
     * 从帧驱动持有的容器切出单表 raw：blob 写 blobs/<hash> 或复用基线，登记 manifest；
     * 只写 raw，不生成 JSON。已登记且 blob 可读时幂等返回 true。
     * [container] 为帧准备 GAME 阶段 [decodeGameContainer] 的产物，同一进程内不变。
     */
    /**
     * 容器内是否存在该表序号。用于帧准备区分「表序号永久越界」与「本次读写失败」：
     * 前者直接跳过，不能按 RETRY_FRAMES 反复重试并阻塞后续 TABLES/派生里程碑。
     */
    internal fun tableIndexPresent(container: ByteArray?, index: Int): Boolean {
        if (container == null || index < 0 || container.size < 5) return false
        return index < RawStaticDataIo.readU16(container, 0)
    }

    internal fun prepareTableRaw(context: Context, nameArg: String, container: ByteArray?): Boolean {
        if (container == null) return false
        val name = nameArg.uppercase()
        val index = TABLE_INDEX[name] ?: return false
        synchronized(lock) {
            val key = "tables/$name"
            val entry = activeManifest(context)?.optJSONObject("assets")?.optJSONObject(key)
            if (entry != null) {
                val hash = entry.optString("hash")
                if (hash.isNotEmpty() && blobFor(context, key, hash) != null) return true
            }
            return generateTable(context, name, index, container) != null
        }
    }

    // -----------------------------------------------------------------
    // raw 定位与变体懒建（帧内解码路径）
    // -----------------------------------------------------------------

    /** 原始 memorytext blob：manifest 命中则按 hash 复用；缺失则解码源并登记。 */
    fun textBlob(context: Context, lang: String): RawText? {
        val source = TEXT_LANG_SOURCES[lang] ?: return null
        synchronized(lock) {
            val key = "text/$lang"
            val manifest = activeManifest(context)
            val entry = manifest?.optJSONObject("assets")?.optJSONObject(key)
            if (entry != null) {
                val hash = entry.optString("hash")
                if (hash.isNotEmpty()) {
                    val blob = blobFor(context, key, hash)
                    if (blob != null) return RawText(lang, hash, blob)
                    LogFile.warn(LogDomain.HTTP, "raw text blob unavailable, regenerate: $lang")
                }
            }
            val blob = decodedSource(context, "$GAME_RES/$source") ?: return null
            val hash = RawStaticDataIo.sha256Hex(blob)
            val src = storeBlob(context, key, hash, blob) ?: return null
            if (!putAsset(context, key, JSONObject().put("hash", hash).put("source", src))) return null
            return RawText(lang, hash, blob)
        }
    }

    class RawEvent(val hash: String, val blob: ByteArray)

    /**
     * eventdata 原始 blob：manifest `eventdata` 条目命中则按 hash 读 base/blobs
     * （不重复解码）；缺失时解码源、登记并复用。
     */
    fun eventData(context: Context): RawEvent? {
        synchronized(lock) {
            val key = "eventdata"
            val manifest = activeManifest(context)
            val entry = manifest?.optJSONObject("assets")?.optJSONObject(key)
            if (entry != null) {
                val hash = entry.optString("hash")
                if (hash.isNotEmpty()) {
                    val blob = blobFor(context, key, hash)
                    if (blob != null) return RawEvent(hash, blob)
                    LogFile.warn(LogDomain.HTTP, "raw eventdata blob unavailable, regenerate")
                }
            }
            val blob = decodedSource(context, "$GAME_RES/$EVENT_DATA") ?: return null
            val hash = RawStaticDataIo.sha256Hex(blob)
            val src = storeBlob(context, key, hash, blob) ?: return null
            if (!putAsset(context, key, JSONObject().put("hash", hash).put("source", src))) return null
            return RawEvent(hash, blob)
        }
    }

    class RawMap(
        val id: Int,
        val hash: String,
        val sourceHash: String,
        val blob: ByteArray,
        val width: Int,
        val height: Int,
        val blockingCount: Int,
        val exitCount: Int,
    )

    /**
     * 单图 raw（QMAP1）：manifest `maps/m<id>` 命中且 container_hash 与当前源一致则按 hash
     * 取 blob；缺失时读源（`common/game_res/m<id>.dat.jpg`）算 container sha——与基线
     * `container_hash` 相同则直接用基线 qmap（不解码源），否则解码、编码 QMAP1、写
     * `blobs/<hash>`。
     *
     * 只在游戏帧内调用（RawStaticDataFrames MAPS 阶段）：可能触发游戏 LZMA 解码；
     * persist=false 供 MAPS 阶段使用，只更新内存 manifest，阶段结束统一 [persistActive]。
     */
    fun map(context: Context, mapId: Int, persist: Boolean = true): RawMap? {
        if (mapId < 0) return null
        synchronized(lock) {
            val key = "maps/m$mapId"
            val manifest = activeManifest(context)
            val baseEntry = baseManifest()?.optJSONObject("assets")?.optJSONObject(key)
            val entry = manifest?.optJSONObject("assets")?.optJSONObject(key)
            val source = RawStaticDataIo.readAsset(context, "$GAME_RES/m$mapId.dat.jpg") ?: run {
                LogFile.warn(LogDomain.HTTP, "raw map source missing: m$mapId")
                return null
            }
            val containerSha = RawStaticDataIo.sha256Hex(source)
            // manifest 条目只在当前容器 hash 与记录一致时复用；地图资源可单独更新而不改
            // game.dat/text/eventdata 的变体身份，不能仅凭条目存在就返回旧 QMAP。
            if (entry != null && entry.optString("container_hash") == containerSha) {
                val hash = entry.optString("hash")
                if (hash.isNotEmpty()) {
                    val blob = blobFor(context, key, hash, baseSuffix = ".qmap")
                    if (blob != null) {
                        return RawMap(
                            mapId, hash, entry.optString("source_hash"), blob,
                            entry.optInt("width"), entry.optInt("height"),
                            entry.optInt("blocking_count"), entry.optInt("exit_count"),
                        )
                    }
                    LogFile.warn(LogDomain.HTTP, "raw map blob unavailable, regenerate: m$mapId")
                }
            }
            // 基线 container_hash 命中：直接用基线 qmap，源不解码（复用基线 blob 不复制）。
            // source_hash 是解码后 map 源，container_hash 是 assets 压缩容器；运行时先比
            // container_hash 才能避免为未变地图反复 LZMA 解码。
            if (baseEntry != null && baseEntry.optString("container_hash") == containerSha) {
                val baseHash = baseEntry.optString("hash")
                val blob = readBaseMapBlob(context, mapId, baseHash)
                if (blob != null) {
                    updateAsset(
                        manifest, key,
                        JSONObject()
                            .put("hash", baseHash)
                            .put("source", "base")
                            .put("source_hash", baseEntry.optString("source_hash"))
                            .put("container_hash", containerSha)
                            .put("width", baseEntry.optInt("width"))
                            .put("height", baseEntry.optInt("height"))
                            .put("blocking_count", baseEntry.optInt("blocking_count"))
                            .put("exit_count", baseEntry.optInt("exit_count")),
                    )
                    if (persist) persistActive(context)
                    return RawMap(
                        mapId, baseHash, baseEntry.optString("source_hash"), blob,
                        baseEntry.optInt("width"), baseEntry.optInt("height"),
                        baseEntry.optInt("blocking_count"), baseEntry.optInt("exit_count"),
                    )
                }
                LogFile.warn(LogDomain.HTTP, "raw base map asset missing: m$mapId")
            }
            val decoded = decodedSource(context, "$GAME_RES/m$mapId.dat.jpg", containerSha) ?: return null
            val decodedSha = RawStaticDataIo.sha256Hex(decoded)
            val parsed = MapParser.parseMapData(decoded)
            val blob = MapParser.encodeQmap(parsed)
            val hash = RawStaticDataIo.sha256Hex(blob)
            val src = storeBlob(context, key, hash, blob) ?: return null
            updateAsset(
                manifest, key,
                JSONObject()
                    .put("hash", hash)
                    .put("source", src)
                    .put("source_hash", decodedSha)
                    .put("container_hash", containerSha)
                    .put("width", parsed.width)
                    .put("height", parsed.height)
                    .put("blocking_count", parsed.blockingCount)
                    .put("exit_count", parsed.exits.size),
            )
            if (persist) persistActive(context)
            return RawMap(
                mapId, hash, decodedSha, blob,
                parsed.width, parsed.height, parsed.blockingCount, parsed.exits.size,
            )
        }
    }

    /**
     * 把内存 active manifest 落盘（variants/<id>.json + active.json 各一次原子写）。
     * RawStaticDataFrames MAPS 阶段结束时机调用；active 未加载时为空操作。
     */
    fun persistActive(context: Context) {
        synchronized(lock) {
            val manifest = active ?: return
            val dir = rawDir(context) ?: return
            persistManifest(dir, manifest)
        }
    }

    /**
     * 基线 qmap 读取 + hash 校验。优先用 `static-raw/base/maps/index.bin` 的偏移切片，
     * 避免 416 次 assets 打开；索引缺失/条目损坏时回退单文件 qmap。
     */
    private fun readBaseMapBlob(context: Context, mapId: Int, expectedHash: String): ByteArray? {
        if (expectedHash.isEmpty()) return null
        val entry = baseManifest()?.optJSONObject("assets")?.optJSONObject("maps/m$mapId")
        val range = baseMapRanges[mapId]
        val offset = entry?.optInt("index_offset", -1)?.takeIf { it >= 0 } ?: range?.get(0) ?: -1
        val size = entry?.optInt("index_size", -1)?.takeIf { it > 0 } ?: range?.get(1) ?: -1
        if (offset >= 0 && size > 0) {
            val index = baseMapIndex(context)
            if (index != null && offset + size <= index.size) {
                val bytes = index.copyOfRange(offset, offset + size)
                if (RawStaticDataIo.sha256Hex(bytes) == expectedHash) return bytes
                LogFile.warn(LogDomain.HTTP, "raw base map index hash mismatch: m$mapId")
            }
        }
        val bytes = RawStaticDataIo.readAsset(context, "$BASE/maps/m$mapId.qmap") ?: return null
        if (RawStaticDataIo.sha256Hex(bytes) != expectedHash) {
            LogFile.warn(LogDomain.HTTP, "raw base map hash mismatch: m$mapId")
            return null
        }
        return bytes
    }

    /** 读取并校验 `maps/index.bin`；失败时置空并回退单文件。只在首次地图访问时读一次。 */
    private fun baseMapIndex(context: Context): ByteArray? {
        if (baseMapIndexAttempted) return baseMapIndex
        baseMapIndexAttempted = true
        val bytes = RawStaticDataIo.readAsset(context, "$BASE/maps/index.bin") ?: return null
        if (bytes.size < 9 || bytes[0] != 'Q'.code.toByte() || bytes[1] != 'M'.code.toByte() ||
            bytes[2] != 'I'.code.toByte() || bytes[3] != 'X'.code.toByte() || bytes[4] != '1'.code.toByte()
        ) {
            LogFile.warn(LogDomain.HTTP, "raw base map index invalid")
            return null
        }
        val count = RawStaticDataIo.readU32(bytes, 5)
        if (count <= 0 || count > 4096 || bytes.size < 9 + count * 12) {
            LogFile.warn(LogDomain.HTTP, "raw base map index count invalid: $count")
            return null
        }
        for (i in 0 until count) {
            val pos = 9 + i * 12
            val mapId = RawStaticDataIo.readU32(bytes, pos)
            val offset = RawStaticDataIo.readU32(bytes, pos + 4)
            val size = RawStaticDataIo.readU32(bytes, pos + 8)
            if (mapId < 0 || offset < 0 || size <= 0 || offset + size > bytes.size) continue
            baseMapRanges[mapId] = intArrayOf(offset, size)
        }
        val expected = baseManifest()?.optJSONObject("assets")?.optJSONObject("maps_index")?.optString("hash")
        if (!expected.isNullOrEmpty() && RawStaticDataIo.sha256Hex(bytes) != expected) {
            LogFile.warn(LogDomain.HTTP, "raw base map index hash mismatch")
            baseMapRanges.clear()
            return null
        }
        baseMapIndex = bytes
        return bytes
    }

    private fun generateTable(context: Context, name: String, index: Int, container: ByteArray): RawTable? {
        // 从容器按表序单表切片（copyOfRange 仅复制该表区间）；表数与序号来自 excel 头。
        val blob = RawStaticDataIo.excelTableSlice(container, index) ?: run {
            LogFile.warn(LogDomain.HTTP, "raw table index out of range: $name index=$index")
            return null
        }
        val parsed = RawStaticDataIo.parseTableRecords(blob) ?: run {
            LogFile.warn(LogDomain.HTTP, "raw table records invalid: $name")
            return null
        }
        val hash = RawStaticDataIo.sha256Hex(blob)
        // blob 写入/回读失败时不得登记 manifest（返回 null 由帧状态机重试）。
        val src = storeBlob(context, "tables/$name", hash, blob) ?: return null
        if (!putAsset(
                context, "tables/$name",
                JSONObject()
                    .put("hash", hash)
                    .put("source", src)
                    .put("table_index", index)
                    .put("record_count", parsed.first)
                    .put("record_size", parsed.second),
            )
        ) {
            return null
        }
        return RawTable(name, index, hash, blob, parsed.third, parsed.first, parsed.second)
    }

    /**
     * 基线 hash 命中则不复制（source=base，blob 读 assets）；否则原子写
     * `blobs/<hash>` 并回读校验 hash。写失败或回读不匹配返回 null——调用方不得
     * 在 null 时登记 manifest（登记成功会让帧状态机在坏 blob 上误推进）。
     * 返回实际来源标签。
     */
    private fun storeBlob(context: Context, key: String, hash: String, blob: ByteArray): String? {
        // 必须按同一 key 比较基线 hash：不同表可能内容相同，按全局 hash 集合会误判
        // source=base，而 blobFor 按 key 找不到对应基线 blob，导致该表反复失败。
        if (baseManifest()?.optJSONObject("assets")?.optJSONObject(key)?.optString("hash") == hash) {
            return "base"
        }
        val dir = rawDir(context) ?: return null
        val target = File(File(dir, "blobs"), hash)
        if (!target.isFile && !RawStaticDataIo.atomicWrite(target, blob)) {
            LogFile.warn(LogDomain.HTTP, "raw blob write failed: $key")
            return null
        }
        // 回读校验：写入成功但内容损坏（hash 不符）同样视为失败，删除坏文件待重写。
        val readBack = try {
            target.readBytes()
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw blob readback failed: $key", t)
            null
        }
        if (readBack == null || RawStaticDataIo.sha256Hex(readBack) != hash) {
            target.delete()
            LogFile.warn(LogDomain.HTTP, "raw blob verify failed: $key")
            return null
        }
        return "variant"
    }

    /**
     * manifest 条目 → blob：先 `blobs/<hash>`（读取后校验 hash，损坏即删除——损坏文件
     * 不得复用也不得永久占据缓存位），再基线 assets（校验 hash）。
     * baseSuffix 是基线资产的扩展名（表/文本/事件 .bin，地图 .qmap）。
     */
    private fun blobFor(context: Context, key: String, hash: String, baseSuffix: String = ".bin"): ByteArray? {
        val dir = rawDir(context)
        if (dir != null) {
            val file = File(File(dir, "blobs"), hash)
            if (file.isFile) {
                try {
                    val bytes = file.readBytes()
                    if (RawStaticDataIo.sha256Hex(bytes) == hash) return bytes
                    LogFile.warn(LogDomain.HTTP, "raw blob hash mismatch, remove: $key")
                    file.delete()
                } catch (t: Throwable) {
                    LogFile.error(LogDomain.HTTP, "raw blob read failed: $key", t)
                }
            }
        }
        val base = baseManifest()?.optJSONObject("assets")?.optJSONObject(key)
        if (base != null && base.optString("hash") == hash) {
            val bytes = RawStaticDataIo.readAsset(context, "$BASE/$key$baseSuffix")
            if (bytes != null) {
                if (RawStaticDataIo.sha256Hex(bytes) == hash) return bytes
                LogFile.warn(LogDomain.HTTP, "raw base blob hash mismatch: $key")
            } else {
                LogFile.warn(LogDomain.HTTP, "raw base asset missing: $key")
            }
        }
        return null
    }

    // -----------------------------------------------------------------
    // decoded 源
    // -----------------------------------------------------------------

    /**
     * 解码后的游戏资源：读源 → sha → `decoded/<source-sha>` 缓存 → native 解码。
     * knownSha 传入调用方已算好的容器 sha（单图优先比 container_hash），避免
     * 重复摘要。失败有冷却窗口，避免解码不可用时反复读源与尝试。
     */
    fun decodedSource(context: Context, assetPath: String, knownSha: String? = null): ByteArray? {
        synchronized(decodeFailures) {
            val failedAt = decodeFailures[assetPath]
            if (failedAt != null && System.currentTimeMillis() - failedAt < DECODE_RETRY_MS) return null
        }
        val source = RawStaticDataIo.readAsset(context, assetPath) ?: run {
            LogFile.warn(LogDomain.HTTP, "raw source asset missing: $assetPath")
            markDecodeFailure(assetPath)
            return null
        }
        val sha = knownSha ?: RawStaticDataIo.sha256Hex(source)
        val decodedDir = rawDir(context)?.let { File(it, "decoded") }
        if (decodedDir?.isDirectory == true) {
            val cached = File(decodedDir, sha)
            if (cached.isFile) {
                try {
                    return cached.readBytes()
                } catch (t: Throwable) {
                    LogFile.error(LogDomain.HTTP, "raw decoded cache read failed: $assetPath", t)
                }
            }
        }
        val decoded = NativeBridge.nativeDecodeGameResource(source)
        if (decoded == null) {
            LogFile.warn(LogDomain.HTTP, "raw decode failed: $assetPath")
            markDecodeFailure(assetPath)
            return null
        }
        synchronized(decodeFailures) { decodeFailures.remove(assetPath) }
        if (decodedDir != null && (decodedDir.isDirectory || decodedDir.mkdirs())) {
            if (!RawStaticDataIo.atomicWrite(File(decodedDir, sha), decoded)) {
                LogFile.warn(LogDomain.HTTP, "raw decoded cache write failed: $assetPath")
            }
        }
        return decoded
    }

    private fun markDecodeFailure(assetPath: String) {
        synchronized(decodeFailures) { decodeFailures[assetPath] = System.currentTimeMillis() }
    }

    /**
     * zh-Hans 文本列表 + blob hash（表 JSON 注入 text_<offset> 用）。
     * 只读帧准备产物（不触发解码）；不可用/解析失败返回 null，调用方不得生成缺文本的表 JSON。
     */
    internal fun zhTextInfo(context: Context): Pair<String, List<String>>? {
        val blob = preparedTextBlob(context, "zh-Hans") ?: return null
        synchronized(textCache) {
            textCache[blob.hash]?.let { return blob.hash to it }
        }
        val parsed = try {
            RawStaticDataIo.parseMemoryText(blob.blob)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw memorytext parse failed: zh-Hans", t)
            return null
        }
        synchronized(textCache) { textCache[blob.hash] = parsed }
        return blob.hash to parsed
    }

    // -----------------------------------------------------------------
    // manifest（active.json / variants/<variant>.json）
    // -----------------------------------------------------------------

    /**
     * 只读 active manifest（HTTP prepared-only 路径专用）：绝不创建、绝不落盘
     * manifest，与 [activeManifest] 的懒建语义相反。
     *
     * 归属校验分两个窗口：
     * - 变体指纹未算出（帧驱动 CHECK fastPath 判定后、VARIANT 完成前）：按 active.json
     *   原样服务——fastPath 已做完整性 + blob 存在校验，派生任务与 HTTP 据此当帧可用；
     *   若指纹完成后确认归属其它变体，帧驱动会转完整重准备并重写 active.json。
     * - 变体指纹已算出：严格匹配 variant，不符（含 active.json 缺失时 variants/<id>.json
     *   缺失）返回 null，HTTP 按 503 处理。
     */
    private fun peekActiveManifest(context: Context): JSONObject? {
        synchronized(lock) {
            val id = variantId
            active?.let { if (id == null || it.optString("variant") == id) return it }
            val dir = rawDir(context) ?: return null
            val loaded = readJsonObject(File(dir, "active.json"))
            if (loaded != null && (id == null || loaded.optString("variant") == id)) {
                active = loaded
                return loaded
            }
            if (id != null) {
                // active.json 缺失/变体不匹配：只读变体 manifest 文件兜底，不回写 active.json。
                val variantFile = File(File(dir, "variants"), "$id.json")
                if (variantFile.isFile) {
                    val fromVariants = readJsonObject(variantFile)
                    if (fromVariants != null && fromVariants.optString("variant") == id) {
                        active = fromVariants
                        return fromVariants
                    }
                }
            }
            return null
        }
    }

    /** 只读 manifest 的变体 id（peek）；未准备返回 null。eventsJson 缓存键用。 */
    internal fun peekVariantId(context: Context): String? =
        peekActiveManifest(context)?.optString("variant")?.takeIf { it.isNotEmpty() }

    /**
     * 变体指纹源清单：路径 → 是否必需（game/zh/event 必需，en 可缺失按空段参与摘要）。
     * 帧驱动 VARIANT 阶段每帧最多读取一个源，避免单帧整读 4 个源造成首帧停顿。
     */
    internal val VARIANT_SOURCES: List<Pair<String, Boolean>> = listOf(
        "$GAME_RES/$GAME_DAT" to true,
        "$GAME_RES/$TEXT_ZH" to true,
        "$GAME_RES/$TEXT_EN" to false,
        "$GAME_RES/$EVENT_DATA" to true,
    )

    /**
     * 帧驱动分帧变体指纹：读取单个源并按 [RawStaticDataIo.variantSignature] 同款分段
     * 喂入摘要。必需源缺失返回 false（帧状态机按阶段失败重试/终态处理）；可选源缺失
     * 按空段参与摘要（与 currentVariantId 语义一致）。
     */
    internal fun variantDigestFeed(
        context: Context,
        source: Pair<String, Boolean>,
        digest: java.security.MessageDigest,
    ): Boolean {
        val blob = RawStaticDataIo.readAsset(context, source.first)
        if (blob == null) {
            if (source.second) {
                LogFile.warn(LogDomain.HTTP, "raw variant source unavailable: ${source.first}")
                return false
            }
            LogFile.info(LogDomain.HTTP, "raw variant source absent: ${source.first}")
        }
        RawStaticDataIo.variantDigestUpdate(digest, blob)
        return true
    }

    /** 帧驱动指纹完成后写入进程缓存；HTTP 只读路径经 peek 复用同一 id，不再整读源。 */
    internal fun storeVariantId(id: String) {
        synchronized(lock) { variantId = id }
    }

    private fun activeManifest(context: Context): JSONObject? {
        synchronized(lock) {
            active?.let { if (it.optString("variant") == variantId) return it }
            val id = currentVariantId(context) ?: return null
            val dir = rawDir(context) ?: return null
            val activeFile = File(dir, "active.json")
            if (activeFile.isFile) {
                val loaded = readJsonObject(activeFile)
                if (loaded != null && loaded.optString("variant") == id) {
                    active = loaded
                    return loaded
                }
            }
            val variantFile = File(File(dir, "variants"), "$id.json")
            if (variantFile.isFile) {
                val loaded = readJsonObject(variantFile)
                if (loaded != null && loaded.optString("variant") == id) {
                    active = loaded
                    writeActive(dir, loaded)
                    return loaded
                }
            }
            // 懒建：assets 置空，不预填基线条目——变体表/文本可能已变化，每项资产
            // 必须在首次请求时按真实内容 hash 生成条目（基线 hash 命中则 source=base）。
            val manifest = JSONObject()
                .put("schema", 1)
                .put("variant", id)
                .put("series", "unknown")
                .put("assets", JSONObject())
            active = manifest
            persistManifest(dir, manifest)
            LogFile.info(LogDomain.HTTP, "raw variant manifest created: $id")
            return manifest
        }
    }

    /** 变体身份：sha256(game + zh + en + eventdata 源)，不解码。 */
    fun currentVariantId(context: Context): String? {
        variantId?.let { return it }
        val game = RawStaticDataIo.readAsset(context, "$GAME_RES/$GAME_DAT")
        val zh = RawStaticDataIo.readAsset(context, "$GAME_RES/$TEXT_ZH")
        val en = RawStaticDataIo.readAsset(context, "$GAME_RES/$TEXT_EN")
        val event = RawStaticDataIo.readAsset(context, "$GAME_RES/$EVENT_DATA")
        if (game == null || zh == null || event == null) {
            LogFile.warn(LogDomain.HTTP, "raw variant sources unavailable (game/zh/event required)")
            return null
        }
        val id = RawStaticDataIo.variantSignature(game, zh, en, event)
        variantId = id
        return id
    }

    /** manifest 条目内存更新（不落盘）；落盘由 [putAsset]/[persistActive] 负责。 */
    private fun updateAsset(manifest: JSONObject?, key: String, entry: JSONObject) {
        if (manifest == null) return
        val assets = manifest.optJSONObject("assets") ?: JSONObject().also { manifest.put("assets", it) }
        assets.put(key, entry)
    }

    /** manifest 条目内存更新 + 落盘；manifest 不可用（无变体指纹）返回 false，调用方不得视为已登记。 */
    private fun putAsset(context: Context, key: String, entry: JSONObject): Boolean {
        val manifest = activeManifest(context) ?: return false
        updateAsset(manifest, key, entry)
        val dir = rawDir(context) ?: return false
        persistManifest(dir, manifest)
        return true
    }

    private fun persistManifest(dir: File, manifest: JSONObject) {
        val bytes = manifest.toString().toByteArray(Charsets.UTF_8)
        val variants = File(dir, "variants")
        val id = manifest.optString("variant")
        if (id.isNotEmpty() && !RawStaticDataIo.atomicWrite(File(variants, "$id.json"), bytes)) {
            LogFile.warn(LogDomain.HTTP, "raw variant manifest write failed: $id")
        }
        writeActive(dir, manifest)
    }

    private fun writeActive(dir: File, manifest: JSONObject) {
        if (!RawStaticDataIo.atomicWrite(File(dir, "active.json"), manifest.toString().toByteArray(Charsets.UTF_8))) {
            LogFile.warn(LogDomain.HTTP, "raw active manifest write failed")
        }
    }

    private fun readJsonObject(file: File): JSONObject? {
        if (!file.isFile) return null
        return try {
            JSONObject(file.readText(Charsets.UTF_8))
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw manifest unreadable: ${file.name}", t)
            null
        }
    }

    /** 基线 manifest：模块 assets 缺失时为 null（全部资源走运行时路径）。 */
    private fun baseManifest(): JSONObject? {
        if (baseManifestAttempted) return baseManifest
        synchronized(lock) {
            if (baseManifestAttempted) return baseManifest
            baseManifestAttempted = true
            val ctx = appContext ?: return null
            baseManifest = try {
                val bytes = RawStaticDataIo.readAsset(ctx, "$BASE/manifest.json") ?: return null.also {
                    LogFile.info(LogDomain.HTTP, "raw base manifest absent: static-raw/base/manifest.json")
                }
                JSONObject(String(bytes, Charsets.UTF_8))
            } catch (t: Throwable) {
                LogFile.error(LogDomain.HTTP, "raw base manifest unreadable", t)
                null
            }
            return baseManifest
        }
    }

    private fun rawDir(context: Context): File? {
        val root = QolPaths.root(context) ?: return null
        val dir = File(root, RAW_DIR)
        return if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) dir else null
    }

    // eventsJson 投影内存缓存（变体 id → payload）：6MB 字符串重建成本高，重复请求直接复用。
    @Volatile internal var eventsCacheKey: String? = null
    @Volatile internal var eventsCacheJson: String? = null

    /** eventsJson single-flight：并发首请求只在锁内构建一次。 */
    internal val eventsBuildLock = Any()
}
