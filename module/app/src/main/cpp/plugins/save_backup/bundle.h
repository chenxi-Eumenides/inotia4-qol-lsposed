#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// save-backup 纯逻辑层：.qol.bak bundle 编解码、摘要/校验原语、极简 metaJson 字段提取。
// 零游戏/Android 依赖（纯 STL，编入 host 单测）；文件 IO 与游戏函数调用在 feature.cpp。
//
// bundle 布局（大端，与 docs/archive/development/plugins/save-backup.md §3 一致）：
// v1：
//   u32 magic=0x51534231 | u16 ver=1 | u8 sourceSlot | u8[3] rsvd |
//   u64 exportTimeMs | u32 origLen | origPlain | u32 moduleLen | module |
//   u16 metaLen | metaJson | u32 crc32（覆盖其前全部字节）
// v2 在 module 与 metaJson 之间插入个人仓库段：
//   ... | u32 warehouseLen | warehouseBlob | u16 metaLen | metaJson | u32 crc32
// v3 把 warehouseBlob 的每项编码扩展为带 flags（明文/密文标志）。
//   item = u16 suffixLen | suffix | u32 dataLen | u8 flags | data
// v4 在仓库段后增加可选 normalized C18 native bag image 段。
// v5 在 C18 段后追加 C18Q 伴生段（固定结构，managed=false 时三段为空）：
//   u8 flags | u8[3] reserved(=0) |
//   u32 i4sumLen | i4sum | u32 gemsLen | gems |
//   u32 prefixCount | [u16 nameLen | name | u32 dataLen | data]...
// flags：bit0=i4sum managed、bit1=gems managed、bit2=prefix managed；managed=true
// 时三位全置（导入时缺失也要清理目标旧文件），managed=false 恒为 0，其余取值拒绝。
// parse_bundle 接受 v1-v5，旧版本段布局与 checksum 语义保持不变。

namespace save_backup {

constexpr uint32_t kBundleMagic = 0x51534231u;  // "QSB1"
constexpr uint16_t kBundleVersion = 5;          // 当前版本（增加 C18Q 伴生段）
constexpr uint16_t kBundleVersionV5 = 5;        // C18Q 伴生段（i4sum/gems/prefix）
constexpr uint16_t kBundleVersionV4 = 4;        // C18 native bag image 段
constexpr uint16_t kBundleVersionV3 = 3;        // 仓库段带 flags
constexpr uint16_t kBundleVersionV2 = 2;        // 旧备份（有仓库段、无 flags），parse 仍接受
constexpr uint16_t kBundleVersionV1 = 1;        // 更旧备份（无仓库段），parse 仍接受
// 头(18) + origLen(4) + moduleLen(4) + metaLen(2) + crc(4)；v1 最小值。
// v2-v5 最小值更大（warehouseLen、v3 flags、v4 C18 长度、v5 C18Q 固定 16 字节），
// 由逐段边界检查自然拒绝过小输入。
constexpr size_t kMinBundleBytes = 32;

// ---- 个人仓库（monster 改版 save{slot}.dat.wh4-*）序列化上限 ----
constexpr size_t kMaxWarehouseFiles = 64;
constexpr size_t kMaxWarehouseSuffixBytes = 64;
constexpr size_t kMaxWarehouseDataBytes = 4 * 1024 * 1024;
constexpr size_t kMaxWarehouseBlobBytes = 8 * 1024 * 1024;

// ---- C18Q 伴生文件（save{N}.dat.i4sum / i4_gems_{N}.dat / prefix 文件族）序列化上限 ----
constexpr size_t kMaxC18QFileBytes = 4 * 1024 * 1024;
constexpr size_t kMaxC18QPrefixFiles = 16;
constexpr size_t kMaxC18QPrefixNameBytes = 64;

// v5 C18Q 段 flags 位。managed=true 必须三位全置：三类伴生文件作为整体接管，导入时
// 即使 bundle 内某类为空也要清理目标旧文件；单独置位或出现未知位一律视为损坏。
constexpr uint8_t kC18QFlagI4SumManaged = 1u << 0;
constexpr uint8_t kC18QFlagGemsManaged = 1u << 1;
constexpr uint8_t kC18QFlagPrefixManaged = 1u << 2;
constexpr uint8_t kC18QFlagsManagedAll =
    kC18QFlagI4SumManaged | kC18QFlagGemsManaged | kC18QFlagPrefixManaged;

// C18 native bag image：record bytes 保持 opaque，只根据 loader 使用的前五个 8-byte 值
// 判断空记录。旧版每槽 192 条，新版每槽 96 条，record 固定 0x230 bytes。
constexpr uint32_t kC18NativeBagLegacyRecordCount = 192;
constexpr uint32_t kC18NativeBagModernRecordCount = 96;
constexpr size_t kC18NativeBagRecordBytes = 0x230;
constexpr size_t kC18NativeBagHeaderBytes = 20;
constexpr size_t kC18NativeBagMaxImageBytes =
    kC18NativeBagHeaderBytes + kC18NativeBagLegacyRecordCount * kC18NativeBagRecordBytes;

enum class C18NativeBagLayout : uint8_t {
    kNotC18 = 0,
    kUnsupported,
    kLegacy192,
    kModern96,
    kUnknown,
};

struct C18NativeBagImage {
    std::string source_version;
    int source_slot = -1;
    uint32_t record_count = 0;
    // Native header bytes +0x10..+0x12 have unknown semantics and must survive round trips.
    std::array<uint8_t, 3> header_reserved{};
    std::vector<uint8_t> records;
};

// C18 版本 → 原生背包布局：低于首个 192 条版本（v507，含 v0.x）全部无 native bag（kUnsupported）；
// v507-v520 为 192 条旧布局；v521 及以上统一 96 条新布局（C18Lwh）；无法解析的标签 kUnknown。
// 首个 192 条版本由实现内常量 kC18LegacyBagFirstVersion 定义，证据变化时只改该常量。
C18NativeBagLayout c18_native_bag_layout(const std::string& version_label);
// 上一函数的逆映射：把文件自描述的 record count 对应的布局映射回 c18_native_bag_layout()
// 可解析的标签（kLegacy192 → "v507"，kModern96 → "v521"）。仅用于导出时给
// C18NativeBagImage.source_version 赋值（导出不读游戏版本标签）；导入转换只看 record_count。
// 其余布局返回 nullptr。
const char* c18_native_bag_version_for_layout(C18NativeBagLayout layout);
bool validate_c18_native_bag_image(const C18NativeBagImage& image);
bool c18_native_bag_record_empty(const uint8_t* record, size_t size);
// raw file parser checks C18BAG01, version=1, header count and exact total length. A per-slot path
// passes its slot index; shared fallback passes -1 and validates that the header slot is in 1..3.
// expected_count is 96/192 for a per-slot path; allow_either_count is reserved for shared fallback.
bool parse_c18_native_bag_file(const uint8_t* bytes, size_t size, int expected_slot,
                               uint32_t expected_count, bool allow_either_count,
                               uint32_t& out_count, std::array<uint8_t, 3>& out_header_reserved,
                               std::vector<uint8_t>& out_records);
std::vector<uint8_t> encode_c18_native_bag_image(const C18NativeBagImage& image);
bool decode_c18_native_bag_image(const uint8_t* bytes, size_t size,
                                 C18NativeBagImage& out);
bool build_c18_native_bag_file(const C18NativeBagImage& image, C18NativeBagLayout target_layout,
                               int target_slot, std::vector<uint8_t>& out);

// 备份元信息（HTTP BackupMeta 逐字段对应；JSON 组装见 entry_json）。
struct Entry {
    std::string file_name;
    long long size_bytes = 0;
    int source_slot = 0;
    long long export_time_ms = 0;
    int map_id = 0;
    // 地图名称（Kotlin 启动期下发的 MAPINFOBASE 表 map_id→text_0；启动前/未命中为空串）。
    // 仅 entry_json 输出；bundle 字节布局未引入新字段，向后兼容旧 .qol_save。
    std::string map_name;
    int hero_level = -1;
    int hero_index = -1;
    // 主角职业：class_idx 0-5（-1=未知/旧备份）。class_name 为中文名（UI 展示用），
    // 由 save_backup.cpp 的职业表填充；bundle 解析只取 metaJson，旧备份缺失时保持 -1/空。
    int class_idx = -1;
    std::string class_name;
    int save_version = 0;
    long long save_time = 0;
    std::string original_sha256;
    std::string module_sha256;
    std::string checksum;
    // 个人仓库含本机密钥解不开的密文项（典型为跨设备 v2 备份）：面板据此把时间行标红。
    // 仅运行时判断结果，不写入 metaJson、不改变 bundle 字节与 entry_json 契约。
    bool warehouse_undecryptable = false;
};

// 个人仓库伴生文件：suffix 为相对 `save{slot}.dat` 的后缀（含前导点），
// 如 ".wh4-000001a043a2bba1" 或 ".wh4-000001a043a2bba1.bak"；data 为原始文件字节。
// flags 为 v3 才有的每项标志（v1/v2 解析结果恒为 0）。
struct WarehouseFile {
    std::string suffix;
    // v3 flags：bit0=1 表示 data 是**明文**（导出时已用源设备密钥解密，导入时需补 slot 后重加密）；
    // bit0=0 表示 data 是原始容器密文（源端无法解密时的兜底，导入沿用「可解密才写」）。
    uint8_t flags = 0;
    std::vector<uint8_t> data;
};

// v3 warehouseBlob flags 位定义。
constexpr uint8_t kWarehouseFlagPlain = 1u << 0;

// C18Q 伴生文件：name 为文件名本体（不含目录，如 "prefix1.dat"、".a.bind"），
// data 为原始文件字节。合法 name 见 valid_c18q_prefix_name()。
struct C18QCompanionFile {
    std::string name;
    std::vector<uint8_t> data;
};

// C18Q 三类伴生数据（v5 段）。managed=false 时 i4sum/gems/prefix 必须全空
//（flags=0，bundle 中三段编码为空）；managed=true 允许任一类为空
//（表示“接管该类但本槽无文件”，导入时仍按 managed 语义清理目标旧文件）。
// has_i4sum/has_gems 是导出侧簿记（0 字节文件也存在），不参与字节编码。
struct C18QCompanions {
    bool managed = false;
    bool has_i4sum = false;
    std::vector<uint8_t> i4sum;
    bool has_gems = false;
    std::vector<uint8_t> gems;
    std::vector<C18QCompanionFile> prefix;
};

// bundle 解析产物（逐段边界 + CRC 校验通过后）。
struct ParsedBundle {
    uint16_t bundle_version = 0;
    int source_slot = 0;
    long long export_time_ms = 0;
    std::vector<uint8_t> orig_plain;
    std::vector<uint8_t> module;
    // 个人仓库：v2/v3/v4 bundle 才置 has_warehouse=true（即使仓库列表为空）；
    // v1 旧备份 has_warehouse=false、warehouse 为空——导入侧据此完全跳过仓库写回。
    std::vector<WarehouseFile> warehouse;
    // 原始 warehouseBlob 字节（不重编码）：v3/v4 checksum 覆盖它。
    std::vector<uint8_t> warehouse_blob;
    bool has_warehouse = false;
    C18NativeBagImage c18_native_bag;
    // Raw v4 C18 segment is retained so checksum verification covers the encoded source image.
    std::vector<uint8_t> c18_native_bag_blob;
    bool has_c18_native_bag = false;
    // v5 C18Q 伴生段：c18q_blob 保存 flags..prefix 的原始字节，供 checksum 覆盖；
    // v1-v4 备份这些字段恒为默认值（managed=false、各段为空）。
    bool c18q_managed = false;
    bool has_c18q_i4sum = false;
    std::vector<uint8_t> c18q_i4sum;
    bool has_c18q_gems = false;
    std::vector<uint8_t> c18q_gems;
    std::vector<C18QCompanionFile> c18q_prefix;
    std::vector<uint8_t> c18q_blob;
    std::string meta_json;
    long long size_bytes = 0;
};

// ---- 摘要与编码原语 ----

// sha256(a ‖ b) 的小写 hex（b 允许为空）。
std::string sha256_hex(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b);
// md5 的小写 hex（存档目录名 hex(MD5(key)) 用；与 java MessageDigest MD5 一致）。
std::string md5_hex(const uint8_t* data, size_t len);
// CRC32（IEEE，多项式 0xEDB88320 反射；与 java.util.zip.CRC32 一致）。
uint32_t crc32_ieee(const uint8_t* data, size_t len);
// RFC4648 base64（带 '=' 填充）。
std::string base64_encode(const uint8_t* data, size_t size);
// 严格解码：长度为 4 的倍数，'=' 仅允许结尾 0-2 个，非法字符拒绝。
bool base64_decode(const std::string& in, std::vector<uint8_t>& out);

// ---- 个人仓库段编解码 ----

// v3 编码为 warehouseBlob：u16 count + 每项（u16 suffixLen | suffix | u32 dataLen | u8 flags | data）。
// **空列表编码为空 vector（size 0）**：保证无仓库时 bundle 的 checksum 与旧版逐字节一致，
// 且 warehouse 段长度字段为 0（不引入任何额外摘要输入）。
std::vector<uint8_t> encode_warehouse(const std::vector<WarehouseFile>& files);
// v3 解码：size==0 成功且 out 为空；否则 size>=2，逐项校验 suffixLen/dataLen/flags/边界与后缀
// 合法性，任何越界、未知 flags 位或不合法返回 false（fail-closed）。
bool decode_warehouse(const uint8_t* data, size_t size, std::vector<WarehouseFile>& out);
// v2 兼容编码/解码（无 flags 字节）；仅用于构造/解析旧 v2 备份，解码结果 flags 恒为 0。
std::vector<uint8_t> encode_warehouse_v2(const std::vector<WarehouseFile>& files);
bool decode_warehouse_v2(const uint8_t* data, size_t size, std::vector<WarehouseFile>& out);
// 合法后缀：长度 5..64、`.wh4-` 开头、字符仅 ASCII 字母数字与 `.`/`-`、不含 `..`。
// （`.wh4-` 与 `.bak` 等固定字面量含 hex 之外的 w/h/k，故白名单放宽到字母数字，仍拒绝
// 路径分隔符与遍历序列。）
bool valid_warehouse_suffix(const std::string& s);

// 导出前容量校验：数量 ≤ kMaxWarehouseFiles、suffix 合法、单项 ≤ kMaxWarehouseDataBytes、
// 编码后 blob ≤ kMaxWarehouseBlobBytes。失败返回 false 并写入固定错误串：
// "warehouse limit exceeded"（数量/总量）、"warehouse file too large"（单项）、
// "warehouse name invalid"（suffix 非法）。
bool validate_warehouse(const std::vector<WarehouseFile>& files, std::string& error);

// ---- C18Q 伴生段编解码（v5）----

// 合法 prefix 文件名：长度 1..kMaxC18QPrefixNameBytes、字符仅 [A-Za-z0-9._-]
//（白名单同时排除路径分隔符）、不含 ".."、以 ".dat" 或 ".bind" 结尾。
bool valid_c18q_prefix_name(const std::string& name);

// 导出前容量/一致性校验：managed=false 时三段必须全空；managed=true 时 i4sum/gems/
// 单个 prefix 文件 ≤ kMaxC18QFileBytes、prefix 数量 ≤ kMaxC18QPrefixFiles、name 合法
// 且不重复。失败返回 false。
bool validate_c18q_companions(const C18QCompanions& c18q);

// v5 编码为 C18Q 段原始字节（flags..prefix，含 reserved）。校验失败返回空 vector；
// 成功结果最小 16 字节（managed=false 时为 flags=0 + reserved + 三个空段长度的固定结构）。
// 导出侧应先编码一次，把结果同时传给 compute_checksum 与 build_bundle，保证
// checksum 与 bundle 内段字节逐字节一致。
std::vector<uint8_t> encode_c18q_companions(const C18QCompanions& c18q);

// v5 解码：越界、reserved 非 0、未知 flags 位（合法值仅 0 与三位全置）、非法 name、
// 超限、重复 name、managed=false 却携带数据一律返回 false（fail-closed）。
// consumed 为 null 时段必须恰好占满 size；非 null 时允许段后存在其他内容
//（bundle 内 C18Q 段后跟 metaJson）并写出实际消费的字节数。
bool decode_c18q_companions(const uint8_t* data, size_t size, C18QCompanions& out,
                            size_t* consumed = nullptr);

// wh4 容器解密回调：buf 为可写副本（长度 len）、key 为设备密钥；返回 1 表示双校验和通过
// （本机密钥可解），0 表示不可用。与游戏 ENCRYPT_Process2(buf, len, mode=1, key) 语义一致。
using WarehouseDecryptFn = int (*)(void* buf, int len, const char* key);
// wh4 容器加密回调：mode=0，就地写入 len+3 字节（写入需 len+3 容量）。返回 1 成功。
using WarehouseEncryptFn = int (*)(void* buf, int len, const char* key);

// 纯逻辑：判断一个 wh4 容器在本机是否可用（可解密）。
//   * data==nullptr 或 len<4 → false（解密长度 = len-3，低于 4 无有效负载）；
//   * key==nullptr 或 decrypt==nullptr → true（无法判定，放行以保持既有行为）；
//   * 否则把**完整容器**（len 字节，含尾部 3 字节 sum/seed/sum_plain）复制一份后调用
//     decrypt(copy, len-3, key) —— 回调等价于游戏 `ENCRYPT_Process2(buf, len-3, mode=1, key)`，
//     它必须能读到 buf[len-3 .. len) 的尾部字节做双重校验；**截断缓冲会导致必然失败**。
//     返回是否 == 1；原 buffer 不被修改。
bool warehouse_blob_decryptable(const uint8_t* data, size_t len, const char* key,
                                WarehouseDecryptFn decrypt);

// ---- wh4 明文 → 目标槽重加密（v3 flags=1 导入路径）----

// wh4 明文布局（docs/reference/game/save.md §1.1）：+0x00 "WH4JRN01"、+0x14 u32 槽位号（小端）、
// +0x38 u64 FNV-1a 64 完整性校验值（小端）。+0x14 可改写，但**必须同步重算 +0x38**，
// 否则游戏校验失败被拒（真机 A/B 实证：只改槽不重算 → 进档 SIGSEGV）。
constexpr char kWh4PlainMagic[] = "WH4JRN01";       // 含结尾 NUL，有效 8 字节
constexpr size_t kWh4PlainSlotOffset = 0x14;
constexpr size_t kWh4HashOffset = 0x38;        // 完整性校验值所在（u64 小端）
constexpr size_t kWh4HashBodyStart = 0x40;     // 校验覆盖：+0x00..0x38 与 +0x40..len（跳 +0x38..0x40 自身）
constexpr size_t kWh4PlainMinBytes = kWh4HashBodyStart;  // 至少覆盖到校验字段之后

// FNV-1a 64 参数（反汇编证据：隐藏段 0x40a4-0x410c 立即数 + 两段循环 + cmp/FAIL）。
constexpr uint64_t kWh4FnvOffsetBasis = 0xCBF29CE484222325ull;
constexpr uint64_t kWh4FnvPrime = 0x100000001B3ull;

// 纯逻辑：计算 wh4 明文完整性校验值（FNV-1a 64，覆盖 +0x00..0x38 与 +0x40..len）。
// plain.size() < 0x40 时返回 0（调用方判为 kBadPlain）。
uint64_t warehouse_plain_integrity_hash(const std::vector<uint8_t>& plain);
// 把校验值写入 plain[0x38..0x40)（小端）；plain.size() < 0x40 时不动作。
void warehouse_plain_write_integrity_hash(std::vector<uint8_t>& plain);

enum class WarehouseReencryptStatus : uint8_t {
    kOk = 0,
    kNoKey,            // 缺 key 或缺加密/解密函数 → 失败
    kBadPlain,         // 明文长度不足/槽位非法 → 失败
    kRoundtripFailed,  // 加密后再解密自检失败 → 失败
};

const char* warehouse_reencrypt_status_name(WarehouseReencryptStatus s);

// 纯逻辑（host 可测）：改写明文 +0x14 为目标 slot（小端 u32）→ 重算并写 +0x38 →
// encrypt(mode=0)（就地，需 len+3 容量）→ decrypt(mode=1) 往返自检：返回 1 且 +0x00 为 magic、
// +0x14 == slot、重算 hash == 存储于 +0x38 的值。成功时 out_cipher 为 len+3 密文；
// 失败时不写盘（out_cipher 保持为空）。明文长度 < 0x40 → kBadPlain。
WarehouseReencryptStatus warehouse_reencrypt_for_slot(
    const std::vector<uint8_t>& plain, int slot, const char* key,
    WarehouseEncryptFn encrypt, WarehouseDecryptFn decrypt,
    std::vector<uint8_t>& out_cipher);

// ---- 导出统一分离：剥离存档 block3 内嵌的 WH96v002 仓库段 ----

// 段头为 ASCII "WH96v002"（8 字节），紧随其后 u32 段长（小端）；段总长 = 8 + 段长。
constexpr char kInlineWarehouseMagic[] = "WH96v002";

enum class InlineWarehouseStrip : uint8_t {
    kStripped = 0,   // 已剥离并重建块表
    kNoSegment,      // block3 内未找到 WH96v002 段
    kNotAtEnd,       // 找到段但未恰好结束于 block3 末尾（保守：不剥离）
    kMalformed,      // 块表/边界非法（保守：不剥离）
};

const char* inline_warehouse_strip_name(InlineWarehouseStrip s);

// 纯逻辑（host 可测）：在存档明文 block3 内定位 **最后一个** WH96v002 段，仅当该段恰好
// 结束于 block3 末尾时剥离；剥离后把各块按索引顺序重排为连续布局、重写块表项（offset_rel/len），
// plain 总长缩短。不满足保守规则时 plain 保持原样。
InlineWarehouseStrip warehouse_strip_inline_segment(std::vector<uint8_t>& plain);

// ---- 原版存档明文（非 bundle）主槽摘要 ----
//
// 明文块表：块 i 数据 = plain + 8 + u16(plain + 8 + i*4)；块 1 = Player，块 2 = CharacterInfo。
// 块 1 +0 为 i16 地图 id；块 2 +0 为 u8 count，随后 count 个 u16 记录偏移（相对块 2 基址），
// 记录 +0 u8 level、+1 i8 class_idx（SAVE_LoadCharacterInfoBlock / SAVE_LoadCharacter）。
// 两条函数都做完整边界校验；失败返回 false 且不改写出参（调用方保留既有元数据）。

// 解析块 1 +0 的地图 id（i16 小端）。
bool parse_plain_map_id(const std::vector<uint8_t>& plain, int& map_id);

// 解析块 2 第 0 条角色记录（主角）的等级与职业索引。
// 注意：不能用运行期槽结构代替——世界内槽结构可能指向当前受控佣兵或已释放对象，
// 与存档内主角不一致；导出/面板展示必须以此为准。
bool parse_plain_main_character(const std::vector<uint8_t>& plain, int& hero_level, int& class_idx);

// ---- bundle 组装与解析 ----

// metaJson（字段顺序遵循 Kotlin 历史实现，扁平数字/字符串；class_idx/class_name 追加，
// warehouse_count/warehouse_sha256 再追加；module_state>=0 时再追加该字段；旧备份缺失时走默认值）。
std::string build_meta_json(int source_slot, long long export_time_ms, int map_id, int hero_level,
                            int hero_index, int save_version, long long save_time,
                            const std::string& original_sha256, const std::string& module_sha256,
                            const std::string& checksum, int class_idx = -1,
                            const std::string& class_name = std::string(),
                            int warehouse_count = 0,
                            const std::string& warehouse_sha256 = std::string(),
                            int module_state = -1);

// 备份内容校验：v2 起为 sha256(plain ‖ module ‖ warehouse_blob)[0:12]（v2 引入仓库段时即如此，
// v3 只改段内编码）；v1 无仓库段，warehouse_blob 为空，等价于 sha256(plain ‖ module)[0:12]；
// v4 再追加 C18 normalized image blob；v5 最后追加 C18Q 伴生段原始字节。
std::string compute_checksum(uint16_t bundle_version, const std::vector<uint8_t>& plain,
                             const std::vector<uint8_t>& module,
                             const std::vector<uint8_t>& warehouse_blob,
                             const std::vector<uint8_t>& c18_native_bag_blob = {},
                             const std::vector<uint8_t>& c18q_blob = {});

// v5 组装：C18Q 伴生段位于 C18 image 段与 meta_json 之间（c18q 为 null 时写入
// flags=0 + 三个空段的固定 16 字节结构）。导出侧应先用 encode_c18q_companions()
// 编码并把同一结果传给 compute_checksum，保证 checksum 与段字节一致。
bool build_bundle(int source_slot, long long export_time_ms, const std::vector<uint8_t>& plain,
                  const std::vector<uint8_t>& module,
                  const std::vector<uint8_t>& warehouse_blob, const std::string& meta_json,
                  std::vector<uint8_t>& out,
                  const C18NativeBagImage* c18_native_bag = nullptr,
                  const C18QCompanions* c18q = nullptr);

// 逐段边界校验 + crc32 验证；失败返回 false（调用方跳过/报错）。
bool parse_bundle(const uint8_t* bytes, size_t size, ParsedBundle& out);

// BackupMeta JSON（字段顺序与 Kotlin BackupMeta.toJson 一致；字符串值做 JSON 转义）。
std::string entry_json(const Entry& e);

// JSON 字符串内容转义（不含首尾引号）；供文件名等非 entry 字段复用。
std::string json_escape(const std::string& value);

// 从解析结果取 meta：bundle 头提供 source_slot/export_time/size；
// metaJson 提供其余字段（缺省值与 Kotlin 一致）；checksum 以 metaJson 为权威、
// 文件名 `_([0-9a-f]{12}).qol.bak`（旧 `.qol_save` 兼容）后缀兜底。
void entry_from_bundle(const std::string& file_name, const ParsedBundle& p, Entry& out);

// ---- 极简扁平 JSON 字段提取器（值只有数字与带引号字符串）----

bool json_find_int(const std::string& json, const char* key, long long& out);
bool json_find_string(const std::string& json, const char* key, std::string& out);

// 严格读取 `slot` 字段：值必须是整数字面量（可选 '-' + 数字），token 后紧跟空白、','、'}' 或
// 字符串结尾，且取值在 0..2。小数/指数/十六进制/尾随字母/超出 int 或槽位范围一律拒绝，
// 避免 strtol 静默截断把越界请求放行到业务层。
bool json_find_slot(const std::string& json, int& out);

// ^[0-9a-f]{12}$
bool valid_checksum(const std::string& value);
// 从文件名后缀 `_([0-9a-f]{12}).qol.bak`（旧 `.qol_save` 兼容）提取 checksum。
bool extract_checksum_from_name(const std::string& file_name, std::string& out);

// 判定候选备份是否对应目标 checksum：以 bundle 内部 metaJson 的 `checksum` 字段为权威
//（parse_bundle 已通过 CRC32 门禁，该字段与文件内容一致）；metaJson 缺失该字段或其值
// 非法的旧备份，退回文件名 `_([0-9a-f]{12}).qol.bak`/`.qol_save` 后缀。file_name 为不含目录的目录项名。
// 目标 checksum 非法时直接返回 false。
bool bundle_matches_checksum(const std::string& file_name, const ParsedBundle& parsed,
                             const std::string& checksum);

}  // namespace save_backup
