# Phase 0：原生 UIMix 布局与入口取证（C18Q v1.32）

## 已确认（反汇编 0xbf628 UIMix_CreateMainControl）
- 面板背景：0x1ce × 0x1a7（464×423），居中后 y 再 +0x14。
- 菜单组 `[g_uimix+0x10]`：相对面板 (0xa,0x37,0x1ba,0x157) = (10,55,442,343)。
- 5 个菜单按钮：宽 0x1ba=442，高 `GRPX_GetFontHeight(1)+0x29`，y 从 0 累加；控件槽 `g_uimix+0x60..0x80`。
- 合成按钮槽 `g_uimix+0x98`：type 3/4 时 rect=(0x94,0x188,0xcd,0x40)，其它 type=(0x26,0x188,0xcd,0x40)。
- 第二按钮槽 `g_uimix+0xa0`：rect=(0x102,0x188,0xcd,0x40)（type 3/4 生效）。
- 材料组 `[g_uimix+0xc8]`：相对菜单组 (0x3c,0xef,0x17c,0x4a) = (60,239,380,74)，最多 4 个 ControlItem。
- 袋组容器 `[g_uimix+0xd0]`：相对菜单组 (0x1e4,0,0x18b,0x1af) = (484,0,395,431)。
- 物品网格子组 `[g_uimix+0xd8]`：相对袋组 (0x22,0x1b,0x143,0x143) = (34,27,323,323)，16 个 ControlItem，x 步长 0x53=83，4×4。
- 6 个袋选择组 `[g_uimix+0xe0]`：相对袋组 (0x185,0xc,0x39,0x18c) = (389,12,57,396)，ControlItem 57×57。
- 目标物品控件 `[g_uimix+0x40]`：ControlItem_Create(parent=menu? x1=0xd5=213,x2=0x3e=62)，用于 type 3 的目标物品。
- 材料槽重排 `UIMix_ResetStuffItemControl`：按 type 选择 (dx,dy)：
  - type 1：dx=-0xa1, dy=0x32
  - type 2：dx=-0x25, dy=0
  - type 3：dx=-0xbe, dy=0x1c
  - type 4/0：dx=-0x82, dy=0x70
  槽宽 0x4a=74；具体基点为材料组中心。

## 部分确认
- 菜单态 state=0：`UIMix_Draw` 只绘制背景 + 5 个菜单按钮，不绘制背包/材料/描述。
- state=1：绘制边框、标题、描述、材料/目标/背包。
- `UIMix_SetType` 只接受 0..4；type>=5 走未初始化路径。
- 入口按钮锚定根：`kMixBagContainer` 对应 `g_uimix+0xd0`？需真机确认 state=0 时是否存在/可交互；若不存在，退 `kMixItemRoot` 或主菜单根。

## 待证
- L1/L2/L3 三种布局的精确材质组/目标组/按钮 rect 与绘制顺序，需逐 type 从 `UIMix_Draw` 分支和运行时 `ControlObject_GetAbsoluteRect` 取证。
- 入口按钮“最下方”锚定：菜单组底边 y=343 或面板底边 y=423；需确认父容器坐标。

## 入口锚定结论
- 新增 `QolUiRootKind::kMixMenuRoot = 7`，映射 `g_uimix + UIMIX_SLOT_MENU_GROUP(0x10)`。
- 该组是 5 个 type 菜单按钮的父容器，state=0 时存在且可见；入口按钮应锚定此根，而不是 `kMixBagContainer`（state=1 的袋组）。
- 入口布局建议：父组高 0x157=343；按钮高 48，y=343-48=295，x=0，w=0x1ba=442；需真机确认第 5 个菜单按钮底边，避免覆盖最后一项。

## Phase 1 已落地
- `contracts/ui.h` minor 27→28：`UiViewNodeKind`、`UiViewNode`、`UiViewDesc`、`QolUiViewActionFn`，`QolUiComponents` 尾部 6 个 view 函数。
- `core.custom_ui/ui_components.cpp`：view 根复用 panel/label/text_button/item_slot；`view_update` 在非回调安全点重建节点；`view_draw` 按节点顺序绘制；`view_dispatch_event` 转发 native 事件。
- `check_arch` 待跑；`build-debug.sh` 与 core UI host 5 项测试通过（2026-12-02）。

## Phase 2 实现现状（2026-12-02）

- 不再注入 `RECIPEBASE/MIXTUREBASE`；`custom_recipe` descriptor 只剩 5 条 UI hook（放料、合成按钮、MakeItem、UIMix_Draw、ResetStuff），2 个写端口，无 ownership/表端口。
- 入口按钮：`anchored_button` + `kMixMenuRoot`（`g_uimix+0x10`），只在 state=0 绘制；点击后延迟到下一次 `UIMix_Draw` 进入原生 type 1。
- 覆盖视图：`UiViewDesc` 挂在 `kMixMainControl`（`g_uimix+0x30`），只创建「合成/升阶」两个 `UiViewNodeKind::kAction`；无背景填充（`panel_color=0`），不覆盖原生材料/目标槽与右侧袋组。
- 原生左侧 chrome 由 `QolCraftUiWritePort::set_left_controls_visible` 隐藏：配方组、原生合成按钮、副按钮；材料组、目标槽、描述菜单、右侧袋组保持原生。
- 动作语义：首次点击动作只切换 native type/模式并保留材料；同一动作再次点击才调用原 `UIMix_ButtonMixingExe` wrapper 的判定链。升阶在 C18Q 使用 type 2（type 3 是符文页），其它变体 type 3。
- 快捷锻造：表注入已从 descriptor/ownership 移除；MOD `i4prefix_recipe_ensure` 看到的仍是原始 96/268 表。
- 验证：Android Debug 构建通过；`check_arch` PASS；核心 UI/自定义配方 host 测试通过。真机 UI/触摸/快捷锻造验收待设备。

## Phase 3 落地（2026-12-03）

- 模块下拉 view 删除：箭头直接调用原生 `UIMix_SetOn/SetOffRecipeListControl`，原生配方组收成 2 行；`prepare_page_recipe_list` 从行序表 `[base+0x307768]` 读 RECIPEBASE 记录索引并返回两行 MEMORYTEXT id（只读，不改游戏全局表），插件 text consumer 把它们替换为「合成/升阶」。
- 合成页描述改为 `MEMORYTEXT_GetText` 消费端按内容替换（`用3个…` → `用3个材料合成`），不再原地改写 `X_TEXTCTRL_SetTextControl` 入参。
- 合成页原生按钮 `[+0x98]` rect 下移到 `(kCraftX,0x188,0xcd,0x40)`。
- 升阶页材料组收成 1 槽：`[+0xf0]=1`、槽 0 居中 `(153,0,74,74)`、`stuffList[0]={卓越灵药,held,need}`，其余 `RECIPEBASE[mixType].b6` 条目清零，防止 `MIXSYSTEM_UseStuff` 误扣原生材料。
- 入口改用 view `flags=4`（decorated 原生外观），按 rect 拉伸绘制，严格填满入口区域。
- 端口：`QOL_PORT_CRAFT_UI_WRITE` v1.5 尾部追加 `prepare_page_recipe_list`（返回两行文本 id）、`toggle_page_recipe_list`、`set_upgrade_material_slot`；`CraftMaterialNeedOutput` 追加 `item_ids[8]`。
- 验证：`check_arch` PASS；8 个相关 host target PASS；`scripts/build-debug.sh` 与 `patch-apk.sh --only C18Q` 成功（模块 `inotia4_qol_lsposed_debug_2612031501_96411520f0ce.apk`，集成包 `Inotia4_C18Q_v1.41_debug_lspatch.apk` SHA-256 `6b0d7086486e1d9eb5ee0fba73640d61a29622a2ab98af35fa3f80c7e7a20709`）。真机行为未验收。

### Phase 3 修订（2026-12-03 第二轮，行点击改走 ButtonRecipeExe 拦截）

- 行点击不再经 `set_click_proc` 挂模块回调：页面行点击进入原生 `UIMix_ButtonRecipeExe`，由插件的 optional hook 拦截——wrapper 开头经 `page_recipe_row_index` 识别命中第 0/1 行 → 登记 pending（1=合成、2=升阶）并**不转调原生**（不选原生配方、不改 mixType）；`UIMix_Process` 消费 pending，经 `overlay_request_page_switch` 在安全点先收起列表再切页；未命中（普通原版配方行）转调原版。
- 端口 v1.5 尾部再追加：`page_recipe_row_index`（命中第 0/1 行 → ok+index）、`end_page_recipe_list`（清激活并 SetOff）；`prepare_page_recipe_list` 实现保持只读行序表，不再依赖插件侧行控件枚举。
- 生命周期：`stop`/`overlay_terminate`/`overlay_clear` 调用 `end_page_recipe_list` 清激活并 SetOff，同时清列表就绪/展开状态与升阶缓存。
- 资源 8→9：`hook:UIMix_ButtonRecipeExe` 以 optional/fail-soft 声明（缺失时页面行点击回落原生配方选择，只 degraded）；真实构成为 7 required/fail-closed + 2 optional/fail-soft。
- 标题替换修复：text consumer 的标题分支只在覆盖视图（kCraft/kUpgrade）替换；菜单态（kNone）显示原「融合器」。
- 入口按钮：文本 `QoL`（「QoL合成」在当前字体下截断成「QoL…」）、尺寸 150×48、锚定主面板右上角（右侧留 24、顶部 4）；删除 center+190 与 kEntryOffset 旧算法；`flags=4` 与 `kUiRoot` 父控件保留。
- 当前袋保留（追加）：合成/升阶切页与执行后保持当前选中袋——`start`/`switch_mode` 在 `enter_view` 前经 `read_current_bag` 保存、成功后 `set_current_bag` 写回并 `craft_refresh_inventory_preserving_bag` 只刷新当前袋；`request_primary_action`、三格委托 StartMix、升阶 StartMix 返回后同样写回 + 当前袋刷新；`finish_three_slot_craft`/`reset_stuff_and_refresh` 的刷新改用保留袋版本。读不到袋（端口缺失）退化为普通刷新。
