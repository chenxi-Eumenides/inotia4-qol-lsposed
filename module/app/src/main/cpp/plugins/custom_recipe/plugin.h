#pragma once

#include <cstdint>

#include "../../contracts/plugin.h"

// 自定义合成配方插件清单入口（ARCHITECTURE.md §3.3；C2 Step 4）。
//
// 结果 API 由本插件内部 UI 子层调用，不对外提供 capability。required `save.facts` v1.1
// 提供进档时角色创建时间 seed；optional_requires `attribute.quality`（宝石档位判定，缺失只
// degraded、不级联）。不再注入 RECIPEBASE/MIXTUREBASE；仅保留放料/合成/产物/绘制/
// 配方点击/清格 hook（7 required + 2 optional）。

namespace qol::features::custom_recipe {

inline constexpr uint32_t kResourceCount = 9;

const contracts::PluginDescriptor& plugin_descriptor();

}  // namespace qol::features::custom_recipe
