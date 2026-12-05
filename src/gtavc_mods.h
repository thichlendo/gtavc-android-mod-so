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
