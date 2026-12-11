#pragma once

#include <cstdint>
#include <type_traits>

#include "../version.h"
#include "ports.h"

namespace qol::contracts {

// game 层多模块符号解析的插件侧入口（ARCHITECTURE.md §3.3）。
//
// 插件不得 include game/，需要外挂库（如 libi4ext）符号时经本端口取地址：
// - function_address：按 soname 定位已加载模块，用 ELF .dynsym 解析具名 FUNC，
//   返回绝对地址；未加载/未命中/非 STT_FUNC/不在 PT_LOAD 内返回 0。
//   不回退任何版本偏移：跨版本偏移不是兜底，是跳进错误地址。
// - setter_flag_address：解析「置位函数」写入的全局字节地址，用于没有导出符号名的
//   状态 flag（如 libi4ext restart flag）；失败返回 0。
struct QolModuleSymbolPort {
    QolVersion abi_version;
    uintptr_t (*function_address)(const char* module_soname, const char* symbol_name);
    uintptr_t (*setter_flag_address)(const char* module_soname, const char* setter_symbol);
};

static_assert(std::is_standard_layout<QolModuleSymbolPort>::value,
              "QolModuleSymbolPort must remain standard layout");
static_assert(std::is_trivially_copyable<QolModuleSymbolPort>::value,
              "QolModuleSymbolPort must remain trivially copyable");

}  // namespace qol::contracts
