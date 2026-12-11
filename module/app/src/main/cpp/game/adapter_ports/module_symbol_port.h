#pragma once

#include "contracts/game_ports/module_symbol_port.h"

namespace qol::game {

// 多模块符号解析端口（插件侧）。模块名由调用方指定，运行期按 soname 定位；
// 具名函数只经 ELF .dynsym 解析，不回退版本偏移。
const contracts::QolModuleSymbolPort& module_symbol_port();

}  // namespace qol::game
