#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct CVector {
    float x;
    float y;
    float z;
};

// Verified byte offsets extracted directly by disassembling libGTAVC.so (ARM32/Thumb-2, v1.07)
namespace GtAvcOffsets {
// CPlayerInfo (CWorld::Players, sizeof = 0x174)
constexpr uintptr_t kPlayerInfoSize            = 0x174;
constexpr uintptr_t kPlayerInfoPed             = 0x00;  // CPlayerPed* m_pPed
constexpr uintptr_t kPlayerInfoMoney           = 0xA0;  // int32_t m_nMoney (clamped to 999,999,999)
constexpr uintptr_t kPlayerInfoDisplayMoney    = 0xA4;  // int32_t m_nDisplayMoney (HUD money)
constexpr uintptr_t kPlayerInfoMaxHealth       = 0x143; // uint8_t m_nMaxHealth (default 100)
constexpr uintptr_t kPlayerInfoMaxArmour       = 0x144; // uint8_t m_nMaxArmour (default 100)

// CEntity / CPhysical (base of both CPed and CVehicle)
constexpr uintptr_t kEntityPos                 = 0x34;  // CVector m_pos
constexpr uintptr_t kEntityFlags56             = 0x56;  // bit 1 (0x02) = bExplosionProof
constexpr uintptr_t kEntityFlags57             = 0x57;  // bit 1 (0x02) = bBulletProof, bit 2 (0x04) = bFireProof,
                                                        // bit 3 (0x08) = bCollisionProof, bit 4 (0x10) = bMeleeProof
constexpr uint8_t   kProofMask56               = 0x02u; // bExplosionProof
constexpr uint8_t   kProofMask57               = 0x1Eu; // bBulletProof | bFireProof | bCollisionProof | bMeleeProof

// CPed / CPlayerPed
constexpr uintptr_t kPedHealth                 = 0x354; // float m_fHealth
constexpr uintptr_t kPedArmour                 = 0x358; // float m_fArmour
constexpr uintptr_t kPedMyVehicle              = 0x3A8; // CVehicle* m_pMyVehicle
constexpr uintptr_t kPedInVehicle              = 0x3AC; // uint8_t m_bInVehicle
constexpr uintptr_t kPedWeaponsArray           = 0x408; // CWeapon m_aWeapons[10]
constexpr size_t    kPedWeaponSlotCount        = 10;
constexpr size_t    kWeaponStructSize          = 0x18;
constexpr uintptr_t kWeaponType                = 0x00;  // int32_t m_eWeaponType
constexpr uintptr_t kWeaponState               = 0x04;  // int32_t m_eState (0=READY, 1=FIRING, 2=RELOADING, 3=OUT_OF_AMMO)
constexpr uintptr_t kWeaponAmmoInClip          = 0x08;  // uint32_t m_nAmmoInClip
constexpr uintptr_t kWeaponTotalAmmo           = 0x0C;  // uint32_t m_nTotalAmmo
constexpr uintptr_t kPedCurrentWeapon          = 0x504; // int8_t m_nCurrentWeapon (slot index)
constexpr uintptr_t kPlayerPedWanted           = 0x5F8; // CWanted* m_pWanted

// CWanted
constexpr uintptr_t kWantedLevel               = 0x20;  // int32_t m_nWantedLevel (0..6)

// CWeaponInfo (sizeof = 0x64)
constexpr uintptr_t kWeaponInfoClipSize        = 0x10;  // uint32_t m_nAmountofAmmunition
constexpr uintptr_t kWeaponInfoModelId1        = 0x54;  // int32_t m_nModelId
constexpr uintptr_t kWeaponInfoModelId2        = 0x58;  // int32_t m_nModelId2 (e.g. minigun2 barrel)
constexpr uintptr_t kWeaponInfoSlot            = 0x60;  // uint32_t m_nWeaponSlot

// CVehicle
constexpr uintptr_t kVehicleHealth             = 0x208; // float m_fHealth (1000.0f full)
constexpr uintptr_t kVehicleClass              = 0x2A0; // uint32_t (0=Automobile, 1=Boat, 2=Train, 3=Heli, 4=Plane, 5=Bike)
} // namespace GtAvcOffsets

enum class TextParamEncoding {
    Unknown = 0,
    Ucs2,   // unsigned short* / const unsigned short* (Pt / PKt)
    Utf8,   // char* / const char* (Pc / PKc)
    Wide32, // wchar_t* / const wchar_t* on ARM32 (Pw / PKw)
};

struct MangledSignatureInfo {
    bool valid = false;
    int paramCount = 0;
    TextParamEncoding firstParamText = TextParamEncoding::Unknown;
    bool allScalarOrPtr = false;
    std::string rawSuffix;
};

struct GtAvcSymbolEntry {
    const char* logicalName = "";
    std::string mangledName;
    void* address = nullptr;
    uintptr_t offset = 0;
    size_t symSize = 0;
    uint8_t symType = 0;
    bool hooked = false;
    MangledSignatureInfo sig;
};

struct GtAvcSymbols {
    uintptr_t baseAddress = 0;
    void* dlHandle = nullptr;
    size_t totalDynSymsScanned = 0;

    // Core loop & time
    GtAvcSymbolEntry gameProcess;            // CGame::Process
    GtAvcSymbolEntry timerUpdate;            // CTimer::Update
    GtAvcSymbolEntry ms_fTimeScale;          // CTimer::ms_fTimeScale

    // Player & world
    GtAvcSymbolEntry worldPlayers;           // CWorld::Players
    GtAvcSymbolEntry worldPlayerInFocus;     // CWorld::PlayerInFocus
    GtAvcSymbolEntry findPlayerPed;          // FindPlayerPed
    GtAvcSymbolEntry findPlayerVehicle;      // FindPlayerVehicle
    GtAvcSymbolEntry findPlayerCoors;        // FindPlayerCoors
    GtAvcSymbolEntry worldAdd;               // CWorld::Add

    // Weapons & streaming
    GtAvcSymbolEntry pedGiveWeapon;          // CPed::GiveWeapon
    GtAvcSymbolEntry pedSetAmmo;             // CPed::SetAmmo
    GtAvcSymbolEntry pedSetCurrentWeapon;    // CPed::SetCurrentWeapon
    GtAvcSymbolEntry pedClearWeapons;        // CPed::ClearWeapons
    GtAvcSymbolEntry getWeaponInfo;          // CWeaponInfo::GetWeaponInfo
    GtAvcSymbolEntry requestModel;           // CStreaming::RequestModel
    GtAvcSymbolEntry loadAllRequestedModels; // CStreaming::LoadAllRequestedModels
    GtAvcSymbolEntry setModelIsDeletable;    // CStreaming::SetModelIsDeletable

    // Built-in cheat functions exported by libGTAVC.so v1.07
    GtAvcSymbolEntry healthCheat;            // HealthCheat(unsigned char)
    GtAvcSymbolEntry armourCheat;            // ArmourCheat()
    GtAvcSymbolEntry weaponCheat1;           // WeaponCheat1()
    GtAvcSymbolEntry weaponCheat2;           // WeaponCheat2()
    GtAvcSymbolEntry weaponCheat3;           // WeaponCheat3()
    GtAvcSymbolEntry vehicleCheat;           // VehicleCheat(int)
    GtAvcSymbolEntry tankCheat;              // TankCheat()
    GtAvcSymbolEntry wantedLevelUpCheat;     // WantedLevelUpCheat()
    GtAvcSymbolEntry wantedLevelDownCheat;   // WantedLevelDownCheat()
    GtAvcSymbolEntry sunnyWeatherCheat;      // SunnyWeatherCheat()
    GtAvcSymbolEntry rainyWeatherCheat;      // RainyWeatherCheat()
    GtAvcSymbolEntry foggyWeatherCheat;      // FoggyWeatherCheat()
    GtAvcSymbolEntry cloudyWeatherCheat;     // CloudyWeatherCheat()

    // Wanted, Vehicle Fix, Weather direct helpers
    GtAvcSymbolEntry wantedCheatLevel;       // CWanted::CheatWantedLevel(int)
    GtAvcSymbolEntry wantedSetLevel;         // CWanted::SetWantedLevel(int)
    GtAvcSymbolEntry automobileFix;          // CAutomobile::Fix()
    GtAvcSymbolEntry bikeFix;                // CBike::Fix()
    GtAvcSymbolEntry forceWeatherNow;        // CWeather::ForceWeatherNow(short)

    // Subtitle targets (hooked ONLY when signature matches 100%, read-only)
    GtAvcSymbolEntry messagesAddMessage;      // CMessages::AddMessage
    GtAvcSymbolEntry messagesAddMessageJumpQ; // CMessages::AddMessageJumpQ
    GtAvcSymbolEntry messagesAddBigMessage;   // CMessages::AddBigMessage
    GtAvcSymbolEntry hudSetMessage;           // CHud::SetMessage
    GtAvcSymbolEntry hudSetHelpMessage;       // CHud::SetHelpMessage

    // Mission script state
    GtAvcSymbolEntry onAMissionFlag; // CTheScripts::OnAMissionFlag
    GtAvcSymbolEntry scriptSpace;    // CTheScripts::ScriptSpace
    GtAvcSymbolEntry pActiveScripts; // CTheScripts::pActiveScripts
};

extern GtAvcSymbols g_symbols;

// Decodes an Itanium C++ ABI mangled function symbol's parameter list for ARM32 AAPCS validation.
MangledSignatureInfo ParseMangledSignature(const std::string& mangledName);

const char* TextEncodingName(TextParamEncoding enc);

// Returns true once libGTAVC.so has been located in the process.
bool IsGtAvcLibLoaded();

// Waits until libGTAVC.so is loaded into the process, scans its ELF .dynsym table
// combined with dlsym, populates g_symbols, and logs detailed step-by-step reports.
bool InitGtAvcSymbols();

// Appends the full resolved symbol, verified offset table & hook status summary to mymod_symbols.log.
void DumpGtAvcSymbolsLog();
