// app20/host/switch/ldn/ldn_ui.h -- [v3.1 LDN-7] the Switch's side of LAN'da Oyna's "Wi-Fi | Kablosuz (yalnız Switch)"
// selector (Phase B step 3 of project LDN: bomberman-lt2/docs/release/V31_LDN_PLAN.md; PLAN 8.1 rulings 90, 131, 132, 138;
// docs/v31/w1_LDN7.md).
//
// The UI draws the selector when UiPlatform::can_wireless is set and emits Navigate(Lan, index 0 = Wi-Fi, 1 = Kablosuz);
// this object takes that action before the app (the app never sees it), keeps the selector's position and fills, per
// frame after the app's snapshot:
//   * platform.can_wireless, lan.wireless;
//   * in Kablosuz: the rooms of the LDN scans only (UiRoomRow::wireless, link_level from the scan; this console's own room
//     without bars), no Wi-Fi or typed-in rooms (they cannot be reached while the radio is on LDN);
//   * after Wi-Fi was picked: Oda Kur waits ("Wi-Fi'a dönülüyor…") until ldn:u is closed and the internet is back
//     (at most kWifiHoldS), as the selectable discovery's prober does;
//   * the error cards (ldn_cards.h) on the LAN screen, over the app's own card for the same failure: identity / permission
//     (ldn:u refused, the LCID is not the forwarder's), a joined network lost with its reason (L5-1: the room has ended at
//     once through the lobby wrapper), the network full, a failed join or creation, ldn_mitm (L5-4).
// Leaving the screen for Ana menü, Parti, İnternet, Gelişmiş, Tekrarlar or Kurulum puts the selector back to its start
// position (Wi-Fi; Kablosuz with the NRO token "ldnlan"); the link closes ldn:u by itself (LDN-5) or at once when Wi-Fi
// is picked (Link::release_now). A change of the selector stops an idle in-process LAN server of the other kind (an LDN
// one keeps the radio on LDN for its 15 s idle exit otherwise, L5-3). The selector does nothing while a room is being
// created or joined.
// Main thread only (the frame loop). Portable: the desk tests drive it with the fake ldn:u (tests/test_ldn.cpp).
#pragma once

#include <functional>
#include <optional>
#include <string>

#include "ldn_cards.h"
#include "ldn_mode.h"
#include "ui/ui_input.h"

namespace blt2::switch_host::ldn {

struct UiConfig {
  bool start_wireless = false;              // the selector's start position (NRO token "ldnlan": Kablosuz first)
  std::function<double()> now_s;            // monotonic seconds
  std::function<bool()> server_running;     // the app's relay child (the in-process LAN server) runs
  std::function<void()> stop_server;        // ... stop it
};

// a disconnect reason -> the lost card's sentence (Rejected is the full card, not this)
LostWhy lost_why_of(Reason r);

// [3.5 LDN-KART] a Lost card the player closed is not raised again for the same ending within this long
constexpr double kDismissedQuietS = 20.0;

class LdnUi {
 public:
  LdnUi(LdnMode& mode, UiConfig cfg);
  void fill(UiFrameInput& in);
  bool on_action(const UiAction& a, AppState state);
  bool wireless() const { return wireless_; }
  const std::optional<UiProblem>& card() const { return card_; }
  std::optional<Card> card_kind() const { return card_kind_; }

 private:
  void select(bool on, const char* why, bool keep_return_card = false);
  static std::string npads_note(const LinkStatus& st);
  void raise(Card c, LostWhy w, const std::string& detail);
  void watch(const LinkStatus& st);
  double now() const { return cfg_.now_s ? cfg_.now_s() : 0.0; }

  LdnMode& mode_;
  UiConfig cfg_;
  bool wireless_ = false;
  double switched_at_ = -1;
  bool busy_ = false;
  bool identity_shown_ = false;   // the identity card once per pick of Kablosuz (Initialize is retried every 2 s)
  AppState prev_state_ = AppState::Home;
  std::optional<UiProblem> card_;
  std::optional<Card> card_kind_;
  bool return_card_ = false;      // [3.5 LDN-KART] the card shown is a Lost one: it waits on the room list and Ana ekran
  double ended_room_at_ = -1;     // [3.5 LDN-KART] when the screen came back from a room or a match to the room list
  double lost_dismissed_s_ = -1;  // [3.5 LDN-KART] when the player closed such a card
  bool primed_ = false;
  uint64_t seen_init_ = 0, seen_conn_ = 0, seen_create_ = 0, seen_loss_ = 0;
};

}  // namespace blt2::switch_host::ldn
