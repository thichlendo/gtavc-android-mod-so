#pragma once

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

// Lightweight ARMv7 / Thumb-2 inline function hook (Substrate-compatible API).
// Safely hooks ARM or Thumb-2 functions on armeabi-v7a and returns an executable
// trampoline in *result to invoke the original function.
bool MSHookFunction(void* symbol, void* replace, void** result);

#ifdef __cplusplus
}
#endif
