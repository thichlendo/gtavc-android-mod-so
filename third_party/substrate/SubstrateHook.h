#pragma once

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

// Initializes the underlying ARM32/Thumb-2 inline hook engine (ByteDance ShadowHook).
// Safe to call multiple times; returns 0 on success or ShadowHook errno on failure.
int MSHookInit(void);

// Production-grade ARMv7 / Thumb-2 inline function hook (Substrate-compatible API,
// backed by ByteDance ShadowHook v1.0.10 with full ARM32, Thumb-16, Thumb-32,
// IT-block, CBZ/CBNZ, ADD Rd,PC, BL/BLX, LDR/ADR PC-relative relocation).
// Returns true on success and stores the executable trampoline in *result.
bool MSHookFunction(void* symbol, void* replace, void** result);

// Extended variant that fills errBuf (if non-null) with diagnostic details on success/failure.
bool MSHookFunctionEx(void* symbol, void* replace, void** result, char* errBuf, size_t errBufSize);

#ifdef __cplusplus
}
#endif
