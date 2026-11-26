package com.inotia4.qol

import android.content.Context
import android.os.SystemClock

/**
 * 游戏帧驱动入口（native `infra::scheduler` logic-pre 点位）。
 *
 * JNI 契约：native `nativeDynamicFrameStart` 固定绑定
 * `com/inotia4/qol/StaticDataFrames#onGameFrame(J)V`（gamebridge_core_data.cpp），
 * 类名与静态签名不能改。onGameFrame 每帧驱动 [RawStaticDataFrames] 状态机（表/文本/
 * eventdata/地图解码切表 + native root materialize 激活，启动后台与 HTTP 线程不做游戏
 * LZMA 解码）；表准备里程碑帧内把 map names / item / quest 派生数据刷新排队到后续帧。
 *
 * 旧 maps 批投影 / deferred 票据 / `restoreCachedMaps` 缓存恢复已删除（Phase 2B）：
 * maps 由 HTTP 线程从已准备 raw 直接生成单图响应，native 消费方（world_teleport 等）
 * 经 static_raw root 读取，不再注入全局 `maps/tiles.json`/`maps/exits.json`。
 */
object StaticDataFrames {
    @Volatile private var appContext: Context? = null
    private val lock = Any()
    private val queue = ArrayDeque<ConsumerTask>()
    private var active: ConsumerTask? = null

    /** 挂载 context 并注册 native 帧回调；重复调用幂等（native 侧判重）。 */
    fun start(context: Context) {
        appContext = context.applicationContext ?: context
        NativeBridge.nativeDynamicFrameStart()
    }

    /** native 帧调度器回调：先驱动 raw 准备，再每帧推进至多一个派生刷新任务。 */
    @JvmStatic
    fun onGameFrame(frame: Long) {
        val app = appContext ?: return
        val progress = RawStaticDataFrames.onFrame(app, frame)
        if (progress and RawStaticDataFrames.PROGRESS_TABLES != 0) {
            // raw 表准备刚完成：派生数据必须在帧内刷新，不在后台/HTTP 线程调用；
            // StaticData.invalidate 释放早期构建的空派生缓存（map names 等）。
            StaticData.invalidate()
            synchronized(lock) {
                queue.addLast(ConsumerTask("map_names") { ModuleRuntimeBootstrap.refreshMapNames() })
                queue.addLast(ConsumerTask("item_static") { ModuleRuntimeBootstrap.refreshItemStatic() })
                queue.addLast(ConsumerTask("quest_static") { ModuleRuntimeBootstrap.refreshQuestStatic() })
            }
        }
        // 每帧至多执行一个派生刷新（item/quest 单项即数百 ms 级）：单帧串多个任务会把
        // 里程碑帧拖到数百 ms；剩余任务由后续帧继续（native 帧任务常驻，无需唤醒）。
        val task = synchronized(lock) {
            active ?: queue.removeFirstOrNull()?.also { active = it }
        } ?: return
        val started = SystemClock.uptimeMillis()
        task.run()
        val elapsed = SystemClock.uptimeMillis() - started
        if (elapsed > 30) {
            LogFile.warn(LogDomain.HTTP, "static frame task ${task.label} took ${elapsed}ms")
        }
        synchronized(lock) { active = null }
    }

    /** 派生数据刷新任务：吞掉业务异常，单次执行完成。 */
    private class ConsumerTask(
        val label: String,
        private val action: () -> Unit,
    ) {
        fun run() {
            try {
                action()
            } catch (t: Throwable) {
                LogFile.error(LogDomain.HTTP, "static consumer $label failed", t)
            }
        }
    }
}
