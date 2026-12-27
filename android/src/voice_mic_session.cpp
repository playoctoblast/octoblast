// android/src/voice_mic_session.cpp -- AND-10, see voice_mic_session.h. Pure C++, tested on the Mac with fakes.
#include "voice_mic_session.h"

#include <cstdio>

namespace octo_voice {

namespace {
constexpr int kMaxRetries = 3;
const int64_t kRetryDelayMs[kMaxRetries] = {300, 1000, 3000};
}  // namespace

const char* to_string(State s) {
  switch (s) {
    case State::Closed: return "closed";
    case State::Running: return "running";
    case State::Suspended: return "suspended (background)";
    case State::Retrying: return "retrying";
    case State::NeedPermission: return "needs permission";
    case State::Failed: return "failed";
  }
  return "?";
}

const char* to_string(Route r) {
  switch (r) {
    case Route::Unknown: return "unknown";
    case Route::Speaker: return "speaker";
    case Route::Wired: return "wired headset";
    case Route::Bluetooth: return "bluetooth";
    case Route::Earpiece: return "earpiece";
    case Route::Usb: return "usb";
  }
  return "?";
}

State MicSession::state() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_;
}
Route MicSession::route() const {
  std::lock_guard<std::mutex> g(mu_);
  return route_;
}
Stats MicSession::stats() const {
  std::lock_guard<std::mutex> g(mu_);
  return stats_;
}
bool MicSession::wanted() const {
  std::lock_guard<std::mutex> g(mu_);
  return wanted_;
}

void MicSession::release_locked(const char* why) {
  if (port_open_) {
    port_.close();
    port_open_ = false;
    stats_.closes++;
    log_locked(std::string("microphone released (") + why + ")");
  }
  pending_error_.store(-1);
}

void MicSession::no_permission_locked(bool from_open) {
  st_ = State::NeedPermission;
  switch (plat_.ask_state()) {
    case AskState::NotAsked:
      if (from_open) {
        stats_.permission_asks++;
        log_locked("RECORD_AUDIO not asked yet: asking now (first use)");
        plat_.request_permission();
      }
      break;
    case AskState::DeniedCanAsk:
      log_locked("RECORD_AUDIO denied (can be asked again): card");
      plat_.set_card(Card::Denied);
      break;
    case AskState::DeniedForever:
      log_locked("RECORD_AUDIO denied for good: card with the settings button");
      plat_.set_card(Card::DeniedForever);
      break;
    case AskState::Granted: break;   // answered between the check and here: the next open succeeds
  }
}

OpenStatus MicSession::open_locked(int64_t now_ms, bool first) {
  (void)now_ms;
  const OpenStatus s = port_.open(params_, fn_, user_);
  if (s == OpenStatus::Ok) {
    port_open_ = true;
    st_ = State::Running;
    open_route_ = route_;
    retries_ = 0;
    stats_.opens++;
    log_locked(std::string("microphone open (route ") + to_string(route_) + ", preset " + std::to_string(params_.preset) + ")");
    return s;
  }
  if (s == OpenStatus::Permission) {
    no_permission_locked(first);
    return s;
  }
  if (first) {
    st_ = State::Failed;
    log_locked(std::string("microphone open failed (") + (s == OpenStatus::Busy ? "busy" : s == OpenStatus::NoDevice ? "no device" : "error") + ")");
  }
  return s;
}

OpenStatus MicSession::request_open(const MicParams& p, FrameFn fn, void* user, int64_t now_ms) {
  std::lock_guard<std::mutex> g(mu_);
  params_ = p;
  fn_ = fn;
  user_ = user;
  if (port_open_) release_locked("reopen");
  retries_ = 0;
  if (plat_.ask_state() != AskState::Granted) {
    wanted_ = false;
    no_permission_locked(true);
    return OpenStatus::Permission;
  }
  plat_.set_card(Card::None);
  if (bg_) {   // the host asked while hidden: it believes the device is open; nothing is held until the app is seen again
    wanted_ = true;
    st_ = State::Suspended;
    log_locked("microphone wanted while in the background: held back");
    return OpenStatus::Ok;
  }
  const OpenStatus s = open_locked(now_ms, true);
  wanted_ = s == OpenStatus::Ok;
  return s;
}

void MicSession::request_close(int64_t) {
  std::lock_guard<std::mutex> g(mu_);
  wanted_ = false;
  release_locked("closed by the voice host");
  st_ = State::Closed;
}

void MicSession::set_background(bool bg, int64_t now_ms) {
  std::lock_guard<std::mutex> g(mu_);
  if (bg == bg_) return;
  bg_ = bg;
  if (bg) {
    if (wanted_ && (st_ == State::Running || st_ == State::Retrying)) {
      release_locked("app in the background");
      stats_.background_releases++;
      st_ = State::Suspended;
    }
    return;
  }
  // back on screen
  if (plat_.ask_state() == AskState::Granted) plat_.set_card(Card::None);
  if (wanted_ && st_ == State::Suspended) {
    log_locked("app on screen again: microphone wanted, opening");
    if (plat_.ask_state() != AskState::Granted) {
      no_permission_locked(false);
      return;
    }
    retries_ = 0;
    if (open_locked(now_ms, false) != OpenStatus::Ok && st_ != State::NeedPermission) {
      st_ = State::Retrying;
      retry_at_ = now_ms + kRetryDelayMs[0];
    }
  } else if (wanted_ && st_ == State::NeedPermission && plat_.ask_state() == AskState::Granted) {
    if (open_locked(now_ms, false) != OpenStatus::Ok && st_ != State::NeedPermission) {
      st_ = State::Retrying;
      retry_at_ = now_ms + kRetryDelayMs[0];
    }
  }
}

void MicSession::on_route(Route r, int64_t now_ms) {
  std::lock_guard<std::mutex> g(mu_);
  const Route old = route_;
  route_ = r;
  if (old == r) return;
  log_locked(std::string("audio route: ") + to_string(old) + " -> " + to_string(r));
  if (wanted_ && st_ == State::Running && open_route_ != r && !bg_) {
    release_locked("route changed");
    stats_.route_reopens++;
    if (open_locked(now_ms, false) != OpenStatus::Ok && st_ != State::NeedPermission) {
      st_ = State::Retrying;
      retry_at_ = now_ms + kRetryDelayMs[0];
    }
  }
}

void MicSession::on_permission_result(bool granted, int64_t now_ms) {
  std::lock_guard<std::mutex> g(mu_);
  if (granted) {
    plat_.set_card(Card::None);
    log_locked("RECORD_AUDIO granted");
    if (wanted_ && st_ == State::NeedPermission && !bg_) {   // revoked while it ran: the host still holds the device
      if (open_locked(now_ms, false) != OpenStatus::Ok && st_ != State::NeedPermission) {
        st_ = State::Retrying;
        retry_at_ = now_ms + kRetryDelayMs[0];
      }
    } else if (st_ == State::NeedPermission) {
      st_ = State::Closed;   // the first open failed: the player presses talk again
    }
    return;
  }
  st_ = wanted_ ? State::NeedPermission : st_;
  const AskState a = plat_.ask_state();
  log_locked(a == AskState::DeniedForever ? "RECORD_AUDIO denied for good" : "RECORD_AUDIO denied");
  plat_.set_card(a == AskState::DeniedForever ? Card::DeniedForever : Card::Denied);
}

void MicSession::on_wish(Wish w, int64_t) {
  std::lock_guard<std::mutex> g(mu_);
  switch (w) {
    case Wish::None: break;
    case Wish::AskAgain:
      stats_.permission_asks++;
      plat_.request_permission();
      break;
    case Wish::OpenSettings: plat_.open_settings(); break;
    case Wish::Dismiss: plat_.set_card(Card::None); break;
    case Wish::AskIfNeeded:   // voice switched on (Ayarlar / the board): the first time the permission is asked
      if (plat_.ask_state() == AskState::NotAsked) {
        stats_.permission_asks++;
        log_locked("voice switched on: asking RECORD_AUDIO (first time)");
        plat_.request_permission();
      }
      break;
  }
}

void MicSession::on_port_error(PortError e) { pending_error_.store(int(e)); }

void MicSession::tick(int64_t now_ms) {
  std::lock_guard<std::mutex> g(mu_);
  const int pe = pending_error_.exchange(-1);
  if (pe >= 0 && wanted_ && st_ == State::Running) {
    const PortError e = PortError(pe);
    release_locked(e == PortError::Disconnected ? "device disconnected" : e == PortError::Permission ? "permission lost" : "device error");
    if (e == PortError::Permission) {
      no_permission_locked(false);
    } else {
      st_ = State::Retrying;
      retries_ = 0;
      retry_at_ = now_ms + kRetryDelayMs[0];
    }
  }
  if (st_ == State::Retrying && wanted_ && now_ms >= retry_at_) {
    if (bg_) {
      st_ = State::Suspended;
      return;
    }
    stats_.retries++;
    if (plat_.ask_state() != AskState::Granted) {
      no_permission_locked(false);
      return;
    }
    if (open_locked(now_ms, false) != OpenStatus::Ok && st_ != State::NeedPermission) {
      if (++retries_ >= kMaxRetries) {
        st_ = State::Failed;
        log_locked("microphone could not be reopened: giving up until the next open");
      } else {
        retry_at_ = now_ms + kRetryDelayMs[retries_];
      }
    }
  }
}

}  // namespace octo_voice
