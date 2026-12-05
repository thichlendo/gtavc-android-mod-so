#include "gtavc_mods.h"
#include "gtavc_symbols.h"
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
using FnGetWeaponInfo = void* (*)(int32_t weaponType);
using FnRequestModel = void (*)(int32_t modelId, int32_t flags);
using FnLoadAllRequestedModels = void (*)(bool priorityOnly);
using FnSetModelIsDeletable = void (*)(int32_t modelId);
using FnVehicleCheat = void (*)(int32_t modelId);
using FnHealthCheat = void (*)(uint8_t showHelp);
using FnWantedSetLevel = void (*)(void* wanted, int32_t level);
using FnVehicleFix = void (*)(void* veh);
using FnForceWeatherNow = void (*)(int16_t weatherType);

// Original trampoline pointers
FnVoid0 g_origGameProcess = nullptr;
FnVoid0 g_origTimerUpdate = nullptr;
void* g_origAddMessageRaw = nullptr;
void* g_origAddMessageJumpQRaw = nullptr;
void* g_origHudSetMessageRaw = nullptr;
void* g_origHudSetHelpMessageRaw = nullptr;

// Per-hook text encoding discovered from the real mangled symbol in libGTAVC.so
TextParamEncoding g_encAddMessage = TextParamEncoding::Ucs2;
TextParamEncoding g_encAddMessageJumpQ = TextParamEncoding::Ucs2;
TextParamEncoding g_encHudSetMessage = TextParamEncoding::Ucs2;
TextParamEncoding g_encHudSetHelpMessage = TextParamEncoding::Ucs2;

// One-shot diagnostic flags
std::atomic<bool> g_loggedFirstGameProcess{false};
std::atomic<bool> g_loggedFirstTimerUpdate{false};
std::atomic<bool> g_loggedFirstAddMessage{false};
std::atomic<bool> g_loggedFirstAddMessageJumpQ{false};
std::atomic<bool> g_loggedFirstHudSetMessage{false};
std::atomic<bool> g_loggedFirstHudSetHelpMessage{false};

// Continuous cheat state (written atomically from UI thread, applied ONLY inside CGame::Process)
std::atomic<bool> g_godMode{false};
std::atomic<bool> g_infiniteAmmo{false};
std::atomic<bool> g_neverWanted{false};
std::atomic<bool> g_hasPendingTimeScale{false};
std::atomic<float> g_pendingTimeScale{1.0f};
bool g_godModeWasActive = false;

enum class ActionType {
    AddMoney,
    GiveAllWeapons,
    SpawnVehicle,
    ClearWanted,
    FixVehicle,
    SetWeather,
    PassMission,
    SelectWeapon,
};

struct QueuedAction {
    ActionType type;
    int32_t param = 0;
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
    g_actionQueue.push_back({type, param});
}

// --- Subtitle Cleaning & Read-Only Decoding ---

std::string cleanGtaTags(const std::string& raw) {
    std::string clean;
    clean.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '~') {
            size_t end = raw.find('~', i + 1);
            if (end != std::string::npos && end - i <= 16) {
                if (end - i == 2 && (raw[i + 1] == 'n' || raw[i + 1] == 'N')) {
                    clean.push_back(' ');
                }
                i = end;
                continue;
            }
        }
        if (c < 0x20 && c != '\n' && c != '\t') {
            continue;
        }
        clean.push_back(raw[i]);
    }

    size_t start = 0;
    while (start < clean.size() &&
           (clean[start] == ' ' || clean[start] == '\t' || clean[start] == '\n')) {
        ++start;
    }
    size_t stop = clean.size();
    while (stop > start &&
           (clean[stop - 1] == ' ' || clean[stop - 1] == '\t' || clean[stop - 1] == '\n')) {
        --stop;
    }
    return clean.substr(start, stop - start);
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

    return cleanGtaTags(raw);
}

void dispatchSubtitle(uintptr_t textPtr, TextParamEncoding enc, uint32_t durationMs) {
    if (textPtr < 0x10000u) return;
    std::string utf8 = decodeGameTextToCleanUtf8(textPtr, enc);
    if (utf8.empty()) return;

    {
        std::lock_guard<std::mutex> lock(g_subMutex);
        if (utf8 == g_lastSubtitle) {
            return;
        }
        g_lastSubtitle = utf8;
    }

    if (durationMs < 2000) durationMs = 4500;
    if (durationMs > 12000) durationMs = 12000;
    OverlayNotifySubtitle(utf8.c_str(), static_cast<int32_t>(durationMs));
}

// --- Read-Only Subtitle Hooks (strictly verified against libGTAVC.so ABI) ---

void onAddMessageEnter(uintptr_t a0, uintptr_t a1) {
    if (!g_loggedFirstAddMessage.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CMessages::AddMessage invoked (text=0x%08x, time=%u, enc=%s)",
                     static_cast<unsigned>(a0), static_cast<unsigned>(a1), TextEncodingName(g_encAddMessage));
    }
    dispatchSubtitle(a0, g_encAddMessage, static_cast<uint32_t>(a1));
}

void hookAddMessage_3(uintptr_t a0, uintptr_t a1, uintptr_t a2) {
    onAddMessageEnter(a0, a1);
    if (g_origAddMessageRaw) reinterpret_cast<FnScalar3>(g_origAddMessageRaw)(a0, a1, a2);
}
void hookAddMessage_4(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    onAddMessageEnter(a0, a1);
    if (g_origAddMessageRaw) reinterpret_cast<FnScalar4>(g_origAddMessageRaw)(a0, a1, a2, a3);
}
void hookAddMessage_5(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    onAddMessageEnter(a0, a1);
    if (g_origAddMessageRaw) reinterpret_cast<FnScalar5>(g_origAddMessageRaw)(a0, a1, a2, a3, a4);
}

void onAddMessageJumpQEnter(uintptr_t a0, uintptr_t a1) {
    if (!g_loggedFirstAddMessageJumpQ.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CMessages::AddMessageJumpQ invoked (text=0x%08x, time=%u, enc=%s)",
                     static_cast<unsigned>(a0), static_cast<unsigned>(a1), TextEncodingName(g_encAddMessageJumpQ));
    }
    dispatchSubtitle(a0, g_encAddMessageJumpQ, static_cast<uint32_t>(a1));
}

void hookAddMessageJumpQ_3(uintptr_t a0, uintptr_t a1, uintptr_t a2) {
    onAddMessageJumpQEnter(a0, a1);
    if (g_origAddMessageJumpQRaw) reinterpret_cast<FnScalar3>(g_origAddMessageJumpQRaw)(a0, a1, a2);
}
void hookAddMessageJumpQ_4(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    onAddMessageJumpQEnter(a0, a1);
    if (g_origAddMessageJumpQRaw) reinterpret_cast<FnScalar4>(g_origAddMessageJumpQRaw)(a0, a1, a2, a3);
}
void hookAddMessageJumpQ_5(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    onAddMessageJumpQEnter(a0, a1);
    if (g_origAddMessageJumpQRaw) reinterpret_cast<FnScalar5>(g_origAddMessageJumpQRaw)(a0, a1, a2, a3, a4);
}

void onHudSetMessageEnter(uintptr_t a0) {
    if (!g_loggedFirstHudSetMessage.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CHud::SetMessage invoked (text=0x%08x, enc=%s)",
                     static_cast<unsigned>(a0), TextEncodingName(g_encHudSetMessage));
    }
    dispatchSubtitle(a0, g_encHudSetMessage, 4500);
}

void hookHudSetMessage_1(uintptr_t a0) {
    onHudSetMessageEnter(a0);
    if (g_origHudSetMessageRaw) reinterpret_cast<FnScalar1>(g_origHudSetMessageRaw)(a0);
}
void hookHudSetMessage_2(uintptr_t a0, uintptr_t a1) {
    onHudSetMessageEnter(a0);
    if (g_origHudSetMessageRaw) reinterpret_cast<FnScalar2>(g_origHudSetMessageRaw)(a0, a1);
}

void onHudSetHelpMessageEnter(uintptr_t a0, uintptr_t a2) {
    if (!g_loggedFirstHudSetHelpMessage.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CHud::SetHelpMessage invoked (text=0x%08x, enc=%s)",
                     static_cast<unsigned>(a0), TextEncodingName(g_encHudSetHelpMessage));
    }
    bool permanent = (a2 & 0xFFu) != 0;
    dispatchSubtitle(a0, g_encHudSetHelpMessage, permanent ? 6000 : 4000);
}

void hookHudSetHelpMessage_2(uintptr_t a0, uintptr_t a1) {
    onHudSetHelpMessageEnter(a0, 0);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar2>(g_origHudSetHelpMessageRaw)(a0, a1);
}
void hookHudSetHelpMessage_3(uintptr_t a0, uintptr_t a1, uintptr_t a2) {
    onHudSetHelpMessageEnter(a0, a2);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar3>(g_origHudSetHelpMessageRaw)(a0, a1, a2);
}
void hookHudSetHelpMessage_4(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    onHudSetHelpMessageEnter(a0, a2);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar4>(g_origHudSetHelpMessageRaw)(a0, a1, a2, a3);
}
void hookHudSetHelpMessage_5(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    onHudSetHelpMessageEnter(a0, a2);
    if (g_origHudSetHelpMessageRaw) reinterpret_cast<FnScalar5>(g_origHudSetHelpMessageRaw)(a0, a1, a2, a3, a4);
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
            reqModel(modelId, 1); // STREAMING_GAME_REQUIRED (same flag used by WeaponCheat1/2/3 in v1.07)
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
        if (weaponTypes[i] == 33) {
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
        if (g_symbols.weaponCheat3.address) {
            reinterpret_cast<FnVoid0>(g_symbols.weaponCheat3.address)();
            MyModLogStep("CHEAT_EXEC", "GiveAllWeapons fallback -> called WeaponCheat3()");
            return;
        }
        MyModLogStep("CHEAT_EXEC", "GiveAllWeapons skipped: required weapon/streaming symbols missing");
        return;
    }

    // Full top-tier Vice City loadout (1 weapon per slot, matching WeaponCheat2/3 slots)
    static constexpr int32_t kAllWeapons[] = {
        10, // Katana (slot 1)
        12, // Grenade (slot 2)
        18, // Python .357 (slot 3)
        21, // Spaz 12 Shotgun (slot 4)
        25, // MP5 (slot 5)
        26, // M4 (slot 6)
        33, // Minigun (slot 7)
        29, // Laser Sniper (slot 8)
    };
    static constexpr size_t kCount = sizeof(kAllWeapons) / sizeof(kAllWeapons[0]);

    std::vector<int32_t> models;
    preloadWeaponModels(kAllWeapons, kCount, models);

    auto giveWeapon = reinterpret_cast<FnPedGiveWeapon>(g_symbols.pedGiveWeapon.address);
    for (int32_t w : kAllWeapons) {
        uint32_t ammo = (w == 10) ? 1u : 9999u;
        giveWeapon(ped, w, ammo, true);
    }

    releaseWeaponModels(models);
    MyModLogStep("CHEAT_EXEC", "GiveAllWeapons OK -> preloaded %zu models & gave %zu weapons",
                 models.size(), kCount);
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

void applyContinuousCheats() {
    bool god = g_godMode.load(std::memory_order_relaxed);
    bool infAmmo = g_infiniteAmmo.load(std::memory_order_relaxed);
    bool neverWanted = g_neverWanted.load(std::memory_order_relaxed);
    bool needDisableGod = (!god && g_godModeWasActive);

    if (!god && !infAmmo && !neverWanted && !needDisableGod) {
        return;
    }

    void* ped = safeFindPlayerPed();
    if (!ped) return;
    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);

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

        void* veh = safeFindPlayerVehicle();
        if (veh) {
            auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
            auto* vehHealth = reinterpret_cast<float*>(vehBytes + GtAvcOffsets::kVehicleHealth);
            if (std::isfinite(*vehHealth) && *vehHealth > 0.0f && *vehHealth < 1000.0f) {
                *vehHealth = 1000.0f;
            }
            setEntityProofs(vehBytes, true);
        }
    } else if (needDisableGod) {
        g_godModeWasActive = false;
        setEntityProofs(pedBytes, false);
        if (void* veh = safeFindPlayerVehicle()) {
            setEntityProofs(reinterpret_cast<uint8_t*>(veh), false);
        }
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

    // 2. Read-only subtitle hooks (NEVER hook CWeapon/CParticle/DMAudio/CCamera/CPlayerPed!)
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
