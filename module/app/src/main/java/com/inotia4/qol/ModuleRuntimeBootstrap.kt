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
        try {
            val dynamic = DynamicStaticData.ensureBase(context)
            LogFile.info(LogDomain.HTTP, "dynamic static-data tables/text ready=$dynamic")
            if (!dynamic) DynamicStaticData.scheduleStartupRetry(context)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "dynamic static-data tables/text failed", t)
            DynamicStaticData.scheduleStartupRetry(context)
        }
        try {
            CoreDataAssets.load(context)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "core.data static asset ingress failed", t)
        }
        DynamicStaticData.scheduleLazy(context)
        ModuleSaveStore.initialize(context)
        NativeBridge.nativeSaveBackupInit(
            context.applicationInfo.dataDir,
            QolPaths.root(context)?.absolutePath ?: "",
        )
        refreshStaticConsumers(context)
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
        com.inotia4.qol.service.ApiServices.config.applyTiles()
    }

    /** 动态 tables/text 替换后重跑所有由 StaticData 投影到 native 的消费方。 */
    fun refreshStaticConsumers(context: Context) {
        StaticData.invalidate()
        try {
            NativeBridge.nativeSaveBackupSetMapNames(StaticData.buildMapNamesJson())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "savebackup set map names failed", t)
        }
        try {
            NativeBridge.nativeSetWorldMapExits(StaticData.buildMapExitsJson())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "world facts set map exits failed", t)
        }
        try {
            NativeBridge.nativeSetItemStaticData(StaticData.buildItemStaticData())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "item facts set static data failed", t)
        }
        try {
            NativeBridge.nativeSetQuestStaticData(StaticData.buildQuestStaticData())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "quest set static data failed", t)
        }
    }

    /** 动态 maps 替换后刷新地图名/出口与 core.data 瓦片。 */
    fun refreshMapConsumers(context: Context) {
        StaticData.invalidate()
        try {
            NativeBridge.nativeSaveBackupSetMapNames(StaticData.buildMapNamesJson())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "savebackup set map names failed", t)
        }
        try {
            NativeBridge.nativeSetWorldMapExits(StaticData.buildMapExitsJson())
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "world facts set map exits failed", t)
        }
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
