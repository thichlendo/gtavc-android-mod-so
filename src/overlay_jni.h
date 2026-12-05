#pragma once

#include <cstdint>
#include <jni.h>

// Must be called synchronously inside JNI_OnLoad so we can capture the Android Main Thread
// ALooper (if JNI_OnLoad runs on the UI thread) for 100% main-thread DEX & Activity attachment.
void OverlayJniOnLoad(JavaVM* vm);

// Starts waiting for libGTAVC.so and the active game Activity, then loads the embedded DEX
// and attaches the transparent Android FrameLayout overlay via Activity.runOnUiThread.
void InitOverlayJni(JavaVM* vm);

// Thread-safe call from C++ hooks to display Vietnamese subtitles on Android TextView
// and read them aloud via TextToSpeech (Locale("vi", "VN")).
void OverlayNotifySubtitle(const char* utf8Text, int32_t durationMs);

// Thread-safe call to immediately hide/clear the Android overlay subtitle TextView.
void OverlayClearSubtitle();
