// host 单测：wh4 相关纯逻辑层。
//   * v3 warehouseBlob 编解码（flags=0/1 混合、多文件、后缀校验）与 v2 旧编码兼容；
//   * parse_bundle 按 formatVersion 分派（v1-v4 保持兼容，v4 C18 段、v5 C18Q 段受 CRC/checksum 保护）；
//   * warehouse_blob_decryptable：合法/非法容器、len<4、回调 0/1、回调缺失放行；
//   * warehouse_reencrypt_for_slot：补 slot + 重加密 + 往返自检的决策（no key / bad plain /
//     roundtrip failed / ok），全部用可注入假加解密函数。
#include "plugins/save_backup/bundle.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    if (cond) ++g_pass; \
    else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

namespace {

using save_backup::WarehouseFile;

// ---------------- 假解密回调（warehouse_blob_decryptable） ----------------

struct DecryptStub {
    int ret = 1;
    int calls = 0;
    int last_len = -1;
    std::string last_key;
    std::vector<uint8_t> last_buf;
    uint8_t poke_value = 0xEE;
    int tail_byte = -1;  // buf[len]（紧邻解密长度之后的字节）——用于验证"完整容器"契约
};

DecryptStub g_stub;

int fake_decrypt(void* buf, int len, const char* key) {
    ++g_stub.calls;
    g_stub.last_len = len;
    g_stub.last_key = (key == nullptr) ? "" : key;
    auto* p = static_cast<uint8_t*>(buf);
    g_stub.last_buf.assign(p, p + (len > 0 ? len : 0));
    // 游戏 ENCRYPT_Process2(mode=1) 会读取 buf[len..len+3) 的尾部校验字节；这里读一个字节
    // 作为"容器未被截断"的可观测证据（调用方必须传完整容器）。
    g_stub.tail_byte = (len > 0) ? static_cast<int>(p[len]) : -1;
    if (len > 0) p[0] = g_stub.poke_value;  // 模拟就地解密
    return g_stub.ret;
}

constexpr const char* kKey = "device-key";

void reset_stub(int ret = 1) {
    g_stub = DecryptStub{};
    g_stub.ret = ret;
}

void test_blob_decryptable_too_short_or_null() {
    reset_stub();
    const uint8_t small[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(!save_backup::warehouse_blob_decryptable(nullptr, 10, kKey, &fake_decrypt));
    CHECK(!save_backup::warehouse_blob_decryptable(small, 0, kKey, &fake_decrypt));
    CHECK(!save_backup::warehouse_blob_decryptable(small, 1, kKey, &fake_decrypt));
    CHECK(!save_backup::warehouse_blob_decryptable(small, 2, kKey, &fake_decrypt));
    CHECK(!save_backup::warehouse_blob_decryptable(small, 3, kKey, &fake_decrypt));
    CHECK(g_stub.calls == 0);
}

void test_blob_decryptable_ok() {
    reset_stub(/*ret=*/1);
    const std::vector<uint8_t> blob = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
    CHECK(save_backup::warehouse_blob_decryptable(blob.data(), blob.size(), kKey, &fake_decrypt));
    CHECK(g_stub.calls == 1);
    CHECK(g_stub.last_len == static_cast<int>(blob.size()) - 3);
    CHECK(g_stub.last_key == kKey);
    CHECK(g_stub.last_buf == std::vector<uint8_t>({0x10, 0x20, 0x30, 0x40, 0x50}));
    CHECK(g_stub.tail_byte == 0x60);  // 完整容器契约：解密长度之后仍有尾部 3 字节
    CHECK(blob[0] == 0x10);  // 原 buffer 未被就地写入
}

void test_blob_decryptable_minimum() {
    reset_stub(/*ret=*/1);
    const std::vector<uint8_t> blob = {0xAB, 0xCD, 0xEF, 0x01};
    CHECK(save_backup::warehouse_blob_decryptable(blob.data(), blob.size(), kKey, &fake_decrypt));
    CHECK(g_stub.calls == 1);
    CHECK(g_stub.last_len == 1);
    CHECK(g_stub.tail_byte == 0xCD);  // 4 字节容器（payload 1 + 尾部 3）也不得被截断
}

void test_blob_decryptable_reject_and_missing() {
    reset_stub(/*ret=*/0);
    const std::vector<uint8_t> blob = {1, 2, 3, 4, 5, 6};
    CHECK(!save_backup::warehouse_blob_decryptable(blob.data(), blob.size(), kKey, &fake_decrypt));
    CHECK(g_stub.calls == 1);

    reset_stub(/*ret=*/-1);
    CHECK(!save_backup::warehouse_blob_decryptable(blob.data(), blob.size(), kKey, &fake_decrypt));

    reset_stub();
    CHECK(save_backup::warehouse_blob_decryptable(blob.data(), blob.size(), kKey, nullptr));
    CHECK(save_backup::warehouse_blob_decryptable(blob.data(), blob.size(), nullptr, &fake_decrypt));
    CHECK(g_stub.calls == 0);
}

// ---------------- v2/v3 warehouseBlob 编解码 ----------------

void test_warehouse_v3_roundtrip() {
    namespace sb = save_backup;
    WarehouseFile cipher_item;
    cipher_item.suffix = ".wh4-000001a043a2bba1";
    cipher_item.flags = 0;
    cipher_item.data = {0xDE, 0xAD, 0xBE, 0xEF};
    WarehouseFile plain_item;
    plain_item.suffix = ".wh4-000001a043a2bba1.bak";
    plain_item.flags = sb::kWarehouseFlagPlain;
    plain_item.data = {0x01, 0x02, 0x03, 0x04, 0x05};
    const std::vector<WarehouseFile> files = {cipher_item, plain_item};

    CHECK(sb::encode_warehouse({}).empty());
    const std::vector<uint8_t> blob = sb::encode_warehouse(files);
    CHECK(!blob.empty());

    std::vector<WarehouseFile> decoded;
    CHECK(sb::decode_warehouse(blob.data(), blob.size(), decoded));
    CHECK(decoded.size() == static_cast<size_t>(2));
    CHECK(decoded[0].suffix == cipher_item.suffix);
    CHECK(decoded[0].flags == 0);
    CHECK(decoded[0].data == cipher_item.data);
    CHECK(decoded[1].suffix == plain_item.suffix);
    CHECK(decoded[1].flags == sb::kWarehouseFlagPlain);
    CHECK(decoded[1].data == plain_item.data);

    // 未知 flags 位 fail-closed：把第二项 flags 改成 0x02 后解码失败。
    // 偏移 = count(2) + [suffixLen(2)+suffix0+dataLen(4)+flags(1)+data0] + suffixLen(2)+suffix1+dataLen(4)。
    std::vector<uint8_t> bad_flags = blob;
    const size_t plain_flags_off = 2 + 2 + cipher_item.suffix.size() + 4 + 1 +
                                   cipher_item.data.size() + 2 + plain_item.suffix.size() + 4;
    CHECK(plain_flags_off < bad_flags.size());
    bad_flags[plain_flags_off] = 0x02;
    std::vector<WarehouseFile> bad;
    CHECK(!sb::decode_warehouse(bad_flags.data(), bad_flags.size(), bad));
}

void test_warehouse_v2_legacy_encoding() {
    namespace sb = save_backup;
    WarehouseFile f0;
    f0.suffix = ".wh4-000001a043a2bba1";
    f0.data = {0x11, 0x22, 0x33, 0x44};
    WarehouseFile f1;
    f1.suffix = ".wh4-000001a043a2bba1.bak";
    f1.flags = sb::kWarehouseFlagPlain;  // v2 无 flags 段：该字段被忽略
    f1.data = {0x55, 0x66};

    const std::vector<uint8_t> v2_blob = sb::encode_warehouse_v2({f0, f1});
    CHECK(!v2_blob.empty());

    std::vector<WarehouseFile> v2_decoded;
    CHECK(sb::decode_warehouse_v2(v2_blob.data(), v2_blob.size(), v2_decoded));
    CHECK(v2_decoded.size() == static_cast<size_t>(2));
    CHECK(v2_decoded[0].data == f0.data);
    CHECK(v2_decoded[0].flags == 0);
    CHECK(v2_decoded[1].data == f1.data);
    CHECK(v2_decoded[1].flags == 0);  // v2 无 flags：解码后恒 0

    // v2 blob 不得被 v3 解码器误读（v3 会多读 1 字节 flags 导致越界/错位）。
    std::vector<WarehouseFile> misread;
    CHECK(!save_backup::decode_warehouse(v2_blob.data(), v2_blob.size(), misread));
}

// ---------------- parse_bundle 版本分派 ----------------

void put_be16(std::vector<uint8_t>& o, uint16_t v) {
    o.push_back(static_cast<uint8_t>(v >> 8));
    o.push_back(static_cast<uint8_t>(v));
}

void put_be32(std::vector<uint8_t>& o, uint32_t v) {
    o.push_back(static_cast<uint8_t>(v >> 24));
    o.push_back(static_cast<uint8_t>(v >> 16));
    o.push_back(static_cast<uint8_t>(v >> 8));
    o.push_back(static_cast<uint8_t>(v));
}

void put_c18_le32(std::vector<uint8_t>& o, uint32_t v) {
    o.push_back(static_cast<uint8_t>(v));
    o.push_back(static_cast<uint8_t>(v >> 8));
    o.push_back(static_cast<uint8_t>(v >> 16));
    o.push_back(static_cast<uint8_t>(v >> 24));
}

std::vector<uint8_t> make_c18_file(uint32_t count, int slot, uint8_t fill,
                                   uint8_t reserved0 = 0, uint8_t reserved1 = 0,
                                   uint8_t reserved2 = 0) {
    std::vector<uint8_t> bytes;
    const char magic[] = "C18BAG01";
    bytes.insert(bytes.end(), magic, magic + 8);
    put_c18_le32(bytes, 1);
    put_c18_le32(bytes, count);
    bytes.insert(bytes.end(), {reserved0, reserved1, reserved2});
    bytes.push_back(static_cast<uint8_t>(slot + 1));
    bytes.insert(bytes.end(), static_cast<size_t>(count) * save_backup::kC18NativeBagRecordBytes,
                  fill);
    return bytes;
}

std::vector<uint8_t> make_bundle(uint16_t version, const std::vector<uint8_t>& orig,
                                 const std::vector<uint8_t>& module,
                                 const std::vector<uint8_t>& wh_blob, const std::string& meta) {
    std::vector<uint8_t> b;
    put_be32(b, save_backup::kBundleMagic);
    put_be16(b, version);
    b.push_back(0);  // source_slot
    b.push_back(0);
    b.push_back(0);
    b.push_back(0);
    for (int i = 7; i >= 0; --i) b.push_back(0);  // exportTimeMs
    put_be32(b, static_cast<uint32_t>(orig.size()));
    b.insert(b.end(), orig.begin(), orig.end());
    put_be32(b, static_cast<uint32_t>(module.size()));
    b.insert(b.end(), module.begin(), module.end());
    put_be32(b, static_cast<uint32_t>(wh_blob.size()));
    b.insert(b.end(), wh_blob.begin(), wh_blob.end());
    if (version >= save_backup::kBundleVersionV4) put_be32(b, 0);  // 空 C18 段长度
    if (version >= save_backup::kBundleVersion) {
        // v5 C18Q 伴生段固定空结构：flags=0 + reserved[3] + 三个空段长度。
        b.insert(b.end(), 16, 0);
    }
    put_be16(b, static_cast<uint16_t>(meta.size()));
    b.insert(b.end(), meta.begin(), meta.end());
    put_be32(b, save_backup::crc32_ieee(b.data(), b.size()));
    return b;
}

std::vector<uint8_t> make_v1_bundle(const std::vector<uint8_t>& orig,
                                   const std::vector<uint8_t>& module,
                                   const std::string& meta) {
    std::vector<uint8_t> b;
    put_be32(b, save_backup::kBundleMagic);
    put_be16(b, save_backup::kBundleVersionV1);
    b.push_back(0);
    b.push_back(0);
    b.push_back(0);
    b.push_back(0);
    for (int i = 7; i >= 0; --i) b.push_back(0);
    put_be32(b, static_cast<uint32_t>(orig.size()));
    b.insert(b.end(), orig.begin(), orig.end());
    put_be32(b, static_cast<uint32_t>(module.size()));
    b.insert(b.end(), module.begin(), module.end());
    put_be16(b, static_cast<uint16_t>(meta.size()));
    b.insert(b.end(), meta.begin(), meta.end());
    put_be32(b, save_backup::crc32_ieee(b.data(), b.size()));
    return b;
}

// SB-03：orig_plain 不足 14 字节（头 8 + 块表 +8/+12）一律视为损坏，v1-v4 均拒绝。
void test_parse_bundle_rejects_short_orig_plain() {
    namespace sb = save_backup;
    const std::string meta = "{\"checksum\":\"001122334455\"}";
    for (size_t len : {size_t(8), size_t(10), size_t(13)}) {
        const std::vector<uint8_t> orig(len, 0x11);
        const std::vector<uint8_t> v1 = make_v1_bundle(orig, {}, meta);
        sb::ParsedBundle parsed;
        CHECK(!sb::parse_bundle(v1.data(), v1.size(), parsed));
        for (uint16_t version : {sb::kBundleVersionV2, sb::kBundleVersionV3,
                                 sb::kBundleVersion}) {
            const std::vector<uint8_t> bound = make_bundle(version, orig, {}, {}, meta);
            sb::ParsedBundle parsed_bound;
            CHECK(!sb::parse_bundle(bound.data(), bound.size(), parsed_bound));
        }
    }
    // 14 字节是下限：四版本都能正常解析。
    const std::vector<uint8_t> minimum(14, 0x22);
    const std::vector<uint8_t> v1_ok = make_v1_bundle(minimum, {}, meta);
    sb::ParsedBundle parsed_v1;
    CHECK(sb::parse_bundle(v1_ok.data(), v1_ok.size(), parsed_v1));
    CHECK(parsed_v1.orig_plain == minimum);
    for (uint16_t version : {sb::kBundleVersionV2, sb::kBundleVersionV3,
                             sb::kBundleVersion}) {
        const std::vector<uint8_t> ok = make_bundle(version, minimum, {}, {}, meta);
        sb::ParsedBundle parsed_ok;
        CHECK(sb::parse_bundle(ok.data(), ok.size(), parsed_ok));
        CHECK(parsed_ok.orig_plain == minimum);
    }
}

// SB-06：warehouseBlob 内 suffix 重复会让写回阶段互相覆盖，解码必须 fail-closed。
void test_warehouse_duplicate_suffix_rejected() {
    namespace sb = save_backup;
    WarehouseFile first;
    first.suffix = ".wh4-000001a043a2bba1";
    first.data = {0x01};
    WarehouseFile duplicate = first;
    duplicate.data = {0x02};

    std::vector<WarehouseFile> out;
    const std::vector<uint8_t> blob = sb::encode_warehouse({first, duplicate});
    CHECK(!blob.empty());
    CHECK(!sb::decode_warehouse(blob.data(), blob.size(), out));
    const std::vector<uint8_t> blob_v2 = sb::encode_warehouse_v2({first, duplicate});
    CHECK(!sb::decode_warehouse_v2(blob_v2.data(), blob_v2.size(), out));

    std::vector<uint8_t> bundle;
    sb::build_bundle(0, 1, std::vector<uint8_t>(16, 0), {}, blob, "{}", bundle);
    sb::ParsedBundle parsed;
    CHECK(!sb::parse_bundle(bundle.data(), bundle.size(), parsed));
}

// SB-09：导出前仓库容量校验（数量/单项/总量/suffix）。
void test_validate_warehouse() {
    namespace sb = save_backup;
    std::string error;

    // 数量上限 64：全部合法小文件 → 通过。
    std::vector<WarehouseFile> allowed;
    for (int i = 0; i < 64; ++i) {
        WarehouseFile file;
        file.suffix = ".wh4-" + std::to_string(i);
        file.data = {static_cast<uint8_t>(i)};
        allowed.push_back(std::move(file));
    }
    CHECK(sb::validate_warehouse(allowed, error));
    CHECK(error.empty());

    // 65 个 → 数量超限。
    std::vector<WarehouseFile> too_many = allowed;
    WarehouseFile extra;
    extra.suffix = ".wh4-64";
    extra.data = {1};
    too_many.push_back(std::move(extra));
    CHECK(!sb::validate_warehouse(too_many, error));
    CHECK(error == "warehouse limit exceeded");

    // 单项 4 MiB + 1 → 单项超限。
    std::vector<WarehouseFile> too_large(1);
    too_large[0].suffix = ".wh4-large";
    too_large[0].data.assign(sb::kMaxWarehouseDataBytes + 1, 0xAB);
    CHECK(!sb::validate_warehouse(too_large, error));
    CHECK(error == "warehouse file too large");

    // 3 × 3 MiB：单项均合法，编码后 9 MiB > kMaxWarehouseBlobBytes → 总量超限。
    std::vector<WarehouseFile> too_much_total;
    for (int i = 0; i < 3; ++i) {
        WarehouseFile file;
        file.suffix = ".wh4-total" + std::to_string(i);
        file.data.assign(3 * 1024 * 1024, static_cast<uint8_t>(i));
        too_much_total.push_back(std::move(file));
    }
    CHECK(!sb::validate_warehouse(too_much_total, error));
    CHECK(error == "warehouse limit exceeded");

    // suffix 不在 `.wh4-` 白名单内 → 名称非法。
    std::vector<WarehouseFile> bad_name(1);
    bad_name[0].suffix = ".evil";
    bad_name[0].data = {1};
    CHECK(!sb::validate_warehouse(bad_name, error));
    CHECK(error == "warehouse name invalid");
}

// SB-12：v2 起即覆盖 warehouse blob；v1 无仓库段（空 blob 等价）；v4 增加 C18 image 覆盖。
void test_compute_checksum() {
    namespace sb = save_backup;
    WarehouseFile a;
    a.suffix = ".wh4-000001a043a2bba1";
    a.data = {0x01, 0x02};
    WarehouseFile b = a;
    b.data = {0x03, 0x04};
    const std::vector<uint8_t> blob_a = sb::encode_warehouse({a});
    const std::vector<uint8_t> blob_b = sb::encode_warehouse({b});
    const std::vector<uint8_t> plain = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
    const std::vector<uint8_t> module = {0x4D, 0x53};

    // v3：warehouse blob 参与，内容不同 → checksum 不同。
    const std::string v3_a = sb::compute_checksum(sb::kBundleVersionV3, plain, module, blob_a);
    const std::string v3_b = sb::compute_checksum(sb::kBundleVersionV3, plain, module, blob_b);
    CHECK(v3_a != v3_b);
    std::vector<uint8_t> expected = module;
    expected.insert(expected.end(), blob_a.begin(), blob_a.end());
    CHECK(v3_a == sb::sha256_hex(plain, expected).substr(0, 12));
    const std::vector<uint8_t> c18_a{1, 2, 3};
    const std::vector<uint8_t> c18_b{1, 2, 4};
    CHECK(sb::compute_checksum(sb::kBundleVersion, plain, module, blob_a, c18_a) !=
          sb::compute_checksum(sb::kBundleVersion, plain, module, blob_a, c18_b));
    // v2 引入仓库段时已覆盖 blob，与 v3 同口径；v1 无仓库段，空 blob 即旧公式。
    CHECK(sb::compute_checksum(sb::kBundleVersionV2, plain, module, blob_a) !=
          sb::compute_checksum(sb::kBundleVersionV2, plain, module, blob_b));
    CHECK(sb::compute_checksum(sb::kBundleVersionV2, plain, module, blob_a) == v3_a);
    CHECK(sb::compute_checksum(sb::kBundleVersionV1, plain, module, {}) ==
          sb::sha256_hex(plain, module).substr(0, 12));

    // parse_bundle 保留版本与原始 blob。
    std::vector<uint8_t> bundle;
    sb::build_bundle(1, 123, plain, module, blob_a, "{}", bundle);
    sb::ParsedBundle parsed;
    CHECK(sb::parse_bundle(bundle.data(), bundle.size(), parsed));
    CHECK(parsed.bundle_version == sb::kBundleVersion);
    CHECK(parsed.warehouse_blob == blob_a);

    // metaJson 显式 module_state；缺省（-1）不写。
    const std::string with_state =
        sb::build_meta_json(0, 1, 1, 1, 0, 5, 0, "", "", "001122334455", -1, "", 0, "", 1);
    CHECK(with_state.find("\"module_state\":1") != std::string::npos);
    const std::string without_state =
        sb::build_meta_json(0, 1, 1, 1, 0, 5, 0, "", "", "001122334455");
    CHECK(without_state.find("module_state") == std::string::npos);
}

void test_parse_bundle_version_dispatch() {
    namespace sb = save_backup;
    WarehouseFile f0;
    f0.suffix = ".wh4-000001a043a2bba1";
    f0.flags = sb::kWarehouseFlagPlain;
    f0.data = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    const std::vector<uint8_t> orig = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
    const std::string meta = "{\"checksum\":\"001122334455\"}";

    // v4 历史段布局：make_bundle 写 C18 长度、无 C18Q 段；warehouse flags 完整保留。
    const std::vector<uint8_t> v4 = make_bundle(
        sb::kBundleVersionV4, orig, {}, sb::encode_warehouse({f0}), meta);
    sb::ParsedBundle parsed_v4;
    CHECK(sb::parse_bundle(v4.data(), v4.size(), parsed_v4));
    CHECK(parsed_v4.bundle_version == sb::kBundleVersionV4);
    CHECK(parsed_v4.has_warehouse);
    CHECK(parsed_v4.warehouse.size() == static_cast<size_t>(1));
    CHECK(parsed_v4.warehouse[0].flags == sb::kWarehouseFlagPlain);
    CHECK(parsed_v4.warehouse[0].data == f0.data);
    CHECK(!parsed_v4.c18q_managed);
    CHECK(parsed_v4.c18q_blob.empty());

    // v5 bundle（当前版本）：build_bundle 写出 canonical 空 C18Q 段。
    std::vector<uint8_t> v5;
    sb::build_bundle(1, 123, orig, {}, sb::encode_warehouse({f0}), meta, v5);
    sb::ParsedBundle parsed_v5;
    CHECK(sb::parse_bundle(v5.data(), v5.size(), parsed_v5));
    CHECK(parsed_v5.bundle_version == sb::kBundleVersion);
    CHECK(parsed_v5.has_warehouse);
    CHECK(parsed_v5.warehouse.size() == static_cast<size_t>(1));
    CHECK(parsed_v5.warehouse[0].flags == sb::kWarehouseFlagPlain);
    CHECK(!parsed_v5.c18q_managed);
    CHECK(!parsed_v5.has_c18q_i4sum && !parsed_v5.has_c18q_gems);
    CHECK(parsed_v5.c18q_i4sum.empty() && parsed_v5.c18q_gems.empty());
    CHECK(parsed_v5.c18q_prefix.empty());
    CHECK(parsed_v5.c18q_blob.size() == static_cast<size_t>(16));

    // v3 历史段布局：有 warehouse，但没有 v4 的 C18 长度字段。
    const std::vector<uint8_t> v3 = make_bundle(
        sb::kBundleVersionV3, orig, {}, sb::encode_warehouse({f0}), meta);
    sb::ParsedBundle parsed_v3;
    CHECK(sb::parse_bundle(v3.data(), v3.size(), parsed_v3));
    CHECK(parsed_v3.bundle_version == sb::kBundleVersionV3);
    CHECK(parsed_v3.has_warehouse && !parsed_v3.has_c18_native_bag);
    CHECK(parsed_v3.warehouse[0].flags == sb::kWarehouseFlagPlain);

    // v2 bundle：旧编码（无 flags），parse 成功且 flags 恒 0（不得走 v3 解码器）。
    std::vector<uint8_t> v2 =
        make_bundle(sb::kBundleVersionV2, orig, {}, sb::encode_warehouse_v2({f0}), meta);
    sb::ParsedBundle parsed_v2;
    CHECK(sb::parse_bundle(v2.data(), v2.size(), parsed_v2));
    CHECK(parsed_v2.has_warehouse);
    CHECK(parsed_v2.warehouse.size() == static_cast<size_t>(1));
    CHECK(parsed_v2.warehouse[0].flags == 0);
    CHECK(parsed_v2.warehouse[0].suffix == f0.suffix);
    CHECK(parsed_v2.warehouse[0].data == f0.data);
    CHECK(parsed_v2.orig_plain == orig);

    // v1 bundle：无仓库段，has_warehouse=false。
    std::vector<uint8_t> v1;
    put_be32(v1, sb::kBundleMagic);
    put_be16(v1, sb::kBundleVersionV1);
    v1.push_back(0);
    v1.push_back(0);
    v1.push_back(0);
    v1.push_back(0);
    for (int i = 7; i >= 0; --i) v1.push_back(0);
    put_be32(v1, static_cast<uint32_t>(orig.size()));
    v1.insert(v1.end(), orig.begin(), orig.end());
    put_be32(v1, 0);
    put_be16(v1, static_cast<uint16_t>(meta.size()));
    v1.insert(v1.end(), meta.begin(), meta.end());
    put_be32(v1, sb::crc32_ieee(v1.data(), v1.size()));
    sb::ParsedBundle parsed_v1;
    CHECK(sb::parse_bundle(v1.data(), v1.size(), parsed_v1));
    CHECK(!parsed_v1.has_warehouse);
    CHECK(parsed_v1.warehouse.empty());
}

// ---------------- C18Q 伴生段（v5） ----------------

// 构造 v5 bundle：C18 段为空，C18Q 段字节由调用方给定（可注入畸形数据）。
std::vector<uint8_t> make_v5_bundle(const std::vector<uint8_t>& orig,
                                    const std::vector<uint8_t>& module,
                                    const std::vector<uint8_t>& wh_blob,
                                    const std::vector<uint8_t>& c18q_blob,
                                    const std::string& meta) {
    std::vector<uint8_t> b;
    put_be32(b, save_backup::kBundleMagic);
    put_be16(b, save_backup::kBundleVersion);
    b.push_back(0);  // source_slot
    b.push_back(0);
    b.push_back(0);
    b.push_back(0);
    for (int i = 7; i >= 0; --i) b.push_back(0);  // exportTimeMs
    put_be32(b, static_cast<uint32_t>(orig.size()));
    b.insert(b.end(), orig.begin(), orig.end());
    put_be32(b, static_cast<uint32_t>(module.size()));
    b.insert(b.end(), module.begin(), module.end());
    put_be32(b, static_cast<uint32_t>(wh_blob.size()));
    b.insert(b.end(), wh_blob.begin(), wh_blob.end());
    put_be32(b, 0);  // v4 C18 段为空
    b.insert(b.end(), c18q_blob.begin(), c18q_blob.end());
    put_be16(b, static_cast<uint16_t>(meta.size()));
    b.insert(b.end(), meta.begin(), meta.end());
    put_be32(b, save_backup::crc32_ieee(b.data(), b.size()));
    return b;
}

// prefix 文件名白名单：后缀、字符、长度、".."/路径分隔符拒绝。
void test_c18q_prefix_name_rules() {
    namespace sb = save_backup;
    CHECK(sb::valid_c18q_prefix_name("prefix1.dat"));
    CHECK(sb::valid_c18q_prefix_name(".a.dat"));
    CHECK(sb::valid_c18q_prefix_name(".b.dat"));
    CHECK(sb::valid_c18q_prefix_name(".c3.dat"));
    CHECK(sb::valid_c18q_prefix_name(".a.bind"));
    CHECK(sb::valid_c18q_prefix_name("a-b_c9.bind"));
    std::string max_name(60, 'x');
    max_name += ".dat";  // 恰好 64 字节（上限内）
    CHECK(max_name.size() == sb::kMaxC18QPrefixNameBytes);
    CHECK(sb::valid_c18q_prefix_name(max_name));
    std::string too_long(61, 'x');
    too_long += ".dat";
    CHECK(too_long.size() == sb::kMaxC18QPrefixNameBytes + 1);
    CHECK(!sb::valid_c18q_prefix_name(too_long));
    CHECK(!sb::valid_c18q_prefix_name(""));
    CHECK(!sb::valid_c18q_prefix_name("prefix1.txt"));     // 后缀不在白名单
    CHECK(!sb::valid_c18q_prefix_name("prefix.DAT"));      // 后缀大小写敏感
    CHECK(!sb::valid_c18q_prefix_name("a/b.dat"));         // 路径分隔符
    CHECK(!sb::valid_c18q_prefix_name("..dat"));           // ".."
    CHECK(!sb::valid_c18q_prefix_name("a..dat"));
    CHECK(!sb::valid_c18q_prefix_name("prefix .dat"));     // 空格
    CHECK(!sb::valid_c18q_prefix_name("dat"));             // 缺后缀
    CHECK(!sb::valid_c18q_prefix_name(std::string("p.dat\x01", 7)));
}

// encode/decode 往返（含 managed=true 三段全空、consumed 模式）与导出前校验拒绝。
void test_c18q_codec_roundtrip_and_limits() {
    namespace sb = save_backup;
    // managed=false：canonical 16 字节空段，全零。
    const std::vector<uint8_t> empty_blob = sb::encode_c18q_companions(sb::C18QCompanions{});
    CHECK(empty_blob.size() == static_cast<size_t>(16));
    for (uint8_t byte : empty_blob) CHECK(byte == 0);
    sb::C18QCompanions empty_decoded;
    size_t consumed = 0;
    CHECK(sb::decode_c18q_companions(empty_blob.data(), empty_blob.size(), empty_decoded));
    CHECK(!empty_decoded.managed);
    CHECK(sb::decode_c18q_companions(empty_blob.data(), empty_blob.size(), empty_decoded,
                                     &consumed));
    CHECK(consumed == empty_blob.size());

    // managed=true 三段非空（prefix 允许 0 字节 data）：往返一致，再编码逐字节一致。
    sb::C18QCompanions cq;
    cq.managed = true;
    cq.has_i4sum = true;
    cq.i4sum = {1, 2, 3, 0xFF};
    cq.has_gems = true;
    cq.gems = {9, 8};
    sb::C18QCompanionFile f0;
    f0.name = "prefix1.dat";
    f0.data = {0xDE, 0xAD, 0xBE, 0xEF};
    sb::C18QCompanionFile f1;
    f1.name = ".a.bind";  // 0 字节 data
    cq.prefix = {f0, f1};
    const std::vector<uint8_t> blob = sb::encode_c18q_companions(cq);
    CHECK(blob.size() >= static_cast<size_t>(16));
    sb::C18QCompanions decoded;
    CHECK(sb::decode_c18q_companions(blob.data(), blob.size(), decoded, &consumed));
    CHECK(consumed == blob.size());
    CHECK(decoded.managed);
    CHECK(decoded.has_i4sum && decoded.i4sum == cq.i4sum);
    CHECK(decoded.has_gems && decoded.gems == cq.gems);
    CHECK(decoded.prefix.size() == static_cast<size_t>(2));
    CHECK(decoded.prefix[0].name == f0.name && decoded.prefix[0].data == f0.data);
    CHECK(decoded.prefix[1].name == f1.name && decoded.prefix[1].data.empty());
    CHECK(sb::encode_c18q_companions(decoded) == blob);

    // consumed 模式允许尾部多余字节且只消费段本身；无 consumed 模式拒绝尾随字节。
    std::vector<uint8_t> with_tail = blob;
    with_tail.push_back(0xAA);
    sb::C18QCompanions tail_decoded;
    CHECK(sb::decode_c18q_companions(with_tail.data(), with_tail.size(), tail_decoded,
                                     &consumed));
    CHECK(consumed == blob.size());
    CHECK(!sb::decode_c18q_companions(with_tail.data(), with_tail.size(), tail_decoded));

    // managed=true 但三段全空：仍能往返（接管语义不要求有文件）。
    sb::C18QCompanions managed_empty;
    managed_empty.managed = true;
    const std::vector<uint8_t> managed_blob = sb::encode_c18q_companions(managed_empty);
    CHECK(managed_blob.size() == static_cast<size_t>(16));
    CHECK(managed_blob[0] == sb::kC18QFlagsManagedAll);
    sb::C18QCompanions managed_decoded;
    CHECK(sb::decode_c18q_companions(managed_blob.data(), managed_blob.size(), managed_decoded));
    CHECK(managed_decoded.managed);
    CHECK(!managed_decoded.has_i4sum && !managed_decoded.has_gems);
    CHECK(managed_decoded.prefix.empty());

    // 导出前校验拒绝（encode 返回空 vector）。
    sb::C18QCompanions unmanaged_with_data;
    unmanaged_with_data.i4sum = {1};
    CHECK(sb::encode_c18q_companions(unmanaged_with_data).empty());
    sb::C18QCompanions too_large_i4sum;
    too_large_i4sum.managed = true;
    too_large_i4sum.i4sum.assign(sb::kMaxC18QFileBytes + 1, 0);
    CHECK(sb::encode_c18q_companions(too_large_i4sum).empty());
    sb::C18QCompanions too_large_gems;
    too_large_gems.managed = true;
    too_large_gems.gems.assign(sb::kMaxC18QFileBytes + 1, 0);
    CHECK(sb::encode_c18q_companions(too_large_gems).empty());
    sb::C18QCompanions too_many_prefix;
    too_many_prefix.managed = true;
    for (size_t i = 0; i <= sb::kMaxC18QPrefixFiles; ++i) {
        sb::C18QCompanionFile f;
        f.name = "p" + std::to_string(i) + ".dat";
        too_many_prefix.prefix.push_back(std::move(f));
    }
    CHECK(too_many_prefix.prefix.size() == sb::kMaxC18QPrefixFiles + 1);
    CHECK(sb::encode_c18q_companions(too_many_prefix).empty());
    too_many_prefix.prefix.pop_back();  // 16 个在限内（名称互不相同）
    CHECK(sb::encode_c18q_companions(too_many_prefix).size() > static_cast<size_t>(16));
    sb::C18QCompanionFile bad_name;
    bad_name.name = "evil.txt";
    bad_name.data = {1};
    sb::C18QCompanions invalid_name;
    invalid_name.managed = true;
    invalid_name.prefix = {bad_name};
    CHECK(sb::encode_c18q_companions(invalid_name).empty());
    sb::C18QCompanionFile dup = f0;
    dup.data = {2};
    sb::C18QCompanions duplicates;
    duplicates.managed = true;
    duplicates.prefix = {f0, dup};
    CHECK(sb::encode_c18q_companions(duplicates).empty());
    // 单文件上限边界：恰好 4 MiB 可编码。
    sb::C18QCompanions max_i4sum;
    max_i4sum.managed = true;
    max_i4sum.has_i4sum = true;
    max_i4sum.i4sum.assign(sb::kMaxC18QFileBytes, 0xA5);
    CHECK(sb::encode_c18q_companions(max_i4sum).size() ==
          static_cast<size_t>(16) + sb::kMaxC18QFileBytes);
}

// decode fail-closed：截断、未知 flags 位、reserved 非 0、超限、非法/重复 name、
// managed=false 却携带数据。
void test_c18q_decode_fail_closed() {
    namespace sb = save_backup;
    sb::C18QCompanions cq;
    cq.managed = true;
    cq.has_i4sum = true;
    cq.i4sum = {1, 2};
    cq.has_gems = true;
    cq.gems = {3};
    sb::C18QCompanionFile f;
    f.name = "p1.dat";
    f.data = {4, 5};
    cq.prefix = {f};
    const std::vector<uint8_t> blob = sb::encode_c18q_companions(cq);
    CHECK(!blob.empty());
    sb::C18QCompanions out;

    // 段布局：flags(1)+rsvd(3)+i4sumLen(4)+i4sum(2)+gemsLen(4)+gems(1)+
    //         prefixCount(4)+nameLen(2)+name(6)+dataLen(4)+data(2) = 33 字节。
    CHECK(blob.size() == static_cast<size_t>(33));
    // 任意截断拒绝。
    for (size_t cut = 0; cut < blob.size(); ++cut) {
        CHECK(!sb::decode_c18q_companions(blob.data(), cut, out));
    }
    // 未知 flags 位（含单 bit）拒绝。
    for (const uint8_t flags : {uint8_t(1), uint8_t(2), uint8_t(3), uint8_t(4), uint8_t(5),
                                uint8_t(6), uint8_t(8), uint8_t(0xFF)}) {
        std::vector<uint8_t> bad = blob;
        bad[0] = flags;
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // reserved 非 0 拒绝。
    for (const size_t r : {size_t(1), size_t(2), size_t(3)}) {
        std::vector<uint8_t> bad = blob;
        bad[r] = 1;
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // i4sumLen 超限。
    {
        std::vector<uint8_t> bad = blob;
        bad[4] = 0xFF;
        bad[5] = 0xFF;
        bad[6] = 0xFF;
        bad[7] = 0xFF;
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // managed=false 却携带数据（flags 清 0）。
    {
        std::vector<uint8_t> bad = blob;
        bad[0] = 0;
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // prefixCount 超限（字节 [15..18]，最低字节在 18）。
    {
        std::vector<uint8_t> bad = blob;
        bad[18] = static_cast<uint8_t>(sb::kMaxC18QPrefixFiles + 1);
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // nameLen = 0。
    {
        std::vector<uint8_t> bad = blob;
        bad[19] = 0;
        bad[20] = 0;
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // nameLen > 64（字节 [19..20]，最低字节在 20）。
    {
        std::vector<uint8_t> bad = blob;
        bad[20] = static_cast<uint8_t>(sb::kMaxC18QPrefixNameBytes + 1);
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // name 含路径分隔符（'p' → '/'，name 起始字节 21）。
    {
        std::vector<uint8_t> bad = blob;
        bad[21] = '/';
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // dataLen = 4 MiB + 1（字节 [27..30]）。
    {
        std::vector<uint8_t> bad = blob;
        bad[27] = 0x00;
        bad[28] = 0x40;
        bad[29] = 0x00;
        bad[30] = 0x01;
        CHECK(!sb::decode_c18q_companions(bad.data(), bad.size(), out));
    }
    // 重复 name（手写字节，encode 端已拒绝重复）：decode 同口径拒绝。
    {
        std::vector<uint8_t> raw;
        raw.push_back(sb::kC18QFlagsManagedAll);
        raw.insert(raw.end(), 3, 0);
        auto put16 = [&raw](uint16_t v) {
            raw.push_back(static_cast<uint8_t>(v >> 8));
            raw.push_back(static_cast<uint8_t>(v));
        };
        auto put32 = [&raw](uint32_t v) {
            raw.push_back(static_cast<uint8_t>(v >> 24));
            raw.push_back(static_cast<uint8_t>(v >> 16));
            raw.push_back(static_cast<uint8_t>(v >> 8));
            raw.push_back(static_cast<uint8_t>(v));
        };
        put32(0);  // i4sum 空
        put32(0);  // gems 空
        put32(2);  // prefixCount=2
        for (int i = 0; i < 2; ++i) {
            put16(5);
            raw.insert(raw.end(), {'a', '.', 'd', 'a', 't'});
            put32(1);
            raw.push_back(0x01);
        }
        CHECK(!sb::decode_c18q_companions(raw.data(), raw.size(), out));
    }
}

// v5 bundle：带三段的 build→parse 往返、checksum 一致；managed=true 三段为空往返；
// v1-v4 checksum 口径不受 c18q blob 参数影响。
void test_c18q_bundle_roundtrip_and_checksum() {
    namespace sb = save_backup;
    const std::vector<uint8_t> plain = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
    const std::vector<uint8_t> module = {0x4D, 0x53};
    sb::C18QCompanions cq;
    cq.managed = true;
    cq.has_i4sum = true;
    cq.i4sum = {0x11, 0x22, 0x33};
    cq.has_gems = true;
    cq.gems.assign(16, 0xAB);
    sb::C18QCompanionFile f0;
    f0.name = "prefix2.dat";
    f0.data = {0x01, 0x02, 0x03};
    sb::C18QCompanionFile f1;
    f1.name = ".b.bind";
    f1.data = {0xFF};
    cq.prefix = {f0, f1};

    const std::vector<uint8_t> c18q_blob = sb::encode_c18q_companions(cq);
    CHECK(!c18q_blob.empty());
    const std::string checksum =
        sb::compute_checksum(sb::kBundleVersion, plain, module, {}, {}, c18q_blob);
    // v5 checksum 覆盖 C18Q 段：不含 c18q blob 的结果不同。
    CHECK(checksum != sb::compute_checksum(sb::kBundleVersion, plain, module, {}, {}));

    const std::string meta = "{\"checksum\":\"" + checksum + "\"}";
    std::vector<uint8_t> bundle;
    CHECK(sb::build_bundle(1, 123, plain, module, {}, meta, bundle, nullptr, &cq));
    sb::ParsedBundle parsed;
    CHECK(sb::parse_bundle(bundle.data(), bundle.size(), parsed));
    CHECK(parsed.bundle_version == sb::kBundleVersion);
    CHECK(parsed.c18q_managed);
    CHECK(parsed.has_c18q_i4sum && parsed.c18q_i4sum == cq.i4sum);
    CHECK(parsed.has_c18q_gems && parsed.c18q_gems == cq.gems);
    CHECK(parsed.c18q_prefix.size() == static_cast<size_t>(2));
    CHECK(parsed.c18q_prefix[0].name == f0.name && parsed.c18q_prefix[0].data == f0.data);
    CHECK(parsed.c18q_prefix[1].name == f1.name && parsed.c18q_prefix[1].data == f1.data);
    // parse 保存的原始段字节与导出编码一致 → checksum 往返一致。
    CHECK(parsed.c18q_blob == c18q_blob);
    std::string meta_checksum;
    CHECK(sb::json_find_string(parsed.meta_json, "checksum", meta_checksum));
    CHECK(meta_checksum ==
          sb::compute_checksum(parsed.bundle_version, parsed.orig_plain, parsed.module,
                               parsed.warehouse_blob, parsed.c18_native_bag_blob,
                               parsed.c18q_blob));

    // 非法伴生数据：build_bundle 返回 false 且不产出。
    sb::C18QCompanions invalid = cq;
    invalid.prefix[0].name = "evil.exe";
    std::vector<uint8_t> rejected;
    CHECK(!sb::build_bundle(1, 123, plain, module, {}, meta, rejected, nullptr, &invalid));
    CHECK(rejected.empty());

    // managed=true 但三段为空：仍能往返且 checksum 一致。
    sb::C18QCompanions managed_empty;
    managed_empty.managed = true;
    const std::vector<uint8_t> empty_managed_blob =
        sb::encode_c18q_companions(managed_empty);
    CHECK(empty_managed_blob.size() == static_cast<size_t>(16));
    const std::string ck2 =
        sb::compute_checksum(sb::kBundleVersion, plain, module, {}, {}, empty_managed_blob);
    std::vector<uint8_t> bundle2;
    CHECK(sb::build_bundle(2, 5, plain, module, {}, "{\"checksum\":\"" + ck2 + "\"}", bundle2,
                           nullptr, &managed_empty));
    sb::ParsedBundle parsed2;
    CHECK(sb::parse_bundle(bundle2.data(), bundle2.size(), parsed2));
    CHECK(parsed2.c18q_managed);
    CHECK(!parsed2.has_c18q_i4sum && !parsed2.has_c18q_gems && parsed2.c18q_prefix.empty());
    CHECK(sb::compute_checksum(parsed2.bundle_version, parsed2.orig_plain, parsed2.module,
                               parsed2.warehouse_blob, parsed2.c18_native_bag_blob,
                               parsed2.c18q_blob) == ck2);

    // 旧版本 checksum 口径不变：v4 只追加 C18 blob，c18q blob 参数被忽略。
    const std::vector<uint8_t> c18_a{1, 2, 3};
    CHECK(sb::compute_checksum(sb::kBundleVersionV4, plain, module, {}, c18_a, c18q_blob) ==
          sb::compute_checksum(sb::kBundleVersionV4, plain, module, {}, c18_a));
    // v4 公式逐字节核对：sha256(plain ‖ module ‖ wh ‖ c18)[0:12]。
    std::vector<uint8_t> expected = module;
    expected.insert(expected.end(), c18_a.begin(), c18_a.end());
    CHECK(sb::compute_checksum(sb::kBundleVersionV4, plain, module, {}, c18_a) ==
          sb::sha256_hex(plain, expected).substr(0, 12));
    // v1/v2/v3 忽略 c18q blob（此处以 v3 与 v1 复核）。
    CHECK(sb::compute_checksum(sb::kBundleVersionV3, plain, module, {}, {}, c18q_blob) ==
          sb::compute_checksum(sb::kBundleVersionV3, plain, module, {}));
    CHECK(sb::compute_checksum(sb::kBundleVersionV1, plain, module, {}, {}, c18q_blob) ==
          sb::sha256_hex(plain, module).substr(0, 12));
}

// v5 bundle 中的畸形 C18Q 段（CRC 已修正）fail-closed：未知 flags、超限、非法 name、截断。
void test_c18q_bundle_rejects_malformed() {
    namespace sb = save_backup;
    const std::vector<uint8_t> orig = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
    const std::string meta = "{\"checksum\":\"001122334455\"}";
    sb::C18QCompanions cq;
    cq.managed = true;
    cq.has_i4sum = true;
    cq.i4sum = {1, 2};
    sb::C18QCompanionFile f;
    f.name = "p1.dat";
    f.data = {4, 5};
    cq.prefix = {f};
    const std::vector<uint8_t> good = sb::encode_c18q_companions(cq);
    CHECK(!good.empty());
    // 段布局：flags(1)+rsvd(3)+i4sumLen(4)+i4sum(2)+gemsLen(4)+prefixCount(4)+
    //         nameLen(2)+name(6)+dataLen(4)+data(2) = 32 字节。
    CHECK(good.size() == static_cast<size_t>(32));
    const std::vector<uint8_t> bundle = make_v5_bundle(orig, {}, {}, good, meta);
    sb::ParsedBundle ok;
    CHECK(sb::parse_bundle(bundle.data(), bundle.size(), ok));

    auto rebuild = [&](const std::vector<uint8_t>& c18q) {
        return make_v5_bundle(orig, {}, {}, c18q, meta);
    };
    // 未知 flags 位。
    {
        std::vector<uint8_t> bad = good;
        bad[0] = 3;
        const std::vector<uint8_t> bytes = rebuild(bad);
        sb::ParsedBundle parsed;
        CHECK(!sb::parse_bundle(bytes.data(), bytes.size(), parsed));
    }
    // i4sumLen 巨大（越界）。
    {
        std::vector<uint8_t> bad = good;
        bad[4] = 0x7F;
        const std::vector<uint8_t> bytes = rebuild(bad);
        sb::ParsedBundle parsed;
        CHECK(!sb::parse_bundle(bytes.data(), bytes.size(), parsed));
    }
    // 非法 name（'/'，name 起始字节 20）。
    {
        std::vector<uint8_t> bad = good;
        bad[20] = '/';
        const std::vector<uint8_t> bytes = rebuild(bad);
        sb::ParsedBundle parsed;
        CHECK(!sb::parse_bundle(bytes.data(), bytes.size(), parsed));
    }
    // 截断 C18Q 段（去掉末字节 → dataLen 与实际不符）。
    {
        const std::vector<uint8_t> cut(good.begin(), good.end() - 1);
        const std::vector<uint8_t> bytes = rebuild(cut);
        sb::ParsedBundle parsed;
        CHECK(!sb::parse_bundle(bytes.data(), bytes.size(), parsed));
    }
    // v5 缺失 C18Q 段：直接拒绝（结构固定，不允许省略）。
    {
        const std::vector<uint8_t> bytes = make_v5_bundle(orig, {}, {}, {}, meta);
        sb::ParsedBundle parsed;
        CHECK(!sb::parse_bundle(bytes.data(), bytes.size(), parsed));
    }
}

void test_c18_native_bag_file_and_conversion() {
    namespace sb = save_backup;
    uint32_t count = 0;
    std::array<uint8_t, 3> header_reserved{};
    const std::array<uint8_t, 3> expected_reserved{0x91, 0x82, 0x73};
    std::vector<uint8_t> records;
    const std::vector<uint8_t> legacy_file =
        make_c18_file(sb::kC18NativeBagLegacyRecordCount, 1, 0xA5, 0x91, 0x82, 0x73);
    CHECK(sb::parse_c18_native_bag_file(legacy_file.data(), legacy_file.size(), 1,
                                        sb::kC18NativeBagLegacyRecordCount, false, count,
                                        header_reserved, records));
    CHECK(count == sb::kC18NativeBagLegacyRecordCount);
    CHECK(header_reserved == expected_reserved);
    CHECK(records.size() == sb::kC18NativeBagLegacyRecordCount * sb::kC18NativeBagRecordBytes);
    CHECK(!sb::parse_c18_native_bag_file(legacy_file.data(), legacy_file.size(), 1,
                                         sb::kC18NativeBagModernRecordCount, false, count,
                                         header_reserved, records));
    CHECK(!sb::parse_c18_native_bag_file(legacy_file.data(), legacy_file.size() - 1, 1,
                                         sb::kC18NativeBagLegacyRecordCount, false, count,
                                         header_reserved, records));
    std::vector<uint8_t> extra = legacy_file;
    extra.push_back(0);
    CHECK(!sb::parse_c18_native_bag_file(extra.data(), extra.size(), 1,
                                         sb::kC18NativeBagLegacyRecordCount, false, count,
                                         header_reserved, records));
    CHECK(!sb::parse_c18_native_bag_file(legacy_file.data(), legacy_file.size(), 0,
                                         sb::kC18NativeBagLegacyRecordCount, false, count,
                                         header_reserved, records));
    std::vector<uint8_t> bad_version = legacy_file;
    bad_version[8] = 2;
    CHECK(!sb::parse_c18_native_bag_file(bad_version.data(), bad_version.size(), 1,
                                         sb::kC18NativeBagLegacyRecordCount, false, count,
                                         header_reserved, records));
    CHECK(sb::parse_c18_native_bag_file(legacy_file.data(), legacy_file.size(), -1, 0, true,
                                        count, header_reserved, records));

    const std::vector<uint8_t> modern_file =
        make_c18_file(sb::kC18NativeBagModernRecordCount, 0, 0x3C);
    CHECK(sb::parse_c18_native_bag_file(modern_file.data(), modern_file.size(), 0,
                                        sb::kC18NativeBagModernRecordCount, false, count,
                                        header_reserved, records));
    CHECK(sb::parse_c18_native_bag_file(modern_file.data(), modern_file.size(), 0, 0, true,
                                        count, header_reserved, records));
    CHECK(count == sb::kC18NativeBagModernRecordCount);
    const std::vector<uint8_t> modern_records = records;
    std::vector<uint8_t> bad_magic = modern_file;
    bad_magic[0] ^= 1;
    CHECK(!sb::parse_c18_native_bag_file(bad_magic.data(), bad_magic.size(), 0, 0, true,
                                         count, header_reserved, records));

    sb::C18NativeBagImage modern;
    modern.source_version = "v586";
    modern.source_slot = 0;
    modern.record_count = sb::kC18NativeBagModernRecordCount;
    modern.header_reserved = {0x91, 0x82, 0x73};
    modern.records = modern_records;
    for (size_t i = 0; i < modern.record_count; ++i) {
        const auto begin = modern.records.begin() +
                           static_cast<std::ptrdiff_t>(i * sb::kC18NativeBagRecordBytes);
        std::fill(begin, begin + sb::kC18NativeBagRecordBytes, static_cast<uint8_t>(i + 1));
    }
    std::vector<uint8_t> padded;
    CHECK(sb::build_c18_native_bag_file(modern, sb::C18NativeBagLayout::kLegacy192, 2,
                                        padded));
    CHECK(padded.size() == sb::kC18NativeBagHeaderBytes +
                               sb::kC18NativeBagLegacyRecordCount * sb::kC18NativeBagRecordBytes);
    CHECK(padded[0x13] == 3);
    CHECK(padded[0x10] == 0x91 && padded[0x11] == 0x82 && padded[0x12] == 0x73);
    CHECK(padded[0x0c] == 0xC0 && padded[0x0d] == 0 && padded[0x0e] == 0 &&
          padded[0x0f] == 0);
    CHECK(std::equal(modern.records.begin(), modern.records.end(),
                     padded.begin() + sb::kC18NativeBagHeaderBytes));
    const size_t pad_begin = sb::kC18NativeBagHeaderBytes +
                             sb::kC18NativeBagModernRecordCount * sb::kC18NativeBagRecordBytes;
    CHECK(std::all_of(padded.begin() + static_cast<std::ptrdiff_t>(pad_begin), padded.end(),
                      [](uint8_t value) { return value == 0; }));

    sb::C18NativeBagImage legacy;
    legacy.source_version = "v520";
    legacy.source_slot = 0;
    legacy.record_count = sb::kC18NativeBagLegacyRecordCount;
    legacy.header_reserved = {0x31, 0x42, 0x53};
    legacy.records.resize(static_cast<size_t>(legacy.record_count) * sb::kC18NativeBagRecordBytes);
    for (size_t i = 0; i < legacy.record_count; ++i) {
        const auto begin = legacy.records.begin() +
                           static_cast<std::ptrdiff_t>(i * sb::kC18NativeBagRecordBytes);
        std::fill(begin, begin + sb::kC18NativeBagRecordBytes, static_cast<uint8_t>(i));
    }
    std::vector<uint8_t> truncated;
    CHECK(sb::build_c18_native_bag_file(legacy, sb::C18NativeBagLayout::kModern96, 1,
                                        truncated));
    CHECK(truncated.size() == sb::kC18NativeBagHeaderBytes +
                                  sb::kC18NativeBagModernRecordCount * sb::kC18NativeBagRecordBytes);
    CHECK(truncated[0x13] == 2);
    CHECK(truncated[0x10] == 0x31 && truncated[0x11] == 0x42 && truncated[0x12] == 0x53);
    CHECK(truncated[sb::kC18NativeBagHeaderBytes] == 0);
    const size_t last_kept = sb::kC18NativeBagHeaderBytes +
                             (sb::kC18NativeBagModernRecordCount - 1) * sb::kC18NativeBagRecordBytes;
    CHECK(truncated[last_kept] == 95);
    CHECK(truncated.size() < sb::kC18NativeBagHeaderBytes + legacy.records.size());

    std::vector<uint8_t> empty_record(64, 0);
    CHECK(sb::c18_native_bag_record_empty(empty_record.data(), empty_record.size()));
    empty_record[63] = 1;
    CHECK(sb::c18_native_bag_record_empty(empty_record.data(), empty_record.size()));
    empty_record[39] = 1;
    CHECK(!sb::c18_native_bag_record_empty(empty_record.data(), empty_record.size()));
}

void test_c18_native_bag_bundle_segment() {
    namespace sb = save_backup;
    sb::C18NativeBagImage image;
    image.source_version = "v520";
    image.source_slot = 1;
    image.record_count = sb::kC18NativeBagLegacyRecordCount;
    image.header_reserved = {0xA1, 0xB2, 0xC3};
    image.records.assign(static_cast<size_t>(image.record_count) * sb::kC18NativeBagRecordBytes,
                         0x5A);
    const std::vector<uint8_t> segment = sb::encode_c18_native_bag_image(image);
    CHECK(!segment.empty());
    sb::C18NativeBagImage decoded;
    CHECK(sb::decode_c18_native_bag_image(segment.data(), segment.size(), decoded));
    CHECK(decoded.source_version == image.source_version);
    CHECK(decoded.source_slot == image.source_slot);
    CHECK(decoded.record_count == image.record_count);
    CHECK(decoded.header_reserved == image.header_reserved);
    CHECK(decoded.records == image.records);
    // 首个 192 条版本（v507）之下全部无 native bag；v507-v520 为 192；v521+ 为 96。
    for (const char* legacy : {"v507", "v508", "v512", "v513", "v514", "v520"}) {
        CHECK(sb::c18_native_bag_layout(legacy) == sb::C18NativeBagLayout::kLegacy192);
    }
    CHECK(sb::c18_native_bag_layout("v521") == sb::C18NativeBagLayout::kModern96);
    CHECK(sb::c18_native_bag_layout("v586") == sb::C18NativeBagLayout::kModern96);
    CHECK(sb::c18_native_bag_layout("v588") == sb::C18NativeBagLayout::kModern96);
    CHECK(sb::c18_native_bag_layout("v600") == sb::C18NativeBagLayout::kModern96);
    CHECK(sb::c18_native_bag_layout("v0.2") == sb::C18NativeBagLayout::kUnsupported);
    CHECK(sb::c18_native_bag_layout("v0.38") == sb::C18NativeBagLayout::kUnsupported);
    CHECK(sb::c18_native_bag_layout("v506") == sb::C18NativeBagLayout::kUnsupported);
    CHECK(sb::c18_native_bag_layout("v1.3.2") == sb::C18NativeBagLayout::kUnsupported);
    CHECK(sb::c18_native_bag_layout("unrecognized") == sb::C18NativeBagLayout::kUnknown);

    const std::vector<uint8_t> plain(16, 0x33);
    std::vector<uint8_t> bundle;
    CHECK(sb::build_bundle(1, 7, plain, {}, {}, "{}", bundle, &image));
    sb::ParsedBundle parsed;
    CHECK(sb::parse_bundle(bundle.data(), bundle.size(), parsed));
    CHECK(parsed.bundle_version == sb::kBundleVersion);
    CHECK(parsed.has_c18_native_bag);
    CHECK(parsed.c18_native_bag_blob == segment);
    CHECK(parsed.c18_native_bag.records == image.records);
    CHECK(parsed.c18_native_bag.header_reserved == image.header_reserved);
    const std::string with_image = sb::compute_checksum(
        parsed.bundle_version, parsed.orig_plain, parsed.module, parsed.warehouse_blob,
        parsed.c18_native_bag_blob);
    const std::string without_image = sb::compute_checksum(
        parsed.bundle_version, parsed.orig_plain, parsed.module, parsed.warehouse_blob, {});
    CHECK(with_image != without_image);

    std::vector<uint8_t> converted;
    CHECK(sb::build_c18_native_bag_file(parsed.c18_native_bag,
                                        sb::C18NativeBagLayout::kModern96, 2, converted));
    CHECK(converted[0x10] == 0xA1 && converted[0x11] == 0xB2 && converted[0x12] == 0xC3);

    sb::C18NativeBagImage mismatched_image = image;
    mismatched_image.source_slot = 0;
    std::vector<uint8_t> mismatched_bundle;
    CHECK(!sb::build_bundle(1, 7, plain, {}, {}, "{}", mismatched_bundle,
                            &mismatched_image));
    CHECK(mismatched_bundle.empty());

    std::vector<uint8_t> inconsistent = bundle;
    const auto slot_label = std::search(inconsistent.begin(), inconsistent.end(),
                                        image.source_version.begin(), image.source_version.end());
    CHECK(slot_label != inconsistent.end());
    if (slot_label != inconsistent.end()) {
        *(slot_label + static_cast<std::ptrdiff_t>(image.source_version.size())) = 0;
        const size_t crc_offset = inconsistent.size() - 4;
        const uint32_t crc = sb::crc32_ieee(inconsistent.data(), crc_offset);
        inconsistent[crc_offset] = static_cast<uint8_t>(crc >> 24);
        inconsistent[crc_offset + 1] = static_cast<uint8_t>(crc >> 16);
        inconsistent[crc_offset + 2] = static_cast<uint8_t>(crc >> 8);
        inconsistent[crc_offset + 3] = static_cast<uint8_t>(crc);
    }
    sb::ParsedBundle inconsistent_parsed;
    CHECK(!sb::parse_bundle(inconsistent.data(), inconsistent.size(), inconsistent_parsed));

    std::vector<uint8_t> corrupt = bundle;
    const auto label = std::search(corrupt.begin(), corrupt.end(), image.source_version.begin(),
                                   image.source_version.end());
    CHECK(label != corrupt.end());
    if (label != corrupt.end()) *label ^= 1;
    sb::ParsedBundle ignored;
    CHECK(!sb::parse_bundle(corrupt.data(), corrupt.size(), ignored));
}

// ---------------- bundle_matches_checksum ----------------

void test_bundle_matches_checksum_internal_wins() {
    namespace sb = save_backup;
    const std::string ck = "001122334455";
    std::vector<uint8_t> v3;
    sb::build_bundle(2, 7, std::vector<uint8_t>(16, 0x33), {}, {},
                     "{\"checksum\":\"" + ck + "\"}", v3);
    sb::ParsedBundle parsed;
    CHECK(sb::parse_bundle(v3.data(), v3.size(), parsed));

    // 内部值命中：文件名无关——含浏览器重名后缀 `(1)`、或完全无 checksum 后缀都成立。
    CHECK(sb::bundle_matches_checksum("20260916-094238_s2_001122334455(1).qol_save", parsed, ck));
    CHECK(sb::bundle_matches_checksum("renamed.qol_save", parsed, ck));
    // 内部值不匹配：即使文件名恰好携带该 checksum 后缀也不得命中（内部值为权威）。
    CHECK(!sb::bundle_matches_checksum("20260101_s1_" + ck + ".qol_save", parsed, "ffffffffffff"));
    // 目标值非法 → 不命中。
    CHECK(!sb::bundle_matches_checksum("x.qol_save", parsed, "00112233445"));
}

void test_bundle_matches_checksum_name_fallback() {
    namespace sb = save_backup;
    const std::string ck = "001122334455";
    sb::ParsedBundle legacy;  // 旧备份形态：metaJson 无 checksum 字段
    legacy.meta_json = "{\"map_id\":1}";
    CHECK(sb::bundle_matches_checksum("20260101_s1_" + ck + ".qol_save", legacy, ck));
    CHECK(!sb::bundle_matches_checksum("20260101_s1.qol_save", legacy, ck));
    CHECK(!sb::bundle_matches_checksum("x.qol_save", legacy, ck));

    // metaJson 中 checksum 值非法 → 视为缺失，退回文件名。
    sb::ParsedBundle bad_inner;
    bad_inner.meta_json = "{\"checksum\":\"not-hex\"}";
    CHECK(sb::bundle_matches_checksum("20260101_s1_" + ck + ".qol_save", bad_inner, ck));
    CHECK(!sb::bundle_matches_checksum("20260101_s1.qol_save", bad_inner, ck));
}

// ---------------- warehouse_reencrypt_for_slot ----------------

enum class DecMode { kKeep, kFail, kBreakMagic, kBreakSlot, kBreakHash };
DecMode g_dec_mode = DecMode::kKeep;
int g_enc_calls = 0;
std::vector<uint8_t> g_enc_seen;  // 加密回调看到的 payload（含改写的 slot）

int reenc_encrypt(void* buf, int len, const char* key) {
    ++g_enc_calls;
    auto* p = static_cast<uint8_t*>(buf);
    g_enc_seen.assign(p, p + (len > 0 ? len : 0));
    p[len] = 0;
    p[len + 1] = 0;
    p[len + 2] = 0;
    return 1;
}

int reenc_decrypt(void* buf, int len, const char* key) {
    auto* p = static_cast<uint8_t*>(buf);
    if (g_dec_mode == DecMode::kFail) return 0;
    if (g_dec_mode == DecMode::kBreakMagic) p[0] = 0;
    if (g_dec_mode == DecMode::kBreakSlot) p[save_backup::kWh4PlainSlotOffset] = 0;
    if (g_dec_mode == DecMode::kBreakHash) p[save_backup::kWh4HashOffset] ^= 0x01;
    return 1;
}

std::vector<uint8_t> make_wh4_plain(uint32_t slot) {
    std::vector<uint8_t> p(0x40, 0);
    std::memcpy(p.data(), save_backup::kWh4PlainMagic, 8);
    p[save_backup::kWh4PlainSlotOffset] = static_cast<uint8_t>(slot);
    p[save_backup::kWh4PlainSlotOffset + 1] = 0;
    p[save_backup::kWh4PlainSlotOffset + 2] = 0;
    p[save_backup::kWh4PlainSlotOffset + 3] = 0;
    return p;
}

uint32_t read_le32(const std::vector<uint8_t>& v, size_t off) {
    return uint32_t(v[off]) | uint32_t(v[off + 1]) << 8 | uint32_t(v[off + 2]) << 16 |
           uint32_t(v[off + 3]) << 24;
}

uint64_t read_le64(const std::vector<uint8_t>& v, size_t off) {
    return uint64_t(read_le32(v, off)) | uint64_t(read_le32(v, off + 4)) << 32;
}

void put_le32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 24));
}

// ---- wh4 完整性校验值（FNV-1a 64）----

void test_integrity_hash_known_vectors() {
    namespace sb = save_backup;
    // 向量 A：len=0x40，header [0..0x38)=i，无尾段。
    std::vector<uint8_t> a(0x40);
    for (size_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i);
    CHECK(sb::warehouse_plain_integrity_hash(a) == 0xa17f99d97962286du);

    // 向量 B：len=0x50，header=i，+0x38..0x40 = 0xBB，尾 [0x40..0x50)=0xAA。
    std::vector<uint8_t> b(0x50);
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i);
    for (size_t i = 0x38; i < 0x40; ++i) b[i] = 0xBB;
    for (size_t i = 0x40; i < 0x50; ++i) b[i] = 0xAA;
    CHECK(sb::warehouse_plain_integrity_hash(b) == 0x6f4de6e335a653edu);

    // 向量 C：len=0x40 全零。
    std::vector<uint8_t> c(0x40, 0);
    CHECK(sb::warehouse_plain_integrity_hash(c) == 0x8ac123d6f7dce585u);

    // 长度不足 → 0。
    std::vector<uint8_t> short_plain(0x3f, 0);
    CHECK(sb::warehouse_plain_integrity_hash(short_plain) == 0);
}

void test_integrity_hash_scope_and_write() {
    namespace sb = save_backup;
    std::vector<uint8_t> plain(0x50, 0x11);
    std::vector<uint8_t> base = plain;
    const uint64_t h = sb::warehouse_plain_integrity_hash(base);

    // 写 +0x38 后，存储值 == 重算值（校验字段自身不参与）。
    sb::warehouse_plain_write_integrity_hash(plain);
    CHECK(read_le64(plain, sb::kWh4HashOffset) == h);
    CHECK(sb::warehouse_plain_integrity_hash(plain) == h);

    // 改 +0x00..0x38 或 +0x40.. 会改变 hash；改 +0x38..0x40 不影响。
    std::vector<uint8_t> head = plain;
    head[0x14] ^= 0x01;
    CHECK(sb::warehouse_plain_integrity_hash(head) != h);
    std::vector<uint8_t> tail = plain;
    tail[0x41] ^= 0x01;
    CHECK(sb::warehouse_plain_integrity_hash(tail) != h);
    std::vector<uint8_t> hashfield = plain;
    hashfield[0x39] = 0xFF;
    CHECK(sb::warehouse_plain_integrity_hash(hashfield) == h);
}

// ---- warehouse_reencrypt_for_slot（跨槽补 slot + 重算 hash）----

void test_reencrypt_cross_slot_ok() {
    namespace sb = save_backup;
    g_dec_mode = DecMode::kKeep;
    g_enc_calls = 0;
    std::vector<uint8_t> plain = make_wh4_plain(0);  // 源槽 0 → 目标槽 1
    sb::warehouse_plain_write_integrity_hash(plain);
    const uint64_t src_hash = read_le64(plain, sb::kWh4HashOffset);
    std::vector<uint8_t> cipher;
    const auto status = sb::warehouse_reencrypt_for_slot(plain, 1, kKey, &reenc_encrypt,
                                                         &reenc_decrypt, cipher);
    CHECK(status == sb::WarehouseReencryptStatus::kOk);
    CHECK(g_enc_calls == 1);
    CHECK(cipher.size() == plain.size() + 3);
    // 加密回调看到 +0x14 已写为目标槽 1，且 +0x38 已重算（与源槽 hash 不同）。
    CHECK(read_le32(g_enc_seen, sb::kWh4PlainSlotOffset) == 1u);
    CHECK(read_le64(g_enc_seen, sb::kWh4HashOffset) != src_hash);
    // 密文（fake 不变换 payload）自洽：magic/slot/hash 均正确（hash 只覆盖明文部分）。
    CHECK(std::memcmp(cipher.data(), sb::kWh4PlainMagic, 8) == 0);
    CHECK(read_le32(cipher, sb::kWh4PlainSlotOffset) == 1u);
    const std::vector<uint8_t> plain_view(cipher.begin(), cipher.begin() + plain.size());
    CHECK(sb::warehouse_plain_integrity_hash(plain_view) == read_le64(cipher, sb::kWh4HashOffset));
    // 原 plain 未被修改。
    CHECK(read_le32(plain, sb::kWh4PlainSlotOffset) == 0u);
    CHECK(read_le64(plain, sb::kWh4HashOffset) == src_hash);
}

void test_reencrypt_roundtrip_hash_mismatch() {
    namespace sb = save_backup;
    g_dec_mode = DecMode::kBreakHash;  // 解密后 +0x38 被动过 → 自检失败
    const std::vector<uint8_t> plain = make_wh4_plain(0);
    std::vector<uint8_t> cipher;
    CHECK(sb::warehouse_reencrypt_for_slot(plain, 1, kKey, &reenc_encrypt, &reenc_decrypt, cipher) ==
          sb::WarehouseReencryptStatus::kRoundtripFailed);
    CHECK(cipher.empty());
}

void test_reencrypt_no_key() {
    namespace sb = save_backup;
    const std::vector<uint8_t> plain = make_wh4_plain(0);
    std::vector<uint8_t> cipher;
    CHECK(sb::warehouse_reencrypt_for_slot(plain, 1, nullptr, &reenc_encrypt, &reenc_decrypt,
                                           cipher) == sb::WarehouseReencryptStatus::kNoKey);
    CHECK(sb::warehouse_reencrypt_for_slot(plain, 1, kKey, nullptr, &reenc_decrypt, cipher) ==
          sb::WarehouseReencryptStatus::kNoKey);
    CHECK(sb::warehouse_reencrypt_for_slot(plain, 1, kKey, &reenc_encrypt, nullptr, cipher) ==
          sb::WarehouseReencryptStatus::kNoKey);
    CHECK(cipher.empty());
}

void test_reencrypt_bad_plain() {
    namespace sb = save_backup;
    std::vector<uint8_t> cipher;
    const std::vector<uint8_t> too_short(0x10, 0);
    CHECK(sb::warehouse_reencrypt_for_slot(too_short, 1, kKey, &reenc_encrypt, &reenc_decrypt,
                                           cipher) == sb::WarehouseReencryptStatus::kBadPlain);
    const std::vector<uint8_t> ok = make_wh4_plain(0);
    CHECK(sb::warehouse_reencrypt_for_slot(ok, -1, kKey, &reenc_encrypt, &reenc_decrypt, cipher) ==
          sb::WarehouseReencryptStatus::kBadPlain);
    CHECK(sb::warehouse_reencrypt_for_slot(ok, 300, kKey, &reenc_encrypt, &reenc_decrypt, cipher) ==
          sb::WarehouseReencryptStatus::kBadPlain);
    CHECK(cipher.empty());
}

void test_reencrypt_roundtrip_failures() {
    namespace sb = save_backup;
    const std::vector<uint8_t> plain = make_wh4_plain(0);
    std::vector<uint8_t> cipher;

    g_dec_mode = DecMode::kFail;
    CHECK(sb::warehouse_reencrypt_for_slot(plain, 1, kKey, &reenc_encrypt, &reenc_decrypt, cipher) ==
          sb::WarehouseReencryptStatus::kRoundtripFailed);
    CHECK(cipher.empty());

    g_dec_mode = DecMode::kBreakMagic;
    CHECK(sb::warehouse_reencrypt_for_slot(plain, 1, kKey, &reenc_encrypt, &reenc_decrypt, cipher) ==
          sb::WarehouseReencryptStatus::kRoundtripFailed);

    g_dec_mode = DecMode::kBreakSlot;
    CHECK(sb::warehouse_reencrypt_for_slot(plain, 1, kKey, &reenc_encrypt, &reenc_decrypt, cipher) ==
          sb::WarehouseReencryptStatus::kRoundtripFailed);
}

void test_reencrypt_status_names() {
    using sb = save_backup::WarehouseReencryptStatus;
    CHECK(std::strcmp(save_backup::warehouse_reencrypt_status_name(sb::kOk), "ok") == 0);
    CHECK(std::strcmp(save_backup::warehouse_reencrypt_status_name(sb::kNoKey), "no key") == 0);
    CHECK(std::strcmp(save_backup::warehouse_reencrypt_status_name(sb::kBadPlain), "bad plain") == 0);
    CHECK(std::strcmp(save_backup::warehouse_reencrypt_status_name(sb::kRoundtripFailed),
                      "roundtrip failed") == 0);
}

// ---- 导出分离：剥离 block3 内嵌 WH96v002 段 ----

void put_le16(std::vector<uint8_t>& o, uint16_t v) {
    o.push_back(static_cast<uint8_t>(v));
    o.push_back(static_cast<uint8_t>(v >> 8));
}

// 构造 n 块连续存档明文：header(8) + 块表(n*4) + 各块数据。block3 内容由调用方给定。
std::vector<uint8_t> build_save_plain(const std::vector<uint8_t>& block3) {
    constexpr size_t kN = 5;
    std::vector<std::vector<uint8_t>> blocks = {
        {0x01, 0x02, 0x03, 0x04},
        {0x11, 0x12, 0x13, 0x14},
        {0x21, 0x22, 0x23, 0x24},
        block3,
        {0x41, 0x42, 0x43, 0x44},
    };
    std::vector<uint8_t> p(8, 0xEE);
    size_t off = kN * 4;
    for (const auto& b : blocks) {
        put_le16(p, static_cast<uint16_t>(off));
        put_le16(p, static_cast<uint16_t>(b.size()));
        off += b.size();
    }
    for (const auto& b : blocks) p.insert(p.end(), b.begin(), b.end());
    return p;
}

std::vector<uint8_t> make_inline_segment(const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> s;
    const char magic[] = "WH96v002";
    s.insert(s.end(), magic, magic + 8);
    put_le32(s, static_cast<uint32_t>(4 + payload.size()));  // 段长字段值 = 4(len) + payload
    s.insert(s.end(), payload.begin(), payload.end());
    return s;
}

std::vector<uint8_t> block_at(const std::vector<uint8_t>& plain, size_t idx) {
    const uint16_t off = static_cast<uint16_t>(plain[8 + idx * 4] | plain[8 + idx * 4 + 1] << 8);
    const uint16_t len = static_cast<uint16_t>(plain[8 + idx * 4 + 2] | plain[8 + idx * 4 + 3] << 8);
    return std::vector<uint8_t>(plain.begin() + 8 + off, plain.begin() + 8 + off + len);
}

void test_strip_inline_segment_ok() {
    namespace sb = save_backup;
    const std::vector<uint8_t> records = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5};
    std::vector<uint8_t> b3 = records;
    const std::vector<uint8_t> seg = make_inline_segment({0xAA, 0xBB, 0xCC});
    b3.insert(b3.end(), seg.begin(), seg.end());
    std::vector<uint8_t> plain = build_save_plain(b3);
    const size_t old_size = plain.size();

    CHECK(sb::warehouse_strip_inline_segment(plain) == sb::InlineWarehouseStrip::kStripped);
    CHECK(plain.size() == old_size - seg.size());
    // block3 只剩记录区；块表重排为连续布局。
    CHECK(block_at(plain, 3) == records);
    CHECK(block_at(plain, 0) == std::vector<uint8_t>({0x01, 0x02, 0x03, 0x04}));
    CHECK(block_at(plain, 4) == std::vector<uint8_t>({0x41, 0x42, 0x43, 0x44}));
    size_t expect = 5 * 4;
    for (size_t i = 0; i < 5; ++i) {
        const uint16_t off = static_cast<uint16_t>(plain[8 + i * 4] | plain[8 + i * 4 + 1] << 8);
        const uint16_t len = static_cast<uint16_t>(plain[8 + i * 4 + 2] | plain[8 + i * 4 + 3] << 8);
        CHECK(off == expect);
        expect += len;
    }
    CHECK(8 + expect == plain.size());
}

void test_strip_inline_segment_not_at_end() {
    namespace sb = save_backup;
    std::vector<uint8_t> b3 = {0xA0, 0xA1};
    const std::vector<uint8_t> seg = make_inline_segment({0xAA, 0xBB});
    b3.insert(b3.end(), seg.begin(), seg.end());
    b3.push_back(0xFF);  // 段后仍有字节 → 不剥离
    std::vector<uint8_t> plain = build_save_plain(b3);
    const std::vector<uint8_t> before = plain;
    CHECK(sb::warehouse_strip_inline_segment(plain) == sb::InlineWarehouseStrip::kNotAtEnd);
    CHECK(plain == before);
}

void test_strip_inline_segment_zero_trailer() {
    namespace sb = save_backup;
    const std::vector<uint8_t> records = {0xB0, 0xB1, 0xB2};
    std::vector<uint8_t> b3 = records;
    const std::vector<uint8_t> seg = make_inline_segment({0xAA, 0xBB});
    b3.insert(b3.end(), seg.begin(), seg.end());
    b3.insert(b3.end(), {0x00, 0x00, 0x00});  // 段后仅零填充 → 允许剥离（零填充随段一并截断）
    std::vector<uint8_t> plain = build_save_plain(b3);

    CHECK(sb::warehouse_strip_inline_segment(plain) == sb::InlineWarehouseStrip::kStripped);
    CHECK(block_at(plain, 3) == records);
    size_t total = 5 * 4;
    for (size_t i = 0; i < 5; ++i) {
        const uint16_t off = static_cast<uint16_t>(plain[8 + i * 4] | plain[8 + i * 4 + 1] << 8);
        const uint16_t len = static_cast<uint16_t>(plain[8 + i * 4 + 2] | plain[8 + i * 4 + 3] << 8);
        CHECK(off == total);
        total += len;
    }
    CHECK(8 + total == plain.size());
}

void test_strip_inline_segment_absent_or_malformed() {
    namespace sb = save_backup;
    std::vector<uint8_t> plain = build_save_plain({0x51, 0x52, 0x53});
    const std::vector<uint8_t> before = plain;
    CHECK(sb::warehouse_strip_inline_segment(plain) == sb::InlineWarehouseStrip::kNoSegment);
    CHECK(plain == before);

    std::vector<uint8_t> bad = {1, 2, 3};  // 过短 / 块表非法
    CHECK(sb::warehouse_strip_inline_segment(bad) == sb::InlineWarehouseStrip::kMalformed);
    CHECK(bad == std::vector<uint8_t>({1, 2, 3}));
}

void test_inline_strip_names() {
    using sb = save_backup::InlineWarehouseStrip;
    CHECK(std::strcmp(save_backup::inline_warehouse_strip_name(sb::kStripped), "stripped") == 0);
    CHECK(std::strcmp(save_backup::inline_warehouse_strip_name(sb::kNoSegment), "no segment") == 0);
    CHECK(std::strcmp(save_backup::inline_warehouse_strip_name(sb::kNotAtEnd),
                      "not at block end") == 0);
    CHECK(std::strcmp(save_backup::inline_warehouse_strip_name(sb::kMalformed),
                      "malformed block table") == 0);
}

}  // namespace

int main() {
    test_blob_decryptable_too_short_or_null();
    test_blob_decryptable_ok();
    test_blob_decryptable_minimum();
    test_blob_decryptable_reject_and_missing();
    test_warehouse_v3_roundtrip();
    test_warehouse_v2_legacy_encoding();
    test_parse_bundle_version_dispatch();
    test_c18q_prefix_name_rules();
    test_c18q_codec_roundtrip_and_limits();
    test_c18q_decode_fail_closed();
    test_c18q_bundle_roundtrip_and_checksum();
    test_c18q_bundle_rejects_malformed();
    test_c18_native_bag_file_and_conversion();
    test_c18_native_bag_bundle_segment();
    test_compute_checksum();
    test_validate_warehouse();
    test_parse_bundle_rejects_short_orig_plain();
    test_warehouse_duplicate_suffix_rejected();
    test_bundle_matches_checksum_internal_wins();
    test_bundle_matches_checksum_name_fallback();
    test_integrity_hash_known_vectors();
    test_integrity_hash_scope_and_write();
    test_reencrypt_cross_slot_ok();
    test_reencrypt_roundtrip_hash_mismatch();
    test_reencrypt_no_key();
    test_reencrypt_bad_plain();
    test_reencrypt_roundtrip_failures();
    test_reencrypt_status_names();
    test_strip_inline_segment_ok();
    test_strip_inline_segment_zero_trailer();
    test_strip_inline_segment_not_at_end();
    test_strip_inline_segment_absent_or_malformed();
    test_inline_strip_names();
    std::printf("save_warehouse_validate_tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
