package com.inotia4.qol

import android.content.Context
import java.util.concurrent.Executors

/**
 * 游戏帧驱动入口（native `infra::scheduler` logic-pre 点位）。
 *
 * JNI 契约：native `nativeDynamicFrameStart` 固定绑定
 * `com/inotia4/qol/StaticDataFrames#onGameFrame(J)V`（gamebridge_core_data.cpp），
 * 类名与静态签名不能改。onGameFrame 每帧只驱动 [RawStaticDataFrames] 状态机（表/
 * 文本/eventdata/地图解码切表 + native root materialize 激活；启动后台与 HTTP 线程
 * 不做游戏 LZMA 解码）。
 *
 * 表准备里程碑触发的派生刷新（map names / item static / quest static）不占游戏帧：
 * 构建总量数百 ms 级（item_static 单帧实测曾达 676ms），移到后台单线程串行执行。
 * 线程安全依据：StaticData 读路径无游戏状态依赖（raw manifest/blob 有锁）；三个
 * native 注入入口各自有锁或 atomic（save_backup g_map_names atomic_store、
 * item_port g_item_text_mutex、quest_port g_quest_fragment_mutex）。
 *
 * 旧 maps 批投影 / deferred 票据 / `restoreCachedMaps` 缓存恢复已删除（Phase 2B）：
 * maps 由 HTTP 线程从已准备 raw 直接生成单图响应，native 消费方（world_teleport 等）
 * 经 static_raw root 读取，不再注入全局 `maps/tiles.json`/`maps/exits.json`。
 */
object StaticDataFrames {
    @Volatile private var appContext: Context? = null
    private var derivedQueuedLogged = false

    /** 派生刷新专用单线程：任务串行，避免三任务并发争抢表 JSON 构建。 */
    private val derivedExecutor = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "qol-static-derived").apply { isDaemon = true }
    }

    /** 挂载 context 并注册 native 帧回调；重复调用幂等（native 侧判重）。 */
    fun start(context: Context) {
        appContext = context.applicationContext ?: context
        // 注册失败时 native FindClass 已清异常且不打日志：这里补一条失败记录，
        // 否则帧驱动整体不跑（无 raw 准备、无 native root 激活）且无任何日志线索。
        if (!NativeBridge.nativeDynamicFrameStart()) {
            LogFile.error(LogDomain.HTTP, "static frame driver registration failed")
        }
    }

    /** native 帧调度器回调：只推进 raw 准备状态机；派生刷新全部在后台线程。 */
    @JvmStatic
    fun onGameFrame(frame: Long) {
        val app = appContext ?: return
        try {
            runFrame(app, frame)
        } catch (t: Throwable) {
            // native trampoline 会清掉 JNI 异常；不在这里记录会导致帧驱动静默停摆。
            LogFile.error(LogDomain.HTTP, "static frame task failed frame=$frame", t)
        }
    }

    private fun runFrame(app: android.content.Context, frame: Long) {
        val progress = RawStaticDataFrames.onFrame(app, frame)
        if (progress and RawStaticDataFrames.PROGRESS_TABLES != 0) {
            if (!derivedQueuedLogged) {
                derivedQueuedLogged = true
                LogFile.info(LogDomain.HTTP, "static tables prepared, derived refresh queued")
            }
            derivedExecutor.execute {
                // StaticData.invalidate 释放早期构建的空派生缓存（map names 等）；
                // 清缓存与构建在同一任务内串行，不与后续刷新交错。
                StaticData.invalidate()
                runDerived("map_names") { ModuleRuntimeBootstrap.refreshMapNames() }
                runDerived("item_static") { ModuleRuntimeBootstrap.refreshItemStatic() }
                runDerived("quest_static") { ModuleRuntimeBootstrap.refreshQuestStatic() }
            }
        }
    }

    private fun runDerived(label: String, action: () -> Unit) {
        val started = System.currentTimeMillis()
        try {
            action()
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "static derived $label failed", t)
            return
        }
        val elapsed = System.currentTimeMillis() - started
        LogFile.info(LogDomain.HTTP, "static derived $label done in ${elapsed}ms")
    }
}
