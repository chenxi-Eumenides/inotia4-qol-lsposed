#include "game/adapter_ports/module_symbol_port.h"

#include <cstdint>
#include <cstring>

#include "game/symbols/module_symbol_registry.h"

namespace qol::game {
namespace {

// ARM64 指令解码：只识别「置位函数把 1 写进全局字节」这一固定形态
// （adrp xD, page; ...; strb wT, [xD, #imm]）。用于没有导出符号名的状态 flag。
constexpr uint32_t kAdrpMask = 0x9F000000;
constexpr uint32_t kAdrpOp = 0x90000000;
constexpr uint32_t kStrbMask = 0xFFC00000;
constexpr uint32_t kStrbOp = 0x39000000;
constexpr uint32_t kMaxScanInsns = 8;

bool is_adrp(uint32_t insn) { return (insn & kAdrpMask) == kAdrpOp; }
bool is_strb(uint32_t insn) { return (insn & kStrbMask) == kStrbOp; }
uint32_t rd_of(uint32_t insn) { return insn & 0x1Fu; }
uint32_t rn_of(uint32_t insn) { return (insn >> 5) & 0x1Fu; }
uint32_t imm12_of(uint32_t insn) { return (insn >> 10) & 0xFFFu; }

uintptr_t adrp_page(uintptr_t pc, uint32_t insn) {
    const int64_t immlo = static_cast<int64_t>((insn >> 29) & 0x3u);
    const int64_t immhi = static_cast<int64_t>((insn >> 5) & 0x7FFFFu);
    int64_t imm = (immhi << 2) | immlo;
    if ((imm & (int64_t(1) << 20)) != 0) imm -= (int64_t(1) << 21);  // 21-bit signed
    return (pc & ~uintptr_t(0xFFF)) + static_cast<uintptr_t>(imm << 12);
}

// 返回 setter 写入的字节地址；形态不符返回 0。调用方须再校验地址归属模块。
uintptr_t decode_setter_flag(uintptr_t function) {
    if (function == 0) return 0;
    uint32_t insns[kMaxScanInsns] = {};
    std::memcpy(insns, reinterpret_cast<const void*>(function), sizeof(insns));
    uint32_t page_reg = 0;
    uintptr_t page = 0;
    bool have_adrp = false;
    for (uint32_t i = 0; i < kMaxScanInsns; ++i) {
        if (is_adrp(insns[i])) {
            page_reg = rd_of(insns[i]);
            page = adrp_page(function + static_cast<uintptr_t>(i) * 4u, insns[i]);
            have_adrp = true;
            continue;
        }
        if (!have_adrp) continue;
        if (is_strb(insns[i]) && rn_of(insns[i]) == page_reg) {
            return page + imm12_of(insns[i]);
        }
    }
    return 0;
}

uintptr_t module_function_address(const char* module_soname, const char* symbol_name) {
    return symbols::module_function(module_soname, symbol_name);
}

uintptr_t module_setter_flag_address(const char* module_soname, const char* setter_symbol) {
    const uintptr_t function = symbols::module_function(module_soname, setter_symbol);
    if (function == 0) return 0;
    const uintptr_t flag = decode_setter_flag(function);
    if (flag == 0) return 0;
    // 派生地址必须落在该模块自己的 PT_LOAD 映像内，避免形态误判后写坏其他映射。
    if (!symbols::module_address_contains(module_soname, flag)) return 0;
    return flag;
}

const contracts::QolModuleSymbolPort kPort{
    contracts::kQolPortModuleSymbolVersion,
    &module_function_address,
    &module_setter_flag_address,
};

}  // namespace

const contracts::QolModuleSymbolPort& module_symbol_port() { return kPort; }

}  // namespace qol::game
