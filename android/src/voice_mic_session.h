// android/src/voice_mic_session.h -- AND-10: the Android microphone session (docs/v35/AND-10.md). PURE C++: no JNI, no AAudio, no SDL.
//
// The shared voice host (app20/host/desktop/voice_host.cpp, unchanged) opens "the capture device" through SDL when the voice
// engine wants the microphone and closes it when it does not. On Android that open goes through android_voice.cpp (a link-time
// interposer of SDL_OpenAudioDevice for capture), which hands the decisions to the MicSession below:
//   * RECORD_AUDIO: a capture open without the permission asks for it the first time (system dialog) and shows the card
//     afterwards (can ask again / only the app's settings), never at app start;
//   * background / screen lock / a call: the device is released at the background and opened again on return (AND-11 rules);
//   * a stream that dies (unplugged headset, a call took the microphone) is reopened a few times, then left until the next open;
//   * a route change (wired / Bluetooth / speaker) reopens the device so it follows the new input.
// The device (AAudio) and the platform (Java: permission, settings, log) sit behind two small interfaces, so android/tests/
// mic_session_test.cpp runs every rule here on the Mac with fakes (the PS4-11 pattern: a fake device under an unchanged host).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace octo_voice {

enum class OpenStatus { Ok, Permission, Busy, NoDevice, Failed };
enum class PortError { Disconnected, Permission, Other };
enum class Route { Unknown = 0, Speaker = 1, Wired = 2, Bluetooth = 3, Earpiece = 4, Usb = 5 };
enum class AskState { Granted, NotAsked, DeniedCanAsk, DeniedForever };
enum class Card { None = 0, Denied = 1, DeniedForever = 2 };   // what the UI shows (ui/voice_perm.h)
enum class Wish { None = 0, AskAgain = 1, OpenSettings = 2, Dismiss = 3, AskIfNeeded = 4 };   // what the UI asks (ui/voice_perm.h)

struct MicParams {
  int rate = 48000;
  int channels = 1;
  int preset = 0;   // 0 generic, 1 voice communication (the phone's own echo canceller), 2 voice recognition, 3 unprocessed
};

using FrameFn = void (*)(void* user, const int16_t* pcm, size_t samples);

// The capture device. open() may block (AAudio: tens of ms); frames come from the device's own thread through the FrameFn.
class MicPort {
 public:
  virtual ~MicPort() = default;
  virtual OpenStatus open(const MicParams& p, FrameFn fn, void* user) = 0;
  virtual void close() = 0;
};

// What only the Java side knows. None of the calls may wait for the UI thread (a MicSession call can come from it).
class MicPlatform {
 public:
  virtual ~MicPlatform() = default;
  virtual AskState ask_state() = 0;           // Granted / NotAsked / DeniedCanAsk / DeniedForever (the system's view, now)
  virtual void request_permission() = 0;      // asynchronous: the answer comes back through MicSession::on_permission_result
  virtual void open_settings() = 0;           // the app's system settings page
  virtual void set_card(Card c) = 0;          // the UI card (0 = none)
  virtual void log(const std::string& line) = 0;
};

enum class State { Closed, Running, Suspended, Retrying, NeedPermission, Failed };
const char* to_string(State s);
const char* to_string(Route r);

struct Stats {
  uint32_t opens = 0, closes = 0, retries = 0, permission_asks = 0, background_releases = 0, route_reopens = 0;
};

class MicSession {
 public:
  MicSession(MicPort& port, MicPlatform& plat) : port_(port), plat_(plat) {}

  // ---- from the host's device worker (the SDL open / close of the capture device)
  OpenStatus request_open(const MicParams& p, FrameFn fn, void* user, int64_t now_ms);
  void request_close(int64_t now_ms);
  // ---- from the Java side (activity thread)
  void set_background(bool bg, int64_t now_ms);
  void on_route(Route r, int64_t now_ms);
  void on_permission_result(bool granted, int64_t now_ms);
  void on_wish(Wish w, int64_t now_ms);
  // ---- from the device's thread (an error callback): only sets a flag, tick() does the work
  void on_port_error(PortError e);
  // ---- from a ~250 ms ticker
  void tick(int64_t now_ms);

  State state() const;
  Route route() const;
  Stats stats() const;
  bool wanted() const;

 private:
  OpenStatus open_locked(int64_t now_ms, bool first);
  void release_locked(const char* why);
  void no_permission_locked(bool from_open);
  void log_locked(const std::string& s) { plat_.log(s); }

  MicPort& port_;
  MicPlatform& plat_;
  mutable std::mutex mu_;
  State st_ = State::Closed;
  bool wanted_ = false, bg_ = false, port_open_ = false;
  MicParams params_;
  FrameFn fn_ = nullptr;
  void* user_ = nullptr;
  Route route_ = Route::Unknown, open_route_ = Route::Unknown;
  int retries_ = 0;
  int64_t retry_at_ = 0;
  std::atomic<int> pending_error_{-1};   // PortError, -1 none: set by the device's thread WITHOUT the lock (the stream's close, which holds
                                         // the lock, may wait for that thread: a lock there would deadlock), handled by tick()
  Stats stats_;
};

}  // namespace octo_voice
