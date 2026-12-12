#pragma once

#include <cstdint>

#include "contracts/plugin.h"

namespace qol::features::apply_stuff {

constexpr uint32_t kResourceCount = 2;

const contracts::PluginDescriptor& plugin_descriptor();

}  // namespace qol::features::apply_stuff
