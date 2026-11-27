#include "plugins/extension_bag/transaction/transaction.h"
#include "plugins/extension_bag/core/ui_state.h"
#include "plugins/extension_bag/runtime/state_access.h"
#include "plugins/extension_bag/runtime/reentry_lock.h"
#include "plugins/extension_bag/runtime/inventory_action.h"

#include "contracts/game_host.h"
#include "contracts/host_sdk.h"
#include "contracts/ui.h"
#include "contracts/ownership.h"
#include "contracts/inventory_refresh.h"
#include "contracts/item_facts.h"
#include "plugins/extension_bag/model/equip_rules.h"
#include "plugins/extension_bag/runtime/extension_bag_port.h"
#include "plugins/extension_bag/core/move_merge.h"
#include "plugins/extension_bag/model/ownership_ledger.h"
#include "plugins/extension_bag/model/item_handle_custody.h"
#include "plugins/extension_bag/model/draw_state_lock.h"
#include "plugins/extension_bag/model/main_menu_cleanup_edge.h"
#include "plugins/extension_bag/model/virtual_bag_state.h"
#include "contracts/module_save_port.h"
#include "contracts/popup_enter_alias.h"
#include "plugins/extension_bag/core/geometry.h"
#include "plugins/extension_bag/runtime/logging.h"
#include "plugins/extension_bag/runtime/inventory_access.h"
#include "plugins/extension_bag/runtime/item_access.h"
#include "plugins/extension_bag/core/lifecycle.h"
#include "plugins/extension_bag/runtime/ownership_port.h"
#include "plugins/extension_bag/core/projection.h"
#include "plugins/extension_bag/runtime/shared.h"
#include "plugins/extension_bag/core/tabs.h"
#include "plugins/extension_bag/core/host_adapter.h"
#include "plugins/extension_bag/model/store_sell_rules.h"
#include "plugins/extension_bag/model/bag_catalog.h"
#include "plugins/extension_bag/usecases/set_bag_count.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace {

// While an EB view is installed the host window bag's capacity word is
// temporarily projected to the EB capacity. Saving the unequipped bag object
// must scan the real original capacity, otherwise it can choose a slot beyond
// the real bag size and leave the bag looking smaller after restore.
struct UnequipHostCapacityGuard {
    int bag = -1;
    uint32_t projected_word = 0;
    bool active = false;

    ~UnequipHostCapacityGuard() {
        if (!active) return;
        if (!set_bag_size_word_locked(bag, projected_word)) {
            QOL_LOG_WARN(QolDomain::kExtensionBag, "ERROR unequip host capacity restore failed bag=%d word=0x%x",
                          bag, projected_word);
        }
    }
};

// 原版袋物品的 native 装备回退：v1.4.5 原版按钮路径删源后未写入目标袋，
// 由模块用同一 payload 重建对象并写入 empty_bag_slot() 返回的原版袋槽。
// 返回 true 表示路径已处理（成功或已回滚），调用方不得再交给原版按钮，
// 避免二次删除。返回 false 仅当源物品尚未被移除。
bool equip_original_backpack_to_native_locked(::qol::extension_bag::ReentryLock& lock,
                                              void* item, int native_slot, int* out_source_bag,
                                              int* out_source_slot) {
    if (!lock.owns_lock() || item == nullptr || native_slot < 1 || native_slot > 4) return false;
    int source_bag = -1;
    int source_slot = -1;
    for (int bag = 0; bag < virtual_bag::kOriginalTransactionBagCount && source_bag < 0; ++bag) {
        for (int slot = 0; slot < virtual_bag::kSlotCount; ++slot) {
            void* current = nullptr;
            if (inventory_slot_locked(bag, slot, &current) && current == item) {
                source_bag = bag;
                source_slot = slot;
                break;
            }
        }
    }
    if (out_source_bag != nullptr) *out_source_bag = source_bag;
    if (out_source_slot != nullptr) *out_source_slot = source_slot;
    if (source_bag < 0 || source_slot < 0) return false;

    std::array<uint8_t, virtual_bag::kSerializedItemBuffer> payload{};
    int payload_size = 0;
    if (!serialize_item_payload_locked(item, &payload, &payload_size)) return false;

    if (!remove_item_direct_unlocked(lock, source_bag, source_slot, item,
                                     "backpack native equip")) {
        return false;
    }

    const auto restore_source = [&]() {
        uint32_t rollback_handle = 0;
        void* rebuilt = load_item_payload_tracked_locked(
            payload.data(), payload_size, "backpack native equip rollback", &rollback_handle);
        if (rebuilt != nullptr && extension_save_item_on_empty(rebuilt, source_bag)) {
            handover_tracked_item_locked(rollback_handle, rebuilt,
                                         "backpack native equip rollback handover");
            return true;
        }
        if (rebuilt != nullptr) {
            release_tracked_item_locked(rollback_handle, rebuilt,
                                        "backpack native equip rollback release");
        }
        return false;
    };

    uint32_t native_handle = 0;
    void* native_item = load_item_payload_tracked_locked(
        payload.data(), payload_size, "backpack native equip", &native_handle);
    if (native_item == nullptr) {
        const bool restored = restore_source();
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "backpack native equip failed stage=load restored=%d src=%d/%d slot=%d",
                     restored ? 1 : 0, source_bag, source_slot, native_slot);
        return true;
    }
    const auto* write_api = extension_bag_write_api();
    if (write_api == nullptr || write_api->ui.set_original_bag_item == nullptr ||
        write_api->ui.bag_capacity_word == nullptr ||
        !qol::contracts::succeeded(
            write_api->ui.set_original_bag_item(native_slot, native_item))) {
        release_tracked_item_locked(native_handle, native_item,
                                    "backpack native equip set failed");
        const bool restored = restore_source();
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "backpack native equip failed stage=set restored=%d src=%d/%d slot=%d",
                     restored ? 1 : 0, source_bag, source_slot, native_slot);
        return true;
    }
    uint32_t word = 0;
    int capacity = qol::contracts::succeeded(
                       write_api->ui.bag_capacity_word(native_slot, &word))
                       ? static_cast<int>(word & 0x1FFFFFFu)
                       : 0;
    if (capacity != 4 && capacity != 8 && capacity != 12 && capacity != 16) {
        // 新存档的空袋槽没有袋对象容量字；背包物品本身就是袋对象来源，
        // 按物品类型初始化容量后再校验，而不是把空槽误判为不可装备。
        int bag_type = 0;
        const int derived = read_item_category(item, &bag_type)
                                ? virtual_bag::capacity_for_bag_type(bag_type)
                                : 0;
        if (derived > 0 && write_api->ui.set_bag_capacity_word != nullptr &&
            qol::contracts::succeeded(
                write_api->ui.set_bag_capacity_word(native_slot,
                                                    static_cast<uint32_t>(derived)))) {
            capacity = derived;
            QOL_LOG_INFO(QolDomain::kExtensionBag,
                         "backpack native equip initialized capacity slot=%d type=%d capacity=%d",
                         native_slot, bag_type, capacity);
        }
    }
    if (capacity != 4 && capacity != 8 && capacity != 12 && capacity != 16) {
        (void)write_api->ui.set_original_bag_item(native_slot, nullptr);
        release_tracked_item_locked(native_handle, native_item,
                                    "backpack native equip capacity rollback");
        const bool restored = restore_source();
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "backpack native equip failed stage=capacity restored=%d src=%d/%d slot=%d",
                     restored ? 1 : 0, source_bag, source_slot, native_slot);
        return true;
    }
    handover_tracked_item_locked(native_handle, native_item, "backpack native equip handover");
    if (write_api->ui.refresh_bag_area != nullptr) (void)write_api->ui.refresh_bag_area();
    if (write_api->ui.refresh_item_area != nullptr) (void)write_api->ui.refresh_item_area();
    extension_description_set_off();
    clear_original_desc_locked();
    QOL_LOG_INFO(QolDomain::kExtensionBag,
                 "backpack native equip ok slot=%d src=%d/%d capacity=%d",
                 native_slot, source_bag, source_slot, capacity);
    return true;
}
}  // namespace

bool extension_equip_original_backpack_to_native_locked(
    ::qol::extension_bag::ReentryLock& lock, void* item, int native_slot, int* source_bag,
    int* source_slot) {
    return equip_original_backpack_to_native_locked(lock, item, native_slot, source_bag,
                                                    source_slot);
}

// P3 袋解除（对齐原版 UIEquip_ButtonUnequipExe desc_type=1 语义）：
// 非空 → kNotEmpty（弹窗 7，b8084）；原版袋 0..4 全满 → kNoSpace（弹窗 6，
// b809c）；成功 = 按袋类型重建 count-1 背包物品入库（源袋优先、显式跳过
// 任务袋 5/ADR-006）→ 清装备态 → 切到接收袋（原版 b804c-b805c 双字节写）。
// 顺序铁律：先预检空袋再建对象（原版同序 b7f94→b7fa8），否则非空路径会把
// 已入库物品滞留 g_inven 造成复制；转移成功后仅 persist 失败需回滚
// （INVEN_RemoveItemDirect 返回值不可信 → 槽位重读确认后再真释放）。
ExtensionBagUnequipResult unequip_extension_bag_locked(::qol::extension_bag::ReentryLock& lock,
                                                       int internal_bag) {
    if (::qol::extension_bag::access::bag().capacities[internal_bag] == 0) {
        return ExtensionBagUnequipResult::kNotEquipped;
    }
    for (const virtual_bag::Item& item : ::qol::extension_bag::access::bag().items[internal_bag]) {
        if (item.category > 0 || item.count > 0) {
            return ExtensionBagUnequipResult::kNotEmpty;
        }
    }
    if (::qol::extension_bag::access::host().game == nullptr || ::qol::extension_bag::access::host().write_port->inventory.create_item == nullptr ||
        ::qol::extension_bag::access::host().write_port->inventory.save_item_on_empty == nullptr) {
        VIRTBAG_LOG_WARN("extension unequip symbols unavailable bag=%d", internal_bag);
        return ExtensionBagUnequipResult::kFailed;
    }
    void* item = nullptr;
    if (!qol::contracts::succeeded(::qol::extension_bag::access::host().write_port->inventory.create_item(
            static_cast<int32_t>(::qol::extension_bag::access::bag().types[internal_bag]), 0, 0, 0, &item)) ||
        item == nullptr) {
        VIRTBAG_LOG_WARN("extension unequip create item failed bag=%d", internal_bag);
        return ExtensionBagUnequipResult::kFailed;
    }
    // P4.3：全新对象立即入账本；分配失败立即真释放（尚未暴露，安全）。
    uint32_t item_handle = 0;
    if (ownership::allocate(&qol::extension_bag::ui_state().objects.ownership_ledger, &item_handle) != ownership::Outcome::kOk) {
        release_temporary_item_locked(item);
        VIRTBAG_LOG_WARN("extension unequip ledger exhausted bag=%d", internal_bag);
        return ExtensionBagUnequipResult::kFailed;
    }
    // 袋对象 +0x10 的 bit0..24 是容量，ITEMSYSTEM_CreateItem（0x10be9c）已按
    // ITEMSTATICBASE[category]（1→4、2→8、3→12、4→16）自动写入。只改
    // bit25..31，native bag object 只写 marker；禁止先做 S2 编码再叠加 marker，
    // 因为当前 marker mask 与 S2 B 段重叠。
    {
        uint32_t flags = 0;
        const auto* count_api = item_count_api();
        if (count_api == nullptr || count_api->read_encoded_field == nullptr ||
            count_api->write_encoded_field == nullptr ||
            !qol::contracts::succeeded(count_api->read_encoded_field(item, &flags)) ||
            !qol::contracts::succeeded(count_api->write_encoded_field(
                item, ::qol::features::extension_bag::write_native_bag_object_marker(flags)))) {
            release_temporary_item_locked(item);
            VIRTBAG_LOG_WARN("extension unequip bag marker write failed bag=%d", internal_bag);
            return ExtensionBagUnequipResult::kFailed;
        }
    }

    UnequipHostCapacityGuard host_capacity_guard;
    if (qol::extension_bag::ui_state().objects.module_view_installed &&
        virtual_bag::valid_index(qol::extension_bag::ui_state().objects.original_bag_size_bag)) {
        constexpr uint32_t kCapacityMask = (1u << 25) - 1u;
        uint32_t projected_word = 0;
        const int host_bag = qol::extension_bag::ui_state().objects.original_bag_size_bag;
        const uint32_t real_capacity =
            qol::extension_bag::ui_state().objects.original_bag_size & kCapacityMask;
        if (real_capacity != 0 && bag_size_word_locked(host_bag, &projected_word)) {
            const uint32_t real_word = (projected_word & ~kCapacityMask) | real_capacity;
            if (!set_bag_size_word_locked(host_bag, real_word)) {
                release_tracked_item_locked(item_handle, item, "unequip host capacity");
                VIRTBAG_LOG_WARN("extension unequip host capacity write failed bag=%d", host_bag);
                return ExtensionBagUnequipResult::kFailed;
            }
            host_capacity_guard.bag = host_bag;
            host_capacity_guard.projected_word = projected_word;
            host_capacity_guard.active = true;
            VIRTBAG_LOG("extension unequip host capacity real bag=%d projected=0x%x real=0x%x",
                        host_bag, projected_word, real_word);
        }
    }

    // 原版袋接收入库按物理袋 0..4 的顺序取第一个可保存袋。不能使用
    // original_bag_locked()：EB 视图为了投影会把当前 UI 窗口临时指向宿主袋
    // （常见是 1），否则袋 0 有空位时仍会落到袋 1。
    // internal_bag 是扩展袋索引，与物理袋号无关，不能用来跳过物理袋。
    int order[5];
    int order_count = 0;
    for (int bag = 0; bag < 5; ++bag) {
        order[order_count++] = bag;
    }
    int receiving_bag = -1;
    for (int i = 0; i < order_count && receiving_bag < 0; ++i) {
        int save_result = 0;
        if (qol::contracts::succeeded(::qol::extension_bag::access::host().write_port->inventory.save_item_on_empty(
                item, order[i], &save_result)) && save_result != 0) {
            receiving_bag = order[i];
        }
    }
    if (receiving_bag < 0) {
        // 原版袋 0..4 全满：袋对象不回原版背包，转而收编为扩展袋物品槽的
        // 普通袋物品。收编后用户可把它拖回原版背包，或拖到空扩展标签重新装备。
        int adopt_bag = -1;
        int adopt_slot = -1;
        for (int bag = 0; bag < virtual_bag::active_extension_bags() && adopt_bag < 0; ++bag) {
            // 排除正在解除的袋：袋对象若放回自己的行/槽，随后 unequip_bag
            // 清袋会把刚放回的物品一起清掉。
            if (bag == internal_bag) continue;
            if (::qol::extension_bag::access::bag().types[bag] == 0) continue;
            const int capacity = ::qol::extension_bag::access::bag().capacities[bag];
            for (int slot = 0; slot < capacity; ++slot) {
                if (module_slot_is_assignable_locked(bag, slot)) {
                    adopt_bag = bag;
                    adopt_slot = slot;
                    break;
                }
            }
        }
        if (adopt_bag < 0) {
            // 原版背包与所有扩展袋物品槽都满：真无去处，释放并保持原版弹窗。
            release_tracked_item_locked(item_handle, item, "unequip no space");
            return ExtensionBagUnequipResult::kNoSpace;
        }
        std::array<uint8_t, virtual_bag::kSerializedItemBuffer> payload{};
        int payload_size = 0;
        if (!serialize_item_payload_locked(item, &payload, &payload_size)) {
            release_tracked_item_locked(item_handle, item, "unequip adopt serialize");
            return ExtensionBagUnequipResult::kFailed;
        }
        virtual_bag::Item& descriptor = ::qol::extension_bag::access::bag().items[adopt_bag][adopt_slot];
        descriptor.payload = payload;
        descriptor.payload_size = payload_size;
        (void)read_item_category(item, &descriptor.category);
        // 袋对象 count 恒为 1（本路径只处理袋物品）。不能用
        // fn_get_cumulate_count：CreateItem 后 +0x10 高位 count 区为 0，
        // 读得 0 会让收编袋显示为空槽（下次收编仍会选中它）。
        descriptor.count = 1;
        // 对象移交目标扩展槽保管（item_handle 早前已 allocate，沿用）。
        if (!module_object_generation_advance_locked(adopt_bag, adopt_slot, "unequip adopt")) {
            release_tracked_item_locked(item_handle, item, "unequip adopt slot protected");
            return ExtensionBagUnequipResult::kFailed;
        }
        if (!extension_bag_rebind_item_handle(item)) {
            release_tracked_item_locked(item_handle, item, "unequip adopt handle registration");
            return ExtensionBagUnequipResult::kFailed;
        }
        qol::extension_bag::ui_state().objects.module_objects[adopt_bag][adopt_slot] = item;
        qol::extension_bag::ui_state().objects.module_object_categories[adopt_bag][adopt_slot] = descriptor.category;
        qol::extension_bag::ui_state().objects.module_object_hashes[adopt_bag][adopt_slot] = virtual_bag::payload_hash(descriptor);
        qol::extension_bag::ui_state().objects.module_object_handles[adopt_bag][adopt_slot] = item_handle;
        const uint8_t adopted_type = ::qol::extension_bag::access::bag().types[internal_bag];
        virtual_bag::unequip_bag(&::qol::extension_bag::access::bag(), internal_bag);
        extension_bag_mark_dirty_locked();
        if (persist_state_locked()) {
            if (qol::extension_bag::ui_state().objects.module_view_installed && qol::extension_bag::ui_state().objects.module_view_index == adopt_bag) {
                refresh_module_item_area_locked(adopt_bag);
            }
            return ExtensionBagUnequipResult::kOk;
        }
        // persist 失败：回滚收编与袋装备态，对象真释放。
        if (!module_object_generation_advance_locked(adopt_bag, adopt_slot, "unequip rollback")) {
            VIRTBAG_LOG_WARN("extension unequip rollback blocked by active object bag=%d slot=%d",
                        adopt_bag, adopt_slot);
            return ExtensionBagUnequipResult::kPersistFailed;
        }
        qol::extension_bag::ui_state().objects.module_objects[adopt_bag][adopt_slot] = nullptr;
        qol::extension_bag::ui_state().objects.module_object_categories[adopt_bag][adopt_slot] = 0;
        qol::extension_bag::ui_state().objects.module_object_hashes[adopt_bag][adopt_slot] = 0;
        qol::extension_bag::ui_state().objects.module_object_handles[adopt_bag][adopt_slot] = 0;
        descriptor = virtual_bag::Item{};
        ::qol::extension_bag::access::bag().types[internal_bag] = adopted_type;
        ::qol::extension_bag::access::bag().isolation_now_ms = isolation_now_ms_locked();
        virtual_bag::normalize(&::qol::extension_bag::access::bag());
        release_tracked_item_locked(item_handle, item, "unequip adopt rollback");
        persist_state_locked();
        VIRTBAG_LOG_WARN("extension unequip adopt persist failed bag=%d dst=%d/%d", internal_bag,
                    adopt_bag, adopt_slot);
        return ExtensionBagUnequipResult::kPersistFailed;
    }

    // 入库成功后 g_inven 拥有对象，模块不得再释放；预检后 unequip_bag 不会
    // 因非空失败。UI 恢复仍由 virtual_bag_draw_end_wrapper 下一帧完成。
    const uint8_t saved_type = ::qol::extension_bag::access::bag().types[internal_bag];
    virtual_bag::unequip_bag(&::qol::extension_bag::access::bag(), internal_bag);
    virtual_bag::enter_original(&::qol::extension_bag::access::bag(), receiving_bag);
    set_original_bag_locked(receiving_bag);
    extension_bag_mark_dirty_locked();
    if (persist_state_locked()) {
        // P4.3：persist 成功 = 提交点，此刻才移交原版库存（终态）。
        handover_tracked_item_locked(item_handle, item, "unequip handover");
        return ExtensionBagUnequipResult::kOk;
    }
    bool rolled_back = false;
    for (int slot = 0; slot < virtual_bag::kSlotCount; ++slot) {
            void* slot_item = nullptr;
            if (!inventory_slot_locked(receiving_bag, slot, &slot_item) ||
                slot_item != item) {
                continue;
            }
            if (remove_item_direct_unlocked(lock, receiving_bag, slot, item,
                                             "unequip rollback")) {
                rolled_back = true;
            }
            break;
        }
    if (rolled_back) {
        // P4.3：回滚已确认（脱离 INVEN）→ 账本终止保管 + 真释放。
        release_tracked_item_locked(item_handle, item, "unequip rollback");
        ::qol::extension_bag::access::bag().types[internal_bag] = saved_type;
        ::qol::extension_bag::access::bag().isolation_now_ms = isolation_now_ms_locked();
        virtual_bag::normalize(&::qol::extension_bag::access::bag());
        persist_state_locked();
        return ExtensionBagUnequipResult::kPersistFailed;
    }
    // 回滚未确认：对象去向不明，按 handover 记账（inventory-owned 终态，审计可见）。
    handover_tracked_item_locked(item_handle, item, "unequip rollback uncertain");
    return ExtensionBagUnequipResult::kFailed;
}

bool extension_handle_original_bag_unequip() {
    if (!::qol::extension_bag::access::enabled().load() || !read_world_in_world()) return false;
    ::qol::extension_bag::ReentryLock lock;
    if (::qol::extension_bag::access::bag().mode != virtual_bag::Mode::kModule) return false;
    const int ext_bag = qol::extension_bag::ui_state().ui.extension_desc_unequip_bag;
    // 只有扩展袋卸下详情会记录 ext_bag；装备详情打开时清成 -1。
    // 没有 ext_bag 时必须回原版 backup 处理装备卸下，不能吞按钮。
    if (ext_bag < 0) return false;
    const bool owns_desc = virtual_bag::valid_index(ext_bag) &&
                           ::qol::extension_bag::access::bag().selected == ext_bag &&
                           ::qol::extension_bag::access::bag().info_bag == ext_bag;
    if (!owns_desc) {
        VIRTBAG_LOG_WARN("extension desc unequip stale rejected ext_bag=%d", ext_bag);
        return true;
    }
    const ExtensionBagUnequipResult result = unequip_extension_bag_locked(lock, ext_bag);
    if (result == ExtensionBagUnequipResult::kOk) {
        QOL_LOG_INFO(QolDomain::kExtensionBag,
                     "commit op=bag_unequip bag=%d result=committed", ext_bag);
    } else {
        const char* reason = "failed";
        switch (result) {
            case ExtensionBagUnequipResult::kNotEquipped: reason = "not_equipped"; break;
            case ExtensionBagUnequipResult::kNotEmpty: reason = "not_empty"; break;
            case ExtensionBagUnequipResult::kNoSpace: reason = "no_space"; break;
            case ExtensionBagUnequipResult::kPersistFailed: reason = "persist_failed"; break;
            case ExtensionBagUnequipResult::kFailed: reason = "operation_failed"; break;
            case ExtensionBagUnequipResult::kOk: break;
        }
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "reject op=bag_unequip bag=%d result=rejected reason=%s",
                     ext_bag, reason);
    }
    if (result == ExtensionBagUnequipResult::kNotEmpty ||
        result == ExtensionBagUnequipResult::kNoSpace) {
        const auto* sdk = ::qol::extension_bag::access::host().sdk;
        if (sdk != nullptr && sdk->ui != nullptr && sdk->ui->show_text_popup != nullptr) {
            (void)sdk->ui->show_text_popup(result == ExtensionBagUnequipResult::kNotEmpty ? 7 : 6);
        }
    }
    return true;
}

bool extension_handle_character_equip() {
    if (!::qol::extension_bag::access::enabled().load() || !read_world_in_world()) return false;
    ::qol::extension_bag::ReentryLock lock;
    if (!lock.owns_lock()) return false;
    void* item = qol::extension_bag::ui_state().ui.extension_desc_item;
    if (item == nullptr) return false;
    int source_bag = -1;
    int source_slot = -1;
    if (!module_slot_of_item_locked(item, &source_bag, &source_slot) ||
        !virtual_bag::valid_index(source_bag) || source_slot < 0 ||
        source_slot >= virtual_bag::kSlotCount ||
        qol::extension_bag::ui_state().objects.module_objects[source_bag][source_slot] != item ||
        qol::extension_bag::ui_state().ui.extension_desc_item_bag != source_bag ||
        qol::extension_bag::ui_state().ui.extension_desc_item_slot != source_slot) {
        return false;
    }
    void* character = extension_menu_character();
    if (character == nullptr) return false;
    if (item_type_is(item, qol::contracts::QolItemType::kMercenarySeal)) {
        // Mercenary seals are consumed by the dedicated use button, not by the
        // generic character-equip callback.
        return false;
    }
    const bool equipped = equip_module_item_on_character_locked(
        lock, character, item, source_bag, source_slot);
    if (!equipped) {
        VIRTBAG_LOG_WARN("op=equip_detail result=rejected bag=%d slot=%d item=%p reason=%s",
                         source_bag, source_slot, item, "equip_rejected");
        const auto* sdk = ::qol::extension_bag::access::host().sdk;
        if (sdk != nullptr && sdk->ui != nullptr && sdk->ui->show_text_popup != nullptr) {
            (void)sdk->ui->show_text_popup(6);
        }
        return true;
    }
    extension_description_set_off();
    clear_original_desc_locked();
    finish_extension_equip_ui_locked(source_bag, nullptr);
    VIRTBAG_LOG("extension character equip committed bag=%d slot=%d", source_bag, source_slot);
    return true;
}

bool native_bag_slot_available() {
    const auto* extras = ::qol::extension_bag::access::host().inventory_extras;
    if (extras == nullptr || extras->read.empty_bag_slot == nullptr) return false;
    int32_t slot = -1;
    return qol::contracts::succeeded(extras->read.empty_bag_slot(&slot)) && slot >= 0;
}


bool extension_handle_backpack_equip() {
    if (!::qol::extension_bag::access::enabled().load() || !read_world_in_world()) return false;
    ::qol::extension_bag::ReentryLock lock;
    QOL_LOG_INFO(QolDomain::kExtensionBag,
                 "backpack equip probe mode=%d desc_item=%p desc_bag=%d desc_slot=%d types=%d/%d/%d/%d/%d",
                 static_cast<int>(::qol::extension_bag::access::bag().mode),
                 qol::extension_bag::ui_state().ui.extension_desc_item,
                 qol::extension_bag::ui_state().ui.extension_desc_item_bag,
                 qol::extension_bag::ui_state().ui.extension_desc_item_slot,
                 ::qol::extension_bag::access::bag().types[0],
                 ::qol::extension_bag::access::bag().types[1],
                 ::qol::extension_bag::access::bag().types[2],
                 ::qol::extension_bag::access::bag().types[3],
                 ::qol::extension_bag::access::bag().types[4]);
    void* item = qol::extension_bag::ui_state().ui.extension_desc_item;
    int source_bag = qol::extension_bag::ui_state().ui.extension_desc_item_bag;
    int source_slot = qol::extension_bag::ui_state().ui.extension_desc_item_slot;
    // Original-bag details are not captured by the EB detail gate. Read the
    // original UIDesc data, matching the native ButtonEquipExe source.
    if (item == nullptr && ::qol::extension_bag::access::host().inventory_extras != nullptr &&
        ::qol::extension_bag::access::host().inventory_extras->read.detail_item != nullptr) {
        (void)::qol::extension_bag::access::host().inventory_extras->read.detail_item(&item);
        source_bag = -1;
        source_slot = -1;
    }
    if (item == nullptr && ::qol::extension_bag::access::host().item_facts != nullptr &&
        ::qol::extension_bag::access::host().item_facts->detail_item_context != nullptr) {
        // UIDesc 数据未暴露时，用详情上下文定位原版槽位，避免把原版袋物品
        // 交给原版按钮后无法核对来源。
        qol::contracts::QolItemDetailContext detail{};
        if (qol::contracts::succeeded(
                ::qol::extension_bag::access::host().item_facts->detail_item_context(&detail)) &&
            detail.bag >= 0 && detail.bag < virtual_bag::kOriginalTransactionBagCount &&
            detail.slot >= 0 && detail.slot < virtual_bag::kSlotCount) {
            void* slot_item = nullptr;
            if (inventory_slot_locked(detail.bag, detail.slot, &slot_item)) {
                item = slot_item;
                source_bag = detail.bag;
                source_slot = detail.slot;
            }
        }
    }
    if (item == nullptr) {
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "backpack equip probe rejected item_unavailable native_empty=%d",
                     native_bag_slot_available() ? 1 : 0);
        return false;
    }
    QOL_LOG_INFO(QolDomain::kExtensionBag,
                 "backpack equip probe resolved item=%p src=%d/%d", item, source_bag,
                 source_slot);
    const bool module_source = module_slot_of_item_locked(item, &source_bag, &source_slot);
    if (module_source &&
        (!virtual_bag::valid_index(source_bag) || source_slot < 0 ||
         source_slot >= virtual_bag::kSlotCount ||
         qol::extension_bag::ui_state().objects.module_objects[source_bag][source_slot] != item)) {
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "backpack equip probe rejected stale identity bag=%d slot=%d item=%p",
                     source_bag, source_slot, item);
        return false;
    }
    if (!module_source && ::qol::extension_bag::access::host().item_facts != nullptr &&
        ::qol::extension_bag::access::host().item_facts->detail_item_context != nullptr) {
        qol::contracts::QolItemDetailContext detail{};
        if (qol::contracts::succeeded(
                ::qol::extension_bag::access::host().item_facts->detail_item_context(&detail)) &&
            detail.bag > 4) {
            // C18 extra bags have no backpack-item equip path; leave the event
            // to the game instead of treating them as a native bag slot.
            return false;
        }
    }
    int category = 0;
    (void)read_item_category(item, &category);
    if (!item_type_is(item, qol::contracts::QolItemType::kBackpack)) {
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "backpack equip probe rejected category=%d bag=%d slot=%d",
                     category, source_bag, source_slot);
        return false;
    }
    // Native bag slots are the original equip targets. Inventory empty slots
    // are irrelevant here; a backpack item cannot be placed in an item slot.
    // When all native bag slots are occupied, fall through to the extension
    // bag slots. C18 variant space 1 has no backpack-item path.
    if (!module_source && ::qol::extension_bag::access::host().inventory_extras != nullptr &&
        ::qol::extension_bag::access::host().inventory_extras->read.empty_bag_slot != nullptr) {
        int32_t native_empty = -1;
        const QolResult empty_result = ::qol::extension_bag::access::host()
                                           .inventory_extras->read.empty_bag_slot(&native_empty);
        QOL_LOG_INFO(QolDomain::kExtensionBag,
                     "backpack equip probe native_empty=%d ok=%d src=%d/%d",
                     native_empty, qol::contracts::succeeded(empty_result) ? 1 : 0, source_bag,
                     source_slot);
    }
    if (!module_source && native_bag_slot_available()) {
        const auto* extras = ::qol::extension_bag::access::host().inventory_extras;
        int32_t native_slot = -1;
        if (extras != nullptr && extras->read.empty_bag_slot != nullptr &&
            qol::contracts::succeeded(extras->read.empty_bag_slot(&native_slot)) &&
            native_slot >= 1 && native_slot <= 4) {
            int source_bag = -1;
            int source_slot = -1;
            if (equip_original_backpack_to_native_locked(lock, item, native_slot, &source_bag,
                                                         &source_slot)) {
                return true;
            }
            QOL_LOG_WARN(QolDomain::kExtensionBag,
                         "backpack native equip rejected src=%d/%d slot=%d",
                         source_bag, source_slot, native_slot);
        }
        // 原版袋物品无法由模块安全接管时保持原版路径；此时不删除源物品。
        return false;
    }
    if (module_source && native_bag_slot_available()) {
        const auto* extras = ::qol::extension_bag::access::host().inventory_extras;
        const auto* write_port = ::qol::extension_bag::access::host().write_port;
        const virtual_bag::Item source =
            ::qol::extension_bag::access::bag().items[source_bag][source_slot];
        const int payload_size = static_cast<int>(source.payload_size);
        int32_t native_slot = -1;
        if (extras == nullptr || extras->read.empty_bag_slot == nullptr ||
            !qol::contracts::succeeded(extras->read.empty_bag_slot(&native_slot)) ||
            native_slot < 1 || native_slot > 4) {
            QOL_LOG_WARN(QolDomain::kExtensionBag,
                         "backpack native equip fallback stage=slot_unavailable src=%d/%d slot=%d",
                         source_bag, source_slot, native_slot);
        } else if (payload_size <= 0 ||
                   static_cast<size_t>(payload_size) > source.payload.size()) {
            QOL_LOG_WARN(QolDomain::kExtensionBag,
                         "backpack native equip fallback stage=payload_invalid src=%d/%d size=%d",
                         source_bag, source_slot, payload_size);
        } else if (write_port == nullptr ||
                   write_port->ui.set_original_bag_item == nullptr ||
                   write_port->ui.bag_capacity_word == nullptr) {
            QOL_LOG_WARN(QolDomain::kExtensionBag,
                         "backpack native equip fallback stage=ports_unavailable src=%d/%d",
                         source_bag, source_slot);
        } else {
            // 载入对象由 ownership 台账跟踪：失败路径走 release，成功交给袋表后 handover，
            // 避免直接 free 已归原生库存引用的对象。
            uint32_t native_handle = 0;
            void* native_item = load_item_payload_tracked_locked(
                source.payload.data(), payload_size, "backpack native equip", &native_handle);
            if (native_item == nullptr) {
                QOL_LOG_WARN(QolDomain::kExtensionBag,
                             "backpack native equip fallback stage=load_failed src=%d/%d",
                             source_bag, source_slot);
            } else if (!qol::contracts::succeeded(
                           write_port->ui.set_original_bag_item(native_slot, native_item))) {
                release_tracked_item_locked(native_handle, native_item,
                                            "backpack native equip set item failed");
                QOL_LOG_WARN(QolDomain::kExtensionBag,
                             "backpack native equip fallback stage=set_item_failed src=%d/%d slot=%d",
                             source_bag, source_slot, native_slot);
            } else {
                uint32_t word = 0;
                const bool capacity_read = qol::contracts::succeeded(
                    write_port->ui.bag_capacity_word(native_slot, &word));
                const int capacity = capacity_read
                                         ? static_cast<int>(word & 0x1FFFFFFu)
                                         : 0;
                if (!capacity_read ||
                    (capacity != 4 && capacity != 8 && capacity != 12 && capacity != 16)) {
                    if (qol::contracts::succeeded(
                            write_port->ui.set_original_bag_item(native_slot, nullptr))) {
                        release_tracked_item_locked(native_handle, native_item,
                                                    "backpack native equip capacity rollback");
                    } else {
                        QOL_LOG_WARN(QolDomain::kExtensionBag,
                                     "backpack native equip stage=capacity_rollback_failed src=%d/%d slot=%d",
                                     source_bag, source_slot, native_slot);
                        return true;
                    }
                    QOL_LOG_WARN(QolDomain::kExtensionBag,
                                 "backpack native equip fallback stage=capacity_invalid src=%d/%d slot=%d capacity=%d",
                                 source_bag, source_slot, native_slot, capacity);
                } else {
                    ::qol::extension_bag::access::bag().items[source_bag][source_slot] = {};
                    extension_bag_mark_dirty_locked();
                    if (!persist_state_locked()) {
                        ::qol::extension_bag::access::bag().items[source_bag][source_slot] = source;
                        const bool target_cleared = qol::contracts::succeeded(
                            write_port->ui.set_original_bag_item(native_slot, nullptr));
                        virtual_bag::normalize(&::qol::extension_bag::access::bag());
                        extension_bag_mark_dirty_locked();
                        (void)persist_state_locked();
                        if (target_cleared) {
                            release_tracked_item_locked(native_handle, native_item,
                                                        "backpack native equip persist rollback");
                        } else {
                            QOL_LOG_WARN(QolDomain::kExtensionBag,
                                         "backpack native equip stage=persist_rollback_failed src=%d/%d slot=%d",
                                         source_bag, source_slot, native_slot);
                            return true;
                        }
                        QOL_LOG_WARN(QolDomain::kExtensionBag,
                                     "backpack native equip fallback stage=persist_failed src=%d/%d slot=%d",
                                     source_bag, source_slot, native_slot);
                    } else if (!free_module_object_locked(source_bag, source_slot)) {
                        ::qol::extension_bag::access::bag().items[source_bag][source_slot] = source;
                        const bool target_cleared = qol::contracts::succeeded(
                            write_port->ui.set_original_bag_item(native_slot, nullptr));
                        virtual_bag::normalize(&::qol::extension_bag::access::bag());
                        extension_bag_mark_dirty_locked();
                        (void)persist_state_locked();
                        if (target_cleared) {
                            release_tracked_item_locked(native_handle, native_item,
                                                        "backpack native equip source release rollback");
                        } else {
                            QOL_LOG_WARN(QolDomain::kExtensionBag,
                                         "backpack native equip stage=source_release_rollback_failed src=%d/%d slot=%d",
                                         source_bag, source_slot, native_slot);
                            return true;
                        }
                        QOL_LOG_WARN(QolDomain::kExtensionBag,
                                     "backpack native equip fallback stage=source_release_failed src=%d/%d slot=%d",
                                     source_bag, source_slot, native_slot);
                        // 物品已恢复到扩展袋，必须吞掉原版按钮路径，避免二次装备。
                        return true;
                    } else {
                        handover_tracked_item_locked(native_handle, native_item,
                                                     "backpack native equip handover");
                        if (write_port->ui.refresh_bag_area != nullptr) {
                            (void)write_port->ui.refresh_bag_area();
                        }
                        if (write_port->ui.refresh_item_area != nullptr) {
                            (void)write_port->ui.refresh_item_area();
                        }
                        extension_description_set_off();
                        clear_original_desc_locked();
                        QOL_LOG_INFO(QolDomain::kExtensionBag,
                                     "backpack native equip ok target=%d src=%d/%d capacity=%d",
                                     native_slot, source_bag, source_slot, capacity);
                        return true;
                    }
                }
            }
        }
    }
    const int target = first_empty_extension_bag_locked();
    QOL_LOG_INFO(QolDomain::kExtensionBag,
                 "backpack equip probe target=%d category=%d src=%d/%d active=%d",
                 target, category, source_bag, source_slot,
                 virtual_bag::active_extension_bags());
    if (target < 0) {
        VIRTBAG_LOG("extension backpack button equip no empty bag slot src=%d/%d native=%d",
                    source_bag, source_slot, module_source ? 0 : 1);
        if (!module_source) return false;
        const auto* sdk = ::qol::extension_bag::access::host().sdk;
        if (sdk != nullptr && sdk->ui != nullptr && sdk->ui->show_text_popup != nullptr) {
            (void)sdk->ui->show_text_popup(6);
        }
        return true;
    }
    const ExtensionBagEquipResult result = equip_extension_bag_item_locked(lock, target, item);
    if (result != ExtensionBagEquipResult::kOk) {
        QOL_LOG_WARN(QolDomain::kExtensionBag,
                     "extension backpack button equip failed result=%d target=%d src=%d/%d",
                     static_cast<int>(result), target, source_bag, source_slot);
        return true;
    }
    extension_description_set_off();
    clear_original_desc_locked();
    finish_extension_equip_ui_locked(target, nullptr);
    VIRTBAG_LOG("extension backpack button equip target=%d src=%d/%d", target, source_bag,
                source_slot);
    return true;
}
