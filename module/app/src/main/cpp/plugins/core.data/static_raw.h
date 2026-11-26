#pragma once

#include <cstdint>
#include <string>

#include "contracts/static_data.h"

// 静态数据 raw 宿主读取器（docs/refactor/static-data-raw.md §存储布局）。
// root 布局：
//   <root>/tables/MAPINFOBASE.bin  u32 LE record_count + u16 LE record_size + body
//   <root>/text/zh-Hans.bin        u32 LE count + count*3 字节偏移(u24 LE) + UTF-8 字符串区
//   <root>/maps/m<id>.qmap         "QMAP1", u8 w, u8 h, u16 LE blocking, 4096 matrix,
//                                  u16 LE exit_count, exit_count*5 {x,y,tx,ty,tid}
// 读取不做异常路径；文件缺失、magic 不符或边界越界一律返回 false，输出保持不变。
namespace qol::features::core_data::static_raw {

// 切换 root 并清空全部缓存；空串视为未就绪。可在任意线程调用。
void set_root(std::string path);

// root 已设置且 MAPINFOBASE/zh-Hans 两个 blob 可加载并解析。地图文件按 id 懒加载，
// 不参与 ready 判定。
bool ready();

bool map_info(int32_t id, int32_t* w, int32_t* h);
bool map_tiles(int32_t id, uint8_t* out, uint32_t capacity, uint32_t* size);
// 契约固定 4096 字节；容量不足/空 out（size 探测）由 plugin 层归类 Blocked 并写回
// 所需 size，调用方扩容后可重试。
// 找到地图时总是写 *count = 实际出口数（含容量不足返回 false 的情况）；
// 未找到时不写 *count，调用方据此区分「未找到」与「命中但容量不足」。
bool map_exits(int32_t id, contracts::QolStaticMapExit* out, uint32_t capacity,
               uint32_t* count);
bool map_name(int32_t id, std::string* out);

}  // namespace qol::features::core_data::static_raw
