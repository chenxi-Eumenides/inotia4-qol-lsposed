package com.inotia4.qol.api.controller

import com.inotia4.qol.DynamicStaticData
import com.inotia4.qol.RawStaticData
import com.inotia4.qol.StaticData
import com.inotia4.qol.service.info.NativeHttpQuery
import com.yanzhenjie.andserver.annotation.GetMapping
import com.yanzhenjie.andserver.annotation.PathVariable
import com.yanzhenjie.andserver.annotation.RequestParam
import com.yanzhenjie.andserver.annotation.RestController
import java.net.URLEncoder

@RestController
class DataController {

    @GetMapping("/api/world/maps/list")
    fun mapList(): String {
        ensureTable("MAPINFOBASE")
        return NativeHttpQuery.get("/api/world/maps/list")
    }

    @GetMapping("/api/world/maps/{map_id}")
    fun mapDetail(@PathVariable("map_id") mapId: Int): String {
        ensureTable("MAPINFOBASE")
        DynamicStaticData.requestMaps()
        return NativeHttpQuery.get("/api/world/maps/$mapId")
    }

    @GetMapping("/api/world/maps/{map_id}/tiles")
    fun mapTiles(@PathVariable("map_id") mapId: Int): String {
        DynamicStaticData.requestMaps()
        if (!DynamicStaticData.isPathReady("maps/tiles.json")) return pending("maps/tiles.json")
        return NativeHttpQuery.get("/api/world/maps/$mapId/tiles")
    }

    @GetMapping("/api/world/maps/{map_id}/exits")
    fun mapExits(@PathVariable("map_id") mapId: Int): String {
        DynamicStaticData.requestMaps()
        if (!DynamicStaticData.isPathReady("maps/exits.json")) return pending("maps/exits.json")
        return NativeHttpQuery.get("/api/world/maps/$mapId/exits")
    }

    @GetMapping("/api/system/tables")
    fun list(): String = NativeHttpQuery.get("/api/system/tables")

    @GetMapping("/api/system/tables/{table}")
    fun table(@PathVariable("table") table: String): String {
        val name = table.uppercase()
        ensureTable(name)
        return NativeHttpQuery.get("/api/system/tables/$name")
    }

    @GetMapping("/api/system/tables/{table}/search")
    fun search(@PathVariable("table") table: String, @RequestParam("q") q: String): String {
        ensureTable(table.uppercase())
        return NativeHttpQuery.get(
            "/api/system/tables/${table.uppercase()}/search",
            "q=${URLEncoder.encode(q, "UTF-8")}",
        )
    }

    // ⏳ 占位：tables/{table}/download（api-reference §7.4，暂不实现，后续文件流输出）
    @GetMapping("/api/system/tables/{table}/download")
    fun download(@PathVariable("table") table: String): String =
        NativeHttpQuery.get("/api/system/tables/${table.uppercase()}/download")

    @GetMapping("/api/system/tables/story-events")
    fun events(): String {
        DynamicStaticData.requestEvents()
        if (!DynamicStaticData.isPathReady("reverse/events.json")) return pending("reverse/events.json")
        return NativeHttpQuery.get("/api/system/tables/story-events")
    }

    private fun pending(path: String): String = "{\"ok\":false,\"error\":\"pending\",\"path\":\"$path\"}"

    @GetMapping("/api/system/tables/text")
    fun text(@RequestParam("lang") lang: String): String {
        ensureText(lang)
        return NativeHttpQuery.get("/api/system/tables/text", "lang=${URLEncoder.encode(lang, "UTF-8")}")
    }

    /**
     * raw 基线方案：单表在调用线程直接生成并注入 native（无 pending）。
     * raw 不可用时回退内置 JSON 注入——仅 MAPINFOBASE（启动 map names 回退）与
     * QUESTS（派生任务数据，raw 无切表）有内置资产，其余表回退自然返回 null。
     */
    private fun ensureTable(name: String) {
        val context = StaticData.context() ?: return
        if (RawStaticData.tableJson(context, name) != null) return
        StaticData.read("tables/$name.json")?.let { RawStaticData.setAsset("tables/$name.json", it) }
    }

    private fun ensureText(lang: String) {
        val context = StaticData.context() ?: return
        if (RawStaticData.textJson(context, lang) != null) return
        StaticData.read("text/$lang.json")?.let { RawStaticData.setAsset("text/$lang.json", it) }
    }

    // ⏳ 占位：/api/system/help（api-reference §7.5，帮助文档内容待提供）
    @GetMapping("/api/system/help")
    fun help(): String = NativeHttpQuery.get("/api/system/help")

    // ⏳ 占位：/api/system/download（api-reference §7.5，文件格式待定）
    @GetMapping("/api/system/download")
    fun downloadAll(): String = NativeHttpQuery.get("/api/system/download")
}
