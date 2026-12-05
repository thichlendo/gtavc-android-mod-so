#include "SubstrateHook.h"
#include "shadowhook.h"

#include <android/log.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>

#define HOOK_LOG_TAG "MyModHook"
#define HOOK_LOGI(...) __android_log_print(ANDROID_LOG_INFO, HOOK_LOG_TAG, __VA_ARGS__)
#define HOOK_LOGW(...) __android_log_print(ANDROID_LOG_WARN, HOOK_LOG_TAG, __VA_ARGS__)
#define HOOK_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, HOOK_LOG_TAG, __VA_ARGS__)

namespace {
std::mutex g_hookMutex;
bool g_shadowHookReady = false;
int g_shadowHookInitErr = -1;

void writeDiag(char* errBuf, size_t errBufSize, const char* fmt, ...) {
    if (!errBuf || errBufSize == 0) return;
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(errBuf, errBufSize, fmt, args);
    va_end(args);
}
} // namespace

extern "C" int MSHookInit(void) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    if (!g_shadowHookReady) {
        g_shadowHookInitErr = shadowhook_init(SHADOWHOOK_MODE_UNIQUE, true);
        if (g_shadowHookInitErr == SHADOWHOOK_ERRNO_OK) {
            g_shadowHookReady = true;
            HOOK_LOGI("ShadowHook initialized (%s, UNIQUE mode)", shadowhook_get_version());
        } else {
            HOOK_LOGE("ShadowHook init failed: %d (%s)",
                      g_shadowHookInitErr,
                      shadowhook_to_errmsg(g_shadowHookInitErr));
        }
    }
    return g_shadowHookInitErr;
}

extern "C" bool MSHookFunctionEx(
    void* symbol, void* replace, void** result, char* errBuf, size_t errBufSize) {
    if (!symbol || !replace) {
        writeDiag(errBuf, errBufSize, "invalid_arg (symbol=%p, replace=%p)", symbol, replace);
        return false;
    }

    int initErr = MSHookInit();
    if (initErr != SHADOWHOOK_ERRNO_OK) {
        writeDiag(errBuf, errBufSize, "shadowhook_init_failed(%d: %s)", initErr, shadowhook_to_errmsg(initErr));
        return false;
    }

    std::lock_guard<std::mutex> lock(g_hookMutex);

    uintptr_t rawAddr = reinterpret_cast<uintptr_t>(symbol);
    const char* isa = (rawAddr & 1u) ? "Thumb" : "ARM";

    // Prefer shadowhook_hook_sym_addr first because it validates ELF symbol size (st_size)
    // and checks internal branch targets before patching.
    void* orig = nullptr;
    void* stub = shadowhook_hook_sym_addr(symbol, replace, &orig);
    int err = shadowhook_get_errno();

    if (!stub && (err == SHADOWHOOK_ERRNO_HOOK_DLINFO || err == SHADOWHOOK_ERRNO_HOOK_DLADDR_CRASH)) {
        HOOK_LOGW("shadowhook_hook_sym_addr(%p, %s) dlinfo miss (%d: %s), trying hook_func_addr",
                  symbol, isa, err, shadowhook_to_errmsg(err));
        orig = nullptr;
        stub = shadowhook_hook_func_addr(symbol, replace, &orig);
        err = shadowhook_get_errno();
    }

    if (!stub) {
        const char* errMsg = shadowhook_to_errmsg(err);
        HOOK_LOGE("ShadowHook failed on %p (%s): errno=%d (%s)", symbol, isa, err, errMsg);
        writeDiag(errBuf, errBufSize, "shadowhook_failed(isa=%s, errno=%d: %s)", isa, err, errMsg);
        return false;
    }

    if (result) {
        *result = orig;
    }

    HOOK_LOGI("ShadowHook OK on %p (%s) -> replace=%p orig=%p stub=%p",
              symbol, isa, replace, orig, stub);
    writeDiag(errBuf, errBufSize, "OK(isa=%s, orig=%p, stub=%p)", isa, orig, stub);
    return true;
}

extern "C" bool MSHookFunction(void* symbol, void* replace, void** result) {
    return MSHookFunctionEx(symbol, replace, result, nullptr, 0);
}
