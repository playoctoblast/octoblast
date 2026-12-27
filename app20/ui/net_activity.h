// app20/ui/net_activity.h -- [AND-8] what the app is doing on the network, for a mobile host's radio locks, and the mobile host's
// Wi-Fi state for the LAN screen. Header only; nothing here is a room or simulation identity input (app20/ui is outside both).
//
// ui::draw sets ui_net_activity() every frame from the screen it draws:
//   Search  the LAN list is open (LAN discovery runs: broadcast probes, unicast answers);
//   Room    a network room: the Room screen, or Booting / Match / the Tab menu of a room's match (MatchKind::Room);
//   None    everything else (menus, Party, replays, a single player game).
// The Android host (android/src/android_net.cpp, OctoblastActivity) reads it twice a second and holds a Wi-Fi low-latency lock
// while Room and a MulticastLock while Search. Every other host ignores it.
//
// ui_lan_link() is the other direction: the mobile host says whether a local network link (Wi-Fi or Ethernet) is up. -1 = unknown
// (every desktop host, and Android before its first network callback): the screens show nothing extra. 0 = none: the mobile LAN
// screen says so at once instead of searching in silence.
#pragma once

#include <atomic>

namespace blt2::ui {

enum class NetActivity : int { None = 0, Search = 1, Room = 2 };

inline std::atomic<int>& ui_net_activity() {
  static std::atomic<int> v{0};
  return v;
}

inline std::atomic<int>& ui_lan_link() {
  static std::atomic<int> v{-1};
  return v;
}

}  // namespace blt2::ui
