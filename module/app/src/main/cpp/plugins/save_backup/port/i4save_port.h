#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace save_backup {
namespace port {
namespace i4save {

// c18q libi4ext 原生 i4save 包端口。游戏线程/主菜单/无活动槽/screen 等安全时机
// 检查由调用方（save_backup usecase）负责；本端口只做符号解析与 ABI 调用。
//
// 符号解析：不持有版本偏移，也不 dlopen/dlsym。save_backup 插件在 install 期把
// contracts QolModuleSymbolPort 的两个入口经 set_module_symbols 注入，本端口按
// soname + ELF 导出名解析：
//   int i4transfer_export(uint32_t slot, const char* dir, char* error, size_t error_cap);
//       成功返回 1，dir 下生成游戏当前版本命名的 .i4save（旧版 export_slot{N}.i4save，
//       1.59 为 slot{N}.i4save）；模块不按版本猜名字，导出后扫描目录取实际产物。
//   int i4transfer_import(uint32_t slot, const char* dir, const char* key, size_t key_len,
//                         char* error, size_t error_cap);
//       key = HubSave_GetKey() 原串，key_len = strnlen(key, 64) 不含 NUL；
//       key 为空/长度 0/>=64 失败；成功返回 1，从 dir 下读取原生命名对应的 .i4save
//       （旧版 import_slot{N}.i4save，1.59 为 slot{N}.i4save）。
// restart flag 无导出符号名：由 i4transfer_require_restart 的 adrp+strb 形态派生地址，
// import 成功后置 1，模块负责清 0。解析失败一律返回 false，不回退版本偏移。

// 插件侧符号解析注入（生命周期：install 期设置，卸载传 nullptr）。
struct ModuleSymbols {
    uintptr_t (*function_address)(const char* module_soname, const char* symbol_name);
    uintptr_t (*flag_address)(const char* module_soname, const char* setter_symbol);
};
void set_module_symbols(const ModuleSymbols* symbols);

// 测试注入：传入 ops 后全部调用走 mock；传 nullptr 恢复注入的符号解析实现。
struct Ops {
    bool (*available)();
    bool (*export_package)(int slot, const std::string& dir, std::string& err);
    bool (*import_package)(int slot, const std::string& dir, const char* key, std::string& err);
    bool (*clear_restart_flag)();
};
void set_ops_for_test(const Ops* ops);

// libi4ext.so 已加载且 ABI 入口可解析。
bool available();
// 返回原生 i4transfer_import 可能读取的临时包文件名（slot 从 0 起，文件名用 slot+1）。
// 旧版为 import_slot{N}.i4save，1.59 为 slot{N}.i4save；导入时同一份 payload 写到全部
// 候选名，由原生入口按自身实现读取，不依赖版本查表。调用后由调用方清理全部候选文件。
std::vector<std::string> import_file_names(int slot);
// dir 必须是已存在目录；成功后游戏在 dir 下生成 .i4save，文件名以实际产出为准。
bool export_package(int slot, const std::string& dir, std::string& err);
// key 为 HubSave_GetKey() 原串；key_len 由本端口按 strnlen(key, 64) 计算。
bool import_package(int slot, const std::string& dir, const char* key, std::string& err);
// 清 libi4ext restart flag（由 i4transfer_require_restart 派生地址后写 0）；
// 不可解析/写失败返回 false。
bool clear_restart_flag();

}  // namespace i4save
}  // namespace port
}  // namespace save_backup
