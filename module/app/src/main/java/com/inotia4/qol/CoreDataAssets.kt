package com.inotia4.qol

import android.content.Context

/**
 * 初始化 native core.data 目录（core.data 插件资产所有者）。
 *
 * raw 基线方案（docs/refactor/static-data-raw.md）起只做空导入 + 注入 raw manifest；
 * 表/文本 JSON 由 [RawStaticData] 按需生成后经 `nativeCoreDataSetAsset` 单条注入，
 * 不再做全量资产遍历导入。内置 `assets/static-fallback` 仅保留 tables/QUESTS.json
 * （派生任务富化数据，raw 无对应切表），由 [StaticData] 派生任务读取，不做启动导入。
 */
internal object CoreDataAssets {
    fun initialize(context: Context) {
        if (!RawStaticData.ensureCatalog(context)) {
            LogFile.error(LogDomain.HTTP, "core.data catalog init failed: ensureCatalog returned false")
        }
    }
}
