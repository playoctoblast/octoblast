// app20/ui/voice_perm.h -- [AND-10] the microphone permission card of the phone (docs/v35/AND-10.md). Header only; app20/ui is
// outside both identity lists. Atomics between the mobile host and the UI, as ui/app_lifecycle.h:
//   ui_voice_perm_card(): host -> UI. 0 no card (every other platform: always 0), 1 "mic permission denied, can be asked again",
//     2 "denied for good: only the app's system settings can allow it". The Android host sets it when the player tries to talk
//     (or switches voice on) and RECORD_AUDIO is not granted, and clears it when it is.
//   ui_voice_perm_wish(): UI -> host, consumed by the host. 1 "Tekrar sor", 2 "Ayarları aç", 3 "Şimdi değil", 4 voice was
//     switched on in the settings (the first time the permission is asked: never at app start).
#pragma once

#include <atomic>

namespace blt2::ui {

inline std::atomic<int>& ui_voice_perm_card() {
  static std::atomic<int> v{0};
  return v;
}

inline std::atomic<int>& ui_voice_perm_wish() {
  static std::atomic<int> v{0};
  return v;
}

// [3.7 Q-IOS3] host -> the shared voice host: grows when the permission was given; a microphone that could not open for the lack of it is
// tried again at once (the first press or "Hep açık", which asked for it) instead of after the voice engine's 10 s idle time
inline std::atomic<unsigned>& ui_voice_perm_changes() {
  static std::atomic<unsigned> v{0};
  return v;
}

// [3.7 Q-IOS5] host -> the shared host loop: a phone's running microphone could not be kept open; it shows "Mikrofon açılamadı" once
inline std::atomic<bool>& ui_mic_gave_up() {
  static std::atomic<bool> v{false};
  return v;
}

}  // namespace blt2::ui
