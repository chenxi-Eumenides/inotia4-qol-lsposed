package com.inotia4.qol

import android.content.Context
import android.os.SystemClock

/**
 * raw 静态数据游戏帧准备（Phase 1）。
 *
 * 由 [DynamicStaticData.onGameFrame]（native `infra::scheduler` logic-pre 点位）每帧转发
 * 驱动；启动后台线程不做任何游戏 LZMA 解码。每帧软预算 [FRAME_BUDGET_MS]，
 * LZMA 解码是原子步骤允许超出预算（game.dat 单次约 90ms）。
 *
 * 阶段：
 * - CHECK：变体 manifest 已登记全部表/文本/eventdata 时走免解码快路径直接完成
 *   （同变体重启的常态，LZMA 只发生在变体首次准备）。
 * - GAME：解码 game.dat 一次并缓存切表容器。
 * - TEXT_ZH / TEXT_EN：解码 memorytext 源并登记（各一次原子解码）。
 * - EVENT：解码 eventdata 源并登记。
 * - TABLES：逐帧切表，只写 raw blob + manifest，不解析 JSON。
 *
 * 单步失败按 [RETRY_FRAMES] 帧重试（decodedSource 另有 5s 解码冷却窗口）；
 * 单表连续失败超过 [MAX_TABLE_ATTEMPTS] 次跳过（其余表继续，该表 HTTP 返回 not ready）。
 *
 * 完成时刻向调用方返回一次 true：调用方负责使 StaticData 派生缓存失效并在帧内
 * 刷新 map names / item / quest 派生数据。
 */
internal object RawStaticDataFrames {
    private const val FRAME_BUDGET_MS = 25L
    private const val RETRY_FRAMES = 300L
    private const val MAX_TABLE_ATTEMPTS = 8

    private enum class Stage { CHECK, GAME, TEXT_ZH, TEXT_EN, EVENT, TABLES, DONE }

    @Volatile private var stage = Stage.CHECK
    private val tables = RawStaticData.TABLE_INDEX.keys.toList()
    private var tablePos = 0
    private val tableAttempts = HashMap<String, Int>()
    private var retryFrame = 0L

    /**
     * 每帧推进准备状态机（游戏主线程）。
     * @return 本帧是否刚完成全部准备（只返回一次 true）。
     */
    fun onFrame(context: Context, frame: Long): Boolean {
        if (stage == Stage.DONE) return false
        if (frame < retryFrame) return false
        val deadline = SystemClock.uptimeMillis() + FRAME_BUDGET_MS
        while (true) {
            when (stage) {
                Stage.CHECK -> {
                    if (RawStaticData.preparedFastPath(context)) {
                        stage = Stage.DONE
                        return true
                    }
                    stage = Stage.GAME
                }
                Stage.GAME -> {
                    if (!RawStaticData.prepareGameTables(context)) {
                        deferRetry(frame)
                        return false
                    }
                    stage = Stage.TEXT_ZH
                }
                Stage.TEXT_ZH -> {
                    if (RawStaticData.textBlob(context, "zh-Hans") == null) {
                        deferRetry(frame)
                        return false
                    }
                    stage = Stage.TEXT_EN
                }
                Stage.TEXT_EN -> {
                    if (RawStaticData.textBlob(context, "en") == null) {
                        deferRetry(frame)
                        return false
                    }
                    stage = Stage.EVENT
                }
                Stage.EVENT -> {
                    if (RawStaticData.eventData(context) == null) {
                        deferRetry(frame)
                        return false
                    }
                    stage = Stage.TABLES
                }
                Stage.TABLES -> {
                    while (tablePos < tables.size && SystemClock.uptimeMillis() < deadline) {
                        val name = tables[tablePos]
                        if (RawStaticData.prepareTableRaw(context, name)) {
                            tablePos++
                        } else {
                            val attempts = (tableAttempts[name] ?: 0) + 1
                            tableAttempts[name] = attempts
                            if (attempts >= MAX_TABLE_ATTEMPTS) {
                                LogFile.error(LogDomain.HTTP, "raw table prep failed, skip: $name")
                                tablePos++
                            } else {
                                deferRetry(frame)
                                return false
                            }
                        }
                    }
                    if (tablePos >= tables.size) {
                        stage = Stage.DONE
                        return true
                    }
                    return false
                }
                Stage.DONE -> return false
            }
        }
    }

    private fun deferRetry(frame: Long) {
        retryFrame = frame + RETRY_FRAMES
    }
}
