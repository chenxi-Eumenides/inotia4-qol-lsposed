#include "game/access/craft.h"

#include "game/symbols/game_symbols.h"
#include "game/access/game_access.h"
#include "game/access/ui_kit.h"

namespace qol::game {

namespace {

// 覆盖视图页面列表激活标志：prepare 成功置位，end 清除。wrapper 拦截配方行点击时
// 只有激活态才允许把行 0/1 识别为页面入口（craft_page_recipe_row_index 的门禁）。
bool s_page_list_active = false;

// ControlObject 的 show 字段：+0x10 u32（0x30=显示、0x31=隐藏）。ControlObject_SetShow
//（0x9dc28）写该字段、ControlObject_GetShow（0x9dc20）读该字段（反汇编确证）；
// game_symbols.h 未登记该常量，收口在本层。
constexpr size_t kControlObjectShowOffset = 0x10;

// 原生 chrome 备份状态：capture 仅首次执行（s_chrome_captured 防重复），restore 清标志
// 允许下次重新 capture。控件是游戏生命期对象，restore 前逐项 game_memory_accessible
// 校验；面板销毁/重建后的悬垂指针按失配跳过（不写）。
bool s_chrome_captured = false;

struct NativeChromeButton {
    void* control = nullptr;
    UiRect rect{};
    uint32_t show = 0;   // capture 时 [control+0x10] 原始值（0x30/0x31）
    uint32_t active = 0; // capture 时 [control+CO_ACTIVE] 原始值（0x20/0x21）
    void* click = nullptr; // capture 时 *(data + CB_EXECUTE_PROC)
};

struct NativeChromeState {
    NativeChromeButton craft;     // [+0x98] 合成按钮
    NativeChromeButton secondary; // [+0xa0] 副（宝石合成）按钮
    NativeChromeButton arrow;     // [+0x90] 标题右侧箭头按钮
    void* group = nullptr;        // [+0x18] 配方组
    void* scroll = nullptr;       // [+0xa8] 滚动视口
    uint32_t count = 0;           // capture 时 GetCount(group)
    UiRect group_rect{};
    UiRect scroll_rect{};
};

NativeChromeState s_chrome{};

// filled[0..count-1] 中索引最小的未填格；全满或入参异常返回 -1。
// （原 feature/gemcraft/gemcraft_rules.h 的 first_empty_slot，随 gemcraft 归并入本层。）
int first_empty_slot(const bool* filled, int count) {
    if (filled == nullptr || count <= 0) return -1;
    for (int i = 0; i < count; ++i) {
        if (!filled[i]) return i;
    }
    return -1;
}

}  // namespace

void* craft_slot(size_t offset) {
    if (g_uimix == nullptr) return nullptr;
    return *reinterpret_cast<void**>(static_cast<uint8_t*>(g_uimix) + offset);
}

bool craft_set_mix_type(uint32_t mix_type) {
    if (g_uimix == nullptr) return false;
    auto* slot = reinterpret_cast<uint32_t*>(
        static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_MIXTYPE);
    if (!game_memory_accessible(slot, sizeof(*slot), 'w')) return false;
    *slot = mix_type;
    return true;
}

uint32_t craft_mix_type() {
    if (g_uimix == nullptr) return 0;
    return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_MIXTYPE);
}

int64_t craft_ui_type() {
    if (g_uimix == nullptr) return -1;
    return static_cast<int64_t>(
        *reinterpret_cast<uint8_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_TYPE));
}

int64_t craft_get_ui_type() {
    return fn_uimix_get_type != nullptr ? static_cast<int64_t>(fn_uimix_get_type()) : -1;
}

int64_t craft_selected_recipe_at(int64_t type) {
    if (g_uimix == nullptr || type < 0) return 0;
    return *reinterpret_cast<int64_t*>(static_cast<uint8_t*>(g_uimix) +
                                       UIMIX_SLOT_SELECTED_RECIPE_BASE +
                                       static_cast<size_t>(type) * UIMIX_SLOT_SELECTED_RECIPE_STRIDE);
}

void craft_set_selected_recipe_at(int64_t type, int64_t value) {
    if (g_uimix == nullptr || type < 0) return;
    *reinterpret_cast<int64_t*>(static_cast<uint8_t*>(g_uimix) +
                                UIMIX_SLOT_SELECTED_RECIPE_BASE +
                                static_cast<size_t>(type) * UIMIX_SLOT_SELECTED_RECIPE_STRIDE) =
        value;
}

void* craft_target_slot_control() {
    if (g_uimix == nullptr) return nullptr;
    return *reinterpret_cast<void**>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_TARGET_ITEM);
}

void* craft_target_slot_item() {
    void* ctrl = craft_target_slot_control();
    if (ctrl == nullptr || fn_control_item_get_item == nullptr) return nullptr;
    return fn_control_item_get_item(ctrl);
}

void craft_set_target_slot_item(void* item) {
    void* ctrl = craft_target_slot_control();
    if (ctrl == nullptr || fn_control_item_set_item == nullptr) return;
    fn_control_item_set_item(ctrl, item);
}

uint8_t craft_panel_state() {
    if (g_uimix == nullptr) return 0;
    return *reinterpret_cast<uint8_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_STATE);
}

void* craft_stuff_slot_control(size_t index) {
    if (g_uimix == nullptr || fn_control_object_get_child == nullptr) return nullptr;
    void* group =
        *reinterpret_cast<void**>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_STUFF_GROUP);
    if (group == nullptr) return nullptr;
    return fn_control_object_get_child(group, static_cast<uint32_t>(index));
}

void* craft_stuff_item(size_t index) {
    void* ctrl = craft_stuff_slot_control(index);
    if (ctrl == nullptr || fn_control_item_get_item == nullptr) return nullptr;
    return fn_control_item_get_item(ctrl);
}

void craft_set_stuff_item(size_t index, void* item) {
    void* ctrl = craft_stuff_slot_control(index);
    if (ctrl == nullptr || fn_control_item_set_item == nullptr) return;
    fn_control_item_set_item(ctrl, item);
}

int craft_read_stuff_filled(bool out[kCraftStuffSlotCount]) {
    if (out == nullptr) return 0;
    int count = 0;
    for (size_t i = 0; i < kCraftStuffSlotCount; ++i) {
        out[i] = craft_stuff_item(i) != nullptr;
        if (out[i]) ++count;
    }
    return count;
}

int craft_read_stuff_categories(uint16_t out[kCraftStuffSlotCount]) {
    if (out == nullptr) return 0;
    int count = 0;
    for (size_t i = 0; i < kCraftStuffSlotCount; ++i) {
        out[i] = 0;  // 空格 = 0（匹配键的「空」）
        void* item = craft_stuff_item(i);
        if (item == nullptr) continue;
        const uint16_t type_flags =
            *reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(item) + I_TYPE);
        out[i] = static_cast<uint16_t>((type_flags >> I_TYPE_CATEGORY_SHIFT) &
                                       I_TYPE_CATEGORY_MASK);
        ++count;
    }
    return count;
}

int64_t craft_selected_stuff_index() {
    if (g_uimix == nullptr) return -1;
    return *reinterpret_cast<int64_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_SELECTED_STUFF);
}

void craft_select_stuff_slot(int64_t index) {
    if (g_uimix == nullptr) return;
    *reinterpret_cast<int64_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_SELECTED_STUFF) = index;
}

int craft_select_first_empty_stuff_slot() {
    if (g_uimix == nullptr) return -1;
    bool filled[kCraftStuffSlotCount] = {false, false, false};
    craft_read_stuff_filled(filled);
    const int index = first_empty_slot(filled, static_cast<int>(kCraftStuffSlotCount));
    craft_select_stuff_slot(index);
    return index;
}

uint32_t craft_stuff_slot_count() {
    if (g_uimix == nullptr) return 0;
    return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_STUFF_NUM);
}

void craft_write_stuff_need(size_t index, uint16_t need) {
    if (g_uimix == nullptr) return;
    auto* stuff_list =
        *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_STUFF_LIST);
    if (stuff_list == nullptr) return;
    if (index >= craft_stuff_slot_count()) return;
    *reinterpret_cast<uint16_t*>(stuff_list + index * UIMIX_STUFF_ENTRY_SIZE +
                                 UIMIX_STUFF_ENTRY_NEED) = need;
}

void craft_set_cost_zero() {
    if (g_uimix == nullptr) return;
    *reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_COST) = 0;
}

void* craft_selected_inven_item() {
    void* group = craft_slot(UIMIX_SLOT_ITEM_GROUP);
    if (group == nullptr || fn_control_object_get_cursor == nullptr ||
        fn_control_object_get_data == nullptr) {
        return nullptr;
    }
    void* cursor = fn_control_object_get_cursor(group);
    if (cursor == nullptr) return nullptr;
    void* data = fn_control_object_get_data(cursor);
    if (data == nullptr) return nullptr;
    return *reinterpret_cast<void**>(data);
}

void craft_init_mixing_state() {
    if (fn_uimix_init_mixing_state != nullptr) fn_uimix_init_mixing_state();
}

bool craft_delegate_start_mix_with_cost(uint32_t mix_type, int64_t cost) {
    if (g_uimix == nullptr || fn_uimix_start_mix == nullptr ||
        fn_uimix_init_mixing_state == nullptr) {
        return false;
    }
    // 费用由调用方给定时不再经 MIXSYSTEM_GetCost 校验：负值只可能是坏数据，fail-closed。
    if (cost < 0) return false;
    // StartMix 全程只读 [+0x48]，成功链末尾的 InitMixingState 也按该 mixType 重算 stuff 与费用，
    // 本身不还原。若不还原，面板会停在原版宝石配方（12..15）：标题/材料格变回该配方，
    // 后续放料按原版 CheckMixture 校验，无法继续填入其他宝石。调用前 mixType 是模块
    // 「合成」注入记录，委托结束后恢复并按其记录重算（StartMix 已按原版配方 Init 过一次）。
    const uint32_t restore_mix_type = craft_mix_type();
    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_MIXTYPE) = mix_type;
    *reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_COST) =
        static_cast<uint64_t>(cost);
    fn_uimix_start_mix();
    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_MIXTYPE) =
        restore_mix_type;
    craft_init_mixing_state();
    return true;
}

bool craft_delegate_start_mix(uint32_t mix_type) {
    if (fn_get_cost == nullptr) return false;
    // 原版口径费用：MIXSYSTEM_GetCost 读 RECIPEBASE[mixType].b8-9 费用文本经 CAL_Calculate 求值
    //（宝石配方 IsNeedEuip=0，item 不参与）。负值 = 非法配方（超表/坏记录）→ fail-closed 不委托。
    const int64_t cost = fn_get_cost(static_cast<int32_t>(mix_type), nullptr);
    if (cost < 0) return false;
    return craft_delegate_start_mix_with_cost(mix_type, cost);
}

void craft_reset_stuff_item_control() {
    if (fn_uimix_reset_stuff_item_control != nullptr) fn_uimix_reset_stuff_item_control();
}

void craft_refresh_inven_items() {
    if (fn_ui_mix_refresh_inven_item != nullptr) fn_ui_mix_refresh_inven_item();
}

void craft_set_ui_type(int64_t type) {
    // type >= 5 禁止：原版 ResetActiveControl 对 type>=5 走未初始化寄存器路径。
    // 越界静默拒绝（game 层不依赖 infra 日志）。
    if (type < 0 || type >= UIMIX_RECIPE_TYPE_COUNT) return;
    if (fn_uimix_set_type == nullptr) return;
    fn_uimix_set_type(type);
}

bool craft_enter_type_view(int64_t type) {
    if (g_uimix == nullptr || fn_uimix_button_menu_list_exe == nullptr ||
        type < 0 || type >= UIMIX_RECIPE_TYPE_COUNT) {
        return false;
    }
    void* button = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_MENU_BUTTON_BASE +
        static_cast<size_t>(type) * sizeof(void*));
    if (button == nullptr) return false;
    fn_uimix_button_menu_list_exe(button);
    return true;
}

bool craft_set_left_controls_visible(bool visible) {
    if (g_uimix == nullptr) return false;
    // 只覆盖左侧“合成框架”：配方组/合成按钮/副按钮。材料组、目标槽、描述菜单和
    // 右侧袋组保持原生可见与可交互；关闭菜单按钮(0x90)也不得隐藏。
    const size_t offsets[] = {
        UIMIX_SLOT_RECIPE_GROUP,
        UIMIX_SLOT_CRAFT_BUTTON,
        UIMIX_SLOT_GEM_BTN,
    };
    bool any = false;
    for (size_t offset : offsets) {
        void* control = craft_slot(offset);
        if (control == nullptr) continue;
        (void)ui_set_control_show(control, visible);
        (void)ui_set_control_active(control, visible);
        any = true;
    }
    return any;
}

bool craft_prepare_page_recipe_list(uint32_t visible_count, uint32_t* out_text_ids,
                                    uint32_t capacity) {
    if (g_uimix == nullptr || g_base == 0 || out_text_ids == nullptr || capacity == 0) return false;
    void* group = craft_slot(UIMIX_SLOT_RECIPE_GROUP);
    void* scroll = craft_slot(UIMIX_SLOT_RECIPE_SCROLL);
    if (group == nullptr || scroll == nullptr) return false;
    if (fn_ctrl_get_count == nullptr || fn_ctrl_get_child == nullptr ||
        fn_ctrl_set_active == nullptr || fn_control_object_set_show == nullptr ||
        fn_ctrl_scroll_set_option == nullptr || fn_ctrl_scroll_set_min_variation == nullptr ||
        fn_ctrl_scroll_reset_result_point == nullptr) {
        return false;
    }
    if (!game_memory_accessible(group, CO_SIZE, 'w') ||
        !game_memory_accessible(scroll, CO_SIZE, 'w')) {
        return false;
    }
    const uint32_t count = fn_ctrl_get_count(group);
    if (count == 0) return false;
    uint32_t visible = visible_count < count ? visible_count : count;
    if (visible > capacity) visible = capacity;
    if (visible == 0) return false;

    // 原生配方的行文本：行 i 的 recipe 索引由 [g_uimix+0x18] 的行序表给出（u64 数组），
    // 记录 index 后取 RECIPEBASE[index] 的 b0-1（label word id），即 UIMix_ButtonRecipeDraw
    // 的 MEMORYTEXT id。只读，不改任何游戏全局表。
    auto** name_table_slot = reinterpret_cast<void**>(
        reinterpret_cast<uint8_t*>(g_base) + G_UIMIX_RECIPE_NAME_TABLE_VMA);
    if (!game_memory_accessible(name_table_slot, sizeof(*name_table_slot), 'r')) return false;
    const auto* recipe_indices = static_cast<const uint64_t*>(*name_table_slot);
    if (recipe_indices == nullptr ||
        !game_memory_accessible(recipe_indices, static_cast<size_t>(visible) * sizeof(uint64_t),
                                'r')) {
        return false;
    }
    auto** recipe_data_slot = reinterpret_cast<void**>(
        reinterpret_cast<uint8_t*>(g_base) + G_RECIPEBASE_DATA_VMA);
    auto* recipe_size_slot = reinterpret_cast<uint8_t*>(
        reinterpret_cast<uint8_t*>(g_base) + G_RECIPEBASE_SIZE_VMA);
    auto* recipe_count_slot = reinterpret_cast<uint16_t*>(
        reinterpret_cast<uint8_t*>(g_base) + G_RECIPEBASE_COUNT_VMA);
    if (!game_memory_accessible(recipe_data_slot, sizeof(*recipe_data_slot), 'r') ||
        !game_memory_accessible(recipe_size_slot, sizeof(*recipe_size_slot), 'r') ||
        !game_memory_accessible(recipe_count_slot, sizeof(*recipe_count_slot), 'r')) {
        return false;
    }
    const auto* recipe_data = static_cast<const uint8_t*>(*recipe_data_slot);
    const uint8_t recipe_size = *recipe_size_slot;
    const uint16_t recipe_count = *recipe_count_slot;
    if (recipe_data == nullptr || recipe_size < 2) return false;
    for (uint32_t i = 0; i < visible; ++i) {
        out_text_ids[i] = 0;
        const uint64_t index = recipe_indices[i];
        if (index >= recipe_count) continue;
        const size_t offset = static_cast<size_t>(recipe_size) * index;
        if (!game_memory_accessible(recipe_data + offset, sizeof(uint16_t), 'r')) continue;
        out_text_ids[i] = *reinterpret_cast<const uint16_t*>(recipe_data + offset);
    }

    // 缩成 visible 行：视口 (90,39,321,visible*56)、组 (0,0,321,visible*56)。
    const int64_t height = static_cast<int64_t>(visible) * UIMIX_RECIPE_ROW_HEIGHT;
    ui_set_rect(scroll, UiRect{90, 39, 321, height});
    ui_set_rect(group, UiRect{0, 0, 321, height});
    for (uint32_t i = 0; i < count; ++i) {
        void* child = fn_ctrl_get_child(group, i);
        if (child == nullptr) continue;
        const bool on = i < visible;
        fn_control_object_set_show(child, on ? 1u : 0u);
        fn_ctrl_set_active(child, on ? 0x20u : 0u);  // 原生按钮激活态 0x20
    }
    // 原生 group 光标会让行 0 保留灰色选中态；收成页面列表后无选中语义，删掉。
    if (fn_control_object_delete_cursor != nullptr) fn_control_object_delete_cursor(group);
    fn_ctrl_scroll_set_option(scroll, height, UIMIX_RECIPE_ROW_HEIGHT);
    fn_ctrl_scroll_set_min_variation(scroll, 12);
    fn_ctrl_scroll_reset_result_point(scroll);
    s_page_list_active = true;
    return true;
}

bool craft_page_recipe_list_is_open() {
    if (!s_page_list_active) return false;
    void* scroll = craft_slot(UIMIX_SLOT_RECIPE_SCROLL);
    if (scroll == nullptr || !game_memory_accessible(scroll, CO_SIZE, 'r')) return false;
    return *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(scroll) + CO_ACTIVE) ==
           0x20;
}

bool craft_set_page_recipe_list_open(bool open) {
    void* scroll = craft_slot(UIMIX_SLOT_RECIPE_SCROLL);
    if (scroll == nullptr || fn_uimix_recipe_list_set_on == nullptr ||
        fn_uimix_recipe_list_set_off == nullptr) {
        return false;
    }
    // 开关状态与原生 IsOn 同源：[scroll+CO_ACTIVE]==0x20（ControlObject_GetActive 同一字段）。
    const auto active = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(scroll) +
                                                           CO_ACTIVE);
    const bool is_open = active == 0x20;
    if (is_open == open) return true;  // 幂等：已处于目标状态
    if (!open) {
        fn_uimix_recipe_list_set_off();
        return true;
    }
    fn_uimix_recipe_list_set_on();
    // SetOn 会重挂原生行光标，行 0 出现灰色选中态；与 prepare 后一致删除。
    if (fn_control_object_delete_cursor != nullptr) {
        void* group = craft_slot(UIMIX_SLOT_RECIPE_GROUP);
        if (group != nullptr) fn_control_object_delete_cursor(group);
    }
    if (fn_ctrl_scroll_reset_result_point != nullptr) {
        fn_ctrl_scroll_reset_result_point(scroll);
    }
    return true;
}

bool craft_toggle_page_recipe_list() {
    void* scroll = craft_slot(UIMIX_SLOT_RECIPE_SCROLL);
    if (scroll == nullptr || fn_uimix_recipe_list_set_on == nullptr ||
        fn_uimix_recipe_list_set_off == nullptr) {
        return false;
    }
    const auto active = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(scroll) +
                                                           CO_ACTIVE);
    return craft_set_page_recipe_list_open(active != 0x20);
}

bool craft_page_recipe_row_index(void* control, int32_t* out_index) {
    if (!s_page_list_active || control == nullptr || out_index == nullptr) return false;
    void* group = craft_slot(UIMIX_SLOT_RECIPE_GROUP);
    if (group == nullptr || fn_ctrl_get_count == nullptr || fn_ctrl_get_child == nullptr) {
        return false;
    }
    if (fn_ctrl_get_count(group) < 2) return false;
    // 逐指针比较当前子控件，不缓存地址（控件可能随原生刷新重建）。
    void* child0 = fn_ctrl_get_child(group, 0);
    void* child1 = fn_ctrl_get_child(group, 1);
    if (child0 == control) {
        *out_index = 0;
        return true;
    }
    if (child1 == control) {
        *out_index = 1;
        return true;
    }
    return false;
}

void craft_end_page_recipe_list() {
    if (!s_page_list_active) return;
    if (g_uimix != nullptr && fn_uimix_recipe_list_set_off != nullptr) {
        fn_uimix_recipe_list_set_off();
    }
    s_page_list_active = false;
}

// ---- 原生 chrome 备份/恢复 ----

namespace {

// 逐项备份一个按钮槽；控件/按钮数据不可读时保持空项（restore 按空项跳过）。
void chrome_capture_button(NativeChromeButton& out, size_t slot_offset) {
    out = NativeChromeButton{};
    void* control = craft_slot(slot_offset);
    if (control == nullptr || !game_memory_accessible(control, CO_SIZE, 'r')) return;
    void* data = ui_control_data(control);
    if (data == nullptr ||
        !game_memory_accessible(static_cast<uint8_t*>(data) + CB_EXECUTE_PROC,
                                sizeof(void*), 'r')) {
        return;
    }
    out.control = control;
    ui_get_rect(control, &out.rect);
    out.show = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(control) +
                                            kControlObjectShowOffset);
    out.active = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(control) + CO_ACTIVE);
    out.click = *reinterpret_cast<void**>(static_cast<uint8_t*>(data) + CB_EXECUTE_PROC);
}

// 恢复配方列表。原生每次 enter_view 重建配方组：保存指针与当前槽位一致时按保存值
// 还原；不一致（切页后旧组已释放）绝不写保存的悬垂指针，按当前组行数重算原生几何。
// 视口 rect 是跨 type 的原生常量（90,39,321,336），保存值在两种分支下都适用。
void chrome_restore_recipe_list() {
    if (g_uimix == nullptr) return;
    if (s_chrome.group == nullptr || s_chrome.scroll == nullptr) return;
    void* group = craft_slot(UIMIX_SLOT_RECIPE_GROUP);
    void* scroll = craft_slot(UIMIX_SLOT_RECIPE_SCROLL);
    if (group == nullptr || scroll == nullptr || fn_ctrl_get_count == nullptr) return;
    if (!game_memory_accessible(group, CO_SIZE, 'w') ||
        !game_memory_accessible(scroll, CO_SIZE, 'w')) {
        return;
    }
    const bool rebuilt = group != s_chrome.group || scroll != s_chrome.scroll;
    uint32_t count = s_chrome.count;
    if (rebuilt) {
        count = fn_ctrl_get_count(group);
    }
    const int64_t height = static_cast<int64_t>(count) * UIMIX_RECIPE_ROW_HEIGHT;
    if (rebuilt) {
        ui_set_rect(group, UiRect{0, 0, 321, height});
    } else {
        ui_set_rect(group, s_chrome.group_rect);
    }
    ui_set_rect(scroll, s_chrome.scroll_rect);
    if (fn_ctrl_get_child != nullptr) {
        for (uint32_t i = 0; i < count; ++i) {
            void* child = fn_ctrl_get_child(group, i);
            if (child == nullptr) continue;
            if (fn_control_object_set_show != nullptr) fn_control_object_set_show(child, 1u);
            if (fn_ctrl_set_active != nullptr) fn_ctrl_set_active(child, 0x20u);
        }
    }
    if (fn_ctrl_scroll_set_option != nullptr) {
        fn_ctrl_scroll_set_option(scroll, height, UIMIX_RECIPE_ROW_HEIGHT);
    }
    if (fn_ctrl_scroll_set_min_variation != nullptr) {
        fn_ctrl_scroll_set_min_variation(scroll, 12);
    }
    if (fn_ctrl_scroll_reset_result_point != nullptr) {
        fn_ctrl_scroll_reset_result_point(scroll);
    }
}

}  // namespace

void craft_capture_native_chrome() {
    if (s_chrome_captured) return;
    s_chrome_captured = true;  // 仅首次执行；单项失败按空项跳过，不重试。
    chrome_capture_button(s_chrome.craft, UIMIX_SLOT_CRAFT_BUTTON);
    chrome_capture_button(s_chrome.secondary, UIMIX_SLOT_GEM_BTN);
    chrome_capture_button(s_chrome.arrow, UIMIX_SLOT_ARROW_BUTTON);

    s_chrome.group = nullptr;
    s_chrome.scroll = nullptr;
    s_chrome.count = 0;
    s_chrome.group_rect = UiRect{};
    s_chrome.scroll_rect = UiRect{};
    if (g_uimix == nullptr || fn_ctrl_get_count == nullptr) return;
    void* group = craft_slot(UIMIX_SLOT_RECIPE_GROUP);
    void* scroll = craft_slot(UIMIX_SLOT_RECIPE_SCROLL);
    if (group == nullptr || scroll == nullptr) return;
    if (!game_memory_accessible(group, CO_SIZE, 'r') ||
        !game_memory_accessible(scroll, CO_SIZE, 'r')) {
        return;
    }
    s_chrome.group = group;
    s_chrome.scroll = scroll;
    s_chrome.count = fn_ctrl_get_count(group);
    ui_get_rect(scroll, &s_chrome.scroll_rect);
    ui_get_rect(group, &s_chrome.group_rect);
}

void craft_restore_native_chrome() {
    if (!s_chrome_captured) return;
    const NativeChromeButton* saved_buttons[] = {
        &s_chrome.craft, &s_chrome.secondary, &s_chrome.arrow,
    };
    for (const NativeChromeButton* saved : saved_buttons) {
        if (saved->control == nullptr || !game_memory_accessible(saved->control, CO_SIZE, 'w')) {
            continue;
        }
        // ExecuteProc 只被 configure 覆写（set_click_proc → ControlButton 数据 +0x20），
        // 直接写回原值即恢复原生点击逻辑。
        void* data = ui_control_data(saved->control);
        if (data != nullptr &&
            game_memory_accessible(static_cast<uint8_t*>(data) + CB_EXECUTE_PROC,
                                   sizeof(void*), 'w')) {
            *reinterpret_cast<void**>(static_cast<uint8_t*>(data) + CB_EXECUTE_PROC) =
                saved->click;
        }
        ui_set_rect(saved->control, saved->rect);
        // 原始值按 0/非0 还原：show 经 ControlObject_SetShow（非 0 → 0x30），
        // active 经 ControlObject_SetActive（非 0 → 0x20）。
        if (fn_control_object_set_show != nullptr) {
            fn_control_object_set_show(saved->control, saved->show != 0 ? 1u : 0u);
        }
        if (fn_ctrl_set_active != nullptr) {
            fn_ctrl_set_active(saved->control, saved->active != 0 ? 0x20u : 0u);
        }
    }
    chrome_restore_recipe_list();
    s_page_list_active = false;
    s_chrome_captured = false;  // 允许下次进入重新 capture
}

bool craft_set_upgrade_material_slot(uint32_t item_id, uint32_t need) {
    if (g_uimix == nullptr || g_base == 0) return false;
    // b6 = RECIPEBASE[mixType] 记录 +6：材料条数；MIXSYSTEM_UseStuff 按它遍历 stuffList 扣料。
    auto* data_slot = reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(g_base) + G_RECIPEBASE_DATA_VMA);
    auto* size_slot = reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(g_base) + G_RECIPEBASE_SIZE_VMA);
    auto* count_slot = reinterpret_cast<uint16_t*>(reinterpret_cast<uint8_t*>(g_base) + G_RECIPEBASE_COUNT_VMA);
    if (!game_memory_accessible(data_slot, sizeof(*data_slot), 'r') ||
        !game_memory_accessible(size_slot, sizeof(*size_slot), 'r') ||
        !game_memory_accessible(count_slot, sizeof(*count_slot), 'r')) {
        return false;
    }
    const uint8_t* data = static_cast<const uint8_t*>(*data_slot);
    const uint8_t recsize = *size_slot;
    const uint16_t table_count = *count_slot;
    const uint32_t mix_type = craft_mix_type();
    // recsize < 7 = b6 字段不在记录内；mix_type 越界读取会落在表外，均 fail-soft。
    if (data == nullptr || recsize < 7 || mix_type >= table_count) return false;
    const size_t record_offset = static_cast<size_t>(recsize) * mix_type;
    if (!game_memory_accessible(data + record_offset, recsize, 'r')) return false;
    const uint8_t entry_count = data[record_offset + 6];
    if (entry_count == 0) return false;

    void* stuff_list = craft_slot(UIMIX_SLOT_STUFF_LIST);
    if (stuff_list == nullptr) return false;
    if (!game_memory_accessible(stuff_list,
                                static_cast<size_t>(entry_count) * UIMIX_STUFF_ENTRY_SIZE,
                                'w')) {
        return false;
    }
    const int held_raw = craft_category_held_count(static_cast<uint16_t>(item_id));
    const uint16_t held = held_raw > 0xFFFF ? 0xFFFF
                                            : static_cast<uint16_t>(held_raw > 0 ? held_raw : 0);
    const uint16_t need16 = need > 0xFFFF ? 0xFFFF : static_cast<uint16_t>(need);
    auto* entries = static_cast<uint8_t*>(stuff_list);
    for (uint32_t i = 0; i < entry_count; ++i) {
        uint8_t* entry = entries + static_cast<size_t>(i) * UIMIX_STUFF_ENTRY_SIZE;
        if (i == 0) {
            *reinterpret_cast<uint32_t*>(entry + UIMIX_STUFF_ENTRY_ITEM_ID) = item_id;
            *reinterpret_cast<uint16_t*>(entry + UIMIX_STUFF_ENTRY_HELD) = held;
            *reinterpret_cast<uint16_t*>(entry + UIMIX_STUFF_ENTRY_NEED) = need16;
        } else {
            // 清零 1..b6-1 条：UseStuff 读 need>0 才扣，残留非零 need 会误扣原生材料。
            *reinterpret_cast<uint32_t*>(entry + UIMIX_STUFF_ENTRY_ITEM_ID) = 0;
            *reinterpret_cast<uint16_t*>(entry + UIMIX_STUFF_ENTRY_HELD) = 0;
            *reinterpret_cast<uint16_t*>(entry + UIMIX_STUFF_ENTRY_NEED) = 0;
        }
    }
    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(g_uimix) + UIMIX_SLOT_STUFF_NUM) = 1;

    // 材料组收成单个组内水平居中槽 (153,0,74,74)。槽是 ControlItem，按原生 ResetStuff
    // 语义直接 SetActive(1/0)，不复用 ui_set_control_active(0x20)。
    void* group = craft_slot(UIMIX_SLOT_STUFF_GROUP);
    if (group != nullptr && fn_ctrl_get_count != nullptr && fn_ctrl_get_child != nullptr) {
        const uint32_t slots = fn_ctrl_get_count(group);
        for (uint32_t i = 0; i < slots; ++i) {
            void* slot = fn_ctrl_get_child(group, i);
            if (slot == nullptr) continue;
            if (i == 0) {
                ui_set_rect(slot, UiRect{153, 0, 74, 74});
                if (fn_ctrl_set_active != nullptr) fn_ctrl_set_active(slot, 1u);
                if (fn_control_object_set_show != nullptr) fn_control_object_set_show(slot, 1u);
            } else {
                if (fn_ctrl_set_active != nullptr) fn_ctrl_set_active(slot, 0u);
                if (fn_control_object_set_show != nullptr) fn_control_object_set_show(slot, 0u);
            }
        }
        if (fn_control_object_delete_cursor != nullptr) fn_control_object_delete_cursor(group);
    }
    return true;
}

void craft_play_sound(int16_t sound_id) {
    if (fn_sound_system_play != nullptr) fn_sound_system_play(sound_id);
}

void craft_show_text(uint32_t word_id) {
    if (fn_popup_create_ok_from_textdata != nullptr) {
        fn_popup_create_ok_from_textdata(word_id, 0, 0, 0);
    }
}

void craft_desc_set_off() {
    if (fn_ui_desc_set_off != nullptr) fn_ui_desc_set_off();
}

bool craft_show_yesno_from_textdata(uint32_t text_id, void* ok, void* cancel) {
    if (fn_popup_create_yesno_from_textdata == nullptr) return false;
    fn_popup_create_yesno_from_textdata(text_id, 0, 0, ok, cancel, nullptr);
    return true;
}

int craft_character_level() {
    if (fn_get_member == nullptr) return 0;
    void* member = fn_get_member(0);  // 0 = 主角（PARTY_GetMember 下标）
    if (member == nullptr) return 0;
    return static_cast<int>(
        *reinterpret_cast<const uint8_t*>(static_cast<const uint8_t*>(member) + C_LEVEL));
}

int craft_category_held_count(uint16_t category) {
    if (fn_inven_get_item_count == nullptr) return 0;
    const int n = fn_inven_get_item_count(static_cast<int32_t>(category));
    return n > 0 ? n : 0;
}

int craft_math_get_random(int lo, int hi) {
    if (fn_math_get_random == nullptr) return lo;
    return fn_math_get_random(lo, hi);
}

int32_t craft_is_apply_stuff(void* target, void* material) {
    if (fn_ui_equip_is_apply_stuff == nullptr) return -1;
    return fn_ui_equip_is_apply_stuff(target, material) != 0 ? 1 : 0;
}

}  // namespace qol::game
