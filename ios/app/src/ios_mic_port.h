// ios/app/src/ios_mic_port.h -- Q-IOS3: what the iOS microphone adds to the phones' shared rules (android/src/voice_mic_session.*,
// compiled as they are). PURE C++, host-tested with fakes (ios/tests/ios_mic_port_test.cpp): no UIKit, no AVFoundation, no SDL.
//
//   IosMicPort    the MicPort of iOS. The audio session's category is playback until the microphone opens, playAndRecord exactly while it
//                 is open, playback again when it closes. A failed step undoes the ones before it.
//   MicHold       one "the microphone may not run now" out of two causes: the app is hidden; the system interrupted the audio session (a
//                 phone call, Siri, an alarm). iOS does not promise the end of an interruption: the app being active again ends it too.
//   OutputWatch   the one real output's callback stands still although it should run (a category change, a call or the media server took it):
//                 the shared output opens it again, at most three times in a row.
//   ReopenLimit   [Q-IOS5] a microphone that is lost again and again: opening it changes the session's category, which can stop the output,
//                 whose reopening restarts the microphone. After three losses without ten quiet seconds between them it stays closed.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "android/src/voice_mic_session.h"

namespace octo_ios {

// the system calls behind the port (ios_voice.mm; a fake in the test). Only the thread that opens or closes calls them.
class MicSystem {
 public:
  virtual ~MicSystem() = default;
  virtual bool category(bool with_mic) = 0;   // playAndRecord (true) or playback (false)
  virtual bool activate() = 0;
  virtual octo_voice::OpenStatus unit_open(const octo_voice::MicParams& p, octo_voice::FrameFn fn, void* user) = 0;
  virtual void unit_close() = 0;
};

class IosMicPort : public octo_voice::MicPort {
 public:
  explicit IosMicPort(MicSystem& sys) : sys_(sys) {}

  octo_voice::OpenStatus open(const octo_voice::MicParams& p, octo_voice::FrameFn fn, void* user) override {
    using octo_voice::OpenStatus;
    std::lock_guard<std::mutex> g(mu_);
    if (open_) close_locked();
    OpenStatus s = OpenStatus::Failed;
    if (sys_.category(true)) s = sys_.activate() ? sys_.unit_open(p, fn, user) : OpenStatus::Busy;   // a call holds the session: busy
    if (s != OpenStatus::Ok) {
      sys_.category(false);
      return s;
    }
    open_ = true;
    return s;
  }
  void close() override {
    std::lock_guard<std::mutex> g(mu_);
    if (open_) close_locked();
  }
  bool is_open() const {
    std::lock_guard<std::mutex> g(mu_);
    return open_;
  }

 private:
  void close_locked() {
    open_ = false;
    sys_.unit_close();
    sys_.category(false);
  }
  MicSystem& sys_;
  mutable std::mutex mu_;
  bool open_ = false;
};

class MicHold {
 public:
  // each returns true when held() changed
  bool hidden(bool on) { return set(on, interrupted_); }
  bool interrupted(bool on) { return set(hidden_, on); }
  bool active() { return set(false, false); }
  bool held() const { return hidden_ || interrupted_; }
  bool is_interrupted() const { return interrupted_; }

 private:
  bool set(bool h, bool i) {
    const bool was = held();
    hidden_ = h;
    interrupted_ = i;
    return held() != was;
  }
  bool hidden_ = false, interrupted_ = false;
};

// AVAudioSessionPort (its string) -> the shared route kinds
inline octo_voice::Route route_of_port(const std::string& port) {
  using octo_voice::Route;
  if (port == "Speaker") return Route::Speaker;
  if (port == "Receiver") return Route::Earpiece;
  if (port == "Headphones" || port == "LineOut") return Route::Wired;
  if (port.rfind("Bluetooth", 0) == 0) return Route::Bluetooth;   // BluetoothA2DPOutput, BluetoothHFP, BluetoothLE
  if (port == "USBAudio") return Route::Usb;
  return Route::Unknown;
}

class OutputWatch {
 public:
  static constexpr int64_t kStillMs = 1500;
  static constexpr int kMaxTries = 3;   // [Q-IOS5] then nothing until a callback comes or the device is stopped and started
  void callback() { ++calls_; }   // the audio thread is the only writer; the reader below runs on the shared output's helper
  // true once: the output should run and its callback has not come for kStillMs (then the count starts again)
  bool still(bool should_run, int64_t now_ms) {
    if (!should_run || calls_ != seen_) tries_ = 0;
    if (!should_run || calls_ != seen_ || since_ < 0) {
      seen_ = calls_;
      since_ = should_run ? now_ms : -1;
      return false;
    }
    if (now_ms - since_ < kStillMs) return false;
    since_ = now_ms;
    return tries_ < kMaxTries && ++tries_ > 0;
  }

 private:
  std::atomic<uint32_t> calls_{0};
  uint32_t seen_ = 0;
  int64_t since_ = -1;
  int tries_ = 0;
};

class ReopenLimit {   // any thread
 public:
  static constexpr int kMax = 3;
  static constexpr int64_t kQuietMs = 10000;
  void opened() {   // the player's own open: three new tries
    std::lock_guard<std::mutex> g(mu_);
    n_ = 0;
  }
  bool again(int64_t now_ms) {   // lost now: open it again? false = it stays closed
    std::lock_guard<std::mutex> g(mu_);
    if (n_ > 0 && now_ms - last_ >= kQuietMs) n_ = 0;
    last_ = now_ms;
    return ++n_ <= kMax;
  }

 private:
  std::mutex mu_;
  int n_ = 0;
  int64_t last_ = 0;
};

}  // namespace octo_ios
