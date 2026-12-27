// app20/host/desktop/window_presence.h -- [v3-voice2] review V5R-P1 (ruling 75: "Hep açık" never sends while its mark
// cannot be seen; docs/V3_VOICE2.md 2.2 "Focus"): whether anyone can see the desktop window now, beyond SDL's input
// focus. The heartbeat gate (voice/ui_heartbeat.h) proves a frame with the "Mikrofon açık" mark was DRAWN; a window can
// keep the focus and keep drawing while nobody sees it:
//   * the OS lock screen (macOS Ctrl+Cmd+Q, waking a closed lid to the lock screen; Windows Win+L, and the UAC
//     prompt's secure desktop), fast user switching to another session;
//   * macOS: Show Desktop (the windows slide off the screen), another Space, a window of another app covering ours
//     entirely (NSWindow occlusionState; WindowServer counts opaque windows only, so a transparent overlay is no cover);
//   * Windows: another virtual desktop (DWM cloaking);
//   * every platform: a hidden or minimised window (SDL's flags).
// The desktop host reads it once per frame (main thread) and treats "not seen" as a focus loss of the open microphone:
// voice/open_mic.h open_mic_live(.., window_seen) and the heartbeat's mark flag (host_loop.cpp frame()).
//
// Not detected (docs/V3_VOICE2.md 5, V6-1): a window of another app that covers only PART of ours, e.g. an always-on-top
// window over the mark alone, and on Windows a window that covers ours entirely (Windows has no occlusion query; a
// z-order walk would take the transparent full-screen overlays of Discord, GeForce Experience or the Game Bar for a
// cover and stop the voice of every player who runs one).
//
// Cost: the flags and the occlusion state are property reads; the session / input-desktop query (an IPC on macOS, two
// kernel objects on Windows) runs at most every kSessionEveryS and its answer is kept in between.
#pragma once

#include <SDL.h>

namespace blt2::host {

struct WindowPresence {
  bool seen = true;
  // why not ("" while seen): "no_window", "hidden", "minimized", "occluded" (macOS: covered, off the screen, another
  // Space), "cloaked" (Windows: another virtual desktop), "locked" (the lock screen or a secure desktop),
  // "other_session" (macOS: fast user switching); "test" (HostOptions::window_seen_for_tests)
  const char* why = "";
};

class WindowPresenceProbe {
 public:
  static constexpr double kSessionEveryS = 0.1;
  // main thread (macOS: AppKit). now_s: a monotonic clock in seconds (the session query's cadence).
  WindowPresence probe(SDL_Window* w, double now_s);

 private:
  double session_at_ = -1e9;
  int session_ = 0;   // the last session query: 0 nothing in the way, 1 locked, 2 another session
};

namespace presence_detail {
// The platform parts (window_presence.cpp; macOS: window_presence_macos.mm). Exposed for host_tests' probe check.
// window_hidden_by_os: the OS says this shown, not minimised window is not on the screen (macOS: not visible per
// occlusionState; Windows: cloaked). Sets *why. False where the platform cannot tell.
bool window_hidden_by_os(SDL_Window* w, const char** why);
// The session / input desktop: 0 nothing in the way (or the platform cannot tell), 1 locked (macOS
// CGSSessionScreenIsLocked; Windows: the input desktop is not this process's, e.g. Winlogon), 2 another session on the
// console (macOS fast user switching).
int session_state();
// [MAC-60SLOW] test verb `window front`: the window above the others without activating the app or taking the focus
// (macOS orderFrontRegardless; a no-op elsewhere), so a timing run's presents are not skipped as occluded
void window_order_front(SDL_Window* w);
}  // namespace presence_detail

}  // namespace blt2::host
