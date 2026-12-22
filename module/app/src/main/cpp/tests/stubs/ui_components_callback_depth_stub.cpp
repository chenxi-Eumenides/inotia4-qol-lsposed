#include "plugins/core.custom_ui/ui_components.h"

// core_ui_panels_tests / core_settings_panel_migration_tests 只编译 panels/stack.cpp，
// 不编译 ui_components.cpp：面板栈 defer 日志只需回调深度符号，这里恒返回 0
//（host 测试不进组件回调栈）。
namespace qol::features::core_ui {

uint32_t ui_components_callback_depth() { return 0; }

}  // namespace qol::features::core_ui
