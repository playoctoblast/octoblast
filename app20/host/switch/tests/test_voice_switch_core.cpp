// app20/host/switch/tests/test_voice_switch_core.cpp -- [v3-switch-voice] host tests of the Switch voice host's portable
// parts (docs/V3_SWITCH_VOICE.md; plan docs/V3_SWITCH_VOICE_PLAN.md gate G-M2):
//   * voice_pcm: the capture conversion moved from the spike (formats, channel mean, resampling, exact-zero detection);
//   * voice_capture_owner: against a fake audin:u service, every audin call runs on the owner thread (none from the
//     thread that posts the wishes); a slot is appended again only after it was released or its session closed; the
//     service never holds a slot the owner thinks is free; the jack's exact zeros never reach the engine and mark the
//     microphone silent; the stall rule; the retry; the resume and the owner's own suspension check; USB names first;
//     a device that fails every parameter set is skipped until it leaves the list; shutdown;
//   * voice_out_owner: against a fake audout, the same slot rules, the open / close wishes and shutdown;
//   * voice_switch_core: the ZL rule's gating (focus, keyboard, rebinding), the ZL + ZR gesture (toggle, the triggers
//     held for the press, released once, no tail), the resume (capture stopped, push-to-talk up, "Hep açık" off, one
//     re-link after >= 2 s, the second re-link after "no voice server"), the probe schedule and the device wishes;
//   * [v3-voice2] V3R-2, the microphone's marks (MicMarks) against the real capture owner: in "Hep açık" the "Mikrofon
//     açık" mark is up on every frame before a sound reaches the engine, also after 2 s of silence and with an empty jack
//     that gets a headset; none with nothing listed.
// No timing is asserted (fake clocks), no libnx, no SDL.
#include <array>
#include <atomic>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "voice_capture_owner.h"
#include "voice_out_owner.h"
#include "voice_pcm.h"
#include "voice_switch_core.h"

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using namespace blt2::switch_host;

// ───────────────────────────────────────────── a thread that runs tasks ─────────────────────────────────────────────
// the "owner thread" of the tests: run() executes a task on it and waits, so the owner's steps never run on the main thread
class TaskThread {
 public:
  TaskThread() : t_([this] { loop(); }) {}
  ~TaskThread() {
    {
      std::lock_guard<std::mutex> g(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    t_.join();
  }
  std::thread::id id() const { return t_.get_id(); }
  void run(std::function<void()> f) {
    std::unique_lock<std::mutex> lk(mu_);
    task_ = std::move(f);
    done_ = false;
    cv_.notify_all();
    cv_.wait(lk, [&] { return done_; });
  }

 private:
  void loop() {
    std::unique_lock<std::mutex> lk(mu_);
    while (true) {
      cv_.wait(lk, [&] { return stop_ || task_; });
      if (stop_) return;
      auto f = std::move(task_);
      task_ = nullptr;
      lk.unlock();
      f();
      lk.lock();
      done_ = true;
      cv_.notify_all();
    }
  }
  std::mutex mu_;
  std::condition_variable cv_;
  std::function<void()> task_;
  bool done_ = false, stop_ = false;
  std::thread t_;
};

// ───────────────────────────────────────────── voice_pcm ─────────────────────────────────────────────

void pcm_formats_and_mean() {
  using namespace voice_pcm;
  CHECK(fmt_from_pcm(2) == Fmt::S16 && fmt_from_pcm(5) == Fmt::F32 && fmt_from_pcm(6) == Fmt::Unknown);
  CHECK(to_s16(2.0f) == 32767 && to_s16(-2.0f) == -32768 && to_s16(0.0f) == 0);
  CaptureConverter c;
  CHECK(c.configure(48000, 2, Fmt::S16));
  std::vector<int16_t> in(2 * 960);
  for (size_t i = 0; i < 960; ++i) {
    in[2 * i] = 1000;
    in[2 * i + 1] = 3000;
  }
  std::vector<int16_t> out(c.max_out(960));
  CHECK(c.convert(in.data(), 960, out.data(), out.size()) == 960);
  CHECK(std::abs(out[100] - 2000) <= 1);
  CHECK(!c.last_all_zero());
  std::fill(in.begin(), in.end(), int16_t(0));
  CHECK(c.convert(in.data(), 960, out.data(), out.size()) == 960);
  CHECK(c.last_all_zero());   // the console's empty jack
  CaptureConverter bad;
  CHECK(!bad.configure(48000, 0, Fmt::S16) && !bad.configure(48000, 2, Fmt::Unknown));
}

void pcm_resample_streaming() {
  using namespace voice_pcm;
  std::vector<int16_t> in(1600);
  for (size_t i = 0; i < in.size(); ++i) in[i] = int16_t(i * 10);
  CaptureConverter a, b;
  CHECK(a.configure(16000, 1, Fmt::S16) && b.configure(16000, 1, Fmt::S16));
  std::vector<int16_t> oa(a.max_out(in.size())), ob;
  oa.resize(a.convert(in.data(), in.size(), oa.data(), oa.size()));
  size_t done = 0;
  const size_t chunks[] = {1, 7, 160, 333, 99, 800};
  for (size_t k = 0; done < in.size(); ++k) {
    const size_t len = std::min(chunks[k % 6], in.size() - done);
    std::vector<int16_t> tmp(b.max_out(len));
    tmp.resize(b.convert(in.data() + done, len, tmp.data(), tmp.size()));
    ob.insert(ob.end(), tmp.begin(), tmp.end());
    done += len;
  }
  CHECK(oa.size() >= 4790 && oa.size() <= 4800 && ob.size() == oa.size());
  bool same = true;
  for (size_t i = 0; same && i < oa.size(); ++i) same = std::abs(oa[i] - ob[i]) <= 1;
  CHECK(same);
}

// ───────────────────────────────────────────── names ─────────────────────────────────────────────

void mic_names() {
  using namespace voice_cap;
  CHECK(kind_of_name("BuiltInHeadset") == MicKind::Headset);
  CHECK(kind_of_name("Uac0") == MicKind::Usb && kind_of_name("USB Audio") == MicKind::Usb);
  CHECK(kind_of_name("DeviceIn") == MicKind::Other);
  CHECK(kind_of_list({}) == MicKind::None && kind_of_list({""}) == MicKind::None);
  CHECK(kind_of_list({"BuiltInHeadset"}) == MicKind::Headset);
  CHECK(kind_of_list({"BuiltInHeadset", "Uac0"}) == MicKind::Usb);
  const std::vector<std::string> c = candidates({"BuiltInHeadset", "x", "Uac0", "Uac0"});
  CHECK(c.size() == 3 && c[0] == "Uac0" && c[1] == "BuiltInHeadset" && c[2] == "x");
}

// ───────────────────────────────────────────── the capture owner ─────────────────────────────────────────────

struct FakeAudin final : voice_cap::AudinApi {
  std::thread::id owner;
  std::atomic<int> wrong_thread{0};
  std::atomic<int> wakes{0};
  int calls = 0;
  std::vector<std::string> names{"BuiltInHeadset"};
  std::vector<std::string> fail_names;   // every open of these fails
  bool mgr = false, dev = false, started = false;
  std::array<bool, voice_cap::kSlots> held{};   // with the service
  std::array<size_t, voice_cap::kSlots> bytes{};
  std::deque<int> rel;                         // released by the service, not yet collected
  std::array<std::array<uint8_t, voice_cap::kSlotBytes>, voice_cap::kSlots> mem{};
  int double_append = 0, append_closed = 0, opens = 0, closes = 0, mgr_closes = 0;
  uint64_t t = 1'000'000;
  std::vector<std::string> open_log;

  void chk() {
    ++calls;
    if (std::this_thread::get_id() != owner) ++wrong_thread;
  }
  uint32_t mgr_open() override {
    chk();
    mgr = true;
    return 0;
  }
  void mgr_close() override {
    chk();
    mgr = false;
    ++mgr_closes;
  }
  uint32_t list(bool filtered, std::vector<std::string>* out) override {
    chk();
    if (!mgr) return 0xBAD;
    *out = filtered ? std::vector<std::string>{} : names;   // the console: the filtered list was empty
    return 0;
  }
  uint32_t open(const std::string& name, uint32_t rate, uint32_t ch, voice_cap::DevInfo* out) override {
    chk();
    char b[96];
    std::snprintf(b, sizeof b, "%s %u/0x%X", name.c_str(), unsigned(rate), unsigned(ch));
    open_log.push_back(b);
    for (const std::string& f : fail_names) {
      if (f == name) return 0x2A0;
    }
    dev = true;
    ++opens;
    out->name = "DeviceIn";
    out->rate = 48000;
    out->channels = 2;
    out->pcm_format = 2;   // Int16
    return 0;
  }
  uint32_t start() override {
    chk();
    started = dev;
    return dev ? 0 : 0x1;
  }
  uint32_t stop() override {
    chk();
    started = false;
    return 0;
  }
  uint32_t append(int slot, size_t b) override {
    chk();
    if (!dev) {
      ++append_closed;
      return 0x2;
    }
    if (held[size_t(slot)]) ++double_append;
    held[size_t(slot)] = true;
    bytes[size_t(slot)] = b;
    return 0;
  }
  uint32_t released(int* slots, size_t* by, int max, int* n) override {
    chk();
    *n = 0;
    while (!rel.empty() && *n < max) {
      const int s = rel.front();
      rel.pop_front();
      slots[*n] = s;
      by[*n] = bytes[size_t(s)];
      ++*n;
    }
    return 0;
  }
  void close() override {
    chk();
    dev = false;
    started = false;
    held.fill(false);   // the session is gone: the service lets go of everything
    rel.clear();
    ++closes;
  }
  const uint8_t* slot_data(int slot) const override { return mem[size_t(slot)].data(); }
  void wait(uint64_t) override {}
  void wake() override { ++wakes; }
  uint64_t now_us() const override { return t; }

  // the service fills k of the slots it holds with `value` (stereo int16) and releases them
  void deliver(int k, int16_t value) {
    for (int s = 0; s < voice_cap::kSlots && k > 0; ++s) {
      if (!held[size_t(s)]) continue;
      bool queued = false;
      for (int q : rel) queued = queued || q == s;
      if (queued) continue;
      auto* p = reinterpret_cast<int16_t*>(mem[size_t(s)].data());
      for (size_t i = 0; i < bytes[size_t(s)] / 2; ++i) p[i] = value;
      held[size_t(s)] = false;
      rel.push_back(s);
      --k;
    }
  }
};

// the slot rule: the service never holds a slot the owner thinks is free (it would write into memory the owner reuses)
bool slots_consistent(const voice_cap::CaptureOwner& o, const FakeAudin& f) {
  const auto mine = o.slots_with_service();
  for (int s = 0; s < voice_cap::kSlots; ++s) {
    if (f.held[size_t(s)] && !mine[size_t(s)]) return false;
  }
  return true;
}

void capture_owner_jack() {
  using namespace voice_cap;
  TaskThread owner;
  FakeAudin f;
  f.owner = owner.id();
  std::vector<int16_t> got;
  CaptureOwner o(f, [&](const int16_t* s, size_t n) { got.insert(got.end(), s, s + n); });
  auto step = [&] {
    owner.run([&] { o.step(); });
    CHECK(slots_consistent(o, f));
  };

  // the main thread posts; nothing is called on it
  o.request_probe();
  step();
  CapState st = o.state();
  CHECK(st.listed == MicKind::Headset && st.names.size() == 1 && st.probes == 1);
  CHECK(!f.dev);   // a probe opens nothing

  o.set_want_open(true);
  step();
  st = o.state();
  CHECK(st.open && f.dev && f.started);
  CHECK(f.open_log.size() == 1 && f.open_log[0] == "BuiltInHeadset 48000/0x20000");   // libnx's parameters first
  int held = 0;
  for (bool h : f.held) held += h ? 1 : 0;
  CHECK(held == kSlots);

  // the empty jack: exact zeros for 2 s are never passed on and mark the microphone silent
  for (int i = 0; i < 110; ++i) {
    f.t += 20'000;
    f.deliver(1, 0);
    step();
  }
  st = o.state();
  CHECK(got.empty());
  CHECK(st.silent && !st.got_signal && st.zero_buffers_dropped >= 100);
  CHECK(st.open && st.stalls == 0);
  // earbuds with a microphone plugged in while it is open: sound comes without a reopen
  for (int i = 0; i < 10; ++i) {
    f.t += 20'000;
    f.deliver(1, 1200);
    step();
  }
  st = o.state();
  CHECK(st.got_signal && !st.silent);
  CHECK(got.size() == 10 * 960);
  CHECK(!got.empty() && std::abs(got[5] - 1200) <= 1);
  // a short digital silence right after real sound still passes (the 2 s window)
  f.t += 20'000;
  f.deliver(1, 0);
  step();
  CHECK(got.size() == 11 * 960);
  CHECK(f.double_append == 0 && f.append_closed == 0);

  // the stall rule: started, no buffer for 500 ms: closed and failed, no hang
  f.t += 600'000;
  step();
  st = o.state();
  CHECK(!st.open && st.failed && st.stalls == 1 && !f.dev);
  // retried only after 3 s while still wanted
  f.t += 1'000'000;
  step();
  CHECK(!f.dev);
  f.t += 2'100'000;
  step();
  CHECK(f.dev && o.state().open);

  // resume (the main thread's wish): stop, close, drop; reopened on the next step it is still wanted
  f.deliver(2, 500);   // captured before the suspension
  const size_t before = got.size();
  o.request_stop_at_resume();
  owner.run([&] { o.step(); });
  CHECK(slots_consistent(o, f));
  CHECK(got.size() == before);   // nothing captured before the resume reached the engine
  CHECK(f.closes >= 2);

  // the owner's own suspension check: its wait came back >= 1 s late while open
  owner.run([&] { o.step(); });
  CHECK(o.state().open);
  f.deliver(2, 700);
  const size_t before2 = got.size();
  const uint64_t closes2 = o.state().closes;
  f.t += 5'000'000;
  owner.run([&] { o.step(); });
  CHECK(got.size() == before2);
  CHECK(o.state().suspends == 1 && o.state().closes == closes2 + 1);

  // idle: not wanted any more = closed
  owner.run([&] { o.step(); });
  o.set_want_open(false);
  step();
  CHECK(!f.dev && !o.state().open);

  // shutdown: the device and the manager session closed, run() would return
  o.set_want_open(true);
  step();
  CHECK(f.dev);
  o.request_shutdown();
  bool more = true;
  owner.run([&] { more = o.step(); });
  CHECK(!more && o.shut_down() && !f.dev && !f.mgr && f.mgr_closes == 1);
  CHECK(f.wrong_thread.load() == 0);   // every audin call ran on the owner thread
  CHECK(f.wakes.load() > 0);
}

void capture_owner_usb_first_and_unusable() {
  using namespace voice_cap;
  TaskThread owner;
  FakeAudin f;
  f.owner = owner.id();
  f.names = {"BuiltInHeadset", "Uac0"};
  f.fail_names = {"Uac0"};   // e.g. a format the service refuses with every parameter set
  CaptureOwner o(f, nullptr);
  o.set_want_open(true);
  owner.run([&] { o.step(); });
  // USB first, all four parameter sets, then the jack
  CHECK(f.open_log.size() == 5);
  CHECK(f.open_log.size() == 5 && f.open_log[0] == "Uac0 48000/0x20000" && f.open_log[3] == "Uac0 0/0x0");
  CHECK(f.open_log.size() == 5 && f.open_log[4] == "BuiltInHeadset 48000/0x20000");
  CHECK(o.state().open && o.state().listed == MicKind::Usb);
  // close and reopen: the unusable device is skipped while it is still listed
  o.set_want_open(false);
  owner.run([&] { o.step(); });
  o.set_want_open(true);
  owner.run([&] { o.step(); });
  CHECK(f.open_log.size() == 6 && f.open_log[5] == "BuiltInHeadset 48000/0x20000");
  // unplugged and plugged in again: tried again
  o.set_want_open(false);
  owner.run([&] { o.step(); });
  f.names = {"BuiltInHeadset"};
  o.request_probe();
  owner.run([&] { o.step(); });
  f.names = {"BuiltInHeadset", "Uac0"};
  o.set_want_open(true);
  owner.run([&] { o.step(); });
  CHECK(f.open_log.size() == 11 && f.open_log[6] == "Uac0 48000/0x20000");
  // nothing listed: no open, failed, "no input listed"
  o.set_want_open(false);
  owner.run([&] { o.step(); });
  f.names.clear();
  o.set_want_open(true);
  owner.run([&] { o.step(); });
  CHECK(!o.state().open && o.state().failed && o.state().listed == MicKind::None && o.state().last_op == "no input listed");
  CHECK(f.wrong_thread.load() == 0 && f.double_append == 0);
}

// ───────────────────────────────────────────── the room output owner ─────────────────────────────────────────────

struct FakeAudout final : voice_out::AudoutApi {
  std::thread::id owner;
  std::atomic<int> wrong_thread{0};
  bool init_ok = true, inited = false, started = false;
  std::array<bool, voice_out::kSlots> held{};
  std::deque<int> rel;
  std::array<std::array<int16_t, voice_out::kSlotBytes / 2>, voice_out::kSlots> mem{};
  int double_append = 0, exits = 0, appends = 0;
  uint64_t t = 0;
  void chk() {
    if (std::this_thread::get_id() != owner) ++wrong_thread;
  }
  uint32_t init(uint32_t* r, uint32_t* c) override {
    chk();
    if (!init_ok) return 0x99;
    inited = true;
    *r = 48000;
    *c = 2;
    return 0;
  }
  uint32_t start() override {
    chk();
    started = true;
    return 0;
  }
  uint32_t append(int s, size_t) override {
    chk();
    if (held[size_t(s)]) ++double_append;
    held[size_t(s)] = true;
    ++appends;
    return 0;
  }
  uint32_t wait_released(int* slots, int max, int* n, uint64_t) override {
    chk();
    *n = 0;
    while (!rel.empty() && *n < max) {
      slots[(*n)++] = rel.front();
      rel.pop_front();
    }
    return 0;
  }
  uint32_t stop() override {
    chk();
    started = false;
    return 0;
  }
  void exit() override {
    chk();
    inited = false;
    held.fill(false);
    rel.clear();
    ++exits;
  }
  int16_t* slot_mem(int s) override { return mem[size_t(s)].data(); }
  void wait_wish(uint64_t) override {}
  void wake() override {}
  uint64_t now_us() const override { return t; }
  void play(int k) {
    for (int s = 0; s < voice_out::kSlots && k > 0; ++s) {
      if (!held[size_t(s)]) continue;
      held[size_t(s)] = false;
      rel.push_back(s);
      --k;
    }
  }
};

void output_owner() {
  using namespace voice_out;
  TaskThread owner;
  FakeAudout f;
  f.owner = owner.id();
  int fills = 0;
  OutputOwner o(f, [&](int16_t* st, uint32_t frames, int rate) {
    ++fills;
    CHECK(frames == kFrames && rate == 48000);
    st[0] = 1234;
  });
  auto consistent = [&] {
    const auto mine = o.slots_with_service();
    for (int s = 0; s < kSlots; ++s) {
      if (f.held[size_t(s)] && !mine[size_t(s)]) return false;
    }
    return true;
  };
  owner.run([&] { o.step(); });
  CHECK(!f.inited && fills == 0);   // not wanted: nothing opened
  o.set_want_open(true);
  owner.run([&] { o.step(); });
  CHECK(f.inited && f.started && fills == kSlots && o.state().open);
  CHECK(f.mem[0][0] == 1234);
  for (int i = 0; i < 20; ++i) {
    f.play(1);
    owner.run([&] { o.step(); });
    CHECK(consistent());
  }
  CHECK(fills == kSlots + 20 && f.double_append == 0);
  // a match starts: closed (stop + exit), every slot free again
  o.set_want_open(false);
  owner.run([&] { o.step(); });
  CHECK(!f.inited && !o.state().open && f.exits == 1);
  for (bool w : o.slots_with_service()) CHECK(!w);
  // an init failure: retried only after 3 s
  f.init_ok = false;
  o.set_want_open(true);
  owner.run([&] { o.step(); });
  CHECK(!o.state().open && o.state().errors == 1);
  f.init_ok = true;
  f.t += 1'000'000;
  owner.run([&] { o.step(); });
  CHECK(!o.state().open);
  f.t += 2'500'000;
  owner.run([&] { o.step(); });
  CHECK(o.state().open);
  o.request_shutdown();
  bool more = true;
  owner.run([&] { more = o.step(); });
  CHECK(!more && o.shut_down() && !f.inited);
  CHECK(f.wrong_thread.load() == 0);
}

// ───────────────────────────────────────────── the per-frame decisions ─────────────────────────────────────────────

voice_core::In base_in(double t) {
  voice_core::In in;
  in.now_s = t;
  in.voice_on = true;
  in.linked = true;
  in.engine_off = false;
  in.listed = voice_cap::MicKind::Headset;
  voice_core::PadIn p;
  p.id = 7;
  p.ptt_is_trigger = true;   // ZL
  in.pads.push_back(p);
  return in;
}

void core_ptt_rule() {
  voice_core::Core c;
  voice_core::In in = base_in(0);
  CHECK(!c.update(in).ptt);
  in.pads[0].zl = in.pads[0].ptt = true;
  CHECK(c.update(in).ptt);
  in.focused = false;   // HOME under NoSuspend / an applet over us: never talks
  CHECK(!c.update(in).ptt);
  in.focused = true;
  in.keyboard = true;   // ZL may be the keyboard's
  CHECK(!c.update(in).ptt);
  in.keyboard = false;
  in.binding = true;    // the app is rebinding
  CHECK(!c.update(in).ptt);
  in.binding = false;
  in.voice_on = false;
  CHECK(!c.update(in).ptt);
  in.voice_on = true;
  in.ptt_force = 0;     // automation
  CHECK(!c.update(in).ptt);
  in.ptt_force = -1;
  // ruling 77: a second pad (party) talks for the device too
  voice_core::PadIn p2;
  p2.id = 9;
  p2.ptt_is_trigger = true;
  p2.zl = p2.ptt = true;
  in.pads[0].zl = in.pads[0].ptt = false;
  in.pads.push_back(p2);
  CHECK(c.update(in).ptt);
}

void core_gesture() {
  voice_core::Core c;
  voice_core::In in = base_in(0);
  // ZL first: talking
  in.pads[0].zl = in.pads[0].ptt = true;
  voice_core::Out o = c.update(in);
  CHECK(o.ptt && !o.cancel_triggers);
  // ZR joins: the press is the gesture's: push-to-talk stops with no tail, ZR's touch is cancelled, released once
  in.now_s = 0.05;
  in.pads[0].zr = true;
  o = c.update(in);
  CHECK(!o.ptt && o.cancel_tail && o.cancel_triggers && o.release_triggers && o.gesture_pad == 7);
  CHECK(o.toggle < 0 && o.gesture < 0.2f);
  in.now_s = 0.3;
  o = c.update(in);
  CHECK(!o.release_triggers && o.cancel_triggers && o.toggle < 0 && o.gesture > 0.4f && o.gesture < 0.6f);
  in.now_s = 0.56;
  o = c.update(in);
  CHECK(o.toggle == 1 && o.cancel_triggers);   // "Hep açık" on
  in.always_on = true;
  in.now_s = 1.5;
  o = c.update(in);
  CHECK(o.toggle < 0 && o.cancel_triggers && !o.ptt);   // one toggle per press
  // ZR let go, ZL still held: still the gesture's press (no talking, no ZR touch) until both are up
  in.pads[0].zr = false;
  in.now_s = 1.6;
  o = c.update(in);
  CHECK(o.cancel_triggers && !o.ptt);
  in.pads[0].zl = in.pads[0].ptt = false;
  in.now_s = 1.7;
  o = c.update(in);
  CHECK(!o.cancel_triggers);
  // a new press of both toggles back
  in.pads[0].zl = in.pads[0].ptt = in.pads[0].zr = true;
  in.now_s = 2.0;
  c.update(in);
  in.now_s = 2.6;
  o = c.update(in);
  CHECK(o.toggle == 0);
  // let go before 0.5 s: nothing
  in.always_on = false;
  in.pads[0].zl = in.pads[0].ptt = in.pads[0].zr = false;
  in.now_s = 3.0;
  c.update(in);
  in.pads[0].zl = in.pads[0].ptt = in.pads[0].zr = true;
  in.now_s = 3.1;
  c.update(in);
  in.pads[0].zr = in.pads[0].zl = in.pads[0].ptt = false;
  in.now_s = 3.4;
  o = c.update(in);
  CHECK(o.toggle < 0 && !o.cancel_triggers);
  // a rebinding or a software keyboard takes the pads: no gesture, and "Hep açık" is not turned off by it
  in.always_on = true;
  in.binding = true;
  in.pads[0].zl = in.pads[0].ptt = in.pads[0].zr = true;
  in.now_s = 3.5;
  o = c.update(in);
  in.now_s = 4.2;
  o = c.update(in);
  CHECK(o.toggle < 0 && !o.cancel_triggers && !o.ptt);
  in.binding = false;
  in.keyboard = true;
  in.now_s = 4.3;
  o = c.update(in);
  in.now_s = 5.0;
  o = c.update(in);
  CHECK(o.toggle < 0 && !o.cancel_triggers && !o.ptt);
  in.keyboard = false;
  in.always_on = false;
  in.pads[0].zl = in.pads[0].ptt = in.pads[0].zr = false;
  in.now_s = 5.1;
  c.update(in);
  // voice off: no gesture at all
  in.voice_on = false;
  in.pads[0].zl = in.pads[0].zr = true;
  in.now_s = 6.0;
  o = c.update(in);
  in.now_s = 7.0;
  o = c.update(in);
  CHECK(o.toggle < 0 && !o.cancel_triggers);
}

void core_resume() {
  voice_core::Core c;
  voice_core::In in = base_in(10);
  in.always_on = true;
  in.engine_capture_wanted = true;
  CHECK(c.update(in).want_capture);
  // HOME 5 s: capture stopped and dropped, push-to-talk up with no tail, "Hep açık" off, re-link once
  in.pads[0].zl = in.pads[0].ptt = true;
  c.on_resume(5.0, 15.0);
  in.now_s = 15.0;
  voice_core::Out o = c.update(in);
  CHECK(o.stop_capture && !o.ptt && o.cancel_tail && o.toggle == 0 && o.unlink && !o.want_capture);
  CHECK(!o.want_output);
  in.always_on = false;
  in.now_s = 15.02;
  o = c.update(in);
  CHECK(!o.unlink && !o.stop_capture && o.ptt && o.want_capture);
  // the Wi-Fi was not back: "no voice server" within 20 s: one more re-link 10 s later, only once
  in.engine_no_voice_server = true;
  in.now_s = 24.0;
  o = c.update(in);
  CHECK(!o.unlink);
  in.now_s = 33.9;
  CHECK(!c.update(in).unlink);
  in.now_s = 34.1;
  CHECK(c.update(in).unlink);
  in.now_s = 60.0;
  CHECK(!c.update(in).unlink);
  CHECK(c.relinks() == 2);
  // a short gap (< 2 s): capture stopped, no re-link
  c.on_resume(1.2, 70.0);
  in.now_s = 70.0;
  o = c.update(in);
  CHECK(o.stop_capture && !o.unlink);
  // RV-E3: HOME acts on the mode in effect (In::always_on = AppMachine::voice_always_on_now), never on the saved choice:
  // after the first HOME closed it (the app keeps Ayarlar' saved Hep açık) this one has nothing to turn off
  CHECK(o.toggle < 0);
  // a "Hep açık" this run's ZL+ZR opened (Ayarlar says Bas-konuş) goes off at HOME the same way (the app does not save it)
  in.always_on = true;
  in.now_s = 71.0;
  c.update(in);
  c.on_resume(1.2, 72.0);
  in.now_s = 72.0;
  CHECK(c.update(in).toggle == 0);
  // RV2-P2: HOME / sleep while the inline keyboard is up (a room text field) or a button is being rebound: the gesture is
  // off then, but the resume frame still turns this run's "Hep açık" off; once, and the capture waits for the next frame
  for (int pass = 0; pass < 2; ++pass) {
    voice_core::Core k;
    voice_core::In ki = base_in(80);
    ki.always_on = true;
    ki.engine_capture_wanted = true;
    (pass == 0 ? ki.keyboard : ki.binding) = true;
    CHECK(!k.update(ki).ptt);
    k.on_resume(4.0, 85.0);
    ki.now_s = 85.0;
    voice_core::Out ko = k.update(ki);
    CHECK(ko.toggle == 0 && ko.stop_capture && !ko.want_capture);
    ki.always_on = false;   // the app applied VoiceToggleOpenMic 0
    ki.now_s = 85.02;
    ko = k.update(ki);
    CHECK(ko.toggle < 0);
    (pass == 0 ? ki.keyboard : ki.binding) = false;
    ki.now_s = 85.04;
    CHECK(k.update(ki).toggle < 0);
  }
  // voice off: HOME has nothing to turn off (nothing toggles while voice chat is off)
  voice_core::Core off;
  voice_core::In oi = base_in(90);
  oi.always_on = true;
  oi.voice_on = false;
  off.update(oi);
  off.on_resume(4.0, 95.0);
  oi.now_s = 95.0;
  CHECK(off.update(oi).toggle < 0);
}

void core_probe_and_devices() {
  voice_core::Core c;
  voice_core::In in = base_in(0);
  in.linked = false;
  in.engine_off = true;
  in.listed = voice_cap::MicKind::Unknown;
  CHECK(c.update(in).probe);   // at start
  in.now_s = 1;
  CHECK(!c.update(in).probe);
  in.linked = true;            // room entry
  in.now_s = 2;
  CHECK(c.update(in).probe);
  in.now_s = 3;
  CHECK(!c.update(in).probe);
  in.board_open = true;        // every 5 s with a board up
  in.now_s = 6.9;
  CHECK(!c.update(in).probe);
  in.now_s = 7.1;
  CHECK(c.update(in).probe);
  in.board_open = false;
  in.listed = voice_cap::MicKind::None;   // nothing listed: a press probes (plug the headset in, press ZL)
  in.now_s = 8;
  in.pads[0].zl = in.pads[0].ptt = true;
  voice_core::Out o = c.update(in);
  CHECK(o.probe && o.ptt && !o.want_capture);
  in.engine_capture_wanted = true;
  in.now_s = 8.1;
  CHECK(!c.update(in).want_capture);   // nothing listed: no open
  in.listed = voice_cap::MicKind::Headset;
  CHECK(c.update(in).want_capture);
  in.no_mic = true;                    // a token source: the real microphone never
  CHECK(!c.update(in).want_capture);
  in.no_mic = false;
  // the room output: a voice link and no match; the match's voice goes through the game's callback
  in.engine_off = false;
  CHECK(c.update(in).want_output);
  in.session_active = true;
  CHECK(!c.update(in).want_output);
  in.session_active = false;
  in.voice_on = false;
  CHECK(!c.update(in).want_output && !c.update(in).want_capture);
}

// [v3-voice2] V3R-2 (ruling 75: a clear mark while the microphone is open). The UI draws "Mikrofon açık" in "Hep açık"
// while can_talk || mic_live (ui open_mic_shown). A frame here is the main thread's order: read the owner's state, decide
// the marks (what this frame draws), post the wish; then the service delivers one 20 ms buffer and the owner passes it on.
// Every buffer the engine gets must follow a frame that drew the mark: a microphone silent for 2 s that speaks again
// (pass 0) and an empty jack that gets a headset while it is open (pass 1) included, although can_talk is false then
// (the board's "yalnız dinliyorsun", the seats' struck microphone).
void mic_marks_follow_the_capture() {
  using namespace voice_cap;
  for (int pass = 0; pass < 2; ++pass) {
    TaskThread owner;
    FakeAudin f;
    f.owner = owner.id();
    std::vector<int16_t> got;
    CaptureOwner o(f, [&](const int16_t* s, size_t n) { got.insert(got.end(), s, s + n); });
    voice_core::MicMarks marks;
    voice_core::MicMarks::View view;
    const bool want = true;   // "Hep açık" in a room with an input listed: the core wants the capture
    bool shown = false;       // the last frame drew the mark
    int sent_unmarked = 0;    // buffers that reached the engine after a frame without the mark
    auto frame = [&] {
      view = marks.update(o.state(), false, want);
      shown = view.can_talk || view.mic_live;
      o.set_want_open(want);
    };
    auto service = [&](int16_t value) {
      f.t += 20'000;
      f.deliver(1, value);
      const size_t before = got.size();
      owner.run([&] { o.step(); });
      if (got.size() > before && !shown) ++sent_unmarked;
    };
    o.request_probe();
    owner.run([&] { o.step(); });
    frame();
    CHECK(shown);   // the wish: the mark is up before the owner opens anything
    owner.run([&] { o.step(); });
    CHECK(o.state().open);
    if (pass == 0) {
      for (int i = 0; i < 25; ++i) {   // 0.5 s of speech
        frame();
        service(1500);
      }
      CHECK(view.can_talk && view.mic_live);
    }
    for (int i = 0; i < 115; ++i) {   // 2.3 s of exact zeros (a mute, a gate; or nothing in the jack)
      frame();
      service(0);
    }
    frame();
    CHECK(o.state().open && o.state().silent);
    CHECK(!view.can_talk);           // the board's warning and the seats' struck microphone
    CHECK(view.mic_live && shown);   // the microphone is open: the mark stays
    const size_t before = got.size();
    for (int i = 0; i < 5; ++i) {    // the player speaks again / plugs a headset in
      frame();
      service(1500);
    }
    CHECK(got.size() > before);
    CHECK(sent_unmarked == 0);
    frame();
    CHECK(view.can_talk && shown);
    o.request_shutdown();
    bool more = true;
    owner.run([&] { more = o.step(); });
    CHECK(!more && !f.dev);
  }
  // nothing listed: the core never wants the capture, nothing opens and nothing is sent: no mark (RV2-P9, listen only)
  {
    TaskThread owner;
    FakeAudin f;
    f.owner = owner.id();
    f.names.clear();
    CaptureOwner o(f, [](const int16_t*, size_t) {});
    voice_core::MicMarks marks;
    o.request_probe();
    owner.run([&] { o.step(); });
    CHECK(o.state().listed == MicKind::None);
    const voice_core::MicMarks::View v = marks.update(o.state(), false, false);
    CHECK(!v.can_talk && !v.mic_live);
    o.request_shutdown();
    owner.run([&] { o.step(); });
  }
  // push-to-talk idle (closed, not wanted): can talk, nothing live; a token source talks through the engine
  {
    voice_core::MicMarks marks;
    CapState st;
    st.listed = MicKind::Headset;
    voice_core::MicMarks::View v = marks.update(st, false, false);
    CHECK(v.can_talk && !v.mic_live);
    v = marks.update(CapState{}, true, false);
    CHECK(v.can_talk && !v.mic_live);
  }
}

}  // namespace

// [v3.1 VOICE8] the voice4 / voice7 knob of the NRO name
static void talkers_knob_tokens() {
  auto name = [](const char* n) {
    return [n](const char* t) {   // the token rule of perf::name_has_token: whole words between '_' '-' '.'
      std::string s = std::string("_") + n + "_";
      for (char& c : s) c = (c == '-' || c == '.') ? '_' : c;
      return s.find(std::string("_") + t + "_") != std::string::npos;
    };
  };
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_test"), 4) == 4);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_test_voice7"), 4) == 7);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_test_voice4"), 7) == 4);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_voice7_voice4_perf"), 4) == 4);   // voice4 wins
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_novoice"), 4) == 4);              // not a talker token
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("x"), 0) == 1 && blt2::switch_host::voice_core::talkers_knob(name("x"), 9) == 7);
  // [v3.1 DEFAULTS153] the shipped build default is 7 (PLAN 8.1 ruling 153): every shipped name decodes / hosts 7 talkers,
  // "voice4" is the way back, "voice7" is a no-op (the 31f TEST NROs carry it)
  CHECK(BLT2_SWITCH_VOICE_TALKERS == 7);
  const int d = BLT2_SWITCH_VOICE_TALKERS;
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast"), d) == 7);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_test"), d) == 7);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_test_31f_voice7_perf"), d) == 7);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_voice4"), d) == 4);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_test-voice4.perf"), d) == 4);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_voice7_voice4"), d) == 4);
  CHECK(blt2::switch_host::voice_core::talkers_knob(name("octoblast_voice4x"), d) == 7);   // whole words only
}

int main() {
  talkers_knob_tokens();
  pcm_formats_and_mean();
  pcm_resample_streaming();
  mic_names();
  capture_owner_jack();
  capture_owner_usb_first_and_unusable();
  output_owner();
  core_ptt_rule();
  core_gesture();
  core_resume();
  core_probe_and_devices();
  mic_marks_follow_the_capture();
  if (g_fail) {
    std::fprintf(stderr, "test_voice_switch_core: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("test_voice_switch_core: OK\n");
  return 0;
}
