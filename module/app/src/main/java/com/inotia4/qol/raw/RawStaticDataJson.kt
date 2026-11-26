package com.inotia4.qol.raw

import android.content.Context
import com.inotia4.qol.LogDomain
import com.inotia4.qol.LogFile
import com.inotia4.qol.RawStaticData
import com.inotia4.qol.RawStaticDataIo
import com.inotia4.qol.dynamic.EventParser

/**
 * raw 静态数据 JSON 直读投影（Phase 1）。
 *
 * 所有函数只从 [RawStaticData] 已准备的 raw 产物（manifest blob + decoded 缓存）在调用
 * 线程直接生成 JSON：不写 `json/<hash>/` 投影缓存，不注入 native core.data，不排队/不
 * pending。帧准备未完成时返回 null，由 HTTP 层转 503 `static data not ready`。
 *
 * 解码约束：本文件不做任何游戏 LZMA 解码；解码与切表只发生在
 * [com.inotia4.qol.RawStaticDataFrames] 的游戏帧任务内。
 */

/** StaticData 兼容入口：仅处理 `tables/<NAME>.json` 与 `text/<lang>.json`。 */
fun RawStaticData.readJson(context: Context, path: String): String? = when {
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

/** 单表 JSON：从已准备的表 raw + zh 文本直接生成；raw 未准备返回 null。
 * text_<offset> 注入按 [RawStaticData.TEXT_ID_FIELDS]（18 张表，与离线导出
 * scripts/data/export_tables.py 的映射逐项一致）；其余表只输出 hex/u16 原始字段
 * （离线导出同样无注入，不猜测注入位）。 */
fun RawStaticData.tableJson(context: Context, nameArg: String): String? {
    val name = nameArg.uppercase()
    val table = preparedTable(context, name) ?: return null
    val offsets = TEXT_ID_FIELDS[name] ?: intArrayOf()
    val textInfo = if (offsets.isEmpty()) null else zhTextInfo(context)
    if (offsets.isNotEmpty() && textInfo == null) {
        LogFile.warn(LogDomain.HTTP, "raw table text unavailable: $name")
        return null
    }
    return generateTableJson(name, table, textInfo?.second)
}

/** 文本 JSON：已准备的 memorytext blob 直接投影成字符串数组。 */
fun RawStaticData.textJson(context: Context, lang: String): String? {
    if (!knownTextLang(lang)) return null
    val text = preparedTextBlob(context, lang) ?: return null
    return generateTextJson(text.blob)
}

/**
 * story-events JSON：用已准备的 game 容器/eventdata/zh 文本直接生成
 * `reverse/events.json` 的 payload。只作为 HTTP 输出：不写全局文件、不注入 native、
 * 不走帧任务。同变体结果在内存缓存复用（重建 6MB 字符串成本高）。
 *
 * single-flight：构建约数百 ms 且结果 6MB，并发首请求只在锁内构建一次（double-check
 * 缓存），其余线程等待后直接取缓存。
 */
fun RawStaticData.eventsJson(context: Context): String? {
    // 缓存键取只读 manifest 变体 id（peek）：不触发变体源整读、不创建/落盘 manifest。
    val variant = peekVariantId(context) ?: return null
    synchronized(eventsBuildLock) {
        eventsCacheJson?.let { if (eventsCacheKey == variant) return it }
        val game = decodedGameCached(context) ?: return null
        val event = preparedEventData(context)?.blob ?: return null
        val text = preparedTextBlob(context, "zh-Hans") ?: return null
        val records = try {
            RawStaticDataIo.parseMemoryText(text.blob)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "raw memorytext parse failed: zh-Hans", t)
            return null
        }
        val payload = try {
            EventParser.build(game, event, records)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "events projection build failed", t)
            return null
        }
        eventsCacheKey = variant
        eventsCacheJson = payload
        return payload
    }
}

/** 与既有 `static-data/tables/<NAME>.json` schema 完全一致。 */
private fun generateTableJson(name: String, table: RawStaticData.RawTable, text: List<String>?): String {    val sb = StringBuilder(table.recordCount * 48 + 128)
    sb.append("{\"table\":")
    RawStaticDataIo.appendQuoted(sb, name)
    sb.append(",\"index\":").append(table.index)
    sb.append(",\"record_count\":").append(table.recordCount)
    sb.append(",\"record_size\":").append(table.recordSize)
    sb.append(",\"records\":[")
    for (record in 0 until table.recordCount) {
        if (record > 0) sb.append(',')
        appendRecordJson(sb, table, record, text)
    }
    sb.append("]}")
    return sb.toString()
}

/**
 * 单条记录 JSON（`{"hex":"..","u16":[..],"text_<offset>"..}`）。
 * 表 JSON 与 map detail 的 raw 字段共用，保证与旧 catalog JSON 记录逐字段一致：
 * u16 按记录内 u16 对平铺；text_<offset> 只在文本命中且非空时注入。
 */
internal fun appendRecordJson(sb: StringBuilder, table: RawStaticData.RawTable, record: Int, text: List<String>?) {
    // body 是去掉 6 字节表头（u32 count + u16 size）的记录区；记录偏移基于 body。
    val body = table.body
    val start = record * table.recordSize
    val end = start + table.recordSize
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
    for (field in RawStaticData.TEXT_ID_FIELDS[table.name] ?: intArrayOf()) {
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
