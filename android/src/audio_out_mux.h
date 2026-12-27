// android/src/audio_out_mux.h -- AND-SES-1: ONE owner of the phone's audio output; every playback "device" of the app is a
// client mixed into it (docs/v35/AND-SES-1.md). PURE C++: no SDL, no JNI (host-tested by android/tests/audio_out_mux_test.cpp).
//
// Why. SDL's Android audio back ends (OpenSL ES, AAudio) declare OnlyHasDefaultOutputDevice, so the SDL core refuses a second
// playback device ("Audio device already open"). The app has three playback openers that the desktop runs side by side:
//   * the session's game audio (app20/session/sdl_io.cpp sdl_audio_open: 32,728 Hz, 1024 frames, session or helper thread),
//   * the menu sounds' device (app20/sfx/menu_sfx_sdl.h, main thread; AND-FIX1 closes it around a session),
//   * the voice room output (app20/host/desktop/voice_host.cpp open_out, the voice host's device worker thread, retried every
//     100 ms while a voice link exists).
// Whoever opened first held the phone's only slot. AND-TUR-2B T2B-1: in a room with voice on the voice worker took the slot
// in the gap between AND-FIX1's menu-device release and the session's open, so the game had no sound for the whole game and
// the menu sounds never came back afterwards.
//
// What this does. The first playback open creates the ONE real output (48 kHz stereo int16) and keeps it for the life of the
// app (paused while no client plays, so an idle app holds no audio hardware running). Every playback open is a client: it
// gets a virtual device id, its own format (rate, buffer size) and SDL's device semantics (opened paused, pause / resume,
// lock / unlock against its callback, close waits for a running callback). The real device's callback pulls each running
// client through a rate converter and ADDS them (saturating), so game sound, voice and menu sounds are heard together, voice
// on or off, in menus and in games. Nothing else changes: the session, the voice host and the menu sounds keep their own
// yield rules (the voice's own output and the menu sounds' own device stay silent while the game's callback mixes them).
// A lost real device (SDL marks it stopped) is reopened by service(); a failed real open is logged and retried.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace octo_audio {

constexpr int kOutRate = 48000;
constexpr int kOutChannels = 2;
constexpr int kOutSamples = 512;   // ~10.7 ms per real callback (the voice host's own buffers are 10 ms)
constexpr int kCloseMaxMs = 1500;   // [3.7 Q-ARKAPLAN] a close of the real device takes ~50 ms; nobody waits longer than this for it
constexpr uint32_t kFirstClientId = 0x7B01;   // SDL's own ids are small numbers (2, 3, ...); the voice capture's fake id is 0x7A10

using ClientCb = void (*)(void* user, uint8_t* stream, int len);   // SDL_AudioCallback's shape (len in bytes)
using RealCb = void (*)(void* user, int16_t* stereo, uint32_t frames);

// Stereo int16 FIFO with a rate change (client rate -> kOutRate). SDL_AudioStream on the phone; a simple one in the host test.
class Converter {
 public:
  virtual ~Converter() = default;
  virtual bool put(const int16_t* stereo, uint32_t frames) = 0;
  virtual uint32_t available() = 0;                       // frames ready at kOutRate
  virtual uint32_t get(int16_t* stereo, uint32_t frames) = 0;
};

// The one real device (SDL's __real_ functions on the phone; a fake that allows ONE open output in the host test).
class RealPort {
 public:
  virtual ~RealPort() = default;
  virtual uint32_t open(RealCb cb, void* user, std::string* err) = 0;   // kOutRate / kOutChannels / kOutSamples; 0 = failed
  virtual void close(uint32_t id) = 0;
  virtual void pause(uint32_t id, bool paused) = 0;
  virtual bool alive(uint32_t id) = 0;                    // false: the system lost it (SDL: SDL_AUDIO_STOPPED)
  virtual std::unique_ptr<Converter> converter(int src_rate) = 0;
  virtual void log(const std::string& line) = 0;
};

struct ClientSpec {
  int freq = 0;
  int channels = 0;   // only 2 (all of the app's playback devices are stereo int16)
  int samples = 0;    // frames per client callback
  ClientCb cb = nullptr;
  void* user = nullptr;
  const char* role = "other";   // [3.5 AND-SES-2] what plays on it, for the 10 s line: "game", "voice", "menu" (a literal)
};

struct ClientInfo {
  uint32_t id = 0;
  const char* role = "other";   // [3.5 AND-SES-2] ClientSpec::role
  int freq = 0;
  int samples = 0;
  bool paused = true;
  uint64_t calls = 0;          // client callbacks
  uint64_t frames = 0;         // frames delivered to the real device (kOutRate)
  uint64_t audible = 0;        // ... of them with a non-zero sample
};

struct MuxStats {
  uint64_t renders = 0;            // real device callbacks
  uint64_t real_opens = 0;         // real device opens that worked (1 unless the system lost it)
  uint64_t real_open_fails = 0;
  uint64_t real_lost = 0;          // real devices the system took away (reopened by service())
  uint64_t client_opens = 0;
  uint64_t client_open_fails = 0;  // must stay 0 while the real device works
  uint64_t together = 0;           // renders in which two or more clients were audible at once
  bool real_open = false;
  bool real_running = false;
  std::vector<ClientInfo> clients;
};

class OutputMux {
 public:
  explicit OutputMux(RealPort& port) : port_(port) {}
  ~OutputMux();
  OutputMux(const OutputMux&) = delete;
  OutputMux& operator=(const OutputMux&) = delete;

  uint32_t open(const ClientSpec& s, std::string* err);   // a virtual id (opened PAUSED, as SDL) or 0 with *err
  bool close(uint32_t id);                // false: not a client id; waits for a callback of this client that is running
  bool pause(uint32_t id, bool paused);   // false: not a client id
  bool lock(uint32_t id);                 // SDL_LockAudioDevice: excludes this client's callback (recursive)
  bool unlock(uint32_t id);
  bool owns(uint32_t id) const;

  // the real device's callback (its own thread): mixes every running client into `out` (kOutChannels interleaved)
  void render(int16_t* out, uint32_t frames);
  // ~4 times a second from a helper thread: reopen a lost / missing real device (logged), the stats line every 10 s
  void service(uint64_t now_ms);

  // [3.7 Q-ARKAPLAN, H-508] the app is hidden (HOME, the screen lock, a call) or on screen again. Hidden: the next service() step
  // gives the real device back to the system and none is opened until the app is back; the clients stay as they are (their
  // callbacks rest), and a client opened meanwhile is accepted. Back: service() opens a fresh device for them. Any thread; never waits.
  void set_hidden(bool hidden) { hidden_.store(hidden); }
  // a close of the real device did not come back within kCloseMaxMs (the audio system does not answer): the device is left to its
  // close thread, no new one is opened until that thread is through, and SDL's audio subsystem must not be quit meanwhile
  // (SDL_AudioQuit would wait for the same device without a limit)
  bool close_stuck() const;

  // [3.5 AND-KAPANIS] an orderly stop before the SDL audio subsystem quits (SDL_Quit / SDL_QuitSubSystem(AUDIO) of the app): under
  // dev_mu_ the real device is closed ONCE, from here, and nothing touches SDL's device afterwards (service(), the real-device
  // open, update_running() return early). final = the app is leaving: every client is detached too and no open works any more.
  // Not final = the subsystem may only lose a reference: resume() undoes it and service() reopens the device for the clients.
  void quiesce(bool final_stop);
  void resume();                          // no-op after a final quiesce
  bool stopped() const { return stopped_.load(); }

  MuxStats stats() const;
  std::string stats_line() const;

 private:
  struct Client {
    uint32_t id = 0;
    ClientSpec spec;
    std::atomic<bool> paused{true};
    std::recursive_mutex mu;                 // lock() / unlock() against the callback
    std::unique_ptr<Converter> conv;
    std::vector<int16_t> pull;               // one client buffer
    std::vector<int16_t> mixbuf;             // converted frames of one render
    std::atomic<uint64_t> calls{0}, frames{0}, audible{0};
  };
  std::shared_ptr<Client> find(uint32_t id) const;
  bool ensure_real_locked(std::string* err);   // dev_mu_ held
  void close_real_locked();                    // dev_mu_ held; waits kCloseMaxMs at the most
  bool stuck_locked();                         // dev_mu_ held; clears the mark once the late close is through
  void update_running();
  static void real_cb(void* user, int16_t* out, uint32_t frames);

  RealPort& port_;
  mutable std::mutex reg_mu_;      // the client list (never held while a client callback runs)
  std::vector<std::shared_ptr<Client>> clients_;
  std::mutex render_mu_;           // held by render(); close() passes it once so no callback of a closed client runs after it
  mutable std::mutex dev_mu_;      // the real device's open / close / pause (never taken by render())
  uint32_t real_ = 0;
  bool real_running_ = false;
  std::atomic<bool> stopped_{false};   // [3.5 AND-KAPANIS] quiesce(): the real device is closed; read under dev_mu_ for decisions
  std::atomic<bool> final_{false};
  std::atomic<bool> hidden_{false};    // [3.7 Q-ARKAPLAN]
  struct CloseJob;
  std::shared_ptr<CloseJob> stuck_;    // [3.7 Q-ARKAPLAN] the close that did not come back (dev_mu_)
  uint32_t next_id_ = kFirstClientId;
  uint64_t next_try_ms_ = 0;
  uint64_t last_fail_ms_ = 0;
  uint64_t retry_ms_ = 1000;
  uint64_t stats_at_ms_ = 0;
  uint64_t stats_renders_ = 0;
  std::atomic<uint64_t> renders_{0}, real_opens_{0}, real_open_fails_{0}, real_lost_{0}, client_opens_{0}, client_open_fails_{0},
      together_{0};
};

}  // namespace octo_audio
