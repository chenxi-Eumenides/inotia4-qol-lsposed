#include "gamebridge_internal.h"

#include <string>
#include <vector>

#include "game/access/game_access.h"
#include "game/access/symbols.h"
#include "infra/log/qol_log.h"
#include "plugins/core.data/plugin.h"

namespace {

std::string read_asset_path(JNIEnv* env, jstring value, bool* valid) {
    if (value == nullptr) {
        *valid = false;
        return {};
    }
    const char* path = env->GetStringUTFChars(value, nullptr);
    if (path == nullptr) {
        *valid = false;
        return {};
    }
    std::string result(path);
    env->ReleaseStringUTFChars(value, path);
    return result;
}

uint32_t read_le32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

}  // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_inotia4_qol_NativeBridge_nativeCoreDataBegin(JNIEnv*, jclass, jint file_count,
                                                      jint total_bytes) {
    if (file_count < 0 || total_bytes < 0) return JNI_FALSE;
    return qol::contracts::succeeded(qol::features::core_data::begin_asset_import(
               static_cast<uint32_t>(file_count), static_cast<uint32_t>(total_bytes)))
               ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_inotia4_qol_NativeBridge_nativeCoreDataAsset(JNIEnv* env, jclass, jstring path,
                                                      jbyteArray bytes) {
    bool valid = true;
    const std::string path_value = read_asset_path(env, path, &valid);
    if (!valid || bytes == nullptr) return JNI_FALSE;
    const jsize size = env->GetArrayLength(bytes);
    if (size < 0) return JNI_FALSE;
    jbyte* data = env->GetByteArrayElements(bytes, nullptr);
    if (data == nullptr) return JNI_FALSE;
    const QolResult imported = qol::features::core_data::import_asset(
        path_value.data(), static_cast<uint32_t>(path_value.size()),
        reinterpret_cast<const uint8_t*>(data), static_cast<uint32_t>(size));
    env->ReleaseByteArrayElements(bytes, data, JNI_ABORT);
    return qol::contracts::succeeded(imported) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_inotia4_qol_NativeBridge_nativeCoreDataFinish(JNIEnv*, jclass) {
    return qol::contracts::succeeded(qol::features::core_data::finish_asset_import())
               ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_inotia4_qol_NativeBridge_nativeCoreDataCancel(JNIEnv*, jclass) {
    qol::features::core_data::cancel_asset_import();
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_inotia4_qol_NativeBridge_nativeCoreDataSetAsset(JNIEnv* env, jclass, jstring path,
                                                         jbyteArray bytes) {
    bool valid = true;
    const std::string path_value = read_asset_path(env, path, &valid);
    if (!valid || bytes == nullptr) return JNI_FALSE;
    const jsize size = env->GetArrayLength(bytes);
    if (size < 0) return JNI_FALSE;
    jbyte* data = env->GetByteArrayElements(bytes, nullptr);
    if (data == nullptr) return JNI_FALSE;
    const QolResult result = qol::features::core_data::set_asset(
        path_value.data(), static_cast<uint32_t>(path_value.size()),
        reinterpret_cast<const uint8_t*>(data), static_cast<uint32_t>(size));
    env->ReleaseByteArrayElements(bytes, data, JNI_ABORT);
    return qol::contracts::succeeded(result) ? JNI_TRUE : JNI_FALSE;
}

// Decodes one game resource outer container (0x01 00 5d 00 ...) using the game's
// LZMA_Decode through the custom-map resource port. Returns null on any failure so
// Kotlin can fall back to bundled static assets.
extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_inotia4_qol_NativeBridge_nativeDecodeGameResource(JNIEnv* env, jclass,
                                                           jbyteArray container) {
    if (container == nullptr) return nullptr;
    const jsize size = env->GetArrayLength(container);
    if (size < 16) return nullptr;
    std::vector<uint8_t> data(static_cast<size_t>(size));
    env->GetByteArrayRegion(container, 0, size, reinterpret_cast<jbyte*>(data.data()));
    if (data[0] != 0x01 || data[1] != 0x00) return nullptr;
    const uint32_t output_size = read_le32(data.data() + 7);
    if (output_size == 0 || output_size > 64u * 1024u * 1024u) return nullptr;

    using LzmaDecodeFn = int32_t (*)(void*, int32_t, void**, int32_t*);
    const uintptr_t address = qol::game::resolve_hook_entry("F_LZMA_DECODE_VMA", nullptr);
    if (address == 0 || ::fn_mem_free == nullptr) {
        QOL_LOG_WARN(QolDomain::kPlatform,
                     "dynamic decode unavailable lzma=%d free=%d",
                     address != 0, ::fn_mem_free != nullptr);
        return nullptr;
    }
    void* decoded_buffer = nullptr;
    int32_t decoded_size = 0;
    const auto decode = reinterpret_cast<LzmaDecodeFn>(address);
    const int32_t status = decode(data.data() + 1, static_cast<int32_t>(size - 1),
                                  &decoded_buffer, &decoded_size);
    if (status == 0 || decoded_buffer == nullptr || decoded_size <= 0) {
        QOL_LOG_WARN(QolDomain::kPlatform, "dynamic decode failed status=%d size=%d",
                     status, decoded_size);
        if (decoded_buffer != nullptr) ::fn_mem_free(decoded_buffer);
        return nullptr;
    }
    if (static_cast<uint32_t>(decoded_size) > 64u * 1024u * 1024u) {
        ::fn_mem_free(decoded_buffer);
        return nullptr;
    }
    const jsize length = static_cast<jsize>(decoded_size);
    jbyteArray bytes = env->NewByteArray(length);
    if (bytes != nullptr) {
        env->SetByteArrayRegion(bytes, 0, length,
                                reinterpret_cast<const jbyte*>(decoded_buffer));
    }
    ::fn_mem_free(decoded_buffer);
    return bytes;
}
