#include "response.h"

#include <cstring>
#include <cstdlib>
#include <string>

#include "contracts/item_display_name.h"

#include "json_lite.h"

namespace qol::features::core_item {
namespace {

using contracts::QolItemStaticTextKind;

// 组装 JSON 对象正文；调用方按迁移前字段顺序逐项写入。
struct Obj {
    std::string body;
    bool first = true;

    void key(const char* name) {
        if (!first) body += ",";
        first = false;
        body += "\"";
        body += name;
        body += "\":";
    }
    void integer(const char* name, long long value) {
        key(name);
        body += std::to_string(value);
    }
    void boolean(const char* name, bool value) {
        key(name);
        body += value ? "true" : "false";
    }
    void null_value(const char* name) {
        key(name);
        body += "null";
    }
    // escaped 为 JSON 已转义、不含外层引号的文本；nullptr → null。
    void text(const char* name, const char* escaped) {
        key(name);
        if (escaped == nullptr) {
            body += "null";
        } else {
            body += "\"";
            body += escaped;
            body += "\"";
        }
    }
    void raw(const char* name, const std::string& json) {
        key(name);
        body += json;
    }
    std::string object() const { return "{" + body + "}"; }
};

const char* static_text(const contracts::QolItemPort* port, QolItemStaticTextKind kind, int32_t id) {
    if (port == nullptr || port->read.static_text == nullptr) return nullptr;
    const char* text = nullptr;
    if (!contracts::succeeded(port->read.static_text(static_cast<int32_t>(kind), id, &text))) {
        return nullptr;
    }
    return text;
}

bool int_of(const JsonValue& value, long long* out) { return value.as_int(out); }

bool member_int(const JsonValue& object, const char* key, long long* out) {
    const JsonValue* value = object.find(key);
    return value != nullptr && value->as_int(out);
}

bool member_bool(const JsonValue& object, const char* key, bool* out) {
    const JsonValue* value = object.find(key);
    return value != nullptr && value->as_bool(out);
}

// 迁移前 rarityTierName（StaticData.kt）：GetRarity 0-4 → 白/绿/蓝/黄/紫。
const char* rarity_tier(long long rarity) {
    switch (rarity) {
        case 0: return "白";
        case 1: return "绿";
        case 2: return "蓝";
        case 3: return "黄";
        case 4: return "紫";
        default: return "";
    }
}

// magic_rate 显示 = 原始值/100（110 → 1.1）；org.json 对整数倍输出 "0"。
std::string magic_rate_text(long long value) {
    const long long integer = value / 100;
    const long long remainder = value % 100;
    if (remainder == 0) return std::to_string(integer);
    if (remainder % 10 == 0) {
        return std::to_string(integer) + "." + static_cast<char>('0' + remainder / 10);
    }
    std::string fraction = std::to_string(remainder);
    if (fraction.size() == 1) fraction = "0" + fraction;
    return std::to_string(integer) + "." + fraction;
}

std::string option_list(const JsonValue& item, const contracts::QolItemPort* port, int64_t type) {
    const JsonValue* ids = item.find("option_ids");
    if (ids == nullptr || ids->type != JsonValue::Type::kArray) return "[]";
    const JsonValue* types = item.find("option_types");
    const JsonValue* values = item.find("options");
    std::string out = "[";
    bool first = true;
    for (size_t i = 0; i < ids->items.size(); ++i) {
        long long id = -1;
        if (!ids->items[i].as_int(&id) || id < 0) continue;
        long long option_type = 0;
        if (types != nullptr && types->type == JsonValue::Type::kArray &&
            i < types->items.size()) {
            (void)types->items[i].as_int(&option_type);
        }
        if (option_type != type) continue;
        long long value = 0;
        if (values != nullptr && values->type == JsonValue::Type::kArray &&
            i < values->items.size()) {
            (void)values->items[i].as_int(&value);
        }
        if (!first) out += ",";
        first = false;
        const char* name = static_text(port, QolItemStaticTextKind::kOptionName,
                                       static_cast<int32_t>(id));
        const char* percent_text = static_text(port, QolItemStaticTextKind::kItemOptionPercent,
                                               static_cast<int32_t>(id));
        const bool percent = percent_text != nullptr && percent_text[0] == '1';
        Obj entry;
        entry.integer("id", id);
        entry.text("name", name == nullptr || name[0] == '\0' ? "未知" : name);
        entry.integer("value", value);
        entry.boolean("percent", percent);
        out += entry.object();
    }
    out += "]";
    return out;
}

std::string enchant_entries(const JsonValue& item, const contracts::QolItemPort* port) {
    std::string out = "[";
    bool first = true;
    long long variant = 0;
    (void)member_int(item, "variant", &variant);
    if (variant != 3) {
        out += "]";
        return out;
    }
    long long id = 0;
    long long level = 0;
    (void)id;
    (void)level;
    const JsonValue* ids = item.find("option_ids");
    const JsonValue* types = item.find("option_types");
    const JsonValue* values = item.find("options");
    if (ids != nullptr && ids->type == JsonValue::Type::kArray) {
        for (size_t i = 0; i < ids->items.size(); ++i) {
            long long option_id = -1;
            long long option_type = 0;
            long long option_value = 0;
            if (!ids->items[i].as_int(&option_id) || option_id < 0 || types == nullptr ||
                types->type != JsonValue::Type::kArray || i >= types->items.size() ||
                !types->items[i].as_int(&option_type) || option_type != 2) continue;
            if (values != nullptr && values->type == JsonValue::Type::kArray &&
                i < values->items.size()) (void)values->items[i].as_int(&option_value);
            if (!first) out += ",";
            first = false;
            const int32_t option_id_value = static_cast<int32_t>(option_id);
            const char* percent_text =
                static_text(port, QolItemStaticTextKind::kItemOptionPercent, option_id_value);
            const bool percent = percent_text != nullptr && percent_text[0] == '1';
            Obj entry;
            entry.integer("id", option_id);
            entry.integer("value", option_value);
            entry.boolean("percent", percent);
            const char* effect = static_text(port, QolItemStaticTextKind::kOptionName,
                                             option_id_value);
            entry.text("effect", effect == nullptr || effect[0] == '\0' ? "未知" : effect);
            out += entry.object();
        }
    }
    out += "]";
    return out;
}

// 迁移前 NameInjectorCore.restructureItem 的字段顺序与取值。
std::string enrich_item(const JsonValue& item, const contracts::QolItemPort* port) {
    long long category = -1;
    const bool has_category = member_int(item, "category", &category);

    Obj out;
    long long slot = 0;
    if (member_int(item, "slot", &slot)) out.integer("slot", slot); else out.null_value("slot");

    const char* base_name = has_category
                                ? static_text(port, QolItemStaticTextKind::kItemName,
                                              static_cast<int32_t>(category))
                                : nullptr;
    if (base_name != nullptr) {
        const char* prefix = "";
        long long name_raw_rarity = -1;
        if (member_int(item, "raw_rarity", &name_raw_rarity)) {
            long long name_variant = 0;
            (void)member_int(item, "variant", &name_variant);
            const char* class_text = static_text(port, QolItemStaticTextKind::kItemPrefixClass,
                                                 static_cast<int32_t>(category));
            const int class_bits = class_text == nullptr ? 0 : std::atoi(class_text);
            prefix = contracts::item_rarity_prefix(contracts::item_prefix_table_for_series(static_cast<int>(name_variant)), class_bits,
                                                   static_cast<int>(name_raw_rarity));
        }
        const std::string name = std::string(prefix) + base_name;
        out.text("name", name.c_str());
    } else {
        out.null_value("name");
    }

    if (has_category) out.integer("category", category); else out.null_value("category");

    long long count = 0;
    if (member_int(item, "count", &count)) out.integer("count", count); else out.null_value("count");

    const char* item_type = has_category
                                ? static_text(port, QolItemStaticTextKind::kItemType,
                                              static_cast<int32_t>(category))
                                : nullptr;
    out.text("item_type", item_type == nullptr ? "consumable" : item_type);
    out.text("position", has_category ? static_text(port, QolItemStaticTextKind::kItemClassName,
                                                     static_cast<int32_t>(category)) : nullptr);

    long long need_level = 0;
    if (member_int(item, "need_level", &need_level)) {
        out.integer("need_level", need_level < 0 ? 0 : need_level);
    } else {
        out.integer("need_level", 0);
    }

    long long rarity = 0;
    const bool has_rarity = member_int(item, "rarity", &rarity);
    if (has_rarity) out.integer("rarity", rarity); else out.null_value("rarity");

    if (has_rarity) {
        const char* tier = rarity_tier(rarity);
        out.text("rarity_tier", tier[0] == '\0' ? nullptr : tier);
    } else {
        out.null_value("rarity_tier");
    }

    long long raw_rarity = 0;
    const bool has_raw_rarity = member_int(item, "raw_rarity", &raw_rarity);
    if (has_raw_rarity) out.integer("prefix", raw_rarity);
    else out.null_value("prefix");
    int class_bits = 0;
    if (has_category) {
        const char* class_text = static_text(port, QolItemStaticTextKind::kItemPrefixClass,
                                             static_cast<int32_t>(category));
        if (class_text != nullptr) class_bits = std::atoi(class_text);
    }
    long long variant = 0;
    (void)member_int(item, "variant", &variant);
    out.text("prefix_tier", has_raw_rarity
                            ? contracts::item_rarity_prefix(contracts::item_prefix_table_for_series(static_cast<int>(variant)), class_bits,
                                                            static_cast<int>(raw_rarity))
                            : "");

    Obj base;
    long long damage = 0;
    if (member_int(item, "damage", &damage)) base.integer("damage", damage); else base.null_value("damage");
    long long defense = 0;
    if (member_int(item, "defense", &defense)) base.integer("defense", defense); else base.null_value("defense");
    long long magic_rate = 0;
    if (member_int(item, "magic_rate", &magic_rate)) {
        base.raw("magic_rate", magic_rate_text(magic_rate));
    } else {
        base.null_value("magic_rate");
    }
    out.raw("base", base.object());

    out.raw("bonus", option_list(item, port, 0));

    Obj gem;
    long long socket_total = 0;
    if (member_int(item, "socket_total", &socket_total)) gem.integer("total_slots", socket_total);
    else gem.null_value("total_slots");
    gem.raw("slots", option_list(item, port, 1));
    out.raw("gem", gem.object());

    Obj chaos;
    bool is_chaos = false;
    member_bool(item, "chaos", &is_chaos);
    chaos.boolean("is_chaos", is_chaos);
    long long chaos_level = 0;
    if (member_int(item, "chaos_level", &chaos_level)) chaos.integer("level", chaos_level); else chaos.null_value("level");
    long long chaos_rate = 0;
    if (member_int(item, "chaos_rate", &chaos_rate)) chaos.integer("rate", chaos_rate); else chaos.null_value("rate");
    out.raw("chaos", chaos.object());

    out.raw("enchant", enchant_entries(item, port));

    return out.object();
}

const JsonValue* bags_of(const JsonValue& root) {
    if (root.type != JsonValue::Type::kObject) return nullptr;
    const JsonValue* bags = root.find("bags");
    if (bags == nullptr || bags->type != JsonValue::Type::kArray) return nullptr;
    return bags;
}

const JsonValue* items_of(const JsonValue& bag) {
    const JsonValue* items = bag.find("items");
    if (items == nullptr || items->type != JsonValue::Type::kArray) return nullptr;
    return items;
}

}  // namespace

bool enrich_item_value(const JsonValue& item, const contracts::QolItemPort* port,
                       std::string* out) {
    if (out == nullptr || item.type != JsonValue::Type::kObject) return false;
    *out = enrich_item(item, port);
    return true;
}

bool enrich_inventory(const char* json, uint32_t size, const contracts::QolItemPort* port,
                      std::string* out) {
    if (out == nullptr) return false;
    JsonValue root;
    if (!json_parse(json, size, &root)) return false;
    const JsonValue* bags = bags_of(root);
    if (bags == nullptr) return false;

    std::string result = "{\"bags\":[";
    bool first_bag = true;
    for (const JsonValue& bag : bags->items) {
        if (!first_bag) result += ",";
        first_bag = false;
        long long bag_id = -1;
        (void)member_int(bag, "bag", &bag_id);
        result += "{\"bag\":" + std::to_string(bag_id) + ",\"items\":[";
        const JsonValue* items = items_of(bag);
        if (items != nullptr) {
            bool first_item = true;
            for (const JsonValue& item : items->items) {
                if (!first_item) result += ",";
                first_item = false;
                result += enrich_item(item, port);
            }
        }
        long long capacity = 16;
        (void)member_int(bag, "capacity", &capacity);
        long long occupied_slots = 0;
        (void)member_int(bag, "occupied_slots", &occupied_slots);
        result += "],\"capacity\":" + std::to_string(capacity) +
                  ",\"occupied_slots\":" + std::to_string(occupied_slots) + "}";
    }
    result += "]}";
    *out = std::move(result);
    return true;
}

}  // namespace qol::features::core_item
