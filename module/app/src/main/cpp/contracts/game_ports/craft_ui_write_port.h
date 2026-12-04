#pragma once

#include <cstdint>
#include <type_traits>

#include "../result.h"
#include "../version.h"
#include "../item_handle.h"

namespace qol::contracts {

using QolCraftPopupCallback = void (*)();

struct QolCraftUiWritePort {
    QolVersion abi_version;
    QolResult (*init_mixing_state)();
    QolResult (*reset_stuff_item_control)();
    QolResult (*refresh_inventory_items)();
    QolResult (*select_first_empty_stuff_slot)(int32_t* out_index);
    QolResult (*set_ui_type)(int64_t type);
    QolResult (*set_selected_recipe)(int32_t type, int64_t recipe);
    QolResult (*play_sound)(int32_t sound_id);
    QolResult (*show_text)(uint32_t text_id);
    QolResult (*show_yesno_from_text)(uint32_t text_id, QolCraftPopupCallback ok,
                                      QolCraftPopupCallback cancel);
    QolResult (*set_target_slot_item)(QolItemHandle item);
    QolResult (*set_cost_zero)();
    // v1.2：三同类宝石三合一委托原版 UIMix_StartMix（内部先按原版口径重算费用再调原版函数）。
    // 未进入原版 StartMix（符号缺失/配方非法）返回非 Ok，此时材料未扣。
    QolResult (*delegate_start_mix)(uint32_t mix_type);
    // v1.3：以指定费用委托原版 UIMix_StartMix。扩展袋升阶目标走模块确认框后使用 cost=0，
    // 绕过 Monster 改版在合成按钮 type 3 分支上的未初始化指针路径；未进入 StartMix 返回非 Ok。
    QolResult (*delegate_start_mix_with_cost)(uint32_t mix_type, int64_t cost);
    // v1.4：覆盖原生 UIMix 左侧合成视图。
    // 进入指定 type 的合成视图（调用原生菜单按钮，完成 SetState/SetType/背包刷新）。
    QolResult (*enter_view)(int64_t type);
    // 显示/隐藏原生左侧控件；右侧袋组与物品网格不动。
    QolResult (*set_left_controls_visible)(uint8_t visible);
    // v1.5：覆盖视图原生页面列表与升阶单材料槽。
    // 把原生配方组收成 visible_count 行（原生行/外观），并把前 visible_count 个原生行
    // 的 MEMORYTEXT id 写入 out_text_ids（容量 capacity）；不修改任何游戏全局表。
    // 组/滚动/配方索引表不可访问或 count==0 返回非 Ok。
    QolResult (*prepare_page_recipe_list)(uint32_t visible_count, uint32_t* out_text_ids,
                                          uint32_t capacity);
    // 配方列表箭头开合：按滚动视口 active 读原生 IsOn，直调 UIMix_SetOn/SetOffRecipeListControl。
    QolResult (*toggle_page_recipe_list)();
    // 升阶单材料槽：stuffList[0]={item_id, held, need}、清零其余条目（UseStuff 按
    // RECIPEBASE[mixType].b6 遍历扣料）、材料组收成单个居中槽。need 超出 u16 返回
    // invalid_argument；b6==0 或数据不可访问返回非 Ok。
    QolResult (*set_upgrade_material_slot)(uint32_t item_id, uint32_t need);
    // 当前覆盖视图列表激活时：control 是原生配方组第 0/1 个子控件则返回 Ok 并写 out_index；
    // 否则 NotFound。未 prepare/已 end 时一律 NotFound。
    QolResult (*page_recipe_row_index)(void* control, int32_t* out_index);
    // 结束覆盖视图列表：清激活标志并关闭原生滚动列表（SetOff）。未激活时为无操作。
    QolResult (*end_page_recipe_list)();
    // 读取/写回原生 UIEquip 当前袋索引（0..bag_limit；扩展投影用 6=无原版选中）。
    QolResult (*read_current_bag)(int32_t* out_bag);
    QolResult (*set_current_bag)(int32_t bag);
    // v1.5 尾部追加：原生 chrome 备份/恢复（覆盖视图退出后完全还原原生 UIMix）。
    // capture：保存合成/副/箭头按钮（+0x98/+0xa0/+0x90）的 rect、show/active、ExecuteProc
    // 与配方列表（组/滚动指针、行数、几何）；仅首次生效，单项不可读按项跳过。
    // restore：写回全部保存值并把配方列表恢复原生几何；未 capture 时为无操作。
    QolResult (*capture_native_chrome)();
    QolResult (*restore_native_chrome)();
    // v1.6 尾部追加：强制把覆盖视图配方列表置为 open 状态（幂等）。已处于目标状态时
    // 无操作返回 Ok；关闭只调 UIMix_SetOffRecipeListControl，打开保留 delete_cursor/
    // reset_result_point 收尾。不清页面列表激活标志（page_recipe_row_index 的行命中
    // 门禁仍依赖它）。滚动缺失或符号未解析返回非 Ok。
    QolResult (*set_page_recipe_list_open)(uint8_t open);
    // 查询覆盖视图配方列表是否展开（原生 IsOn 同源）；成功时 out_open 为 0/1。
    QolResult (*page_recipe_list_is_open)(uint8_t* out_open);
    // 写当前 UIMix mixType；进入 QoL 合成页时清除变体残留配方。
    QolResult (*set_mix_type)(uint32_t mix_type);
};

static_assert(std::is_standard_layout<QolCraftUiWritePort>::value,
              "QolCraftUiWritePort must remain standard layout");
static_assert(std::is_trivially_copyable<QolCraftUiWritePort>::value,
              "QolCraftUiWritePort must remain trivially copyable");

}  // namespace qol::contracts
