// ps4/src/ps4_voice_dev.h -- [3.5 PS4-11] the PS4's side of voice chat: the microphone (sceAudioIn) and the room output
// (sceAudioOut) behind the two device interfaces the shared voice host already has (app20/host/switch/voice_capture_owner.h
// AudinApi, voice_out_owner.h AudoutApi). The Switch's voice host (voice_host_switch.*, the capture and output owner threads,
// the per-frame rules in voice_switch_core.*) is used as it is; this file is what the Switch's libnx files (voice_nx.cpp,
// audin_client.c) are there: the device calls, the buffers and the threads.
//
// The console calls are NOT imports of the program. They are taken by name from the loaded libSceAudioIn / libSceAudioOut
// (main_ps4.cpp: sceSysmoduleLoadModuleInternal(AUDIOIN) + sceKernelDlsym, the load_net / IME method), so a firmware without
// the function means "no microphone", never PRX_NOT_RESOLVED_FUNCTION. They reach this file as the plain function pointers of
// SceFns, which is also how the host tests and the Mac desk twin plug in a fake device (ps4_voice_fake.h).
//
// Threads. sceAudioInInput and sceAudioOutOutput BLOCK for one grain. The owner threads must keep serving their wishes, so
// each device gets one helper thread inside this file (the reader / the writer) that makes the blocking call; the owner only
// talks to it through a mutex and a condition variable (the "released buffers" of the AudinApi / AudoutApi model). A helper
// that is stuck inside the console call (an unplugged device that never returns) is never joined for more than ~250 ms: it
// is left to the process, its state lives in a shared_ptr it holds itself, so nothing it may still touch goes away.
//
// Grain sizes. The console takes 256-frame multiples (1024 at 48 kHz); the voice host works in 20 ms (960 frames) buffers.
// The reader re-blocks the device's grains into the owner's 20 ms slots; the writer plays 1024-frame grains out of a small
// FIFO the owner's 960-frame slots are copied into. Both keep the stream continuous (no sample is skipped or repeated when the
// two sizes differ).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "host/switch/voice_capture_owner.h"
#include "host/switch/voice_out_owner.h"
#include "voice/engine.h"

namespace blt2::ps4voice {

// the console's calls as plain functions (signatures as the homebrew headers list them; no Sony SDK file is used). Any pointer
// may be null: in_ok() / out_ok() say whether a device can be tried at all.
struct SceFns {
  int32_t (*in_init)() = nullptr;                                     // sceAudioInInit
  int32_t (*in_open)(int32_t user, uint32_t type, uint32_t index, uint32_t len, uint32_t freq, uint32_t param) = nullptr;
  int32_t (*in_input)(int32_t handle, void* dest) = nullptr;          // blocks one grain; <0 = error code
  int32_t (*in_close)(int32_t handle) = nullptr;
  int32_t (*out_init)() = nullptr;                                    // sceAudioOutInit
  int32_t (*out_open)(int32_t user, uint32_t type, uint32_t index, uint32_t len, uint32_t freq, uint32_t param) = nullptr;
  int32_t (*out_output)(int32_t handle, const void* src) = nullptr;   // blocks one grain; <0 = error code
  int32_t (*out_close)(int32_t handle) = nullptr;
  int32_t (*out_set_volume)(int32_t handle, int32_t flags, int32_t* vol) = nullptr;   // optional
  int32_t (*user_id)() = nullptr;                                     // the login user of the first pad (-1 unknown); optional
  int32_t (*in_silent_state)(int32_t handle) = nullptr;               // [PS4-MIK-1] sceAudioInGetSilentState; optional
  int (*login_users)(int32_t* out, int max) = nullptr;                // [PS4-MIK-1] the login users in list order; optional
  bool in_ok() const { return in_open && in_input && in_close; }
  bool out_ok() const { return out_open && out_output && out_close; }
};

// the functions the host program resolved (or the desk twin's fake); read by the two factories of voice_nx
void set_fns(const SceFns& f);
SceFns fns();

constexpr int32_t kUserSystem = 0xFF;   // SCE_USER_SERVICE_USER_ID_SYSTEM
constexpr uint32_t kTypeVoiceChat = 0;  // the headset microphone of a user
constexpr uint32_t kTypeGeneral = 1;    // any other microphone
constexpr uint32_t kParamMono = 0;      // S16 mono
constexpr uint32_t kParamStereo = 2;    // S16 stereo (audio in numbers it 2; audio out's stereo is 1)
constexpr uint32_t kOutParamStereo = 1;
constexpr uint32_t kOutGrain = 1024;    // frames the console's output takes at a time (48 kHz)
constexpr uint32_t kRcNoDevice = 0xB0100001u;   // our own answer when a call is missing (not a Sony code)
constexpr uint32_t kRcDead = 0xB0100002u;       // the helper thread saw the device fail
constexpr uint32_t kRcNoUser = 0xB0100003u;     // a user-bound input and no login user known

// the candidates the capture owner picks from ("names" of its list). None has "usb" or "uac" in it, so the owner tries them in
// this order; the first that opens wins. BuiltInHeadset is the DualShock 4's headset jack (the user's headset microphone).
inline const char* const kMicNames[3] = {"BuiltInHeadset", "PS4 microphone", "PS4 microphone (user)"};

// how one (name, rate, channels) try of the capture owner becomes a console open (pure; tested)
struct InPlan {
  bool ok = false;
  uint32_t type = 0;
  int32_t user = 0;        // kUserSystem or the login user (resolved by the caller when user_bound)
  bool user_bound = false;
  uint32_t freq = 48000;
  uint32_t param = kParamMono;
  uint32_t channels = 1;
  uint32_t grain = 1024;   // frames per console read
};
// The owner's four tries (voice_capture_owner.cpp kTries) are {48000,0x20000} {48000,2} {48000,1} {0,0}: the first and third are
// 48 kHz mono, the second 48 kHz stereo, the fourth the 16 kHz fallback (the voice-chat rate) in mono.
InPlan plan_for(const std::string& name, uint32_t rate, uint32_t channels);

// ── [PS4-MIK-1] the microphone probe matrix ───────────────────────────────────────────────────────────────────────────────────
// Console 1 Dec 2026 (TEST 03.52): sceAudioInOpen(login user, VoiceChat, 16 kHz mono) succeeded and every buffer was exact
// zeros although the system saw the headset and its microphone. Which (user, port type, rate, channels, grain) delivers signal
// on this console is not known from any document on this Mac, so the program tries them all once (open, read ~0.4 s, close)
// and the capture path then uses the best combination that delivered anything but exact zeros (today's plan stays the fallback).
// A real microphone's noise floor is never exact zeros, so the probe works without anybody talking; talking makes it clearer.
constexpr uint32_t kRcProbeBusy = 0xB0100004u;     // our own answer: the probe holds the microphone for a few seconds
constexpr int32_t kRcProbeTimeout = int32_t(0xB0100005u);   // a probe read did not come back in time
struct ProbeCombo {
  int32_t user = kUserSystem;
  uint32_t type = kTypeVoiceChat;
  uint32_t freq = 16000;
  uint32_t param = kParamMono;
  uint32_t channels = 1;
  uint32_t grain = 256;
};
struct ProbeResult {
  ProbeCombo c;
  int32_t open_rc = 0;         // the handle (>= 0) or the console's error code
  int32_t input_rc = 0;        // 0 = every read came back; else the first failing code (kRcProbeTimeout: a read hung)
  int32_t silent_state = -1;   // sceAudioInGetSilentState after the reads (-1 = the call is missing or nothing opened)
  uint32_t reads = 0;
  uint64_t samples = 0, nonzero = 0;
  int32_t peak = 0;
  uint32_t mean_abs = 0;
  uint32_t read_mean_min = 0, read_mean_max = 0;   // [PS4-CIZIM-2] the smallest / largest mean |sample| of one read
  bool opened() const { return open_rc >= 0; }
  // opened, every read came back, and not only exact zeros: at least 1 % of the samples non-zero and a peak of at least 2
  bool signal() const { return opened() && input_rc == 0 && reads > 0 && nonzero * 100 >= samples && peak >= 2; }
  // [PS4-CIZIM-2] a signal without variation: mean |sample| at least 15 % of the peak and every read's mean within 1.5x of the
  // others. The console (1 Dec 2026, 03.55) showed General(1) and type(3) at peak/mean ~2717/866 (0.32) on every start, with
  // or without speech: a constant source, not the headset microphone. Speech varies from read to read and its mean is a small
  // part of its peak. A steady input is logged as "steady" and is never taken as proof of a microphone.
  bool steady() const {
    return signal() && reads >= 3 && uint64_t(mean_abs) * 100 >= uint64_t(peak) * 15 && uint64_t(read_mean_max) * 2 <= uint64_t(read_mean_min) * 3 + 4;
  }
  bool voice() const { return signal() && !steady(); }
  // [PS4-CIZIM-2] opened, every read came back, and sceAudioInGetSilentState names no reason for silence (0, or the call is
  // missing / failed): the console lets this input through
  bool usable() const { return opened() && input_rc == 0 && reads > 0 && silent_state <= 0; }
};
// every candidate, most likely first: port type (VoiceChat, General, then the rest), user (login users in list order, then
// the system user), format (16 kHz mono/stereo grain 256, 48 kHz mono/stereo grain 256 and 1024). quick (the push-to-talk
// re-probe, PS4-CIZIM-2): VoiceChat and General only, formats 16 kHz mono grain 256 and 48 kHz mono grain 1024.
std::vector<ProbeCombo> probe_matrix(const std::vector<int32_t>& users, bool quick = false);
// [PS4-CIZIM-2] the selection rule (the console showed "highest peak wins" picking a constant type(3) source while nobody
// talked). Only VoiceChat(0) and General(1) are ever chosen; types 2..5 stay in the probe log for diagnosis.
//   1. VoiceChat(0): the usable() results of the first user (matrix order: first login user first) that has one. If any of
//      them delivered anything but exact zeros, it wins: the one with voice() and the highest peak, else the earliest with a
//      signal (a microphone's noise floor is enough; talking is not needed).
//   2. VoiceChat(0) did not open (no usable result): General(1) the same way (voice() highest peak, else the earliest usable,
//      a steady one included: it is logged as steady).
//   3. VoiceChat(0) opened but delivered only exact zeros (the 03.52 picture): General(1) only if one of its results has
//      voice() (varying sound); otherwise the earliest usable VoiceChat(0) result stays the choice.
// -1 = nothing usable. why (optional) gets the rule that decided.
int pick_best(const std::vector<ProbeResult>& r, std::string* why = nullptr);
std::string combo_text(const ProbeCombo& c);        // "user=<n> type=VoiceChat(0) rate=16000 ch=1 grain=256" (user as slot u0..)
std::string result_line(const ProbeResult& r, const std::vector<int32_t>& users);
std::string silent_state_text(int32_t s);           // the bits of sceAudioInGetSilentState as read from the homebrew notes
// one combination: open, read for about ms (a read that hangs is given up after ms + 1 s), the silent state, close
ProbeResult probe_one(const SceFns& f, const ProbeCombo& c, uint32_t ms);
// the whole matrix, at most budget_ms; one log line per opened combination, one per refused open group, the summary line
std::vector<ProbeResult> run_probe(const SceFns& f, const std::vector<int32_t>& users, uint32_t ms_per_combo, uint32_t budget_ms,
                                   const std::function<void(const std::string&)>& log, bool quick = false);

struct ProbeState {
  bool running = false, done = false, have_best = false;
  bool best_voice = false;       // [PS4-CIZIM-2] the chosen result had voice() (varying sound) during its probe
  bool reprobe_used = false;     // [PS4-CIZIM-2] the push-to-talk re-probe ran (once per program start)
  bool want_reprobe = false;     // [PS4-CIZIM-2] the capture asked for it; the next open starts it
  ProbeCombo best;
  ProbeResult best_r;
  uint32_t runs = 0, tried = 0, opened = 0, with_signal = 0;
  uint64_t started_us = 0;
};
ProbeState probe_state();
// starts the probe on a helper thread (false: one runs, or no microphone call); the result goes to probe_state()
// quick: the push-to-talk re-probe matrix (VoiceChat and General only). A later run that chooses something replaces the
// earlier choice; a run that finds nothing usable keeps it.
bool probe_start(const SceFns& f, const char* why, std::function<void(const std::string&)> log, uint32_t ms_per_combo = 400,
                 uint32_t budget_ms = 45000, bool quick = false);
// [PS4-CIZIM-2] push-to-talk opened the capture and the chosen input delivered nothing but exact zeros (or no read came back)
// for this long: the capture asks once per program start for a quick re-probe of VoiceChat(0) and General(1)
constexpr uint64_t kReprobeAfterUs = 2'000'000;
constexpr uint32_t kRcReprobe = 0xB0100006u;   // our own answer: the capture closes for the re-probe
void probe_reset();   // tests: forget every result
void probe_reprobe_allow(bool on);   // [PS4-CIZIM-2] tests: false = the push-to-talk re-probe counts as already used

// ── the microphone ─────────────────────────────────────────────────────────────────────────────────────────────────────────
class Ps4Audin final : public switch_host::voice_cap::AudinApi {
 public:
  explicit Ps4Audin(const SceFns& f);
  ~Ps4Audin() override;
  uint32_t mgr_open() override;
  void mgr_close() override {}
  uint32_t list(bool filtered, std::vector<std::string>* names) override;
  uint32_t open(const std::string& name, uint32_t rate, uint32_t channels, switch_host::voice_cap::DevInfo* out) override;
  uint32_t start() override;
  uint32_t stop() override;
  uint32_t append(int slot, size_t data_bytes) override;
  uint32_t released(int* slots, size_t* bytes, int max, int* n) override;
  void close() override;
  const uint8_t* slot_data(int slot) const override;
  void wait(uint64_t timeout_us) override;
  void wake() override;
  uint64_t now_us() const override;

  struct Sync {
    std::mutex mu;
    std::condition_variable cv;
    bool wake = false, pending = false;
  };
  struct Dev;   // one opened device (shared with its reader thread)
  struct Port;   // [PS4-SES-PORT] the console input held for the process (shared with its reader thread)
  bool release_port(const char* why);   // closes the held port (the reader leaves sceAudioInInput first)

 private:
  friend bool release_held_mic(const char*);
  SceFns f_;
  std::shared_ptr<Sync> sync_;
  std::shared_ptr<Dev> dev_;
  std::mutex port_mu_;          // port_ (a probe on another thread may close it)
  std::shared_ptr<Port> port_;
  bool inited_ = false;
  bool open_failed_ = false;   // an open failed since the last list()
  uint32_t generation_ = 0;    // the suffix of the names list() gives (see there)
  std::string last_name_;
  // [PS4-SES-PORT] the backoff of refused console opens, in rounds (a round = one list() and the owner's opens after it)
  bool round_live_ = true;      // this round may call the console
  uint32_t round_refusals_ = 0;
  int32_t round_rc_ = 0;
  uint32_t refused_rc_ = 0;     // the answer while the backoff runs
  uint64_t backoff_us_ = 0, next_try_us_ = 0;
  uint32_t refused_rounds_ = 0;
  bool budget_logged_ = false;
  uint32_t console_opens_ = 0;  // successful console opens of this adapter (the run's budget: kMicPortOpenCap)
  uint32_t deaths_ = 0;         // held ports whose read failed (the first is opened again at once, later ones after a backoff)
};

// ── the room output ────────────────────────────────────────────────────────────────────────────────────────────────────────
class Ps4Audout final : public switch_host::voice_out::AudoutApi {
 public:
  explicit Ps4Audout(const SceFns& f);
  ~Ps4Audout() override;
  uint32_t init(uint32_t* rate, uint32_t* channels) override;
  uint32_t start() override;
  uint32_t append(int slot, size_t data_bytes) override;
  uint32_t wait_released(int* slots, int max, int* n, uint64_t timeout_us) override;
  uint32_t stop() override;
  void exit() override;
  int16_t* slot_mem(int slot) override;
  void wait_wish(uint64_t timeout_us) override;
  void wake() override;
  uint64_t now_us() const override;

  struct Sync {
    std::mutex mu;
    std::condition_variable cv;
    bool wake = false;
  };
  struct Dev;
  struct Port;   // [PS4-SES-PORT] the console output held for the process (shared with its writer thread)

 private:
  void release_port(const char* why);
  SceFns f_;
  std::shared_ptr<Sync> sync_;
  std::shared_ptr<Dev> dev_;
  std::shared_ptr<Port> port_;
  bool inited_ = false;
  uint32_t refused_rc_ = 0;     // [PS4-SES-PORT] the backoff of a refused open
  uint64_t backoff_us_ = 0, next_try_us_ = 0;
  uint32_t console_opens_ = 0;  // the run's budget: kRoomOutPortOpenCap
  uint32_t deaths_ = 0;
  bool budget_logged_ = false;
};

// ── [3.5 PS4-SES-PORT] every console port is opened at most once per process and kept ────────────────────────────────────────
// Console 2 Dec 2026 (TEST 03.61): after 8 successful sceAudioInOpen of one run every further one was refused (0x80260107), and after
// 8 sceAudioOutOpen (5 room outputs + 3 SDL game devices) every further one too (0x80260005), until the app restarted. Every close
// returned (SDL's driver logs a failed close; none was logged) and the SDL port numbers fell with every open (7, 6, 5 ... 0): the
// console did not give a closed port back to this process. So the ports are no longer closed between uses:
//   * the microphone: the first open after the probe opens the console input ONCE and a reader thread keeps draining it for the
//     life of the program; push-to-talk, the idle release and "Hep açık" open and close only the owner's LOGICAL device (samples
//     outside it are dropped). The port is closed again only for a probe that needs the device, after a failed read (unplug) and
//     at exit; a run has at most kMicPortOpenCap console opens.
//   * the room output: one port and one writer thread for the process; between rooms and during a game the writer plays silence.
//   * the game's SDL device: the patched SDL driver keeps its port (ps4/src/sdl_ps4_portkeep.c), not this file.
// A refused open is retried with a backoff (2, 4, 8 ... 60 s; one log line per refused round), never 4 lines per try.
// The TEST word "portreopen" (voice_knobs.txt) brings the old open / close per use back (the comparison; the SDL driver too).
enum class PortKind : int { Mic = 0, RoomOut = 1 };
struct PortStats {
  uint32_t opens = 0, open_fails = 0, closes = 0, reuses = 0;   // console opens, refused opens, console closes, logical re-uses
  int32_t handle = -1;                                         // the port held now (-1 none)
  int32_t last_rc = 0;                                         // the last refusal's code
};
PortStats port_stats(PortKind k);
void port_stats_reset();                 // tests
void set_port_keep(bool on);             // false = the old open / close per use ("portreopen"); default true
bool port_keep();
constexpr uint32_t kMicPortOpenCap = 4;  // console microphone opens of one run (the probe's own opens not counted)
constexpr uint32_t kRoomOutPortOpenCap = 3;   // console room output opens of one run (+ 1 SDL game device: half the 8 MAIN ports)
constexpr uint32_t kRcPortBudget = 0xB0100007u;   // our own answer: the run used its microphone opens (restart the app)
constexpr uint32_t kMaxProbeRuns = 4;    // microphone probes of one run (start + push-to-talk + login change + Sesli sohbet)
// the microphone cannot be opened now (refused, in backoff, or the run's open budget used): the voice screens say so
bool mic_unavailable();
// a probe needs the device: the held microphone port is closed (the next open opens it again; false = nothing held or the budget
// would not allow a new open)
bool release_held_mic(const char* why);
// one line for the 10 s voice log: "mic opens=.. closes=.. refused=.. held=0x..; room-out ..."
std::string port_stats_line();
// backoff of a refused open: 2 s, then doubled per refused round up to 60 s
uint64_t next_backoff_us(uint64_t cur_us);

// a thread with an explicit stack (the Switch's voice_nx::spawn for the PS4): one pthread attribute object per process, never
// destroyed (pthread_attr_destroy is not in the PS4's import list; lan_host_switch.cpp does the same). nullptr = not created.
std::unique_ptr<voice::ThreadHandle> spawn_thread(const char* name, std::function<void()> body, size_t stack);

}  // namespace blt2::ps4voice
