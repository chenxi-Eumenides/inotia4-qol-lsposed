package com.inotia4.qol

import android.content.Context
import android.os.Build
import com.inotia4.qol.store.ModuleSaveStore

/** Module-owned startup work that remains active independently of the API listener. */
object ModuleRuntimeBootstrap {
    @Volatile
    private var initialized = false

    @Volatile
    private var assetsInjected = false

    @Synchronized
    fun initialize(context: Context, moduleApkPath: String?) {
        if (initialized) return
        initialized = true

        StaticData.attach(context)
        injectModuleAssets(context, moduleApkPath)
        // raw 基线方案：启动期只挂载帧驱动 context 与 native catalog（manifest 注入），
        // 不解析任何表/文本/地图；单表/文本由 RawStaticData 按需直接生成。
        RawStaticData.start(context)
        DynamicStaticData.start(context)
        try {
            CoreDataAssets.initialize(context)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "core.data catalog init failed", t)
        }
        // 缓存 maps 且变体标记一致时，进程重启后恢复 native 资产（不解析）；否则留给
        // 首次 HTTP 请求按需生成。native world_teleport 等消费方不经过 DataController。
        try {
            DynamicStaticData.restoreCachedMaps(context)
        } catch (t: Throwable) {
            LogFile.warn(LogDomain.HTTP, "dynamic cached maps restore failed")
        }
        ModuleSaveStore.initialize(context)
        NativeBridge.nativeSaveBackupInit(
            context.applicationInfo.dataDir,
            QolPaths.root(context)?.absolutePath ?: "",
        )
        // save_backup 备份列表依赖 native map names（被动状态，仅 Kotlin set 时更新，
        // 面板打开不触发拉取）；启动期只生成 MAPINFOBASE 一张表并刷新，不恢复全量热表。
        // MAPINFOBASE 生成失败（解码冷却）时 refreshMapNames 经 StaticData 回退内置资产。
        try {
            RawStaticData.tableJson(context, "MAPINFOBASE")
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "startup MAPINFOBASE generation failed", t)
        }
        refreshMapNames()
        try {
            val gameVersionName = try {
                context.packageManager.getPackageInfo(TargetPackages.current(), 0).versionName ?: ""
            } catch (t: Throwable) {
                LogFile.error(LogDomain.HTTP, "game version read failed", t)
                ""
            }
            NativeBridge.nativeSetSystemIdentity(
                BuildConfig.VERSION_NAME,
                TargetPackages.current(),
                gameVersionName,
                Build.VERSION.RELEASE ?: "",
                Build.VERSION.SDK_INT,
            )
            // 崩溃取证：先锁定落盘目录，再下发身份与配置摘要（内部含单行 runtime env INFO）。
            JavaCrashReporter.attachRoot(context)
            RuntimeEnvironment.initialize(context, gameVersionName)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "system_facts set identity failed", t)
        }
        try {
            val result = NativeBridge.nativeSaveBackupUiInject()
            LogFile.info(LogDomain.HTTP, "savebackup ui inject: $result")
            val selfCheck = NativeBridge.nativeSaveBackupUiSelfCheck()
            LogFile.info(LogDomain.HTTP, "savebackup self check: $selfCheck")
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "savebackup ui init failed", t)
        }
        ExtensionBagUiBridge.initialize(context)
    }

    /** 基础表替换后刷新地图名。 */
    fun refreshMapNames() {
        try {
            NativeBridge.nativeSaveBackupSetMapNames(StaticData.buildMapNamesJson())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "savebackup set map names failed", t)
        }
    }

    /** 基础表替换后刷新世界地图出口。 */
    fun refreshWorldMapExits() {
        try {
            NativeBridge.nativeSetWorldMapExits(StaticData.buildMapExitsJson())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "world facts set map exits failed", t)
        }
    }

    /** 基础表替换后刷新物品静态数据。 */
    fun refreshItemStatic() {
        try {
            NativeBridge.nativeSetItemStaticData(StaticData.buildItemStaticData())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "item facts set static data failed", t)
        }
    }

    /** 基础表替换后刷新任务静态数据。 */
    fun refreshQuestStatic() {
        try {
            NativeBridge.nativeSetQuestStaticData(StaticData.buildQuestStaticData())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "quest set static data failed", t)
        }
    }

    /** maps 替换后刷新 core.data 瓦片及地图消费方。 */
    fun refreshTiles() {
        com.inotia4.qol.service.ApiServices.config.applyTiles()
    }

    /** AndServer scans module APK assets even when its listener is enabled later. */
    @Synchronized
    fun injectModuleAssets(context: Context, moduleApkPath: String?) {
        if (assetsInjected) return
        if (moduleApkPath == null) {
            assetsInjected = true
            return
        }
        try {
            val addAssetPath = android.content.res.AssetManager::class.java
                .getMethod("addAssetPath", String::class.java)
            addAssetPath.invoke(context.assets, moduleApkPath)
            assetsInjected = true
            LogFile.info(LogDomain.HTTP, "module assets added: $moduleApkPath")
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "addAssetPath failed", t)
        }
    }
}
