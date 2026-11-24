package com.inotia4.qol

import android.content.Context
import com.inotia4.qol.dynamic.EventParser
import com.inotia4.qol.dynamic.MapParser
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.security.MessageDigest

/**
 * 运行时静态数据生成器：从游戏 APK 的 `assets/common/game_res/` 下 `*.dat.jpg` 解析
 * 表/文本，按现有 `static-data/` JSON 结构写入 qol 缓存目录。读取方（StaticData、
 * CoreDataAssets、native core.data）只换来源，不改变 schema。
 *
 * 解析失败时返回 false / null，调用方回退到 APK 内置 static-data。
 */
object DynamicStaticData {
    private const val ROOT = "static-data"
    private const val READY = ".ready"
    private const val GAME_RES = "common/game_res"
    private const val GAME_DAT = "game.dat.jpg"
    private const val TEXT_ZH = "memorytext_zhhans.dat.jpg"
    private const val TEXT_EN = "memorytext_en.dat.jpg"
    private const val MAP_ASSET_DIR = "common/game_res"
    private const val MAP_READY = ".ready-maps"
    private const val EVENT_READY = ".ready-events"
    private const val EVENT_DATA = "eventdata.dat.jpg"
    private const val MAX_BLOB = 64 * 1024 * 1024

    private val MAP_FILE = Regex("""^m\d+\.dat\.jpg$""")

    // 与 scripts/data/package_assets.py 的 INCLUDE_TABLES 保持一致（QUESTS 由关系导出另行生成）。
    private val TABLE_INDEX = linkedMapOf(
        "CHARCLASSBASE" to 0,
        "ATTRINITBASE" to 4,
        "MAXLEVELBASE" to 82,
        "ITEMDATABASE" to 13,
        "ITEMCLASSBASE" to 14,
        "ITEMSTATICBASE" to 20,
        "ITEMDESCBASE" to 88,
        "ITEMRARITYGRADEBASE" to 17,
        "ITEMGRADEBASE" to 18,
        "ITEMENCHANTBASE" to 19,
        "ITEMSTATICOPTBASE" to 24,
        "SKILLDESCBASE" to 34,
        "SKILLTRAINBASE" to 36,
        "SKILLTRAINPOINTBASE" to 35,
        "MERCENARYINFOBASE" to 91,
        "MERCENARYSKILLBASE" to 92,
        "MERCENARYGROUPSKILLBASE" to 93,
        "MAPINFOBASE" to 58,
        "MAPFEATUREINFOBASE" to 56,
        "PORTALINFOBASE" to 87,
        "MONDATABASE" to 47,
        "MONSKILLBASE" to 46,
        "MONSTERDROPBASE" to 75,
        "MONAIINFOBASE" to 48,
        "QUESTINFOBASE" to 65,
        "QUESTGROUPBASE" to 64,
        "QUESTREWARDBASE" to 70,
        "NPCINFOBASE" to 51,
        "NPCDESCBASE" to 53,
        "ITEMOPTINFOBASE" to 23,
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

    private val hex = "0123456789abcdef".toCharArray()

    fun cacheDir(context: Context): File? {
        val root = QolPaths.root(context) ?: File(context.filesDir, "qol")
        val dir = File(root, ROOT)
        return if (dir.isDirectory || dir.mkdirs() || dir.isDirectory) dir else null
    }

    fun read(context: Context?, path: String): String? {
        if (context == null) return null
        val file = cacheDir(context)?.let { File(it, path) }
        return try {
            if (file != null && file.isFile) file.readText(Charsets.UTF_8) else null
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic static-data read failed: $path")
            null
        }
    }

    fun cacheFile(context: Context, path: String): File? {
        val dir = cacheDir(context) ?: return null
        val file = File(dir, path)
        return if (file.isFile) file else null
    }

    /** 启动期生成 tables + text；失败返回 false，调用方回退内置资产。 */
    @Synchronized
    fun ensureBase(context: Context): Boolean {        val cache = cacheDir(context)
        if (cache == null) {
            LogFile.warn(LogDomain.HTTP, "dynamic static-data: cache dir unavailable")
            return false
        }
        val gameDat = readAsset(context, "$GAME_RES/$GAME_DAT")
        val zh = readAsset(context, "$GAME_RES/$TEXT_ZH")
        val en = readAsset(context, "$GAME_RES/$TEXT_EN")
        LogFile.info(
            LogDomain.HTTP,
            "dynamic static-data source: game=${gameDat?.size ?: -1} zh=${zh?.size ?: -1} en=${en?.size ?: -1}",
        )
        if (gameDat == null || zh == null) return false
        val signature = signature(gameDat, zh, en)
        if (cache.let { File(it, READY).takeIf { f -> f.isFile }?.readText() } == signature) {
            return true
        }
        return try {
            val started = System.nanoTime()
            val gameBlob = NativeBridge.nativeDecodeGameResource(gameDat)
            if (gameBlob == null) {
                LogFile.warn(LogDomain.HTTP, "dynamic static-data: game.dat decode failed")
                return false
            }
            val zhBlob = NativeBridge.nativeDecodeGameResource(zh)
            if (zhBlob == null) {
                LogFile.warn(LogDomain.HTTP, "dynamic static-data: memorytext zh decode failed")
                return false
            }
            val enBlob = en?.let { NativeBridge.nativeDecodeGameResource(it) }
            if (en != null && enBlob == null) {
                LogFile.warn(LogDomain.HTTP, "dynamic static-data: memorytext en decode failed")
            }
            val zhText = parseMemoryText(zhBlob)
            val enText = enBlob?.let { parseMemoryText(it) }
            generateTables(gameBlob, zhText, cache)
            writeText("zh-Hans", zhText, cache)
            if (enText != null) writeText("en", enText, cache)
            File(cache, READY).writeText(signature, Charsets.UTF_8)
            LogFile.info(
                LogDomain.HTTP,
                "dynamic static-data tables ready in ${(System.nanoTime() - started) / 1_000_000} ms",
            )
            true
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "dynamic static-data tables failed; using bundled data", t)
            false
        }
    }

    /**
     * LZMA 解码依赖游戏的 MEM_Malloc/LZMA 初始化；主 Activity 首次回调时可能尚未就绪。
     * 失败后按退避重试，成功后重新导入 native core.data（读取方仍走同一 JSON schema）。
     */
    fun scheduleStartupRetry(context: Context) {
        val app = context.applicationContext ?: context
        Thread({
            for (delay in longArrayOf(3000L, 7000L, 15000L)) {
                try {
                    Thread.sleep(delay)
                } catch (_: InterruptedException) {
                    return@Thread
                }
                if (!ensureBase(app)) continue
                try {
                    CoreDataAssets.load(app)
                    ModuleRuntimeBootstrap.refreshStaticConsumers(app)
                    LogFile.info(LogDomain.HTTP, "dynamic static-data reimported after retry")
                } catch (t: Throwable) {
                    LogFile.error(LogDomain.HTTP, "dynamic static-data reimport failed", t)
                }
                return@Thread
            }
            LogFile.warn(LogDomain.HTTP, "dynamic static-data unavailable; bundled data remains active")
        }, "qol-dynamic-static").start()
    }

    /** 后台生成 maps（懒加载/非阻塞）；成功后单条注入 native core.data。 */
    fun scheduleLazy(context: Context) {
        val app = context.applicationContext ?: context
        Thread({
            var mapsReady = false
            for (delay in longArrayOf(4000L, 8000L, 16000L)) {
                try {
                    Thread.sleep(delay)
                } catch (_: InterruptedException) {
                    return@Thread
                }
                if (ensureMaps(app)) {
                    mapsReady = true
                    break
                }
            }
            if (!mapsReady) {
                LogFile.warn(LogDomain.HTTP, "dynamic maps unavailable; bundled maps remain active")
            }
            for (delay in longArrayOf(2000L, 5000L, 10000L)) {
                try {
                    Thread.sleep(delay)
                } catch (_: InterruptedException) {
                    return@Thread
                }
                if (ensureEvents(app)) return@Thread
            }
            LogFile.warn(LogDomain.HTTP, "dynamic events unavailable; bundled events remain active")
        }, "qol-dynamic-lazy").start()
    }

    @Synchronized
    fun ensureMaps(context: Context): Boolean {
        val cache = cacheDir(context) ?: return false
        val names = try {
            context.assets.list(MAP_ASSET_DIR)?.toList().orEmpty()
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic maps: list assets failed")
            return false
        }
        val mapNames = names.filter { MAP_FILE.matches(it) }.sorted()
        if (mapNames.isEmpty()) {
            LogFile.warn(LogDomain.HTTP, "dynamic maps: no m*.dat.jpg assets")
            return false
        }
        val digest = MessageDigest.getInstance("SHA-256")
        val files = LinkedHashMap<String, ByteArray>()
        val started = System.nanoTime()
        for (name in mapNames) {
            val source = readAsset(context, "$MAP_ASSET_DIR/$name") ?: continue
            digest.update(name.toByteArray(Charsets.UTF_8))
            digest.update(source)
            val decoded = NativeBridge.nativeDecodeGameResource(source) ?: continue
            files[name.removeSuffix(".jpg")] = decoded
        }
        if (files.size != mapNames.size) {
            LogFile.warn(
                LogDomain.HTTP,
                "dynamic maps: decoded ${files.size}/${mapNames.size}; keep bundled maps",
            )
            return false
        }
        val signature = digest.digest().joinToString("") { "%02x".format(it) }
        if (File(cache, MAP_READY).takeIf { it.isFile }?.readText() == signature) return true
        val output = MapParser.build(files)
        val mapsDir = File(cache, "maps")
        if (!mapsDir.isDirectory && !mapsDir.mkdirs() && !mapsDir.isDirectory) return false
        for ((path, json) in output) {
            File(cache, path).writeText(json, Charsets.UTF_8)
            NativeBridge.nativeCoreDataSetAsset(path, json.toByteArray(Charsets.UTF_8))
        }
        File(cache, MAP_READY).writeText(signature, Charsets.UTF_8)
        ModuleRuntimeBootstrap.refreshMapConsumers(context)
        LogFile.info(
            LogDomain.HTTP,
            "dynamic maps ready: ${files.size} maps in ${(System.nanoTime() - started) / 1_000_000} ms",
        )
        return true
    }

    @Synchronized
    fun ensureEvents(context: Context): Boolean {
        val cache = cacheDir(context) ?: return false
        val game = readAsset(context, "$GAME_RES/$GAME_DAT") ?: return false
        val event = readAsset(context, "$GAME_RES/$EVENT_DATA") ?: return false
        val zh = readAsset(context, "$GAME_RES/$TEXT_ZH") ?: return false
        val signature = signature(game, event, zh)
        if (File(cache, EVENT_READY).takeIf { it.isFile }?.readText() == signature) return true
        return try {
            val started = System.nanoTime()
            val gameBlob = NativeBridge.nativeDecodeGameResource(game)
                ?: throw IllegalStateException("game.dat decode failed")
            val eventBlob = NativeBridge.nativeDecodeGameResource(event)
                ?: throw IllegalStateException("eventdata decode failed")
            val zhBlob = NativeBridge.nativeDecodeGameResource(zh)
                ?: throw IllegalStateException("memorytext zh decode failed")
            val json = EventParser.build(gameBlob, eventBlob, parseMemoryText(zhBlob))
            val dir = File(cache, "reverse")
            if (!dir.isDirectory && !dir.mkdirs() && !dir.isDirectory) return false
            File(dir, "events.json").writeText(json, Charsets.UTF_8)
            NativeBridge.nativeCoreDataSetAsset(
                "reverse/events.json",
                json.toByteArray(Charsets.UTF_8),
            )
            File(cache, EVENT_READY).writeText(signature, Charsets.UTF_8)
            StaticData.invalidate()
            LogFile.info(
                LogDomain.HTTP,
                "dynamic events ready: ${json.length} bytes in ${(System.nanoTime() - started) / 1_000_000} ms",
            )
            true
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic events failed: ${t.message}")
            false
        }
    }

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
        for (app in apps) {
            readZipEntry(app, "assets/$path")?.let { return it }
        }
        for (app in apps) {
            readNestedApkEntry(app, "assets/lspatch/origin.apk", "assets/$path")?.let { return it }
        }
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

    private fun generateTables(blob: ByteArray, text: List<String>, cache: File) {
        require(blob.size >= 5) { "excel blob too small" }
        val tableCount = readU16(blob, 0)
        val headerSize = 2 + (tableCount + 1) * 3
        require(headerSize <= blob.size) { "excel header overflow" }
        val offsets = IntArray(tableCount + 1) { readU24(blob, 2 + it * 3) }
        require(offsets[0] == 0) { "excel offsets not zero-based" }
        val tablesDir = File(cache, "tables")
        require(tablesDir.isDirectory || tablesDir.mkdirs()) { "tables dir" }
        for ((name, index) in TABLE_INDEX) {
            if (index >= tableCount) continue
            val start = headerSize + offsets[index]
            val end = headerSize + offsets[index + 1]
            if (start < headerSize || end > blob.size || end - start < 6) continue
            val tableBlob = blob.copyOfRange(start, end)
            val recordCount = readU32(tableBlob, 0)
            val recordSize = readU16(tableBlob, 4)
            if (recordCount == 0 || recordSize == 0) continue
            val bodyStart = 6
            val actual = minOf(recordCount, (tableBlob.size - bodyStart) / recordSize)
            val offsetsForText = TEXT_ID_FIELDS[name] ?: intArrayOf()
            val records = JSONArray()
            for (r in 0 until actual) {
                val recStart = bodyStart + r * recordSize
                val recEnd = recStart + recordSize
                val entry = JSONObject()
                entry.put("hex", toHex(tableBlob, recStart, recEnd))
                val u16 = JSONArray()
                var p = recStart
                while (p + 1 < recEnd) {
                    u16.put(readU16(tableBlob, p))
                    p += 2
                }
                entry.put("u16", u16)
                for (field in offsetsForText) {
                    val pos = recStart + field
                    if (pos + 1 >= recEnd) continue
                    val textId = readU16(tableBlob, pos)
                    if (textId in text.indices && text[textId].isNotEmpty()) {
                        entry.put("text_$field", text[textId])
                    }
                }
                records.put(entry)
            }
            val payload = JSONObject()
                .put("table", name)
                .put("index", index)
                .put("record_count", actual)
                .put("record_size", recordSize)
                .put("records", records)
            File(tablesDir, "$name.json").writeText(payload.toString(), Charsets.UTF_8)
        }
    }

    private fun writeText(lang: String, records: List<String>, cache: File) {
        val dir = File(cache, "text")
        require(dir.isDirectory || dir.mkdirs()) { "text dir" }
        val array = JSONArray()
        for (record in records) array.put(record)
        File(dir, "$lang.json").writeText(array.toString(), Charsets.UTF_8)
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
