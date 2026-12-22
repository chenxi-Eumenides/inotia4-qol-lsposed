#include "i4save_port.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <mutex>
#include <string>

#include "plugins/save_backup/log.h"

namespace save_backup {
namespace port {
namespace i4save {
namespace {

constexpr const char* kLibName = "libi4ext.so";
constexpr const char* kExportSymbol = "i4transfer_export";
constexpr const char* kImportSymbol = "i4transfer_import";
// restart flag 无导出符号名，由置位函数的写入指令派生地址。
constexpr const char* kRestartSetterSymbol = "i4transfer_require_restart";
constexpr size_t kMaxKeyLen = 64;
constexpr size_t kErrBufBytes = 256;

// 符号跨 c18q 版本稳定导出（v1.0/v1.3/v1.45/v1.52 均有 T i4transfer_export/import）；
// 版本偏移不稳定，v1.45→v1.52 全部漂移，因此不保留任何偏移兜底。
using ExportFn = int (*)(uint32_t, const char*, char*, size_t);
using ImportFn = int (*)(uint32_t, const char*, const char*, size_t, char*, size_t);

std::mutex g_mutex;
const Ops* g_ops = nullptr;
ModuleSymbols g_symbols{};
bool g_symbols_ready = false;

ExportFn resolve_export() {
    if (!g_symbols_ready || g_symbols.function_address == nullptr) return nullptr;
    return reinterpret_cast<ExportFn>(g_symbols.function_address(kLibName, kExportSymbol));
}

ImportFn resolve_import() {
    if (!g_symbols_ready || g_symbols.function_address == nullptr) return nullptr;
    return reinterpret_cast<ImportFn>(g_symbols.function_address(kLibName, kImportSymbol));
}

bool ops_active() { return g_ops != nullptr; }

}  // namespace

void set_ops_for_test(const Ops* ops) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_ops = ops;
}

void set_module_symbols(const ModuleSymbols* symbols) {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (symbols == nullptr) {
        g_symbols = ModuleSymbols{};
        g_symbols_ready = false;
        return;
    }
    g_symbols = *symbols;
    g_symbols_ready = symbols->function_address != nullptr;
}

bool available() {
    if (ops_active()) return g_ops->available();
    return resolve_export() != nullptr && resolve_import() != nullptr;
}

std::vector<std::string> import_file_names(int slot) {
    if (slot < 0 || slot > 2) return {};
    const std::string n = std::to_string(slot + 1);
    // 同一份 payload 同时落到两种已验证的原生命名：1.59 读 slot{N}.i4save，
    // 旧版读 import_slot{N}.i4save；各版本只打开自己认识的文件，不按变体/版本分支。
    return {"slot" + n + ".i4save", "import_slot" + n + ".i4save"};
}

bool export_package(int slot, const std::string& dir, std::string& err) {
    if (ops_active()) return g_ops->export_package(slot, dir, err);
    const ExportFn fn = resolve_export();
    if (fn == nullptr) {
        err = "libi4ext not loaded";
        return false;
    }
    if (slot < 0 || slot > 2 || dir.empty()) {
        err = "bad i4save export argument";
        return false;
    }
    char errbuf[kErrBufBytes] = {0};
    const int rc = fn(static_cast<uint32_t>(slot), dir.c_str(), errbuf, sizeof(errbuf));
    if (rc != 1) {
        errbuf[sizeof(errbuf) - 1] = '\0';
        err = std::string("rc=") + std::to_string(rc) +
              (errbuf[0] != '\0' ? std::string(" ") + errbuf : std::string());
        return false;
    }
    return true;
}

bool import_package(int slot, const std::string& dir, const char* key, std::string& err) {
    if (ops_active()) return g_ops->import_package(slot, dir, key, err);
    const ImportFn fn = resolve_import();
    if (fn == nullptr) {
        err = "libi4ext not loaded";
        return false;
    }
    if (slot < 0 || slot > 2 || dir.empty()) {
        err = "bad i4save import argument";
        return false;
    }
    // key = HubSave_GetKey() 原串；key_len = strnlen(key, 64)，不含 NUL；
    // key 为空/长度 0/>=64 失败（原生函数约定）。
    const size_t key_len = key != nullptr ? strnlen(key, kMaxKeyLen) : 0;
    if (key == nullptr || key_len == 0 || key_len >= kMaxKeyLen) {
        err = "i4save key invalid";
        return false;
    }
    char errbuf[kErrBufBytes] = {0};
    const int rc =
        fn(static_cast<uint32_t>(slot), dir.c_str(), key, key_len, errbuf, sizeof(errbuf));
    if (rc != 1) {
        errbuf[sizeof(errbuf) - 1] = '\0';
        err = std::string("rc=") + std::to_string(rc) +
              (errbuf[0] != '\0' ? std::string(" ") + errbuf : std::string());
        return false;
    }
    return true;
}

bool clear_restart_flag() {
    if (ops_active()) return g_ops->clear_restart_flag();
    // restart flag 没有导出符号名：由 i4transfer_require_restart 的 adrp+strb 形态派生
    // 绝对地址（game 层解码并校验归属该模块）。解析失败不回退版本偏移。
    if (!g_symbols_ready || g_symbols.flag_address == nullptr) return false;
    const uintptr_t flag_addr = g_symbols.flag_address(kLibName, kRestartSetterSymbol);
    if (flag_addr == 0) return false;
    const long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) return false;
    const uintptr_t page_addr = flag_addr & ~(static_cast<uintptr_t>(page) - 1);
    if (::mprotect(reinterpret_cast<void*>(page_addr), static_cast<size_t>(page),
                   PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    // 置位函数用 strb（字节写），清零也只写该字节，避免覆盖相邻状态。
    *reinterpret_cast<volatile uint8_t*>(flag_addr) = 0;
    return true;
}

}  // namespace i4save
}  // namespace port
}  // namespace save_backup
