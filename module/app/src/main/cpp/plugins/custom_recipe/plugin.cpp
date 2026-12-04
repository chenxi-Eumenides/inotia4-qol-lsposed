#include "plugin.h"

#include <cstdint>
#include <cstring>

#include "../../contracts/attribute_quality.h"
#include "../../contracts/bag.h"
#include "../../contracts/craft_commands.h"
#include "../../contracts/craft_facts.h"
#include "../../contracts/game_ports/craft_ui_write_port.h"
#include "../../contracts/game_ports/custom_recipe_write_port.h"
#include "../../contracts/inventory_action.h"
#include "../../contracts/inventory_slot.h"
#include "../../contracts/inventory_transfer.h"
#include "../../contracts/item_facts.h"
#include "../../contracts/item_payload.h"
#include "../../contracts/save_facts.h"
#include "../../contracts/synthesis_panel.h"
#include "../../contracts/text_layer.h"
#include "../../contracts/version.h"
#include "result/feature.h"
#include "ui/feature.h"
#include "ui/runtime.h"

// 自定义合成配方插件：结果层 + UIMix 左侧覆盖视图（单一 owner）。
//
// 门禁：descriptor feature `custom_recipe.recipes`（默认 false，用户可见唯一开关）。
//   · feature 开 → 插件活跃：required 依赖/端口校验 → 内部注册（typed handlers、UI 本地备份）→
//     资源事务（7 核心 required fail-closed + 2 装饰 optional fail-soft）→ on_enabled 在
//     核心 hook 备齐时打开业务门禁。
//   · feature 关 → on_toggle 立即 set_enabled(false)（残留面板 fail-closed、在途确认作废）；
//     宿主 drain 后按资源逆序释放 hooks。
// craft_result 不再经 capability registry 对外提供；UI 子层直接调用父命名空间结果 API。

namespace qol::features::custom_recipe {
namespace {

constexpr const char* kPluginId = "custom_recipe";
constexpr const char* kPluginVersion = "0.1.0";

bool write_stuff_need_handler(void*, const uint8_t* payload, uint32_t size);
bool set_stuff_item_handler(void*, const uint8_t* payload, uint32_t size);

struct ResourceClaimTable {
    contracts::ResourceClaim items[16];
    uint32_t count = 0;
};

const ResourceClaimTable& resource_claim_table() {
    static const ResourceClaimTable table = [] {
        ResourceClaimTable combined{};
        uint32_t ui_count = 0;
        const contracts::ResourceClaim* ui_claims = ui::claims(&ui_count);
        for (uint32_t i = 0; i < ui_count && combined.count < 16; ++i) {
            combined.items[combined.count++] = ui_claims[i];
        }
        return combined;
    }();
    return table;
}

bool ui_write_port_ready(const contracts::QolCraftUiWritePort* port) {
    if (port == nullptr ||
        !contracts::satisfies(port->abi_version,
                              {contracts::kQolPortCraftUiWriteVersion.major,
                               contracts::kQolPortCraftUiWriteVersion.minor})) {
        return false;
    }
    return port->init_mixing_state != nullptr && port->reset_stuff_item_control != nullptr &&
           port->refresh_inventory_items != nullptr &&
           port->select_first_empty_stuff_slot != nullptr && port->set_ui_type != nullptr &&
           port->set_selected_recipe != nullptr && port->play_sound != nullptr &&
           port->show_text != nullptr && port->show_yesno_from_text != nullptr &&
           port->set_target_slot_item != nullptr && port->set_cost_zero != nullptr &&
           port->delegate_start_mix_with_cost != nullptr && port->enter_view != nullptr &&
           port->set_left_controls_visible != nullptr &&
           // v1.5：覆盖视图原生配方列表（prepare/toggle/行命中识别/关闭）与升阶材料槽收拢。
           port->prepare_page_recipe_list != nullptr &&
           port->toggle_page_recipe_list != nullptr &&
           port->page_recipe_row_index != nullptr &&
           port->end_page_recipe_list != nullptr &&
           port->set_upgrade_material_slot != nullptr &&
           port->set_page_recipe_list_open != nullptr &&
           port->page_recipe_list_is_open != nullptr &&
           port->set_mix_type != nullptr &&
           // v1.5 尾部：原生 chrome 备份/恢复（覆盖视图退出后还原原生 UIMix）。
           port->capture_native_chrome != nullptr &&
           port->restore_native_chrome != nullptr;
}

bool recipe_write_port_ready(const contracts::QolCustomRecipeWritePort* port) {
    if (port == nullptr ||
        !contracts::satisfies(port->abi_version,
                              {contracts::kQolPortCustomRecipeWriteVersion.major,
                               contracts::kQolPortCustomRecipeWriteVersion.minor})) {
        return false;
    }
    return port->write_stuff_need != nullptr && port->set_stuff_item != nullptr &&
           port->description_set_off != nullptr && port->read_jewel_word != nullptr &&
           port->random_inclusive != nullptr &&
           // v1.6 尾部：三格特殊装备产物按稀有度补随机装备词条。
           port->roll_equipment_options != nullptr;
}

int plugin_install(contracts::PluginContext& ctx) {
    if (ctx.sdk == nullptr || ctx.game == nullptr || ctx.sdk->capabilities.require == nullptr) {
        return 1;
    }
    if (ctx.ports == nullptr || ctx.port_count != 2 || ctx.ports[0] == nullptr || ctx.ports[1] == nullptr) {
        return 1;
    }
    const auto* recipe_write_port =
        static_cast<const contracts::QolCustomRecipeWritePort*>(ctx.ports[0]);
    const auto* ui_write_port =
        static_cast<const contracts::QolCraftUiWritePort*>(ctx.ports[1]);
    if (!recipe_write_port_ready(recipe_write_port) || !ui_write_port_ready(ui_write_port)) {
        return 1;
    }
    if (ctx.sdk->commands.register_typed_handler == nullptr ||
        ctx.sdk->commands.unregister_typed_handler == nullptr) {
        return 1;
    }

    const void* iface = nullptr;
    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kItemFactsCapabilityId,
            {contracts::kItemFactsVersionMajor, contracts::kItemFactsVersionMinor}, &iface)) ||
        iface == nullptr ||
        !contracts::item_facts_api_size_valid(static_cast<const contracts::ItemFactsApi*>(iface))) {
        return 1;
    }
    const auto* item_facts = static_cast<const contracts::ItemFactsApi*>(iface);
    if (item_facts->item_type == nullptr) return 1;

    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kCraftFactsCapabilityId,
            {contracts::kCraftFactsVersion.major, contracts::kCraftFactsVersion.minor}, &iface)) ||
        iface == nullptr) {
        return 1;
    }
    const auto* craft_facts = static_cast<const contracts::CraftFactsApi*>(iface);

    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kSaveFactsCapabilityId,
            {contracts::kSaveFactsVersionMajor, contracts::kSaveFactsVersionMinor}, &iface)) ||
        iface == nullptr) {
        return 1;
    }
    const auto* save_facts = static_cast<const contracts::SaveFactsApi*>(iface);
    if (save_facts->current_slot == nullptr || save_facts->slot_times == nullptr) return 1;

    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kInventoryActionCapabilityId,
            {contracts::kInventoryActionVersionMajor, contracts::kInventoryActionVersionMinor},
            &iface)) ||
        iface == nullptr ||
        !contracts::inventory_action_api_valid(
            static_cast<const contracts::InventoryActionApi*>(iface))) {
        return 1;
    }
    const auto* inventory_action = static_cast<const contracts::InventoryActionApi*>(iface);

    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kItemPayloadCapabilityId,
            {contracts::kItemPayloadVersionMajor, contracts::kItemPayloadVersionMinor}, &iface)) ||
        iface == nullptr ||
        !contracts::item_payload_api_valid(static_cast<const contracts::ItemPayloadApi*>(iface))) {
        return 1;
    }
    const auto* item_payload = static_cast<const contracts::ItemPayloadApi*>(iface);

    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kInventoryTransferCapabilityId,
            {contracts::kInventoryTransferVersion.major, contracts::kInventoryTransferVersion.minor},
            &iface)) ||
        iface == nullptr ||
        !contracts::qol_inventory_transfer_api_valid(
            static_cast<const contracts::QolInventoryTransferApi*>(iface))) {
        return 1;
    }
    const auto* inventory_transfer =
        static_cast<const contracts::QolInventoryTransferApi*>(iface);

    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kInventorySlotCapabilityId,
            {contracts::kInventorySlotVersion.major, contracts::kInventorySlotVersion.minor},
            &iface)) ||
        iface == nullptr) {
        return 1;
    }
    const auto* inventory_slot = static_cast<const contracts::QolInventorySlotApi*>(iface);
    if (inventory_slot->view == nullptr) return 1;

    // 可选：扩展背包物品按句柄定位要枚举注册袋源；缺失时该类物品回退原版类别入口。
    const contracts::QolBagSourceRegistryApi* bag_source_registry = nullptr;
    iface = nullptr;
    if (contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kBagSourceCapabilityId,
            {contracts::kBagSourceVersion.major, contracts::kBagSourceVersion.minor}, &iface)) &&
        iface != nullptr) {
        const auto* registry = static_cast<const contracts::QolBagSourceRegistryApi*>(iface);
        if (registry->struct_size >= sizeof(contracts::QolBagSourceRegistryApi) &&
            registry->source_count != nullptr && registry->source_at != nullptr) {
            bag_source_registry = registry;
        }
    }

    // 标题文本替换：UIMix 标题由 UIMix_Draw 直接画，必须走共享文本层，不能叠 label。
    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kTextLayerCapabilityId,
            {contracts::kTextLayerVersionMajor, contracts::kTextLayerVersionMinor}, &iface)) ||
        iface == nullptr) {
        return 1;
    }
    const auto* text_api = static_cast<const contracts::TextLayerApi*>(iface);
    if (text_api->subscribe == nullptr || text_api->unsubscribe == nullptr) return 1;

    // 合成面板组件契约：页面编排/切页/动作路由由组件承担，原生 hook 只转发事件。
    // ABI 尾追加约束：size 必须 >= 本编译单元可见的完整 struct。
    iface = nullptr;
    if (!contracts::succeeded(ctx.sdk->capabilities.require(
            contracts::kSynthesisPanelCapabilityId,
            {contracts::kSynthesisPanelVersionMajor, contracts::kSynthesisPanelVersionMinor},
            &iface)) ||
        iface == nullptr) {
        return 1;
    }
    const auto* synthesis_panel = static_cast<const contracts::SynthesisPanelApi*>(iface);
    if (synthesis_panel->size < sizeof(contracts::SynthesisPanelApi) ||
        synthesis_panel->start == nullptr || synthesis_panel->update == nullptr ||
        synthesis_panel->on_action == nullptr || synthesis_panel->on_row_control == nullptr ||
        synthesis_panel->on_pointer == nullptr || synthesis_panel->process == nullptr ||
        synthesis_panel->refresh == nullptr || synthesis_panel->stop == nullptr ||
        synthesis_panel->active == nullptr ||
        synthesis_panel->current_page == nullptr) {
        return 1;
    }

    // 通过校验后开始登记；任何中途失败立即幂等清理本次注册，不依赖 Host 后帧清理。
    if (ctx.sdk->commands
            .register_typed_handler(contracts::kCraftWriteStuffNeedHandlerId,
                                    &write_stuff_need_handler, nullptr)
            .ok != kQolOk) {
        return 1;
    }
    if (ctx.sdk->commands
            .register_typed_handler(contracts::kCraftSetStuffItemHandlerId,
                                    &set_stuff_item_handler, nullptr)
            .ok != kQolOk) {
        (void)ctx.sdk->commands.unregister_typed_handler(
            contracts::kCraftWriteStuffNeedHandlerId);
        return 1;
    }
    if (!ui::bind(ctx, item_facts, craft_facts, recipe_write_port, ui_write_port, text_api)) {
        (void)ctx.sdk->commands.unregister_typed_handler(
            contracts::kCraftSetStuffItemHandlerId);
        (void)ctx.sdk->commands.unregister_typed_handler(
            contracts::kCraftWriteStuffNeedHandlerId);
        return 1;
    }

    set_item_facts(item_facts);
    set_craft_facts(craft_facts);
    set_save_facts(save_facts);
    set_write_port(recipe_write_port);
    set_inventory_action(inventory_action);
    set_inventory_slot(inventory_slot);
    set_item_payload(item_payload);
    set_inventory_transfer(inventory_transfer);
    set_bag_source_registry(bag_source_registry);
    set_context(ctx);
    // 进档重建动态特殊装备配方；订阅经 Host SDK 事件总线完成。
    register_dynamic_recipes();
    // 门禁由 on_enabled 打开：核心 hook 备齐前不得执行业务。
    return 0;
}

void plugin_deactivate(contracts::PluginContext& ctx) {
    (void)ctx;
    set_enabled(false);
    if (host_sdk() != nullptr && host_sdk()->commands.unregister_typed_handler != nullptr) {
        (void)host_sdk()->commands.unregister_typed_handler(
            contracts::kCraftWriteStuffNeedHandlerId);
        (void)host_sdk()->commands.unregister_typed_handler(contracts::kCraftSetStuffItemHandlerId);
    }
    unregister_dynamic_recipes();
    ui::clear();
    set_item_facts(nullptr);
    set_craft_facts(nullptr);
    set_save_facts(nullptr);
    set_write_port(nullptr);
    set_inventory_action(nullptr);
    set_inventory_slot(nullptr);
    set_item_payload(nullptr);
    set_inventory_transfer(nullptr);
    set_bag_source_registry(nullptr);
}

void plugin_on_enabled(contracts::PluginContext& ctx) {
    if (ctx.sdk == nullptr || ctx.game == nullptr) return;
    set_context(ctx);
    // 仅当核心 hook 备份齐备时才打开业务门禁。
    if (ui::core_backups_ready()) {
        set_enabled(true);
    }
}

void plugin_on_disabled(contracts::PluginContext& ctx) {
    (void)ctx;
    // 先关业务门禁并作废在途确认；随后宿主 drain 并按资源逆序释放。
    set_enabled(false);
}

void plugin_fill_status(contracts::PluginStatusOut& out) {
    out.enabled = enabled();
    out.error = nullptr;
}

int32_t on_resource_ready(contracts::PluginContext& ctx, const char* resource_id, void* backup) {
    return ui::on_resource_ready(ctx, resource_id, backup);
}

// optional_requires=[attribute.quality, inventory.bag_source]：
// 可选依赖缺失/失效只置 degraded，不级联停用。bag_source 缺失时扩展背包物品的扣料回退
// 原版类别入口。
const contracts::CapabilityRequirement kOptionalRequires[] = {
    {contracts::kAttributeQualityCapabilityId,
     QolVersionRange{static_cast<uint16_t>(contracts::kAttributeQualityVersionMajor),
                     static_cast<uint16_t>(contracts::kAttributeQualityVersionMinor)}},
    {contracts::kBagSourceCapabilityId,
     {contracts::kBagSourceVersion.major, contracts::kBagSourceVersion.minor}},
};

const contracts::CapabilityRequirement kRequires[] = {
    {contracts::kItemFactsCapabilityId,
     QolVersionRange{static_cast<uint16_t>(contracts::kItemFactsVersionMajor),
                      static_cast<uint16_t>(contracts::kItemFactsVersionMinor)}},
    {contracts::kCraftFactsCapabilityId,
     {contracts::kCraftFactsVersion.major, contracts::kCraftFactsVersion.minor}},
    {contracts::kSaveFactsCapabilityId,
     {contracts::kSaveFactsVersionMajor, contracts::kSaveFactsVersionMinor}},
    // 每格材料按填入槽扣减（discard）由 core.item 的 inventory.action 承担；
    // handle → 显式袋引用由同一 owner 的 inventory.slot 定位（注册袋源见 optional 依赖）。
    {contracts::kInventoryActionCapabilityId,
     {contracts::kInventoryActionVersionMajor, contracts::kInventoryActionVersionMinor}},
    {contracts::kInventorySlotCapabilityId,
     {contracts::kInventorySlotVersion.major, contracts::kInventorySlotVersion.minor}},
    // 升阶/产物配置：payload 生成并原地写对象 + provider 权威副本提交。
    {contracts::kItemPayloadCapabilityId,
     {contracts::kItemPayloadVersionMajor, contracts::kItemPayloadVersionMinor}},
    {contracts::kInventoryTransferCapabilityId,
     {contracts::kInventoryTransferVersion.major, contracts::kInventoryTransferVersion.minor}},
    {contracts::kTextLayerCapabilityId,
     {contracts::kTextLayerVersionMajor, contracts::kTextLayerVersionMinor}},
    // 覆盖视图页面编排/切页/动作路由由通用合成面板组件承担。
    {contracts::kSynthesisPanelCapabilityId,
     {contracts::kSynthesisPanelVersionMajor, contracts::kSynthesisPanelVersionMinor}},
};

// 两条写端口：custom recipe 结果/材料写面、UIMix 控件写面。
const contracts::QolPortRequirement kPorts[] = {
    {contracts::QolPortId::QOL_PORT_CUSTOM_RECIPE_WRITE,
     {contracts::kQolPortCustomRecipeWriteVersion.major,
      contracts::kQolPortCustomRecipeWriteVersion.minor}},
    {contracts::QolPortId::QOL_PORT_CRAFT_UI_WRITE,
     {contracts::kQolPortCraftUiWriteVersion.major,
      contracts::kQolPortCraftUiWriteVersion.minor}},
};

bool write_stuff_need_handler(void*, const uint8_t* payload, uint32_t size) {
    return handle_write_stuff_need_command(payload, size);
}

bool set_stuff_item_handler(void*, const uint8_t* payload, uint32_t size) {
    return handle_set_stuff_item_command(payload, size);
}

}  // namespace

const contracts::PluginDescriptor& plugin_descriptor() {
    const ResourceClaimTable& claim_table = resource_claim_table();
    // 唯一可见开关。on_toggle 关闭时同步镜像到内部 enabled（残留面板 fail-closed）；
    // 打开时不提前开门禁，由 on_enabled 在资源就绪后处理。
    static constexpr contracts::FeatureDefinition kFeatures[] = {
        {"custom_recipe.recipes", 0, contracts::FeatureCategory::kGameplay,
         contracts::FeatureType::kToggle, "自定义合成", "优化合成并添加更多配方",
         [](contracts::PluginContext&, uint8_t enabled) -> QolResult {
             if (enabled == 0) set_enabled(false);
             return contracts::ok();
          },
          nullptr, nullptr, -1},
    };
    static const contracts::PluginDescriptor descriptor = {
        kPluginId,
        kPluginVersion,
        9, kRequires,  // requires=item.facts + craft.facts + save.facts +
                       //           inventory.action + inventory.slot + item.payload +
                       //           inventory.transfer + text_layer + synthesis_panel
        2, kOptionalRequires,    // optional_requires=[attribute.quality, inventory.bag_source]
        0, nullptr,              // provides=无（craft_result 内部化）
        claim_table.count, claim_table.items,  // resources=9 UI hooks
        0, nullptr,              // jni
        &plugin_install,
        &plugin_deactivate,
        &plugin_on_enabled,
        &plugin_on_disabled,
        &plugin_fill_status,
        &on_resource_ready,
        kPorts, 2,
        nullptr, 0,
        kFeatures, 1,
    };
    return descriptor;
}

}  // namespace qol::features::custom_recipe
