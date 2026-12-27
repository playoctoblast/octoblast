// app20/tests/session_starter/session_starter_test.cpp -- [3.7 X-KONSOL H-128 / H-029] a session built beside the drawing loop
// (host/common/session_starter.h) with a build that takes 5 s, on a loop that draws a frame every 16 ms: the frames keep coming, a leave
// is answered in its frame, nothing is used after it was freed. Built twice: address sanitizer and thread sanitizer (CTest
// session_starter_asan / _tsan). The session is a fake that counts who touches it and when; no emulator, no app.
#include "host/common/session_starter.h"

#include <cstdio>
#include <mutex>
#include <set>

using namespace blt2;
using host::common::SessionStarter;
using host::common::StartHooks;
using What = SessionStarter::What;
using Clock = std::chrono::steady_clock;

namespace {

int g_fail = 0, g_checks = 0;
#define CHECK(c) \
  do { \
    ++g_checks; \
    if (!(c)) { \
      ++g_fail; \
      std::printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); \
    } \
  } while (0)

std::atomic<int> g_alive{0}, g_most_alive{0}, g_created{0};
std::vector<std::string> g_told;   // what the process-wide calls and the session were told (the loop's thread only)

struct FakeSession final : session::EngineSession {
  std::shared_ptr<session::ReplaySink> sink;
  std::vector<int> memory = std::vector<int>(1 << 16, 7);   // something the address sanitizer can see freed
  session::SessionStats st;
  int steps = 0;
  explicit FakeSession(const session::SessionConfig& c) : sink(c.replay_sink) {
    ++g_created;
    const int n = ++g_alive;
    if (n > g_most_alive) g_most_alive = n;
    if (sink) {
      sink->sim_identity("sim", "class");
      sink->identity("static", "class", "jit");
    }
  }
  ~FakeSession() override { --g_alive; }
  void step() override {
    ++steps;
    memory[size_t(steps) % memory.size()] += 1;
    if (sink) sink->mark(session::ReplayMark{});
  }
  void after_present() override {}
  session::FrameView frame() const override { return {}; }
  const session::SessionStats& stats() const override { return st; }
  session::SessionPhase phase() const override { return session::SessionPhase::Booting; }
  std::vector<session::SessionEvent> take_events() override { return {}; }
  bool handle_sdl_event(const SDL_Event&) override { return false; }
  void set_input_blocked(bool b) override { g_told.push_back(b ? "blocked" : "unblocked"); }
  void set_paused(bool p) override { g_told.push_back(p ? "paused" : "running"); }
  void set_sound_on(bool) override {}
  void set_match_host_gone(bool g) override { g_told.push_back(g ? "host gone" : "host here"); }
  const uint8_t* main_ram() const override { return nullptr; }
  uint32_t main_ram_size() const override { return 0; }
};

struct Recorder final : session::ReplaySink {   // the app's: only ever called on the loop's thread
  std::thread::id loop = std::this_thread::get_id();
  std::vector<std::string> calls;
  void say(const char* s) {
    CHECK(std::this_thread::get_id() == loop);
    calls.push_back(s);
  }
  void identity(const std::string&, const std::string&, const std::string&) override { say("identity"); }
  void sim_identity(const std::string&, const std::string&) override { say("sim"); }
  void seed(const session::ReplaySeedPoint&, std::vector<session::ReplayBlob>) override { say("seed"); }
  void set(const session::ReplaySet&) override { say("set"); }
  void mark(const session::ReplayMark&) override { say("mark"); }
};

double secs(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

StartHooks slow(int ms, bool fail = false) {
  StartHooks h;
  h.stack = size_t(1) << 20;
  h.create = [ms, fail](session::SessionConfig& c, std::string* err) -> std::unique_ptr<session::EngineSession> {
    auto s = std::make_unique<FakeSession>(c);   // half built for the whole wait, as the emulator's memory is
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    if (fail) {
      *err = "no game image";
      return nullptr;
    }
    return s;
  };
  return h;
}

// the hosts' loop: poll, step the session when there is one, a 16 ms frame
struct Loop {
  SessionStarter starter;
  std::unique_ptr<session::EngineSession> session;
  std::vector<What> seen;
  SessionStarter::Result last;
  int frames = 0;
  double longest = 0;
  Clock::time_point prev = Clock::now();
  void frame() {
    longest = std::max(longest, secs(prev));
    prev = Clock::now();
    SessionStarter::Result r = starter.poll();
    if (r.what != What::None) {
      seen.push_back(r.what);
      if (r.what == What::Ready) {
        session = std::move(r.session);
        starter.apply_noted(*session);
      }
      last = std::move(r);
    }
    if (session) session->step();
    ++frames;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  bool until_seen(size_t n, double limit_s) {
    const auto t0 = Clock::now();
    while (seen.size() < n && secs(t0) < limit_s) frame();
    return seen.size() >= n;
  }
};

void frames_keep_coming_while_a_session_is_built_for_5_s() {
  Loop l;
  auto rec = std::make_shared<Recorder>();
  session::SessionConfig c;
  c.replay_sink = rec;
  int prepared = 0;
  StartHooks h = slow(5000);
  h.prepare = [&] { ++prepared; };
  g_told.clear();
  l.starter.start(c, h);
  CHECK(prepared == 1 && l.starter.busy() && l.starter.wanted() && !l.session);
  app::AppRequests r;   // the Tab menu's state and the host's leave come while there is no session yet: the last word counts
  r.input_blocked = true;
  r.durum_app_part = "bets";
  l.starter.note(r);
  r = app::AppRequests{};
  r.input_blocked = false;
  r.match_host_gone = true;
  l.starter.note(r);
  l.prev = Clock::now();
  CHECK(l.until_seen(1, 20));
  CHECK(l.seen[0] == What::Ready && l.session && !l.starter.busy());
  CHECK(l.frames > 200);           // 5 s of 16 ms frames (a loaded machine draws fewer)
  CHECK(l.longest < 0.5);          // the picture never stood still
  CHECK(l.last.polls >= unsigned(l.frames) - 1 && l.last.build_ms >= 4900 && l.last.longest_ms < 500);
  CHECK((g_told == std::vector<std::string>{"part bets", "unblocked", "host gone"}));
  CHECK((rec->calls == std::vector<std::string>{"sim", "identity", "mark"}));   // in create's order, then the first step's own
  for (int i = 0; i < 5; ++i) l.frame();
  CHECK(rec->calls.size() == 8);
  l.session.reset();
  CHECK(g_alive == 0);
}

void a_leave_is_answered_at_once_and_the_recorder_is_left_alone() {
  Loop l;
  auto rec = std::make_shared<Recorder>();
  session::SessionConfig c;
  c.replay_sink = rec;
  l.starter.start(c, slow(1500));
  for (int i = 0; i < 10; ++i) l.frame();
  const auto t0 = Clock::now();
  l.starter.drop();
  CHECK(secs(t0) < 0.05);
  CHECK(!l.starter.wanted() && l.starter.busy());
  rec->calls.push_back("closed by the app");   // the recording ends while the thread still runs
  CHECK(l.until_seen(1, 10));
  CHECK(l.seen[0] == What::Dropped && !l.session && !l.starter.busy() && g_alive == 0);
  CHECK(l.longest < 0.5);
  CHECK(rec->calls.size() == 1);
  for (int i = 0; i < 5; ++i) l.frame();
  CHECK(l.seen.size() == 1);   // said once
}

void a_second_start_right_after_waits_without_stopping_the_loop() {
  Loop l;
  session::SessionConfig a, b, d;
  a.player_name = "first";
  b.player_name = "second";
  d.player_name = "third";
  g_most_alive = 0;
  g_created = 0;
  l.starter.start(a, slow(1000));
  for (int i = 0; i < 5; ++i) l.frame();
  l.starter.drop();
  bool prepared_b = false, prepared_d = false;
  StartHooks hb = slow(300), hd = slow(300);
  hb.prepare = [&] { prepared_b = true; };
  hd.prepare = [&] { prepared_d = true; };
  l.starter.start(b, hb);
  CHECK(!prepared_b);   // not while the unwanted one still has the emulator
  l.frame();
  l.starter.start(d, hd);   // the last start counts
  CHECK(l.until_seen(1, 10));
  CHECK(l.seen[0] == What::Ready && l.last.cfg.player_name == "third" && prepared_d && !prepared_b);
  CHECK(g_created == 2 && g_most_alive == 1);   // one emulator at a time
  CHECK(l.longest < 0.5);
  l.session.reset();
  CHECK(g_alive == 0);
}

void a_failed_build_says_why_and_the_next_start_works() {
  Loop l;
  l.starter.start({}, slow(100, true));
  CHECK(l.until_seen(1, 10));
  CHECK(l.seen[0] == What::Failed && l.last.error == "no game image" && !l.session && !l.starter.busy());
  l.starter.start({}, slow(100));
  CHECK(l.until_seen(2, 10));
  CHECK(l.seen[1] == What::Ready && l.session);
  l.session.reset();
  l.starter.start({}, slow(100, true));   // failed and not wanted any more: no error card for a game nobody waits for
  l.starter.drop();
  CHECK(l.until_seen(3, 10));
  CHECK(l.seen[2] == What::Dropped);
}

void a_renderer_that_needs_the_loop_is_built_on_it() {
  Loop l;
  StartHooks h = slow(50);
  std::thread::id at;
  h.on_loop = true;
  h.begin = [] { CHECK(!"the thread's core and priority are not the loop's"); };
  h.create = [&at](session::SessionConfig& c, std::string*) -> std::unique_ptr<session::EngineSession> {
    at = std::this_thread::get_id();
    return std::make_unique<FakeSession>(c);
  };
  l.starter.start({}, h);
  CHECK(at == std::this_thread::get_id() && !l.session);
  l.frame();
  CHECK(l.session && l.seen.size() == 1 && l.seen[0] == What::Ready);
  l.session.reset();
}

void leaving_in_every_frame_of_a_build() {
  for (int n = 0; n < 24; ++n) {
    Loop l;
    l.starter.start({}, slow(150));
    for (int i = 0; i < n; ++i) l.frame();
    if (l.session) {
      l.session.reset();
    } else {
      l.starter.drop();
      CHECK(l.until_seen(1, 5));
      CHECK(l.seen[0] == What::Dropped);
    }
    CHECK(g_alive == 0 && !l.starter.busy());
  }
}

void closing_the_app_while_a_session_is_built() {
  for (const int frames : {0, 3, 20}) {
    Loop l;
    l.starter.start({}, slow(200));
    for (int i = 0; i < frames; ++i) l.frame();
    l.starter.shutdown();
    CHECK(!l.starter.busy());
    l.session.reset();
    CHECK(g_alive == 0);
  }
  {
    SessionStarter s;   // ... and the object itself going away
    s.start({}, slow(100));
    s.drop();
    s.start({}, slow(100));
  }
  CHECK(g_alive == 0);
}

}  // namespace

namespace blt2::session {   // what the header names; the real ones are the session's
std::unique_ptr<EngineSession> EngineSession::create(const SessionConfig& c, std::string*) { return std::make_unique<FakeSession>(c); }
void durum_set_app_part(const std::string& t) { g_told.push_back("part " + t); }
void durum_set_ok_hold(bool) {}
namespace ram_view {
bool read(const uint8_t*, uint32_t, bool, UiRamSnapshot&) { return false; }
}  // namespace ram_view
}  // namespace blt2::session

int main() {
  frames_keep_coming_while_a_session_is_built_for_5_s();
  a_leave_is_answered_at_once_and_the_recorder_is_left_alone();
  a_second_start_right_after_waits_without_stopping_the_loop();
  a_failed_build_says_why_and_the_next_start_works();
  a_renderer_that_needs_the_loop_is_built_on_it();
  leaving_in_every_frame_of_a_build();
  closing_the_app_while_a_session_is_built();
  std::printf("session_starter_test: %d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
