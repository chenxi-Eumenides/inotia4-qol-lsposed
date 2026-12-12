#include "plugin.h"

#include <atomic>
#include <string_view>
#include <cstdint>

#include "contracts/game_ports/item_extras_port.h"
#include "contracts/game_ports/ports.h"

namespace qol::features::apply_stuff {
namespace {

constexpr const char* kPluginId = "apply_stuff";
constexpr const char* kPluginVersion = "0.1.0";
constexpr const char* kIsApplyResource = "hook:UIEquip_IsApplyStuff";
constexpr const char* kApplyResource = "hook:UIEquip_ApplyStuff";

using IsApplyFn = int (*)(void*, void*);
using ApplyFn = void (*)(void*, void*);

std::atomic<void*> g_backup_is_apply{nullptr};
std::atomic<void*> g_backup_apply{nullptr};
const contracts::QolItemExtrasPort* g_extras = nullptr;

int is_apply_wrapper(void* target, void* material) {
    int32_t allowed = 0;
    if (g_extras != nullptr && g_extras->read.variant_apply_can != nullptr &&
        contracts::succeeded(g_extras->read.variant_apply_can(target, material, &allowed))) {
        return allowed != 0 ? 1 : 0;
    }
    const auto backup = reinterpret_cast<IsApplyFn>(g_backup_is_apply.load(std::memory_order_acquire));
    return backup != nullptr ? backup(target, material) : 0;
}

void apply_wrapper(void* target, void* material) {
    int32_t ok = 0;
    if (g_extras != nullptr && g_extras->read.variant_apply_apply != nullptr &&
        contracts::succeeded(g_extras->read.variant_apply_apply(target, material, &ok))) {
        (void)ok;
        return;
    }
    const auto backup = reinterpret_cast<ApplyFn>(g_backup_apply.load(std::memory_order_acquire));
    if (backup != nullptr) backup(target, material);
}

const contracts::ResourceClaim kResources[] = {
    {
        kIsApplyResource,
        "F_UIEQUIP_IS_APPLY_STUFF_VMA",
        contracts::ResourceMechanism::kEntryHook,
        contracts::ResourcePolicy::kPrivate,
        contracts::ResourceRequirement::kRequired,
        contracts::ResourceFailure::kFailClosed,
        true,
        kPluginId,
        "原版 UIEquip_IsApplyStuff 的入口分流：变体物品先走 variant_apply，未命中回退 backup",
        nullptr,
        120,
        reinterpret_cast<void*>(&is_apply_wrapper),
    },
    {
        kApplyResource,
        "F_UIEQUIP_APPLY_STUFF_VMA",
        contracts::ResourceMechanism::kEntryHook,
        contracts::ResourcePolicy::kPrivate,
        contracts::ResourceRequirement::kRequired,
        contracts::ResourceFailure::kFailClosed,
        true,
        kPluginId,
        "原版 UIEquip_ApplyStuff 的入口分流：变体物品先走 variant_apply，未命中回退 backup",
        nullptr,
        120,
        reinterpret_cast<void*>(&apply_wrapper),
    },
};
static_assert(kResourceCount == sizeof(kResources) / sizeof(kResources[0]),
              "kResourceCount must match kResources");

const contracts::QolPortRequirement kPorts[] = {
    {contracts::QolPortId::QOL_PORT_ITEM_EXTRAS,
     {contracts::kQolPortItemExtrasVersion.major,
      contracts::kQolPortItemExtrasVersion.minor}},
};

int32_t plugin_install(contracts::PluginContext& ctx) {
    if (ctx.ports == nullptr || ctx.port_count != 1 || ctx.ports[0] == nullptr) return 1;
    const auto* extras = static_cast<const contracts::QolItemExtrasPort*>(ctx.ports[0]);
    if (extras->read.variant_apply_can == nullptr || extras->read.variant_apply_apply == nullptr) {
        return 1;
    }
    g_extras = extras;
    return 0;
}

void plugin_deactivate(contracts::PluginContext& ctx) {
    (void)ctx;
    g_backup_is_apply.store(nullptr, std::memory_order_release);
    g_backup_apply.store(nullptr, std::memory_order_release);
    g_extras = nullptr;
}

void plugin_on_enabled(contracts::PluginContext& ctx) { (void)ctx; }
void plugin_on_disabled(contracts::PluginContext& ctx) { (void)ctx; }

void plugin_fill_status(contracts::PluginStatusOut& out) {
    out.enabled = 1;
    out.error = nullptr;
}

int32_t on_resource_ready(contracts::PluginContext& ctx, const char* resource_id, void* backup) {
    (void)ctx;
    if (resource_id == nullptr) return 0;
    if (std::string_view(resource_id) == kIsApplyResource) {
        if (backup == nullptr) return 1;
        g_backup_is_apply.store(backup, std::memory_order_release);
        return 0;
    }
    if (std::string_view(resource_id) == kApplyResource) {
        if (backup == nullptr) return 1;
        g_backup_apply.store(backup, std::memory_order_release);
        return 0;
    }
    return 1;
}

constexpr contracts::FeatureDefinition kFeatures[] = {
    {"apply_stuff.enabled", 1, contracts::FeatureCategory::kHidden,
     contracts::FeatureType::kToggle, "变体物品使用", "C18Q 物品拖动应用桥",
     [](contracts::PluginContext&, uint8_t) -> QolResult { return contracts::ok(); }, nullptr},
};

const contracts::PluginDescriptor kDescriptor = {
    kPluginId,
    kPluginVersion,
    0, nullptr,
    0, nullptr,
    0, nullptr,
    kResourceCount, kResources,
    0, nullptr,
    &plugin_install,
    &plugin_deactivate,
    &plugin_on_enabled,
    &plugin_on_disabled,
    &plugin_fill_status,
    &on_resource_ready,
    kPorts, 1,
    nullptr, 0,
    kFeatures, 1,
};

}  // namespace

const contracts::PluginDescriptor& plugin_descriptor() { return kDescriptor; }

}  // namespace qol::features::apply_stuff
