#include "game/variants/variant_apply.h"

#include <cstddef>

#include "contracts/result.h"
#include "game/access/attr_range_ui.h"
#include "game/access/item_class.h"
#include "game/adapter_ports/item_extras_port.h"
#include "game/variants/item_rules.h"
#include "game/access/qol_log_seam.h"

namespace qol::game {
namespace {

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

    if (material_is_variant_rune(material, nullptr)) {
        *out_allowed = 0;
        return true;
    }

    const int category = attr_item_category(material);
    const VariantApplyRoute* route = resolve_variant_apply_route(
        static_cast<uint16_t>(category));
    if (route == nullptr) return false;

    if (route->action == VariantApplyAction::kMaintenance) {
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
        case VariantApplyAction::kPrefixApply:
        case VariantApplyAction::kPrefixRandom:
            // 变体记录当前前缀为空才可应用；具体校验仍由 i4mod_prefix_apply 再做一次。
            *out_allowed = prefix_id == 0 ? 1 : 0;
            QOL_LOG_SEAM_INFO(kQolLogDomainCore, "variant_apply can id=%d prefix=%d allowed=%d",
                         category, prefix_id, *out_allowed);
            return true;
        case VariantApplyAction::kPrefixClean:
        case VariantApplyAction::kPrefixBreak:
            *out_allowed = prefix_id != 0 ? 1 : 0;
            return true;
        case VariantApplyAction::kMaintenance:
            break;
    }
    return false;
}

bool variant_apply_apply(void* target, void* material, int32_t* out_ok) {
    if (target == nullptr || material == nullptr || out_ok == nullptr) return false;
    *out_ok = 0;

    const int category = attr_item_category(material);
    const VariantApplyRoute* route = resolve_variant_apply_route(
        static_cast<uint16_t>(category));
    if (route == nullptr) return false;

    const auto& extras = item_extras_port().read;
    int32_t ok = 0;
    QolResult result{};
    switch (route->action) {
        case VariantApplyAction::kPrefixApply:
            result = extras.prefix_apply(target, route->arg, &ok);
            break;
        case VariantApplyAction::kPrefixRandom:
            result = extras.prefix_random(target, &ok);
            break;
        case VariantApplyAction::kPrefixClean:
            result = extras.prefix_clean(target, &ok);
            break;
        case VariantApplyAction::kPrefixBreak:
            result = extras.prefix_break(target, &ok);
            break;
        case VariantApplyAction::kMaintenance:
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
