#pragma once

#include <cstddef>
#include <cstdint>

constexpr const char* kMyModSymbolsLogPath =
    "/storage/emulated/0/Android/data/com.rockstargames.gtavc/files/mymod_symbols.log";
constexpr const char* kMyModCrashLogPath =
    "/storage/emulated/0/Android/data/com.rockstargames.gtavc/files/mymod_crash.log";

// Initializes the realtime log file (truncating previous session log) and records
// libMyMod.so's own base address for crash reporting.
void MyModLoggerInit();

// Updates the lock-free / async-signal-safe "last executed step" breadcrumb AND
// appends a timestamped line to mymod_symbols.log with immediate fflush(fp).
void MyModLogStep(const char* stepTag, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

// Appends a raw line to mymod_symbols.log with immediate fflush(fp) (without changing last step).
void MyModLogRaw(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Updates only the async-signal-safe last step marker (fast path for hot hooks).
void MyModSetLastStep(const char* stepName);

// Records libGTAVC.so base address so crash dumps can print exact file offsets for PC/LR.
void MyModSetTargetLibBase(uintptr_t baseAddr);

// Installs sigaction handlers (SA_SIGINFO | SA_ONSTACK) for SIGSEGV, SIGABRT, SIGBUS, SIGILL
// that dump fault address, PC/LR/SP/CPSR/R0-R12 registers, and the last executed step
// to mymod_crash.log before chaining to the previous handler.
void MyModInstallCrashHandler();
