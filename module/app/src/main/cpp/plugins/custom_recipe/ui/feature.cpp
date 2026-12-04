#include "feature.h"

#include "contracts/log_domain.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "../../../contracts/plugin.h"
#include "../../../contracts/ui.h"

namespace qol::features::custom_recipe::ui {

namespace {

std::atomic<int> g_verify_log_budget{16};
const contracts::QolHostSdk* g_sdk = nullptr;
const contracts::ItemFactsApi* g_item_facts = nullptr;
const contracts::CraftFactsApi* g_craft_facts = nullptr;
const contracts::QolCraftUiWritePort* g_write_port = nullptr;
const contracts::QolCustomRecipeWritePort* g_recipe_write_port = nullptr;
thread_local int32_t t_current_text_scope = 0;

}  // namespace

void set_context(const contracts::PluginContext& ctx) {
    g_sdk = ctx.sdk;
}

const contracts::QolHostSdk* host_sdk() { return g_sdk; }

void set_item_facts(const contracts::ItemFactsApi* facts) { g_item_facts = facts; }

void set_craft_facts(const contracts::CraftFactsApi* facts) { g_craft_facts = facts; }

void set_write_port(const contracts::QolCraftUiWritePort* port) { g_write_port = port; }

void set_recipe_write_port(const contracts::QolCustomRecipeWritePort* port) {
    g_recipe_write_port = port;
}

const contracts::QolCraftUiWritePort* write_port() { return g_write_port; }

const contracts::ItemFactsApi* item_facts() { return g_item_facts; }

void log_message(int32_t level, const char* format, ...) {
    if (g_sdk == nullptr || g_sdk->log.write == nullptr || format == nullptr) return;
    char message[contracts::kMessageCap + 1]{};
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (length <= 0) return;
    const uint32_t size = static_cast<uint32_t>(length) >= contracts::kMessageCap
                              ? contracts::kMessageCap
                              : static_cast<uint32_t>(length);
    (void)g_sdk->log.write(level, static_cast<int32_t>(QolDomain::kCustomRecipe),
                          "plugins/custom_recipe/ui", message, size);
}

bool craft_set_mix_type(uint32_t mix_type) {
    if (g_write_port == nullptr || g_write_port->set_mix_type == nullptr) return false;
    return contracts::succeeded(g_write_port->set_mix_type(mix_type));
}

uint32_t craft_mix_type() {
    uint32_t value = 0;
    if (g_craft_facts != nullptr && g_craft_facts->read.mix_type != nullptr) {
        (void)g_craft_facts->read.mix_type(&value);
    }
    return value;
}

int64_t craft_ui_type() {
    uint32_t value = 0;
    if (g_craft_facts == nullptr || g_craft_facts->read.ui_type == nullptr ||
        g_craft_facts->read.ui_type(&value).ok != kQolOk) {
        return -1;
    }
    return static_cast<int64_t>(value);
}

int64_t craft_selected_recipe_at(int64_t type) {
    int64_t value = -1;
    if (g_craft_facts != nullptr && g_craft_facts->read_only.selected_recipe != nullptr &&
        type >= 0 && type <= 4) {
        (void)g_craft_facts->read_only.selected_recipe(static_cast<int32_t>(type), &value);
    }
    return value;
}

void craft_set_selected_recipe_at(int64_t type, int64_t value) {
    if (g_write_port != nullptr && g_write_port->set_selected_recipe != nullptr && type >= 0 &&
        type <= 4) {
        (void)g_write_port->set_selected_recipe(static_cast<int32_t>(type), value);
    }
}

int64_t craft_selected_stuff_index() {
    int64_t value = -1;
    if (g_craft_facts != nullptr && g_craft_facts->read.selected_stuff_index != nullptr) {
        (void)g_craft_facts->read.selected_stuff_index(&value);
    }
    return value;
}

contracts::QolItemHandle craft_selected_inventory_item() {
    contracts::QolItemHandle item = contracts::kInvalidItemHandle;
    if (g_craft_facts != nullptr && g_craft_facts->read_only.selected_inventory_item != nullptr) {
        (void)g_craft_facts->read_only.selected_inventory_item(&item);
    }
    return item;
}

contracts::QolItemHandle craft_target_slot_item() {
    contracts::QolItemHandle item = contracts::kInvalidItemHandle;
    (void)craft_read_target_slot_item(&item);
    return item;
}

QolResult craft_read_target_slot_item(contracts::QolItemHandle* out_item) {
    if (out_item == nullptr) {
        return qol::contracts::error(kQolErrInvalidArgument, "null target slot output", 23);
    }
    *out_item = contracts::kInvalidItemHandle;
    if (g_craft_facts == nullptr || g_craft_facts->read_only.target_slot_item == nullptr) {
        return qol::contracts::error(kQolErrNotReady, "target slot facts unavailable", 29);
    }
    return g_craft_facts->read_only.target_slot_item(out_item);
}

void craft_set_target_slot_item(contracts::QolItemHandle item) {
    if (g_write_port != nullptr && g_write_port->set_target_slot_item != nullptr) {
        (void)g_write_port->set_target_slot_item(item);
    }
}

void craft_set_cost_zero() {
    if (g_write_port != nullptr && g_write_port->set_cost_zero != nullptr) {
        (void)g_write_port->set_cost_zero();
    }
}

void craft_desc_set_off() {
    if (g_recipe_write_port != nullptr && g_recipe_write_port->description_set_off != nullptr) {
        (void)g_recipe_write_port->description_set_off();
    }
}

bool craft_delegate_start_mix(uint32_t mix_type) {
    if (g_write_port == nullptr || g_write_port->delegate_start_mix == nullptr) return false;
    return contracts::succeeded(g_write_port->delegate_start_mix(mix_type));
}

bool craft_delegate_start_mix_with_cost(uint32_t mix_type, int64_t cost) {
    if (g_write_port == nullptr || g_write_port->delegate_start_mix_with_cost == nullptr) {
        return false;
    }
    return contracts::succeeded(g_write_port->delegate_start_mix_with_cost(mix_type, cost));
}

contracts::QolItemHandle craft_stuff_item(size_t index) {
    contracts::QolItemHandle item = contracts::kInvalidItemHandle;
    if (g_craft_facts != nullptr && g_craft_facts->read.stuff_item != nullptr &&
        index < kStuffSlotCount) {
        (void)g_craft_facts->read.stuff_item(static_cast<uint32_t>(index), &item);
    }
    return item;
}

bool craft_stuff_slot_available(size_t index) {
    int32_t available = 0;
    if (g_craft_facts != nullptr && g_craft_facts->read_only.stuff_slot_available != nullptr &&
        index < kStuffSlotCount) {
        return g_craft_facts->read_only.stuff_slot_available(
                   static_cast<uint32_t>(index), &available).ok == kQolOk && available != 0;
    }
    return false;
}

int craft_category_held_count(uint16_t category) {
    int32_t value = 0;
    if (g_craft_facts != nullptr && g_craft_facts->read.category_held_count != nullptr &&
        g_craft_facts->read.category_held_count(category, &value).ok == kQolOk) {
        return value;
    }
    return 0;
}

int craft_character_level() {
    int32_t value = 0;
    if (g_craft_facts != nullptr && g_craft_facts->read.character_level != nullptr &&
        g_craft_facts->read.character_level(&value).ok == kQolOk) {
        return value;
    }
    return 0;
}

QolResult craft_read_stuff_categories(uint16_t out[kStuffSlotCount]) {
    if (out == nullptr) return qol::contracts::error(kQolErrInvalidArgument, "null output", 11);
    for (size_t i = 0; i < kStuffSlotCount; ++i) out[i] = 0;
    if (g_craft_facts == nullptr || g_craft_facts->read.stuff_item == nullptr) {
        return qol::contracts::error(kQolErrNotReady, "craft stuff facts unavailable", 29);
    }
    for (size_t i = 0; i < kStuffSlotCount; ++i) {
        contracts::QolItemHandle handle = contracts::kInvalidItemHandle;
        const QolResult read =
            g_craft_facts->read.stuff_item(static_cast<uint32_t>(i), &handle);
        if (read.ok != kQolOk) {
            log_message(kLogWarn, "craft stuff read failed index=%zu result=%d", i, read.code);
            return read;
        }
        // 合法空槽：控件存在但槽内无物品 → handle 的 slot 与 generation 必须**同时**为 0。
        if (handle.slot == 0 && handle.generation == 0) {
            out[i] = 0;
            continue;
        }
        if (handle.slot == 0 || handle.generation == 0) {
            // 半无效 handle（任一为 0 另一非 0）属畸形身份：绝不当作空槽。
            log_message(kLogWarn, "craft stuff malformed handle index=%zu slot=%u generation=%u", i,
                        handle.slot, handle.generation);
            return qol::contracts::error(kQolErrInvalidArgument, "malformed item handle", 21);
        }
        if (g_item_facts == nullptr || g_item_facts->category == nullptr) {
            log_message(kLogWarn,
                        "craft item category facts unavailable index=%zu reason=facts_unavailable",
                        i);
            return qol::contracts::error(kQolErrNotReady, "item category facts unavailable", 31);
        }
        int32_t category = 0;
        const QolResult category_result = g_item_facts->category(handle, &category);
        if (category_result.ok != kQolOk) {
            log_message(kLogWarn,
                        "craft item category read failed index=%zu result=%d handle=%u/%u", i,
                        category_result.code, handle.slot, handle.generation);
            return category_result;
        }
        if (category <= 0 || category > 0xFFFF) {
            // 非空对象但类别不可知：绝不当作空槽 0。
            log_message(kLogWarn, "craft item category out of range index=%zu category=%d", i,
                        category);
            return qol::contracts::error(kQolErrInternal, "item category out of range", 26);
        }
        out[i] = static_cast<uint16_t>(category);
    }
    return qol::contracts::ok();
}

void craft_write_stuff_need(size_t index, uint16_t category, uint16_t count) {
    if (g_sdk == nullptr || g_sdk->commands.post_typed == nullptr) return;
    contracts::CraftWriteStuffNeedPayload payload{
        static_cast<uint32_t>(index), static_cast<int32_t>(category), static_cast<int32_t>(count)};
    contracts::QolCommandTicket ticket = 0;
    (void)g_sdk->commands.post_typed(contracts::kCraftWriteStuffNeedHandlerId, &payload,
                                     sizeof(payload), &ticket);
}

void craft_set_stuff_item(size_t index, contracts::QolItemHandle item) {
    if (g_sdk == nullptr || g_sdk->commands.post_typed == nullptr) return;
    contracts::CraftSetStuffItemPayload payload{static_cast<uint32_t>(index), item};
    contracts::QolCommandTicket ticket = 0;
    (void)g_sdk->commands.post_typed(contracts::kCraftSetStuffItemHandlerId, &payload,
                                     sizeof(payload), &ticket);
}

void craft_select_first_empty_stuff_slot() {
    if (g_write_port != nullptr && g_write_port->select_first_empty_stuff_slot != nullptr) {
        int32_t ignored = -1;
        (void)g_write_port->select_first_empty_stuff_slot(&ignored);
    }
}

void craft_reset_stuff_item_control() {
    if (g_write_port != nullptr && g_write_port->reset_stuff_item_control != nullptr) {
        (void)g_write_port->reset_stuff_item_control();
    }
}

void craft_refresh_inventory_items() {
    if (g_write_port != nullptr && g_write_port->refresh_inventory_items != nullptr) {
        (void)g_write_port->refresh_inventory_items();
    }
}

bool craft_read_current_bag(int32_t* out) {
    if (g_write_port == nullptr || g_write_port->read_current_bag == nullptr || out == nullptr) {
        return false;
    }
    return contracts::succeeded(g_write_port->read_current_bag(out));
}

bool craft_set_current_bag(int32_t bag) {
    if (g_write_port == nullptr || g_write_port->set_current_bag == nullptr) return false;
    return contracts::succeeded(g_write_port->set_current_bag(bag));
}

void craft_refresh_inventory_preserving_bag() {
    int32_t saved = -1;
    if (!craft_read_current_bag(&saved) || saved < 0) {
        craft_refresh_inventory_items();  // 读不到袋：退化为直接刷新
        return;
    }
    craft_refresh_inventory_items();
    craft_set_current_bag(saved);
    int32_t now = -1;
    if (craft_read_current_bag(&now) && now != saved) {
        // 刷新的重置未被写回完全恢复：再刷新一次让选中袋内容与数量同步。
        craft_refresh_inventory_items();
    }
}

void craft_init_mixing_state() {
    if (g_write_port != nullptr && g_write_port->init_mixing_state != nullptr) {
        (void)g_write_port->init_mixing_state();
    }
}

void craft_set_ui_type(int64_t type) {
    if (g_write_port != nullptr && g_write_port->set_ui_type != nullptr) {
        (void)g_write_port->set_ui_type(type);
    }
}

void craft_play_sound(int16_t sound_id) {
    if (g_write_port != nullptr && g_write_port->play_sound != nullptr) {
        (void)g_write_port->play_sound(sound_id);
    }
}

void craft_show_text(uint32_t text_id) {
    if (g_write_port != nullptr && g_write_port->show_text != nullptr) {
        (void)g_write_port->show_text(text_id);
    }
}

bool craft_show_yesno(uint32_t text_id, contracts::QolCraftPopupCallback ok,
                      contracts::QolCraftPopupCallback cancel) {
    // 两个回调都必须有效（adapter 契约：任一为空即 InvalidArgument，弹窗不会创建）；
    // 失败时补一条事实日志（保留原始错误码），由调用方决定提示与 pending 收尾。
    if (g_write_port == nullptr || g_write_port->show_yesno_from_text == nullptr) {
        log_message(kLogWarn, "craft yesno unavailable text=%u reason=no_write_port", text_id);
        return false;
    }
    if (ok == nullptr || cancel == nullptr) {
        log_message(kLogWarn, "craft yesno rejected text=%u reason=null_callback ok=%d cancel=%d",
                    text_id, ok != nullptr ? 1 : 0, cancel != nullptr ? 1 : 0);
        return false;
    }
    const QolResult result = g_write_port->show_yesno_from_text(text_id, ok, cancel);
    if (result.ok != kQolOk) {
        log_message(kLogWarn,
                    "craft yesno failed text=%u result=%d reason=show_yesno_failed", text_id,
                    result.code);
        return false;
    }
    return true;
}

int craft_panel_state() {
    int32_t value = 0;
    if (g_craft_facts != nullptr && g_craft_facts->read.panel_state != nullptr) {
        (void)g_craft_facts->read.panel_state(&value);
    }
    return value;
}

bool craft_prepare_page_recipe_list(uint32_t visible, uint32_t* out_text_ids,
                                    uint32_t capacity) {
    if (g_write_port == nullptr || g_write_port->prepare_page_recipe_list == nullptr ||
        out_text_ids == nullptr || capacity == 0) {
        return false;
    }
    return contracts::succeeded(
        g_write_port->prepare_page_recipe_list(visible, out_text_ids, capacity));
}

bool craft_toggle_page_recipe_list() {
    if (g_write_port == nullptr || g_write_port->toggle_page_recipe_list == nullptr) {
        return false;
    }
    return contracts::succeeded(g_write_port->toggle_page_recipe_list());
}

bool craft_set_page_recipe_list_open(bool open) {
    if (g_write_port == nullptr || g_write_port->set_page_recipe_list_open == nullptr) {
        return false;
    }
    return contracts::succeeded(g_write_port->set_page_recipe_list_open(open ? 1 : 0));
}

bool craft_page_recipe_list_is_open() {
    if (g_write_port == nullptr || g_write_port->page_recipe_list_is_open == nullptr) {
        return false;
    }
    uint8_t open = 0;
    if (!contracts::succeeded(g_write_port->page_recipe_list_is_open(&open))) return false;
    return open != 0;
}

bool craft_page_recipe_row_index(void* control, int32_t* out_index) {
    if (g_write_port == nullptr || g_write_port->page_recipe_row_index == nullptr ||
        control == nullptr || out_index == nullptr) {
        return false;
    }
    return contracts::succeeded(g_write_port->page_recipe_row_index(control, out_index));
}

void craft_end_page_recipe_list() {
    if (g_write_port == nullptr || g_write_port->end_page_recipe_list == nullptr) return;
    (void)g_write_port->end_page_recipe_list();
}

bool craft_set_upgrade_material_slot(uint32_t item_id, uint16_t need) {
    if (g_write_port == nullptr || g_write_port->set_upgrade_material_slot == nullptr) {
        return false;
    }
    return contracts::succeeded(g_write_port->set_upgrade_material_slot(item_id, need));
}

uint32_t craft_stuff_slot_count() {
    uint32_t value = 0;
    if (g_craft_facts != nullptr && g_craft_facts->read_only.stuff_slot_count != nullptr) {
        (void)g_craft_facts->read_only.stuff_slot_count(&value);
    }
    return value;
}

TextScopeGuard::TextScopeGuard(int32_t scope)
    : sdk_(g_sdk), previous_scope_(t_current_text_scope), pushed_(false) {
    if (sdk_ == nullptr || sdk_->text_scope.push == nullptr || sdk_->text_scope.pop == nullptr) {
        return;
    }
    const int32_t host_scope = scope >= 0 && scope <= 4 ? scope : 0;
    pushed_ = sdk_->text_scope.push(host_scope).ok == kQolOk;
    if (pushed_) t_current_text_scope = scope;
}

TextScopeGuard::~TextScopeGuard() {
    if (pushed_ && sdk_ != nullptr && sdk_->text_scope.pop != nullptr) {
        (void)sdk_->text_scope.pop();
    }
    t_current_text_scope = previous_scope_;
}

bool log_budget_take() {
    return g_verify_log_budget.fetch_sub(1) > 0;
}

void finish_three_slot_craft() {
    craft_init_mixing_state();
    craft_reset_stuff_item_control();
    craft_refresh_inventory_preserving_bag();
    craft_play_sound(kSoundCraftSuccess);
    craft_show_text(kTextCraftSuccess);
}

void select_on_view_enter() {
    if (craft_ui_type() != 1) return;
    if (craft_panel_state() == 0) return;
    craft_select_first_empty_stuff_slot();
}

void reset_stuff_and_refresh() {
    // 清空填入格 → 刷新背包网格。
    // `UIMix_ResetStuffItemControl` 已被本模块以函数入口 hook 接管（补「清空后选中第一个
    // 空格」，见 reset_stuff_execute），所以这里调完就会自动恢复选中落点。
    // 刷新用保留袋版本：原生 RefreshInvenItem 会把袋签重置回原版袋 0。
    craft_reset_stuff_item_control();
    craft_refresh_inventory_preserving_bag();
}

bool is_stuff_ctrl(void* ctrl) {
    if (ctrl == nullptr || g_sdk == nullptr || g_sdk->ui == nullptr) return false;
    constexpr size_t required_size = offsetof(contracts::QolUiAdapter, craft_stuff_slot_index) +
                                     sizeof(contracts::QolUiAdapter::craft_stuff_slot_index);
    if (g_sdk->ui->size < required_size || g_sdk->ui->major != contracts::kUiAdapterMajor ||
        g_sdk->ui->craft_stuff_slot_index == nullptr) return false;
    int32_t slot = -1;
    return g_sdk->ui->craft_stuff_slot_index(ctrl, &slot).ok == kQolOk &&
           slot >= 0 && slot < static_cast<int32_t>(kStuffSlotCount);
}

int32_t current_text_scope() { return t_current_text_scope; }

}  // namespace qol::features::custom_recipe::ui
