// item_class.cpp —— ITEMCLASS 表访问与装备判定链物品侧原语的 game 层收口。

#include "game/access/item_class.h"

#include "game/access/game_access.h"
#include "game/variants/item_rules.h"

#include <cstddef>

namespace qol::game {

void* item_class_record(uint16_t category) {
    if (g_base == 0) return nullptr;
    uint8_t* base = *reinterpret_cast<uint8_t**>(
        *reinterpret_cast<void**>(g_base + G_ITEMCLASS_DATA_GOT_VMA));
    uint8_t* size_ptr = *reinterpret_cast<uint8_t**>(g_base + G_ITEMCLASS_SIZE_GOT_VMA);
    if (base == nullptr || size_ptr == nullptr) return nullptr;
    const uint8_t stride = *size_ptr;  // 记录长度（表长）；0 = 表未就绪
    if (stride == 0) return nullptr;
    return base + static_cast<size_t>(category) * stride;
}

bool item_class_no_equip_bit(const void* record) {
    if (record == nullptr) return false;
    const uint8_t* rec = static_cast<const uint8_t*>(record);
    return ((rec[7] >> 4) & 1) != 0;
}

int item_class_category(const void* item) {
    if (item == nullptr) return -1;
    const uint16_t flags =
        *reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(item) + I_TYPE);
    return static_cast<int>(item_category_decode_current(flags));
}

int item_enchant_remaining(const void* item) {
    if (item == nullptr) return -1;
    const uint16_t raw =
        *reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(item) + I_ENCHANT);
    return static_cast<int>((raw >> 2) & 0x0F);
}

int item_socket_filled(const void* item) {
    if (item == nullptr) return -1;
    const uint8_t raw =
        *reinterpret_cast<const uint8_t*>(static_cast<const uint8_t*>(item) + I_SOCKET);
    return static_cast<int>(raw & 0x0F);
}

int item_socket_total(const void* item) {
    if (item == nullptr) return -1;
    const uint8_t raw =
        *reinterpret_cast<const uint8_t*>(static_cast<const uint8_t*>(item) + I_SOCKET);
    return static_cast<int>((raw >> 4) & 0x0F);
}

int item_jewel_value(const void* item) {
    if (item == nullptr) return -1;
    const uint32_t raw =
        *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(item) + I_COUNT);
    return static_cast<int>(raw & 0x7FFu);
}

int item_jewel_attribute_type(const void* item) {
    if (item == nullptr) return -1;
    const uint32_t raw =
        *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(item) + I_COUNT);
    return static_cast<int>((raw >> 18) & 0x3Fu);
}

int item_sell_price(const void* item) {
    if (item == nullptr || fn_item_get_sell_price == nullptr) return -1;
    return fn_item_get_sell_price(const_cast<void*>(item));
}

bool item_class_table_ready() {
    if (g_base == 0) return false;
    uint8_t* base = *reinterpret_cast<uint8_t**>(
        *reinterpret_cast<void**>(g_base + G_ITEMCLASS_DATA_GOT_VMA));
    uint8_t* size_ptr = *reinterpret_cast<uint8_t**>(g_base + G_ITEMCLASS_SIZE_GOT_VMA);
    return base != nullptr && size_ptr != nullptr && *size_ptr != 0;
}

bool item_is_backpack_category(int category) {
    if (category < 0 || category > item_category_max_current() || !item_class_table_ready()) return false;
    const auto* record = static_cast<const uint8_t*>(item_class_record(
        static_cast<uint16_t>(category)));
    return record != nullptr && record[2] == 0x1F;
}

int item_use_type(int category) {
    if (category < 0 || category > item_category_max_current() || !item_class_table_ready()) return -1;
    const auto* record = static_cast<const uint8_t*>(item_class_record(
        static_cast<uint16_t>(category)));
    return record != nullptr ? record[2] : -1;
}

contracts::QolItemCountEncoding item_count_encoding_for_category(int category) {
    if (category < 0 || category > item_category_max_current()) {
        return contracts::QolItemCountEncoding::kUnknown;
    }
    const auto* record = static_cast<const uint8_t*>(item_class_record(
        static_cast<uint16_t>(category)));
    if (record == nullptr) return contracts::QolItemCountEncoding::kUnknown;
    return (record[6] & 1) != 0
        ? contracts::QolItemCountEncoding::kEncoded
        : contracts::QolItemCountEncoding::kNotEncoded;
}

int equip_desc_role_type() {
    if (g_base == 0) return -1;
    return *reinterpret_cast<const uint8_t*>(g_base + G_UIEQUIP_DESC_TYPE_VMA);
}

bool item_equip_primitives_ready() {
    return item_is_real_equip_resolved() && item_equip_level_resolved();
}

bool item_is_real_equip_resolved() {
    return fn_item_is_real_equip != nullptr;
}

bool item_equip_level_resolved() {
    return fn_item_get_equip_level != nullptr;
}

bool item_is_real_equip(const void* item) {
    return fn_item_is_real_equip != nullptr && item != nullptr &&
           fn_item_is_real_equip(const_cast<void*>(item)) != 0;
}

int item_equip_level(const void* item) {
    if (fn_item_get_equip_level == nullptr || item == nullptr) return 0;
    return fn_item_get_equip_level(const_cast<void*>(item));
}

int item_is_enchant_scroll(int category) {
    if (category < 0 || fn_is_enchant_scroll == nullptr) return -1;
    return fn_is_enchant_scroll(category) != 0 ? 1 : 0;
}

int item_is_mercenary_seal(int category) {
    if (category < 0 || fn_is_mercenary_seal == nullptr) return -1;
    return fn_is_mercenary_seal(category) != 0 ? 1 : 0;
}

int item_is_usable(int category) {
    if (category < 0 || fn_is_use == nullptr) return -1;
    return fn_is_use(category) != 0 ? 1 : 0;
}

}  // namespace qol::game
