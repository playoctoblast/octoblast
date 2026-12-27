// ps4/tests/mic_probe_test.cpp -- [3.5 PS4-MIK-1] host test of the PS4 microphone probe matrix (ps4/src/ps4_voice_dev.*): the
// selection rule on result tables, and the real probe (probe_one / run_probe / probe_start) and the capture adapter's use of its
// best against fake sceAudioIn tables (all silent, one good, two good, every open refused, a read that hangs). No device, no SDL.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ps4_voice_dev.h"

using namespace blt2::ps4voice;
namespace vc = blt2::switch_host::voice_cap;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) ++g_fail;
}

// ── the fake console: which (user, type, rate, param, grain) opens, and what it delivers ──
// Zeros: exact zeros and the "muted" silent-state bit; Zeros0: exact zeros, silent state 0; Steady: a constant source (peak
// 2717, mean ~864 on every read: the console's General(1) / type(3) on 1 Dec 2026); Voice: speech-like (loud and quiet reads)
enum class Feed { Zeros, Noise, Loud, Hang, Zeros0, Steady, Voice };
struct Rule {
  int32_t user;   // -2 = any
  uint32_t type, freq, param, grain;
  Feed feed;
};
std::vector<Rule> g_rules;
struct Open {
  Feed feed;
  uint32_t n;   // samples per read
  std::atomic<bool> closed{false};
  std::atomic<uint32_t> reads{0};
};
Open g_opens[512];
std::atomic<int> g_nopen{0}, g_live{0}, g_maxlive{0}, g_silent_calls{0};
int32_t g_last_open_user = 0;
uint32_t g_last_open_type = 99, g_last_open_freq = 0;

int32_t f_init() { return 0; }
int32_t f_open(int32_t user, uint32_t type, uint32_t, uint32_t len, uint32_t freq, uint32_t param) {
  for (const Rule& r : g_rules) {
    if ((r.user == -2 || r.user == user) && r.type == type && r.freq == freq && r.param == param && r.grain == len) {
      const int h = g_nopen++;
      g_opens[h].feed = r.feed;
      g_opens[h].n = len * (param == kParamStereo ? 2u : 1u);
      g_opens[h].closed = false;
      g_opens[h].reads = 0;
      const int l = ++g_live;
      if (l > g_maxlive) g_maxlive = l;
      g_last_open_user = user, g_last_open_type = type, g_last_open_freq = freq;
      return h;
    }
  }
  return int32_t(0x80260005u);   // a refusal code
}
int32_t f_input(int32_t h, void* dst) {
  Open& o = g_opens[h];
  if (o.feed == Feed::Hang) {
    while (!o.closed) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return int32_t(0x80260008u);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(2));   // faster than real time: the test stays short
  auto* s = static_cast<int16_t*>(dst);
  const uint32_t k = o.reads++;
  for (uint32_t i = 0; i < o.n; ++i) {
    int16_t v = 0;
    switch (o.feed) {
      case Feed::Zeros: case Feed::Zeros0: case Feed::Hang: v = 0; break;
      case Feed::Noise: v = int16_t(int(i % 7) - 3); break;
      case Feed::Loud: v = int16_t((i % 2) ? 9000 : -9000); break;
      case Feed::Steady: v = int16_t((i % 8) == 0 ? 2717 : ((i % 2) ? 600 : -600)); break;
      case Feed::Voice: v = int16_t(((i % 2) ? 1 : -1) * ((k % 3) == 0 ? 12000 : 150) * int(1 + i % 3) / 3); break;
    }
    s[i] = v;
  }
  return 0;
}
int32_t f_close(int32_t h) {
  g_opens[h].closed = true;
  --g_live;
  return 0;
}
int32_t f_silent(int32_t h) { ++g_silent_calls; return g_opens[h].feed == Feed::Zeros ? 4 : 0; }
int f_users(int32_t* out, int max) {
  const int32_t u[2] = {0x1001, 0x1002};
  int n = 0;
  for (; n < 2 && n < max; ++n) out[n] = u[n];
  return n;
}
int32_t f_user() { return 0x1001; }

SceFns fake() {
  SceFns f;
  f.in_init = f_init, f.in_open = f_open, f.in_input = f_input, f.in_close = f_close, f.in_silent_state = f_silent;
  f.login_users = f_users, f.user_id = f_user;
  return f;
}
void reset(std::vector<Rule> r) {
  g_rules = std::move(r);
  g_nopen = 0, g_live = 0, g_maxlive = 0, g_silent_calls = 0;
  probe_reset();
}
const std::vector<int32_t> kUsers = {0x1001, 0x1002};

std::vector<ProbeResult> run(std::vector<std::string>* lines = nullptr, uint32_t ms = 40) {
  return run_probe(fake(), kUsers, ms, 60000, [&](const std::string& l) {
    if (lines) lines->push_back(l);
  });
}
bool has(const std::vector<std::string>& v, const char* s) {
  for (const auto& l : v)
    if (l.find(s) != std::string::npos) return true;
  return false;
}

}  // namespace

int main() {
  // ── the matrix ──
  {
    const auto m = probe_matrix(kUsers);
    check(m.size() == 6u * 3u * 6u, "matrix: 6 types x (2 login users + system) x 6 formats = 108");
    check(m[0].type == kTypeVoiceChat && m[0].user == 0x1001 && m[0].freq == 16000 && m[0].channels == 1 && m[0].grain == 256,
          "matrix: the first try is today's plan (login user, VoiceChat, 16 kHz mono, grain 256)");
    const auto m0 = probe_matrix({});
    check(m0.size() == 36u && m0[0].user == kUserSystem, "matrix: no login user -> the system user only (36)");
    const auto md = probe_matrix({-1, 0x1001, 0x1001, kUserSystem});
    check(md.size() == 6u * 2u * 6u, "matrix: -1, duplicates and the system user in the list are not doubled");
  }
  // ── the selection rule on tables ──
  {
    auto mk = [](int32_t open_rc, uint32_t reads, uint64_t samples, uint64_t nz, int32_t peak, int32_t in_rc = 0) {
      ProbeResult r;
      r.open_rc = open_rc, r.reads = reads, r.samples = samples, r.nonzero = nz, r.peak = peak, r.input_rc = in_rc;
      return r;
    };
    check(pick_best({}) == -1, "pick: empty table -> none");
    check(pick_best({mk(-5, 0, 0, 0, 0), mk(-5, 0, 0, 0, 0)}) == -1, "pick: every open refused -> none");
    // [PS4-CIZIM-2] mk() is VoiceChat(0), system user, silent state n/a; the rule of pick_best (ps4_voice_dev.h)
    std::string why;
    check(pick_best({mk(1, 10, 2560, 0, 0), mk(2, 10, 2560, 0, 0)}, &why) == 0 && why == "voicechat (only exact zeros)",
          "pick: VoiceChat opens with exact zeros and nothing else -> VoiceChat stays the choice (the earliest)");
    check(pick_best({mk(1, 10, 2560, 0, 0), mk(2, 10, 2560, 2000, 300)}) == 1, "pick: VoiceChat with signal beats VoiceChat with zeros");
    auto voice = [&](int32_t open_rc, int32_t peak) {   // speech-like: mean a small part of the peak, reads differ
      ProbeResult r = mk(open_rc, 10, 2560, 2500, peak);
      r.mean_abs = uint32_t(peak / 20), r.read_mean_min = 20, r.read_mean_max = uint32_t(peak / 5);
      return r;
    };
    check(pick_best({voice(1, 300), voice(2, 9000), voice(3, 9000)}) == 1, "pick: two VoiceChat with voice -> the higher peak; a tie keeps the earlier");
    check(pick_best({mk(1, 10, 2560, 10, 300)}, &why) == 0 && why == "voicechat (weak)",
          "pick: VoiceChat under 1 % non-zero is not 'signal' but still the headset's own input");
    check(pick_best({mk(1, 10, 2560, 2560, 900, int32_t(0x80260008u))}) == -1, "pick: a read error disqualifies");
    check(pick_best({mk(1, 0, 0, 0, 0)}) == -1, "pick: opened, no read came back -> none");
    auto typed = [](ProbeResult r, uint32_t type, int32_t user, int32_t silent = -1) {
      r.c.type = type, r.c.user = user, r.silent_state = silent;
      return r;
    };
    auto steady = [&](int32_t open_rc) {   // the console's constant source: peak 2717, mean 866, the same on every read
      ProbeResult r = mk(open_rc, 10, 2560, 2560, 2717);
      r.mean_abs = 866, r.read_mean_min = 860, r.read_mean_max = 872;
      return r;
    };
    check(steady(1).steady() && !steady(1).voice() && steady(1).signal(), "steady: peak 2717 / mean 866 with equal reads is 'steady', not voice");
    check(voice(1, 9000).voice() && !voice(1, 9000).steady(), "steady: speech-like reads are voice");
    {   // console 1 Dec, a start without talking: VoiceChat noise floor, General and type(3) the constant source -> VoiceChat
      ProbeResult vcq = mk(1, 10, 2560, 2000, 40);
      vcq.mean_abs = 12, vcq.read_mean_min = 11, vcq.read_mean_max = 13;
      const int b = pick_best({typed(vcq, kTypeVoiceChat, 0x1001, 0), typed(steady(2), kTypeGeneral, kUserSystem, 0), typed(steady(3), 3, kUserSystem, 0)}, &why);
      check(b == 0 && why == "voicechat", "console no-talk start: VoiceChat(0) chosen, not the louder steady type(3) / General(1)");
    }
    {   // console: type(2)/(3) small, VoiceChat has the voice -> VoiceChat
      const int b = pick_best({typed(mk(5, 10, 2560, 2500, 82), 2, 0x1001, 0), typed(voice(1, 29715), kTypeVoiceChat, 0x1001, 0),
                               typed(mk(6, 10, 2560, 2500, 173), 3, 0x1001, 0)});
      check(b == 1, "console: VoiceChat(0) with the voice wins over type(2) / type(3)");
    }
    check(pick_best({typed(steady(1), 3, kUserSystem, 0), typed(voice(2, 20000), 4, kUserSystem, 0), typed(voice(3, 20000), 5, kUserSystem, 0),
                     typed(voice(4, 20000), 2, kUserSystem, 0)}) == -1,
          "pick: the undocumented types 2..5 are never chosen, whatever they deliver");
    check(pick_best({typed(mk(-5, 0, 0, 0, 0), kTypeVoiceChat, 0x1001), typed(steady(2), kTypeGeneral, kUserSystem, 0)}, &why) == 1 &&
              why == "general, steady (VoiceChat did not open)",
          "pick: VoiceChat cannot open -> General(1), even a steady one (logged as steady)");
    check(pick_best({typed(mk(1, 10, 2560, 0, 0), kTypeVoiceChat, 0x1001, 0), typed(voice(2, 9000), kTypeGeneral, kUserSystem, 0)}) == 1,
          "pick: VoiceChat opens but gives only exact zeros, General has varying sound -> General");
    check(pick_best({typed(mk(1, 10, 2560, 0, 0), kTypeVoiceChat, 0x1001, 0), typed(steady(2), kTypeGeneral, kUserSystem, 0)}) == 0,
          "pick: VoiceChat exact zeros, General only steady -> VoiceChat stays (steady is no proof of a microphone)");
    check(pick_best({typed(voice(1, 9000), kTypeVoiceChat, 0x1001, 4), typed(voice(2, 3000), kTypeGeneral, kUserSystem, 0)}) == 1,
          "pick: VoiceChat in a silent state (muted bit) is not usable -> General");
    check(pick_best({typed(voice(1, 3000), kTypeVoiceChat, 0x1001, 0), typed(voice(2, 20000), kTypeVoiceChat, 0x1002, 0)}) == 0,
          "pick: two login users -> the FIRST login user's headset, even when the second is louder");
  }
  // ── the real probe against fake tables ──
  {   // all silent: today's combination opens and gives zeros
    reset({{-2, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Zeros}});
    std::vector<std::string> lines;
    const auto r = run(&lines);
    check(pick_best(r) == -1, "probe all silent: no best");
    check(has(lines, "mic probe: BEST none"), "probe all silent: the summary says BEST none");
    check(has(lines, "silent_state=0x4"), "probe all silent: the silent state is logged (raw value)");
    check(g_maxlive == 1 && g_live == 0, "probe all silent: one device at a time, every open closed");
    bool leak = false;
    for (const auto& l : lines) leak |= l.find("4097") != std::string::npos || l.find("1001") != std::string::npos;
    check(!leak, "probe: no user id number in any line (places only: login0, login1, system)");
  }
  {   // one good: General, system user, 48 kHz stereo 1024
    reset({{-2, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Zeros}, {kUserSystem, kTypeGeneral, 48000, kParamStereo, 1024, Feed::Noise}});
    std::vector<std::string> lines;
    const auto r = run(&lines);
    const int b = pick_best(r);
    check(b >= 0 && r[size_t(b)].c.type == kTypeGeneral && r[size_t(b)].c.user == kUserSystem && r[size_t(b)].c.freq == 48000 &&
              r[size_t(b)].c.channels == 2 && r[size_t(b)].c.grain == 1024,
          "probe one good: that one is the best");
    check(has(lines, "mic probe: BEST user=system type=General(1) rate=48000 ch=2 grain=1024"), "probe one good: the summary line names it");
  }
  {   // [PS4-CIZIM-2] VoiceChat with anything beats a louder General
    reset({{0x1002, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Noise}, {0x1001, kTypeGeneral, 16000, kParamMono, 256, Feed::Loud}});
    const auto r = run();
    const int b = pick_best(r);
    check(b >= 0 && r[size_t(b)].c.user == 0x1002 && r[size_t(b)].c.type == kTypeVoiceChat, "probe two good: VoiceChat(0) wins over a louder General(1)");
  }
  {   // [PS4-CIZIM-2] the console's no-talk start on fake devices: a steady type(3) and General, a quiet VoiceChat
    reset({{0x1001, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Noise}, {kUserSystem, kTypeGeneral, 48000, kParamMono, 1024, Feed::Steady},
           {kUserSystem, 3, 48000, kParamMono, 1024, Feed::Steady}});
    std::vector<std::string> lines;
    const auto r = run(&lines, 100);
    const int b = pick_best(r);
    check(b >= 0 && r[size_t(b)].c.type == kTypeVoiceChat && r[size_t(b)].c.user == 0x1001, "probe no-talk: VoiceChat(0) of login0 chosen");
    check(has(lines, "type=type(3) rate=48000 ch=1 grain=1024 open ok") && has(lines, "=> steady"),
          "probe no-talk: type(3) stays in the log, marked steady");
    check(has(lines, "rule=voicechat"), "probe no-talk: the summary names the rule");
  }
  {   // [PS4-CIZIM-2] speech on General while VoiceChat is refused: SIGNAL in the log
    reset({{kUserSystem, kTypeGeneral, 16000, kParamMono, 256, Feed::Voice}});
    std::vector<std::string> lines;
    const auto r = run(&lines, 100);
    const int b = pick_best(r);
    check(b >= 0 && r[size_t(b)].voice() && has(lines, "=> SIGNAL") && has(lines, "rule=general (VoiceChat did not open)"),
          "probe voice: varying sound is SIGNAL, General chosen when VoiceChat cannot open");
  }
  {   // [PS4-CIZIM-2] the quick matrix of the push-to-talk re-probe
    const auto q = probe_matrix(kUsers, true);
    bool only01 = true;
    for (const auto& c : q) only01 &= c.type <= kTypeGeneral && c.channels == 1;
    check(q.size() == 2u * 3u * 2u && only01, "quick matrix: VoiceChat and General only, 16 kHz/256 and 48 kHz/1024 mono (12)");
  }
  {   // every open refused
    reset({});
    std::vector<std::string> lines;
    const auto r = run(&lines);
    check(pick_best(r) == -1 && g_nopen == 0, "probe open fails: no best, nothing opened");
    int refusal_lines = 0;
    for (const auto& l : lines) refusal_lines += l.find("open rc=") != std::string::npos;
    check(refusal_lines == 1, "probe open fails: the same refusal code is logged once, then only counted");
  }
  {   // a read that hangs: given up, the probe goes on, the device is closed
    reset({{-2, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Hang}, {kUserSystem, kTypeGeneral, 16000, kParamMono, 256, Feed::Noise}});
    const auto t0 = std::chrono::steady_clock::now();
    const auto r = run();
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const int b = pick_best(r);
    check(b >= 0 && r[size_t(b)].c.type == kTypeGeneral, "probe hang: the hung combination is skipped, the good one wins");
    bool timeout_seen = false;
    for (const auto& x : r) timeout_seen |= x.input_rc == kRcProbeTimeout;
    check(timeout_seen && s < 15.0, "probe hang: each hung read is given up after ~1 s (" + std::to_string(s) + " s)");
  }
  // ── probe_start and the capture adapter ──
  {
    reset({{-2, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Zeros}, {kUserSystem, kTypeGeneral, 48000, kParamMono, 1024, Feed::Noise}});
    Ps4Audin a(fake());
    a.mgr_open();
    check(probe_start(fake(), "test", nullptr, 40, 20000), "start: the probe runs");
    check(!probe_start(fake(), "test", nullptr, 40, 20000), "start: a second start while one runs is refused");
    vc::DevInfo info;
    const uint32_t rc = a.open(kMicNames[0], 48000, 0x20000, &info);
    check(rc == kRcProbeBusy, "capture: open while the probe runs -> busy");
    for (int i = 0; i < 2000 && probe_state().running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const ProbeState ps = probe_state();
    check(ps.done && ps.have_best && ps.best.type == kTypeGeneral && ps.best.freq == 48000, "start: the state holds the best");
    std::vector<std::string> names;
    a.list(true, &names);   // a new generation after the busy refusal
    const uint32_t rc2 = a.open(names[0], 48000, 0x20000, &info);
    check(rc2 == 0 && info.rate == 48000 && info.channels == 1 && g_last_open_type == kTypeGeneral && g_last_open_user == kUserSystem,
          "capture: the headset candidate opens the probe's best (General, system user, 48 kHz mono)");
    a.close();
    // a later probe that finds nothing keeps the earlier best
    g_rules = {{-2, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Zeros}};
    check(probe_start(fake(), "test again", nullptr, 40, 20000), "restart: runs");
    for (int i = 0; i < 2000 && probe_state().running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(probe_state().have_best && probe_state().best.type == kTypeGeneral && probe_state().runs == 2, "restart: an empty run keeps the earlier best");
  }
  {   // no best: today's plan (the fallback)
    reset({{0x1001, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Zeros}});
    Ps4Audin a(fake());
    a.mgr_open();
    vc::DevInfo info;
    uint32_t rc = 1;
    for (const auto& t : {std::pair<uint32_t, uint32_t>{48000, 0x20000}, {48000, 2}, {48000, 1}, {0, 0}}) {
      rc = a.open(kMicNames[0], t.first, t.second, &info);
      if (rc == 0) break;
    }
    check(rc == 0 && info.rate == 16000 && g_last_open_type == kTypeVoiceChat && g_last_open_user == 0x1001,
          "fallback: no probe result -> today's plan (login user, VoiceChat, 16 kHz)");
    a.close();
  }
  {   // [PS4-CIZIM-2] push-to-talk: the chosen input gives only exact zeros for 2 s -> one quick re-probe, then General
    reset({{0x1001, kTypeVoiceChat, 16000, kParamMono, 256, Feed::Zeros0}, {kUserSystem, kTypeGeneral, 48000, kParamMono, 1024, Feed::Zeros0}});
    std::vector<std::string> lines;
    std::mutex lmu;
    auto logf = [&](const std::string& l) {
      std::lock_guard<std::mutex> g(lmu);
      lines.push_back(l);
    };
    check(probe_start(fake(), "start", logf, 40, 20000), "ptt: first probe runs");
    for (int i = 0; i < 2000 && probe_state().running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(probe_state().have_best && probe_state().best.type == kTypeVoiceChat, "ptt: first probe chose VoiceChat (only exact zeros anywhere)");
    Ps4Audin a(fake());
    a.mgr_open();
    vc::DevInfo info;
    check(a.open(kMicNames[0], 48000, 0x20000, &info) == 0 && g_last_open_type == kTypeVoiceChat, "ptt: capture opens VoiceChat");
    a.start();
    for (int s = 0; s < 64; ++s) a.append(s % vc::kSlots, 640);
    int slots[8];
    size_t bytes[8];
    int n = 0;
    uint32_t rc = 0;
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(1500)) {
      rc = a.released(slots, bytes, 8, &n);
      if (rc != 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    check(rc == 0, "ptt: no re-probe before 2 s");
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(3500)) {
      rc = a.released(slots, bytes, 8, &n);
      if (rc != 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    check(rc == kRcReprobe, "ptt: 2 s of exact zeros -> the capture closes for a re-probe");
    a.close();
    g_rules[1].feed = Feed::Voice;   // the owner now talks; General carries it
    std::vector<std::string> names;
    a.list(true, &names);
    check(a.open(names[0], 48000, 0x20000, &info) == kRcProbeBusy, "ptt: the next open starts the quick re-probe (busy)");
    for (int i = 0; i < 2000 && probe_state().running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    {
      std::lock_guard<std::mutex> g(lmu);
      check(has(lines, "push-to-talk: 2 s of exact zeros") && has(lines, "12 combinations"), "ptt: the re-probe is logged, quick matrix");
    }
    a.list(true, &names);
    check(a.open(names[0], 48000, 0x20000, &info) == 0 && g_last_open_type == kTypeGeneral, "ptt: after the re-probe the capture opens General");
    a.start();
    const auto t1 = std::chrono::steady_clock::now();
    rc = 0;
    while (std::chrono::steady_clock::now() - t1 < std::chrono::milliseconds(2600)) {
      rc = a.released(slots, bytes, 8, &n);
      if (rc != 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    check(rc == 0, "ptt: General delivers sound, no second re-probe");
    a.close();
    // once per program start: zeros again do not re-probe a second time
    g_rules = {{-2, kTypeGeneral, 48000, kParamMono, 1024, Feed::Zeros0}};
    a.list(true, &names);
    a.open(names[0], 48000, 0x20000, &info);
    a.start();
    const auto t2 = std::chrono::steady_clock::now();
    rc = 0;
    while (std::chrono::steady_clock::now() - t2 < std::chrono::milliseconds(2600)) {
      rc = a.released(slots, bytes, 8, &n);
      if (rc != 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    check(rc == 0 && probe_state().reprobe_used, "ptt: the re-probe runs once per program start");
    a.close();
  }
  std::printf("mic_probe_test: %s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
