#include "gtavc_mods.h"
#include "gtavc_symbols.h"
#include "gtavc_vi_translator.h"
#include "mymod_logger.h"
#include "overlay_jni.h"
#include "SubstrateHook.h"

#include <android/log.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#define MOD_LOG_TAG "MyModGame"
#define MOD_LOGI(...) __android_log_print(ANDROID_LOG_INFO, MOD_LOG_TAG, __VA_ARGS__)
#define MOD_LOGW(...) __android_log_print(ANDROID_LOG_WARN, MOD_LOG_TAG, __VA_ARGS__)

namespace {

// Verified ARM32 AAPCS function pointer typedefs matching libGTAVC.so v1.07
using FnVoid0 = void (*)();
using FnScalar1 = void (*)(uintptr_t);
using FnScalar2 = void (*)(uintptr_t, uintptr_t);
using FnScalar3 = void (*)(uintptr_t, uintptr_t, uintptr_t);
using FnScalar4 = void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
using FnScalar5 = void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);

using FnFindPlayerPed0 = void* (*)();
using FnFindPlayerPed1 = void* (*)(int32_t playerId);
using FnFindPlayerVehicle0 = void* (*)();
using FnFindPlayerVehicle1 = void* (*)(int32_t playerId);
using FnFindPlayerVehicle2 = void* (*)(int32_t playerId, bool includeRemote);
using FnPedGiveWeapon = int32_t (*)(void* ped, int32_t weaponType, uint32_t ammo, bool likeUnused);
using FnPedSetAmmo = void (*)(void* ped, int32_t weaponType, uint32_t ammo);
using FnPedSetCurrentWeapon = void (*)(void* ped, int32_t weaponType);
using FnPedAddWeaponModel = void (*)(void* ped, int32_t modelId);
using FnPedRemoveWeaponModel = void (*)(void* ped, int32_t modelId);
using FnPedSetModelIndex = void (*)(void* ped, uint32_t modelId);
using FnPedDeleteRwObject = void (*)(void* ped);
using FnPedUndress = void (*)(void* ped, const char* modelName);
using FnPedDress = void (*)(void* ped);
using FnGetWeaponInfo = void* (*)(int32_t weaponType);
using FnRequestModel = void (*)(int32_t modelId, int32_t flags);
using FnLoadAllRequestedModels = void (*)(bool priorityOnly);
using FnSetModelIsDeletable = void (*)(int32_t modelId);
using FnDirectoryFindItem = bool (*)(void* dir, const char* name, uint32_t* outOffset, uint32_t* outSize);
using FnVehicleCheat = void (*)(int32_t modelId);
using FnHealthCheat = void (*)(uint8_t showHelp);
using FnWantedSetLevel = void (*)(void* wanted, int32_t level);
using FnVehicleFix = void (*)(void* veh);
using FnDamageResetStatus = void (*)(void* dmgMgr);
using FnForceWeatherNow = void (*)(int16_t weatherType);
using FnPadGetPad = void* (*)(int32_t padNumber);
using FnPadGetAxis = int16_t (*)(void* pad);

// Original trampoline pointers
FnVoid0 g_origGameProcess = nullptr;
FnVoid0 g_origTimerUpdate = nullptr;
void* g_origAddMessageRaw = nullptr;
void* g_origAddMessageJumpQRaw = nullptr;
void* g_origAddBigMessageRaw = nullptr;
void* g_origHudSetMessageRaw = nullptr;
void* g_origHudSetHelpMessageRaw = nullptr;

// Per-hook text encoding discovered from the real mangled symbol in libGTAVC.so
TextParamEncoding g_encAddMessage = TextParamEncoding::Ucs2;
TextParamEncoding g_encAddMessageJumpQ = TextParamEncoding::Ucs2;
TextParamEncoding g_encAddBigMessage = TextParamEncoding::Ucs2;
TextParamEncoding g_encHudSetMessage = TextParamEncoding::Ucs2;
TextParamEncoding g_encHudSetHelpMessage = TextParamEncoding::Ucs2;

// Permanent static empty strings passed to original GTA subtitle functions when Vietnamese
// translation is ON so the game keeps exact message timing without rendering English underneath.
static uint16_t kEmptyUcs2[1] = {0};
static char     kEmptyUtf8[1] = {0};
static uint32_t kEmptyWide32[1] = {0};

// One-shot diagnostic flags
std::atomic<bool> g_loggedFirstGameProcess{false};
std::atomic<bool> g_loggedFirstTimerUpdate{false};
std::atomic<bool> g_loggedFirstAddMessage{false};
std::atomic<bool> g_loggedFirstAddMessageJumpQ{false};
std::atomic<bool> g_loggedFirstAddBigMessage{false};
std::atomic<bool> g_loggedFirstHudSetMessage{false};
std::atomic<bool> g_loggedFirstHudSetHelpMessage{false};

// Continuous cheat state (written atomically from UI thread, applied ONLY inside CGame::Process)
std::atomic<bool> g_godMode{false};
std::atomic<bool> g_infiniteAmmo{false};
std::atomic<bool> g_neverWanted{false};
std::atomic<bool> g_hasPendingTimeScale{false};
std::atomic<float> g_pendingTimeScale{1.0f};
bool g_godModeWasActive = false;

// Vehicle continuous feature state
std::atomic<bool> g_vehicleSpeedEnabled{false};
std::atomic<float> g_vehicleSpeedMultiplier{1.0f};
std::atomic<bool> g_flyingCarsEnabled{false};
std::atomic<float> g_flyingSpeedMultiplier{1.0f};
std::atomic<bool> g_noVehicleScratch{false};
bool g_flyingWasActive = false;
bool g_noScratchWasActive = false;
void* g_lastProtectedVehicle = nullptr;

// Weapon Damage Multiplier & Free Aim state (snapshotted on Main Game Thread once CWeaponInfo is ready)
bool g_weaponDefaultsCaptured = false;
int32_t g_defaultWeaponDamage[GtAvcOffsets::kMaxWeaponTypes] = {};
uint32_t g_defaultWeaponFlags[GtAvcOffsets::kMaxWeaponTypes] = {};
uint8_t g_defaultUseMouse3rdPerson = 0;
bool g_capturedMouse3rdPerson = false;

std::atomic<float> g_weaponDamageMult[GtAvcOffsets::kMaxWeaponTypes];
std::atomic<bool> g_weaponDamageDirty{false};
std::atomic<bool> g_freeAimAllWeapons{false};
bool g_freeAimWasActive = false;

// Vietnamese subtitle replacement toggle (ON by default, synced with OverlayManager.java)
std::atomic<bool> g_vietnameseSubEnabled{true};

struct WeaponMultInitializer {
    WeaponMultInitializer() {
        for (size_t i = 0; i < GtAvcOffsets::kMaxWeaponTypes; ++i) {
            g_weaponDamageMult[i].store(1.0f, std::memory_order_relaxed);
        }
    }
};
WeaponMultInitializer g_weaponMultInit;

enum class ActionType {
    AddMoney,
    GiveAllWeapons,
    SpawnVehicle,
    ClearWanted,
    FixVehicle,
    SetWeather,
    PassMission,
    SelectWeapon,
    SetPedModelId,
    SetSpecialCharacter,
    SetOutfit,
};

struct QueuedAction {
    ActionType type;
    int32_t param = 0;
    std::string textParam;
};

std::mutex g_queueMutex;
std::vector<QueuedAction> g_actionQueue;
std::string g_lastSubtitle;
std::mutex g_subMutex;

// --- Safe Memory Validation (prevents SIGSEGV on any invalid/unmapped pointer) ---

std::mutex g_probeMutex;
int g_probePipe[2] = {-1, -1};

bool initProbePipeLocked() {
    if (g_probePipe[0] >= 0 && g_probePipe[1] >= 0) return true;
    if (pipe2(g_probePipe, O_NONBLOCK | O_CLOEXEC) == 0) {
        return true;
    }
    g_probePipe[0] = g_probePipe[1] = -1;
    return false;
}

bool isValidPtr(const void* ptr, size_t size = 4, size_t align = 4) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < 0x10000u || addr > 0xEFFFFFFFu) return false;
    if (align > 1 && (addr & (align - 1)) != 0) return false;
    if (size == 0 || size > 4096) size = 4;
    if (addr > 0xF0000000u - size) return false;

    std::lock_guard<std::mutex> lock(g_probeMutex);
    if (!initProbePipeLocked()) {
        return true; // Bounds & alignment already validated
    }

    // Probe readability of the first and last bytes in kernel space (returns EFAULT instead of SIGSEGV)
    const auto* firstByte = reinterpret_cast<const uint8_t*>(ptr);
    const auto* lastByte = firstByte + (size - 1);
    uint8_t sink = 0;

    ssize_t w1 = write(g_probePipe[1], firstByte, 1);
    if (w1 != 1) return false;
    (void)read(g_probePipe[0], &sink, 1);

    if ((reinterpret_cast<uintptr_t>(firstByte) >> 12) != (reinterpret_cast<uintptr_t>(lastByte) >> 12)) {
        ssize_t w2 = write(g_probePipe[1], lastByte, 1);
        if (w2 != 1) return false;
        (void)read(g_probePipe[0], &sink, 1);
    }
    return true;
}

void enqueueAction(ActionType type, int32_t param = 0) {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_actionQueue.push_back({type, param, {}});
}

void enqueueTextAction(ActionType type, const char* text) {
    if (!text || text[0] == '\0') return;
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_actionQueue.push_back({type, 0, std::string(text)});
}

// --- Subtitle Cleaning, Vietnamese Translation & Native Layer Suppression ---

uintptr_t emptyPtrForEncoding(TextParamEncoding enc) {
    switch (enc) {
        case TextParamEncoding::Ucs2:   return reinterpret_cast<uintptr_t>(kEmptyUcs2);
        case TextParamEncoding::Utf8:   return reinterpret_cast<uintptr_t>(kEmptyUtf8);
        case TextParamEncoding::Wide32: return reinterpret_cast<uintptr_t>(kEmptyWide32);
        default:                        return reinterpret_cast<uintptr_t>(kEmptyUcs2);
    }
}

bool isOurEmptyTextPtr(uintptr_t ptr) {
    return ptr == reinterpret_cast<uintptr_t>(kEmptyUcs2) ||
           ptr == reinterpret_cast<uintptr_t>(kEmptyUtf8) ||
           ptr == reinterpret_cast<uintptr_t>(kEmptyWide32);
}

void appendCodepointUtf8(std::string& out, uint32_t cp) {
    if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
        return;
    }
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string decodeGameTextToCleanUtf8(uintptr_t textPtr, TextParamEncoding enc) {
    if (textPtr < 0x10000u || isOurEmptyTextPtr(textPtr)) {
        return {};
    }
    size_t align = (enc == TextParamEncoding::Ucs2) ? 2 :
                   (enc == TextParamEncoding::Wide32) ? 4 : 1;
    if (!isValidPtr(reinterpret_cast<const void*>(textPtr), align, align)) {
        return {};
    }

    std::string raw;
    raw.reserve(256);

    if (enc == TextParamEncoding::Ucs2) {
        const auto* src = reinterpret_cast<const uint16_t*>(textPtr);
        for (size_t i = 0; i < 512; ++i) {
            // Re-validate when crossing a 4KB page boundary
            if (i > 0 && ((reinterpret_cast<uintptr_t>(src + i) & 0xFFFu) < 2u)) {
                if (!isValidPtr(src + i, 2, 2)) break;
            }
            uint16_t ch = src[i];
            if (ch == 0) break;
            appendCodepointUtf8(raw, ch);
        }
    } else if (enc == TextParamEncoding::Utf8) {
        const auto* src = reinterpret_cast<const unsigned char*>(textPtr);
        for (size_t i = 0; i < 512; ++i) {
            if (i > 0 && ((reinterpret_cast<uintptr_t>(src + i) & 0xFFFu) == 0u)) {
                if (!isValidPtr(src + i, 1, 1)) break;
            }
            unsigned char ch = src[i];
            if (ch == 0) break;
            if (ch < 0x80) {
                raw.push_back(static_cast<char>(ch));
            } else {
                appendCodepointUtf8(raw, ch);
            }
        }
    } else if (enc == TextParamEncoding::Wide32) {
        const auto* src = reinterpret_cast<const uint32_t*>(textPtr);
        for (size_t i = 0; i < 512; ++i) {
            if (i > 0 && ((reinterpret_cast<uintptr_t>(src + i) & 0xFFFu) < 4u)) {
                if (!isValidPtr(src + i, 4, 4)) break;
            }
            uint32_t ch = src[i];
            if (ch == 0) break;
            appendCodepointUtf8(raw, ch);
        }
    } else {
        return {};
    }

    return CleanGtaControlTags(raw);
}

// Intercepts a game subtitle/message pointer.
// Returns the pointer that should be forwarded to the original GTA function:
// - When Vietnamese translation is ON: decodes, cleans ~...~ tags, translates to accented Vietnamese,
//   dispatches to Overlay, and returns a static empty string so the game NEVER draws English underneath.
// - When Vietnamese translation is OFF: returns the untouched original textPtr.
uintptr_t interceptGameSubtitle(uintptr_t textPtr, TextParamEncoding enc, uint32_t durationMs) {
    if (!g_vietnameseSubEnabled.load(std::memory_order_acquire)) {
        return textPtr;
    }

    if (textPtr < 0x10000u || isOurEmptyTextPtr(textPtr)) {
        return emptyPtrForEncoding(enc);
    }

    std::string cleanEn = decodeGameTextToCleanUtf8(textPtr, enc);
    if (cleanEn.empty()) {
        return emptyPtrForEncoding(enc);
    }

    std::string viText = TranslateGtavcToVietnamese(cleanEn);
    if (viText.empty()) {
        return emptyPtrForEncoding(enc);
    }

    bool shouldSend = true;
    {
        std::lock_guard<std::mutex> lock(g_subMutex);
        if (viText == g_lastSubtitle) {
            shouldSend = false;
        } else {
            g_lastSubtitle = viText;
        }
    }

    if (shouldSend) {
        if (durationMs < 2500) durationMs = 4500;
        if (durationMs > 15000) durationMs = 15000;
        OverlayNotifySubtitle(viText.c_str(), static_cast<int32_t>(durationMs));
    }

    return emptyPtrForEncoding(enc);
}

// --- Subtitle Hooks (strictly verified against libGTAVC.so ABI) ---

uintptr_t onAddMessageEnter(uintptr_t a0, uintptr_t a1) {
    if (!g_loggedFirstAddMessage.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CMessages::AddMessage invoked (text=0x%08x, time=%u, enc=%s, viSub=%s)",
                     static_cast<unsigned>(a0), static_cast<unsigned>(a1), TextEncodingName(g_encAddMessage),
                     g_vietnameseSubEnabled.load(std::memory_order_relaxed) ? "ON" : "OFF");
    }
    return interceptGameSubtitle(a0, g_encAddMessage, static_cast<uint32_t>(a1));
}

void hookAddMessage_3(uintptr_t a0, uintptr_t a1, uintptr_t a2) {
    uintptr_t fwd = onAddMessageEnter(a0, a1);
    if (g_origAddMessageRaw) reinterpret_cast<FnScalar3>(g_origAddMessageRaw)(fwd, a1, a2);
}
void hookAddMessage_4(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    uintptr_t fwd = onAddMessageEnter(a0, a1);
    if (g_origAddMessageRaw) reinterpret_cast<FnScalar4>(g_origAddMessageRaw)(fwd, a1, a2, a3);
}
void hookAddMessage_5(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    uintptr_t fwd = onAddMessageEnter(a0, a1);
    if (g_origAddMessageRaw) reinterpret_cast<FnScalar5>(g_origAddMessageRaw)(fwd, a1, a2, a3, a4);
}

uintptr_t onAddMessageJumpQEnter(uintptr_t a0, uintptr_t a1) {
    if (!g_loggedFirstAddMessageJumpQ.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CMessages::AddMessageJumpQ invoked (text=0x%08x, time=%u, enc=%s)",
                     static_cast<unsigned>(a0), static_cast<unsigned>(a1), TextEncodingName(g_encAddMessageJumpQ));
    }
    return interceptGameSubtitle(a0, g_encAddMessageJumpQ, static_cast<uint32_t>(a1));
}

void hookAddMessageJumpQ_3(uintptr_t a0, uintptr_t a1, uintptr_t a2) {
    uintptr_t fwd = onAddMessageJumpQEnter(a0, a1);
    if (g_origAddMessageJumpQRaw) reinterpret_cast<FnScalar3>(g_origAddMessageJumpQRaw)(fwd, a1, a2);
}
void hookAddMessageJumpQ_4(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    uintptr_t fwd = onAddMessageJumpQEnter(a0, a1);
    if (g_origAddMessageJumpQRaw) reinterpret_cast<FnScalar4>(g_origAddMessageJumpQRaw)(fwd, a1, a2, a3);
}
void hookAddMessageJumpQ_5(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    uintptr_t fwd = onAddMessageJumpQEnter(a0, a1);
    if (g_origAddMessageJumpQRaw) reinterpret_cast<FnScalar5>(g_origAddMessageJumpQRaw)(fwd, a1, a2, a3, a4);
}

uintptr_t onAddBigMessageEnter(uintptr_t a0, uintptr_t a1) {
    if (!g_loggedFirstAddBigMessage.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CMessages::AddBigMessage invoked (text=0x%08x, time=%u, enc=%s)",
                     static_cast<unsigned>(a0), static_cast<unsigned>(a1), TextEncodingName(g_encAddBigMessage));
    }
    return interceptGameSubtitle(a0, g_encAddBigMessage, static_cast<uint32_t>(a1));
}

void hookAddBigMessage_3(uintptr_t a0, uintptr_t a1, uintptr_t a2) {
    uintptr_t fwd = onAddBigMessageEnter(a0, a1);
    if (g_origAddBigMessageRaw) reinterpret_cast<FnScalar3>(g_origAddBigMessageRaw)(fwd, a1, a2);
}
void hookAddBigMessage_4(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    uintptr_t fwd = onAddBigMessageEnter(a0, a1);
    if (g_origAddBigMessageRaw) reinterpret_cast<FnScalar4>(g_origAddBigMessageRaw)(fwd, a1, a2, a3);
}
void hookAddBigMessage_5(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    uintptr_t fwd = onAddBigMessageEnter(a0, a1);
    if (g_origAddBigMessageRaw) reinterpret_cast<FnScalar5>(g_origAddBigMessageRaw)(fwd, a1, a2, a3, a4);
}

uintptr_t onHudSetMessageEnter(uintptr_t a0) {
    if (!g_loggedFirstHudSetMessage.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CHud::SetMessage invoked (text=0x%08x, enc=%s)",
                     static_cast<unsigned>(a0), TextEncodingName(g_encHudSetMessage));
    }
    return interceptGameSubtitle(a0, g_encHudSetMessage, 4500);
}

void hookHudSetMessage_1(uintptr_t a0) {
    uintptr_t fwd = onHudSetMessageEnter(a0);
    if (g_origHudSetMessageRaw) reinterpret_cast<FnScalar1>(g_origHudSetMessageRaw)(fwd);
}
void hookHudSetMessage_2(uintptr_t a0, uintptr_t a1) {
    uintptr_t fwd = onHudSetMessageEnter(a0);
    if (g_origHudSetMessageRaw) reinterpret_cast<FnScalar2>(g_origHudSetMessageRaw)(fwd, a1);
}

uintptr_t onHudSetHelpMessageEnter(uintptr_t a0, uintptr_t a2) {
    if (!g_loggedFirstHudSetHelpMessage.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CHud::SetHelpMessage invoked (text=0x%08x, enc=%s)",
                     static_cast<unsigned>(a0), TextEncodingName(g_encHudSetHelpMessage));
    }
    bool permanent = (a2 & 0xFFu) != 0;
    return interceptGameSubtitle(a0, g_encHudSetHelpMessage, permanent ? 6500 : 4500);
}

void hookHudSetHelpMessage_2(uintptr_t a0, uintptr_t a1) {
    uintptr_t fwd = onHudSetHelpMessageEnter(a0, 0);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar2>(g_origHudSetHelpMessageRaw)(fwd, a1);
}
void hookHudSetHelpMessage_3(uintptr_t a0, uintptr_t a1, uintptr_t a2) {
    uintptr_t fwd = onHudSetHelpMessageEnter(a0, a2);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar3>(g_origHudSetHelpMessageRaw)(fwd, a1, a2);
}
void hookHudSetHelpMessage_4(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    uintptr_t fwd = onHudSetHelpMessageEnter(a0, a2);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar4>(g_origHudSetHelpMessageRaw)(fwd, a1, a2, a3);
}
void hookHudSetHelpMessage_5(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    uintptr_t fwd = onHudSetHelpMessageEnter(a0, a2);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar5>(g_origHudSetHelpMessageRaw)(fwd, a1, a2, a3, a4);
}

// --- Safe Main-Game-Thread Helpers (called ONLY inside CGame::Process) ---

uint8_t* safeGetActivePlayerInfo() {
    if (!g_symbols.worldPlayers.address || !isValidPtr(g_symbols.worldPlayers.address, GtAvcOffsets::kPlayerInfoSize, 4)) {
        return nullptr;
    }
    uint32_t idx = 0;
    if (g_symbols.worldPlayerInFocus.address && isValidPtr(g_symbols.worldPlayerInFocus.address, 1, 1)) {
        idx = *reinterpret_cast<const uint8_t*>(g_symbols.worldPlayerInFocus.address);
        if (idx > 1) idx = 0;
    }
    uint8_t* info = reinterpret_cast<uint8_t*>(g_symbols.worldPlayers.address) + idx * GtAvcOffsets::kPlayerInfoSize;
    if (!isValidPtr(info, GtAvcOffsets::kPlayerInfoSize, 4)) return nullptr;
    return info;
}

void* safeFindPlayerPed() {
    void* ped = nullptr;
    if (g_symbols.findPlayerPed.address) {
        if (g_symbols.findPlayerPed.sig.valid && g_symbols.findPlayerPed.sig.paramCount == 1) {
            ped = reinterpret_cast<FnFindPlayerPed1>(g_symbols.findPlayerPed.address)(-1);
        } else {
            ped = reinterpret_cast<FnFindPlayerPed0>(g_symbols.findPlayerPed.address)();
        }
    } else if (uint8_t* info = safeGetActivePlayerInfo()) {
        ped = *reinterpret_cast<void**>(info + GtAvcOffsets::kPlayerInfoPed);
    }

    if (!isValidPtr(ped, 0x620, 4)) {
        return nullptr;
    }
    return ped;
}

void* safeFindPlayerVehicle() {
    void* veh = nullptr;
    if (g_symbols.findPlayerVehicle.address) {
        if (g_symbols.findPlayerVehicle.sig.valid && g_symbols.findPlayerVehicle.sig.paramCount == 2) {
            veh = reinterpret_cast<FnFindPlayerVehicle2>(g_symbols.findPlayerVehicle.address)(-1, false);
        } else if (g_symbols.findPlayerVehicle.sig.valid && g_symbols.findPlayerVehicle.sig.paramCount == 1) {
            veh = reinterpret_cast<FnFindPlayerVehicle1>(g_symbols.findPlayerVehicle.address)(-1);
        } else {
            veh = reinterpret_cast<FnFindPlayerVehicle0>(g_symbols.findPlayerVehicle.address)();
        }
    } else if (void* ped = safeFindPlayerPed()) {
        auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
        if (pedBytes[GtAvcOffsets::kPedInVehicle] != 0) {
            veh = *reinterpret_cast<void**>(pedBytes + GtAvcOffsets::kPedMyVehicle);
        }
    }

    if (!isValidPtr(veh, 0x2B0, 4)) {
        return nullptr;
    }
    return veh;
}

void* safeGetWeaponInfo(int32_t weaponType) {
    if (!g_symbols.getWeaponInfo.address || weaponType < 0 || weaponType > 36) {
        return nullptr;
    }
    void* wi = reinterpret_cast<FnGetWeaponInfo>(g_symbols.getWeaponInfo.address)(weaponType);
    if (!isValidPtr(wi, 0x64, 4)) {
        return nullptr;
    }
    return wi;
}

void setEntityProofs(uint8_t* entityBytes, bool enable) {
    if (!entityBytes) return;
    if (enable) {
        entityBytes[GtAvcOffsets::kEntityFlags56] |= GtAvcOffsets::kProofMask56;
        entityBytes[GtAvcOffsets::kEntityFlags57] |= GtAvcOffsets::kProofMask57;
    } else {
        entityBytes[GtAvcOffsets::kEntityFlags56] &= static_cast<uint8_t>(~GtAvcOffsets::kProofMask56);
        entityBytes[GtAvcOffsets::kEntityFlags57] &= static_cast<uint8_t>(~GtAvcOffsets::kProofMask57);
    }
}

void executeAddMoney(int32_t amount) {
    uint8_t* playerInfo = safeGetActivePlayerInfo();
    void* ped = safeFindPlayerPed();
    if (!playerInfo || !ped) {
        MyModLogStep("CHEAT_EXEC", "AddMoney(%d) skipped: player not ready (info=%p, ped=%p)",
                     amount, playerInfo, ped);
        return;
    }

    void* infoPed = *reinterpret_cast<void**>(playerInfo + GtAvcOffsets::kPlayerInfoPed);
    if (infoPed != ped) {
        MyModLogStep("CHEAT_EXEC", "AddMoney(%d) skipped: Players[0].m_pPed mismatch (%p vs %p)",
                     amount, infoPed, ped);
        return;
    }

    auto* moneyPtr = reinterpret_cast<int32_t*>(playerInfo + GtAvcOffsets::kPlayerInfoMoney);
    auto* displayMoneyPtr = reinterpret_cast<int32_t*>(playerInfo + GtAvcOffsets::kPlayerInfoDisplayMoney);

    int64_t nextMoney = static_cast<int64_t>(*moneyPtr) + static_cast<int64_t>(amount);
    if (nextMoney < 0) nextMoney = 0;
    if (nextMoney > 999999999LL) nextMoney = 999999999LL;

    *moneyPtr = static_cast<int32_t>(nextMoney);
    *displayMoneyPtr = static_cast<int32_t>(nextMoney);

    MyModLogStep("CHEAT_EXEC", "AddMoney(+%d) OK -> m_nMoney(+0xA0)=%d, m_nDisplayMoney(+0xA4)=%d",
                 amount, *moneyPtr, *displayMoneyPtr);
}

void preloadWeaponModels(const int32_t* weaponTypes, size_t count, std::vector<int32_t>& outRequestedModels) {
    outRequestedModels.clear();
    if (!g_symbols.requestModel.address || !g_symbols.loadAllRequestedModels.address) {
        return;
    }

    auto reqModel = reinterpret_cast<FnRequestModel>(g_symbols.requestModel.address);
    auto loadModels = reinterpret_cast<FnLoadAllRequestedModels>(g_symbols.loadAllRequestedModels.address);

    auto addModel = [&](int32_t modelId) {
        if (modelId <= 0 || modelId > 5000) return;
        if (std::find(outRequestedModels.begin(), outRequestedModels.end(), modelId) == outRequestedModels.end()) {
            outRequestedModels.push_back(modelId);
            // Flag 2 = STREAMING_MISSION_REQUIRED: guarantees models stay loaded during GiveWeapon/SetAmmo
            reqModel(modelId, 2);
        }
    };

    for (size_t i = 0; i < count; ++i) {
        void* wi = safeGetWeaponInfo(weaponTypes[i]);
        if (!wi) continue;
        const auto* wiBytes = reinterpret_cast<const uint8_t*>(wi);
        int32_t model1 = *reinterpret_cast<const int32_t*>(wiBytes + GtAvcOffsets::kWeaponInfoModelId1);
        int32_t model2 = *reinterpret_cast<const int32_t*>(wiBytes + GtAvcOffsets::kWeaponInfoModelId2);
        addModel(model1);
        addModel(model2);
        // Minigun (33 / model 0x122) also requires minigun2 barrel model (0x126 = 294)
        if (weaponTypes[i] == GtAvcOffsets::kWeaponTypeMinigun) {
            addModel(0x126);
        }
    }

    if (!outRequestedModels.empty()) {
        loadModels(false);
    }
}

void releaseWeaponModels(const std::vector<int32_t>& requestedModels) {
    if (!g_symbols.setModelIsDeletable.address) return;
    auto setDeletable = reinterpret_cast<FnSetModelIsDeletable>(g_symbols.setModelIsDeletable.address);
    for (int32_t modelId : requestedModels) {
        setDeletable(modelId);
    }
}

void executeGiveAllWeapons() {
    void* ped = safeFindPlayerPed();
    if (!ped) {
        MyModLogStep("CHEAT_EXEC", "GiveAllWeapons skipped: ped=null");
        return;
    }

    if (!g_symbols.pedGiveWeapon.address || !g_symbols.getWeaponInfo.address ||
        !g_symbols.requestModel.address || !g_symbols.loadAllRequestedModels.address) {
        if (g_symbols.weaponCheat2.address) {
            reinterpret_cast<FnVoid0>(g_symbols.weaponCheat2.address)();
            MyModLogStep("CHEAT_EXEC", "GiveAllWeapons fallback -> called WeaponCheat2()");
            return;
        }
        MyModLogStep("CHEAT_EXEC", "GiveAllWeapons skipped: required weapon/streaming symbols missing");
        return;
    }

    // Full top-tier Vice City loadout (1 weapon per slot, verified against ms_aWeaponNames 0x3a6d0c):
    // Includes WEAPONTYPE_ROCKETLAUNCHER (ID 30, "3 do ca" / Bazooka) in Slot 7 & Spas-12 (ID 20) in Slot 4.
    static constexpr int32_t kAllWeapons[] = {
        GtAvcOffsets::kWeaponTypeKatana,         // 10: Katana (slot 1)
        GtAvcOffsets::kWeaponTypeGrenade,        // 12: Grenade (slot 2)
        GtAvcOffsets::kWeaponTypePython,         // 18: Python .357 (slot 3)
        GtAvcOffsets::kWeaponTypeSpas12,         // 20: Spas-12 Shotgun (slot 4)
        GtAvcOffsets::kWeaponTypeMp5,            // 25: MP5 (slot 5)
        GtAvcOffsets::kWeaponTypeM4,             // 26: M4 (slot 6)
        GtAvcOffsets::kWeaponTypeLaserSniper,    // 29: Laser Sniper (slot 8)
        GtAvcOffsets::kWeaponTypeRocketLauncher, // 30: Rocket Launcher / 3 do ca (slot 7)
    };
    static constexpr size_t kCount = sizeof(kAllWeapons) / sizeof(kAllWeapons[0]);

    int32_t rocketModelId = -1;
    if (void* rwi = safeGetWeaponInfo(GtAvcOffsets::kWeaponTypeRocketLauncher)) {
        rocketModelId = *reinterpret_cast<const int32_t*>(
            reinterpret_cast<const uint8_t*>(rwi) + GtAvcOffsets::kWeaponInfoModelId1);
    }

    std::vector<int32_t> models;
    preloadWeaponModels(kAllWeapons, kCount, models);

    auto giveWeapon = reinterpret_cast<FnPedGiveWeapon>(g_symbols.pedGiveWeapon.address);
    auto setAmmo = g_symbols.pedSetAmmo.address
                       ? reinterpret_cast<FnPedSetAmmo>(g_symbols.pedSetAmmo.address)
                       : nullptr;

    for (int32_t w : kAllWeapons) {
        uint32_t ammo = (w <= GtAvcOffsets::kWeaponTypeChainsaw) ? 1u : 9999u;
        giveWeapon(ped, w, ammo, true);
        if (setAmmo && w > GtAvcOffsets::kWeaponTypeChainsaw) {
            setAmmo(ped, w, 9999u);
        }
    }

    releaseWeaponModels(models);
    MyModLogStep("CHEAT_EXEC",
                 "GiveAllWeapons OK -> preloaded %zu models (RocketLauncher id=%d modelId1=%d) & gave %zu weapons with 9999 ammo",
                 models.size(), GtAvcOffsets::kWeaponTypeRocketLauncher, rocketModelId, kCount);
}

void executeSelectWeapon(int32_t weaponType) {
    void* ped = safeFindPlayerPed();
    if (!ped || weaponType < 0 || weaponType > 36) return;

    if (weaponType > 0 && g_symbols.pedGiveWeapon.address) {
        std::vector<int32_t> models;
        preloadWeaponModels(&weaponType, 1, models);
        auto giveWeapon = reinterpret_cast<FnPedGiveWeapon>(g_symbols.pedGiveWeapon.address);
        giveWeapon(ped, weaponType, (weaponType <= 11) ? 1u : 500u, true);
        releaseWeaponModels(models);
    }
    if (g_symbols.pedSetCurrentWeapon.address) {
        auto setWeapon = reinterpret_cast<FnPedSetCurrentWeapon>(g_symbols.pedSetCurrentWeapon.address);
        setWeapon(ped, weaponType);
        MyModLogStep("CHEAT_EXEC", "SelectWeapon(%d) OK", weaponType);
    }
}

void executeSpawnVehicle(int32_t modelId) {
    if (modelId < 130 || modelId > 236) return;

    // Non-drivable scripted planes (180 Airtrain, 181 Deaddodo) are skipped by VehicleCheat,
    // and RC vehicles (171, 194, 195, 231) are guarded in TankCheat because they need RC mode.
    if (modelId == 180 || modelId == 181) {
        OverlayNotifySubtitle("Mẫu máy bay cảnh nền (Airtrain/Deaddodo) không thể lái trong GTA:VC.", 3500);
        MyModLogStep("CHEAT_EXEC", "SpawnVehicle(%d) skipped: non-drivable plane model", modelId);
        return;
    }
    if (modelId == 171 || modelId == 194 || modelId == 195 || modelId == 231) {
        std::string msg = "Xe điều khiển RC (ID " + std::to_string(modelId) + ") không hỗ trợ gọi trực tiếp.";
        OverlayNotifySubtitle(msg.c_str(), 3500);
        MyModLogStep("CHEAT_EXEC", "SpawnVehicle(%d) skipped: RC vehicle model", modelId);
        return;
    }

    void* ped = safeFindPlayerPed();
    if (!ped) {
        MyModLogStep("CHEAT_EXEC", "SpawnVehicle(%d) skipped: ped=null", modelId);
        return;
    }

    if (!g_symbols.vehicleCheat.address) {
        MyModLogStep("CHEAT_EXEC", "SpawnVehicle(%d) failed: VehicleCheat(int) symbol not found", modelId);
        OverlayNotifySubtitle("Không tìm thấy hàm VehicleCheat trên bản game này.", 3500);
        return;
    }

    // Call libGTAVC.so v1.07's native VehicleCheat(int) directly on the Main Game Thread!
    // It handles RequestModel -> LoadAllRequestedModels -> CBike/CHeli/CBoat/CAutomobile -> CWorld::Add.
    auto spawnFn = reinterpret_cast<FnVehicleCheat>(g_symbols.vehicleCheat.address);
    spawnFn(modelId);
    MyModLogStep("CHEAT_EXEC", "SpawnVehicle(%d) OK via VehicleCheat(int)", modelId);
}

void executeClearWanted() {
    void* ped = safeFindPlayerPed();
    if (!ped) return;

    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
    void* wanted = *reinterpret_cast<void**>(pedBytes + GtAvcOffsets::kPlayerPedWanted);

    if (isValidPtr(wanted, 0x40, 4)) {
        if (g_symbols.wantedCheatLevel.address) {
            reinterpret_cast<FnWantedSetLevel>(g_symbols.wantedCheatLevel.address)(wanted, 0);
            MyModLogStep("CHEAT_EXEC", "ClearWanted OK via CWanted::CheatWantedLevel(0)");
            return;
        }
        if (g_symbols.wantedSetLevel.address) {
            reinterpret_cast<FnWantedSetLevel>(g_symbols.wantedSetLevel.address)(wanted, 0);
            MyModLogStep("CHEAT_EXEC", "ClearWanted OK via CWanted::SetWantedLevel(0)");
            return;
        }
    }

    if (g_symbols.wantedLevelDownCheat.address) {
        auto downFn = reinterpret_cast<FnVoid0>(g_symbols.wantedLevelDownCheat.address);
        downFn();
        downFn();
        downFn();
        MyModLogStep("CHEAT_EXEC", "ClearWanted OK via WantedLevelDownCheat() x3");
    }
}

void executeFixVehicle() {
    void* veh = safeFindPlayerVehicle();
    if (!veh) {
        OverlayNotifySubtitle("Bạn cần ngồi trong xe để sửa xe!", 3000);
        MyModLogStep("CHEAT_EXEC", "FixVehicle skipped: player not in a vehicle");
        return;
    }

    auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
    *reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleHealth) = 1000.0f;

    uint32_t vehClass = *reinterpret_cast<uint32_t*>(vehBytes + GtAvcOffsets::kVehicleClass);
    if (vehClass == 0 && g_symbols.automobileFix.address) {
        reinterpret_cast<FnVehicleFix>(g_symbols.automobileFix.address)(veh);
        MyModLogStep("CHEAT_EXEC", "FixVehicle OK -> CAutomobile::Fix() + health=1000");
    } else if (vehClass == 5 && g_symbols.bikeFix.address) {
        reinterpret_cast<FnVehicleFix>(g_symbols.bikeFix.address)(veh);
        MyModLogStep("CHEAT_EXEC", "FixVehicle OK -> CBike::Fix() + health=1000");
    } else if (g_symbols.healthCheat.address) {
        reinterpret_cast<FnHealthCheat>(g_symbols.healthCheat.address)(0);
        MyModLogStep("CHEAT_EXEC", "FixVehicle OK -> HealthCheat(0) + health=1000 (class=%u)", vehClass);
    } else {
        MyModLogStep("CHEAT_EXEC", "FixVehicle OK -> health=1000 (class=%u)", vehClass);
    }
}

void executeSetWeather(int32_t weatherIndex) {
    switch (weatherIndex) {
        case 0: // Sunny
            if (g_symbols.sunnyWeatherCheat.address) {
                reinterpret_cast<FnVoid0>(g_symbols.sunnyWeatherCheat.address)();
                MyModLogStep("CHEAT_EXEC", "SetWeather(Sunny) OK via SunnyWeatherCheat()");
                return;
            }
            if (g_symbols.forceWeatherNow.address) {
                reinterpret_cast<FnForceWeatherNow>(g_symbols.forceWeatherNow.address)(0);
                MyModLogStep("CHEAT_EXEC", "SetWeather(Sunny) OK via CWeather::ForceWeatherNow(0)");
                return;
            }
            break;
        case 1: // Rainy
            if (g_symbols.rainyWeatherCheat.address) {
                reinterpret_cast<FnVoid0>(g_symbols.rainyWeatherCheat.address)();
                MyModLogStep("CHEAT_EXEC", "SetWeather(Rainy) OK via RainyWeatherCheat()");
                return;
            }
            if (g_symbols.forceWeatherNow.address) {
                reinterpret_cast<FnForceWeatherNow>(g_symbols.forceWeatherNow.address)(2);
                MyModLogStep("CHEAT_EXEC", "SetWeather(Rainy) OK via CWeather::ForceWeatherNow(2)");
                return;
            }
            break;
        case 2: // Foggy
            if (g_symbols.foggyWeatherCheat.address) {
                reinterpret_cast<FnVoid0>(g_symbols.foggyWeatherCheat.address)();
                MyModLogStep("CHEAT_EXEC", "SetWeather(Foggy) OK via FoggyWeatherCheat()");
                return;
            }
            if (g_symbols.forceWeatherNow.address) {
                reinterpret_cast<FnForceWeatherNow>(g_symbols.forceWeatherNow.address)(3);
                MyModLogStep("CHEAT_EXEC", "SetWeather(Foggy) OK via CWeather::ForceWeatherNow(3)");
                return;
            }
            break;
        case 3: // Cloudy
            if (g_symbols.cloudyWeatherCheat.address) {
                reinterpret_cast<FnVoid0>(g_symbols.cloudyWeatherCheat.address)();
                MyModLogStep("CHEAT_EXEC", "SetWeather(Cloudy) OK via CloudyWeatherCheat()");
                return;
            }
            if (g_symbols.forceWeatherNow.address) {
                reinterpret_cast<FnForceWeatherNow>(g_symbols.forceWeatherNow.address)(1);
                MyModLogStep("CHEAT_EXEC", "SetWeather(Cloudy) OK via CWeather::ForceWeatherNow(1)");
                return;
            }
            break;
        default:
            break;
    }
    MyModLogStep("CHEAT_EXEC", "SetWeather(%d) skipped: weather symbols unavailable", weatherIndex);
}

void executePassMission() {
    if (!g_symbols.onAMissionFlag.address || !g_symbols.scriptSpace.address ||
        !isValidPtr(g_symbols.onAMissionFlag.address, 4, 4) ||
        !isValidPtr(g_symbols.scriptSpace.address, 4, 4)) {
        OverlayNotifySubtitle("Không tìm thấy biến nhiệm vụ trên phiên bản này.", 3500);
        return;
    }

    uint32_t flagOffset = *reinterpret_cast<uint32_t*>(g_symbols.onAMissionFlag.address);
    auto* scriptSpace = reinterpret_cast<uint8_t*>(g_symbols.scriptSpace.address);
    if (flagOffset == 0 || flagOffset > 260000) {
        OverlayNotifySubtitle("Hiện không ở trong nhiệm vụ nào.", 3000);
        return;
    }

    auto* missionState = reinterpret_cast<int32_t*>(scriptSpace + flagOffset);
    if (!isValidPtr(missionState, 4, 4)) return;
    if (*missionState == 0) {
        OverlayNotifySubtitle("Hiện không ở trong nhiệm vụ nào.", 3000);
        return;
    }

    *missionState = 0;
    executeAddMoney(5000);
    OverlayNotifySubtitle("Nhiệm vụ đã hoàn thành! (+5.000$)", 4000);
    MyModLogStep("CHEAT_EXEC", "PassMission OK -> cleared OnAMissionFlag at ScriptSpace+0x%x", flagOffset);
}

// --- New v1.07 Features: Safe Ped Model / Outfit Switching ---

struct SavedWeaponState {
    int32_t slot = 0;
    int32_t weaponType = 0;
    uint32_t clipAmmo = 0;
    uint32_t totalAmmo = 0;
};

bool isValidSpecialModelName(const char* name) {
    if (!name || name[0] == '\0') return false;
    // "player" is always valid as Tommy's base model
    if (std::strcmp(name, "player") == 0) return true;
    if (!g_symbols.extraObjectsDir.address || !g_symbols.directoryFindItem.address) {
        return true; // Fallback when directory lookup symbol is unavailable
    }
    if (!isValidPtr(g_symbols.extraObjectsDir.address, 4, 4)) return true;
    void* dirPtr = *reinterpret_cast<void**>(g_symbols.extraObjectsDir.address);
    if (!isValidPtr(dirPtr, 16, 4)) return true;

    uint32_t dummyOff = 0;
    uint32_t dummySz = 0;
    auto findItem = reinterpret_cast<FnDirectoryFindItem>(g_symbols.directoryFindItem.address);
    return findItem(dirPtr, name, &dummyOff, &dummySz);
}

bool isValidPedModelId(int32_t modelId) {
    if (modelId < 0 || static_cast<size_t>(modelId) >= GtAvcOffsets::kMaxModelInfoCount) {
        return false;
    }
    // Skip known unusable slots skipped by GTA:VC's own ChangePlayerCheat()
    if (modelId == 28 || (modelId >= 109 && modelId <= 112)) {
        return false;
    }
    if (!g_symbols.modelInfoPtrs.address || !isValidPtr(g_symbols.modelInfoPtrs.address, 4, 4)) {
        return (modelId >= 0 && modelId <= 106);
    }

    auto** table = reinterpret_cast<void**>(g_symbols.modelInfoPtrs.address);
    if (!isValidPtr(&table[0], 4, 4) || !isValidPtr(&table[modelId], 4, 4)) {
        return false;
    }
    void* playerMi = table[0];
    void* targetMi = table[modelId];
    if (!isValidPtr(playerMi, 0x6C, 4) || !isValidPtr(targetMi, 0x6C, 4)) {
        return false;
    }

    // Cross-check both CBaseModelInfo::m_type (+0x38) and CPedModelInfo vtable against slot 0 (Tommy)
    uint8_t playerType = reinterpret_cast<const uint8_t*>(playerMi)[GtAvcOffsets::kModelInfoType];
    uint8_t targetType = reinterpret_cast<const uint8_t*>(targetMi)[GtAvcOffsets::kModelInfoType];
    void* playerVt = *reinterpret_cast<void**>(playerMi);
    void* targetVt = *reinterpret_cast<void**>(targetMi);
    return (targetType == playerType) && (targetVt == playerVt);
}

void saveAndDetachCurrentWeapon(void* ped, SavedWeaponState& out) {
    out = {};
    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
    int8_t curSlot = *reinterpret_cast<int8_t*>(pedBytes + GtAvcOffsets::kPedCurrentWeapon);
    if (curSlot >= 0 && curSlot < static_cast<int8_t>(GtAvcOffsets::kPedWeaponSlotCount)) {
        uint8_t* w = pedBytes + GtAvcOffsets::kPedWeaponsArray +
                     static_cast<size_t>(curSlot) * GtAvcOffsets::kWeaponStructSize;
        out.slot = curSlot;
        out.weaponType = *reinterpret_cast<int32_t*>(w + GtAvcOffsets::kWeaponType);
        out.clipAmmo = *reinterpret_cast<uint32_t*>(w + GtAvcOffsets::kWeaponAmmoInClip);
        out.totalAmmo = *reinterpret_cast<uint32_t*>(w + GtAvcOffsets::kWeaponTotalAmmo);
    }
    // Cleanly destroy m_pWeaponModel (+0x1F0) & m_pMinigunBarrel (+0x71C) before replacing RpClump
    if (g_symbols.pedRemoveWeaponModel.address) {
        reinterpret_cast<FnPedRemoveWeaponModel>(g_symbols.pedRemoveWeaponModel.address)(ped, -1);
    }
}

void restoreSavedWeapon(void* ped, const SavedWeaponState& saved) {
    if (saved.weaponType <= 0 || saved.weaponType > 36) return;
    if (!g_symbols.pedSetCurrentWeapon.address) return;

    std::vector<int32_t> models;
    preloadWeaponModels(&saved.weaponType, 1, models);

    reinterpret_cast<FnPedSetCurrentWeapon>(g_symbols.pedSetCurrentWeapon.address)(ped, saved.weaponType);

    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
    if (saved.slot >= 0 && saved.slot < static_cast<int32_t>(GtAvcOffsets::kPedWeaponSlotCount)) {
        uint8_t* w = pedBytes + GtAvcOffsets::kPedWeaponsArray +
                     static_cast<size_t>(saved.slot) * GtAvcOffsets::kWeaponStructSize;
        if (*reinterpret_cast<int32_t*>(w + GtAvcOffsets::kWeaponType) == saved.weaponType) {
            *reinterpret_cast<uint32_t*>(w + GtAvcOffsets::kWeaponAmmoInClip) = saved.clipAmmo;
            *reinterpret_cast<uint32_t*>(w + GtAvcOffsets::kWeaponTotalAmmo) = saved.totalAmmo;
        }
    }

    releaseWeaponModels(models);
}

void executeChangeSpecialSkin(const char* skinName, bool isOutfit) {
    if (!skinName || skinName[0] == '\0') return;
    void* ped = safeFindPlayerPed();
    if (!ped) {
        MyModLogStep("CHEAT_EXEC", "%s(%s) skipped: ped=null", isOutfit ? "SetOutfit" : "SetSpecialChar", skinName);
        return;
    }

    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
    uint8_t inVehicle = pedBytes[GtAvcOffsets::kPedInVehicle];
    uint32_t pedState = *reinterpret_cast<uint32_t*>(pedBytes + GtAvcOffsets::kPedState);
    if (inVehicle != 0 || pedState == 0x38u) {
        OverlayNotifySubtitle(isOutfit ? "Hãy xuống xe trước khi đổi trang phục!"
                                       : "Hãy xuống xe trước khi đổi hình dạng nhân vật!", 3500);
        MyModLogStep("CHEAT_EXEC", "%s(%s) skipped: player in vehicle (inVeh=%u state=0x%x)",
                     isOutfit ? "SetOutfit" : "SetSpecialChar", skinName, inVehicle, pedState);
        return;
    }

    if (!g_symbols.pedUndress.address || !g_symbols.pedDress.address || !g_symbols.loadAllRequestedModels.address) {
        OverlayNotifySubtitle("Không tìm thấy hàm Undress/Dress trên phiên bản game này.", 3500);
        MyModLogStep("CHEAT_EXEC", "%s(%s) failed: Undress/Dress/LoadAllRequestedModels missing",
                     isOutfit ? "SetOutfit" : "SetSpecialChar", skinName);
        return;
    }

    if (!isValidSpecialModelName(skinName)) {
        std::string msg = std::string("Không tìm thấy dữ liệu '") + skinName + "' trong tệp game.";
        OverlayNotifySubtitle(msg.c_str(), 3500);
        MyModLogStep("CHEAT_EXEC", "%s(%s) skipped: not found in CStreaming::ms_pExtraObjectsDir",
                     isOutfit ? "SetOutfit" : "SetSpecialChar", skinName);
        return;
    }

    SavedWeaponState savedWep;
    saveAndDetachCurrentWeapon(ped, savedWep);

    uint32_t savedAnimGroup = *reinterpret_cast<uint32_t*>(pedBytes + GtAvcOffsets::kPedAnimGroup);
    int16_t prevModelIdx = *reinterpret_cast<int16_t*>(pedBytes + GtAvcOffsets::kEntityModelIndex);

    // Verified v1.07 sequence (ChangePlayerModel): Undress(name) -> LoadAllRequestedModels(false) -> Dress()
    // Undress always loads into slot 0 for CPlayerPed; ensure m_nModelIndex == 0 before Dress() so
    // Dress() invokes SetModelIndex(0) even if player was previously switched to a numeric NPC model ID!
    reinterpret_cast<FnPedUndress>(g_symbols.pedUndress.address)(ped, skinName);
    reinterpret_cast<FnLoadAllRequestedModels>(g_symbols.loadAllRequestedModels.address)(false);
    *reinterpret_cast<int16_t*>(pedBytes + GtAvcOffsets::kEntityModelIndex) = 0;
    reinterpret_cast<FnPedDress>(g_symbols.pedDress.address)(ped);

    *reinterpret_cast<uint32_t*>(pedBytes + GtAvcOffsets::kPedAnimGroup) = savedAnimGroup;
    restoreSavedWeapon(ped, savedWep);

    MyModLogStep("CHEAT_EXEC", "%s('%s') OK (prevModel=%d -> slot 0, restoredWep=%d)",
                 isOutfit ? "SetOutfit" : "SetSpecialChar", skinName, prevModelIdx, savedWep.weaponType);
}

void executeSetPedModelId(int32_t modelId) {
    // ID 0 = restore default Tommy Vercetti ("player") via safe Undress/Dress so even special skins reset cleanly
    if (modelId == 0) {
        executeChangeSpecialSkin("player", false);
        return;
    }

    void* ped = safeFindPlayerPed();
    if (!ped) {
        MyModLogStep("CHEAT_EXEC", "SetPedModelId(%d) skipped: ped=null", modelId);
        return;
    }

    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
    uint8_t inVehicle = pedBytes[GtAvcOffsets::kPedInVehicle];
    uint32_t pedState = *reinterpret_cast<uint32_t*>(pedBytes + GtAvcOffsets::kPedState);
    if (inVehicle != 0 || pedState == 0x38u) {
        OverlayNotifySubtitle("Hãy xuống xe trước khi đổi hình dạng nhân vật!", 3500);
        MyModLogStep("CHEAT_EXEC", "SetPedModelId(%d) skipped: player in vehicle", modelId);
        return;
    }

    if (!isValidPedModelId(modelId)) {
        std::string msg = "Model ID " + std::to_string(modelId) + " không phải nhân vật (Ped) hợp lệ!";
        OverlayNotifySubtitle(msg.c_str(), 3500);
        MyModLogStep("CHEAT_EXEC", "SetPedModelId(%d) rejected: invalid/non-ped modelId", modelId);
        return;
    }

    if (!g_symbols.requestModel.address || !g_symbols.loadAllRequestedModels.address ||
        !g_symbols.pedSetModelIndex.address) {
        OverlayNotifySubtitle("Thiếu symbol SetModelIndex/Streaming trên phiên bản game này.", 3500);
        MyModLogStep("CHEAT_EXEC", "SetPedModelId(%d) failed: missing symbols", modelId);
        return;
    }

    SavedWeaponState savedWep;
    saveAndDetachCurrentWeapon(ped, savedWep);

    uint32_t savedAnimGroup = *reinterpret_cast<uint32_t*>(pedBytes + GtAvcOffsets::kPedAnimGroup);

    // Verified v1.07 sequence from ChangePlayerCheat():
    // 1. DeleteRwObject() via CPed::DeleteRwObject or vtable[+0x1C]
    if (g_symbols.pedDeleteRwObject.address) {
        reinterpret_cast<FnPedDeleteRwObject>(g_symbols.pedDeleteRwObject.address)(ped);
    } else {
        auto** vtbl = *reinterpret_cast<void***>(ped);
        if (isValidPtr(vtbl, 0x24, 4) && vtbl[7]) {
            reinterpret_cast<FnPedDeleteRwObject>(vtbl[7])(ped);
        }
    }

    // 2. RequestModel(modelId, 5) -> LoadAllRequestedModels(false)
    reinterpret_cast<FnRequestModel>(g_symbols.requestModel.address)(modelId, 5);
    reinterpret_cast<FnLoadAllRequestedModels>(g_symbols.loadAllRequestedModels.address)(false);

    // 3. Reset m_nModelIndex (+0x60) to -1 (0xFFFF) before CPed::SetModelIndex(modelId)
    *reinterpret_cast<uint16_t*>(pedBytes + GtAvcOffsets::kEntityModelIndex) = 0xFFFFu;
    reinterpret_cast<FnPedSetModelIndex>(g_symbols.pedSetModelIndex.address)(ped, static_cast<uint32_t>(modelId));

    // 4. Restore player animation group & mark ped model deletable when streamed out
    *reinterpret_cast<uint32_t*>(pedBytes + GtAvcOffsets::kPedAnimGroup) = savedAnimGroup;
    if (g_symbols.setModelIsDeletable.address) {
        reinterpret_cast<FnSetModelIsDeletable>(g_symbols.setModelIsDeletable.address)(modelId);
    }

    // 5. Re-attach saved weapon cleanly
    restoreSavedWeapon(ped, savedWep);

    MyModLogStep("CHEAT_EXEC", "SetPedModelId(%d) OK (animGroup=%u, restoredWep=%d)",
                 modelId, savedAnimGroup, savedWep.weaponType);
}

// --- New v1.07 Features: Vehicle Speed, Flying Cars & No Vehicle Scratch ---

float readSafeTimeStep() {
    if (g_symbols.ms_fTimeStep.address && isValidPtr(g_symbols.ms_fTimeStep.address, 4, 4)) {
        float dt = *reinterpret_cast<const float*>(g_symbols.ms_fTimeStep.address);
        if (std::isfinite(dt) && dt > 0.05f && dt < 3.0f) {
            return dt;
        }
    }
    return 1.0f;
}

bool readFiniteVector(const uint8_t* base, uintptr_t offset, float& x, float& y, float& z) {
    const auto* v = reinterpret_cast<const float*>(base + offset);
    x = v[0];
    y = v[1];
    z = v[2];
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

void writeClampedSpeed(uint8_t* vehBytes, float vx, float vy, float vz, float maxAbsSpeed) {
    if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz)) return;
    float magSq = vx * vx + vy * vy + vz * vz;
    if (magSq > maxAbsSpeed * maxAbsSpeed && magSq > 1e-6f) {
        float scale = maxAbsSpeed / std::sqrt(magSq);
        vx *= scale;
        vy *= scale;
        vz *= scale;
    }
    auto* speed = reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kPhysicalMoveSpeed);
    speed[0] = vx;
    speed[1] = vy;
    speed[2] = vz;
}

void applyVehicleSpeedMod(void* veh) {
    if (!g_vehicleSpeedEnabled.load(std::memory_order_relaxed)) return;
    float mult = g_vehicleSpeedMultiplier.load(std::memory_order_relaxed);
    if (!std::isfinite(mult) || std::fabs(mult - 1.0f) < 0.02f) return;
    if (!veh || !isValidPtr(veh, 0x2B0, 4)) return;

    auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
    uint32_t vehClass = *reinterpret_cast<uint32_t*>(vehBytes + GtAvcOffsets::kVehicleClass);
    // Apply to Automobiles (0), Boats (1), and Bikes (5)
    if (vehClass != 0 && vehClass != 1 && vehClass != 5) return;

    // For automobiles, require wheel contact when road speed boost is running (flying has its own slider)
    if (vehClass == 0) {
        if (!isValidPtr(veh, 0x5D0, 4)) return;
        uint8_t contactWheels = vehBytes[GtAvcOffsets::kAutoNumContactWheels];
        if (contactWheels == 0) return;
    }

    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    float fx = 0.0f, fy = 0.0f, fz = 0.0f;
    if (!readFiniteVector(vehBytes, GtAvcOffsets::kPhysicalMoveSpeed, vx, vy, vz)) return;
    if (!readFiniteVector(vehBytes, GtAvcOffsets::kEntityForward, fx, fy, fz)) return;

    float fwdLen = std::sqrt(fx * fx + fy * fy + fz * fz);
    if (fwdLen < 0.1f) return;
    fx /= fwdLen;
    fy /= fwdLen;
    fz /= fwdLen;

    float gasPedal = *reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleGasPedal);
    float brakePedal = *reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleBrakePedal);
    bool handbrake = (vehBytes[GtAvcOffsets::kVehicleFlags1FD] & GtAvcOffsets::kVehicleHandbrakeBit) != 0;
    if (!std::isfinite(gasPedal) || !std::isfinite(brakePedal)) return;

    // Read base handling parameters read-only (NEVER mutate shared tHandlingData!)
    float baseMaxVel = 0.90f;
    float baseAccel = 0.011f;
    void* handling = *reinterpret_cast<void**>(vehBytes + GtAvcOffsets::kVehicleHandlingData);
    if (isValidPtr(handling, 0xD4, 4)) {
        auto* hBytes = reinterpret_cast<const uint8_t*>(handling);
        float hMax = *reinterpret_cast<const float*>(hBytes + GtAvcOffsets::kHandlingMaxVelocity);
        float hAcc = *reinterpret_cast<const float*>(hBytes + GtAvcOffsets::kHandlingEngineAccel);
        if (std::isfinite(hMax) && hMax > 0.15f && hMax < 3.0f) baseMaxVel = hMax;
        if (std::isfinite(hAcc) && hAcc > 0.001f && hAcc < 0.2f) baseAccel = hAcc;
    }

    float dt = readSafeTimeStep();
    float fwdSpeed = vx * fx + vy * fy + vz * fz;

    if (mult > 1.0f) {
        if (gasPedal > 0.05f && brakePedal < 0.15f && !handbrake) {
            float targetMax = std::min(baseMaxVel * mult, 3.0f);
            if (fwdSpeed >= -0.05f && fwdSpeed < targetMax) {
                float boost = std::max(baseAccel, 0.008f) * (mult - 1.0f) * gasPedal * dt * 1.45f;
                if (fwdSpeed + boost > targetMax) {
                    boost = targetMax - fwdSpeed;
                }
                if (boost > 0.0f) {
                    vx += fx * boost;
                    vy += fy * boost;
                    // Keep Z velocity tame on road so car stays planted instead of launching unintentionally
                    if (std::fabs(fz) < 0.35f) {
                        vz += fz * boost * 0.5f;
                    }
                    writeClampedSpeed(vehBytes, vx, vy, vz, 3.2f);
                }
            }
        } else if (gasPedal < -0.05f && !handbrake && fwdSpeed <= 0.05f) {
            float revTarget = std::min(0.35f * mult, 1.0f);
            if (-fwdSpeed < revTarget) {
                float revBoost = std::max(baseAccel, 0.007f) * (mult - 1.0f) * (-gasPedal) * dt * 0.9f;
                vx -= fx * revBoost;
                vy -= fy * revBoost;
                writeClampedSpeed(vehBytes, vx, vy, vz, 3.2f);
            }
        }
    } else {
        // Speed limiter (< 1.0x)
        float maxAllowed = std::max(baseMaxVel * mult, 0.15f);
        float absFwd = std::fabs(fwdSpeed);
        if (absFwd > maxAllowed) {
            float excess = absFwd - maxAllowed;
            float damp = std::min(excess, 0.08f * dt);
            float sign = (fwdSpeed >= 0.0f) ? 1.0f : -1.0f;
            vx -= fx * sign * damp;
            vy -= fy * sign * damp;
            writeClampedSpeed(vehBytes, vx, vy, vz, 3.2f);
        }
    }
}

void applyFlyingCarsMod(void* veh) {
    bool enabled = g_flyingCarsEnabled.load(std::memory_order_relaxed);
    bool needDisable = (!enabled && g_flyingWasActive);

    // Sync GTA:VC v1.07 native CVehicle::bAllDodosCheat (COMEFLYWITHME) flag
    if (g_symbols.vehicleAllDodosCheat.address && isValidPtr(g_symbols.vehicleAllDodosCheat.address, 1, 1)) {
        auto* dodoFlag = reinterpret_cast<uint8_t*>(g_symbols.vehicleAllDodosCheat.address);
        if (enabled) {
            *dodoFlag = 1;
            g_flyingWasActive = true;
        } else if (needDisable) {
            *dodoFlag = 0;
            g_flyingWasActive = false;
        }
    } else if (enabled) {
        g_flyingWasActive = true;
    } else if (needDisable) {
        g_flyingWasActive = false;
    }

    if (!enabled || !veh || !isValidPtr(veh, 0x2B0, 4)) return;

    auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
    uint32_t vehClass = *reinterpret_cast<uint32_t*>(vehBytes + GtAvcOffsets::kVehicleClass);
    if (vehClass != 0 && vehClass != 5) return; // Automobiles & Bikes
    if (vehClass == 0 && !isValidPtr(veh, 0x5D0, 4)) return;
    if (vehClass == 5 && !isValidPtr(veh, 0x490, 4)) return;

    float flyMult = g_flyingSpeedMultiplier.load(std::memory_order_relaxed);
    if (!std::isfinite(flyMult)) flyMult = 1.0f;
    flyMult = std::clamp(flyMult, 0.5f, 5.0f);

    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    float fx = 0.0f, fy = 0.0f, fz = 0.0f;
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    if (!readFiniteVector(vehBytes, GtAvcOffsets::kPhysicalMoveSpeed, vx, vy, vz)) return;
    if (!readFiniteVector(vehBytes, GtAvcOffsets::kEntityForward, fx, fy, fz)) return;
    if (!readFiniteVector(vehBytes, GtAvcOffsets::kEntityPos, px, py, pz)) return;
    (void)px;
    (void)py;

    float fwdLen = std::sqrt(fx * fx + fy * fy + fz * fz);
    if (fwdLen < 0.1f) return;
    fx /= fwdLen;
    fy /= fwdLen;
    fz /= fwdLen;

    // Read driver controls via CPad::GetPad(0) if available, with fallback to CVehicle pedal fields
    float accel = 0.0f;
    float brake = 0.0f;
    float steerLR = 0.0f;
    float steerUD = 0.0f;
    bool handbrake = (vehBytes[GtAvcOffsets::kVehicleFlags1FD] & GtAvcOffsets::kVehicleHandbrakeBit) != 0;

    void* pad = nullptr;
    if (g_symbols.padGetPad.address) {
        pad = reinterpret_cast<FnPadGetPad>(g_symbols.padGetPad.address)(0);
    }
    if (isValidPtr(pad, 0x100, 4) && g_symbols.padGetAccelerate.address && g_symbols.padGetBrake.address) {
        accel = std::clamp(reinterpret_cast<FnPadGetAxis>(g_symbols.padGetAccelerate.address)(pad) / 255.0f, 0.0f, 1.0f);
        brake = std::clamp(reinterpret_cast<FnPadGetAxis>(g_symbols.padGetBrake.address)(pad) / 255.0f, 0.0f, 1.0f);
        if (g_symbols.padGetSteeringLR.address) {
            steerLR = std::clamp(reinterpret_cast<FnPadGetAxis>(g_symbols.padGetSteeringLR.address)(pad) / 128.0f, -1.0f, 1.0f);
        }
        if (g_symbols.padGetSteeringUD.address) {
            steerUD = std::clamp(reinterpret_cast<FnPadGetAxis>(g_symbols.padGetSteeringUD.address)(pad) / 128.0f, -1.0f, 1.0f);
        }
        if (g_symbols.padGetHandBrake.address) {
            handbrake = handbrake || (reinterpret_cast<FnPadGetAxis>(g_symbols.padGetHandBrake.address)(pad) != 0);
        }
    } else {
        float g = *reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleGasPedal);
        float b = *reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleBrakePedal);
        float s = *reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleSteerInput);
        if (std::isfinite(g) && g > 0.0f) accel = std::clamp(g, 0.0f, 1.0f);
        if (std::isfinite(b) && b > 0.0f) brake = std::clamp(b, 0.0f, 1.0f);
        if (std::isfinite(s)) steerLR = std::clamp(s, -1.0f, 1.0f);
        if (vehClass == 5) {
            float lean = *reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kBikeLeanInput);
            if (std::isfinite(lean)) steerUD = std::clamp(lean, -1.0f, 1.0f);
        }
    }

    float dt = readSafeTimeStep();
    float fwdSpeed = vx * fx + vy * fy + vz * fz;
    float totalSpeed = std::sqrt(vx * vx + vy * vy + vz * vz);
    float targetAirSpeed = std::clamp(0.70f * flyMult, 0.30f, 3.0f);

    if (vehClass == 0) {
        // CAutomobile: native bAllDodosCheat handles aerodynamic pitch/roll; we provide takeoff lift
        // and independent flying speed control via flyingSpeedMultiplier!
        uint8_t contactWheels = vehBytes[GtAvcOffsets::kAutoNumContactWheels];
        bool airborne = (contactWheels == 0);

        if (!airborne && accel > 0.15f && fwdSpeed > 0.22f && (handbrake || steerUD > 0.20f || fwdSpeed > 0.38f)) {
            // Smooth assisted takeoff lift
            vz += 0.011f * std::min(flyMult, 2.5f) * dt;
        }

        if (airborne) {
            // Counteract gravity gently so flight is controllable across all flyMult values (0.5x..5.0x)
            vz += 0.0068f * dt;
            if (handbrake || steerUD > 0.15f) {
                vz += 0.009f * std::min(flyMult, 3.0f) * dt;
            } else if (steerUD < -0.20f) {
                vz -= 0.008f * dt;
            }

            if (accel > 0.05f && fwdSpeed < targetAirSpeed) {
                float thrust = 0.014f * flyMult * accel * dt;
                if (fwdSpeed + thrust > targetAirSpeed) {
                    thrust = targetAirSpeed - fwdSpeed;
                }
                if (thrust > 0.0f) {
                    vx += fx * thrust;
                    vy += fy * thrust;
                    vz += fz * thrust;
                }
            } else if (brake > 0.10f) {
                float damp = std::max(0.85f, 1.0f - 0.04f * brake * dt);
                vx *= damp;
                vy *= damp;
                vz *= damp;
            } else if (flyMult < 1.0f && totalSpeed > targetAirSpeed) {
                float damp = std::max(0.92f, 1.0f - 0.04f * dt);
                vx *= damp;
                vy *= damp;
            }
        }
    } else if (vehClass == 5) {
        // CBike: GTA:VC does not run FlyingControl on bikes, so provide full 3D lift, thrust & attitude control
        bool takeoff = (accel > 0.15f && fwdSpeed > 0.20f);
        bool airborne = (std::fabs(vz) > 0.04f || fz > 0.08f || (accel > 0.15f && fwdSpeed > 0.28f));

        if (takeoff && (handbrake || steerUD > 0.15f || fwdSpeed > 0.30f)) {
            vz += 0.014f * std::min(flyMult, 2.5f) * dt;
        }

        if (airborne) {
            // Exact GTA:VC gravity compensation (0.008f verified in CVehicle::FlyingControl at 0x2461fc)
            vz += 0.0080f * dt;
            if (handbrake || steerUD > 0.15f) {
                vz += 0.011f * std::min(flyMult, 3.0f) * dt;
            } else if (steerUD < -0.15f) {
                vz -= 0.010f * dt;
            }

            if (accel > 0.05f && fwdSpeed < targetAirSpeed) {
                float thrust = 0.014f * flyMult * accel * dt;
                if (fwdSpeed + thrust > targetAirSpeed) {
                    thrust = targetAirSpeed - fwdSpeed;
                }
                if (thrust > 0.0f) {
                    vx += fx * thrust;
                    vy += fy * thrust;
                    vz += fz * thrust;
                }
            } else if (brake > 0.10f) {
                float damp = std::max(0.85f, 1.0f - 0.045f * brake * dt);
                vx *= damp;
                vy *= damp;
                vz *= damp;
            }

            // Smooth yaw steering and gentle attitude stabilization so bike stays upright in air
            float tx = 0.0f, ty = 0.0f, tz = 0.0f;
            if (readFiniteVector(vehBytes, GtAvcOffsets::kPhysicalTurnSpeed, tx, ty, tz)) {
                tx *= 0.90f;
                ty *= 0.90f;
                tz = tz * 0.90f - steerLR * 0.012f * dt;
                auto* turn = reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kPhysicalTurnSpeed);
                turn[0] = std::clamp(tx, -0.15f, 0.15f);
                turn[1] = std::clamp(ty, -0.15f, 0.15f);
                turn[2] = std::clamp(tz, -0.15f, 0.15f);
            }
        }
    }

    // Safe altitude ceiling so player cannot fly into void
    if (pz > 220.0f && vz > 0.0f) {
        vz *= 0.7f;
    }
    writeClampedSpeed(vehBytes, vx, vy, vz, 3.2f);
}

void restoreVehicleDamageFlags(void* veh) {
    if (!veh || !isValidPtr(veh, 0x2B0, 4)) return;
    auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
    vehBytes[GtAvcOffsets::kVehicleFlags1FF] |= GtAvcOffsets::kVehicleCanBeDamagedBit;
    vehBytes[GtAvcOffsets::kVehicleFlags201] &= static_cast<uint8_t>(~GtAvcOffsets::kVehicleTyresDontBurstBit);
    vehBytes[GtAvcOffsets::kEntityFlags56] &= static_cast<uint8_t>(~GtAvcOffsets::kProofMask56);
    vehBytes[GtAvcOffsets::kEntityFlags57] &= static_cast<uint8_t>(~GtAvcOffsets::kProofMask57);
}

void applyNoVehicleScratchMod(void* veh) {
    bool enabled = g_noVehicleScratch.load(std::memory_order_acquire);
    if (!enabled) {
        if (g_noScratchWasActive || g_lastProtectedVehicle != nullptr) {
            void* prevVeh = g_lastProtectedVehicle;
            if (prevVeh != nullptr) {
                restoreVehicleDamageFlags(prevVeh);
                g_lastProtectedVehicle = nullptr;
            }
            if (veh != nullptr && veh != prevVeh) {
                restoreVehicleDamageFlags(veh);
            }
            g_noScratchWasActive = false;
            MyModLogStep("CHEAT_EXEC",
                         "NoVehicleScratch OFF -> restored bCanBeDamaged(+0x1FF|=0x40), tyres(+0x201&=~0x02), proofs(+0x56/+0x57) on prevVeh=%p curVeh=%p",
                         prevVeh, veh);
        }
        return;
    }

    g_noScratchWasActive = true;
    if (!veh || !isValidPtr(veh, 0x2C0, 4)) {
        return;
    }

    bool newlyEntered = (veh != g_lastProtectedVehicle);
    if (newlyEntered && g_lastProtectedVehicle != nullptr) {
        restoreVehicleDamageFlags(g_lastProtectedVehicle);
    }
    g_lastProtectedVehicle = veh;

    auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
    uint32_t vehClass = *reinterpret_cast<uint32_t*>(vehBytes + GtAvcOffsets::kVehicleClass);

    // 1. Enable all entity proofs (+0x56/+0x57) + disable collision/panel damage (bCanBeDamaged = 0 at +0x1FF bit 6)
    //    + prevent tyre bursts (bTyresDontBurst = 1 at +0x201 bit 1)
    setEntityProofs(vehBytes, true);
    vehBytes[GtAvcOffsets::kVehicleFlags1FF] &= static_cast<uint8_t>(
        ~(GtAvcOffsets::kVehicleCanBeDamagedBit | GtAvcOffsets::kVehicleIsDamagedBit));
    vehBytes[GtAvcOffsets::kVehicleFlags201] |= GtAvcOffsets::kVehicleTyresDontBurstBit;

    // 2. Keep health at 1000.0f
    auto* health = reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleHealth);
    if (std::isfinite(*health) && *health < 1000.0f) {
        *health = 1000.0f;
    }

    // 3. Silently keep CDamageManager (+0x2A4) / CBike damage bytes spotless without audio or door jitter
    if (vehClass == 0) {
        uint8_t* dm = vehBytes + GtAvcOffsets::kAutoDamageManager;
        bool noDoorsCar = false;
        void* handling = *reinterpret_cast<void**>(vehBytes + GtAvcOffsets::kVehicleHandlingData);
        if (isValidPtr(handling, 0xD4, 4)) {
            uint32_t hFlags = *reinterpret_cast<const uint32_t*>(
                reinterpret_cast<const uint8_t*>(handling) + GtAvcOffsets::kHandlingFlags);
            noDoorsCar = (hFlags & GtAvcOffsets::kHandlingFlagNoDoors) != 0;
        }

        bool hasVisualDamage = false;
        if (dm[GtAvcOffsets::kDmgEngineStatus] != 0) hasVisualDamage = true;
        for (int w = 0; w < 4; ++w) {
            if (dm[GtAvcOffsets::kDmgWheelStatus + w] != 0) hasVisualDamage = true;
        }
        for (int d = 0; d < 6; ++d) {
            uint8_t expected = (noDoorsCar && d >= 2) ? 3u : 0u;
            if (dm[GtAvcOffsets::kDmgDoorStatus + d] != expected) hasVisualDamage = true;
        }
        if (*reinterpret_cast<uint32_t*>(dm + GtAvcOffsets::kDmgLightStatus) != 0 ||
            *reinterpret_cast<uint32_t*>(dm + GtAvcOffsets::kDmgPanelStatus) != 0) {
            hasVisualDamage = true;
        }

        // If the car was ALREADY dented/scratched when entering or enabling the toggle, call CAutomobile::Fix() ONCE
        // to swap _dam RenderWare mesh atomics back to _ok; afterwards bCanBeDamaged=0 + zeroed bytes keep it spotless!
        if (newlyEntered && hasVisualDamage && g_symbols.automobileFix.address) {
            reinterpret_cast<FnVehicleFix>(g_symbols.automobileFix.address)(veh);
        } else if (hasVisualDamage) {
            dm[GtAvcOffsets::kDmgEngineStatus] = 0;
            for (int w = 0; w < 4; ++w) dm[GtAvcOffsets::kDmgWheelStatus + w] = 0;
            for (int d = 0; d < 6; ++d) {
                dm[GtAvcOffsets::kDmgDoorStatus + d] = (noDoorsCar && d >= 2) ? 3u : 0u;
            }
            *reinterpret_cast<uint32_t*>(dm + GtAvcOffsets::kDmgLightStatus) = 0;
            *reinterpret_cast<uint32_t*>(dm + GtAvcOffsets::kDmgPanelStatus) = 0;
        }
    } else if (vehClass == 5 && isValidPtr(veh, 0x490, 4)) {
        vehBytes[GtAvcOffsets::kBikeWheelStatus] = 0;
        vehBytes[GtAvcOffsets::kBikeWheelStatus + 1] = 0;
        vehBytes[GtAvcOffsets::kBikeFlags488] &= static_cast<uint8_t>(~0x40u);
    }
}

// --- Weapon Damage Multiplier (CWeaponInfo::m_nDamage +0x14) & Free Aim (m_nFlags +0x5C) ---

void captureDefaultWeaponInfoIfReady() {
    if (g_weaponDefaultsCaptured || !g_symbols.getWeaponInfo.address) return;

    // Wait until WEAPON.DAT has been loaded (Colt45 damage > 0) before snapshotting defaults
    void* coltWi = safeGetWeaponInfo(GtAvcOffsets::kWeaponTypeColt45);
    if (!coltWi) return;
    int32_t coltDmg = *reinterpret_cast<const int32_t*>(
        reinterpret_cast<const uint8_t*>(coltWi) + GtAvcOffsets::kWeaponInfoDamage);
    if (coltDmg <= 0) return;

    for (size_t w = 0; w < GtAvcOffsets::kMaxWeaponTypes; ++w) {
        void* wi = safeGetWeaponInfo(static_cast<int32_t>(w));
        if (!wi) continue;
        const auto* wiBytes = reinterpret_cast<const uint8_t*>(wi);
        g_defaultWeaponDamage[w] = *reinterpret_cast<const int32_t*>(wiBytes + GtAvcOffsets::kWeaponInfoDamage);
        g_defaultWeaponFlags[w] = *reinterpret_cast<const uint32_t*>(wiBytes + GtAvcOffsets::kWeaponInfoFlags);
    }

    if (g_symbols.cameraUseMouse3rdPerson.address &&
        isValidPtr(g_symbols.cameraUseMouse3rdPerson.address, 1, 1)) {
        g_defaultUseMouse3rdPerson = *reinterpret_cast<const uint8_t*>(g_symbols.cameraUseMouse3rdPerson.address);
        g_capturedMouse3rdPerson = true;
    }

    g_weaponDefaultsCaptured = true;

    int32_t rocketModel1 = -1;
    if (void* rwi = safeGetWeaponInfo(GtAvcOffsets::kWeaponTypeRocketLauncher)) {
        rocketModel1 = *reinterpret_cast<const int32_t*>(
            reinterpret_cast<const uint8_t*>(rwi) + GtAvcOffsets::kWeaponInfoModelId1);
    }

    MyModLogStep(
        "WEAPON_INIT",
        "Captured CWeaponInfo defaults: Colt45(dmg=%d,flg=0x%x) Python(dmg=%d,flg=0x%x) Spas12(dmg=%d,flg=0x%x) M4(dmg=%d,flg=0x%x) RocketLauncher30(dmg=%d,flg=0x%x,mdl=%d) Minigun33(dmg=%d,flg=0x%x) mouse3rd=%u",
        g_defaultWeaponDamage[GtAvcOffsets::kWeaponTypeColt45],
        g_defaultWeaponFlags[GtAvcOffsets::kWeaponTypeColt45],
        g_defaultWeaponDamage[GtAvcOffsets::kWeaponTypePython],
        g_defaultWeaponFlags[GtAvcOffsets::kWeaponTypePython],
        g_defaultWeaponDamage[GtAvcOffsets::kWeaponTypeSpas12],
        g_defaultWeaponFlags[GtAvcOffsets::kWeaponTypeSpas12],
        g_defaultWeaponDamage[GtAvcOffsets::kWeaponTypeM4],
        g_defaultWeaponFlags[GtAvcOffsets::kWeaponTypeM4],
        g_defaultWeaponDamage[GtAvcOffsets::kWeaponTypeRocketLauncher],
        g_defaultWeaponFlags[GtAvcOffsets::kWeaponTypeRocketLauncher],
        rocketModel1,
        g_defaultWeaponDamage[GtAvcOffsets::kWeaponTypeMinigun],
        g_defaultWeaponFlags[GtAvcOffsets::kWeaponTypeMinigun],
        static_cast<unsigned>(g_defaultUseMouse3rdPerson));
}

void applyWeaponDamageAndFreeAimMods() {
    captureDefaultWeaponInfoIfReady();
    if (!g_weaponDefaultsCaptured) return;

    // 1. Per-weapon Damage Multiplier (CWeaponInfo::m_nDamage at +0x14)
    if (g_weaponDamageDirty.exchange(false, std::memory_order_acq_rel)) {
        for (size_t w = 0; w < GtAvcOffsets::kMaxWeaponTypes; ++w) {
            void* wi = safeGetWeaponInfo(static_cast<int32_t>(w));
            if (!wi) continue;
            float mult = g_weaponDamageMult[w].load(std::memory_order_relaxed);
            if (!std::isfinite(mult) || mult < 1.0f) mult = 1.0f;

            int32_t baseDmg = g_defaultWeaponDamage[w];
            int32_t newDmg = baseDmg;
            if (baseDmg > 0 && std::fabs(mult - 1.0f) > 0.01f) {
                double scaled = static_cast<double>(baseDmg) * static_cast<double>(mult);
                if (scaled > 100000.0) scaled = 100000.0;
                newDmg = std::max<int32_t>(1, static_cast<int32_t>(std::llround(scaled)));
            }
            *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(wi) + GtAvcOffsets::kWeaponInfoDamage) = newDmg;
        }
        // Also mirror Rocket Launcher (30) multiplier onto Rocket projectile (16) if base damage > 0
        float rocketMult = g_weaponDamageMult[GtAvcOffsets::kWeaponTypeRocketLauncher].load(std::memory_order_relaxed);
        if (void* projWi = safeGetWeaponInfo(GtAvcOffsets::kWeaponTypeRocket)) {
            int32_t baseProj = g_defaultWeaponDamage[GtAvcOffsets::kWeaponTypeRocket];
            int32_t newProj = (baseProj > 0 && std::fabs(rocketMult - 1.0f) > 0.01f)
                                  ? std::clamp<int32_t>(static_cast<int32_t>(std::llround(baseProj * rocketMult)), 1, 100000)
                                  : baseProj;
            *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(projWi) + GtAvcOffsets::kWeaponInfoDamage) = newProj;
        }
    }

    // 2. Free Aim / Crosshair for ALL firearms (CWeaponInfo::m_nFlags +0x5C + CCamera::m_bUseMouse3rdPerson)
    bool freeAim = g_freeAimAllWeapons.load(std::memory_order_acquire);
    if (freeAim) {
        constexpr uint32_t kFreeAimAddMask =
            GtAvcOffsets::kWeaponFlagCanAim | GtAvcOffsets::kWeaponFlagCanAimWithArm;
        for (int32_t w = GtAvcOffsets::kWeaponTypeGrenade; w <= GtAvcOffsets::kWeaponTypeMinigun; ++w) {
            void* wi = safeGetWeaponInfo(w);
            if (!wi) continue;
            uint32_t desiredFlags = g_defaultWeaponFlags[w] | kFreeAimAddMask;
            auto* flagsPtr = reinterpret_cast<uint32_t*>(
                reinterpret_cast<uint8_t*>(wi) + GtAvcOffsets::kWeaponInfoFlags);
            if (*flagsPtr != desiredFlags) {
                *flagsPtr = desiredFlags;
            }
        }
        if (g_symbols.cameraUseMouse3rdPerson.address &&
            isValidPtr(g_symbols.cameraUseMouse3rdPerson.address, 1, 1)) {
            *reinterpret_cast<uint8_t*>(g_symbols.cameraUseMouse3rdPerson.address) = 1u;
        }
        if (!g_freeAimWasActive) {
            g_freeAimWasActive = true;
            MyModLogStep("CHEAT_EXEC",
                         "FreeAimAllWeapons ON -> set m_nFlags(+0x5C)|=0x%x for weapons 12..33 & CCamera::m_bUseMouse3rdPerson=1",
                         kFreeAimAddMask);
        }
    } else if (g_freeAimWasActive) {
        for (size_t w = 0; w < GtAvcOffsets::kMaxWeaponTypes; ++w) {
            void* wi = safeGetWeaponInfo(static_cast<int32_t>(w));
            if (!wi) continue;
            *reinterpret_cast<uint32_t*>(
                reinterpret_cast<uint8_t*>(wi) + GtAvcOffsets::kWeaponInfoFlags) = g_defaultWeaponFlags[w];
        }
        if (g_capturedMouse3rdPerson && g_symbols.cameraUseMouse3rdPerson.address &&
            isValidPtr(g_symbols.cameraUseMouse3rdPerson.address, 1, 1)) {
            *reinterpret_cast<uint8_t*>(g_symbols.cameraUseMouse3rdPerson.address) = g_defaultUseMouse3rdPerson;
        }
        g_freeAimWasActive = false;
        MyModLogStep("CHEAT_EXEC",
                     "FreeAimAllWeapons OFF -> restored default m_nFlags[0..36] & CCamera::m_bUseMouse3rdPerson=%u",
                     static_cast<unsigned>(g_defaultUseMouse3rdPerson));
    }
}

void applyContinuousCheats() {
    // Always run weapon defaults capture / damage / free-aim sync safely on Main Game Thread
    applyWeaponDamageAndFreeAimMods();

    bool god = g_godMode.load(std::memory_order_acquire);
    bool infAmmo = g_infiniteAmmo.load(std::memory_order_acquire);
    bool neverWanted = g_neverWanted.load(std::memory_order_acquire);
    bool needDisableGod = (!god && g_godModeWasActive);
    bool vehSpeed = g_vehicleSpeedEnabled.load(std::memory_order_acquire);
    bool flying = g_flyingCarsEnabled.load(std::memory_order_acquire);
    bool needDisableFlying = (!flying && g_flyingWasActive);
    bool noScratch = g_noVehicleScratch.load(std::memory_order_acquire);
    bool needDisableNoScratch = (!noScratch && (g_noScratchWasActive || g_lastProtectedVehicle != nullptr));

    if (!god && !infAmmo && !neverWanted && !needDisableGod &&
        !vehSpeed && !flying && !needDisableFlying && !noScratch && !needDisableNoScratch) {
        return;
    }

    void* ped = safeFindPlayerPed();
    void* veh = ped ? safeFindPlayerVehicle() : nullptr;

    // Apply vehicle continuous mods (completely independent from CPed God Mode!)
    if (vehSpeed || flying || needDisableFlying || noScratch || needDisableNoScratch) {
        applyNoVehicleScratchMod(veh);
        applyVehicleSpeedMod(veh);
        applyFlyingCarsMod(veh);
    }

    if (!ped) return;
    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);

    // God Mode ONLY protects CPed (character), NEVER modifies CVehicle damage/proof flags!
    if (god) {
        g_godModeWasActive = true;

        float targetHealth = 150.0f;
        float targetArmour = 100.0f;
        if (uint8_t* info = safeGetActivePlayerInfo()) {
            uint8_t maxH = info[GtAvcOffsets::kPlayerInfoMaxHealth];
            uint8_t maxA = info[GtAvcOffsets::kPlayerInfoMaxArmour];
            if (maxH >= 100) targetHealth = std::max(targetHealth, static_cast<float>(maxH));
            if (maxA >= 100) targetArmour = std::max(targetArmour, static_cast<float>(maxA));
        }

        auto* health = reinterpret_cast<float*>(pedBytes + GtAvcOffsets::kPedHealth);
        auto* armour = reinterpret_cast<float*>(pedBytes + GtAvcOffsets::kPedArmour);
        if (std::isfinite(*health) && *health > 0.0f && *health < targetHealth) {
            *health = targetHealth;
        }
        if (std::isfinite(*armour) && *armour >= 0.0f && *armour < targetArmour) {
            *armour = targetArmour;
        }
        setEntityProofs(pedBytes, true);
    } else if (needDisableGod) {
        g_godModeWasActive = false;
        setEntityProofs(pedBytes, false);
    }

    if (infAmmo) {
        for (size_t slot = 0; slot < GtAvcOffsets::kPedWeaponSlotCount; ++slot) {
            uint8_t* w = pedBytes + GtAvcOffsets::kPedWeaponsArray + slot * GtAvcOffsets::kWeaponStructSize;
            int32_t wType = *reinterpret_cast<int32_t*>(w + GtAvcOffsets::kWeaponType);
            if (wType < 12 || wType > 36) continue;

            uint32_t clipCap = 30u;
            if (void* wi = safeGetWeaponInfo(wType)) {
                uint32_t realClip = *reinterpret_cast<const uint32_t*>(
                    reinterpret_cast<const uint8_t*>(wi) + GtAvcOffsets::kWeaponInfoClipSize);
                if (realClip > 0 && realClip <= 1000) {
                    clipCap = realClip;
                }
            }

            auto* wState = reinterpret_cast<int32_t*>(w + GtAvcOffsets::kWeaponState);
            auto* ammoInClip = reinterpret_cast<uint32_t*>(w + GtAvcOffsets::kWeaponAmmoInClip);
            auto* ammoTotal = reinterpret_cast<uint32_t*>(w + GtAvcOffsets::kWeaponTotalAmmo);

            if (*ammoTotal < 9000u) {
                *ammoTotal = 9999u;
            }
            if (*ammoInClip < clipCap) {
                *ammoInClip = clipCap;
            }
            if (*wState == 3) { // WEAPONSTATE_OUT_OF_AMMO -> WEAPONSTATE_READY
                *wState = 0;
            }
        }
    }

    if (neverWanted) {
        void* wanted = *reinterpret_cast<void**>(pedBytes + GtAvcOffsets::kPlayerPedWanted);
        if (isValidPtr(wanted, 0x40, 4)) {
            int32_t level = *reinterpret_cast<int32_t*>(
                reinterpret_cast<uint8_t*>(wanted) + GtAvcOffsets::kWantedLevel);
            if (level > 0) {
                if (g_symbols.wantedCheatLevel.address) {
                    reinterpret_cast<FnWantedSetLevel>(g_symbols.wantedCheatLevel.address)(wanted, 0);
                } else if (g_symbols.wantedSetLevel.address) {
                    reinterpret_cast<FnWantedSetLevel>(g_symbols.wantedSetLevel.address)(wanted, 0);
                }
            }
        }
    }
}

void processGameTick() {
    // 1. Apply any pending timescale change safely on the Main Game Thread
    if (g_hasPendingTimeScale.exchange(false, std::memory_order_acq_rel)) {
        if (g_symbols.ms_fTimeScale.address && isValidPtr(g_symbols.ms_fTimeScale.address, 4, 4)) {
            float scale = g_pendingTimeScale.load(std::memory_order_relaxed);
            *reinterpret_cast<float*>(g_symbols.ms_fTimeScale.address) = scale;
        }
    }

    // 2. Drain UI command queue
    std::vector<QueuedAction> pending;
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        if (!g_actionQueue.empty()) {
            pending.swap(g_actionQueue);
        }
    }

    for (const auto& act : pending) {
        switch (act.type) {
            case ActionType::AddMoney:
                executeAddMoney(act.param);
                break;
            case ActionType::GiveAllWeapons:
                executeGiveAllWeapons();
                break;
            case ActionType::SpawnVehicle:
                executeSpawnVehicle(act.param);
                break;
            case ActionType::ClearWanted:
                executeClearWanted();
                break;
            case ActionType::FixVehicle:
                executeFixVehicle();
                break;
            case ActionType::SetWeather:
                executeSetWeather(act.param);
                break;
            case ActionType::PassMission:
                executePassMission();
                break;
            case ActionType::SelectWeapon:
                executeSelectWeapon(act.param);
                break;
            case ActionType::SetPedModelId:
                executeSetPedModelId(act.param);
                break;
            case ActionType::SetSpecialCharacter:
                executeChangeSpecialSkin(act.textParam.c_str(), false);
                break;
            case ActionType::SetOutfit:
                executeChangeSpecialSkin(act.textParam.c_str(), true);
                break;
        }
    }

    // 3. Apply continuous cheats (God Mode, Infinite Ammo, Never Wanted)
    applyContinuousCheats();
}

void hookGameProcess() {
    if (!g_loggedFirstGameProcess.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CGame::Process() entered for the first time (orig=%p)",
                     reinterpret_cast<void*>(g_origGameProcess));
    }
    if (g_origGameProcess) {
        g_origGameProcess();
    }
    processGameTick();
}

void hookTimerUpdate() {
    if (!g_loggedFirstTimerUpdate.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CTimer::Update() entered for the first time (orig=%p)",
                     reinterpret_cast<void*>(g_origTimerUpdate));
    }
    if (g_origTimerUpdate) {
        g_origTimerUpdate();
    }
    processGameTick();
}

bool installVerifiedHook(
    GtAvcSymbolEntry& entry,
    void* replacement,
    void** origOut) {
    if (!entry.address || !replacement) return false;

    uintptr_t addr = reinterpret_cast<uintptr_t>(entry.address);
    const char* isa = (addr & 1u) ? "Thumb" : "ARM";

    MyModLogStep("HOOK_BEFORE",
                 "Installing hook %s | addr=0x%08x off=0x%08x sz=%zu isa=%s args=%d enc=%s sym=%s",
                 entry.logicalName,
                 static_cast<unsigned>(addr),
                 static_cast<unsigned>(entry.offset),
                 entry.symSize,
                 isa,
                 entry.sig.paramCount,
                 TextEncodingName(entry.sig.firstParamText),
                 entry.mangledName.c_str());

    char diag[256] = {};
    bool ok = MSHookFunctionEx(entry.address, replacement, origOut, diag, sizeof(diag));
    entry.hooked = ok;

    MyModLogStep("HOOK_AFTER", "Hook %s -> %s (%s)",
                 entry.logicalName,
                 ok ? "SUCCESS" : "FAILED",
                 diag);
    return ok;
}

void tryHookSubtitleSymbol(
    GtAvcSymbolEntry& entry,
    TextParamEncoding& encOut,
    void** origOut,
    void* fn1, void* fn2, void* fn3, void* fn4, void* fn5) {
    if (!entry.address) return;

    if (!entry.sig.valid || !entry.sig.allScalarOrPtr) {
        MyModLogStep("HOOK_SKIP", "Skipping %s: unsupported/non-scalar signature '%s'",
                     entry.logicalName, entry.mangledName.c_str());
        return;
    }

    if (entry.sig.firstParamText == TextParamEncoding::Unknown) {
        MyModLogStep("HOOK_SKIP", "Skipping %s: param 0 is not a recognized text pointer in '%s'",
                     entry.logicalName, entry.mangledName.c_str());
        return;
    }

    void* selected = nullptr;
    switch (entry.sig.paramCount) {
        case 1: selected = fn1; break;
        case 2: selected = fn2; break;
        case 3: selected = fn3; break;
        case 4: selected = fn4; break;
        case 5: selected = fn5; break;
        default: break;
    }

    if (!selected) {
        MyModLogStep("HOOK_SKIP", "Skipping %s: unsupported arity %d in '%s'",
                     entry.logicalName, entry.sig.paramCount, entry.mangledName.c_str());
        return;
    }

    encOut = entry.sig.firstParamText;
    installVerifiedHook(entry, selected, origOut);
}

} // namespace

void InstallGtAvcHooks() {
    MyModLogStep("HOOK_INIT", "Initializing ShadowHook ARM32/Thumb-2 engine...");
    int initErr = MSHookInit();
    MyModLogStep("HOOK_INIT_DONE", "MSHookInit returned %d", initErr);
    if (initErr != 0) {
        MyModLogStep("HOOK_ABORT", "Aborting hook installation because ShadowHook init failed (%d)", initErr);
        return;
    }

    // 1. PRIORITY FIRST: Hook the main game loop CGame::Process() so the Mod Menu is ALWAYS alive!
    bool gameLoopHooked = false;
    if (g_symbols.gameProcess.address) {
        if (g_symbols.gameProcess.sig.valid && g_symbols.gameProcess.sig.paramCount == 0) {
            gameLoopHooked = installVerifiedHook(
                g_symbols.gameProcess,
                reinterpret_cast<void*>(hookGameProcess),
                reinterpret_cast<void**>(&g_origGameProcess));
        } else {
            MyModLogStep("HOOK_SKIP", "Skipping CGame::Process: unexpected signature '%s'",
                         g_symbols.gameProcess.mangledName.c_str());
        }
    }

    // Fallback to CTimer::Update() ONLY if CGame::Process() could not be hooked
    if (!gameLoopHooked && g_symbols.timerUpdate.address) {
        if (g_symbols.timerUpdate.sig.valid && g_symbols.timerUpdate.sig.paramCount == 0) {
            gameLoopHooked = installVerifiedHook(
                g_symbols.timerUpdate,
                reinterpret_cast<void*>(hookTimerUpdate),
                reinterpret_cast<void**>(&g_origTimerUpdate));
        }
    }

    // 2. Subtitle hooks (translate to Vietnamese & suppress original English layer when enabled)
    tryHookSubtitleSymbol(
        g_symbols.messagesAddMessage, g_encAddMessage, &g_origAddMessageRaw,
        nullptr, nullptr,
        reinterpret_cast<void*>(hookAddMessage_3),
        reinterpret_cast<void*>(hookAddMessage_4),
        reinterpret_cast<void*>(hookAddMessage_5));

    tryHookSubtitleSymbol(
        g_symbols.messagesAddMessageJumpQ, g_encAddMessageJumpQ, &g_origAddMessageJumpQRaw,
        nullptr, nullptr,
        reinterpret_cast<void*>(hookAddMessageJumpQ_3),
        reinterpret_cast<void*>(hookAddMessageJumpQ_4),
        reinterpret_cast<void*>(hookAddMessageJumpQ_5));

    tryHookSubtitleSymbol(
        g_symbols.messagesAddBigMessage, g_encAddBigMessage, &g_origAddBigMessageRaw,
        nullptr, nullptr,
        reinterpret_cast<void*>(hookAddBigMessage_3),
        reinterpret_cast<void*>(hookAddBigMessage_4),
        reinterpret_cast<void*>(hookAddBigMessage_5));

    tryHookSubtitleSymbol(
        g_symbols.hudSetMessage, g_encHudSetMessage, &g_origHudSetMessageRaw,
        reinterpret_cast<void*>(hookHudSetMessage_1),
        reinterpret_cast<void*>(hookHudSetMessage_2),
        nullptr, nullptr, nullptr);

    tryHookSubtitleSymbol(
        g_symbols.hudSetHelpMessage, g_encHudSetHelpMessage, &g_origHudSetHelpMessageRaw,
        nullptr,
        reinterpret_cast<void*>(hookHudSetHelpMessage_2),
        reinterpret_cast<void*>(hookHudSetHelpMessage_3),
        reinterpret_cast<void*>(hookHudSetHelpMessage_4),
        reinterpret_cast<void*>(hookHudSetHelpMessage_5));

    MyModLogStep("HOOK_ALL_DONE", "Hook installation complete (gameLoopHooked=%s); refreshing summary",
                 gameLoopHooked ? "YES" : "NO");
    DumpGtAvcSymbolsLog();
}

void ModAddMoney(int32_t amount) {
    MyModLogStep("UI_CMD", "Queued AddMoney(%d)", amount);
    enqueueAction(ActionType::AddMoney, amount);
}

void ModSetGodMode(bool enabled) {
    g_godMode.store(enabled, std::memory_order_relaxed);
    MyModLogStep("UI_CMD", "Set GodMode = %s", enabled ? "ON" : "OFF");
}

void ModSetInfiniteAmmo(bool enabled) {
    g_infiniteAmmo.store(enabled, std::memory_order_relaxed);
    MyModLogStep("UI_CMD", "Set InfiniteAmmo = %s", enabled ? "ON" : "OFF");
}

void ModSetNeverWanted(bool enabled) {
    g_neverWanted.store(enabled, std::memory_order_relaxed);
    MyModLogStep("UI_CMD", "Set NeverWanted = %s", enabled ? "ON" : "OFF");
}

void ModClearWanted() {
    MyModLogStep("UI_CMD", "Queued ClearWanted()");
    enqueueAction(ActionType::ClearWanted);
}

void ModGiveAllWeapons() {
    MyModLogStep("UI_CMD", "Queued GiveAllWeapons()");
    enqueueAction(ActionType::GiveAllWeapons);
}

void ModSpawnVehicle(int32_t modelId) {
    MyModLogStep("UI_CMD", "Queued SpawnVehicle(%d)", modelId);
    enqueueAction(ActionType::SpawnVehicle, modelId);
}

void ModFixVehicle() {
    MyModLogStep("UI_CMD", "Queued FixVehicle()");
    enqueueAction(ActionType::FixVehicle);
}

void ModSetWeather(int32_t weatherIndex) {
    MyModLogStep("UI_CMD", "Queued SetWeather(%d)", weatherIndex);
    enqueueAction(ActionType::SetWeather, weatherIndex);
}

void ModPassCurrentMission() {
    MyModLogStep("UI_CMD", "Queued PassMission()");
    enqueueAction(ActionType::PassMission);
}

void ModSetTimeScale(float scale) {
    if (!std::isfinite(scale)) return;
    if (scale < 0.05f) scale = 0.05f;
    if (scale > 2.0f) scale = 2.0f;
    g_pendingTimeScale.store(scale, std::memory_order_relaxed);
    g_hasPendingTimeScale.store(true, std::memory_order_release);
}

void ModSelectWeapon(int32_t weaponType) {
    MyModLogStep("UI_CMD", "Queued SelectWeapon(%d)", weaponType);
    enqueueAction(ActionType::SelectWeapon, weaponType);
}

void ModSetVehicleSpeedEnabled(bool enabled) {
    g_vehicleSpeedEnabled.store(enabled, std::memory_order_relaxed);
    MyModLogStep("CHEAT_EXEC", "VehicleSpeedEnabled = %s (mult=%.2fx)",
                 enabled ? "ON" : "OFF", g_vehicleSpeedMultiplier.load(std::memory_order_relaxed));
}

void ModSetVehicleSpeedMultiplier(float multiplier) {
    if (!std::isfinite(multiplier)) return;
    multiplier = std::clamp(multiplier, 0.5f, 5.0f);
    g_vehicleSpeedMultiplier.store(multiplier, std::memory_order_relaxed);
    MyModLogStep("CHEAT_EXEC", "VehicleSpeedMultiplier = %.2fx (enabled=%s)",
                 multiplier, g_vehicleSpeedEnabled.load(std::memory_order_relaxed) ? "ON" : "OFF");
}

void ModSetFlyingCarsEnabled(bool enabled) {
    g_flyingCarsEnabled.store(enabled, std::memory_order_relaxed);
    MyModLogStep("CHEAT_EXEC", "FlyingCarsEnabled = %s (flySpeed=%.2fx)",
                 enabled ? "ON" : "OFF", g_flyingSpeedMultiplier.load(std::memory_order_relaxed));
}

void ModSetFlyingSpeedMultiplier(float multiplier) {
    if (!std::isfinite(multiplier)) return;
    multiplier = std::clamp(multiplier, 0.5f, 5.0f);
    g_flyingSpeedMultiplier.store(multiplier, std::memory_order_relaxed);
    MyModLogStep("CHEAT_EXEC", "FlyingSpeedMultiplier = %.2fx (enabled=%s)",
                 multiplier, g_flyingCarsEnabled.load(std::memory_order_relaxed) ? "ON" : "OFF");
}

void ModSetNoVehicleScratch(bool enabled) {
    g_noVehicleScratch.store(enabled, std::memory_order_release);
    MyModLogStep("CHEAT_EXEC", "NoVehicleScratch = %s", enabled ? "ON" : "OFF");
}

void ModSetPedModelId(int32_t modelId) {
    MyModLogStep("UI_CMD", "Queued SetPedModelId(%d)", modelId);
    enqueueAction(ActionType::SetPedModelId, modelId);
}

void ModSetSpecialCharacter(const char* modelName) {
    if (!modelName || modelName[0] == '\0') return;
    MyModLogStep("UI_CMD", "Queued SetSpecialCharacter('%s')", modelName);
    enqueueTextAction(ActionType::SetSpecialCharacter, modelName);
}

void ModSetOutfit(const char* outfitName) {
    if (!outfitName || outfitName[0] == '\0') return;
    MyModLogStep("UI_CMD", "Queued SetOutfit('%s')", outfitName);
    enqueueTextAction(ActionType::SetOutfit, outfitName);
}

void ModSetWeaponDamageMultiplier(int32_t weaponType, float multiplier) {
    if (weaponType < 0 || static_cast<size_t>(weaponType) >= GtAvcOffsets::kMaxWeaponTypes) return;
    if (!std::isfinite(multiplier)) return;
    multiplier = std::clamp(multiplier, 1.0f, 10.0f);
    g_weaponDamageMult[weaponType].store(multiplier, std::memory_order_relaxed);
    g_weaponDamageDirty.store(true, std::memory_order_release);
    MyModLogStep("CHEAT_EXEC", "WeaponDamageMultiplier[type=%d] = %.1fx", weaponType, multiplier);
}

float ModGetWeaponDamageMultiplier(int32_t weaponType) {
    if (weaponType < 0 || static_cast<size_t>(weaponType) >= GtAvcOffsets::kMaxWeaponTypes) {
        return 1.0f;
    }
    return g_weaponDamageMult[weaponType].load(std::memory_order_relaxed);
}

void ModResetWeaponDamage(int32_t weaponType) {
    ModSetWeaponDamageMultiplier(weaponType, 1.0f);
}

void ModResetAllWeaponDamage() {
    for (size_t i = 0; i < GtAvcOffsets::kMaxWeaponTypes; ++i) {
        g_weaponDamageMult[i].store(1.0f, std::memory_order_relaxed);
    }
    g_weaponDamageDirty.store(true, std::memory_order_release);
    MyModLogStep("CHEAT_EXEC", "WeaponDamageMultiplier ALL reset to 1.0x");
}

void ModSetFreeAimAllWeapons(bool enabled) {
    g_freeAimAllWeapons.store(enabled, std::memory_order_release);
    MyModLogStep("CHEAT_EXEC", "FreeAimAllWeapons = %s", enabled ? "ON" : "OFF");
}

void ModSetVietnameseSubtitles(bool enabled) {
    g_vietnameseSubEnabled.store(enabled, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_subMutex);
        g_lastSubtitle.clear();
    }
    if (!enabled) {
        OverlayClearSubtitle();
    }
    MyModLogStep("CHEAT_EXEC", "VietnameseSubtitles = %s", enabled ? "ON" : "OFF");
}

bool ModGetGodMode() { return g_godMode.load(std::memory_order_acquire); }
bool ModGetInfiniteAmmo() { return g_infiniteAmmo.load(std::memory_order_acquire); }
bool ModGetNeverWanted() { return g_neverWanted.load(std::memory_order_acquire); }
bool ModGetVehicleSpeedEnabled() { return g_vehicleSpeedEnabled.load(std::memory_order_acquire); }
bool ModGetFlyingCarsEnabled() { return g_flyingCarsEnabled.load(std::memory_order_acquire); }
bool ModGetNoVehicleScratch() { return g_noVehicleScratch.load(std::memory_order_acquire); }
bool ModGetFreeAimAllWeapons() { return g_freeAimAllWeapons.load(std::memory_order_acquire); }
bool ModGetVietnameseSubtitles() { return g_vietnameseSubEnabled.load(std::memory_order_acquire); }
