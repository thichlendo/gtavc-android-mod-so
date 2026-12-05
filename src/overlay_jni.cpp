#include "overlay_jni.h"
#include "gtavc_mods.h"
#include "overlay_dex.h"

#include <android/log.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#define UI_LOG_TAG "MyModOverlay"
#define UI_LOGI(...) __android_log_print(ANDROID_LOG_INFO, UI_LOG_TAG, __VA_ARGS__)
#define UI_LOGW(...) __android_log_print(ANDROID_LOG_WARN, UI_LOG_TAG, __VA_ARGS__)
#define UI_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, UI_LOG_TAG, __VA_ARGS__)

namespace {

JavaVM* g_vm = nullptr;
jclass g_overlayClass = nullptr;
jmethodID g_showSubtitleMethod = nullptr;
std::mutex g_jniMutex;

void clearException(JNIEnv* env) {
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
}

// --- Native JNI callbacks invoked by com.mymod.gtavc.OverlayManager ---

void JNICALL jniAddMoney(JNIEnv*, jclass, jint amount) {
    ModAddMoney(static_cast<int32_t>(amount));
}

void JNICALL jniSetGodMode(JNIEnv*, jclass, jboolean enabled) {
    ModSetGodMode(enabled == JNI_TRUE);
}

void JNICALL jniSetInfiniteAmmo(JNIEnv*, jclass, jboolean enabled) {
    ModSetInfiniteAmmo(enabled == JNI_TRUE);
}

void JNICALL jniGiveAllWeapons(JNIEnv*, jclass) {
    ModGiveAllWeapons();
}

void JNICALL jniSpawnVehicle(JNIEnv*, jclass, jint modelId) {
    ModSpawnVehicle(static_cast<int32_t>(modelId));
}

void JNICALL jniPassMission(JNIEnv*, jclass) {
    ModPassCurrentMission();
}

void JNICALL jniSetTimeScale(JNIEnv*, jclass, jfloat scale) {
    ModSetTimeScale(static_cast<float>(scale));
}

void JNICALL jniSelectWeapon(JNIEnv*, jclass, jint weaponId) {
    ModSelectWeapon(static_cast<int32_t>(weaponId));
}

static const JNINativeMethod kNativeMethods[] = {
    {"nativeAddMoney", "(I)V", reinterpret_cast<void*>(jniAddMoney)},
    {"nativeSetGodMode", "(Z)V", reinterpret_cast<void*>(jniSetGodMode)},
    {"nativeSetInfiniteAmmo", "(Z)V", reinterpret_cast<void*>(jniSetInfiniteAmmo)},
    {"nativeGiveAllWeapons", "()V", reinterpret_cast<void*>(jniGiveAllWeapons)},
    {"nativeSpawnVehicle", "(I)V", reinterpret_cast<void*>(jniSpawnVehicle)},
    {"nativePassMission", "()V", reinterpret_cast<void*>(jniPassMission)},
    {"nativeSetTimeScale", "(F)V", reinterpret_cast<void*>(jniSetTimeScale)},
    {"nativeSelectWeapon", "(I)V", reinterpret_cast<void*>(jniSelectWeapon)},
};

jobject getCurrentActivity(JNIEnv* env) {
    jclass atClass = env->FindClass("android/app/ActivityThread");
    if (!atClass) { clearException(env); return nullptr; }

    jmethodID currentAt = env->GetStaticMethodID(
        atClass, "currentActivityThread", "()Landroid/app/ActivityThread;");
    if (!currentAt) { clearException(env); env->DeleteLocalRef(atClass); return nullptr; }

    jobject atObj = env->CallStaticObjectMethod(atClass, currentAt);
    if (!atObj) { clearException(env); env->DeleteLocalRef(atClass); return nullptr; }

    jfieldID mActivitiesField = env->GetFieldID(atClass, "mActivities", "Landroid/util/ArrayMap;");
    if (!mActivitiesField) {
        clearException(env);
        mActivitiesField = env->GetFieldID(atClass, "mActivities", "Ljava/util/Map;");
    }
    if (!mActivitiesField) {
        clearException(env);
        env->DeleteLocalRef(atObj);
        env->DeleteLocalRef(atClass);
        return nullptr;
    }

    jobject activitiesMap = env->GetObjectField(atObj, mActivitiesField);
    env->DeleteLocalRef(atObj);
    env->DeleteLocalRef(atClass);
    if (!activitiesMap) return nullptr;

    jclass mapClass = env->GetObjectClass(activitiesMap);
    jmethodID valuesMethod = env->GetMethodID(mapClass, "values", "()Ljava/util/Collection;");
    jobject valuesColl = env->CallObjectMethod(activitiesMap, valuesMethod);
    env->DeleteLocalRef(mapClass);
    env->DeleteLocalRef(activitiesMap);
    if (!valuesColl) { clearException(env); return nullptr; }

    jclass collClass = env->GetObjectClass(valuesColl);
    jmethodID iterMethod = env->GetMethodID(collClass, "iterator", "()Ljava/util/Iterator;");
    jobject iter = env->CallObjectMethod(valuesColl, iterMethod);
    env->DeleteLocalRef(collClass);
    env->DeleteLocalRef(valuesColl);
    if (!iter) { clearException(env); return nullptr; }

    jclass iterClass = env->GetObjectClass(iter);
    jmethodID hasNext = env->GetMethodID(iterClass, "hasNext", "()Z");
    jmethodID next = env->GetMethodID(iterClass, "next", "()Ljava/lang/Object;");

    jobject foundActivity = nullptr;
    while (env->CallBooleanMethod(iter, hasNext)) {
        jobject record = env->CallObjectMethod(iter, next);
        if (!record) continue;
        jclass recClass = env->GetObjectClass(record);
        jfieldID pausedField = env->GetFieldID(recClass, "paused", "Z");
        jfieldID actField = env->GetFieldID(recClass, "activity", "Landroid/app/Activity;");

        bool paused = pausedField ? (env->GetBooleanField(record, pausedField) == JNI_TRUE) : false;
        jobject act = actField ? env->GetObjectField(record, actField) : nullptr;
        env->DeleteLocalRef(recClass);
        env->DeleteLocalRef(record);

        if (act) {
            if (!paused) {
                if (foundActivity) env->DeleteLocalRef(foundActivity);
                foundActivity = act;
                break;
            }
            if (!foundActivity) {
                foundActivity = act;
            } else {
                env->DeleteLocalRef(act);
            }
        }
    }

    env->DeleteLocalRef(iterClass);
    env->DeleteLocalRef(iter);
    clearException(env);
    return foundActivity;
}

int getAndroidSdkInt(JNIEnv* env) {
    jclass verClass = env->FindClass("android/os/Build$VERSION");
    if (!verClass) { clearException(env); return 21; }
    jfieldID sdkField = env->GetStaticFieldID(verClass, "SDK_INT", "I");
    int sdk = sdkField ? env->GetStaticIntField(verClass, sdkField) : 21;
    env->DeleteLocalRef(verClass);
    clearException(env);
    return sdk;
}

jobject loadOverlayClassLoader(JNIEnv* env, jobject activity) {
    jclass actClass = env->GetObjectClass(activity);
    jmethodID getCl = env->GetMethodID(actClass, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject parentLoader = env->CallObjectMethod(activity, getCl);
    env->DeleteLocalRef(actClass);
    if (!parentLoader) { clearException(env); return nullptr; }

    int sdk = getAndroidSdkInt(env);

    // API 26+: load embedded DEX directly from memory via InMemoryDexClassLoader
    if (sdk >= 26) {
        jclass inMemClass = env->FindClass("dalvik/system/InMemoryDexClassLoader");
        if (inMemClass) {
            jmethodID ctor = env->GetMethodID(
                inMemClass, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
            if (ctor) {
                jobject buf = env->NewDirectByteBuffer(
                    const_cast<uint8_t*>(kOverlayDexBytes),
                    static_cast<jlong>(kOverlayDexSize));
                if (buf) {
                    jobject loader = env->NewObject(inMemClass, ctor, buf, parentLoader);
                    env->DeleteLocalRef(buf);
                    if (loader && !env->ExceptionCheck()) {
                        env->DeleteLocalRef(inMemClass);
                        env->DeleteLocalRef(parentLoader);
                        return loader;
                    }
                    clearException(env);
                }
            }
            env->DeleteLocalRef(inMemClass);
        }
        clearException(env);
    }

    // API 21-25 fallback: write DEX into app's private codeCacheDir and load with DexClassLoader
    jclass ctxClass = env->GetObjectClass(activity);
    jmethodID getCodeCacheDir = env->GetMethodID(ctxClass, "getCodeCacheDir", "()Ljava/io/File;");
    jobject cacheDir = env->CallObjectMethod(activity, getCodeCacheDir);
    env->DeleteLocalRef(ctxClass);
    if (!cacheDir) { clearException(env); env->DeleteLocalRef(parentLoader); return nullptr; }

    jclass fileClass = env->GetObjectClass(cacheDir);
    jmethodID getAbsPath = env->GetMethodID(fileClass, "getAbsolutePath", "()Ljava/lang/String;");
    auto dirStrObj = static_cast<jstring>(env->CallObjectMethod(cacheDir, getAbsPath));
    env->DeleteLocalRef(fileClass);
    env->DeleteLocalRef(cacheDir);
    if (!dirStrObj) { clearException(env); env->DeleteLocalRef(parentLoader); return nullptr; }

    const char* dirChars = env->GetStringUTFChars(dirStrObj, nullptr);
    std::string dirPath = dirChars ? dirChars : "";
    if (dirChars) env->ReleaseStringUTFChars(dirStrObj, dirChars);
    env->DeleteLocalRef(dirStrObj);

    std::string dexPath = dirPath + "/mymod_overlay.dex";
    FILE* f = std::fopen(dexPath.c_str(), "wb");
    if (!f) {
        UI_LOGE("Failed to write fallback DEX to %s", dexPath.c_str());
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }
    std::fwrite(kOverlayDexBytes, 1, kOverlayDexSize, f);
    std::fclose(f);

    jclass dexClClass = env->FindClass("dalvik/system/DexClassLoader");
    if (!dexClClass) { clearException(env); env->DeleteLocalRef(parentLoader); return nullptr; }

    jmethodID ctor = env->GetMethodID(
        dexClClass, "<init>",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/ClassLoader;)V");
    jstring jDexPath = env->NewStringUTF(dexPath.c_str());
    jstring jOptDir = env->NewStringUTF(dirPath.c_str());
    jobject loader = env->NewObject(dexClClass, ctor, jDexPath, jOptDir, nullptr, parentLoader);

    env->DeleteLocalRef(jDexPath);
    env->DeleteLocalRef(jOptDir);
    env->DeleteLocalRef(dexClClass);
    env->DeleteLocalRef(parentLoader);
    clearException(env);
    return loader;
}

} // namespace

void InitOverlayJni(JavaVM* vm) {
    if (!vm) return;
    g_vm = vm;

    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
            UI_LOGE("Failed to attach thread to JVM");
            return;
        }
        attached = true;
    }

    jobject activity = nullptr;
    for (int attempt = 0; attempt < 120; ++attempt) {
        activity = getCurrentActivity(env);
        if (activity) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    if (!activity) {
        UI_LOGE("Timed out waiting for game Activity");
        if (attached) vm->DetachCurrentThread();
        return;
    }

    jobject loader = loadOverlayClassLoader(env, activity);
    if (!loader) {
        UI_LOGE("Failed to create ClassLoader for embedded overlay DEX");
        env->DeleteLocalRef(activity);
        if (attached) vm->DetachCurrentThread();
        return;
    }

    jclass clClass = env->GetObjectClass(loader);
    jmethodID loadClass = env->GetMethodID(clClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jstring className = env->NewStringUTF("com.mymod.gtavc.OverlayManager");
    auto overlayClsLocal = static_cast<jclass>(env->CallObjectMethod(loader, loadClass, className));
    env->DeleteLocalRef(className);
    env->DeleteLocalRef(clClass);
    env->DeleteLocalRef(loader);

    if (!overlayClsLocal || env->ExceptionCheck()) {
        UI_LOGE("Failed to load com.mymod.gtavc.OverlayManager");
        clearException(env);
        env->DeleteLocalRef(activity);
        if (attached) vm->DetachCurrentThread();
        return;
    }

    if (env->RegisterNatives(overlayClsLocal, kNativeMethods,
                             sizeof(kNativeMethods) / sizeof(kNativeMethods[0])) < 0) {
        UI_LOGE("RegisterNatives failed for OverlayManager");
        clearException(env);
        env->DeleteLocalRef(overlayClsLocal);
        env->DeleteLocalRef(activity);
        if (attached) vm->DetachCurrentThread();
        return;
    }

    jmethodID attachMethod = env->GetStaticMethodID(
        overlayClsLocal, "attach", "(Landroid/app/Activity;)V");
    jmethodID showSubMethod = env->GetStaticMethodID(
        overlayClsLocal, "showSubtitle", "(Ljava/lang/String;I)V");

    {
        std::lock_guard<std::mutex> lock(g_jniMutex);
        g_overlayClass = static_cast<jclass>(env->NewGlobalRef(overlayClsLocal));
        g_showSubtitleMethod = showSubMethod;
    }

    if (attachMethod) {
        env->CallStaticVoidMethod(overlayClsLocal, attachMethod, activity);
        clearException(env);
        UI_LOGI("Attached Android OverlayManager to game Activity");
    }

    env->DeleteLocalRef(overlayClsLocal);
    env->DeleteLocalRef(activity);
    if (attached) {
        vm->DetachCurrentThread();
    }
}

void OverlayNotifySubtitle(const char* utf8Text, int32_t durationMs) {
    if (!utf8Text || utf8Text[0] == '\0' || !g_vm) return;

    jclass cls = nullptr;
    jmethodID method = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_jniMutex);
        cls = g_overlayClass;
        method = g_showSubtitleMethod;
    }
    if (!cls || !method) return;

    JNIEnv* env = nullptr;
    bool attached = false;
    jint status = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
            return;
        }
        attached = true;
    } else if (status != JNI_OK || !env) {
        return;
    }

    jstring jText = env->NewStringUTF(utf8Text);
    if (jText) {
        env->CallStaticVoidMethod(cls, method, jText, static_cast<jint>(durationMs));
        env->DeleteLocalRef(jText);
    }
    clearException(env);

    if (attached) {
        g_vm->DetachCurrentThread();
    }
}
