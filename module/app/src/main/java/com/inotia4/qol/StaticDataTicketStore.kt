package com.inotia4.qol

/**
 * 静态数据票据注册表（Kotlin 侧帧队列专用，api-reference §7.9）。
 *
 * Phase 1 起仅服务 maps 票据路径：单表/文本/story-events 在 HTTP 线程由
 * RawStaticData JSON 直读直接返回，不再进本表。maps list/detail 的帧内 action
 * 由 [DynamicStaticData] 队列执行，tiles/exits 批投影以 deferred 票据收尾。
 * 结果经 `GET /api/system/tickets/{id}` 回取。
 *
 * 票号从 0x40000000 起自增，与 native 命令队列票号段隔离；
 * SystemFeatureController.ticket 先查本表，未命中再回退 native nativeTicketStateJson。
 *
 * 终态保留原 JSON result 文本且不按 16KiB 截断（maps 投影远超 native 命令队列的
 * 结果上限，本表是 maps 专用票据）；容量上限 [MAX_ENTRIES]，淘汰最旧条目。
 * state 名与 native command_state_name 对齐：pending/done/failed。
 */
object StaticDataTicketStore {
    private const val TICKET_BASE = 0x40000000L
    private const val MAX_ENTRIES = 1024
    private const val STATE_PENDING = "pending"
    private const val STATE_DONE = "done"
    private const val STATE_FAILED = "failed"

    private class Entry(val ticket: Long) {
        @Volatile var state: String = STATE_PENDING
        @Volatile var result: String? = null
    }

    private val lock = Any()
    // 插入序 LinkedHashMap：淘汰时移除最旧（首个）条目。
    private val entries = LinkedHashMap<Long, Entry>()
    private var nextTicket = TICKET_BASE

    /**
     * 登记 pending 票据并把 [action] 投递到帧队列；HTTP 线程只调用本方法。
     * action 在游戏主线程帧任务内执行，可调用 RawStaticData/NativeHttpQuery。
     */
    fun submit(action: () -> String): Long {
        val ticket = register()
        DynamicStaticData.enqueueTicket(ticket, action)
        return ticket
    }

    /** 只登记 pending 票据，不投递 action（deferred 场景由批任务收尾）。 */
    fun register(): Long {
        synchronized(lock) {
            val ticket = nextTicket++
            entries[ticket] = Entry(ticket)
            while (entries.size > MAX_ENTRIES) {
                val oldest = entries.keys.firstOrNull() ?: break
                entries.remove(oldest)
            }
            return ticket
        }
    }

    /** 游戏帧线程：action 成功，[result] 为原 JSON 文本（对象/数组原样内嵌，不转义）。 */
    fun complete(ticket: Long, result: String) {
        finish(ticket, STATE_DONE, result)
    }

    /** 游戏帧线程：action 失败，result 为 `{"ok":false,"error":...}`。 */
    fun fail(ticket: Long, error: String) {
        val message = error.ifEmpty { "ticket action failed" }
        finish(ticket, STATE_FAILED, "{\"ok\":false,\"error\":" + RawStaticDataIo.quoted(message) + "}")
    }

    private fun finish(ticket: Long, state: String, result: String?) {
        synchronized(lock) {
            // 条目可能已被淘汰或从未登记（native 段票号误入）：静默忽略。
            val entry = entries[ticket] ?: return
            if (entry.state != STATE_PENDING) return
            entry.state = state
            entry.result = result
        }
    }

    /** §7.9 形状；未命中返回 null（调用方回退 native 票据表）。 */
    fun stateJson(ticket: Long): String? {
        val result: String?
        val state: String
        val ticketId: Long
        synchronized(lock) {
            val entry = entries[ticket] ?: return null
            result = entry.result
            state = entry.state
            ticketId = entry.ticket
        }
        val sb = StringBuilder(128)
        sb.append("{\"ok\":true,\"ticket\":").append(ticketId)
            .append(",\"state\":\"").append(state).append('"')
        if (result != null) {
            // result 直接嵌入原 JSON（对象/数组），不二次转义；与 native
            // host_ticket_json 的 result_retained 语义对齐（本表不截断）。
            sb.append(",\"result\":").append(result)
            sb.append(",\"result_retained\":true")
        }
        sb.append('}')
        return sb.toString()
    }
}
