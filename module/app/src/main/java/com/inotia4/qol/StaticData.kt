package com.inotia4.qol

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.ConcurrentHashMap

object StaticData {

    @Volatile
    private var appContext: Context? = null

    private val cache = ConcurrentHashMap<String, String>()

    @Volatile
    private var itemNames: Map<Int, String>? = null

    @Volatile
    private var optionNames: Map<Int, String>? = null

    fun attach(context: Context) {
        appContext = context
    }

    /** 供异步任务（如公共 Download 导出）取 application context；未 attach 时为 null。 */
    fun context(): Context? = appContext

    /** 游戏数据目录（/data/data/<包名>/，v0.5.12 P0-2 存档导出定位用） */
    fun dataDir(): String? = appContext?.applicationInfo?.dataDir

    /** 动态静态数据替换后清除所有派生缓存，避免继续使用启动期的内置数据。 */
    @Synchronized
    fun invalidate() {
        cache.clear()
        itemNames = null
        optionNames = null
        enchantNames = null
        staticOptions = null
        itemUseTypes = null
        classNames = null
        mercNames = null
        quests = null
        mapNames = null
        mapExitsRoot = null
    }

    fun read(path: String): String? {
        cache[path]?.let { return it }
        val ctx = appContext ?: return null
        // raw 基线方案：单表/文本在调用线程直接生成（json/<hash> 缓存 + set_asset）。
        RawStaticData.readJson(ctx, path)?.let {
            if (cache.size < 64) cache[path] = it
            return it
        }
        // 批量投影（maps/events）：帧任务产物，缺失时触发排队并返回 null。
        DynamicStaticData.read(ctx, path)?.let {
            if (cache.size < 64) cache[path] = it
            return it
        }
        // 内置资产回退仅保留两个文件（独立 static-fallback，避免旧 static-data 缓存目录）：
        // - tables/MAPINFOBASE.json：启动 map names 回退（f=0 时 LZMA 未就绪，raw 生成失败）；
        // - tables/QUESTS.json：派生任务富化数据，raw 无对应切表。
        // 其余路径 raw 失败即返回 null（旧全量内置 JSON 已随 raw 基线方案删除）。
        if (path != "tables/MAPINFOBASE.json" && path != "tables/QUESTS.json") return null
        val content = try {
            ctx.assets.open("static-fallback/$path").bufferedReader().use { it.readText() }
        } catch (e: Exception) {
            return null
        }
        if (cache.size < 64) cache[path] = content
        return content
    }

    fun itemName(itemId: Int): String? {
        val m = itemNames ?: synchronized(this) {
            itemNames ?: buildItemNames().also { itemNames = it }
        }
        return m[itemId]
    }

    /** 品质前缀（v0.4.62 frida 真机 rarity 0-15 实测）：rarity 位 → 品级前缀 */
    fun rarityPrefix(rarity: Int): String = when (rarity) {
        0 -> "生锈的 "
        1 -> "陈旧的 "
        3 -> "太古的 "
        4 -> "锐利的 "
        5 -> "打磨的 "
        6 -> "工匠的 "
        7 -> "钢铁 "
        8 -> "钛金 "
        9 -> "秘银 "
        else -> ""
    }

    /** 稀有度档位名（v0.5.12 ⑥，用户确认游戏仅 5 档）：ITEMSYSTEM_GetRarity 返回 0-4 → 白/绿/蓝/黄/紫 */
    fun rarityTierName(tier: Int): String = when (tier) {
        0 -> "白"
        1 -> "绿"
        2 -> "蓝"
        3 -> "黄"
        4 -> "紫"
        else -> ""
    }

    /** 词缀名称（v0.4.62 静态表解析）：词缀 id → text 表名称（力/敏/体/智...） */
    fun optionName(optionId: Int): String? {
        val m = optionNames ?: synchronized(this) {
            optionNames ?: buildOptionNames().also { optionNames = it }
        }
        return m[optionId]
    }

    private fun buildItemNames(): Map<Int, String> {
        val json = read("tables/ITEMDATABASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val map = HashMap<Int, String>(records.length())
            for (i in 0 until records.length()) {
                map[i] = records.getJSONObject(i).optString("text_0", "")
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    private fun buildOptionNames(): Map<Int, String> {
        val json = read("tables/ITEMOPTINFOBASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val text = read("text/zh-Hans.json") ?: return emptyMap()
            val textArr = JSONArray(text)
            val map = HashMap<Int, String>(records.length())
            for (i in 0 until records.length()) {
                val u16 = records.getJSONObject(i).optJSONArray("u16") ?: continue
                val textId = u16.optInt(0, -1)
                if (textId in 0 until textArr.length()) {
                    val name = textArr.optString(textId)
                    if (name.isNotEmpty()) map[i] = name
                }
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    /**
     * 附魔/强化名称：enchantId → ITEMENCHANTBASE 记录(enchantId-1) +0x00 卷轴类别 →
     * ITEMDATABASE 物品名。enchantId=0（无附魔）或无记录时返回 null。
     */
    fun enchantName(enchantId: Int): String? {
        if (enchantId <= 0) return null
        val m = enchantNames ?: synchronized(this) {
            enchantNames ?: buildEnchantNames().also { enchantNames = it }
        }
        return m[enchantId]
    }

    @Volatile
    private var enchantNames: Map<Int, String>? = null

    private fun buildEnchantNames(): Map<Int, String> {
        val ench = read("tables/ITEMENCHANTBASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(ench).getJSONArray("records")
            val map = HashMap<Int, String>(records.length())
            for (i in 0 until records.length()) {
                val u16 = records.getJSONObject(i).optJSONArray("u16") ?: continue
                val scrollCat = u16.optInt(0, -1)
                if (scrollCat >= 0) {
                    val name = itemName(scrollCat) ?: continue
                    map[i + 1] = name
                }
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    @Volatile
    private var staticOptions: Map<Int, List<String>>? = null

    /**
     * 静态词条名（v0.5.12 ⑦，v0.5.34 修复 key 映射）：ITEMSTATICOPTBASE 记录 +2 u16 低字节 = 词缀索引（0-35，与 ITEMOPTINFOBASE 对齐），
     * 按 item_id 聚合。item_id = ITEMDATABASE u16[0]（物品 id，全 1018 条恒 = 记录下标+30），而查询键 itemId = category = ITEMDATABASE
     * 记录下标——两套键体系差 30，v0.5.34 起 buildStaticOptions 用 id→下标映射转回记录下标作 key（此前直接用 item_id 作 key，
     * 短剑等 category<75 物品查不到词条、category≥75 物品查到错位物品的词条）。无记录返回空表。
     */
    fun staticOptionNames(itemId: Int): List<String> {
        val m = staticOptions ?: synchronized(this) {
            staticOptions ?: buildStaticOptions().also { staticOptions = it }
        }
        return m[itemId] ?: emptyList()
    }

    private fun buildStaticOptions(): Map<Int, List<String>> {
        val json = read("tables/ITEMSTATICOPTBASE.json") ?: return emptyMap()
        return try {
            // item_id（ITEMDATABASE u16[0] 物品 id）→ 记录下标（category）映射，桥接两套键体系（v0.5.34 修复）
            val idToIndex = buildItemIdToIndex()
            val records = JSONObject(json).getJSONArray("records")
            val map = HashMap<Int, List<String>>(records.length())
            for (i in 0 until records.length()) {
                val u16 = records.getJSONObject(i).optJSONArray("u16") ?: continue
                val itemId = u16.optInt(0, -1)
                val code = u16.optInt(1, -1)
                if (itemId < 0 || code < 0) continue
                val index = idToIndex[itemId] ?: continue
                val optIdx = code and 0xFF
                val name = optionName(optIdx) ?: continue
                val list = map[index] ?: ArrayList<String>()
                if (name !in list) (list as ArrayList<String>).add(name)
                map[index] = list
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    @Volatile
    private var itemUseTypes: Map<Int, Int>? = null

    /** 物品类型五类（ITEMDATABASE 记录 +2 字节 = 用途类型，逆向全量核实）：
     *  equipment(0-21 装备) / potion(22-23 药水) / scroll(24 卷轴) / gem(25 宝石) / consumable(其余消耗/材料/任务/货币)。 */
    fun itemType(category: Int): String = when (itemUseType(category)) {
        in 0..0x15 -> "equipment"
        0x16, 0x17 -> "potion"
        0x18 -> "scroll"
        0x19 -> "gem"
        else -> "consumable"
    }

    private fun itemUseType(category: Int): Int {
        val m = itemUseTypes ?: synchronized(this) {
            itemUseTypes ?: buildItemUseTypes().also { itemUseTypes = it }
        }
        return m[category] ?: -1
    }

    private fun buildItemUseTypes(): Map<Int, Int> {
        val json = read("tables/ITEMDATABASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val map = HashMap<Int, Int>(records.length())
            for (i in 0 until records.length()) {
                val u16 = records.getJSONObject(i).optJSONArray("u16") ?: continue
                if (u16.length() > 1) map[i] = u16.optInt(1, 0) and 0xFF
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    /** ITEMDATABASE u16[0]（物品 id，= 记录下标+30，全 1018 条核实恒等）→ 记录下标（category）映射 */
    private fun buildItemIdToIndex(): Map<Int, Int> {
        val json = read("tables/ITEMDATABASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val map = HashMap<Int, Int>(records.length())
            for (i in 0 until records.length()) {
                val u16 = records.getJSONObject(i).optJSONArray("u16") ?: continue
                val id = u16.optInt(0, -1)
                if (id >= 0) map[id] = i
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    // ---- v0.5.1 联查函数（N5，研究依据见 docs/research/character-data-gaps.md）----

    @Volatile
    private var classNames: Map<Int, String>? = null

    /** 职业名称（v0.5.1 实机验证）：CHARCLASSBASE u16[0] = class_idx×2 → text 表（黑魔导=4→黑魔导） */
    fun className(classIdx: Int): String? {
        val m = classNames ?: synchronized(this) {
            classNames ?: buildClassNames().also { classNames = it }
        }
        return m[classIdx]
    }

    private fun buildClassNames(): Map<Int, String> {
        val json = read("tables/CHARCLASSBASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val text = read("text/zh-Hans.json") ?: return emptyMap()
            val textArr = JSONArray(text)
            val map = HashMap<Int, String>(records.length())
            for (i in 0 until records.length()) {
                val u16 = records.getJSONObject(i).optJSONArray("u16") ?: continue
                val textId = u16.optInt(0, -1)
                if (textId in 0 until textArr.length()) {
                    val name = textArr.optString(textId)
                    if (name.isNotEmpty()) map[i] = name
                }
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    /** 技能名称（v0.5.1 实机验证）：技能信息表 recN↔action N，rec+0 = text_id = 1220+action；普攻 action<20 段为空 */
    fun skillName(actionId: Int): String? {
        if (actionId < 0) return null
        val text = read("text/zh-Hans.json") ?: return null
        return try {
            val textArr = JSONArray(text)
            val textId = 1220 + actionId
            if (textId in 0 until textArr.length()) {
                textArr.optString(textId).takeIf { it.isNotEmpty() }
            } else null
        } catch (e: Exception) {
            null
        }
    }

    @Volatile
    private var mercNames: Map<Int, String>? = null

    /** 佣兵名称（v0.5.1 实机验证）：MERCENARYINFOBASE u16[2] = 35752+idx → text 表（47 名全量验证） */
    fun mercName(mercIdx: Int): String? {
        val m = mercNames ?: synchronized(this) {
            mercNames ?: buildMercNames().also { mercNames = it }
        }
        return m[mercIdx]
    }

    private fun buildMercNames(): Map<Int, String> {
        val json = read("tables/MERCENARYINFOBASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val text = read("text/zh-Hans.json") ?: return emptyMap()
            val textArr = JSONArray(text)
            val map = HashMap<Int, String>(records.length())
            for (i in 0 until records.length()) {
                val u16 = records.getJSONObject(i).optJSONArray("u16") ?: continue
                val textId = u16.optInt(2, -1)
                if (textId in 0 until textArr.length()) {
                    val name = textArr.optString(textId)
                    if (name.isNotEmpty()) map[i] = name
                }
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    @Volatile
    private var quests: Map<Int, JSONObject>? = null

    /**
     * 任务全量语义数据（v0.5.37）：QUESTS.json 解析产物按 quest_id 索引。字段含
     * group_id/group_name/name/detail/accepted_dialog(接取后对话)/delivered_dialog(交付对话)/
     * class_req/reward_hint/rewards/is_mainline(主线=组bit0)/is_side/hidden/side_flag/raw_u16
     * （文本已去 $S/$B/$R 颜色标签）。
     */
    fun questData(questId: Int): JSONObject? {
        val m = quests ?: synchronized(this) {
            quests ?: buildQuests().also { quests = it }
        }
        return m[questId]
    }

    @Volatile
    private var mapNames: Map<Int, String>? = null

    /** 地图中文名（v0.7.x 给存档备份面板用）：MAPINFOBASE 记录下标 = map_id，text_0 = 中文名 */
    fun mapName(mapId: Int): String? {
        val m = mapNames ?: synchronized(this) {
            mapNames ?: buildMapNames().also { mapNames = it }
        }
        return m[mapId]
    }

    /**
     * 把所有 mapId → 中文名打包成 JSON 字符串下发 native（v0.7.x）：
     * 仅供启动期 nativeSaveBackupSetMapNames 使用，native 自存内存表后不再查 StaticData。
     * 空字段过滤；非 ASCII / 不安全字符跳过（避免 native 解析误判引号）。
     */
    fun buildMapNamesJson(): String {
        val m = mapNames ?: synchronized(this) {
            mapNames ?: buildMapNames().also { mapNames = it }
        }
        if (m.isEmpty()) return "{}"
        val sb = StringBuilder(8192)
        sb.append('{')
        var first = true
        // 按 mapId 升序输出，调试可读；native 解析对顺序无要求。
        val sorted = m.keys.sorted()
        for (k in sorted) {
            val v = m[k] ?: continue
            // 过滤包含 " 与反斜杠的项，避免破坏 native 极简 JSON 解析（实际数据均为中文/ASCII）
            if (v.contains('"') || v.contains('\\')) continue
            if (!first) sb.append(',')
            first = false
            sb.append('"').append(k).append("\":\"").append(v).append('"')
        }
        sb.append('}')
        return sb.toString()
    }

    /** 把静态地图出口表下发 native，供 world_facts 的主线程快照按 mapId 取用。 */
    fun buildMapExitsJson(): String = exitsRootOrNull()?.toString() ?: "{}"

    /**
     * 物品域静态名称表（启动期下发 core.item owner）：
     * 行式 `N|T|P|C|O|E|S\t<id>\t<已转义文本>`；文本用 [JSONObject.quote] 转义（与 native 侧迁移前的
     * JSONObject 序列化同一实现），native 直接拼接即可保持成功响应逐字节不变。
     */
    fun buildItemStaticData(): String {
        val sb = StringBuilder(131072)
        val db = read("tables/ITEMDATABASE.json")
        val classBase = read("tables/ITEMCLASSBASE.json")
        val textArr = read("text/zh-Hans.json")?.let {
            try { JSONArray(it) } catch (e: Exception) { null }
        }
        val classRecords = try {
            classBase?.let { JSONObject(it).getJSONArray("records") }
        } catch (e: Exception) {
            null
        }
        if (db != null) {
            val records = try {
                JSONObject(db).getJSONArray("records")
            } catch (e: Exception) {
                null
            }
            if (records != null) {
                val classItems = Array(classRecords?.length() ?: 0) { StringBuilder() }
                for (i in 0 until records.length()) {
                    val record = records.optJSONObject(i) ?: continue
                    // 空名称也下发：迁移前 itemName 对空 text_0 返回 ""（非 null），name 仍为
                    // 前缀+""；native 必须能查到空值才能保持同一判定分支。
                    appendStaticEntry(sb, 'N', i, record.optString("text_0", ""))
                    appendStaticEntry(sb, 'T', i, itemType(i))
                    val classIndex = hexByte(record.optString("hex", ""), 2)
                    if (classIndex != null && classIndex < classItems.size) {
                        if (classItems[classIndex].isNotEmpty()) classItems[classIndex].append(',')
                        classItems[classIndex].append(i)
                    }
                    val classRecord = classIndex?.let { classRecords?.optJSONObject(it) }
                    val classByte = classRecord?.let { hexByte(it.optString("hex", ""), 2) }
                    if (classByte != null) {
                        appendStaticEntry(sb, 'P', i, (classByte and 0x07).toString())
                    }
                    val classNameLow = classRecord?.let { hexByte(it.optString("hex", ""), 0) }
                    val classNameHigh = classRecord?.let { hexByte(it.optString("hex", ""), 1) }
                    val classNameId = if (classNameLow != null && classNameHigh != null) {
                        classNameLow or (classNameHigh shl 8)
                    } else {
                        null
                    }
                    val className = classNameId?.let { textArr?.optString(it, "") }.orEmpty()
                    if (className.isNotEmpty()) appendStaticEntry(sb, 'C', i, className)
                }
                // 空类也下发空行，native 才能区分“该类无物品”和“静态表未就绪”。
                for (i in classItems.indices) {
                    appendStaticEntry(sb, 'I', i, classItems[i].toString())
                }
            }
        }
        if (classRecords != null) {
            for (i in 0 until classRecords.length()) {
                val record = classRecords.optJSONObject(i) ?: continue
                val classNameLow = hexByte(record.optString("hex", ""), 0) ?: continue
                val classNameHigh = hexByte(record.optString("hex", ""), 1) ?: continue
                val classNameId = classNameLow or (classNameHigh shl 8)
                val name = textArr?.optString(classNameId, "").orEmpty()
                if (name.isNotEmpty()) appendStaticEntry(sb, 'L', i, name)
            }
        }
        for (i in 0 until 64) {
            val option = optionName(i) ?: continue
            if (option.isNotEmpty()) appendStaticEntry(sb, 'O', i, option)
        }
        val opt = read("tables/ITEMOPTINFOBASE.json")
        if (opt != null) {
            try {
                val records = JSONObject(opt).getJSONArray("records")
                for (i in 0 until records.length()) {
                    val record = records.optJSONObject(i) ?: continue
                    val flag = hexByte(record.optString("hex", ""), 7) ?: continue
                    appendStaticEntry(sb, 'V', i, if ((flag and 1) != 0) "1" else "0")
                }
            } catch (e: Exception) {
                // 静态表缺失时保持空，选项值按整数显示。
            }
        }
        for (i in 1 until 64) {
            val effect = enchantName(i) ?: continue
            if (effect.isNotEmpty()) appendStaticEntry(sb, 'E', i, effect)
        }
        // 技能名（StaticData.skillName 口径：text[1220+action_id]，空名称不下发）；
        // character_facts 的 party/{slot}/skills 富化复用同一行式表。
        if (textArr != null) {
            var action = 0
            while (action < 2048 && 1220 + action < textArr.length()) {
                val name = textArr.optString(1220 + action, "")
                if (name.isNotEmpty()) appendStaticEntry(sb, 'S', action, name)
                action++
            }
        }
        return sb.toString()
    }

    private fun hexByte(hex: String, index: Int): Int? {
        val bytes = hex.replace(Regex("[^0-9A-Fa-f]"), "")
        val start = index * 2
        if (index < 0 || start + 2 > bytes.length) return null
        return bytes.substring(start, start + 2).toIntOrNull(16)
    }

    /**
     * 任务域静态 enrichment 片段（启动期下发 quest owner）：行式
     * `A|D|C\t<quest_id>\t<JSON 对象正文>`。片段由 [JSONObject] 按迁移前注入顺序构造后取其
     * 正文，字段顺序与转义与迁移前的成功响应完全一致；未收录的任务在 native 侧即被跳过。
     */
    fun buildQuestStaticData(): String {
        val json = read("tables/QUESTS.json") ?: return ""
        val records = try {
            JSONObject(json).getJSONArray("records")
        } catch (e: Exception) {
            return ""
        }
        val sb = StringBuilder(262144)
        for (i in 0 until records.length()) {
            val data = records.optJSONObject(i) ?: continue
            val questId = data.optInt("quest_id", -1)
            if (questId < 0) continue

            val details = JSONObject()
            for (key in QUEST_DETAILS_KEYS) {
                if (data.has(key)) details.put(key, data.get(key))
            }
            val rewards = data.optJSONArray("rewards")
            if (rewards != null) details.put("rewards", rewards)
            appendQuestFragment(sb, 'D', questId, details)

            // 面板不显示的任务（hidden）不进入 active 列表；data 缺失则由片段缺席自然跳过。
            if (!data.optBoolean("hidden", false)) {
                val active = JSONObject()
                val name = data.optString("name", "")
                if (name.isNotEmpty()) active.put("id_name", name)
                for (key in QUEST_ACTIVE_KEYS) {
                    if (data.has(key)) active.put(key, data.get(key))
                }
                appendQuestFragment(sb, 'A', questId, active)
            }

            val completed = JSONObject()
            val completedName = data.optString("name", "")
            if (completedName.isNotEmpty()) completed.put("name", completedName)
            for (key in QUEST_COMPLETED_KEYS) {
                if (data.has(key)) completed.put(key, data.get(key))
            }
            appendQuestFragment(sb, 'C', questId, completed)
        }
        return sb.toString()
    }

    private fun appendStaticEntry(sb: StringBuilder, kind: Char, id: Int, value: String) {
        sb.append(kind).append('\t').append(id).append('\t').append(jsonEscaped(value)).append('\n')
    }

    private fun appendQuestFragment(sb: StringBuilder, endpoint: Char, questId: Int, fragment: JSONObject) {
        val text = fragment.toString()
        val body = if (text.length >= 2) text.substring(1, text.length - 1) else ""
        sb.append(endpoint).append('\t').append(questId).append('\t').append(body).append('\n')
    }

    /** 与 JSONObject 序列化同一实现的转义，去掉外层引号（native 侧自行补引号）。 */
    private fun jsonEscaped(value: String): String {
        val quoted = JSONObject.quote(value)
        return if (quoted.length >= 2) quoted.substring(1, quoted.length - 1) else ""
    }

    private val QUEST_DETAILS_KEYS = listOf(
        "group_id", "group_name", "name", "detail", "accepted_dialog", "delivered_dialog",
        "class_req", "reward_hint", "is_side", "is_mainline", "hidden"
    )
    private val QUEST_ACTIVE_KEYS = listOf("group_id", "name", "detail", "is_side", "is_mainline")
    private val QUEST_COMPLETED_KEYS = listOf("group_id", "detail", "is_side", "is_mainline")

    private fun buildMapNames(): Map<Int, String> {
        val json = read("tables/MAPINFOBASE.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val map = HashMap<Int, String>(records.length())
            for (i in 0 until records.length()) {
                val name = records.getJSONObject(i).optString("text_0", "")
                if (name.isNotEmpty()) map[i] = name
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    /** 任务名称（v0.5.37 改从 QUESTS.json 解析产物取，文本已去色） */
    fun questName(questId: Int): String? =
        questData(questId)?.optString("name")?.takeIf { it.isNotEmpty() }

    private fun buildQuests(): Map<Int, JSONObject> {
        val json = read("tables/QUESTS.json") ?: return emptyMap()
        return try {
            val records = JSONObject(json).getJSONArray("records")
            val map = HashMap<Int, JSONObject>(records.length())
            for (i in 0 until records.length()) {
                val q = records.getJSONObject(i)
                val qid = q.optInt("quest_id", -1)
                if (qid >= 0) map[qid] = q
            }
            map
        } catch (e: Exception) {
            emptyMap()
        }
    }

    @Volatile
    private var mapExitsRoot: JSONObject? = null

    /** 地图出口（静态数据 maps/exits.json）：按 mapId 取 exits 数组，每项 {x, y 瓦片坐标, targetMapId, targetX, targetY} */
    fun mapExits(mapId: Int): JSONArray? =
        exitsRootOrNull()?.optJSONObject("m$mapId")?.optJSONArray("exits")

    private fun exitsRootOrNull(): JSONObject? {
        mapExitsRoot?.let { return it }
        return synchronized(this) {
            if (mapExitsRoot == null) {
                mapExitsRoot = try {
                    val s = read("maps/exits.json")
                    if (s != null) JSONObject(s) else null
                } catch (e: Exception) {
                    null
                }
            }
            mapExitsRoot
        }
    }
}
