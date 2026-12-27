// ps4/tests/port_keep_test.cpp -- [3.5 PS4-SES-PORT] the PS4's three audio ports over a long run, on this Mac.
//
// The console of 2 Dec 2026 (TEST 03.61) did not give a closed sceAudioIn / sceAudioOut port back to the process: after 8
// microphone opens every further one was refused (0x80260107), after 8 output opens (5 room outputs + 3 game devices) too
// (0x80260005). This test models that console (a fake whose 9th open of a kind is refused, closes or not) and runs one program
// life: 12 games with a lobby phase before each, 40 push-to-talk presses spread over lobbies and games, the voice room output
// wanted in every lobby and handed over to the game's SDL device in every game, exactly as the PS4 host does it:
//   * the REAL microphone adapter (Ps4Audin) under the REAL capture owner (the Switch's voice_capture_owner, unchanged);
//   * the REAL room output adapter (Ps4Audout) under the REAL output owner (voice_out_owner, unchanged);
//   * the REAL port keeping of the patched SDL driver (ps4/src/sdl_ps4_portkeep.c, the code the patch puts into SDL) on a fake
//     sceAudioOut whose MAIN ports count together with the room output's (8 for the process).
//   kept       (the 3.5 code): every port type is opened exactly once; no refusal; sound reaches the sink on every press and the
//              room output plays in the last lobby; the game device's port is the same in all 12 games.
//   portreopen (the 03.61 behaviour, the TEST word): the same run must FAIL the way the console did: the 9th microphone open and
//              the 9th output open are refused (this proves the model, and that the kept code never gets there).
//   backoff    every open refused for 12 s: the console is asked in few rounds (2, 4, 8 s apart), not every 3 s.
//   probe      a probe closes the held microphone port first; the next press opens it again (counted, within the budget).
// Run: port_keep_test (about 60 s: the fake devices run in real time).
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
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

// ── the patched SDL driver's port keeping, on a fake console port table (the room output's opens count too) ──
namespace sdlfake {
FakeSce* fake = nullptr;              // the room output's fake (its out_opens share the 8 MAIN ports)
int keep = 1;
int opens = 0, closes = 0, refusals = 0;
int32_t next_index = 7;               // the console handed out 0x20000007, 06, 05 ... (2 Dec 2026)
std::vector<std::string> log;
constexpr int kMainPorts = 8;
int32_t open_port(unsigned, unsigned) {
  const int used = opens + (fake ? fake->out_opens.load() : 0);
  if (used >= kMainPorts) {
    ++refusals;
    return int32_t(0x80260005);
  }
  ++opens;
  if (fake) fake->out_port_limit = kMainPorts - opens;   // the room output sees the ports this device took
  return int32_t(0x20000000 + next_index--);
}
int32_t close_port(int32_t) {
  ++closes;   // returns 0 and gives nothing back (the console's behaviour)
  return 0;
}
void logf(const char* fmt, ...) {
  char b[400];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  log.push_back(b);
}
}  // namespace sdlfake
#define PS4PK_OPEN(len, param) sdlfake::open_port((len), (param))
#define PS4PK_CLOSE(h) sdlfake::close_port(h)
#define PS4PK_LOG(...) sdlfake::logf(__VA_ARGS__)
#define PS4PK_KEEP() sdlfake::keep
int g_silence_grains = 0;
#define PS4PK_SILENCE(h) (void)(h), ++g_silence_grains
#include "sdl_ps4_portkeep.c"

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
    sleep_ms(5);
  }
  return p();
}

struct Sink {
  std::mutex mu;
  size_t n = 0;
  void push(const int16_t*, size_t k) {
    std::lock_guard<std::mutex> g(mu);
    n += k;
  }
  size_t size() {
    std::lock_guard<std::mutex> g(mu);
    return n;
  }
};

// one program life on the console model; returns what happened
struct RunResult {
  int mic_opens = 0, mic_closes = 0, mic_refusals = 0;
  int out_opens = 0, out_closes = 0, out_refusals = 0;
  int sdl_opens = 0, sdl_closes = 0, sdl_refusals = 0, sdl_reuses = 0, sdl_games_with_sound = 0;
  int presses = 0, presses_heard = 0, lobbies_played = 0;
  int first_mic_refusal_after = -1;   // console mic opens before the first refusal
  bool last_press_heard = false, last_lobby_played = false, last_game_sound = false;
  std::vector<int32_t> sdl_ports;
};

RunResult run_life(bool keep_ports, int games, int presses_total) {
  set_port_keep(keep_ports);
  port_stats_reset();
  FakeSce fake;
  fake.in_port_limit = 8;    // the 9th microphone open is refused (0x80260107)
  fake.out_port_limit = 8;   // lowered by every SDL device open (shared MAIN ports)
  sdlfake::fake = &fake;
  sdlfake::keep = keep_ports ? 1 : 0;
  sdlfake::opens = sdlfake::closes = sdlfake::refusals = 0;
  sdlfake::next_index = 7;
  sdlfake::log.clear();
  ps4pk_port = -1;
  ps4pk_opens = ps4pk_open_fails = ps4pk_closes = ps4pk_reuses = ps4pk_keeps = 0;
  g_silence_grains = 0;
  RunResult r;
  {
    const SceFns f = fake.fns();
    Ps4Audin audin(f);
    Sink sink;
    vc::CaptureOwner cap(audin, [&](const int16_t* d, size_t n) { sink.push(d, n); });
    std::thread cth([&] { cap.run(); });
    Ps4Audout audout(f);
    std::atomic<uint64_t> out_frames{0};
    vo::OutputOwner out(audout, [&](int16_t* st, uint32_t frames, int) {
      for (uint32_t i = 0; i < frames; ++i) st[2 * i] = st[2 * i + 1] = 1000;   // a voice in the room
      out_frames += frames;
    });
    std::thread oth([&] { out.run(); });

    // one push-to-talk press: wanted, sound for ~150 ms, let go (the owner's idle release)
    auto press = [&]() {
      ++r.presses;
      const size_t before = sink.size();
      cap.set_want_open(true);
      const bool opened = wait_for([&] { return cap.state().open; }, 1500);
      if (opened) sleep_ms(150);
      const bool heard = opened && wait_for([&] { return sink.size() > before + 2400; }, 500);
      if (heard) ++r.presses_heard;
      cap.set_want_open(false);
      wait_for([&] { return !cap.state().open; }, 1000);
      return heard;
    };
    const int per_phase = (presses_total + 2 * games - 1) / (2 * games);
    int left = presses_total;
    for (int g = 0; g < games; ++g) {
      // the lobby: the room output is wanted (no session)
      const uint64_t f0 = out_frames.load();
      out.set_want_open(true);
      wait_for([&] { return out.state().open; }, 800);
      for (int k = 0; k < per_phase && left > 0; ++k, --left) r.last_press_heard = press();
      sleep_ms(120);
      const bool played = out_frames.load() > f0 + 4800;
      if (played) ++r.lobbies_played;
      r.last_lobby_played = played;
      // the game: the room output hands over (set_session_active(true)), the session opens the game's SDL device
      out.set_want_open(false);
      wait_for([&] { return !out.state().open; }, 800);
      const int32_t h = ps4pk_acquire(1024, 1);
      r.sdl_ports.push_back(h);
      const bool sound = h > 0;
      if (sound) ++r.sdl_games_with_sound;
      r.last_game_sound = sound;
      for (int k = 0; k < per_phase && left > 0; ++k, --left) r.last_press_heard = press();
      ps4pk_release(h);   // the session ends: SDL_CloseAudioDevice
    }
    r.mic_opens = fake.in_opens.load();
    r.mic_refusals = fake.in_open_fails.load();
    r.out_opens = fake.out_opens.load();
    r.out_refusals = fake.out_open_fails.load();
    r.mic_closes = fake.in_closes.load();
    r.out_closes = fake.out_closes.load();
    r.sdl_opens = sdlfake::opens;
    r.sdl_closes = sdlfake::closes;
    r.sdl_refusals = sdlfake::refusals;
    r.sdl_reuses = int(ps4pk_reuses);
    if (r.mic_refusals > 0) r.first_mic_refusal_after = r.mic_opens;
    cap.request_shutdown();
    out.request_shutdown();
    wait_for([&] { return cap.shut_down() && out.shut_down(); }, 3000);
    cth.join();
    oth.join();
  }   // the adapters close their held ports at exit
  sdlfake::fake = nullptr;
  std::printf("  life (%s): presses %d heard %d; lobbies played %d/%d; games with sound %d/%d; mic opens %d closes %d refused %d; "
              "room-out opens %d closes %d refused %d; sdl opens %d closes %d refused %d reuses %d; ports:",
              keep_ports ? "kept" : "portreopen", r.presses, r.presses_heard, r.lobbies_played, games, r.sdl_games_with_sound, games,
              r.mic_opens, r.mic_closes, r.mic_refusals, r.out_opens, r.out_closes, r.out_refusals, r.sdl_opens, r.sdl_closes,
              r.sdl_refusals, r.sdl_reuses);
  for (int32_t p : r.sdl_ports) std::printf(" 0x%X", unsigned(p));
  std::printf("\n");
  return r;
}

void t_kept() {
  std::printf("== kept: 12 games with lobbies, 40 push-to-talk presses, one process (the 3.5 code)\n");
  const RunResult r = run_life(true, 12, 40);
  check(r.presses == 40, "40 presses made (" + std::to_string(r.presses) + ")");
  check(r.mic_opens == 1 && r.mic_refusals == 0, "the microphone: ONE console open, no refusal (" + std::to_string(r.mic_opens) + ", " + std::to_string(r.mic_refusals) + ")");
  check(r.mic_closes == 0, "the microphone port was never closed during the run (" + std::to_string(r.mic_closes) + ")");
  check(r.out_opens == 1 && r.out_refusals == 0 && r.out_closes == 0, "the room output: ONE console open, kept, no refusal (" + std::to_string(r.out_opens) + ")");
  check(r.sdl_opens == 1 && r.sdl_refusals == 0 && r.sdl_closes == 0 && r.sdl_reuses == 11,
        "the game's SDL device: ONE console open, re-used in the other 11 games (" + std::to_string(r.sdl_reuses) + " re-uses)");
  bool same = !r.sdl_ports.empty();
  for (int32_t p : r.sdl_ports) same = same && p == r.sdl_ports.front();
  check(same && r.sdl_games_with_sound == 12, "every game had its sound port, the same one (12/12)");
  check(g_silence_grains == 24, "each kept close wrote two silent grains first (" + std::to_string(g_silence_grains) + ")");
  check(r.presses_heard == 40 && r.last_press_heard, "the voice reached the engine on every press, the last included (" + std::to_string(r.presses_heard) + "/40)");
  check(r.lobbies_played == 12 && r.last_lobby_played, "the room output played in every lobby, the last included (" + std::to_string(r.lobbies_played) + "/12)");
  const PortStats m = port_stats(PortKind::Mic), o = port_stats(PortKind::RoomOut);
  check(m.opens == 1 && m.closes == 1 && m.reuses == 39, "counters: mic 1 open, 39 re-uses, 1 close at exit (" + std::to_string(m.reuses) + " re-uses)");
  check(o.opens == 1 && o.closes == 1 && o.reuses == 11, "counters: room output 1 open, 11 re-uses, 1 close at exit (" + std::to_string(o.reuses) + ")");
  check(!mic_unavailable(), "the microphone is not marked unavailable");
  check(port_stats_line().find("mic opens=1 closes=1") != std::string::npos, "the 10 s line names the counts: " + port_stats_line());
}

void t_portreopen() {
  std::printf("== portreopen: the same life with the 03.61 open / close per use (must fail as the console did)\n");
  const RunResult r = run_life(false, 12, 40);
  check(r.mic_refusals > 0 && r.first_mic_refusal_after == 8, "the 9th microphone open is refused (8 opens, then " + std::to_string(r.mic_refusals) + " refusals)");
  check(r.presses_heard <= 9 && !r.last_press_heard, "the microphone is gone after about 8 presses (" + std::to_string(r.presses_heard) + " heard)");
  check(r.out_opens + r.sdl_opens == 8, "8 output opens in all (" + std::to_string(r.out_opens) + " room + " + std::to_string(r.sdl_opens) + " game)");
  check(r.sdl_refusals > 0 && !r.last_game_sound, "a later game gets NO sound port (" + std::to_string(r.sdl_refusals) + " refused SDL opens)");
  check(r.out_refusals > 0 && !r.last_lobby_played, "and the room output is refused too (" + std::to_string(r.out_refusals) + ")");
  check(mic_unavailable(), "the voice screens are told the microphone is unavailable");
  bool falling = r.sdl_ports.size() >= 2;
  for (size_t i = 1; i < r.sdl_ports.size() && r.sdl_ports[i] > 0; ++i) falling = falling && r.sdl_ports[i] < r.sdl_ports[i - 1];
  check(falling, "the game device's port numbers fall with every open, as in sdl_log.txt");
}

void t_backoff() {
  std::printf("== backoff: every microphone open refused for 12 s\n");
  set_port_keep(true);
  port_stats_reset();
  check(next_backoff_us(0) == 2'000'000 && next_backoff_us(2'000'000) == 4'000'000 && next_backoff_us(40'000'000) == 60'000'000 &&
            next_backoff_us(60'000'000) == 60'000'000,
        "the backoff: 2, 4 ... 60 s");
  FakeSce fake;
  fake.refuse_all_opens = true;
  Ps4Audin api(fake.fns());
  vc::CaptureOwner cap(api, nullptr);
  std::thread th([&] { cap.run(); });
  cap.set_want_open(true);
  sleep_ms(12500);
  const int tries = fake.in_open_fails.load();
  // the owner retries every 3 s with 3 candidates x 4 tries; without the backoff 5 rounds x 12 = 60 console calls
  check(tries > 0 && tries <= 36, "the console was asked in at most 3 rounds (" + std::to_string(tries) + " refused calls; 60 without the backoff)");
  check(mic_unavailable(), "the microphone is marked unavailable for the voice screens");
  check(cap.state().failed, "the capture owner reports failed");
  fake.refuse_all_opens = false;
  check(wait_for([&] { return cap.state().open; }, 15000), "freed: the next live round opens it (within the 8 s backoff + 3 s)");
  check(!mic_unavailable(), "and the mark is cleared");
  cap.request_shutdown();
  wait_for([&] { return cap.shut_down(); }, 3000);
  th.join();
}

void t_probe_release() {
  std::printf("== a probe closes the held microphone port first\n");
  set_port_keep(true);
  port_stats_reset();
  probe_reset();
  FakeSce fake;
  const SceFns f = fake.fns();
  Ps4Audin api(f);
  Sink sink;
  vc::CaptureOwner cap(api, [&](const int16_t* d, size_t n) { sink.push(d, n); });
  std::thread th([&] { cap.run(); });
  cap.set_want_open(true);
  check(wait_for([&] { return cap.state().open; }, 2000), "a press opens the port");
  cap.set_want_open(false);
  wait_for([&] { return !cap.state().open; }, 1000);
  check(fake.in_opens == 1 && fake.in_closes == 0, "let go: the port stays open");
  check(probe_start(f, "test", nullptr, 100, 3000, true), "a quick probe starts");
  check(fake.in_closes == 1, "it closed the held port before its own opens (" + std::to_string(fake.in_closes.load()) + ")");
  wait_for([&] { return probe_state().done; }, 6000);
  const int after_probe = fake.in_opens.load();
  cap.set_want_open(true);
  check(wait_for([&] { return cap.state().open; }, 8000), "the next press opens the microphone again");
  check(fake.in_opens == after_probe + 1, "with one console open");
  cap.set_want_open(false);
  wait_for([&] { return !cap.state().open; }, 1000);
  for (int i = 0; i < 6; ++i) probe_start(f, "test", nullptr, 50, 1000, true), wait_for([&] { return !probe_state().running; }, 3000);
  check(probe_state().runs <= kMaxProbeRuns + 1, "a run has at most " + std::to_string(kMaxProbeRuns) + " probes");
  cap.request_shutdown();
  wait_for([&] { return cap.shut_down(); }, 3000);
  th.join();
  probe_reset();
}

}  // namespace

int main() {
  t_kept();
  t_portreopen();
  t_backoff();
  t_probe_release();
  set_port_keep(true);
  std::printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
