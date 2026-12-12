#include "game/variants/variant_apply.h"

#include <cstddef>

#include "contracts/result.h"
#include "game/access/attr_range_ui.h"
#include "game/access/item_class.h"
#include "game/adapter_ports/item_extras_port.h"
#include "game/variants/game_variant.h"
#include "game/access/qol_log_seam.h"

namespace qol::game {
namespace {

enum class Action : uint8_t {
    kPrefixApply = 0,
    kPrefixRandom,
    kPrefixClean,
    kPrefixBreak,
    kMaintenance,
};

struct Route {
    uint16_t id;
    Action action;
    int32_t arg;  // prefix_id；maintenance 时为 0/1/2
};

// C18Q 的变体入口映射。这里只回答“哪个物品调用哪个 i4mod_* 原语”，
// 不回答“前缀能否应用/符文如何绑定”；后者由变体函数自己的返回值决定。
// 前缀书的 prefix_id 为 1..13（0 在变体内部表示随机，仅 1098 使用）。
// 未列出的新物品（1035、1021、1096/1097、1104、符文）不经过本层。
constexpr Route kC18QRoutes[] = {
    {1018, Action::kMaintenance, 0},
    {1019, Action::kMaintenance, 1},
    {1020, Action::kMaintenance, 2},
    {1022, Action::kPrefixApply, 1},
    {1023, Action::kPrefixApply, 2},
    {1024, Action::kPrefixApply, 3},
    {1025, Action::kPrefixApply, 4},
    {1026, Action::kPrefixApply, 5},
    {1027, Action::kPrefixApply, 6},
    {1028, Action::kPrefixApply, 7},
    {1029, Action::kPrefixApply, 8},
    {1030, Action::kPrefixApply, 9},
    {1031, Action::kPrefixApply, 10},
    {1032, Action::kPrefixApply, 11},
    {1033, Action::kPrefixApply, 12},
    {1034, Action::kPrefixApply, 13},
    {1098, Action::kPrefixRandom, -1},
    {1102, Action::kPrefixClean, 0},
    {1103, Action::kPrefixBreak, 0},
};

const Route* find_route(int category) {
    if (category < 0 || category > 0xFFFF) return nullptr;
    // 表按 id 升序排列。
    size_t lo = 0;
    size_t hi = sizeof(kC18QRoutes) / sizeof(kC18QRoutes[0]);
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (kC18QRoutes[mid].id < category) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < sizeof(kC18QRoutes) / sizeof(kC18QRoutes[0]) &&
        kC18QRoutes[lo].id == category) {
        return &kC18QRoutes[lo];
    }
    return nullptr;
}

bool c18q_ready() {
    const GameVariant& variant = game_variant();
    return variant.known && variant.series == GameSeries::kC18Q;
}

// 符文判定由变体函数给出；命中后本层返回“不可 apply”，让拖动退回移动/交换，
// 避免原版 10-bit fallback 把 1040-1049/1052-1056 误当成强化卷/基础宝石。
bool material_is_variant_rune(const void* material, bool* out_known) {
    if (out_known != nullptr) *out_known = false;
    int32_t is_rune = 0;
    const QolResult result = item_extras_port().read.rune_query(
        const_cast<void*>(material), &is_rune);
    if (!contracts::succeeded(result)) return false;
    if (out_known != nullptr) *out_known = true;
    return is_rune != 0;
}

}  // namespace

bool variant_apply_can_apply(const void* target, const void* material, int32_t* out_allowed) {
    if (target == nullptr || material == nullptr || out_allowed == nullptr) return false;
    if (!c18q_ready()) return false;

    bool rune_known = false;
    if (material_is_variant_rune(material, &rune_known)) {
        *out_allowed = 0;
        return true;
    }
    if (!rune_known) return false;  // 变体符文接口不可用，回退原生。

    const int category = attr_item_category(material);
    const Route* route = find_route(category);
    if (route == nullptr) return false;

    if (route->action == Action::kMaintenance) {
        if (!item_is_real_equip(target)) {
            *out_allowed = 0;
            return true;
        }
        *out_allowed = 1;
        return true;
    }

    int32_t prefix_id = 0;
    int32_t prefix_level = 0;
    const QolResult query = item_extras_port().read.prefix_query(
        const_cast<void*>(target), &prefix_id, &prefix_level);
    if (!contracts::succeeded(query)) return false;  // 目标不在前缀系统，回退原生。
    (void)prefix_level;

    switch (route->action) {
        case Action::kPrefixApply:
        case Action::kPrefixRandom:
            // 变体记录当前前缀为空才可应用；具体校验仍由 i4mod_prefix_apply 再做一次。
            *out_allowed = prefix_id == 0 ? 1 : 0;
            QOL_LOG_SEAM_INFO(kQolLogDomainCore, "variant_apply can id=%d prefix=%d allowed=%d",
                         category, prefix_id, *out_allowed);
            return true;
        case Action::kPrefixClean:
        case Action::kPrefixBreak:
            *out_allowed = prefix_id != 0 ? 1 : 0;
            return true;
        case Action::kMaintenance:
            break;
    }
    return false;
}

bool variant_apply_apply(void* target, void* material, int32_t* out_ok) {
    if (target == nullptr || material == nullptr || out_ok == nullptr) return false;
    *out_ok = 0;
    if (!c18q_ready()) return false;

    const int category = attr_item_category(material);
    const Route* route = find_route(category);
    if (route == nullptr) return false;

    const auto& extras = item_extras_port().read;
    int32_t ok = 0;
    QolResult result{};
    switch (route->action) {
        case Action::kPrefixApply:
            result = extras.prefix_apply(target, route->arg, &ok);
            break;
        case Action::kPrefixRandom:
            result = extras.prefix_random(target, &ok);
            break;
        case Action::kPrefixClean:
            result = extras.prefix_clean(target, &ok);
            break;
        case Action::kPrefixBreak:
            result = extras.prefix_break(target, &ok);
            break;
        case Action::kMaintenance:
            result = extras.apply_durability(target, &ok);
            break;
    }
    if (!contracts::succeeded(result)) return false;

    *out_ok = ok != 0 ? 1 : 0;
    QOL_LOG_SEAM_INFO(kQolLogDomainCore, "variant_apply run id=%d action=%d ok=%d",
                 category, static_cast<int>(route->action), *out_ok);
    if (*out_ok != 0) {
        // 与原版 ApplyStuff 一致：成功后消耗一个材料。消耗经 INVEN_ConsumeItem，
        // core.inventory 的 storage hook 会记录 token 的消耗状态。
        (void)extras.consume_item(material);
    }
    return true;
}

}  // namespace qol::game
