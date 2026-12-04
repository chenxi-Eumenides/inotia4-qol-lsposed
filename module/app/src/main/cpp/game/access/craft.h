#pragma once

#include <cstddef>
#include <cstdint>

// 游戏层：合成器（UIMix）界面原语与符号收口（ARCHITECTURE.md §5）。
//
// UIMix 控件槽读写、填入格操作、界面动作调用与符号常量全部收口在本层；features 只调用
// 语义函数，不出现裸偏移、不直接 include 符号头。本层不做配方判定（结果归 custom_recipe），
// 也不做功能开关判定（总开关由调用方/能力契约处理）。
//
// 线程模型：全部函数只在游戏主线程（UI 回调 / wrapper）调用；只读写游戏内存，不加锁。
// 一律 fail-safe：g_uimix 未就绪时返回 nullptr / 0 / -1，不写内存、不崩溃。

namespace qol::game {

// 填入格数量（`[g_uimix + UIMIX_SLOT_STUFF_GROUP]` 组的前 3 个子控件；经
// ControlObject_GetChild 取，不是 `+0xc8 + i*8` 直索引）。
constexpr size_t kCraftStuffSlotCount = 3;

// ---- UIMix 状态读取 ----

// `[g_uimix + offset]`；未就绪返回 nullptr。
void* craft_slot(size_t offset);

// 当前 mixType（`[+UIMIX_SLOT_MIXTYPE]` u32）。未就绪返回 0。
uint32_t craft_mix_type();
// 写 `[+UIMIX_SLOT_MIXTYPE]`；用于进入 QoL 合成页时清除变体残留配方。未就绪返回 false。
bool craft_set_mix_type(uint32_t mix_type);

// 当前合成类型（`[+UIMIX_SLOT_TYPE]` u8；0=药水 1=宝石 2=打孔 3=混沌 4=传说）。未就绪返回 -1。
int64_t craft_ui_type();

// UIMix_GetType 原函数读取的类型（与 craft_ui_type 同源；未解析返回 -1）。
int64_t craft_get_ui_type();

// 各 type 已选配方下标（`[+UIMIX_SLOT_SELECTED_RECIPE_BASE + type*8]` i64）。
int64_t craft_selected_recipe_at(int64_t type);
void craft_set_selected_recipe_at(int64_t type, int64_t value);

// 目标槽（`[+UIMIX_SLOT_TARGET_ITEM]`）控件与其当前物品。
void* craft_target_slot_control();
void* craft_target_slot_item();
void craft_set_target_slot_item(void* item);

// 面板状态字节（`[+UIMIX_SLOT_STATE]` u8）；未就绪返回 0。
uint8_t craft_panel_state();

// ---- 填入格 ----

// 第 index 个填入格的 ControlItem 控件。越界或未就绪返回 nullptr。
void* craft_stuff_slot_control(size_t index);

// 第 index 填入格的当前物品（空槽 = nullptr）。
void* craft_stuff_item(size_t index);

// 写入第 index 填入格（item 为 nullptr 即清空该格）。
void craft_set_stuff_item(size_t index, void* item);

// 读 3 格占用情况；返回已放物品的格数。out 须能容纳 kCraftStuffSlotCount 个元素。
int craft_read_stuff_filled(bool out[kCraftStuffSlotCount]);

// 读 3 格物品类别（`item + I_TYPE` 的 bits6-15）；空格填 0。返回已放物品的格数。
int craft_read_stuff_categories(uint16_t out[kCraftStuffSlotCount]);

// 当前选中填入格下标（`[+UIMIX_SLOT_SELECTED_STUFF]` i64；-1 = 未选中）。未就绪返回 -1。
int64_t craft_selected_stuff_index();

// 写入选中填入格下标（传 -1 即取消选中）。
void craft_select_stuff_slot(int64_t index);

// 读 3 格占用后选中索引最小的空格；全满则设为 -1。返回选中的下标。
int craft_select_first_empty_stuff_slot();

// 材料需求条目数（`[+UIMIX_SLOT_STUFF_NUM]` u32）；未就绪返回 0。
uint32_t craft_stuff_slot_count();

// 写材料需求数（stuffList[index] + UIMIX_STUFF_ENTRY_NEED，u16）；越界/未就绪不动作。
// 该字段是扣料（UseStuff 读 +6）与显示（UIMix_Draw 每帧读 +6）的唯一真源（§3.9）。
void craft_write_stuff_need(size_t index, uint16_t need);

// 合成费用 `[+UIMIX_SLOT_COST]` 写 0（覆盖原函数 CAL_Calculate 结果；显示与实扣同时为 0）。
void craft_set_cost_zero();

// 背包网格当前选中物（`[+UIMIX_SLOT_ITEM_GROUP]` 组 cursor → GetData → `*data`）。
void* craft_selected_inven_item();

// ---- 界面动作 ----

void craft_init_mixing_state();       // UIMix_InitMixingState（不清填入格）
void craft_reset_stuff_item_control();  // UIMix_ResetStuffItemControl（清空填入格）

// 委托原版 UIMix_StartMix 执行当前 [g_uimix] 上的合成（三同类宝石三合一接回原版链）：
// 先经 MIXSYSTEM_GetCost 校验 mixType 合法并把 [g_uimix+0xf8] 重算为该变体原版口径费用
// （变体自己决定 MinusMoney 与否——免费变体自然扣不到），再调 StartMix。
// 产物词条、扣料、清格、刷新、弹窗全部按该变体原版行为执行；不返回成败（原版无返回值）。
// StartMix 不还原 [+0x48]，委托结束后恢复调用前的 mixType 并重算 stuffList/费用——
// 否则面板会停在原版宝石配方，后续放料按原版校验、无法继续填入其他宝石。
// 任一前置缺失或配方非法返回 false（此时未进入 StartMix，材料未扣）。
bool craft_delegate_start_mix(uint32_t mix_type);

// 同 craft_delegate_start_mix，但费用由调用方给出（不查 MIXSYSTEM_GetCost）。
// 原版 StartMix 只读 [+0xf8] 作为扣费额；扩展袋升阶目标用 cost=0 走本入口，绕过 Monster
// 改版在合成按钮 type 3 分支上的未初始化指针路径（原版按钮路径进不去）。
// 符号未解析或 cost < 0 返回 false（此时未进入 StartMix）；其余行为与上面一致。
bool craft_delegate_start_mix_with_cost(uint32_t mix_type, int64_t cost);
void craft_refresh_inven_items();     // UIMix_RefreshInvenItem（按当前袋号刷新）
void craft_set_ui_type(int64_t type); // UIMix_SetType（type 仅限 0..4）
// 从菜单态进入指定 type 的合成视图：调用原生第 type 个菜单按钮 ExecuteProc，
// 由原版完成 SetState(1)、SetType、配方选择与背包刷新。type 仅限 0..4。
bool craft_enter_type_view(int64_t type);
// 覆盖左侧合成视图时显示/隐藏原生左侧控件（材料组、目标槽、合成/副按钮、配方组、描述）。
// 右侧袋组/物品网格不受影响；控件生命周期仍归游戏。
bool craft_set_left_controls_visible(bool visible);

// ---- 覆盖视图原生页面列表与升阶单材料槽（v1.5）----

// 把原生配方列表（[g_uimix+0x18] 组 + [+0xa8] 滚动视口）缩成 min(visible_count, 子控件数)
// 行，并按行序表（G_UIMIX_RECIPE_NAME_TABLE_VMA 指向的 u64 数组）读 RECIPEBASE[index] 的
// b0-1（label word id）写入 out_text_ids[0..visible-1]；只读，不改任何游戏全局表。
// 组/滚动/行序表/RECIPEBASE 不可访问或组为空返回 false；容量不足按 capacity 截断。
bool craft_prepare_page_recipe_list(uint32_t visible_count, uint32_t* out_text_ids,
                                    uint32_t capacity);
// 配方列表箭头开合：按滚动视口 ControlObject active==0x20 读原生 IsOn（与原生 IsOn 同源），
// 直接调用 UIMix_SetOn/SetOffRecipeListControl；打开后 ControlScroll_ResetResultPoint。
// 滚动缺失或符号未解析返回 false。
bool craft_toggle_page_recipe_list();
// 强制把覆盖视图配方列表置为 open 状态（幂等）：已处于目标状态时无操作并返回 true。
// 关闭只调 UIMix_SetOffRecipeListControl；打开保留 delete_cursor/reset_result_point 收尾。
// 不清页面列表激活标志（craft_page_recipe_row_index 的行命中门禁仍依赖它）。
// 滚动缺失或符号未解析返回 false。
bool craft_set_page_recipe_list_open(bool open);
// 覆盖视图配方列表当前是否展开（与原生 IsOn 同源）；未 prepare/滚动缺失返回 false。
bool craft_page_recipe_list_is_open();
// 升阶单材料槽：stuffList[0]={item_id, held, need}、1..b6-1 条清零（MIXSYSTEM_UseStuff 按
// RECIPEBASE[mixType].b6 遍历扣料，非零 need 会误扣原生材料）、[+0xf0]=1、材料组收成
// 单个组内居中槽 (153,0,74,74)（ControlItem 用原生 SetActive(1/0) 语义，非 0x20）。
// b6==0 / RECIPEBASE 或 stuffList 不可访问返回 false（不写）。
bool craft_set_upgrade_material_slot(uint32_t item_id, uint32_t need);
// 判断被点控件是否为当前覆盖视图列表的第 0/1 行（插件 wrapper 的 UIMix_ButtonRecipeExe
// 拦截入口用）：命中写 0/1 并返回 true；列表未 prepare/已 end、control 或 out 为空、
// 组不可访问或子控件数 < 2 返回 false。逐指针比较，不缓存控件地址。
bool craft_page_recipe_row_index(void* control, int32_t* out_index);
// 结束覆盖视图列表：关闭原生滚动列表（UIMix_SetOffRecipeListControl）并清激活标志。
// 未 prepare/已 end、g_uimix 或 SetOff 符号缺失时为无操作（幂等）。
void craft_end_page_recipe_list();

// ---- 原生 chrome 备份/恢复（覆盖视图退出后完全还原原生 UIMix）----

// 备份原生 UIMix 外壳：合成（+0x98）/副（+0xa0）/箭头（+0x90）按钮的 rect、show/active、
// ExecuteProc 与配方列表（[+0x18] 组、[+0xa8] 滚动视口、行数与几何）。仅首次执行
//（重复调用为无操作）；单个控件不可读时跳过该项，不改变任何状态。
void craft_capture_native_chrome();
// 恢复 capture 保存的原生外壳：按钮写回 click/rect/show/active；配方列表写回组与滚动
// 几何、全部行恢复可见激活、滚动按 count*56 重挂并复位结果点；最后清页面列表激活标志。
// 未 capture 时为无操作；恢复后允许下次重新 capture。不修改行文本表（本版本无表替换）。
void craft_restore_native_chrome();

void craft_play_sound(int16_t sound_id);
void craft_show_text(uint32_t word_id);  // 原生单项提示框
void craft_desc_set_off();               // UI_Desc_SetOff（与原版放料前一致）

// UIPopupMsg_CreateYesNoFromTextData(text_id, 0, 0, ok, cancel, nullptr)：
// 3 格合成确认框（ok/cancel 为原版回调槽，本模块传自有函数指针）。未解析返回 false。
bool craft_show_yesno_from_textdata(uint32_t text_id, void* ok, void* cancel);

// ---- 游戏读取（供结果层/界面层构造契约入参）----

// 主角等级（PARTY_GetMember(0) + C_LEVEL u8）；读不到返回 0。
int craft_character_level();

// 某类别当前持有总数（INVEN_GetItemCount）；未解析/非正返回 0。
int craft_category_held_count(uint16_t category);



// MATH_GetRandom(min,max) 闭区间随机；未解析返回 lo。
int craft_math_get_random(int lo, int hi);

// UIEquip_IsApplyStuff(target, material)：目标物能否套用材料。未解析返回 -1（未就绪），否则 0/1。
// 宿主侧只经本访问器使用该游戏函数，不直接引用 legacy 全局函数指针。
int32_t craft_is_apply_stuff(void* target, void* material);

}  // namespace qol::game
