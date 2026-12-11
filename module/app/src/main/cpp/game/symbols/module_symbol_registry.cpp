#include "game/symbols/module_symbol_registry.h"

#include <cstddef>
#include <cstring>
#include <mutex>

#include "game/symbols/module_locator.h"
#include "game/symbols/symbol_resolver.h"

namespace qol::game::symbols {
namespace {

constexpr uint32_t kMaxModules = 8;
constexpr size_t kMaxSonameBytes = 64;

struct ModuleSlot {
    bool used = false;
    char soname[kMaxSonameBytes] = {};
    LoadedModule module;
    // 每个模块一个解析器实例：SymbolResolver 每次实例只 attach 一次，
    // 多模块必须分开持有，不能复用同一个实例换 base。
    SymbolResolver resolver;
};

ModuleSlot g_slots[kMaxModules];
std::mutex g_mutex;

bool fits(const char* soname) {
    if (soname == nullptr || soname[0] == '\0') return false;
    return std::strlen(soname) < kMaxSonameBytes;
}

// 调用方持有 g_mutex。
ModuleSlot* find_slot(const char* soname) {
    for (auto& slot : g_slots) {
        if (slot.used && std::strcmp(slot.soname, soname) == 0) return &slot;
    }
    return nullptr;
}

// 调用方持有 g_mutex。只在模块确实已加载时占槽：未加载不缓存否定结果，
// libi4ext 由游戏在流程中延迟加载，启动早期查不到属正常状态。
ModuleSlot* insert_slot(const char* soname, const LoadedModule& module) {
    for (auto& slot : g_slots) {
        if (slot.used) continue;
        const size_t len = std::strlen(soname);
        slot.used = true;
        std::memcpy(slot.soname, soname, len);
        slot.soname[len] = '\0';
        slot.module = module;
        return &slot;
    }
    return nullptr;
}

// 调用方持有 g_mutex。命中缓存直接返回；未命中时定位模块并占槽。
ModuleSlot* acquire_slot_locked(const char* soname) {
    if (!fits(soname)) return nullptr;
    if (ModuleSlot* slot = find_slot(soname)) return slot;
    LoadedModule module;
    if (!find_loaded_module(soname, &module)) return nullptr;
    return insert_slot(soname, module);
}

}  // namespace

uintptr_t module_function(const char* soname, const char* symbol_name) {
    if (!fits(soname) || symbol_name == nullptr || symbol_name[0] == '\0') return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    ModuleSlot* slot = acquire_slot_locked(soname);
    if (slot == nullptr) return 0;
    if (!slot->resolver.attached()) slot->resolver.attach(slot->module.base);
    if (!slot->resolver.attached()) return 0;
    const uintptr_t offset = slot->resolver.resolveFunctionByName(symbol_name);
    return offset != 0 ? slot->module.base + offset : 0;
}

bool module_base(const char* soname, uintptr_t* out_base) {
    if (!fits(soname) || out_base == nullptr) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    ModuleSlot* slot = acquire_slot_locked(soname);
    if (slot == nullptr) return false;
    *out_base = slot->module.base;
    return true;
}

bool module_address_contains(const char* soname, uintptr_t address) {
    if (!fits(soname)) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    ModuleSlot* slot = acquire_slot_locked(soname);
    if (slot == nullptr) return false;
    return address >= slot->module.base && address < slot->module.end;
}

void reset_module_registry_for_test() {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& slot : g_slots) {
        slot.used = false;
        slot.soname[0] = '\0';
        slot.module = LoadedModule{};
        slot.resolver = SymbolResolver{};
    }
}

}  // namespace qol::game::symbols
