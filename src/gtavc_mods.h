#pragma once

#include <cstdint>

// Installs verified hooks into libGTAVC.so (CGame::Process first, then read-only subtitle hooks)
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

// New v1.07 features (all executed safely on Main Game Thread inside CGame::Process)
void ModSetVehicleSpeedEnabled(bool enabled);
void ModSetVehicleSpeedMultiplier(float multiplier);   // 0.5x .. 5.0x
void ModSetFlyingCarsEnabled(bool enabled);
void ModSetFlyingSpeedMultiplier(float multiplier);    // 0.5x .. 5.0x
void ModSetNoVehicleScratch(bool enabled);
void ModSetPedModelId(int32_t modelId);                // 0 = default Tommy, or valid Ped Model ID
void ModSetSpecialCharacter(const char* modelName);    // e.g. "igbuddy", "igdiaz", "igken", ...
void ModSetOutfit(const char* outfitName);             // e.g. "player", "player2".."player9", "play10", "play11", "play12"
