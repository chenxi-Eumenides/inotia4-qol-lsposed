#include "gamebridge_internal.h"

#include <string>
#include <vector>

#include "game/access/game_access.h"
#include "game/access/symbols.h"
#include "infra/log/qol_log.h"
#include "infra/scheduler.h"
#include "plugins/core.data/plugin.h"
#include "plugins/core.data/static_raw.h"

// gamebridge.cpp 定义（JNI_OnLoad 缓存）。
JavaVM* g_jvm();

namespace {

jclass g_dynamic_frame_class = nullptr;
jmethodID g_dynamic_on_frame = nullptr;
uint64_t g_dynamic_frame_task = 0;

bool dynamic_frame_trampoline(int64_t frame, void*) {
    JavaVM* jvm = g_jvm();
    if (jvm == nullptr || g_dynamic_frame_class == nullptr || g_dynamic_on_frame == nullptr) {
        return true;
    }
    JNIEnv* env = nullptr;
    bool attached = false;
    if (jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return true;
        attached = true;
    }
    env->CallStaticVoidMethod(g_dynamic_frame_class, g_dynamic_on_frame,
                              static_cast<jlong>(frame));
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (attached) jvm->DetachCurrentThread();
    return true;
}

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

// Phase 2A：注入 raw 静态数据 root（static-raw 布局见 static_raw.h）。
// Kotlin 在游戏帧完成 raw 准备并 materialize 到 raw/native/ 后调用本入口激活
// （RawStaticDataFrames NATIVE_ACTIVATE 阶段，失败按帧重试）。
extern "C" JNIEXPORT jboolean JNICALL
Java_com_inotia4_qol_NativeBridge_nativeSetStaticRawRoot(JNIEnv* env, jclass, jstring path) {
    bool valid = true;
    const std::string root = read_asset_path(env, path, &valid);
    if (!valid || root.empty()) return JNI_FALSE;
    qol::features::core_data::static_raw::set_root(root);
    return JNI_TRUE;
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

extern "C" JNIEXPORT jboolean JNICALL
Java_com_inotia4_qol_NativeBridge_nativeDynamicFrameStart(JNIEnv* env, jclass) {
    if (g_dynamic_frame_task != 0) return JNI_TRUE;
    jclass local = env->FindClass("com/inotia4/qol/StaticDataFrames");
    if (local == nullptr) {
        env->ExceptionClear();
        return JNI_FALSE;
    }
    jmethodID method = env->GetStaticMethodID(local, "onGameFrame", "(J)V");
    if (method == nullptr) {
        env->ExceptionClear();
        env->DeleteLocalRef(local);
        return JNI_FALSE;
    }
    g_dynamic_frame_class = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    g_dynamic_on_frame = method;
    g_dynamic_frame_task = qol::infra::scheduler_add(qol::infra::FramePoint::kLogicPre,
                                                     &dynamic_frame_trampoline, nullptr, 1, 0);
    if (g_dynamic_frame_task == 0) {
        env->DeleteGlobalRef(g_dynamic_frame_class);
        g_dynamic_frame_class = nullptr;
        g_dynamic_on_frame = nullptr;
        QOL_LOG_WARN(QolDomain::kPlatform, "dynamic frame task registration failed");
        return JNI_FALSE;
    }
    QOL_LOG_INFO(QolDomain::kPlatform, "dynamic frame task registered");
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_inotia4_qol_NativeBridge_nativeDynamicFrameStop(JNIEnv* env, jclass) {
    if (g_dynamic_frame_task != 0) {
        (void)qol::infra::scheduler_remove(g_dynamic_frame_task);
        g_dynamic_frame_task = 0;
    }
    if (g_dynamic_frame_class != nullptr) {
        env->DeleteGlobalRef(g_dynamic_frame_class);
        g_dynamic_frame_class = nullptr;
    }
    g_dynamic_on_frame = nullptr;
    return JNI_TRUE;
}
