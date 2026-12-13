#include "game/adapter_ports/item_extras_port.h"

#include <cstring>

#include "contracts/game_ports/ports.h"
#include "game/access/attr_range_ui.h"
#include "game/access/game_access.h"
#include "game/symbols/module_symbol_registry.h"
#include "game/variants/variant_apply.h"

#include <mutex>

namespace qol::game {
namespace {

using QolResult = ::QolResult;

QolResult error_result(int32_t code, const char* message) {
    return contracts::error(code, message, static_cast<uint32_t>(std::strlen(message)));
}

QolResult read_ability_level(const void* item, int32_t* out) {
    if (item == nullptr || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    const int value = attr_ability_level(item);
    if (value < 0) return error_result(kQolErrNotReady, "not ready");
    *out = value;
    return contracts::ok();
}

// libi4lua2.so 的 C18Q 前缀入口。按具名动态符号解析，不写版本偏移；
// 库未加载/符号缺失时返回 Unsupported，调用方回退原生。
namespace {
using PrefixApplyFn = int (*)(void*, int);
using PrefixOneFn = int (*)(void*);
using PrefixQueryFn = int (*)(void*, void*);

struct PrefixFns {
    PrefixApplyFn apply = nullptr;
    PrefixOneFn clean = nullptr;
    PrefixOneFn break_ = nullptr;
    PrefixQueryFn query = nullptr;
};

PrefixFns prefix_fns() {
    static std::mutex mutex;
    static PrefixFns cached{};
    static bool attempted = false;
    std::lock_guard<std::mutex> lock(mutex);
    if (attempted) return cached;

    const uintptr_t apply = qol::game::symbols::module_function(
        "libi4lua2.so", "i4mod_prefix_apply");
    const uintptr_t clean = qol::game::symbols::module_function(
        "libi4lua2.so", "i4mod_prefix_clean");
    const uintptr_t break_ = qol::game::symbols::module_function(
        "libi4lua2.so", "i4mod_prefix_break");
    const uintptr_t query = qol::game::symbols::module_function(
        "libi4lua2.so", "i4mod_prefix_query");
    // 任一符号缺失都不启用；未加载时不缓存否定结果，下次调用重试。
    if (apply == 0 || clean == 0 || break_ == 0 || query == 0) return cached;

    cached.apply = reinterpret_cast<PrefixApplyFn>(apply);
    cached.clean = reinterpret_cast<PrefixOneFn>(clean);
    cached.break_ = reinterpret_cast<PrefixOneFn>(break_);
    cached.query = reinterpret_cast<PrefixQueryFn>(query);
    attempted = true;
    return cached;
}

QolResult prefix_unavailable() {
    return contracts::error(kQolErrUnsupported, "variant prefix api unavailable", 31);
}

using GemDragFn = int (*)(void*, void*);
using GemRemoveApplyFn = int (*)(void*, void*);
using GemMatchFn = int (*)(int, int);
using GemIdFn = int (*)(void*);
using GemUidFn = uint64_t (*)(void*);
using GemStrengthenFn = int (*)(uint64_t, int, int, int (*)(void*), void*);
using GemEnsureFn = int (*)(void*);

struct GemFns {
    GemDragFn remove_preflight = nullptr;
    GemMatchFn drag_match = nullptr;
    GemDragFn drag_apply = nullptr;
    GemRemoveApplyFn remove_apply = nullptr;
    GemIdFn item_id = nullptr;
    GemUidFn item_uid = nullptr;
    GemStrengthenFn strengthen_apply = nullptr;
    GemEnsureFn ensure = nullptr;
};

GemFns gem_fns() {
    static std::mutex mutex;
    static GemFns cached{};
    static bool attempted = false;
    std::lock_guard<std::mutex> lock(mutex);
    if (attempted) return cached;
    const uintptr_t remove_preflight = qol::game::symbols::module_function(
        "libi4ext.so", "i4x_gemremove_preflight");
    const uintptr_t drag_match = qol::game::symbols::module_function(
        "libi4ext.so", "i4gem_drag_match");
    const uintptr_t drag_apply = qol::game::symbols::module_function(
        "libi4ext.so", "i4x_gem_drag_apply");
    const uintptr_t remove_apply = qol::game::symbols::module_function(
        "libi4ext.so", "i4x_gemremove_apply");
    const uintptr_t item_id = qol::game::symbols::module_function(
        "libi4ext.so", "i4gem_item_id");
    const uintptr_t item_uid = qol::game::symbols::module_function(
        "libi4ext.so", "i4gem_item_uid");
    const uintptr_t strengthen_apply = qol::game::symbols::module_function(
        "libi4ext.so", "i4gem_strengthen_apply");
    const uintptr_t ensure = qol::game::symbols::module_function(
        "libi4ext.so", "i4gem_ensure");
    if (remove_preflight == 0 || drag_match == 0 || drag_apply == 0 || remove_apply == 0 ||
        item_id == 0 ||
        item_uid == 0 || strengthen_apply == 0 || ensure == 0) {
        return cached;
    }
    cached.remove_preflight = reinterpret_cast<GemDragFn>(remove_preflight);
    cached.drag_match = reinterpret_cast<GemMatchFn>(drag_match);
    cached.drag_apply = reinterpret_cast<GemDragFn>(drag_apply);
    cached.remove_apply = reinterpret_cast<GemRemoveApplyFn>(remove_apply);
    cached.item_id = reinterpret_cast<GemIdFn>(item_id);
    cached.item_uid = reinterpret_cast<GemUidFn>(item_uid);
    cached.strengthen_apply = reinterpret_cast<GemStrengthenFn>(strengthen_apply);
    cached.ensure = reinterpret_cast<GemEnsureFn>(ensure);
    attempted = true;
    return cached;
}

QolResult gem_unavailable() {
    return contracts::error(kQolErrUnsupported, "variant gem api unavailable", 29);
}
}  // namespace

QolResult read_prefix_apply(void* item, int32_t prefix_id, int32_t* out_ok) {
    if (item == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid prefix apply args");
    }
    *out_ok = 0;
    const PrefixFns fns = prefix_fns();
    if (fns.apply == nullptr) return prefix_unavailable();
    *out_ok = fns.apply(item, prefix_id) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_prefix_query(void* item, int32_t* out_prefix_id, int32_t* out_level) {
    if (item == nullptr || out_prefix_id == nullptr || out_level == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid prefix query args");
    }
    *out_prefix_id = 0;
    *out_level = 0;
    const PrefixFns fns = prefix_fns();
    if (fns.query == nullptr) return prefix_unavailable();
    uint8_t out[0x40]{};
    if (fns.query(item, out) == 0) {
        return error_result(kQolErrNotFound, "item not prefixable");
    }
    *out_prefix_id = static_cast<int32_t>(*reinterpret_cast<const uint16_t*>(out + 8));
    *out_level = static_cast<int32_t>(*reinterpret_cast<const uint16_t*>(out + 10));
    return contracts::ok();
}

QolResult read_prefix_random(void* item, int32_t* out_ok) {
    if (item == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid prefix random args");
    }
    *out_ok = 0;
    const PrefixFns fns = prefix_fns();
    if (fns.apply == nullptr) return prefix_unavailable();
    const int prefix_id = fn_math_get_random != nullptr ? fn_math_get_random(0, 12) : 0;
    *out_ok = fns.apply(item, prefix_id) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_prefix_clean(void* item, int32_t* out_ok) {
    if (item == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid prefix clean args");
    }
    *out_ok = 0;
    const PrefixFns fns = prefix_fns();
    if (fns.clean == nullptr) return prefix_unavailable();
    *out_ok = fns.clean(item) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_prefix_break(void* item, int32_t* out_ok) {
    if (item == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid prefix break args");
    }
    *out_ok = 0;
    const PrefixFns fns = prefix_fns();
    if (fns.break_ == nullptr) return prefix_unavailable();
    *out_ok = fns.break_(item) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_apply_durability(void* item, int32_t* out_ok) {
    if (item == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid durability args");
    }
    *out_ok = 0;
    if (fn_item_system_apply_durability == nullptr) {
        return error_result(kQolErrNotReady, "durability api unavailable");
    }
    // ITEMSYSTEM_ApplyDurability 的返回值不是成功布尔（原版 CreateItem 也忽略它）；
    // 调用完成即视为保养动作已执行，由消耗策略决定是否扣材料。
    (void)fn_item_system_apply_durability(item);
    *out_ok = 1;
    return contracts::ok();
}

QolResult read_consume_item(void* item) {
    if (item == nullptr) return error_result(kQolErrInvalidArgument, "invalid consume args");
    if (fn_consume_item == nullptr) return error_result(kQolErrNotReady, "consume api unavailable");
    fn_consume_item(item);
    return contracts::ok();
}

QolResult read_gem_remove_preflight(void* target, void* material, int32_t* out_allowed) {
    if (target == nullptr || material == nullptr || out_allowed == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid gem remove args");
    }
    *out_allowed = 0;
    const GemFns fns = gem_fns();
    if (fns.remove_preflight == nullptr) return gem_unavailable();
    *out_allowed = fns.remove_preflight(target, material) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_gem_drag_match(int32_t target_id, int32_t material_id, int32_t* out_match) {
    if (out_match == nullptr) return error_result(kQolErrInvalidArgument, "invalid gem match args");
    *out_match = 0;
    const GemFns fns = gem_fns();
    if (fns.drag_match == nullptr) return gem_unavailable();
    *out_match = fns.drag_match(target_id, material_id);
    return contracts::ok();
}

QolResult read_gem_drag_apply(void* target, void* material, int32_t* out_ok) {
    if (target == nullptr || material == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid gem apply args");
    }
    *out_ok = 0;
    const GemFns fns = gem_fns();
    if (fns.drag_apply == nullptr) return gem_unavailable();
    *out_ok = fns.drag_apply(target, material) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_gem_remove_apply(void* target, void* material, int32_t* out_ok) {
    if (target == nullptr || material == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid gem remove apply args");
    }
    *out_ok = 0;
    const GemFns fns = gem_fns();
    if (fns.remove_apply == nullptr) return gem_unavailable();
    *out_ok = fns.remove_apply(target, material) != 0 ? 1 : 0;
    return contracts::ok();
}

int strengthen_publish_noop(void*) { return 1; }

QolResult read_gem_strengthen_apply(void* target, void* material, int32_t* out_outcome) {
    if (target == nullptr || material == nullptr || out_outcome == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid gem strengthen args");
    }
    *out_outcome = -1;
    const GemFns fns = gem_fns();
    if (fns.item_id == nullptr || fns.item_uid == nullptr || fns.drag_match == nullptr ||
        fns.strengthen_apply == nullptr || fns.ensure == nullptr) {
        return gem_unavailable();
    }
    // 原版宝石可能还没有 libi4ext sidecar；先 ensure 再强化。
    if (fns.ensure(target) == 0) return contracts::ok();
    const int target_id = fns.item_id(target);
    const int material_id = fns.item_id(material);
    const int tier = fns.drag_match(target_id, material_id);
    if (tier <= 0) return contracts::ok();
    const uint64_t uid = fns.item_uid(target);
    if (uid == 0) return contracts::ok();
    *out_outcome = fns.strengthen_apply(uid, tier, 0, &strengthen_publish_noop, material);
    return contracts::ok();
}

QolResult read_variant_apply_can(const void* target, const void* material, int32_t* out_allowed) {
    if (target == nullptr || material == nullptr || out_allowed == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid variant apply args");
    }
    int32_t allowed = 0;
    if (!qol::game::variant_apply_can_apply(target, material, &allowed)) {
        return error_result(kQolErrNotFound, "variant apply not handled");
    }
    *out_allowed = allowed;
    return contracts::ok();
}

QolResult read_variant_apply_apply(void* target, void* material, int32_t* out_ok) {
    if (target == nullptr || material == nullptr || out_ok == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid variant apply args");
    }
    int32_t ok = 0;
    if (!qol::game::variant_apply_apply(target, material, &ok)) {
        return error_result(kQolErrNotFound, "variant apply not handled");
    }
    *out_ok = ok;
    return contracts::ok();
}

const contracts::QolItemExtrasPort kPort{
    contracts::kQolPortItemExtrasVersion,
    {&read_ability_level, &read_prefix_query, &read_prefix_apply, &read_prefix_random,
     &read_prefix_clean, &read_prefix_break, &read_apply_durability, &read_consume_item,
     &read_gem_remove_preflight, &read_gem_drag_match, &read_gem_drag_apply,
     &read_gem_remove_apply, &read_gem_strengthen_apply, &read_variant_apply_can,
     &read_variant_apply_apply},
};

}  // namespace

const contracts::QolItemExtrasPort& item_extras_port() { return kPort; }

}  // namespace qol::game
