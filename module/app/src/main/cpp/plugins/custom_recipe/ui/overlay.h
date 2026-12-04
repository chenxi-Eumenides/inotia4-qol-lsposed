#pragma once

#include <cstdint>

namespace qol::features::custom_recipe::ui {

// 覆盖原生 UIMix 左侧合成视图：只增加「合成/升阶」两个动作与模块状态，
// 右侧原生袋组/物品网格、左侧原生材料/目标槽保持原样。
bool overlay_entry_event(uint64_t event, uint64_t param);
// 原生配方列表展开时的两行点击命中（坐标由 Scene_Event 提供）。命中并消费返回 true。
bool overlay_page_list_event(uint64_t event, uint64_t param);
// 原生动作按钮点击：覆盖视图激活时交给合成面板组件并返回 true；未激活返回 false。
bool overlay_on_action(void* native_context);
// 原生配方行控件点击：页面行命中并消费返回 true；普通原版行返回 false。
bool overlay_on_row_control(void* control);
// 合成面板组件内部行文本查询；未命中返回 false。
bool overlay_text_lookup(uint32_t text_id, const char** out_text);
// 当前合成页的描述替换文本（可能含换行提示）；升阶/未激活返回空串。
const char* overlay_description_text();
// 业务动作（含异步确认回调）完成后请求下一次 UIMix_Process 重新应用布局/材料状态。
void overlay_mark_action_dirty();
void overlay_process();
void overlay_draw();
void overlay_terminate();
void overlay_clear();

// ---- 只读诊断/测试探针 ----
// 入口当前是否已安装。
bool overlay_entry_installed();
// 入口累计创建代次：每次成功创建 +1；用于断言 type/挂载根变化时的销毁重建。
uint32_t overlay_entry_generation();
// 入口绑定的合成界面 type；未安装返回 -1。
int64_t overlay_entry_bound_type();
// 覆盖页会话激活（组件 start 成功到 stop 之间）。
bool overlay_session_active();

}  // namespace qol::features::custom_recipe::ui
