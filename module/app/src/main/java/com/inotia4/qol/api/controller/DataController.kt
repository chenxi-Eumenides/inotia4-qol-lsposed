package com.inotia4.qol.api.controller

import android.content.Context
import com.inotia4.qol.RawStaticData
import com.inotia4.qol.StaticData
import com.inotia4.qol.raw.eventsJson
import com.inotia4.qol.raw.mapDetailJson
import com.inotia4.qol.raw.mapExitsJson
import com.inotia4.qol.raw.mapInfoTable
import com.inotia4.qol.raw.mapJson
import com.inotia4.qol.raw.mapListJson
import com.inotia4.qol.raw.tableJson
import com.inotia4.qol.raw.textJson
import com.inotia4.qol.util.ApiException
import com.yanzhenjie.andserver.annotation.GetMapping
import com.yanzhenjie.andserver.annotation.PathVariable
import com.yanzhenjie.andserver.annotation.RequestParam
import com.yanzhenjie.andserver.annotation.RestController
import com.yanzhenjie.andserver.http.StatusCode
import org.json.JSONArray
import org.json.JSONObject

/**
 * 静态数据读取（api-reference §7.4）。
 *
 * 全部读端点在 HTTP 线程由 RawStaticData raw 直读直接返回：不登记票据、不排队帧任务、
 * 不写全局 maps/reverse JSON、不经过 native core.data（Phase 2C 起该插件无 HTTP 路由，
 * 仅提供 static.data capability）。raw 帧准备未完成时统一
 * 503 `static data not ready`；未知表/语言/地图 404。
 *
 * download/help 占位端点保持原 501 语义（Kotlin 直接返回，不依赖静态 map 数据）。
 */
@RestController
class DataController {

    @GetMapping("/api/world/maps/list")
    fun mapList(): String {
        val context = StaticData.context() ?: throw notReady()
        return RawStaticData.mapListJson(context) ?: throw notReady()
    }

    @GetMapping("/api/world/maps/{map_id}")
    fun mapDetail(@PathVariable("map_id") mapId: Int): String {
        val context = StaticData.context() ?: throw notReady()
        return RawStaticData.mapDetailJson(context, mapId)
            ?: throw when {
                // MAPINFOBASE 未准备：503（准备完成前无法判定 id 是否未知）。
                RawStaticData.mapInfoTable(context) == null -> notReady()
                // MAPINFOBASE 依赖 zh 文本注入（TEXT_ID_FIELDS[0]）；表已就绪而文本
                // 未就绪同样是未准备（503），不得误报 404。
                RawStaticData.zhTextInfo(context) == null -> notReady()
                else -> notFound()
            }
    }

    @GetMapping("/api/world/maps/{map_id}/tiles")
    fun mapTiles(@PathVariable("map_id") mapId: Int): String {
        val context = StaticData.context() ?: throw notReady()
        return RawStaticData.mapJson(context, mapId) ?: throw mapStateError(context, mapId)
    }

    @GetMapping("/api/world/maps/{map_id}/exits")
    fun mapExits(@PathVariable("map_id") mapId: Int): String {
        val context = StaticData.context() ?: throw notReady()
        return RawStaticData.mapExitsJson(context, mapId) ?: throw mapStateError(context, mapId)
    }

    /** catalog 列表：基线 manifest 全部 raw 表（Phase 2B 起 100 张；QUESTS 为离线派生数据，不在 catalog）。 */
    @GetMapping("/api/system/tables")
    fun list(): String {
        val sb = StringBuilder(512)
        sb.append("{\"tables\":[")
        var first = true
        for (name in RawStaticData.CATALOG_TABLES) {
            if (!first) sb.append(',')
            first = false
            sb.append('"').append(name).append('"')
        }
        sb.append("]}")
        return sb.toString()
    }

    @GetMapping("/api/system/tables/{table}")
    fun table(@PathVariable("table") table: String): String {
        val context = StaticData.context() ?: throw notReady()
        val name = table.uppercase()
        return RawStaticData.tableJson(context, name)
            ?: throw if (RawStaticData.knownTable(name)) notReady() else notFound()
    }

    @GetMapping("/api/system/tables/{table}/search")
    fun search(@PathVariable("table") table: String, @RequestParam("q") q: String): String {
        val context = StaticData.context() ?: throw notReady()
        val name = table.uppercase()
        val json = RawStaticData.tableJson(context, name)
            ?: throw if (RawStaticData.knownTable(name)) notReady() else notFound()
        val records = parseRecords(json) ?: throw notReady()
        // 与原 native search 同口径：名称字段 text_0，ASCII 小写化后 contains；
        // 空关键字直接返回全部 records。
        val keyword = lowercaseAscii(q.trim())
        if (keyword.isEmpty()) return "{\"items\":$records}"
        val items = StringBuilder(256)
        items.append("{\"items\":[")
        var first = true
        for (i in 0 until records.length()) {
            val record = records.optJSONObject(i) ?: continue
            val recordName = record.optString("text_0")
            if (!lowercaseAscii(recordName).contains(keyword)) continue
            if (!first) items.append(',')
            first = false
            items.append("{\"index\":").append(i)
                .append(",\"name\":").append(JSONObject.quote(recordName))
                .append(",\"raw\":").append(record).append('}')
        }
        items.append("]}")
        return items.toString()
    }

    // ⏳ 占位：tables/{table}/download（api-reference §7.4，暂不实现，后续文件流输出）。
    // Phase 2C 起 native core.data 无 HTTP handler，占位由 Kotlin 直接返回 501。
    @GetMapping("/api/system/tables/{table}/download")
    fun download(@PathVariable("table") table: String): Nothing =
        throw ApiException(StatusCode.SC_NOT_IMPLEMENTED, "not implemented")

    @GetMapping("/api/system/tables/story-events")
    fun events(): String {
        val context = StaticData.context() ?: throw notReady()
        return RawStaticData.eventsJson(context) ?: throw notReady()
    }

    @GetMapping("/api/system/tables/text")
    fun text(@RequestParam("lang") lang: String): String {
        val context = StaticData.context() ?: throw notReady()
        return RawStaticData.textJson(context, lang)
            ?: throw if (RawStaticData.knownTextLang(lang)) notReady() else notFound()
    }

    // ⏳ 占位：/api/system/help（api-reference §7.5，帮助文档内容待提供）
    @GetMapping("/api/system/help")
    fun help(): Nothing = throw ApiException(StatusCode.SC_NOT_IMPLEMENTED, "not implemented")

    // ⏳ 占位：/api/system/download（api-reference §7.5，文件格式待定）
    @GetMapping("/api/system/download")
    fun downloadAll(): Nothing = throw ApiException(StatusCode.SC_NOT_IMPLEMENTED, "not implemented")

    /**
     * 单图 tiles/exits 未就绪时的错误归类：maps 帧准备未完成（含该图待准备）或 id 已知但
     * 单图 blob 暂不可读 → 503；maps 已准备完且 id 不在基线/运行时 manifest → 404。
     */
    private fun mapStateError(context: Context, mapId: Int): ApiException =
        if (!RawStaticData.mapsPrepared || RawStaticData.knownMap(context, mapId)) notReady() else notFound()

    private fun notReady(): ApiException = ApiException(StatusCode.SC_SERVICE_UNAVAILABLE, NOT_READY_MESSAGE)

    private fun notFound(): ApiException = ApiException(StatusCode.SC_NOT_FOUND, "not found")

    private fun parseRecords(json: String): JSONArray? = try {
        JSONObject(json).getJSONArray("records")
    } catch (t: Throwable) {
        null
    }

    /** 原生 search 同款 ASCII 小写化（非 ASCII 字符不变换）。 */
    private fun lowercaseAscii(value: String): String {
        val sb = StringBuilder(value.length)
        for (ch in value) {
            sb.append(if (ch in 'A'..'Z') (ch + 32).toChar() else ch)
        }
        return sb.toString()
    }

    private companion object {
        const val NOT_READY_MESSAGE = "static data not ready"
    }
}
