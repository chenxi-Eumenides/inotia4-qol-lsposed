package com.inotia4.qol.dynamic

import java.util.Base64

/**
 * 地图瓦片矩阵与出口数据解析器（运行时动态静态数据）。
 *
 * 移植自 scripts/data/export_map_tiles.py（离线导出脚本），供运行时从 LZMA 解码后的
 * map 文件字节生成与旧 `static-data/maps/tiles.json`、`maps/exits.json` 相同 schema 的
 * HTTP/内存投影（单图 tiles/exits 端点直读），不落全局文件。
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
 * - Python 按文件名字符串序（sorted）遍历并写 dict；运行时由调用方按 mapId 数值序
 *   逐图解析（RawStaticData/RawMapJson）。JSON 对象语义无序，schema 与内容不受影响。
 * - Python 过滤 `m*.dat.bin` 且 stem 数字校验（isdigit）；运行时按
 *   `m<数字>.dat.jpg` 资产名提取 mapId，不匹配的条目不进入列表。
 *
 * 运行时投影只消费 [parseMapData]/[decodeQmap]/[encodeQmap]；[appendParsed] 是
 * 旧 maps 批投影的流式追加入口，该路径已随 Phase 2B 删除，当前无调用方。
 */
object MapParser {
    private const val MATRIX = 64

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

    /** 单图解析结果（raw QMAP1 编解码与 JSON 投影共用的中间表示）。 */
    class ParsedMapData(
        val width: Int,
        val height: Int,
        val matrix: ByteArray,
        val blockingCount: Int,
        val exits: List<ExitData>,
    )

    class ExitData(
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

    private fun Exit.toData() = ExitData(x, y, targetMapId, targetX, targetY)

    /**
     * 解析单个 map 文件字节（算法与 [parseMapTiles] 同源），供 QMAP1 编码使用。
     */
    fun parseMapData(data: ByteArray): ParsedMapData {
        val parsed = parseMapTiles(data)
        return ParsedMapData(parsed.width, parsed.height, parsed.matrix, parsed.blockingCount, parsed.exits.map { it.toData() })
    }

    /**
     * 把解析结果追加到调用方持有的 tiles/exits 流式 JSON（StringBuilder），输出的
     * 条目 schema 与旧 JSONObject 版一致：tiles 为对象成员 `m<id>":{...}`（逗号由
     * 本方法按流内已有内容管理），exits 仅在存在出口时追加。
     */
    fun appendParsed(mapId: Int, parsed: ParsedMapData, tiles: StringBuilder, exits: StringBuilder) {
        if (tiles.isNotEmpty()) tiles.append(',')
        tiles.append('"').append('m').append(mapId).append('"').append(':').append('{')
            .append("\"mapId\":").append(mapId)
            .append(",\"width\":").append(parsed.width)
            .append(",\"height\":").append(parsed.height)
            .append(",\"blockingCount\":").append(parsed.blockingCount)
            .append(",\"tiles\":\"")
            .append(Base64.getEncoder().encodeToString(parsed.matrix))
            .append("\"}")
        if (parsed.exits.isEmpty()) return
        if (exits.isNotEmpty()) exits.append(',')
        exits.append('"').append('m').append(mapId).append('"').append(':').append('{')
            .append("\"mapId\":").append(mapId)
            .append(",\"width\":").append(parsed.width)
            .append(",\"height\":").append(parsed.height)
            .append(",\"exits\":[")
        for ((index, exit) in parsed.exits.withIndex()) {
            if (index > 0) exits.append(',')
            exits.append('{')
                .append("\"x\":").append(exit.x)
                .append(",\"y\":").append(exit.y)
                .append(",\"targetMapId\":").append(exit.targetMapId)
                .append(",\"targetX\":").append(exit.targetX)
                .append(",\"targetY\":").append(exit.targetY)
                .append('}')
        }
        exits.append("]}")
    }

    /**
     * 编码 raw 单图 blob（QMAP1）：
     * magic(5) + width(1) + height(1) + blocking_count(u16 LE) + matrix[4096] +
     * exit_count(u16 LE) + exits*(x,y,targetX,targetY,targetMapId 各 1 字节)。
     * 与 scripts/data/build_raw_base.py 的 QMAP1 编码逐字节一致。
     */
    fun encodeQmap(parsed: ParsedMapData): ByteArray {
        require(parsed.matrix.size == 64 * 64) { "matrix must be 4096 bytes" }
        val out = ByteArray(11 + parsed.matrix.size + parsed.exits.size * 5)
        out[0] = 'Q'.code.toByte(); out[1] = 'M'.code.toByte()
        out[2] = 'A'.code.toByte(); out[3] = 'P'.code.toByte()
        out[4] = '1'.code.toByte()
        out[5] = parsed.width.toByte()
        out[6] = parsed.height.toByte()
        out[7] = (parsed.blockingCount and 0xFF).toByte()
        out[8] = ((parsed.blockingCount shr 8) and 0xFF).toByte()
        parsed.matrix.copyInto(out, 9)
        val exitPos = 9 + parsed.matrix.size
        out[exitPos] = (parsed.exits.size and 0xFF).toByte()
        out[exitPos + 1] = ((parsed.exits.size shr 8) and 0xFF).toByte()
        var pos = exitPos + 2
        for (exit in parsed.exits) {
            out[pos] = exit.x.toByte()
            out[pos + 1] = exit.y.toByte()
            out[pos + 2] = exit.targetX.toByte()
            out[pos + 3] = exit.targetY.toByte()
            out[pos + 4] = exit.targetMapId.toByte()
            pos += 5
        }
        return out
    }

    /**
     * 解码 raw 单图 blob（[encodeQmap] 的逆运算）；格式不符时返回 null。
     */
    fun decodeQmap(blob: ByteArray): ParsedMapData? {
        if (blob.size < 11 + 64 * 64) return null
        if (blob[0] != 'Q'.code.toByte() || blob[1] != 'M'.code.toByte() ||
            blob[2] != 'A'.code.toByte() || blob[3] != 'P'.code.toByte() ||
            blob[4] != '1'.code.toByte()
        ) {
            return null
        }
        val width = blob[5].toInt() and 0xFF
        val height = blob[6].toInt() and 0xFF
        val blockingCount = (blob[7].toInt() and 0xFF) or ((blob[8].toInt() and 0xFF) shl 8)
        val matrix = blob.copyOfRange(9, 9 + 64 * 64)
        val exitPos = 9 + 64 * 64
        val exitCount = (blob[exitPos].toInt() and 0xFF) or ((blob[exitPos + 1].toInt() and 0xFF) shl 8)
        if (blob.size < exitPos + 2 + exitCount * 5) return null
        val exits = ArrayList<ExitData>(exitCount)
        var pos = exitPos + 2
        for (e in 0 until exitCount) {
            exits.add(
                ExitData(
                    blob[pos].toInt() and 0xFF,
                    blob[pos + 1].toInt() and 0xFF,
                    blob[pos + 4].toInt() and 0xFF,
                    blob[pos + 2].toInt() and 0xFF,
                    blob[pos + 3].toInt() and 0xFF,
                ),
            )
            pos += 5
        }
        return ParsedMapData(width, height, matrix, blockingCount, exits)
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
