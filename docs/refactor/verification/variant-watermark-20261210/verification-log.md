# 变体未纳入水印优先（VM-MH-01）验证记录

- 日期：2026-12-10
- 设备：`192.168.3.73:5555`（HUAWEI LYA-AL00，Android 10，API 29）
- 游戏：`com.com2us.inotia4.normal.freefull.google.global.android.common` 1.52
- 模块：`output/inotia4_qol_lsposed_debug_2612102347_14429b7ca844.apk`
- 运行身份：`sha256=14429b7ca84442f577989c6c9a841407e9536568b4980ab060d01d807e98741c`

## 变体状态

```bash
curl -s http://192.168.3.73:8088/api/health
```

```json
{"ok":true,"ready":true,"variant":{"series":"c18q","version":"","known":false,"capabilities":1}}
```

该游戏 `lib/arm64-v8a/libgame.so` 的 md5 为
`0f25244fd54bd78a0070a715c3183f74`，不在 `game_variant_table.inc` 中；运行时回退分类为
`c18q`，`known=false`。日志片段见 `qol-log-excerpt.txt`。

## 水印结果

安装新模块并重启游戏进入主菜单后，截图 `after-watermark.png`（右下角裁切）显示红色：

```
qol · 变体未纳入
```

说明 `kGameVariant` known+failed 已进入 Kotlin 水印投影，并作为唯一显示项呈现。

## 复现命令

```bash
adb -s 192.168.3.73:5555 install -r output/inotia4_qol_lsposed_debug_2612102347_14429b7ca844.apk
adb -s 192.168.3.73:5555 shell am force-stop com.com2us.inotia4.normal.freefull.google.global.android.common
adb -s 192.168.3.73:5555 shell monkey -p com.com2us.inotia4.normal.freefull.google.global.android.common -c android.intent.category.LAUNCHER 1
curl -s http://192.168.3.73:8088/api/health
adb -s 192.168.3.73:5555 exec-out screencap -p > after.png
```
