#include "gtavc_mods.h"
#include "gtavc_symbols.h"
#include "overlay_jni.h"

#include <android/log.h>
#include <atomic>
#include <jni.h>
#include <thread>

#define MAIN_LOG_TAG "MyMod"
#define MAIN_LOGI(...) __android_log_print(ANDROID_LOG_INFO, MAIN_LOG_TAG, __VA_ARGS__)

namespace {
std::atomic<bool> g_initialized{false};
}

extern "C" __attribute__((visibility("default")))
jint JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
    if (!g_initialized.exchange(true)) {
        MAIN_LOGI("libMyMod.so loaded (armeabi-v7a) - starting background init threads");

        // Thread 1: wait for libGTAVC.so, scan .dynsym + dlsym, install inline hooks
        std::thread([]() {
            if (InitGtAvcSymbols()) {
                InstallGtAvcHooks();
            }
        }).detach();

        // Thread 2: locate current Activity and attach transparent Android FrameLayout overlay
        std::thread([vm]() {
            InitOverlayJni(vm);
        }).detach();
    }

    return JNI_VERSION_1_6;
}
