// android/tests/mic_session_test.cpp -- AND-10: the Android microphone session's rules against a fake device and a fake platform
// (permission denied, device busy, route change, unplug, background / foreground, quick cycles). Host test, no Android runtime.
// Build and run: android/tools/and10_hosttest.sh
#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../src/voice_mic_session.h"

using namespace octo_voice;

namespace {
int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                       \
  do {                                                                                 \
    ++g_checks;                                                                        \
    if (!(c)) {                                                                        \
      ++g_fail;                                                                        \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);                         \
    }                                                                                  \
  } while (0)

struct FakePort : MicPort {
  std::deque<OpenStatus> script;   // next open results (empty: Ok)
  int opens = 0, closes = 0, open_now = 0, max_open = 0, attempts = 0;
  FrameFn fn = nullptr;
  void* user = nullptr;
  MicParams last;
  std::mutex mu;   // the device thread (deliver) against the session's open / close
  OpenStatus open(const MicParams& p, FrameFn f, void* u) override {
    std::lock_guard<std::mutex> g(mu);
    ++attempts;
    last = p;
    OpenStatus s = OpenStatus::Ok;
    if (!script.empty()) {
      s = script.front();
      script.pop_front();
    }
    if (s != OpenStatus::Ok) return s;
    ++opens;
    ++open_now;
    if (open_now > max_open) max_open = open_now;
    fn = f;
    user = u;
    return s;
  }
  void close() override {
    std::lock_guard<std::mutex> g(mu);
    ++closes;
    --open_now;
  }
  void deliver(size_t n) {
    std::vector<int16_t> b(n, 100);
    std::lock_guard<std::mutex> g(mu);
    if (fn && open_now > 0) fn(user, b.data(), n);
  }
};

struct FakePlat : MicPlatform {
  AskState ask = AskState::NotAsked;
  int requests = 0, settings = 0;
  Card card = Card::None;
  std::vector<std::string> lines;
  AskState ask_state() override { return ask; }
  void request_permission() override { ++requests; }
  void open_settings() override { ++settings; }
  void set_card(Card c) override { card = c; }
  void log(const std::string& l) override { lines.push_back(l); }
};

std::atomic<size_t> g_frames{0};
void sink(void*, const int16_t*, size_t n) { g_frames += n; }

MicParams mp(int preset = 0) {
  MicParams p;
  p.preset = preset;
  return p;
}

void permission_flow() {
  FakePort port;
  FakePlat pl;
  MicSession s(port, pl);
  // first use: not asked -> the system dialog, no card, nothing opened
  CHECK(s.request_open(mp(), sink, nullptr, 0) == OpenStatus::Permission);
  CHECK(pl.requests == 1 && pl.card == Card::None && port.attempts == 0 && s.state() == State::NeedPermission && !s.wanted());
  // granted: the player presses talk again
  pl.ask = AskState::Granted;
  s.on_permission_result(true, 10);
  CHECK(s.state() == State::Closed);
  CHECK(s.request_open(mp(), sink, nullptr, 20) == OpenStatus::Ok && s.state() == State::Running && port.opens == 1);
  s.request_close(30);
  CHECK(s.state() == State::Closed && port.closes == 1);

  // denied (can ask again): card 1; "Tekrar sor" asks again; denied for good: card 2; settings button; dismiss
  FakePort p2;
  FakePlat q;
  MicSession t(p2, q);
  q.ask = AskState::DeniedCanAsk;
  CHECK(t.request_open(mp(), sink, nullptr, 0) == OpenStatus::Permission);
  CHECK(q.card == Card::Denied && q.requests == 0 && p2.attempts == 0);
  t.on_wish(Wish::AskAgain, 1);
  CHECK(q.requests == 1);
  q.ask = AskState::DeniedForever;
  t.on_permission_result(false, 2);
  CHECK(q.card == Card::DeniedForever);
  t.on_wish(Wish::OpenSettings, 3);
  CHECK(q.settings == 1);
  t.on_wish(Wish::Dismiss, 4);
  CHECK(q.card == Card::None);
  // the player allowed it in the settings and comes back: the card is gone, talk works
  q.card = Card::DeniedForever;
  q.ask = AskState::Granted;
  t.set_background(true, 5);
  t.set_background(false, 6);
  CHECK(q.card == Card::None);
  CHECK(t.request_open(mp(), sink, nullptr, 7) == OpenStatus::Ok);

  // voice switched on in Ayarlar: asks only the first time
  FakePort p3;
  FakePlat r;
  MicSession u(p3, r);
  u.on_wish(Wish::AskIfNeeded, 0);
  CHECK(r.requests == 1);
  r.ask = AskState::Granted;
  u.on_wish(Wish::AskIfNeeded, 1);
  CHECK(r.requests == 1);
  r.ask = AskState::DeniedForever;
  u.on_wish(Wish::AskIfNeeded, 2);
  CHECK(r.requests == 1);   // never asks when the system will not show it

  // permission taken away while it runs (settings): the stream's error, then the card; granting reopens at once
  FakePort p4;
  FakePlat v;
  v.ask = AskState::Granted;
  MicSession w(p4, v);
  CHECK(w.request_open(mp(), sink, nullptr, 0) == OpenStatus::Ok);
  v.ask = AskState::DeniedCanAsk;
  w.on_port_error(PortError::Permission);
  w.tick(10);
  CHECK(w.state() == State::NeedPermission && v.card == Card::Denied && p4.open_now == 0);
  v.ask = AskState::Granted;
  w.on_permission_result(true, 20);
  CHECK(w.state() == State::Running && p4.open_now == 1 && v.card == Card::None);
}

void device_busy_and_errors() {
  FakePort port;
  FakePlat pl;
  pl.ask = AskState::Granted;
  MicSession s(port, pl);
  // busy at the first open (another app, a call): the host is told, nothing stays open, the next open works
  port.script = {OpenStatus::Busy};
  CHECK(s.request_open(mp(), sink, nullptr, 0) == OpenStatus::Busy);
  CHECK(s.state() == State::Failed && !s.wanted() && port.open_now == 0);
  CHECK(s.request_open(mp(), sink, nullptr, 1) == OpenStatus::Ok && s.state() == State::Running);
  // unplugged while running: reopened after 300 ms; two failed tries, then it works
  port.script = {OpenStatus::NoDevice, OpenStatus::Failed};
  s.on_port_error(PortError::Disconnected);
  s.tick(100);
  CHECK(s.state() == State::Retrying && port.open_now == 0);
  s.tick(300);   // too early (retry_at = 100 + 300)
  CHECK(port.attempts == 2 && s.state() == State::Retrying);
  s.tick(401);
  CHECK(port.attempts == 3 && s.state() == State::Retrying);   // first retry failed
  s.tick(401 + 1001);
  CHECK(port.attempts == 4 && s.state() == State::Retrying);   // second failed
  s.tick(401 + 1001 + 3001);
  CHECK(s.state() == State::Running && port.open_now == 1);
  // three failures in a row: it gives up until the next open
  port.script = {OpenStatus::Failed, OpenStatus::Failed, OpenStatus::Failed, OpenStatus::Failed};
  s.on_port_error(PortError::Disconnected);
  int64_t t = 10000;
  s.tick(t);
  for (int i = 0; i < 6; ++i) s.tick(t += 3500);
  CHECK(s.state() == State::Failed && port.open_now == 0);
  const int a = port.attempts;
  s.tick(t += 10000);
  CHECK(port.attempts == a);   // no more tries
  port.script.clear();
  CHECK(s.request_open(mp(), sink, nullptr, t + 1) == OpenStatus::Ok && s.state() == State::Running);
  // closing while it retries: nothing is opened later
  port.script = {OpenStatus::Failed};
  s.on_port_error(PortError::Disconnected);
  s.tick(t + 10);
  s.request_close(t + 20);
  s.tick(t + 5000);
  CHECK(s.state() == State::Closed && port.open_now == 0);
}

void route_changes() {
  FakePort port;
  FakePlat pl;
  pl.ask = AskState::Granted;
  MicSession s(port, pl);
  s.on_route(Route::Speaker, 0);
  CHECK(port.opens == 0);   // not running: nothing to reopen
  CHECK(s.request_open(mp(1), sink, nullptr, 1) == OpenStatus::Ok && port.last.preset == 1);
  s.on_route(Route::Speaker, 2);
  CHECK(port.opens == 1);   // same route
  s.on_route(Route::Wired, 3);   // a headset is plugged in: the microphone follows
  CHECK(port.opens == 2 && port.closes == 1 && port.open_now == 1 && s.stats().route_reopens == 1);
  s.on_route(Route::Bluetooth, 4);
  CHECK(port.opens == 3 && port.max_open == 1);
  // route change while the reopen fails: retried by the ticker
  port.script = {OpenStatus::Failed};
  s.on_route(Route::Speaker, 5);
  CHECK(s.state() == State::Retrying);
  s.tick(400);
  CHECK(s.state() == State::Running && port.open_now == 1);
  // route change in the background: nothing opens
  s.set_background(true, 500);
  s.on_route(Route::Wired, 501);
  CHECK(port.open_now == 0 && s.state() == State::Suspended);
  s.set_background(false, 502);
  CHECK(port.open_now == 1 && s.state() == State::Running);
}

void background_cycles() {
  FakePort port;
  FakePlat pl;
  pl.ask = AskState::Granted;
  MicSession s(port, pl);
  CHECK(s.request_open(mp(), sink, nullptr, 0) == OpenStatus::Ok);
  s.set_background(true, 1);
  CHECK(port.open_now == 0 && s.state() == State::Suspended && s.wanted());   // the microphone is released
  s.set_background(true, 2);   // twice: no effect
  CHECK(port.closes == 1);
  s.set_background(false, 3);
  CHECK(port.open_now == 1 && s.state() == State::Running);
  // opened while hidden (the host's tail): held back, opens on return
  s.request_close(4);
  s.set_background(true, 5);
  CHECK(s.request_open(mp(), sink, nullptr, 6) == OpenStatus::Ok && port.open_now == 0 && s.state() == State::Suspended);
  s.set_background(false, 7);
  CHECK(port.open_now == 1);
  // close in the background: nothing opens on return
  s.set_background(true, 8);
  s.request_close(9);
  s.set_background(false, 10);
  CHECK(port.open_now == 0 && s.state() == State::Closed);
  // a call took the microphone: the return finds it busy, the ticker gets it later
  CHECK(s.request_open(mp(), sink, nullptr, 11) == OpenStatus::Ok);
  s.set_background(true, 12);
  port.script = {OpenStatus::Busy, OpenStatus::Busy};
  s.set_background(false, 13);
  CHECK(s.state() == State::Retrying && port.open_now == 0);
  s.tick(400);   // the second try: still busy
  CHECK(s.state() == State::Retrying && port.open_now == 0);
  s.tick(1500);  // the call is over
  CHECK(s.state() == State::Running && port.open_now == 1);
  // quick cycles: 200 background / foreground flips, never two streams, ends open
  const int before = port.opens;
  for (int i = 0; i < 200; ++i) {
    s.set_background(true, 6000 + 2 * i);
    s.set_background(false, 6001 + 2 * i);
  }
  CHECK(port.open_now == 1 && port.max_open == 1 && port.opens - before == 200 && s.state() == State::Running);
  // the same through the host's side: open twice in a row keeps one stream
  CHECK(s.request_open(mp(), sink, nullptr, 9000) == OpenStatus::Ok && port.open_now == 1 && port.max_open == 1);
  s.request_close(9001);
  CHECK(port.open_now == 0);
  // no permission when it comes back (revoked while away): the card, no stream
  CHECK(s.request_open(mp(), sink, nullptr, 9100) == OpenStatus::Ok);
  s.set_background(true, 9101);
  pl.ask = AskState::DeniedForever;
  s.set_background(false, 9102);
  CHECK(port.open_now == 0 && s.state() == State::NeedPermission && pl.card == Card::DeniedForever);
}

// frames come from the device's thread while the activity flips background / foreground and the ticker runs
void threads() {
  FakePort port;
  FakePlat pl;
  pl.ask = AskState::Granted;
  MicSession s(port, pl);
  CHECK(s.request_open(mp(), sink, nullptr, 0) == OpenStatus::Ok);
  std::atomic<bool> stop{false};
  std::thread dev([&] {
    while (!stop.load()) {
      port.deliver(480);   // reads port.fn: racy by design in the fake only when closing; the session itself is under test
      std::this_thread::yield();
    }
  });
  std::thread tk([&] {
    for (int i = 0; i < 2000; ++i) {
      s.on_port_error(PortError::Other);
      s.tick(100000 + i * 5000);
    }
  });
  for (int i = 0; i < 2000; ++i) {
    s.set_background(i % 2 == 0, 200000 + i);
    s.on_route(Route(1 + i % 3), 200000 + i);
  }
  tk.join();
  stop = true;
  dev.join();
  s.set_background(false, 300000);
  s.tick(400000);
  s.tick(500000);
  CHECK(port.max_open <= 1 && port.open_now >= 0 && port.open_now <= 1);
  s.request_close(600000);
  CHECK(port.open_now == 0);
}
}  // namespace

int main() {
  permission_flow();
  device_busy_and_errors();
  route_changes();
  background_cycles();
  threads();
  std::printf("mic_session_test: %d checks, %d failures\n", g_checks, g_fail);
  return g_fail == 0 ? 0 : 1;
}
