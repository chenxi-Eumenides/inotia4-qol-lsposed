package com.inotia4.qol.api.controller

import com.inotia4.qol.DynamicStaticData
import com.inotia4.qol.RawStaticData
import com.inotia4.qol.StaticData
import com.inotia4.qol.StaticDataTicketStore
import com.inotia4.qol.raw.eventsJson
import com.inotia4.qol.raw.tableJson
import com.inotia4.qol.raw.textJson
import com.inotia4.qol.service.info.NativeHttpQuery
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
 * Phase 1 起单表/文本/story-events 在 HTTP 线程由 RawStaticData JSON 直读直接返回
 * （raw 帧准备未完成时统一 503 `static data not ready`，未知表/语言 404）；
 * 不再登记票据、不写 json/ 投影缓存、不注入 native。
 *
 * maps 端点保留票据路径（Phase 2 迁移）：list/detail 的帧内 action 先生成并注入
 * MAPINFOBASE JSON（native map handler 消费），tiles/exits 走批投影 deferred 票据；
 * `GET /api/system/tickets/{id}` 回取，download/help/download 占位端点保持原同步语义。
 */
@RestController
class DataController {

    @GetMapping("/api/world/maps/list")
    fun mapList(): String = mapTicket { NativeHttpQuery.get("/api/world/maps/list") }

    @GetMapping("/api/world/maps/{map_id}")
    fun mapDetail(@PathVariable("map_id") mapId: Int): String =
        mapTicket { NativeHttpQuery.get("/api/world/maps/$mapId") }

    @GetMapping("/api/world/maps/{map_id}/tiles")
    fun mapTiles(@PathVariable("map_id") mapId: Int): String =
        deferred(DynamicStaticData.requestMapsForTicket("/api/world/maps/$mapId/tiles"))

    @GetMapping("/api/world/maps/{map_id}/exits")
    fun mapExits(@PathVariable("map_id") mapId: Int): String =
        deferred(DynamicStaticData.requestMapsForTicket("/api/world/maps/$mapId/exits"))

    /** 固定 catalog（30 张 raw 表 + QUESTS，与旧 manifest.json 的 31 项顺序一致）。 */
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

    // ⏳ 占位：tables/{table}/download（api-reference §7.4，暂不实现，后续文件流输出）
    @GetMapping("/api/system/tables/{table}/download")
    fun download(@PathVariable("table") table: String): String =
        NativeHttpQuery.get("/api/system/tables/${table.uppercase()}/download")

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
    fun help(): String = NativeHttpQuery.get("/api/system/help")

    // ⏳ 占位：/api/system/download（api-reference §7.5，文件格式待定）
    @GetMapping("/api/system/download")
    fun downloadAll(): String = NativeHttpQuery.get("/api/system/download")

    /** maps 端点票据（Phase 2 迁移前保留）：帧内生成并注入 MAPINFOBASE 后透传 native 查询。 */
    private fun mapTicket(action: () -> String): String = ticket {
        val json = StaticData.read("tables/MAPINFOBASE.json")
            ?: throw ApiException(StatusCode.SC_SERVICE_UNAVAILABLE, NOT_READY_MESSAGE)
        RawStaticData.setAsset("tables/MAPINFOBASE.json", json)
        action()
    }

    /** 登记票据并立即返回受理响应；[action] 由帧队列在游戏主线程执行。 */
    private fun ticket(action: () -> String): String =
        deferred(StaticDataTicketStore.submit(action))

    private fun deferred(id: Long): String = "{\"ok\":true,\"ticket\":$id}"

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
