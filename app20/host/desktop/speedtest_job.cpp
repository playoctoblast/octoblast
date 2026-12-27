// app20/host/desktop/speedtest_job.cpp -- [3.5 HIZ-KAPI] see speedtest_job.h.
#include "host/desktop/speedtest_job.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#if defined(__ANDROID__)
#include <sys/resource.h>
#include <unistd.h>
#endif

#include <SDL.h>

#include "app/json.h"
#include "session/session_api.h"

namespace blt2::host {
namespace {

namespace fs = std::filesystem;
namespace st = app::speedtest;
using Clock = std::chrono::steady_clock;

// the game's scene word and player count (session/v22_ram.h kSceneCur; UiRamSnapshot::n_players, a byte), read straight from
// the emulated main RAM (4 MiB, mask 0x3FFFFF); the job only reads
constexpr uint32_t kSceneAddr = 0x0210DE00u & 0x3FFFFFu;
constexpr uint32_t kPlayersAddr = 0x021375F4u & 0x3FFFFFu;
constexpr uint32_t kSceneBattle = 0x18u;
constexpr int kBattlePlayers = 8;
constexpr double kEarlyCheckFrames = 240;   // after this many window frames a hopeless speed ends the run at once (FAIL "too slow")
constexpr double kEarlyFailFps = 30.0;
constexpr double kBootStepsEstimate = 2400;  // only for the progress bar (steps to reach the battle on a normal run)

uint32_t rd32(const uint8_t* ram, uint32_t off) {
  uint32_t v;
  std::memcpy(&v, ram + off, 4);
  return v;
}

bool write_file(const fs::path& p, const std::string& text) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f << text;
  return static_cast<bool>(f);
}

double secs(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }
double millis(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }

}  // namespace

std::string speedtest_json_line(const st::Result& r) {
  char b[900];
  std::snprintf(b, sizeof b,
                "{\"speedtest\":1,\"verdict\":\"%s\",\"fps\":%.2f,\"avg_ms\":%.3f,\"p50_ms\":%.3f,\"p99_ms\":%.3f,\"p999_ms\":%.3f,"
                "\"max_ms\":%.3f,\"over_167\":%d,\"frames\":%d,\"attempts\":%d,\"boot_steps\":%llu,\"wall_s\":%.1f,"
                "\"alive\":[%d,%d],\"engine\":%s,\"why\":%s,\"threshold\":{\"fps\":%.1f,\"p99_ms\":%.1f}}",
                st::to_string(r.verdict), r.st.fps, r.st.avg_ms, r.st.p50_ms, r.st.p99_ms, r.st.p999_ms, r.st.max_ms, r.st.over_167, r.st.frames,
                r.attempts, static_cast<unsigned long long>(r.boot_frames), r.wall_s, r.alive_start, r.alive_end, app::json::quote(r.engine).c_str(),
                app::json::quote(r.why).c_str(), st::kPassMinFps, st::kPassMaxP99Ms);
  return b;
}

bool speedtest_workload(session::SessionConfig* cfg) {
  const fs::path save = fs::u8path(cfg->save_path);
  const fs::path dir = save.parent_path();
  std::error_code ec;
  fs::create_directories(dir, ec);
  fs::remove(save, ec);   // a fresh save every attempt: the same game state on every device
  const fs::path p1 = dir / "p1_script.txt", party = dir / "party_script.txt";
  if (!write_file(p1, st::p1_script()) || !write_file(party, st::party_script())) return false;
  cfg->kind = session::SessionKind::Party;
  cfg->party_players = 8;
  cfg->auto_battle_walk = true;
  cfg->audio_device = false;      // no sound device: the test never makes a sound and never waits for one
  cfg->audio_mute = true;
  cfg->debug_port = 0;
  cfg->replay_sink = nullptr;     // nothing of the test is recorded
  cfg->replay_source = nullptr;
  cfg->av_sink = nullptr;
  cfg->spectator = nullptr;
  cfg->takeover = false;
  cfg->input_config_path.clear();
  cfg->max_frames = 0;
  // the player's keyboard and pads never reach the test (BLT2_KEY_SCRIPT = test input only); P1 and P2..P8 are the scripts
  cfg->extra_env.emplace_back("BLT2_KEY_SCRIPT", p1.u8string());
  cfg->extra_env.emplace_back("BLT2_PARTY_SCRIPT", party.u8string());
  return true;
}

SpeedTestJob::SpeedTestJob(app::SpeedRequest req) : req_(std::move(req)) {
  rep_.state = app::SpeedReport::State::Running;
  t0_ = Clock::now();
#if defined(_WIN32)
  thread_ = std::thread([this] { run(); });
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, size_t(16) << 20);   // the emulator wants a main-thread-sized stack (as the video export)
  if (pthread_create(&thread_, &attr, [](void* self) -> void* {
        static_cast<SpeedTestJob*>(self)->run();
        return nullptr;
      }, this) == 0) {
    joinable_ = true;
  } else {
    finish_with(app::SpeedReport::State::Failed, "cannot start the speed test thread");
  }
  pthread_attr_destroy(&attr);
#endif
}

SpeedTestJob::~SpeedTestJob() { cancel(); }

void SpeedTestJob::cancel() {
  cancel_.store(true);
#if defined(_WIN32)
  if (thread_.joinable()) thread_.join();
#else
  if (joinable_) {
    pthread_join(thread_, nullptr);
    joinable_ = false;
  }
#endif
}

bool SpeedTestJob::finished() const {
  std::lock_guard<std::mutex> l(mu_);
  return rep_.state != app::SpeedReport::State::Running;
}

app::SpeedReport SpeedTestJob::report() const {
  std::lock_guard<std::mutex> l(mu_);
  app::SpeedReport r = rep_;
  r.elapsed_s = r.state == app::SpeedReport::State::Running ? secs(t0_, Clock::now()) : elapsed_final_;
  return r;
}

void SpeedTestJob::set_progress(int attempt, double progress, bool measuring) {
  std::lock_guard<std::mutex> l(mu_);
  rep_.attempt = attempt;
  rep_.progress = std::clamp(progress, 0.0, 1.0);
  rep_.measuring = measuring;
}

void SpeedTestJob::finish_with(app::SpeedReport::State s, const std::string& error) {
  std::lock_guard<std::mutex> l(mu_);
  elapsed_final_ = secs(t0_, Clock::now());
  rep_.state = s;
  rep_.error = error;
  if (s == app::SpeedReport::State::Done) rep_.progress = 1.0;
  rep_.measuring = false;
}

bool SpeedTestJob::attempt(int n, st::Result* out, std::string* error) {
  *out = st::Result{};
  out->attempts = n;
  const fs::path save = fs::u8path(req_.cfg.save_path);
  const fs::path dir = save.parent_path();
  const fs::path p1 = dir / "p1_script.txt", party = dir / "party_script.txt";
  std::error_code ec;
  session::SessionConfig cfg = req_.cfg;
  if (!speedtest_workload(&cfg)) {
    *error = "cannot write the test's input scripts";
    return true;
  }
  cfg.headless = true;

  std::string err;
  const Clock::time_point t_start = Clock::now();
  std::unique_ptr<session::EngineSession> s = session::EngineSession::create(cfg, &err);
  if (!s) {
    *error = err.empty() ? "EngineSession::create failed" : err;
    return true;
  }
  out->engine = s->jit() ? "jit" : "interp";
  std::vector<float> window;
  window.reserve(st::kWindowFrames);
  int battle_frames = 0;
  uint32_t last_scene = 0xFFFFFFFFu, last_np = 0xFFFFFFFFu;
  uint64_t steps = 0;
  bool done = false;
  while (!done) {
    if (cancel_.load(std::memory_order_relaxed)) {
      s.reset();
      return false;
    }
    const Clock::time_point t0 = Clock::now();
    s->step();
    const Clock::time_point t1 = Clock::now();
    ++steps;
    const session::SessionPhase ph = s->phase();
    for (const session::SessionEvent& ev : s->take_events()) {
      if (ev.kind == session::SessionEventKind::Error && error->empty()) *error = ev.text.empty() ? "the session stopped" : ev.text;
    }
    if (!error->empty()) break;
    if (ph == session::SessionPhase::Ended || ph == session::SessionPhase::Crashed) {
      out->verdict = st::Verdict::Invalid;
      out->why = "the session ended";
      done = true;
      break;
    }
    const uint8_t* ram = s->main_ram();
    if (ram != nullptr && s->main_ram_size() >= 0x400000u) {   // the log of the game's scene changes (what a device round reads)
      const uint32_t sc = rd32(ram, kSceneAddr), np = rd32(ram, kPlayersAddr) & 0xFFu;
      if (sc != last_scene || np != last_np) {
        std::fprintf(stderr, "[speedtest] step %llu: scene 0x%02X players %u (battle frames %d)\n", static_cast<unsigned long long>(steps), sc, np,
                     battle_frames);
        last_scene = sc;
        last_np = np;
      }
    }
    const bool in_battle = ram != nullptr && s->main_ram_size() >= 0x400000u && rd32(ram, kSceneAddr) == kSceneBattle &&
                           (rd32(ram, kPlayersAddr) & 0xFFu) == uint32_t(kBattlePlayers);
    if (in_battle) {
      ++battle_frames;
      if (out->boot_frames == 0) out->boot_frames = steps;
      if (battle_frames > st::kSkipFrames && int(window.size()) < st::kWindowFrames) window.push_back(float(millis(t0, t1)));
      if (battle_frames == st::kSkipFrames + 1 || int(window.size()) == st::kWindowFrames || battle_frames % 120 == 0) {   // outside the timed part
        UiRamSnapshot snap;
        if (s->read_ram(snap) && snap.valid) {
          int alive = 0;
          for (int i = 0; i < snap.n_players && i < 8; ++i) alive += snap.slot[size_t(i)].alive ? 1 : 0;
          if (battle_frames == st::kSkipFrames + 1) out->alive_start = alive;
          if (int(window.size()) == st::kWindowFrames) out->alive_end = alive;
          std::fprintf(stderr, "[speedtest] battle frame %d: %d of %d alive\n", battle_frames, alive, snap.n_players);
        }
      }
    }
    const double elapsed = secs(t_start, t1);
    if (int(window.size()) >= st::kWindowFrames) {
      done = true;
    } else if (int(window.size()) == int(kEarlyCheckFrames)) {   // a hopeless speed ends the run early
      const st::Stats early = st::compute_stats(window);
      if (early.fps < kEarlyFailFps) {
        out->verdict = st::Verdict::Fail;
        out->why = "too slow";
        out->st = early;
        done = true;
      }
    } else if (battle_frames == 0 && elapsed > st::kBootBudgetS) {
      out->verdict = st::Verdict::Fail;
      out->why = "too slow to reach the battle";
      done = true;
    } else if (steps > st::kFrameCeiling) {
      out->verdict = st::Verdict::Invalid;
      out->why = battle_frames > 0 ? "the round ended early" : "the battle did not start";
      done = true;
    }
    if ((steps & 15u) == 0 || done) {
      const double boot = std::min(1.0, double(steps) / kBootStepsEstimate);
      const double p = battle_frames > 0 ? 0.6 + 0.4 * double(window.size()) / double(st::kWindowFrames) : 0.6 * boot;
      set_progress(n, p, battle_frames > st::kSkipFrames);
    }
  }
  s.reset();   // flushes the (throw-away) save, resets layers A and C, emu_prio::revert
  fs::remove(save, ec);
  fs::remove(p1, ec);
  fs::remove(party, ec);
  if (!error->empty()) return true;
  if (out->verdict == st::Verdict::None) {   // the window was filled
    out->st = st::compute_stats(window);
    out->verdict = st::judge(out->st);
    if (out->verdict == st::Verdict::Fail) out->why = out->st.fps < st::kPassMinFps ? "too slow" : "uneven frames";
  }
  out->wall_s = secs(t_start, Clock::now());
  return true;
}

void SpeedTestJob::run() {
#if defined(__ANDROID__)
  // [AND-3] as the emulation thread: SDL's HIGH is a no-op on Android, so the thread takes the nice value a match's emulation
  // thread takes (host/desktop/emu_thread.cpp), before the session is created, so that the soft-2D workers inherit it
  setpriority(PRIO_PROCESS, gettid(), -10);
#endif
  const int attempts = std::clamp(req_.attempts, 1, 5);
  st::Result best;
  bool have = false;
  double wall = 0;
  std::string error;
  for (int n = 1; n <= attempts; ++n) {
    st::Result r;
    set_progress(n, 0, false);
    if (!attempt(n, &r, &error)) {
      finish_with(app::SpeedReport::State::Cancelled, "");
      break;
    }
    if (!error.empty()) {
      finish_with(app::SpeedReport::State::Failed, error);
      break;
    }
    wall += r.wall_s;
    if (!have || st::better(r, best)) best = r;
    have = true;
    if (r.verdict == st::Verdict::Pass) break;   // a pass ends the test
    if (n == attempts) break;
    if (r.verdict == st::Verdict::Invalid) break;   // retrying an invalid run does not help
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    if (rep_.state != app::SpeedReport::State::Running) {   // cancelled or failed above: clean up the folder only
      std::error_code ec;
      const fs::path dir = fs::u8path(req_.cfg.save_path).parent_path();
      if (dir.filename() == "speedtest-tmp") fs::remove_all(dir, ec);
      return;
    }
  }
  best.wall_s = wall;
  {
    std::lock_guard<std::mutex> l(mu_);
    rep_.result = best;
  }
  const std::string line = speedtest_json_line(best);
  std::fprintf(stderr, "[speedtest] %s\n", line.c_str());
  if (!req_.json_path.empty()) {
    std::ofstream f(req_.json_path, std::ios::app);
    if (f) f << line << "\n";
  }
  std::error_code ec;
  const fs::path dir = fs::u8path(req_.cfg.save_path).parent_path();
  if (dir.filename() == "speedtest-tmp") fs::remove_all(dir, ec);   // only the folder this job made
  finish_with(app::SpeedReport::State::Done, "");
}

bool wants_speedtest_cli(int argc, char** argv) {
  for (int i = 1; i < argc; ++i)
    if (std::strcmp(argv[i], "--speedtest") == 0) return true;
  return false;
}

int speedtest_cli(int argc, char** argv) {
  app::SpeedRequest req;
  std::string work;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
    if (a == "--rom") req.cfg.rom_path = next();
    else if (a == "--bios-dir" || a == "--bios7" || a == "--bios9") next();   // [E-FREEBIOS] FreeBIOS only: old command lines still parse
    else if (a == "--attempts") req.attempts = std::atoi(next().c_str());
    else if (a == "--json") req.json_path = next();
    else if (a == "--work") work = next();
    else if (a == "--player-name") req.cfg.player_name = next();
    else if (a == "--engine") {
      const std::string e = next();
      req.cfg.engine = e == "jit" ? session::EngineChoice::Jit : e == "interp" ? session::EngineChoice::Interp : session::EngineChoice::Auto;
    }
  }
  if (req.cfg.rom_path.empty()) {
    std::fprintf(stderr, "usage: blt2 --speedtest --rom FILE [--attempts N] [--engine jit|interp|auto] [--json FILE] [--work DIR]\n");
    return 3;
  }
  if (work.empty()) work = (fs::temp_directory_path() / "blt2-speedtest").u8string();
  req.cfg.save_path = (fs::u8path(work) / "speedtest-tmp" / "speed.sav").u8string();
  if (req.cfg.player_name.empty()) req.cfg.player_name = "Bomber1";
  req.cfg.identity_mac = "00:09:BF:00:00:01";
  if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO) != 0)
    std::fprintf(stderr, "[speedtest] SDL_Init: %s (going on)\n", SDL_GetError());
  SpeedTestJob job(req);
  while (!job.finished()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    const app::SpeedReport r = job.report();
    std::fprintf(stderr, "\r[speedtest] attempt %d  %3.0f %%  %.0f s%s ", r.attempt, r.progress * 100.0, r.elapsed_s, r.measuring ? "  measuring" : "");
  }
  std::fprintf(stderr, "\n");
  const app::SpeedReport r = job.report();
  if (r.state != app::SpeedReport::State::Done) {
    std::fprintf(stderr, "[speedtest] %s: %s\n", app::to_string(r.state), r.error.c_str());
    return 3;
  }
  std::printf("%s\n", speedtest_json_line(r.result).c_str());
  return r.result.verdict == st::Verdict::Pass ? 0 : r.result.verdict == st::Verdict::Fail ? 1 : 2;
}

}  // namespace blt2::host
