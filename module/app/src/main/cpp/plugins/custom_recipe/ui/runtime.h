#pragma once

#include <cstdint>

#include "../../../contracts/craft_facts.h"
#include "../../../contracts/game_ports/craft_ui_write_port.h"
#include "../../../contracts/game_ports/custom_recipe_write_port.h"
#include "../../../contracts/item_facts.h"
#include "../../../contracts/plugin.h"
#include "../../../contracts/text_layer.h"

namespace qol::features::custom_recipe::ui {

const contracts::ResourceClaim* claims(uint32_t* out_count);
bool core_backups_ready();
int32_t on_resource_ready(contracts::PluginContext& ctx, const char* resource_id,
                          void* backup);

bool bind(contracts::PluginContext& ctx, const contracts::ItemFactsApi* item_facts,
          const contracts::CraftFactsApi* craft_facts,
          const contracts::QolCustomRecipeWritePort* recipe_write_port,
          const contracts::QolCraftUiWritePort* ui_write_port,
          const contracts::TextLayerApi* text_api);
void clear();

// 新左侧覆盖视图的“合成/升阶”动作入口：复用原 UIMix_ButtonMixingExe wrapper 的同一判定链。
// 不要求原生按钮控件指针；仅在模块模式（kCraft/kUpgrade）下受理，其它模式直接返回。
void request_primary_action();
// 供覆盖视图组件回调调用：执行一次模块主动作，保存/恢复当前袋。
// native_context 是触发本次动作的原生按钮指针，可为空。
void execute_primary(void* native_context);

// QoL 补选首空槽的受支持模式：功能开启且覆盖页会话激活（合成/升阶覆盖页）。
// UIMix_ResetStuffItemControl 清空后的补选与页签进入补选共用本判定；覆盖页未激活
// （原生菜单、type0/2/4 变体自带合成）时返回 false，hook 只透传原版行为。
bool craft_reselect_mode_active();

}  // namespace qol::features::custom_recipe::ui
