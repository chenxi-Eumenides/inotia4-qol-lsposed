# C18Q v1.52 变体表登记验证记录

- 日期：2026-12-11
- 设备：`192.168.3.73:5555`（HUAWEI LYA-AL00，Android 10，API 29）
- 游戏：`com.com2us.inotia4.normal.freefull.google.global.android.common` 1.52
- 模块：`output/inotia4_qol_lsposed_debug_2612110002_4c1c154ae576.apk`
- 运行身份：`sha256=4c1c154ae57637554516afb0874e8a01c4c2b78f6bbacab7d5384fabeed83e63`

## 表项

`game_variant_table.inc` 新增：

```c
{GameSeries::kC18Q, "v1.52", 0x00000001u, {0x0f, 0x25, 0x24, 0x4f, 0xd5, 0x4b, 0xd7, 0x8a, 0x00, 0x70, 0xa7, 0x15, 0xc3, 0x18, 0x3f, 0x74}},
```

来源：`apk/game-apk/艾诺迪亚4_C18Q_v1.52.apk` 的 `lib/arm64-v8a/libgame.so`
（md5 `0f25244fd54bd78a0070a715c3183f74`，有隐藏可执行段，无 WH4JRN01 / C18 背包标记）。

生成器同时为狂暴 v1.5/v1.5.1 的同 libgame.so 重复项登记首选源，保留既有 `v1.5` 运行时标签。

## 设备结果

```bash
curl -s http://192.168.3.73:8088/api/health
```

```json
{"ok":true,"ready":true,"variant":{"series":"c18q","version":"v1.52","known":true,"capabilities":1}}
```

水印不再显示红色 `变体未纳入`；主菜单右下角为绿色 `qol`（`after-watermark.png`）。日志片段见
`qol-log-excerpt.txt`。

## 验证命令

```bash
uv run python scripts/maintenance/build_game_variant_table.py
cd module/app/src/main/cpp/tests && cmake --build build --target game_variant_tests -j4 && ./build/game_variant_tests
uv run python scripts/maintenance/check_arch.py
scripts/build-debug.sh
adb -s 192.168.3.73:5555 install -r output/inotia4_qol_lsposed_debug_2612110002_4c1c154ae576.apk
```

结果：生成器 46 条；`game_variant_tests: 190 passed, 0 failed`；`check_arch` 全部通过；
Debug 构建成功；设备 `/api/health` 返回 `known:true`、`version:"v1.52"`。

功能行为（各插件是否在该变体上正常工作）由用户真机测试确认。
