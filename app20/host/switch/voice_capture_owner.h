// app20/host/switch/voice_capture_owner.h -- [v3-switch-voice] the Switch microphone's single owner (PLAN 8.1 ruling 71;
// docs/V3_SWITCH_VOICE.md; plan docs/V3_SWITCH_VOICE_PLAN.md 4.5 and its review finding R3).
//
// One thread, the owner, makes every audin:u call of the process: the manager session, the list, the open by name,
// append, start, stop, released, close. Other threads (the main thread's per-frame update, the resume path, shutdown)
// only post wishes (atomics + a wake-up) and read the published state. So no two threads ever touch one IAudioIn and
// libnx's audin globals are never used at all (audin_client.c is our own client; libnx's audinInitialize() opens the
// headset jack inside its init and fails as a whole without it, finding F5).
//
// Buffer memory: the service writes captured samples into our memory at the address of an appended buffer until it
// releases it or the IAudioIn session that holds it is closed. Every slot lives in a static pool that is never freed
// (voice_host_switch.cpp); a slot is re-appended only after it came back released or after the session that held it
// was closed. So an error path, the idle close, an unplug or a resume can at worst leave a slot with the service, and
// the service then writes into memory that is still its own.
//
// Device choice (console session 1, 3 Nov): the console lists only "BuiltInHeadset" (the 3.5 mm jack; a USB microphone
// alone was not listed in handheld); the jack opens with nothing plugged in and delivers exact zeros; earbuds with a
// microphone plugged in while it is open start delivering sound without a reopen. Names with "uac" / "usb" still come
// first, then the rest. Exact-zero buffers are not passed on until the device has delivered a non-zero sample in the
// last 2 s (an empty jack puts nothing on the wire), and 2 s of them mark the microphone "silent" (the board says
// "plug in a headset with a microphone").
//
// Stall rule: started and no buffer for 500 ms = failed (stop, close): an unplugged or a UAC device that never returns
// a buffer (spike finding VS-1) hangs nothing. A failed open is retried at most every 3 s while capture is wanted.
//
// Portable (no libnx): the libnx client is behind AudinApi (voice_host_switch.cpp), the host tests use a fake one
// (tests/test_voice_switch_core.cpp) and assert that every audin call runs on the owner thread and the slot rules.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "voice_pcm.h"

namespace blt2::switch_host::voice_cap {

constexpr int kSlots = 6;                       // 6 x 20 ms with the service
constexpr size_t kSlotBytes = 0x2000;           // 8 KB, 0x1000-aligned: 20 ms of 48 kHz stereo 32-bit is 7,680 B
constexpr uint64_t kStallUs = 500'000;          // started, no buffer for this long: failed
constexpr uint64_t kSilentUs = 2'000'000;       // only exact zeros this long: no microphone (an empty jack)
constexpr uint64_t kRetryUs = 3'000'000;        // a failed open is retried at most this often
constexpr uint64_t kWaitOpenUs = 50'000;        // the owner's wait while capturing (it serves wishes within one)
constexpr uint64_t kWaitIdleUs = 100'000;
constexpr uint64_t kSuspendGapUs = 1'000'000;   // the owner's own wait returned this late: the process was suspended

enum class MicKind : uint8_t { Unknown = 0, Usb = 1, Headset = 2, Other = 3, None = 4 };
const char* mic_kind_name(MicKind k);
MicKind kind_of_name(const std::string& name);   // "uac" / "usb" (any case) -> Usb, "BuiltInHeadset" -> Headset
// the order the owner tries: USB / UAC names first, then the others, each once
std::vector<std::string> candidates(const std::vector<std::string>& names);
// the kind of a list: Usb if any USB name, else Headset, else Other; None for an empty list
MicKind kind_of_list(const std::vector<std::string>& names);

struct DevInfo {
  std::string name;         // the name the service returned ("DeviceIn" for the jack on the console)
  uint32_t rate = 0;
  uint32_t channels = 0;
  uint32_t pcm_format = 0;  // libnx PcmFormat
};

// The audin client as the owner thread sees it. Only CaptureOwner::step() (the owner thread) calls these.
class AudinApi {
 public:
  virtual ~AudinApi() = default;
  virtual uint32_t mgr_open() = 0;   // the audin:u session, nothing opened; 0 = ok
  virtual void mgr_close() = 0;
  virtual uint32_t list(bool filtered, std::vector<std::string>* names) = 0;
  virtual uint32_t open(const std::string& name, uint32_t rate, uint32_t channels, DevInfo* out) = 0;
  virtual uint32_t start() = 0;
  virtual uint32_t stop() = 0;
  virtual uint32_t append(int slot, size_t data_bytes) = 0;    // the pool slot's buffer (tag = its descriptor)
  // released buffers: their pool slot indices and the bytes the service wrote into each
  virtual uint32_t released(int* slots, size_t* bytes, int max, int* n) = 0;
  virtual void close() = 0;   // closes the IAudioIn: the service lets go of every buffer it held
  virtual const uint8_t* slot_data(int slot) const = 0;        // the slot's samples (read only after its release)
  // not audin calls: the owner's wait (the device's buffer event while open, or a wish; at most timeout_us), the wake-up
  // any thread may call, the clock
  virtual void wait(uint64_t timeout_us) = 0;
  virtual void wake() = 0;
  virtual uint64_t now_us() const = 0;
};

// What the owner publishes (any thread reads it through CaptureOwner::state()).
struct CapState {
  MicKind listed = MicKind::Unknown;   // the last list's kind (None: nothing listed)
  std::vector<std::string> names;      // the last list
  uint64_t probes = 0;                 // lists made
  bool open = false;                   // an IAudioIn is open and started
  std::string device;                  // the name it opened by
  DevInfo info;                        // what the service returned
  bool failed = false;                 // the last open failed or stalled (retried after kRetryUs while wanted)
  bool got_signal = false;             // this open delivered a non-zero sample
  bool silent = false;                 // open, and only exact zeros for kSilentUs (an empty jack)
  uint32_t last_rc = 0;
  std::string last_op;                 // the call that gave last_rc ("open BuiltInHeadset 48000/0x20000", "stall", ...)
  uint64_t opens = 0, closes = 0, buffers = 0, stalls = 0, errors = 0, overruns = 0, zero_buffers_dropped = 0;
  uint64_t suspends = 0;               // the owner saw its own wait come back >= 1 s late (HOME / sleep): closed, dropped
  uint64_t samples_pushed = 0;
  double level_db = -180.0;            // the last buffer's level (channel 0, before the engine's chain)
};

class CaptureOwner {
 public:
  // sink: the converted 48 kHz mono int16 samples (the engine's push_capture); called on the owner thread
  CaptureOwner(AudinApi& api, std::function<void(const int16_t*, size_t)> sink);

  // any thread (the main thread): the wishes. Level-triggered, so none is lost or reordered.
  void set_want_open(bool on);   // capture wanted (push-to-talk in the last 10 s, "Hep açık"); false = close
  void request_probe();          // list the inputs (nothing is opened)
  void request_stop_at_resume(); // HOME / sleep ended: stop, close, drop whatever was captured before (then reopen on demand)
  void request_shutdown();       // stop, close, close the manager session; run() returns
  CapState state() const;
  bool shut_down() const { return done_.load(); }

  // the owner thread
  void run();    // step() until shutdown
  bool step();   // one wait + the work it found; false after shutdown

  // tests: the slot bookkeeping (true = appended, with the service)
  std::array<bool, kSlots> slots_with_service() const;

 private:
  void do_list();
  bool do_open();
  void do_close(const char* why);
  void drain();
  void publish_locked();

  AudinApi& api_;
  std::function<void(const int16_t*, size_t)> sink_;
  std::atomic<bool> want_open_{false};
  std::atomic<bool> want_probe_{false};
  std::atomic<bool> want_resume_stop_{false};
  std::atomic<bool> want_shutdown_{false};
  std::atomic<bool> done_{false};

  // owner-thread state
  bool mgr_ok_ = false;
  bool mgr_tried_ = false;
  bool dev_open_ = false;
  std::array<bool, kSlots> with_service_{};
  size_t slot_data_bytes_ = 0;
  size_t slot_frames_ = 0;
  voice_pcm::CaptureConverter conv_;
  std::vector<int16_t> out_;
  uint64_t last_buf_us_ = 0;
  uint64_t last_signal_us_ = 0;
  uint64_t zero_since_us_ = 0;
  uint64_t fail_us_ = 0;
  uint64_t last_step_us_ = 0;
  bool have_failed_ = false;
  std::vector<std::string> unusable_;   // names that failed with every parameter set (until they leave the list)

  mutable std::mutex mu_;
  CapState st_;   // under mu_
};

}  // namespace blt2::switch_host::voice_cap
