#include "overlay_jni.h"
#include "gtavc_mods.h"
#include "gtavc_symbols.h"
#include "mymod_logger.h"
#include "overlay_dex.h"

#include <android/log.h>
#include <android/looper.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#define UI_LOG_TAG "MyModOverlay"
#define UI_LOGI(...) __android_log_print(ANDROID_LOG_INFO, UI_LOG_TAG, __VA_ARGS__)
#define UI_LOGW(...) __android_log_print(ANDROID_LOG_WARN, UI_LOG_TAG, __VA_ARGS__)
#define UI_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, UI_LOG_TAG, __VA_ARGS__)

namespace {

JavaVM* g_vm = nullptr;
jclass g_overlayClass = nullptr;
jmethodID g_showSubtitleMethod = nullptr;
jmethodID g_clearSubtitleMethod = nullptr;
std::mutex g_jniMutex;

// Main-thread ALooper dispatch state (captured in JNI_OnLoad if called on UI thread)
ALooper* g_mainLooper = nullptr;
int g_uiPipe[2] = {-1, -1};
std::atomic<bool> g_overlayDone{false};
std::atomic<int> g_uiAttempts{0};

// Safely checks, clears, and logs any pending Java exception without risking ART CheckJNI aborts.
bool clearException(JNIEnv* env, const char* where) {
    if (!env || !env->ExceptionCheck()) return false;
    jthrowable ex = env->ExceptionOccurred();
    env->ExceptionClear();

    std::string desc = "Throwable";
    if (ex) {
        jclass exCls = env->GetObjectClass(ex);
        if (exCls && !env->ExceptionCheck()) {
            jmethodID toStr = env->GetMethodID(exCls, "toString", "()Ljava/lang/String;");
            if (toStr && !env->ExceptionCheck()) {
                auto jstr = static_cast<jstring>(env->CallObjectMethod(ex, toStr));
                if (jstr && !env->ExceptionCheck()) {
                    const char* chars = env->GetStringUTFChars(jstr, nullptr);
                    if (chars) {
                        desc = chars;
                        env->ReleaseStringUTFChars(jstr, chars);
                    }
                    env->DeleteLocalRef(jstr);
                }
            }
            env->DeleteLocalRef(exCls);
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(ex);
    }

    MyModLogStep("JNI_EX", "Cleared Java exception at %s: %s",
                 where ? where : "unknown", desc.c_str());
    return true;
}

// Convert UTF-8 string to UTF-16 jchar vector so we can use env->NewString()
// instead of env->NewStringUTF() (which aborts ART on invalid Modified UTF-8).
std::vector<jchar> utf8ToJchars(const char* utf8) {
    std::vector<jchar> out;
    if (!utf8) return out;
    const auto* p = reinterpret_cast<const unsigned char*>(utf8);
    while (*p != 0) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            cp = ((static_cast<uint32_t>(p[0] & 0x1F)) << 6) |
                 static_cast<uint32_t>(p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            cp = ((static_cast<uint32_t>(p[0] & 0x0F)) << 12) |
                 ((static_cast<uint32_t>(p[1] & 0x3F)) << 6) |
                 static_cast<uint32_t>(p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 &&
                   (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
            cp = ((static_cast<uint32_t>(p[0] & 0x07)) << 18) |
                 ((static_cast<uint32_t>(p[1] & 0x3F)) << 12) |
                 ((static_cast<uint32_t>(p[2] & 0x3F)) << 6) |
                 static_cast<uint32_t>(p[3] & 0x3F);
            p += 4;
        } else {
            ++p;
            continue;
        }

        if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) continue;
        if (cp <= 0xFFFF) {
            out.push_back(static_cast<jchar>(cp));
        } else if (cp <= 0x10FFFF) {
            cp -= 0x10000;
            out.push_back(static_cast<jchar>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<jchar>(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

jstring newSafeJavaString(JNIEnv* env, const char* utf8) {
    if (!env || !utf8) return nullptr;
    std::vector<jchar> chars = utf8ToJchars(utf8);
    jstring js = env->NewString(chars.data(), static_cast<jsize>(chars.size()));
    if (clearException(env, "NewString")) return nullptr;
    return js;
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

void JNICALL jniSetNeverWanted(JNIEnv*, jclass, jboolean enabled) {
    ModSetNeverWanted(enabled == JNI_TRUE);
}

void JNICALL jniClearWanted(JNIEnv*, jclass) {
    ModClearWanted();
}

void JNICALL jniGiveAllWeapons(JNIEnv*, jclass) {
    ModGiveAllWeapons();
}

void JNICALL jniSpawnVehicle(JNIEnv*, jclass, jint modelId) {
    ModSpawnVehicle(static_cast<int32_t>(modelId));
}

void JNICALL jniFixVehicle(JNIEnv*, jclass) {
    ModFixVehicle();
}

void JNICALL jniSetWeather(JNIEnv*, jclass, jint weatherIndex) {
    ModSetWeather(static_cast<int32_t>(weatherIndex));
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

void JNICALL jniSetVehicleSpeedEnabled(JNIEnv*, jclass, jboolean enabled) {
    ModSetVehicleSpeedEnabled(enabled == JNI_TRUE);
}

void JNICALL jniSetVehicleSpeedMultiplier(JNIEnv*, jclass, jfloat multiplier) {
    ModSetVehicleSpeedMultiplier(static_cast<float>(multiplier));
}

void JNICALL jniSetFlyingCarsEnabled(JNIEnv*, jclass, jboolean enabled) {
    ModSetFlyingCarsEnabled(enabled == JNI_TRUE);
}

void JNICALL jniSetFlyingSpeedMultiplier(JNIEnv*, jclass, jfloat multiplier) {
    ModSetFlyingSpeedMultiplier(static_cast<float>(multiplier));
}

void JNICALL jniSetNoVehicleScratch(JNIEnv*, jclass, jboolean enabled) {
    ModSetNoVehicleScratch(enabled == JNI_TRUE);
}

void JNICALL jniSetPedModelId(JNIEnv*, jclass, jint modelId) {
    ModSetPedModelId(static_cast<int32_t>(modelId));
}

void JNICALL jniSetSpecialCharacter(JNIEnv* env, jclass, jstring jModelName) {
    if (!env || !jModelName) return;
    if (env->ExceptionCheck()) return;
    const char* chars = env->GetStringUTFChars(jModelName, nullptr);
    if (chars) {
        ModSetSpecialCharacter(chars);
        env->ReleaseStringUTFChars(jModelName, chars);
    }
    clearException(env, "jniSetSpecialCharacter");
}

void JNICALL jniSetOutfit(JNIEnv* env, jclass, jstring jOutfitName) {
    if (!env || !jOutfitName) return;
    if (env->ExceptionCheck()) return;
    const char* chars = env->GetStringUTFChars(jOutfitName, nullptr);
    if (chars) {
        ModSetOutfit(chars);
        env->ReleaseStringUTFChars(jOutfitName, chars);
    }
    clearException(env, "jniSetOutfit");
}

void JNICALL jniSetWeaponDamageMultiplier(JNIEnv*, jclass, jint weaponType, jfloat multiplier) {
    ModSetWeaponDamageMultiplier(static_cast<int32_t>(weaponType), static_cast<float>(multiplier));
}

jfloat JNICALL jniGetWeaponDamageMultiplier(JNIEnv*, jclass, jint weaponType) {
    return static_cast<jfloat>(ModGetWeaponDamageMultiplier(static_cast<int32_t>(weaponType)));
}

void JNICALL jniResetWeaponDamage(JNIEnv*, jclass, jint weaponType) {
    ModResetWeaponDamage(static_cast<int32_t>(weaponType));
}

void JNICALL jniResetAllWeaponDamage(JNIEnv*, jclass) {
    ModResetAllWeaponDamage();
}

void JNICALL jniSetFreeAimAllWeapons(JNIEnv*, jclass, jboolean enabled) {
    ModSetFreeAimAllWeapons(enabled == JNI_TRUE);
}

void JNICALL jniSetVietnameseSubtitles(JNIEnv*, jclass, jboolean enabled) {
    ModSetVietnameseSubtitles(enabled == JNI_TRUE);
}

jboolean JNICALL jniGetGodMode(JNIEnv*, jclass) {
    return ModGetGodMode() ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jniGetInfiniteAmmo(JNIEnv*, jclass) {
    return ModGetInfiniteAmmo() ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jniGetNeverWanted(JNIEnv*, jclass) {
    return ModGetNeverWanted() ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jniGetVehicleSpeedEnabled(JNIEnv*, jclass) {
    return ModGetVehicleSpeedEnabled() ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jniGetFlyingCarsEnabled(JNIEnv*, jclass) {
    return ModGetFlyingCarsEnabled() ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jniGetNoVehicleScratch(JNIEnv*, jclass) {
    return ModGetNoVehicleScratch() ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jniGetFreeAimAllWeapons(JNIEnv*, jclass) {
    return ModGetFreeAimAllWeapons() ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jniGetVietnameseSubtitles(JNIEnv*, jclass) {
    return ModGetVietnameseSubtitles() ? JNI_TRUE : JNI_FALSE;
}

void JNICALL jniLogStep(JNIEnv* env, jclass, jstring jMsg) {
    if (!env || !jMsg) return;
    if (env->ExceptionCheck()) return;
    const char* chars = env->GetStringUTFChars(jMsg, nullptr);
    if (chars) {
        MyModLogStep("JAVA_UI", "%s", chars);
        env->ReleaseStringUTFChars(jMsg, chars);
    }
    clearException(env, "jniLogStep");
}

static const JNINativeMethod kNativeMethods[] = {
    {"nativeAddMoney", "(I)V", reinterpret_cast<void*>(jniAddMoney)},
    {"nativeSetGodMode", "(Z)V", reinterpret_cast<void*>(jniSetGodMode)},
    {"nativeSetInfiniteAmmo", "(Z)V", reinterpret_cast<void*>(jniSetInfiniteAmmo)},
    {"nativeSetNeverWanted", "(Z)V", reinterpret_cast<void*>(jniSetNeverWanted)},
    {"nativeClearWanted", "()V", reinterpret_cast<void*>(jniClearWanted)},
    {"nativeGiveAllWeapons", "()V", reinterpret_cast<void*>(jniGiveAllWeapons)},
    {"nativeSpawnVehicle", "(I)V", reinterpret_cast<void*>(jniSpawnVehicle)},
    {"nativeFixVehicle", "()V", reinterpret_cast<void*>(jniFixVehicle)},
    {"nativeSetWeather", "(I)V", reinterpret_cast<void*>(jniSetWeather)},
    {"nativePassMission", "()V", reinterpret_cast<void*>(jniPassMission)},
    {"nativeSetTimeScale", "(F)V", reinterpret_cast<void*>(jniSetTimeScale)},
    {"nativeSelectWeapon", "(I)V", reinterpret_cast<void*>(jniSelectWeapon)},
    {"nativeSetVehicleSpeedEnabled", "(Z)V", reinterpret_cast<void*>(jniSetVehicleSpeedEnabled)},
    {"nativeSetVehicleSpeedMultiplier", "(F)V", reinterpret_cast<void*>(jniSetVehicleSpeedMultiplier)},
    {"nativeSetFlyingCarsEnabled", "(Z)V", reinterpret_cast<void*>(jniSetFlyingCarsEnabled)},
    {"nativeSetFlyingSpeedMultiplier", "(F)V", reinterpret_cast<void*>(jniSetFlyingSpeedMultiplier)},
    {"nativeSetNoVehicleScratch", "(Z)V", reinterpret_cast<void*>(jniSetNoVehicleScratch)},
    {"nativeSetPedModelId", "(I)V", reinterpret_cast<void*>(jniSetPedModelId)},
    {"nativeSetSpecialCharacter", "(Ljava/lang/String;)V", reinterpret_cast<void*>(jniSetSpecialCharacter)},
    {"nativeSetOutfit", "(Ljava/lang/String;)V", reinterpret_cast<void*>(jniSetOutfit)},
    {"nativeSetWeaponDamageMultiplier", "(IF)V", reinterpret_cast<void*>(jniSetWeaponDamageMultiplier)},
    {"nativeGetWeaponDamageMultiplier", "(I)F", reinterpret_cast<void*>(jniGetWeaponDamageMultiplier)},
    {"nativeResetWeaponDamage", "(I)V", reinterpret_cast<void*>(jniResetWeaponDamage)},
    {"nativeResetAllWeaponDamage", "()V", reinterpret_cast<void*>(jniResetAllWeaponDamage)},
    {"nativeSetFreeAimAllWeapons", "(Z)V", reinterpret_cast<void*>(jniSetFreeAimAllWeapons)},
    {"nativeSetVietnameseSubtitles", "(Z)V", reinterpret_cast<void*>(jniSetVietnameseSubtitles)},
    {"nativeGetGodMode", "()Z", reinterpret_cast<void*>(jniGetGodMode)},
    {"nativeGetInfiniteAmmo", "()Z", reinterpret_cast<void*>(jniGetInfiniteAmmo)},
    {"nativeGetNeverWanted", "()Z", reinterpret_cast<void*>(jniGetNeverWanted)},
    {"nativeGetVehicleSpeedEnabled", "()Z", reinterpret_cast<void*>(jniGetVehicleSpeedEnabled)},
    {"nativeGetFlyingCarsEnabled", "()Z", reinterpret_cast<void*>(jniGetFlyingCarsEnabled)},
    {"nativeGetNoVehicleScratch", "()Z", reinterpret_cast<void*>(jniGetNoVehicleScratch)},
    {"nativeGetFreeAimAllWeapons", "()Z", reinterpret_cast<void*>(jniGetFreeAimAllWeapons)},
    {"nativeGetVietnameseSubtitles", "()Z", reinterpret_cast<void*>(jniGetVietnameseSubtitles)},
    {"nativeLogStep", "(Ljava/lang/String;)V", reinterpret_cast<void*>(jniLogStep)},
};

bool isOnAndroidMainThread(JNIEnv* env) {
    if (!env || env->ExceptionCheck()) return false;
    jclass looperCls = env->FindClass("android/os/Looper");
    if (clearException(env, "FindClass(Looper)") || !looperCls) return false;

    jmethodID getMain = env->GetStaticMethodID(looperCls, "getMainLooper", "()Landroid/os/Looper;");
    if (clearException(env, "getMainLooper") || !getMain) {
        env->DeleteLocalRef(looperCls);
        return false;
    }
    jmethodID myLooper = env->GetStaticMethodID(looperCls, "myLooper", "()Landroid/os/Looper;");
    if (clearException(env, "myLooper") || !myLooper) {
        env->DeleteLocalRef(looperCls);
        return false;
    }

    jobject mainL = env->CallStaticObjectMethod(looperCls, getMain);
    if (clearException(env, "Call(getMainLooper)")) {
        env->DeleteLocalRef(looperCls);
        return false;
    }
    jobject curL = env->CallStaticObjectMethod(looperCls, myLooper);
    if (clearException(env, "Call(myLooper)")) {
        if (mainL) env->DeleteLocalRef(mainL);
        env->DeleteLocalRef(looperCls);
        return false;
    }

    bool same = (mainL != nullptr && curL != nullptr && env->IsSameObject(mainL, curL) == JNI_TRUE);
    if (mainL) env->DeleteLocalRef(mainL);
    if (curL) env->DeleteLocalRef(curL);
    env->DeleteLocalRef(looperCls);
    return same;
}

int getAndroidSdkInt(JNIEnv* env) {
    jclass verClass = env->FindClass("android/os/Build$VERSION");
    if (clearException(env, "FindClass(Build$VERSION)") || !verClass) return 21;

    jfieldID sdkField = env->GetStaticFieldID(verClass, "SDK_INT", "I");
    if (clearException(env, "GetStaticFieldID(SDK_INT)") || !sdkField) {
        env->DeleteLocalRef(verClass);
        return 21;
    }

    int sdk = env->GetStaticIntField(verClass, sdkField);
    clearException(env, "GetStaticIntField(SDK_INT)");
    env->DeleteLocalRef(verClass);
    return sdk;
}

std::string getObjectClassName(JNIEnv* env, jobject obj) {
    if (!env || !obj) return "null";
    jclass cls = env->GetObjectClass(obj);
    if (clearException(env, "GetObjectClass(obj)") || !cls) return "unknown";

    jclass clsCls = env->FindClass("java/lang/Class");
    if (clearException(env, "FindClass(Class)") || !clsCls) {
        env->DeleteLocalRef(cls);
        return "unknown";
    }

    jmethodID getName = env->GetMethodID(clsCls, "getName", "()Ljava/lang/String;");
    std::string result = "unknown";
    if (!clearException(env, "GetMethodID(getName)") && getName) {
        auto jname = static_cast<jstring>(env->CallObjectMethod(cls, getName));
        if (!clearException(env, "CallObjectMethod(getName)") && jname) {
            const char* chars = env->GetStringUTFChars(jname, nullptr);
            if (chars) {
                result = chars;
                env->ReleaseStringUTFChars(jname, chars);
            }
            env->DeleteLocalRef(jname);
        }
    }
    env->DeleteLocalRef(clsCls);
    env->DeleteLocalRef(cls);
    return result;
}

bool isActivityReadyForOverlay(JNIEnv* env, jobject activity) {
    if (!env || !activity) return false;
    jclass actCls = env->GetObjectClass(activity);
    if (clearException(env, "GetObjectClass(activity)") || !actCls) return false;

    bool ready = true;

    jmethodID isFin = env->GetMethodID(actCls, "isFinishing", "()Z");
    if (!clearException(env, "GetMethodID(isFinishing)") && isFin) {
        jboolean fin = env->CallBooleanMethod(activity, isFin);
        if (clearException(env, "Call(isFinishing)") || fin == JNI_TRUE) {
            ready = false;
        }
    }

    if (ready) {
        jmethodID isDest = env->GetMethodID(actCls, "isDestroyed", "()Z");
        if (!clearException(env, "GetMethodID(isDestroyed)") && isDest) {
            jboolean dest = env->CallBooleanMethod(activity, isDest);
            if (clearException(env, "Call(isDestroyed)") || dest == JNI_TRUE) {
                ready = false;
            }
        }
    }

    if (ready) {
        jmethodID getWin = env->GetMethodID(actCls, "getWindow", "()Landroid/view/Window;");
        if (!clearException(env, "GetMethodID(getWindow)") && getWin) {
            jobject win = env->CallObjectMethod(activity, getWin);
            if (clearException(env, "Call(getWindow)") || !win) {
                ready = false;
            } else {
                env->DeleteLocalRef(win);
            }
        }
    }

    env->DeleteLocalRef(actCls);
    return ready;
}

jobject getCurrentActivity(JNIEnv* env) {
    if (!env || env->ExceptionCheck()) return nullptr;

    jclass atClass = env->FindClass("android/app/ActivityThread");
    if (clearException(env, "FindClass(ActivityThread)") || !atClass) return nullptr;

    jmethodID currentAt = env->GetStaticMethodID(
        atClass, "currentActivityThread", "()Landroid/app/ActivityThread;");
    if (clearException(env, "GetStaticMethodID(currentActivityThread)") || !currentAt) {
        env->DeleteLocalRef(atClass);
        return nullptr;
    }

    jobject atObj = env->CallStaticObjectMethod(atClass, currentAt);
    if (clearException(env, "Call(currentActivityThread)") || !atObj) {
        env->DeleteLocalRef(atClass);
        return nullptr;
    }

    jfieldID mActivitiesField = env->GetFieldID(atClass, "mActivities", "Landroid/util/ArrayMap;");
    if (clearException(env, "GetFieldID(mActivities ArrayMap)") || !mActivitiesField) {
        mActivitiesField = env->GetFieldID(atClass, "mActivities", "Ljava/util/Map;");
        if (clearException(env, "GetFieldID(mActivities Map)") || !mActivitiesField) {
            env->DeleteLocalRef(atObj);
            env->DeleteLocalRef(atClass);
            return nullptr;
        }
    }

    jobject activitiesMap = env->GetObjectField(atObj, mActivitiesField);
    env->DeleteLocalRef(atObj);
    env->DeleteLocalRef(atClass);
    if (clearException(env, "GetObjectField(mActivities)") || !activitiesMap) return nullptr;

    jclass mapClass = env->GetObjectClass(activitiesMap);
    if (clearException(env, "GetObjectClass(activitiesMap)") || !mapClass) {
        env->DeleteLocalRef(activitiesMap);
        return nullptr;
    }

    jmethodID valuesMethod = env->GetMethodID(mapClass, "values", "()Ljava/util/Collection;");
    if (clearException(env, "GetMethodID(values)") || !valuesMethod) {
        env->DeleteLocalRef(mapClass);
        env->DeleteLocalRef(activitiesMap);
        return nullptr;
    }

    jobject valuesColl = env->CallObjectMethod(activitiesMap, valuesMethod);
    env->DeleteLocalRef(mapClass);
    env->DeleteLocalRef(activitiesMap);
    if (clearException(env, "Call(values)") || !valuesColl) return nullptr;

    jclass collClass = env->GetObjectClass(valuesColl);
    if (clearException(env, "GetObjectClass(valuesColl)") || !collClass) {
        env->DeleteLocalRef(valuesColl);
        return nullptr;
    }

    jmethodID iterMethod = env->GetMethodID(collClass, "iterator", "()Ljava/util/Iterator;");
    if (clearException(env, "GetMethodID(iterator)") || !iterMethod) {
        env->DeleteLocalRef(collClass);
        env->DeleteLocalRef(valuesColl);
        return nullptr;
    }

    jobject iter = env->CallObjectMethod(valuesColl, iterMethod);
    env->DeleteLocalRef(collClass);
    env->DeleteLocalRef(valuesColl);
    if (clearException(env, "Call(iterator)") || !iter) return nullptr;

    jclass iterClass = env->GetObjectClass(iter);
    if (clearException(env, "GetObjectClass(iter)") || !iterClass) {
        env->DeleteLocalRef(iter);
        return nullptr;
    }

    jmethodID hasNext = env->GetMethodID(iterClass, "hasNext", "()Z");
    if (clearException(env, "GetMethodID(hasNext)") || !hasNext) {
        env->DeleteLocalRef(iterClass);
        env->DeleteLocalRef(iter);
        return nullptr;
    }

    jmethodID next = env->GetMethodID(iterClass, "next", "()Ljava/lang/Object;");
    if (clearException(env, "GetMethodID(next)") || !next) {
        env->DeleteLocalRef(iterClass);
        env->DeleteLocalRef(iter);
        return nullptr;
    }

    jobject foundActivity = nullptr;
    while (true) {
        jboolean more = env->CallBooleanMethod(iter, hasNext);
        if (clearException(env, "Call(hasNext)") || more != JNI_TRUE) break;

        jobject record = env->CallObjectMethod(iter, next);
        if (clearException(env, "Call(next)") || !record) continue;

        jclass recClass = env->GetObjectClass(record);
        if (clearException(env, "GetObjectClass(record)") || !recClass) {
            env->DeleteLocalRef(record);
            continue;
        }

        // CRITICAL: Always clearException immediately after EACH GetFieldID!
        jfieldID pausedField = env->GetFieldID(recClass, "paused", "Z");
        bool paused = false;
        if (!clearException(env, "GetFieldID(paused)") && pausedField) {
            paused = (env->GetBooleanField(record, pausedField) == JNI_TRUE);
            clearException(env, "GetBooleanField(paused)");
        }

        jfieldID actField = env->GetFieldID(recClass, "activity", "Landroid/app/Activity;");
        jobject act = nullptr;
        if (!clearException(env, "GetFieldID(activity)") && actField) {
            act = env->GetObjectField(record, actField);
            if (clearException(env, "GetObjectField(activity)")) {
                act = nullptr;
            }
        }

        env->DeleteLocalRef(recClass);
        env->DeleteLocalRef(record);

        if (act) {
            if (!isActivityReadyForOverlay(env, act)) {
                env->DeleteLocalRef(act);
                continue;
            }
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
    return foundActivity;
}

jobject loadOverlayClassLoader(JNIEnv* env, jobject activity) {
    if (!env || !activity) return nullptr;

    jclass actClass = env->GetObjectClass(activity);
    if (clearException(env, "GetObjectClass(activity for CL)") || !actClass) return nullptr;

    jmethodID getCl = env->GetMethodID(actClass, "getClassLoader", "()Ljava/lang/ClassLoader;");
    if (clearException(env, "GetMethodID(getClassLoader)") || !getCl) {
        env->DeleteLocalRef(actClass);
        return nullptr;
    }

    jobject parentLoader = env->CallObjectMethod(activity, getCl);
    env->DeleteLocalRef(actClass);
    if (clearException(env, "Call(getClassLoader)") || !parentLoader) return nullptr;

    int sdk = getAndroidSdkInt(env);
    MyModLogStep("DEX_LOAD", "Loading embedded overlay DEX (%zu bytes, SDK=%d)", kOverlayDexSize, sdk);

    // API 26+: load embedded DEX directly from memory via InMemoryDexClassLoader
    if (sdk >= 26) {
        jclass inMemClass = env->FindClass("dalvik/system/InMemoryDexClassLoader");
        if (!clearException(env, "FindClass(InMemoryDexClassLoader)") && inMemClass) {
            jmethodID ctor = env->GetMethodID(
                inMemClass, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
            if (!clearException(env, "GetMethodID(InMemoryDexClassLoader.<init>)") && ctor) {
                jobject buf = env->NewDirectByteBuffer(
                    const_cast<uint8_t*>(kOverlayDexBytes),
                    static_cast<jlong>(kOverlayDexSize));
                if (!clearException(env, "NewDirectByteBuffer") && buf) {
                    jobject loader = env->NewObject(inMemClass, ctor, buf, parentLoader);
                    env->DeleteLocalRef(buf);
                    if (!clearException(env, "NewObject(InMemoryDexClassLoader)") && loader) {
                        env->DeleteLocalRef(inMemClass);
                        env->DeleteLocalRef(parentLoader);
                        MyModLogStep("DEX_LOADED", "InMemoryDexClassLoader succeeded");
                        return loader;
                    }
                    if (loader) env->DeleteLocalRef(loader);
                }
            }
            env->DeleteLocalRef(inMemClass);
        }
    }

    // Fallback: write DEX into app's private codeCacheDir and load with DexClassLoader
    MyModLogStep("DEX_FALLBACK", "Falling back to DexClassLoader via codeCacheDir");
    jclass ctxClass = env->GetObjectClass(activity);
    if (clearException(env, "GetObjectClass(ctx)") || !ctxClass) {
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    jmethodID getCodeCacheDir = env->GetMethodID(ctxClass, "getCodeCacheDir", "()Ljava/io/File;");
    if (clearException(env, "GetMethodID(getCodeCacheDir)") || !getCodeCacheDir) {
        env->DeleteLocalRef(ctxClass);
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    jobject cacheDir = env->CallObjectMethod(activity, getCodeCacheDir);
    env->DeleteLocalRef(ctxClass);
    if (clearException(env, "Call(getCodeCacheDir)") || !cacheDir) {
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    jclass fileClass = env->GetObjectClass(cacheDir);
    if (clearException(env, "GetObjectClass(cacheDir)") || !fileClass) {
        env->DeleteLocalRef(cacheDir);
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    jmethodID getAbsPath = env->GetMethodID(fileClass, "getAbsolutePath", "()Ljava/lang/String;");
    if (clearException(env, "GetMethodID(getAbsolutePath)") || !getAbsPath) {
        env->DeleteLocalRef(fileClass);
        env->DeleteLocalRef(cacheDir);
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    auto dirStrObj = static_cast<jstring>(env->CallObjectMethod(cacheDir, getAbsPath));
    env->DeleteLocalRef(fileClass);
    env->DeleteLocalRef(cacheDir);
    if (clearException(env, "Call(getAbsolutePath)") || !dirStrObj) {
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    const char* dirChars = env->GetStringUTFChars(dirStrObj, nullptr);
    std::string dirPath = dirChars ? dirChars : "";
    if (dirChars) env->ReleaseStringUTFChars(dirStrObj, dirChars);
    env->DeleteLocalRef(dirStrObj);

    if (dirPath.empty()) {
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    std::string dexPath = dirPath + "/mymod_overlay.dex";
    FILE* f = std::fopen(dexPath.c_str(), "wb");
    if (!f) {
        MyModLogStep("DEX_ERR", "Failed to write fallback DEX to %s", dexPath.c_str());
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }
    std::fwrite(kOverlayDexBytes, 1, kOverlayDexSize, f);
    std::fclose(f);

    jclass dexClClass = env->FindClass("dalvik/system/DexClassLoader");
    if (clearException(env, "FindClass(DexClassLoader)") || !dexClClass) {
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    jmethodID ctor = env->GetMethodID(
        dexClClass, "<init>",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/ClassLoader;)V");
    if (clearException(env, "GetMethodID(DexClassLoader.<init>)") || !ctor) {
        env->DeleteLocalRef(dexClClass);
        env->DeleteLocalRef(parentLoader);
        return nullptr;
    }

    jstring jDexPath = newSafeJavaString(env, dexPath.c_str());
    jstring jOptDir = newSafeJavaString(env, dirPath.c_str());
    jobject loader = nullptr;
    if (jDexPath && jOptDir) {
        loader = env->NewObject(dexClClass, ctor, jDexPath, jOptDir, nullptr, parentLoader);
        if (clearException(env, "NewObject(DexClassLoader)")) {
            if (loader) env->DeleteLocalRef(loader);
            loader = nullptr;
        }
    }

    if (jDexPath) env->DeleteLocalRef(jDexPath);
    if (jOptDir) env->DeleteLocalRef(jOptDir);
    env->DeleteLocalRef(dexClClass);
    env->DeleteLocalRef(parentLoader);

    if (loader) {
        MyModLogStep("DEX_LOADED", "DexClassLoader succeeded (%s)", dexPath.c_str());
    }
    return loader;
}

// Attempts to locate the active Activity, load the embedded DEX, register native callbacks,
// and call OverlayManager.attach(activity).
// Returns: 1 = attached successfully, 0 = activity not ready yet (retry), -1 = fatal error.
int tryAttachOverlayOnCurrentThread(JNIEnv* env, bool onMainThread) {
    if (!env || env->ExceptionCheck()) return 0;

    jobject activity = getCurrentActivity(env);
    if (!activity) {
        return 0;
    }

    std::string actName = getObjectClassName(env, activity);
    MyModLogStep("ACTIVITY_FOUND", "Found ready Activity=%s (onMainThread=%s)",
                 actName.c_str(), onMainThread ? "YES" : "NO");

    jobject loader = loadOverlayClassLoader(env, activity);
    if (!loader) {
        MyModLogStep("DEX_FAIL", "Failed to create ClassLoader for embedded overlay DEX");
        env->DeleteLocalRef(activity);
        return -1;
    }

    jclass clClass = env->GetObjectClass(loader);
    if (clearException(env, "GetObjectClass(loader)") || !clClass) {
        env->DeleteLocalRef(loader);
        env->DeleteLocalRef(activity);
        return -1;
    }

    jmethodID loadClass = env->GetMethodID(clClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (clearException(env, "GetMethodID(loadClass)") || !loadClass) {
        env->DeleteLocalRef(clClass);
        env->DeleteLocalRef(loader);
        env->DeleteLocalRef(activity);
        return -1;
    }

    jstring className = newSafeJavaString(env, "com.mymod.gtavc.OverlayManager");
    if (!className) {
        env->DeleteLocalRef(clClass);
        env->DeleteLocalRef(loader);
        env->DeleteLocalRef(activity);
        return -1;
    }

    auto overlayClsLocal = static_cast<jclass>(env->CallObjectMethod(loader, loadClass, className));
    env->DeleteLocalRef(className);
    env->DeleteLocalRef(clClass);
    env->DeleteLocalRef(loader);

    if (clearException(env, "Call(loadClass OverlayManager)") || !overlayClsLocal) {
        MyModLogStep("DEX_FAIL", "Failed to load com.mymod.gtavc.OverlayManager");
        if (overlayClsLocal) env->DeleteLocalRef(overlayClsLocal);
        env->DeleteLocalRef(activity);
        return -1;
    }

    MyModLogStep("OVERLAY_CLASS", "Loaded com.mymod.gtavc.OverlayManager; calling RegisterNatives");

    if (env->RegisterNatives(overlayClsLocal, kNativeMethods,
                             sizeof(kNativeMethods) / sizeof(kNativeMethods[0])) < 0 ||
        clearException(env, "RegisterNatives")) {
        MyModLogStep("OVERLAY_FAIL", "RegisterNatives failed for OverlayManager");
        env->DeleteLocalRef(overlayClsLocal);
        env->DeleteLocalRef(activity);
        return -1;
    }

    jmethodID attachMethod = env->GetStaticMethodID(
        overlayClsLocal, "attach", "(Landroid/app/Activity;)V");
    if (clearException(env, "GetStaticMethodID(attach)") || !attachMethod) {
        MyModLogStep("OVERLAY_FAIL", "OverlayManager.attach method not found");
        env->DeleteLocalRef(overlayClsLocal);
        env->DeleteLocalRef(activity);
        return -1;
    }

    jmethodID showSubMethod = env->GetStaticMethodID(
        overlayClsLocal, "showSubtitle", "(Ljava/lang/String;I)V");
    if (clearException(env, "GetStaticMethodID(showSubtitle)")) {
        showSubMethod = nullptr;
    }

    jmethodID clearSubMethod = env->GetStaticMethodID(
        overlayClsLocal, "clearSubtitle", "()V");
    if (clearException(env, "GetStaticMethodID(clearSubtitle)")) {
        clearSubMethod = nullptr;
    }

    auto globalCls = static_cast<jclass>(env->NewGlobalRef(overlayClsLocal));
    if (clearException(env, "NewGlobalRef(OverlayManager)") || !globalCls) {
        env->DeleteLocalRef(overlayClsLocal);
        env->DeleteLocalRef(activity);
        return -1;
    }

    {
        std::lock_guard<std::mutex> lock(g_jniMutex);
        g_overlayClass = globalCls;
        g_showSubtitleMethod = showSubMethod;
        g_clearSubtitleMethod = clearSubMethod;
    }

    MyModLogStep("OVERLAY_ATTACH", "Calling OverlayManager.attach(activity) -> will runOnUiThread");
    env->CallStaticVoidMethod(overlayClsLocal, attachMethod, activity);
    if (!clearException(env, "Call(OverlayManager.attach)")) {
        MyModLogStep("OVERLAY_ATTACHED", "OverlayManager.attach(activity) returned cleanly");
    }

    env->DeleteLocalRef(overlayClsLocal);
    env->DeleteLocalRef(activity);
    return 1;
}

int onMainLooperTick(int fd, int /*events*/, void* /*data*/) {
    char drain[64];
    while (read(fd, drain, sizeof(drain)) > 0) {}

    if (g_overlayDone.load(std::memory_order_acquire)) {
        return 0; // Remove fd from ALooper
    }

    if (!g_vm) {
        g_overlayDone.store(true, std::memory_order_release);
        return 0;
    }

    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env) {
        return 1;
    }

    int res = tryAttachOverlayOnCurrentThread(env, /*onMainThread=*/true);
    int tries = g_uiAttempts.fetch_add(1, std::memory_order_relaxed) + 1;
    if (res != 0 || tries >= 120) {
        if (res == 0) {
            MyModLogStep("OVERLAY_TIMEOUT", "Main-thread ALooper timed out waiting for Activity");
        }
        g_overlayDone.store(true, std::memory_order_release);
        return 0; // Remove fd from ALooper
    }
    return 1; // Keep watching for next tick
}

} // namespace

void OverlayJniOnLoad(JavaVM* vm) {
    if (!vm) return;
    g_vm = vm;

    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env) {
        MyModLogStep("JNI_ONLOAD_UI", "GetEnv unavailable in JNI_OnLoad; will use fallback thread");
        return;
    }

    bool mainThread = isOnAndroidMainThread(env);
    ALooper* looper = mainThread ? ALooper_forThread() : nullptr;

    if (mainThread && looper) {
        if (pipe(g_uiPipe) == 0) {
            fcntl(g_uiPipe[0], F_SETFL, O_NONBLOCK);
            fcntl(g_uiPipe[1], F_SETFL, O_NONBLOCK);
            ALooper_acquire(looper);
            g_mainLooper = looper;
            if (ALooper_addFd(g_mainLooper, g_uiPipe[0], ALOOPER_POLL_CALLBACK,
                              ALOOPER_EVENT_INPUT, onMainLooperTick, nullptr) == 1) {
                MyModLogStep("JNI_ONLOAD_UI",
                             "Captured Android Main Thread ALooper (%p) for main-thread DEX & UI init",
                             looper);
                return;
            }
            ALooper_release(g_mainLooper);
            g_mainLooper = nullptr;
            close(g_uiPipe[0]);
            close(g_uiPipe[1]);
            g_uiPipe[0] = g_uiPipe[1] = -1;
        }
    }

    MyModLogStep("JNI_ONLOAD_UI",
                 "JNI_OnLoad mainThread=%s looper=%p -> using background waiter + runOnUiThread",
                 mainThread ? "YES" : "NO", looper);
}

void InitOverlayJni(JavaVM* vm) {
    if (!vm) return;
    g_vm = vm;

    // Wait until libGTAVC.so is loaded (past OBB check / downloader Activity) up to 30s
    MyModLogStep("OVERLAY_WAIT_LIB", "Waiting for libGTAVC.so before attaching overlay...");
    for (int i = 0; i < 120; ++i) {
        if (IsGtAvcLibLoaded()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    // Preferred path: wake Android Main Thread ALooper so Activity lookup, DEX load,
    // RegisterNatives, and OverlayManager.attach all execute natively on the UI thread!
    if (g_mainLooper && g_uiPipe[1] >= 0) {
        MyModLogStep("OVERLAY_DISPATCH", "Dispatching DEX & Overlay init onto Android Main Thread ALooper");
        for (int attempt = 0; attempt < 120; ++attempt) {
            if (g_overlayDone.load(std::memory_order_acquire)) break;
            char tick = 'T';
            (void)write(g_uiPipe[1], &tick, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        return;
    }

    // Fallback path (when JNI_OnLoad was not invoked on the Android Main Thread):
    // attach background thread with strict ExceptionCheck guards, then OverlayManager.attach
    // pushes all FrameLayout/TextView/TextToSpeech work onto Activity.runOnUiThread.
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
            MyModLogStep("OVERLAY_FAIL", "AttachCurrentThread failed");
            return;
        }
        attached = true;
    }

    MyModLogStep("OVERLAY_FALLBACK_LOOP", "Polling Activity on background thread (will call runOnUiThread)");
    for (int attempt = 0; attempt < 120; ++attempt) {
        int res = tryAttachOverlayOnCurrentThread(env, /*onMainThread=*/false);
        if (res != 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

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

    // Never make JNI calls if the calling thread already has an unhandled Java exception
    if (env->ExceptionCheck()) {
        if (attached) g_vm->DetachCurrentThread();
        return;
    }

    jstring jText = newSafeJavaString(env, utf8Text);
    if (jText) {
        env->CallStaticVoidMethod(cls, method, jText, static_cast<jint>(durationMs));
        env->DeleteLocalRef(jText);
        clearException(env, "OverlayNotifySubtitle");
    }

    if (attached) {
        g_vm->DetachCurrentThread();
    }
}

void OverlayClearSubtitle() {
    if (!g_vm) return;

    jclass cls = nullptr;
    jmethodID method = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_jniMutex);
        cls = g_overlayClass;
        method = g_clearSubtitleMethod;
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

    if (env->ExceptionCheck()) {
        if (attached) g_vm->DetachCurrentThread();
        return;
    }

    env->CallStaticVoidMethod(cls, method);
    clearException(env, "OverlayClearSubtitle");

    if (attached) {
        g_vm->DetachCurrentThread();
    }
}
