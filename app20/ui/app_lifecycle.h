// app20/ui/app_lifecycle.h -- [AND-11] the mobile host's app lifecycle (docs/v35/AND-11.md). Header only; nothing here is a room or
// simulation identity input (app20/ui is outside both lists).
//
// ui_app_background() is set by a mobile host when the system hides the app and shows it again (Android: OctoblastActivity's
// onStop / onStart, the same moments SDL itself pauses and resumes on API 24+):
//   -1  never reported (every desktop host, the Switch, the PS4): the background policy is off;
//    0  the app is on screen;
//    1  the app is in the background (HOME, the app switcher, the screen locked, a call over it);
//    2  [3.7 Q-IOS1] iOS only: still on screen and running but interrupted (a call, Siri, the app switcher, Control Center).
// ui_app_background_seq() counts the times it went to the background, so a background that began and ended between two UI
// frames is still seen. ui::draw feeds both to ui/bg_policy.h.
//
// ui_session_shown() is the other direction: ui::draw says every frame whether a session screen (Booting, Match, the Tab menu)
// is what the app shows. The Android host reads it when the app comes back (the session marker, android_lifecycle.cpp).
// ui_room_held() [3.7 Q-IOS1]: a room or a room match is held; iOS keeps its short background time while one is (ios_lifecycle.mm).
#pragma once

#include <atomic>

namespace blt2::ui {

constexpr int kAppInactive = 2;

inline std::atomic<int>& ui_app_background() {
  static std::atomic<int> v{-1};
  return v;
}

inline std::atomic<unsigned>& ui_app_background_seq() {
  static std::atomic<unsigned> v{0};
  return v;
}

inline std::atomic<bool>& ui_session_shown() {
  static std::atomic<bool> v{false};
  return v;
}

inline std::atomic<bool>& ui_room_held() {
  static std::atomic<bool> v{false};
  return v;
}

}  // namespace blt2::ui
