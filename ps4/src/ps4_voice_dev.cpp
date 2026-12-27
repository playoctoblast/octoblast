// ps4/src/ps4_voice_dev.cpp -- see ps4_voice_dev.h (3.5 PS4-11). Portable C++17 (pthread, std::mutex): the console's calls arrive as
// function pointers, so the same code runs in the eboot, in the Mac desk twin and in the host tests.
#include "ps4_voice_dev.h"

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace blt2::ps4voice {

namespace vc = blt2::switch_host::voice_cap;
namespace vo = blt2::switch_host::voice_out;

namespace {
std::mutex g_fns_mu;
SceFns g_fns;

uint64_t steady_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint32_t rc_u(int32_t rc) { return uint32_t(rc); }

constexpr auto kHelperJoinWait = std::chrono::milliseconds(250);   // how long close() waits for a helper inside a console call
}  // namespace

void set_fns(const SceFns& f) {
  std::lock_guard<std::mutex> g(g_fns_mu);
  g_fns = f;
}
SceFns fns() {
  std::lock_guard<std::mutex> g(g_fns_mu);
  return g_fns;
}

// ───────────────────────────────────────────── threads ─────────────────────────────────────────────

namespace {
struct PthreadHandle final : voice::ThreadHandle {
  pthread_t t{};
  bool live = false;
  std::function<void()> body;
  static void* entry(void* p) {
    auto* self = static_cast<PthreadHandle*>(p);
    self->body();
    return nullptr;
  }
  void join() override {
    if (live) pthread_join(t, nullptr);
    live = false;
  }
};

// a helper thread of a device that may stay inside a console call: detached, never joined, so no handle object is needed
struct Detached {
  std::function<void()> body;
  static void* entry(void* p) {
    std::unique_ptr<Detached> self(static_cast<Detached*>(p));
    self->body();
    return nullptr;
  }
};

// One attribute object per kind and process, never destroyed (pthread_attr_destroy is not in the PS4's import list; lan_host_switch.cpp
// does the same); the size is set again before each create. pthread_attr_setdetachstate is an import of the console-proven set.
bool create_thread(pthread_t* t, void* (*entry)(void*), void* arg, size_t stack, int* rs_out, bool detached) {
  static std::mutex mu;
  static pthread_attr_t attr_join, attr_detached;
  static bool join_ok = false, detached_ok = false;
  std::lock_guard<std::mutex> g(mu);
  pthread_attr_t& attr = detached ? attr_detached : attr_join;
  bool& ok = detached ? detached_ok : join_ok;
  if (!ok) {
    ok = pthread_attr_init(&attr) == 0;
    if (ok && detached) ok = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0;
  }
  const int rs = ok ? pthread_attr_setstacksize(&attr, stack) : -1;
  const int rc = pthread_create(t, rs == 0 ? &attr : nullptr, entry, arg);
  if (rs_out) *rs_out = rs;
  return rc == 0;
}
}  // namespace

std::unique_ptr<voice::ThreadHandle> spawn_thread(const char* name, std::function<void()> body, size_t stack) {
  auto h = std::make_unique<PthreadHandle>();
  h->body = std::move(body);
  int rs = 0;
  h->live = create_thread(&h->t, &PthreadHandle::entry, h.get(), stack, &rs, false);
  std::fprintf(stderr, "[blt2][ps4][voice] thread %s: pthread, stack %zu B (setstacksize rc %d), %s\n", name ? name : "?", stack, rs,
               h->live ? "created" : "NOT created");
  std::fflush(stderr);
  if (!h->live) return nullptr;
  return h;
}

namespace {
bool spawn_detached(std::function<void()> body, size_t stack) {
  auto* d = new Detached{std::move(body)};
  pthread_t t{};
  if (create_thread(&t, &Detached::entry, d, stack, nullptr, true)) return true;   // detached: nothing joins a helper
  delete d;
  return false;
}
constexpr size_t kHelperStack = 128 * 1024;
}  // namespace

// ───────────────────────────────────────────── [PS4-MIK-1] the microphone probe ─────────────────────────────────────────────

namespace {
const char* type_name(uint32_t t) {
  switch (t) {
    case 0: return "VoiceChat";
    case 1: return "General";
    case 5: return "VoiceRecognition";
    default: return "type";
  }
}

struct ProbeShared {
  std::mutex mu;
  ProbeState st;
  std::function<void(const std::string&)> log;   // [PS4-CIZIM-2] the last probe's log (the push-to-talk re-probe uses it)
};
ProbeShared& probe_shared() {
  static ProbeShared s;
  return s;
}

// the reads of one probe open, shared with its detached reader (a read that never returns must not hold the probe up)
struct ProbeRead {
  std::mutex mu;
  std::condition_variable cv;
  bool done = false, stop = false;
  int32_t rc = 0;
  uint32_t reads = 0;
  uint64_t samples = 0, nonzero = 0, sum_abs = 0;
  int32_t peak = 0;
  uint32_t read_mean_min = 0, read_mean_max = 0;
};
}  // namespace

std::vector<ProbeCombo> probe_matrix(const std::vector<int32_t>& users, bool quick) {
  std::vector<int32_t> us;
  for (int32_t u : users)
    if (u != -1 && u != kUserSystem && std::find(us.begin(), us.end(), u) == us.end()) us.push_back(u);
  us.push_back(kUserSystem);
  struct Fmt {
    uint32_t freq, param, ch, grain;
  };
  static constexpr Fmt kFmts[] = {{16000, kParamMono, 1, 256},  {16000, kParamStereo, 2, 256}, {48000, kParamMono, 1, 256},
                                  {48000, kParamStereo, 2, 256}, {48000, kParamMono, 1, 1024}, {48000, kParamStereo, 2, 1024}};
  static constexpr uint32_t kTypes[] = {kTypeVoiceChat, kTypeGeneral, 5, 2, 3, 4};
  std::vector<ProbeCombo> m;
  for (uint32_t t : kTypes)
    for (int32_t u : us)
      for (const Fmt& f : kFmts) {
        if (quick && (t > kTypeGeneral || !(f.ch == 1 && ((f.freq == 16000 && f.grain == 256) || (f.freq == 48000 && f.grain == 1024))))) continue;
        ProbeCombo c;
        c.user = u, c.type = t, c.freq = f.freq, c.param = f.param, c.channels = f.ch, c.grain = f.grain;
        m.push_back(c);
      }
  return m;
}

namespace {
// the usable results of one port type from the first user (matrix order) that has one; -1 entries none
std::vector<size_t> usable_of(const std::vector<ProbeResult>& r, uint32_t type) {
  std::vector<size_t> out;
  bool have_user = false;
  int32_t user = 0;
  for (size_t i = 0; i < r.size(); ++i) {
    if (r[i].c.type != type || !r[i].usable()) continue;
    if (!have_user) {
      have_user = true;
      user = r[i].c.user;
    }
    if (r[i].c.user == user) out.push_back(i);
  }
  return out;
}
// voice() with the highest peak (ties: the earlier); else the earliest with a signal (any_signal) or the earliest at all
int best_of(const std::vector<ProbeResult>& r, const std::vector<size_t>& idx, bool earliest_any) {
  int best = -1;
  for (size_t i : idx)
    if (r[i].voice() && (best < 0 || r[i].peak > r[size_t(best)].peak)) best = int(i);
  if (best >= 0) return best;
  for (size_t i : idx)
    if (r[i].signal()) return int(i);
  return (earliest_any && !idx.empty()) ? int(idx.front()) : -1;
}
bool any_nonzero(const std::vector<ProbeResult>& r, const std::vector<size_t>& idx) {
  for (size_t i : idx)
    if (r[i].nonzero > 0) return true;
  return false;
}
}  // namespace

int pick_best(const std::vector<ProbeResult>& r, std::string* why) {
  auto say = [&](const char* w) {
    if (why) *why = w;
  };
  const std::vector<size_t> vc = usable_of(r, kTypeVoiceChat);
  const std::vector<size_t> gen = usable_of(r, kTypeGeneral);
  if (!vc.empty() && any_nonzero(r, vc)) {
    const int b = best_of(r, vc, false);
    if (b >= 0) {
      say("voicechat");
      return b;
    }
    for (size_t i : vc)   // non-zero samples but below the signal threshold: still the headset's own input
      if (r[i].nonzero > 0) {
        say("voicechat (weak)");
        return int(i);
      }
  }
  if (vc.empty()) {
    const int b = best_of(r, gen, true);
    if (b >= 0) say(r[size_t(b)].steady() ? "general, steady (VoiceChat did not open)" : "general (VoiceChat did not open)");
    else say("none");
    return b;
  }
  // VoiceChat opened, only exact zeros
  for (size_t i : gen)
    if (r[i].voice()) {
      const int b = best_of(r, gen, false);
      say("general (VoiceChat gave only exact zeros, General had varying sound)");
      return b;
    }
  say("voicechat (only exact zeros)");
  return int(vc.front());
}

namespace {
// the user as a place, never the number (user ids are account data: they stay out of the logs we hand around)
std::string user_text(int32_t u, const std::vector<int32_t>& users) {
  if (u == kUserSystem) return "system";
  for (size_t i = 0; i < users.size(); ++i)
    if (users[i] == u) return "login" + std::to_string(i);
  return "other";
}
}  // namespace

std::string combo_text(const ProbeCombo& c) {
  char b[160];
  std::snprintf(b, sizeof b, "type=%s(%u) rate=%u ch=%u grain=%u", type_name(c.type), unsigned(c.type), unsigned(c.freq),
                unsigned(c.channels), unsigned(c.grain));
  return b;
}

std::string silent_state_text(int32_t s) {
  if (s < 0) return s == -1 ? "n/a" : "rc " + std::to_string(s);
  if (s == 0) return "0x0 (not silent)";
  // the bit names as the homebrew notes give them (UNVERIFIED on this console): the raw value is printed as well
  char b[160];
  std::snprintf(b, sizeof b, "0x%X (%s%s%s%s)", unsigned(s), (s & 1) ? "device-none " : "", (s & 2) ? "priority-low " : "",
                (s & 4) ? "user-setting/muted " : "", (s & 8) ? "unable-format " : "");
  return b;
}

std::string result_line(const ProbeResult& r, const std::vector<int32_t>& users) {
  char b[400];
  if (!r.opened()) {
    std::snprintf(b, sizeof b, "user=%s %s open rc=0x%08X", user_text(r.c.user, users).c_str(), combo_text(r.c).c_str(),
                  unsigned(r.open_rc));
  } else {
    std::snprintf(b, sizeof b, "user=%s %s open ok input rc=0x%08X reads=%u samples=%llu nonzero=%llu peak=%d mean=%u silent_state=%s => %s",
                  user_text(r.c.user, users).c_str(), combo_text(r.c).c_str(), unsigned(r.input_rc), unsigned(r.reads),
                  (unsigned long long)r.samples, (unsigned long long)r.nonzero, int(r.peak), unsigned(r.mean_abs),
                  silent_state_text(r.silent_state).c_str(), r.voice() ? "SIGNAL" : (r.steady() ? "steady" : "silent"));
  }
  return b;
}

ProbeResult probe_one(const SceFns& f, const ProbeCombo& c, uint32_t ms) {
  ProbeResult r;
  r.c = c;
  if (!f.in_ok()) {
    r.open_rc = int32_t(kRcNoDevice);
    return r;
  }
  const int32_t h = f.in_open(c.user, c.type, 0, c.grain, c.freq, c.param);
  r.open_rc = h;
  if (h < 0) return r;
  auto pr = std::make_shared<ProbeRead>();
  const uint32_t want = std::max<uint32_t>(1, uint32_t((uint64_t(c.freq) * ms / 1000 + c.grain - 1) / c.grain));
  const size_t n = size_t(c.grain) * c.channels;
  auto body = [pr, f, h, want, n] {
    std::vector<int16_t> buf(n, 0);
    for (uint32_t i = 0; i < want; ++i) {
      {
        std::lock_guard<std::mutex> g(pr->mu);
        if (pr->stop) break;
      }
      std::fill(buf.begin(), buf.end(), int16_t(0));
      const int32_t rc = f.in_input(h, buf.data());
      std::lock_guard<std::mutex> g(pr->mu);
      if (pr->stop) break;
      if (rc < 0) {
        pr->rc = rc;
        break;
      }
      ++pr->reads;
      uint64_t read_sum = 0;
      for (int16_t s : buf) {
        const int32_t a = s < 0 ? -int32_t(s) : int32_t(s);
        if (a != 0) ++pr->nonzero;
        read_sum += uint64_t(a);
        if (a > pr->peak) pr->peak = a;
      }
      pr->sum_abs += read_sum;
      pr->samples += buf.size();
      const uint32_t rm = buf.empty() ? 0u : uint32_t(read_sum / buf.size());   // [PS4-CIZIM-2] variation from read to read
      if (pr->reads == 1 || rm < pr->read_mean_min) pr->read_mean_min = rm;
      if (rm > pr->read_mean_max) pr->read_mean_max = rm;
    }
    std::lock_guard<std::mutex> g(pr->mu);
    pr->done = true;
    pr->cv.notify_all();
  };
  bool hung = false;
  if (!spawn_detached(body, kHelperStack)) {
    r.input_rc = int32_t(kRcDead);
  } else {
    std::unique_lock<std::mutex> lk(pr->mu);
    hung = !pr->cv.wait_for(lk, std::chrono::milliseconds(ms + 1000), [&] { return pr->done; });
    pr->stop = true;
    r.input_rc = hung ? kRcProbeTimeout : pr->rc;
    r.reads = pr->reads;
    r.samples = pr->samples;
    r.nonzero = pr->nonzero;
    r.peak = pr->peak;
    r.mean_abs = pr->samples ? uint32_t(pr->sum_abs / pr->samples) : 0;
    r.read_mean_min = pr->read_mean_min;
    r.read_mean_max = pr->read_mean_max;
  }
  if (f.in_silent_state) r.silent_state = f.in_silent_state(h);
  f.in_close(h);   // lets a hung read go (the reader holds its own state)
  return r;
}

std::vector<ProbeResult> run_probe(const SceFns& f, const std::vector<int32_t>& users, uint32_t ms_per_combo, uint32_t budget_ms,
                                   const std::function<void(const std::string&)>& log, bool quick) {
  std::vector<ProbeResult> out;
  const std::vector<ProbeCombo> m = probe_matrix(users, quick);
  const uint64_t t0 = steady_us();
  uint32_t refused = 0;
  int32_t refused_rc = 0;
  bool cut = false;
  for (const ProbeCombo& c : m) {
    if ((steady_us() - t0) / 1000 >= budget_ms) {
      cut = true;
      break;
    }
    ProbeResult r = probe_one(f, c, ms_per_combo);
    if (r.opened()) {
      if (log) log("mic probe: " + result_line(r, users));
    } else {
      ++refused;
      if (refused_rc != r.open_rc && log) log("mic probe: " + result_line(r, users) + " (later refusals with the same code are only counted)");
      refused_rc = r.open_rc;
    }
    out.push_back(r);
  }
  std::string why;
  const int b = pick_best(out, &why);
  uint32_t opened = 0, sig = 0, steady = 0;
  for (const ProbeResult& r : out) {
    opened += r.opened() ? 1u : 0u;
    sig += r.voice() ? 1u : 0u;
    steady += r.steady() ? 1u : 0u;
  }
  char s[700];
  if (b >= 0) {
    const ProbeResult& r = out[size_t(b)];
    std::snprintf(s, sizeof s, "mic probe: BEST user=%s %s peak=%d mean=%u nonzero=%llu/%llu rule=%s; %zu tried, %u opened, %u refused, %u with signal, %u steady%s in %.1f s",
                  user_text(r.c.user, users).c_str(), combo_text(r.c).c_str(), int(r.peak), unsigned(r.mean_abs),
                  (unsigned long long)r.nonzero, (unsigned long long)r.samples, why.c_str(), out.size(), unsigned(opened), unsigned(refused),
                  unsigned(sig), unsigned(steady), cut ? " (time budget reached)" : "", double(steady_us() - t0) / 1e6);
  } else {
    std::snprintf(s, sizeof s, "mic probe: BEST none (no VoiceChat or General input opened and read); %zu tried, %u opened, %u refused, %zu login users%s in %.1f s",
                  out.size(), unsigned(opened), unsigned(refused), users.size(), cut ? " (time budget reached)" : "",
                  double(steady_us() - t0) / 1e6);
  }
  if (log) log(s);
  return out;
}

ProbeState probe_state() {
  ProbeShared& p = probe_shared();
  std::lock_guard<std::mutex> g(p.mu);
  return p.st;
}

void probe_reset() {
  ProbeShared& p = probe_shared();
  std::lock_guard<std::mutex> g(p.mu);
  p.st = ProbeState{};
}

void probe_reprobe_allow(bool on) {
  ProbeShared& p = probe_shared();
  std::lock_guard<std::mutex> g(p.mu);
  p.st.reprobe_used = !on;
  p.st.want_reprobe = false;
}

bool probe_start(const SceFns& f, const char* why, std::function<void(const std::string&)> log, uint32_t ms_per_combo,
                 uint32_t budget_ms, bool quick) {
  if (!f.in_ok()) return false;
  ProbeShared& p = probe_shared();
  {
    std::lock_guard<std::mutex> g(p.mu);
    if (p.st.running) return false;
    if (p.st.runs >= kMaxProbeRuns) {   // [PS4-SES-PORT] every probe opens console inputs: a run has a few, never an endless series
      if (log && p.st.runs == kMaxProbeRuns) log(std::string("mic probe: not started (") + (why ? why : "-") + "): the run's probes are used");
      p.st.runs = kMaxProbeRuns + 1;   // logged once
      return false;
    }
    p.log = log;
    p.st.running = true;
    p.st.started_us = steady_us();
    ++p.st.runs;
  }
  // [PS4-SES-PORT] the microphone port held for push-to-talk would keep the probe from the device: close it first (the next
  // push-to-talk opens the probe's choice)
  release_held_mic(why ? why : "probe");
  std::vector<int32_t> users;
  if (f.login_users) {
    int32_t u[8];
    const int n = f.login_users(u, 8);
    for (int i = 0; i < n && i < 8; ++i) users.push_back(u[i]);
  }
  if (log) {
    char b[200];
    std::snprintf(b, sizeof b, "mic probe: start (%s): %zu login users, %zu combinations, %u ms each, budget %u ms, silent-state call %s",
                  why ? why : "-", users.size(), probe_matrix(users, quick).size(), unsigned(ms_per_combo), unsigned(budget_ms),
                  f.in_silent_state ? "found" : "MISSING");
    log(b);
  }
  auto body = [f, users, log, ms_per_combo, budget_ms, quick] {
    if (f.in_init) f.in_init();   // "already initialised" is fine
    const std::vector<ProbeResult> r = run_probe(f, users, ms_per_combo, budget_ms, log, quick);
    const int b = pick_best(r);
    ProbeShared& ps = probe_shared();
    std::lock_guard<std::mutex> g(ps.mu);
    ps.st.running = false;
    ps.st.done = true;
    ps.st.tried = uint32_t(r.size());
    ps.st.opened = ps.st.with_signal = 0;
    for (const ProbeResult& x : r) {
      ps.st.opened += x.opened() ? 1u : 0u;
      ps.st.with_signal += x.voice() ? 1u : 0u;
    }
    // a later probe that finds nothing keeps an earlier best (the headset may be quiet now, the earlier signal was real)
    if (b >= 0) {
      ps.st.have_best = true;
      ps.st.best_voice = r[size_t(b)].voice();
      ps.st.best = r[size_t(b)].c;
      ps.st.best_r = r[size_t(b)];
    }
  };
  if (!spawn_detached(body, kHelperStack)) {
    std::lock_guard<std::mutex> g(p.mu);
    p.st.running = false;
    return false;
  }
  return true;
}

// ───────────────────────────────────────────── the plan of one open ─────────────────────────────────────────────

InPlan plan_for(const std::string& full_name, uint32_t rate, uint32_t channels) {
  InPlan p;
  const std::string name = full_name.substr(0, full_name.find('#'));   // list() adds "#<generation>" after a failed round
  if (name == kMicNames[0]) {          // the headset microphone of the user
    p.type = kTypeVoiceChat;
    p.user_bound = true;
  } else if (name == kMicNames[1]) {   // any other microphone, as the system
    p.type = kTypeGeneral;
    p.user = kUserSystem;
  } else if (name == kMicNames[2]) {
    p.type = kTypeGeneral;
    p.user_bound = true;
  } else {
    return p;
  }
  if (rate == 48000 && channels == 2) {
    p.freq = 48000, p.param = kParamStereo, p.channels = 2, p.grain = 1024;
  } else if (rate == 48000) {           // 0x20000 (libnx's own parameters, which this owner tries first) and 1: mono
    p.freq = 48000, p.param = kParamMono, p.channels = 1, p.grain = 1024;
  } else if (rate == 0) {               // the owner's last try: the voice-chat rate
    p.freq = 16000, p.param = kParamMono, p.channels = 1, p.grain = 256;
  } else {
    return p;
  }
  p.ok = true;
  return p;
}

// ───────────────────────────────────────────── [PS4-SES-PORT] port bookkeeping ─────────────────────────────────────────────

namespace {
struct PortCounter {
  std::atomic<uint32_t> opens{0}, open_fails{0}, closes{0}, reuses{0};
  std::atomic<int32_t> handle{-1}, last_rc{0};
};
PortCounter g_cnt[2];
std::atomic<bool> g_keep{true};
std::atomic<bool> g_mic_unavailable{false};
std::mutex g_hold_mu;          // g_holder
Ps4Audin* g_holder = nullptr;  // the microphone adapter of the process (a probe closes its port)

PortCounter& cnt(PortKind k) { return g_cnt[int(k)]; }

void plog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void plog(const char* fmt, ...) {
  char b[600];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  std::fprintf(stderr, "[blt2][ps4][voice] %s\n", b);
  std::fflush(stderr);
}
}  // namespace

PortStats port_stats(PortKind k) {
  PortCounter& c = cnt(k);
  PortStats s;
  s.opens = c.opens.load();
  s.open_fails = c.open_fails.load();
  s.closes = c.closes.load();
  s.reuses = c.reuses.load();
  s.handle = c.handle.load();
  s.last_rc = c.last_rc.load();
  return s;
}

void port_stats_reset() {
  for (PortCounter& c : g_cnt) {
    c.opens = 0, c.open_fails = 0, c.closes = 0, c.reuses = 0;
    c.handle = -1, c.last_rc = 0;
  }
  g_mic_unavailable = false;
}

void set_port_keep(bool on) { g_keep = on; }
bool port_keep() { return g_keep.load(); }
bool mic_unavailable() { return g_mic_unavailable.load(); }

uint64_t next_backoff_us(uint64_t cur_us) {
  if (cur_us == 0) return 2'000'000;
  return std::min<uint64_t>(cur_us * 2, 60'000'000);
}

std::string port_stats_line() {
  char b[400];
  const PortStats m = port_stats(PortKind::Mic), o = port_stats(PortKind::RoomOut);
  std::snprintf(b, sizeof b,
                "ports (%s): mic opens=%u closes=%u refused=%u reuses=%u held=0x%X last_rc=0x%08X%s; room-out opens=%u closes=%u "
                "refused=%u reuses=%u held=0x%X last_rc=0x%08X",
                port_keep() ? "kept" : "PORTREOPEN", unsigned(m.opens), unsigned(m.closes), unsigned(m.open_fails), unsigned(m.reuses),
                unsigned(m.handle), unsigned(m.last_rc), mic_unavailable() ? " UNAVAILABLE" : "", unsigned(o.opens), unsigned(o.closes),
                unsigned(o.open_fails), unsigned(o.reuses), unsigned(o.handle), unsigned(o.last_rc));
  return b;
}

// ───────────────────────────────────────────── the microphone ─────────────────────────────────────────────

// one logical device of the owner (open .. close); the console port below outlives it
struct Ps4Audin::Dev {
  InPlan plan;
  std::shared_ptr<Sync> sync;
  std::mutex mu;                       // everything below
  bool stop = false, dead = false, closed = false, started = false;
  int32_t dead_rc = 0;
  std::deque<std::pair<int, size_t>> queued;     // appended slots (slot, bytes wanted)
  std::deque<std::pair<int, size_t>> released;   // filled slots
  std::deque<int16_t> fifo;                      // device samples not yet in a slot (interleaved)
  uint64_t grains = 0, overruns = 0;
  uint64_t start_us = 0;                         // [PS4-CIZIM-2] when start() ran (push-to-talk opened the capture)
  bool heard = false;                            // [PS4-CIZIM-2] a read delivered a non-zero sample since start()
  std::vector<uint8_t> slots;                    // kSlots * kSlotBytes

  void note_release() {
    std::lock_guard<std::mutex> g(sync->mu);
    sync->pending = true;
    sync->cv.notify_all();
  }
};

// [PS4-SES-PORT] the console input: opened once, drained by its reader until it is closed (probe, failed read, exit)
struct Ps4Audin::Port {
  SceFns f;
  int32_t handle = -1;
  InPlan plan;
  std::string name;                    // the candidate it was opened for (no "#<generation>")
  std::mutex mu;                       // everything below
  std::condition_variable cv;
  std::shared_ptr<Dev> cur;            // the owner's logical device (null: the samples are dropped)
  bool quit = false, in_read = false, reader_done = false, dead = false;
  int32_t dead_rc = 0;
  uint64_t grains = 0, dropped = 0;
};

namespace {
// the reader: one blocking sceAudioInInput after the other for the life of the port. While the owner has a started logical device
// the grains are re-blocked into its slots; otherwise they are dropped (push-to-talk gates in software).
void reader_main(std::shared_ptr<Ps4Audin::Port> p) {
  std::vector<int16_t> grain(size_t(p->plan.grain) * p->plan.channels, 0);
  for (;;) {
    {
      std::lock_guard<std::mutex> g(p->mu);
      if (p->quit) break;
      p->in_read = true;
    }
    const int32_t rc = p->f.in_input(p->handle, grain.data());   // blocks one grain; nobody waits for it
    std::shared_ptr<Ps4Audin::Dev> d;
    {
      std::lock_guard<std::mutex> g(p->mu);
      p->in_read = false;
      p->cv.notify_all();
      if (p->quit) break;
      if (rc < 0) {
        p->dead = true;
        p->dead_rc = rc;
      } else {
        ++p->grains;
      }
      d = p->cur;
    }
    if (rc < 0) {   // unplugged / failed: the owner sees released()'s error and closes; the next open closes this port
      if (d) {
        {
          std::lock_guard<std::mutex> g(d->mu);
          d->dead = true;
          d->dead_rc = rc;
        }
        d->note_release();
      }
      plog("microphone port 0x%X: read failed 0x%08X (it is closed and opened again on the next push-to-talk)", unsigned(p->handle),
           unsigned(rc));
      break;
    }
    bool made = false;
    if (d) {
      std::lock_guard<std::mutex> g(d->mu);
      if (d->started && !d->stop && !d->closed) {
        ++d->grains;
        if (!d->heard)
          for (int16_t s : grain)
            if (s != 0) {
              d->heard = true;
              break;
            }
        d->fifo.insert(d->fifo.end(), grain.begin(), grain.end());
        // the owner's slots are 20 ms; the console's grains are not: cut the stream into slots
        while (!d->queued.empty()) {
          const auto [slot, bytes] = d->queued.front();
          const size_t n = std::min<size_t>(bytes, vc::kSlotBytes) / sizeof(int16_t);
          if (n == 0) {
            d->queued.pop_front();
            continue;
          }
          if (d->fifo.size() < n) break;
          int16_t* dst = reinterpret_cast<int16_t*>(d->slots.data() + size_t(slot) * vc::kSlotBytes);
          std::copy(d->fifo.begin(), d->fifo.begin() + std::ptrdiff_t(n), dst);
          d->fifo.erase(d->fifo.begin(), d->fifo.begin() + std::ptrdiff_t(n));
          d->queued.pop_front();
          d->released.emplace_back(slot, n * sizeof(int16_t));
          made = true;
        }
        // the owner has no slot to fill (it is late): keep about 3 slots (60 ms) of the newest sound, drop the older
        const size_t keep = size_t(d->plan.freq / 50u) * d->plan.channels * 3;
        if (d->queued.empty() && d->fifo.size() > keep) {
          d->fifo.erase(d->fifo.begin(), d->fifo.end() - std::ptrdiff_t(keep));
          ++d->overruns;
        }
      } else {
        d.reset();
      }
    }
    if (!d) {
      std::lock_guard<std::mutex> g(p->mu);
      ++p->dropped;
    }
    if (made) d->note_release();
  }
  std::lock_guard<std::mutex> g(p->mu);
  p->reader_done = true;
  p->cv.notify_all();
}

// closes a port: first the reader leaves sceAudioInInput (it starts no new read once quit is set; one grain is 16 to 21 ms), then
// sceAudioInClose. A read that never returns is given 250 ms, then the close lets it go (the 3.5 PS4-11 order, logged).
void close_in_port(const std::shared_ptr<Ps4Audin::Port>& p, const char* why) {
  std::shared_ptr<Ps4Audin::Dev> d;
  bool waited_out = true;
  {
    std::unique_lock<std::mutex> lk(p->mu);
    p->quit = true;
    d = std::move(p->cur);
    p->cur.reset();
    waited_out = p->cv.wait_for(lk, kHelperJoinWait, [&] { return !p->in_read || p->reader_done; });
  }
  if (d) {
    {
      std::lock_guard<std::mutex> g(d->mu);
      if (!d->closed && !d->dead) {
        d->dead = true;
        d->dead_rc = int32_t(kRcProbeBusy);
      }
    }
    d->note_release();
  }
  const int32_t rc = p->f.in_close(p->handle);
  PortCounter& c = cnt(PortKind::Mic);
  ++c.closes;
  c.handle = -1;
  uint64_t grains = 0, dropped = 0;
  {
    std::lock_guard<std::mutex> g(p->mu);
    grains = p->grains;
    dropped = p->dropped;
  }
  plog("microphone port CLOSE handle 0x%X rc=0x%08X (%s; %llu grains read, %llu dropped outside push-to-talk; closes %u)%s",
       unsigned(p->handle), unsigned(rc), why ? why : "-", (unsigned long long)grains, (unsigned long long)dropped, unsigned(c.closes.load()),
       waited_out ? "" : "; the reader was still inside sceAudioInInput after 250 ms");
}
}  // namespace

Ps4Audin::Ps4Audin(const SceFns& f) : f_(f), sync_(std::make_shared<Sync>()) {
  std::lock_guard<std::mutex> g(g_hold_mu);
  g_holder = this;
}

Ps4Audin::~Ps4Audin() {
  {
    std::lock_guard<std::mutex> g(g_hold_mu);
    if (g_holder == this) g_holder = nullptr;
  }
  close();
  release_port("exit");
}

bool Ps4Audin::release_port(const char* why) {
  std::shared_ptr<Port> p;
  {
    std::lock_guard<std::mutex> g(port_mu_);
    p = std::move(port_);
    port_.reset();
  }
  if (!p) return false;
  close_in_port(p, why);
  return true;
}

bool release_held_mic(const char* why) {
  std::lock_guard<std::mutex> g(g_hold_mu);
  if (!g_holder) return false;
  {
    std::lock_guard<std::mutex> g2(g_holder->port_mu_);
    if (!g_holder->port_) return false;
    if (port_keep() && g_holder->console_opens_ >= kMicPortOpenCap) {   // a new open would not be allowed: keep the working port
      plog("microphone port kept for the probe (%s): the run's %u console opens are used", why ? why : "-", unsigned(kMicPortOpenCap));
      return false;
    }
  }
  return g_holder->release_port(why);
}

uint32_t Ps4Audin::mgr_open() {
  if (!f_.in_ok()) return kRcNoDevice;
  if (!inited_) {
    inited_ = true;
    const int32_t rc = f_.in_init ? f_.in_init() : 0;
    // an "already initialised" answer is as good as success: the open below says whether it works
    std::fprintf(stderr, "[blt2][ps4][voice] sceAudioInInit -> 0x%08X\n", unsigned(rc));
  }
  return 0;
}

// The three candidates are the same on every call, so the owner would keep a candidate that failed with every parameter set
// "unusable" for as long as it stays listed (voice_capture_owner.h: unusable until it leaves the list; on the Switch a plugged-in
// device changes the list, here nothing does). A headset plugged in AFTER the first failed round, or a busy microphone that
// is free again, must be found by the retry: so after a round in which an open failed, the next list carries the names with a
// "#<generation>" suffix (plan_for strips it): to the owner they are new devices and are tried again.
// [PS4-SES-PORT] list() also starts a round of the refusal backoff: a round in which the console refused every open moves the
// next console try 2, 4, 8 ... 60 s ahead (one log line per refused round); until then open() answers with the last code.
uint32_t Ps4Audin::list(bool, std::vector<std::string>* names) {
  if (!f_.in_ok()) return kRcNoDevice;
  if (open_failed_) {
    open_failed_ = false;
    ++generation_;
  }
  const uint64_t now = steady_us();
  if (round_live_ && round_refusals_ > 0) {
    backoff_us_ = next_backoff_us(backoff_us_);
    next_try_us_ = now + backoff_us_;
    ++refused_rounds_;
    g_mic_unavailable = true;
    plog("microphone open REFUSED: %u console tries, rc=0x%08X; next try in %u s (refused rounds %u, console opens %u)", unsigned(round_refusals_),
         unsigned(round_rc_), unsigned(backoff_us_ / 1'000'000), unsigned(refused_rounds_), unsigned(cnt(PortKind::Mic).opens.load()));
  }
  round_live_ = now >= next_try_us_;
  round_refusals_ = 0;
  names->clear();
  for (const char* n : kMicNames) names->push_back(generation_ ? std::string(n) + "#" + std::to_string(generation_) : std::string(n));
  return 0;
}

uint32_t Ps4Audin::open(const std::string& name, uint32_t rate, uint32_t channels, vc::DevInfo* out) {
  if (!f_.in_ok()) return kRcNoDevice;
  close();   // never two devices
  // [PS4-CIZIM-2] the capture asked for the push-to-talk re-probe: start it now (it closes the held port), answer busy
  bool start_quick = false;
  std::function<void(const std::string&)> qlog;
  {
    ProbeShared& sh = probe_shared();
    std::lock_guard<std::mutex> g(sh.mu);
    if (sh.st.want_reprobe && !sh.st.running) {
      sh.st.want_reprobe = false;
      start_quick = true;
      qlog = sh.log;
    }
  }
  if (start_quick && probe_start(f_, "push-to-talk: 2 s of exact zeros", qlog, 400, 15000, true)) {
    open_failed_ = true;
    return kRcProbeBusy;
  }
  // [PS4-MIK-1] while the probe runs it holds the microphone: refuse (the owner's retry comes back), for at most 60 s
  const ProbeState ps = probe_state();
  if (ps.running && steady_us() - ps.started_us < 60'000'000ull) {
    open_failed_ = true;
    return kRcProbeBusy;
  }
  // [PS4-SES-PORT] the held port: a logical device on it, no console call
  std::shared_ptr<Port> held;
  {
    std::lock_guard<std::mutex> g(port_mu_);
    held = port_;
  }
  if (held) {
    bool dead = false;
    {
      std::lock_guard<std::mutex> g(held->mu);
      dead = held->dead || held->reader_done;
    }
    if (dead) {
      release_port("its read had failed");
      held.reset();
      // the first failed port is opened again at once (an unplug and plug-in); a port that keeps failing waits 2, 4 ... 60 s
      if (++deaths_ > 1) {
        backoff_us_ = next_backoff_us(backoff_us_);
        next_try_us_ = steady_us() + backoff_us_;
        round_live_ = false;
        refused_rc_ = kRcDead;
        plog("microphone: a held port failed again (%u times); next console try in %u s", unsigned(deaths_), unsigned(backoff_us_ / 1'000'000));
      }
    }
  }
  if (held) {
    auto d = std::make_shared<Dev>();
    d->plan = held->plan;
    d->sync = sync_;
    d->slots.assign(size_t(vc::kSlots) * vc::kSlotBytes, 0);
    {
      std::lock_guard<std::mutex> g(held->mu);
      held->cur = d;
    }
    dev_ = d;
    last_name_ = name;
    ++cnt(PortKind::Mic).reuses;
    round_refusals_ = 0;
    g_mic_unavailable = false;
    out->name = held->name;
    out->rate = held->plan.freq;
    out->channels = held->plan.channels;
    out->pcm_format = 2;
    return 0;
  }
  if (port_keep() && console_opens_ >= kMicPortOpenCap) {   // never toward the console's limit
    open_failed_ = true;
    g_mic_unavailable = true;
    if (!budget_logged_) {
      budget_logged_ = true;
      plog("microphone: the run's %u console opens are used; no further open (restart the app)", unsigned(kMicPortOpenCap));
    }
    return kRcPortBudget;
  }
  if (!round_live_) {   // a refused round's backoff runs
    open_failed_ = true;
    return refused_rc_;
  }
  InPlan p = plan_for(name, rate, channels);
  if (!p.ok) return kRcNoDevice;
  const bool from_probe = ps.have_best && name.substr(0, name.find('#')) == kMicNames[0];
  if (from_probe) {   // the headset candidate takes what the probe heard signal from, whatever the owner's try asks
    p.type = ps.best.type;
    p.user = ps.best.user;
    p.user_bound = false;
    p.freq = ps.best.freq;
    p.param = ps.best.param;
    p.channels = ps.best.channels;
    p.grain = ps.best.grain;
  }
  if (p.user_bound) {
    p.user = f_.user_id ? f_.user_id() : -1;
    if (p.user == -1) {
      open_failed_ = true;
      return kRcNoUser;
    }
  }
  const int32_t h = f_.in_open(p.user, p.type, 0, p.grain, p.freq, p.param);
  if (h < 0) {
    open_failed_ = true;
    ++round_refusals_;
    round_rc_ = h;
    refused_rc_ = rc_u(h);
    PortCounter& c = cnt(PortKind::Mic);
    ++c.open_fails;
    c.last_rc = h;
    return rc_u(h);
  }
  auto port = std::make_shared<Port>();
  port->f = f_;
  port->handle = h;
  port->plan = p;
  port->name = name.substr(0, name.find('#'));
  if (!spawn_detached([port] { reader_main(port); }, kHelperStack)) {
    const int32_t crc = f_.in_close(h);
    ++cnt(PortKind::Mic).closes;
    plog("microphone port 0x%X: no reader thread; closed again rc=0x%08X", unsigned(h), unsigned(crc));
    open_failed_ = true;
    return kRcDead;
  }
  PortCounter& c = cnt(PortKind::Mic);
  ++c.opens;
  ++console_opens_;
  c.handle = h;
  backoff_us_ = 0;
  next_try_us_ = 0;
  round_refusals_ = 0;
  g_mic_unavailable = false;
  // [PS4-MIK-1] which combination the capture took, and what the console says about its silence
  plog("microphone port OPEN handle 0x%X rc=ok: %s %s (%s) silent_state=%s; held for the run (console opens %u%s)", unsigned(h),
       from_probe ? "probe BEST" : "fallback plan", combo_text(ProbeCombo{p.user, p.type, p.freq, p.param, p.channels, p.grain}).c_str(),
       p.user == kUserSystem ? "system user" : "login user", silent_state_text(f_.in_silent_state ? f_.in_silent_state(h) : -1).c_str(),
       unsigned(console_opens_), port_keep() ? "" : "; PORTREOPEN: closed again at the idle release");
  {
    std::lock_guard<std::mutex> g(port_mu_);
    port_ = port;
  }
  auto d = std::make_shared<Dev>();
  d->plan = p;
  d->sync = sync_;
  d->slots.assign(size_t(vc::kSlots) * vc::kSlotBytes, 0);
  {
    std::lock_guard<std::mutex> g(port->mu);
    port->cur = d;
  }
  dev_ = d;
  last_name_ = name;
  out->name = port->name;
  out->rate = p.freq;
  out->channels = p.channels;
  out->pcm_format = 2;   // S16 (libnx's PcmFormat numbering, as voice_pcm.h reads it)
  return 0;
}

uint32_t Ps4Audin::start() {
  if (!dev_) return kRcNoDevice;
  std::lock_guard<std::mutex> g(dev_->mu);
  if (dev_->closed || dev_->dead) return dev_->dead ? kRcDead : kRcNoDevice;
  if (dev_->started) return 0;
  dev_->started = true;
  dev_->stop = false;
  dev_->start_us = steady_us();
  dev_->heard = false;
  return 0;
}

uint32_t Ps4Audin::stop() {
  if (!dev_) return 0;
  std::lock_guard<std::mutex> g(dev_->mu);
  dev_->stop = true;
  return 0;
}

uint32_t Ps4Audin::append(int slot, size_t data_bytes) {
  if (!dev_ || slot < 0 || slot >= vc::kSlots) return kRcNoDevice;
  std::lock_guard<std::mutex> g(dev_->mu);
  if (dev_->closed) return kRcNoDevice;
  dev_->queued.emplace_back(slot, data_bytes);
  return 0;
}

uint32_t Ps4Audin::released(int* slots, size_t* bytes, int max, int* n) {
  *n = 0;
  if (!dev_) return kRcNoDevice;
  std::lock_guard<std::mutex> g(dev_->mu);
  while (*n < max && !dev_->released.empty()) {
    slots[*n] = dev_->released.front().first;
    bytes[*n] = dev_->released.front().second;
    dev_->released.pop_front();
    ++*n;
  }
  if (*n == 0 && dev_->dead) return rc_u(dev_->dead_rc) ? rc_u(dev_->dead_rc) : kRcDead;   // unplugged / failed: the owner closes
  // [PS4-CIZIM-2] push-to-talk opened the capture and the chosen input gave nothing but exact zeros (or no read at all) for 2 s:
  // once per program start, close and let the next open re-probe VoiceChat(0) and General(1)
  if (*n == 0 && dev_->started && !dev_->heard && steady_us() - dev_->start_us >= kReprobeAfterUs) {
    ProbeShared& ps = probe_shared();
    std::lock_guard<std::mutex> g2(ps.mu);
    if (!ps.st.reprobe_used && !ps.st.running) {
      ps.st.reprobe_used = true;
      ps.st.want_reprobe = true;
      std::fprintf(stderr, "[blt2][ps4][voice] microphone: only exact zeros for %.1f s after push-to-talk (%llu reads): re-probe VoiceChat and General\n",
                   double(steady_us() - dev_->start_us) / 1e6, (unsigned long long)dev_->grains);
      return kRcReprobe;
    }
  }
  return 0;
}

// [PS4-SES-PORT] the owner's close: the logical device goes, the console port stays open (its reader drops the samples). Only the
// TEST word "portreopen" closes the port here as before.
void Ps4Audin::close() {
  std::shared_ptr<Dev> d = std::move(dev_);
  dev_.reset();
  if (!d) return;
  {
    std::lock_guard<std::mutex> g(d->mu);
    d->stop = true;
    d->closed = true;
  }
  std::shared_ptr<Port> held;
  {
    std::lock_guard<std::mutex> g(port_mu_);
    held = port_;
  }
  if (held) {
    std::lock_guard<std::mutex> g(held->mu);
    if (held->cur == d) held->cur.reset();
  }
  if (!port_keep()) release_port("portreopen: idle release");
}

const uint8_t* Ps4Audin::slot_data(int slot) const {
  if (!dev_ || slot < 0 || slot >= vc::kSlots) return nullptr;
  return dev_->slots.data() + size_t(slot) * vc::kSlotBytes;
}

void Ps4Audin::wait(uint64_t timeout_us) {
  std::unique_lock<std::mutex> lk(sync_->mu);
  sync_->cv.wait_for(lk, std::chrono::microseconds(timeout_us), [&] { return sync_->wake || sync_->pending; });
  sync_->wake = false;
  sync_->pending = false;
}

void Ps4Audin::wake() {
  std::lock_guard<std::mutex> g(sync_->mu);
  sync_->wake = true;
  sync_->cv.notify_all();
}

uint64_t Ps4Audin::now_us() const { return steady_us(); }

// ───────────────────────────────────────────── the room output ─────────────────────────────────────────────

// one logical output of the owner (init .. exit)
struct Ps4Audout::Dev {
  std::shared_ptr<Sync> sync;
  std::mutex mu;
  std::condition_variable rel_cv;
  bool stop = false, dead = false, closed = false, started = false;
  int32_t dead_rc = 0;
  std::deque<int> pending;               // appended slots not yet in the FIFO
  std::deque<int> released;
  std::deque<int16_t> fifo;              // stereo samples
  uint64_t grains = 0, underruns = 0;
  std::vector<int16_t> slots;            // vo::kSlots * (kSlotBytes / 2)

  static constexpr size_t kFifoMax = size_t(vo::kFrames) * 2 * 3;   // 3 slots of stereo samples queued ahead of the device
  size_t slot_samples() const { return vo::kSlotBytes / sizeof(int16_t); }

  // under mu: move waiting slots into the FIFO while it has room, releasing them
  void admit() {
    while (!pending.empty() && fifo.size() + size_t(vo::kFrames) * 2 <= kFifoMax) {
      const int s = pending.front();
      pending.pop_front();
      const int16_t* src = slots.data() + size_t(s) * slot_samples();
      fifo.insert(fifo.end(), src, src + size_t(vo::kFrames) * 2);
      released.push_back(s);
      rel_cv.notify_all();
    }
  }
};

// [PS4-SES-PORT] the console output: opened once; its writer plays the logical output's FIFO, or silence while there is none
struct Ps4Audout::Port {
  SceFns f;
  int32_t handle = -1;
  std::mutex mu;
  std::condition_variable cv;
  std::shared_ptr<Dev> cur;
  bool quit = false, in_out = false, writer_done = false, dead = false;
  int32_t dead_rc = 0;
  uint64_t grains = 0, silent = 0;
};

namespace {
void writer_main(std::shared_ptr<Ps4Audout::Port> p) {
  std::vector<int16_t> grain(size_t(kOutGrain) * 2, 0);
  for (;;) {
    std::shared_ptr<Ps4Audout::Dev> d;
    {
      std::lock_guard<std::mutex> g(p->mu);
      if (p->quit) break;
      d = p->cur;
    }
    bool live = false;
    if (d) {
      std::lock_guard<std::mutex> g(d->mu);
      if (d->started && !d->stop && !d->closed) {
        live = true;
        d->admit();
        if (d->fifo.size() >= grain.size()) {
          std::copy(d->fifo.begin(), d->fifo.begin() + std::ptrdiff_t(grain.size()), grain.begin());
          d->fifo.erase(d->fifo.begin(), d->fifo.begin() + std::ptrdiff_t(grain.size()));
        } else {   // the owner is late: one silent grain (the sound stays whole, only a gap)
          std::fill(grain.begin(), grain.end(), int16_t(0));
          ++d->underruns;
        }
        d->admit();
      }
    }
    if (!live) std::fill(grain.begin(), grain.end(), int16_t(0));   // between rooms and during a game: silence, the port stays open
    {
      std::lock_guard<std::mutex> g(p->mu);
      if (p->quit) break;
      p->in_out = true;
    }
    const int32_t rc = p->f.out_output(p->handle, grain.data());   // blocks until the port took the grain: the device's clock
    std::shared_ptr<Ps4Audout::Dev> now_d;
    {
      std::lock_guard<std::mutex> g(p->mu);
      p->in_out = false;
      p->cv.notify_all();
      if (p->quit) break;
      if (rc < 0) {
        p->dead = true;
        p->dead_rc = rc;
        now_d = p->cur;
      } else {
        ++p->grains;
        if (!live) ++p->silent;
      }
    }
    if (rc < 0) {
      if (now_d) {
        std::lock_guard<std::mutex> g(now_d->mu);
        now_d->dead = true;
        now_d->dead_rc = rc;
        now_d->rel_cv.notify_all();
      }
      plog("room output port 0x%X: output failed 0x%08X (closed and opened again on the next room)", unsigned(p->handle), unsigned(rc));
      break;
    }
    if (live) {
      std::lock_guard<std::mutex> g(d->mu);
      ++d->grains;
    }
  }
  std::lock_guard<std::mutex> g(p->mu);
  p->writer_done = true;
  p->cv.notify_all();
}
}  // namespace

Ps4Audout::Ps4Audout(const SceFns& f) : f_(f), sync_(std::make_shared<Sync>()) {}
Ps4Audout::~Ps4Audout() {
  exit();
  release_port("exit");
}

// the writer leaves sceAudioOutOutput first (at most one grain, 21 ms), then sceAudioOutClose
void Ps4Audout::release_port(const char* why) {
  std::shared_ptr<Port> p = std::move(port_);
  port_.reset();
  if (!p) return;
  bool waited_out = true;
  uint64_t grains = 0, silent = 0;
  {
    std::unique_lock<std::mutex> lk(p->mu);
    p->quit = true;
    p->cur.reset();
    waited_out = p->cv.wait_for(lk, kHelperJoinWait, [&] { return !p->in_out || p->writer_done; });
    grains = p->grains;
    silent = p->silent;
  }
  const int32_t rc = p->f.out_close(p->handle);
  PortCounter& c = cnt(PortKind::RoomOut);
  ++c.closes;
  c.handle = -1;
  plog("room output port CLOSE handle 0x%X rc=0x%08X (%s; %llu grains, %llu of them silence; closes %u)%s", unsigned(p->handle), unsigned(rc),
       why ? why : "-", (unsigned long long)grains, (unsigned long long)silent, unsigned(c.closes.load()),
       waited_out ? "" : "; the writer was still inside sceAudioOutOutput after 250 ms");
}

uint32_t Ps4Audout::init(uint32_t* rate, uint32_t* channels) {
  if (!f_.out_ok()) return kRcNoDevice;
  exit();
  if (port_) {
    bool dead = false;
    {
      std::lock_guard<std::mutex> g(port_->mu);
      dead = port_->dead || port_->writer_done;
    }
    if (dead) {
      release_port("its output had failed");
      // the first failed port is opened again at once; a port that keeps failing waits 2, 4 ... 60 s
      if (++deaths_ > 1) {
        backoff_us_ = next_backoff_us(backoff_us_);
        next_try_us_ = steady_us() + backoff_us_;
        refused_rc_ = kRcDead;
        plog("room output: a held port failed again (%u times); next console try in %u s", unsigned(deaths_), unsigned(backoff_us_ / 1'000'000));
      }
    }
  }
  PortCounter& c = cnt(PortKind::RoomOut);
  if (!port_) {
    const uint64_t now = steady_us();
    if (now < next_try_us_) return refused_rc_;   // a refused open's backoff runs
    if (port_keep() && console_opens_ >= kRoomOutPortOpenCap) {   // never toward the console's limit
      if (!budget_logged_) {
        budget_logged_ = true;
        plog("room output: the run's %u console opens are used; no further open (voice plays in games only)", unsigned(kRoomOutPortOpenCap));
      }
      return kRcPortBudget;
    }
    if (!inited_) {
      inited_ = true;
      if (f_.out_init) f_.out_init();   // SDL's driver did it already at start: an "already initialised" answer is fine
    }
    // the parameters the console heard in the PS4-8 series: the system user, MAIN, 48 kHz, S16 stereo, a 1024-frame grain
    const int32_t h = f_.out_open(kUserSystem, 0 /* MAIN */, 0, kOutGrain, 48000, kOutParamStereo);
    if (h < 0) {
      backoff_us_ = next_backoff_us(backoff_us_);
      next_try_us_ = now + backoff_us_;
      refused_rc_ = rc_u(h);
      ++c.open_fails;
      c.last_rc = h;
      plog("room output open REFUSED rc=0x%08X; next try in %u s (console opens %u, refused %u)", unsigned(h), unsigned(backoff_us_ / 1'000'000),
           unsigned(c.opens.load()), unsigned(c.open_fails.load()));
      return rc_u(h);
    }
    int32_t vrc = -1;
    if (f_.out_set_volume) {
      int32_t vol[8] = {32768, 32768, 32768, 32768, 32768, 32768, 32768, 32768};
      vrc = f_.out_set_volume(h, 3, vol);   // 0 dB on L and R as the heard series 3..6 (a failure is not fatal)
    }
    auto p = std::make_shared<Port>();
    p->f = f_;
    p->handle = h;
    if (!spawn_detached([p] { writer_main(p); }, kHelperStack)) {
      const int32_t crc = f_.out_close(h);
      ++c.closes;
      plog("room output port 0x%X: no writer thread; closed again rc=0x%08X", unsigned(h), unsigned(crc));
      return kRcDead;
    }
    port_ = p;
    backoff_us_ = 0;
    next_try_us_ = 0;
    ++c.opens;
    ++console_opens_;
    c.handle = h;
    plog("room output port OPEN handle 0x%X rc=ok (volume rc 0x%08X); held for the run, silence between rooms (console opens %u%s)",
         unsigned(h), unsigned(vrc), unsigned(console_opens_), port_keep() ? "" : "; PORTREOPEN: closed again at the idle release");
  } else {
    ++c.reuses;
  }
  auto d = std::make_shared<Dev>();
  d->sync = sync_;
  d->slots.assign(size_t(vo::kSlots) * (vo::kSlotBytes / sizeof(int16_t)), 0);
  {
    std::lock_guard<std::mutex> g(port_->mu);
    port_->cur = d;
  }
  dev_ = d;
  *rate = 48000;
  *channels = 2;
  return 0;
}

uint32_t Ps4Audout::start() {
  if (!dev_) return kRcNoDevice;
  std::lock_guard<std::mutex> g(dev_->mu);
  if (dev_->dead) return dev_->dead_rc ? rc_u(dev_->dead_rc) : kRcDead;
  dev_->started = true;
  return 0;
}

uint32_t Ps4Audout::append(int slot, size_t) {
  if (!dev_ || slot < 0 || slot >= vo::kSlots) return kRcNoDevice;
  std::lock_guard<std::mutex> g(dev_->mu);
  if (dev_->closed || dev_->dead) return dev_->dead ? kRcDead : kRcNoDevice;
  dev_->pending.push_back(slot);
  dev_->admit();
  return 0;
}

uint32_t Ps4Audout::wait_released(int* slots, int max, int* n, uint64_t timeout_us) {
  *n = 0;
  if (!dev_) return kRcNoDevice;
  std::shared_ptr<Dev> d = dev_;
  std::unique_lock<std::mutex> lk(d->mu);
  d->rel_cv.wait_for(lk, std::chrono::microseconds(timeout_us), [&] { return !d->released.empty() || d->dead || d->stop; });
  while (*n < max && !d->released.empty()) {
    slots[*n] = d->released.front();
    d->released.pop_front();
    ++*n;
  }
  if (*n == 0 && d->dead) return rc_u(d->dead_rc) ? rc_u(d->dead_rc) : kRcDead;
  return 0;
}

uint32_t Ps4Audout::stop() {
  if (!dev_) return 0;
  std::lock_guard<std::mutex> g(dev_->mu);
  dev_->stop = true;
  dev_->rel_cv.notify_all();
  return 0;
}

// [PS4-SES-PORT] the owner's exit: the logical output goes, the port stays open and plays silence. Only "portreopen" closes it here.
void Ps4Audout::exit() {
  std::shared_ptr<Dev> d = std::move(dev_);
  dev_.reset();
  if (!d) return;
  {
    std::lock_guard<std::mutex> g(d->mu);
    d->stop = true;
    d->closed = true;
    d->rel_cv.notify_all();
  }
  if (port_) {
    std::lock_guard<std::mutex> g(port_->mu);
    if (port_->cur == d) port_->cur.reset();
  }
  if (!port_keep()) release_port("portreopen: idle release");
}

int16_t* Ps4Audout::slot_mem(int slot) {
  if (!dev_ || slot < 0 || slot >= vo::kSlots) return nullptr;
  return dev_->slots.data() + size_t(slot) * dev_->slot_samples();
}

void Ps4Audout::wait_wish(uint64_t timeout_us) {
  std::unique_lock<std::mutex> lk(sync_->mu);
  sync_->cv.wait_for(lk, std::chrono::microseconds(timeout_us), [&] { return sync_->wake; });
  sync_->wake = false;
}

void Ps4Audout::wake() {
  std::lock_guard<std::mutex> g(sync_->mu);
  sync_->wake = true;
  sync_->cv.notify_all();
}

uint64_t Ps4Audout::now_us() const { return steady_us(); }

}  // namespace blt2::ps4voice
