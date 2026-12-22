#include "transactions.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <cerrno>

#include "contracts/result.h"
#include "plugins/save_backup/backup_files.h"
#include "plugins/save_backup/bundle.h"
#include "plugins/save_backup/feature.h"
#include "plugins/save_backup/log.h"
#include "plugins/save_backup/persistence/persistence.h"
#include "plugins/save_backup/port/i4save_port.h"
#include "plugins/save_backup/port/save_port.h"
#include "plugins/save_backup/rollback.h"
#include "plugins/save_backup/state/state.h"
#include "plugins/save_backup/api/json_codec.h"
#include "plugins/save_backup/usecases/meta_backfill.h"

#if defined(QOL_STORE_TEST_SEAMS)
namespace qol::infra::store {
int unlink_with_test_seam(const char* path);
}  // namespace qol::infra::store
#endif

namespace save_backup {
namespace usecases {
namespace transaction {
namespace {

#define SB_LOG(...) SAVE_BACKUP_LOG_INFO(__VA_ARGS__)
#define SB_LOG_WARN(...) SAVE_BACKUP_LOG_WARN(__VA_ARGS__)

using save_backup::persistence::copy_file;
using save_backup::persistence::copy_file_replacing;
using save_backup::persistence::ends_with;
using save_backup::persistence::ensure_dir;
using save_backup::persistence::file_exists;
using save_backup::persistence::file_name_of;
using save_backup::persistence::find_by_checksum;
using save_backup::persistence::local_stamp;
using save_backup::persistence::next_transaction_id;
using save_backup::persistence::read_file_bytes;
using save_backup::persistence::remove_file;
using save_backup::persistence::write_file_bytes_atomic;

constexpr const char* kRollbackDirName = ".rollback";

std::string result_error(const char* message) {
    return save_backup::api::result_error(save_backup::state::snapshot().sdk, message);
}

bool backup_dir(std::string& out) {
    return save_backup::persistence::backup_dir(save_backup::state::snapshot().external_dir, out);
}

int locate_save_directory_at(const std::string& data_dir, std::string& out) {
    if (data_dir.empty()) return 1;
    const char* key = save_backup::port::hub_key();
    return save_backup::persistence::locate_save_directory(data_dir, key != nullptr ? key : "", out)
               ? 0
               : 1;
}

int locate_save_directory(std::string& out) {
    return locate_save_directory_at(save_backup::state::snapshot().data_dir, out);
}

bool read_target_c18_layout(save_backup::C18NativeBagLayout& out, std::string& version_label,
                            std::string& err) {
    out = save_backup::C18NativeBagLayout::kNotC18;
    version_label.clear();
    const auto ctx = save_backup::state::snapshot();
    qol::contracts::QolGameIdentity identity{};
    if (ctx.game == nullptr || ctx.game->game_identity.read == nullptr ||
        !qol::contracts::succeeded(ctx.game->game_identity.read(&identity)) ||
        identity.series_name == nullptr || identity.version_label == nullptr) {
        err = "game identity unavailable";
        return false;
    }
    const bool identity_is_c18 = std::strcmp(identity.series_name, "c18") == 0;
    const bool c18_candidate =
        identity_is_c18 ||
        (ctx.game->target.has_capability != nullptr &&
         ctx.game->target.has_capability(
             qol::contracts::kQolTargetCapabilityC18NativeBagLayoutCandidate) != 0);
    if (!c18_candidate) return true;
    if (!identity_is_c18 || identity.known == 0) {
        SB_LOG_WARN(
            "C18 import target rejected: reason=identity_not_c18_or_unknown series=%s version=%s known=%d c18_candidate=%d layout=not_evaluated",
            identity.series_name, identity.version_label, static_cast<int>(identity.known),
            c18_candidate ? 1 : 0);
        err = "C18 game version unsupported";
        return false;
    }
    out = save_backup::c18_native_bag_layout(identity.version_label);
    if (out == save_backup::C18NativeBagLayout::kUnknown) {
        SB_LOG_WARN(
            "C18 import target rejected: reason=layout_unknown series=%s version=%s known=%d c18_candidate=%d layout=unknown",
            identity.series_name, identity.version_label, static_cast<int>(identity.known),
            c18_candidate ? 1 : 0);
        err = "C18 game version unsupported";
        return false;
    }
    version_label.assign(identity.version_label);
    return true;
}

// 目标 C18 需要原生背包镜像、但 bundle 没有镜像：删除目标 per-slot C18 文件（槽内
// 只留 bundle 内容）；不再物化空背包文件（空文件不是游戏可读的最小合法结构）。

bool snapshot_c18_target(const std::string& path, bool& existed,
                         std::vector<uint8_t>& previous) {
    existed = false;
    previous.clear();
    struct stat info{};
    if (::lstat(path.c_str(), &info) != 0) return errno == ENOENT;
    if (!S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<uint64_t>(info.st_size) > save_backup::kC18NativeBagMaxImageBytes ||
        !read_file_bytes(path, previous)) {
        return false;
    }
    existed = true;
    return true;
}

int unlink_file(const std::string& path) {
#if defined(QOL_STORE_TEST_SEAMS)
    return qol::infra::store::unlink_with_test_seam(path.c_str());
#else
    return ::unlink(path.c_str());
#endif
}

// c18q i4save 空槽导入：导入前把目标槽的全部 i4 文件整体移入备份目录（rename 优先保
// xattr，EXDEV 退化为 copy+unlink 并 WARN），使 i4transfer_import 内 i4snp_capture_at
// 对目标 saveN.dat 得到 MAIN_ABSENT，跳过旧快照 capture 直接按空槽 apply（先写 orig
// 再导入会让 capture 读到刚写的 orig，i4 属性/xattr 语义丢失）。匹配只按槽号精确拼接
// 的文件名（opendir/readdir，无通配/遍历）；备份名带全局序号前缀，save_dir 与 data_dir
// 的同名 i4 文件不会互相覆盖。QoL sidecar、wh4（saveN.dat.wh4-*）、C18 bag 不属于
// i4 目标，不移。
struct I4TargetMove {
    std::string original;
    std::string backup;
};

bool i4_target_file_name(int slot, const std::string& name) {
    const std::string n = std::to_string(slot);
    if (name == "save" + n + ".dat" || name == "save" + n + ".dat.i4sum") return true;
    if (name.rfind("save" + n + ".dat.tmp-", 0) == 0) return true;  // 避免 i4 recover 捡回
    if (name.rfind(".i4gem-" + n + "-", 0) == 0) return true;       // .blob/.tmp 等临时物
    if (name == "i4_gems_" + n + ".dat") return true;
    if (name.rfind("prefix" + n + ".", 0) == 0) return true;  // a/b 的 .dat/.bind/newrun/old.*
    if (name == "i4_store_purchase_" + n + ".wal") return true;
    if (name == "i4_hud_dmg_" + n + ".dat" || name == "i4_monster_" + n + ".dat") return true;
    return false;
}

bool move_i4_file(const std::string& from, const std::string& to, bool warn_on_exdev) {
    if (::rename(from.c_str(), to.c_str()) == 0) return true;
    if (errno != EXDEV) return false;
    // 跨文件系统 rename 不可用：退化为 copy+unlink。copy 会丢 xattr，但 EXDEV 只可能
    // 发生在 data_dir 与 save_dir 不同 FS 的边界；优先仍走 rename 保 xattr。
    if (copy_file(from, to) && unlink_file(from) == 0) {
        if (warn_on_exdev) {
            SB_LOG_WARN("i4save target move crossed filesystems: %s reason=exdev_copy",
                        from.c_str());
        }
        return true;
    }
    (void)remove_file(to);  // 清理可能写了一半的副本，from 保持原状
    if (warn_on_exdev) {
        SB_LOG_WARN("i4save target exdev move failed: %s reason=exdev_copy", from.c_str());
    }
    return false;
}

bool move_i4save_target_to_backup(int slot, const std::string& save_dir,
                                  const std::string& backup_dir,
                                  std::vector<I4TargetMove>& moved) {
    const size_t first = moved.size();
    DIR* d = ::opendir(save_dir.c_str());
    if (d == nullptr) return false;
    std::vector<std::string> names;
    while (dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        if (i4_target_file_name(slot, name)) names.push_back(name);
    }
    ::closedir(d);
    std::sort(names.begin(), names.end());
    for (const std::string& name : names) {
        const std::string from = save_dir + "/" + name;
        // 备份名带全局序号前缀：save_dir 与 data_dir 可能存在同名 i4 文件（如各自的
        // saveN.dat），裸名备份会互相覆盖、回滚丢文件。moved 在整个移动阶段只增不减，
        // 序号唯一。
        const std::string to =
            backup_dir + "/" + std::to_string(moved.size()) + "-" + name;
        if (!move_i4_file(from, to, true)) {
            // 任一移动失败：本次已移动的逆序移回并从 moved 撤销，调用方只需处理
            // 本调用之前累积的条目。
            for (size_t i = moved.size(); i-- > first;) {
                (void)move_i4_file(moved[i].backup, moved[i].original, false);
            }
            moved.resize(first);
            return false;
        }
        moved.push_back(I4TargetMove{from, to});
    }
    return true;
}

bool restore_i4save_target(const std::vector<I4TargetMove>& moved) {
    bool complete = true;
    for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
        if (!move_i4_file(it->backup, it->original, false)) {
            SB_LOG_WARN("i4save target restore move failed: %s reason=move_failed",
                        it->backup.c_str());
            complete = false;
        }
    }
    return complete;
}

void discard_i4save_target_backup(const std::vector<I4TargetMove>& moved,
                                  const std::string& backup_dir) {
    for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
        if (::unlink(it->backup.c_str()) != 0 && errno != ENOENT) {
            SB_LOG_WARN("i4save target backup discard failed: %s reason=unlink_failed",
                        it->backup.c_str());
        }
    }
    (void)::rmdir(backup_dir.c_str());
}

// c18q 目标导入的 i4 移动备份 RAII：失败路径必须在 slot_operation_release 之前调用
// restore_now()——lease 仍在手时把移走的文件逆序移回；恢复发生在释放之后会与其他槽
// 操作竞争。成功（i4 apply 成功或老存档导入成功）时先 discard 再 commit，析构不再动。
// 析构本身保留为遗漏路径的兜底（此时恢复可能晚于释放，仅为不丢文件）。
// 恢复成功才清理冗余的 rb_dat 回滚副本，恢复失败保留备份目录与 rb_dat 作为证据。
// 仅 c18q 目标 arm：非 c18q 的 dat 恢复仍由 restore_from_rollback 的 rb_dat 副本负责。
struct I4TargetMoveGuard {
    int slot = -1;
    const std::vector<I4TargetMove>* moved = nullptr;
    const std::string* backup_dir_path = nullptr;
    const std::string* rb_dat_path = nullptr;
    bool armed = false;

    void arm(int slot_value, const std::vector<I4TargetMove>& moved_vec,
             const std::string& backup_dir_value, const std::string& rb_dat_value) {
        slot = slot_value;
        moved = &moved_vec;
        backup_dir_path = &backup_dir_value;
        rb_dat_path = &rb_dat_value;
        armed = true;
    }
    void commit() { armed = false; }
    // 失败路径显式恢复：必须在 slot_operation_release / hold_referenced 之前调用。
    void restore_now() {
        if (!armed) return;
        armed = false;
        finish_restore();
    }
    ~I4TargetMoveGuard() {
        if (armed) restore_now();  // 兜底：显式路径遗漏时仍恢复，不丢文件
    }

private:
    void finish_restore() {
        if (moved != nullptr && restore_i4save_target(*moved)) {
            if (rb_dat_path != nullptr) remove_file(*rb_dat_path);
            if (backup_dir_path != nullptr) (void)::rmdir(backup_dir_path->c_str());
            if (moved != nullptr && !moved->empty()) {
                SB_LOG("diag i4save_target_restored slot=%d files=%zu", slot, moved->size());
            }
        } else {
            SB_LOG_WARN("save backup import: slot%d i4save target restore incomplete, "
                        "backup kept at %s reason=i4save_target_restore_failed",
                        slot, backup_dir_path != nullptr ? backup_dir_path->c_str() : "");
        }
    }
};

// 删槽用：目标槽 i4 散文件列表（不含主 saveN.dat——dat 有独立 TrashEntry，重复 rename
// 会失败/重复计数）。save_dir 与 data_dir 都扫描后按全路径去重；匹配只按槽号精确拼接
// 的文件名，缺失跳过。c18q 旧散文件对应版本从未发布，删槽一律清理（所有变体按存在性）。
std::vector<std::string> list_i4_loose_files(int slot, const std::string& save_dir,
                                             const std::string& data_dir) {
    std::vector<std::string> paths;
    const auto scan = [&](const std::string& dir) {
        if (dir.empty()) return;
        DIR* d = ::opendir(dir.c_str());
        if (d == nullptr) return;
        const std::string main_dat = "save" + std::to_string(slot) + ".dat";
        while (dirent* ent = ::readdir(d)) {
            const std::string name = ent->d_name;
            if (name == "." || name == ".." || name == main_dat) continue;
            if (!i4_target_file_name(slot, name)) continue;
            const std::string full = dir + "/" + name;
            if (std::find(paths.begin(), paths.end(), full) == paths.end()) {
                paths.push_back(full);
            }
        }
        ::closedir(d);
    };
    scan(save_dir);
    if (data_dir != save_dir) scan(data_dir);
    return paths;
}

}  // namespace

// ---- 槽操作前置门（P3b-2）----
// import/删槽在首次 dat/warehouse 写删之前 acquire 覆盖受影响槽的 operation lease，
// 跨整个操作与回滚持有；完整回滚结束才 release，回滚失败置 referenced 保留证据。
// 生产无并发 gate 持有者时此门惰性（acquire 即成功即释放，行为不变）。
bool slot_operation_acquire(int slot, SlotOperationGuard* guard) {
    guard->api = nullptr;
    guard->held = false;
    guard->lease = qol::contracts::QolSlotOperationLease{};
    guard->lease.size = sizeof(guard->lease);
    if (save_backup::state::snapshot().sdk == nullptr || save_backup::state::snapshot().sdk->slot_operation == nullptr || save_backup::state::snapshot().owner == 0) return false;
    const auto* api = save_backup::state::snapshot().sdk->slot_operation;
    const QolResult result = api->acquire(api->host_ctx, save_backup::state::snapshot().owner, 1u << slot, &guard->lease);
    if (!qol::contracts::succeeded(result)) return false;
    guard->api = api;
    guard->held = true;
    return true;
}

void slot_operation_release(SlotOperationGuard* guard) {
    if (guard == nullptr || !guard->held) return;
    (void)guard->api->release(guard->api->host_ctx, save_backup::state::snapshot().owner, &guard->lease);
    guard->held = false;
}

void slot_operation_hold_referenced(SlotOperationGuard* guard) {
    // 回滚失败保留证据：置 referenced 后 owner 停用也不释放 lease。
    if (guard == nullptr || !guard->held) return;
    (void)guard->api->set_referenced(guard->api->host_ctx, save_backup::state::snapshot().owner, &guard->lease, 1);
}

// sidecar 容器写入的 lease 显式入口。失败时 *store_touched 指出 primary 是否已提交：
// primary_applied（primary 已写、last-good 失败）为 true，需要回滚恢复；
// unchanged（store 面未写任何文件）为 false，跳过 sidecar 恢复避免误报回滚失败。
bool store_import_container_locked_gate(const SlotOperationGuard& guard, int slot,
                                        const uint8_t* data, size_t size, bool* store_touched) {
    *store_touched = false;
    if (!guard.held) return false;
    qol::contracts::QolSlotOperationApply apply{};
    apply.size = sizeof(apply);
    const QolResult result = guard.api->import_container(guard.api->host_ctx, save_backup::state::snapshot().owner,
                                                         &guard.lease, slot, data,
                                                         static_cast<uint64_t>(size), &apply);
    if (qol::contracts::succeeded(result)) {
        *store_touched = true;
        return true;
    }
    *store_touched =
        apply.apply == static_cast<uint32_t>(qol::contracts::QolSlotOperationApplyState::kPrimaryApplied);
    return false;
}

bool store_delete_slot_locked_gate(const SlotOperationGuard& guard, int slot) {
    if (!guard.held) return false;
    return qol::contracts::succeeded(
        guard.api->delete_container(guard.api->host_ctx, save_backup::state::snapshot().owner, &guard.lease, slot));
}


ContainerStatus classify_container_result(const QolResult& result) {
    if (qol::contracts::succeeded(result)) return ContainerStatus::kOk;
    if (result.code == kQolErrNotFound) return ContainerStatus::kNotFound;
    if (result.code == kQolErrInternal) return ContainerStatus::kCorrupt;
    return ContainerStatus::kOther;
}

ContainerStatus store_read_container(int slot, std::vector<uint8_t>& out) {
    out.clear();
    if (save_backup::state::snapshot().sdk == nullptr || save_backup::state::snapshot().sdk->store.read_container == nullptr) {
        return ContainerStatus::kOther;
    }
    uint32_t size = 0;
    QolResult result = save_backup::state::snapshot().sdk->store.read_container(slot, nullptr, 0, &size);
    if (qol::contracts::succeeded(result)) return ContainerStatus::kOk;
    if (result.code != kQolErrInvalidArgument || size == 0) {
        return classify_container_result(result);
    }
    out.resize(size);
    result = save_backup::state::snapshot().sdk->store.read_container(slot, out.data(), size, &size);
    if (!qol::contracts::succeeded(result)) {
        out.clear();
        return classify_container_result(result);
    }
    out.resize(size);
    return ContainerStatus::kOk;
}

bool store_import_container(int slot, const uint8_t* data, size_t size) {
    return save_backup::state::snapshot().sdk != nullptr && save_backup::state::snapshot().sdk->store.import_container != nullptr &&
           size <= UINT32_MAX &&
           qol::contracts::succeeded(save_backup::state::snapshot().sdk->store.import_container(
               slot, data, static_cast<uint32_t>(size)));
}

ContainerStatus store_delete_slot(int slot) {
    if (save_backup::state::snapshot().sdk == nullptr || save_backup::state::snapshot().sdk->store.delete_slot == nullptr) return ContainerStatus::kOther;
    return classify_container_result(save_backup::state::snapshot().sdk->store.delete_slot(slot));
}



// 导入失败还原：dat 按 .rollback 副本还原；sidecar 仅在本次已改动时经 store 还原为
// 导入前快照（prev_container）。导入前无可用 primary（prev_container_exists=false）时删除该槽 sidecar。
bool preserve_rollback_record(const std::string& path, const uint8_t* data, size_t size) {
    return write_file_bytes_atomic(path, data, size);
}

save_backup::RollbackResult restore_from_rollback(
    int slot, const std::string& dat_path, const std::string& rb_dat, bool dat_existed,
    const std::vector<uint8_t>& prev_container, bool prev_container_exists, bool sidecar_touched,
    const SlotOperationGuard* guard, bool restore_dat = true) {
    save_backup::RollbackResult result;
    if (!restore_dat) {
        // native_import（c18q 空槽导入）的 sidecar/wh/C18 失败回滚：主档已由 i4save 包
        // apply 且必须保留，跳过 dat 还原并视为已恢复，让回滚可完整收尾并清理 rb_dat。
        result.dat_restored = true;
    } else if (dat_existed) {
        result.dat_restored = file_exists(rb_dat) && copy_file_replacing(rb_dat, dat_path);
    } else {
        result.dat_restored = remove_file(dat_path);
    }
    if (sidecar_touched) {
        // 持有 operation lease 时回滚必须走 lease 显式入口：旧无凭据入口在有 operation
        // 期间一律 Busy，回滚会被自己的门挡住。
        bool restore_touched = false;
        const bool sidecar_restored =
            guard != nullptr && guard->held
                ? (prev_container_exists
                       ? store_import_container_locked_gate(*guard, slot, prev_container.data(),
                                                            prev_container.size(), &restore_touched)
                       : store_delete_slot_locked_gate(*guard, slot))
                : (prev_container_exists
                       ? store_import_container(slot, prev_container.data(), prev_container.size())
                       : store_delete_slot(slot) == ContainerStatus::kOk);
        result.sidecar_restored = sidecar_restored;
    }
    if (result.complete()) {
        remove_file(rb_dat);
        return result;
    }

    // 还原不完整时保留已有副本；sidecar 原状只在内存快照中，另写一份记录供人工恢复。
    if (dat_existed && !file_exists(rb_dat)) result.evidence_preserved = false;
    if (!dat_existed && !result.dat_restored) {
        result.evidence_preserved = preserve_rollback_record(rb_dat + ".dat-missing", nullptr, 0) &&
                                    result.evidence_preserved;
    }
    if (sidecar_touched && !result.sidecar_restored) {
        const std::string sidecar_record = rb_dat + ".qol-save";
        if (prev_container_exists) {
            result.evidence_preserved =
                preserve_rollback_record(sidecar_record, prev_container.data(), prev_container.size()) &&
                result.evidence_preserved;
        } else {
            static constexpr char kMissingSidecar[] = "missing\n";
            result.evidence_preserved = preserve_rollback_record(
                                            sidecar_record,
                                            reinterpret_cast<const uint8_t*>(kMissingSidecar),
                                            sizeof(kMissingSidecar) - 1) &&
                                        result.evidence_preserved;
        }
    }
    return result;
}

// ---- 删除事务（trash + index）----

// trash 条目：文件当前所在的临时路径与原始路径。
struct TrashEntry {
    std::string trash_path;
    std::string orig_path;
};

bool write_trash_index(const std::string& index_path, const std::vector<TrashEntry>& entries) {
    std::string text;
    for (const TrashEntry& entry : entries) {
        if (entry.trash_path.empty() || entry.orig_path.empty()) continue;
        text += entry.trash_path;
        text += '\t';
        text += entry.orig_path;
        text += '\n';
    }
    return write_file_bytes_atomic(index_path,
                                   reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

bool parse_trash_index(const std::string& index_path, std::vector<TrashEntry>& out) {
    out.clear();
    std::vector<uint8_t> bytes;
    if (!read_file_bytes(index_path, bytes)) return false;
    const std::string text(bytes.begin(), bytes.end());
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (line.empty()) continue;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab == 0 || tab + 1 >= line.size()) {
            SB_LOG_WARN("delete recovery: invalid index entry in %s reason=invalid_index", index_path.c_str());
            return false;
        }
        const std::string trash_dir = line.substr(0, tab);
        const std::string orig_path = line.substr(tab + 1);
        // 索引由本模块写入；仍校验形状，避免异常内容把文件 rename 到任意路径。
        const auto traverses = [](const std::string& path) {
            return path == ".." || path.rfind("../", 0) == 0 ||
                   path.find("/../") != std::string::npos ||
                   (path.size() >= 3 && path.compare(path.size() - 3, 3, "/..") == 0);
        };
        if (trash_dir.empty() || orig_path.empty() || traverses(trash_dir) ||
            traverses(orig_path) || trash_dir.find("/.sb-trash-") == std::string::npos ||
            file_name_of(orig_path).empty()) {
            SB_LOG_WARN("delete recovery: rejected index entry in %s reason=unsafe_index_entry", index_path.c_str());
            return false;
        }
        out.push_back(TrashEntry{trash_dir + "/" + file_name_of(orig_path), orig_path});
    }
    return true;
}

// 把 trash 中仍存在的文件移回原位（逆序，与移动顺序相反）；目标已存在时跳过并保留 trash。
bool restore_trash_entries(const std::vector<TrashEntry>& entries) {
    bool complete = true;
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        const TrashEntry& entry = *it;
        if (!file_exists(entry.trash_path)) continue;  // 已删除或已移回
        if (file_exists(entry.orig_path)) {
            SB_LOG_WARN("delete recovery: target exists, keep trash file: %s reason=target_exists",
                        entry.orig_path.c_str());
            complete = false;
            continue;
        }
        if (::rename(entry.trash_path.c_str(), entry.orig_path.c_str()) != 0) {
            SB_LOG_WARN("delete recovery: rename back failed: %s reason=rename_failed", entry.trash_path.c_str());
            complete = false;
        }
    }
    return complete;
}

void remove_dir_if_empty(const std::string& dir) {
    if (dir.empty()) return;
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) return;
    bool empty = true;
    while (dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name != "." && name != "..") {
            empty = false;
            break;
        }
    }
    ::closedir(d);
    if (empty) (void)::rmdir(dir.c_str());
}

// 无 index 的 sidecar trash（崩溃在写 index 之前/之后均可识别）：按文件名还原到 saves/。
void recover_orphan_sidecar_trash(const std::string& saves_dir) {
    DIR* d = ::opendir(saves_dir.c_str());
    if (d == nullptr) return;
    std::vector<std::string> dirs;
    while (dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name.rfind(".sb-trash-", 0) != 0) continue;
        dirs.push_back(saves_dir + "/" + name);
    }
    ::closedir(d);
    for (const std::string& trash_dir : dirs) {
        DIR* td = ::opendir(trash_dir.c_str());
        if (td == nullptr) continue;
        std::vector<std::string> names;
        while (dirent* ent = ::readdir(td)) {
            const std::string name = ent->d_name;
            if (name == "." || name == "..") continue;
            if (!file_exists(trash_dir + "/" + name)) continue;
            names.push_back(name);
        }
        ::closedir(td);
        bool complete = true;
        for (const std::string& name : names) {
            const std::string orig = saves_dir + "/" + name;
            if (file_exists(orig)) {
                SB_LOG_WARN("delete recovery: target exists, keep trash file: %s reason=target_exists", orig.c_str());
                complete = false;
                continue;
            }
            if (::rename((trash_dir + "/" + name).c_str(), orig.c_str()) != 0) {
                SB_LOG_WARN("delete recovery: rename back failed: %s reason=rename_failed", orig.c_str());
                complete = false;
            }
        }
        if (complete) remove_dir_if_empty(trash_dir);
    }
}


void recover_deletes() {
    std::lock_guard<std::mutex> lk(save_backup::persistence::file_mutex());
    if (save_backup::state::snapshot().external_dir.empty()) return;
    const std::string backups = save_backup::state::snapshot().external_dir + "/" +
                                save_backup::persistence::kBackupDirName;
    DIR* d = ::opendir(backups.c_str());
    if (d != nullptr) {
        std::vector<std::string> indexes;
        while (dirent* ent = ::readdir(d)) {
            const std::string name = ent->d_name;
            if (name.rfind(".trash-", 0) == 0 && ends_with(name, ".index")) {
                indexes.push_back(backups + "/" + name);
            }
        }
        ::closedir(d);
        std::sort(indexes.begin(), indexes.end());
        for (const std::string& index_path : indexes) {
            std::vector<TrashEntry> entries;
            if (!parse_trash_index(index_path, entries)) {
                SB_LOG_WARN("delete recovery: unreadable index: %s reason=read_failed", index_path.c_str());
                continue;
            }
            if (!restore_trash_entries(entries)) {
                SB_LOG_WARN("delete recovery: incomplete, keep index: %s reason=recovery_incomplete", index_path.c_str());
                continue;
            }
            for (const TrashEntry& entry : entries) {
                const size_t slash = entry.trash_path.find_last_of('/');
                if (slash != std::string::npos) {
                    remove_dir_if_empty(entry.trash_path.substr(0, slash));
                }
            }
            remove_file(index_path);
            SB_LOG("delete recovery: restored %zu file(s) from %s op=restore result=success", entries.size(),
                   index_path.c_str());
        }
    }
    // 无 index 的 sidecar trash：按目录内文件名还原到 saves/。
    recover_orphan_sidecar_trash(save_backup::state::snapshot().external_dir + "/saves");
}


void slot_deleted_sync(int32_t slot) {
    if (slot < 0 || slot > 2) return;
    if (save_backup::state::snapshot().external_dir.empty()) {
        SB_LOG_WARN("slot delete hook: external dir unavailable, sidecar untouched slot=%d", slot);
        save_backup::port::mark_stale();
        return;
    }
    std::lock_guard<std::mutex> lk(save_backup::persistence::file_mutex());
    // dat 已被游戏原函数删除，这里只处理 sidecar；两阶段（trash → unlink）保证失败可退回。
    SlotOperationGuard guard;
    if (!slot_operation_acquire(slot, &guard)) {
        SB_LOG_WARN("slot delete hook: slot operation unavailable slot=%d", slot);
        save_backup::port::mark_stale();
        return;
    }
    const std::string saves_dir = save_backup::state::snapshot().external_dir + "/saves";
    if (!ensure_dir(saves_dir)) {
        SB_LOG_WARN("slot delete hook: saves dir unavailable slot=%d", slot);
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    std::string backups_dir;
    if (!backup_dir(backups_dir)) {
        SB_LOG_WARN("slot delete hook: backup dir unavailable slot=%d", slot);
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    const std::string id = next_transaction_id();
    const std::string trash_dir = saves_dir + "/.sb-trash-" + id;
    const std::string index_path = backups_dir + "/.trash-" + id + ".index";
    std::string save_dir;
    std::vector<std::string> wh_names;
    if (locate_save_directory_at(save_backup::state::snapshot().data_dir, save_dir) == 0) {
        wh_names = qol::features::save_backup::list_warehouse_companions(save_dir, slot);
    }
    const std::vector<std::string> c18_paths = qol::features::save_backup::list_c18_native_bag_files(
        save_backup::state::snapshot().data_dir, slot);
    // c18q/i4 散文件与 wh4/C18 一起纳入删槽 trash（主 saveN.dat 已被游戏原函数删除，
    // 列表不含 dat）；不存在的文件不在列表里。
    std::vector<std::string> i4_paths;
    if (!save_dir.empty()) {
        i4_paths = list_i4_loose_files(slot, save_dir, save_backup::state::snapshot().data_dir);
    }
    const bool data_trash_needed =
        !wh_names.empty() || !c18_paths.empty() || !i4_paths.empty();
    const std::string data_trash =
        data_trash_needed ? save_dir + "/.sb-trash-" + id : std::string();
    const std::string primary = saves_dir + "/slot-" + std::to_string(slot) + ".qol-save";
    const std::string last_good = primary + ".last-good";
    const std::string corrupt_marker = primary + ".unresolved-corrupt";
    std::vector<TrashEntry> entries = {
        {trash_dir + "/" + file_name_of(primary), primary},
        {trash_dir + "/" + file_name_of(last_good), last_good},
        {trash_dir + "/" + file_name_of(corrupt_marker), corrupt_marker},
    };
    for (const std::string& wh_name : wh_names) {
        entries.push_back({data_trash + "/" + wh_name, save_dir + "/" + wh_name});
    }
    // i4 散文件 trash 目标名带序号前缀唯一化（save_dir 与 data_dir 可能同名，裸名会
    // 互相覆盖、回滚丢文件），entries 与移动循环共用同一组名字。
    std::vector<std::string> i4_trash_names;
    i4_trash_names.reserve(i4_paths.size());
    for (size_t i = 0; i < i4_paths.size(); ++i) {
        i4_trash_names.push_back(std::to_string(i) + "-" + file_name_of(i4_paths[i]));
    }
    for (size_t i = 0; i < i4_paths.size(); ++i) {
        entries.push_back({data_trash + "/" + i4_trash_names[i], i4_paths[i]});
    }
    // C18 per-slot 文件在 data_dir 根、data trash 在其子目录 save_dir 下，同一文件系统。
    // 共享 C18Lbag.dat 是游戏 selector 的全局 fallback，不属于单槽，hook 不删。
    for (const std::string& c18_path : c18_paths) {
        entries.push_back({data_trash + "/" + file_name_of(c18_path), c18_path});
    }
    auto cleanup_trash_dirs = [&]() {
        remove_dir_if_empty(trash_dir);
        if (data_trash_needed) remove_dir_if_empty(data_trash);
    };

    if (::mkdir(trash_dir.c_str(), 0755) != 0) {
        SB_LOG_WARN("slot delete hook: trash mkdir failed slot=%d", slot);
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    if (data_trash_needed && ::mkdir(data_trash.c_str(), 0755) != 0) {
        (void)::rmdir(trash_dir.c_str());
        SB_LOG_WARN("slot delete hook: data trash mkdir failed slot=%d", slot);
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    if (!write_trash_index(index_path, entries)) {
        (void)::rmdir(trash_dir.c_str());
        if (data_trash_needed) (void)::rmdir(data_trash.c_str());
        SB_LOG_WARN("slot delete hook: index write failed slot=%d", slot);
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    if (guard.api->abi.minor < 1 || guard.api->delete_container_to_trash == nullptr) {
        SB_LOG_WARN("slot delete hook: trash api unavailable slot=%d", slot);
        (void)restore_trash_entries(entries);
        remove_file(index_path);
        cleanup_trash_dirs();
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    const QolResult status = guard.api->delete_container_to_trash(
        guard.api->host_ctx, save_backup::state::snapshot().owner, &guard.lease, slot, trash_dir.c_str());
    if (!qol::contracts::succeeded(status)) {
        (void)restore_trash_entries(entries);
        remove_file(index_path);
        cleanup_trash_dirs();
        SB_LOG_WARN("slot delete hook: sidecar move failed slot=%d", slot);
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    for (const std::string& wh_name : wh_names) {
        const std::string source = save_dir + "/" + wh_name;
        const std::string target = data_trash + "/" + wh_name;
        if (::rename(source.c_str(), target.c_str()) != 0) {
            SB_LOG_WARN("slot delete hook: wh4 move failed slot=%d file=%s", slot,
                        source.c_str());
            (void)restore_trash_entries(entries);
            remove_file(index_path);
            cleanup_trash_dirs();
            slot_operation_release(&guard);
            save_backup::port::mark_stale();
            return;
        }
    }
    // i4 散文件按 entries 追加顺序移动（dat 已被游戏删除 → sidecar → wh4 → i4 → C18），
    // 目标名与 entries 一致（序号前缀唯一化）；失败由 restore_trash_entries 逆序回滚。
    for (size_t i = 0; i < i4_paths.size(); ++i) {
        const std::string target = data_trash + "/" + i4_trash_names[i];
        if (::rename(i4_paths[i].c_str(), target.c_str()) != 0) {
            SB_LOG_WARN("slot delete hook: i4 move failed slot=%d file=%s", slot,
                        i4_paths[i].c_str());
            (void)restore_trash_entries(entries);
            remove_file(index_path);
            cleanup_trash_dirs();
            slot_operation_release(&guard);
            save_backup::port::mark_stale();
            return;
        }
    }
    // C18 per-slot 文件按 entries 追加顺序移动（在 i4 之后）；失败由
    // restore_trash_entries 逆序回滚。
    for (const std::string& c18_path : c18_paths) {
        const std::string target = data_trash + "/" + file_name_of(c18_path);
        if (::rename(c18_path.c_str(), target.c_str()) != 0) {
            SB_LOG_WARN("slot delete hook: c18 move failed slot=%d file=%s", slot,
                        c18_path.c_str());
            (void)restore_trash_entries(entries);
            remove_file(index_path);
            cleanup_trash_dirs();
            slot_operation_release(&guard);
            save_backup::port::mark_stale();
            return;
        }
    }
    bool unlink_failed = false;
    for (const TrashEntry& entry : entries) {
        if (!file_exists(entry.trash_path)) continue;
        if (unlink_file(entry.trash_path) != 0 && errno != ENOENT) {
            unlink_failed = true;
            break;
        }
    }
    if (unlink_failed) {
        if (restore_trash_entries(entries)) {
            remove_file(index_path);
            cleanup_trash_dirs();
        } else {
            SAVE_BACKUP_LOG_ERROR("slot delete hook: rollback incomplete, keep %s", index_path.c_str());
        }
        slot_operation_release(&guard);
        save_backup::port::mark_stale();
        return;
    }
    remove_file(index_path);
    cleanup_trash_dirs();
    slot_operation_release(&guard);
    SB_LOG("slot delete hook: removed sidecar/wh4/i4/c18 slot=%d wh4=%zu c18q=%zu c18=%zu", slot,
           wh_names.size(), i4_paths.size(), c18_paths.size());
    // 游戏删档后槽文件已变：槽区结构不再代表磁盘状态，下一次读取必须重载。
    save_backup::port::mark_stale();
}


std::string import_bundle_file(const std::string& path, int slot) {
    if (slot < 0 || slot > 2) return result_error("bad slot");
    const std::string name = file_name_of(path);
    std::vector<uint8_t> bytes;
    save_backup::ParsedBundle parsed;
    bool module_present = false;
    bool target_series_c18q = false;
    save_backup::C18NativeBagLayout target_c18_layout =
        save_backup::C18NativeBagLayout::kNotC18;
    bool c18_target_known = false;
    bool target_has_c18_bag = false;
    {
        std::lock_guard<std::mutex> lk(save_backup::persistence::file_mutex());
        if (!read_file_bytes(path, bytes) ||
            !save_backup::parse_bundle(bytes.data(), bytes.size(), parsed)) {
            return result_error("backup unreadable or corrupt");
        }
        // checksum 必须覆盖全部可还原内容（v4 还含 C18 normalized image、v5 再含 C18Q
        // 伴生段），不能只信 meta 声明。
        std::string meta_checksum;
        if (!save_backup::json_find_string(parsed.meta_json, "checksum", meta_checksum) ||
            !save_backup::valid_checksum(meta_checksum) ||
            meta_checksum != save_backup::compute_checksum(parsed.bundle_version, parsed.orig_plain,
                                                           parsed.module, parsed.warehouse_blob,
                                                           parsed.c18_native_bag_blob,
                                                           parsed.c18q_blob, parsed.i4save_blob)) {
            SAVE_BACKUP_LOG_ERROR("fail op=verify reason=checksum_mismatch");
            return result_error("backup checksum mismatch");
        }
        // 主档解密失败降级导出的 bundle（meta dat_cipher=1，orig_plain 为密文）：整包拒绝，
        // 不做任何写入/回滚。旧备份无该字段按 0 处理。
        long long dat_cipher_flag = 0;
        if (save_backup::json_find_int(parsed.meta_json, "dat_cipher", dat_cipher_flag) &&
            dat_cipher_flag == 1) {
            SB_LOG_WARN("dat is decrypt-failed; refusing import slot=%d reason=dat_decrypt_failed",
                        slot);
            return result_error("save data decrypt failed");
        }
        // 目标身份是否为 c18q：决定 i4save 原生包导入路径（其他变体忽略 i4save 段）。
        {
            const auto diag_ctx = save_backup::state::snapshot();
            qol::contracts::QolGameIdentity diag_identity{};
            if (diag_ctx.game != nullptr && diag_ctx.game->game_identity.read != nullptr &&
                qol::contracts::succeeded(diag_ctx.game->game_identity.read(&diag_identity)) &&
                diag_identity.series_name != nullptr) {
                target_series_c18q = std::strcmp(diag_identity.series_name, "c18q") == 0;
            }
        }
        SB_LOG("diag import i4save_package slot=%d version=%u target_c18q=%d bytes=%zu",
               slot, static_cast<unsigned>(parsed.bundle_version),
               target_series_c18q ? 1 : 0, parsed.i4save_package.size());
        // module_state：新备份显式 0/1；旧备份无字段时按 module 是否为空推断。
        long long module_state_raw = -1;
        const bool has_module_state =
            save_backup::json_find_int(parsed.meta_json, "module_state", module_state_raw);
        if (has_module_state && module_state_raw != 0 && module_state_raw != 1) {
            return result_error("backup unreadable or corrupt");
        }
        module_present = has_module_state ? module_state_raw == 1 : !parsed.module.empty();
        if (module_present != !parsed.module.empty()) {
            return result_error("backup unreadable or corrupt");
        }
        std::string identity_error;
        std::string target_c18_version;
        // 目标身份/布局不可知不再是导入失败：C18 专属数据按下方条件跳过，
        // dat/sidecar/warehouse 照常导入。
        c18_target_known =
            read_target_c18_layout(target_c18_layout, target_c18_version, identity_error);
        target_has_c18_bag =
            c18_target_known &&
            (target_c18_layout == save_backup::C18NativeBagLayout::kLegacy192 ||
             target_c18_layout == save_backup::C18NativeBagLayout::kModern96);
        if (parsed.has_c18_native_bag && !target_has_c18_bag) {
            // 目标布局 unsupported/identity 不可知：无法确定 C18Lbag/C18Lwh 目标路径，
            // 跳过该文件并 WARN，不整包失败。
            SB_LOG_WARN("save backup import: slot%d C18 bag image skipped: layout=%d "
                        "reason=%s",
                        slot, static_cast<int>(target_c18_layout),
                        c18_target_known ? "target_layout_has_no_native_bag"
                                         : identity_error.c_str());
        } else if (!parsed.has_c18_native_bag && target_has_c18_bag) {
            // bundle 缺 C18 镜像：目标为已知 C18 布局时删除 per-slot 旧文件（见
            // import_c18_native_bag 的 stale 清理）。
            SB_LOG("save backup import: slot%d c18 bag image absent in bundle "
                   "reason=stale_cleanup class=c18_bag",
                   slot);
        }
    }
    const bool c18_write = target_has_c18_bag && parsed.has_c18_native_bag;
    std::vector<uint8_t> c18_target_file;
    if (c18_write) {
        if (save_backup::state::snapshot().data_dir.empty()) {
            return result_error("C18 data directory unavailable");
        }
        if (!save_backup::build_c18_native_bag_file(parsed.c18_native_bag,
                                                    target_c18_layout, slot,
                                                    c18_target_file)) {
            return result_error("C18 bag image invalid");
        }
    }
    // c18q 原生包导入前置检查（写任何文件之前）：
    //   * 同快照凭证：meta i4save_orig_sha256 == sha256(orig_plain) 且
    //     i4save_source_slot == bundle 头 source_slot；不匹配说明 i4save 与 orig 不同
    //     时刻/被移植，跳过 i4save 并 WARN，只用 orig 导入。
    //   * key 必须可用，临时目录落在 external_dir。
    // 失败保留目标现状，不进入需要回滚的阶段。
    bool native_import = target_series_c18q && !parsed.i4save_package.empty();
    if (native_import) {
        long long i4save_src_slot = -1;
        std::string i4save_sha;
        if (!save_backup::json_find_int(parsed.meta_json, "i4save_source_slot", i4save_src_slot) ||
            i4save_src_slot != parsed.source_slot ||
            !save_backup::json_find_string(parsed.meta_json, "i4save_orig_sha256", i4save_sha) ||
            i4save_sha.size() != 64 ||
            i4save_sha != save_backup::sha256_hex(parsed.orig_plain, {})) {
            SB_LOG_WARN("save backup import: slot%d i4save package skipped: snapshot "
                        "credential mismatch reason=i4save_snapshot_mismatch",
                        slot);
            native_import = false;
        }
    }
    if (native_import) {
        const char* native_key = save_backup::port::hub_key();
        const size_t native_key_len = native_key != nullptr ? strnlen(native_key, 64) : 0;
        if (native_key_len == 0 || native_key_len >= 64) {
            SB_LOG_WARN("save backup import: slot%d i4save key unavailable reason=i4save_key_unavailable",
                        slot);
            return result_error("i4save key unavailable");
        }
        if (save_backup::state::snapshot().external_dir.empty()) {
            SB_LOG_WARN("save backup import: slot%d i4save temp dir unavailable reason=external_dir_unavailable",
                        slot);
            return result_error("i4save temp dir unavailable");
        }
    }
    // 旧备份缺职业/等级：导入前先从明文补全并写回源 bundle（不改 checksum/版本）。
    (void)save_backup::usecases::meta_backfill::backfill_entry_meta_from_plain(path, bytes, parsed);

    // 前置门：首次写删之前 acquire；parsed.module 为空也必须 acquire（dat 写入本身
    // 就是不可逆变更）。
    SlotOperationGuard guard;
    if (!slot_operation_acquire(slot, &guard)) return result_error("slot operation unavailable");

    // 1) 原版明文加密到目标槽（块0 slot 字节改写目标槽并追加校验尾）。
    std::vector<uint8_t> cipher;
    if (!save_backup::port::encrypt_plain_to_slot(slot, parsed.orig_plain, cipher) ||
        cipher.empty()) {
        return result_error("encrypt failed");
    }

    // 2) 定位存档目录：优先 dataDir 下含 save*.dat 的子目录，退回 md5(密钥) 目录。
    std::string save_dir;
    switch (locate_save_directory(save_dir)) {
        case 0:
            break;
        case 2:
            return result_error("save directory mkdir failed");
        default:
            return result_error("save directory not found");
    }

    std::string c18_target_path;
    if (c18_write) {
        const bool legacy = target_c18_layout == save_backup::C18NativeBagLayout::kLegacy192;
        c18_target_path = save_backup::state::snapshot().data_dir + "/C18L" +
                          (legacy ? "bag" : "wh") + std::to_string(slot + 1) + ".dat";
    }

    // 2a) 仓库写回预校验/预加密（必须在写任何文件之前，保证 .rollback/ 与现存文件不被触碰）：
    //     写回只看 bundle 是否携带仓库段（wh_write = has_warehouse），不再按目标变体能力
    //     gate；标准路径的父目录（save_dir）已定位，存在即写。
    //       flags=1（明文 wh4）：补 slot + 重算 +0x38 完整性校验 + 重加密 + 往返自检；
    //       flags=0（密文 wh4）：必须能用本机密钥解密。
    //     逐级降级：单项重加密失败或密文不可解 → 跳过该文件并 WARN（解密失败不整包失败，
    //     目标槽已有 wh4 保持原样）。
    std::vector<std::vector<uint8_t>> wh_payloads;
    qol::contracts::QolTargetFeatureState target_state =
        qol::contracts::QolTargetFeatureState::kUnknown;
    bool wh_write = false;
    if (parsed.has_warehouse) {
        if (save_backup::state::snapshot().game != nullptr && save_backup::state::snapshot().game->target.warehouse_companion_file_state != nullptr) {
            (void)save_backup::state::snapshot().game->target.warehouse_companion_file_state(&target_state);
        }
        wh_write = true;
        const char* wh_key = save_backup::port::hub_key();
        wh_payloads.resize(parsed.warehouse.size());
        for (size_t i = 0; i < parsed.warehouse.size(); ++i) {
            const save_backup::WarehouseFile& wf = parsed.warehouse[i];
            if ((wf.flags & save_backup::kWarehouseFlagPlain) != 0) {
                const save_backup::WarehouseReencryptStatus status =
                    save_backup::port::warehouse_reencrypt_on_device(wf, slot, wh_key, wh_payloads[i]);
                if (status != save_backup::WarehouseReencryptStatus::kOk) {
                    wh_payloads[i].clear();
                    SB_LOG_WARN("save backup import: slot%d warehouse companion skipped: %s "
                                "status=%s reason=decrypt_failed",
                                slot, wf.suffix.c_str(),
                                save_backup::warehouse_reencrypt_status_name(status));
                }
            } else if (!save_backup::port::warehouse_blob_usable_on_this_device(
                           wf.data.data(), wf.data.size(), wh_key)) {
                wh_payloads[i].clear();
                SB_LOG_WARN("save backup import: slot%d warehouse companion not decryptable "
                            "on this device: %s reason=decrypt_failed",
                            slot, wf.suffix.c_str());
            } else {
                wh_payloads[i] = wf.data;
            }
        }
    }

    // 3) 安全备份现存文件到 bundle 同目录的 .rollback/（手动 = backups/，auto = autobackup/）。
    const size_t path_slash = path.find_last_of('/');
    const std::string bundle_dir =
        path_slash == std::string::npos ? std::string() : path.substr(0, path_slash);
    const std::string rollback_dir = bundle_dir + "/" + kRollbackDirName;
    if (!ensure_dir(rollback_dir)) {
        slot_operation_release(&guard);
        return result_error("rollback dir mkdir failed");
    }
    const std::string dat_path = save_dir + "/save" + std::to_string(slot) + ".dat";
    const bool dat_existed = file_exists(dat_path);
    // 回滚副本按事务 id 命名：并发/重试不共用同一路径。
    const std::string tx_id = next_transaction_id();
    const std::string rb_dat =
        rollback_dir + "/save" + std::to_string(slot) + ".dat." + tx_id;
    // c18q 目标导入的同 FS 备份目录：目标槽 i4 文件（含主 dat）先整体移入此处——
    // native_import 供 i4snp_capture_at 读到空槽（MAIN_ABSENT）；无 i4save 的老存档
    // 导入同样先移走（失败整体移回，成功后旧散文件随备份丢弃）。与回滚副本共用 tx_id，
    // 并发/重试不冲突。
    const std::string i4_target_backup_dir = save_dir + "/.i4save-target-" + tx_id;
    std::vector<I4TargetMove> i4_moved;
    I4TargetMoveGuard i4_move_guard;
    if (dat_existed && !copy_file(dat_path, rb_dat)) {
        slot_operation_release(&guard);
        return result_error("rollback backup failed");
    }
    bool c18_target_existed = false;
    std::vector<uint8_t> previous_c18_target;
    const std::string rb_c18 = c18_write
                                   ? rollback_dir + "/" + file_name_of(c18_target_path) + "." + tx_id
                                   : std::string();
    if (c18_write &&
        (!snapshot_c18_target(c18_target_path, c18_target_existed, previous_c18_target) ||
         (c18_target_existed &&
          !write_file_bytes_atomic(rb_c18, previous_c18_target.data(),
                                   previous_c18_target.size())))) {
        remove_file(rb_dat);
        slot_operation_release(&guard);
        return result_error("rollback backup failed");
    }
    std::vector<uint8_t> prev_container;
    bool prev_container_exists = false;
    {
        std::vector<uint8_t> probe;
        if (store_read_container(slot, probe) == ContainerStatus::kOk) {
            prev_container.swap(probe);
            prev_container_exists = true;
        }
    }
    bool sidecar_touched = false;
    // 完整回滚结束才 release；回滚失败保留 referenced lease 与证据，不伪装收尾成功。
    auto fail_with_rollback = [&](const save_backup::RollbackResult& rollback,
                                  const char* ok_message, const char* degraded_message) {
        // 恢复必须在 lease 释放/置 referenced 之前完成（见 I4TargetMoveGuard）。
        i4_move_guard.restore_now();
        if (rollback.complete()) {
            remove_file(rb_c18);
            slot_operation_release(&guard);
            return result_error(ok_message);
        }
        slot_operation_hold_referenced(&guard);
        return result_error(degraded_message);
    };

    // 6) 个人仓库伴生文件写回（类别顺序由注册表驱动；预校验/预加密已完成，见 2a）。
    //    **语义为 additive**：只新增/覆盖 bundle 内后缀对应的目标文件，不删除目标槽其它
    //    后缀的 wh4 文件——模块不掌握游戏仓库文件的完整集合语义，批量删除可能误删其它数据。
    struct WhRollback {
        std::string target;
        std::string rb;
        bool existed = false;
    };
    std::vector<WhRollback> wh_rollback;
    auto restore_warehouse = [&wh_rollback]() {
        save_backup::RollbackResult result;
        for (auto it = wh_rollback.rbegin(); it != wh_rollback.rend(); ++it) {
            bool restored = true;
            if (it->existed) {
                restored = file_exists(it->rb) && copy_file_replacing(it->rb, it->target);
            } else {
                restored = remove_file(it->target);
            }
            if (restored) {
                remove_file(it->rb);
            } else {
                result.warehouse_restored = false;
                if (it->existed) {
                    result.evidence_preserved = file_exists(it->rb) && result.evidence_preserved;
                } else {
                    static constexpr char kMissingWarehouse[] = "warehouse target was absent\n";
                    result.evidence_preserved = preserve_rollback_record(
                                                    it->target + ".rollback-failed",
                                                    reinterpret_cast<const uint8_t*>(kMissingWarehouse),
                                                    sizeof(kMissingWarehouse) - 1) &&
                                                result.evidence_preserved;
                }
            }
        }
        return result;
    };

    auto restore_c18_native_bag = [&]() {
        save_backup::RollbackResult result;
        if (!c18_write) return result;
        bool restored = false;
        if (c18_target_existed) {
            restored = file_exists(rb_c18) && copy_file_replacing(rb_c18, c18_target_path);
        } else {
            restored = remove_file(c18_target_path);
        }
        if (restored) {
            remove_file(rb_c18);
        } else {
            result.c18_native_bag_restored = false;
            if (c18_target_existed) {
                result.evidence_preserved = file_exists(rb_c18);
            } else {
                static constexpr char kMissingC18Bag[] = "C18 target was absent\n";
                result.evidence_preserved = preserve_rollback_record(
                    rb_c18 + ".dat-missing",
                    reinterpret_cast<const uint8_t*>(kMissingC18Bag),
                    sizeof(kMissingC18Bag) - 1);
            }
        }
        return result;
    };

    // C18 stale 清理（bundle 缺 image 时）：删除的目标 per-slot C18 文件记录与恢复。
    struct C18TargetDelete {
        std::string target;
        std::string rb;
    };
    std::vector<C18TargetDelete> c18_deletes;
    auto restore_c18_deletes = [&c18_deletes]() {
        save_backup::RollbackResult result;
        for (auto it = c18_deletes.rbegin(); it != c18_deletes.rend(); ++it) {
            if (file_exists(it->rb) && copy_file_replacing(it->rb, it->target)) {
                remove_file(it->rb);
            } else {
                result.c18_native_bag_restored = false;
                result.evidence_preserved = file_exists(it->rb) && result.evidence_preserved;
            }
        }
        return result;
    };

    // 4) original_dat：原子写原版 .dat（tmp+rename）。
    auto import_original_dat = [&]() -> std::string {
        if (!write_file_bytes_atomic(dat_path, cipher.data(), cipher.size())) {
            const save_backup::RollbackResult rollback = restore_from_rollback(
                slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                sidecar_touched, &guard, !target_series_c18q);
            return fail_with_rollback(rollback, "save file write failed",
                                      "save file write failed; rollback failed");
        }
        return {};
    };

    // 5) module_sidecar：present 重定槽双写；absent 是完整替换——删除目标槽现存 sidecar。
    auto import_module_sidecar = [&]() -> std::string {
        if (module_present) {
            bool store_touched = false;
            const bool imported = store_import_container_locked_gate(
                guard, slot, parsed.module.data(), parsed.module.size(), &store_touched);
            sidecar_touched = store_touched;
            if (!imported) {
                const save_backup::RollbackResult rollback = restore_from_rollback(
                    slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                    sidecar_touched, &guard, !target_series_c18q);
                return fail_with_rollback(rollback, "module container import failed",
                                          "module container import failed; rollback failed");
            }
        } else {
            // 删除入口可能已删除部分文件，回滚统一按“已触碰”处理以恢复快照。
            sidecar_touched = true;
            if (!store_delete_slot_locked_gate(guard, slot)) {
                const save_backup::RollbackResult rollback = restore_from_rollback(
                    slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                    sidecar_touched, &guard, !target_series_c18q);
                return fail_with_rollback(rollback, "module container import failed",
                                          "module container import failed; rollback failed");
            }
        }
        return {};
    };

    // 6) warehouse_companion：非 additive——写回 bundle 内文件（has_warehouse=true；
    //    v1/无仓库段不写），并删除目标槽 bundle 未列出的 wh4（槽内只留 bundle 内容）。
    //    预校验失败的项 payload 为空 → 跳过不写（见 2a 的 decrypt_failed 降级），该
    //    suffix 按 bundle 已列出处理、对应目标文件不删。
    auto import_warehouse = [&]() -> std::string {
        size_t wh_written = 0;
        size_t wh_reencrypted = 0;
        size_t wh_skipped = 0;
        if (wh_write) {
            for (size_t i = 0; i < parsed.warehouse.size(); ++i) {
                const save_backup::WarehouseFile& wf = parsed.warehouse[i];
                const std::vector<uint8_t>& payload = wh_payloads[i];
                if (payload.empty()) {
                    ++wh_skipped;
                    continue;
                }
                const std::string target =
                    save_dir + "/save" + std::to_string(slot) + ".dat" + wf.suffix;
                const bool existed = file_exists(target);
                std::string rb;
                if (existed) {
                    rb = rollback_dir + "/" + file_name_of(target) + "." + tx_id;
                    if (!copy_file(target, rb)) {
                        remove_file(rb);  // 清理可能写了一半的副本
                        i4_move_guard.restore_now();
                        const save_backup::RollbackResult warehouse_rollback = restore_warehouse();
                        const save_backup::RollbackResult core_rollback = restore_from_rollback(
                            slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                            sidecar_touched, &guard, !target_series_c18q);
                        if (warehouse_rollback.complete() && core_rollback.complete()) {
                            remove_file(rb_c18);
                            slot_operation_release(&guard);
                            return result_error("rollback backup failed");
                        }
                        slot_operation_hold_referenced(&guard);
                        return result_error("rollback backup failed; rollback failed");
                    }
                }
                wh_rollback.push_back(WhRollback{target, rb, existed});
                if (!write_file_bytes_atomic(target, payload.data(), payload.size())) {
                    i4_move_guard.restore_now();
                    const save_backup::RollbackResult warehouse_rollback = restore_warehouse();
                    const save_backup::RollbackResult core_rollback = restore_from_rollback(
                        slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                        sidecar_touched, &guard, !target_series_c18q);
                    if (warehouse_rollback.complete() && core_rollback.complete()) {
                        remove_file(rb_c18);
                        slot_operation_release(&guard);
                        return result_error("warehouse file write failed");
                    }
                    slot_operation_hold_referenced(&guard);
                    return result_error("warehouse file write failed; rollback failed");
                }
                ++wh_written;
                if ((wf.flags & save_backup::kWarehouseFlagPlain) != 0) ++wh_reencrypted;
            }
        }
        // 非 additive 清理：bundle 未列出的目标 wh4 删除（先 copy 到 .rollback 再
        // unlink，删除项同样记入 wh_rollback，失败逆序恢复）。
        size_t wh_deleted = 0;
        const std::string dat_name = "save" + std::to_string(slot) + ".dat";
        std::vector<std::string> expected;
        if (wh_write) {
            expected.reserve(parsed.warehouse.size());
            for (const save_backup::WarehouseFile& wf : parsed.warehouse) {
                expected.push_back(dat_name + wf.suffix);
            }
        }
        for (const std::string& name :
             qol::features::save_backup::list_warehouse_companions(save_dir, slot)) {
            if (std::find(expected.begin(), expected.end(), name) != expected.end()) continue;
            const std::string target = save_dir + "/" + name;
            const std::string rb = rollback_dir + "/" + name + "." + tx_id;
            if (!copy_file(target, rb) || !remove_file(target)) {
                remove_file(rb);  // 清理可能写了一半的副本，target 保持原状
                i4_move_guard.restore_now();
                const save_backup::RollbackResult warehouse_rollback = restore_warehouse();
                const save_backup::RollbackResult core_rollback = restore_from_rollback(
                    slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                    sidecar_touched, &guard, !target_series_c18q);
                if (warehouse_rollback.complete() && core_rollback.complete()) {
                    remove_file(rb_c18);
                    slot_operation_release(&guard);
                    return result_error("warehouse cleanup failed");
                }
                slot_operation_hold_referenced(&guard);
                return result_error("warehouse cleanup failed; rollback failed");
            }
            wh_rollback.push_back(WhRollback{target, rb, true});
            ++wh_deleted;
        }
        if (wh_written > 0 || wh_skipped > 0 || wh_deleted > 0) {
            SB_LOG("save backup import: slot%d warehouse companion files wrote=%zu skipped=%zu "
                   "reencrypted=%zu deleted=%zu (state=%s)",
                   slot, wh_written, wh_skipped, wh_reencrypted, wh_deleted,
                   save_backup::port::warehouse_state_name(target_state));
        }
        return {};
    };

    // 7) C18 native bag：bundle 有 image → 写目标活动文件；bundle 缺 image 且目标为
    //    已知 C18 布局 → 删除目标 per-slot C18 文件（槽内不留旧背包；shared
    //    data_dir/C18Lbag.dat 是游戏 selector 的全局 fallback，不删）。identity/布局
    //    未知时无法确定目标语义，保持目标现状。删除项 rb 副本可回滚。
    auto import_c18_native_bag = [&]() -> std::string {
        if (!c18_write) {
            if (parsed.has_c18_native_bag || !target_has_c18_bag) return {};
            const std::string data_dir_now = save_backup::state::snapshot().data_dir;
            for (const std::string& path :
                 qol::features::save_backup::list_c18_native_bag_files(data_dir_now, slot)) {
                const std::string rb = rollback_dir + "/" + file_name_of(path) + "." + tx_id;
                if (!copy_file(path, rb) || !remove_file(path)) {
                    remove_file(rb);  // 清理可能写了一半的副本，path 保持原状
                    i4_move_guard.restore_now();
                    const save_backup::RollbackResult c18_rollback = restore_c18_deletes();
                    const save_backup::RollbackResult warehouse_rollback = restore_warehouse();
                    const save_backup::RollbackResult core_rollback = restore_from_rollback(
                        slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                        sidecar_touched, &guard, !target_series_c18q);
                    save_backup::RollbackResult rollback;
                    rollback.dat_restored = core_rollback.dat_restored;
                    rollback.sidecar_restored = core_rollback.sidecar_restored;
                    rollback.warehouse_restored = warehouse_rollback.warehouse_restored;
                    rollback.c18_native_bag_restored = c18_rollback.c18_native_bag_restored;
                    rollback.evidence_preserved = core_rollback.evidence_preserved &&
                                                  warehouse_rollback.evidence_preserved &&
                                                  c18_rollback.evidence_preserved;
                    if (rollback.complete()) {
                        remove_file(rb_c18);
                        slot_operation_release(&guard);
                        return result_error("C18 stale file cleanup failed");
                    }
                    slot_operation_hold_referenced(&guard);
                    return result_error("C18 stale file cleanup failed; rollback failed");
                }
                c18_deletes.push_back(C18TargetDelete{path, rb});
            }
            if (!c18_deletes.empty()) {
                SB_LOG("save backup import: slot%d c18 bag image absent in bundle: removed "
                       "%zu stale per-slot file(s) op=stale_cleanup result=success",
                       slot, c18_deletes.size());
            }
            return {};
        }
        if (!write_file_bytes_atomic(c18_target_path, c18_target_file.data(),
                                     c18_target_file.size())) {
            i4_move_guard.restore_now();
            const save_backup::RollbackResult c18_rollback = restore_c18_native_bag();
            const save_backup::RollbackResult warehouse_rollback = restore_warehouse();
            const save_backup::RollbackResult core_rollback = restore_from_rollback(
                slot, dat_path, rb_dat, dat_existed, prev_container, prev_container_exists,
                sidecar_touched, &guard, !target_series_c18q);
            save_backup::RollbackResult rollback;
            rollback.dat_restored = core_rollback.dat_restored;
            rollback.sidecar_restored = core_rollback.sidecar_restored;
            rollback.warehouse_restored = warehouse_rollback.warehouse_restored;
            rollback.c18_native_bag_restored = c18_rollback.c18_native_bag_restored;
            rollback.evidence_preserved = core_rollback.evidence_preserved &&
                                          warehouse_rollback.evidence_preserved &&
                                          c18_rollback.evidence_preserved;
            if (rollback.complete()) {
                slot_operation_release(&guard);
                return result_error("C18 bag file write failed");
            }
            slot_operation_hold_referenced(&guard);
            return result_error("C18 bag file write failed; rollback failed");
        }
        return {};
    };

    // 8) c18q i4save 原生包（空槽导入，在类别循环之前调用）：目标槽 i4 文件已被整体
    //    移入 i4_target_backup_dir，i4snp_capture_at 对目标 saveN.dat 得到 MAIN_ABSENT，
    //    跳过旧快照 capture 直接 apply；主档由 i4save 写出，模块不写 orig dat。
    //    把游戏可能读取的包候选名（1.59 slot{slot+1}.i4save，旧版 import_slot{slot+1}.i4save）
    //    放到 external_dir/qol/.i4save-tmp 并调 i4transfer_import
    //    （key = HubSave_GetKey()，len = strnlen(key,64)）。
    //    apply 前失败（临时目录/包落盘）或 apply 失败：直接返回错误，目标文件由
    //    i4_move_guard 析构逆序移回（目标回到导入前状态；移回失败保留备份目录与
    //    rb_dat 作为证据并 WARN）。
    //    apply 成功后备份即时丢弃（不还原旧文件）并 commit，继续 sidecar/wh4/C18 写入；
    //    随后清 libi4ext restart flag，清失败返回错误（flag 残留会让游戏在下次读档时
    //    处于未定义状态）。
    auto import_i4save_package = [&]() -> std::string {
        if (!native_import) return {};
        const std::string external_dir = save_backup::state::snapshot().external_dir;
        const std::string tmpdir = external_dir + "/qol/.i4save-tmp";
        // ensure_dir 只建单层目录：先建 qol/ 再建 .i4save-tmp/。
        if (!ensure_dir(external_dir + "/qol") || !ensure_dir(tmpdir)) {
            i4_move_guard.restore_now();
            slot_operation_release(&guard);
            SB_LOG("diag i4save_import_first slot=%d result=tmp_dir_failed", slot);
            return result_error("i4save temp dir unavailable");
        }
        const std::vector<std::string> pkg_names =
            save_backup::port::i4save::import_file_names(slot);
        std::vector<std::string> pkg_paths;
        pkg_paths.reserve(pkg_names.size());
        for (const std::string& name : pkg_names) pkg_paths.push_back(tmpdir + "/" + name);
        auto cleanup_pkg = [&]() {
            for (const std::string& path : pkg_paths) (void)remove_file(path);
            (void)::rmdir(tmpdir.c_str());
        };
        bool write_ok = !pkg_paths.empty();
        // 同一份包落到所有已观察到的原生命名（1.59 的 slot{N} 与旧版 import_slot{N}），
        // 由 i4transfer_import 读取自己实现期望的那个文件，不依赖版本/变体分流。
        for (const std::string& pkg_path : pkg_paths) {
            if (!write_file_bytes_atomic(pkg_path, parsed.i4save_package.data(),
                                         parsed.i4save_package.size())) {
                write_ok = false;
                break;
            }
        }
        if (!write_ok) {
            cleanup_pkg();
            i4_move_guard.restore_now();
            slot_operation_release(&guard);
            SB_LOG("diag i4save_import_first slot=%d result=pkg_write_failed", slot);
            return result_error("i4save temp write failed");
        }
        std::string i4_err;
        if (!save_backup::port::i4save::import_package(
                slot, tmpdir, save_backup::port::hub_key(), i4_err)) {
            cleanup_pkg();
            i4_move_guard.restore_now();
            slot_operation_release(&guard);
            SB_LOG("diag i4save_import_first slot=%d result=i4_import_failed", slot);
            SB_LOG_WARN("save backup import: slot%d i4save import failed: %s "
                        "reason=i4save_import_failed",
                        slot, i4_err.c_str());
            return result_error("i4save import failed");
        }
        // i4 apply 成功：目标主档/伴生已由 i4 重写，备份即时丢弃（不还原旧文件）。
        discard_i4save_target_backup(i4_moved, i4_target_backup_dir);
        i4_move_guard.commit();
        if (!save_backup::port::i4save::clear_restart_flag()) {
            cleanup_pkg();
            remove_file(rb_dat);
            slot_operation_release(&guard);
            SB_LOG("diag i4save_import_first slot=%d result=flag_clear_failed", slot);
            SB_LOG_WARN("save backup import: slot%d i4save restart flag clear failed "
                        "reason=i4save_flag_clear_failed",
                        slot);
            return result_error("i4save flag clear failed");
        }
        cleanup_pkg();
        SB_LOG("diag i4save_import_first slot=%d result=success", slot);
        SB_LOG("save backup import: slot%d i4save package imported op=i4save_import "
               "result=success",
               slot);
        return {};
    };

    // c18q 目标：先把目标槽 i4 文件（含主 dat）整体移入备份目录——native_import 时
    // i4snp_capture_at 对 saveN.dat 得到 MAIN_ABSENT 直接空槽 apply；无 i4save 的老
    // 存档导入同样先移走（失败整体移回，成功后旧散文件随备份丢弃，目标槽不留
    // xattr/blob/prefix 残留）。任何失败 return 由 i4_move_guard 析构统一恢复。
    if (target_series_c18q) {
        i4_move_guard.arm(slot, i4_moved, i4_target_backup_dir, rb_dat);
        const std::string data_dir_now = save_backup::state::snapshot().data_dir;
        const bool moved_ok =
            ensure_dir(i4_target_backup_dir) &&
            move_i4save_target_to_backup(slot, save_dir, i4_target_backup_dir, i4_moved) &&
            (data_dir_now.empty() || data_dir_now == save_dir ||
             move_i4save_target_to_backup(slot, data_dir_now, i4_target_backup_dir, i4_moved));
        if (!moved_ok) {
            i4_move_guard.restore_now();
            slot_operation_release(&guard);
            SB_LOG_WARN("save backup import: slot%d i4save target backup failed "
                        "reason=i4save_target_backup_failed",
                        slot);
            return result_error("i4save target backup failed");
        }
        SB_LOG("diag i4save_target_moved slot=%d files=%zu backup=%s", slot, i4_moved.size(),
               i4_target_backup_dir.c_str());
    }
    const std::string i4save_response = import_i4save_package();
    if (!i4save_response.empty()) return i4save_response;

    // 类别顺序由注册表唯一决定；任一类失败立即返回其既有回滚结果。
    // native_import 时 kOriginalDat 跳过：主档已由 i4save 包写出，模块不再写 orig dat
    //（写 orig 会成为下次导入 capture 到的旧快照，成功后再覆盖会丢 i4 属性）。
    size_t class_count = 0;
    const qol::features::save_backup::BackupFileClass* classes =
        qol::features::save_backup::backup_file_classes(&class_count);
    for (size_t i = 0; i < class_count; ++i) {
        std::string response;
        switch (classes[i].kind) {
            case qol::features::save_backup::BackupFileKind::kOriginalDat:
                if (!native_import) response = import_original_dat();
                break;
            case qol::features::save_backup::BackupFileKind::kModuleSidecar:
                response = import_module_sidecar();
                break;
            case qol::features::save_backup::BackupFileKind::kWarehouseCompanion:
                response = import_warehouse();
                break;
        }
        if (!response.empty()) return response;
    }
    const std::string c18_response = import_c18_native_bag();
    if (!c18_response.empty()) return c18_response;
    if (target_series_c18q && !native_import) {
        // 老存档导入成功：丢弃移走的旧 i4 散文件与被替换的旧 dat——目标槽只留本次
        // 导入内容（不生成 xattr/blob/prefix，变体按老存档继承并发放初始资源）。
        discard_i4save_target_backup(i4_moved, i4_target_backup_dir);
        i4_move_guard.commit();
    }

    // 成功：清理该槽回滚副本（dat、wh 与 C18 bag；sidecar 无需副本）。i4 备份目录已在
    // i4 apply 成功/老存档导入成功后丢弃；native_import 全程未写 orig dat。
    for (const WhRollback& item : wh_rollback) remove_file(item.rb);
    for (const C18TargetDelete& item : c18_deletes) remove_file(item.rb);
    remove_file(rb_dat);
    remove_file(rb_c18);
    slot_operation_release(&guard);
    save_backup::Entry entry;
    save_backup::entry_from_bundle(name, parsed, entry);
    entry.map_name = save_backup::state::mapName(entry.map_id);
    entry.class_name = save_backup_class_name(entry.class_idx);
    SB_LOG("save backup imported: %s -> slot%d op=restore result=success", name.c_str(), slot);
    // 目标槽文件已被覆盖：槽区结构不再代表磁盘状态，下一次读取必须重载。
    save_backup::port::mark_stale();
    return save_backup::api::entry_response(entry);
}


std::string delete_json(const char* checksum) {
    std::lock_guard<std::mutex> lk(save_backup::persistence::file_mutex());
    const std::string ck = checksum != nullptr ? checksum : "";
    if (!save_backup::valid_checksum(ck)) return result_error("bad checksum");
    std::string dir;
    if (!backup_dir(dir)) return result_error("backup not found");
    const std::string path = find_by_checksum(dir, ck);
    if (path.empty()) return result_error("backup not found");
    // 删除前校验内容 checksum：防止篡改 payload 但仍以原 checksum 标识的 bundle 被清掉后
    // 无法追溯；解析失败沿用 unreadable 文案。
    std::vector<uint8_t> bytes;
    save_backup::ParsedBundle parsed;
    if (!read_file_bytes(path, bytes) ||
        !save_backup::parse_bundle(bytes.data(), bytes.size(), parsed)) {
        return result_error("backup unreadable or corrupt");
    }
    std::string meta_checksum;
    if (!save_backup::json_find_string(parsed.meta_json, "checksum", meta_checksum) ||
         !save_backup::valid_checksum(meta_checksum) ||
         meta_checksum != save_backup::compute_checksum(parsed.bundle_version, parsed.orig_plain,
                                                        parsed.module, parsed.warehouse_blob,
                                                        parsed.c18_native_bag_blob,
                                                        parsed.c18q_blob, parsed.i4save_blob)) {
        SAVE_BACKUP_LOG_ERROR("fail op=verify reason=checksum_mismatch");
        return result_error("backup checksum mismatch");
    }
    if (::unlink(path.c_str()) != 0) {
        SB_LOG_WARN("save backup delete failed: %s reason=delete_failed", path.c_str());
        return result_error("delete failed");
    }
    SB_LOG("save backup deleted: %s op=delete_backup result=success", path.c_str());
    return save_backup::api::delete_response();
}


// 删除某个槽的游戏存档：原版 save{slot}.dat（游戏目录）+ 模块 sidecar
// （经槽操作 lease 的 store 事务入口）。两阶段：先把所有目标 rename 到各自父目录内的
// `.sb-trash-<id>`（dat 与 sidecar 不同文件系统，不能共用一次 rename），全部成功后再 unlink；
// 任一步失败把已移动文件移回。index 记录 trash 路径与原路径，进程中途死亡时由启动恢复处理。
// 安全边界：路径由整型 slot 精确拼接（save0/1/2.dat），不含通配/遍历；缺失的目标跳过。
// 全部失败路径返回结构化 op_err；无任何目标文件时返回 not found。
std::string delete_slot_json(int slot) {
    // 存在性探测持锁；gate/删除在锁外，同槽串行由槽操作门保证。
    std::unique_lock<std::mutex> lk(save_backup::persistence::file_mutex());
    if (slot < 0 || slot > 2) return result_error("bad slot");
    std::string save_dir;
    switch (locate_save_directory(save_dir)) {
        case 0:
            break;
        case 2:
            return result_error("save directory mkdir failed");
        default:
            return result_error("save directory not found");
    }
    const std::string dat_path = save_dir + "/save" + std::to_string(slot) + ".dat";
    const bool dat_existed = file_exists(dat_path);
    // store 无独立「是否存在」查询：read_container 对可解码 primary 返回 kOk；损坏 primary
    // 返回 kCorrupt（文件存在但不可用），两者都视为该槽存在 sidecar；kNotFound 视为不存在。
    std::vector<uint8_t> probe;
    const ContainerStatus probe_status = store_read_container(slot, probe);
    const bool sidecar_existed = probe_status == ContainerStatus::kOk ||
                                 probe_status == ContainerStatus::kCorrupt;
    const std::vector<std::string> wh_names =
        qol::features::save_backup::list_warehouse_companions(save_dir, slot);
    const std::vector<std::string> c18_paths = qol::features::save_backup::list_c18_native_bag_files(
        save_backup::state::snapshot().data_dir, slot);
    // c18q/i4 散文件（.i4sum/.i4gem/i4_gems/prefix/wal/hud/monster）：对应版本从未
    // 发布，删槽一并清理；主 saveN.dat 不在列表（dat 有独立条目）。
    const std::vector<std::string> i4_paths =
        list_i4_loose_files(slot, save_dir, save_backup::state::snapshot().data_dir);
    if (!dat_existed && !sidecar_existed && wh_names.empty() && c18_paths.empty() &&
        i4_paths.empty()) {
        return result_error("save not found");
    }
    lk.unlock();

    SlotOperationGuard guard;
    if (!slot_operation_acquire(slot, &guard)) return result_error("slot operation unavailable");

    const std::string id = next_transaction_id();
    const std::string dat_trash = save_dir + "/.sb-trash-" + id;
    const bool dat_trash_needed =
        dat_existed || !wh_names.empty() || !c18_paths.empty() || !i4_paths.empty();
    std::string saves_dir;
    std::string sidecar_trash;
    if (sidecar_existed) {
        if (save_backup::state::snapshot().external_dir.empty()) {
            slot_operation_release(&guard);
            return result_error("delete sidecar failed");
        }
        saves_dir = save_backup::state::snapshot().external_dir + "/saves";
        if (!ensure_dir(saves_dir)) {
            slot_operation_release(&guard);
            return result_error("delete sidecar failed");
        }
        sidecar_trash = saves_dir + "/.sb-trash-" + id;
    }
    std::string backups_dir;
    if (!backup_dir(backups_dir)) {
        slot_operation_release(&guard);
        return result_error("delete save failed");
    }
    const std::string index_path = backups_dir + "/.trash-" + id + ".index";

    // i4 散文件的 trash 目标名带序号前缀唯一化：save_dir 与 data_dir 可能各有一份
    // 同名 i4 文件（如各自的 saveN.dat.i4sum），裸名会让第二次 rename 覆盖第一份、
    // 回滚丢文件。entries 与移动循环共用同一组名字。
    std::vector<std::string> i4_trash_names;
    i4_trash_names.reserve(i4_paths.size());
    for (size_t i = 0; i < i4_paths.size(); ++i) {
        i4_trash_names.push_back(std::to_string(i) + "-" + file_name_of(i4_paths[i]));
    }

    std::vector<TrashEntry> entries;
    // 顺序与注册表一致：dat → sidecar → wh4 → i4 散文件 → C18 per-slot；失败回滚逆序。
    if (dat_existed) {
        entries.push_back({dat_trash + "/" + file_name_of(dat_path), dat_path});
    }
    if (sidecar_existed) {
        const std::string sidecar_base = saves_dir + "/slot-" + std::to_string(slot) + ".qol-save";
        entries.push_back({sidecar_trash + "/" + file_name_of(sidecar_base), sidecar_base});
        const std::string last_good = sidecar_base + ".last-good";
        entries.push_back({sidecar_trash + "/" + file_name_of(last_good), last_good});
        const std::string corrupt_marker = sidecar_base + ".unresolved-corrupt";
        entries.push_back({sidecar_trash + "/" + file_name_of(corrupt_marker), corrupt_marker});
    }
    for (const std::string& wh_name : wh_names) {
        entries.push_back({dat_trash + "/" + wh_name, save_dir + "/" + wh_name});
    }
    for (size_t i = 0; i < i4_paths.size(); ++i) {
        entries.push_back({dat_trash + "/" + i4_trash_names[i], i4_paths[i]});
    }
    // C18 per-slot 文件在 data_dir 根、dat trash 在其子目录 save_dir 下，同一文件系统，
    // rename 合法。共享 data_dir/C18Lbag.dat 是游戏 selector 的全局 fallback，不属于单槽，
    // 删单槽时故意不删。
    for (const std::string& c18_path : c18_paths) {
        entries.push_back({dat_trash + "/" + file_name_of(c18_path), c18_path});
    }

    auto cleanup_trash_dirs = [&]() {
        if (dat_trash_needed) remove_dir_if_empty(dat_trash);
        if (sidecar_existed) remove_dir_if_empty(sidecar_trash);
    };
    // 已发生 rename 后的失败：先把仍留在 trash 的文件移回，全部移回才清 index/目录；
    // 移回不完整时保留 trash+index 供下次启动恢复。
    auto fail_after_moves = [&](const char* message) {
        if (restore_trash_entries(entries)) {
            remove_file(index_path);
            cleanup_trash_dirs();
        } else {
            SAVE_BACKUP_LOG_ERROR("slot delete rollback incomplete, keep %s", index_path.c_str());
        }
        slot_operation_release(&guard);
        return result_error(message);
    };

    if (dat_trash_needed && ::mkdir(dat_trash.c_str(), 0755) != 0) {
        slot_operation_release(&guard);
        return result_error("delete save failed");
    }
    if (sidecar_existed && ::mkdir(sidecar_trash.c_str(), 0755) != 0) {
        if (dat_trash_needed) (void)::rmdir(dat_trash.c_str());
        slot_operation_release(&guard);
        return result_error("delete sidecar failed");
    }
    if (!write_trash_index(index_path, entries)) {
        if (dat_trash_needed) (void)::rmdir(dat_trash.c_str());
        if (sidecar_existed) (void)::rmdir(sidecar_trash.c_str());
        slot_operation_release(&guard);
        return result_error("delete save failed");
    }

    // 移动阶段按注册表顺序执行；任一失败移回全部已移动文件。
    size_t class_count = 0;
    const qol::features::save_backup::BackupFileClass* classes =
        qol::features::save_backup::backup_file_classes(&class_count);
    for (size_t i = 0; i < class_count; ++i) {
        switch (classes[i].kind) {
            case qol::features::save_backup::BackupFileKind::kOriginalDat:
                if (dat_existed &&
                    ::rename(dat_path.c_str(),
                             (dat_trash + "/" + file_name_of(dat_path)).c_str()) != 0) {
                    return fail_after_moves("delete save failed");
                }
                break;
            case qol::features::save_backup::BackupFileKind::kModuleSidecar:
                if (sidecar_existed) {
                    if (guard.api->abi.minor < 1 ||
                        guard.api->delete_container_to_trash == nullptr) {
                        SB_LOG_WARN("save slot delete: trash api unavailable slot=%d reason=api_unavailable", slot);
                        return fail_after_moves("delete sidecar failed");
                    }
                    const QolResult status = guard.api->delete_container_to_trash(
                        guard.api->host_ctx, save_backup::state::snapshot().owner, &guard.lease, slot,
                        sidecar_trash.c_str());
                    if (!qol::contracts::succeeded(status)) {
                        SB_LOG_WARN("save slot delete sidecar move failed: slot=%d reason=move_failed", slot);
                        return fail_after_moves("delete sidecar failed");
                    }
                }
                break;
            case qol::features::save_backup::BackupFileKind::kWarehouseCompanion:
                for (const std::string& wh_name : wh_names) {
                    const std::string source = save_dir + "/" + wh_name;
                    const std::string target = dat_trash + "/" + wh_name;
                    if (::rename(source.c_str(), target.c_str()) != 0) {
                        SB_LOG_WARN("save slot delete wh4 move failed: %s reason=move_failed", source.c_str());
                        return fail_after_moves("delete save failed");
                    }
                }
                break;
        }
    }
    // i4 散文件按 entries 追加顺序移动（在 wh4 之后、C18 之前），目标名与 entries
    // 一致（序号前缀唯一化）；失败回滚逆序处理。
    for (size_t i = 0; i < i4_paths.size(); ++i) {
        const std::string target = dat_trash + "/" + i4_trash_names[i];
        if (::rename(i4_paths[i].c_str(), target.c_str()) != 0) {
            SB_LOG_WARN("save slot delete i4 move failed: %s reason=move_failed",
                        i4_paths[i].c_str());
            return fail_after_moves("delete save failed");
        }
    }
    // C18 per-slot 文件按 entries 追加顺序移动（在 i4 之后）；失败回滚逆序处理。
    for (const std::string& c18_path : c18_paths) {
        const std::string target = dat_trash + "/" + file_name_of(c18_path);
        if (::rename(c18_path.c_str(), target.c_str()) != 0) {
            SB_LOG_WARN("save slot delete c18 move failed: %s reason=move_failed", c18_path.c_str());
            return fail_after_moves("delete save failed");
        }
    }

    // 第二阶段：逐文件 unlink；失败时把尚未删除的文件移回。
    for (const TrashEntry& entry : entries) {
        if (!file_exists(entry.trash_path)) continue;
        if (unlink_file(entry.trash_path) != 0 && errno != ENOENT) {
            SB_LOG_WARN("save slot delete unlink failed: %s reason=unlink_failed", entry.trash_path.c_str());
            if (restore_trash_entries(entries)) {
                remove_file(index_path);
                cleanup_trash_dirs();
            } else {
                SAVE_BACKUP_LOG_ERROR("slot delete rollback incomplete, keep %s", index_path.c_str());
            }
            slot_operation_release(&guard);
            return result_error("delete incomplete");
        }
    }
    remove_file(index_path);
    cleanup_trash_dirs();
    slot_operation_release(&guard);
    SB_LOG("save slot deleted: slot=%d (dat=%d sidecar=%d wh4=%zu c18=%zu c18q=%zu)", slot,
           dat_existed, sidecar_existed, wh_names.size(), c18_paths.size(), i4_paths.size());
    // 槽文件已删除：槽区结构不再代表磁盘状态，下一次读取必须重载。
    save_backup::port::mark_stale();
    return save_backup::api::deleted_slot_response(slot);
}


}  // namespace transaction
}  // namespace usecases
}  // namespace save_backup
