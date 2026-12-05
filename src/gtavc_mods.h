#pragma once

#include <cstdint>

// Installs verified hooks into libGTAVC.so (CGame::Process first, then subtitle hooks)
// and updates mymod_symbols.log.
void InstallGtAvcHooks();

// Thread-safe mod actions invoked from the Android JNI overlay (executed ONLY inside CGame::Process)
void ModAddMoney(int32_t amount);
void ModSetGodMode(bool enabled);
void ModSetInfiniteAmmo(bool enabled);
void ModSetNeverWanted(bool enabled);
void ModClearWanted();
void ModGiveAllWeapons();
void ModSpawnVehicle(int32_t modelId);
void ModFixVehicle();
void ModSetWeather(int32_t weatherIndex); // 0=Sunny, 1=Rainy, 2=Foggy, 3=Cloudy
void ModPassCurrentMission();
void ModSetTimeScale(float scale);
void ModSelectWeapon(int32_t weaponType);

// Vehicle & character features (all executed safely on Main Game Thread inside CGame::Process)
void ModSetVehicleSpeedEnabled(bool enabled);
void ModSetVehicleSpeedMultiplier(float multiplier);   // 0.5x .. 5.0x
void ModSetFlyingCarsEnabled(bool enabled);
void ModSetFlyingSpeedMultiplier(float multiplier);    // 0.5x .. 5.0x
void ModSetNoVehicleScratch(bool enabled);
void ModSetPedModelId(int32_t modelId);                // 0 = default Tommy, or valid Ped Model ID
void ModSetSpecialCharacter(const char* modelName);    // e.g. "igbuddy", "igdiaz", "igken", ...
void ModSetOutfit(const char* outfitName);             // e.g. "player", "player2".."player9", "play10", "play11", "play12"

// Weapon Damage Multiplier (per-weapon), Free Aim All Weapons & Vietnamese Subtitle Translation
void ModSetWeaponDamageMultiplier(int32_t weaponType, float multiplier); // 1.0x .. 10.0x (One-Hit)
float ModGetWeaponDamageMultiplier(int32_t weaponType);
void ModResetWeaponDamage(int32_t weaponType);
void ModResetAllWeaponDamage();

void ModSetFreeAimAllWeapons(bool enabled);
void ModSetVietnameseSubtitles(bool enabled);

// Atomic state getters for 100% UI <-> JNI <-> C++ synchronization
bool ModGetGodMode();
bool ModGetInfiniteAmmo();
bool ModGetNeverWanted();
bool ModGetVehicleSpeedEnabled();
bool ModGetFlyingCarsEnabled();
bool ModGetNoVehicleScratch();
bool ModGetFreeAimAllWeapons();
bool ModGetVietnameseSubtitles();
