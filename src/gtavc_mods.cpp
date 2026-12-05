#include "gtavc_mods.h"
#include "gtavc_symbols.h"
#include "mymod_logger.h"
#include "overlay_jni.h"
#include "SubstrateHook.h"

#include <android/log.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#define MOD_LOG_TAG "MyModGame"
#define MOD_LOGI(...) __android_log_print(ANDROID_LOG_INFO, MOD_LOG_TAG, __VA_ARGS__)
#define MOD_LOGW(...) __android_log_print(ANDROID_LOG_WARN, MOD_LOG_TAG, __VA_ARGS__)

namespace {

// Game helper function pointer typedefs
using FnFindPlayerPed0 = void* (*)();
using FnFindPlayerPed1 = void* (*)(int32_t playerId);
using FnFindPlayerVehicle0 = void* (*)();
using FnFindPlayerVehicle1 = void* (*)(int32_t playerId);
using FnFindPlayerVehicle2 = void* (*)(int32_t playerId, bool includeRemote);
using FnPedGiveWeapon = void (*)(void* ped, int32_t weaponType, uint32_t ammo, bool likeUnused);
using FnPedSetCurrentWeapon = void (*)(void* ped, int32_t weaponType);
using FnRequestModel = void (*)(int32_t modelId, int32_t flags);
using FnLoadAllRequestedModels = void (*)(bool priorityOnly);
using FnCreateCarForScript = void* (*)(int32_t modelId, CVector pos, uint8_t missionCar);

// Exact-arity ARM32 AAPCS scalar/pointer function typedefs for hooked targets
using FnVoid0 = void (*)();
using FnScalar1 = void (*)(uintptr_t);
using FnScalar2 = void (*)(uintptr_t, uintptr_t);
using FnScalar3 = void (*)(uintptr_t, uintptr_t, uintptr_t);
using FnScalar4 = void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
using FnScalar5 = void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);

// Original trampoline pointers
void* g_origAddMessageRaw = nullptr;
void* g_origAddMessageJumpQRaw = nullptr;
void* g_origHudSetMessageRaw = nullptr;
void* g_origHudSetHelpMessageRaw = nullptr;
FnVoid0 g_origGameProcess = nullptr;
FnVoid0 g_origTimerUpdate = nullptr;

// Per-hook text encoding discovered from the real mangled symbol in libGTAVC.so
TextParamEncoding g_encAddMessage = TextParamEncoding::Ucs2;
TextParamEncoding g_encAddMessageJumpQ = TextParamEncoding::Ucs2;
TextParamEncoding g_encHudSetMessage = TextParamEncoding::Ucs2;
TextParamEncoding g_encHudSetHelpMessage = TextParamEncoding::Ucs2;

// One-shot diagnostic flags to log the exact first frame / first subtitle call without spam
std::atomic<bool> g_loggedFirstGameProcess{false};
std::atomic<bool> g_loggedFirstTimerUpdate{false};
std::atomic<bool> g_loggedFirstAddMessage{false};
std::atomic<bool> g_loggedFirstAddMessageJumpQ{false};
std::atomic<bool> g_loggedFirstHudSetMessage{false};
std::atomic<bool> g_loggedFirstHudSetHelpMessage{false};

std::atomic<bool> g_godMode{false};
std::atomic<bool> g_infiniteAmmo{false};

enum class ActionType {
    AddMoney,
    GiveAllWeapons,
    SpawnVehicle,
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

void enqueueAction(ActionType type, int32_t param = 0) {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_actionQueue.push_back({type, param});
}

// Strip GTA formatting tags (~r~, ~g~, ~w~, ~n~, ~h~, etc.) and trim whitespace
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
        // Filter non-printable ASCII control chars except space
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
    // Reject surrogate halves and out-of-range codepoints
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
    // Sanity check pointer (avoid null or small integer guards)
    if (textPtr < 0x10000u) return {};

    std::string raw;
    raw.reserve(256);

    if (enc == TextParamEncoding::Ucs2) {
        const auto* src = reinterpret_cast<const uint16_t*>(textPtr);
        for (size_t i = 0; i < 1024; ++i) {
            uint16_t ch = src[i];
            if (ch == 0) break;
            appendCodepointUtf8(raw, ch);
        }
    } else if (enc == TextParamEncoding::Utf8) {
        const auto* src = reinterpret_cast<const unsigned char*>(textPtr);
        for (size_t i = 0; i < 1024; ++i) {
            unsigned char ch = src[i];
            if (ch == 0) break;
            if (ch < 0x80) {
                raw.push_back(static_cast<char>(ch));
            } else {
                // Treat extended 8-bit GTA char as Latin-1 safely to prevent invalid UTF-8
                appendCodepointUtf8(raw, ch);
            }
        }
    } else if (enc == TextParamEncoding::Wide32) {
        const auto* src = reinterpret_cast<const uint32_t*>(textPtr);
        for (size_t i = 0; i < 1024; ++i) {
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

// --- Exact-arity Subtitle Hooks (read-only; NEVER touch CFont) ---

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

// --- Safe Game Helpers (called ONLY on the game main thread when user triggers a cheat) ---

void* safeFindPlayerPed() {
    if (!g_symbols.findPlayerPed.address) return nullptr;
    if (g_symbols.findPlayerPed.sig.valid && g_symbols.findPlayerPed.sig.paramCount == 1) {
        auto fn = reinterpret_cast<FnFindPlayerPed1>(g_symbols.findPlayerPed.address);
        return fn(-1);
    }
    auto fn = reinterpret_cast<FnFindPlayerPed0>(g_symbols.findPlayerPed.address);
    return fn();
}

void* safeFindPlayerVehicle() {
    if (!g_symbols.findPlayerVehicle.address) return nullptr;
    if (g_symbols.findPlayerVehicle.sig.valid && g_symbols.findPlayerVehicle.sig.paramCount == 2) {
        auto fn = reinterpret_cast<FnFindPlayerVehicle2>(g_symbols.findPlayerVehicle.address);
        return fn(-1, false);
    }
    if (g_symbols.findPlayerVehicle.sig.valid && g_symbols.findPlayerVehicle.sig.paramCount == 1) {
        auto fn = reinterpret_cast<FnFindPlayerVehicle1>(g_symbols.findPlayerVehicle.address);
        return fn(-1);
    }
    auto fn = reinterpret_cast<FnFindPlayerVehicle0>(g_symbols.findPlayerVehicle.address);
    return fn();
}

void executeAddMoney(int32_t amount) {
    if (!g_symbols.worldPlayers.address) {
        MOD_LOGW("CWorld::Players not found; cannot add money");
        return;
    }
    void* ped = safeFindPlayerPed();
    auto* playerInfo = reinterpret_cast<uint8_t*>(g_symbols.worldPlayers.address);
    if (!playerInfo) return;

    // Sanity check: CWorld::Players[0].m_pPed (+0x00) should match FindPlayerPed()
    void* infoPed = *reinterpret_cast<void**>(playerInfo);
    if (ped && infoPed != ped) {
        MOD_LOGW("CWorld::Players[0].m_pPed mismatch (%p vs %p); skipping money write for safety",
                 infoPed, ped);
        return;
    }

    // GTA:VC ARM32 CPlayerInfo: m_nMoney (+0x94), m_nVisibleMoney (+0x98)
    auto* moneyPtr = reinterpret_cast<int32_t*>(playerInfo + 0x94);
    auto* displayMoneyPtr = reinterpret_cast<int32_t*>(playerInfo + 0x98);
    *moneyPtr += amount;
    *displayMoneyPtr = *moneyPtr;
    MOD_LOGI("Added $%d -> total $%d", amount, *moneyPtr);
}

void executeGiveAllWeapons() {
    void* ped = safeFindPlayerPed();
    if (!ped || !g_symbols.pedGiveWeapon.address) {
        MOD_LOGW("Cannot give weapons (ped=%p, GiveWeapon=%p)", ped, g_symbols.pedGiveWeapon.address);
        return;
    }

    static constexpr int32_t kAllWeapons[] = {
        10, // Katana
        12, // Grenade
        18, // Python (.357)
        21, // Spaz 12 Shotgun
        25, // MP5
        26, // M4
        33, // Minigun
        29, // Laser Sniper
    };

    auto giveWeapon = reinterpret_cast<FnPedGiveWeapon>(g_symbols.pedGiveWeapon.address);
    for (int32_t w : kAllWeapons) {
        giveWeapon(ped, w, 9999, true);
    }
    MOD_LOGI("Gave full weapon loadout");
}

void executeSelectWeapon(int32_t weaponType) {
    void* ped = safeFindPlayerPed();
    if (!ped) return;

    if (weaponType > 0 && g_symbols.pedGiveWeapon.address) {
        auto giveWeapon = reinterpret_cast<FnPedGiveWeapon>(g_symbols.pedGiveWeapon.address);
        giveWeapon(ped, weaponType, 500, true);
    }
    if (g_symbols.pedSetCurrentWeapon.address) {
        auto setWeapon = reinterpret_cast<FnPedSetCurrentWeapon>(g_symbols.pedSetCurrentWeapon.address);
        setWeapon(ped, weaponType);
        MOD_LOGI("Equipped weapon ID %d", weaponType);
    }
}

void executeSpawnVehicle(int32_t modelId) {
    if (modelId < 130 || modelId > 236) return;
    if (!g_symbols.requestModel.address ||
        !g_symbols.loadAllRequestedModels.address ||
        !g_symbols.createCarForScript.address) {
        MOD_LOGW("Vehicle spawn symbols missing");
        return;
    }

    void* ped = safeFindPlayerPed();
    if (!ped) return;

    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
    CVector fwd{};
    CVector pos{};
    std::memcpy(&fwd, pedBytes + 0x18, sizeof(CVector));
    std::memcpy(&pos, pedBytes + 0x34, sizeof(CVector));

    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
        return;
    }

    float fwdLen = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y);
    if (fwdLen > 0.01f && std::isfinite(fwdLen)) {
        pos.x += (fwd.x / fwdLen) * 5.5f;
        pos.y += (fwd.y / fwdLen) * 5.5f;
    } else {
        pos.x += 5.5f;
    }
    pos.z += 0.8f;

    auto reqModel = reinterpret_cast<FnRequestModel>(g_symbols.requestModel.address);
    auto loadModels = reinterpret_cast<FnLoadAllRequestedModels>(g_symbols.loadAllRequestedModels.address);
    auto createCar = reinterpret_cast<FnCreateCarForScript>(g_symbols.createCarForScript.address);

    reqModel(modelId, 2);
    loadModels(false);
    void* car = createCar(modelId, pos, 0);
    MOD_LOGI("Spawned vehicle ID %d at (%.1f, %.1f, %.1f) -> %p", modelId, pos.x, pos.y, pos.z, car);
}

void executePassMission() {
    if (!g_symbols.onAMissionFlag.address || !g_symbols.scriptSpace.address) {
        OverlayNotifySubtitle("Không tìm thấy biến nhiệm vụ trên phiên bản này.", 3500);
        return;
    }

    uint32_t flagOffset = *reinterpret_cast<uint32_t*>(g_symbols.onAMissionFlag.address);
    auto* scriptSpace = reinterpret_cast<uint8_t*>(g_symbols.scriptSpace.address);
    if (flagOffset == 0 || flagOffset > 262144) {
        OverlayNotifySubtitle("Hiện không ở trong nhiệm vụ nào.", 3000);
        return;
    }

    auto* missionState = reinterpret_cast<int32_t*>(scriptSpace + flagOffset);
    if (*missionState == 0) {
        OverlayNotifySubtitle("Hiện không ở trong nhiệm vụ nào.", 3000);
        return;
    }

    *missionState = 0;
    executeAddMoney(5000);
    OverlayNotifySubtitle("Nhiệm vụ đã hoàn thành! (+5.000$)", 4000);
    MOD_LOGI("Cleared OnAMissionFlag at ScriptSpace+0x%x", flagOffset);
}

void applyContinuousCheats() {
    bool god = g_godMode.load(std::memory_order_relaxed);
    bool infAmmo = g_infiniteAmmo.load(std::memory_order_relaxed);
    // CRITICAL: Do NOT invoke FindPlayerPed() every frame when no continuous cheat is active!
    if (!god && !infAmmo) return;

    void* ped = safeFindPlayerPed();
    if (!ped) return;
    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);

    if (god) {
        auto* health = reinterpret_cast<float*>(pedBytes + 0x354);
        auto* armour = reinterpret_cast<float*>(pedBytes + 0x358);
        if (std::isfinite(*health) && *health > 0.0f && *health <= 250.0f) {
            *health = 200.0f;
        }
        if (std::isfinite(*armour) && *armour >= 0.0f && *armour <= 250.0f) {
            *armour = 200.0f;
        }

        void* veh = safeFindPlayerVehicle();
        if (veh) {
            auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
            auto* vehHealth = reinterpret_cast<float*>(vehBytes + 0x204);
            if (std::isfinite(*vehHealth) && *vehHealth > 0.0f && *vehHealth <= 1500.0f) {
                *vehHealth = 1000.0f;
            }
        }
    }

    if (infAmmo) {
        for (int slot = 0; slot < 10; ++slot) {
            uint8_t* w = pedBytes + 0x408 + slot * 0x18;
            int32_t wType = *reinterpret_cast<int32_t*>(w + 0x00);
            if (wType >= 12 && wType <= 36) {
                auto* ammoInClip = reinterpret_cast<uint32_t*>(w + 0x08);
                auto* ammoTotal = reinterpret_cast<uint32_t*>(w + 0x0C);
                if (*ammoTotal > 0 && *ammoTotal < 9000) {
                    *ammoTotal = 9999;
                }
                if (*ammoInClip < 50 && *ammoTotal >= 50) {
                    *ammoInClip = 99;
                }
            }
        }
    }
}

void processGameTick() {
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
            case ActionType::PassMission:
                executePassMission();
                break;
            case ActionType::SelectWeapon:
                executeSelectWeapon(act.param);
                break;
        }
    }

    applyContinuousCheats();
}

void hookGameProcess() {
    if (!g_loggedFirstGameProcess.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CGame::Process() entered for the first time (calling orig=%p)",
                     reinterpret_cast<void*>(g_origGameProcess));
    }
    if (g_origGameProcess) {
        g_origGameProcess();
    }
    processGameTick();
}

void hookTimerUpdate() {
    if (!g_loggedFirstTimerUpdate.exchange(true, std::memory_order_relaxed)) {
        MyModLogStep("HOOK_FIRST_CALL", "CTimer::Update() entered for the first time (calling orig=%p)",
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
        MyModLogStep("HOOK_SKIP", "Skipping %s: unsupported/non-scalar mangled signature '%s' (suffix='%s')",
                     entry.logicalName, entry.mangledName.c_str(), entry.sig.rawSuffix.c_str());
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

    // 1. Subtitle hooks (strictly verified against v1.07-v1.12 mangled ABI before hooking)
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

    // 2. Game tick hook (strictly verify 0-arg void signature 'Ev' before hooking)
    if (g_symbols.gameProcess.address) {
        if (g_symbols.gameProcess.sig.valid && g_symbols.gameProcess.sig.paramCount == 0) {
            installVerifiedHook(
                g_symbols.gameProcess,
                reinterpret_cast<void*>(hookGameProcess),
                reinterpret_cast<void**>(&g_origGameProcess));
        } else {
            MyModLogStep("HOOK_SKIP", "Skipping CGame::Process: unexpected signature '%s'",
                         g_symbols.gameProcess.mangledName.c_str());
        }
    } else if (g_symbols.timerUpdate.address) {
        if (g_symbols.timerUpdate.sig.valid && g_symbols.timerUpdate.sig.paramCount == 0) {
            installVerifiedHook(
                g_symbols.timerUpdate,
                reinterpret_cast<void*>(hookTimerUpdate),
                reinterpret_cast<void**>(&g_origTimerUpdate));
        } else {
            MyModLogStep("HOOK_SKIP", "Skipping CTimer::Update: unexpected signature '%s'",
                         g_symbols.timerUpdate.mangledName.c_str());
        }
    }

    MyModLogStep("HOOK_ALL_DONE", "Finished hook installation pass; refreshing symbol summary");
    DumpGtAvcSymbolsLog();
}

void ModAddMoney(int32_t amount) {
    enqueueAction(ActionType::AddMoney, amount);
}

void ModSetGodMode(bool enabled) {
    g_godMode.store(enabled, std::memory_order_relaxed);
    MOD_LOGI("God mode = %d", enabled ? 1 : 0);
}

void ModSetInfiniteAmmo(bool enabled) {
    g_infiniteAmmo.store(enabled, std::memory_order_relaxed);
    MOD_LOGI("Infinite ammo = %d", enabled ? 1 : 0);
}

void ModGiveAllWeapons() {
    enqueueAction(ActionType::GiveAllWeapons);
}

void ModSpawnVehicle(int32_t modelId) {
    enqueueAction(ActionType::SpawnVehicle, modelId);
}

void ModPassCurrentMission() {
    enqueueAction(ActionType::PassMission);
}

void ModSetTimeScale(float scale) {
    if (!g_symbols.ms_fTimeScale.address) return;
    if (scale < 0.05f) scale = 0.05f;
    if (scale > 2.0f) scale = 2.0f;
    *reinterpret_cast<float*>(g_symbols.ms_fTimeScale.address) = scale;
}

void ModSelectWeapon(int32_t weaponType) {
    enqueueAction(ActionType::SelectWeapon, weaponType);
}
