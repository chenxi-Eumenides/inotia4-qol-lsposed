#pragma once

#include <cstdint>

// 已加载模块定位（ARCHITECTURE.md §3.3：game 层负责符号解析）。
// 只按 soname 定位模块与地址范围，不解析任何符号；符号解析见 module_symbol_registry。
// 不用 dlopen/dlsym：Android linker namespace 隔离下 dlopen 会加载独立副本，
// dlsym(RTLD_NOLOAD) 对游戏自身 namespace 加载的库不可见（c18q 测试7 实证）。
namespace qol::game::symbols {

struct LoadedModule {
    uintptr_t base = 0;    // load bias：dlpi_addr - 最小 PT_LOAD p_vaddr。
    uintptr_t end = 0;     // base + max(p_vaddr + p_memsz)，即模块映像上界（不含）。
};

// 按完整 basename 匹配已加载模块（如 "libi4ext.so"）。
// runtime address = base + (vma - 最小 PT_LOAD p_vaddr)；libgame/libi4ext 的最小 p_vaddr 为 0，
// 等价于 dlpi_addr。未加载返回 false 且 out 清零，不缓存否定结果（libi4ext 由游戏在流程中
// 延迟加载，模块启动时可能尚未出现在 phdr 列表）。
bool find_loaded_module(const char* soname, LoadedModule* out);

}  // namespace qol::game::symbols
