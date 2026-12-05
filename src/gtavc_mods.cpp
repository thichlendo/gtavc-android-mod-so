#include "gtavc_mods.h"
#include "gtavc_symbols.h"
#include "overlay_jni.h"
#include "SubstrateHook.h"

#include <android/log.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#define MOD_LOG_TAG "MyModGame"
#define MOD_LOGI(...) __android_log_print(ANDROID_LOG_INFO, MOD_LOG_TAG, __VA_ARGS__)
#define MOD_LOGW(...) __android_log_print(ANDROID_LOG_WARN, MOD_LOG_TAG, __VA_ARGS__)

namespace {

// Function pointer typedefs matching GTA:VC Android ARM32 ABI
using FnFindPlayerPed = void* (*)();
using FnFindPlayerVehicle = void* (*)();
using FnPedGiveWeapon = void (*)(void* ped, int32_t weaponType, uint32_t ammo, bool likeUnused);
using FnPedSetCurrentWeapon = void (*)(void* ped, int32_t weaponType);
using FnRequestModel = void (*)(int32_t modelId, int32_t flags);
using FnLoadAllRequestedModels = void (*)(bool priorityOnly);
using FnCreateCarForScript = void* (*)(int32_t modelId, CVector pos, uint8_t missionCar);

using FnAddMessage = void (*)(uint16_t* text, uint32_t time, uint16_t flag);
using FnAddMessageJumpQ = void (*)(uint16_t* text, uint32_t time, uint16_t flag);
using FnHudSetMessage = void (*)(uint16_t* text);
using FnHudSetHelpMessage = void (*)(uint16_t* text, bool quickMessage, bool permanent);
using FnGameProcess = void (*)();
using FnTimerUpdate = void (*)();

FnAddMessage g_origAddMessage = nullptr;
FnAddMessageJumpQ g_origAddMessageJumpQ = nullptr;
FnHudSetMessage g_origHudSetMessage = nullptr;
FnHudSetHelpMessage g_origHudSetHelpMessage = nullptr;
FnGameProcess g_origGameProcess = nullptr;
FnTimerUpdate g_origTimerUpdate = nullptr;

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

// Convert UTF-16LE (RwUcs2) to UTF-8 and strip GTA formatting tags (~r~, ~g~, ~w~, ~n~, etc.)
std::string ucs2ToCleanUtf8(const uint16_t* src) {
    if (!src) return {};

    std::string raw;
    raw.reserve(256);

    for (size_t i = 0; i < 1024; ++i) {
        uint16_t ch = src[i];
        if (ch == 0) break;

        if (ch < 0x80) {
            raw.push_back(static_cast<char>(ch));
        } else if (ch < 0x800) {
            raw.push_back(static_cast<char>(0xC0 | (ch >> 6)));
            raw.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        } else {
            raw.push_back(static_cast<char>(0xE0 | (ch >> 12)));
            raw.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
            raw.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        }
    }

    // Strip ~...~ formatting tokens
    std::string clean;
    clean.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '~') {
            size_t end = raw.find('~', i + 1);
            if (end != std::string::npos && end - i <= 16) {
                if (end - i == 2 && (raw[i + 1] == 'n' || raw[i + 1] == 'N')) {
                    clean.push_back(' ');
                }
                i = end;
                continue;
            }
        }
        clean.push_back(raw[i]);
    }

    // Trim leading/trailing whitespace
    size_t start = 0;
    while (start < clean.size() && (clean[start] == ' ' || clean[start] == '\t' || clean[start] == '\n')) {
        ++start;
    }
    size_t stop = clean.size();
    while (stop > start && (clean[stop - 1] == ' ' || clean[stop - 1] == '\t' || clean[stop - 1] == '\n')) {
        --stop;
    }
    return clean.substr(start, stop - start);
}

void dispatchSubtitle(const uint16_t* text, uint32_t durationMs) {
    if (!text) return;
    std::string utf8 = ucs2ToCleanUtf8(text);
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

// --- Subtitle Hooks (read-only; NEVER touch CFont) ---

void hookAddMessage(uint16_t* text, uint32_t time, uint16_t flag) {
    dispatchSubtitle(text, time);
    if (g_origAddMessage) {
        g_origAddMessage(text, time, flag);
    }
}

void hookAddMessageJumpQ(uint16_t* text, uint32_t time, uint16_t flag) {
    dispatchSubtitle(text, time);
    if (g_origAddMessageJumpQ) {
        g_origAddMessageJumpQ(text, time, flag);
    }
}

void hookHudSetMessage(uint16_t* text) {
    dispatchSubtitle(text, 4500);
    if (g_origHudSetMessage) {
        g_origHudSetMessage(text);
    }
}

void hookHudSetHelpMessage(uint16_t* text, bool quickMessage, bool permanent) {
    dispatchSubtitle(text, permanent ? 6000 : 4000);
    if (g_origHudSetHelpMessage) {
        g_origHudSetHelpMessage(text, quickMessage, permanent);
    }
}

// --- Safe Game Helpers (called ONLY on the game main thread) ---

void* safeFindPlayerPed() {
    if (!g_symbols.findPlayerPed.address) return nullptr;
    auto fn = reinterpret_cast<FnFindPlayerPed>(g_symbols.findPlayerPed.address);
    return fn();
}

void* safeFindPlayerVehicle() {
    if (!g_symbols.findPlayerVehicle.address) return nullptr;
    auto fn = reinterpret_cast<FnFindPlayerVehicle>(g_symbols.findPlayerVehicle.address);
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

    // Curated GTA:VC weapon IDs across every slot (Katana, Grenade, Python, Spaz, MP5, M4, Minigun, Laser Sniper)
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

    // GTA:VC CEntity -> CPlaceable (+0x04) -> CMatrix:
    // forward/up vector at +0x18 (0x04 + 0x14), position at +0x34 (0x04 + 0x30)
    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);
    CVector fwd{};
    CVector pos{};
    std::memcpy(&fwd, pedBytes + 0x18, sizeof(CVector));
    std::memcpy(&pos, pedBytes + 0x34, sizeof(CVector));

    // Validate finite coordinates before spawning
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

    // Clear active mission flag so the player completes/exits the mission cleanly
    *missionState = 0;

    // Award mission completion bonus ($5,000) and restore player health
    executeAddMoney(5000);
    OverlayNotifySubtitle("Nhiệm vụ đã hoàn thành! (+5.000$)", 4000);
    MOD_LOGI("Cleared OnAMissionFlag at ScriptSpace+0x%x", flagOffset);
}

void applyContinuousCheats() {
    void* ped = safeFindPlayerPed();
    if (!ped) return;
    auto* pedBytes = reinterpret_cast<uint8_t*>(ped);

    if (g_godMode.load(std::memory_order_relaxed)) {
        // GTA:VC ARM32 CPed: m_fHealth (+0x354), m_fArmour (+0x358)
        auto* health = reinterpret_cast<float*>(pedBytes + 0x354);
        auto* armour = reinterpret_cast<float*>(pedBytes + 0x358);
        if (std::isfinite(*health) && *health > 0.0f && *health <= 250.0f) {
            *health = 200.0f;
        }
        if (std::isfinite(*armour) && *armour >= 0.0f && *armour <= 250.0f) {
            *armour = 200.0f;
        }

        // Also keep currently driven vehicle invincible
        void* veh = safeFindPlayerVehicle();
        if (veh) {
            auto* vehBytes = reinterpret_cast<uint8_t*>(veh);
            // GTA:VC ARM32 CVehicle: m_fHealth (+0x204)
            auto* vehHealth = reinterpret_cast<float*>(vehBytes + 0x204);
            if (std::isfinite(*vehHealth) && *vehHealth > 0.0f && *vehHealth <= 1500.0f) {
                *vehHealth = 1000.0f;
            }
        }
    }

    if (g_infiniteAmmo.load(std::memory_order_relaxed)) {
        // GTA:VC ARM32 CPed::m_weapons[10] starts at +0x408, stride 0x18 bytes:
        // +0x00: eWeaponType, +0x04: eWeaponState, +0x08: ammoInClip, +0x0C: ammoTotal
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
    if (g_origGameProcess) {
        g_origGameProcess();
    }
    processGameTick();
}

void hookTimerUpdate() {
    if (g_origTimerUpdate) {
        g_origTimerUpdate();
    }
    processGameTick();
}

} // namespace

void InstallGtAvcHooks() {
    // 1. Subtitle hooks (ONLY read strings -> Android TextView + TTS; NEVER hook CFont)
    if (g_symbols.messagesAddMessage.address) {
        g_symbols.messagesAddMessage.hooked = MSHookFunction(
            g_symbols.messagesAddMessage.address,
            reinterpret_cast<void*>(hookAddMessage),
            reinterpret_cast<void**>(&g_origAddMessage));
    }

    if (g_symbols.messagesAddMessageJumpQ.address) {
        g_symbols.messagesAddMessageJumpQ.hooked = MSHookFunction(
            g_symbols.messagesAddMessageJumpQ.address,
            reinterpret_cast<void*>(hookAddMessageJumpQ),
            reinterpret_cast<void**>(&g_origAddMessageJumpQ));
    }

    if (g_symbols.hudSetMessage.address) {
        g_symbols.hudSetMessage.hooked = MSHookFunction(
            g_symbols.hudSetMessage.address,
            reinterpret_cast<void*>(hookHudSetMessage),
            reinterpret_cast<void**>(&g_origHudSetMessage));
    }

    if (g_symbols.hudSetHelpMessage.address) {
        g_symbols.hudSetHelpMessage.hooked = MSHookFunction(
            g_symbols.hudSetHelpMessage.address,
            reinterpret_cast<void*>(hookHudSetHelpMessage),
            reinterpret_cast<void**>(&g_origHudSetHelpMessage));
    }

    // 2. Game tick hook (prefer CGame::Process, fallback to CTimer::Update)
    if (g_symbols.gameProcess.address) {
        g_symbols.gameProcess.hooked = MSHookFunction(
            g_symbols.gameProcess.address,
            reinterpret_cast<void*>(hookGameProcess),
            reinterpret_cast<void**>(&g_origGameProcess));
    } else if (g_symbols.timerUpdate.address) {
        g_symbols.timerUpdate.hooked = MSHookFunction(
            g_symbols.timerUpdate.address,
            reinterpret_cast<void*>(hookTimerUpdate),
            reinterpret_cast<void**>(&g_origTimerUpdate));
    }

    // Refresh symbol log with hook statuses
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
