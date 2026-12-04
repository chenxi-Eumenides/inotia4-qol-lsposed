# 开发环境与工具链

> 日期：2026-08-05 ｜ 主机：Manjaro Linux x86_64，内核 6.1.174
> 本文档承接 README「快速了解」之外的详细环境信息：依赖清单、SDK/NDK 路径、Python 环境、关键命令、环境验证记录。

## 1. 依赖清单总览（2026-08-05 全部就绪）

> 下表为开发机既有系统级安装（yay 方式）。按「目录规范与环境隔离」，核心要求是**工具输出的文件必须落在项目文件夹内**。
> **SDK 路径：`/opt/android-sdk/`（platforms/android-34 + build-tools/37.0.0 + platform-tools）**

### A. 基础运行环境 ✅

| 程序 | 用途 | 版本 |
|---|---|---|
| OpenJDK 17 | 全部 Java 工具依赖（已切换为默认） | 17.0.19 |

### B. 静态分析链 ✅

| 程序 | 用途 | 版本 |
|---|---|---|
| apktool | 解码 APK / 提取静态数据 | 3.0.3 |
| jadx | 反编译定位 hook 点 | 1.5.6 |
| apksigner / zipalign / aapt2 / d8 | 签名/对齐/资源编译/dex 转换 | build-tools 37.0.0 |
| uber-apk-signer | 一键签名+对齐+验证 | 1.3.0 |

> 静态分析工具与已就绪产物配套使用：`apktool`（`/usr/bin/apktool`）、`jadx`（`/usr/bin/jadx`）、NDK `llvm-objdump`（`tools/ndk/android-ndk-r26d/toolchains/llvm/prebuilt/linux-x86_64/bin/`）。
> `apk/` 下已有可直接读取的分析结果：`decoded/`（apktool 解码：smali/res/assets/lib）、`decompiled/`（jadx：sources/resources）、`static-data/`（解析后的 JSON）。
> 符号与 VMA 以 `module/app/src/main/cpp/game/symbols/game_symbols.h` + `symbol_registry.h` 为准。

### C. 模块开发链 ✅（全部就绪）

| 程序 | 用途 | 状态 |
|---|---|---|
| Gradle | 命令行构建模块 APK | ✅ **8.11.1（唯一版本，v0.4.30 固定）**：完整发行版缓存于项目隐藏目录 `.gradle/wrapper/dists/`，统一通过 `scripts/build-debug.sh` / `scripts/build-release.sh` 自动发现和调用；不要求 `tools/` 保存 zip。⚠️ 系统 Gradle 版本不作为本项目构建入口 |
| Android SDK platform | 提供 android.jar（`/opt/android-sdk/platforms/android-34/`） | ✅ android-34 |
| Android SDK build-tools | 编译/打包 Android 模块 | ✅ 37.0.0 |
| **Android NDK** | 编译 native 数据访问层 | ✅ **r26d（26.3.11579264）**，**项目内 `tools/ndk/`**（瘦身至 2.0G，仅 ARM ABI） |
| libxposed API（compileOnly） | LSPosed 现代 Xposed API（`io.github.libxposed:api:101.0.1`） | 📦 Gradle 依赖（项目内） |
| AndServer 库 | 进程内 HTTP 服务 | 📦 Gradle 依赖（项目内） |
| **LSPatch（默认集成工具）** | 集成免 root 版 APK | ✅ `tools/lspatch/lspatch-v1.2-487-release.jar`（v1.2-487）；NPatch 旧版仅作回退，可 `--lspatch-jar` 指定 |
| **AOSP testkey（默认签名密钥）** | `scripts/patch-apk.sh` 默认签名证书 | ✅ `scripts/keys/aosp-testkey.bks`（AOSP 公开 testkey，CN=Android / android@android.com，SHA-256 `a40da80a…`），已入库 |

### D. 部署与验证链 ✅

| 程序 | 用途 | 状态 |
|---|---|---|
| LSPosed 框架 | 模块运行框架（手机端） | ✅ 用户已有 |
| adb | 装 APK/抓日志/端口转发 | ✅ 1.0.41（android-tools 36.0.1） |
| python-frida（系统级） | 快速原型验证 hook 点 | ✅ 17.7.2（系统 pacman 安装，CLI 未装） |
| **项目 venv（uv 管理）** | 项目内 Python 依赖（frida 17.16.4 + frida-tools 14.10.4） | ✅ `.venv/`，见下文「Python 环境」 |

### E. 关于 MCP 工具套件

- MCP 套件（如 zinja-coder 系列）是**操作接口层**，非工具本身，底层程序仍需自行安装
- 本方案核心工作（模块开发、LSPosed 部署）在 MCP 套件覆盖范围之外
- **结论：无需安装 MCP 工具套件**，仅需 jadx CLI 做静态分析

## 2. Python 环境（uv 管理）

- 项目级 venv：`.venv/`（uv 创建，Python 3.13.11）
- 依赖清单：`pyproject.toml` + 锁定文件 `uv.lock`
- 已装依赖：**frida 17.16.4 + frida-tools 14.10.4**（含 CLI：frida-ps/frida-trace 等）
- 用法：`uv run <命令>`（如 `uv run frida-ps -U`、`uv run python script.py`）
- 版本约束：frida 库版本须与目标设备上的 **frida-server 版本匹配**（当前 17.16.4，后续部署设备时确认）
- 说明：系统级 pacman 的 python-frida 17.7.2 保留但**不用于本项目**；项目一律用 `.venv/`
- 镜像：pyproject.toml 已配置阿里云 PyPI 镜像（`mirrors.aliyun.com`）

## 3. 关键命令

### 3.1 真机开发循环（命令速查）

> 本节仅列核心命令速查。

```bash
# ① 构建模块（workdir：项目根目录；脚本自动发现隐藏目录 .gradle/ 中的 Gradle 8.11.1）
# 禁止直接执行 ./gradlew、系统 gradle 或手写缓存路径。
scripts/build-debug.sh
# 无参数时默认追加 --offline（仅用项目缓存）；传递额外 Gradle 参数时脚本不再自动追加 --offline：
scripts/build-debug.sh --offline
# 正式版构建：zipalign 后用默认 debug 签名签名，产物 output/inotia4_qol_lsposed_release_v<version>.apk
scripts/build-release.sh
# Debug 产物 → output/inotia4_qol_lsposed_debug_<YYMMDDHHMM>_<sha256前12位>.apk；脚本只保留最新 3 份模块 Debug APK（不清理集成包）
# Release 产物 → output/inotia4_qol_lsposed_release_v<version>.apk（与 debug 同证书，可直接覆盖安装）；版本号来自 build.gradle.kts，脚本只保留最新 2 份模块 Release APK（不清理集成包）
# 如需强制离线，可追加 Gradle 参数：scripts/build-release.sh --offline
# 命名格式固定：inotia4_qol_lsposed_release_vX.Y.Z.apk（如 v0.7.8）
# 多目标包名：逗号分隔，写入 LSPosed scope.list（推荐作用域）。运行时不再按该列表过滤，
# 改包名的变体可在 LSPosed Manager 直接勾选实际包名，无需重新构建模块。
scripts/build-release.sh -PtargetPackages=com.com2us.inotia4.normal.freefull.google.global.android.common,com.com2us.inotia4.qol.patched

# ⑥ 按需生成集成版（本模块 APK → apk/game-apk/ 下各游戏 APK 的集成包）
# 默认使用 LSPatch v1.2（tools/lspatch/lspatch-v1.2-487-release.jar，JAR 自带 BouncyCastle，脚本自动注册 BKS provider）。
# 用法：scripts/patch-apk.sh [选项] <模块 APK>
# 脚本遍历 apk/game-apk/ 下的每个 .apk（不含 history/ 子目录），逐个生成
# output/Inotia4_<变体>_<游戏版本>_<debug|release>[_<模块版本>]_<lspatch|npatch>.apk；
# 变体固定映射：Original / Overhaul / Monster / C18Q / C18 / C18L / Fantasy；游戏版本取源 APK 文件名尾部 v<...>
#（文件名中的逗号规范成点，如 v1,3 -> v1.3）。
# <模块版本> 仅 release 模块 APK 追加，取自 ..._release_vX.Y.Z.apk 文件名；debug 包不追加。
scripts/patch-apk.sh <模块.apk>
# 生成前删除 output/ 下当前集成工具的旧产物（Inotia4_*_<lspatch|npatch>.apk）再重新生成，不做按版本比对；
# --only <子串> 只处理文件名包含该子串的游戏 APK，且只删除这些目标对应的旧集成包，未选中变体的集成包保留；
# 模块包（小写 inotia4_qol_lsposed_* 前缀）与非 APK 文件不匹配该 glob，原样保留。
# 默认用 AOSP 公开 testkey（scripts/keys/aosp-testkey.bks，已入库）签名输出：
#   - 改版（盗版大修 / monster / 幻想）本就由该 testkey 签名，集成版与其证书身份一致，可覆盖安装；
#   - 原版由 Com2us 私钥签名（私钥不可得），集成版签名身份仍与原版不同，需先卸载原版。
# 指定其它集成 JAR（JAR 文件名含 npatch 即按 NPatch 输出 _npatch）：
scripts/patch-apk.sh --lspatch-jar /path/to/lspatch-v1.2-release.jar <模块.apk>
# 第二个位置参数（新包名）不支持：LSPatch 保留游戏原包名，传入会报错退出。
# signature bypass 按需显式设置；不要未经验证启用 level 3。
scripts/patch-apk.sh --sigbypasslv 2 <模块.apk>
# 只生成某个变体（按文件名子串匹配，且不影响其它变体已生成的集成包）：
scripts/patch-apk.sh --only C18Q <模块.apk>

# ② 部署（覆盖安装，LSPosed 启用状态按包名保留）
# 默认操作单台真机（<设备IP>）；多设备时用 -s <序列号> 区分。
# 只安装 output/ 下由构建脚本产出的最新 Debug APK（build-debug.sh 已复制至此，并只保留最新 3 份）。
# 不直接安装 Gradle 中间产物 module/app/build/outputs/apk/debug/app-debug.apk（该路径仅脚本内部使用）。
apk=$(ls -t output/inotia4_qol_lsposed_debug_*.apk | head -n1)
adb -s <设备序列号> install -r "$apk"

# ③ 重启游戏（让 Xposed 重新注入，模块更新生效的必需步骤）
# 按包名 force-stop 即可，**无需 pid**；monkey 启动与桌面点击等价
# 游戏启动约 15-18 秒到主菜单（state=4）；重启后首屏若为通知栏（NotificationShade）先 input keyevent 4 关闭
adb -s <设备序列号> shell am force-stop com.com2us.inotia4.normal.freefull.google.global.android.common
adb -s <设备序列号> shell monkey -p com.com2us.inotia4.normal.freefull.google.global.android.common -c android.intent.category.LAUNCHER 1

# ③a 真机启动弹窗前置（2026-08-27 实测必需；仅此一步使用触摸脚本）
# 脚本通过 ANDROID_SERIAL 固定目标真机，坐标不适用于其他设备。
ANDROID_SERIAL=<设备序列号> uv run python scripts/device/touch_automation.py --inject input click <启动弹窗坐标> 1.0

# ④ 等待 API 就绪（8088 端口；curl 轮询比 /proc/net/tcp 可靠）
# API 可达（能返回 JSON）即代表模块已注入、游戏启动完成；`/api/ui/state` 返回的 `name/type` 可用于判断当前状态
until curl -s -m 2 http://<设备IP>:8088/api/health | grep -q '"ok"'; do sleep 2; done

# ⑤ 进入游戏世界（推荐：API enter_slot；触摸方案已弃用）
curl -s -X POST http://<设备IP>:8088/api/system/enter_slot -H "Content-Type: application/json" -d '{"slot":0}'
# 验证：name=world 且 type=3 即进入世界
curl -s http://<设备IP>:8088/api/ui/state
```

> `targetPackages` 默认只有原版游戏包名，仅用于生成 LSPosed 推荐作用域 `META-INF/xposed/scope.list`。
> 模块运行时不按该列表过滤：`module.prop` 明确 `staticScope=false`，用户可在 LSPosed Manager 勾选任意
> 改包名后的应用；模块用游戏框架类（`CResource`、`WrapperUserDefined`）和 `MainActivity` 类探测宿主，
> 通过后以框架上报的实际包名作为存储路径和 PackageManager 查询依据。改包名通常只改 applicationId，
> Java 类和资源表 namespace 保持原样，因此无需重新构建模块。需要预勾选更多包时仍可用
> `-PtargetPackages=pkg.one,pkg.two` 覆盖；包名必须是合法 Android applicationId。`patch-apk.sh` 仍不支持修改
> 输出 applicationId。该游戏的资源表保留原资源 namespace，模块已兼容 `CResource.R()` 和
> `Resources.getIdentifier()`。

> 当前默认 Release 配置已同时包含原包和 `com.com2us.inotia4.qol.patched`；不传 `-PtargetPackages`
> 也能覆盖这两个包，并可在 Manager 里手动添加其他改包名版本。`patch-apk.sh` 不会自动重建模块。

> **默认签名密钥**：`scripts/patch-apk.sh` 用 `scripts/keys/aosp-testkey.bks`（AOSP 公开 testkey）签名，
> 证书 SHA-256 为 `a40da80a59d170caa950cf15c18c454d47a39b26989d8b640ecd745ba71bf5dc`。脚本调用 LSPatch 前
> 会用 JAR 内置 BouncyCastle 把该 BKS 转成 PKCS12，因此文件必须保持 BKS 格式。该密钥为公开测试密钥、非机密，已入库。
> 如需重建（例如更换上游 testkey）：
> ```bash
> # 1) 取得 AOSP testkey（公开）
> curl -fsSL -o testkey.pk8   https://raw.githubusercontent.com/aosp-mirror/platform_build/main/target/product/security/testkey.pk8
> curl -fsSL -o testkey.x509.pem https://raw.githubusercontent.com/aosp-mirror/platform_build/main/target/product/security/testkey.x509.pem
> # 2) pk8 -> PKCS12 -> BKS（BKS 需要 JAR 内自带的 BouncyCastle）
> openssl pkcs8 -inform DER -in testkey.pk8 -nocrypt -out testkey.pem
> openssl pkcs12 -export -inkey testkey.pem -in testkey.x509.pem -name testkey -out testkey.p12 -passout pass:123456
> keytool -importkeystore -noprompt -srckeystore testkey.p12 -srcstoretype PKCS12 -srcstorepass 123456 -srcalias testkey -srckeypass 123456 \
>   -destkeystore scripts/keys/aosp-testkey.bks -deststoretype BKS -deststorepass 123456 -destalias testkey -destkeypass 123456 \
>   -providerclass org.bouncycastle.jce.provider.BouncyCastleProvider -providerpath tools/lspatch/lspatch-v1.2-487-release.jar
> # 3) 校验指纹应为 A4:0D:A8:0A:...
> keytool -list -v -keystore scripts/keys/aosp-testkey.bks -storetype BKS -storepass 123456 -alias testkey \
>   -providerclass org.bouncycastle.jce.provider.BouncyCastleProvider -providerpath tools/lspatch/lspatch-v1.2-487-release.jar
> ```

### 3.2 Release 流程（仅用户明确要求时执行）

> 日常开发与验证只允许 `scripts/build-debug.sh`，且提交不得变更版本号。只有用户明确要求
> release 时才执行本节流程。

1. **变更版本号**：`module/app/build.gradle.kts` 的 `versionName` `+0.0.1`（`versionCode` 同步 +1）；
   仅用户明确才升小版本 `0.1.0`。
2. **构建模块 Release APK**：`scripts/build-release.sh`，产物
   `output/inotia4_qol_lsposed_release_v<version>.apk`。脚本对 Gradle 未签名的 release 产物执行
   zipalign + apksigner 签名，密钥为 AGP 默认 debug keystore（`~/.android/debug.keystore`，
   `CN=Android Debug`），与 debug 包同证书，debug/release 可直接覆盖安装。
3. **生成各游戏 APK 的集成版**：把游戏 APK 放入 `apk/game-apk/`（每个变体一个），执行
   `scripts/patch-apk.sh <release 模块.apk>`（不传新包名，保留游戏原包名）；脚本遍历 `apk/game-apk/*.apk`，
   直接按发布名输出到 `output/`（模块通道与版本由脚本从 release 模块 APK 文件名提取，
   版本带 `v` 前缀，如 `v0.7.14`；**版本号位于通道段之后**，无需再手动改名）：
   - 原版：`Inotia4_Original_<游戏版本>_release_v<模块版本>_lspatch.apk`
   - 大修版：`Inotia4_Overhaul_<游戏版本>_release_v<模块版本>_lspatch.apk`
   - monster 版：`Inotia4_Monster_<游戏版本>_release_v<模块版本>_lspatch.apk`
   - C18 / C18L / C18Q 版：`Inotia4_C18Q_<游戏版本>_release_v<模块版本>_lspatch.apk`（变体名与游戏版本均取自源 APK 文件名）
   - 幻想版：`Inotia4_Fantasy_<游戏版本>_release_v<模块版本>_lspatch.apk`
   - 示例（模块 `v0.7.14`）：`Inotia4_Original_v1.3.2_release_v0.7.14_lspatch.apk`、
     `Inotia4_Overhaul_v0810_release_v0.7.14_lspatch.apk`、`Inotia4_Monster_v29_release_v0.7.14_lspatch.apk`
4. **生成 release 说明文本并交用户确认**：整理覆盖「上一个版本 → 当前版本」的全部改动（新增 / 优化 /
   修复 / 发布文件 / 致谢）作为 release notes，先提交给用户确认；**确认后才执行后续推送与发布**，
   未确认不得 `git push` 或创建 Release。
5. **推送 GitHub**：`git push github`。
6. **发布 Release**：`gh release create v<version> <模块 APK + 各集成 APK> --title v<version> --notes-file <说明>`。
7. **附件命名（强制）**：GitHub CLI 上传的附件名必须全 ASCII、不得含中文；附件命名固定为：
   - 模块：`inotia4_qol_lsposed_release_v<模块版本>.apk`
   - 集成：`Inotia4_<变体>_<游戏版本>_release_v<模块版本>_<lspatch|npatch>.apk`
   版本号均位于 `lspatch`/`npatch`/`release` 之后，且与 release 模块 APK 的版本一致；先核对上一次
   发布（`gh release view <上一个 tag> --json assets`）的命名再上传。
> 历史说明：约 92MB 的独立包名 APK 体积与 NPatch 的改包名流程相关；该流程已停用，不适用于当前 LSPatch 集成输出。
>
> LSPatch 集成模式会把模块嵌入目标 APK，生成的 APK 不需要 LSPosed 或 LSPatch Manager 常驻；更换模块必须重新 patch。脚本输出固定写入 `output/`，并在完成后打印每个产物的 SHA-256 和成功/失败汇总。
>
> 集成工具默认为上游 JingMatrix/LSPatch **v1.2-487**，JAR 为 `tools/lspatch/lspatch-v1.2-487-release.jar`。LSPatch
> v1.0 起运行时基于 Vector 并使用 modern libxposed API 102；本项目模块按 API 101 编译，集成 APK 仍需验证模块加载、native 库加载和 API 服务启动。
>
> 下载地址：[LSPatch v1.2 Release](https://github.com/JingMatrix/LSPatch/releases/tag/v1.2)。项目当前目标游戏为 ARM-only，集成 APK 仍需在 ARM64 真机验证。

> **游戏重启与进程定位**：`am force-stop <包名>` 按包名杀进程，**不需要 pid**（pid 每次重启都变，不必查询）。
> frida attach 也用**进程显示名**（`adb shell ps | grep 包名` 的 NAME 列，如 "Inotia4"），不用 pid。
> 仅当需要 pid 时：`adb shell pidof com.com2us.inotia4.normal.freefull.google.global.android.common`。

### 3.3 卡死取证（游戏无响应/疑似死锁）

> 适用症状：画面冻结、输入无响应但进程仍存活（ANR 或原生死锁）；进程已崩溃见
> §3.3.1。扩展背包自死锁（持 `g_virtual_bag_mtx` 期间原版回调重入
> 取锁，见 `rulebook.md` R-44）是本节的典型案例。

1. 确认进程存活并取 pid：

   ```bash
   adb -s <设备序列号> shell pidof com.com2us.inotia4.normal.freefull.google.global.android.common
   ```

   无输出即进程已死，转 tombstone 采集，不走本节后续步骤。

2. 抓全部线程原生栈（真机已 root；输出追加到任务工作目录）：

   ```bash
   adb -s <设备序列号> shell su -c 'debuggerd -b <pid>' > <任务目录>/backtrace.txt
   ```

3. 定位等待线程：在 `backtrace.txt` 中搜 `std::mutex::lock`、`__pthread_mutex_lock`、
   `futex`；其上层 `libgamebridge.so` 帧即当前取锁点。
   - **同线程自死锁特征**：同一线程栈内同时出现「持锁路径帧」（如
     `remove_item_direct_unlocked`、扩展事务帧）与「重入取锁帧」
     （`std::mutex::lock` ← 库存 Hook wrapper，如 `get_item_count_wrapper`）。
   - **跨线程锁序问题特征**：两个线程各自停在 `futex` 等待，且各持有另一线程需要的锁。
4. 配套 logcat 采集（同一时间窗，用于对齐模块日志锚）：

   ```bash
   adb -s <设备序列号> logcat -d -v time > <任务目录>/logcat.txt
   ```

   结合 `extension_bag` domain 日志锚（`txn committed ...`、`release_cleanup ...` 等，格式见 `docs/reference/logging.md`）判断停滞点；
   取证后恢复：`adb shell am force-stop <包名>` 并按 §3.1 ③ 重启。
5. 结论回填对应验收卡的日志锚，不得只写「已卡死」而无线程栈证据。

#### 3.3.1 崩溃取证（进程已死）

native 崩溃（`SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE`）时模块自动写
`/sdcard/Android/data/<包名>/files/qol/qol-crash.log`；Java 层未捕获异常写同目录
`java-crash.log`。**格式权威见 `docs/reference/logging.md`**，本节只列取证命令与现场结构。

`qol-crash.log` 分段顺序是符号化脚本契约：header（crash_at / pid/tid/frame / `signal=` /
`ident.*` 设备身份与 config 指纹 / 全部寄存器 / `btN` FP 链回溯行）→ `--- maps ---` →
`--- log tail ---`（qol.log 尾部 4 KB）。`ident.*` 在 `signal=` 之后、寄存器之前，`btN` 在
寄存器之后、maps 之前，均为段内 `key=value` 扩展行；四段顺序不变，
`symbolize_crash.py` 对该扩展零改动，`btN` 与寄存器同路径解析。

```bash
adb -s <设备序列号> pull /sdcard/Android/data/com.com2us.inotia4.normal.freefull.google.global.android.common/files/qol/qol-crash.log <任务目录>/
uv run python scripts/analysis/symbolize_crash.py <任务目录>/qol-crash.log --obj-dir module/app/build
```

`pc`/`lr`/`btN` 落在 `libgamebridge.so` 时输出 `模块+偏移` 与函数名；基址由 maps 反推
（同文件所有映射 `start-offset` 最小值），换包重装后仍能解析。日志尾段与 `qol.log` 同一时间线，
可直接对齐 domain 日志锚。

会话取证件（上一份现场）保存在同目录，`.prev` 后缀：

```bash
adb -s <设备序列号> shell ls -la /sdcard/Android/data/com.com2us.inotia4.normal.freefull.google.global.android.common/files/qol/
```

保留策略：`qol.log.prev`（上一会话主日志）、`qol.log.prev.1`（其轮转件）、
`qol-crash.log.prev`（上一进程的崩溃现场）、`java-crash.log.prev`（上一次 Java 崩溃现场）。
崩溃类文件每次进程启动先 rename 为 `.prev` 再重建，**各只保留一份**，再崩即被覆盖；
需要长期留证的现场必须在下一次重启游戏前 pull 下来。

`java-crash.log` 是 Java 层未捕获异常的独立取证文件（完整栈不进 qol.log，error 行会压缩栈），
四块顺序：header 行（ts/pid/proc/thread/module/config 指纹）→ identity（`ident.*` 多行）→
`--- throwable ---`（含 cause 链完整栈）→ `--- threads ---`（全线程转储，`=== <线程名> ... ===` 分节）。
上限：总 256 KiB（超限追加 `...(truncated threads=N)`）、128 线程、每线程 64 帧。

边界：qol-crash.log 只覆盖**崩溃线程**（FP 链回溯最多 64 帧），不展开全线程原生栈（那需要独立的
ptrace 型 dumper）；ANR 不在崩溃文件范围，按 §3.3 取 `debuggerd -b`；`SIGABRT` 不接管，
ART 的 `FATAL EXCEPTION` 看 `java-crash.log` 与 logcat。

### 3.4 脚本速查（Python 脚本均须 `uv run`）

> 构建入口只有 `scripts/build-debug.sh` 与 `scripts/build-release.sh`；`scripts/data/vendor/` 为底层解析库，不是入口。
> 非脚本类检查一并列在本节末尾。

#### 3.4.1 构建与交付

| 脚本 | 用途（含用法） | 运行时机 |
|---|---|---|
| `scripts/build-debug.sh` | Debug 构建并复制为 `output/inotia4_qol_lsposed_debug_<YYMMDDHHMM>_<sha前12>.apk`，只保留最新 3 份模块 Debug APK（不清理集成包）；无参默认 `--offline` | 日常开发与验证；改 Kotlin/Native/构建配置后 |
| `scripts/build-release.sh` | Release 构建：zipalign 后用默认 debug 签名（`~/.android/debug.keystore`，`CN=Android Debug`，与 debug 包同证书）签名，产物 `output/inotia4_qol_lsposed_release_v<版本>.apk`，只保留最新 2 份模块 Release APK（不清理集成包）；签名关闭 v4（`--v4-signing-enabled false`，不产出 `.idsig`）；版本号取自 `build.gradle.kts` | 仅用户明确要求 release 时（§3.2） |
| `scripts/patch-apk.sh` | 遍历 `apk/game-apk/*.apk` 逐个生成 LSPatch 集成包到 `output/`（`Inotia4_<变体>_<游戏版本>_<通道>[_<模块版本>]_<lspatch|npatch>.apk`） | release 流程第 3 步；更换模块后重出集成包 |

#### 3.4.2 检查与验证

> 全量明细统一使用 `--all`：适用于 `check_symbols.py`、`check_http_routes.py`、`smoke_all.py`，以及 `check_arch.py` 转发给各子检查。`check_arch.py` 保留 `-v`/`--verbose` 作为 `--all` 的兼容别名。`smoke_all.py` 默认隐藏 PASS 明细，但仍显示 warn/fail；`check_log_policy.py` 的 findings 默认可见。

构建前静态预检统一运行 `uv run python scripts/maintenance/check_arch.py`。默认顺序为：先运行 `build_game_variant_table`，再运行 `check_layers`、`check_offsets`、`check_jni`、`check_resources`、`check_symbols`、`check_http_routes`、`check_log_policy`；任一步失败会计入最终非零退出码，但不阻止其他独立步骤。首步会有意更新生成文件 `module/app/src/main/cpp/game/variants/game_variant_table.inc`。用 `--list` 查看步骤名；`--only check_jni` 等选择只运行指定步骤，不会隐式运行表生成器。`--all`（兼容别名 `--verbose`、`-v`）只传给支持该选项的步骤；`--freeze`/`--json` 只传给四个架构基线检查器。

该入口是静态检查，不会自动构建 APK，也不替代动态 smoke、真机/设备回归；静态数据导出与 assets 打包也不属于此入口，按 §3.4.3 单独执行。构建脚本本身不会自动调用此预检。

| 脚本 | 用途（含用法） | 运行时机 |
|---|---|---|
| `scripts/maintenance/check_arch.py` | 构建前静态预检总入口，按上文顺序运行变种表生成器、四个架构检查器、符号 VMA、HTTP 路由和日志策略检查；失败聚合；`--list` 列出步骤，`--only <步骤>` 精确筛选；`--all` 将明细参数转发给支持的步骤，`-v`/`--verbose` 是兼容别名 | Native、JNI、资源、偏移、符号、路由或日志相关改动后；构建前运行 |
| `scripts/maintenance/check_symbols.py` | 校验 `game_symbols.h`/`symbol_registry.h` 常量与目标 `libgame.so` 符号 VMA 是否一致；默认比对 `apk/decoded/overhaul/lib/arm64-v8a/libgame.so` 的 120+ 符号；加 `--all` 输出全部分类和符号比对结果；地址不一致或缺失返回非零 | **改 `game_symbols.h`/`symbol_registry.h`、新增 VMA 或换游戏版本/so 后必跑**；新增符号须登记 `SYMBOL_TO_MACRO` 映射；已纳入静态预检 |
| `scripts/maintenance/check_http_routes.py` | 校验 controller、native 与 API reference 路由一致性；加 `--all` 输出完整检查明细 | 路由、controller 或 API reference 变更后；已纳入静态预检 |
| `scripts/verification/check_log_policy.py` | 按 `docs/reference/logging-standards.md`（等级、内容、频率）与 `docs/reference/logging.md`（唯一出口、格式、domain）静态检查日志合规：R1 唯一出口 / R2 旧 tag 清零 / R3 domain 词表一致 / R4 逐帧无 INFO / R5 级别与定位；findings 默认可见 | **改 native/Kotlin 日志相关代码后**；R1–R3 违规时退出码非 0，迁移期可加 `--warn-only`；已纳入静态预检 |
| `scripts/verification/smoke_all.py` | 从 controller 注解提取全部路由做全量 smoke 探测，产出与 `smoke_baseline_v0.5.43.json` 可对比的基线报告；默认隐藏 PASS 明细但保留 warn/fail，使用 `--all` 显示全部明细 | 重构或端点变更后、真机 API 可达时 |
| `scripts/verification/api_poll.py` | 连续轮询 `/api/system/game`、party、inventory，标记字段变化 | 单点联调、确认某字段是否按预期变化时（默认 2.0s × 30 次） |
| `scripts/verification/live_session.py` | 全自动联调会话：等待 API 就绪 → 等待世界就绪 → 连续采样 → 检测失败/超时 → 输出报告 | 需要长时间观察稳定性时（默认上限 5 分钟） |
| `scripts/verification/hp_watch_session.py` | 三开关（扩展背包/堆叠上限/拖拽合并）开启态挂机，检测任意角色 HP 下降/死亡并留取证快照 | 三开关、堆叠、拖拽合并相关改动后的真机回归取证 |

> **文档自检脚本当前不存在**：文档锚点保鲜校验（测试名与 `文件:行` 可 grep 性）登记在 `docs/archive/development/planning/backlog.md`，脚本 `scripts/maintenance/check_docs.py` 尚未实现。
> 非脚本检查同样必须执行：`git diff --check`，以及 host 单测（`cd module/app/src/main/cpp/tests && cmake -B build && cmake --build build && ctest --test-dir build`）。

#### 3.4.3 静态数据（导出/生成/打包）

| 脚本 | 用途（含用法） | 运行时机 |
|---|---|---|
| `scripts/data/extract_all.py` | 解包 `apk/decoded/assets/common/game_res` 原始资源到 `apk/static-data/raw/` | 重新解码游戏 APK 后；其余导出脚本的前置 |
| `scripts/data/export_tables.py` | 解析静态表 → `apk/static-data/json/tables/*.json`（含 `_summary.json`） | 静态表原始数据更新后 |
| `scripts/data/export_texts.py` | 解析语言文本 → `apk/static-data/json/text/*.json` | 文本原始数据更新后 |
| `scripts/data/export_snasys.py` | 解码 `i_tile` / `i_mapfeature` / `i_worldmap` → `apk/static-data/json/snasys/*.json` | 地图与地形原始数据更新后 |
| `scripts/data/export_map_tiles.py` | 解析 416 个 map 文件 → 通行矩阵与出口目标 JSON | 地图原始数据更新后 |
| `scripts/maintenance/build_game_variant_table.py` | 可单独运行 `uv run python scripts/maintenance/build_game_variant_table.py [--all]`；读取 `apk/game-apk/*.apk`、`history/*.apk`、`history/*.xapk` 的 arm64 `libgame.so`，按 md5 生成游戏变体/能力对照表 `module/app/src/main/cpp/game/variants/game_variant_table.inc`；无 arm64 库的 APK 告警跳过，md5 重复则拒绝生成，输出确定性（无时间戳，可重复运行）。它也是 `check_arch.py` 默认预检的首步；使用 `--only` 选择其他步骤时不会运行 | 新增或更新游戏 APK 后可单独运行；默认静态预检会刷新该表，生成的 `.inc` 与模块代码一并提交 |
| `scripts/data/package_assets.py` | 生成原版 raw 基线（表/文本/地图/eventdata）到 `static-raw/base`，并只保留 MAPINFOBASE/QUESTS 两个回退 JSON | 原版 raw 源更新后、构建模块前 |

#### 3.4.4 设备与分析辅助

| 脚本 | 用途（含用法） | 运行时机 |
|---|---|---|
| `scripts/device/touch_automation.py` | adb 触摸注入（执行模式）与实时触摸检测（无参数） | 仅用于启动弹窗前置；其余流程一律走 HTTP API |
| `scripts/maintenance/strip-conflicting-permission.py` | 从二进制 `AndroidManifest.xml` 移除指定自定义权限 | 由 `patch-apk.sh` 在指定新包名时自动调用，不单独运行 |
| `scripts/web/build_map_arranger.py` | 由静态地图数据生成 `tools/web/map-arranger.html` | 地图静态数据更新后、需重新生成地图排版页时 |
| `scripts/analysis/frida/save0-repair-patch.js` | 一次性存档修复 patch（含 opcode 校验，保存成功后必须重启进程） | 仅在处理对应存档损坏时使用；执行前须按当前 `libgame.so` 反汇编核对 opcode |

### 3.5 设备连接方式

> 本地真机、网络与触摸坐标等环境信息保存在本地（不纳入仓库）；以下为通用说明。

- 连接：`adb connect <设备IP>:5555`；多设备用 `adb -s <序列号> <命令>` 区分（`adb` 默认连最后连接的设备）。
- 部署与验收在真机上进行；除**启动弹窗前置**外，进档、背包读取、移动、保存和验收全部使用 HTTP API。
- 触摸脚本 `scripts/device/touch_automation.py` 仅用于启动弹窗前置，坐标按本地设备实测填写。

### 3.6 其他常用命令

```bash
# 符号查询（workdir: 项目根，libgame.so 符号表）
grep " INVEN_GetMoney" apk/decompiled/libgame-symbols.txt

# 抓模块日志（单一 tag；文件日志在手机 sdcard/Android/data/<游戏包>/files/，格式见 docs/reference/logging.md）
adb logcat -s Inotia4Qol:V

# 反汇编定位（改 game_symbols.h 时用）
tools/ndk/.../llvm-objdump -d --start-address=0x... --stop-address=0x... apk/decoded/overhaul/lib/arm64-v8a/libgame.so
```

> 构建注意：Gradle 中间产物在 `module/**/build/`，最终 APK 复制到 `output/` 后验收交付；
> `GRADLE_USER_HOME=$PWD/.gradle` 为可选构建缓存隔离（非强制）。

## 4. 环境验证记录（2026-08-05）

| 验证项 | 结果 |
|---|---|
| apktool | ✅ 3.0.3 |
| jadx | ✅ 1.5.6 |
| apksigner | ✅ 0.9（build-tools 37.0.0） |
| adb | ✅ 1.0.41 |
| zipalign | ✅ |
| uber-apk-signer | ✅ 1.3.0 |
| Java | ✅ OpenJDK 17.0.19（已切换默认，原 1.8 弃用） |
| python-frida | ✅ 17.7.2（CLI 未装，可选） |
| Android SDK | ✅ `/opt/android-sdk/`：platforms/android-34 + build-tools/37.0.0 + platform-tools |
| LSPatch | ✅ 项目内 v1.2-487（`java -jar` 可运行），`patch-apk.sh` 默认集成工具 |
| APK 解码 | ✅ `apktool d` 成功，输出至 `apk/decoded/` |

## 5. 环境相关已知待办

> 环境/部署相关待办已统一收录至 `docs/archive/development/planning/backlog.md`（部署/环境表），本节不再维护。

已完结（历史记录）：
- [x] **y7000 模拟器环境**（2026-08-05 实测完结：TCG ARM VM boot 25+ 分钟未完成；x86_64 转译路线 frida 不可用 + LSPatch native 高风险）→ 模拟器路线冻结，转向真机
- [x] **实体 root 手机就绪**（✅ 安卓真机 已配置 root + Zygisk-LSPosed 并真机联调）
- [x] **android.jar 引用方式**（已用 `local.properties` 的 `sdk.dir` 解决）

## 5a. 环境踩坑记录（历次会话沉淀）

> 环境/工具链相关的踩坑集中在本文档；操作端点逆向结论已归档（原 `docs/research/` 于 2026-08-16 清理）。

1. **sdkmanager 旧版 JDK 不兼容**（javax.xml.bind 缺失）→ 直接写 license 文件绕过（不跑 sdkmanager --licenses）。
2. **AndServer 坐标**：2.x 是 `com.yanzhenjie.andserver:api/annotation/processor`（+kapt），不是 `com.yanzhenjie:andserver`。
3. **AndServer 2.1.12 插件无 Gradle marker**（`com.yanzhenjie.andserver.gradle.plugin` 在 Maven Central 404）→ 必须 `buildscript { classpath("com.yanzhenjie.andserver:plugin:2.1.12") }` + `apply(plugin=...)`，不能用 `plugins {}` DSL。且 **2.1.12 就是最新版**（勿升级）。
4. **AndServer processor 依赖缺下载**：`commons-collections4`/`commons-lang3` 等首次解析未下载 → 先跑 `:app:dependencies --configuration kaptDebug` 触发下载。
5. **SDK 无 CMake**：NDK 瘦身移除 cmake。系统 cmake 4.4 通过 `local.properties` 加 `cmake.dir=/usr` 使用（AGP 找 `<dir>/bin/cmake`）；`android.ndkVersion` 须显式声明（26.3.11579264 匹配 r26d）。
6. **libxposed 101 写法**：`class XposedMain : XposedModule()` + `override fun onModuleLoaded(param: XposedModuleInterface.ModuleLoadedParam)`（101 起无参构造 + attachFramework 自动调用；参考 LSPosed/CorePatch）。
7. **y7000 跨平台工具链**（2026-08-05 实测）：Windows OpenSSH 结束会话会终止 Start-Process 后台进程（长任务用 schtasks Interactive 登录）；aria2 `--all-proxy` 不支持 socks5://（只认 http://，127.0.0.1:20170 多线程 GB 级/分钟）；wsl.exe 输出为 UTF-16（PowerShell 调用后 grep 判二进制 → 重定向文件再 Get-Content）。
8. **Gradle wrapper zip 曾被清理**：不要手写缓存哈希目录；从项目根目录执行 `scripts/build-debug.sh`，脚本会自动发现 `.gradle/wrapper/dists/` 中的 Gradle 8.11.1。
9. **AGP 依赖下载慢**（国外仓库）→ 阿里云镜像（settings.gradle.kts 已配）。
10. **zsh 通配符不展开**（2026-08-12 实测）：缓存发行版目录含随机哈希，统一使用 `scripts/build-debug.sh`，不要在命令行手写 `*/` 或缓存哈希。
11. **frida-server 重启后需 su 启动**（2026-08-12 实测）：设备重启后 `/data/local/tmp/frida-server` 需 `adb shell su -c 'nohup /data/local/tmp/frida-server >/dev/null 2>&1 &'`（root + nohup），普通 `adb shell "frida-server &"` 无权限启动失败。
12. **通知栏遮挡启动**（2026-08-12 实测）：设备重启后首屏可能是 NotificationShade（`dumpsys window` mCurrentFocus 显示），monkey 启动游戏前先 `input keyevent 4` 关闭通知栏回到桌面，否则游戏未真正启动（8088 无监听）。
13. **真机部署**：部署与验收在真机上进行；除启动弹窗前置例外使用触摸脚本外，其余完全用 API 操控。详见 §3.5。
14. **真机启动弹窗**（2026-08-27 实测）：monkey 启动后可能出现无 API 跳过的弹窗；启动流程必须追加 `ANDROID_SERIAL=<设备序列号> uv run python scripts/device/touch_automation.py --inject input click <启动弹窗坐标> 1.0`，点击后再轮询 `/api/health` 和 `/api/ui/state`。除该弹窗前置外，不使用真机触摸坐标。
15. **`adb push` 到 app 外部目录的文件 app 读不到**（2026-09-16 实测）：`adb push` 写入 `/sdcard/Android/data/<pkg>/files/...` 的文件 SELinux 标签为 `u:object_r:storage_file:s0`，app 进程（`untrusted_app`）对其 `stat`/读被拒，表现为模块列目录时静默跳过（无日志）。需 `su -c "chcon u:object_r:media_rw_data_file:s0 <file>"` 修正标签（`ls -Z` 可见差异）；真实用户场景（浏览器下载 → 文件管理器复制）写入的标签为 `media_rw_data_file`，不受影响。属主/权限（`chown u0_a187`、`chmod 664`）单独修正无效。

## 6. 关联文档

- 项目总览：`README.md`；目录规范与代理规则：根目录 `AGENTS.md`
- 代码结构（NDK/CMake/依赖配置说明）：`docs/archive/development/architecture.md`
- 开发待办：`docs/archive/development/planning/backlog.md`

## 附录：测试机上的模块加载形态（2026-09-21 事故记录）

**现象**：单独 `adb install -r` 模块 APK 后，`/api/system/features` 等端点仍 404，而 `/api/health` 正常。

**根因**：测试机上的游戏进程加载的是 **LSPatch 集成包内嵌的模块**（当次为 versionCode 193 / versionName 0.7.14），
并非单独安装的模块包（192 / 0.7.13）。因此"安装模块 APK"对已在跑的游戏无效。

**处置**：用 `scripts/patch-apk.sh` 以当前模块重新生成集成包（`output/Inotia4_v<游戏版本>_<变体>_lspatched.apk`）并安装，
四条 `/api/system/*` 路由恢复 200。

**纪律**：
1. 验证前先确认设备上实际生效的模块版本：模块日志首行的 `versionCode/versionName/sha256` 必须与当前构建一致；不一致即说明跑的是集成包内嵌模块。
2. 模块改动后，若测试机使用集成包形态，必须重新生成集成包再安装；只装模块 APK 不生效。
