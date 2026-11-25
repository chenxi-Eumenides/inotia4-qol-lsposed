package com.inotia4.qol.api.controller

import com.inotia4.qol.DynamicStaticData
import com.inotia4.qol.RawStaticData
import com.inotia4.qol.StaticData
import com.inotia4.qol.StaticDataTicketStore
import com.inotia4.qol.service.info.NativeHttpQuery
import com.yanzhenjie.andserver.annotation.GetMapping
import com.yanzhenjie.andserver.annotation.PathVariable
import com.yanzhenjie.andserver.annotation.RequestParam
import com.yanzhenjie.andserver.annotation.RestController
import java.net.URLEncoder

/**
 * 静态数据读取（api-reference §7.4，票据契约）。
 *
 * HTTP 线程只登记票据并立即返回 `{"ok":true,"ticket":N}`；raw 表/文本生成、
 * maps/events 批投影与 NativeHttpQuery 回取全部在游戏主线程帧任务内执行
 * （[StaticDataTicketStore]/[DynamicStaticData]）。客户端轮询
 * `GET /api/system/tickets/{id}` 回取结果；终态 result 为原端点响应 JSON
 * （单表为完整表 JSON、text 为数组、maps/events 为原响应），失败时
 * state=failed 且 result 为 `{"ok":false,"error":...}`。
 *
 * 例外：`/api/system/tables` 列表仍同步透传（只读 catalog manifest，不解析数据），
 * download/help/download 占位端点保持原同步语义。
 */
@RestController
class DataController {

    @GetMapping("/api/world/maps/list")
    fun mapList(): String = ticket {
        ensureTable("MAPINFOBASE")
        NativeHttpQuery.get("/api/world/maps/list")
    }

    @GetMapping("/api/world/maps/{map_id}")
    fun mapDetail(@PathVariable("map_id") mapId: Int): String = ticket {
        ensureTable("MAPINFOBASE")
        NativeHttpQuery.get("/api/world/maps/$mapId")
    }

    @GetMapping("/api/world/maps/{map_id}/tiles")
    fun mapTiles(@PathVariable("map_id") mapId: Int): String =
        deferred(DynamicStaticData.requestMapsForTicket("/api/world/maps/$mapId/tiles"))

    @GetMapping("/api/world/maps/{map_id}/exits")
    fun mapExits(@PathVariable("map_id") mapId: Int): String =
        deferred(DynamicStaticData.requestMapsForTicket("/api/world/maps/$mapId/exits"))

    @GetMapping("/api/system/tables")
    fun list(): String = NativeHttpQuery.get("/api/system/tables")

    @GetMapping("/api/system/tables/{table}")
    fun table(@PathVariable("table") table: String): String {
        val name = table.uppercase()
        return ticket {
            ensureTable(name) ?: throw IllegalStateException("table not available")
        }
    }

    @GetMapping("/api/system/tables/{table}/search")
    fun search(@PathVariable("table") table: String, @RequestParam("q") q: String): String {
        val name = table.uppercase()
        val query = "q=${URLEncoder.encode(q, "UTF-8")}"
        return ticket {
            ensureTable(name)
            NativeHttpQuery.get("/api/system/tables/$name/search", query)
        }
    }

    // ⏳ 占位：tables/{table}/download（api-reference §7.4，暂不实现，后续文件流输出）
    @GetMapping("/api/system/tables/{table}/download")
    fun download(@PathVariable("table") table: String): String =
        NativeHttpQuery.get("/api/system/tables/${table.uppercase()}/download")

    @GetMapping("/api/system/tables/story-events")
    fun events(): String = deferred(DynamicStaticData.requestEventsForTicket("/api/system/tables/story-events"))

    @GetMapping("/api/system/tables/text")
    fun text(@RequestParam("lang") lang: String): String {
        val query = "lang=${URLEncoder.encode(lang, "UTF-8")}"
        return ticket {
            ensureText(lang) ?: throw IllegalStateException("text not available")
        }
    }

    // ⏳ 占位：/api/system/help（api-reference §7.5，帮助文档内容待提供）
    @GetMapping("/api/system/help")
    fun help(): String = NativeHttpQuery.get("/api/system/help")

    // ⏳ 占位：/api/system/download（api-reference §7.5，文件格式待定）
    @GetMapping("/api/system/download")
    fun downloadAll(): String = NativeHttpQuery.get("/api/system/download")

    /** 登记票据并立即返回受理响应；[action] 由帧队列在游戏主线程执行。 */
    private fun ticket(action: () -> String): String =
        deferred(StaticDataTicketStore.submit(action))

    private fun deferred(id: Long): String = "{\"ok\":true,\"ticket\":$id}"

    /**
     * 帧线程内执行（HTTP 线程不再调用）：确保 raw 表 JSON 可用并注入 native；
     * raw 不可用时回退内置 JSON 注入——仅 MAPINFOBASE（启动 map names 回退）与
     * QUESTS（派生任务数据，raw 无切表）有内置资产，其余表回退自然返回 null。
     */
    private fun ensureTable(name: String): String? {
        val context = StaticData.context() ?: return null
        RawStaticData.tableJson(context, name)?.let { return it }
        val fallback = StaticData.read("tables/$name.json") ?: return null
        RawStaticData.setAsset("tables/$name.json", fallback)
        return fallback
    }

    private fun ensureText(lang: String): String? {
        val context = StaticData.context() ?: return null
        RawStaticData.textJson(context, lang)?.let { return it }
        val fallback = StaticData.read("text/$lang.json") ?: return null
        RawStaticData.setAsset("text/$lang.json", fallback)
        return fallback
    }
}
