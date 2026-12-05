#include "gtavc_mods.h"
#include "gtavc_symbols.h"
#include "mymod_logger.h"
#include "overlay_jni.h"

#include <atomic>
#include <jni.h>
#include <thread>

namespace {
std::atomic<bool> g_initialized{false};
}

extern "C" __attribute__((visibility("default")))
jint JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
    if (!g_initialized.exchange(true)) {
        // 1. Initialize realtime diagnostic logger (fflush after every line) & crash sigaction handler FIRST
        MyModLoggerInit();
        MyModInstallCrashHandler();
        MyModLogStep("JNI_ONLOAD", "libMyMod.so loaded (armeabi-v7a, vm=%p)", vm);

        // 2. Capture Android Main Thread ALooper synchronously while inside JNI_OnLoad
        OverlayJniOnLoad(vm);

        // 3. Thread 1: wait for libGTAVC.so, verify v1.07-v1.12 symbols/ABI, install ShadowHook hooks
        std::thread([]() {
            MyModLogStep("THREAD_HOOKS", "Hook worker thread started");
            if (InitGtAvcSymbols()) {
                InstallGtAvcHooks();
            }
        }).detach();

        // 4. Thread 2: wait for libGTAVC.so, then dispatch DEX load & OverlayManager.attach onto UI thread
        std::thread([vm]() {
            MyModLogStep("THREAD_UI", "Overlay worker thread started");
            InitOverlayJni(vm);
        }).detach();
    }

    return JNI_VERSION_1_6;
}
