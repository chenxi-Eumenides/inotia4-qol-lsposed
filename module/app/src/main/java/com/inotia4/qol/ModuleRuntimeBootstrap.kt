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
        // Phase 2C：启动期只挂载 context，不做解码、不切表、不解析 JSON、不初始化任何
        // native catalog；表/文本/eventdata/地图准备与 native raw root 的
        // materialize/激活全部由游戏帧（RawStaticDataFrames，经 StaticDataFrames 驱动）
        // 完成，派生数据在表准备里程碑帧内刷新。
        RawStaticData.start(context)
        StaticDataFrames.start(context)
        // save_backup 备份列表依赖 native map names（被动状态，仅 Kotlin set 时更新，
        // 面板打开不触发拉取）。启动后台不做任何游戏 LZMA 解码：raw 准备与派生数据
        // 刷新全部在游戏帧内完成，f=0 时不依赖 LZMA 就绪。
        ModuleSaveStore.initialize(context)
        NativeBridge.nativeSaveBackupInit(
            context.applicationInfo.dataDir,
            QolPaths.root(context)?.absolutePath ?: "",
        )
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

    /** 基础表替换后刷新地图名；依赖表未准备（null）标记 degraded，跳过下发不发布部分数据。 */
    fun refreshMapNames() {
        try {
            val json = StaticData.buildMapNamesJson()
            if (json == null) {
                LogFile.warn(LogDomain.HTTP, "derived map_names degraded: MAPINFOBASE not prepared")
                return
            }
            NativeBridge.nativeSaveBackupSetMapNames(json)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "savebackup set map names failed", t)
        }
    }

    /** 基础表替换后刷新物品静态数据；依赖表未准备（null）标记 degraded，跳过下发。 */
    fun refreshItemStatic() {
        try {
            val data = StaticData.buildItemStaticData()
            if (data == null) {
                LogFile.warn(LogDomain.HTTP, "derived item_static degraded: ITEMDATABASE not prepared")
                return
            }
            NativeBridge.nativeSetItemStaticData(data)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "item facts set static data failed", t)
        }
    }

    /** 基础表替换后刷新任务静态数据；QUESTS 不可用（null）标记 degraded，跳过下发。 */
    fun refreshQuestStatic() {
        try {
            val data = StaticData.buildQuestStaticData()
            if (data == null) {
                LogFile.warn(LogDomain.HTTP, "derived quest_static degraded: QUESTS unavailable")
                return
            }
            NativeBridge.nativeSetQuestStaticData(data)
        } catch (t: Throwable) {
            LogFile.error(LogDomain.HTTP, "quest set static data failed", t)
        }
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
