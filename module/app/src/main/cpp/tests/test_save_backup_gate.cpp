// save_backup 槽操作前置门集成测试：真实 infra gate/store + fake Host SDK 面。
// 覆盖：首次写前拒绝（gate 被占时 import/delete 失败且文件不变）、acquire 后放行、
// sidecar 写失败回滚完整后 release、parsed.module 非空经 lease 显式入口。
#include "plugins/save_backup/feature.h"
#include "contracts/http.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "host/owner_identity.h"
#include "infra/slot_operation_gate.h"
#include "infra/store.h"
#include "contracts/ui.h"
#include "plugins/save_backup/api/commands.h"
#include "plugins/save_backup/port/i4save_port.h"
#include "plugins/save_backup/bundle.h"
#include "plugins/save_backup/backup_files.h"
#include "plugins/save_backup/persistence/persistence.h"
#include "plugins/save_backup/usecases/backup_usecases.h"

namespace {
int g_pass = 0, g_fail = 0;
#define CHECK(c) \
    do { \
        if (c) ++g_pass; \
        else { \
            ++g_fail; \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        } \
    } while (0)
namespace contracts = qol::contracts;
using namespace qol::contracts;

#define QOL_HTTP_ROUTE(method, path, owner, op_gated, lease_required) \
    {contracts::HttpMethod::method, path, owner, op_gated, lease_required},
constexpr contracts::HttpRoute kSaveBackupRouteFacts[] = {
#include "plugins/save_backup/routes.inc"
};
#undef QOL_HTTP_ROUTE

int identity = 0, occupier = 0;
QolOwnerToken g_owner = 0, g_occupier = 0;
std::string g_test_series = "original";
std::string g_test_version = "v1";
uint8_t g_test_identity_known = 1;
int32_t g_test_c18_candidate = 0;

int32_t fake_has_capability(uint64_t bit) {
    return bit == kQolTargetCapabilityC18NativeBagLayoutCandidate ? g_test_c18_candidate : 0;
}

QolResult fake_game_identity(QolGameIdentity* out) {
    if (out == nullptr) return contracts::error(kQolErrInvalidArgument, "bad", 3);
    *out = QolGameIdentity{};
    out->series_name = g_test_series.c_str();
    out->version_label = g_test_version.c_str();
    out->known = g_test_identity_known;
    return contracts::ok();
}

int32_t g_test_warehouse_state = static_cast<int32_t>(QolTargetFeatureState::kAvailable);

QolResult fake_warehouse_state(QolTargetFeatureState* out) {
    if (out == nullptr) return contracts::error(kQolErrInvalidArgument, "bad", 3);
    *out = static_cast<QolTargetFeatureState>(g_test_warehouse_state);
    return contracts::ok();
}

// ---- UI adapter：仅 screen_name 参与（导入门禁的原生存档选择页检查）----
std::string g_test_screen_name;
bool g_screen_name_fails = false;
QolResult fake_screen_name(const char** out) {
    if (g_screen_name_fails) return contracts::error(kQolErrNotReady, "not ready", 9);
    if (out == nullptr) return contracts::error(kQolErrInvalidArgument, "bad", 3);
    *out = g_test_screen_name.c_str();
    return contracts::ok();
}

// 非 const 对象：用例内可动态置空/恢复 screen_name（sdk.ui 是 const 指针）。
QolUiAdapter& fake_ui_adapter() {
    static QolUiAdapter ui{};
    ui.screen_name = &fake_screen_name;
    return ui;
}

// ---- i4save port mock（c18q 原生包导出/导入；不依赖真机）----
bool write_file(const std::string& path, const std::string& bytes);

int g_i4_export_calls = 0;
int g_i4_import_calls = 0;
int g_i4_flag_clear_calls = 0;
bool g_i4_available = true;
bool g_i4_export_ok = true;
bool g_i4_export_flat_name = false;
bool g_i4_export_write_nothing = false;
bool g_i4_import_ok = true;
bool g_i4_import_require_flat_name = false;
bool g_i4_import_flat_seen = false;
bool g_i4_import_legacy_seen = false;
bool g_i4_flag_clear_ok = true;
std::string g_i4_last_dir;
std::string g_i4_last_key;
int g_i4_last_import_slot = -1;
std::string g_i4_package_payload = "I4SAVE-PACKAGE-BYTES";
// 空槽导入语义：mock import 时记录目标 dat 是否仍存在（应为 false，MAIN_ABSENT），
// 并可模拟 i4 apply 成功后写出的主档内容（marker）。
std::string g_i4_import_dat_path;
bool g_i4_import_target_dat_present = false;
bool g_i4_write_marker_dat = false;
const std::string g_i4_marker_dat_bytes = "I4SAVE-APPLIED-SAVE-DAT";

bool i4_mock_available() { return g_i4_available; }

bool g_i4_mutate_dat_during_export = false;
std::string g_i4_dat_path_for_mutation;
bool i4_mock_export(int slot, const std::string& dir, std::string&) {
    ++g_i4_export_calls;
    g_i4_last_dir = dir;
    if (!g_i4_export_ok) return false;
    // 同快照校验用例：导出期间改写槽文件 → 模块应作废 i4save 包。
    if (g_i4_mutate_dat_during_export && !g_i4_dat_path_for_mutation.empty()) {
        (void)write_file(g_i4_dat_path_for_mutation, "MUTATED-DURING-I4SAVE");
    }
    if (g_i4_export_write_nothing) return true;
    const std::string prefix = g_i4_export_flat_name ? "slot" : "export_slot";
    return write_file(dir + "/" + prefix + std::to_string(slot + 1) + ".i4save",
                      g_i4_package_payload);
}

bool i4_mock_import(int slot, const std::string& dir, const char* key, std::string&) {
    ++g_i4_import_calls;
    g_i4_last_import_slot = slot;
    g_i4_last_dir = dir;
    g_i4_last_key = key != nullptr ? key : "";
    const std::string n = std::to_string(slot + 1);
    g_i4_import_flat_seen = ::access((dir + "/slot" + n + ".i4save").c_str(), F_OK) == 0;
    g_i4_import_legacy_seen =
        ::access((dir + "/import_slot" + n + ".i4save").c_str(), F_OK) == 0;
    if (g_i4_import_require_flat_name && !g_i4_import_flat_seen) return false;
    if (!g_i4_import_dat_path.empty()) {
        g_i4_import_target_dat_present =
            ::access(g_i4_import_dat_path.c_str(), F_OK) == 0;
        if (g_i4_write_marker_dat && g_i4_import_ok) {
            // 模拟 i4 apply 成功后由 i4 写出的主档；模块不得用 orig 覆盖该 marker。
            (void)write_file(g_i4_import_dat_path, g_i4_marker_dat_bytes);
        }
    }
    return g_i4_import_ok;
}

bool i4_mock_clear_flag() {
    ++g_i4_flag_clear_calls;
    return g_i4_flag_clear_ok;
}

save_backup::port::i4save::Ops& i4_mock_ops() {
    static save_backup::port::i4save::Ops ops{&i4_mock_available, &i4_mock_export,
                                              &i4_mock_import, &i4_mock_clear_flag};
    return ops;
}

// v6 canonical 无包段：build_bundle（i4save=nullptr）恒写入该 4 字节段（u32 0），v6
// checksum 也必须覆盖同一字节（与 empty_c18q_blob 同口径）。
const std::vector<uint8_t>& empty_i4save_blob() {
    static const std::vector<uint8_t> blob =
        save_backup::encode_i4save_segment({});
    return blob;
}

QolGameHost& fake_game_host() {
    static QolGameHost game{};
    game.game_identity.read = &fake_game_identity;
    game.target.has_capability = &fake_has_capability;
    game.target.warehouse_companion_file_state = &fake_warehouse_state;
    return game;
}

// ---- slot_operation 表：authorize（owner_identity）+ infra gate/store（与 host_sdk 同构）----
// 失败路径顺序探针：op_release 时记录 i4 备份目录是否已恢复删除（restore_now 应先于
// release 完成；旧实现析构恢复发生在 release 之后，探针会记录到目录仍存在）。
bool g_release_probe_enabled = false;
const std::string* g_release_probe_dir = nullptr;
bool g_release_probe_backup_absent_at_release = false;
bool has_entry_prefix(const std::string& dir, const std::string& prefix);

QolResult op_acquire(void*, QolOwnerToken owner, uint32_t mask, QolSlotOperationLease* out) {
    if (!contracts::succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return contracts::error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::slot_operation::acquire(owner, mask, out);
}
QolResult op_set_referenced(void*, QolOwnerToken owner, QolSlotOperationLease* lease,
                            uint32_t referenced) {
    if (!contracts::succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return contracts::error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::slot_operation::set_referenced(owner, lease, referenced);
}
QolResult op_refresh(void*, QolOwnerToken owner, uint64_t id, QolSlotOperationLease* out) {
    if (!contracts::succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return contracts::error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::slot_operation::refresh(owner, id, out);
}
QolResult op_release(void*, QolOwnerToken owner, const QolSlotOperationLease* lease) {
    if (g_release_probe_enabled && g_release_probe_dir != nullptr) {
        g_release_probe_backup_absent_at_release =
            !has_entry_prefix(*g_release_probe_dir, ".i4save-target-");
    }
    if (!contracts::succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return contracts::error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::slot_operation::release(owner, lease);
}
QolResult op_import(void*, QolOwnerToken owner, const QolSlotOperationLease* lease, int32_t slot,
                    const uint8_t* bytes, uint64_t count, QolSlotOperationApply* apply) {
    if (!contracts::succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return contracts::error(kQolErrBlocked, "not authorized", 13);
    if (apply == nullptr || apply->size < sizeof(*apply))
        return contracts::error(kQolErrInvalidArgument, "invalid apply", 12);
    apply->apply = static_cast<uint32_t>(QolSlotOperationApplyState::kUnchanged);
    const auto status = qol::infra::store::import_in_operation(
        owner, lease, slot, bytes, static_cast<std::size_t>(count), apply);
    switch (status) {
        case qol::infra::store::Status::kOk: return contracts::ok();
        case qol::infra::store::Status::kBusy:
            return contracts::error(kQolErrBusy, "slot reserved", 13);
        case qol::infra::store::Status::kNotFound:
            return contracts::error(kQolErrNotFound, "not found", 9);
        default:
            return contracts::error(kQolErrInternal, "store error", 11);
    }
}
QolResult op_delete(void*, QolOwnerToken owner, const QolSlotOperationLease* lease, int32_t slot) {
    if (!contracts::succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return contracts::error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::store::delete_in_operation(owner, lease, slot) ==
                   qol::infra::store::Status::kOk
               ? contracts::ok()
               : contracts::error(kQolErrInternal, "store error", 11);
}
QolResult op_delete_to_trash(void*, QolOwnerToken owner, const QolSlotOperationLease* lease,
                             int32_t slot, const char* trash_dir) {
    if (!contracts::succeeded(qol::host::owner_authorize_slot_operation(owner)))
        return contracts::error(kQolErrBlocked, "not authorized", 13);
    return qol::infra::store::delete_slot_to_trash(owner, lease, slot, trash_dir) ==
                   qol::infra::store::Status::kOk
               ? contracts::ok()
               : contracts::error(kQolErrInternal, "store error", 11);
}

// ---- store 面（真实 infra，两段式 read_container 转发）----
bool g_force_read_corrupt = false;
QolResult store_read_container(int32_t slot, uint8_t* out, uint32_t capacity, uint32_t* out_size) {
    if (g_force_read_corrupt) {
        *out_size = 0;
        return contracts::error(kQolErrInternal, "store error", 11);
    }
    static std::vector<std::vector<uint8_t>> keep;
    std::vector<uint8_t> probe;
    const auto status = qol::infra::store::read_container(slot, &probe);
    if (status != qol::infra::store::Status::kOk) {
        *out_size = 0;
        return status == qol::infra::store::Status::kNotFound
                   ? contracts::error(kQolErrNotFound, "not found", 9)
                   : contracts::error(kQolErrInternal, "store error", 11);
    }
    keep.push_back(std::move(probe));
    const auto& held = keep.back();
    if (held.size() > capacity) {
        *out_size = static_cast<uint32_t>(held.size());
        return contracts::error(kQolErrInvalidArgument, "size query", 10);
    }
    std::memcpy(out, held.data(), held.size());
    *out_size = static_cast<uint32_t>(held.size());
    return contracts::ok();
}
QolResult store_import_container(int32_t slot, const uint8_t* data, uint32_t size) {
    return qol::infra::store::import_container(slot, data, size) ==
                   qol::infra::store::Status::kOk
               ? contracts::ok()
               : contracts::error(kQolErrInternal, "store error", 11);
}
QolResult store_delete_slot(int32_t slot) {
    return qol::infra::store::delete_slot(slot) == qol::infra::store::Status::kOk
               ? contracts::ok()
               : contracts::error(kQolErrInternal, "store error", 11);
}

// ---- result 写入器 ----
QolResult write_ok(char* out, uint32_t capacity, uint32_t* out_size) {
    const char* body = "{\"ok\":true}";
    const uint32_t length = static_cast<uint32_t>(std::strlen(body));
    if (capacity < length) return contracts::error(kQolErrInternal, "small", 5);
    std::memcpy(out, body, length);
    *out_size = length;
    return contracts::ok();
}
QolResult write_error(const char* message, char* out, uint32_t capacity, uint32_t* out_size) {
    const std::string body = std::string("{\"ok\":false,\"error\":\"") + message + "\"}";
    const uint32_t length = static_cast<uint32_t>(body.size());
    if (capacity < length) return contracts::error(kQolErrInternal, "small", 5);
    std::memcpy(out, body.data(), length);
    *out_size = length;
    return contracts::ok();
}

// ---- save 面注入（明文直通加密：cipher = plain + 3 零尾）----
// g_encrypt_result=0 模拟「本机密钥解不开」，仅作用于 mode=1（解密：仓库可解密性探测、
// 导入预校验）；mode=0（加密）恒成功，与真实设备语义一致——密钥在，解不开的是数据。
int32_t g_encrypt_result = 1;
QolResult encrypt_passthrough(void*, int32_t, int32_t mode, const char*, int32_t* out_result) {
    if (out_result == nullptr) return contracts::error(kQolErrInvalidArgument, "bad", 3);
    *out_result = mode == 1 ? g_encrypt_result : 1;
    return contracts::ok();
}
QolResult fake_free_data(void*) { return contracts::ok(); }
QolResult fake_mark_stale() { return contracts::ok(); }
uint8_t g_plain_variant = 0;
bool g_load_data_fails = false;
bool g_hub_key_null = false;
QolResult hub_key_fn(const char** out_key) {
    *out_key = g_hub_key_null ? nullptr : "1234567";
    return contracts::ok();
}
QolResult load_data_fn(int32_t, void** out_data, int32_t* out_size) {
    if (g_load_data_fails) return contracts::error(kQolErrInternal, "internal", 8);
    // 最小可导出的明文头：块表 rel=4 → 块0 从 +12 开始，长度覆盖块0 的 33 字节字段。
    // +6 仅用于让不同用例产生不同 checksum，避免导出被内容去重。
    static std::vector<uint8_t> plain = [] {
        std::vector<uint8_t> bytes(64, 0);
        bytes[8] = 4;  // u16 块表项低字节：block0 = 8 + 4 = 12
        return bytes;
    }();
    plain[6] = g_plain_variant;
    *out_data = plain.data();
    *out_size = static_cast<int32_t>(plain.size());
    return contracts::ok();
}
int32_t g_current_slot = -1;
bool g_current_slot_fails = false;
bool g_current_slot_not_ready = false;
int32_t g_world_state = 4;
bool g_world_state_fails = false;
int32_t g_slot_exists[3] = {0, 0, 0};
int32_t g_slot_hero_index[3] = {-1, -1, -1};
int32_t g_slot_hero_level[3] = {-1, -1, -1};
int32_t g_slot_hero_class[3] = {-1, -1, -1};
QolResult slot_exists_fn(int32_t slot, int32_t* out) {
    *out = g_slot_exists[slot];
    return contracts::ok();
}
QolResult world_state_fn(int32_t* out) {
    if (g_world_state_fails) return contracts::error(kQolErrNotReady, "not ready", 9);
    *out = g_world_state;
    return contracts::ok();
}
const WorldFactsApi kWorldFacts{&world_state_fn, nullptr, nullptr, nullptr,
                                nullptr,           nullptr, nullptr};
QolResult slot_hero_index_fn(int32_t slot, int32_t* out) {
    *out = g_slot_hero_index[slot];
    return contracts::ok();
}
QolResult hero_level_fn(int32_t slot, int32_t* out) {
    *out = g_slot_hero_level[slot];
    return contracts::ok();
}
QolResult hero_class_fn(int32_t slot, int32_t* out) {
    *out = g_slot_hero_class[slot];
    return contracts::ok();
}
QolResult current_slot_fn(int32_t* out_slot) {
    if (g_current_slot_fails) return contracts::error(kQolErrInternal, "internal", 8);
    *out_slot = g_current_slot;
    // 生产 Adapter 在主菜单返回 NotReady + out=-1（game/adapter_ports/save_port.cpp:104-108）。
    if (g_current_slot_not_ready) return contracts::error(kQolErrNotReady, "not ready", 9);
    return contracts::ok();
}

QolHostSdk& fake_sdk() {
    static QolHostSdk sdk{};
    sdk.ui = &fake_ui_adapter();
    static const contracts::QolSlotOperationApi operation_api{
        {sizeof(contracts::QolSlotOperationApi), 1, 1}, nullptr, &op_acquire,
        &op_set_referenced, &op_refresh, &op_release, &op_import, &op_delete,
        &op_delete_to_trash};
    sdk.result.write_ok = &write_ok;
    sdk.result.write_error = &write_error;
    sdk.store.read_container = &store_read_container;
    sdk.store.import_container = &store_import_container;
    sdk.store.delete_slot = &store_delete_slot;
    sdk.slot_operation = &operation_api;
    return sdk;
}

SaveFactsApi& fake_save_facts() {
    static SaveFactsApi api{};
    api.hub_key = &hub_key_fn;
    api.current_slot = &current_slot_fn;
    api.load_data = &load_data_fn;
    api.slot_exists = &slot_exists_fn;
    api.slot_hero_index = &slot_hero_index_fn;
    api.hero_level = &hero_level_fn;
    api.hero_class = &hero_class_fn;
    return api;
}

QolSaveCallPort& fake_save_call() {
    static QolSaveCallPort port{};
    port.write.free_data = &fake_free_data;
    port.write.encrypt = &encrypt_passthrough;
    port.write.mark_stale = &fake_mark_stale;
    return port;
}

bool body_ok(const std::string& body) { return body.find("\"ok\":true") != std::string::npos; }

bool has_entry_prefix(const std::string& dir, const std::string& prefix) {
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) return false;
    bool found = false;
    while (dirent* ent = ::readdir(d)) {
        if (std::strncmp(ent->d_name, prefix.c_str(), prefix.size()) == 0) {
            found = true;
            break;
        }
    }
    ::closedir(d);
    return found;
}

bool has_entry_affix(const std::string& dir, const std::string& prefix,
                     const std::string& suffix) {
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) return false;
    bool found = false;
    while (dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name.size() < prefix.size() + suffix.size()) continue;
        if (name.compare(0, prefix.size(), prefix) == 0 &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            found = true;
            break;
        }
    }
    ::closedir(d);
    return found;
}

int count_entries(const std::string& dir) {
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) return 0;
    int count = 0;
    while (dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name != "." && name != "..") ++count;
    }
    ::closedir(d);
    return count;
}

int failing_unlink(const char*) {
    errno = EACCES;
    return -1;
}

// 测试临时树清理：mkdtemp 根在成功/失败路径均递归删除（目录只含本测试产物）。
void remove_tree(const std::string& path) {
    DIR* dir = ::opendir(path.c_str());
    if (dir != nullptr) {
        while (dirent* ent = ::readdir(dir)) {
            const std::string name = ent->d_name;
            if (name == "." || name == "..") continue;
            const std::string full = path + "/" + name;
            struct stat st{};
            if (::lstat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) remove_tree(full);
            else ::unlink(full.c_str());
        }
        ::closedir(dir);
    }
    ::rmdir(path.c_str());
}

std::string read_file(const std::string& path) {    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return std::string();
    std::string bytes;
    char buffer[4096];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), file)) > 0) bytes.append(buffer, n);
    std::fclose(file);
    return bytes;
}

bool write_file(const std::string& path, const std::string& bytes) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return false;
    std::fwrite(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    return true;
}

std::vector<uint8_t> read_file_vector(const std::string& path) {
    const std::string bytes = read_file(path);
    return std::vector<uint8_t>(bytes.begin(), bytes.end());
}

void append_be16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void append_be32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void append_le32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 24));
}

std::vector<uint8_t> make_c18_file(uint32_t count, int slot, uint8_t fill,
                                   uint8_t reserved0 = 0, uint8_t reserved1 = 0,
                                   uint8_t reserved2 = 0) {
    std::vector<uint8_t> bytes;
    const char magic[] = "C18BAG01";
    bytes.insert(bytes.end(), magic, magic + 8);
    append_le32(bytes, 1);
    append_le32(bytes, count);
    bytes.insert(bytes.end(), {reserved0, reserved1, reserved2});
    bytes.push_back(static_cast<uint8_t>(slot + 1));
    bytes.insert(bytes.end(), static_cast<size_t>(count) * save_backup::kC18NativeBagRecordBytes,
                  fill);
    return bytes;
}

bool write_c18_file(const std::string& path, uint32_t count, int slot, uint8_t fill) {
    const std::vector<uint8_t> bytes = make_c18_file(count, slot, fill);
    return write_file(path, std::string(bytes.begin(), bytes.end()));
}

// v5/v6 bundle 的 canonical 空 C18Q 段：build_bundle 恒写入该 16 字节段，
// checksum 自 v5 起必须覆盖同一字节（导出侧 export 同口径）。
const std::vector<uint8_t>& empty_c18q_blob() {
    static const std::vector<uint8_t> blob = save_backup::encode_c18q_segment();
    return blob;
}

std::string write_v3_bundle(const std::string& root) {
    std::vector<uint8_t> plain(16, 0);
    plain[8] = 4;
    const std::string checksum = save_backup::compute_checksum(
        save_backup::kBundleVersionV3, plain, {}, {}, empty_i4save_blob());
    const std::string meta = "{\"checksum\":\"" + checksum + "\",\"module_state\":0}";
    std::vector<uint8_t> bytes;
    append_be32(bytes, save_backup::kBundleMagic);
    append_be16(bytes, save_backup::kBundleVersionV3);
    bytes.insert(bytes.end(), {0, 0, 0, 0});
    bytes.insert(bytes.end(), 8, 0);
    append_be32(bytes, static_cast<uint32_t>(plain.size()));
    bytes.insert(bytes.end(), plain.begin(), plain.end());
    append_be32(bytes, 0);  // module
    append_be32(bytes, 0);  // v3 warehouse
    append_be16(bytes, static_cast<uint16_t>(meta.size()));
    bytes.insert(bytes.end(), meta.begin(), meta.end());
    append_be32(bytes, save_backup::crc32_ieee(bytes.data(), bytes.size()));
    const std::string dir = root + "/backups";
    const std::string path = dir + "/legacy-v3-" + checksum + ".qol.bak";
    return write_file(path, std::string(bytes.begin(), bytes.end())) ? checksum : std::string();
}

std::string write_c18_bundle(const std::string& root,
                             const save_backup::C18NativeBagImage& image,
                             const std::string& filename) {
    std::vector<uint8_t> plain(16, 0);
    plain[8] = 4;
    const std::vector<uint8_t> c18_blob = save_backup::encode_c18_native_bag_image(image);
    const std::string checksum = save_backup::compute_checksum(
        save_backup::kBundleVersion, plain, {}, {}, c18_blob, empty_c18q_blob(), empty_i4save_blob());
    const std::string meta = "{\"checksum\":\"" + checksum + "\",\"module_state\":0}";
    std::vector<uint8_t> bytes;
    if (!save_backup::build_bundle(0, 123, plain, {}, {}, meta, bytes, &image)) {
        return std::string();
    }
    const std::string path = root + "/backups/" + filename;
    return write_file(path, std::string(bytes.begin(), bytes.end())) ? checksum : std::string();
}

// 构造 bundle：orig_plain 满足块表布局（block0=8+rel），module 为给定容器；
// checksum 由内容计算（v3 覆盖 plain‖module），写入 external 根的 backups/ 目录。
std::string make_bundle(const std::string& external_root, const std::string&,
                        const std::vector<uint8_t>& module) {
    std::vector<uint8_t> plain(16, 0);
    plain[8] = 4;   // u16 块表 rel=4（低字节）：block0 = 8 + 4 = 12
    plain[12] = 0;  // slot 字节占位
    const std::string checksum =
        save_backup::compute_checksum(save_backup::kBundleVersion, plain, module, {},
                                      empty_c18q_blob(), empty_i4save_blob());
    const std::string meta =
        "{\"checksum\":\"" + checksum + "\",\"module_state\":" +
        (module.empty() ? "0" : "1") + "}";
    std::vector<uint8_t> bundle;
    save_backup::build_bundle(0, 12345, plain, module, {}, meta, bundle);
    const std::string dir = external_root + "/backups";
    if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) return std::string();
    const std::string path = dir + "/backup_s0_" + checksum + ".qol_save";
    if (!write_file(path, std::string(bundle.begin(), bundle.end()))) return std::string();
    return checksum;
}
}  // namespace

int main() {
    // ---- L6：typed command payload / 票据 ACK 契约 ----
    {
        CHECK(save_backup::api::ticket_json(7) == "{\"ok\":true,\"ticket\":7}");
        CHECK(sizeof(save_backup::api::ExportPayload) == sizeof(int32_t));
        CHECK(sizeof(save_backup::api::ImportPayload) >= sizeof(int32_t) + 13);
        CHECK(sizeof(save_backup::api::DeletePayload) == 13);
        save_backup::api::ImportPayload import{};
        import.slot = 2;
        std::memcpy(import.checksum, "89abcdef0123", 12);
        CHECK(import.checksum[12] == '\0');
        CHECK(std::string(import.checksum) == "89abcdef0123");
        char out[16] = {};
        uint32_t out_size = 0;
        CHECK(save_backup::api::copy_result("{\"ok\":true}", out, sizeof(out), &out_size));
        CHECK(std::string(out, out_size) == "{\"ok\":true}");
        CHECK(!save_backup::api::copy_result("0123456789abcdefg", out, sizeof(out), &out_size));
    }
    static_assert(sizeof(kSaveBackupRouteFacts) / sizeof(kSaveBackupRouteFacts[0]) == 4);
    const char* const route_paths[] = {
        "/api/system/backup/export", "/api/system/backup/list",
        "/api/system/backup/import", "/api/system/backup/delete",
    };
    for (uint32_t index = 0; index < 4; ++index) {
        CHECK(std::strcmp(kSaveBackupRouteFacts[index].path, route_paths[index]) == 0);
        CHECK(std::strcmp(kSaveBackupRouteFacts[index].owner, "save_backup") == 0);
        CHECK(kSaveBackupRouteFacts[index].op_gated == 0);
        CHECK(kSaveBackupRouteFacts[index].lease_required == 1);
    }
    CHECK(kSaveBackupRouteFacts[0].method == HttpMethod::kPost);
    CHECK(kSaveBackupRouteFacts[1].method == HttpMethod::kGet);
    CHECK(kSaveBackupRouteFacts[2].method == HttpMethod::kPost);
    CHECK(kSaveBackupRouteFacts[3].method == HttpMethod::kPost);

    char dir[] = "save_backup_gate_XXXXXX";
    CHECK(::mkdtemp(dir) != nullptr);
    const std::string root = dir;
    const std::string data_dir = root + "/data";
    const std::string save_dir = data_dir + "/game-files";
    CHECK(::mkdir(data_dir.c_str(), 0755) == 0);
    CHECK(::mkdir(save_dir.c_str(), 0755) == 0);
    const std::string dat_path = save_dir + "/save0.dat";
    const std::string original_dat = "ORIGINAL-DAT-CONTENT";
    CHECK(write_file(dat_path, original_dat));

    CHECK(qol::host::owner_register(&identity));
    CHECK(qol::host::owner_register(&occupier));
    CHECK(qol::host::owner_bind_store(&identity, "module-saves"));
    CHECK(qol::host::owner_bind_slot_operation(&identity));
    CHECK(qol::host::owner_bind_slot_operation(&occupier));
    uint64_t generation = 0;
    CHECK(qol::host::owner_identity_api().query(&identity, &g_owner, &generation).ok == kQolOk);
    CHECK(qol::host::owner_identity_api().query(&occupier, &g_occupier, &generation).ok == kQolOk);

    qol::infra::store::init(root.c_str());
    save_backup_init(data_dir.c_str(), root.c_str());
    save_backup_bind_context(&fake_sdk(), &fake_save_facts(), &fake_save_call(),
                             &fake_game_host(), g_owner);
    save_backup_bind_world_facts(&kWorldFacts);

    // 预置 slot0 sidecar 容器（module 来源），bundle 携带它使 sidecar 步骤真实执行。
    CHECK(qol::infra::store::reset_slot(0) == qol::infra::store::Status::kOk);
    uint8_t payload = 9;
    CHECK(qol::infra::store::write_section(0, "m", 1, &payload, 1) ==
          qol::infra::store::Status::kOk);
    std::vector<uint8_t> module_container;
    CHECK(qol::infra::store::read_container(0, &module_container) ==
          qol::infra::store::Status::kOk);

    const std::string checksum = make_bundle(root, "aaaaaaaaaaaa", module_container);
    CHECK(!checksum.empty());

    // ---- B1：文件类别注册表 ----
    {
        size_t class_count = 0;
        const auto* classes = qol::features::save_backup::backup_file_classes(&class_count);
        CHECK(class_count == 3 && classes != nullptr);
        CHECK(classes[0].kind == qol::features::save_backup::BackupFileKind::kOriginalDat);
        CHECK(std::strcmp(classes[0].id, "original_dat") == 0);
        CHECK(classes[0].meta_state_field == nullptr);
        CHECK(classes[0].checksum_participates && classes[0].delete_participates);
        CHECK(classes[1].kind == qol::features::save_backup::BackupFileKind::kModuleSidecar);
        CHECK(std::strcmp(classes[1].id, "module_sidecar") == 0);
        CHECK(std::strcmp(classes[1].meta_state_field, "module_state") == 0);
        CHECK(classes[1].checksum_participates && classes[1].delete_participates);
        CHECK(classes[2].kind == qol::features::save_backup::BackupFileKind::kWarehouseCompanion);
        CHECK(std::strcmp(classes[2].id, "warehouse_companion") == 0);
        CHECK(classes[2].meta_state_field == nullptr);
        CHECK(classes[2].checksum_participates && classes[2].delete_participates);
    }

    // ---- B1：snapshot 收集与旧 checksum 口径一致（dat → module → warehouse）----
    {
        qol::features::save_backup::SlotSnapshot snapshot;
        std::string snapshot_error;
        CHECK(qol::features::save_backup::collect_slot_snapshot(0, snapshot, snapshot_error));
        CHECK(snapshot.module.state ==
              qol::features::save_backup::CollectedSidecar::State::kPresent);
        CHECK(snapshot.module.bytes == module_container);
        CHECK(snapshot.warehouse.files.empty());
        const std::vector<uint8_t> wh_blob =
            save_backup::encode_warehouse(snapshot.warehouse.files);
        const std::string expected_checksum = save_backup::compute_checksum(
            save_backup::kBundleVersion, snapshot.dat.plain, snapshot.module.bytes, wh_blob, {},
            empty_c18q_blob(), empty_i4save_blob());
        const std::string snapshot_export = save_backup_export_json(0);
        std::string actual_checksum;
        CHECK(save_backup::json_find_string(snapshot_export, "checksum", actual_checksum));
        CHECK(actual_checksum == expected_checksum);
        std::string exported_name;
        CHECK(save_backup::json_find_string(snapshot_export, "file_name", exported_name));
        CHECK(exported_name.size() > 8 &&
              exported_name.compare(exported_name.size() - 8, 8, ".qol.bak") == 0);
    }

    // ---- B1：wh4 收集失败沿用原错误串 ----
    {
        const std::string too_big = save_dir + "/save0.dat.wh4-0000000000000002";
        CHECK(write_file(too_big, std::string(4 * 1024 * 1024 + 1, 'X')));
        qol::features::save_backup::SlotSnapshot snapshot;
        std::string error;
        CHECK(!qol::features::save_backup::collect_slot_snapshot(0, snapshot, error));
        CHECK(error == "warehouse file too large");
        CHECK(::unlink(too_big.c_str()) == 0);

        // 读失败仅在非 root 下可稳定构造（root 忽略 000 权限）。
        if (::geteuid() != 0) {
            const std::string unreadable = save_dir + "/save0.dat.wh4-0000000000000003";
            CHECK(write_file(unreadable, "X"));
            CHECK(::chmod(unreadable.c_str(), 0000) == 0);
            qol::features::save_backup::SlotSnapshot failed;
            std::string read_error;
            CHECK(!qol::features::save_backup::collect_slot_snapshot(0, failed, read_error));
            CHECK(read_error == "warehouse read failed");
            (void)::chmod(unreadable.c_str(), 0644);
            CHECK(::unlink(unreadable.c_str()) == 0);
        }
    }

    // ---- SB-01：缓存未刷新时导出仍成功，hero 字段为 -1（不调用游戏槽读取）----
    g_plain_variant = 0;
    const std::string cold_export = save_backup_export_json(0);
    CHECK(body_ok(cold_export));
    CHECK(cold_export.find("\"hero_level\":-1") != std::string::npos);
    CHECK(cold_export.find("\"hero_index\":-1") != std::string::npos);
    CHECK(cold_export.find("\"class_idx\":-1") != std::string::npos);

    // ---- SB-01：主线程刷新缓存后导出使用缓存值 ----
    g_slot_exists[0] = 1;
    g_slot_hero_index[0] = 2;
    g_slot_hero_level[0] = 42;
    g_slot_hero_class[0] = 3;
    save_backup_refresh_slot_meta_cache();
    g_plain_variant = 1;
    const std::string warm_export = save_backup_export_json(0);
    CHECK(body_ok(warm_export));
    CHECK(warm_export.find("\"hero_level\":42") != std::string::npos);
    CHECK(warm_export.find("\"hero_index\":2") != std::string::npos);
    CHECK(warm_export.find("\"class_idx\":3") != std::string::npos);

    // ---- SB-08：lease 被占 → 导出失败，dat/备份目录无新增 ----
    const int backups_before = count_entries(root + "/backups");
    QolSlotOperationLease export_blocker{};
    export_blocker.size = sizeof(export_blocker);
    CHECK(qol::infra::slot_operation::acquire(g_occupier, 1, &export_blocker).ok == kQolOk);
    const std::string export_denied = save_backup_export_json(0);
    CHECK(export_denied.find("slot operation unavailable") != std::string::npos);
    CHECK(qol::infra::slot_operation::release(g_occupier, &export_blocker).ok == kQolOk);
    CHECK(count_entries(root + "/backups") == backups_before);
    CHECK(read_file(dat_path) == original_dat);

    // ---- SB-12：payload 被改写但 meta checksum 未变 → 导入/删除拒绝 ----
    {
        std::vector<uint8_t> plain_a(16, 0x11);
        std::vector<uint8_t> plain_b = plain_a;
        plain_b[5] ^= 0xFF;
        const std::string tampered_ck =
            save_backup::compute_checksum(save_backup::kBundleVersion, plain_a, {}, {}, empty_i4save_blob());
        std::vector<uint8_t> tampered;
        save_backup::build_bundle(0, 1, plain_b, {}, {},
                                  "{\"checksum\":\"" + tampered_ck + "\",\"module_state\":0}",
                                  tampered);
        const std::string tampered_path =
            root + "/backups/tampered_" + tampered_ck + ".qol_save";
        CHECK(write_file(tampered_path, std::string(tampered.begin(), tampered.end())));
        const std::string tampered_import =
            save_backup_import_json(tampered_ck.c_str(), 1);
        CHECK(tampered_import.find("backup checksum mismatch") != std::string::npos);
        const std::string tampered_delete =
            save_backup_delete_json(tampered_ck.c_str());
        CHECK(tampered_delete.find("backup checksum mismatch") != std::string::npos);
        CHECK(::access(tampered_path.c_str(), F_OK) == 0);
    }

    // ---- SB-12：v2 旧公式（warehouse 不参与 checksum）仍可导入 ----
    {
        save_backup::WarehouseFile wf;
        wf.suffix = ".wh4-000001a043a2bba1";
        wf.data = {0xAA, 0xBB, 0xCC, 0xDD};
        const std::vector<uint8_t> wh_blob = save_backup::encode_warehouse_v2({wf});
        std::vector<uint8_t> plain_v2(16, 0);
        plain_v2[8] = 4;
        const std::string ck_v2 =
            save_backup::compute_checksum(save_backup::kBundleVersionV2, plain_v2, {}, wh_blob, empty_i4save_blob());
        std::vector<uint8_t> v2;
        const std::string meta_v2 = "{\"checksum\":\"" + ck_v2 + "\",\"module_state\":0}";
        append_be32(v2, save_backup::kBundleMagic);
        append_be16(v2, save_backup::kBundleVersionV2);
        v2.insert(v2.end(), {0, 0, 0, 0});  // source_slot + reserved
        v2.insert(v2.end(), 8, 0);           // export_time_ms
        append_be32(v2, static_cast<uint32_t>(plain_v2.size()));
        v2.insert(v2.end(), plain_v2.begin(), plain_v2.end());
        append_be32(v2, 0);  // module
        append_be32(v2, static_cast<uint32_t>(wh_blob.size()));
        v2.insert(v2.end(), wh_blob.begin(), wh_blob.end());
        append_be16(v2, static_cast<uint16_t>(meta_v2.size()));
        v2.insert(v2.end(), meta_v2.begin(), meta_v2.end());
        append_be32(v2, save_backup::crc32_ieee(v2.data(), v2.size()));
        const std::string v2_path = root + "/backups/v2_" + ck_v2 + ".qol_save";
        CHECK(write_file(v2_path, std::string(v2.begin(), v2.end())));
        // 非 additive：bundle 外的现存 wh4 后缀删除，bundle 内后缀照常写入。
        const std::string keep_wh = save_dir + "/save2.dat.wh4-keep000000000001";
        CHECK(write_file(keep_wh, "KEEP-WH4"));
        const std::string v2_import = save_backup_import_json(ck_v2.c_str(), 2);
        CHECK(body_ok(v2_import));
        CHECK(::access((save_dir + "/save2.dat.wh4-000001a043a2bba1").c_str(), F_OK) == 0);
        CHECK(::access(keep_wh.c_str(), F_OK) != 0);  // bundle 未列出 → 删除
    }

    // ---- 导入门禁：游戏运行中（world state != 4）拒绝，dat/sidecar 均不变 ----
    g_world_state = 5;
    g_current_slot = 0;
    {
        const std::string in_game = save_backup_import_json(checksum.c_str(), 0);
        CHECK(in_game.find("import requires main menu") != std::string::npos);
        CHECK(read_file(dat_path) == original_dat);
        std::vector<uint8_t> gate_container;
        CHECK(qol::infra::store::read_container(0, &gate_container) ==
              qol::infra::store::Status::kOk);
        CHECK(gate_container == module_container);
    }
    // ---- world.facts 读取失败 → 回退 current_slot；失败 fail-closed ----
    g_world_state_fails = true;
    g_current_slot_fails = true;
    {
        const std::string unavailable = save_backup_import_json(checksum.c_str(), 0);
        CHECK(unavailable.find("save state unavailable") != std::string::npos);
        CHECK(read_file(dat_path) == original_dat);
        std::vector<uint8_t> gate_container;
        CHECK(qol::infra::store::read_container(0, &gate_container) ==
              qol::infra::store::Status::kOk);
        CHECK(gate_container == module_container);
    }
    g_world_state_fails = false;
    g_current_slot_fails = false;
    g_current_slot = -1;
    g_world_state = 4;

    // ---- 门禁判定矩阵：world.facts 优先，失败回退 current_slot ----
    {
        // 主菜单（state=4）即使 current_slot 仍保留旧槽也允许；用不存在 checksum 证明越过了门禁。
        g_world_state = 4;
        g_current_slot = 0;
        CHECK(save_backup_import_json("ffffffffffff", 0).find("backup not found") !=
              std::string::npos);
        // 非主菜单拒绝。
        g_world_state = 5;
        g_current_slot = -1;
        CHECK(save_backup_import_json("ffffffffffff", 0).find("import requires main menu") !=
              std::string::npos);
        // world.facts 失败：回退 current_slot=-1 允许。
        g_world_state_fails = true;
        g_current_slot = -1;
        CHECK(save_backup_import_json("ffffffffffff", 0).find("backup not found") !=
              std::string::npos);
        // world.facts 失败：回退 current_slot=0 拒绝。
        g_current_slot = 0;
        CHECK(save_backup_import_json("ffffffffffff", 0).find("import requires main menu") !=
              std::string::npos);
        g_world_state_fails = false;
        g_current_slot = -1;
        g_world_state = 4;
    }

    // ---- 导入门禁：主菜单内的原生存档选择页（main_menu_save_slot）禁止导入 ----
    {
        const std::string dat_before = read_file(dat_path);
        // state=4 + 原生存档选择页 → 拒绝，dat 不变。
        g_test_screen_name = "main_menu_save_slot";
        g_world_state = 4;
        g_current_slot = -1;
        CHECK(save_backup_import_json("ffffffffffff", 0).find(
                  "import requires leaving save slot screen") != std::string::npos);
        CHECK(read_file(dat_path) == dat_before);
        // 其他 screen 继续放行。
        g_test_screen_name = "settings";
        CHECK(save_backup_import_json("ffffffffffff", 0).find("backup not found") !=
              std::string::npos);
        g_test_screen_name = "main_menu";
        CHECK(save_backup_import_json("ffffffffffff", 0).find("backup not found") !=
              std::string::npos);
        // state!=4 时仍按现有拒绝，screen 无关。
        g_test_screen_name = "main_menu_save_slot";
        g_world_state = 5;
        CHECK(save_backup_import_json("ffffffffffff", 0).find("import requires main menu") !=
              std::string::npos);
        // screen 查询不可用（函数缺失/失败）→ 不误拒，继续现有行为。
        g_world_state = 4;
        g_screen_name_fails = true;
        CHECK(save_backup_import_json("ffffffffffff", 0).find("backup not found") !=
              std::string::npos);
        fake_ui_adapter().screen_name = nullptr;
        CHECK(save_backup_import_json("ffffffffffff", 0).find("backup not found") !=
              std::string::npos);
        fake_ui_adapter().screen_name = &fake_screen_name;
        g_screen_name_fails = false;
        g_test_screen_name.clear();
        g_world_state = 4;
    }

    // ---- 导出 fail-closed：单个 wh4 超过 4 MiB → 整次导出失败，不组装 bundle ----
    const std::string export_ok = save_backup_export_json(0);
    CHECK(body_ok(export_ok));
    // ---- SB-05：sidecar corrupt → 整次导出失败 ----
    g_force_read_corrupt = true;
    const std::string export_corrupt = save_backup_export_json(0);
    g_force_read_corrupt = false;
    CHECK(export_corrupt.find("module container unreadable") != std::string::npos);
    const std::string big_wh = save_dir + "/save0.dat.wh4-0000000000000001";
    CHECK(write_file(big_wh, std::string(4 * 1024 * 1024 + 1, 'X')));
    const std::string too_big = save_backup_export_json(0);
    CHECK(too_big.find("warehouse file too large") != std::string::npos);
    CHECK(::unlink(big_wh.c_str()) == 0);

    // ---- gate 被占：import/删槽在首次写删前拒绝，dat 未被改 ----
    QolSlotOperationLease blocker{};
    blocker.size = sizeof(blocker);
    CHECK(qol::infra::slot_operation::acquire(g_occupier, 1, &blocker).ok == kQolOk);
    const std::string denied = save_backup_import_json(checksum.c_str(), 0);
    CHECK(denied.find("slot operation unavailable") != std::string::npos);
    CHECK(read_file(dat_path) == original_dat);
    const std::string delete_denied = save_backup_delete_slot_json(0);
    CHECK(delete_denied.find("slot operation unavailable") != std::string::npos);
    CHECK(read_file(dat_path) == original_dat);
    CHECK(qol::infra::slot_operation::release(g_occupier, &blocker).ok == kQolOk);

    // ---- 无占用：import 放行（module 非空经 lease 显式入口），成功后 lease 释放 ----
    // 主菜单真实形态：world.facts 不可用且 current_slot 返回 NotReady/out=-1，回退门禁放行。
    g_world_state_fails = true;
    g_current_slot_not_ready = true;
    const std::string imported = save_backup_import_json(checksum.c_str(), 0);
    g_current_slot_not_ready = false;
    g_world_state_fails = false;
    CHECK(body_ok(imported));
    CHECK(read_file(dat_path) != original_dat);  // dat 已被 bundle 明文覆盖
    // lease 已释放：occupier 现在能 acquire 同槽。
    QolSlotOperationLease verify{};
    verify.size = sizeof(verify);
    CHECK(qol::infra::slot_operation::acquire(g_occupier, 1, &verify).ok == kQolOk);
    CHECK(qol::infra::slot_operation::release(g_occupier, &verify).ok == kQolOk);

    // ---- 删槽：无占用时放行；dat/sidecar/wh4/i4 散文件/C18/trash/index 全部清理 ----
    const std::string delete_wh = save_dir + "/save0.dat.wh4-0000000000000004";
    CHECK(write_file(delete_wh, "WH4-DELETE"));
    // c18q/i4 散文件按存在性参与删槽（对应旧版本从未发布，删槽一并清理）。
    // save_dir 与 data_dir 各放一份同名文件，验证 trash 目标名唯一化（序号前缀）
    // 后互不覆盖。
    const std::string del_i4sum = save_dir + "/save0.dat.i4sum";
    const std::string del_i4sum_data = data_dir + "/save0.dat.i4sum";
    const std::string del_gems = data_dir + "/i4_gems_0.dat";
    const std::string del_prefix = data_dir + "/prefix0.a.dat";
    const std::string del_prefix_save = save_dir + "/prefix0.a.dat";
    const std::string del_gemtmp = data_dir + "/.i4gem-0-crash.blob";
    CHECK(write_file(del_i4sum, "I4SUM-DEL"));
    CHECK(write_file(del_i4sum_data, "I4SUM-DEL-DATA"));
    CHECK(write_file(del_gems, "GEMS-DEL"));
    CHECK(write_file(del_prefix, "PREFIX-DEL"));
    CHECK(write_file(del_prefix_save, "PREFIX-DEL-SAVE"));
    CHECK(write_file(del_gemtmp, "GEMTMP-DEL"));
    // C18 per-slot 文件按存在性参与删槽；共享 C18Lbag.dat 是游戏 selector 的全局
    // fallback，不属于单槽，删单槽不能删它。
    const std::string slot1_c18 = data_dir + "/C18Lbag2.dat";
    CHECK(write_c18_file(slot1_c18, save_backup::kC18NativeBagLegacyRecordCount, 1, 0x31));
    const std::string slot2_c18 = data_dir + "/C18Lwh3.dat";
    CHECK(write_c18_file(slot2_c18, save_backup::kC18NativeBagModernRecordCount, 2, 0x32));
    const std::string shared_c18 = data_dir + "/C18Lbag.dat";
    CHECK(write_c18_file(shared_c18, save_backup::kC18NativeBagModernRecordCount, 0, 0x33));
    const std::string deleted = save_backup_delete_slot_json(0);
    CHECK(body_ok(deleted));
    CHECK(::access(dat_path.c_str(), F_OK) != 0);
    CHECK(::access(delete_wh.c_str(), F_OK) != 0);
    CHECK(::access(del_i4sum.c_str(), F_OK) != 0);
    CHECK(::access(del_i4sum_data.c_str(), F_OK) != 0);  // 同名另一份也删
    CHECK(::access(del_gems.c_str(), F_OK) != 0);
    CHECK(::access(del_prefix.c_str(), F_OK) != 0);
    CHECK(::access(del_prefix_save.c_str(), F_OK) != 0);
    CHECK(::access(del_gemtmp.c_str(), F_OK) != 0);
    CHECK(::access(slot1_c18.c_str(), F_OK) == 0);  // 属于其他槽，不删
    CHECK(::access(slot2_c18.c_str(), F_OK) == 0);
    CHECK(::access(shared_c18.c_str(), F_OK) == 0);  // 共享 fallback 不删
    CHECK(!has_entry_prefix(save_dir, ".sb-trash-"));
    CHECK(!has_entry_prefix(root + "/saves", ".sb-trash-"));
    CHECK(!has_entry_prefix(root + "/backups", ".trash-"));

    // ---- 删槽（只有 C18 文件、无 dat/sidecar/wh4）：该槽仍能删除 ----
    const std::string deleted_slot1 = save_backup_delete_slot_json(1);
    CHECK(body_ok(deleted_slot1));
    CHECK(::access(slot1_c18.c_str(), F_OK) != 0);  // C18Lbag2.dat 已删
    CHECK(::access(slot2_c18.c_str(), F_OK) == 0);
    CHECK(::access(shared_c18.c_str(), F_OK) == 0);
    // 清理 slot2 per-slot 与共享文件，避免影响后续自动备份与 C18 段用例。
    CHECK(::unlink(slot2_c18.c_str()) == 0);
    CHECK(::unlink(shared_c18.c_str()) == 0);

    // ---- 删槽（只有 i4 散文件、无 dat/sidecar/wh4/C18）：仍算 save exists 并能删除 ----
    // 用 slot 1：其他槽（slot 2）仍有 dat，save 目录可按 save*.dat 定位（生产形态）。
    const std::string only_i4sum = save_dir + "/save1.dat.i4sum";
    const std::string only_gems = data_dir + "/i4_gems_1.dat";
    const std::string only_prefix = data_dir + "/prefix1.a.dat";
    CHECK(write_file(only_i4sum, "I4SUM-ONLY"));
    CHECK(write_file(only_gems, "GEMS-ONLY"));
    CHECK(write_file(only_prefix, "PREFIX-ONLY"));
    const std::string deleted_slot1_only_i4 = save_backup_delete_slot_json(1);
    CHECK(body_ok(deleted_slot1_only_i4));
    CHECK(::access(only_i4sum.c_str(), F_OK) != 0);
    CHECK(::access(only_gems.c_str(), F_OK) != 0);
    CHECK(::access(only_prefix.c_str(), F_OK) != 0);
    CHECK(!has_entry_prefix(save_dir, ".sb-trash-"));
    CHECK(!has_entry_prefix(data_dir, ".sb-trash-"));

    // ---- 删槽 unlink 失败：dat/sidecar/wh4/i4 散文件全部移回，内容不变 ----
    CHECK(write_file(dat_path, original_dat));
    CHECK(qol::infra::store::write_section(0, "m", 1, &payload, 1) ==
          qol::infra::store::Status::kOk);
    const std::string rollback_wh = save_dir + "/save0.dat.wh4-0000000000000005";
    CHECK(write_file(rollback_wh, "WH4-ROLLBACK"));
    const std::string rb_i4sum = save_dir + "/save0.dat.i4sum";
    const std::string rb_i4sum_data = data_dir + "/save0.dat.i4sum";
    const std::string rb_gems = data_dir + "/i4_gems_0.dat";
    const std::string rb_prefix_save = save_dir + "/prefix0.a.dat";
    CHECK(write_file(rb_i4sum, "I4SUM-ROLLBACK"));
    CHECK(write_file(rb_i4sum_data, "I4SUM-ROLLBACK-DATA"));
    CHECK(write_file(rb_gems, "GEMS-ROLLBACK"));
    CHECK(write_file(rb_prefix_save, "PREFIX-ROLLBACK-SAVE"));
    std::vector<uint8_t> before_failed_delete;
    CHECK(qol::infra::store::read_container(0, &before_failed_delete) ==
          qol::infra::store::Status::kOk);
    qol::infra::store::set_unlink_for_test(&failing_unlink);
    const std::string delete_failed = save_backup_delete_slot_json(0);
    qol::infra::store::set_unlink_for_test(nullptr);
    CHECK(delete_failed.find("delete incomplete") != std::string::npos);
    CHECK(read_file(dat_path) == original_dat);
    std::vector<uint8_t> after_failed_delete;
    CHECK(qol::infra::store::read_container(0, &after_failed_delete) ==
          qol::infra::store::Status::kOk);
    CHECK(after_failed_delete == before_failed_delete);
    CHECK(read_file(rollback_wh) == "WH4-ROLLBACK");
    CHECK(read_file(rb_i4sum) == "I4SUM-ROLLBACK");
    CHECK(read_file(rb_i4sum_data) == "I4SUM-ROLLBACK-DATA");  // 同名两份各自恢复
    CHECK(read_file(rb_gems) == "GEMS-ROLLBACK");
    CHECK(read_file(rb_prefix_save) == "PREFIX-ROLLBACK-SAVE");
    CHECK(::unlink(rollback_wh.c_str()) == 0);
    CHECK(::unlink(rb_i4sum.c_str()) == 0);
    CHECK(::unlink(rb_i4sum_data.c_str()) == 0);
    CHECK(::unlink(rb_gems.c_str()) == 0);
    CHECK(::unlink(rb_prefix_save.c_str()) == 0);
    CHECK(!has_entry_prefix(save_dir, ".sb-trash-"));
    CHECK(!has_entry_prefix(root + "/saves", ".sb-trash-"));
    CHECK(!has_entry_prefix(root + "/backups", ".trash-"));

    // ---- 游戏删档 hook：i4 散文件同名两份都清理（dat 已被游戏删除，hook 只清残留）----
    {
        const std::string hook_i4sum_save = save_dir + "/save2.dat.i4sum";
        const std::string hook_i4sum_data = data_dir + "/save2.dat.i4sum";
        const std::string hook_prefix_data = data_dir + "/prefix2.a.dat";
        const std::string hook_prefix_save = save_dir + "/prefix2.a.dat";
        CHECK(write_file(hook_i4sum_save, "I4SUM-HOOK-SAVE"));
        CHECK(write_file(hook_i4sum_data, "I4SUM-HOOK-DATA"));
        CHECK(write_file(hook_prefix_data, "PREFIX-HOOK-DATA"));
        CHECK(write_file(hook_prefix_save, "PREFIX-HOOK-SAVE"));
        // feature.h 的 hook 入口在全局命名空间。
        save_backup_slot_deleted_sync(2);
        CHECK(::access(hook_i4sum_save.c_str(), F_OK) != 0);
        CHECK(::access(hook_i4sum_data.c_str(), F_OK) != 0);
        CHECK(::access(hook_prefix_data.c_str(), F_OK) != 0);
        CHECK(::access(hook_prefix_save.c_str(), F_OK) != 0);
        CHECK(!has_entry_prefix(save_dir, ".sb-trash-"));
        CHECK(!has_entry_prefix(data_dir, ".sb-trash-"));
        CHECK(!has_entry_prefix(root + "/backups", ".trash-"));
    }

    // ---- C：自动备份条目与自动导入 ----
    {
        save_backup_autobackup_pre_save(0);
        const std::string auto_path = root + "/backups/autobackup/autosave_s0.qol.bak";
        const std::string auto_entry = save_backup_auto_entry_json(0);
        CHECK(body_ok(auto_entry));
        CHECK(auto_entry.find("\"backup\":null") == std::string::npos);
        std::string entry_checksum;
        CHECK(save_backup::json_find_string(auto_entry, "checksum", entry_checksum));
        std::vector<uint8_t> auto_bytes = read_file_vector(auto_path);
        save_backup::ParsedBundle auto_parsed;
        CHECK(!auto_bytes.empty());
        CHECK(save_backup::parse_bundle(auto_bytes.data(), auto_bytes.size(), auto_parsed));
        CHECK(entry_checksum ==
              save_backup::compute_checksum(auto_parsed.bundle_version, auto_parsed.orig_plain,
                                            auto_parsed.module, auto_parsed.warehouse_blob,
                                            auto_parsed.c18_native_bag_blob,
                                            auto_parsed.c18q_blob, auto_parsed.i4save_blob));
        long long auto_map_id = -1;
        long long auto_hero_level = -999;
        long long auto_hero_index = -999;
        long long auto_class_idx = -999;
        CHECK(save_backup::json_find_int(auto_entry, "map_id", auto_map_id));
        CHECK(auto_map_id == 4);
        CHECK(save_backup::json_find_int(auto_entry, "hero_level", auto_hero_level));
        CHECK(auto_hero_level == 42);
        CHECK(save_backup::json_find_int(auto_entry, "hero_index", auto_hero_index));
        CHECK(auto_hero_index == 2);
        CHECK(save_backup::json_find_int(auto_entry, "class_idx", auto_class_idx));
        CHECK(auto_class_idx == 3);
        CHECK(save_backup_auto_entry_json(2) == "{\"ok\":true,\"backup\":null}");

        // 自动备份不进入手动列表。
        CHECK(save_backup_list_json().find("autosave_s0") == std::string::npos);

        // 导入回原槽。
        const int manual_files_before = count_entries(root + "/backups");
        const std::string import_same = save_backup_import_auto_json(0, 0);
        CHECK(body_ok(import_same));
        CHECK(read_file(dat_path) != original_dat);
        CHECK(count_entries(root + "/backups") == manual_files_before);

        // 导入到另一槽。
        const std::string import_other = save_backup_import_auto_json(0, 1);
        CHECK(body_ok(import_other));
        CHECK(::access((save_dir + "/save1.dat").c_str(), F_OK) == 0);

        // 非主菜单：沿用现有门禁文案。
        g_world_state = 5;
        g_current_slot = 0;
        const std::string gated = save_backup_import_auto_json(0, 0);
        g_current_slot = -1;
        g_world_state = 4;
        CHECK(gated.find("import requires main menu") != std::string::npos);

        // 自动备份损坏：沿用现有读取错误文案。
        CHECK(write_file(auto_path, "CORRUPT"));
        const std::string corrupt = save_backup_import_auto_json(0, 0);
        CHECK(corrupt.find("backup unreadable or corrupt") != std::string::npos);
        // 让后续自动备份指纹用例重新导出（避免跳过损坏文件）。
        CHECK(::unlink((root + "/backups/autobackup/autosave_s0.fingerprint").c_str()) == 0);
    }

    // ---- sidecar 回滚完整 → lease 释放：primary 写入被占位目录阻断（store 面未变更）----
    const std::string module_saves = root + "/saves";
    CHECK(::mkdir(module_saves.c_str(), 0755) == 0 || errno == EEXIST);
    // store 的 primary 路径为 slot-0.qol-save，write_atomic 的临时文件为同名 + .tmp。
    const std::string blocked_primary_tmp = module_saves + "/slot-0.qol-save.tmp";
    CHECK(write_file(dat_path, original_dat));
    // 删槽段已清掉 sidecar：重建（generation 会推进，比较基线用重建后的快照）。
    CHECK(qol::infra::store::write_section(0, "m", 1, &payload, 1) ==
          qol::infra::store::Status::kOk);
    std::vector<uint8_t> rebuilt_container;
    CHECK(qol::infra::store::read_container(0, &rebuilt_container) ==
          qol::infra::store::Status::kOk);
    const std::string checksum2 = make_bundle(root, "bbbbbbbbbbbb", rebuilt_container);
    CHECK(::mkdir(blocked_primary_tmp.c_str(), 0755) == 0);
    const std::string failed_primary = save_backup_import_json(checksum2.c_str(), 0);
    CHECK(failed_primary.find("module container import failed") != std::string::npos);
    CHECK(failed_primary.find("rollback failed") == std::string::npos);  // 回滚完整
    CHECK(read_file(dat_path) == original_dat);  // dat 已回滚
    std::vector<uint8_t> untouched_container;
    CHECK(qol::infra::store::read_container(0, &untouched_container) ==
          qol::infra::store::Status::kOk);
    CHECK(untouched_container == rebuilt_container);  // store 面未被改动
    // 回滚完整 → lease 释放（occupier 可 acquire）。
    CHECK(qol::infra::slot_operation::acquire(g_occupier, 1, &verify).ok == kQolOk);
    CHECK(qol::infra::slot_operation::release(g_occupier, &verify).ok == kQolOk);
    CHECK(::rmdir(blocked_primary_tmp.c_str()) == 0);

    // ---- primary 已提交而 last-good 失败：恢复被阻断 → 回滚失败保留 referenced lease
    // 与证据，不伪装收尾成功 ----
    const std::string blocked_last_good_tmp = module_saves + "/slot-0.qol-save.last-good.tmp";
    CHECK(write_file(dat_path, original_dat));
    const std::string checksum3 = make_bundle(root, "cccccccccccc", rebuilt_container);
    CHECK(::mkdir(blocked_last_good_tmp.c_str(), 0755) == 0);
    const std::string failed_last_good = save_backup_import_json(checksum3.c_str(), 0);
    CHECK(failed_last_good.find("rollback failed") != std::string::npos);
    CHECK(read_file(dat_path) == original_dat);  // dat 已回滚
    // sidecar 恢复被阻断：primary 已被 import 改写，回滚失败证据保留。
    std::vector<uint8_t> degraded_container;
    CHECK(qol::infra::store::read_container(0, &degraded_container) ==
          qol::infra::store::Status::kOk);
    CHECK(has_entry_affix(root + "/backups/.rollback", "save0.dat.", ".qol-save"));
    // referenced lease 保留：新 gate 申请被拒（occupier 不能接管）。
    CHECK(qol::infra::slot_operation::acquire(g_occupier, 1, &verify).code == kQolErrBusy);
    CHECK(::rmdir(blocked_last_good_tmp.c_str()) == 0);

    // ---- B3：指定目录导出核心（原子覆盖、无 tmp 残留）----
    const std::string auto_dir = root + "/backups/autobackup";
    std::string core_error;
    CHECK(save_backup_export_slot_to_dir(0, auto_dir.c_str(), "manual_test.qol_save",
                                         &core_error));
    CHECK(::access((auto_dir + "/manual_test.qol_save").c_str(), F_OK) == 0);
    CHECK(!has_entry_prefix(auto_dir, "manual_test.qol_save.tmp-"));
    CHECK(save_backup_export_slot_to_dir(0, auto_dir.c_str(), "manual_test.qol_save",
                                         &core_error));
    CHECK(!has_entry_prefix(auto_dir, "manual_test.qol_save.tmp-"));
    {
        std::vector<uint8_t> manual_bytes;
        save_backup::ParsedBundle manual;
        manual_bytes = read_file_vector(auto_dir + "/manual_test.qol_save"); CHECK(!manual_bytes.empty());
        CHECK(save_backup::parse_bundle(manual_bytes.data(), manual_bytes.size(), manual));
    }

    // ---- C：自动备份（首导出、指纹跳过、源变化重导、失败保留旧文件）----
    {
        const std::string auto_bundle = auto_dir + "/autosave_s0.qol.bak";
        const std::string auto_fp = auto_dir + "/autosave_s0.fingerprint";
        g_plain_variant = 3;
        save_backup_autobackup_pre_save(0);
        CHECK(::access(auto_bundle.c_str(), F_OK) == 0);
        std::vector<uint8_t> bytes1;
        save_backup::ParsedBundle parsed1;
        bytes1 = read_file_vector(auto_bundle); CHECK(!bytes1.empty());
        CHECK(save_backup::parse_bundle(bytes1.data(), bytes1.size(), parsed1));
        std::string meta_ck;
        CHECK(save_backup::json_find_string(parsed1.meta_json, "checksum", meta_ck));
        CHECK(meta_ck == save_backup::compute_checksum(
                             parsed1.bundle_version, parsed1.orig_plain, parsed1.module,
                             parsed1.warehouse_blob, parsed1.c18_native_bag_blob,
                             parsed1.c18q_blob, parsed1.i4save_blob));
        CHECK(parsed1.orig_plain.size() == 64 && parsed1.orig_plain[12] == 0xFF);
        CHECK(parsed1.orig_plain[6] == 3);
        const std::string fp1 = read_file(auto_fp);
        struct stat st1 {};
        CHECK(::stat(auto_bundle.c_str(), &st1) == 0);

        // 未变化：指纹一致，目标文件不重写。
        ::usleep(2000);
        save_backup_autobackup_pre_save(0);
        struct stat st2 {};
        CHECK(::stat(auto_bundle.c_str(), &st2) == 0);
        CHECK(st1.st_ino == st2.st_ino);
        CHECK(st1.st_mtim.tv_sec == st2.st_mtim.tv_sec);
        CHECK(st1.st_mtim.tv_nsec == st2.st_mtim.tv_nsec);
        CHECK(read_file(auto_fp) == fp1);

        // dat 变化：重新导出，内容随 fake load_data 变化。
        ::usleep(2000);
        CHECK(write_file(dat_path, "AUTOBACKUP-DAT-1"));
        g_plain_variant = 4;
        save_backup_autobackup_pre_save(0);
        struct stat st3 {};
        CHECK(::stat(auto_bundle.c_str(), &st3) == 0);
        CHECK(st3.st_mtim.tv_nsec != st2.st_mtim.tv_nsec || st3.st_ino != st2.st_ino);
        std::vector<uint8_t> bytes3;
        save_backup::ParsedBundle parsed3;
        bytes3 = read_file_vector(auto_bundle); CHECK(!bytes3.empty());
        CHECK(save_backup::parse_bundle(bytes3.data(), bytes3.size(), parsed3));
        CHECK(parsed3.orig_plain[6] == 4);
        CHECK(read_file(auto_fp) != fp1);

        // wh4 变化：指纹变化并重新导出。
        ::usleep(2000);
        const std::string auto_wh = save_dir + "/save0.dat.wh4-autobk000001";
        CHECK(write_file(auto_wh, "WH4-AUTOBACKUP"));
        save_backup_autobackup_pre_save(0);
        struct stat st4 {};
        CHECK(::stat(auto_bundle.c_str(), &st4) == 0);
        CHECK(st4.st_mtim.tv_nsec != st3.st_mtim.tv_nsec || st4.st_ino != st3.st_ino);
        std::vector<uint8_t> bytes4;
        save_backup::ParsedBundle parsed4;
        bytes4 = read_file_vector(auto_bundle); CHECK(!bytes4.empty());
        CHECK(save_backup::parse_bundle(bytes4.data(), bytes4.size(), parsed4));
        CHECK(parsed4.warehouse.size() == 1);
        CHECK(::unlink(auto_wh.c_str()) == 0);

        // 写目录不可写：不崩溃，旧文件保留。
        if (::geteuid() != 0) {
            struct stat before {};
            CHECK(::stat(auto_bundle.c_str(), &before) == 0);
            CHECK(::chmod(auto_dir.c_str(), 0500) == 0);
            ::usleep(2000);
            save_backup_autobackup_pre_save(0);
            struct stat after {};
            CHECK(::stat(auto_bundle.c_str(), &after) == 0);
            CHECK(before.st_ino == after.st_ino);
            CHECK(before.st_mtim.tv_nsec == after.st_mtim.tv_nsec);
            CHECK(::chmod(auto_dir.c_str(), 0755) == 0);
        }
        // 旧版自动备份 .qol_save 仍可读取。
        const std::string legacy_auto = auto_dir + "/autosave_s0.qol_save";
        CHECK(::rename(auto_bundle.c_str(), legacy_auto.c_str()) == 0);
        const std::string legacy_entry = save_backup_auto_entry_json(0);
        CHECK(body_ok(legacy_entry));
        CHECK(legacy_entry.find("\"backup\":null") == std::string::npos);
        CHECK(::rename(legacy_auto.c_str(), auto_bundle.c_str()) == 0);
    }
    {
        CHECK(qol::infra::store::write_section(1, "m", 1, &payload, 1) ==
              qol::infra::store::Status::kOk);
        std::vector<uint8_t> existing;
        CHECK(qol::infra::store::read_container(1, &existing) ==
              qol::infra::store::Status::kOk);
        const std::string absent_ck = make_bundle(root, "", {});
        const std::string imported = save_backup_import_json(absent_ck.c_str(), 1);
        CHECK(body_ok(imported));
        std::vector<uint8_t> gone;
        CHECK(qol::infra::store::read_container(1, &gone) ==
              qol::infra::store::Status::kNotFound);
    }

    // ---- SB-05：present 备份覆盖目标槽旧 sidecar ----
    {
        uint8_t module_value = 7;
        CHECK(qol::infra::store::write_section(1, "m", 1, &module_value, 1) ==
              qol::infra::store::Status::kOk);
        std::vector<uint8_t> incoming;
        CHECK(qol::infra::store::read_container(1, &incoming) ==
              qol::infra::store::Status::kOk);
        uint8_t old_value = 2;
        CHECK(qol::infra::store::write_section(1, "old", 1, &old_value, 1) ==
              qol::infra::store::Status::kOk);
        const std::string present_ck = make_bundle(root, "", incoming);
        const std::string imported = save_backup_import_json(present_ck.c_str(), 1);
        CHECK(body_ok(imported));
        std::vector<uint8_t> old_out;
        std::vector<uint8_t> module_out;
        uint16_t version = 0;
        CHECK(qol::infra::store::read_section(1, "old", &old_out, &version) ==
              qol::infra::store::Status::kNotFound);
        CHECK(qol::infra::store::read_section(1, "m", &module_out, &version) ==
              qol::infra::store::Status::kOk);
        CHECK(module_out == std::vector<uint8_t>({7}));
    }

    // ---- UI 逐帧解析：文件名枚举 + 单条解析 ----
    {
        const std::string backups_dir = root + "/backups";
        std::vector<uint8_t> plain_a(16, 0);
        plain_a[8] = 4;
        const std::string ck_a =
            save_backup::compute_checksum(save_backup::kBundleVersion, plain_a, {}, {},
                                          empty_c18q_blob(), empty_i4save_blob());
        const std::string meta_a = save_backup::build_meta_json(
            0, 1000, 37, 5, 0, 5, 10, std::string(64, 'a'), std::string(), ck_a, 2, "黑魔导");
        std::vector<uint8_t> bundle_a;
        save_backup::build_bundle(0, 1000, plain_a, {}, {}, meta_a, bundle_a);
        const std::string name_a = "zz_ui_a.qol_save";
        CHECK(write_file(backups_dir + "/" + name_a,
                         std::string(bundle_a.begin(), bundle_a.end())));

        std::vector<uint8_t> plain_b(16, 1);
        plain_b[8] = 4;
        const std::string ck_b =
            save_backup::compute_checksum(save_backup::kBundleVersion, plain_b, {}, {},
                                          empty_c18q_blob(), empty_i4save_blob());
        const std::string meta_b = save_backup::build_meta_json(
            0, 900, 30, 3, 1, 5, 9, std::string(64, 'b'), std::string(), ck_b);
        std::vector<uint8_t> bundle_b;
        save_backup::build_bundle(0, 900, plain_b, {}, {}, meta_b, bundle_b);
        CHECK(write_file(backups_dir + "/aa_ui_b.qol_save",
                         std::string(bundle_b.begin(), bundle_b.end())));
        CHECK(write_file(backups_dir + "/mm_ui_corrupt.qol_save", "NOT-A-BUNDLE"));

        const std::string files = save_backup_list_files_json();
        CHECK(body_ok(files));
        CHECK(files.find("\"name\":\"" + name_a + "\"") != std::string::npos);
        CHECK(files.find("\"name\":\"aa_ui_b.qol_save\"") != std::string::npos);
        CHECK(files.find("\"name\":\"mm_ui_corrupt.qol_save\"") != std::string::npos);
        CHECK(files.find("autosave_s0") == std::string::npos);  // 只扫 backups 顶层
        const size_t pos_a = files.find("\"name\":\"" + name_a + "\"");
        const size_t pos_c = files.find("\"name\":\"mm_ui_corrupt.qol_save\"");
        const size_t pos_b = files.find("\"name\":\"aa_ui_b.qol_save\"");
        CHECK(pos_a < pos_c && pos_c < pos_b);  // 文件名降序
        const std::string segment_a =
            files.substr(pos_a, files.find('}', pos_a) - pos_a);
        long long listed_size = -1;
        long long listed_mtime = -1;
        CHECK(save_backup::json_find_int(segment_a, "size", listed_size));
        CHECK(listed_size == static_cast<long long>(bundle_a.size()));
        CHECK(save_backup::json_find_int(segment_a, "mtime_ms", listed_mtime));
        CHECK(listed_mtime > 0);

        const std::string entry = save_backup_entry_json(name_a.c_str());
        CHECK(body_ok(entry));
        std::string entry_checksum;
        CHECK(save_backup::json_find_string(entry, "checksum", entry_checksum));
        CHECK(entry_checksum == ck_a);
        long long value = 0;
        CHECK(save_backup::json_find_int(entry, "map_id", value) && value == 37);
        CHECK(save_backup::json_find_int(entry, "hero_level", value) && value == 5);
        CHECK(save_backup::json_find_int(entry, "class_idx", value) && value == 2);
        CHECK(entry.find("\"class_name\":\"黑魔导\"") != std::string::npos);

        // 新后缀 .qol.bak 同样被列表与单条解析接受。
        const std::string name_bak = "zz_ui_bak.qol.bak";
        CHECK(write_file(backups_dir + "/" + name_bak,
                         std::string(bundle_a.begin(), bundle_a.end())));
        const std::string files_bak = save_backup_list_files_json();
        CHECK(files_bak.find("\"name\":\"" + name_bak + "\"") != std::string::npos);
        const std::string entry_bak = save_backup_entry_json(name_bak.c_str());
        CHECK(body_ok(entry_bak));
        CHECK(save_backup::json_find_int(entry_bak, "hero_level", value) && value == 5);
        CHECK(save_backup::json_find_int(entry_bak, "class_idx", value) && value == 2);
        CHECK(::unlink((backups_dir + "/" + name_bak).c_str()) == 0);

        // 旧备份 meta 缺职业/等级：解析明文后写回 meta（checksum/版本不变，CRC 重算）。
        std::vector<uint8_t> plain_bf(86, 0);
        auto set16 = [&](size_t off, uint16_t v) {
            plain_bf[off] = static_cast<uint8_t>(v);
            plain_bf[off + 1] = static_cast<uint8_t>(v >> 8);
        };
        set16(8, 28);
        set16(10, 33);
        set16(12, 61);
        set16(14, 10);
        set16(16, 71);
        set16(18, 7);
        plain_bf[69] = 20;  // map_id
        plain_bf[79] = 1;   // CharacterInfo count
        set16(80, 5);       // record 0 offset
        set16(82, 2);       // record 0 len
        plain_bf[84] = 7;   // level
        plain_bf[85] = 4;   // class
        const std::string ck_bf =
            save_backup::compute_checksum(save_backup::kBundleVersion, plain_bf, {}, {},
                                          empty_c18q_blob(), empty_i4save_blob());
        const std::string meta_bf = save_backup::build_meta_json(
            0, 2000, 20, -1, 0, 5, 11, std::string(64, 'c'), std::string(), ck_bf, -1,
            std::string());
        std::vector<uint8_t> bundle_bf;
        save_backup::build_bundle(0, 2000, plain_bf, {}, {}, meta_bf, bundle_bf);
        const std::string name_bf = "bf_ui.qol_save";
        CHECK(write_file(backups_dir + "/" + name_bf,
                         std::string(bundle_bf.begin(), bundle_bf.end())));
        const std::string entry_bf = save_backup_entry_json(name_bf.c_str());
        CHECK(body_ok(entry_bf));
        CHECK(save_backup::json_find_int(entry_bf, "hero_level", value) && value == 7);
        CHECK(save_backup::json_find_int(entry_bf, "class_idx", value) && value == 4);
        CHECK(entry_bf.find("\"class_name\":\"暗影猎手\"") != std::string::npos);
        const std::vector<uint8_t> rewritten = read_file_vector(backups_dir + "/" + name_bf);
        save_backup::ParsedBundle rewritten_parsed;
        CHECK(save_backup::parse_bundle(rewritten.data(), rewritten.size(), rewritten_parsed));
        CHECK(save_backup::json_find_int(rewritten_parsed.meta_json, "hero_level", value) &&
              value == 7);
        CHECK(save_backup::json_find_int(rewritten_parsed.meta_json, "class_idx", value) &&
              value == 4);
        std::string rewritten_checksum;
        CHECK(save_backup::json_find_string(rewritten_parsed.meta_json, "checksum",
                                            rewritten_checksum) &&
              rewritten_checksum == ck_bf);

        // 篡改 checksum（内容与 meta 不一致）与损坏文件。
        const std::string wrong_checksum =
            save_backup::compute_checksum(save_backup::kBundleVersion, plain_b, {}, {}, empty_i4save_blob());
        std::vector<uint8_t> tampered;
        save_backup::build_bundle(0, 1000, plain_a, {}, {},
                                  "{\"checksum\":\"" + wrong_checksum + "\"}", tampered);
        CHECK(write_file(backups_dir + "/tt_ui_tampered.qol_save",
                         std::string(tampered.begin(), tampered.end())));
        CHECK(save_backup_entry_json("tt_ui_tampered.qol_save").find(
                  "backup checksum mismatch") != std::string::npos);
        CHECK(save_backup_entry_json("mm_ui_corrupt.qol_save").find(
                  "backup unreadable or corrupt") != std::string::npos);
        CHECK(save_backup_entry_json("missing_ui.qol_save").find("backup not found") !=
              std::string::npos);
        CHECK(save_backup_entry_json(nullptr).find("bad request") != std::string::npos);
        CHECK(save_backup_entry_json("").find("bad request") != std::string::npos);
        CHECK(save_backup_entry_json("../x.qol_save").find("bad request") != std::string::npos);
        CHECK(save_backup_entry_json("sub/x.qol_save").find("bad request") != std::string::npos);
        CHECK(save_backup_entry_json("x.txt").find("bad request") != std::string::npos);
    }

    // ---- C18 normalized image：共享 fallback 只读收集、跨版 materialize、版本门禁与回滚 ----
    {
        const std::string c18_backups_dir = root + "/backups";
        // 导出不再读 game_identity/能力位：unknown + candidate 且无 C18 文件时
        // 收集成功、不产生 C18 image。
        g_test_series = "unknown";
        g_test_version.clear();
        g_test_identity_known = 0;
        g_test_c18_candidate = 1;
        qol::features::save_backup::SlotSnapshot unknown_c18_snapshot;
        std::string unknown_c18_error;
        CHECK(qol::features::save_backup::collect_slot_snapshot(
            0, unknown_c18_snapshot, unknown_c18_error));
        CHECK(!unknown_c18_snapshot.c18_native_bag.present);

        g_test_series = "c18";
        g_test_version = "v586";
        g_test_identity_known = 1;
        g_test_c18_candidate = 0;
        const std::string shared_path = data_dir + "/C18Lbag.dat";
        const std::vector<uint8_t> shared_before =
            make_c18_file(save_backup::kC18NativeBagModernRecordCount, 0, 0x2A,
                          0xA1, 0xB2, 0xC3);
        CHECK(write_file(shared_path, std::string(shared_before.begin(), shared_before.end())));

        std::string export_error;
        CHECK(save_backup_export_slot_to_dir(0, c18_backups_dir.c_str(), "c18-fallback.qol.bak",
                                             &export_error));
        const std::vector<uint8_t> exported =
            read_file_vector(c18_backups_dir + "/c18-fallback.qol.bak");
        save_backup::ParsedBundle exported_parsed;
        CHECK(save_backup::parse_bundle(exported.data(), exported.size(), exported_parsed));
        CHECK(exported_parsed.has_c18_native_bag);
        // source_version 由文件头 record count 合成（96 条 → v521），不取游戏版本标签。
        CHECK(exported_parsed.c18_native_bag.source_version == "v521");
        CHECK(exported_parsed.c18_native_bag.source_slot == 0);
        CHECK(exported_parsed.c18_native_bag.record_count ==
              save_backup::kC18NativeBagModernRecordCount);
        std::string export_checksum;
        CHECK(save_backup::json_find_string(exported_parsed.meta_json, "checksum",
                                            export_checksum));
        CHECK(read_file_vector(shared_path) == shared_before);

        // C18 primary families live in dataDir root and use 1-based filename suffixes.
        const std::string modern_slot1_path = data_dir + "/C18Lwh2.dat";
        const std::vector<uint8_t> modern_slot1 =
            make_c18_file(save_backup::kC18NativeBagModernRecordCount, 1, 0x51,
                          0x11, 0x22, 0x33);
        CHECK(write_file(modern_slot1_path,
                         std::string(modern_slot1.begin(), modern_slot1.end())));
        qol::features::save_backup::SlotSnapshot modern_slot1_snapshot;
        std::string c18_snapshot_error;
        CHECK(qol::features::save_backup::collect_slot_snapshot(
            1, modern_slot1_snapshot, c18_snapshot_error));
        CHECK(modern_slot1_snapshot.c18_native_bag.present);
        CHECK(modern_slot1_snapshot.c18_native_bag.image.record_count ==
              save_backup::kC18NativeBagModernRecordCount);
        const std::array<uint8_t, 3> modern_reserved{0x11, 0x22, 0x33};
        CHECK(modern_slot1_snapshot.c18_native_bag.image.header_reserved ==
              modern_reserved);
        CHECK(::unlink(modern_slot1_path.c_str()) == 0);

        const std::string modern_slot2_path = data_dir + "/C18Lwh3.dat";
        const std::vector<uint8_t> modern_slot2 =
            make_c18_file(save_backup::kC18NativeBagModernRecordCount, 2, 0x61);
        CHECK(write_file(modern_slot2_path,
                         std::string(modern_slot2.begin(), modern_slot2.end())));
        qol::features::save_backup::SlotSnapshot modern_slot2_snapshot;
        CHECK(qol::features::save_backup::collect_slot_snapshot(
            2, modern_slot2_snapshot, c18_snapshot_error));
        CHECK(modern_slot2_snapshot.c18_native_bag.present);
        CHECK(modern_slot2_snapshot.c18_native_bag.image.records.front() == 0x61);
        CHECK(::unlink(modern_slot2_path.c_str()) == 0);

        // A shared source's opaque reserved header bytes survive bundle encoding and target rewrite.
        const std::string modern_import_result =
            save_backup_import_json(export_checksum.c_str(), 1);
        if (!body_ok(modern_import_result)) std::printf("C18 modern import: %s\n", modern_import_result.c_str());
        CHECK(body_ok(modern_import_result));
        const std::string modern_target_path = data_dir + "/C18Lwh2.dat";
        const std::vector<uint8_t> modern_target = read_file_vector(modern_target_path);
        CHECK(modern_target.size() == shared_before.size());
        CHECK(modern_target[0x10] == 0xA1 && modern_target[0x11] == 0xB2 &&
              modern_target[0x12] == 0xC3);
        CHECK(modern_target[0x13] == 2);
        CHECK(::unlink(modern_target_path.c_str()) == 0);
        CHECK(::unlink(shared_path.c_str()) == 0);
        // per-slot 与 shared 都不存在：收集成功且不产生 image（不再报 "C18 bag file not found"）。
        qol::features::save_backup::SlotSnapshot missing_c18_snapshot;
        CHECK(qol::features::save_backup::collect_slot_snapshot(
            0, missing_c18_snapshot, c18_snapshot_error));
        CHECK(!missing_c18_snapshot.c18_native_bag.present);

        // v3 没有 C18 段：目标 C18 必须在 dat/sidecar 修改前拒绝。
        g_test_version = "v520";
        const std::string old_slot1_primary = data_dir + "/C18Lbag2.dat";
        const std::vector<uint8_t> old_slot1 =
            make_c18_file(save_backup::kC18NativeBagLegacyRecordCount, 1, 0x72,
                          0x44, 0x55, 0x66);
        CHECK(write_file(old_slot1_primary, std::string(old_slot1.begin(), old_slot1.end())));
        qol::features::save_backup::SlotSnapshot old_slot1_snapshot;
        CHECK(qol::features::save_backup::collect_slot_snapshot(
            1, old_slot1_snapshot, c18_snapshot_error));
        CHECK(old_slot1_snapshot.c18_native_bag.present);
        // legacy 192 条 per-slot 文件按存在性收集，source_version 由 record count 合成。
        CHECK(old_slot1_snapshot.c18_native_bag.image.source_version == "v507");
        CHECK(old_slot1_snapshot.c18_native_bag.image.record_count ==
              save_backup::kC18NativeBagLegacyRecordCount);
        const std::array<uint8_t, 3> old_reserved{0x44, 0x55, 0x66};
        CHECK(old_slot1_snapshot.c18_native_bag.image.header_reserved ==
              old_reserved);

        const std::string legacy_checksum = write_v3_bundle(root);
        const std::string slot1_dat = save_dir + "/save1.dat";
        const std::string slot1_dat_before = "slot1-before-old-bundle";
        CHECK(write_file(slot1_dat, slot1_dat_before));
        // v3 没有 C18 段：目标为已知 C18 布局 → 删除 per-slot 旧背包（槽内只留 bundle
        // 内容，shared fallback 不删），dat/sidecar 照常导入。
        const std::string old_bundle_result =
            save_backup_import_json(legacy_checksum.c_str(), 1);
        CHECK(body_ok(old_bundle_result));
        CHECK(read_file(slot1_dat) != slot1_dat_before);
        CHECK(::access(old_slot1_primary.c_str(), F_OK) != 0);

        // shared 96 条导入到旧版 per-slot bag 文件：尾部补零，shared 文件保持不变。
        CHECK(body_ok(save_backup_import_json(export_checksum.c_str(), 2)));
        const std::string slot2_bag_path = data_dir + "/C18Lbag3.dat";
        const std::vector<uint8_t> slot2_bag = read_file_vector(slot2_bag_path);
        uint32_t materialized_count = 0;
        std::array<uint8_t, 3> materialized_reserved{};
        std::vector<uint8_t> materialized_records;
        CHECK(save_backup::parse_c18_native_bag_file(
            slot2_bag.data(), slot2_bag.size(), 2,
            save_backup::kC18NativeBagLegacyRecordCount, false, materialized_count,
            materialized_reserved, materialized_records));
        CHECK(materialized_count == save_backup::kC18NativeBagLegacyRecordCount);
        CHECK(materialized_reserved == exported_parsed.c18_native_bag.header_reserved);
        CHECK(std::equal(exported_parsed.c18_native_bag.records.begin(),
                         exported_parsed.c18_native_bag.records.end(),
                         materialized_records.begin()));
        const size_t padded_begin = exported_parsed.c18_native_bag.records.size();
        CHECK(std::all_of(materialized_records.begin() +
                              static_cast<std::ptrdiff_t>(padded_begin),
                          materialized_records.end(),
                          [](uint8_t value) { return value == 0; }));
        CHECK(::access(shared_path.c_str(), F_OK) != 0);

        // 让 C18 per-slot 原子写失败，验证逆序恢复 dat、sidecar 与 C18 旧字节。
        CHECK(qol::infra::store::reset_slot(1) == qol::infra::store::Status::kOk);
        const uint8_t sidecar_payload = 0x71;
        CHECK(qol::infra::store::write_section(1, "c18", 3, &sidecar_payload, 1) ==
              qol::infra::store::Status::kOk);
        std::vector<uint8_t> sidecar_before;
        CHECK(qol::infra::store::read_container(1, &sidecar_before) ==
              qol::infra::store::Status::kOk);
        const std::string slot1_dat_before_rollback = "slot1-before-c18-write-failure";
        CHECK(write_file(slot1_dat, slot1_dat_before_rollback));
        const std::string slot1_bag_path = data_dir + "/C18Lbag2.dat";
        const std::vector<uint8_t> slot1_bag_before =
            make_c18_file(save_backup::kC18NativeBagLegacyRecordCount, 1, 0x77,
                          0xD4, 0xE5, 0xF6);
        CHECK(write_file(slot1_bag_path,
                         std::string(slot1_bag_before.begin(), slot1_bag_before.end())));
        save_backup::C18NativeBagImage rollback_image;
        rollback_image.source_version = "v520";
        rollback_image.source_slot = 0;
        rollback_image.record_count = save_backup::kC18NativeBagLegacyRecordCount;
        rollback_image.records.assign(
            static_cast<size_t>(rollback_image.record_count) *
                save_backup::kC18NativeBagRecordBytes,
            0x44);
        const std::string rollback_checksum =
            write_c18_bundle(root, rollback_image, "c18-rollback.qol.bak");
        save_backup::persistence::fail_next_atomic_write_for_test(slot1_bag_path);
        const std::string rollback_result =
            save_backup_import_json(rollback_checksum.c_str(), 1);
        CHECK(rollback_result.find("C18 bag file write failed") != std::string::npos);
        CHECK(rollback_result.find("rollback failed") == std::string::npos);
        CHECK(read_file(slot1_dat) == slot1_dat_before_rollback);
        CHECK(read_file_vector(slot1_bag_path) == slot1_bag_before);
        std::vector<uint8_t> sidecar_after;
        uint16_t sidecar_version_after = 0;
        CHECK(qol::infra::store::read_section(1, "c18", &sidecar_after,
                                               &sidecar_version_after) ==
              qol::infra::store::Status::kOk);
        CHECK(sidecar_after == std::vector<uint8_t>({sidecar_payload}));
        CHECK(sidecar_version_after == 3);
    }
    g_test_series = "original";
    g_test_version = "v1";

    // ---- 变体差异不再整次拒绝：C18/仓库数据在不匹配目标上跳过，dat/sidecar 照常导入 ----
    {
        const std::string series_before = g_test_series;
        const std::string version_before = g_test_version;
        const uint8_t known_before = g_test_identity_known;
        const int32_t candidate_before = g_test_c18_candidate;
        const int32_t warehouse_state_before = g_test_warehouse_state;

        // 带 C18 image 的 bundle（v586 modern 96 条）。
        save_backup::C18NativeBagImage skip_image;
        skip_image.source_version = "v586";
        skip_image.source_slot = 0;
        skip_image.record_count = save_backup::kC18NativeBagModernRecordCount;
        skip_image.records.assign(
            static_cast<size_t>(skip_image.record_count) *
                save_backup::kC18NativeBagRecordBytes,
            0x3C);
        const std::string skip_ck =
            write_c18_bundle(root, skip_image, "c18-skip.qol.bak");
        CHECK(!skip_ck.empty());

        // (a) 非 C18 已知目标：导入成功；dat 更新；目标槽 C18 文件不产生也不改动。
        g_test_series = "overhaul";
        g_test_version = "20260810";
        g_test_identity_known = 1;
        g_test_c18_candidate = 0;
        const std::string slot2_dat = save_dir + "/save2.dat";
        const std::string slot2_dat_before = "slot2-before-non-c18";
        CHECK(write_file(slot2_dat, slot2_dat_before));
        const std::string slot2_wh_path = data_dir + "/C18Lwh3.dat";
        const std::string slot2_bag_path = data_dir + "/C18Lbag3.dat";
        // C18Lbag3.dat 为上一段遗留的同槽 C18 文件；C18Lwh3.dat 已清理。
        CHECK(::access(slot2_wh_path.c_str(), F_OK) != 0);
        CHECK(::access(slot2_bag_path.c_str(), F_OK) == 0);
        const std::vector<uint8_t> slot2_bag_before = read_file_vector(slot2_bag_path);
        CHECK(body_ok(save_backup_import_json(skip_ck.c_str(), 2)));
        CHECK(read_file(slot2_dat) != slot2_dat_before);
        CHECK(::access(slot2_wh_path.c_str(), F_OK) != 0);
        CHECK(read_file_vector(slot2_bag_path) == slot2_bag_before);
        g_test_series = series_before;
        g_test_version = version_before;
        g_test_identity_known = known_before;
        g_test_c18_candidate = candidate_before;
        g_test_warehouse_state = warehouse_state_before;

        // (b) identity 不可用/未知目标：导入成功；dat 更新；不写 C18 文件。
        //     slot 2 无历史 referenced lease 残留（slot 0 被前段失败导入保留）。
        g_test_series = "unknown";
        g_test_version.clear();
        g_test_identity_known = 0;
        g_test_c18_candidate = 0;
        const std::string slot2_dat_before_b = "slot2-before-unknown-target";
        CHECK(write_file(slot2_dat, slot2_dat_before_b));
        CHECK(::access(slot2_wh_path.c_str(), F_OK) != 0);
        CHECK(::access(slot2_bag_path.c_str(), F_OK) == 0);
        const std::vector<uint8_t> slot2_bag_before_b = read_file_vector(slot2_bag_path);
        CHECK(body_ok(save_backup_import_json(skip_ck.c_str(), 2)));
        CHECK(read_file(slot2_dat) != slot2_dat_before_b);
        CHECK(::access(slot2_wh_path.c_str(), F_OK) != 0);
        CHECK(read_file_vector(slot2_bag_path) == slot2_bag_before_b);
        g_test_series = series_before;
        g_test_version = version_before;
        g_test_identity_known = known_before;
        g_test_c18_candidate = candidate_before;
        g_test_warehouse_state = warehouse_state_before;

        // (c) series=c18 但 version 标签不可解析（layout unknown）：导入成功；
        //     C18 文件跳过且原有文件字节不变。
        g_test_series = "c18";
        g_test_version = "abc";
        g_test_identity_known = 1;
        g_test_c18_candidate = 0;
        const std::string slot2_keep_bytes = data_dir + "/C18Lwh3.dat";
        CHECK(write_file(slot2_keep_bytes, "C18-KEEP-BYTES"));
        const std::string slot2_dat_before_c = "slot2-before-layout-unknown";
        CHECK(write_file(slot2_dat, slot2_dat_before_c));
        CHECK(body_ok(save_backup_import_json(skip_ck.c_str(), 2)));
        CHECK(read_file(slot2_dat) != slot2_dat_before_c);
        CHECK(read_file(slot2_keep_bytes) == "C18-KEEP-BYTES");
        CHECK(::unlink(slot2_keep_bytes.c_str()) == 0);
        g_test_series = series_before;
        g_test_version = version_before;
        g_test_identity_known = known_before;
        g_test_c18_candidate = candidate_before;
        g_test_warehouse_state = warehouse_state_before;

        // 含 warehouse 的 v2 bundle（密文 flags=0，v2 口径 warehouse 不参与 checksum）。
        save_backup::WarehouseFile skip_wf;
        skip_wf.suffix = ".wh4-0000000000000009";
        skip_wf.data = {0x11, 0x22, 0x33, 0x44};
        const std::vector<uint8_t> skip_wh_blob =
            save_backup::encode_warehouse_v2({skip_wf});
        std::vector<uint8_t> skip_plain(16, 0);
        skip_plain[8] = 4;
        const std::string skip_wh_ck = save_backup::compute_checksum(
            save_backup::kBundleVersionV2, skip_plain, {}, skip_wh_blob, empty_i4save_blob());
        std::vector<uint8_t> skip_wh_bundle;
        const std::string skip_wh_meta =
            "{\"checksum\":\"" + skip_wh_ck + "\",\"module_state\":0}";
        append_be32(skip_wh_bundle, save_backup::kBundleMagic);
        append_be16(skip_wh_bundle, save_backup::kBundleVersionV2);
        skip_wh_bundle.insert(skip_wh_bundle.end(), {0, 0, 0, 0});
        skip_wh_bundle.insert(skip_wh_bundle.end(), 8, 0);
        append_be32(skip_wh_bundle, static_cast<uint32_t>(skip_plain.size()));
        skip_wh_bundle.insert(skip_wh_bundle.end(), skip_plain.begin(), skip_plain.end());
        append_be32(skip_wh_bundle, 0);  // module
        append_be32(skip_wh_bundle, static_cast<uint32_t>(skip_wh_blob.size()));
        skip_wh_bundle.insert(skip_wh_bundle.end(), skip_wh_blob.begin(), skip_wh_blob.end());
        append_be16(skip_wh_bundle, static_cast<uint16_t>(skip_wh_meta.size()));
        skip_wh_bundle.insert(skip_wh_bundle.end(), skip_wh_meta.begin(), skip_wh_meta.end());
        append_be32(skip_wh_bundle,
                    save_backup::crc32_ieee(skip_wh_bundle.data(), skip_wh_bundle.size()));
        const std::string skip_wh_name =
            "v2-warehouse-skip-" + skip_wh_ck + ".qol_save";
        CHECK(write_file(root + "/backups/" + skip_wh_name,
                         std::string(skip_wh_bundle.begin(), skip_wh_bundle.end())));
        const std::string slot2_wh_target =
            save_dir + "/save2.dat.wh4-0000000000000009";
        const std::string slot2_keep_wh =
            save_dir + "/save2.dat.wh4-keep000000000001";  // SB-12 段遗留，内容固定

        // (d) warehouse state=unsupported：写回不再按目标变体能力 gate；
        //     标准路径父目录存在即写，dat 更新，bundle 外 wh4 删除（非 additive）。
        g_test_series = "overhaul";
        g_test_version = "20260810";
        g_test_identity_known = 1;
        g_test_c18_candidate = 0;
        g_test_warehouse_state = static_cast<int32_t>(QolTargetFeatureState::kUnsupported);
        const std::string slot2_dat_before_wh = "slot2-before-wh-unsupported";
        CHECK(write_file(slot2_dat, slot2_dat_before_wh));
        CHECK(::access(slot2_wh_target.c_str(), F_OK) != 0);
        CHECK(body_ok(save_backup_import_json(skip_wh_ck.c_str(), 2)));
        CHECK(read_file(slot2_dat) != slot2_dat_before_wh);
        CHECK(read_file_vector(slot2_wh_target) ==
              std::vector<uint8_t>({0x11, 0x22, 0x33, 0x44}));
        CHECK(::access(slot2_keep_wh.c_str(), F_OK) != 0);  // bundle 未列出 → 删除
        g_test_series = series_before;
        g_test_version = version_before;
        g_test_identity_known = known_before;
        g_test_c18_candidate = candidate_before;
        g_test_warehouse_state = warehouse_state_before;

        // (e) warehouse state=unknown：同 (d)，写回与变体能力无关，bundle 外 wh4 删除。
        g_test_warehouse_state = static_cast<int32_t>(QolTargetFeatureState::kUnknown);
        const std::string slot2_dat_before_unknown = "slot2-before-wh-unknown";
        CHECK(write_file(slot2_dat, slot2_dat_before_unknown));
        CHECK(body_ok(save_backup_import_json(skip_wh_ck.c_str(), 2)));
        CHECK(read_file(slot2_dat) != slot2_dat_before_unknown);
        CHECK(read_file_vector(slot2_wh_target) ==
              std::vector<uint8_t>({0x11, 0x22, 0x33, 0x44}));
        CHECK(::access(slot2_keep_wh.c_str(), F_OK) != 0);
        g_test_series = series_before;
        g_test_version = version_before;
        g_test_identity_known = known_before;
        g_test_c18_candidate = candidate_before;
        g_test_warehouse_state = warehouse_state_before;
        CHECK(::unlink(slot2_wh_target.c_str()) == 0);
    }

    // ---- 阶段A：wh4 写回逐级降级——密文本机解不开 → 跳过该文件并 WARN，不整包失败 ----
    {
        save_backup::WarehouseFile wf;
        wf.suffix = ".wh4-000000000000000a";
        wf.flags = 0;  // 密文
        wf.data = {0x55, 0x66, 0x77, 0x88};
        const std::vector<uint8_t> blob = save_backup::encode_warehouse_v2({wf});
        std::vector<uint8_t> plain(16, 0);
        plain[8] = 4;
        const std::string ck =
            save_backup::compute_checksum(save_backup::kBundleVersionV2, plain, {}, blob, empty_i4save_blob());
        std::vector<uint8_t> bytes;
        const std::string meta = "{\"checksum\":\"" + ck + "\",\"module_state\":0}";
        append_be32(bytes, save_backup::kBundleMagic);
        append_be16(bytes, save_backup::kBundleVersionV2);
        bytes.insert(bytes.end(), {0, 0, 0, 0});
        bytes.insert(bytes.end(), 8, 0);
        append_be32(bytes, static_cast<uint32_t>(plain.size()));
        bytes.insert(bytes.end(), plain.begin(), plain.end());
        append_be32(bytes, 0);  // module
        append_be32(bytes, static_cast<uint32_t>(blob.size()));
        bytes.insert(bytes.end(), blob.begin(), blob.end());
        append_be16(bytes, static_cast<uint16_t>(meta.size()));
        bytes.insert(bytes.end(), meta.begin(), meta.end());
        append_be32(bytes, save_backup::crc32_ieee(bytes.data(), bytes.size()));
        const std::string name = "v2-wh-decrypt-fail-" + ck + ".qol_save";
        CHECK(write_file(root + "/backups/" + name,
                         std::string(bytes.begin(), bytes.end())));
        const std::string target = save_dir + "/save2.dat.wh4-000000000000000a";
        const std::string slot2_dat = save_dir + "/save2.dat";
        const std::string before = "slot2-before-wh-decrypt-fail";
        CHECK(write_file(slot2_dat, before));
        CHECK(::access(target.c_str(), F_OK) != 0);
        g_encrypt_result = 0;  // 本机密钥解不开
        const std::string result = save_backup_import_json(ck.c_str(), 2);
        g_encrypt_result = 1;
        CHECK(body_ok(result));  // 跳过不整包失败
        CHECK(read_file(slot2_dat) != before);  // dat 照常导入
        CHECK(::access(target.c_str(), F_OK) != 0);  // 解不开的 wh4 未写入
    }

    // ---- 逐文件降级：单个 C18/C18Q 文件损坏不再拖垮整包导出 ----
    {
        // per-slot C18 bag +0x13 槽字节与文件名槽位不匹配（真机现象：共享 fallback 被
        // 复制成 per-slot 名）：只跳过该文件并 WARN，收集成功、present=false。
        g_test_series = "original";
        const std::string mismatched = data_dir + "/C18Lbag3.dat";
        // header slot 字节 = slot0（+0x13 == 1），文件名对应 slot2（要求 == 3）→ 解析失败。
        const std::vector<uint8_t> bad_bag = make_c18_file(
            save_backup::kC18NativeBagLegacyRecordCount, 0, 0x3D);
        CHECK(write_file(mismatched, std::string(bad_bag.begin(), bad_bag.end())));
        qol::features::save_backup::SlotSnapshot bad_snapshot;
        std::string bad_error;
        CHECK(qol::features::save_backup::collect_slot_snapshot(2, bad_snapshot, bad_error));
        CHECK(bad_error.empty());
        CHECK(!bad_snapshot.c18_native_bag.present);
        CHECK(::unlink(mismatched.c_str()) == 0);

    }

    // ---- c18q i4save 原生包：bundle v6 单元、导出、导入、失败降级 ----
    {
        // v6 段编解码与 checksum 覆盖；v5 legacy bundle 无 i4save 段时字段为空。
        const std::vector<uint8_t> pkg = {'N', 'A', 'T'};
        const std::vector<uint8_t> seg = save_backup::encode_i4save_segment(pkg);
        CHECK(seg.size() == save_backup::kI4SaveLenBytes + pkg.size());
        CHECK(empty_i4save_blob().size() == save_backup::kI4SaveLenBytes);
        std::vector<uint8_t> plain(16, 0);
        plain[8] = 4;
        const std::string ck6 = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain, {}, {}, {}, empty_c18q_blob(), seg);
        const std::string meta6 = "{\"checksum\":\"" + ck6 + "\",\"module_state\":0}";
        std::vector<uint8_t> bundle6;
        CHECK(save_backup::build_bundle(0, 7100, plain, {}, {}, meta6, bundle6, nullptr, &pkg));
        save_backup::ParsedBundle p6;
        CHECK(save_backup::parse_bundle(bundle6.data(), bundle6.size(), p6));
        CHECK(p6.bundle_version == save_backup::kBundleVersionV6);
        CHECK(p6.i4save_package == pkg);
        CHECK(p6.i4save_blob == seg);
        std::string inner6;
        CHECK(save_backup::json_find_string(p6.meta_json, "checksum", inner6) && inner6 == ck6);
        // checksum 覆盖 i4save 段：换空包段会改变摘要。
        CHECK(ck6 != save_backup::compute_checksum(save_backup::kBundleVersion, plain, {}, {},
                                                   {}, {}, empty_i4save_blob()));
        // v5 legacy 手工 bundle：无 i4save 段 → 字段默认空，仍可解析。
        const std::string ck5 = save_backup::compute_checksum(
            save_backup::kBundleVersionV5, plain, {}, {}, {}, {});
        const std::string meta5 = "{\"checksum\":\"" + ck5 + "\",\"module_state\":0}";
        std::vector<uint8_t> bundle5;
        append_be32(bundle5, save_backup::kBundleMagic);
        append_be16(bundle5, save_backup::kBundleVersionV5);
        bundle5.insert(bundle5.end(), {0, 0, 0, 0});
        bundle5.insert(bundle5.end(), 8, 0);
        append_be32(bundle5, static_cast<uint32_t>(plain.size()));
        bundle5.insert(bundle5.end(), plain.begin(), plain.end());
        append_be32(bundle5, 0);  // module
        append_be32(bundle5, 0);  // warehouse
        append_be32(bundle5, 0);  // c18
        const std::vector<uint8_t> c18q5 = save_backup::encode_c18q_segment();
        bundle5.insert(bundle5.end(), c18q5.begin(), c18q5.end());
        append_be16(bundle5, static_cast<uint16_t>(meta5.size()));
        bundle5.insert(bundle5.end(), meta5.begin(), meta5.end());
        append_be32(bundle5, save_backup::crc32_ieee(bundle5.data(), bundle5.size()));
        save_backup::ParsedBundle p5;
        CHECK(save_backup::parse_bundle(bundle5.data(), bundle5.size(), p5));
        CHECK(p5.bundle_version == save_backup::kBundleVersionV5);
        CHECK(p5.i4save_package.empty());
        CHECK(p5.i4save_blob.empty());
    }
    {
        // c18q 源导出：注入 mock port → bundle 携带 i4save 包；loose C18Q 全空；dat 仍在。
        // current_slot=0 模拟真机主菜单保留上次槽号：不作为安全时机判据。
        save_backup::port::i4save::set_ops_for_test(&i4_mock_ops());
        g_test_series = "c18q";
        g_world_state = 4;
        g_current_slot = 0;
        g_test_screen_name = "main_menu";
        g_i4_export_calls = 0;
        g_plain_variant = 7;
        const std::string c18q_export = save_backup_export_json(2);
        CHECK(body_ok(c18q_export));
        CHECK(g_i4_export_calls == 1);
        std::string c18q_ck;
        CHECK(save_backup::json_find_string(c18q_export, "checksum", c18q_ck));
        const std::string c18q_path =
            save_backup::persistence::find_by_checksum(root + "/backups", c18q_ck);
        CHECK(!c18q_path.empty());
        const std::vector<uint8_t> c18q_bytes = read_file_vector(c18q_path);
        save_backup::ParsedBundle c18q_parsed;
        CHECK(!c18q_bytes.empty());
        CHECK(save_backup::parse_bundle(c18q_bytes.data(), c18q_bytes.size(), c18q_parsed));
        CHECK(c18q_parsed.i4save_package ==
              std::vector<uint8_t>(g_i4_package_payload.begin(), g_i4_package_payload.end()));
        CHECK(c18q_parsed.meta_json.find("\"i4save_state\":\"packaged\"") !=
              std::string::npos);
        CHECK(c18q_parsed.meta_json.find("\"i4save_reason\":\"exported\"") !=
              std::string::npos);
        // c18q 源不收集 loose 伴生（散文件已退出本模块管理）。
        CHECK(c18q_parsed.orig_plain.size() == 64);  // 原版 dat 照常导出
        std::string inner_ck;
        CHECK(save_backup::json_find_string(c18q_parsed.meta_json, "checksum", inner_ck));
        CHECK(inner_ck == save_backup::compute_checksum(
                              c18q_parsed.bundle_version, c18q_parsed.orig_plain,
                              c18q_parsed.module, c18q_parsed.warehouse_blob,
                              c18q_parsed.c18_native_bag_blob, c18q_parsed.c18q_blob,
                              c18q_parsed.i4save_blob));

        // 不安全时机（原生存档选择页）：native 留空，原版文件照常导出。
        g_test_screen_name = "main_menu_save_slot";
        g_plain_variant = 8;
        const std::string skipped_export = save_backup_export_json(2);
        CHECK(body_ok(skipped_export));
        CHECK(g_i4_export_calls == 1);  // 未再调用 export
        std::string skipped_ck;
        CHECK(save_backup::json_find_string(skipped_export, "checksum", skipped_ck));
        const std::string skipped_path =
            save_backup::persistence::find_by_checksum(root + "/backups", skipped_ck);
        CHECK(!skipped_path.empty());
        const std::vector<uint8_t> skipped_bytes = read_file_vector(skipped_path);
        save_backup::ParsedBundle skipped_parsed;
        CHECK(save_backup::parse_bundle(skipped_bytes.data(), skipped_bytes.size(),
                                        skipped_parsed));
        CHECK(skipped_parsed.i4save_package.empty());
        CHECK(skipped_parsed.meta_json.find("\"i4save_state\":\"empty_normal\"") !=
              std::string::npos);
        CHECK(skipped_parsed.meta_json.find("\"i4save_reason\":\"unsafe_timing\"") !=
              std::string::npos);

        // 导出期间槽文件被改写：saveN.dat hash 前后不一致 → i4save 作废，导出仍成功。
        g_test_screen_name = "main_menu";  // 恢复安全时机（上一段设为不安全 screen）
        g_i4_dat_path_for_mutation = save_dir + "/save2.dat";
        g_i4_mutate_dat_during_export = true;
        g_plain_variant = 10;
        const std::string mutated_export = save_backup_export_json(2);
        g_i4_mutate_dat_during_export = false;
        CHECK(body_ok(mutated_export));  // i4save 作废不影响原版文件导出
        std::string mutated_ck;
        CHECK(save_backup::json_find_string(mutated_export, "checksum", mutated_ck));
        const std::string mutated_path =
            save_backup::persistence::find_by_checksum(root + "/backups", mutated_ck);
        CHECK(!mutated_path.empty());
        const std::vector<uint8_t> mutated_bytes = read_file_vector(mutated_path);
        save_backup::ParsedBundle mutated_parsed;
        CHECK(save_backup::parse_bundle(mutated_bytes.data(), mutated_bytes.size(),
                                        mutated_parsed));
        CHECK(mutated_parsed.i4save_package.empty());  // 作废后无包
        // meta 不带 i4save 凭证
        CHECK(mutated_parsed.meta_json.find("i4save_orig_sha256") == std::string::npos);
        CHECK(mutated_parsed.meta_json.find("\"i4save_state\":\"empty_degraded\"") !=
              std::string::npos);
        CHECK(mutated_parsed.meta_json.find("\"i4save_reason\":\"dat_changed\"") !=
              std::string::npos);

        // 正常导出（同快照成立）时 meta 带 i4save_source_slot / i4save_orig_sha256。
        // 使用 1.59 的 flat 命名 slot3.i4save，验证模块按实际产出读取而非旧固定前缀。
        g_i4_export_flat_name = true;
        g_plain_variant = 11;
        const std::string normal_export = save_backup_export_json(2);
        g_i4_export_flat_name = false;
        CHECK(body_ok(normal_export));
        std::string normal_ck;
        CHECK(save_backup::json_find_string(normal_export, "checksum", normal_ck));
        const std::string normal_path =
            save_backup::persistence::find_by_checksum(root + "/backups", normal_ck);
        const std::vector<uint8_t> normal_bytes = read_file_vector(normal_path);
        save_backup::ParsedBundle normal_parsed;
        CHECK(save_backup::parse_bundle(normal_bytes.data(), normal_bytes.size(),
                                        normal_parsed));
        CHECK(!normal_parsed.i4save_package.empty());
        CHECK(normal_parsed.meta_json.find("\"i4save_source_slot\":2") != std::string::npos);
        const std::string expect_sha =
            save_backup::sha256_hex(normal_parsed.orig_plain, {});
        CHECK(normal_parsed.meta_json.find("\"i4save_orig_sha256\":\"" + expect_sha + "\"") !=
              std::string::npos);
        CHECK(normal_parsed.meta_json.find("\"i4save_state\":\"packaged\"") !=
              std::string::npos);

        // 主菜单 state=4 下 screen_name 查询失败不能被误判为时机不允许：
        // 仍应调用原生导出并拿到 i4save 包。
        g_screen_name_fails = true;
        g_i4_export_calls = 0;
        g_plain_variant = 12;
        const std::string screen_fail_export = save_backup_export_json(2);
        g_screen_name_fails = false;
        CHECK(body_ok(screen_fail_export));
        CHECK(g_i4_export_calls == 1);
        std::string screen_fail_ck;
        CHECK(save_backup::json_find_string(screen_fail_export, "checksum", screen_fail_ck));
        const std::string screen_fail_path =
            save_backup::persistence::find_by_checksum(root + "/backups", screen_fail_ck);
        const std::vector<uint8_t> screen_fail_bytes = read_file_vector(screen_fail_path);
        save_backup::ParsedBundle screen_fail_parsed;
        CHECK(save_backup::parse_bundle(screen_fail_bytes.data(), screen_fail_bytes.size(),
                                        screen_fail_parsed));
        CHECK(!screen_fail_parsed.i4save_package.empty());
        CHECK(screen_fail_parsed.meta_json.find("\"i4save_state\":\"packaged\"") !=
              std::string::npos);

        // screen_name 入口未注入（sdk.ui->screen_name == nullptr）同样不误拒。
        fake_ui_adapter().screen_name = nullptr;
        g_i4_export_calls = 0;
        g_plain_variant = 14;
        const std::string no_screen_export = save_backup_export_json(2);
        fake_ui_adapter().screen_name = &fake_screen_name;
        CHECK(body_ok(no_screen_export));
        CHECK(g_i4_export_calls == 1);
        std::string no_screen_ck;
        CHECK(save_backup::json_find_string(no_screen_export, "checksum", no_screen_ck));
        const std::string no_screen_path =
            save_backup::persistence::find_by_checksum(root + "/backups", no_screen_ck);
        const std::vector<uint8_t> no_screen_bytes = read_file_vector(no_screen_path);
        save_backup::ParsedBundle no_screen_parsed;
        CHECK(save_backup::parse_bundle(no_screen_bytes.data(), no_screen_bytes.size(),
                                        no_screen_parsed));
        CHECK(!no_screen_parsed.i4save_package.empty());
        CHECK(no_screen_parsed.meta_json.find("\"i4save_state\":\"packaged\"") !=
              std::string::npos);

        // 原生导出返回成功但未生成包文件：状态必须为 empty_degraded/package_missing，
        // 不能伪装成正常空包；备份本身仍成功生成。
        g_i4_export_write_nothing = true;
        g_plain_variant = 13;
        const std::string missing_export = save_backup_export_json(2);
        g_i4_export_write_nothing = false;
        CHECK(body_ok(missing_export));
        std::string missing_ck;
        CHECK(save_backup::json_find_string(missing_export, "checksum", missing_ck));
        const std::string missing_path =
            save_backup::persistence::find_by_checksum(root + "/backups", missing_ck);
        const std::vector<uint8_t> missing_bytes = read_file_vector(missing_path);
        save_backup::ParsedBundle missing_parsed;
        CHECK(save_backup::parse_bundle(missing_bytes.data(), missing_bytes.size(),
                                        missing_parsed));
        CHECK(missing_parsed.i4save_package.empty());
        CHECK(missing_parsed.meta_json.find("\"i4save_state\":\"empty_degraded\"") !=
              std::string::npos);
        CHECK(missing_parsed.meta_json.find("\"i4save_reason\":\"package_missing\"") !=
              std::string::npos);
        CHECK(missing_parsed.meta_json.find("i4save_orig_sha256") == std::string::npos);

        // world facts 状态读取失败：无法确认时机 → empty_degraded/timing_unavailable，
        // 不能归为正常跳过，也不能使导出失败。
        g_world_state_fails = true;
        g_plain_variant = 15;
        const std::string state_fail_export = save_backup_export_json(2);
        g_world_state_fails = false;
        CHECK(body_ok(state_fail_export));
        std::string state_fail_ck;
        CHECK(save_backup::json_find_string(state_fail_export, "checksum", state_fail_ck));
        const std::string state_fail_path =
            save_backup::persistence::find_by_checksum(root + "/backups", state_fail_ck);
        const std::vector<uint8_t> state_fail_bytes = read_file_vector(state_fail_path);
        save_backup::ParsedBundle state_fail_parsed;
        CHECK(save_backup::parse_bundle(state_fail_bytes.data(), state_fail_bytes.size(),
                                        state_fail_parsed));
        CHECK(state_fail_parsed.i4save_package.empty());
        CHECK(state_fail_parsed.meta_json.find("\"i4save_state\":\"empty_degraded\"") !=
              std::string::npos);
        CHECK(state_fail_parsed.meta_json.find("\"i4save_reason\":\"timing_unavailable\"") !=
              std::string::npos);

        // mock port 不可用：降级为无包导出，状态记录 empty_degraded/port_unavailable。
        g_i4_available = false;
        g_test_screen_name = "main_menu";
        g_plain_variant = 9;
        const std::string unavailable_export = save_backup_export_json(2);
        CHECK(body_ok(unavailable_export));
        std::string unavailable_ck;
        CHECK(save_backup::json_find_string(unavailable_export, "checksum", unavailable_ck));
        const std::string unavailable_path =
            save_backup::persistence::find_by_checksum(root + "/backups", unavailable_ck);
        const std::vector<uint8_t> unavailable_bytes = read_file_vector(unavailable_path);
        save_backup::ParsedBundle unavailable_parsed;
        CHECK(save_backup::parse_bundle(unavailable_bytes.data(), unavailable_bytes.size(),
                                        unavailable_parsed));
        CHECK(unavailable_parsed.i4save_package.empty());
        CHECK(unavailable_parsed.meta_json.find("\"i4save_state\":\"empty_degraded\"") !=
              std::string::npos);
        CHECK(unavailable_parsed.meta_json.find(
                  "\"i4save_reason\":\"port_unavailable\"") != std::string::npos);
        g_i4_available = true;
        g_test_series = "original";
        g_test_screen_name.clear();
        save_backup::port::i4save::set_ops_for_test(nullptr);
    }
    {
        // c18q 目标导入 v6 bundle：空槽 MAIN_ABSENT 语义——目标 dat 在 mock import 调用时
        // 已被移走（不存在），i4 输出保留（orig 不写、不覆盖），restart flag 清零。
        save_backup::port::i4save::set_ops_for_test(&i4_mock_ops());
        g_test_series = "c18q";
        g_world_state = 4;
        g_current_slot = -1;
        g_test_screen_name = "main_menu";
        const std::vector<uint8_t> pkg = {'I', '4', 'S', 'A', 'V', 'E'};
        const std::vector<uint8_t> seg = save_backup::encode_i4save_segment(pkg);
        std::vector<uint8_t> plain(16, 0);
        plain[8] = 4;
        plain[6] = 21;
        const std::string ck = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain, {}, {}, {}, empty_c18q_blob(), seg);
        // 同快照凭证：i4save_source_slot == bundle 头槽位，i4save_orig_sha256 == sha256(orig_plain)。
        const std::string meta =
            "{\"checksum\":\"" + ck + "\",\"module_state\":0,\"i4save_source_slot\":0,"
            "\"i4save_orig_sha256\":\"" + save_backup::sha256_hex(plain, {}) + "\"}";
        std::vector<uint8_t> bundle;
        CHECK(save_backup::build_bundle(0, 8000, plain, {}, {}, meta, bundle, nullptr, &pkg));
        const std::string bundle_name = "c18q-i4save-" + ck + ".qol.bak";
        CHECK(write_file(root + "/backups/" + bundle_name,
                         std::string(bundle.begin(), bundle.end())));

        // 目标槽 i4 文件齐全：import 必须先整体移入备份目录（之后丢弃）。save_dir 与
        // data_dir 各放一份同名 save2.dat，验证备份名唯一化（序号前缀）后互不覆盖。
        // wh4 不属于 i4 目标（由 wh 类别的非 additive 清理处理）。
        const std::string slot2_dat = save_dir + "/save2.dat";
        CHECK(write_file(slot2_dat, "C18Q-I4SAVE-BEFORE"));
        const std::string data_dir_dat = data_dir + "/save2.dat";
        CHECK(write_file(data_dir_dat, "DATA-DIR-DAT-BEFORE"));
        const std::string i4sum_target = save_dir + "/save2.dat.i4sum";
        const std::string gems_target = data_dir + "/i4_gems_2.dat";
        const std::string prefix_target = data_dir + "/prefix2.a.dat";
        const std::string wh4_target = save_dir + "/save2.dat.wh4-movetest";
        CHECK(write_file(i4sum_target, "I4SUM-BEFORE"));
        CHECK(write_file(gems_target, "GEMS-BEFORE"));
        CHECK(write_file(prefix_target, "PREFIX-BEFORE"));
        CHECK(write_file(wh4_target, "WH4-KEEP"));

        g_i4_import_calls = 0;
        g_i4_flag_clear_calls = 0;
        g_i4_last_key.clear();
        g_i4_import_dat_path = slot2_dat;
        g_i4_import_target_dat_present = true;  // 若 mock 未被调用/未捕获，断言会暴露
        g_i4_write_marker_dat = true;
        g_i4_import_require_flat_name = true;  // 1.59 只读 slot{N}.i4save
        g_i4_import_flat_seen = false;
        g_i4_import_legacy_seen = false;
        const std::string imported = save_backup_import_json(ck.c_str(), 2);
        g_i4_import_require_flat_name = false;
        CHECK(body_ok(imported));
        CHECK(g_i4_import_calls == 1);
        CHECK(g_i4_import_flat_seen);    // 1.59 flat 命名已落盘
        CHECK(g_i4_import_legacy_seen);  // 旧版 import_slot 命名同时保留兼容
        CHECK(g_i4_last_import_slot == 2);
        CHECK(g_i4_last_key == "1234567");  // fake hub_key，len 7（<64）
        CHECK(g_i4_flag_clear_calls == 1);
        // MAIN_ABSENT：mock import 执行时目标 save2.dat 已移走
        CHECK(g_i4_import_target_dat_present == false);
        // i4 apply 写出的 marker 保留；orig 明文未覆盖
        CHECK(read_file(slot2_dat) == g_i4_marker_dat_bytes);
        // 目标 i4 伴生已被移入备份目录且备份已丢弃（不还原、不重写）；data_dir 的同名
        // save2.dat 同样移走并丢弃（备份名唯一化生效）
        CHECK(::access(i4sum_target.c_str(), F_OK) != 0);
        CHECK(::access(gems_target.c_str(), F_OK) != 0);
        CHECK(::access(prefix_target.c_str(), F_OK) != 0);
        CHECK(::access(data_dir_dat.c_str(), F_OK) != 0);
        // wh4 不在 i4 移动范围，但 bundle 无仓库段 → 非 additive 清理在同一导入内删除
        CHECK(::access(wh4_target.c_str(), F_OK) != 0);
        CHECK(!has_entry_prefix(save_dir, ".i4save-target-"));
        CHECK(!has_entry_prefix(data_dir, ".i4save-target-"));
        // 临时包已清理（两种候选名都不得残留）
        CHECK(!has_entry_affix(root + "/qol/.i4save-tmp", "import_slot", ".i4save"));
        CHECK(!has_entry_affix(root + "/qol/.i4save-tmp", "slot", ".i4save"));

        // native import 失败：目标 i4 文件移回原位（orig 不写），返回错误。
        std::vector<uint8_t> plain_fail = plain;
        plain_fail[6] = 22;
        const std::string ck_fail = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain_fail, {}, {}, {}, empty_c18q_blob(), seg);
        const std::string meta_fail =
            "{\"checksum\":\"" + ck_fail + "\",\"module_state\":0,\"i4save_source_slot\":0,"
            "\"i4save_orig_sha256\":\"" + save_backup::sha256_hex(plain_fail, {}) + "\"}";
        std::vector<uint8_t> bundle_fail;
        CHECK(save_backup::build_bundle(0, 8001, plain_fail, {}, {}, meta_fail, bundle_fail, nullptr, &pkg));
        const std::string fail_name = "c18q-i4save-fail-" + ck_fail + ".qol.bak";
        CHECK(write_file(root + "/backups/" + fail_name,
                         std::string(bundle_fail.begin(), bundle_fail.end())));
        CHECK(write_file(slot2_dat, "C18Q-I4SAVE-FAIL-BEFORE"));
        CHECK(write_file(data_dir_dat, "DATA-DIR-FAIL"));
        CHECK(write_file(i4sum_target, "I4SUM-FAIL"));
        g_i4_write_marker_dat = false;
        g_i4_import_target_dat_present = true;
        g_i4_import_calls = 0;
        g_i4_import_ok = false;
        // 顺序探针：release 时备份目录必须已恢复删除（restore_now 先于 release）
        g_release_probe_enabled = true;
        g_release_probe_dir = &save_dir;
        g_release_probe_backup_absent_at_release = false;
        const std::string failed = save_backup_import_json(ck_fail.c_str(), 2);
        g_release_probe_enabled = false;
        g_release_probe_dir = nullptr;
        g_i4_import_ok = true;
        CHECK(failed.find("i4save import failed") != std::string::npos);
        CHECK(g_release_probe_backup_absent_at_release);  // 恢复先于 lease 释放
        CHECK(g_i4_import_calls == 1);
        // MAIN_ABSENT：失败路径的 import 调用时目标 dat 同样已移走
        CHECK(g_i4_import_target_dat_present == false);
        // 目标文件移回导入前状态；orig 明文未写入。同名 save2.dat 两份各自回到
        // 原目录且内容正确（备份名唯一化：裸名备份会让第二份覆盖第一份、回滚丢失）
        CHECK(read_file(slot2_dat) == "C18Q-I4SAVE-FAIL-BEFORE");
        CHECK(read_file(data_dir_dat) == "DATA-DIR-FAIL");
        CHECK(read_file(i4sum_target) == "I4SUM-FAIL");
        CHECK(!has_entry_prefix(save_dir, ".i4save-target-"));
        CHECK(!has_entry_prefix(data_dir, ".i4save-target-"));
        CHECK(::unlink(data_dir_dat.c_str()) == 0 || errno == ENOENT);

        // restart flag 清失败：返回错误（native 已成功，备份已丢弃、i4 输出保留）。
        std::vector<uint8_t> plain_flag = plain;
        plain_flag[6] = 23;
        const std::string ck_flag = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain_flag, {}, {}, {}, empty_c18q_blob(), seg);
        const std::string meta_flag =
            "{\"checksum\":\"" + ck_flag + "\",\"module_state\":0,\"i4save_source_slot\":0,"
            "\"i4save_orig_sha256\":\"" + save_backup::sha256_hex(plain_flag, {}) + "\"}";
        std::vector<uint8_t> bundle_flag;
        CHECK(save_backup::build_bundle(0, 8002, plain_flag, {}, {}, meta_flag, bundle_flag, nullptr, &pkg));
        const std::string flag_name = "c18q-i4save-flag-" + ck_flag + ".qol.bak";
        CHECK(write_file(root + "/backups/" + flag_name,
                         std::string(bundle_flag.begin(), bundle_flag.end())));
        CHECK(write_file(slot2_dat, "C18Q-I4SAVE-FLAG-BEFORE"));
        g_i4_write_marker_dat = true;
        g_i4_flag_clear_ok = false;
        const std::string flag_failed = save_backup_import_json(ck_flag.c_str(), 2);
        g_i4_flag_clear_ok = true;
        g_i4_write_marker_dat = false;
        CHECK(flag_failed.find("i4save flag clear failed") != std::string::npos);
        // i4 apply 已成功：marker（i4 输出）保留，备份已丢弃，orig 未写
        CHECK(read_file(slot2_dat) == g_i4_marker_dat_bytes);
        CHECK(!has_entry_prefix(save_dir, ".i4save-target-"));

        // 备份移动失败（save_dir 不可建备份目录）：不进入 i4 import，lease 释放，
        // 目标保持原状。
        std::vector<uint8_t> plain_mv = plain;
        plain_mv[6] = 27;
        const std::string ck_mv = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain_mv, {}, {}, {}, empty_c18q_blob(), seg);
        const std::string meta_mv =
            "{\"checksum\":\"" + ck_mv + "\",\"module_state\":0,\"i4save_source_slot\":0,"
            "\"i4save_orig_sha256\":\"" + save_backup::sha256_hex(plain_mv, {}) + "\"}";
        std::vector<uint8_t> bundle_mv;
        CHECK(save_backup::build_bundle(0, 8006, plain_mv, {}, {}, meta_mv, bundle_mv, nullptr, &pkg));
        const std::string mv_name = "c18q-i4save-mvfail-" + ck_mv + ".qol.bak";
        CHECK(write_file(root + "/backups/" + mv_name,
                         std::string(bundle_mv.begin(), bundle_mv.end())));
        CHECK(write_file(slot2_dat, "C18Q-I4SAVE-MOVEFAIL-BEFORE"));
        CHECK(write_file(i4sum_target, "I4SUM-MOVEFAIL"));
        const int import_calls_before_mv = g_i4_import_calls;
        CHECK(::chmod(save_dir.c_str(), 0555) == 0);
        const std::string mv_failed = save_backup_import_json(ck_mv.c_str(), 2);
        CHECK(::chmod(save_dir.c_str(), 0755) == 0);
        CHECK(mv_failed.find("i4save target backup failed") != std::string::npos);
        CHECK(g_i4_import_calls == import_calls_before_mv);  // 未进入 i4 import
        CHECK(read_file(slot2_dat) == "C18Q-I4SAVE-MOVEFAIL-BEFORE");
        CHECK(read_file(i4sum_target) == "I4SUM-MOVEFAIL");
        CHECK(!has_entry_prefix(save_dir, ".i4save-target-"));
        // lease 已释放：下一用例同槽 import 可正常 acquire（badsha 用例会成功）。
        CHECK(::unlink(i4sum_target.c_str()) == 0 || errno == ENOENT);

        // key 不可用：写任何文件之前拒绝，import 不调用，dat 不变。
        std::vector<uint8_t> plain_key = plain;
        plain_key[6] = 24;
        const std::string ck_key = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain_key, {}, {}, {}, empty_c18q_blob(), seg);
        const std::string meta_key =
            "{\"checksum\":\"" + ck_key + "\",\"module_state\":0,\"i4save_source_slot\":0,"
            "\"i4save_orig_sha256\":\"" + save_backup::sha256_hex(plain_key, {}) + "\"}";
        std::vector<uint8_t> bundle_key;
        CHECK(save_backup::build_bundle(0, 8003, plain_key, {}, {}, meta_key, bundle_key, nullptr, &pkg));
        const std::string key_name = "c18q-i4save-key-" + ck_key + ".qol.bak";
        CHECK(write_file(root + "/backups/" + key_name,
                         std::string(bundle_key.begin(), bundle_key.end())));
        CHECK(write_file(slot2_dat, "C18Q-I4SAVE-BEFORE"));
        const int import_calls_before = g_i4_import_calls;
        g_hub_key_null = true;
        const std::string key_failed = save_backup_import_json(ck_key.c_str(), 2);
        g_hub_key_null = false;
        CHECK(key_failed.find("i4save key unavailable") != std::string::npos);
        CHECK(g_i4_import_calls == import_calls_before);
        CHECK(read_file(slot2_dat) == "C18Q-I4SAVE-BEFORE");

        // 同快照凭证不匹配（sha 与 orig_plain 不一致）：跳过 i4save 并 WARN，
        // 只用 orig 导入（dat 照常覆盖，import 不调用）。
        std::vector<uint8_t> plain_bad_sha = plain;
        plain_bad_sha[6] = 25;
        const std::string ck_bad = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain_bad_sha, {}, {}, {}, empty_c18q_blob(), seg);
        const std::string meta_bad =
            "{\"checksum\":\"" + ck_bad + "\",\"module_state\":0,\"i4save_source_slot\":0,"
            "\"i4save_orig_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}";
        std::vector<uint8_t> bundle_bad;
        CHECK(save_backup::build_bundle(0, 8004, plain_bad_sha, {}, {}, meta_bad, bundle_bad,
                                        nullptr, &pkg));
        const std::string bad_name = "c18q-i4save-badsha-" + ck_bad + ".qol.bak";
        CHECK(write_file(root + "/backups/" + bad_name,
                         std::string(bundle_bad.begin(), bundle_bad.end())));
        CHECK(write_file(slot2_dat, "C18Q-I4SAVE-BADSHA-BEFORE"));
        g_i4_import_calls = 0;
        const std::string bad_sha = save_backup_import_json(ck_bad.c_str(), 2);
        CHECK(body_ok(bad_sha));  // 跳过 i4save 不失败
        CHECK(g_i4_import_calls == 0);
        CHECK(read_file(slot2_dat) != "C18Q-I4SAVE-BADSHA-BEFORE");  // orig 照常导入

        // i4save_source_slot 与 bundle 头不一致：同样跳过。
        std::vector<uint8_t> plain_bad_slot = plain;
        plain_bad_slot[6] = 26;
        const std::string ck_bad_slot = save_backup::compute_checksum(
            save_backup::kBundleVersion, plain_bad_slot, {}, {}, {}, empty_c18q_blob(), seg);
        const std::string meta_bad_slot =
            "{\"checksum\":\"" + ck_bad_slot + "\",\"module_state\":0,\"i4save_source_slot\":1,"
            "\"i4save_orig_sha256\":\"" + save_backup::sha256_hex(plain_bad_slot, {}) + "\"}";
        std::vector<uint8_t> bundle_bad_slot;
        CHECK(save_backup::build_bundle(0, 8005, plain_bad_slot, {}, {}, meta_bad_slot,
                                        bundle_bad_slot, nullptr, &pkg));
        const std::string bad_slot_name = "c18q-i4save-badslot-" + ck_bad_slot + ".qol.bak";
        CHECK(write_file(root + "/backups/" + bad_slot_name,
                         std::string(bundle_bad_slot.begin(), bundle_bad_slot.end())));
        g_i4_import_calls = 0;
        CHECK(body_ok(save_backup_import_json(ck_bad_slot.c_str(), 2)));
        CHECK(g_i4_import_calls == 0);

        // v5/legacy（无 i4save 段）导入 c18q 目标：不调 native；目标槽旧 i4 散文件先
        // 移入备份目录并随导入成功丢弃（对应旧版本从未发布），只写 orig dat——干净
        // 老存档，不生成 xattr/blob/prefix。
        CHECK(write_file(slot2_dat, "C18Q-LEGACY-BEFORE"));
        CHECK(write_file(i4sum_target, "I4SUM-LEGACY"));
        CHECK(write_file(gems_target, "GEMS-LEGACY"));
        CHECK(write_file(prefix_target, "PREFIX-LEGACY"));
        const std::string legacy_ck = make_bundle(root, "eeeeeeeeeeee", {});
        g_i4_import_calls = 0;
        const std::string legacy_import = save_backup_import_json(legacy_ck.c_str(), 2);
        CHECK(body_ok(legacy_import));
        CHECK(g_i4_import_calls == 0);
        CHECK(read_file(slot2_dat) != "C18Q-LEGACY-BEFORE");  // orig dat 已写入
        CHECK(::access(i4sum_target.c_str(), F_OK) != 0);     // 旧散文件已随备份丢弃
        CHECK(::access(gems_target.c_str(), F_OK) != 0);
        CHECK(::access(prefix_target.c_str(), F_OK) != 0);
        CHECK(!has_entry_prefix(save_dir, ".i4save-target-"));

        // v5 bundle 携带非空 C18Q 段：解析/checksum 兼容，导入只消费段字节——目标槽
        // 旧散文件照常清理，不写任何 loose 文件。
        std::vector<uint8_t> c18q5_nonempty;
        c18q5_nonempty.push_back(1);  // flags
        c18q5_nonempty.insert(c18q5_nonempty.end(), 3, 0);  // reserved 必须 0
        const auto append_be32_into = [&c18q5_nonempty](uint32_t v) {
            c18q5_nonempty.push_back(static_cast<uint8_t>(v >> 24));
            c18q5_nonempty.push_back(static_cast<uint8_t>(v >> 16));
            c18q5_nonempty.push_back(static_cast<uint8_t>(v >> 8));
            c18q5_nonempty.push_back(static_cast<uint8_t>(v));
        };
        append_be32_into(4);
        c18q5_nonempty.insert(c18q5_nonempty.end(), {'I', '4', 'S', 'M'});
        append_be32_into(0);  // gemsLen
        append_be32_into(0);  // prefixCount
        std::vector<uint8_t> plain_v5seg(16, 0);
        plain_v5seg[8] = 4;
        plain_v5seg[6] = 31;
        const std::string ck_v5seg = save_backup::compute_checksum(
            save_backup::kBundleVersionV5, plain_v5seg, {}, {}, {}, c18q5_nonempty);
        const std::string meta_v5seg =
            "{\"checksum\":\"" + ck_v5seg + "\",\"module_state\":0}";
        std::vector<uint8_t> bundle_v5seg;
        append_be32(bundle_v5seg, save_backup::kBundleMagic);
        append_be16(bundle_v5seg, save_backup::kBundleVersionV5);
        bundle_v5seg.insert(bundle_v5seg.end(), {0, 0, 0, 0});
        bundle_v5seg.insert(bundle_v5seg.end(), 8, 0);
        append_be32(bundle_v5seg, static_cast<uint32_t>(plain_v5seg.size()));
        bundle_v5seg.insert(bundle_v5seg.end(), plain_v5seg.begin(), plain_v5seg.end());
        append_be32(bundle_v5seg, 0);  // module
        append_be32(bundle_v5seg, 0);  // warehouse
        append_be32(bundle_v5seg, 0);  // c18
        bundle_v5seg.insert(bundle_v5seg.end(), c18q5_nonempty.begin(), c18q5_nonempty.end());
        append_be16(bundle_v5seg, static_cast<uint16_t>(meta_v5seg.size()));
        bundle_v5seg.insert(bundle_v5seg.end(), meta_v5seg.begin(), meta_v5seg.end());
        append_be32(bundle_v5seg, save_backup::crc32_ieee(bundle_v5seg.data(), bundle_v5seg.size()));
        const std::string v5seg_name = "v5-c18q-segment-" + ck_v5seg + ".qol.bak";
        CHECK(write_file(root + "/backups/" + v5seg_name,
                         std::string(bundle_v5seg.begin(), bundle_v5seg.end())));
        CHECK(write_file(slot2_dat, "C18Q-V5SEG-BEFORE"));
        CHECK(write_file(i4sum_target, "I4SUM-V5SEG"));
        CHECK(write_file(gems_target, "GEMS-V5SEG"));
        g_i4_import_calls = 0;
        const std::string v5seg_import = save_backup_import_json(ck_v5seg.c_str(), 2);
        CHECK(body_ok(v5seg_import));
        CHECK(g_i4_import_calls == 0);
        CHECK(read_file(slot2_dat) != "C18Q-V5SEG-BEFORE");
        CHECK(::access(i4sum_target.c_str(), F_OK) != 0);
        CHECK(::access(gems_target.c_str(), F_OK) != 0);
        CHECK(::access(prefix_target.c_str(), F_OK) != 0);

        // 老存档导入失败（bundle 未列出的 wh4 清理失败）：已删除的 wh4 从 rb 副本恢复、
        // 目标 i4 散文件整体移回、dat 保持导入前内容——目标不变为半套状态。
        const std::string fail2_ck = make_bundle(root, "ffffffffffff", {});
        CHECK(write_file(slot2_dat, "C18Q-LEGACY-FAIL-BEFORE"));
        CHECK(write_file(i4sum_target, "I4SUM-LEGACY-FAIL"));
        CHECK(write_file(gems_target, "GEMS-LEGACY-FAIL"));
        CHECK(write_file(prefix_target, "PREFIX-LEGACY-FAIL"));
        const std::string stale_wh = save_dir + "/save2.dat.wh4-aastale0000001";
        CHECK(write_file(stale_wh, "STALE-A"));
        // 删除失败注入：wh4 名为指向稳定锚文件的符号链接——list 命中（stat 穿透为
        // REG），copy_file 以 O_NOFOLLOW 打开失败 → 删除阶段失败 → 整体回滚。
        const std::string anchor = data_dir + "/stable-anchor.dat";
        CHECK(write_file(anchor, "ANCHOR"));
        const std::string bad_wh = save_dir + "/save2.dat.wh4-badlink00001";
        // 链接目标必须用相对链接目录的路径（../ = data_dir），否则按链接所在目录解析
        // 会悬空，list_warehouse_companions 的 stat 穿透失败、注入无效。
        CHECK(::symlink("../stable-anchor.dat", bad_wh.c_str()) == 0);
        g_i4_import_calls = 0;
        g_i4_import_ok = true;
        g_release_probe_enabled = true;
        g_release_probe_dir = &save_dir;
        g_release_probe_backup_absent_at_release = false;
        const std::string legacy_failed = save_backup_import_json(fail2_ck.c_str(), 2);
        g_release_probe_enabled = false;
        g_release_probe_dir = nullptr;
        CHECK(legacy_failed.find("warehouse cleanup failed") != std::string::npos);
        CHECK(g_release_probe_backup_absent_at_release);  // 恢复先于 lease 释放
        CHECK(g_i4_import_calls == 0);
        CHECK(read_file(slot2_dat) == "C18Q-LEGACY-FAIL-BEFORE");
        CHECK(read_file(i4sum_target) == "I4SUM-LEGACY-FAIL");
        CHECK(read_file(gems_target) == "GEMS-LEGACY-FAIL");
        CHECK(read_file(prefix_target) == "PREFIX-LEGACY-FAIL");
        CHECK(read_file(stale_wh) == "STALE-A");  // 已删除项从 rb 副本恢复
        CHECK(read_file(bad_wh) == "ANCHOR");     // 删除失败的条目保持原状（经链接读锚）
        CHECK(!has_entry_prefix(save_dir, ".i4save-target-"));
        CHECK(::unlink(stale_wh.c_str()) == 0);
        CHECK(::unlink(bad_wh.c_str()) == 0);
        CHECK(::unlink(anchor.c_str()) == 0);

        // 非 c18q 目标：忽略 i4save 段，按现有散文件逻辑导入。
        g_test_series = "original";
        g_i4_import_calls = 0;
        const std::string other_variant = save_backup_import_json(ck.c_str(), 1);
        CHECK(body_ok(other_variant));
        CHECK(g_i4_import_calls == 0);
        CHECK(::access((save_dir + "/save1.dat").c_str(), F_OK) == 0);

        g_test_series = "original";
        g_test_screen_name.clear();
        g_i4_import_dat_path.clear();
        g_i4_write_marker_dat = false;
        save_backup::port::i4save::set_ops_for_test(nullptr);
        CHECK(::unlink(i4sum_target.c_str()) == 0 || errno == ENOENT);
        CHECK(::unlink(gems_target.c_str()) == 0 || errno == ENOENT);
        CHECK(::unlink(prefix_target.c_str()) == 0 || errno == ENOENT);
        CHECK(::unlink(wh4_target.c_str()) == 0 || errno == ENOENT);
    }

    // ---- 阶段A：主档解密失败降级导出（meta dat_cipher=1）与导入整包拒绝 ----
    // 用 slot2：slot0 在前段 last-good 失败用例中保留了 referenced lease，export 会被占。
    {
        // 解密读取失败：load_data 返回错误 → 降级读 save2.dat 原始字节导出。
        const std::string raw_dat = save_dir + "/save2.dat";
        const std::string raw_content = "RAW-CIPHERTEXT-SLOT2";
        CHECK(write_file(raw_dat, raw_content));
        g_load_data_fails = true;
        const std::string raw_export = save_backup_export_json(2);
        g_load_data_fails = false;
        CHECK(body_ok(raw_export));
        std::string raw_ck;
        CHECK(save_backup::json_find_string(raw_export, "checksum", raw_ck));
        const std::string raw_path =
            save_backup::persistence::find_by_checksum(root + "/backups", raw_ck);
        CHECK(!raw_path.empty());
        std::vector<uint8_t> raw_bytes = read_file_vector(raw_path);
        save_backup::ParsedBundle raw_parsed;
        CHECK(!raw_bytes.empty());
        CHECK(save_backup::parse_bundle(raw_bytes.data(), raw_bytes.size(), raw_parsed));
        CHECK(raw_parsed.orig_plain ==
              std::vector<uint8_t>(raw_content.begin(), raw_content.end()));
        long long dat_cipher = 0;
        CHECK(save_backup::json_find_int(raw_parsed.meta_json, "dat_cipher", dat_cipher));
        CHECK(dat_cipher == 1);

        // 导入 decrypt-failed bundle：整包拒绝，dat 不变（写任何文件之前拒绝）。
        const std::string refused = save_backup_import_json(raw_ck.c_str(), 2);
        CHECK(refused.find("save data decrypt failed") != std::string::npos);
        CHECK(read_file(raw_dat) == raw_content);
    }

    // ---- token 清零（停用）后前置门不可用 → 拒绝而非越权 ----
    save_backup_bind_context(&fake_sdk(), &fake_save_facts(), &fake_save_call(),
                             &fake_game_host(), 0);
    CHECK(write_file(dat_path, original_dat));
    const std::string no_token = save_backup_import_json(checksum.c_str(), 0);
    CHECK(no_token.find("slot operation unavailable") != std::string::npos);
    CHECK(read_file(dat_path) == original_dat);

    // ---- 启动恢复：index 指向的 trash 文件移回原位，index/trash 清理 ----
    {
        const std::string saves = root + "/saves";
        CHECK(::mkdir(saves.c_str(), 0755) == 0 || errno == EEXIST);
        const std::string trash = saves + "/.sb-trash-recovertest";
        CHECK(::mkdir(trash.c_str(), 0755) == 0);
        const std::string primary = saves + "/slot-1.qol-save";
        const std::string last_good = primary + ".last-good";
        (void)::unlink(primary.c_str());
        (void)::unlink(last_good.c_str());
        CHECK(write_file(trash + "/slot-1.qol-save", "RESTORED-PRIMARY"));
        CHECK(write_file(trash + "/slot-1.qol-save.last-good", "RESTORED-GOOD"));
        const std::string wh_trash = save_dir + "/.sb-trash-recoverwh";
        CHECK(::mkdir(wh_trash.c_str(), 0755) == 0);
        const std::string wh_orig = save_dir + "/save0.dat.wh4-recover001";
        (void)::unlink(wh_orig.c_str());
        CHECK(write_file(wh_trash + "/save0.dat.wh4-recover001", "RESTORED-WH4"));
        const std::string index = root + "/backups/.trash-recovertest.index";
        const std::string index_body = trash + "\t" + primary + "\n" + trash + "\t" + last_good +
                                       "\n" + wh_trash + "\t" + wh_orig + "\n";
        CHECK(write_file(index, index_body));
        save_backup_recover_deletes();
        CHECK(read_file(primary) == "RESTORED-PRIMARY");
        CHECK(read_file(last_good) == "RESTORED-GOOD");
        CHECK(read_file(wh_orig) == "RESTORED-WH4");
        CHECK(::access(trash.c_str(), F_OK) != 0);
        CHECK(::access(wh_trash.c_str(), F_OK) != 0);
        CHECK(::access(index.c_str(), F_OK) != 0);
    }

    // ---- 面板仓库可解密性探测：v2 密文项在本机解不开 → 面板标记 warehouse_undecryptable ----
    {
        std::vector<uint8_t> plain(16, 0);
        plain[8] = 4;
        save_backup::WarehouseFile wf;
        wf.suffix = ".wh4-000001a043a2bba1";
        wf.flags = 0;  // v2 无 flags：原始容器密文
        wf.data = {1, 2, 3, 4, 5, 6};
        const std::vector<uint8_t> blob = save_backup::encode_warehouse_v2({wf});
        const std::string checksum_v2 = save_backup::compute_checksum(
            save_backup::kBundleVersionV2, plain, {}, blob, empty_i4save_blob());
        const std::string meta_v2 = "{\"checksum\":\"" + checksum_v2 + "\"}";
        std::vector<uint8_t> bundle;
        append_be32(bundle, save_backup::kBundleMagic);
        append_be16(bundle, save_backup::kBundleVersionV2);
        bundle.insert(bundle.end(), {0, 0, 0, 0});
        bundle.insert(bundle.end(), 8, 0);
        append_be32(bundle, static_cast<uint32_t>(plain.size()));
        bundle.insert(bundle.end(), plain.begin(), plain.end());
        append_be32(bundle, 0);  // module
        append_be32(bundle, static_cast<uint32_t>(blob.size()));
        bundle.insert(bundle.end(), blob.begin(), blob.end());
        append_be16(bundle, static_cast<uint16_t>(meta_v2.size()));
        bundle.insert(bundle.end(), meta_v2.begin(), meta_v2.end());
        append_be32(bundle, save_backup::crc32_ieee(bundle.data(), bundle.size()));
        const std::string foreign_name = "v2-foreign-" + checksum_v2 + ".qol_save";
        CHECK(write_file(root + "/backups/" + foreign_name,
                         std::string(bundle.begin(), bundle.end())));

        g_encrypt_result = 0;  // 本机密钥解不开
        const auto foreign = save_backup::usecases::describe_backup_for_panel(foreign_name);
        CHECK(foreign.ok && foreign.value.entry.warehouse_undecryptable);
        // HTTP 路径不探测游戏密钥，保持字段默认 false。
        const auto via_http = save_backup::usecases::describe_backup(foreign_name);
        CHECK(via_http.ok && !via_http.value.entry.warehouse_undecryptable);
        g_encrypt_result = 1;  // 同设备可解 → 不标红
        const auto local = save_backup::usecases::describe_backup_for_panel(foreign_name);
        CHECK(local.ok && !local.value.entry.warehouse_undecryptable);
    }

    save_backup_bind_context(nullptr, nullptr, nullptr, nullptr, 0);
    qol::host::owner_identity_reset_for_test();
    remove_tree(root);

    std::printf("save_backup_gate_tests: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
