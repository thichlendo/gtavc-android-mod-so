#pragma once

#include <cstdint>
#include <jni.h>

// Attaches the transparent Android FrameLayout overlay (Subtitles TextView, TTS,
// 4-tap Vietnamese Mod Menu, GTA V Weapon Wheel) to the game's current Activity.
void InitOverlayJni(JavaVM* vm);

// Thread-safe call from C++ hooks to display Vietnamese subtitles on Android TextView
// and read them aloud via TextToSpeech (Locale("vi", "VN")).
void OverlayNotifySubtitle(const char* utf8Text, int32_t durationMs);
