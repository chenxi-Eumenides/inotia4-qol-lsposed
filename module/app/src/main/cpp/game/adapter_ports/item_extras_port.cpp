#include "game/adapter_ports/item_extras_port.h"

#include <cstring>

#include "contracts/game_ports/ports.h"
#include "game/access/attr_range_ui.h"
#include "game/access/game_access.h"
#include "game/symbols/module_locator.h"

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

// libi4lua2.so v1.52 的 C18Q 前缀入口。仅按只读函数序言校验版本；
// 其他版本或未加载时返回 Unsupported，调用方回退原版拖动逻辑。
namespace {
using PrefixApplyFn = int (*)(void*, int);
using PrefixOneFn = int (*)(void*);
using PrefixQueryFn = int (*)(void*, void*);
using RuneQueryFn = int (*)(void*, void*);

constexpr uintptr_t kPrefixApplyOffset = 0x6ebed8;
constexpr uintptr_t kPrefixCleanOffset = 0x6ec048;
constexpr uintptr_t kPrefixBreakOffset = 0x6ec114;
constexpr uintptr_t kPrefixQueryOffset = 0x6ebce4;
constexpr uintptr_t kRuneQueryOffset = 0x6f9430;
constexpr uint32_t kPrefixApplyFirstWord = 0x3f340071u;  // cmp w1,#0xd
constexpr uint32_t kPrefixQueryFirstWord = 0xb4000341u;  // cbz x1,...
constexpr uint32_t kRuneQueryFirstWord = 0xaa0003e8u;    // mov x8,x0

struct PrefixFns {
    PrefixApplyFn apply = nullptr;
    PrefixOneFn clean = nullptr;
    PrefixOneFn break_ = nullptr;
    PrefixQueryFn query = nullptr;
    RuneQueryFn rune = nullptr;
};

PrefixFns prefix_fns() {
    static std::mutex mutex;
    static PrefixFns cached{};
    static bool attempted = false;
    std::lock_guard<std::mutex> lock(mutex);
    if (attempted) return cached;
    qol::game::symbols::LoadedModule module{};
    // 不缓存否定结果：libi4lua2 可能尚未加载，下次调用重试。
    if (!qol::game::symbols::find_loaded_module("libi4lua2.so", &module)) return cached;
    attempted = true;
    const auto* apply_ptr = reinterpret_cast<const uint32_t*>(module.base + kPrefixApplyOffset);
    const auto* query_ptr = reinterpret_cast<const uint32_t*>(module.base + kPrefixQueryOffset);
    const auto* rune_ptr = reinterpret_cast<const uint32_t*>(module.base + kRuneQueryOffset);
    if (*apply_ptr != kPrefixApplyFirstWord || *query_ptr != kPrefixQueryFirstWord ||
        *rune_ptr != kRuneQueryFirstWord) {
        return cached;
    }
    cached.apply = reinterpret_cast<PrefixApplyFn>(module.base + kPrefixApplyOffset);
    cached.clean = reinterpret_cast<PrefixOneFn>(module.base + kPrefixCleanOffset);
    cached.break_ = reinterpret_cast<PrefixOneFn>(module.base + kPrefixBreakOffset);
    cached.query = reinterpret_cast<PrefixQueryFn>(module.base + kPrefixQueryOffset);
    cached.rune = reinterpret_cast<RuneQueryFn>(module.base + kRuneQueryOffset);
    return cached;
}

QolResult prefix_unavailable() {
    return contracts::error(kQolErrUnsupported, "variant prefix api unavailable", 31);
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
    *out_ok = fn_item_system_apply_durability(item) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_rune_query(void* item, int32_t* out_is_rune) {
    if (item == nullptr || out_is_rune == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid rune query args");
    }
    *out_is_rune = 0;
    const PrefixFns fns = prefix_fns();
    if (fns.rune == nullptr) return prefix_unavailable();
    uint8_t out[0x80]{};
    *out_is_rune = fns.rune(item, out) != 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_consume_item(void* item) {
    if (item == nullptr) return error_result(kQolErrInvalidArgument, "invalid consume args");
    if (fn_consume_item == nullptr) return error_result(kQolErrNotReady, "consume api unavailable");
    fn_consume_item(item);
    return contracts::ok();
}

const contracts::QolItemExtrasPort kPort{
    contracts::kQolPortItemExtrasVersion,
    {&read_ability_level, &read_prefix_query, &read_prefix_apply, &read_prefix_random,
     &read_prefix_clean, &read_prefix_break, &read_apply_durability, &read_consume_item,
     &read_rune_query},
};

}  // namespace

const contracts::QolItemExtrasPort& item_extras_port() { return kPort; }

}  // namespace qol::game
