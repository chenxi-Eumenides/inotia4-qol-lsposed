#include "plugin.h"

#include <cstdint>
#include <cstring>
#include <string>

#include "contracts/static_data.h"
#include "static_raw.h"

namespace qol::features::core_data {
namespace {

constexpr char kPluginId[] = "core.data";
constexpr char kPluginVersion[] = "0.1.0";

const contracts::QolHostSdk* g_sdk = nullptr;
contracts::QolStaticDataApi g_static_data_api{};

QolResult invalid_argument(const char* message) {
    return contracts::error(kQolErrInvalidArgument, message,
                            static_cast<uint32_t>(std::strlen(message)));
}

// raw root 是唯一数据源（Phase 2C 起删除 JSON catalog 兼容回退）：
// root 未激活（Kotlin 帧准备尚未完成 materialize/激活）归类 NotReady；
// 已激活但该地图缺失或解析失败归类 NotFound。static_raw::ready 只覆盖
// MAPINFOBASE/zh-Hans 两个 blob，单图文件按 id 懒加载，ready 后仍可能单图缺失。

QolResult static_map_name(int32_t map_id, char* out, uint32_t capacity, uint32_t* out_size) {
    if (out_size == nullptr) return invalid_argument("null output size");
    std::string name;
    if (!static_raw::map_name(map_id, &name)) {
        return static_raw::ready()
            ? contracts::error(kQolErrNotFound, "map not found", 13)
            : contracts::error(kQolErrNotReady, "static data not ready", 21);
    }
    if (name.size() > capacity || (!name.empty() && out == nullptr)) {
        // 容量不足或空 out（size 探测）：Blocked 可重试，写回所需 size 供调用方扩容重试。
        *out_size = static_cast<uint32_t>(name.size());
        return contracts::error(kQolErrBlocked, "static output buffer too small", 29);
    }
    *out_size = static_cast<uint32_t>(name.size());
    if (!name.empty()) std::memcpy(out, name.data(), name.size());
    return contracts::ok();
}

QolResult static_map_exits(int32_t map_id, contracts::QolStaticMapExit* out,
                           uint32_t capacity, uint32_t* out_count) {
    if (out_count == nullptr) return invalid_argument("null output count");
    // raw 命中但容量不足时必须透传实际出口数供调用方扩容重试，不得误报 NotFound。
    uint32_t raw_count = 0;
    if (static_raw::map_exits(map_id, out, capacity, &raw_count)) {
        *out_count = raw_count;
        return contracts::ok();
    }
    if (raw_count != 0) {
        *out_count = raw_count;
        return contracts::error(kQolErrBlocked, "static output buffer too small", 29);
    }
    return static_raw::ready()
        ? contracts::error(kQolErrNotFound, "map exits not found", 19)
        : contracts::error(kQolErrNotReady, "static exits unavailable", 24);
}

QolResult static_map_info(int32_t map_id, contracts::QolStaticMapInfo* out) {
    if (out == nullptr) return invalid_argument("null map info");
    int32_t width = 0;
    int32_t height = 0;
    if (!static_raw::map_info(map_id, &width, &height)) {
        return static_raw::ready()
            ? contracts::error(kQolErrNotFound, "map tiles not found", 19)
            : contracts::error(kQolErrNotReady, "static tiles unavailable", 25);
    }
    *out = {map_id, width, height};
    return contracts::ok();
}

QolResult static_map_tiles(int32_t map_id, uint8_t* out_tiles, uint32_t capacity,
                           uint32_t* out_size) {
    // tiles 契约固定 4096 字节（无 size 探测路径）：输出指针缺失一律 InvalidArgument。
    if (out_tiles == nullptr || out_size == nullptr)
        return invalid_argument("invalid map tiles output");
    if (capacity < contracts::kStaticMapTileSize) {
        // 容量不足：写回所需 size，调用方扩容后可重试（Blocked）。
        *out_size = contracts::kStaticMapTileSize;
        return contracts::error(kQolErrBlocked, "static output buffer too small", 29);
    }
    uint32_t raw_size = 0;
    if (!static_raw::map_tiles(map_id, out_tiles, capacity, &raw_size)) {
        return static_raw::ready()
            ? contracts::error(kQolErrNotFound, "map tiles not found", 19)
            : contracts::error(kQolErrNotReady, "static tiles unavailable", 25);
    }
    *out_size = raw_size;
    return contracts::ok();
}

contracts::CapabilityProvisionRef kProvides[] = {
    {contracts::kStaticDataCapabilityId, contracts::kStaticDataVersion, &g_static_data_api},
};

int plugin_install(contracts::PluginContext& context) {
    if (context.sdk == nullptr) return 1;
    g_static_data_api = {&static_map_name, &static_map_exits, &static_map_info, &static_map_tiles};
    g_sdk = context.sdk;
    return 0;
}

void plugin_deactivate(contracts::PluginContext& context) {
    (void)context;
    g_sdk = nullptr;
}

void plugin_fill_status(contracts::PluginStatusOut& out) {
    out.enabled = g_sdk != nullptr;
    out.error = nullptr;
}

// Feature callback does not replace the existing lifecycle or business controls.
constexpr contracts::FeatureDefinition kFeatures[] = {
    {"core.data.catalog", 1, contracts::FeatureCategory::kHidden,
     contracts::FeatureType::kToggle, "静态数据服务", "",
     [](contracts::PluginContext&, uint8_t) -> QolResult { return contracts::ok(); }, nullptr},
};

// 无 HTTP endpoints，也无 optional requires：HTTP 静态数据读端点由 Kotlin
// DataController 直读 raw 投影（Phase 2C 起），插件只提供 static.data capability。
const contracts::PluginDescriptor kDescriptor = {
    kPluginId, kPluginVersion,
    0, nullptr,
    0, nullptr,
    1, kProvides,
    0, nullptr,
    0, nullptr,
    &plugin_install, &plugin_deactivate, nullptr, nullptr, &plugin_fill_status, nullptr,
    nullptr, 0, nullptr, 0,
    kFeatures, 1,
    nullptr, 0,
    nullptr,
    nullptr, 0,
};

}  // namespace

const contracts::PluginDescriptor& plugin_descriptor() { return kDescriptor; }

}  // namespace qol::features::core_data
