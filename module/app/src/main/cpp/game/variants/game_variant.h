// game_variant.h —— libgame.so 校验值 → 游戏变体/能力 的运行时查表接口。
//
// 依赖方向：core 层，仅依赖 STL + infra/log/qol_log.h；不得依赖 game/access/game_access.h / g_base 等上层。
// 数据来源：game/variants/game_variant_table.inc（由 scripts/maintenance/build_game_variant_table.py 离线生成）。
#pragma once

#include <cstdint>

#include "contracts/sell_price.h"

namespace qol {

enum class GameSeries : uint8_t {
    kUnknown = 0,
    kOriginal,
    kOverhaul,
    kMonster,
    kC18,
    kFantasy,
    kRampage,
    kC18Q,
};

enum : uint32_t {
    kCapHiddenSegment   = 1u << 0,  // 存在隐藏可执行 PT_LOAD 段（monster/幻想等改版注入段）
    kCapWarehouse       = 1u << 1,  // 隐藏段内含 ASCII WH4JRN01（wh4 仓库容器）
    kCapWarehouseInline = 1u << 2,  // block3 内嵌 WH96v002 仓库段（语义位，未验证为 0）
    kCapC18NativeBagLayoutCandidate = 1u << 3,  // C18 背包布局候选；最终准入仍需 2×5 拓扑校验
};

struct GameVariant {
    GameSeries series = GameSeries::kUnknown;
    const char* version_label = "";   // 表内静态字符串
    uint32_t capabilities = 0;
    uint8_t  md5[16] = {0};
    bool     known = false;           // 是否命中表
};

// 幂等；首次调用解析 /proc/self/maps 定位 libgame.so、算 md5 并查表，结果缓存。
bool game_variant_init();
// 未初始化时返回 {kUnknown, ...}。
const GameVariant& game_variant();
// C18L v507+ 的 MakeJewel 用表驱动宝石数值（0x14ee68）；旧 C18 仍走 CAL 公式。
bool c18_gem_table_supported(const GameVariant& variant);
bool c18_gem_table_available();
// monster v20+ 的宝石拆卸器（永久）固定占用 ITEMDATABASE 下标 1018（0x3fa）；
// 同下标的 c18「随机饰品」与 overhaul 越界项不得按拆卸器处理。
// 狂暴复用原版「净化之宝石」（ITEMDATABASE 下标 944，0x3b0）执行拆卸：
// 解包数据 ITEMSYSTEM_IsRestoreChaos 对该下标返回真，UIEquip 的
// IsApplyStuff/ApplyStuff 由该判定进入拆卸分支。
inline bool is_gem_remover_category(GameSeries series, int category) {
    if (series == GameSeries::kMonster) return category == 1018;
    if (series == GameSeries::kRampage) return category == 944;
    return false;
}

// "unknown" / "original" / "overhaul" / "monster" / "c18" / "fantasy" / "rampage" / "c18q"
const char* game_series_name(GameSeries s);
bool sell_multiplier(GameSeries series, uint32_t sale_path, uint32_t* num, uint32_t* den);

namespace game_variant_detail {
// md5[16] 是否等于 32 位小写十六进制串。
bool md5_hex_equals(const uint8_t md5[16], const char* hex32);
// 命中返回表内条目指针，未命中返回 nullptr。
const GameVariant* lookup(const uint8_t md5[16]);
// 基础回退分类：libgame 可执行映射里命中 WH4JRN01 → kMonster；否则命中 C18Q 的
// i4lua_init 隐藏段标记 → kC18Q；否则 kUnknown。C18 签名另行判定。
GameSeries classify_fallback(bool has_wh4_marker, bool has_c18q_marker);
}  // namespace game_variant_detail

}  // namespace qol
