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

// CPlaceable / CEntity / CPhysical (base of both CPed and CVehicle)
constexpr uintptr_t kEntityMatrix              = 0x04;  // CMatrix m_matrix (4x4 padded vectors)
constexpr uintptr_t kEntityRight               = 0x04;  // CVector m_matrix.right (X axis)
constexpr uintptr_t kEntityForward             = 0x14;  // CVector m_matrix.up (Y axis = forward in GTA)
constexpr uintptr_t kEntityUp                  = 0x24;  // CVector m_matrix.at (Z axis = up in GTA)
constexpr uintptr_t kEntityPos                 = 0x34;  // CVector m_matrix.pos
constexpr uintptr_t kEntityRwObject            = 0x4C;  // RwObject* / RpClump* m_pRwObject
constexpr uintptr_t kEntityFlags56             = 0x56;  // bit 1 (0x02) = bExplosionProof
constexpr uintptr_t kEntityFlags57             = 0x57;  // bit 1 (0x02) = bBulletProof, bit 2 (0x04) = bFireProof,
                                                        // bit 3 (0x08) = bCollisionProof, bit 4 (0x10) = bMeleeProof
constexpr uintptr_t kEntityModelIndex          = 0x60;  // int16_t m_nModelIndex
constexpr uint8_t   kProofMask56               = 0x02u; // bExplosionProof
constexpr uint8_t   kProofMask57               = 0x1Eu; // bBulletProof | bFireProof | bCollisionProof | bMeleeProof
constexpr uintptr_t kPhysicalMoveSpeed         = 0x74;  // CVector m_vecMoveSpeed (float x, y, z)
constexpr uintptr_t kPhysicalTurnSpeed         = 0x80;  // CVector m_vecTurnSpeed (float x, y, z)
constexpr uintptr_t kPhysicalMass              = 0xBC;  // float m_fMass

// CBaseModelInfo
constexpr uintptr_t kModelInfoName             = 0x04;  // char m_szName[24]
constexpr uintptr_t kModelInfoType             = 0x38;  // uint8_t m_type (6=Vehicle, 7=Ped)
constexpr size_t    kMaxModelInfoCount         = 6500;  // ms_modelInfoPtrs size = 26000 bytes

// CPed / CPlayerPed
constexpr uintptr_t kPedWeaponModel            = 0x1F0; // RpAtomic* m_pWeaponModel
constexpr uintptr_t kPedAnimGroup              = 0x1F4; // uint32_t m_animGroup
constexpr uintptr_t kPedState                  = 0x244; // uint32_t m_ePedState (0x38 = entering/in car)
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
constexpr uintptr_t kPlayerPedMinigunBarrel    = 0x71C; // RpAtomic* m_pMinigunBarrel

// CWanted
constexpr uintptr_t kWantedLevel               = 0x20;  // int32_t m_nWantedLevel (0..6)

// CWeaponInfo (sizeof = 0x64, array count = 37 [0..36], verified via LoadWeaponData & DoBulletImpact)
constexpr size_t    kMaxWeaponTypes            = 37;
constexpr size_t    kWeaponInfoSize            = 0x64;
constexpr uintptr_t kWeaponInfoFireType        = 0x00;  // uint32_t m_eWeaponFire (0=Melee, 1=InstantHit, 2=Projectile, 3=AreaEffect, 4=Camera)
constexpr uintptr_t kWeaponInfoClipSize        = 0x10;  // uint32_t m_nAmountofAmmunition
constexpr uintptr_t kWeaponInfoDamage          = 0x14;  // int32_t m_nDamage (verified LoadWeaponData 0x25d044 & DoBulletImpact 0x256e1e)
constexpr uintptr_t kWeaponInfoModelId1        = 0x54;  // int32_t m_nModelId
constexpr uintptr_t kWeaponInfoModelId2        = 0x58;  // int32_t m_nModelId2 (e.g. minigun2 barrel)
constexpr uintptr_t kWeaponInfoFlags           = 0x5C;  // uint32_t m_nFlags (verified LoadWeaponData 0x25d098 & ProcessPlayerWeapon)
constexpr uintptr_t kWeaponInfoSlot            = 0x60;  // uint32_t m_nWeaponSlot

// CWeaponInfo::m_nFlags verified bitmasks in libGTAVC.so v1.07
constexpr uint32_t  kWeaponFlagCanAim          = 0x00000040u; // bit 6: CANAIM (ProcessPlayerWeapon, HandleTapToTarget)
constexpr uint32_t  kWeaponFlagCanAimWithArm   = 0x00000080u; // bit 7: CANAIM_WITHARM (SetAimFlag, PointGunAt, CanWeRunAndFireWithWeapon)
constexpr uint32_t  kWeaponFlagFirstPerson     = 0x00000100u; // bit 8: 1STPERSON
constexpr uint32_t  kWeaponFlagHeavy           = 0x00000200u; // bit 9: HEAVY (blocks sprint/jump)

// Verified eWeaponType enum IDs from CWeaponInfo::ms_aWeaponNames (0x3a6d0c) in libGTAVC.so v1.07
constexpr int32_t   kWeaponTypeUnarmed         = 0;
constexpr int32_t   kWeaponTypeKatana          = 10;
constexpr int32_t   kWeaponTypeChainsaw        = 11;
constexpr int32_t   kWeaponTypeGrenade         = 12;
constexpr int32_t   kWeaponTypeRocket          = 16; // Rocket projectile
constexpr int32_t   kWeaponTypeColt45          = 17;
constexpr int32_t   kWeaponTypePython          = 18;
constexpr int32_t   kWeaponTypeShotgun         = 19;
constexpr int32_t   kWeaponTypeSpas12          = 20; // Spas12Shotgun (model 0x116)
constexpr int32_t   kWeaponTypeStubby          = 21; // StubbyShotgun (model 0x117)
constexpr int32_t   kWeaponTypeTec9            = 22;
constexpr int32_t   kWeaponTypeUzi             = 23;
constexpr int32_t   kWeaponTypeIngram          = 24;
constexpr int32_t   kWeaponTypeMp5             = 25;
constexpr int32_t   kWeaponTypeM4              = 26;
constexpr int32_t   kWeaponTypeRuger           = 27;
constexpr int32_t   kWeaponTypeSniper          = 28;
constexpr int32_t   kWeaponTypeLaserSniper     = 29;
constexpr int32_t   kWeaponTypeRocketLauncher  = 30; // RocketLauncher ("3 do ca" / Bazooka, slot 7, modelId1=0x11f=287)
constexpr int32_t   kWeaponTypeFlameThrower    = 31;
constexpr int32_t   kWeaponTypeM60             = 32;
constexpr int32_t   kWeaponTypeMinigun         = 33;

// tHandlingData
constexpr uintptr_t kHandlingEngineAccel       = 0x80;  // float m_fEngineAcceleration (game units)
constexpr uintptr_t kHandlingMaxVelocity       = 0x84;  // float m_fMaxVelocity (game units)
constexpr uintptr_t kHandlingBrakeDecel        = 0x94;  // float m_fBrakeDeceleration
constexpr uintptr_t kHandlingFlags             = 0xCC;  // uint32_t m_nFlags (bit 4 = 0x10 NO_DOORS)
constexpr uint32_t  kHandlingFlagNoDoors       = 0x10u;

// CVehicle / CAutomobile / CBike
constexpr uintptr_t kVehicleHandlingData       = 0x124; // tHandlingData* m_pHandlingData
constexpr uintptr_t kVehicleSteerAngle         = 0x1F0; // float m_fSteerAngle
constexpr uintptr_t kVehicleGasPedal           = 0x1F4; // float m_fGasPedal (-1..1)
constexpr uintptr_t kVehicleBrakePedal         = 0x1F8; // float m_fBrakePedal (0..1)
constexpr uintptr_t kVehicleFlags1FD           = 0x1FD; // bit 5 (0x20) = bIsHandbrakeOn
constexpr uintptr_t kVehicleFlags1FF           = 0x1FF; // bit 1 (0x02) = bIsDamaged, bit 6 (0x40) = bCanBeDamaged
constexpr uintptr_t kVehicleFlags201           = 0x201; // bit 1 (0x02) = bTyresDontBurst
constexpr uint8_t   kVehicleHandbrakeBit       = 0x20u;
constexpr uint8_t   kVehicleIsDamagedBit       = 0x02u;
constexpr uint8_t   kVehicleCanBeDamagedBit    = 0x40u;
constexpr uint8_t   kVehicleTyresDontBurstBit  = 0x02u;
constexpr uintptr_t kVehicleHealth             = 0x208; // float m_fHealth (1000.0f full)
constexpr uintptr_t kVehicleSteerInput         = 0x29C; // float m_fSteerInput (-1..1)
constexpr uintptr_t kVehicleClass              = 0x2A0; // uint32_t (0=Automobile, 1=Boat, 2=Train, 3=Heli, 4=Plane, 5=Bike)

// CAutomobile::m_damageManager (CDamageManager at +0x2A4)
constexpr uintptr_t kAutoDamageManager         = 0x2A4;
constexpr uintptr_t kDmgEngineStatus           = 0x04;  // uint8_t m_nEngineStatus (0 = ok, 250 = dead)
constexpr uintptr_t kDmgWheelStatus            = 0x05;  // uint8_t m_anWheelsStatus[4] (+0x05..+0x08)
constexpr uintptr_t kDmgDoorStatus             = 0x09;  // uint8_t m_anDoorsStatus[6] (+0x09..+0x0E)
constexpr uintptr_t kDmgLightStatus            = 0x10;  // uint32_t m_nLightsStatus (2 bits/light)
constexpr uintptr_t kDmgPanelStatus            = 0x14;  // uint32_t m_nPanelsStatus (4 bits/panel)
constexpr uintptr_t kAutoNumContactWheels      = 0x5C9; // uint8_t m_nNumContactWheels (0..4)

// CBike
constexpr uintptr_t kBikeWheelStatus           = 0x330; // uint8_t m_anWheelDamageState[2] (+0x330..+0x331)
constexpr uintptr_t kBikeLeanInput             = 0x478; // float Up/Down lean input (-1..1)
constexpr uintptr_t kBikeFlags488              = 0x488; // bit 6 (0x40) cleared in CBike::Fix()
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
    GtAvcSymbolEntry ms_fTimeStep;           // CTimer::ms_fTimeStep

    // Player & world
    GtAvcSymbolEntry worldPlayers;           // CWorld::Players
    GtAvcSymbolEntry worldPlayerInFocus;     // CWorld::PlayerInFocus
    GtAvcSymbolEntry findPlayerPed;          // FindPlayerPed
    GtAvcSymbolEntry findPlayerVehicle;      // FindPlayerVehicle
    GtAvcSymbolEntry findPlayerCoors;        // FindPlayerCoors
    GtAvcSymbolEntry worldAdd;               // CWorld::Add

    // Weapons, streaming, ped models & outfits
    GtAvcSymbolEntry pedGiveWeapon;          // CPed::GiveWeapon
    GtAvcSymbolEntry pedSetAmmo;             // CPed::SetAmmo
    GtAvcSymbolEntry pedSetCurrentWeapon;    // CPed::SetCurrentWeapon
    GtAvcSymbolEntry pedClearWeapons;        // CPed::ClearWeapons
    GtAvcSymbolEntry pedAddWeaponModel;      // CPed::AddWeaponModel
    GtAvcSymbolEntry pedRemoveWeaponModel;   // CPed::RemoveWeaponModel
    GtAvcSymbolEntry pedSetModelIndex;       // CPed::SetModelIndex
    GtAvcSymbolEntry pedDeleteRwObject;      // CPed::DeleteRwObject
    GtAvcSymbolEntry pedUndress;             // CPed::Undress(const char*)
    GtAvcSymbolEntry pedDress;               // CPed::Dress()
    GtAvcSymbolEntry changePlayerModel;      // ChangePlayerModel(const char*)
    GtAvcSymbolEntry getWeaponInfo;          // CWeaponInfo::GetWeaponInfo
    GtAvcSymbolEntry cameraUseMouse3rdPerson; // CCamera::m_bUseMouse3rdPerson (free-aim 3rd person crosshair)
    GtAvcSymbolEntry modelInfoPtrs;          // CModelInfo::ms_modelInfoPtrs
    GtAvcSymbolEntry requestModel;           // CStreaming::RequestModel
    GtAvcSymbolEntry requestSpecialModel;    // CStreaming::RequestSpecialModel
    GtAvcSymbolEntry loadAllRequestedModels; // CStreaming::LoadAllRequestedModels
    GtAvcSymbolEntry setModelIsDeletable;    // CStreaming::SetModelIsDeletable
    GtAvcSymbolEntry extraObjectsDir;        // CStreaming::ms_pExtraObjectsDir
    GtAvcSymbolEntry directoryFindItem;      // CDirectory::FindItem

    // Vehicle physics, flying & damage
    GtAvcSymbolEntry vehicleAllDodosCheat;   // CVehicle::bAllDodosCheat (COMEFLYWITHME)
    GtAvcSymbolEntry vehicleFlyingControl;   // CVehicle::FlyingControl
    GtAvcSymbolEntry physicalApplyMoveForce; // CPhysical::ApplyMoveForce
    GtAvcSymbolEntry damageResetStatus;      // CDamageManager::ResetDamageStatus
    GtAvcSymbolEntry padGetPad;              // CPad::GetPad
    GtAvcSymbolEntry padGetAccelerate;       // CPad::GetAccelerate
    GtAvcSymbolEntry padGetBrake;            // CPad::GetBrake
    GtAvcSymbolEntry padGetSteeringLR;       // CPad::GetSteeringLeftRight
    GtAvcSymbolEntry padGetSteeringUD;       // CPad::GetSteeringUpDown
    GtAvcSymbolEntry padGetHandBrake;        // CPad::GetHandBrake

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
