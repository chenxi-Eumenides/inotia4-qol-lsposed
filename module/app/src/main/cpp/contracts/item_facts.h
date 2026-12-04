#pragma once

#include <cstdint>

#include "game_ports/item_port.h"
#include "item_type.h"
#include "result.h"
#include "sell_price.h"
#include "version.h"

namespace qol::contracts {

constexpr const char* kItemFactsCapabilityId = "item.facts";
constexpr QolVersion kItemFactsVersion{4, 1};
constexpr uint16_t kItemFactsVersionMajor = kItemFactsVersion.major;
constexpr uint16_t kItemFactsVersionMinor = kItemFactsVersion.minor;

using ItemFactsCategoryFn = QolResult (*)(QolItemHandle item, int32_t* out_category);
using ItemFactsItemTypeFn = QolResult (*)(QolItemHandle item, QolItemType* out_type);
using ItemFactsIsNoSellFn = QolResult (*)(int32_t category, int32_t* out_value);
using ItemFactsSellPriceFn = QolResult (*)(QolItemHandle item, int64_t* out_price);
using ItemFactsCumulateCountFn = QolResult (*)(QolItemHandle item, int32_t* out_count);
using ItemFactsViewFn = QolResult (*)(QolItemHandle item, QolItemInventoryView* out_view);
using ItemFactsEffectiveCountFn = QolResult (*)(QolItemHandle item, int32_t* out_count);
using ItemFactsCountLimitFn = QolResult (*)(QolItemHandle item, uint32_t* out_limit);
using ItemFactsCountEncodingFn = QolResult (*)(QolItemHandle item,
                                                QolItemCountEncoding* out_encoding);
using ItemFactsQuoteFn = QolResult (*)(QolItemHandle item, uint32_t sale_path,
                                       struct QolSaleQuote* out);
// 按 ITEMDATABASE 下标读取静态名称（启动期下发的 kItemName 表），写 NUL 结尾 UTF-8。
using ItemFactsDisplayNameFn = QolResult (*)(int32_t item_id, char* out, uint32_t capacity,
                                             uint32_t* out_len);

using ItemFactsItemRefAtFn = QolResult (*)(int32_t bag, int32_t slot,
                                           QolInventoryItemRef* out);
using ItemFactsPhysicalItemAtFn = QolResult (*)(int32_t bag, int32_t slot,
                                                QolItemHandle* out_item);
using ItemFactsDetailItemContextFn = QolResult (*)(QolItemDetailContext* out_context);
using ItemFactsMoneyFn = QolResult (*)(int64_t* out_money);

struct ItemFactsApi {
    uint32_t struct_size;
    ItemFactsCategoryFn category;
    ItemFactsItemTypeFn item_type;
    ItemFactsIsNoSellFn is_no_sell;
    ItemFactsSellPriceFn sell_price;
    ItemFactsCumulateCountFn cumulate_count;
    ItemFactsItemRefAtFn item_ref_at;
    ItemFactsPhysicalItemAtFn physical_item_at;
    ItemFactsDetailItemContextFn detail_item_context;
    ItemFactsMoneyFn money;
    ItemFactsViewFn view;
    ItemFactsEffectiveCountFn effective_count;
    ItemFactsCountLimitFn count_limit;
    ItemFactsCountEncodingFn count_encoding;
    ItemFactsQuoteFn quote;
    ItemFactsDisplayNameFn display_name;
};

inline bool item_facts_api_size_valid(const ItemFactsApi* api) {
    constexpr uint32_t kLegacySize = static_cast<uint32_t>(
        offsetof(ItemFactsApi, count_encoding));
    return api != nullptr && api->struct_size >= kLegacySize;
}

inline bool item_facts_api_count_encoding_size_valid(const ItemFactsApi* api) {
    constexpr uint32_t kRequiredSize = static_cast<uint32_t>(
        offsetof(ItemFactsApi, count_encoding) + sizeof(ItemFactsCountEncodingFn));
    return api != nullptr && api->struct_size >= kRequiredSize;
}

inline bool item_facts_api_quote_size_valid(const ItemFactsApi* api) {
    constexpr uint32_t kRequiredSize = static_cast<uint32_t>(
        offsetof(ItemFactsApi, quote) + sizeof(ItemFactsQuoteFn));
    return api != nullptr && api->struct_size >= kRequiredSize;
}

}  // namespace qol::contracts
