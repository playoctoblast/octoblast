// app20/host/switch/auto_sleep_owner.cpp -- [v3.1 SWSLEEP] the one owner of the Switch applet's auto-sleep
// (auto_sleep_owner.h, docs/v31/w1_SWSLEEP.md).
#if defined(__SWITCH__)
#include <switch.h>
#endif

#include "auto_sleep_owner.h"

#include <cstdio>
#include <utility>

namespace blt2::switch_host::auto_sleep {

namespace {

constexpr const char* kTag = "[blt2][switch][sleep] ";

unsigned bit_of(Holder h) { return 1u << static_cast<unsigned>(h); }

}  // namespace

const char* holder_name(Holder h) {
  switch (h) {
    case Holder::Room: return "room";
    case Holder::Ldn: return "ldn";
  }
  return "?";
}

std::string holders_text(unsigned holders) {
  std::string s;
  for (int i = 0; i < kHolderCount; ++i) {
    if ((holders & (1u << i)) == 0) continue;
    if (!s.empty()) s += '+';
    s += holder_name(static_cast<Holder>(i));
  }
  return s.empty() ? "none" : s;
}

std::string rc_text(uint32_t rc) {
  if (rc == 0) return "ok";
  char b[16];
  std::snprintf(b, sizeof b, "%04u-%04u", 2000u + (rc & 0x1FFu), (rc >> 9) & 0x1FFFu);
  return b;
}

Owner::Owner(Ops ops) : ops_(std::move(ops)) {}

Owner::~Owner() { release_all("process exit"); }

void Owner::hold(Holder h, bool on, const std::string& why) {
  const unsigned bit = bit_of(h);
  std::lock_guard<std::mutex> g(mu_);
  if (((holders_ & bit) != 0) == on) return;   // no change for this holder
  if (!on) {
    holders_ &= ~bit;
    if (holders_ == 0) {
      restore_locked(holder_name(h), why);
    } else if (ops_.log) {
      ops_.log(std::string(kTag) + "auto-sleep stays off: " + holder_name(h) + " let go (" + why + "); still held by " +
               holders_text(holders_));
    }
    return;
  }
  if (holders_ != 0) {   // already off: the value before stays the one the first holder read
    holders_ |= bit;
    if (ops_.log) {
      ops_.log(std::string(kTag) + "auto-sleep stays off: " + holder_name(h) + " holds it too (" + why + "); holders " +
               holders_text(holders_));
    }
    return;
  }
  bool d = false;
  before_known_ = ops_.query && ops_.query(&d);
  before_ = before_known_ && d;
  holders_ = bit;
  last_rc_ = 0;
  if (ops_.set) {
    last_rc_ = ops_.set(true);
    ++sets_;
  }
  if (ops_.log) {
    const char* before = !before_known_ ? "unknown (the read failed; restored as auto-sleep on)"
                         : before_ ? "auto-sleep already disabled" : "auto-sleep on";
    ops_.log(std::string(kTag) + "auto-sleep OFF: " + holder_name(h) + " holds it (" + why + "); the value before: " +
             before + "; appletSetAutoSleepDisabled(1): " + rc_text(last_rc_));
  }
}

void Owner::release_all(const std::string& why) {
  std::lock_guard<std::mutex> g(mu_);
  if (holders_ == 0) return;
  const std::string who = holders_text(holders_);
  holders_ = 0;
  restore_locked(who, why);
}

void Owner::restore_locked(const std::string& who, const std::string& why) {
  const bool want = before_;   // an unread value before counts as "on" (the system's normal)
  last_rc_ = 0;
  if (ops_.set) {
    last_rc_ = ops_.set(want);
    ++sets_;
  }
  if (ops_.log) {
    ops_.log(std::string(kTag) + "auto-sleep RESTORED to the value before (" +
             (want ? "auto-sleep disabled, as it was" : "auto-sleep on") + "): " + who + " let go (" + why +
             "); appletSetAutoSleepDisabled(" + (want ? "1" : "0") + "): " + rc_text(last_rc_));
  }
  before_known_ = false;   // the next first holder reads it again
  before_ = false;
}

Status Owner::status() const {
  std::lock_guard<std::mutex> g(mu_);
  Status s;
  s.off = holders_ != 0;
  s.holders = holders_;
  s.before_known = before_known_;
  s.before_disabled = before_;
  s.sets = sets_;
  s.last_rc = last_rc_;
  return s;
}

bool Owner::held(Holder h) const {
  std::lock_guard<std::mutex> g(mu_);
  return (holders_ & bit_of(h)) != 0;
}

// [3.5 SEY-10] a spectator's notice card is up (waiting for the next game, connecting, "Oyun bitti."): the cards of the spectator
// flow are the app's blue notice cards with the "Vazgeç / İzlemeyi bırak" button (recheck_emit 4 = SpectateStop; app_state.cpp
// spect cards). The wait for the next game can last minutes and nobody touches the pad: the console must not sleep in it.
bool watch_card_up(const UiFrameInput& in) { return in.problem.has_value() && in.problem->notice && in.problem->recheck_emit == 4; }

bool room_wants_awake(const UiFrameInput& in) {
  if (in.room.present) return true;   // the lobby snapshot: the lobby, its match, the Tab menu's boards, a LAN re-home
  if (watch_card_up(in)) return true;   // [3.5 SEY-10] a spectator waits for / connects to a game
  return is_session_state(in.state) && in.match.kind == MatchKind::Room;
}

std::string room_reason(const UiFrameInput& in, bool wireless) {
  const std::string screen = std::string(" (screen ") + to_string(in.state) + ")";
  if (!room_wants_awake(in)) return "left the room" + screen;
  std::string s = "in ";
  if (!in.room.present && watch_card_up(in) && !(is_session_state(in.state) && in.match.kind == MatchKind::Room)) {
    s += "a spectator's wait for a game";   // [3.5 SEY-10]
  } else if (!in.room.present) {
    s += "a room match";
  } else {
    s += in.room.mode == RoomMode::Internet ? "an internet room"
         : wireless                         ? "a local play (Kablosuz) room"
                                            : "a Wi-Fi LAN room";
    s += in.room.i_am_host ? " as host" : " as member";
    if (in.room.rehome.active) s += ", moving to another server";
  }
  return s + screen;
}

#if defined(__SWITCH__)
Owner& console() {
  static Owner owner([] {
    Ops o;
    o.query = [](bool* d) { return R_SUCCEEDED(appletIsAutoSleepDisabled(d)); };
    o.set = [](bool d) -> uint32_t { return static_cast<uint32_t>(appletSetAutoSleepDisabled(d)); };
    o.log = [](const std::string& l) {
      std::fprintf(stderr, "%s\n", l.c_str());
      std::fflush(stderr);
    };
    return o;
  }());
  return owner;
}
#endif

}  // namespace blt2::switch_host::auto_sleep
