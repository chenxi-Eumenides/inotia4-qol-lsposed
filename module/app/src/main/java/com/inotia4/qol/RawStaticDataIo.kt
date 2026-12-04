package com.inotia4.qol

import android.content.Context
import java.io.File
import java.security.MessageDigest

/**
 * raw 静态数据共用的字节与资产 IO 工具；无业务状态。
 *
 * 资产读取兼容 LSPatch 集成包：宿主 `AssetManager` 失败时改读宿主 APK zip 条目，
 * 再退化到 `assets/lspatch/origin.apk` 嵌套包。
 */
internal object RawStaticDataIo {
    private val hexDigits = "0123456789abcdef".toCharArray()

    fun readAsset(context: Context, path: String): ByteArray? {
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
        return null
    }

    fun sha256Hex(bytes: ByteArray): String {
        val digest = MessageDigest.getInstance("SHA-256")
        return digest.digest(bytes).joinToString("") { "%02x".format(it) }
    }

    /** 多 blob 的变体身份摘要：每段带 1 字节存在标志 + 4 字节长度前缀，避免拼接歧义。 */
    fun variantSignature(vararg blobs: ByteArray?): String {
        val digest = variantDigestInit()
        for (blob in blobs) variantDigestUpdate(digest, blob)
        return variantDigestHex(digest)
    }

    /** 变体指纹流式摘要（与 [variantSignature] 分段格式逐字节一致）：帧驱动分帧喂入用。 */
    fun variantDigestInit(): MessageDigest = MessageDigest.getInstance("SHA-256")

    fun variantDigestUpdate(digest: MessageDigest, blob: ByteArray?) {
        if (blob == null) {
            digest.update(byteArrayOf(0))
            return
        }
        digest.update(
            byteArrayOf(
                1,
                (blob.size ushr 24).toByte(),
                (blob.size ushr 16).toByte(),
                (blob.size ushr 8).toByte(),
                blob.size.toByte(),
            ),
        )
        digest.update(blob)
    }

    fun variantDigestHex(digest: MessageDigest): String =
        digest.digest().joinToString("") { "%02x".format(it) }

    /** 临时文件 + rename 原子写；目标已存在时覆盖。 */
    fun atomicWrite(file: File, bytes: ByteArray): Boolean {
        val parent = file.parentFile ?: return false
        if (!parent.isDirectory && !parent.mkdirs() && !parent.isDirectory) return false
        val tmp = File(parent, "${file.name}.tmp")
        return try {
            tmp.writeBytes(bytes)
            if (tmp.renameTo(file)) true
            else {
                // rename 目标已存在时个别文件系统会失败；删除后重试一次。
                file.delete()
                tmp.renameTo(file)
            }
        } catch (_: Throwable) {
            tmp.delete()
            false
        }
    }

    fun readU16(blob: ByteArray, offset: Int): Int =
        (blob[offset].toInt() and 0xFF) or ((blob[offset + 1].toInt() and 0xFF) shl 8)

    fun readU24(blob: ByteArray, offset: Int): Int =
        (blob[offset].toInt() and 0xFF) or
            ((blob[offset + 1].toInt() and 0xFF) shl 8) or
            ((blob[offset + 2].toInt() and 0xFF) shl 16)

    fun readU32(blob: ByteArray, offset: Int): Int =
        (blob[offset].toInt() and 0xFF) or
            ((blob[offset + 1].toInt() and 0xFF) shl 8) or
            ((blob[offset + 2].toInt() and 0xFF) shl 16) or
            ((blob[offset + 3].toInt() and 0xFF) shl 24)

    /** memorytext 原始 blob：u32 count + count*3 偏移 + UTF-8 文本区。 */
    fun parseMemoryText(blob: ByteArray): List<String> {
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

    /**
     * excel 容器按表序切出单张表（只复制该表区间，不做全量切表）；序号越界或容器
     * 畸形返回 null。表切片唯一调用方是帧准备（每帧逐表推进）；events 投影在
     * EventParser 内有自己的单表读取。
     */
    fun excelTableSlice(blob: ByteArray, index: Int): ByteArray? {
        if (blob.size < 5 || index < 0) return null
        val tableCount = readU16(blob, 0)
        val headerSize = 2 + (tableCount + 1) * 3
        if (headerSize > blob.size || index >= tableCount) return null
        val startRel = readU24(blob, 2 + index * 3)
        val endRel = readU24(blob, 2 + (index + 1) * 3)
        val from = headerSize + startRel
        // C18Q 的 game.dat 最后一条表偏移哨兵为 0（原版/大修为 blob.size 相对值）。
        // 末表 endRel <= startRel 时按容器末尾收尾，不能判为畸形表；否则最后一张表
        // 会永久 prepare 失败并按 RETRY_FRAMES×8 拖住整个 TABLES 阶段。
        val to = if (index == tableCount - 1 && endRel <= startRel) {
            blob.size
        } else {
            headerSize + endRel
        }
        if (from < 0 || to < from || to > blob.size) return null
        return blob.copyOfRange(from, to)
    }

    /** 单张表 blob：u32 count + u16 size + body；返回 (截断后条数, recordSize, body)。 */
    fun parseTableRecords(tableBlob: ByteArray): Triple<Int, Int, ByteArray>? {
        if (tableBlob.size < 6) return null
        val recordCount = readU32(tableBlob, 0)
        val recordSize = readU16(tableBlob, 4)
        // u32 count 超过 Int.MAX（按 Int 读取符号位为 1 即负值）或 count/size 为 0
        // 视为畸形表，拒绝解析；避免负数条目混入按 record 的遍历。
        if (recordCount <= 0 || recordSize == 0) return null
        val body = tableBlob.copyOfRange(6, tableBlob.size)
        val actual = minOf(recordCount, body.size / recordSize)
        return Triple(actual, recordSize, body)
    }

    fun appendQuoted(out: StringBuilder, value: String) {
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

    fun quoted(value: String): String {
        val out = StringBuilder(value.length + 2)
        appendQuoted(out, value)
        return out.toString()
    }

    fun toHex(blob: ByteArray, start: Int, end: Int): String {
        val out = CharArray((end - start) * 2)
        var o = 0
        for (i in start until end) {
            val v = blob[i].toInt() and 0xFF
            out[o++] = hexDigits[v ushr 4]
            out[o++] = hexDigits[v and 0x0F]
        }
        return String(out)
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
}
