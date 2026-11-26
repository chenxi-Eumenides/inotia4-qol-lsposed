#include "game/adapter_ports/world_port.h"

#include <cstring>
#include <string>

#include "contracts/game_ports/ports.h"
#include "game/access/game_access.h"
#include "game/nav/game_nav.h"
#include "game/symbols/game_symbols.h"
#include "game/access/world.h"
#include "game/state/game_state.h"

namespace qol::game {
namespace {

using QolResult = ::QolResult;

QolResult error_result(int32_t code, const char* message) {
    return contracts::error(code, message, static_cast<uint32_t>(std::strlen(message)));
}

QolResult not_ready() { return error_result(kQolErrNotReady, "not ready"); }

QolResult read_current_map_id(int32_t* out);

QolResult copy_json(const std::string& json, char* out, uint32_t capacity, uint32_t* out_size) {
    if (out == nullptr || out_size == nullptr || capacity == 0) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    if (json.size() >= capacity) return error_result(kQolErrBlocked, "json buffer too small");
    std::memcpy(out, json.data(), json.size());
    out[json.size()] = '\0';
    *out_size = static_cast<uint32_t>(json.size());
    return contracts::ok();
}

QolResult read_json(std::string (*builder)(), char* out, uint32_t capacity, uint32_t* out_size) {
    if (builder == nullptr) return error_result(kQolErrInvalidArgument, "invalid builder");
    return copy_json(builder(), out, capacity, out_size);
}

// 旧全局 exits.json 注入（nativeSetWorldMapExits → world_port_set_map_exits_json）已删
// （raw 基线方案收口）：当前图出口无运行时数据源，恒空数组；指定图的静态出口由
// raw qmap 承担（core.data static.data capability，HTTP 侧 /api/world/maps/{id}/exits）。
QolResult read_exits_json(char* out, uint32_t capacity, uint32_t* out_size) {
    return copy_json("{\"exits\":[]}", out, capacity, out_size);
}

QolResult read_navigation(contracts::QolWorldNavigation* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    std::memset(out, 0, sizeof(*out));
    if (!game_in_world()) return not_ready();
    void* hero = lead_member();
    const uint8_t* tiles = nav_tiles();
    if (hero == nullptr || tiles == nullptr) return not_ready();

    auto* hero_bytes = reinterpret_cast<uint8_t*>(hero);
    out->player_x = *reinterpret_cast<int16_t*>(hero_bytes + C_POS_X);
    out->player_y = *reinterpret_cast<int16_t*>(hero_bytes + C_POS_Y);
    for (uint32_t i = 0; i < contracts::kWorldNavTileCount; ++i) {
        const int tx = static_cast<int>(i % contracts::kWorldNavWidth);
        const int ty = static_cast<int>(i / contracts::kWorldNavWidth);
        out->blocked[i] = nav_blocked(tiles, tx, ty) ? 1 : 0;
    }
    bool unit_blocks[contracts::kWorldNavTileCount];
    nav_unit_blocks(unit_blocks);
    for (uint32_t i = 0; i < contracts::kWorldNavTileCount; ++i) {
        out->unit_blocks[i] = unit_blocks[i] ? 1 : 0;
    }
    out->valid = 1;
    return contracts::ok();
}

QolResult read_state(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    const int value = world_state();
    if (value < 0) return not_ready();
    *out = value;
    return contracts::ok();
}

QolResult read_game_state_gate(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    const int value = world_game_state_gate();
    if (value < 0) return not_ready();
    *out = value == 0 ? 1 : 0;
    return contracts::ok();
}

QolResult read_map_record_count(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    const int value = world_map_record_count();
    if (value <= 0) return not_ready();
    *out = value;
    return contracts::ok();
}

QolResult read_current_map_id(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    if (!world_ready()) return not_ready();
    *out = world_current_map_id();
    return contracts::ok();
}

QolResult read_map_name(int32_t map_id, const char** out) {
    if (map_id < 0 || out == nullptr) {
        return error_result(kQolErrInvalidArgument, "invalid argument");
    }
    *out = world_map_name(map_id);
    return *out == nullptr ? not_ready() : contracts::ok();
}

QolResult read_active_player_direction(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    const int value = world_active_player_direction();
    if (value < 0) return not_ready();
    *out = value;
    return contracts::ok();
}

QolResult read_tutorial_state(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    *out = tutorial_state();
    return contracts::ok();
}

QolResult read_in_world(int32_t* out) {
    if (out == nullptr) return error_result(kQolErrInvalidArgument, "invalid argument");
    *out = game_in_world() ? 1 : 0;
    return contracts::ok();
}

QolResult read_units_json(char* out, uint32_t capacity, uint32_t* out_size) {
    return read_json(&qol::game::build_units_json, out, capacity, out_size);
}

QolResult read_enemies_json(char* out, uint32_t capacity, uint32_t* out_size) {
    return read_json(&qol::game::build_enemies_json, out, capacity, out_size);
}

QolResult read_interactives_json(char* out, uint32_t capacity, uint32_t* out_size) {
    return read_json(&qol::game::build_interactives_json, out, capacity, out_size);
}

QolResult read_drops_json(char* out, uint32_t capacity, uint32_t* out_size) {
    return read_json(&qol::game::build_drops_json, out, capacity, out_size);
}

const contracts::QolWorldPort kWorldPort{
    contracts::kQolPortWorldVersion,
    {&read_state, &read_game_state_gate, &read_map_record_count, &read_current_map_id,
     &read_map_name, &read_active_player_direction, &read_tutorial_state,
     &read_exits_json, &read_units_json, &read_enemies_json, &read_interactives_json,
     &read_drops_json, &read_navigation, &read_in_world},
};

}  // namespace

const contracts::QolWorldPort& world_port() { return kWorldPort; }

}  // namespace qol::game
