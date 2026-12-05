#pragma once

#include <cstdint>

// Installs all hooks into libGTAVC.so (only when symbols are non-null) and updates the symbol log.
void InstallGtAvcHooks();

// Thread-safe mod actions invoked from the Android JNI overlay
void ModAddMoney(int32_t amount);
void ModSetGodMode(bool enabled);
void ModSetInfiniteAmmo(bool enabled);
void ModGiveAllWeapons();
void ModSpawnVehicle(int32_t modelId);
void ModPassCurrentMission();
void ModSetTimeScale(float scale);
void ModSelectWeapon(int32_t weaponType);
