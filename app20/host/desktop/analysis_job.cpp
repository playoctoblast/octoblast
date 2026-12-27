// app20/host/desktop/analysis_job.cpp -- [3.7 P-ANALIZ] see analysis_job.h.
#include "host/desktop/analysis_job.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include "app/replay/analysis.h"
#include "app/replay/highlight_list.h"
#include "app/replay/replay_io.h"
#include "app/replay/server_replays.h"   // [3.7 P-ANLAR] the round points' file
#include "host/common/server_replay_link.h"
#include "session/session_api.h"

namespace blt2::host {
namespace {

using Clock = std::chrono::steady_clock;
namespace hl = replay::hl;

constexpr double kStallS = 180.0;   // no set consumed for this long (wall clock): the replay stalled

// The session's ReplaySource, seen through: the app's reader answers the file, the controls are fixed (1x, never paused, no jump:
// the analysis plays the whole file once) and the progress is kept for the job. No round index (nothing is stored for the file).
class AnalysisSource final : public session::ReplaySource {
 public:
  explicit AnalysisSource(std::shared_ptr<session::ReplaySource> in) : in_(std::move(in)) {}
  const std::vector<session::ReplaySeedPoint>& seeds() const override { return in_->seeds(); }
  const std::vector<session::ReplayMark>& marks() const override { return in_->marks(); }
  bool load_seed(size_t k, std::vector<session::ReplayBlob>* b) override { return in_->load_seed(k, b); }
  bool next(session::ReplaySet* s) override { return in_->next(s); }
  session::ReplayControls controls() const override { return session::ReplayControls{}; }
  void report(const session::ReplayProgress& p) override { prog_ = p; }
  std::string error() const override { return in_->error(); }
  bool input_stream() const override { return in_->input_stream(); }
  const session::ReplayProgress& progress() const { return prog_; }

 private:
  std::shared_ptr<session::ReplaySource> in_;
  session::ReplayProgress prog_;
};

// [3.7 P-ANLAR] the round points of the playback -> `<id>.b5p` (written beside it, then renamed). False + *why: no file, the replay
// keeps playing as it did (a moment behind runs from set 0)
bool write_points(const app::AnalysisRequest& q, uint32_t epoch, const std::vector<app::srep::PointBox>& v, size_t* bytes, std::string* why) {
  namespace fs = std::filesystem;
  const std::vector<uint8_t> b = app::srep::build_points(q.points_id, epoch, v);
  if (b.empty()) {
    *why = v.empty() ? "no round start was taken" : "the states do not make a points file";
    return false;
  }
  const fs::path p = fs::u8path(q.points_path), tmp = fs::u8path(q.points_path + ".tmp");
  std::error_code ec;
  bool good = false;
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (f) f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
    f.flush();
    good = bool(f);
  }
  if (good) fs::rename(tmp, p, ec);
  if (!good || ec) {
    fs::remove(tmp, ec);
    *why = "write failed";
    return false;
  }
  *bytes = b.size();
  return true;
}

// [3.7 P-CILA3] counts the pictures a video of this playback would have; it looks at none and keeps no sound
class PictureCount final : public session::AvSink {
 public:
  void video(const uint32_t*, const uint32_t*) override { ++n; }
  void audio(const int16_t*, uint32_t) override {}
  uint32_t n = 0;
};

double secs_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

}  // namespace

AnalysisJob::AnalysisJob(app::AnalysisRequest req, AnalysisHooks hooks) : req_(std::move(req)), hooks_(std::move(hooks)) {
  rep_.state = app::AnalysisReport::State::Running;
  t0_ = Clock::now();
#if defined(_WIN32)
  thread_ = std::thread([this] { run(); });
#else
  // one attribute object per process, never destroyed: pthread_attr_destroy is not in the PS4's import list (as lan_host_switch.cpp)
  static pthread_attr_t attr;
  static const bool attr_ok = pthread_attr_init(&attr) == 0;
  if (attr_ok) pthread_attr_setstacksize(&attr, hooks_.stack);
  if (attr_ok && pthread_create(&thread_, &attr, [](void* self) -> void* {
        static_cast<AnalysisJob*>(self)->run();
        return nullptr;
      }, this) == 0) {
    joinable_ = true;
  } else {
    finish_with(app::AnalysisReport::State::Failed, "cannot start the analysis thread");
  }
#endif
}

AnalysisJob::~AnalysisJob() { cancel(); }

void AnalysisJob::cancel() {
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

bool AnalysisJob::finished() const {
  std::lock_guard<std::mutex> lock(mu_);
  return rep_.state != app::AnalysisReport::State::Running;
}

app::AnalysisReport AnalysisJob::report() const {
  std::lock_guard<std::mutex> lock(mu_);
  app::AnalysisReport r = rep_;
  r.elapsed_s = r.state == app::AnalysisReport::State::Running ? secs_since(t0_) : elapsed_final_;
  return r;
}

void AnalysisJob::finish_with(app::AnalysisReport::State s, const std::string& error, const std::string& facts) {
  std::lock_guard<std::mutex> lock(mu_);
  if (rep_.state != app::AnalysisReport::State::Running) return;
  elapsed_final_ = secs_since(t0_);
  rep_.state = s;
  rep_.error = error;
  rep_.facts = facts;
  if (s == app::AnalysisReport::State::Done) rep_.fraction = 1.0;
}

void AnalysisJob::progress(double fraction, int round) {
  std::lock_guard<std::mutex> lock(mu_);
  rep_.fraction = std::clamp(fraction, 0.0, 1.0);
  rep_.round = round;
}

void AnalysisJob::run() {
  using S = app::AnalysisReport::State;
  std::string err;
  if (hooks_.begin) hooks_.begin();
  session::SessionConfig cfg = req_.cfg;
  cfg.headless = true;
  cfg.audio_device = false;
  cfg.audio_mute = true;
  cfg.debug_port = 0;
  cfg.replay_sink = nullptr;   // nothing of the analysis is recorded
  const auto pictures = std::make_shared<PictureCount>();
  cfg.av_sink = pictures;      // no picture, no sound is kept: only the card is read, and the pictures are counted (the clock)
  cfg.max_frames = 0;
  std::shared_ptr<AnalysisSource> src;
  std::shared_ptr<session::SpectatorLink> link;
  if (req_.server) {
    session::SpectatorConfig sc = req_.spect;
    sc.point_chain.reset();   // from set 0: the whole file
    link = open_server_replay(sc, cancel_, &cfg, &err);
    if (!link) {
      finish_with(cancel_.load() ? S::Cancelled : S::Failed, err);
      return;
    }
    cfg.round_points = !req_.points_path.empty();   // [3.7 P-ANLAR]
  } else {
    if (!cfg.replay_source) {
      finish_with(S::Failed, "no replay source");
      return;
    }
    src = std::make_shared<AnalysisSource>(cfg.replay_source);
    cfg.kind = session::SessionKind::Replay;
    cfg.replay_source = src;
    cfg.spectator = nullptr;
    cfg.auto_battle_walk = false;
  }
  std::unique_ptr<session::EngineSession> s = hooks_.create ? hooks_.create(cfg, &err) : session::EngineSession::create(cfg, &err);
  if (!s) {
    if (hooks_.end) hooks_.end();
    if (link) link->stop();
    finish_with(S::Failed, "the replay could not start: " + err);
    return;
  }
  hl::List list;
  hl::AnalysisResult res;
  res.kind = req_.server ? hl::SourceKind::Server : hl::SourceKind::Device;
  res.content = req_.content;
  res.replay_size = req_.replay_size;
  std::vector<hl::Key> rounds;   // the round starts the playback reported (its own count)
  hl::ClockMark clock_now;       // [3.7 P-CILA3]
  std::string fail, end_why;
  bool ended = false;
  uint64_t last_sets = 0, steps = 0;
  Clock::time_point last_move = Clock::now();
  UiKarne k;
  UiKarne game_k;      // [3.7 P-OZET] the last card of the game being played, and its team setting (UiTeams: every screen)
  UiRamSnapshot ram;
  UiTeams game_teams;
  hl::DoorWatch watch;
  std::vector<hl::PrimEv> doors;
  hl::SceneWatch scenes;   // [3.7 Z-FILM]
  std::vector<uint32_t> round_games;
  const auto close_game = [&] {
    hl::GameCard g;
    if (hl::game_card_of(game_k, game_teams, &g)) res.cards.push_back(g);
    game_k = UiKarne{};
    game_teams = UiTeams{};
  };
  session::RoundPointTake take;   // [3.7 P-ANLAR]
  std::vector<app::srep::PointBox> points;
  uint32_t points_epoch = 0;   // the rebuild's own session: what its states are bound to (not the recorded room's)
  auto take_points = [&] {
    if (!cfg.round_points) return;
    for (session::RoundPoint rp; take.next(&rp);) {
      if (points.empty()) points_epoch = rp.epoch;
      if (rp.epoch == points_epoch) points.push_back(app::srep::PointBox{rp.n, rp.full, std::move(rp.box)});
    }
  };
  while (!cancel_.load(std::memory_order_relaxed)) {
    s->step();
    ++steps;
    take_points();
    for (const session::SessionEvent& ev : s->take_events()) {
      if (ev.kind == session::SessionEventKind::Error && fail.empty()) fail = ev.text.empty() ? "the replay stopped" : ev.text;
      if (ev.kind == session::SessionEventKind::SpectateEnd && end_why.empty()) end_why = ev.text.empty() ? "closed" : ev.text;
    }
    const session::ReplayProgress p = link ? link->replay_progress() : src->progress();
    if (p.key_valid) {
      const hl::Key at{p.key_e, p.key_n};
      s->read_karne(k);
      // as Playback::feed: a card of no game is never fed (the detector would take the next real card's counts as new)
      if (p.started && k.game != 0) {
        list.feed(k, at, p.loads, p.round);
        s->read_ram(ram);
        session::ram_view::ExitField field;   // [3.7 P-OZET3] «Bahtsız»
        if (ram.valid) session::ram_view::read_exit(s->main_ram(), s->main_ram_size(), s->rom_known(), field);
        const uint8_t found = watch.update(k, ram, field);
        if (watch.victim >= 0)
          std::fprintf(stderr,"[door] round=%d set=%u seat=%d tiles=%d other=%d nearest=%d ticks=%u map=%d covered=%d pass=%d\n",
                       p.round,at.n,watch.victim,watch.tiles,watch.other,watch.nearest,watch.samples-1,int(field.map),int(field.covered()),int(found!=0));
        for (int i = 0; i < kMaxPlayers && doors.size() < hl::kMaxEvents; ++i)
          if (found & (1u<<i)) doors.push_back({hl::Prim::DoorDeath,at,0,0,int8_t(i),-1});
        ++res.updates;
        if (hl::Scene sc; scenes.update(k, ram, field, at, &sc) && res.scenes.size() < hl::kAnalysisMaxScenes) res.scenes.push_back(sc);   // [3.7 Z-FILM]
        if (k.game != game_k.game && game_k.game != 0) close_game();   // [3.7 P-OZET] a new game: the last one's card is final
        if (game_k.game != k.game || (steps & 31u) == 0) {
          if (ram.teams.on || game_k.game != k.game) game_teams = ram.teams;
        }
        game_k = k;
      }
      if (p.round > int(rounds.size()) && p.round == int(rounds.size()) + 1) rounds.push_back(at);
      // [3.7 Z-FILM] the game a round belongs to: the card's once it follows the round (at the round's first set it may still say the last game)
      while (round_games.size() < rounds.size()) round_games.push_back(0);
      if (k.round_open && !rounds.empty() && at.n > rounds.back().n) round_games.back() = k.game;
      res.end = at;
    }
    if (link && p.sets == 0) pictures->n = 0;   // [3.7 P-CILA3] a rebuild's boot is in no video (video_export.cpp)
    if (p.key_valid) {
      clock_now = hl::ClockMark{hl::Key{p.key_e, p.key_n}, pictures->n};
      if (res.clock.empty() || res.clock.back().at.epoch != p.key_e || p.key_n >= res.clock.back().at.n + hl::kClockStep) res.clock.push_back(clock_now);
    }
    if (p.sets != last_sets) {
      last_sets = p.sets;
      last_move = Clock::now();
    }
    res.sets = p.sets;
    if ((steps & 63u) == 0) {
      const double total = req_.total_ms > 0 ? double(req_.total_ms) : 0.0;
      progress(total > 0 ? double(p.t_ms) / total : 0.0, p.round);
    }
    if (!fail.empty()) break;
    if (p.ended) {
      ended = true;
      break;
    }
    if (!end_why.empty()) {
      if (server_replay_done(end_why)) ended = true;
      else fail = "the view ended: " + end_why;
      break;
    }
    const session::SessionPhase ph = s->phase();
    if (ph == session::SessionPhase::Ended || ph == session::SessionPhase::Crashed) {
      fail = "the replay session ended early";
      break;
    }
    if (secs_since(last_move) > kStallS) {
      fail = "the replay stalled";
      break;
    }
  }
  if (cfg.round_points && ended) {   // the last round start's state may still be in the making (a worker's ~0.1 s)
    const size_t had = points.size();
    for (const Clock::time_point w = Clock::now(); points.size() == had && points.size() < rounds.size() && secs_since(w) < 2.0;) {
      take_points();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  s.reset();   // the session goes first (it holds the link)
  if (hooks_.end) hooks_.end();
  if (link) link->stop();
  if (cancel_.load()) {
    finish_with(S::Cancelled, "");
    return;
  }
  if (!fail.empty()) {
    finish_with(S::Failed, fail);
    return;
  }
  if (!ended) {
    finish_with(S::Failed, "the replay did not reach its end");
    return;
  }
  res.ended = true;
  if (!res.clock.empty()) {   // [3.7 P-CILA3] the playback's end: the pictures after its last set too
    if (res.clock.back().at.epoch == clock_now.at.epoch && res.clock.back().at.n == clock_now.at.n) res.clock.back() = clock_now;
    else res.clock.push_back(clock_now);
  }
  if (game_k.game != 0) close_game();   // [3.7 P-OZET]
  res.round_starts = rounds;
  if (std::none_of(round_games.begin(), round_games.end(), [](uint32_t g) { return g == 0; })) res.round_games = round_games;   // [3.7 Z-FILM]
  for (const hl::PrimEv& e : hl::with_doors(list.prim_log(), doors)) res.prims.push_back(hl::to_stored(e));
  std::fprintf(stderr,"[door] carriers=%d near=%d alone=%d\n",watch.carriers,watch.reached,watch.alone);
  res.overflow = res.prims.size() >= hl::kMaxEvents;
  res.wall_ms = uint32_t(std::min(secs_since(t0_) * 1000.0, 4.0e9));
  std::string why;
  if (!hl::analysis_save(req_.out_dir, res, &why)) {
    finish_with(S::Failed, "the result could not be saved: " + why);
    return;
  }
  hl::LiveLogCheck live;   // the live match's own log, when the file has one: the playback must have found the same changes
  if (auto* r = dynamic_cast<replay::ReaderSource*>(req_.cfg.replay_source.get()); r && r->highlights_complete())
    live = hl::compare_live_log(r->highlights(), res.prims, r->header().format_rev);
  std::string facts = hl::analysis_facts_json(res, live);
  if (cfg.round_points) {   // [3.7 P-ANLAR]
    size_t bytes = 0;
    std::string pw;
    // [3.7 P-CILA4] points there are already stay when this playback made no more of them
    const bool more = points.size() > req_.points_have;
    if (!more) pw = "the ones there are reach as far";
    const bool good = more && write_points(req_, points_epoch, points, &bytes, &pw);
    if (!good) std::fprintf(stderr, "[analysis] %s: no round points: %s\n", req_.content.substr(0, 12).c_str(), pw.c_str());
    facts.back() = ',';
    facts += "\"points\":" + std::to_string(good ? points.size() : 0) + ",\"points_bytes\":" + std::to_string(bytes) + "}";
  }
  std::fprintf(stderr, "[analysis] %s: %s (%llu steps)\n", req_.content.substr(0, 12).c_str(), facts.c_str(), (unsigned long long)steps);
  if (live.compared && !live.same)
    std::fprintf(stderr, "[analysis] %s: the live match's log differs from this playback's (see live_log)\n", req_.content.substr(0, 12).c_str());
  finish_with(S::Done, "", facts);
}

}  // namespace blt2::host
