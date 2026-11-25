package com.inotia4.qol.dynamic

import org.json.JSONArray
import org.json.JSONObject
import java.util.Base64

/**
 * 地图瓦片矩阵与出口数据解析器（运行时动态静态数据）。
 *
 * 移植自 scripts/data/export_map_tiles.py（离线导出脚本），供运行时从 LZMA 解码后的
 * map 文件字节生成与 `static-data/maps/tiles.json`、`maps/exits.json` 完全一致的 JSON。
 *
 * 算法依据（见 Python 脚本 docstring 及 docs 反汇编记录）：
 * - MAP_LoadBase (0x112060)：11-bit tile ID = (byte1 & 0x7) << 8 | byte2；
 *   matrix 字节 = (byte1 >> 4) | (0x40 if blocking) | (0x80 if exit)；
 *   矩阵固定 64x64（MAP_IsBlocking 使用 y*64+x）。
 * - MAP_Load (0x1149d4) + MAP_LoadLayer (0x11467c)：文件结构见 [parseMapTiles]
 *   （2026-08-12 真机 frida 验证 m31 100% 一致）。
 * - 阻挡 tile ID 列表取自 0x11210c-0x11225c 的 cmp 指令。
 * - exit 条目 6 字节（2026-08-16 逆向验证，data-sources.md §3.2）：
 *   [x, y, targetX, targetY, u16_lo, targetMapId]，targetMapId = u16 高字节（MAPINFOBASE 索引）。
 *
 * 输出 schema（与 Python 输出一致）：
 * - tiles.json: {"m0":{"mapId":0,"width":..,"height":..,"blockingCount":..,"tiles":"<base64 of 4096 bytes>"}, ...}
 * - exits.json: {"m20":{"mapId":20,"width":..,"height":..,"exits":[{"x":..,"y":..,"targetMapId":..,"targetX":..,"targetY":..}, ...]}, ...}
 *
 * 与 Python 脚本的已知差异：
 * - Python 按文件名字符串序（sorted）遍历并写 dict；本实现按 mapId 数值序遍历以保确定性。
 *   org.json 的 JSONObject 本身不保序，JSON 对象语义无序，schema 与内容不受影响。
 * - Python 过滤 `m*.dat.bin` 且 stem 数字校验（isdigit）；本实现按接口约定只接受
 *   `m<数字>.dat` 文件名（[MAP_FILE] 全匹配），不匹配的条目忽略。
 *
 * 运行时主线程分帧解析可改用 [appendOne]：逐图解析并追加到调用方持有的 JSON 对象，
 * 不需要一次性构建全部地图。
 */
object MapParser {
    private const val MATRIX = 64

    /** 仅接受 `m<数字>.dat`，捕获 mapId。 */
    private val MAP_FILE = Regex("""^m(\d+)\.dat$""")

    // 0x11210c-0x11225c cmp 指令提取的阻挡 tile ID（精确匹配）
    private val BLOCKING_TILES_EXACT = intArrayOf(
        0xa1, 0xa8, 0xaf, 0xb2, 0x259, 0x264, 0x267, 0x273, 0x276, 0x6f6, 0x758,
    )

    // 阻挡 tile ID 闭区间，成对存放 (lo, hi)
    private val BLOCKING_TILES_RANGES = intArrayOf(
        0x8d, 0x8f, 0x95, 0x95, 0x99, 0x9e, 0xaa, 0xad,
        0xb5, 0xb6, 0xb8, 0xbb, 0x23d, 0x23d, 0x24a, 0x24b,
    )

    private class Exit(
        val x: Int,
        val y: Int,
        val targetMapId: Int,
        val targetX: Int,
        val targetY: Int,
    )

    private class ParsedMap(
        val width: Int,
        val height: Int,
        val matrix: ByteArray,
        val blockingCount: Int,
        val exits: List<Exit>,
    )

    /**
     * files: 文件名（如 "m0.dat"）→ 解码后的字节。返回 path→JSON 字符串，
     * key 固定为 "maps/tiles.json" 与 "maps/exits.json"。
     *
     * 跳过逻辑与 Python 一致：len<5 的坏文件仍写入 tiles.json（width/height/blockingCount
     * 为 0、tiles 为全零矩阵），只是没有 exits，因而不出现在 exits.json；
     * exits 为空的地图同样只写 tiles.json。
     */
    fun build(files: Map<String, ByteArray>): Map<String, String> {
        val tiles = JSONObject()
        val exits = JSONObject()

        val entries = files.mapNotNull { (name, data) ->
            MAP_FILE.matchEntire(name)?.let { Triple(it.groupValues[1].toInt(), name, data) }
        }.sortedBy { it.first }

        for ((_, name, data) in entries) {
            appendOne(name, data, tiles, exits)
        }

        return linkedMapOf(
            "maps/tiles.json" to tiles.toString(),
            "maps/exits.json" to exits.toString(),
        )
    }

    /**
     * 解析一个地图，追加到调用方持有的 JSON 对象。
     * @return true 表示文件名合法且已处理；false 表示文件名不符合 m<数字>.dat。
     */
    fun appendOne(
        name: String,
        data: ByteArray,
        tiles: JSONObject,
        exits: JSONObject,
    ): Boolean {
        val mapId = MAP_FILE.matchEntire(name)?.groupValues?.get(1)?.toInt() ?: return false
        val parsed = parseMapTiles(data)

        val tileEntry = JSONObject()
            .put("mapId", mapId)
            .put("width", parsed.width)
            .put("height", parsed.height)
            .put("blockingCount", parsed.blockingCount)
            .put("tiles", Base64.getEncoder().encodeToString(parsed.matrix))
        tiles.put("m$mapId", tileEntry)

        if (parsed.exits.isNotEmpty()) {
            val exitArray = JSONArray()
            for (exit in parsed.exits) {
                exitArray.put(
                    JSONObject()
                        .put("x", exit.x)
                        .put("y", exit.y)
                        .put("targetMapId", exit.targetMapId)
                        .put("targetX", exit.targetX)
                        .put("targetY", exit.targetY),
                )
            }
            val exitEntry = JSONObject()
                .put("mapId", mapId)
                .put("width", parsed.width)
                .put("height", parsed.height)
                .put("exits", exitArray)
            exits.put("m$mapId", exitEntry)
        }

        return true
    }

    /**
     * 移植 Python `parse_map_tiles`：解析单个 map 文件。
     *
     * 文件结构：
     * - byte 0-1: skip；byte 2: width；byte 3: height
     * - base layer: width*height*2 bytes（每 cell 2 字节，11-bit tile ID）
     * - MAP_LoadLayer: 5 个 u16 layer configs + 1 个 u8 section count + sections
     *   （每 section: 1 个 u8 hdr + 1 个 u16 count + count*4 bytes features）
     * - exit count: 1 个 u8；exits: 6 bytes each，matrix[y*64+x] |= 0x80 (bit7=exit)
     */
    private fun parseMapTiles(data: ByteArray): ParsedMap {
        if (data.size < 5) {
            return ParsedMap(0, 0, ByteArray(MATRIX * MATRIX), 0, emptyList())
        }

        val width = data[2].toInt() and 0xFF
        val height = data[3].toInt() and 0xFF
        var pos = 4

        val matrix = ByteArray(MATRIX * MATRIX)
        var blockingCount = 0

        // Python: for y in range(min(height, 64)) / range(min(width, 64))
        for (y in 0 until minOf(height, MATRIX)) {
            for (x in 0 until minOf(width, MATRIX)) {
                if (pos + 2 > data.size) {
                    // Python 同款提前返回：矩阵保留已填充部分，exits 视为空
                    return ParsedMap(width, height, matrix, blockingCount, emptyList())
                }
                val byte1 = data[pos].toInt() and 0xFF
                val byte2 = data[pos + 1].toInt() and 0xFF
                pos += 2

                val tileId = ((byte1 and 0x7) shl 8) or byte2
                matrix[y * MATRIX + x] = if (isBlockingTile(tileId)) {
                    blockingCount++
                    ((byte1 shr 4) or 0x40).toByte()
                } else {
                    (byte1 shr 4).toByte()
                }
            }
        }

        // 跳过 64 行之外剩余的 base layer 数据；width/height <= 255，2*w*(h-64) 无溢出
        pos += 2 * width * (height - minOf(height, MATRIX))

        pos += 10 // 5 个 u16 layer configs
        pos += 1
        if (pos < data.size) {
            val sectionCount = data[pos - 1].toInt() and 0xFF
            for (s in 0 until sectionCount) {
                if (pos + 3 > data.size) break
                pos += 1
                val cnt = (data[pos].toInt() and 0xFF) or ((data[pos + 1].toInt() and 0xFF) shl 8)
                pos += 2 + cnt * 4 // cnt <= 0xFFFF，cnt*4 无溢出
            }
        }

        val exits = ArrayList<Exit>()
        if (pos < data.size) {
            val exitCount = data[pos].toInt() and 0xFF
            pos += 1
            for (e in 0 until exitCount) {
                if (pos + 6 > data.size) break
                val x = data[pos].toInt() and 0xFF
                val y = data[pos + 1].toInt() and 0xFF
                val targetX = data[pos + 2].toInt() and 0xFF
                val targetY = data[pos + 3].toInt() and 0xFF
                // u16 高字节 = 目标地图 ID（MAPINFOBASE 索引），低字节被忽略
                val targetMapId = data[pos + 5].toInt() and 0xFF
                pos += 6
                if (y < MATRIX && x < MATRIX) {
                    matrix[y * MATRIX + x] = (matrix[y * MATRIX + x].toInt() or 0x80).toByte()
                }
                exits.add(Exit(x, y, targetMapId, targetX, targetY))
            }
        }

        return ParsedMap(width, height, matrix, blockingCount, exits)
    }

    private fun isBlockingTile(tileId: Int): Boolean {
        if (BLOCKING_TILES_EXACT.contains(tileId)) return true
        var i = 0
        while (i < BLOCKING_TILES_RANGES.size) {
            if (tileId >= BLOCKING_TILES_RANGES[i] && tileId <= BLOCKING_TILES_RANGES[i + 1]) return true
            i += 2
        }
        return false
    }
}
