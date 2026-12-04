#include "runtime.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../result/feature.h"
#include "../model/result.h"
#include "../table/text_table.h"
#include "feature.h"
#include "overlay.h"
#include "../plugin.h"

// ===========================================================================
// 合成器界面子层运行时：全部 UIMix hook 的唯一挂载处（原 craft_ui 并入 custom_recipe）
// ===========================================================================
//
// 分层（界面归界面，结果归结果）：
//   本文件 = **界面**。配方判定与扣料/产物决策调用同插件父命名空间的结果 API
//   （custom_recipe::craft_result_api()），不再经 capability registry。
//
// 挂钩清单（同一 UIMix 函数只挂一次，声明的 9 条资源由宿主安装）：
//   · UIMix_ButtonInvenItemSelectExe  放料
//   · UIMix_ButtonMixingExe           合成按钮
//   · UIMix_ButtonMenuListExe         页签（进入视图）
//   · UIMix_ButtonRecipeExe           配方点击（覆盖视图页面行命中 → 组件消费切页；普通行转调原版）
//   · MIXSYSTEM_MakeItem              产物
//   · UIMix_ButtonRecipeDraw / UIMix_Draw / UIMix_ButtonMenuListDraw  模块文案窗口（装饰性）
//   · ControlItem_Draw / ITEM_DrawPorting  3 格填入格不显示整堆数量（装饰性）
//   · UIMix_ResetStuffItemControl     清空填入格 → 补选中第一个空格（装饰性）：
//     原版清空始终执行；补选只在覆盖页会话激活时附加（craft_reselect_mode_active），
//     清空可能来自模块 3 格配方、升阶页或委托原版成功链，也可能来自 type0/2/4
//     变体自带合成——后者必须保持原版选中行为。

namespace qol::features::custom_recipe::ui {
namespace {

constexpr const char* kOwner = "custom_recipe";

// ---- hook 资源 id（与声明一一对应；on_resource_ready 只接受这些）----
constexpr const char* kResourcePlace = "hook:UIMix_ButtonInvenItemSelectExe";
constexpr const char* kResourceMixing = "hook:UIMix_ButtonMixingExe";
constexpr const char* kResourceMakeItem = "hook:MIXSYSTEM_MakeItem";
constexpr const char* kResourceMenu = "hook:UIMix_ButtonMenuListExe";
constexpr const char* kResourceRecipe = "hook:UIMix_ButtonRecipeExe";
constexpr const char* kResourceControlItemDraw = "hook:ControlItem_Draw";
constexpr const char* kResourceItemDrawPorting = "hook:ITEM_DrawPorting";
constexpr const char* kResourceButtonRecipeDraw = "hook:UIMix_ButtonRecipeDraw";
constexpr const char* kResourceUimixDraw = "hook:UIMix_Draw";
constexpr const char* kResourceUimixProcess = "hook:UIMix_Process";
constexpr const char* kResourceSceneTerminate = "hook:Scene_Terminate_POPUP_SC_MIX";
constexpr const char* kResourceSceneEvent = "hook:Scene_Event_POPUP_SC_MIX";
constexpr const char* kResourceMenuListDraw = "hook:UIMix_ButtonMenuListDraw";
constexpr const char* kResourceResetStuff = "hook:UIMix_ResetStuffItemControl";

// ---- hook 跳板（由宿主经 on_resource_ready 交还写入）----
UIMixButtonInvenItemSelectExeFn g_backup_place = nullptr;
UIMixButtonMixingExeFn g_backup_mixing = nullptr;
MakeMixFn g_backup_make_item = nullptr;

// 委托原版 UIMix_StartMix 执行三同类宝石三合一期间置位：原版 type1 传给 MIXSYSTEM_MakeItem 的
// out 槽是未初始化栈内存，垃圾非空指针会误入本 wrapper 的升阶分支（原地升级语义）→ 合成必败。
// 置位期间 MakeItem wrapper 直接旁路到原版函数（定向/随机词条由原版链决定）。
std::atomic<bool> g_startmix_delegate{false};

// 扩展袋升阶的模块自有 Yes/No 确认：弹窗存活期间保存目标与 mixType，
// 确认时再按当前目标/面板状态复核（弹窗阻塞输入，StartMix 使用当时目标）。
struct PendingTierUpConfirm {
    contracts::QolItemHandle target{};
    uint32_t mix_type = 0;
    bool active = false;
};
PendingTierUpConfirm g_pending_tier_up;

UIMixButtonMenuListExeFn g_backup_menu = nullptr;
UIMixButtonRecipeExeFn g_backup_recipe = nullptr;
ControlItemDrawFn g_backup_control_item_draw = nullptr;
ItemDrawPortingFn g_backup_item_draw_porting = nullptr;
UIMixButtonRecipeDrawFn g_backup_button_recipe_draw = nullptr;
UIMixDrawFn g_backup_uimix_draw = nullptr;
UIMixProcessFn g_backup_uimix_process = nullptr;
UIMixProcessFn g_backup_scene_terminate = nullptr;
UIMixSceneEventFn g_backup_scene_event = nullptr;
UIMixButtonMenuListDrawFn g_backup_menu_list_draw = nullptr;
UIMixResetStuffItemControlFn g_backup_reset_stuff = nullptr;

const contracts::TextLayerApi* g_text_api = nullptr;
uint64_t g_text_subscription = 0;
bool g_title_text_pending = false;

// 结果 API 在父命名空间；同进程直接调用，不做能力查找。
const result::CraftResultApi* craft_api() { return &craft_result_api(); }

const char* title_text_consumer(uint32_t text_id, const char* current, void*) {
    // 一次订阅同时处理标题与描述：
    //   标题 = UIMix_Draw 内第一次 GetText（g_title_text_pending 标记）。
    //   标题只在覆盖视图打开（kCraft/kUpgrade）时替换；菜单态（kNone）必须显示
    //   原「融合器」。pending 仍要消费，否则残留到下一帧会误替换首个命中文本。
    if (g_title_text_pending) {
        g_title_text_pending = false;
        const UiMode mode = ui_mode();
        if (current_text_scope() == kTextScopePanelTitle &&
            (mode == UiMode::kCraft || mode == UiMode::kUpgrade)) {
            return mode == UiMode::kUpgrade ? "升阶" : "合成";
        }
    }
    if (craft_panel_state() == 1 && ui_mode() != UiMode::kNone && text_id != 0) {
        // 覆盖视图行文本（页面行「合成/升阶」等）由合成面板组件按 text_id 查询替换。
        const char* replacement = nullptr;
        if (overlay_text_lookup(text_id, &replacement) && replacement != nullptr) {
            return replacement;
        }
    }
    // 原生 type1 描述：进入 QoL 前已把变体 mixType 归零，这里按原文本替换为模块文案；
    // 5% 提示作为同一字符串的第二行随文本控制一起绘制。
    if (craft_panel_state() == 1 && current_text_scope() == kTextScopePanelTitle &&
        craft_api()->desc_should_replace(craft_mix_type(), current)) {
        const char* description = overlay_description_text();
        if (description != nullptr && description[0] != '\0') return description;
    }
    return current;
}

// 3 格填入格「不显示整堆数量」：ControlItem_Draw 识别到本模式填入格时置位，ITEM_DrawPorting
// 把 show_count 压成 0（只影响本模式填入格；背包等其它界面数量照常）。
std::atomic<bool> g_drawing_three_slot_slot{false};

bool core_backups_ready_impl() {
    return g_backup_place != nullptr && g_backup_mixing != nullptr &&
           g_backup_make_item != nullptr && g_backup_uimix_draw != nullptr &&
           g_backup_uimix_process != nullptr && g_backup_scene_terminate != nullptr &&
           g_backup_scene_event != nullptr;
}

// 物品类别 = `item + I_TYPE`(u16) 的 bits6-15；对用到的类别而言 == itemId。
// out 槽物品指针来自目标格：原版袋物品为 Game-owned，扩展袋物品直写目标格后为
// Provider-owned。两者都是合法游戏对象，升阶写入（item.payload.update 的
// apply_payload_mutation 经句柄解析）对两者语义一致，按同一口径放行 Provider owner。
// lookup 未命中的指针按 Game 注册：扩展物品在入袋时已注册为 Provider，未命中的
// 只可能是原版袋物品。
bool new_game_item_handle(void* item, contracts::QolItemHandle* out) {
    const auto* sdk = host_sdk();
    if (item == nullptr || out == nullptr || sdk == nullptr) return false;
    uint32_t owner = 0;
    if (sdk->item_handle.lookup_item != nullptr &&
        sdk->item_handle.lookup_item(item, out, &owner) == contracts::kQolItemHandleStatusOk) {
        return (owner == contracts::kQolItemHandleOwnerGame ||
                owner == contracts::kQolItemHandleOwnerProvider) &&
               out->slot != 0 && out->generation != 0;
    }
    return sdk->item_handle.register_item != nullptr &&
           sdk->item_handle.register_item(item, contracts::kQolItemHandleOwnerGame, out) ==
               contracts::kQolItemHandleStatusOk && out->slot != 0 && out->generation != 0;
}

uint16_t item_category(contracts::QolItemHandle handle) {
    int32_t category = 0;
    const auto* facts = item_facts();
    if (handle.slot == 0 || handle.generation == 0 || facts == nullptr ||
        facts->category == nullptr ||
        facts->category(handle, &category).ok != kQolOk || category < 0) {
        return 0;
    }
    return static_cast<uint16_t>(category);
}

bool valid_item_type(contracts::QolItemType type) {
    using contracts::QolItemType;
    switch (type) {
        case QolItemType::kUnknown:
        case QolItemType::kConsumable:
        case QolItemType::kPotion:
        case QolItemType::kDice:
        case QolItemType::kReviveScroll:
        case QolItemType::kLamp:
        case QolItemType::kUseAfterConfirm:
        case QolItemType::kEquipment:
        case QolItemType::kBackpack:
        case QolItemType::kJewel:
        case QolItemType::kEnchantScroll:
        case QolItemType::kMercenarySeal:
        case QolItemType::kSkillBook:
        case QolItemType::kItemBox:
        case QolItemType::kSynthSet:
        case QolItemType::kOther:
        case QolItemType::kGemRemover:
        case QolItemType::kApplyMaterial:
        case QolItemType::kGemEnhanceScroll:
            return true;
    }
    return false;
}

bool read_item_type(contracts::QolItemHandle handle, contracts::QolItemType* out_type) {
    const auto* facts = item_facts();
    if (handle.slot == 0 || handle.generation == 0 || out_type == nullptr || facts == nullptr ||
        facts->item_type == nullptr) {
        return false;
    }
    *out_type = contracts::QolItemType::kUnknown;
    return facts->item_type(handle, out_type).ok == kQolOk && valid_item_type(*out_type);
}

bool item_is_stackable(contracts::QolItemHandle handle) {
    contracts::QolItemType type = contracts::QolItemType::kUnknown;
    return read_item_type(handle, &type) && type != contracts::QolItemType::kEquipment;
}

bool item_is_equipment(contracts::QolItemHandle handle) {
    contracts::QolItemType type = contracts::QolItemType::kUnknown;
    return read_item_type(handle, &type) && type == contracts::QolItemType::kEquipment;
}

// cursor 物品是否不在原版 6 袋 ×16 槽 INVEN 槽表内。原版袋物品必能在某物理槽匹配到
// 同一 handle；扩展袋对象只存在于模块虚拟袋（网格 data[0] 是投影借用指针，不写入
// INVEN 槽表），按槽扫描必不命中 —— 由此等价区分 Game/Provider 所有权。插件层只允许
// include contracts（check_layers plugin_boundary），item_handle_registry 的 owner 查询
// 不可达，这是契约面内唯一的等价判定。facts 不可用时按「不在表内」处理：直写与原生
// 放料使用同一个 ControlItem_SetItem，对原版物品行为等价。
bool selected_item_outside_native_inven(contracts::QolItemHandle handle) {
    const auto* facts = item_facts();
    if (facts == nullptr || facts->physical_item_at == nullptr) return true;
    for (int32_t bag = 0; bag < 6; ++bag) {
        for (int32_t slot = 0; slot < 16; ++slot) {
            contracts::QolItemHandle physical = contracts::kInvalidItemHandle;
            if (facts->physical_item_at(bag, slot, &physical).ok == kQolOk &&
                physical.slot == handle.slot && physical.generation == handle.generation) {
                return false;
            }
        }
    }
    return true;
}

// 失败提示：本插件自有文案经本地 scope 生效，不改动共享文本表内容。
// 弹窗走「弹窗索引域」（游戏按 index 读 TEXTDATABASE 行选出 MEMORYTEXT id），
// 文案替换走「MEMORYTEXT 域」（消费者匹配该 id）：两域映射见 text_table.h 的 kPopupTextIds。
void craft_show_popup(uint32_t popup_index, int32_t scope) {
    TextScopeGuard scope_guard(scope);
    if (log_budget_take()) {
        log_message(kLogDebug, "craft popup index=%u memoryTextId=%u", popup_index,
                    popup_memory_text_id(popup_index));
    }
    craft_show_text(popup_index);
}

void craft_show_quality_unavailable() {
    craft_show_popup(kPopupIndexOnlyJewel, kTextScopeQualityUnavailable);
}

void craft_show_not_target() {
    craft_show_popup(kPopupIndexOnlyJewel, kTextScopeNotTarget);
}

void craft_show_no_upgradable_affix() {
    craft_show_popup(kPopupIndexOnlyJewel, kTextScopeNoUpgradableAffix);
}

void craft_show_material_consumed() {
    craft_show_popup(kPopupIndexMaterialInsufficient, kTextScopeMaterialMayHaveBeenConsumed);
}

void craft_show_product_prepare_failed() {
    craft_show_popup(kPopupIndexMaterialInsufficient, kTextScopeProductPrepareFailed);
}

void craft_show_recipe_mismatch() {
    craft_show_popup(kPopupIndexMaterialInsufficient, kTextScopeRecipeMismatch);
}

void craft_show_craft_unavailable() {
    craft_show_popup(kPopupIndexMaterialInsufficient, kTextScopeCraftUnavailable);
}

void craft_show_state_changed() {
    craft_show_popup(kPopupIndexMaterialInsufficient, kTextScopeStateChanged);
}

void craft_show_place_write_failed() {
    craft_show_popup(kPopupIndexAlreadyPlaced, kTextScopePlaceWriteFailed);
}

// YesNo 取消回调（void() 形态，**必须有效**：adapter 要求 ok/cancel 都非空，否则拒绝创建弹窗）。
// 只作废待确认：不写物品、不随机、不扣料、不保存，也不清空已填格。
void on_cancel_three_slot() {
    cancel_pending_confirmation();
    log_message(kLogDebug, "three slot confirm cancelled op=craft result=cancelled");
}

// 3 格合成的 YesNo 确认回调（经 x3 传入，void() 形态；原版该槽位是 UIMix_StartMix@0xc0870）。
// 上下文只能用模块自有全局（x6/param 会被原版当钱数渲染）。结果由结果层回传，界面按枚举收尾。
void on_confirm_three_slot() {
    overlay_mark_action_dirty();
    const result::CraftResultApi* api = craft_api();
    result::CraftExecuteInput in{};
    if (craft_read_stuff_categories(in.slot_categories).ok != kQolOk) {
        // 槽位读取失败：绝不执行（不扣料、不产出），作废本次确认并明确「材料未扣」。
        cancel_pending_confirmation();
        craft_show_craft_unavailable();
        log_message(kLogWarn, "three slot confirm aborted reason=stuff read failed mixType=%u",
                    craft_mix_type());
        return;
    }
    for (size_t i = 0; i < kStuffSlotCount; ++i) {
        in.items[i] = craft_stuff_item(i);
        if (in.items[i].slot != 0 && in.items[i].generation != 0) {
            in.held_counts[i] = craft_category_held_count(item_category(in.items[i]));
        }
    }
    uint32_t delegated_mix_type = 0;
    switch (api->execute(&in, &delegated_mix_type)) {
        case result::CraftExecuteResult::kOk:
            finish_three_slot_craft();
            return;
        case result::CraftExecuteResult::kOkDelegated: {
            // 三同类档位宝石三合一：mixType 已由结果层推导（原版宝石配方 12..15）。
            // 写 [g_uimix+0x48] 与原版口径费用后全权委托原版 UIMix_StartMix——产物词条
            //（大修定向合成/c18 补掷/原版随机）、扣料、清格、刷新、音效、弹窗按该变体原版行为
            // 执行。StartMix 不还原 [+0x48]，委托端口在返回前恢复本页「合成」记录并重算
            // stuff/费用，因此这里不需要再 finish；否则面板会停在原版宝石配方，无法继续放料。
            // 委托失败（符号缺失/配方非法）时未进入 StartMix，材料未扣，保留已填格。
            //
            // 诊断：原版 StartMix 无返回值，只能靠委托后三格是否被清空判断是否空转。
            // 成功属正常路径用 DEBUG；空转是必须取证的失败用 WARN（INFO 每帧每域 16 行封顶，
            // 且失败前通常已有其它 INFO 日志，不能保证落盘）。每次委托只写一行。
            const uint32_t pre_mix_type = craft_mix_type();
            const uint16_t* categories = in.slot_categories;
            const contracts::QolItemHandle* handles = in.items;
            const int outside_native[3] = {
                selected_item_outside_native_inven(handles[0]) ? 1 : 0,
                selected_item_outside_native_inven(handles[1]) ? 1 : 0,
                selected_item_outside_native_inven(handles[2]) ? 1 : 0,
            };
            const int held_pre[3] = {
                craft_category_held_count(categories[0]),
                craft_category_held_count(categories[1]),
                craft_category_held_count(categories[2]),
            };
            g_startmix_delegate.store(true, std::memory_order_release);
            // 原版 StartMix 清格/刷新会把选中袋重置回原版袋 0：先保存，成功后写回并
            // 只刷新当前袋（委托失败时袋未被改动，无需恢复）。
            int32_t pre_delegate_bag = -1;
            (void)craft_read_current_bag(&pre_delegate_bag);
            if (!craft_delegate_start_mix(delegated_mix_type)) {
                g_startmix_delegate.store(false, std::memory_order_release);
                craft_show_craft_unavailable();
                log_message(kLogWarn,
                            "delegate start mix failed mixType=%u slots=%u/%u/%u handles=%u.%u/%u.%u/%u.%u outside_native=%d/%d/%d reason=delegate_start_mix_failed",
                            delegated_mix_type, static_cast<unsigned int>(categories[0]),
                            static_cast<unsigned int>(categories[1]),
                            static_cast<unsigned int>(categories[2]),
                            static_cast<unsigned int>(handles[0].slot),
                            static_cast<unsigned int>(handles[0].generation),
                            static_cast<unsigned int>(handles[1].slot),
                            static_cast<unsigned int>(handles[1].generation),
                            static_cast<unsigned int>(handles[2].slot),
                            static_cast<unsigned int>(handles[2].generation), outside_native[0],
                            outside_native[1], outside_native[2]);
                return;
            }
            g_startmix_delegate.store(false, std::memory_order_release);
            // 委托成功收尾：写回执行前的选中袋并只刷新当前袋内容。
            if (pre_delegate_bag >= 0) (void)craft_set_current_bag(pre_delegate_bag);
            craft_refresh_inventory_preserving_bag();
            uint16_t after_categories[kStuffSlotCount]{};
            const QolResult after_read = craft_read_stuff_categories(after_categories);
            if (after_read.ok != kQolOk) {
                after_categories[0] = after_categories[1] = after_categories[2] = 0;
            }
            const bool cleared = after_categories[0] == 0 && after_categories[1] == 0 &&
                                 after_categories[2] == 0;
            log_message(cleared ? kLogDebug : kLogWarn,
                        "three slot delegate pre_mixType=%u post_mixType=%u pre_slots=%u/%u/%u post_slots=%u/%u/%u handles=%u.%u/%u.%u/%u.%u outside_native=%d/%d/%d held_pre=%d/%d/%d held_post=%d/%d/%d cleared=%d read_result=%d",
                        pre_mix_type, craft_mix_type(), static_cast<unsigned int>(categories[0]),
                        static_cast<unsigned int>(categories[1]),
                        static_cast<unsigned int>(categories[2]),
                        static_cast<unsigned int>(after_categories[0]),
                        static_cast<unsigned int>(after_categories[1]),
                        static_cast<unsigned int>(after_categories[2]),
                        static_cast<unsigned int>(handles[0].slot),
                        static_cast<unsigned int>(handles[0].generation),
                        static_cast<unsigned int>(handles[1].slot),
                        static_cast<unsigned int>(handles[1].generation),
                        static_cast<unsigned int>(handles[2].slot),
                        static_cast<unsigned int>(handles[2].generation), outside_native[0],
                        outside_native[1], outside_native[2], held_pre[0], held_pre[1], held_pre[2],
                        craft_category_held_count(categories[0]),
                        craft_category_held_count(categories[1]),
                        craft_category_held_count(categories[2]), cleared ? 1 : 0,
                        after_read.code);
            return;
        }
        case result::CraftExecuteResult::kStaleSlots:
        case result::CraftExecuteResult::kAborted:
            // 确认框停留期间格被换掉 / 停用 / 无待确认：不消耗、不产出 → 清空重来（行为不变）。
            craft_show_state_changed();
            reset_stuff_and_refresh();
            return;
        case result::CraftExecuteResult::kNotEnoughHeld:
            // 扣料前库存复核失败：材料确实不足，保留已填格便于补料后重试。
            craft_show_text(kTextInsufficientMaterial);
            return;
        case result::CraftExecuteResult::kPrecheckFailed:
            // 扣料前的前置校验失败（上下文/所需函数不可用）：不是材料不足，保留已填格。
            craft_show_craft_unavailable();
            return;
        case result::CraftExecuteResult::kMaterialRemoveFailed:
        case result::CraftExecuteResult::kMaterialObservationFailed:
        case result::CraftExecuteResult::kProductSaveFailed:
            // 扣料后阶段：材料可能已扣，且 save 后产物所有权未知；不得提示空间不足，
            // 也不得断言「无产物入包」，只报告材料可能已扣。
            craft_show_material_consumed();
            reset_stuff_and_refresh();
            return;
        case result::CraftExecuteResult::kProductPrepareFailed:
            // 产物准备在扣料前失败：材料未扣，不宣称空间不足或无产物入包。
            craft_show_product_prepare_failed();
            reset_stuff_and_refresh();
            return;
        case result::CraftExecuteResult::kNoBagSpace:
        default:
            // 遗留/未知结果：只提示空间不足 + 清空重来。
            craft_show_text(kTextNoBagSpace);
            reset_stuff_and_refresh();
            return;
    }
}

// ---------------------------------------------------------------------------
// wrapper：放料（UIMix_ButtonInvenItemSelectExe）
// ---------------------------------------------------------------------------
void place_execute(void* ctrl) {
    if (g_backup_place == nullptr) return;
    const result::CraftResultApi* api = craft_api();
    const uint32_t mix_type = craft_mix_type();
    // 3 格隐式配方（type 1「合成」入口）：任意物品可填入 ⇒ 原版三道校验不可用，整段自实现。
    if (api->three_slot_mode_active(mix_type)) {
        const int64_t index = craft_selected_stuff_index();
        const contracts::QolItemHandle item = craft_selected_inventory_item();
        result::CraftPlaceInput in{};
        in.slot_index = index;
        in.item = item;
        if (item.slot != 0 && item.generation != 0) {
            in.item_category = item_category(item);
            in.item_stackable = item_is_stackable(item);
            for (size_t i = 0; i < kStuffSlotCount; ++i) {
                if (static_cast<int64_t>(i) == index) continue;
                const contracts::QolItemHandle other = craft_stuff_item(i);
                const bool other_valid = other.slot != 0 && other.generation != 0;
                if (other_valid && other.slot == item.slot &&
                    other.generation == item.generation) ++in.placed_same_object;
                if (other_valid && item_category(other) == in.item_category) {
                    ++in.same_category_placed;
                }
            }
            in.category_held_count = craft_category_held_count(in.item_category);
        }
        switch (craft_place_disposition(api->place(&in))) {
            case CraftPlaceDisposition::kAlreadyPlaced:
                if (const contracts::QolHostSdk* sdk = host_sdk();
                    sdk != nullptr && sdk->log.debug_enabled != nullptr &&
                    sdk->log.debug_enabled() != 0 && log_budget_take()) {
                    log_message(kLogDebug,
                                "reject op=place item=%u.%u slot=%lld reason=already_placed",
                                item.slot, item.generation, static_cast<long long>(index));
                }
                craft_show_text(kTextAlreadyPlaced);  // 99：不可堆叠物品不能重复放置
                return;
            case CraftPlaceDisposition::kNotEnoughHeld:
                if (const contracts::QolHostSdk* sdk = host_sdk();
                    sdk != nullptr && sdk->log.debug_enabled != nullptr &&
                    sdk->log.debug_enabled() != 0 && log_budget_take()) {
                    log_message(kLogDebug,
                                "reject op=place item=%u.%u slot=%lld reason=insufficient_held",
                                item.slot, item.generation, static_cast<long long>(index));
                }
                // 94：持有总数不足，无法再占一格。放料失败**不清空**已填格。
                craft_show_text(kTextInsufficientMaterial);
                return;
            case CraftPlaceDisposition::kWriteFailed:
                // 写入失败与「材料不足」无关：给出准确提示，保留已填格。
                log_message(kLogWarn,
                            "three slot place blocked reason=stuff write failed index=%lld",
                            static_cast<long long>(index));
                craft_show_place_write_failed();
                return;
            case CraftPlaceDisposition::kAdvance:
                craft_select_first_empty_stuff_slot();  // 放料后自动选中下一空格
                return;
            case CraftPlaceDisposition::kStop:
                return;  // 不可能：上面已判定处于 3 格模式
        }
        return;
    }
    // def 非空即代表「当前选中的是模块注入的 kTierUp 配方」，与总开关无关
    //（停用后旧面板仍可能持有它，必须能识别以 fail-closed）。
    if (!api->is_tier_up_recipe(mix_type)) {
        g_backup_place(ctrl);
        return;
    }
    if (!api->enabled()) {
        // 停用后残留的旧面板仍可能指向注入配方：原版会照常写入目标槽并算费用，
        // 且合成时会走原版通用路径白扣材料 —— 故转调后立即撤销放置。
        g_backup_place(ctrl);
        craft_set_target_slot_item(contracts::kInvalidItemHandle);
        return;
    }
    // 原版放料（UIMix_ButtonInvenItemSelectExe 0xc2328）入口无条件 UIDesc_SetOff（物品为空
    // 或校验拒绝也执行）；type 3 的全部状态效果只有目标格 ControlItem_SetItem([+0x40]) 与
    // 费用 [+0xf8]，不存在其它「已放入」内部状态。原版袋物品继续走原生函数（行为不变）；
    // 扩展袋物品的 CheckMixture 校验链按 INVEN 表校验物品，扩展物品不在原版表必然无效，
    // 故跳过原生函数，经 set_target_slot_item 直写目标格（同一 ControlItem_SetItem，费用由
    // 下方 craft_set_cost_zero 覆盖），并补调 desc_set_off 保持「点放入即关详情菜单」。
    // 目标格不存在「取回」交互：UIMix_ResultItemControlEventProc（0xc0e30，目标格事件
    // proc）只做 SetFocus 与 UIMix_MakeDesc；放料本身不把物品移出原袋（INVEN/扩展袋），
    // 清格（UIMix_InitMixingState / UIMix_ResetStuffItemControl）只清控件指针，不存在把
    // 目标格物品写回 INVEN 的路径，扩展物品无丢失风险。
    const contracts::QolItemHandle selected = craft_selected_inventory_item();
    if (selected.slot != 0 && selected.generation != 0) {
        // 覆盖视图的升阶布局可能是 type 2/3（C18Q type 3 为符文页），原生放料会按该页
        // 的校验拒绝装备/宝石；目标格语义只有 ControlItem_SetItem，统一直写，避免依赖
        // 变体页面的 CheckMixture。
        craft_desc_set_off();
        craft_set_target_slot_item(selected);
    } else {
        g_backup_place(ctrl);
    }

    const contracts::QolItemHandle item = craft_target_slot_item();
    if (item.slot == 0 || item.generation == 0) return;  // 本次未放入任何物品
    if (!api->is_jewel_item(item) && !item_is_equipment(item)) {
        craft_set_target_slot_item(contracts::kInvalidItemHandle);  // 撤销放置
        craft_show_not_target();
        return;
    }
    // 材料档位由结果层按宝石类别或装备稀有度推导，随后强制费用 0。
    result::CraftMaterialNeedInput ni{};
    ni.mix_type = mix_type;
    ni.item = item;
    ni.character_level = craft_character_level();
    result::CraftMaterialNeedOutput no{};
    api->material_needs(&ni, &no);
    for (int i = 0; i < no.count; ++i) {
        craft_write_stuff_need(static_cast<size_t>(i),
                               item_category(craft_stuff_item(static_cast<size_t>(i))),
                               static_cast<uint16_t>(no.needs[i]));
    }
    craft_set_cost_zero();
    if (log_budget_take()) {
        log_message(kLogDebug, "place accepted tier-up target mixType=%u cost=0", mix_type);
    }
}

// ---------------------------------------------------------------------------
// 扩展袋升阶：模块自有 Yes/No 确认（不走原版合成按钮 type 3 分支）
// ---------------------------------------------------------------------------
void on_cancel_tier_up() {
    const uint32_t mix_type = g_pending_tier_up.mix_type;
    g_pending_tier_up = {};
    log_message(kLogDebug, "tier-up confirm cancelled mixType=%u result=cancelled", mix_type);
}

void on_confirm_tier_up() {
    if (!g_pending_tier_up.active) return;
    overlay_mark_action_dirty();
    const contracts::QolItemHandle target = g_pending_tier_up.target;
    const uint32_t mix_type = g_pending_tier_up.mix_type;
    g_pending_tier_up = {};
    (void)target;  // 确认时的上下文快照；复核按当前目标非空与 mixType 一致进行。

    const result::CraftResultApi* api = craft_api();
    if (api == nullptr || !api->enabled()) {
        craft_show_craft_unavailable();
        return;
    }
    // 弹窗阻塞输入：只需确认目标仍非空且面板仍停在同一 mixType，
    // StartMix 使用当前目标；不比较句柄 generation，避免把合法重取判成状态变化。
    const contracts::QolItemHandle current = craft_target_slot_item();
    if (current.slot == 0 || current.generation == 0 || craft_mix_type() != mix_type) {
        craft_show_state_changed();
        return;
    }
    // StartMix 成功后会刷新背包并把选中袋重置回原版袋 0：执行前保存当前袋。
    int32_t saved_bag = -1;
    (void)craft_read_current_bag(&saved_bag);
    if (!craft_delegate_start_mix_with_cost(mix_type, 0)) {
        craft_show_craft_unavailable();
        log_message(kLogWarn,
                    "tier-up delegate start mix failed mixType=%u reason=delegate_start_mix_failed",
                    mix_type);
        return;
    }
    // 委托成功：原版 StartMix 内部清格/刷新会把选中袋重置回原版袋 0，
    // 写回执行前保存的袋并只刷新当前袋收尾。
    if (saved_bag >= 0) (void)craft_set_current_bag(saved_bag);
    craft_refresh_inventory_preserving_bag();
    // 不置 g_startmix_delegate：产物必须继续由 MakeItem wrapper 走模块升阶分支。
}

// ---------------------------------------------------------------------------
// wrapper：合成按钮（UIMix_ButtonMixingExe）
// ---------------------------------------------------------------------------
// 模块主动作完整判定链：3 格隐式配方 → 升阶门禁 → 模块确认弹窗。原生合成按钮 hook
// 与覆盖视图的动作入口（execute_primary）共用这一实现。
void execute_primary_impl(void* ctrl) {
    if (g_backup_mixing == nullptr) return;
    const result::CraftResultApi* api = craft_api();
    const uint32_t mix_type = craft_mix_type();
    // 3 格隐式配方：合成前先按 3 格内容查表。命中 → 弹原版 YesNo、回调走模块产出流程；
    // 未命中 → 弹 94 + 清空重来。两条路径都**不**转调原函数。
    if (api->three_slot_mode_active(mix_type)) {
        result::CraftPrepareInput in{};
        if (craft_read_stuff_categories(in.slot_categories).ok != kQolOk) {
            // 读取失败：不进入配方判定（不误报「配方不匹配」），作废 pending 并明确不可用；
            // 不清理已填格。
            cancel_pending_confirmation();
            craft_show_craft_unavailable();
            log_message(kLogWarn,
                        "three slot prepare skipped reason=stuff read failed mixType=%u",
                        mix_type);
            return;
        }
        // 空输入不进入 reset/refresh：原版 UIMix_RefreshInvenItem 会把袋签重置到原版袋 0，
        // 而扩展袋投影不会随之切换，表现为「袋签变了但内容没变」。只提示材料不足。
        bool any_filled = false;
        for (int i = 0; i < 3; ++i) {
            if (in.slot_categories[i] != 0) any_filled = true;
        }
        if (!any_filled) {
            craft_show_text(kTextInsufficientMaterial);
            return;
        }
        // C18Q 原生三格配方（3×混沌宝石 / 同套 3 符文）仍由变体逻辑产出：QoL 页面
        // 只负责呈现；命中后转调原版合成入口。进入页面时已清空旧填入格并把 mixType
        // 归零，因此不会把上一次原生符文页的残留状态误当成当前配方。
        if (api->is_c18q_native_three_slot != nullptr &&
            api->is_c18q_native_three_slot(in.slot_categories)) {
            log_message(kLogDebug, "three slot c18q native delegate mixType=%u slots=%u,%u,%u",
                        mix_type, static_cast<unsigned>(in.slot_categories[0]),
                        static_cast<unsigned>(in.slot_categories[1]),
                        static_cast<unsigned>(in.slot_categories[2]));
            g_backup_mixing(ctrl);
            return;
        }
        switch (api->prepare(&in)) {
            case result::PrepareOutcome::kNoMatch:
                // 真正未命中配方：提示「配方不匹配」，不是材料不足。
                if (log_budget_take()) {
                    log_message(kLogDebug, "three slot miss slots=%u,%u,%u", in.slot_categories[0],
                                  in.slot_categories[1], in.slot_categories[2]);
                }
                craft_show_recipe_mismatch();
                reset_stuff_and_refresh();
                return;
            case result::PrepareOutcome::kConfirmPending:
                if (!craft_show_yesno(kTextConfirmCraft, &on_confirm_three_slot,
                                      &on_cancel_three_slot)) {
                    // 弹窗未创建：作废这次待确认（防止遗留确认被执行），并明确提示；
                    // 不扣料、不清理已有材料。
                    cancel_pending_confirmation();
                    craft_show_craft_unavailable();
                    log_message(kLogWarn,
                                "three slot confirm unavailable reason=no_popup mixType=%u",
                                mix_type);
                }
                return;
            case result::PrepareOutcome::kUnavailable:
                // 配方已匹配但槽位身份/类别等上下文不可用：不是配方错，也不是材料不足。
                log_message(kLogWarn,
                            "three slot prepare unavailable slots=%u,%u,%u reason=context_unavailable mixType=%u",
                            in.slot_categories[0], in.slot_categories[1], in.slot_categories[2],
                            mix_type);
                craft_show_craft_unavailable();
                return;
            case result::PrepareOutcome::kNotMine:
                return;  // 不可能：上面已判定处于 3 格模式
        }
        return;
    }
    if (!api->is_tier_up_recipe(mix_type)) {
        g_backup_mixing(ctrl);
        return;
    }
    if (!api->enabled()) {
        // fail-closed：不允许经残留面板对该 mixType 发起合成（原版通用路径产物无意义、照扣材料）。
        log_message(kLogWarn, "craft blocked reason=disabled mixType=%u", mix_type);
        return;
    }
    // 目标槽读取失败与「品质服务不可用」在界面上共用同一句提示，先记录读取结果码，
    // 否则门禁日志只剩「功能不可用」，无法区分空槽/句柄失效/数据面失败。
    contracts::QolItemHandle target = contracts::kInvalidItemHandle;
    const QolResult target_read = craft_read_target_slot_item(&target);
    if (target_read.ok != kQolOk) {
        log_message(kLogWarn, "tier-up target slot read failed code=%d mixType=%u",
                    target_read.code, mix_type);
    } else if (target.slot == 0 || target.generation == 0) {
        log_message(kLogDebug, "tier-up target slot empty mixType=%u", mix_type);
    }
    switch (api->craft_gate(target)) {
        case result::CraftGate::kNotJewel:
            craft_show_not_target();
            return;
        case result::CraftGate::kNoUpgradableAffix:
            craft_show_no_upgradable_affix();
            return;
        case result::CraftGate::kAlreadyGold:
            craft_show_text(kTextMaxCrafted);
            return;
        case result::CraftGate::kUnavailable:
            // 质量服务不可用：与不支持的目标区分提示，只阻断升阶。
            craft_show_quality_unavailable();
            return;
        case result::CraftGate::kPass:
        default:
            break;
    }
    // 覆盖视图统一走模块确认 + 零费用 StartMix：不转调原版合成按钮，避开变体 type 2/3
    // 页面的 CheckMixture/未初始化分支；产物仍由 MIXSYSTEM_MakeItem hook 升级。
    (void)ctrl;
    craft_desc_set_off();
    g_pending_tier_up.target = target;
    g_pending_tier_up.mix_type = mix_type;
    g_pending_tier_up.active = true;
    if (!craft_show_yesno(kTextConfirmCraft, &on_confirm_tier_up, &on_cancel_tier_up)) {
        g_pending_tier_up = {};
        craft_show_craft_unavailable();
        log_message(kLogWarn,
                    "tier-up confirm unavailable reason=no_popup mixType=%u handle=%u/%u",
                    mix_type, static_cast<unsigned int>(target.slot),
                    static_cast<unsigned int>(target.generation));
    }
}

// ---------------------------------------------------------------------------
// wrapper：合成按钮（UIMix_ButtonMixingExe）
// ---------------------------------------------------------------------------
// 覆盖视图激活时动作由合成面板组件消费（组件内部路由页面动作）；未激活保持原版判定链。
void craft_execute(void* ctrl) {
    if (overlay_on_action(ctrl)) return;
    execute_primary_impl(ctrl);
}

// ---------------------------------------------------------------------------
// wrapper：产物（MIXSYSTEM_MakeItem）
// ---------------------------------------------------------------------------
QolResult craft_rand_inclusive(int32_t lo, int32_t hi, int32_t* out) {
    return random_inclusive(lo, hi, out);  // 父命名空间的游戏闭区间随机端口
}

int make_item_execute(int32_t mix_type, void** out_item) {
    // 委托原版 StartMix 期间：产物由原版链生成（大修定向合成 / c18 补掷 / 原版随机），
    // 且 out 槽可能是未初始化栈内存（垃圾非空指针），必须先于升阶分支旁路。
    if (g_startmix_delegate.load(std::memory_order_acquire)) {
        return (g_backup_make_item != nullptr) ? g_backup_make_item(mix_type, out_item) : 1;
    }
    int32_t result = -1;
    const result::CraftResultApi* api = craft_api();
    if (out_item != nullptr && *out_item != nullptr) {
        result::CraftMakeItemInput in{};
        in.mix_type = static_cast<uint32_t>(mix_type);
        if (!new_game_item_handle(*out_item, &in.item)) return 1;
        in.rand_inclusive = &craft_rand_inclusive;
        result = api->make_item(&in);
        // 模块受理但失败：取消填入状态，恢复为可再次填入；成功由原版 UseStuff 清理。
        if (result == 1) craft_reset_stuff_item_control();
    }
    if (result >= 0) return result;
    return (g_backup_make_item != nullptr) ? g_backup_make_item(mix_type, out_item) : 1;
}

// ---------------------------------------------------------------------------
// wrapper：页签（UIMix_ButtonMenuListExe）
// ---------------------------------------------------------------------------
void menu_execute(void* ctrl) {
    if (g_backup_menu != nullptr) g_backup_menu(ctrl);
    // 原版页签进入始终执行；补选首空槽会改写游戏选中状态，只在覆盖页会话激活
    // （合成/升阶页）时附加。覆盖页未激活的原生页签进入保持原版行为。
    if (!craft_reselect_mode_active()) return;
    select_on_view_enter();
}

// ---------------------------------------------------------------------------
// wrapper：配方点击（UIMix_ButtonRecipeExe）
// ---------------------------------------------------------------------------
void recipe_execute(void* ctrl) {
    // 覆盖视图的页面行（第 0/1 行 = 合成/升阶）也是原生 ControlButton，点击会进入本函数。
    // 命中页面行时交合成面板组件消费并直接返回：不转调原生 ButtonRecipeExe
    //（否则会选中原生配方并改写 mixType，覆盖视图不依赖原版配方选择）。
    // 组件未激活或普通原版配方行（未命中）走下方原逻辑。
    if (overlay_on_row_control(ctrl)) return;
    if (g_backup_recipe == nullptr) return;
    const int64_t clicked_type = craft_ui_type();
    const int64_t prev_selected = craft_selected_recipe_at(clicked_type);
    g_backup_recipe(ctrl);

    const result::CraftResultApi* api = craft_api();
    const uint32_t mix_type = craft_mix_type();
    const int64_t form_type = api->form_ui_type_for_mix_type(mix_type);
    if (form_type >= 0 && form_type != craft_ui_type()) {
        craft_set_ui_type(form_type);
        craft_init_mixing_state();
        craft_reset_stuff_item_control();
        craft_set_selected_recipe_at(clicked_type, prev_selected);
        if (log_budget_take()) {
            log_message(kLogDebug, "custom recipe picked mixType=%u type=%lld", mix_type,
                          static_cast<long long>(form_type));
        }
    }
    select_on_view_enter();
}

void control_item_draw_execute(void* ctrl) {
    if (g_backup_control_item_draw == nullptr) return;
    bool is_three_slot = false;
    const result::CraftResultApi* api = craft_api();
    if (api->three_slot_mode_active(craft_mix_type()) && is_stuff_ctrl(ctrl)) {
        is_three_slot = true;
    }
    if (!is_three_slot) {
        g_backup_control_item_draw(ctrl);
        return;
    }
    const bool prev = g_drawing_three_slot_slot.exchange(true, std::memory_order_acq_rel);
    g_backup_control_item_draw(ctrl);
    g_drawing_three_slot_slot.store(prev, std::memory_order_release);
}

void item_draw_porting_execute(void* item, int32_t x, int32_t y, int32_t type, int32_t show_count) {
    if (g_backup_item_draw_porting == nullptr) return;
    if (g_drawing_three_slot_slot.load(std::memory_order_acquire)) show_count = 0;
    g_backup_item_draw_porting(item, x, y, type, show_count);
}

// ---------------------------------------------------------------------------
// wrapper：模块配方文案（「升阶」）的三个绘制窗口
// ---------------------------------------------------------------------------
void button_recipe_draw_execute(void* ctrl) {
    TextScopeGuard scope(kTextScopeRecipeButton);
    if (g_backup_button_recipe_draw != nullptr) g_backup_button_recipe_draw(ctrl);
}

void uimix_process_execute() {
    if (g_backup_uimix_process != nullptr) g_backup_uimix_process();
    // 控件创建/状态切换只在原生 Process 阶段执行，绘制阶段只绘制。
    // 页面行点击的切页由合成面板组件在其内部处理，原生 hook 不直接切页。
    overlay_process();
}

void uimix_draw_execute() {
    TextScopeGuard scope(kTextScopePanelTitle);
    // UIMix_Draw 的第一次文本读取就是标题；只替换这一次，避免影响描述/配方文案。
    g_title_text_pending = true;
    if (g_backup_uimix_draw != nullptr) g_backup_uimix_draw();
    g_title_text_pending = false;
    overlay_draw();
}

void scene_terminate_mix_execute() {
    log_message(kLogInfo, "overlay scene terminate reason=scene_terminate");
    // 先清理模块控件，再让游戏销毁 UIMix 子树；否则模块保存的句柄会悬垂。
    overlay_terminate();
    if (g_backup_scene_terminate != nullptr) g_backup_scene_terminate();
}

uint64_t scene_event_mix_execute(uint64_t event, uint64_t param, uint64_t param2) {
    // 配方列表展开时由场景事件按两行绝对矩形命中选择页面：原生行 ExecuteProc 在
    // C18Q 面板触摸链上不可靠（实测点击无回调），坐标命中不依赖控件事件分发。
    if (overlay_page_list_event(event, param)) return 1;
    if (g_backup_scene_event != nullptr) return g_backup_scene_event(event, param, param2);
    return 0;
}

void menu_list_draw_execute(void* ctrl) {
    TextScopeGuard scope(kTextScopePageTab);
    if (g_backup_menu_list_draw != nullptr) g_backup_menu_list_draw(ctrl);
}

// ---------------------------------------------------------------------------
// wrapper：清空填入格（UIMix_ResetStuffItemControl）
// ---------------------------------------------------------------------------
void reset_stuff_execute() {
    if (g_backup_reset_stuff == nullptr) return;
    // 原版清空始终执行；补选首空槽是 QoL 会话行为，只在覆盖页会话激活（合成/升阶页）
    // 时附加。type0 药水、type2 装备继承、type4 传说装备等变体自带合成链的原版清空
    // 必须保持原版选中行为，QoL 不得改写。补选判据用 ui_mode 而非覆盖页 g_active：
    // g_active 在组件 start 返回后才置 true，覆盖不到启动期原生 enter_view 链上的
    // 首次进入补选（ui_mode 在 start 前已置位）。
    g_backup_reset_stuff();
    if (!craft_reselect_mode_active()) return;
    craft_select_first_empty_stuff_slot();
}

// ---------------------------------------------------------------------------
// 9 条资源声明（7 核心 required/fail-closed + 2 装饰 optional/fail-soft）
// ---------------------------------------------------------------------------
// gate=nullptr：资源跟随插件 lifecycle（唯一开关 custom_recipe.recipes）。
#define CRAFT_CLAIM(ID, SYM, HANDLER, REQ, FAIL)                                         \
    {                                                                                     \
        ID, SYM, contracts::ResourceMechanism::kEntryHook, contracts::ResourcePolicy::kPrivate, \
            REQ, FAIL, true, kOwner,                                                      \
            "UIMix 合成器界面 hook；wrapper 只做界面判断/呈现，配方判定经内部结果 API", \
            nullptr, 120, reinterpret_cast<void*>(HANDLER)                                \
    }

const contracts::ResourceClaim kClaims[] = {
    // 7 核心 required/fail-closed：放料、合成、产物、UIMix 绘制/Process 宿主与场景进出
    //（入口按钮与左侧覆盖视图）。
    CRAFT_CLAIM("hook:UIMix_ButtonInvenItemSelectExe", "F_UIMIX_BUTTON_INVEN_ITEM_SELECT_EXE_VMA",
                &place_execute, contracts::ResourceRequirement::kRequired,
                contracts::ResourceFailure::kFailClosed),
    CRAFT_CLAIM("hook:UIMix_ButtonMixingExe", "F_UIMIX_BUTTON_MIXING_EXE_VMA", &craft_execute,
                contracts::ResourceRequirement::kRequired,
                contracts::ResourceFailure::kFailClosed),
    CRAFT_CLAIM("hook:MIXSYSTEM_MakeItem", "F_MAKE_MIX_VMA", &make_item_execute,
                contracts::ResourceRequirement::kRequired,
                contracts::ResourceFailure::kFailClosed),
    CRAFT_CLAIM("hook:UIMix_Draw", "F_UIMIX_DRAW_VMA", &uimix_draw_execute,
                contracts::ResourceRequirement::kRequired, contracts::ResourceFailure::kFailClosed),
    CRAFT_CLAIM("hook:UIMix_Process", "F_UIMIX_PROCESS_VMA", &uimix_process_execute,
                contracts::ResourceRequirement::kRequired, contracts::ResourceFailure::kFailClosed),
    CRAFT_CLAIM("hook:Scene_Terminate_POPUP_SC_MIX", "F_SCENE_TERMINATE_MIX_VMA",
                &scene_terminate_mix_execute, contracts::ResourceRequirement::kRequired,
                contracts::ResourceFailure::kFailClosed),
    CRAFT_CLAIM("hook:Scene_Event_POPUP_SC_MIX", "F_SCENE_EVENT_MIX_VMA",
                &scene_event_mix_execute, contracts::ResourceRequirement::kRequired,
                contracts::ResourceFailure::kFailClosed),
    // 清格后补选中首个空格（只在覆盖页会话激活时附加，见 reset_stuff_execute）；
    // 失败只 degraded，不影响合成主链。
    CRAFT_CLAIM("hook:UIMix_ResetStuffItemControl", "F_UIMIX_RESET_STUFF_ITEM_CONTROL_VMA",
                &reset_stuff_execute, contracts::ResourceRequirement::kOptional,
                contracts::ResourceFailure::kFailSoft),
    // 覆盖视图页面行点击识别（optional/fail-soft）：页面行命中时交合成面板组件消费
    //（不选原生配方、不改 mixType），普通配方行仍转调原版。
    // hook 缺失时行点击回落原生配方选择，覆盖视图切页退化为箭头入口不可用，只 degraded。
    CRAFT_CLAIM("hook:UIMix_ButtonRecipeExe", "F_UIMIX_BUTTON_RECIPE_EXE_VMA", &recipe_execute,
                contracts::ResourceRequirement::kOptional,
                contracts::ResourceFailure::kFailSoft),
};
#undef CRAFT_CLAIM

constexpr uint32_t kClaimCount = sizeof(kClaims) / sizeof(kClaims[0]);
static_assert(kClaimCount == qol::features::custom_recipe::kResourceCount,
              "custom_recipe: UI claims must match kResourceCount");

void clear_backups() {
    g_backup_place = nullptr;
    g_backup_mixing = nullptr;
    g_backup_make_item = nullptr;
    g_backup_menu = nullptr;
    g_backup_recipe = nullptr;
    g_backup_control_item_draw = nullptr;
    g_backup_item_draw_porting = nullptr;
    g_backup_button_recipe_draw = nullptr;
    g_backup_uimix_draw = nullptr;
    g_backup_uimix_process = nullptr;
    g_backup_scene_terminate = nullptr;
    g_backup_scene_event = nullptr;
    g_backup_menu_list_draw = nullptr;
    g_backup_reset_stuff = nullptr;
}

int32_t on_resource_ready_impl(const char* resource_id, void* backup) {
    if (resource_id == nullptr) return 1;
    if (std::strcmp(resource_id, kResourcePlace) == 0) {
        g_backup_place = reinterpret_cast<UIMixButtonInvenItemSelectExeFn>(backup);
    } else if (std::strcmp(resource_id, kResourceMixing) == 0) {
        g_backup_mixing = reinterpret_cast<UIMixButtonMixingExeFn>(backup);
    } else if (std::strcmp(resource_id, kResourceMakeItem) == 0) {
        g_backup_make_item = reinterpret_cast<MakeMixFn>(backup);
    } else if (std::strcmp(resource_id, kResourceMenu) == 0) {
        g_backup_menu = reinterpret_cast<UIMixButtonMenuListExeFn>(backup);
    } else if (std::strcmp(resource_id, kResourceRecipe) == 0) {
        g_backup_recipe = reinterpret_cast<UIMixButtonRecipeExeFn>(backup);
    } else if (std::strcmp(resource_id, kResourceControlItemDraw) == 0) {
        g_backup_control_item_draw = reinterpret_cast<ControlItemDrawFn>(backup);
    } else if (std::strcmp(resource_id, kResourceItemDrawPorting) == 0) {
        g_backup_item_draw_porting = reinterpret_cast<ItemDrawPortingFn>(backup);
    } else if (std::strcmp(resource_id, kResourceButtonRecipeDraw) == 0) {
        g_backup_button_recipe_draw = reinterpret_cast<UIMixButtonRecipeDrawFn>(backup);
    } else if (std::strcmp(resource_id, kResourceUimixDraw) == 0) {
        g_backup_uimix_draw = reinterpret_cast<UIMixDrawFn>(backup);
    } else if (std::strcmp(resource_id, kResourceUimixProcess) == 0) {
        g_backup_uimix_process = reinterpret_cast<UIMixProcessFn>(backup);
    } else if (std::strcmp(resource_id, kResourceSceneTerminate) == 0) {
        g_backup_scene_terminate = reinterpret_cast<UIMixProcessFn>(backup);
    } else if (std::strcmp(resource_id, kResourceSceneEvent) == 0) {
        g_backup_scene_event = reinterpret_cast<UIMixSceneEventFn>(backup);
    } else if (std::strcmp(resource_id, kResourceMenuListDraw) == 0) {
        g_backup_menu_list_draw = reinterpret_cast<UIMixButtonMenuListDrawFn>(backup);
    } else if (std::strcmp(resource_id, kResourceResetStuff) == 0) {
        g_backup_reset_stuff = reinterpret_cast<UIMixResetStuffItemControlFn>(backup);
    } else {
        return 1;  // 未知资源：fail-closed（宿主按 resource_ready_failed 回滚）
    }
    return 0;
}

}  // namespace

bool craft_reselect_mode_active() {
    // 用 ui_mode 而非覆盖页 g_active 作判据：g_active 在组件 start 返回后才置 true，
    // 覆盖不到启动期间原生 enter_view 链上的首次补选；ui_mode 由 start_overlay 在
    // start 之前置位、stop/启动失败即回 kNone，功能关闭时 set_enabled(false) 也回 kNone。
    if (!qol::features::custom_recipe::enabled()) return false;
    return qol::features::custom_recipe::ui_mode() != UiMode::kNone;
}

void execute_primary(void* native_context) {
    // 覆盖视图组件的动作回调入口：复用合成按钮 wrapper 的同一判定链。
    // native_context 是触发本次动作的原生按钮指针，可为空；模块模式下分支不会转调原函数。
    // 执行链路内的原生刷新/StartMix 会把选中袋重置回原版袋 0：执行前保存、返回后
    // 写回并只刷新当前袋；确认是异步弹窗，真正的扣料收尾由各确认回调自行保留袋。
    int32_t saved_bag = -1;
    const bool known = craft_read_current_bag(&saved_bag);
    execute_primary_impl(native_context);
    if (known && saved_bag >= 0) (void)craft_set_current_bag(saved_bag);
    craft_refresh_inventory_preserving_bag();
}

void request_primary_action() { execute_primary(nullptr); }

const contracts::ResourceClaim* claims(uint32_t* out_count) {
    if (out_count != nullptr) *out_count = kClaimCount;
    return kClaims;
}

bool core_backups_ready() { return core_backups_ready_impl(); }

int32_t on_resource_ready(contracts::PluginContext& ctx, const char* resource_id, void* backup) {
    if (ctx.sdk == nullptr) return 1;
    set_context(ctx);
    return on_resource_ready_impl(resource_id, backup);
}

bool bind(contracts::PluginContext& ctx, const contracts::ItemFactsApi* item_facts,
          const contracts::CraftFactsApi* craft_facts,
          const contracts::QolCustomRecipeWritePort* recipe_write_port,
          const contracts::QolCraftUiWritePort* ui_write_port,
          const contracts::TextLayerApi* text_api) {
    (void)text_api;
    if (ctx.sdk == nullptr || item_facts == nullptr || craft_facts == nullptr ||
        ui_write_port == nullptr) {
        clear();
        return false;
    }
    set_item_facts(item_facts);
    set_craft_facts(craft_facts);
    set_write_port(ui_write_port);
    set_recipe_write_port(recipe_write_port);
    set_context(ctx);
    g_text_api = text_api;
    if (g_text_api != nullptr && g_text_api->subscribe != nullptr && g_text_subscription == 0) {
        g_text_subscription = g_text_api->subscribe(
            contracts::kTextPhaseAfter, contracts::kTextConsumerModify,
            &title_text_consumer, nullptr);
    }
    return true;
}

void clear() {
    if (g_text_api != nullptr && g_text_api->unsubscribe != nullptr &&
        g_text_subscription != 0) {
        g_text_api->unsubscribe(g_text_subscription);
    }
    g_text_subscription = 0;
    g_text_api = nullptr;
    overlay_clear();
    set_item_facts(nullptr);
    set_craft_facts(nullptr);
    set_write_port(nullptr);
    set_recipe_write_port(nullptr);
    g_drawing_three_slot_slot.store(false, std::memory_order_release);
    clear_backups();
}

}  // namespace qol::features::custom_recipe::ui
