// app20/host/switch/ldn/ldn_ui.cpp -- see ldn_ui.h.
#include "ldn_ui.h"

#include <algorithm>
#include <cstdio>

#include "ldn_discovery.h"   // ldn_host_of, kWifiHoldS

namespace blt2::switch_host::ldn {

namespace {

// the screens that put the selector back to its start position ("leaving the screen returns to Wi-Fi")
bool resets_selector(AppState s) {
  return s == AppState::Home || s == AppState::Party || s == AppState::Internet || s == AppState::Advanced ||
         s == AppState::Replays || s == AppState::Setup;
}

std::string program_note(int64_t lcid) {
  if (lcid == -1) {
    return "LCID -1 (not started from a 0x05... forwarder title: hbmenu over another game or the Album; only consoles "
           "started the same way see each other)";
  }
  char b[64];
  std::snprintf(b, sizeof b, "LCID 0x%016llX", static_cast<unsigned long long>(lcid));
  return b;
}

}  // namespace

LostWhy lost_why_of(Reason r) {
  switch (r) {
    case Reason::DestroyedByUser: return LostWhy::HostClosed;
    case Reason::DestroyedBySystem: return LostWhy::HostSlept;
    case Reason::SignalLost: return LostWhy::SignalLost;
    case Reason::DisconnectedBySystem: return LostWhy::ThisConsole;
    default: return LostWhy::Other;
  }
}

LdnUi::LdnUi(LdnMode& mode, UiConfig cfg) : mode_(mode), cfg_(std::move(cfg)) {
  wireless_ = cfg_.start_wireless;
  mode_.set_wireless(wireless_);
  mode_.link().log(std::string("ui: the LAN screen's selector Wi-Fi | Kablosuz (LDN-7), start position ") +
                   (wireless_ ? "Kablosuz (NRO token ldnlan)" : "Wi-Fi") + (mode_.mitm_suspected() ? "; ldn_mitm SUSPECTED" : ""));
}

void LdnUi::select(bool on, const char* why, bool keep_return_card) {
  if (on == wireless_) return;
  wireless_ = on;
  mode_.set_wireless(on);
  switched_at_ = now();
  // [3.5 LDN-KART] the card that says why a room ended stays when the selector goes back by itself (the screen was left);
  // only the player's own pick of the selector (or a new room action) takes it away
  if (!(keep_return_card && return_card_)) {
    card_.reset();
    card_kind_.reset();
    return_card_ = false;
  }
  identity_shown_ = false;
  // an idle server of the other kind: a Wi-Fi one would advertise on a radio that leaves the Wi-Fi, an LDN one keeps the
  // radio on LDN until its idle exit (L5-3)
  const bool stopped = cfg_.server_running && cfg_.server_running() && cfg_.stop_server;
  if (stopped) cfg_.stop_server();
  if (!on) mode_.link().release_now();
  mode_.link().log(std::string("ui: selector -> ") + (on ? "Kablosuz" : "Wi-Fi") + " (" + why + ")" +
                   (stopped ? "; the idle LAN server of the other kind was stopped" : ""));
  if (!on) return;
  if (mode_.mitm_suspected()) {
    raise(Card::Mitm, LostWhy::Other, "start-up probe: ldn_mitm SUSPECTED (app20.log, [blt2][switch][ldn] ldn_mitm:)");
  } else if (mode_.link().lcid() == -1) {
    identity_shown_ = true;
    raise(Card::Identity, LostWhy::Other, program_note(-1));
  }
}

void LdnUi::raise(Card c, LostWhy w, const std::string& detail) {
  card_ = make_card(c, w, detail);
  card_kind_ = c;
  return_card_ = c == Card::Lost;   // [3.5 LDN-KART] "why the room ended": it waits on the room list and Ana ekran until it is closed
  mode_.link().log(std::string("ui: card ") + card_name(c) + (c == Card::Lost ? std::string(" (") + lost_name(w) + ")" : "") +
                   ": " + detail);
}

void LdnUi::watch(const LinkStatus& st) {
  if (!primed_) {
    primed_ = true;
    seen_init_ = st.init_fail;
    seen_conn_ = st.connect_fail;
    seen_create_ = st.create_fail;
    seen_loss_ = st.joined_losses;
    return;
  }
  if (st.init_fail > seen_init_ && wireless_ && !identity_shown_) {
    identity_shown_ = true;
    raise(Card::Identity, LostWhy::Other, "ldn:u refused: " + rc_text(st.last_init_rc) + "; " + program_note(mode_.link().lcid()));
  }
  if (st.create_fail > seen_create_ && wireless_) {
    const std::string d = std::string("CreateNetwork: ") + fail_name(st.last_create_fail) + " " + rc_text(st.last_create_rc);
    if (st.last_create_fail == Fail::Identity) {
      if (!identity_shown_) raise(Card::Identity, LostWhy::Other, d + "; " + program_note(mode_.link().lcid()));
      identity_shown_ = true;
    } else {
      raise(st.last_create_fail == Fail::Controllers ? Card::Controllers : Card::CreateFailed, LostWhy::Other,
            d + npads_note(st));
    }
  }
  if (st.connect_fail > seen_conn_ && wireless_) {
    const std::string d = std::string("Connect: ") + fail_name(st.last_connect_fail) + " " + rc_text(st.last_connect_rc);
    if (st.last_connect_fail == Fail::Controllers) {   // [3.5 LDN-KART] 2203-0144
      raise(Card::Controllers, LostWhy::Other, d + npads_note(st));
    } else if (st.last_connect_fail == Fail::Full) {
      raise(Card::Full, LostWhy::Other, d);
    } else if (st.last_connect_fail == Fail::Identity) {
      if (!identity_shown_) raise(Card::Identity, LostWhy::Other, d + "; " + program_note(mode_.link().lcid()));
      identity_shown_ = true;
    } else {
      raise(Card::JoinFailed, LostWhy::Other, d);
    }
  }
  if (st.joined_losses > seen_loss_ && wireless_) {
    const std::string d = std::string("the network was lost: ") + reason_name(st.last_reason);
    if (st.last_reason == Reason::Rejected) {
      raise(Card::Full, LostWhy::Other, d);
    } else if (lost_dismissed_s_ >= 0 && now() - lost_dismissed_s_ < kDismissedQuietS) {
      // [3.5 LDN-KART] the player already closed the card of this ending (the lobby's answer raised it before the network
      // went): not a second one for the same room
      mode_.link().log("ui: card lost (" + std::string(lost_name(lost_why_of(st.last_reason))) + ") not shown again: " +
                       "the card of this ending was closed " + std::to_string(int(now() - lost_dismissed_s_)) + " s ago");
    } else {
      raise(Card::Lost, lost_why_of(st.last_reason), d);
    }
  }
  seen_init_ = st.init_fail;
  seen_conn_ = st.connect_fail;
  seen_create_ = st.create_fail;
  seen_loss_ = st.joined_losses;
}

void LdnUi::fill(UiFrameInput& in) {
  const double t = now();
  in.platform.can_wireless = true;
  const AppState s = in.state;
  if (resets_selector(s) && wireless_ != cfg_.start_wireless) select(cfg_.start_wireless, "the LAN screen was left", true);
  const LinkStatus st = mode_.link().status();
  if (s != prev_state_) {
    // joined or created after the card: it is out of date. [3.5 LDN-KART] The "why the room ended" card is the exception while
    // the link is down: the app can pass through the Room screen on its way back (a match that ended with the network), and
    // that must not wipe the card; a room with a live link (joined or hosting) does.
    const bool link_up = st.mode == Mode::Connected || st.mode == Mode::Hosting;
    if (s == AppState::Room && card_ && (!return_card_ || link_up)) {
      card_.reset();
      card_kind_.reset();
      return_card_ = false;
    }
    if (s == AppState::Room) lost_dismissed_s_ = -1;   // [3.5 LDN-KART] a new room: its ending is a new ending
    if (s == AppState::Lan && (prev_state_ == AppState::Room || is_session_state(prev_state_))) ended_room_at_ = now();
    prev_state_ = s;
  }
  watch(st);
  in.lan.wireless = wireless_;
  if (wireless_) {   // [3.7 P-CILA H-412] a local-play room has no internet (CreateNetwork drops the Wi-Fi): no internet cast switch or badge
    in.room.cast_can = in.room.cast_on = in.room.cast_live = in.room.cast_badge = false;
    in.room.cast_watchers = 0;
  }
  busy_ = in.lan.create_busy || in.lan.join_busy;
  if (wireless_) {
    const std::vector<Found> nets = mode_.link().networks();
    const bool hosting = mode_.link().hosting();
    std::vector<UiRoomRow> keep;
    keep.reserve(in.lan.rooms.size());
    for (UiRoomRow& r : in.lan.rooms) {
      uint32_t h = 0;
      if (ldn_host_of(r.server_addr, &h)) {
        r.wireless = true;
        r.link_level = -1;
        for (const Found& f : nets) {
          if (f.net.host_ip() == h) r.link_level = std::clamp(f.net.link_level, 0, 3);
        }
        keep.push_back(std::move(r));
      } else if (hosting && r.server_addr.rfind("127.0.0.1:", 0) == 0) {   // this console's own room
        r.wireless = true;
        r.link_level = -1;
        keep.push_back(std::move(r));
      }   // a Wi-Fi server or a room typed in Gelişmiş: not reachable while the radio is on LDN
    }
    in.lan.rooms = std::move(keep);
  } else if (s == AppState::Lan && (st.active || st.wifi_wait) && switched_at_ >= 0 && t - switched_at_ < kWifiHoldS &&
             in.lan.create_blocked_reason.empty()) {
    in.lan.create_blocked_reason = UiText("Wi-Fi'a dönülüyor…", "Returning to Wi-Fi…");
  }
  if (s == AppState::Lan && switched_at_ >= 0) {   // the 10 s empty state counts from the last switch
    in.lan.seconds_in_screen = std::min(in.lan.seconds_in_screen, std::max(0.001, t - switched_at_));
  }
  // [3.5 LDN-KART] the app's own "room closed" answer in a local-play room means the host console left (it closes its room,
  // ruling 148): the same card as the network's DestroyedByUser, at once and not "which one comes first" (L7T-2)
  if (wireless_ && !card_ && s == AppState::Lan && in.problem && in.problem->code == ProblemCode::RoomClosed &&
      ended_room_at_ >= 0 && t - ended_room_at_ < 3.0) {   // a room this console was in, not a join that found nothing
    raise(Card::Lost, LostWhy::HostClosed, "the lobby answered: room closed (" + in.problem->detail + ")");
  }
  if (card_ && (s == AppState::Lan || (return_card_ && s == AppState::Home && !in.problem))) in.problem = *card_;
}

std::string LdnUi::npads_note(const LinkStatus& st) {
  return st.last_fail_npads >= 0 ? "; controllers " + std::to_string(st.last_fail_npads) : std::string();
}

bool LdnUi::on_action(const UiAction& a, AppState state) {
  using K = UiActionKind;
  if (a.kind == K::Navigate && a.value == static_cast<int>(AppState::Lan) && (a.index == 0 || a.index == 1)) {
    if (state == AppState::Lan && !busy_) select(a.index == 1, "picked on the LAN screen");
    else mode_.link().log("ui: selector press ignored (not on the LAN screen, or a room is being created or joined)");
    return true;
  }
  if (a.kind == K::SetRoomCast && wireless_) {   // [3.7 P-CILA H-412] see fill(): taken here, the app never sees it
    mode_.link().log("ui: the internet cast switch is not offered in a local-play room (no internet there)");
    return true;
  }
  if (a.kind == K::ProblemDismiss || a.kind == K::JoinRoom || a.kind == K::HostLanRoom) {
    if (card_ && return_card_ && a.kind == K::ProblemDismiss) lost_dismissed_s_ = now();
    card_.reset();
    card_kind_.reset();
    return_card_ = false;
  }
  return false;
}

}  // namespace blt2::switch_host::ldn
