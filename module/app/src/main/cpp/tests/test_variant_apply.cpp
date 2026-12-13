#include <cassert>
#include <cstdint>
#include <cstring>

#include "contracts/game_ports/item_extras_port.h"
#include "contracts/game_ports/ports.h"
#include "contracts/result.h"
#include "game/adapter_ports/item_extras_port.h"
#include "game/variants/game_variant.h"
#include "game/variants/variant_apply.h"

namespace qol::game {
namespace {

int32_t g_category = 0;
bool g_target_equip = false;
bool g_prefix_query_ok = true;
int32_t g_prefix_id = 0;
bool g_apply_ok = true;
int32_t g_last_prefix_arg = -1;
int32_t g_consumed = 0;
int32_t g_durability_calls = 0;
int32_t g_gem_remove_calls = 0;
int32_t g_gem_apply_calls = 0;
int32_t g_gem_remove_apply_calls = 0;
int32_t g_gem_strengthen_calls = 0;
int32_t g_gem_outcome = 1;
int32_t g_gem_match = 0;
int32_t g_gem_preflight = 0;
int32_t g_clean_calls = 0;
int32_t g_break_calls = 0;
int32_t g_random_calls = 0;
GameSeries g_series = GameSeries::kC18Q;

QolResult fake_prefix_query(void*, int32_t* out_prefix, int32_t* out_level) {
    if (!g_prefix_query_ok) return contracts::error(kQolErrNotFound, "not prefixable", 14);
    *out_prefix = g_prefix_id;
    *out_level = 0;
    return contracts::ok();
}
QolResult fake_prefix_apply(void*, int32_t prefix_id, int32_t* out_ok) {
    g_last_prefix_arg = prefix_id;
    *out_ok = g_apply_ok ? 1 : 0;
    return contracts::ok();
}
QolResult fake_prefix_random(void*, int32_t* out_ok) {
    ++g_random_calls;
    *out_ok = g_apply_ok ? 1 : 0;
    return contracts::ok();
}
QolResult fake_prefix_clean(void*, int32_t* out_ok) {
    ++g_clean_calls;
    *out_ok = g_apply_ok ? 1 : 0;
    return contracts::ok();
}
QolResult fake_prefix_break(void*, int32_t* out_ok) {
    ++g_break_calls;
    *out_ok = g_apply_ok ? 1 : 0;
    return contracts::ok();
}
QolResult fake_apply_durability(void*, int32_t* out_ok) {
    ++g_durability_calls;
    *out_ok = g_apply_ok ? 1 : 0;
    return contracts::ok();
}
QolResult fake_consume(void*) {
    ++g_consumed;
    return contracts::ok();
}
QolResult fake_gem_remove_preflight(void*, void*, int32_t* out) {
    ++g_gem_remove_calls;
    *out = g_gem_preflight;
    return contracts::ok();
}
QolResult fake_gem_drag_match(int32_t, int32_t, int32_t* out) {
    *out = g_gem_match;
    return contracts::ok();
}
QolResult fake_gem_drag_apply(void*, void*, int32_t* out) {
    ++g_gem_apply_calls;
    *out = g_apply_ok ? 1 : 0;
    return contracts::ok();
}
QolResult fake_gem_remove_apply(void*, void*, int32_t* out) {
    ++g_gem_remove_apply_calls;
    *out = g_apply_ok ? 1 : 0;
    return contracts::ok();
}
QolResult fake_gem_strengthen_apply(void*, void*, int32_t* out) {
    ++g_gem_strengthen_calls;
    *out = g_gem_outcome;
    return contracts::ok();
}
const contracts::QolItemExtrasPort kFakePort{
    contracts::kQolPortItemExtrasVersion,
    {nullptr, &fake_prefix_query, &fake_prefix_apply, &fake_prefix_random,
     &fake_prefix_clean, &fake_prefix_break, &fake_apply_durability, &fake_consume,
     &fake_gem_remove_preflight, &fake_gem_drag_match, &fake_gem_drag_apply,
     &fake_gem_remove_apply, &fake_gem_strengthen_apply},
};

void reset() {
    g_category = 0;
    g_target_equip = false;
    g_prefix_query_ok = true;
    g_prefix_id = 0;
    g_apply_ok = true;
    g_last_prefix_arg = -1;
    g_consumed = 0;
    g_durability_calls = 0;
    g_gem_remove_calls = 0;
    g_gem_apply_calls = 0;
    g_gem_remove_apply_calls = 0;
    g_gem_strengthen_calls = 0;
    g_gem_outcome = 1;
    g_gem_match = 0;
    g_gem_preflight = 0;
    g_clean_calls = 0;
    g_break_calls = 0;
    g_random_calls = 0;
    g_series = GameSeries::kC18Q;
}

}  // namespace

const contracts::QolItemExtrasPort& item_extras_port() { return kFakePort; }

int attr_item_category(const void*) { return g_category; }
bool item_is_real_equip(const void*) { return g_target_equip; }

GameSeries test_series() { return g_series; }

}  // namespace qol::game

namespace qol {
bool game_variant_init() { return true; }
const GameVariant& game_variant() {
    static GameVariant variant{};
    variant.series = game::test_series();
    variant.known = true;
    return variant;
}
}  // namespace qol

int main() {
    using namespace qol::game;
    void* target = reinterpret_cast<void*>(0x1000);
    void* material = reinterpret_cast<void*>(0x2000);
    int32_t out = -1;

    reset();
    g_category = 1022;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    int32_t ok = 0;
    assert(variant_apply_apply(target, material, &ok));
    assert(ok == 1);
    assert(g_last_prefix_arg == 1);
    assert(g_consumed == 1);

    reset();
    g_category = 1024;
    g_prefix_id = 5;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 0);

    reset();
    g_category = 1102;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 0);
    g_prefix_id = 3;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    assert(variant_apply_apply(target, material, &ok));
    assert(ok == 1);
    assert(g_clean_calls == 1);
    assert(g_consumed == 1);

    reset();
    g_category = 1103;
    g_prefix_id = 3;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    assert(variant_apply_apply(target, material, &ok));
    assert(g_break_calls == 1);

    reset();
    g_category = 1098;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    assert(variant_apply_apply(target, material, &ok));
    assert(g_random_calls == 1);

    reset();
    g_category = 1040;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 0);
    assert(!variant_apply_apply(target, material, &ok));

    reset();
    g_category = 1021;  // 宝石拆卸器：预判 + 变体应用，不自行消耗。
    g_gem_preflight = 1;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    assert(variant_apply_apply(target, material, &ok));
    assert(ok == 1);
    assert(g_gem_remove_calls == 1);
    assert(g_gem_remove_apply_calls == 1);
    assert(g_consumed == 0);

    reset();
    g_category = 1096;  // 宝石强化卷：目标宝石匹配由变体判定。
    g_gem_match = 1;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    assert(variant_apply_apply(target, material, &ok));
    assert(ok == 1);
    assert(g_gem_strengthen_calls == 1);
    assert(g_consumed == 1);

    reset();
    g_category = 1096;
    g_gem_match = 0;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 0);

    reset();
    g_category = 1096;
    g_gem_match = 1;
    g_gem_outcome = -1;  // 变体拒绝：不消耗卷轴。
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    assert(variant_apply_apply(target, material, &ok));
    assert(ok == 0);
    assert(g_consumed == 0);

    reset();
    g_category = 28;  // 原生宝石：不能被符文拦截，必须回退原生。
    assert(!variant_apply_can_apply(target, material, &out));

    reset();
    g_category = 1035;
    assert(!variant_apply_can_apply(target, material, &out));
    assert(!variant_apply_apply(target, material, &ok));

    reset();
    g_category = 1018;
    g_target_equip = true;
    assert(variant_apply_can_apply(target, material, &out));
    assert(out == 1);
    assert(variant_apply_apply(target, material, &ok));
    assert(ok == 1);
    assert(g_durability_calls == 1);
    assert(g_consumed == 1);

    reset();
    g_category = 1022;
    g_series = qol::GameSeries::kOriginal;
    assert(!variant_apply_can_apply(target, material, &out));

    reset();
    g_category = 1022;
    g_prefix_query_ok = false;
    assert(!variant_apply_can_apply(target, material, &out));

    reset();
    g_category = 1022;
    g_apply_ok = false;
    assert(variant_apply_apply(target, material, &ok));
    assert(ok == 0);
    assert(g_consumed == 0);

    return 0;
}
