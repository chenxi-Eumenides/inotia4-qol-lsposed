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
 *   json/<blob-sha>/（JSON 投影缓存）、.schema（迁移标记）。
 *
 * 语义：
 * - 变体身份 = sha256(game.dat + memorytext_zhhans + memorytext_en + eventdata 源)，不解码。
 * - 资源按内容 hash 复用：命中基线 hash 时 source=base 不复制；否则写 blobs/<hash>。
 * - 单表/文本 JSON 在调用线程直接生成（不排队、不 pending），落盘后经
 *   `nativeCoreDataSetAsset` 注入 native core.data。
 * - raw 失败时返回 null 并记 warn。内置 `assets/static-fallback` 回退仅保留
 *   tables/MAPINFOBASE.json（启动 map names 回退，LZMA 未就绪时面板仍有地图名）
 *   与 tables/QUESTS.json（派生任务数据，raw 无对应切表）；其余路径 raw 失败即 null。
 * - start() 做一次性升级迁移（.schema 标记）：清掉旧整表 JSON 派生缓存
 *   （maps/reverse/tables/text/.ready*），防止旧缓存冒充 raw 产物。
 */
object RawStaticData {
    private const val BASE = "static-raw/base"
    private const val RAW_DIR = "static-data/raw"
    private const val GAME_RES = "common/game_res"
    private const val GAME_DAT = "game.dat.jpg"
    private const val TEXT_ZH = "memorytext_zhhans.dat.jpg"
    private const val TEXT_EN = "memorytext_en.dat.jpg"
    private const val EVENT_DATA = "eventdata.dat.jpg"
    private const val DECODE_RETRY_MS = 5_000L

    /** 表名 → excel 容器内切表序号。 */
    val TABLE_INDEX: Map<String, Int> = linkedMapOf(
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

    /** 表名 → 注入 text_<offset> 的记录内 u16 偏移。 */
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

    /** QUESTS 无 raw 切表（离线富化 JSON，assets 保留）；catalog 列表按旧顺序插在 QUESTREWARDBASE 之后。 */
    private const val CATALOG_EXTRA_TABLE = "QUESTS"

    /** catalog 表列表：30 张 raw 表（TABLE_INDEX 顺序）+ QUESTS，与旧 static-data/manifest.json 的 31 项顺序一致。 */
    private val CATALOG_TABLES: List<String> = buildList {
        for (name in TABLE_INDEX.keys) {
            add(name)
            if (name == "QUESTREWARDBASE") add(CATALOG_EXTRA_TABLE)
        }
    }

    /** lang → memorytext 源资产。 */
    private val TEXT_LANG_SOURCES = mapOf("zh-Hans" to TEXT_ZH, "en" to TEXT_EN)

    /** 升级迁移清理的旧派生缓存（相对 static-data/ 根）；raw/ 与 QolPaths 其他目录不动。 */
    private val LEGACY_CACHE_ENTRIES = listOf(
        "maps", "reverse", "tables", "text", ".ready", ".ready-maps", ".ready-events",
    )
    private const val SCHEMA_MARKER = ".schema"

    @Volatile private var appContext: Context? = null
    private val lock = Any()

    @Volatile private var baseManifest: JSONObject? = null
    @Volatile private var baseManifestAttempted = false
    private var variantId: String? = null
    private var active: JSONObject? = null

    private var excelTables: Array<ByteArray>? = null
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

    fun start(context: Context) {
        val app = context.applicationContext ?: context
        appContext = app
        migrateLegacyCache(app)
    }

    /**
     * 一次性升级迁移：`raw/.schema` 标记缺失时清掉旧整表 JSON 派生缓存
     * （maps/reverse/tables/text/.ready*）。旧缓存会让 requestMaps/requestEvents 误判
     * ready、StaticData 回退读到过期数据；只删 static-data/ 内这些派生条目，
     * raw/ 与 QolPaths 其他目录不动。清理失败只 warn，不影响启动；
     * marker 写失败时下次启动重试（删除不存在条目为幂等操作）。
     */
    private fun migrateLegacyCache(context: Context) {
        try {
            val dir = rawDir(context) ?: return
            if (File(dir, SCHEMA_MARKER).isFile) return
            val root = dir.parentFile ?: return
            var removed = 0
            var allRemoved = true
            for (name in LEGACY_CACHE_ENTRIES) {
                val target = File(root, name)
                if (!target.exists()) continue
                val done = if (target.isDirectory) target.deleteRecursively() else target.delete()
                if (done) {
                    removed++
                } else {
                    allRemoved = false
                    LogFile.warn(LogDomain.HTTP, "legacy static-data cache removal failed: $name")
                }
            }
            // 清理不完整时不能写 marker，否则旧缓存会永久残留并被误判 ready。
            if (!allRemoved) {
                LogFile.warn(LogDomain.HTTP, "legacy static-data cache migration incomplete")
                return
            }
            if (!RawStaticDataIo.atomicWrite(File(dir, SCHEMA_MARKER), "1".toByteArray(Charsets.UTF_8))) {
                LogFile.warn(LogDomain.HTTP, "raw schema marker write failed")
            }
            LogFile.info(LogDomain.HTTP, "legacy static-data cache migrated: removed=$removed")
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "legacy static-data cache migration skipped: ${t.message}")
        }
    }

    // -----------------------------------------------------------------
    // native catalog
    // -----------------------------------------------------------------

    /**
     * native core.data 只做空目录初始化 + 注入 manifest.json；表/文本 JSON 由
     * 读取路径按需 set_asset，不做全量导入。manifest 的 `tables` 保持字符串数组
     * （native table_list 原样透传，api-reference §7.4 响应格式不变），
     * `table_index` 另带表名 → 切表序号。
     */
    fun ensureCatalog(context: Context): Boolean {
        return try {
            check(NativeBridge.nativeCoreDataBegin(0, 0)) { "core.data begin failed" }
            check(NativeBridge.nativeCoreDataFinish()) { "core.data finish failed" }
            val manifest = buildCatalogManifest()
            val ok = NativeBridge.nativeCoreDataSetAsset("manifest.json", manifest.toByteArray(Charsets.UTF_8))
            if (!ok) LogFile.warn(LogDomain.HTTP, "raw catalog manifest set failed")
            ok
        } catch (t: Throwable) {
            NativeBridge.nativeCoreDataCancel()
            LogFile.error(LogDomain.HTTP, "raw catalog init failed", t)
            false
        }
    }

    private fun buildCatalogManifest(): String {
        val sb = StringBuilder(2048)
        sb.append("{\"schema\":1,\"tables\":[")
        var first = true
        for (name in CATALOG_TABLES) {
            if (!first) sb.append(',')
            first = false
            RawStaticDataIo.appendQuoted(sb, name)
        }
        sb.append("],\"table_index\":{")
        first = true
        for ((name, index) in TABLE_INDEX) {
            if (!first) sb.append(',')
            first = false
            RawStaticDataIo.appendQuoted(sb, name)
            sb.append(':').append(index)
        }
        sb.append("}}")
        return sb.toString()
    }

    /** 单条注入 native catalog（表/文本 JSON 与回退资产共用）。 */
    fun setAsset(path: String, payload: String): Boolean =
        NativeBridge.nativeCoreDataSetAsset(path, payload.toByteArray(Charsets.UTF_8))

    // -----------------------------------------------------------------
    // 读取入口
    // -----------------------------------------------------------------

    /** StaticData 兼容入口：仅处理 `tables/<NAME>.json` 与 `text/<lang>.json`。 */
    fun readJson(context: Context, path: String): String? = when {
        path.startsWith("tables/") && path.endsWith(".json") -> {
            val name = path.removePrefix("tables/").removeSuffix(".json")
            if (name.contains('/') || name.contains('\\')) null else tableJson(context, name)
        }
        path.startsWith("text/") && path.endsWith(".json") -> {
            val lang = path.removePrefix("text/").removeSuffix(".json")
            if (lang.contains('/') || lang.contains('\\')) null else textJson(context, lang)
        }
        else -> null
    }

    /** 单表 JSON：调用线程直接生成/读缓存 + set_asset；raw 不可用时返回 null。 */
    fun tableJson(context: Context, nameArg: String): String? {
        val name = nameArg.uppercase()
        if (name !in TABLE_INDEX) return null
        // 锁序约束：RawStaticData.lock 内不得请求 StaticData 锁（StaticData 消费方会
        // 经 read → 本方法持锁，反向即死锁）；invalidate 与 map names 刷新在锁外执行。
        val cached: String?
        val payload: String
        synchronized(lock) {
            val table = table(context, name) ?: return null
            val dir = rawDir(context) ?: return null
            val offsets = TEXT_ID_FIELDS[name] ?: intArrayOf()
            val textInfo = if (offsets.isEmpty()) null else zhTextInfo(context)
            if (offsets.isNotEmpty() && textInfo == null) {
                LogFile.warn(LogDomain.HTTP, "raw table text unavailable: $name")
                return null
            }
            // 文本 hash 进入投影缓存键：变体表内容相同但文本不同时不能复用旧名称。
            val cache = File(File(dir, "json/${table.hash}/${textInfo?.first ?: "notext"}"), "tables/$name.json")
            cached = readCached(cache)
            payload = cached
                ?: generateTableJson(name, table, textInfo?.second)?.also { text ->
                    if (!RawStaticDataIo.atomicWrite(cache, text.toByteArray(Charsets.UTF_8))) {
                        LogFile.warn(LogDomain.HTTP, "raw table json cache write failed: $name")
                    }
                }
                ?: return null
            if (!setAsset("tables/$name.json", payload)) {
                LogFile.warn(LogDomain.HTTP, "raw table native inject failed: $name")
                return null
            }
        }
        // 仅新生成时失效派生缓存；refreshMapNames 会重入本方法并命中 JSON 缓存路径，
        // 因此 MAPINFOBASE 刷新只挂在生成路径上，避免递归。
        if (cached == null) {
            StaticData.invalidate()
            if (name == "MAPINFOBASE") ModuleRuntimeBootstrap.refreshMapNames()
        }
        return payload
    }

    /** 文本 JSON：原始 memorytext blob 直接投影成数组 + set_asset。 */
    fun textJson(context: Context, lang: String): String? {
        if (lang !in TEXT_LANG_SOURCES) return null
        val cached: String?
        val payload: String
        synchronized(lock) {
            val text = textBlob(context, lang) ?: return null
            val dir = rawDir(context) ?: return null
            val cache = File(File(dir, "json/${text.hash}"), "text/$lang.json")
            cached = readCached(cache)
            payload = cached
                ?: generateTextJson(text.blob)?.also { body ->
                    if (!RawStaticDataIo.atomicWrite(cache, body.toByteArray(Charsets.UTF_8))) {
                        LogFile.warn(LogDomain.HTTP, "raw text json cache write failed: $lang")
                    }
                }
                ?: return null
            if (!setAsset("text/$lang.json", payload)) {
                LogFile.warn(LogDomain.HTTP, "raw text native inject failed: $lang")
                return null
            }
        }
        if (cached == null) StaticData.invalidate()
        return payload
    }

    // -----------------------------------------------------------------
    // raw 定位与变体懒建
    // -----------------------------------------------------------------

    /** 单表 raw：manifest 命中则按 hash 取 blob；缺失则解码 game.dat 切表并登记。 */
    fun table(context: Context, nameArg: String): RawTable? {
        val name = nameArg.uppercase()
        val index = TABLE_INDEX[name] ?: return null
        synchronized(lock) {
            val key = "tables/$name"
            val manifest = activeManifest(context)
            val entry = manifest?.optJSONObject("assets")?.optJSONObject(key)
            if (entry != null) {
                val hash = entry.optString("hash")
                if (hash.isNotEmpty()) {
                    val blob = blobFor(context, key, hash)
                    if (blob != null) {
                        val parsed = RawStaticDataIo.parseTableRecords(blob)
                        if (parsed != null) {
                            return RawTable(name, entry.optInt("table_index", index), hash, blob, parsed.third, parsed.first, parsed.second)
                        }
                    }
                    LogFile.warn(LogDomain.HTTP, "raw table blob unavailable, regenerate: $name")
                }
            }
            return generateTable(context, name, index)
        }
    }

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
            val src = storeBlob(context, key, hash, blob)
            putAsset(context, key, JSONObject().put("hash", hash).put("source", src))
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
            val src = storeBlob(context, key, hash, blob)
            putAsset(context, key, JSONObject().put("hash", hash).put("source", src))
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
     * 单图 raw（QMAP1）：manifest `maps/m<id>` 命中则按 hash 取 blob；缺失时读源
     * （`common/game_res/m<id>.dat.jpg`）算 container sha——与基线 `container_hash` 相同则
     * 直接用基线 qmap（不解码源），否则解码、编码 QMAP1、写 `blobs/<hash>`。
     *
     * persist=false 供批量任务（MapTask）使用：只更新内存 manifest，不逐图落盘；
     * 批处理结束时调用 [persistActive] 统一写一次（variants + active）。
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
            val src = storeBlob(context, key, hash, blob)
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
     * 批量任务（MapTask）结束时机调用；active 未加载时为空操作。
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

    private fun generateTable(context: Context, name: String, index: Int): RawTable? {
        val tables = excelTables(context)
        if (index >= tables.size) {
            LogFile.warn(LogDomain.HTTP, "raw table index out of range: $name index=$index total=${tables.size}")
            return null
        }
        val blob = tables[index]
        val parsed = RawStaticDataIo.parseTableRecords(blob) ?: run {
            LogFile.warn(LogDomain.HTTP, "raw table records invalid: $name")
            return null
        }
        val hash = RawStaticDataIo.sha256Hex(blob)
        val src = storeBlob(context, "tables/$name", hash, blob)
        putAsset(
            context, "tables/$name",
            JSONObject()
                .put("hash", hash)
                .put("source", src)
                .put("table_index", index)
                .put("record_count", parsed.first)
                .put("record_size", parsed.second),
        )
        return RawTable(name, index, hash, blob, parsed.third, parsed.first, parsed.second)
    }

    /**
     * 基线 hash 命中则不复制（source=base，blob 读 assets）；否则原子写
     * `blobs/<hash>`（source=variant）。返回实际来源标签。
     */
    private fun storeBlob(context: Context, key: String, hash: String, blob: ByteArray): String {
        // 必须按同一 key 比较基线 hash：不同表可能内容相同，按全局 hash 集合会误判
        // source=base，而 blobFor 按 key 找不到对应基线 blob，导致该表反复失败。
        if (baseManifest()?.optJSONObject("assets")?.optJSONObject(key)?.optString("hash") == hash) {
            return "base"
        }
        val dir = rawDir(context)
        if (dir != null) {
            val target = File(File(dir, "blobs"), hash)
            if (!target.isFile && !RawStaticDataIo.atomicWrite(target, blob)) {
                LogFile.warn(LogDomain.HTTP, "raw blob write failed: $key")
            }
        }
        return "variant"
    }

    /**
     * manifest 条目 → blob：先 `blobs/<hash>`，再基线 assets（校验 hash）。
     * baseSuffix 是基线资产的扩展名（表/文本/事件 .bin，地图 .qmap）。
     */
    private fun blobFor(context: Context, key: String, hash: String, baseSuffix: String = ".bin"): ByteArray? {
        val dir = rawDir(context)
        if (dir != null) {
            val file = File(File(dir, "blobs"), hash)
            if (file.isFile) {
                try {
                    return file.readBytes()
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

    /** excel 容器解码 + 切表（进程内缓存一份）。 */
    private fun excelTables(context: Context): Array<ByteArray> {
        excelTables?.let { return it }
        val decoded = decodedSource(context, "$GAME_RES/$GAME_DAT") ?: return emptyArray()
        val tables = try {
            RawStaticDataIo.parseExcelTables(decoded)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw excel parse failed: game.dat", t)
            return emptyArray()
        }
        excelTables = tables
        return tables
    }

    /**
     * zh-Hans 文本列表 + blob hash（表 JSON 注入 text_<offset> 与投影缓存键用）。
     * 文本不可用/解码失败时返回 null，调用方不得缓存缺文本的表 JSON。
     */
    private fun zhTextInfo(context: Context): Pair<String, List<String>>? {
        val blob = textBlob(context, "zh-Hans") ?: return null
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

    private fun putAsset(context: Context, key: String, entry: JSONObject) {
        val manifest = activeManifest(context) ?: return
        updateAsset(manifest, key, entry)
        val dir = rawDir(context) ?: return
        persistManifest(dir, manifest)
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

    private fun readJsonObject(file: File): JSONObject? = try {
        JSONObject(file.readText(Charsets.UTF_8))
    } catch (t: Throwable) {
        LogFile.error(LogDomain.HTTP, "raw manifest unreadable: ${file.name}", t)
        null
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

    // -----------------------------------------------------------------
    // JSON 投影
    // -----------------------------------------------------------------

    private fun readCached(file: File): String? {
        if (!file.isFile) return null
        return try {
            file.readText(Charsets.UTF_8)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw json cache read failed: ${file.name}", t)
            null
        }
    }

    /** 与既有 `static-data/tables/<NAME>.json` schema 完全一致。 */
    private fun generateTableJson(name: String, table: RawTable, text: List<String>?): String? {
        val offsets = TEXT_ID_FIELDS[name] ?: intArrayOf()
        // body 是去掉 6 字节表头（u32 count + u16 size）的记录区；记录偏移基于 body。
        val body = table.body
        val recordSize = table.recordSize
        val sb = StringBuilder(table.recordCount * 48 + 128)
        sb.append("{\"table\":")
        RawStaticDataIo.appendQuoted(sb, name)
        sb.append(",\"index\":").append(table.index)
        sb.append(",\"record_count\":").append(table.recordCount)
        sb.append(",\"record_size\":").append(recordSize)
        sb.append(",\"records\":[")
        for (record in 0 until table.recordCount) {
            if (record > 0) sb.append(',')
            val start = record * recordSize
            val end = start + recordSize
            sb.append("{\"hex\":\"")
            sb.append(RawStaticDataIo.toHex(body, start, end))
            sb.append("\",\"u16\":[")
            var p = start
            var first = true
            while (p + 1 < end) {
                if (!first) sb.append(',')
                first = false
                sb.append(RawStaticDataIo.readU16(body, p))
                p += 2
            }
            sb.append(']')
            for (field in offsets) {
                val pos = start + field
                if (pos + 1 >= end) continue
                val textId = RawStaticDataIo.readU16(body, pos)
                if (text != null && textId in text.indices && text[textId].isNotEmpty()) {
                    sb.append(",\"text_").append(field).append("\":")
                    RawStaticDataIo.appendQuoted(sb, text[textId])
                }
            }
            sb.append('}')
        }
        sb.append("]}")
        return sb.toString()
    }

    /** 与既有 `static-data/text/<lang>.json` schema 一致：字符串数组。 */
    private fun generateTextJson(blob: ByteArray): String? {
        val text = try {
            RawStaticDataIo.parseMemoryText(blob)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw memorytext parse failed", t)
            return null
        }
        val sb = StringBuilder(text.size * 16 + 2)
        sb.append('[')
        for (i in text.indices) {
            if (i > 0) sb.append(',')
            RawStaticDataIo.appendQuoted(sb, text[i])
        }
        sb.append(']')
        return sb.toString()
    }
}
