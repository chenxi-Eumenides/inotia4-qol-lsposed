// core.data 插件测试：descriptor 形状、install/deactivate 生命周期、
// static.data capability 的 raw 读取（root fixture 思路复用 test_static_raw）。
// Phase 2C 起插件无 HTTP endpoints、无 JSON catalog；raw root 是唯一数据源。
#include "contracts/host_sdk.h"
#include "contracts/static_data.h"
#include "plugins/core.data/plugin.h"
#include "plugins/core.data/static_raw.h"

#include <sys/stat.h>
#include <dirent.h>
#include <stdlib.h>
#include <unistd.h>

#include <cerrno>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(condition) do { \
    if (condition) ++g_pass; \
    else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } \
} while (0)

namespace {

namespace raw = qol::features::core_data::static_raw;

// 与生成端一致的 m0 基线名（原版 v1.3.2 zh-Hans 文本 id 3513）。
constexpr const char* kExpectedMap0Name =
    "\xe9\xbb\x91\xe6\x9a\x97\xe9\xaa\x91\xe5\xa3\xab\xe5\x9b\xa2\xe8\x90\xa5\xe5\x9c\xb0";

qol::contracts::QolHostSdk make_sdk() {
    qol::contracts::QolHostSdk sdk{};
    sdk.abi = {sizeof(sdk), qol::contracts::kHostSdkMajor, qol::contracts::kHostSdkMinor};
    return sdk;
}

qol::contracts::PluginContext make_context(const qol::contracts::QolHostSdk* sdk) {
    qol::contracts::PluginContext context{};
    context.struct_size = sizeof(context);
    context.sdk_major = qol::contracts::kHostSdkMajor;
    context.sdk_minor = qol::contracts::kHostSdkMinor;
    context.sdk = sdk;
    context.plugin_id = "core.data";
    return context;
}

void append_le16(std::string* out, uint16_t value) {
    out->push_back(static_cast<char>(value & 0xff));
    out->push_back(static_cast<char>((value >> 8) & 0xff));
}

void append_le24(std::string* out, uint32_t value) {
    out->push_back(static_cast<char>(value & 0xff));
    out->push_back(static_cast<char>((value >> 8) & 0xff));
    out->push_back(static_cast<char>((value >> 16) & 0xff));
}

void append_le32(std::string* out, uint32_t value) {
    append_le16(out, static_cast<uint16_t>(value & 0xffff));
    append_le16(out, static_cast<uint16_t>(value >> 16));
}

bool write_file(const std::string& path, const std::string& bytes) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return false;
    const bool ok = bytes.empty() ||
                    std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    std::fclose(file);
    return ok;
}

bool make_dir(const std::string& path) {
    std::string current;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            if (!current.empty() && ::mkdir(current.c_str(), 0755) != 0 && errno != EEXIST)
                return false;
            if (i < path.size()) current.push_back('/');
        } else {
            current.push_back(path[i]);
        }
    }
    return true;
}

// 递归删除：只用于清理本次 mkdtemp 创建的测试目录。
void remove_tree(const std::string& path) {
    DIR* dir = ::opendir(path.c_str());
    if (dir != nullptr) {
        while (dirent* entry = ::readdir(dir)) {
            const std::string name = entry->d_name;
            if (name == "." || name == "..") continue;
            remove_tree(path + "/" + name);
        }
        ::closedir(dir);
    }
    if (::unlink(path.c_str()) != 0) ::rmdir(path.c_str());
}

// 测试根目录：mkdtemp 每次运行唯一，结束时只删除本次创建内容（不碰固定共享路径）。
std::string make_unique_base() {
    std::string tmpl = "/tmp/qol-core-data-tests-XXXXXX";
    char* dir = ::mkdtemp(tmpl.data());
    if (dir == nullptr) return std::string();
    return std::string(dir);
}

// MAPINFOBASE 合成：2 条记录，record_size=4（u16 文本 id + 2 字节填充）。
std::string make_mapinfo_blob() {
    std::string blob;
    append_le32(&blob, 2);
    append_le16(&blob, 4);
    append_le16(&blob, 7);  // record 0 -> text id 7
    blob += std::string("\0\0", 2);
    append_le16(&blob, 8);  // record 1 -> text id 8（空串）
    blob += std::string("\0\0", 2);
    return blob;
}

// zh-Hans 合成：id 0..6 占位，id 7 = kExpectedMap0Name，id 8 = 空串。
std::string make_text_blob() {
    static const char* kStrings[9] = {
        "t0", "t1", "t2", "t3", "t4", "t5", "t6", kExpectedMap0Name, "",
    };
    constexpr uint32_t kBodyStart = 4 + 9 * 3;
    std::string blob;
    append_le32(&blob, 9);
    std::string body;
    std::vector<uint32_t> offsets;
    for (const char* s : kStrings) {
        offsets.push_back(kBodyStart + static_cast<uint32_t>(body.size()));
        body += s;
        body.push_back('\0');
    }
    for (uint32_t offset : offsets) append_le24(&blob, offset);
    blob += body;
    return blob;
}

// QMAP1 合成；tiles 哨兵 \xAB/\xCD；exits 按字节序 {x,y,tx,ty,tid} 拼接。
std::string make_qmap(uint8_t w, uint8_t h,
                      const std::vector<std::array<uint8_t, 5>>& exits,
                      const char* magic = "QMAP1") {
    std::string qmap = magic;
    qmap.push_back(static_cast<char>(w));
    qmap.push_back(static_cast<char>(h));
    append_le16(&qmap, 0);
    std::string matrix(qol::contracts::kStaticMapTileSize, '\0');
    matrix[0] = '\xAB';
    matrix[qol::contracts::kStaticMapTileSize - 1] = '\xCD';
    qmap += matrix;
    append_le16(&qmap, static_cast<uint16_t>(exits.size()));
    for (const auto& e : exits) qmap.append(reinterpret_cast<const char*>(e.data()), 5);
    return qmap;
}

const qol::contracts::QolStaticDataApi* static_data(
    const qol::contracts::PluginDescriptor& descriptor) {
    return static_cast<const qol::contracts::QolStaticDataApi*>(descriptor.provides[0].iface);
}

void test_descriptor_and_lifecycle(qol::contracts::PluginContext& context) {
    const auto& descriptor = qol::features::core_data::plugin_descriptor();
    CHECK(std::strcmp(descriptor.id, "core.data") == 0);
    CHECK(std::strcmp(descriptor.version, "0.1.0") == 0);
    CHECK(descriptor.requires_count == 0 && descriptor.requires == nullptr);
    // Phase 2C 起无 HTTP endpoints，也不需要 http.registry/http.dispatch optional requires。
    CHECK(descriptor.optional_count == 0 && descriptor.optional_requires == nullptr);
    CHECK(descriptor.provides_count == 1 && descriptor.provides != nullptr);
    CHECK(std::strcmp(descriptor.provides[0].id, qol::contracts::kStaticDataCapabilityId) == 0);
    CHECK(descriptor.provides[0].version.major == 1 && descriptor.provides[0].version.minor == 1);
    CHECK(descriptor.http_query_count == 0 && descriptor.http_queries == nullptr);
    CHECK(descriptor.http_endpoint_count == 0 && descriptor.http_endpoints == nullptr);
    CHECK(descriptor.http_route_metadata_count == 0 && descriptor.http_route_metadata == nullptr);
    CHECK(descriptor.install != nullptr && descriptor.deactivate != nullptr);
    CHECK(descriptor.features != nullptr && descriptor.feature_count >= 1);

    CHECK(descriptor.install(context) == 0);
    qol::contracts::PluginStatusOut status{};
    descriptor.fill_status(status);
    CHECK(status.enabled);
    CHECK(descriptor.deactivate != nullptr);
}

void test_not_ready(const qol::contracts::PluginDescriptor& descriptor) {
    raw::set_root("");
    const auto* api = static_data(descriptor);
    qol::contracts::QolStaticMapInfo info{};
    uint8_t tiles[qol::contracts::kStaticMapTileSize]{};
    uint32_t size = 0;
    char name[64]{};
    uint32_t name_size = 0;
    qol::contracts::QolStaticMapExit exits[2]{};
    uint32_t exit_count = 0;
    CHECK(api->map_name(0, name, sizeof(name), &name_size).code == kQolErrNotReady);
    CHECK(api->map_info(0, &info).code == kQolErrNotReady);
    CHECK(api->map_tiles(0, tiles, sizeof(tiles), &size).code == kQolErrNotReady);
    CHECK(api->map_exits(0, exits, 2, &exit_count).code == kQolErrNotReady);

    CHECK(api->map_name(0, name, sizeof(name), nullptr).code == kQolErrInvalidArgument);
    CHECK(api->map_info(0, nullptr).code == kQolErrInvalidArgument);
    // tiles 容量不足：Blocked 可重试，写回所需 size。
    CHECK(api->map_tiles(0, tiles, 100, &size).code == kQolErrBlocked);
    CHECK(size == qol::contracts::kStaticMapTileSize);
    CHECK(api->map_tiles(0, nullptr, sizeof(tiles), &size).code == kQolErrInvalidArgument);
    CHECK(api->map_tiles(0, tiles, sizeof(tiles), nullptr).code == kQolErrInvalidArgument);
    CHECK(api->map_exits(0, exits, 2, nullptr).code == kQolErrInvalidArgument);
}

void test_raw_reads(const std::string& root, const qol::contracts::PluginDescriptor& descriptor) {
    CHECK(write_file(root + "/tables/MAPINFOBASE.bin", make_mapinfo_blob()));
    CHECK(write_file(root + "/text/zh-Hans.bin", make_text_blob()));
    CHECK(write_file(root + "/maps/m3.qmap",
                     make_qmap(35, 25, {{1, 2, 3, 4, 5}, {10, 20, 30, 40, 50}})));
    CHECK(write_file(root + "/maps/m9.qmap", make_qmap(64, 64, {}, "QMAP2")));  // magic 不符
    raw::set_root(root);
    CHECK(raw::ready());

    const auto* api = static_data(descriptor);
    char name[64]{};
    uint32_t name_size = 0;
    CHECK(qol::contracts::succeeded(api->map_name(0, name, sizeof(name), &name_size)));
    CHECK(std::string(name, name_size) == kExpectedMap0Name);
    CHECK(qol::contracts::succeeded(api->map_name(1, name, sizeof(name), &name_size)));
    CHECK(name_size == 0);
    // record 越界与未就绪 root 已在其余用例覆盖；这里验证 NotFound 归类。
    CHECK(api->map_name(2, name, sizeof(name), &name_size).code == kQolErrNotFound);
    CHECK(api->map_name(-1, name, sizeof(name), &name_size).code == kQolErrNotFound);

    qol::contracts::QolStaticMapInfo info{};
    CHECK(qol::contracts::succeeded(api->map_info(3, &info)));
    CHECK(info.map_id == 3 && info.width == 35 && info.height == 25);
    CHECK(api->map_info(4, &info).code == kQolErrNotFound);  // 文件缺失
    CHECK(api->map_info(9, &info).code == kQolErrNotFound);  // magic 不符

    uint8_t tiles[qol::contracts::kStaticMapTileSize]{};
    uint32_t size = 0;
    CHECK(qol::contracts::succeeded(api->map_tiles(3, tiles, sizeof(tiles), &size)));
    CHECK(size == qol::contracts::kStaticMapTileSize);
    CHECK(tiles[0] == 0xAB && tiles[qol::contracts::kStaticMapTileSize - 1] == 0xCD);
    CHECK(api->map_tiles(4, tiles, sizeof(tiles), &size).code == kQolErrNotFound);

    qol::contracts::QolStaticMapExit exits[2]{};
    uint32_t exit_count = 0;
    CHECK(qol::contracts::succeeded(api->map_exits(3, exits, 2, &exit_count)));
    CHECK(exit_count == 2);
    // QMAP1 字节序 {x,y,tx,ty,tid} -> 契约字段序 {x,y,target_map_id,target_x,target_y}。
    CHECK(exits[0].x == 1 && exits[0].y == 2 && exits[0].target_map_id == 5 &&
          exits[0].target_x == 3 && exits[0].target_y == 4);
    CHECK(exits[1].x == 10 && exits[1].y == 20 && exits[1].target_map_id == 50 &&
          exits[1].target_x == 30 && exits[1].target_y == 40);
    // 命中但容量不足：Blocked 且写回实际出口数。
    exit_count = 0;
    CHECK(api->map_exits(3, exits, 1, &exit_count).code == kQolErrBlocked);
    CHECK(exit_count == 2);
    CHECK(api->map_exits(4, exits, 2, &exit_count).code == kQolErrNotFound);

    // map_name 空 out 探测：Blocked 且写回所需 size，扩容后同 id 重试成功。
    name_size = 0;
    CHECK(api->map_name(0, nullptr, 0, &name_size).code == kQolErrBlocked);
    CHECK(name_size == std::strlen(kExpectedMap0Name));
    char retry_name[64]{};
    name_size = 0;
    CHECK(qol::contracts::succeeded(api->map_name(0, retry_name, sizeof(retry_name), &name_size)));
    CHECK(name_size == std::strlen(kExpectedMap0Name));
    CHECK(std::string(retry_name, name_size) == kExpectedMap0Name);
}

}  // namespace

int main() {
    const std::string base = make_unique_base();
    if (base.empty()) {
        std::printf("FAIL mkdtemp\n");
        return 1;
    }
    const std::string root = base + "/root";
    if (!make_dir(root + "/tables") || !make_dir(root + "/text") || !make_dir(root + "/maps")) {
        std::printf("FAIL make_root %s\n", root.c_str());
        remove_tree(base);
        return 1;
    }
    const auto sdk = make_sdk();
    auto context = make_context(&sdk);
    const auto& descriptor = qol::features::core_data::plugin_descriptor();

    test_descriptor_and_lifecycle(context);
    test_not_ready(descriptor);
    test_raw_reads(root, descriptor);

    descriptor.deactivate(context);
    qol::contracts::PluginStatusOut status{};
    descriptor.fill_status(status);
    CHECK(!status.enabled);
    raw::set_root("");
    // 只清理本次 mkdtemp 创建的目录树；不触碰任何固定共享路径。
    remove_tree(base);

    std::printf("core_data_plugin: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
