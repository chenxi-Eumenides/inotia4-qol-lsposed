#pragma once

#include <cstdint>

// 多模块符号解析（ARCHITECTURE.md §3.3：符号解析收口在 game 层）。
//
// 与 game/access/game_access.cpp 的 g_resolver 分工：
// - g_resolver 只服务 libgame（既有 100+ 调用点保持不动）；
// - 本注册表按调用方指定的 soname 惰性 attach 任意已加载模块，服务 libi4ext 等外挂库。
//
// 语义约定：
// - 调用方必须显式指定模块名；不做跨库自动搜索。同名符号在不同库中语义不同，
//   自动搜索会把 miss 变成静默的错误命中（libgame 导出 6000+ 符号）。
// - 模块名写死、地址不写死：模块在运行期按 soname 定位，未加载时不缓存否定结果。
// - 具名函数只接受 ELF 动态符号表解析结果，不回退任何版本偏移；跨版本偏移不是兜底，
//   是跳进错误地址（v1.52 的 i4dr_phase 偏移 0x71f10 落在 .eh_frame 上，实测 SIGSEGV）。
namespace qol::game::symbols {

// 已加载模块的具名函数绝对地址；未加载、未命中、非 STT_FUNC 或不在 PT_LOAD 内返回 0。
uintptr_t module_function(const char* soname, const char* symbol_name);

// 已加载模块的 load bias；未加载返回 false。
bool module_base(const char* soname, uintptr_t* out_base);

// address 是否落在该模块的 PT_LOAD 映像范围内（[base, end)）。未加载返回 false。
// 供由指令派生的地址（如无符号名 flag）在写入前做归属校验。
bool module_address_contains(const char* soname, uintptr_t address);

// 清空注册表缓存（Host 测试与进程级重置用）。
void reset_module_registry_for_test();

}  // namespace qol::game::symbols
