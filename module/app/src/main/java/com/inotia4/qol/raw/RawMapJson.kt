package com.inotia4.qol.raw

import android.content.Context
import com.inotia4.qol.LogDomain
import com.inotia4.qol.LogFile
import com.inotia4.qol.RawStaticData
import com.inotia4.qol.RawStaticDataIo
import com.inotia4.qol.dynamic.MapParser

/**
 * maps raw 直读投影（Phase 2B）。
 *
 * 与 tables/text 同一语义：只从 [RawStaticData] 已准备的 raw（manifest blob）在调用线程
 * 直接生成单图/列表 JSON；不生成、不读取全局 `maps/tiles.json`/`maps/exits.json`，不写
 * reverse/ 与任何磁盘缓存，不注入 native core.data，不走票据。raw 未准备返回 null，由
 * HTTP 层转 503 `static data not ready`；未知 map id 由调用方经 [RawStaticData.knownMap]
 * 区分 404。
 *
 * 解码约束：本文件只做 QMAP1 内存解码（[MapParser.decodeQmap]），绝不调用游戏 LZMA
 * 解码；游戏 LZMA 只发生在 [com.inotia4.qol.RawStaticDataFrames] 的游戏帧任务内。
 */

/** 已准备的单图 raw（manifest 条目 + blob 读取，不触发解码）；未准备返回 null。 */
internal fun RawStaticData.preparedMap(context: Context, mapId: Int): RawStaticData.RawMap? {
    if (mapId < 0) return null
    return preparedMapLocked(context, mapId)
}

/**
 * 单图瓦片矩阵 JSON：与旧 native core.data map_tiles 响应 schema 一致
 * （`{"map_id","src":"static","width","height","size":64,"encoding":"array","tiles":[[64 列]×64 行]}`）。
 */
fun RawStaticData.mapJson(context: Context, mapId: Int): String? {
    val raw = preparedMap(context, mapId) ?: return null
    val parsed = decodeQmapOrWarn(raw) ?: return null
    val matrix = parsed.matrix
    val sb = StringBuilder(matrix.size * 4 + 128)
    sb.append("{\"map_id\":").append(mapId)
        .append(",\"src\":\"static\",\"width\":").append(raw.width)
        .append(",\"height\":").append(raw.height)
        .append(",\"size\":64,\"encoding\":\"array\",\"tiles\":[")
    for (y in 0 until 64) {
        if (y > 0) sb.append(',')
        sb.append('[')
        for (x in 0 until 64) {
            if (x > 0) sb.append(',')
            sb.append(matrix[y * 64 + x].toInt() and 0xFF)
        }
        sb.append(']')
    }
    sb.append("]}")
    return sb.toString()
}

/**
 * 单图出口 JSON：与旧 native core.data map_exits 响应 schema 一致
 * （`{"map_id","src":"static","exits":[{"x","y","targetMapId","targetX","targetY"}]}`）。
 * 无出口的已准备图返回空数组（旧 exits.json 只收录有出口的图，无出口图旧端点 404；
 * raw 单图语义下图存在即 200 空数组）。
 */
fun RawStaticData.mapExitsJson(context: Context, mapId: Int): String? {
    val raw = preparedMap(context, mapId) ?: return null
    val parsed = decodeQmapOrWarn(raw) ?: return null
    val sb = StringBuilder(parsed.exits.size * 64 + 64)
    sb.append("{\"map_id\":").append(mapId).append(",\"src\":\"static\",\"exits\":[")
    for ((index, exit) in parsed.exits.withIndex()) {
        if (index > 0) sb.append(',')
        sb.append("{\"x\":").append(exit.x)
            .append(",\"y\":").append(exit.y)
            .append(",\"targetMapId\":").append(exit.targetMapId)
            .append(",\"targetX\":").append(exit.targetX)
            .append(",\"targetY\":").append(exit.targetY)
            .append('}')
    }
    sb.append("]}")
    return sb.toString()
}

/**
 * 地图列表 JSON：与旧 native core.data map_list 响应 schema 一致
 * （`{"maps":[{"map_id","name"}]}`，map_id 取 MAPINFOBASE 记录 u16[0] 即 text_id）。
 * 需 MAPINFOBASE raw 与 zh 文本均已准备。
 */
fun RawStaticData.mapListJson(context: Context): String? {
    val table = mapInfoTable(context) ?: return null
    val text = tableText(context, "MAPINFOBASE") ?: return null
    val sb = StringBuilder(table.recordCount * 48 + 32)
    sb.append("{\"maps\":[")
    var first = true
    for (record in 0 until table.recordCount) {
        // 记录不足一个 u16（无 text_id 字段）时旧 native map_list 跳过该条。
        if (table.recordSize < 2) continue
        val start = record * table.recordSize
        if (!first) sb.append(',')
        first = false
        sb.append("{\"map_id\":").append(RawStaticDataIo.readU16(table.body, start))
            .append(",\"name\":")
        RawStaticDataIo.appendQuoted(sb, textFieldOrEmpty(table.body, start, table.recordSize, 0, text))
        sb.append('}')
    }
    sb.append("]}")
    return sb.toString()
}

/**
 * 单图静态信息 JSON：与旧 native core.data map_detail 响应 schema 一致。
 * 0..recordCount-1 按记录下标查询：`{"map_id","text_id","name","raw":{记录}}`；
 * 其余按 text_id（u16[0]）反向匹配：`{"map_id","index","text_id","name","raw":{记录}}`；
 * 未命中返回 null（HTTP 404）。
 */
fun RawStaticData.mapDetailJson(context: Context, mapId: Int): String? {
    val table = mapInfoTable(context) ?: return null
    val text = tableText(context, "MAPINFOBASE") ?: return null
    fun emit(recordIndex: Int, fields: String): String {
        val start = recordIndex * table.recordSize
        val sb = StringBuilder(table.recordSize * 4 + 256)
        sb.append("{\"map_id\":").append(mapId).append(fields)
            .append(",\"name\":")
        RawStaticDataIo.appendQuoted(sb, textFieldOrEmpty(table.body, start, table.recordSize, 0, text))
        sb.append(",\"raw\":")
        appendRecordJson(sb, table, recordIndex, text)
        sb.append('}')
        return sb.toString()
    }
    if (mapId in 0 until table.recordCount) {
        val start = mapId * table.recordSize
        val textId = if (table.recordSize >= 2) RawStaticDataIo.readU16(table.body, start) else -1
        return emit(mapId, ",\"text_id\":$textId")
    }
    for (record in 0 until table.recordCount) {
        val start = record * table.recordSize
        if (table.recordSize >= 2 && RawStaticDataIo.readU16(table.body, start) == mapId) {
            return emit(record, ",\"index\":$record,\"text_id\":$mapId")
        }
    }
    return null
}

/** MAPINFOBASE 已准备表 raw；未准备返回 null（HTTP 503）。 */
internal fun RawStaticData.mapInfoTable(context: Context): RawStaticData.RawTable? =
    preparedTable(context, "MAPINFOBASE")

/** 表 JSON 依赖的 zh 文本；表需要文本注入但文本未准备时记 warn 并返回 null。 */
internal fun RawStaticData.tableText(context: Context, name: String): List<String>? {
    val needsText = (this.TEXT_ID_FIELDS[name] ?: intArrayOf()).isNotEmpty()
    val textInfo = zhTextInfo(context)
    if (needsText && textInfo == null) {
        LogFile.warn(LogDomain.HTTP, "raw table text unavailable: $name")
        return null
    }
    return textInfo?.second ?: emptyList()
}

/** 记录内 text_<offset> 注入值；文本缺失/为空时返回 ""（旧 native opt_string 同语义）。 */
private fun textFieldOrEmpty(body: ByteArray, start: Int, end: Int, offset: Int, text: List<String>): String {
    val pos = start + offset
    if (pos + 1 >= end) return ""
    val textId = RawStaticDataIo.readU16(body, pos)
    return if (textId in text.indices && text[textId].isNotEmpty()) text[textId] else ""
}

/** QMAP1 内存解码；损坏 blob 记 warn 并返回 null（HTTP 层按未准备处理）。 */
private fun decodeQmapOrWarn(raw: RawStaticData.RawMap): MapParser.ParsedMapData? =
    MapParser.decodeQmap(raw.blob) ?: run {
        LogFile.warn(LogDomain.HTTP, "raw qmap decode failed: m${raw.id}")
        null
    }
