#pragma once

#include "../../contracts/synthesis_panel.h"

namespace qol::features::core_ui {

// 通用合成面板组件：页面编排、固定布局策略和业务回调分发。
// 原生槽位/背包通过 SynthesisHostPort 由调用方实现；组件不创建这些控件。
const contracts::SynthesisPanelApi* synthesis_panel_api();

}  // namespace qol::features::core_ui
