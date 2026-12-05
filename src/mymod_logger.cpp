#include "mymod_logger.h"

#include <android/log.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#define LOG_TAG "MyModDiag"

namespace {

std::mutex g_logMutex;
FILE* g_logFile = nullptr;
bool g_loggerInitialized = false;
std::chrono::steady_clock::time_point g_startTime;

// Async-signal-safe state read by the crash handler
char g_lastStepBuf[256] = "uninitialized";
std::atomic<uintptr_t> g_targetLibBase{0};
std::atomic<uintptr_t> g_myModBase{0};
std::atomic<bool> g_crashHandlerInstalled{false};
std::atomic<int> g_inCrashHandler{0};

constexpr int kCrashSignals[] = {SIGSEGV, SIGABRT, SIGBUS, SIGILL};
struct sigaction g_prevActions[4] = {};

// 64KB alternate signal stack so stack overflows can still be caught and logged
alignas(16) uint8_t g_altStackMem[65536];

pid_t getThreadId() {
    return static_cast<pid_t>(syscall(SYS_gettid));
}

void ensureParentDir(const char* filePath) {
    if (!filePath) return;
    std::string path(filePath);
    size_t pos = path.find_last_of('/');
    if (pos == std::string::npos) return;
    std::string dir = path.substr(0, pos);
    for (size_t i = 1; i < dir.size(); ++i) {
        if (dir[i] == '/') {
            std::string sub = dir.substr(0, i);
            mkdir(sub.c_str(), 0755);
        }
    }
    mkdir(dir.c_str(), 0755);
}

void openLogFileLocked(bool truncate) {
    if (g_logFile) return;
    ensureParentDir(kMyModSymbolsLogPath);
    g_logFile = std::fopen(kMyModSymbolsLogPath, truncate ? "w" : "a");
    if (g_logFile) {
        // Line-buffered + explicit fflush after every line
        std::setvbuf(g_logFile, nullptr, _IONBF, 0);
    }
}

void writeStepBuffer(const char* text) {
    if (!text) return;
    size_t i = 0;
    while (i + 1 < sizeof(g_lastStepBuf) && text[i] != '\0') {
        g_lastStepBuf[i] = text[i];
        ++i;
    }
    g_lastStepBuf[i] = '\0';
}

// --- Async-signal-safe formatting helpers (NO malloc / stdio) ---

void safeWriteStr(int fd, const char* s) {
    if (fd < 0 || !s) return;
    size_t len = 0;
    while (s[len] != '\0') ++len;
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, s + written, len - written);
        if (n <= 0) break;
        written += static_cast<size_t>(n);
    }
}

void safeWriteHex32(int fd, uint32_t val) {
    char buf[11];
    buf[0] = '0';
    buf[1] = 'x';
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 8; ++i) {
        buf[2 + i] = kHex[(val >> (28 - i * 4)) & 0xF];
    }
    buf[10] = '\0';
    safeWriteStr(fd, buf);
}

void safeWriteDec(int fd, int64_t val) {
    char buf[32];
    int pos = 0;
    uint64_t u = 0;
    if (val < 0) {
        buf[pos++] = '-';
        u = static_cast<uint64_t>(-(val + 1)) + 1ULL;
    } else {
        u = static_cast<uint64_t>(val);
    }
    char rev[24];
    int rlen = 0;
    if (u == 0) {
        rev[rlen++] = '0';
    } else {
        while (u > 0 && rlen < 23) {
            rev[rlen++] = static_cast<char>('0' + (u % 10));
            u /= 10;
        }
    }
    while (rlen > 0) {
        buf[pos++] = rev[--rlen];
    }
    buf[pos] = '\0';
    safeWriteStr(fd, buf);
}

const char* signalName(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGABRT: return "SIGABRT";
        case SIGBUS:  return "SIGBUS";
        case SIGILL:  return "SIGILL";
        default:      return "UNKNOWN";
    }
}

void writeAddrWithOffset(int fd, const char* label, uint32_t addr,
                         uint32_t gtavcBase, uint32_t mymodBase) {
    safeWriteStr(fd, label);
    safeWriteHex32(fd, addr);
    if (gtavcBase != 0 && addr >= gtavcBase && (addr - gtavcBase) < 0x04000000u) {
        safeWriteStr(fd, " (libGTAVC.so+");
        safeWriteHex32(fd, addr - gtavcBase);
        safeWriteStr(fd, ")");
    } else if (mymodBase != 0 && addr >= mymodBase && (addr - mymodBase) < 0x01000000u) {
        safeWriteStr(fd, " (libMyMod.so+");
        safeWriteHex32(fd, addr - mymodBase);
        safeWriteStr(fd, ")");
    }
    safeWriteStr(fd, "\n");
}

void crashSignalHandler(int sig, siginfo_t* info, void* uctxVoid) {
    int slot = -1;
    for (int i = 0; i < 4; ++i) {
        if (kCrashSignals[i] == sig) {
            slot = i;
            break;
        }
    }

    // Prevent recursive crash handler re-entry
    if (g_inCrashHandler.exchange(1) == 0) {
        int fd = open(kMyModCrashLogPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            uint32_t gtavcBase = static_cast<uint32_t>(g_targetLibBase.load(std::memory_order_relaxed));
            uint32_t mymodBase = static_cast<uint32_t>(g_myModBase.load(std::memory_order_relaxed));

            safeWriteStr(fd, "=== libMyMod.so CRASH REPORT ===\n");
            safeWriteStr(fd, "Signal: ");
            safeWriteStr(fd, signalName(sig));
            safeWriteStr(fd, " (");
            safeWriteDec(fd, sig);
            safeWriteStr(fd, ")\n");

            if (info) {
                safeWriteStr(fd, "si_code: ");
                safeWriteDec(fd, info->si_code);
                safeWriteStr(fd, "\n");
                writeAddrWithOffset(fd, "si_addr: ",
                                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(info->si_addr)),
                                    gtavcBase, mymodBase);
            }

            safeWriteStr(fd, "pid: ");
            safeWriteDec(fd, getpid());
            safeWriteStr(fd, " tid: ");
            safeWriteDec(fd, getThreadId());
            safeWriteStr(fd, "\n");

            safeWriteStr(fd, "last_step: ");
            safeWriteStr(fd, g_lastStepBuf);
            safeWriteStr(fd, "\n");

            safeWriteStr(fd, "libGTAVC.so base: ");
            safeWriteHex32(fd, gtavcBase);
            safeWriteStr(fd, "\nlibMyMod.so base: ");
            safeWriteHex32(fd, mymodBase);
            safeWriteStr(fd, "\n");

#if defined(__arm__)
            if (uctxVoid) {
                const auto* uc = static_cast<const ucontext_t*>(uctxVoid);
                const auto& m = uc->uc_mcontext;
                safeWriteStr(fd, "--- ARM32 Registers ---\n");
                writeAddrWithOffset(fd, "PC:   ", static_cast<uint32_t>(m.arm_pc), gtavcBase, mymodBase);
                writeAddrWithOffset(fd, "LR:   ", static_cast<uint32_t>(m.arm_lr), gtavcBase, mymodBase);
                safeWriteStr(fd, "SP:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_sp));
                safeWriteStr(fd, "  CPSR: "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_cpsr));
                safeWriteStr(fd, (m.arm_cpsr & 0x20u) ? " (Thumb)\n" : " (ARM)\n");
                safeWriteStr(fd, "R0:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r0));
                safeWriteStr(fd, "  R1:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r1));
                safeWriteStr(fd, "  R2:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r2));
                safeWriteStr(fd, "  R3:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r3));
                safeWriteStr(fd, "\nR4:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r4));
                safeWriteStr(fd, "  R5:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r5));
                safeWriteStr(fd, "  R6:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r6));
                safeWriteStr(fd, "  R7:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r7));
                safeWriteStr(fd, "\nR8:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r8));
                safeWriteStr(fd, "  R9:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r9));
                safeWriteStr(fd, "  R10:  "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_r10));
                safeWriteStr(fd, "  FP:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_fp));
                safeWriteStr(fd, "\nIP:   "); safeWriteHex32(fd, static_cast<uint32_t>(m.arm_ip));
                safeWriteStr(fd, "  FAULT: "); safeWriteHex32(fd, static_cast<uint32_t>(m.fault_address));
                safeWriteStr(fd, "\n");
            }
#else
            (void)uctxVoid;
#endif
            fsync(fd);
            close(fd);
        }

        // Also append a brief crash trailer into mymod_symbols.log via async-signal-safe fd
        int sfd = open(kMyModSymbolsLogPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (sfd >= 0) {
            safeWriteStr(sfd, "\n[CRASH] signal=");
            safeWriteStr(sfd, signalName(sig));
            if (info) {
                safeWriteStr(sfd, " si_addr=");
                safeWriteHex32(sfd, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(info->si_addr)));
            }
#if defined(__arm__)
            if (uctxVoid) {
                const auto* uc = static_cast<const ucontext_t*>(uctxVoid);
                safeWriteStr(sfd, " pc=");
                safeWriteHex32(sfd, static_cast<uint32_t>(uc->uc_mcontext.arm_pc));
                safeWriteStr(sfd, " lr=");
                safeWriteHex32(sfd, static_cast<uint32_t>(uc->uc_mcontext.arm_lr));
            }
#endif
            safeWriteStr(sfd, " last_step=");
            safeWriteStr(sfd, g_lastStepBuf);
            safeWriteStr(sfd, "\n");
            fsync(sfd);
            close(sfd);
        }
    }

    // Chain to the previous signal handler or restore default disposition so Android tombstone runs
    if (slot >= 0) {
        const struct sigaction& prev = g_prevActions[slot];
        if ((prev.sa_flags & SA_SIGINFO) && prev.sa_sigaction) {
            prev.sa_sigaction(sig, info, uctxVoid);
            return;
        }
        if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN && prev.sa_handler != nullptr) {
            prev.sa_handler(sig);
            return;
        }
    }

    struct sigaction dfl = {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, nullptr);
    raise(sig);
}

} // namespace

void MyModLoggerInit() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_loggerInitialized) return;
    g_loggerInitialized = true;
    g_startTime = std::chrono::steady_clock::now();

    Dl_info dli = {};
    if (dladdr(reinterpret_cast<const void*>(&MyModLoggerInit), &dli) && dli.dli_fbase) {
        g_myModBase.store(reinterpret_cast<uintptr_t>(dli.dli_fbase), std::memory_order_relaxed);
    }

    writeStepBuffer("logger_init");
    openLogFileLocked(/*truncate=*/true);

    if (g_logFile) {
        std::fprintf(g_logFile,
                     "=== libMyMod.so Realtime Diagnostic Log (armeabi-v7a) ===\n"
                     "pid=%d tid=%d mymod_base=0x%08x\n"
                     "=========================================================\n",
                     static_cast<int>(getpid()),
                     static_cast<int>(getThreadId()),
                     static_cast<unsigned>(g_myModBase.load(std::memory_order_relaxed)));
        std::fflush(g_logFile);
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "Realtime logger initialized (file=%s, mymod_base=0x%08x)",
                        g_logFile ? "OPEN" : "UNAVAILABLE",
                        static_cast<unsigned>(g_myModBase.load(std::memory_order_relaxed)));
}

void MyModSetLastStep(const char* stepName) {
    writeStepBuffer(stepName);
}

void MyModSetTargetLibBase(uintptr_t baseAddr) {
    g_targetLibBase.store(baseAddr, std::memory_order_relaxed);
}

void MyModLogStep(const char* stepTag, const char* fmt, ...) {
    char msg[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    char breadcrumb[256];
    std::snprintf(breadcrumb, sizeof(breadcrumb), "%s: %.200s", stepTag ? stepTag : "step", msg);
    writeStepBuffer(breadcrumb);

    long long elapsedMs = 0;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (!g_loggerInitialized) {
            g_startTime = std::chrono::steady_clock::now();
            g_loggerInitialized = true;
        }
        elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - g_startTime)
                        .count();
        if (!g_logFile) {
            openLogFileLocked(/*truncate=*/false);
        }
        if (g_logFile) {
            std::fprintf(g_logFile, "[+%06lldms][tid=%d][%s] %s\n",
                         elapsedMs,
                         static_cast<int>(getThreadId()),
                         stepTag ? stepTag : "STEP",
                         msg);
            std::fflush(g_logFile);
        }
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "[%s] %s",
                        stepTag ? stepTag : "STEP", msg);
}

void MyModLogRaw(const char* fmt, ...) {
    char msg[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (!g_logFile) {
            openLogFileLocked(/*truncate=*/false);
        }
        if (g_logFile) {
            std::fprintf(g_logFile, "%s\n", msg);
            std::fflush(g_logFile);
        }
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "%s", msg);
}

void MyModInstallCrashHandler() {
    if (g_crashHandlerInstalled.exchange(true)) return;

    // Install alternate signal stack for stack-overflow resilience
    stack_t ss = {};
    ss.ss_sp = g_altStackMem;
    ss.ss_size = sizeof(g_altStackMem);
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);

    struct sigaction sa = {};
    sa.sa_sigaction = crashSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;

    int installed = 0;
    for (int i = 0; i < 4; ++i) {
        if (sigaction(kCrashSignals[i], &sa, &g_prevActions[i]) == 0) {
            ++installed;
        }
    }

    MyModLogStep("CRASH_HANDLER", "Installed sigaction for %d/4 signals (SIGSEGV, SIGABRT, SIGBUS, SIGILL) -> %s",
                 installed, kMyModCrashLogPath);
}
