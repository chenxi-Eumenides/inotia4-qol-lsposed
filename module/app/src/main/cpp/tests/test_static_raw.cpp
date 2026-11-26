// static_raw 宿主读取器测试：
// 1. 合成 root：blob/qmap 边界、magic、出口字段序、root 切换清缓存；
// 2. 基线资产对拍：m0 的 info/tiles/exits/name 与旧 JSON（apk/static-data/json）一致。
#include "plugins/core.data/json.h"
#include "plugins/core.data/static_raw.h"

#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef QOL_STATIC_RAW_TEST_ASSETS_DIR
#define HAVE_BASE_ASSETS 1
static const char* kAssetsDir = QOL_STATIC_RAW_TEST_ASSETS_DIR;
#endif
#ifdef QOL_STATIC_RAW_TEST_JSON_DIR
#define HAVE_LEGACY_JSON 1
static const char* kJsonDir = QOL_STATIC_RAW_TEST_JSON_DIR;
#endif

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(condition) do { \
    if (condition) ++g_pass; \
    else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } \
} while (0)

namespace {

namespace raw = qol::features::core_data::static_raw;
namespace json = qol::features::core_data;

constexpr uint32_t kTileBytes = 4096;
// 与生成端一致的 m0 基线名（原版 v1.3.2 zh-Hans 文本 id 3513）。
constexpr const char* kExpectedMap0Name =
    "\xe9\xbb\x91\xe6\x9a\x97\xe9\xaa\x91\xe5\xa3\xab\xe5\x9b\xa2\xe8\x90\xa5\xe5\x9c\xb0";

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

bool read_file(const std::string& path, std::string* out) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return false;
    out->clear();
    char buffer[8192];
    size_t read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
        out->append(buffer, read);
    std::fclose(file);
    return true;
}

bool make_dir(const std::string& path) {
    std::string current;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            if (!current.empty() && ::mkdir(current.c_str(), 0755) != 0 &&
                errno != EEXIST)
                return false;
            if (i < path.size()) current.push_back('/');
        } else {
            current.push_back(path[i]);
        }
    }
    return true;
}

std::string make_root(const std::string& path) {
    if (!make_dir(path + "/tables") || !make_dir(path + "/text") ||
        !make_dir(path + "/maps")) {
        std::printf("FAIL make_root %s\n", path.c_str());
        ++g_fail;
    }
    return path;
}

// 测试根目录：mkdtemp 每次运行唯一，结束时只删除本次创建内容（不碰固定共享路径）。
std::string make_unique_base() {
    std::string tmpl = "/tmp/qol-static-raw-tests-XXXXXX";
    char* dir = ::mkdtemp(tmpl.data());
    if (dir == nullptr) {
        std::printf("FAIL mkdtemp: errno=%d\n", errno);
        ++g_fail;
        return "/tmp/qol-static-raw-tests-unavailable";
    }
    return std::string(dir);
}

// 递归删除：上一轮运行的残留文件会破坏「文件缺失/后补」类用例的前置状态。
void remove_tree(const std::string& path) {
    DIR* dir = ::opendir(path.c_str());
    if (dir != nullptr) {
        while (dirent* entry = ::readdir(dir)) {
            const std::string name = entry->d_name;
            if (name == "." || name == "..") continue;
            const std::string child = path + "/" + name;
            remove_tree(child);
        }
        ::closedir(dir);
    }
    if (::unlink(path.c_str()) != 0) ::rmdir(path.c_str());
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

// zh-Hans 合成：id 0..6 占位，id 7 = 黑暗骑士团营地，id 8 = 空串。
// 偏移是 blob 绝对位置（与原版 memorytext 及生成端解析一致），不是字符串区相对值。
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

// QMAP1 合成；tiles[0]/tiles[4095] 写哨兵；exits 按字节序 {x,y,tx,ty,tid} 拼接。
std::string make_qmap(uint8_t w, uint8_t h, uint16_t blocking,
                      const std::vector<std::array<uint8_t, 5>>& exits) {
    std::string qmap = "QMAP1";
    qmap.push_back(static_cast<char>(w));
    qmap.push_back(static_cast<char>(h));
    append_le16(&qmap, blocking);
    std::string matrix(static_cast<size_t>(kTileBytes), '\0');
    matrix[0] = '\xAB';
    matrix[kTileBytes - 1] = '\xCD';
    qmap += matrix;
    append_le16(&qmap, static_cast<uint16_t>(exits.size()));
    for (const auto& e : exits) qmap.append(reinterpret_cast<const char*>(e.data()), 5);
    return qmap;
}

bool b64_decode(const std::string& input, std::vector<uint8_t>* output) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (output == nullptr) return false;
    output->clear();
    uint32_t accumulator = 0;
    uint32_t bits = 0;
    for (const char ch : input) {
        if (ch == '=' || ch == '\n' || ch == '\r') continue;
        const char* found = std::strchr(kAlphabet, ch);
        if (found == nullptr) return false;
        accumulator = (accumulator << 6) | static_cast<uint32_t>(found - kAlphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            output->push_back(static_cast<uint8_t>((accumulator >> bits) & 0xff));
        }
    }
    return bits < 6;
}

void test_not_ready() {
    raw::set_root("");
    CHECK(!raw::ready());
    int32_t w = 0;
    int32_t h = 0;
    uint8_t tiles[kTileBytes] = {};
    uint32_t size = 999;
    qol::contracts::QolStaticMapExit exits[2] = {};
    uint32_t count = 999;
    std::string name;
    CHECK(!raw::map_info(3, &w, &h));
    CHECK(!raw::map_tiles(3, tiles, sizeof(tiles), &size));
    CHECK(!raw::map_exits(3, exits, 2, &count));
    CHECK(!raw::map_name(3, &name));
    CHECK(!raw::map_name(-1, &name));
    CHECK(!raw::map_name(3, nullptr));
    CHECK(!raw::map_exits(3, exits, 2, nullptr));
    CHECK(size == 999);  // 未找到时不写输出
    CHECK(count == 999);
}

void test_synthetic_root(const std::string& root) {
    raw::set_root(root);
    CHECK(raw::ready());

    int32_t w = 0;
    int32_t h = 0;
    CHECK(raw::map_info(3, &w, &h));
    CHECK(w == 35 && h == 25);
    CHECK(!raw::map_info(4, &w, &h));  // 缺失文件
    CHECK(!raw::map_info(-1, &w, &h));
    CHECK(!raw::map_info(5, &w, &h));  // magic 不符
    CHECK(!raw::map_info(6, &w, &h));  // 头部截断
    CHECK(!raw::map_info(7, &w, &h));  // 出口区截断
    CHECK(raw::map_info(3, nullptr, &h) && h == 25);
    CHECK(raw::map_info(3, &w, nullptr) && w == 35);

    uint8_t tiles[kTileBytes] = {};
    uint32_t size = 999;
    CHECK(raw::map_tiles(3, tiles, sizeof(tiles), &size));
    CHECK(size == kTileBytes);
    CHECK(tiles[0] == 0xAB && tiles[kTileBytes - 1] == 0xCD);
    CHECK(!raw::map_tiles(3, tiles, kTileBytes - 1, &size));  // 容量不足
    CHECK(!raw::map_tiles(3, nullptr, sizeof(tiles), &size));
    CHECK(!raw::map_tiles(3, tiles, sizeof(tiles), nullptr));
    CHECK(!raw::map_tiles(999, tiles, sizeof(tiles), &size));

    qol::contracts::QolStaticMapExit exits[2] = {};
    uint32_t count = 999;
    CHECK(raw::map_exits(3, exits, 2, &count));
    CHECK(count == 2);
    // QMAP1 字节序 {x,y,tx,ty,tid} -> 契约字段序 {x,y,target_map_id,target_x,target_y}。
    CHECK(exits[0].x == 1 && exits[0].y == 2 && exits[0].target_map_id == 5 &&
          exits[0].target_x == 3 && exits[0].target_y == 4);
    CHECK(exits[1].x == 10 && exits[1].y == 20 && exits[1].target_map_id == 50 &&
          exits[1].target_x == 30 && exits[1].target_y == 40);
    count = 999;
    CHECK(!raw::map_exits(3, exits, 1, &count));  // 命中但容量不足：仍写实际 count
    CHECK(count == 2);
    count = 999;
    CHECK(!raw::map_exits(9, exits, 2, &count));  // 未找到：不写 count
    CHECK(count == 999);
    // 2 条出口 + null out + 容量 0：失败且 count 已写（供调用方扩容重试）。
    count = 0;
    CHECK(!raw::map_exits(3, nullptr, 0, &count));
    CHECK(count == 2);

    std::string name;
    CHECK(raw::map_name(0, &name));
    CHECK(name == kExpectedMap0Name);
    CHECK(raw::map_name(1, &name));
    CHECK(name.empty());
    CHECK(!raw::map_name(2, &name));  // 超出 record_count
    CHECK(!raw::map_name(-2, &name));
}

void test_root_switch_clears_cache(const std::string& good, const std::string& bad) {
    raw::set_root(good);
    CHECK(raw::ready());
    int32_t w = 0;
    int32_t h = 0;
    CHECK(raw::map_info(3, &w, &h));
    std::string name;
    CHECK(raw::map_name(0, &name));

    // 坏 root：MAPINFOBASE 截断。切换后旧缓存必须不可见。
    raw::set_root(bad);
    CHECK(!raw::ready());
    CHECK(!raw::map_info(3, &w, &h));
    CHECK(!raw::map_name(0, &name));

    // 回到好 root：缓存重建后恢复。
    raw::set_root(good);
    CHECK(raw::ready());
    CHECK(raw::map_info(3, &w, &h) && w == 35 && h == 25);
    CHECK(raw::map_name(0, &name) && !name.empty());
}

// 截断 qmap 边界：exit_count 位于 9+4096，解析必须先保证该偏移可读且出口区完整。
void test_truncated_qmaps(const std::string& root) {
    raw::set_root(root);
    const std::string full = make_qmap(35, 25, 0, {{1, 2, 3, 4, 5}, {10, 20, 30, 40, 50}});
    CHECK(full.size() == 9 + 4096 + 2 + 10);
    struct Case {
        int32_t id;
        size_t size;
        const char* what;
    };
    // 11：header+exit_count 低 2 字节（< 9+4096+2，读 exit_count 前被拦）；
    // 4106：矩阵缺 1 字节；4108：exit_count 完整但出口区只 1 字节；
    // 4115/4116：出口区缺 2/1 字节。全部必须返回 false。
    const Case cases[] = {
        {8, 11, "header short"},
        {9, 4106, "matrix truncated"},
        {10, 4108, "exits truncated"},
        {11, 4115, "exits truncated by 2"},
        {12, 4116, "exits truncated by 1"},
    };
    for (const Case& c : cases) {
        CHECK(write_file(root + "/maps/m" + std::to_string(c.id) + ".qmap",
                         full.substr(0, c.size)));
    }
    int32_t w = 0;
    int32_t h = 0;
    for (const Case& c : cases) {
        CHECK(!raw::map_info(c.id, &w, &h));  // c.what
        uint8_t tiles[kTileBytes] = {};
        uint32_t size = 0;
        CHECK(!raw::map_tiles(c.id, tiles, sizeof(tiles), &size));
        uint32_t count = 0;
        CHECK(!raw::map_exits(c.id, nullptr, 0, &count));
        CHECK(count == 0);  // 解析失败不得写 count
    }
}

// 文件晚于 root 生成：blob 读取失败不永久缓存，补齐后同一 root 上可重试成功。
void test_late_files(const std::string& map_late, const std::string& blob_late) {
    // qmap 后补：blob 就绪、地图缺失 -> 补写 qmap 后直接可读。
    CHECK(write_file(map_late + "/tables/MAPINFOBASE.bin", make_mapinfo_blob()));
    CHECK(write_file(map_late + "/text/zh-Hans.bin", make_text_blob()));
    raw::set_root(map_late);
    int32_t w = 0;
    int32_t h = 0;
    CHECK(raw::ready());
    CHECK(!raw::map_info(3, &w, &h));
    CHECK(write_file(map_late + "/maps/m3.qmap",
                     make_qmap(35, 25, 0, {{1, 2, 3, 4, 5}, {10, 20, 30, 40, 50}})));
    CHECK(raw::map_info(3, &w, &h) && w == 35 && h == 25);

    // blob 后补：地图就绪、blob 缺失 -> 补写后 ready 与 map_name 恢复。
    CHECK(write_file(blob_late + "/maps/m3.qmap",
                     make_qmap(35, 25, 0, {{1, 2, 3, 4, 5}, {10, 20, 30, 40, 50}})));
    raw::set_root(blob_late);
    std::string name;
    CHECK(!raw::ready());
    CHECK(!raw::map_name(0, &name));
    CHECK(write_file(blob_late + "/tables/MAPINFOBASE.bin", make_mapinfo_blob()));
    CHECK(write_file(blob_late + "/text/zh-Hans.bin", make_text_blob()));
    CHECK(raw::ready());
    CHECK(raw::map_name(0, &name) && name == kExpectedMap0Name);
}

void test_malformed_blobs(const std::string& small_record, const std::string& thin_text) {
    // record_size < 2：装不下文本 id 的 u16。blob 本身可加载（>=6 字节），ready 仍为 true。
    raw::set_root(small_record);
    std::string name;
    CHECK(raw::ready());
    CHECK(!raw::map_name(0, &name));

    // 文本 blob 只有 header（=4 字节，>=4 通过加载门）：偏移表越界时 map_name 必须失败。
    raw::set_root(thin_text);
    CHECK(raw::ready());
    CHECK(!raw::map_name(0, &name));
}

void test_concurrent_access(const std::string& root) {
    raw::set_root(root);
    std::atomic<int> reads{0};
    std::thread reader([&] {
        for (int i = 0; i < 200; ++i) {
            int32_t w = 0;
            int32_t h = 0;
            std::string name;
            (void)raw::map_info(3, &w, &h);
            (void)raw::map_name(0, &name);
            (void)raw::ready();
            ++reads;
        }
    });
    std::thread switcher([&] {
        for (int i = 0; i < 100; ++i) {
            raw::set_root(root);
            raw::set_root("");
            raw::set_root(root);
        }
    });
    reader.join();
    switcher.join();
    CHECK(raw::ready());  // 结束态为好 root：缓存重建后可用
    int32_t w = 0;
    int32_t h = 0;
    CHECK(raw::map_info(3, &w, &h) && w == 35 && h == 25);
}

#ifdef HAVE_BASE_ASSETS
bool copy_asset(const char* relative, const std::string& root) {
    std::string bytes;
    if (!read_file(std::string(kAssetsDir) + "/" + relative, &bytes)) return false;
    return write_file(root + "/" + relative, bytes);
}
#endif

#ifdef HAVE_LEGACY_JSON
// 基线资产 m0 与旧 JSON 逐项对拍（验收口径：raw 结果与 tiles/exits/MAPINFOBASE JSON 一致）。
void test_base_assets_match_legacy_json(const std::string& root) {
    if (!copy_asset("maps/m0.qmap", root) ||
        !copy_asset("tables/MAPINFOBASE.bin", root) ||
        !copy_asset("text/zh-Hans.bin", root)) {
        std::printf("SKIP static_raw base assets unavailable\n");
        return;
    }
    raw::set_root(root);
    CHECK(raw::ready());

    std::string tiles_source;
    if (!read_file(std::string(kJsonDir) + "/maps/tiles.json", &tiles_source)) {
        std::printf("SKIP legacy tiles.json unavailable\n");
        return;
    }
    json::JsonValue tiles_root;
    CHECK(json::parse_json(tiles_source, &tiles_root));
    const json::JsonValue* entry = tiles_root.find("m0");
    CHECK(entry != nullptr && entry->type == json::JsonValue::Type::kObject);
    if (entry == nullptr || entry->type != json::JsonValue::Type::kObject) return;
    int32_t w = 0;
    int32_t h = 0;
    CHECK(raw::map_info(0, &w, &h));
    {
        const json::JsonValue* width_value = entry->find("width");
        const json::JsonValue* height_value = entry->find("height");
        CHECK(width_value != nullptr && height_value != nullptr);
        if (width_value != nullptr && height_value != nullptr) {
            const int64_t parsed_width =
                std::strtoll(width_value->text.c_str(), nullptr, 10);
            const int64_t parsed_height =
                std::strtoll(height_value->text.c_str(), nullptr, 10);
            CHECK(w == static_cast<int32_t>(parsed_width));
            CHECK(h == static_cast<int32_t>(parsed_height));
        }
    }
    std::vector<uint8_t> expected_tiles;
    CHECK(b64_decode(entry->opt_string("tiles"), &expected_tiles));
    CHECK(expected_tiles.size() == kTileBytes);
    uint8_t tiles[kTileBytes] = {};
    uint32_t size = 0;
    CHECK(raw::map_tiles(0, tiles, sizeof(tiles), &size));
    CHECK(size == kTileBytes);
    CHECK(std::memcmp(tiles, expected_tiles.data(), kTileBytes) == 0);

    std::string exits_source;
    if (read_file(std::string(kJsonDir) + "/maps/exits.json", &exits_source)) {
        json::JsonValue exits_root;
        CHECK(json::parse_json(exits_source, &exits_root));
        const json::JsonValue* exits_entry = exits_root.find("m0");
        CHECK(exits_entry != nullptr);
        const json::JsonValue* exits_value =
            exits_entry == nullptr ? nullptr : exits_entry->find("exits");
        CHECK(exits_value != nullptr && exits_value->type == json::JsonValue::Type::kArray);
        if (exits_value != nullptr && exits_value->type == json::JsonValue::Type::kArray) {
            std::vector<qol::contracts::QolStaticMapExit> got(
                exits_value->items.size());
            uint32_t count = 0;
            CHECK(raw::map_exits(0, got.data(), static_cast<uint32_t>(got.size()),
                                 &count));
            CHECK(count == exits_value->items.size());
            CHECK(got.size() == exits_value->items.size());
            const size_t compare_count =
                got.size() < exits_value->items.size() ? got.size()
                                                       : exits_value->items.size();
            for (size_t i = 0; i < compare_count; ++i) {
                const json::JsonValue& value = exits_value->items[i];
                const json::JsonValue* jx = value.find("x");
                const json::JsonValue* jy = value.find("y");
                const json::JsonValue* jtid = value.find("targetMapId");
                const json::JsonValue* jtx = value.find("targetX");
                const json::JsonValue* jty = value.find("targetY");
                CHECK(jx != nullptr && jy != nullptr && jtid != nullptr &&
                      jtx != nullptr && jty != nullptr);
                if (jx == nullptr || jy == nullptr || jtid == nullptr ||
                    jtx == nullptr || jty == nullptr) {
                    return;
                }
                CHECK(got[i].x == static_cast<int32_t>(std::strtoll(jx->text.c_str(), nullptr, 10)));
                CHECK(got[i].y == static_cast<int32_t>(std::strtoll(jy->text.c_str(), nullptr, 10)));
                CHECK(got[i].target_map_id == static_cast<int32_t>(std::strtoll(jtid->text.c_str(), nullptr, 10)));
                CHECK(got[i].target_x == static_cast<int32_t>(std::strtoll(jtx->text.c_str(), nullptr, 10)));
                CHECK(got[i].target_y == static_cast<int32_t>(std::strtoll(jty->text.c_str(), nullptr, 10)));
            }
        }
    }

    std::string mapinfo_source;
    if (read_file(std::string(kJsonDir) + "/tables/MAPINFOBASE.json", &mapinfo_source)) {
        json::JsonValue mapinfo_root;
        CHECK(json::parse_json(mapinfo_source, &mapinfo_root));
        const json::JsonValue* records = mapinfo_root.find("records");
        CHECK(records != nullptr && records->type == json::JsonValue::Type::kArray);
        if (records != nullptr && records->items.size() > 0) {
            std::string name;
            CHECK(raw::map_name(0, &name));
            CHECK(name == records->items[0].opt_string("text_0"));
            CHECK(name == kExpectedMap0Name);
        }
    }
    CHECK(raw::map_name(0, nullptr) == false);
    std::string name;
    CHECK(raw::map_name(415, &name));  // 最后一条记录可读
    CHECK(!raw::map_name(416, &name)); // 越界
}
#endif

}  // namespace

int main() {
    const std::string base = make_unique_base();
    const std::string good = make_root(base + "/good");
    CHECK(write_file(good + "/tables/MAPINFOBASE.bin", make_mapinfo_blob()));
    CHECK(write_file(good + "/text/zh-Hans.bin", make_text_blob()));
    CHECK(write_file(good + "/maps/m3.qmap",
                     make_qmap(35, 25, 0x0102, {{1, 2, 3, 4, 5}, {10, 20, 30, 40, 50}})));
    CHECK(write_file(good + "/maps/m5.qmap", std::string("QMAP2") + '\0' + '\0' + '\0' +
                                                std::string(kTileBytes, '\0')));
    CHECK(write_file(good + "/maps/m6.qmap", std::string("QMAP1\0\7", 7)));
    {
        std::string truncated = make_qmap(35, 25, 0, {{1, 2, 3, 4, 5}, {10, 20, 30, 40, 50}});
        truncated.resize(truncated.size() - 5);  // 少 1 条出口
        CHECK(write_file(good + "/maps/m7.qmap", truncated));
    }

    const std::string bad = make_root(base + "/bad");
    CHECK(write_file(bad + "/tables/MAPINFOBASE.bin", std::string("abc")));

    const std::string small_record = make_root(base + "/small_record");
    {
        std::string blob;
        append_le32(&blob, 1);
        append_le16(&blob, 1);  // record_size < 2
        blob.push_back('\x07');
        CHECK(write_file(small_record + "/tables/MAPINFOBASE.bin", blob));
        CHECK(write_file(small_record + "/text/zh-Hans.bin", make_text_blob()));
    }

    const std::string thin_text = make_root(base + "/thin_text");
    {
        std::string blob;
        append_le32(&blob, 2);  // 声明 2 条偏移，但无偏移表
        CHECK(write_file(thin_text + "/tables/MAPINFOBASE.bin", make_mapinfo_blob()));
        CHECK(write_file(thin_text + "/text/zh-Hans.bin", blob));
    }

    const std::string truncated = make_root(base + "/truncated");
    const std::string map_late = make_root(base + "/map_late");
    const std::string blob_late = make_root(base + "/blob_late");

    test_not_ready();
    test_synthetic_root(good);
    test_root_switch_clears_cache(good, bad);
    test_malformed_blobs(small_record, thin_text);
    test_truncated_qmaps(truncated);
    test_late_files(map_late, blob_late);
    test_concurrent_access(good);
#ifdef HAVE_BASE_ASSETS
#ifdef HAVE_LEGACY_JSON
    test_base_assets_match_legacy_json(make_root(base + "/base"));
#endif
#endif
    raw::set_root("");
    // 只清理本次 mkdtemp 创建的目录树；不触碰任何固定共享路径。
    remove_tree(base);

    std::printf("static_raw_tests: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
