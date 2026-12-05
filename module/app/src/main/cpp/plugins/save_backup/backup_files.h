#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "bundle.h"

namespace qol::features::save_backup {

// 导出侧需要备份的文件类别。删槽参与者先登记，删除行为在后续批次接入。
enum class BackupFileKind : uint8_t {
    kOriginalDat = 0,
    kModuleSidecar = 1,
    kWarehouseCompanion = 2,
};

struct CollectedDat {
    std::vector<uint8_t> plain;  // 已把块0槽字节归一化为 0xFF；decrypt_failed 时为原始密文字节
    int map_id = 0;
    long long save_time = 0;
    int save_version = 0;
    int hero_level = -1;
    int hero_index = -1;
    int class_idx = -1;
    // 解密读取失败降级：plain 持有 save{slot}.dat 原始密文字节，meta 侧置 dat_cipher=1；
    // 导入侧对 dat_cipher=1 整包拒绝，密文不会回写存档目录。
    bool decrypt_failed = false;
};

struct CollectedSidecar {
    enum class State : uint8_t { kAbsent = 0, kPresent = 1 };
    State state = State::kAbsent;
    std::vector<uint8_t> bytes;
};

struct CollectedWarehouse {
    std::vector<::save_backup::WarehouseFile> files;
};

struct CollectedC18NativeBag {
    bool present = false;
    ::save_backup::C18NativeBagImage image;
};

// C18Q 三类伴生文件（.i4sum / gems / prefix）的导出侧收集结果。
// bytes 按原始字节保存，不做格式解析；has_* 为 0 字节文件也置位的簿记。
// 收集不按游戏变体过滤（文件存在就备份）；managed 由实际收集结果决定：
// 三类全空时 managed=false（不生成 managed 段，导入不删目标），任一类非空时 managed=true。
struct CollectedC18Q {
    bool managed = false;
    bool has_i4sum = false;
    std::vector<uint8_t> i4sum;
    bool has_gems = false;
    std::vector<uint8_t> gems;
    std::vector<::save_backup::C18QCompanionFile> prefix;
};

struct SlotSnapshot {
    CollectedDat dat;
    CollectedSidecar module;
    CollectedWarehouse warehouse;
    CollectedC18NativeBag c18_native_bag;
    CollectedC18Q c18q;
};

// 每类文件的登记项：id、meta 状态字段、是否参与 checksum、是否参与删槽（后续批次消费）。
struct BackupFileClass {
    BackupFileKind kind;
    const char* id;
    const char* meta_state_field;
    bool checksum_participates;
    bool delete_participates;
};

const BackupFileClass* backup_file_classes(size_t* count);

// 合法 wh4 伴生文件名（不含目录），按名升序；排除 .tmp/.wh-tmp 与非普通文件。
std::vector<std::string> list_warehouse_companions(const std::string& save_dir, int slot);

// 该槽在 dataDir 根目录下实际存在的 C18 原生背包文件（绝对路径），按 C18Lwh→C18Lbag 顺序。
// 共享 dataDir/C18Lbag.dat 是游戏 selector 的全局 fallback，不属于任何单槽，故意不包含：
// 删单槽不能删它。
std::vector<std::string> list_c18_native_bag_files(const std::string& data_dir, int slot);

// 该槽的 C18Q prefix 伴生文件（绝对路径），按名升序、仅普通文件。
// 边界用 `prefix{slot}.`（含结尾点），prefix10.* 不会命中 slot1；名字还须通过
// valid_c18q_prefix_name（bundle 编码的前置条件），不合法的名字不是本模块管理的伴生文件。
std::vector<std::string> list_c18q_prefix_files(const std::string& data_dir, int slot);

// 删槽需要一并删除的 C18Q 伴生文件（绝对路径，仅实际存在的）：.i4sum、gems、prefix 文件。
// save_dir/data_dir 不可得时对应类别为空；不存在的文件不算删除目标。
std::vector<std::string> list_c18q_delete_files(const std::string& save_dir,
                                                const std::string& data_dir, int slot);

// 收集一个槽的全部可备份文件；失败时 err 为现有导出错误串。
bool collect_slot_snapshot(int slot, SlotSnapshot& out, std::string& err);

// 插件内部桥接：游戏/存储/文件原语由 feature.cpp 提供，保证导出与导入共用同一实现。
struct BackupFilesSource {
    bool (*read_original_dat)(int32_t slot, CollectedDat& out, std::string& err);
    bool (*read_module_sidecar)(int32_t slot, CollectedSidecar& out, std::string& err);
    bool (*locate_save_directory)(std::string& out);
    bool (*read_file_bytes)(const std::string& path, std::vector<uint8_t>& out);
    bool (*encrypt_available)();
    const char* (*save_hub_key)();
    int (*encrypt_process)(void* data, int32_t len, int32_t mode, const char* key);
    bool (*get_data_directory)(std::string& out);
};
void backup_files_bind_source(const BackupFilesSource& source);

}  // namespace qol::features::save_backup
