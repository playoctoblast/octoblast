// ps4/tests/voice_dev_test.cpp -- 3.5 PS4-11: host test of the PS4's voice devices (ps4/src/ps4_voice_dev.*) on this Mac.
//
// The REAL adapters (Ps4Audin, Ps4Audout) and the REAL owners of the shared voice host (voice_capture_owner, voice_out_owner:
// the Switch's, compiled unchanged) run against a fake sceAudioIn / sceAudioOut (ps4_voice_fake.*) paced in real time. No
// microphone of this Mac is opened, nothing is played, no SDL, no network. Run: voice_dev_test (about 40 s).
//
//   plan      the (name, rate, channels) -> console open mapping, every owner try
//   happy     48 kHz mono: the tone arrives at the engine's sink at 48 kHz mono (count and frequency), the open parameters
//   16k       a device that does only 16 kHz: the owner's fourth try, resampled to 48 kHz (frequency kept)
//   stereo    a stereo-only device: the second try, the channels averaged
//   busy      VoiceChat refused (busy): the next candidate opens; every candidate refused: failed, then the 3 s retry opens
//   nouser    no login user known: the user-bound candidates are skipped, the system one opens
//   unplug    the reads fail while open: closed and failed; plugged in again: opened again
//   hang      a read that never returns: the stall rule closes it, close() does not wait for the read, the owner stays alive
//   silent    an empty jack (zeros): never reach the sink, the microphone is marked silent after 2 s
//   nomodule  no function resolved: no crash, errors counted, listen-only state, the owner shuts down
//   cycle     20 quick open / close wishes: no hang, every open closed
//   out       the room output: continuity of the 960-frame slots over 1024-frame grains, silence only as whole grains, an open
//             that fails then works, an output that fails mid-stream (closed, retried), shutdown
//   spawn     spawn_thread runs a body with a stack and joins
// [3.5 PS4-SES-PORT] run twice by host_tests.sh: as it is (each console port opened once and kept: the owner's close is logical)
// and with --portreopen (the 03.61 open / close per use); the console open / close counts are checked for the mode.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "host/switch/voice_capture_owner.h"
#include "host/switch/voice_out_owner.h"
#include "ps4_voice_dev.h"
#include "ps4_voice_fake.h"

using namespace blt2;
using namespace blt2::ps4voice;
namespace vc = blt2::switch_host::voice_cap;
namespace vo = blt2::switch_host::voice_out;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) ++g_fail;
}

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

template <class Pred>
bool wait_for(Pred p, int ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < end) {
    if (p()) return true;
    sleep_ms(10);
  }
  return p();
}

// the engine's sink: what the capture owner pushes
struct Sink {
  std::mutex mu;
  std::vector<int16_t> s;
  void push(const int16_t* d, size_t n) {
    std::lock_guard<std::mutex> g(mu);
    s.insert(s.end(), d, d + n);
  }
  std::vector<int16_t> take() {
    std::lock_guard<std::mutex> g(mu);
    return s;
  }
  size_t size() {
    std::lock_guard<std::mutex> g(mu);
    return s.size();
  }
  void clear() {
    std::lock_guard<std::mutex> g(mu);
    s.clear();
  }
};

// frequency of a 48 kHz mono tone from its rising zero crossings (the first quarter second skipped)
double freq_of(const std::vector<int16_t>& v, size_t skip) {
  size_t cross = 0, first = 0, last = 0;
  for (size_t i = skip + 1; i < v.size(); ++i) {
    if (v[i - 1] < 0 && v[i] >= 0) {
      if (cross == 0) first = i;
      last = i;
      ++cross;
    }
  }
  if (cross < 3) return 0;
  return double(cross - 1) * 48000.0 / double(last - first);
}

struct Mic {
  FakeSce fake;
  std::unique_ptr<Ps4Audin> api;
  Sink sink;
  std::unique_ptr<vc::CaptureOwner> own;
  std::thread th;
  explicit Mic(bool with_fns = true) {
    SceFns f = with_fns ? fake.fns() : SceFns{};
    api = std::make_unique<Ps4Audin>(f);
    own = std::make_unique<vc::CaptureOwner>(*api, [this](const int16_t* d, size_t n) { sink.push(d, n); });
    th = std::thread([this] { own->run(); });
  }
  bool stop() {
    own->request_shutdown();
    const bool ok = wait_for([&] { return own->shut_down(); }, 3000);
    if (th.joinable()) th.join();
    return ok;
  }
  ~Mic() {
    if (th.joinable()) {
      own->request_shutdown();
      th.join();
    }
  }
};

// ───────────────────────────────────────────── plan ─────────────────────────────────────────────
void t_plan() {
  std::printf("== plan\n");
  const InPlan a = plan_for("BuiltInHeadset", 48000, 0x20000);
  check(a.ok && a.type == kTypeVoiceChat && a.user_bound && a.freq == 48000 && a.param == kParamMono && a.channels == 1 && a.grain == 1024,
        "BuiltInHeadset 48000/0x20000 = VoiceChat of the user, 48 kHz mono, 1024-frame grain");
  const InPlan b = plan_for("PS4 microphone", 48000, 2);
  check(b.ok && b.type == kTypeGeneral && !b.user_bound && b.user == kUserSystem && b.param == kParamStereo && b.channels == 2,
        "PS4 microphone 48000/2 = General as the system, 48 kHz stereo");
  const InPlan c = plan_for("PS4 microphone (user)", 48000, 1);
  check(c.ok && c.type == kTypeGeneral && c.user_bound && c.param == kParamMono, "PS4 microphone (user) 48000/1 = General of the user, mono");
  const InPlan d = plan_for("BuiltInHeadset", 0, 0);
  check(d.ok && d.freq == 16000 && d.param == kParamMono && d.channels == 1 && d.grain == 256, "(0,0) = 16 kHz mono, 256-frame grain");
  const InPlan e = plan_for("PS4 microphone (user)#7", 48000, 1);
  check(e.ok && e.type == kTypeGeneral && e.user_bound, "a retry-generation suffix ('#7') is stripped");
  check(!plan_for("nonsense", 48000, 1).ok, "an unknown name is no plan");
  check(!plan_for("BuiltInHeadset", 44100, 1).ok, "an unknown rate is no plan");
  for (const char* n : kMicNames) {
    check(vc::kind_of_name(n) != vc::MicKind::Usb, std::string("candidate '") + n + "' carries no usb/uac token (order stays ours)");
  }
  check(vc::kind_of_list({kMicNames[0], kMicNames[1], kMicNames[2]}) == vc::MicKind::Headset, "the list reads as a headset input");
}

// ───────────────────────────────────────────── happy path ─────────────────────────────────────────────
void t_happy() {
  std::printf("== happy (48 kHz mono)\n");
  Mic m;
  m.fake.tone_hz = 440;
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().open; }, 3000), "the microphone opens");
  const vc::CapState st = m.own->state();
  check(st.device == "BuiltInHeadset" && st.info.name == "BuiltInHeadset" && st.info.rate == 48000 && st.info.channels == 1, "device BuiltInHeadset 48000 Hz 1 channel");
  check(m.fake.last_type == kTypeVoiceChat && m.fake.last_user == 7 && m.fake.last_len == 1024 && m.fake.last_freq == 48000 &&
            m.fake.last_param == kParamMono,
        "the console open: VoiceChat, user 7, 1024 frames, 48000, mono");
  m.sink.clear();
  sleep_ms(2000);
  const std::vector<int16_t> v = m.sink.take();
  check(v.size() > 48000 * 17 / 10 && v.size() < 48000 * 23 / 10, "about 2 s of samples reach the sink (" + std::to_string(v.size()) + ")");
  const double f = freq_of(v, 4800);
  check(f > 430 && f < 450, "the tone keeps its frequency through the 20 ms re-blocking (" + std::to_string(f) + " Hz)");
  const vc::CapState s2 = m.own->state();
  check(s2.got_signal && !s2.silent && !s2.failed && s2.errors == 0, "signal, not silent, not failed, no error");
  check(s2.level_db > -11.0 && s2.level_db < -7.0, "the level reads about -9 dBFS (a 0.5 sine) (" + std::to_string(s2.level_db) + ")");
  m.own->set_want_open(false);
  const bool closed = wait_for([&] { return !m.own->state().open; }, 2000);
  if (port_keep())
    check(closed && m.fake.in_closes == 0 && m.fake.in_opens == 1, "wanting it no more closes the logical device; the console port stays open (1 open, 0 closes)");
  else
    check(closed && m.fake.in_closes == 1, "wanting it no more closes it (exactly one close)");
  check(m.stop(), "shutdown within 3 s");
}

void t_16k() {
  std::printf("== 16 kHz only\n");
  Mic m;
  m.fake.only_freq = 16000;
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().open; }, 3000), "opens after the 48 kHz tries failed");
  const vc::CapState st = m.own->state();
  check(st.info.rate == 16000 && m.fake.last_len == 256 && m.fake.last_freq == 16000, "the fourth try: 16000 Hz, 256-frame grain");
  m.sink.clear();
  sleep_ms(2000);
  const std::vector<int16_t> v = m.sink.take();
  check(v.size() > 48000 * 17 / 10 && v.size() < 48000 * 23 / 10, "resampled to 48 kHz: about 2 s of samples (" + std::to_string(v.size()) + ")");
  const double f = freq_of(v, 4800);
  check(f > 425 && f < 455, "the tone is still 440 Hz after 16 -> 48 kHz (" + std::to_string(f) + " Hz)");
  check(m.stop(), "shutdown");
}

void t_stereo() {
  std::printf("== stereo only\n");
  Mic m;
  m.fake.refuse_mono = true;
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().open; }, 3000), "opens");
  check(m.own->state().info.channels == 2 && m.fake.last_param == kParamStereo, "the second try: 48000 Hz stereo");
  m.sink.clear();
  sleep_ms(1500);
  const std::vector<int16_t> v = m.sink.take();
  const double f = freq_of(v, 4800);
  check(v.size() > 48000 * 12 / 10 && f > 430 && f < 450, "mono mix at 48 kHz, 440 Hz (" + std::to_string(v.size()) + " samples, " + std::to_string(f) + " Hz)");
  check(m.stop(), "shutdown");
}

void t_busy() {
  std::printf("== busy / permission\n");
  {
    Mic m;
    m.fake.refuse_type = int(kTypeVoiceChat);   // the headset type is busy
    m.own->set_want_open(true);
    check(wait_for([&] { return m.own->state().open; }, 3000), "VoiceChat busy: another candidate opens");
    const vc::CapState st = m.own->state();
    check(st.info.name == "PS4 microphone" && m.fake.last_type == kTypeGeneral && m.fake.last_user == kUserSystem,
          "the General microphone as the system user took over (" + st.info.name + ")");
    check(m.stop(), "shutdown");
  }
  {
    Mic m;
    m.fake.refuse_all_opens = true;
    m.own->set_want_open(true);
    check(wait_for([&] { return m.own->state().failed; }, 3000), "every open refused: failed");
    vc::CapState st = m.own->state();
    check(!st.open && st.errors >= 1 && st.last_rc == uint32_t(FakeSce::kBusyRc), "not open, the error counted, the console's code kept (busy)");
    check(m.fake.in_opens == 0 && m.fake.in_open_fails >= 3, "no device was opened; the candidates were tried (" + std::to_string(m.fake.in_open_fails.load()) + " refusals)");
    m.fake.refuse_all_opens = false;
    // the owner does not retry a refused candidate until it leaves the list or a probe lists it again; the retry after
    // kRetryUs lists again (a failed open is retried at most every 3 s while capture is wanted)
    const bool re = wait_for([&] { return m.own->state().open; }, 8000);
    check(re, "retried after the busy state cleared: open (within 8 s)");
    check(m.stop(), "shutdown");
  }
}

void t_nouser() {
  std::printf("== no login user\n");
  Mic m;
  m.fake.user = -1;
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().open; }, 3000), "opens");
  check(m.own->state().info.name == "PS4 microphone" && m.fake.last_user == kUserSystem, "the user-bound candidates were skipped, the system one opened");
  check(m.stop(), "shutdown");
}

void t_unplug() {
  std::printf("== unplugged while open\n");
  Mic m;
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().open && m.own->state().buffers > 5; }, 3000), "open and delivering");
  m.fake.unplugged = true;
  check(wait_for([&] { return !m.own->state().open; }, 2000), "the failed read closes the microphone (within 2 s)");
  vc::CapState st = m.own->state();
  check(st.failed && st.errors >= 1 && st.last_op == "released failed", "marked failed, 'released failed' (" + st.last_op + ")");
  check(m.fake.in_closes + (port_keep() ? 1 : 0) == m.fake.in_opens,
        std::string(port_keep() ? "the failed port is closed at the next open" : "every open was closed") + " (" + std::to_string(m.fake.in_opens.load()) + "/" +
            std::to_string(m.fake.in_closes.load()) + ")");
  m.fake.unplugged = false;
  check(wait_for([&] { return m.own->state().open && !m.own->state().failed; }, 6000), "plugged in again: opened again by the retry");
  m.sink.clear();
  sleep_ms(500);
  check(m.sink.size() > 48000 / 4, "and the sound flows again");
  check(m.stop(), "shutdown");
}

void t_hang() {
  std::printf("== a read that never returns\n");
  Mic m;
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().open && m.own->state().buffers > 3; }, 3000), "open and delivering");
  m.fake.hang = true;
  const auto t0 = std::chrono::steady_clock::now();
  check(wait_for([&] { return !m.own->state().open; }, 3000), "the stall rule closes it");
  const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  check(dt > 0.3 && dt < 1.8, "after about 0.5 s without a buffer (" + std::to_string(dt) + " s)");
  check(m.own->state().stalls >= 1 && m.own->state().failed, "counted as a stall, marked failed");
  m.fake.hang = false;
  check(wait_for([&] { return m.own->state().open; }, 6000), "and opened again after the retry wait");
  const auto t1 = std::chrono::steady_clock::now();
  check(m.stop(), "shutdown with the owner alive");
  check(std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count() < 1.5, "shutdown took under 1.5 s");
}

void t_silent() {
  std::printf("== an empty jack (only zeros)\n");
  // [PS4-CIZIM-2] this case is the shared empty-jack rule (no reopen); the push-to-talk re-probe (mic_probe_test) is off here
  blt2::ps4voice::probe_reprobe_allow(false);
  Mic m;
  m.fake.silent = true;
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().open; }, 3000), "opens");
  check(wait_for([&] { return m.own->state().silent; }, 4000), "marked silent after 2 s of zeros");
  check(m.sink.size() == 0 && m.own->state().zero_buffers_dropped > 20, "zeros never reached the engine (" + std::to_string(m.own->state().zero_buffers_dropped) + " dropped)");
  m.fake.silent = false;   // a headset with a microphone is plugged in
  check(wait_for([&] { return m.sink.size() > 4800; }, 3000), "sound after plugging one in, without a reopen");
  check(m.fake.in_opens == 1, "still the one open");
  check(m.stop(), "shutdown");
  blt2::ps4voice::probe_reprobe_allow(true);
}

void t_nomodule() {
  std::printf("== no sceAudioIn at all\n");
  Mic m(false);
  m.own->request_probe();
  m.own->set_want_open(true);
  check(wait_for([&] { return m.own->state().failed; }, 3000), "failed, no crash");
  const vc::CapState st = m.own->state();
  check(!st.open && st.errors >= 1 && st.last_op == "no input listed", "not open, errors counted, 'no input listed' (" + st.last_op + ")");
  check(st.listed == vc::MicKind::None || st.listed == vc::MicKind::Unknown, "nothing listed: the host shows 'no microphone' and listens only");
  check(m.stop(), "shutdown");
}

void t_cycle() {
  std::printf("== quick wishes\n");
  Mic m;
  for (int i = 0; i < 20; ++i) {
    m.own->set_want_open(true);
    sleep_ms(60 + (i % 5) * 20);
    m.own->set_want_open(false);
    sleep_ms(40);
  }
  m.own->set_want_open(false);
  if (port_keep())
    check(wait_for([&] { return !m.own->state().open; }, 3000) && m.fake.in_opens == 1 && m.fake.in_closes == 0,
          "20 wishes: one console open, kept (" + std::to_string(m.fake.in_opens.load()) + " opens, " + std::to_string(m.fake.in_closes.load()) + " closes)");
  else
    check(wait_for([&] { return !m.own->state().open && m.fake.in_closes == m.fake.in_opens; }, 3000),
          "every open was closed (" + std::to_string(m.fake.in_opens.load()) + " opens)");
  check(m.fake.in_opens >= 1, "the wishes opened it at least once");
  check(m.stop(), "shutdown");
}

// ───────────────────────────────────────────── the room output ─────────────────────────────────────────────
void t_out() {
  std::printf("== room output\n");
  FakeSce fake;
  Ps4Audout api(fake.fns());
  std::atomic<int> n{0};
  // slot content: left channel = a running frame counter (1, 2, 3 ...), right = -counter; zeros are a silent grain
  vo::OutputOwner own(api, [&](int16_t* st, uint32_t frames, int rate) {
    if (rate != 48000) return;
    for (uint32_t i = 0; i < frames; ++i) {
      const int c = ++n;
      st[2 * i] = int16_t(c % 30000 + 1);
      st[2 * i + 1] = int16_t(-(c % 30000 + 1));
    }
  });
  std::thread th([&] { own.run(); });
  fake.out_refuse_open = true;
  own.set_want_open(true);
  check(wait_for([&] { return own.state().errors >= 1; }, 2000), "an open the console refuses: error counted");
  check(!own.state().open, "not open");
  fake.out_refuse_open = false;
  check(wait_for([&] { return own.state().open; }, 6000), "retried (3 s): open");
  check(own.state().rate == 48000 && own.state().channels == 2, "48000 Hz stereo");
  check(fake.out_volume_calls >= 1, "the port volume was set to 0 dB once (the heard series)");
  sleep_ms(1500);
  const std::vector<int16_t> rec = fake.out_recorded();
  check(rec.size() >= size_t(48000 * 2 * 1.2), "about 1.5 s of grains played (" + std::to_string(rec.size() / 2) + " frames)");
  // continuity: after the first non-zero frame, left values rise by exactly 1 per frame; a silent grain may interrupt (zeros)
  size_t i = 0;
  while (i + 1 < rec.size() && rec[i] == 0) i += 2;
  size_t breaks = 0, zeros = 0, frames = 0;
  int prev = 0;
  for (; i + 1 < rec.size(); i += 2) {
    const int l = rec[i], r = rec[i + 1];
    ++frames;
    if (l == 0 && r == 0) {
      ++zeros;
      continue;
    }
    if (r != -l) ++breaks;
    if (prev != 0 && l != 1 && l != prev + 1) ++breaks;
    prev = l;
  }
  check(breaks == 0, "no sample skipped or repeated across the 960 -> 1024 re-blocking (" + std::to_string(frames) + " frames, " + std::to_string(breaks) + " breaks)");
  check(zeros % kOutGrain == 0 || zeros < 4 * kOutGrain, "silence only as whole grains (" + std::to_string(zeros) + " zero frames)");
  check(own.state().errors == 1, "no further error while playing");
  // the device fails while playing
  fake.out_fail_output = true;
  check(wait_for([&] { return !own.state().open; }, 2000), "an output that fails closes the room output");
  check(fake.out_closes + (port_keep() ? 1 : 0) == fake.out_opens, port_keep() ? "the failed port is closed at the next open" : "every open closed");
  fake.out_fail_output = false;
  check(wait_for([&] { return own.state().open; }, 6000), "opened again after the retry wait");
  own.set_want_open(false);
  check(wait_for([&] { return !own.state().open; }, 2000), "wanting it no more closes it");
  own.request_shutdown();
  check(wait_for([&] { return own.shut_down(); }, 2000), "shutdown");
  th.join();
}

void t_spawn() {
  std::printf("== spawn\n");
  std::atomic<int> ran{0};
  auto h = spawn_thread("test", [&] { ran = 1; }, 256 * 1024);
  check(h != nullptr, "a thread with a 256 KB stack is created");
  if (h) h->join();
  check(ran == 1, "it ran and joined");
}

}  // namespace

int main(int argc, char** argv) {
  const bool reopen = argc > 1 && std::strcmp(argv[1], "--portreopen") == 0;
  set_port_keep(!reopen);
  std::printf("mode: %s\n", reopen ? "portreopen (03.61: open / close per use)" : "ports kept (3.5 PS4-SES-PORT)");
  t_plan();
  t_spawn();
  t_happy();
  t_16k();
  t_stereo();
  t_busy();
  t_nouser();
  t_unplug();
  t_hang();
  t_silent();
  t_nomodule();
  t_cycle();
  t_out();
  std::printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
