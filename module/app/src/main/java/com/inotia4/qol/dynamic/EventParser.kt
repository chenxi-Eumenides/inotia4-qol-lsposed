package com.inotia4.qol.dynamic

import android.os.SystemClock
import org.json.JSONArray
import org.json.JSONObject

/**
 * 事件数据集导出器：在 Android 运行时生成与 `reverse/events.json` 相同 schema 的数据集。
 *
 * 来源与算法依据：
 * - 控制流自 `scripts/data/vendor/export_reverse_datasets.py` 移植：
 *   `build_event_exports`、`build_event_command_flags`、`decode_condition_record`、
 *   `event_preview_text`，以及 `main()` 中 events.json 的完整 payload 组装。
 * - 常量与文本关系构建复用 `scripts/data/vendor/consolidate_texts.py`：
 *   `EVENT_OPCODE_KINDS`、`EVENT_CONDITION_TYPE_CATALOG`、`build_choice_relations`、
 *   `build_npc_name_map`、`build_monster_name_map`、`resolve_event_speaker`、
 *   `strip_text_markup`。
 * - 字节原语与表解析对应 `scripts/data/vendor/inotia_resources.py`：
 *   `parse_excel_tables`、`parse_table_records`、`get_game_table`、`get_record_slice`、
 *   `iter_record_slices`、`read_u8/read_u16/read_u32`、`get_text`。
 * - 表索引取自 EXCELDATA_Create（libgame.so）的表序映射（NPCINFOBASE=51、
 *   MONDATABASE=47、EVTINFOBASE=59、EVTCONDBASE=60、EVTCMDBASE=61、CHOICEBASE=63）。
 * - 字段布局取自 EVTSYSTEM_LoadEvent / EVTSYSTEM_CheckCondition / EVTSYSTEM_Process
 *   的逆向结论：EVTINFOBASE 记录 8 字节（condition_start u16 / condition_count u8 /
 *   data_start u16 / command_count u16 / flags u8）；EVTCONDBASE 记录 7 字节
 *   （cond_type u8 / raw_u16 u16 / raw_u32 u32）；eventdata.dat 命令记录 10 字节
 *   （opcode u8 / arg0 u8 / arg1 u16 / param u32 / text_id u16）；EVTCMDBASE 每命令
 *   1 字节 flag。
 *
 * 与 Python 导出的差异：
 * - 输出为紧凑 JSON（Python 侧 `json.dumps(..., indent=2)` 带缩进）；schema 与键序
 *   （含计数键的排序规则）保持一致。
 * - 只生成 events.json 对应 payload；`event_conditions.json`、`event_command_flags.json`
 *   等旁路导出不在本接口范围内（EVTCMDBASE flag 仍作为 cmd_flags 查找表在内部构建）。
 * - `strip_text_markup` 的行切分用 Kotlin 行切分（\n、\r\n、\r）；Python `splitlines()`
 *   额外切分的控制字符（\v、\f、\u2028 等）不出现在游戏文本中，结果一致。
 * - CHOICEBASE 选项槽读取按 `offset + 2 <= record.size` 截断；Python 侧 record_size 为
 *   奇数时 `struct.unpack_from` 会抛错，此处按越界跳过处理（正常数据 record_size 为偶数）。
 *
 * 失败语义：容器损坏、必需表为空或畸形、eventdata 记录大小不是 10 时抛
 * [IllegalArgumentException]；条件/命令记录越界按 Python 的 break 跳过，缺失文本
 * 返回空字符串，不抛索引异常。
 */
object EventParser {

    private const val LANGUAGE = "zh-Hans"
    private const val MEMORYTEXT_STEM = "memorytext_zhhans"

    // game.dat 容器内的事件相关表索引（EXCELDATA_Create 表序）。
    private const val TABLE_INDEX_MONDATABASE = 47
    private const val TABLE_INDEX_NPCINFOBASE = 51
    private const val TABLE_INDEX_EVTINFOBASE = 59
    private const val TABLE_INDEX_EVTCONDBASE = 60
    private const val TABLE_INDEX_EVTCMDBASE = 61
    private const val TABLE_INDEX_CHOICEBASE = 63

    private const val EVENTDATA_RECORD_SIZE = 10

    /** EVTSYSTEM_Process 78-case 分支中已验证文本类 opcode。 */
    private val EVENT_OPCODE_KINDS: Map<Int, String> = mapOf(
        2 to "dialogue",
        45 to "narration",
        52 to "choice",
        76 to "overlay_text",
    )

    private val EVENT_SPEAKER_TYPE_LABELS: Map<Int, String> = mapOf(
        0 to "player",
        1 to "runtime_actor",
        2 to "npc",
    )

    private data class ConditionTypeSpec(
        val typeName: String,
        val confidence: String,
        val sourceFunction: String,
        val notes: String,
    )

    private val CONDITION_TYPE_CATALOG: Map<Int, ConditionTypeSpec> = mapOf(
        0 to ConditionTypeSpec(
            typeName = "map_region",
            confidence = "high",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Checks map id and player tile bounds packed into raw_u32.",
        ),
        1 to ConditionTypeSpec(
            typeName = "event_state",
            confidence = "high",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Checks a target event's completion bit against the expected state in raw_u16.",
        ),
        2 to ConditionTypeSpec(
            typeName = "quest_state_bits",
            confidence = "high",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Checks QUESTSYSTEM state byte against the allowed bitset in raw_u16.",
        ),
        3 to ConditionTypeSpec(
            typeName = "near_npc",
            confidence = "high",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Requires caller kind 2 and the current near-NPC id to match raw_u32.",
        ),
        4 to ConditionTypeSpec(
            typeName = "interaction_object",
            confidence = "high",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Requires caller kind 7 plus matching object type/id from EVTSYSTEM_nObjectType/nObjectID.",
        ),
        6 to ConditionTypeSpec(
            typeName = "event_object",
            confidence = "high",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Requires caller kind 5 plus matching EVTSYSTEM_pObject type/id.",
        ),
        7 to ConditionTypeSpec(
            typeName = "chain",
            confidence = "low",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Only observed to pass when caller kind == 6; likely a chained condition marker.",
        ),
        8 to ConditionTypeSpec(
            typeName = "choice_result",
            confidence = "high",
            sourceFunction = "EVTSYSTEM_CheckCondition",
            notes = "Checks UICHOICE focus index and choice id after a branch choice.",
        ),
    )

    private class ParsedTable(val recordCount: Int, val recordSize: Int, val body: ByteArray)

    /**
     * 生成 reverse/events.json 的完整 payload 字符串。
     *
     * @param gameDat LZMA 解码后的 game.dat 容器字节（excel 表容器）。
     * @param eventData LZMA 解码后的 eventdata 资源字节。
     * @param textRecords memorytext_zhhans 解码出的文本记录数组（下标即 text_id）。
     * @return 与 `reverse/events.json` 同 schema 的 JSON 字符串（紧凑格式）。
     * @throws IllegalArgumentException 容器损坏、必需表为空或 eventdata 记录大小不是 10。
     */
    @JvmStatic
    fun build(gameDat: ByteArray, eventData: ByteArray, textRecords: List<String>): String {
        val tables = parseExcelTables(gameDat)

        // 对应 build_event_command_flags + command_flag_lookup；bits/verified_bits 等
        // 附加字段只进入 event_command_flags.json，不参与 events.json payload。
        val flagMap = buildEventCommandFlagMap(tables)

        val evtInfo = getGameTable(tables, TABLE_INDEX_EVTINFOBASE, "EVTINFOBASE")
        val evtCond = getGameTable(tables, TABLE_INDEX_EVTCONDBASE, "EVTCONDBASE")
        val choiceLookup = buildChoiceLookup(tables, textRecords)
        val npcNameMap = buildNpcNameMap(tables, textRecords)
        val monsterNameMap = buildMonsterNameMap(tables, textRecords)

        if (eventData.size < 6) {
            throw IllegalArgumentException("eventdata blob is too small")
        }
        // Python 侧 data_count 为任意精度整数，仅用于 min/max 截断；此处饱和到
        // Int.MAX_VALUE 以保持相同截断语义，避免畸形数据导致溢出。
        val dataCount = readU32(eventData, 0).coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
        val dataSize = readU16(eventData, 4)
        // Python 侧为 event_blob[6:]：不按 record_count*record_size 截断，尾部残缺记录
        // 依赖 get_record_slice 的越界检查按 break 跳过。
        val dataBody = eventData.copyOfRange(6, eventData.size)
        if (dataSize != EVENTDATA_RECORD_SIZE) {
            throw IllegalArgumentException("unexpected eventdata record size: $dataSize")
        }

        val opcodeCounts = HashMap<Int, Int>()
        val verifiedKindCounts = HashMap<String, Int>()
        val events = JSONArray()
        var eventsWithCommands = 0

        for ((eventIndex, eventRecord) in iterRecordSlices(evtInfo.recordCount, evtInfo.recordSize, evtInfo.body)) {
            val conditionStart = readU16(eventRecord, 0)
            val conditionCountValue = readU8(eventRecord, 2)
            val dataStart = readU16(eventRecord, 3)
            val commandCount = readU16(eventRecord, 5)
            val flags = readU8(eventRecord, 7)

            val conditions = JSONArray()
            val actualConditionCount =
                minOf(conditionCountValue, maxOf(0, evtCond.recordCount - conditionStart))
            for (localIndex in 0 until actualConditionCount) {
                val conditionId = conditionStart + localIndex
                val record = getRecordSlice(evtCond.body, evtCond.recordSize, conditionId) ?: break
                val condition = decodeConditionRecord(conditionId, record)
                condition.put("event_index", eventIndex)
                condition.put("event_local_index", localIndex)
                conditions.put(condition)
            }

            val commands = JSONArray()
            val actualCommandCount = minOf(commandCount, maxOf(0, dataCount - dataStart))
            for (sequence in 0 until actualCommandCount) {
                val commandIndex = dataStart + sequence
                val record = getRecordSlice(dataBody, dataSize, commandIndex) ?: break
                val opcode = readU8(record, 0)
                val arg0 = readU8(record, 1)
                val arg1 = readU16(record, 2)
                val param = readU32(record, 4)
                val textId = readU16(record, 8)
                val text = getText(textRecords, textId)
                val verifiedKind = EVENT_OPCODE_KINDS[opcode]

                val command = JSONObject()
                command.put("sequence", sequence)
                command.put("command_index", commandIndex)
                command.put("opcode", opcode)
                putNullable(command, "cmd_flags", flagMap[opcode])
                command.put("arg0", arg0)
                command.put("arg1", arg1)
                command.put("param", param)
                command.put("text_id", textId)
                command.put("text", text)
                command.put("plain_text", if (text.isNotEmpty()) stripTextMarkup(text) else "")
                putNullable(command, "verified_kind", verifiedKind)
                if (opcode == 2) {
                    command.put("speaker", resolveEventSpeaker(arg0, arg1, npcNameMap, monsterNameMap))
                }
                if (opcode == 52) {
                    command.put("choice_id", arg0)
                    putNullable(command, "choice", choiceLookup[arg0])
                }
                commands.put(command)

                opcodeCounts.merge(opcode, 1, Int::plus)
                if (verifiedKind != null) {
                    verifiedKindCounts.merge(verifiedKind, 1, Int::plus)
                }
            }

            if (commands.length() > 0) {
                eventsWithCommands++
            }

            events.put(
                JSONObject()
                    .put("event_index", eventIndex)
                    .put("condition_start", conditionStart)
                    .put("condition_count", conditionCountValue)
                    .put("data_start", dataStart)
                    .put("command_count", commandCount)
                    .put("flags", flags)
                    .put("conditions", conditions)
                    .put("commands", commands)
                    .put("preview_text", eventPreviewText(commands)),
            )
        }

        val payload = JSONObject()
        payload.put("description", "Reverse-engineered event metadata, conditions, and command streams")
        payload.put("language", LANGUAGE)
        payload.put(
            "source_files",
            JSONArray()
                .put("game.dat.jpg")
                .put("eventdata.dat.jpg")
                .put("$MEMORYTEXT_STEM.dat.jpg"),
        )
        payload.put("event_table_count", evtInfo.recordCount)
        payload.put("event_record_size", evtInfo.recordSize)
        payload.put("condition_record_count", evtCond.recordCount)
        payload.put("condition_record_size", evtCond.recordSize)
        payload.put("eventdata_record_count", dataCount)
        payload.put("eventdata_record_size", dataSize)
        // dict(sorted(...))：opcode_counts 按数值键升序，verified_kind_counts 按字符串键升序。
        payload.put("opcode_counts", intCountsToJsonObject(opcodeCounts))
        payload.put("verified_kind_counts", stringCountsToJsonObject(verifiedKindCounts))
        payload.put("events_with_commands", eventsWithCommands)
        payload.put("events", events)
        return payload.toString()
    }

    // ---------------------------------------------------------------------------
    // 字节原语（对应 inotia_resources.py）
    // ---------------------------------------------------------------------------

    private fun requireRange(blob: ByteArray, offset: Int, width: Int) {
        if (offset < 0 || width < 0 || offset + width > blob.size) {
            throw IllegalArgumentException(
                "read out of bounds: offset=$offset width=$width size=${blob.size}",
            )
        }
    }

    private fun readU8(blob: ByteArray, offset: Int): Int {
        requireRange(blob, offset, 1)
        return blob[offset].toInt() and 0xFF
    }

    private fun readU16(blob: ByteArray, offset: Int): Int {
        requireRange(blob, offset, 2)
        return (blob[offset].toInt() and 0xFF) or ((blob[offset + 1].toInt() and 0xFF) shl 8)
    }

    private fun readU32(blob: ByteArray, offset: Int): Long {
        requireRange(blob, offset, 4)
        return (blob[offset].toLong() and 0xFF) or
            ((blob[offset + 1].toLong() and 0xFF) shl 8) or
            ((blob[offset + 2].toLong() and 0xFF) shl 16) or
            ((blob[offset + 3].toLong() and 0xFF) shl 24)
    }

    /** excel 头部的 3 字节小端表偏移。 */
    private fun readU24(blob: ByteArray, offset: Int): Int {
        requireRange(blob, offset, 3)
        return (blob[offset].toInt() and 0xFF) or
            ((blob[offset + 1].toInt() and 0xFF) shl 8) or
            ((blob[offset + 2].toInt() and 0xFF) shl 16)
    }

    private fun getText(records: List<String>, textId: Int): String =
        if (textId in records.indices) records[textId] else ""

    /** 对应 get_record_slice：越界返回 null，由调用方按 break 跳过。 */
    private fun getRecordSlice(body: ByteArray, recordSize: Int, index: Int): ByteArray? {
        if (recordSize <= 0) return null
        val start = index * recordSize
        val end = start + recordSize
        if (start < 0 || end > body.size) return null
        return body.copyOfRange(start, end)
    }

    /** 对应 iter_record_slices：actual_rc = min(record_count, len(body) / record_size)。 */
    private fun iterRecordSlices(
        recordCount: Int,
        recordSize: Int,
        body: ByteArray,
    ): List<Pair<Int, ByteArray>> {
        if (recordSize <= 0 || recordCount <= 0) return emptyList()
        val actualCount = minOf(recordCount, body.size / recordSize)
        val result = ArrayList<Pair<Int, ByteArray>>(actualCount)
        for (index in 0 until actualCount) {
            result.add(index to body.copyOfRange(index * recordSize, (index + 1) * recordSize))
        }
        return result
    }

    // ---------------------------------------------------------------------------
    // 容器解析（对应 inotia_resources.py 的 parse_excel_tables / parse_table_records）
    // ---------------------------------------------------------------------------

    private fun parseExcelTables(blob: ByteArray): Array<ByteArray> {
        if (blob.size < 5) {
            throw IllegalArgumentException("excel blob too small")
        }
        val tableCount = readU16(blob, 0)
        val headerSize = 2 + (tableCount + 1) * 3
        if (headerSize > blob.size) {
            throw IllegalArgumentException("excel header extends beyond blob size")
        }
        val offsets = IntArray(tableCount + 1) { index -> readU24(blob, 2 + index * 3) }
        if (offsets[0] != 0) {
            throw IllegalArgumentException("excel table offsets do not start at zero")
        }
        return Array(tableCount) { index ->
            val from = headerSize + offsets[index]
            val to = headerSize + offsets[index + 1]
            // Python 切片语义：索引越过 blob 末尾时静默截断/返回空，不抛异常。
            val safeFrom = from.coerceIn(0, blob.size)
            val safeTo = to.coerceIn(safeFrom, blob.size)
            blob.copyOfRange(safeFrom, safeTo)
        }
    }

    /** 对应 parse_table_records：空表或畸形返回 null。 */
    private fun parseTableRecords(tableBlob: ByteArray): ParsedTable? {
        if (tableBlob.size < 6) return null
        val recordCount = readU32(tableBlob, 0)
        val recordSize = readU16(tableBlob, 4)
        if (recordCount == 0L || recordSize == 0) return null
        // record_count 只参与 min/max 截断（见 iter_record_slices / get_record_slice），
        // 饱和处理与 Python 的任意精度行为在有效数据范围内等价。
        val count = recordCount.coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
        return ParsedTable(count, recordSize, tableBlob.copyOfRange(6, tableBlob.size))
    }

    /** 对应 get_game_table：必需表为空或畸形时抛异常。 */
    private fun getGameTable(tables: Array<ByteArray>, tableIndex: Int, tableName: String): ParsedTable {
        val parsed = parseTableRecords(tables[tableIndex])
        if (parsed == null) {
            throw IllegalArgumentException("$tableName is empty or malformed")
        }
        return parsed
    }

    // ---------------------------------------------------------------------------
    // 文本关系（对应 consolidate_texts.py）
    // ---------------------------------------------------------------------------

    private fun buildNpcNameMap(
        tables: Array<ByteArray>,
        textRecords: List<String>,
    ): Map<Int, JSONObject> {
        val table = getGameTable(tables, TABLE_INDEX_NPCINFOBASE, "NPCINFOBASE")
        val npcMap = HashMap<Int, JSONObject>()
        for ((npcId, record) in iterRecordSlices(table.recordCount, table.recordSize, table.body)) {
            val nameTextId = readU16(record, 0)
            val name = getText(textRecords, nameTextId)
            npcMap[npcId] = JSONObject()
                .put("key", "npc:$npcId")
                .put("type", "npc")
                .put("object_type", 2)
                .put("object_id", npcId)
                .put("label", if (name.isEmpty()) "NPC#$npcId" else name)
                .put("name_text_id", nameTextId)
                .put("resolved", name.isNotEmpty())
                .put("source", "NPCINFOBASE")
        }
        return npcMap
    }

    private fun buildMonsterNameMap(
        tables: Array<ByteArray>,
        textRecords: List<String>,
    ): Map<Int, JSONObject> {
        val table = getGameTable(tables, TABLE_INDEX_MONDATABASE, "MONDATABASE")
        val monsterMap = HashMap<Int, JSONObject>()
        for ((monsterId, record) in iterRecordSlices(table.recordCount, table.recordSize, table.body)) {
            val nameTextId = readU16(record, 0)
            val name = getText(textRecords, nameTextId)
            monsterMap[monsterId] = JSONObject()
                .put("key", "runtime_actor:$monsterId")
                .put("type", "runtime_actor")
                .put("object_type", 1)
                .put("object_id", monsterId)
                .put("label", if (name.isEmpty()) "剧情角色#$monsterId" else name)
                .put("name_text_id", nameTextId)
                .put("resolved", name.isNotEmpty())
                .put("source", "MONDATABASE")
        }
        return monsterMap
    }

    /** 对应 build_choice_relations，返回 choice_id -> choice 条目。 */
    private fun buildChoiceLookup(
        tables: Array<ByteArray>,
        textRecords: List<String>,
    ): Map<Int, JSONObject> {
        val table = getGameTable(tables, TABLE_INDEX_CHOICEBASE, "CHOICEBASE")
        val lookup = HashMap<Int, JSONObject>()
        for ((choiceId, record) in iterRecordSlices(table.recordCount, table.recordSize, table.body)) {
            val promptTextId = readU16(record, 0)
            val prompt = getText(textRecords, promptTextId)
            val options = JSONArray()
            // Python: enumerate(range(2, record_size, 2), start=1)；slot 对每个槽位递增，
            // 文本为空的槽位跳过但仍占一个 slot 编号。
            var slot = 1
            var offset = 2
            while (offset + 2 <= record.size) {
                val optionTextId = readU16(record, offset)
                val optionText = getText(textRecords, optionTextId)
                if (optionText.isNotEmpty()) {
                    options.put(
                        JSONObject()
                            .put("slot", slot)
                            .put("text_id", optionTextId)
                            .put("text", optionText),
                    )
                }
                slot++
                offset += 2
            }
            if (prompt.isEmpty() && options.length() == 0) continue
            lookup[choiceId] = JSONObject()
                .put("choice_id", choiceId)
                .put("prompt_text_id", promptTextId)
                .put("prompt", prompt)
                .put("options", options)
        }
        return lookup
    }

    private fun resolveEventSpeaker(
        objectType: Int,
        objectId: Int,
        npcNameMap: Map<Int, JSONObject>,
        monsterNameMap: Map<Int, JSONObject>,
    ): JSONObject {
        if (objectType == 0 && objectId == 0) {
            return JSONObject()
                .put("key", "player:0")
                .put("type", "player")
                .put("object_type", objectType)
                .put("object_id", objectId)
                .put("label", "主角")
                .put("resolved", true)
                .put("source", "inferred_main_player")
        }

        if (objectType == 2 && npcNameMap.containsKey(objectId)) {
            return npcNameMap.getValue(objectId)
        }

        if (objectType == 1 && monsterNameMap.containsKey(objectId)) {
            return monsterNameMap.getValue(objectId)
        }

        val speakerType = EVENT_SPEAKER_TYPE_LABELS[objectType] ?: "unknown"
        val label = when (speakerType) {
            "runtime_actor" -> "剧情角色#$objectId"
            "player" -> "玩家角色#$objectId"
            else -> "对象[$objectType:$objectId]"
        }

        return JSONObject()
            .put("key", "$speakerType:$objectId")
            .put("type", speakerType)
            .put("object_type", objectType)
            .put("object_id", objectId)
            .put("label", label)
            .put("resolved", false)
            .put("source", "event_object")
    }

    /**
     * 对应 strip_text_markup：&P → 双换行，&N → 换行，剥离 $A..$Z 标记，
     * 逐行去尾随空白后合并并 trim。
     */
    private fun stripTextMarkup(text: String): String {
        var out = text.replace("&P", "\n\n").replace("&N", "\n")
        for (code in 'A'..'Z') {
            out = out.replace("\$" + code, "")
        }
        return out.lineSequence()
            .map { it.trimEnd() }
            .joinToString("\n")
            .trim()
    }

    // ---------------------------------------------------------------------------
    // 事件导出（对应 export_reverse_datasets.py）
    // ---------------------------------------------------------------------------

    /** EVTCMDBASE opcode -> flag 字节查找表（build_event_command_flags 的内部部分）。 */
    private fun buildEventCommandFlagMap(tables: Array<ByteArray>): Map<Int, Int> {
        val table = getGameTable(tables, TABLE_INDEX_EVTCMDBASE, "EVTCMDBASE")
        val flagMap = HashMap<Int, Int>()
        for ((opcode, record) in iterRecordSlices(table.recordCount, table.recordSize, table.body)) {
            flagMap[opcode] = readU8(record, 0)
        }
        return flagMap
    }

    /** 对应 decode_condition_record。 */
    private fun decodeConditionRecord(conditionId: Int, record: ByteArray): JSONObject {
        val condType = readU8(record, 0)
        val rawU16 = readU16(record, 1)
        val rawU32 = readU32(record, 3)
        val catalog = CONDITION_TYPE_CATALOG[condType]

        val entry = JSONObject()
        entry.put("condition_id", conditionId)
        entry.put("cond_type", condType)
        entry.put("raw_u16", rawU16)
        entry.put("raw_u32", rawU32)
        val rawBytes = JSONArray()
        for (byte in record) {
            rawBytes.put(byte.toInt() and 0xFF)
        }
        entry.put("raw_bytes", rawBytes)
        putNullable(entry, "verified_by", catalog?.sourceFunction)
        if (catalog != null) {
            entry.put("type_name", catalog.typeName)
            entry.put("confidence", catalog.confidence)
            entry.put("notes", catalog.notes)
        }

        // Python 侧仅在可解码类型上写入 decoded 键；未知类型（如 5）无该键。
        val decoded = JSONObject()
        when (condType) {
            0 -> {
                decoded.put("map_id", rawU16)
                decoded.put("min_x", (rawU32 shr 24) and 0xFFL)
                decoded.put("min_y", (rawU32 shr 16) and 0xFFL)
                decoded.put("max_x", (rawU32 shr 8) and 0xFFL)
                decoded.put("max_y", rawU32 and 0xFFL)
            }
            1 -> {
                decoded.put("expected_state", rawU16)
                decoded.put("event_id", rawU32)
            }
            2 -> {
                decoded.put("allowed_state_bits", rawU16)
                decoded.put("quest_id", rawU32)
            }
            3 -> {
                decoded.put("required_caller_kind", 2)
                decoded.put("object_type", rawU16)
                decoded.put("npc_id", rawU32)
            }
            4 -> {
                decoded.put("required_caller_kind", 7)
                decoded.put("object_type", rawU16)
                decoded.put("object_id", rawU32)
            }
            6 -> {
                decoded.put("required_caller_kind", 5)
                decoded.put("object_type", rawU16 and 0xFF)
                decoded.put("object_id", rawU32 and 0xFFFFL)
            }
            7 -> decoded.put("required_caller_kind", 6)
            8 -> {
                decoded.put("required_caller_kind", 8)
                decoded.put("focus_index", rawU16)
                decoded.put("choice_id", rawU32)
            }
            else -> return entry
        }
        entry.put("decoded", decoded)
        return entry
    }

    /** 对应 event_preview_text：choice.prompt > plain_text > text，全空返回 ""。 */
    private fun eventPreviewText(commands: JSONArray): String {
        for (i in 0 until commands.length()) {
            val command = commands.getJSONObject(i)
            val choice = command.optJSONObject("choice")
            if (choice != null) {
                val prompt = choice.optString("prompt", "")
                if (prompt.isNotEmpty()) return prompt
            }
            val plainText = command.optString("plain_text", "")
            if (plainText.isNotEmpty()) return plainText
            val text = command.optString("text", "")
            if (text.isNotEmpty()) return text
        }
        return ""
    }

    // ---------------------------------------------------------------------------
    // JSON 辅助
    // ---------------------------------------------------------------------------

    private fun putNullable(obj: JSONObject, key: String, value: Any?) {
        obj.put(key, value ?: JSONObject.NULL)
    }

    /** dict(sorted(int-keyed items))：数值键升序（JSON 键为字符串形式）。 */
    private fun intCountsToJsonObject(counts: Map<Int, Int>): JSONObject {
        val out = JSONObject()
        for (key in counts.keys.sorted()) {
            out.put(key.toString(), counts.getValue(key))
        }
        return out
    }

    /** dict(sorted(str-keyed items))：字符串键升序。 */
    private fun stringCountsToJsonObject(counts: Map<String, Int>): JSONObject {
        val out = JSONObject()
        for (key in counts.keys.sorted()) {
            out.put(key, counts.getValue(key))
        }
        return out
    }

    /**
     * 主线程分帧事件构建器。
     *
     * 每次 [step] 最多构建一个事件；表/flag/choice/npc/monster/eventdata 初始化各占一个
     * 初始化阶段，避免单帧集中做大量工作。调用方用 deadline 控制预算。
     */
    class Session private constructor(
        private val gameDat: ByteArray,
        private val eventData: ByteArray,
        private val textRecords: List<String>,
    ) {
        private enum class Stage {
            SETUP_TABLES, SETUP_FLAGS, SETUP_CHOICE, SETUP_NPC, SETUP_MONSTER,
            SETUP_EVENTDATA, EVENTS, FINAL, DONE,
        }

        private var stage = Stage.SETUP_TABLES
        private var tables: Array<ByteArray> = emptyArray()
        private var flagMap: Map<Int, Int> = emptyMap()
        private var evtInfo: ParsedTable? = null
        private var evtCond: ParsedTable? = null
        private var choiceLookup: Map<Int, JSONObject> = emptyMap()
        private var npcNameMap: Map<Int, JSONObject> = emptyMap()
        private var monsterNameMap: Map<Int, JSONObject> = emptyMap()
        private var dataCount = 0
        private var dataSize = 0
        private var dataBody = ByteArray(0)
        private var eventRecords: List<Pair<Int, ByteArray>> = emptyList()
        private var eventPos = 0
        private val opcodeCounts = HashMap<Int, Int>()
        private val verifiedKindCounts = HashMap<String, Int>()
        private var eventsWithCommands = 0
        private val eventsJson = StringBuilder(6 * 1024 * 1024)
        private var finalJson: String? = null

        fun step(deadline: Long): Boolean {
            when (stage) {
                Stage.SETUP_TABLES -> {
                    tables = EventParser.parseExcelTables(gameDat)
                    stage = Stage.SETUP_FLAGS
                    return false
                }
                Stage.SETUP_FLAGS -> {
                    flagMap = EventParser.buildEventCommandFlagMap(tables)
                    stage = Stage.SETUP_CHOICE
                    return false
                }
                Stage.SETUP_CHOICE -> {
                    choiceLookup = EventParser.buildChoiceLookup(tables, textRecords)
                    stage = Stage.SETUP_NPC
                    return false
                }
                Stage.SETUP_NPC -> {
                    npcNameMap = EventParser.buildNpcNameMap(tables, textRecords)
                    stage = Stage.SETUP_MONSTER
                    return false
                }
                Stage.SETUP_MONSTER -> {
                    monsterNameMap = EventParser.buildMonsterNameMap(tables, textRecords)
                    stage = Stage.SETUP_EVENTDATA
                    return false
                }
                Stage.SETUP_EVENTDATA -> {
                    evtInfo = EventParser.getGameTable(tables, 59, "EVTINFOBASE")
                    evtCond = EventParser.getGameTable(tables, 60, "EVTCONDBASE")
                    if (eventData.size < 6) {
                        throw IllegalArgumentException("eventdata blob is too small")
                    }
                    dataCount = EventParser.readU32(eventData, 0)
                        .coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
                    dataSize = EventParser.readU16(eventData, 4)
                    if (dataSize != 10) {
                        throw IllegalArgumentException("unexpected eventdata record size: $dataSize")
                    }
                    dataBody = eventData.copyOfRange(6, eventData.size)
                    eventRecords = EventParser.iterRecordSlices(
                        evtInfo!!.recordCount, evtInfo!!.recordSize, evtInfo!!.body,
                    )
                    stage = Stage.EVENTS
                    return false
                }
                Stage.EVENTS -> {
                    while (eventPos < eventRecords.size &&
                        SystemClock.uptimeMillis() < deadline
                    ) {
                        val (eventIndex, eventRecord) = eventRecords[eventPos++]
                        val event = buildEventObject(eventIndex, eventRecord)
                        if (eventsJson.isNotEmpty()) eventsJson.append(',')
                        eventsJson.append(event.toString())
                    }
                    if (eventPos >= eventRecords.size) stage = Stage.FINAL else return false
                }
                Stage.FINAL -> {
                    finalJson = buildPayload()
                    stage = Stage.DONE
                    return true
                }
                Stage.DONE -> return true
            }
            return false
        }

        fun result(): String = finalJson ?: throw IllegalStateException("event session not finished")

        private fun buildEventObject(eventIndex: Int, eventRecord: ByteArray): JSONObject {
            val conditionStart = EventParser.readU16(eventRecord, 0)
            val conditionCountValue = EventParser.readU8(eventRecord, 2)
            val dataStart = EventParser.readU16(eventRecord, 3)
            val commandCount = EventParser.readU16(eventRecord, 5)
            val flags = EventParser.readU8(eventRecord, 7)
            val info = evtInfo!!
            val cond = evtCond!!

            val conditions = JSONArray()
            val actualConditionCount =
                minOf(conditionCountValue, maxOf(0, cond.recordCount - conditionStart))
            for (localIndex in 0 until actualConditionCount) {
                val conditionId = conditionStart + localIndex
                val record = EventParser.getRecordSlice(cond.body, cond.recordSize, conditionId)
                    ?: break
                val condition = EventParser.decodeConditionRecord(conditionId, record)
                condition.put("event_index", eventIndex)
                condition.put("event_local_index", localIndex)
                conditions.put(condition)
            }

            val commands = JSONArray()
            val actualCommandCount = minOf(commandCount, maxOf(0, dataCount - dataStart))
            for (sequence in 0 until actualCommandCount) {
                val commandIndex = dataStart + sequence
                val record = EventParser.getRecordSlice(dataBody, dataSize, commandIndex) ?: break
                val opcode = EventParser.readU8(record, 0)
                val arg0 = EventParser.readU8(record, 1)
                val arg1 = EventParser.readU16(record, 2)
                val param = EventParser.readU32(record, 4)
                val textId = EventParser.readU16(record, 8)
                val text = EventParser.getText(textRecords, textId)
                val verifiedKind = EventParser.EVENT_OPCODE_KINDS[opcode]

                val command = JSONObject()
                command.put("sequence", sequence)
                command.put("command_index", commandIndex)
                command.put("opcode", opcode)
                EventParser.putNullable(command, "cmd_flags", flagMap[opcode])
                command.put("arg0", arg0)
                command.put("arg1", arg1)
                command.put("param", param)
                command.put("text_id", textId)
                command.put("text", text)
                command.put("plain_text", if (text.isNotEmpty()) EventParser.stripTextMarkup(text) else "")
                EventParser.putNullable(command, "verified_kind", verifiedKind)
                if (opcode == 2) {
                    command.put(
                        "speaker",
                        EventParser.resolveEventSpeaker(arg0, arg1, npcNameMap, monsterNameMap),
                    )
                }
                if (opcode == 52) {
                    command.put("choice_id", arg0)
                    EventParser.putNullable(command, "choice", choiceLookup[arg0])
                }
                commands.put(command)
                opcodeCounts.merge(opcode, 1, Int::plus)
                if (verifiedKind != null) verifiedKindCounts.merge(verifiedKind, 1, Int::plus)
            }
            if (commands.length() > 0) eventsWithCommands++

            return JSONObject()
                .put("event_index", eventIndex)
                .put("condition_start", conditionStart)
                .put("condition_count", conditionCountValue)
                .put("data_start", dataStart)
                .put("command_count", commandCount)
                .put("flags", flags)
                .put("conditions", conditions)
                .put("commands", commands)
                .put("preview_text", EventParser.eventPreviewText(commands))
        }

        private fun buildPayload(): String {
            val info = evtInfo!!
            val cond = evtCond!!
            val sb = StringBuilder(eventsJson.length + 512)
            sb.append("{\"description\":\"Reverse-engineered event metadata, conditions, and command streams\",")
            sb.append("\"language\":\"zh-Hans\",")
            sb.append("\"source_files\":[\"game.dat.jpg\",\"eventdata.dat.jpg\",\"memorytext_zhhans.dat.jpg\"],")
            sb.append("\"event_table_count\":").append(info.recordCount).append(',')
            sb.append("\"event_record_size\":").append(info.recordSize).append(',')
            sb.append("\"condition_record_count\":").append(cond.recordCount).append(',')
            sb.append("\"condition_record_size\":").append(cond.recordSize).append(',')
            sb.append("\"eventdata_record_count\":").append(dataCount).append(',')
            sb.append("\"eventdata_record_size\":").append(dataSize).append(',')
            sb.append("\"opcode_counts\":")
                .append(EventParser.intCountsToJsonObject(opcodeCounts)).append(',')
            sb.append("\"verified_kind_counts\":")
                .append(EventParser.stringCountsToJsonObject(verifiedKindCounts)).append(',')
            sb.append("\"events_with_commands\":").append(eventsWithCommands).append(',')
            sb.append("\"events\":[").append(eventsJson).append("]}")
            return sb.toString()
        }

        companion object {
            fun create(
                gameDat: ByteArray,
                eventData: ByteArray,
                textRecords: List<String>,
            ): Session = Session(gameDat, eventData, textRecords)
        }
    }
}
