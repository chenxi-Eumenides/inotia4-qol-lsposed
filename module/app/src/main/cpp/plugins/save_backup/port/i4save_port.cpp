#include "i4save_port.h"

#include <dlfcn.h>
#include <link.h>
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
// v1.45 ELF VMA 偏移；dlsym 失败时的兜底解析目标。
constexpr uintptr_t kExportVma = 0xf154c;
constexpr uintptr_t kImportVma = 0xf1cc8;
constexpr uintptr_t kRestartFlagVma = 0x279180;
constexpr size_t kMaxKeyLen = 64;
constexpr size_t kErrBufBytes = 256;

// 符号跨 c18q 版本导出（v1.0/v1.3/v1.45 均有 T i4transfer_export/import），
// 符号名解析跨小版本稳定；VMA 偏移只在 v1.45 有效，仅作兜底。
using ExportFn = int (*)(uint32_t, const char*, char*, size_t);
using ImportFn = int (*)(uint32_t, const char*, const char*, size_t, char*, size_t);

std::mutex g_mutex;
const Ops* g_ops = nullptr;
void* g_i4ext_base = nullptr;       // dl_iterate_phdr 解析结果缓存（load bias）
bool g_base_resolved = false;

// dl_iterate_phdr 回调：匹配 libi4ext.so 的尾部名字，取 load bias 与最小 p_vaddr。
// runtime address = bias + (vma - min_p_vaddr)；本库 min p_vaddr=0，等价 bias + vma。
int phdr_cb(struct dl_phdr_info* info, size_t /*size*/, void* out) {
    const char* name = info->dlpi_name != nullptr ? info->dlpi_name : "";
    const char* base_name = std::strrchr(name, '/');
    base_name = base_name != nullptr ? base_name + 1 : name;
    if (std::strcmp(base_name, kLibName) != 0) return 0;
    uintptr_t min_vaddr = ~uintptr_t(0);
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        if (info->dlpi_phdr[i].p_type != PT_LOAD) continue;
        const uintptr_t vaddr = info->dlpi_phdr[i].p_vaddr;
        if (vaddr < min_vaddr) min_vaddr = vaddr;
    }
    if (min_vaddr == ~uintptr_t(0)) return 0;
    *static_cast<void**>(out) =
        reinterpret_cast<void*>(static_cast<uintptr_t>(info->dlpi_addr) - min_vaddr);
    return 1;
}

void* resolve_base() {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_base_resolved) return g_i4ext_base;
    void* base = nullptr;
    dl_iterate_phdr(phdr_cb, &base);
    g_i4ext_base = base;
    g_base_resolved = true;
    return g_i4ext_base;
}

void* resolve_symbol(const char* name) { return dlsym(RTLD_DEFAULT, name); }

ExportFn resolve_export() {
    if (void* sym = resolve_symbol("i4transfer_export")) {
        return reinterpret_cast<ExportFn>(sym);
    }
    void* base = resolve_base();
    if (base == nullptr) return nullptr;
    return reinterpret_cast<ExportFn>(reinterpret_cast<uintptr_t>(base) + kExportVma);
}

ImportFn resolve_import() {
    if (void* sym = resolve_symbol("i4transfer_import")) {
        return reinterpret_cast<ImportFn>(sym);
    }
    void* base = resolve_base();
    if (base == nullptr) return nullptr;
    return reinterpret_cast<ImportFn>(reinterpret_cast<uintptr_t>(base) + kImportVma);
}

bool ops_active() { return g_ops != nullptr; }

}  // namespace

void set_ops_for_test(const Ops* ops) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_ops = ops;
}

bool available() {
    if (ops_active()) return g_ops->available();
    return resolve_export() != nullptr && resolve_import() != nullptr;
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
    // restart flag 无符号名，只能按 v1.45 .bss VMA 偏移定位；页对齐后 mprotect(RW)
    // 兜底（.bss 本身已 RW），写入 0。
    void* base = resolve_base();
    if (base == nullptr) return false;
    const uintptr_t flag_addr =
        reinterpret_cast<uintptr_t>(base) + kRestartFlagVma;
    const long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) return false;
    const uintptr_t page_addr = flag_addr & ~(static_cast<uintptr_t>(page) - 1);
    if (::mprotect(reinterpret_cast<void*>(page_addr), static_cast<size_t>(page),
                   PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    *reinterpret_cast<volatile uint32_t*>(flag_addr) = 0;
    return true;
}

}  // namespace i4save
}  // namespace port
}  // namespace save_backup
