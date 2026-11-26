#include "static_raw.h"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace qol::features::core_data::static_raw {
namespace {

constexpr char kQmapMagic[] = "QMAP1";
// QMAP1 头部 = magic 5 + u8 w + u8 h + u16 blocking = 9 字节（不含 exit_count）；
// exit_count 位于 9+4096，出口区自 9+4096+2 起。
constexpr size_t kQmapHeaderSize = 9;
constexpr size_t kQmapExitBytes = 5;
// QMAP1 上限：header + 4096 矩阵 + u16 exit_count * 5 ≈ 332KB；再大即视为损坏文件。
constexpr uint32_t kMaxQmapBytes =
    static_cast<uint32_t>(kQmapHeaderSize) + 2u + contracts::kStaticMapTileSize +
    65535u * static_cast<uint32_t>(kQmapExitBytes);
constexpr uint32_t kMaxTableBytes = 16 * 1024 * 1024;
constexpr uint32_t kMaxTextBytes = 8 * 1024 * 1024;

std::mutex g_mutex;
std::string g_root;
bool g_root_set = false;

struct MapEntry {
    int32_t width = 0;
    int32_t height = 0;
    uint8_t tiles[contracts::kStaticMapTileSize] = {};
    std::vector<contracts::QolStaticMapExit> exits;
};

// 懒加载缓存：qmap 按 id 切片解析；两个 blob 整体缓存（MAPINFOBASE 4.5KB、zh-Hans <1MB）。
// 只有成功加载才置 g_blobs_loaded；失败不缓存，后续调用重试（文件可能晚于 root 生成）。
std::unordered_map<int32_t, MapEntry> g_maps;
std::string g_mapinfo_blob;
std::string g_text_blob;
bool g_blobs_loaded = false;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 static_cast<uint16_t>(p[1]) << 8);
}

uint32_t le24(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 |
           static_cast<uint32_t>(p[2]) << 16;
}

uint32_t le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 |
           static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
}

bool read_file(const std::string& path, uint32_t max_bytes, std::string* out) {
    if (out == nullptr || path.empty()) return false;
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return false;
    bool ok = false;
    if (std::fseek(file, 0, SEEK_END) == 0) {
        const long size = std::ftell(file);
        if (size >= 0 && static_cast<unsigned long>(size) <= max_bytes &&
            std::fseek(file, 0, SEEK_SET) == 0) {
            out->resize(static_cast<size_t>(size));
            ok = size == 0 || std::fread(&(*out)[0], 1, out->size(), file) == out->size();
        }
    }
    std::fclose(file);
    if (!ok) out->clear();
    return ok;
}

std::string join_path(const std::string& relative) {
    std::string path = g_root;
    if (!path.empty() && path.back() != '/') path.push_back('/');
    path += relative;
    return path;
}

bool parse_qmap(const std::string& bytes, MapEntry* out) {
    // exit_count 位于 9+4096：先校验头部+矩阵完整，再解引用该偏移，短文件不得越界读。
    const size_t exit_count_offset =
        kQmapHeaderSize + contracts::kStaticMapTileSize;
    if (bytes.size() < exit_count_offset + 2) return false;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(bytes.data());
    if (std::memcmp(p, kQmapMagic, 5) != 0) return false;
    const uint16_t exit_count = le16(p + exit_count_offset);
    const size_t expected = exit_count_offset + 2 +
                            static_cast<size_t>(exit_count) * kQmapExitBytes;
    if (bytes.size() < expected) return false;
    out->width = p[5];
    out->height = p[6];
    std::memcpy(out->tiles, p + 9, contracts::kStaticMapTileSize);
    out->exits.resize(exit_count);
    for (size_t i = 0; i < exit_count; ++i) {
        // QMAP1 exit 字节序为 {x, y, target_x, target_y, target_map_id}；
        // 契约结构体字段序为 {x, y, target_map_id, target_x, target_y}。
        const uint8_t* e =
            p + exit_count_offset + 2 + i * kQmapExitBytes;
        out->exits[i] = {e[0], e[1], e[4], e[2], e[3]};
    }
    return true;
}

// 调用方必须持有 g_mutex；返回缓存条目指针，仅在本次锁区间内有效。
const MapEntry* find_map_locked(int32_t id) {
    if (!g_root_set) return nullptr;
    const auto found = g_maps.find(id);
    if (found != g_maps.end()) return &found->second;
    if (id < 0) return nullptr;
    std::string bytes;
    if (!read_file(join_path("maps/m" + std::to_string(id) + ".qmap"),
                   kMaxQmapBytes, &bytes))
        return nullptr;
    MapEntry entry;
    if (!parse_qmap(bytes, &entry)) return nullptr;
    return &g_maps.emplace(id, std::move(entry)).first->second;
}

bool ensure_blobs_locked() {
    if (g_blobs_loaded) return true;
    if (!g_root_set) return false;
    if (!read_file(join_path("tables/MAPINFOBASE.bin"), kMaxTableBytes, &g_mapinfo_blob) ||
        g_mapinfo_blob.size() < 6 ||
        !read_file(join_path("text/zh-Hans.bin"), kMaxTextBytes, &g_text_blob) ||
        g_text_blob.size() < 4) {
        // 失败不置 g_blobs_loaded：root 可能先设置、文件后生成（materialize 写入顺序），
        // 每次调用重试直到成功；root 切换仍走 set_root 清缓存。
        g_mapinfo_blob.clear();
        g_text_blob.clear();
        return false;
    }
    g_blobs_loaded = true;
    return true;
}

}  // namespace

void set_root(std::string path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_root = std::move(path);
    g_root_set = !g_root.empty();
    g_maps.clear();
    g_mapinfo_blob.clear();
    g_text_blob.clear();
    g_blobs_loaded = false;
}

bool ready() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return ensure_blobs_locked();
}

bool map_info(int32_t id, int32_t* w, int32_t* h) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const MapEntry* entry = find_map_locked(id);
    if (entry == nullptr) return false;
    if (w != nullptr) *w = entry->width;
    if (h != nullptr) *h = entry->height;
    return true;
}

bool map_tiles(int32_t id, uint8_t* out, uint32_t capacity, uint32_t* size) {
    // 契约固定 4096 字节：容量不足/空 out 由 plugin 层归类 Blocked 并写回所需 size，
    // 本层只保证不越界写。
    if (out == nullptr || size == nullptr || capacity < contracts::kStaticMapTileSize)
        return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    const MapEntry* entry = find_map_locked(id);
    if (entry == nullptr) return false;
    std::memcpy(out, entry->tiles, contracts::kStaticMapTileSize);
    *size = contracts::kStaticMapTileSize;
    return true;
}

bool map_exits(int32_t id, contracts::QolStaticMapExit* out, uint32_t capacity,
               uint32_t* count) {
    if (count == nullptr) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    const MapEntry* entry = find_map_locked(id);
    if (entry == nullptr) return false;
    *count = static_cast<uint32_t>(entry->exits.size());
    if (entry->exits.size() > capacity) return false;
    if (!entry->exits.empty() && out == nullptr) return false;
    for (size_t i = 0; i < entry->exits.size(); ++i) out[i] = entry->exits[i];
    return true;
}

bool map_name(int32_t id, std::string* out) {
    if (out == nullptr || id < 0) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!ensure_blobs_locked()) return false;
    // MAPINFOBASE：u32 count + u16 record_size + body；文本 id 在记录 offset 0 的 u16。
    const uint8_t* table = reinterpret_cast<const uint8_t*>(g_mapinfo_blob.data());
    const uint32_t record_count = le32(table);
    const uint16_t record_size = le16(table + 4);
    if (record_size < 2 || static_cast<uint32_t>(id) >= record_count) return false;
    const size_t body_offset = 6;
    if (g_mapinfo_blob.size() < body_offset + static_cast<size_t>(record_count) * record_size)
        return false;
    const uint8_t* record =
        table + body_offset + static_cast<size_t>(id) * record_size;
    const uint32_t text_id = le16(record);
    // zh-Hans：u32 count + count*3 偏移表(u24 LE) + UTF-8 NUL 结尾字符串区。
    const uint8_t* text = reinterpret_cast<const uint8_t*>(g_text_blob.data());
    const uint32_t text_count = le32(text);
    if (text_id >= text_count) return false;
    const size_t offsets_end = 4 + static_cast<size_t>(text_count) * 3;
    if (g_text_blob.size() < offsets_end) return false;
    const uint32_t offset = le24(text + 4 + static_cast<size_t>(text_id) * 3);
    if (offset >= g_text_blob.size()) return false;
    // 无 NUL 时取到 blob 末尾（与生成端 parse_memorytext_blob 解析一致）。
    size_t end = g_text_blob.find('\0', offset);
    if (end == std::string::npos) end = g_text_blob.size();
    *out = g_text_blob.substr(offset, end - offset);
    return true;
}

}  // namespace qol::features::core_data::static_raw
