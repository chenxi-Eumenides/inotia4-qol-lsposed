#pragma once

#include <cstdint>

#include "../../../contracts/synthesis_panel.h"

namespace qol::features::custom_recipe::ui {

// contracts::SynthesisHostPort v1.0 的原生宿主端口实现（供通用合成面板组件迁移使用）。
//
// 页面约定（与调用方一致）：page_id=1 合成页（native type 1）、page_id=2 升阶页（native type 3）。
// 职责边界：页面进入/切换、原生两行列表、固定布局策略（主按钮居中、副按钮隐藏）、
// 升阶固定需求材料槽写入与背包快照/恢复。不关闭游戏面板、不写原生槽位内容、
// 不改槽位/按钮 ExecuteProc。
// generation：open/switch_page 成功后递增；旧 generation 的写入一律 Conflict 失败。
// 全部函数只在游戏主线程调用。
const contracts::SynthesisHostPort* synthesis_host_port();

// 清 generation/固定布局备份/页面列表状态；面板销毁或插件 clear 时调用。
void reset_synthesis_host_port();

}  // namespace qol::features::custom_recipe::ui
