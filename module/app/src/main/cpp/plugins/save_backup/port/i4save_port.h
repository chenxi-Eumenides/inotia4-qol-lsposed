#pragma once

#include <cstddef>
#include <string>

namespace save_backup {
namespace port {
namespace i4save {

// c18q libi4ext 原生 i4save 包端口。游戏线程/主菜单/无活动槽/screen 等安全时机
// 检查由调用方（save_backup usecase）负责；本端口只做符号解析与 ABI 调用。
//
// ABI（libi4ext.so，v1.45 ELF VMA；符号跨 c18q 版本导出，dlsym 按名解析优先，
// dlsym 失败时回退 dl_iterate_phdr 基址 + v1.45 偏移）：
//   int i4transfer_export(uint32_t slot, const char* dir, char* error, size_t error_cap);
//       // 0xf154c；成功返回 1，dir 下生成 export_slot{slot+1}.i4save
//   int i4transfer_import(uint32_t slot, const char* dir, const char* key, size_t key_len,
//                         char* error, size_t error_cap);
//       // 0xf1cc8；key = HubSave_GetKey() 原串，key_len = strnlen(key, 64) 不含 NUL；
//       // key 为空/长度 0/>=64 失败；成功返回 1，dir 下放 import_slot{slot+1}.i4save
//   restart flag：base+0x279180（v1.45 .bss），import 成功后置 1，模块负责清 0。

// 测试注入：传入 ops 后全部调用走 mock；传 nullptr 恢复内置 dlfcn 实现。
struct Ops {
    bool (*available)();
    bool (*export_package)(int slot, const std::string& dir, std::string& err);
    bool (*import_package)(int slot, const std::string& dir, const char* key, std::string& err);
    bool (*clear_restart_flag)();
};
void set_ops_for_test(const Ops* ops);

// libi4ext.so 已加载且 ABI 入口可解析。
bool available();
// dir 必须是已存在目录；成功后 export_slot{slot+1}.i4save 位于 dir 下。
bool export_package(int slot, const std::string& dir, std::string& err);
// key 为 HubSave_GetKey() 原串；key_len 由本端口按 strnlen(key, 64) 计算。
bool import_package(int slot, const std::string& dir, const char* key, std::string& err);
// 清 libi4ext restart flag（base+0x279180 写 0）；不可解析/写失败返回 false。
bool clear_restart_flag();

}  // namespace i4save
}  // namespace port
}  // namespace save_backup
