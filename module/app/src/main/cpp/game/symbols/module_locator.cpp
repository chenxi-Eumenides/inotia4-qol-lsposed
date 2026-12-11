#include "game/symbols/module_locator.h"

#include <elf.h>
#include <link.h>

#include <cstddef>
#include <cstring>

namespace qol::game::symbols {
namespace {

struct FindContext {
    const char* soname;
    LoadedModule module;
};

// dl_iterate_phdr 回调：basename 精确匹配，取 load bias 与 PT_LOAD 映像上界。
int find_module_cb(struct dl_phdr_info* info, size_t /*size*/, void* raw) {
    auto* ctx = static_cast<FindContext*>(raw);
    if (ctx == nullptr || ctx->soname == nullptr || info == nullptr) return 0;
    const char* name = info->dlpi_name != nullptr ? info->dlpi_name : "";
    const char* base_name = std::strrchr(name, '/');
    base_name = base_name != nullptr ? base_name + 1 : name;
    if (std::strcmp(base_name, ctx->soname) != 0) return 0;
    uintptr_t min_vaddr = ~uintptr_t(0);
    uintptr_t max_end_vaddr = 0;
    uint32_t load_count = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        if (info->dlpi_phdr[i].p_type != PT_LOAD) continue;
        const uintptr_t vaddr = static_cast<uintptr_t>(info->dlpi_phdr[i].p_vaddr);
        const uintptr_t end_vaddr = vaddr + static_cast<uintptr_t>(info->dlpi_phdr[i].p_memsz);
        if (vaddr < min_vaddr) min_vaddr = vaddr;
        if (end_vaddr > max_end_vaddr) max_end_vaddr = end_vaddr;
        ++load_count;
    }
    if (load_count == 0 || min_vaddr == ~uintptr_t(0)) return 0;
    const uintptr_t base = static_cast<uintptr_t>(info->dlpi_addr) - min_vaddr;
    if (base == 0) return 0;
    ctx->module.base = base;
    ctx->module.end = base + max_end_vaddr;
    return 1;  // 命中即停止遍历：同名库只取第一个（Android 下每个 soname 至多一个实例）。
}

}  // namespace

bool find_loaded_module(const char* soname, LoadedModule* out) {
    if (soname == nullptr || soname[0] == '\0' || out == nullptr) return false;
    *out = LoadedModule{};
    FindContext ctx{soname, LoadedModule{}};
    dl_iterate_phdr(find_module_cb, &ctx);
    if (ctx.module.base == 0) return false;
    *out = ctx.module;
    return true;
}

}  // namespace qol::game::symbols
