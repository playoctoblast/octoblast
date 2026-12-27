// app20/tests/app_tests/test_p_cila4.cpp -- [3.7 P-CILA4] (docs/v37/P-CILA4.md): a server replay without round points gets them while it is watched, the
// rounds stay right when one is missing, the analysis by itself, «Kaydet» under a video's card, sharing again after the video moved to Photos, what
// is said once, older videos that wait for space. A fake link stands for the rebuild. Offline.
#include <chrono>
#include <thread>

#include "app/app_api.h"
#include "app/lobby_chan.h"
#include "app/replay/analysis.h"
#include "app/replay/replay_io.h"
#include "app/replay/server_replays.h"
#include "session/durum_box.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace hl = blt2::replay::hl;

namespace {

const std::string kId(64, 'e'), kOwn(64, 'a');
constexpr uint32_t kRoom = 7, kHere = 41;   // the room's session, a rebuild's own

class Link final : public session::SpectatorLink {
 public:
  session::ReplayControls ctl;
  session::ReplayProgress prog;
  session::SpectatorStatus status() const override {
    session::SpectatorStatus s;
    s.link = "bound";
    s.ready = true;
    s.ds_epoch = 9;
    s.players = 3;
    return s;
  }
  void stop() override {}
  void set_replay_controls(const session::ReplayControls& c) override { ctl = c; }
  session::ReplayControls replay_controls() const override { return ctl; }
  void report_replay(const session::ReplayProgress& p) override { prog = p; }
  session::ReplayProgress replay_progress() const override { return prog; }
  int file_format() const override { return 2; }
};

void write_server_file(const fs::path& p, const std::string& id) {
  std::vector<uint8_t> body;
  for (const auto& [t, len] : {std::pair(0x0B, 40), std::pair(0x0F, 24), std::pair(0x0C, 30), std::pair(0x0D, 50)}) {
    body.insert(body.end(), {uint8_t(t), uint8_t(len), 0});
    for (int i = 0; i < len; ++i) body.push_back(uint8_t(i * 3 + t));
  }
  const std::string head = "BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",\"match_id\":\"" + id +
                           "\",\"created_unix\":1795000000,\"ds_epoch\":7,\"sets\":30630,\"duration_ms\":512000,\"sets_sha256\":\"" + std::string(64, '1') +
                           "\",\"players\":[{\"aid\":0,\"name\":\"Ali\"},{\"aid\":1,\"name\":\"Bea\"},{\"aid\":2,\"name\":\"Cem\"}],\"watch\":\"" +
                           std::string(16, '7') + "\",\"engine\":\"jit-a64\",\"end\":\"close\",\"records\":4}\n";
  std::string f = head + std::string(body.begin(), body.end());
  const lchan::Key32 d = lchan::sha256(f);
  f += std::string("\x00\x20\x00", 3) + std::string(d.begin(), d.end());
  fs::create_directories(p.parent_path());
  test::write_file(p, f);
}

// a whole round start state of build `stat`
std::vector<uint8_t> state(uint32_t epoch, uint32_t n, const std::string& stat = kOwn) {
  namespace dz = session::durum;
  std::vector<uint8_t> raw(3000), lc(30, 'l'), meta(20, 'm');
  for (size_t i = 0; i < raw.size(); ++i) raw[i] = uint8_t(i * n >> 3);
  dz::Header h;
  h.point = dz::Point::R;
  h.ds_epoch = epoch;
  h.n = n;
  h.state_len = uint32_t(raw.size());
  h.state_sha = dz::sha256(raw.data(), raw.size());
  h.static_id = stat;
  h.class_id = std::string(64, 'c');
  h.game_sha1 = std::string(40, 'a');
  std::vector<uint8_t> box;
  std::string err;
  CHECK(dz::build(h, {{dz::Tag::State, dz::Codec::Zstd, 1, &raw}, {dz::Tag::LayerC, dz::Codec::Raw, 1, &lc}, {dz::Tag::Meta, dz::Codec::Raw, 1, &meta}}, nullptr, &box, &err));
  return box;
}

// [3.7 Q-TELEFON3] the internet server: its replay list has the one match
class Server final : public LobbyClient {
 public:
  uint64_t bytes = 0;
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    LobbyResult r;
    r.ok = q.kind == ClientRequest::Kind::ListReplays;
    if (!r.ok) return r;
    r.response.kind = ServerResponse::Kind::ReplayList;
    r.response.raw = "{\"ReplayList\":{\"items\":[{\"id\":\"" + kId + "\",\"created_unix\":1795000000,\"duration_ms\":512000,\"sets\":30630,\"players\":[{\"aid\":0,\"name\":\"Ali\"}]," +
                     "\"bytes\":" + std::to_string(bytes) + ",\"watch\":\"" + std::string(16, '7') + "\",\"engine\":\"jit-a64\"}],\"page\":0,\"more\":false,\"total\":1}}";
    return r;
  }
};

struct Rig {
  test::Scratch dir;
  Server server;
  struct Plat final : PlatformServices {
    double t = 100;
    Os o = Os::MacOs;
    Os os() const override { return o; }
    double now_s() const override { return t; }
    std::string local_ip() const override { return "10.0.0.83"; }
    void open_folder(const std::string&) override {}
    void open_fix(FixKind) override {}
    void set_clipboard(const std::string&) override {}
    std::string display_path(const std::string& p) const override { return p; }
  } plat;
  std::shared_ptr<Link> link = std::make_shared<Link>();
  std::vector<session::SpectatorConfig> opened;
  std::vector<AutoEvent> ev;
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  explicit Rig(const std::string& name, bool auto_analysis = false) : dir(name) {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    cfg.v3_setup = false;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = kOwn;
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = cfg.replay_analysis = cfg.clip_export = cfg.video_export = true;
    cfg.auto_analysis = auto_analysis;
    cfg.clip_dir = (dir.dir / "Movies").u8string();
    cfg.watch_identity = std::string(64, '7');
    cfg.durum_link = [](const session::SpectatorConfig&, std::string*) { return std::shared_ptr<session::SpectatorLink>(); };
    cfg.spectator_link = [this](const session::SpectatorConfig& sc, std::string*) -> std::shared_ptr<session::SpectatorLink> {
      opened.push_back(sc);
      link->prog = session::ReplayProgress{};
      link->ctl = session::ReplayControls{};
      return link;
    };
    boot();
    write_server_file(file(), kId);
    server.bytes = uint64_t(fs::file_size(file()));
  }
  void boot() {
    AppServices svc;
    svc.platform = &plat;
    svc.lobby_client = &server;
    m.reset();
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
    m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  }
  // [3.7 Q-TELEFON3] the «Sunucu» tab with its one row
  std::optional<UiSrvEntry> row() {
    m->apply(make_action(UiActionKind::ServerReplayTab, {}, 1));
    if (!wait("srep_list")) return std::nullopt;
    const UiSrvReplays s = m->snapshot().replay.list.server;
    CHECK(s.tab && s.entries.size() == 1);
    return s.entries.empty() ? std::nullopt : std::optional<UiSrvEntry>(s.entries[0]);
  }
  std::optional<AnalysisRequest> by_itself(int ticks = 60) {   // the analysis the app starts on its own
    std::optional<AnalysisRequest> q;
    for (int i = 0; i < ticks && !q; ++i) {
      tick();
      q = m->take_requests().start_analysis;
    }
    return q;
  }
  fs::path file(bool kept = false) const {
    const fs::path d = dir.dir / "data" / "server_replays";
    return (kept ? d / "kept" : d) / (kId + ".b5r");
  }
  fs::path points() const { return dir.dir / "data" / "server_replays" / (kId + ".b5p"); }
  void tick(int n = 1, double step = 0.1) {
    for (; n > 0; --n) {
      m->tick(plat.t += step);
      for (AutoEvent& e : m->take_events()) ev.push_back(std::move(e));
    }
  }
  std::string last(const std::string& name) const {
    for (auto e = ev.rbegin(); e != ev.rend(); ++e)
      if (e->event == name) return e->detail_json;
    return {};
  }
  bool wait(const std::string& name) {   // an event of a thread
    for (int i = 0; i < 500; ++i) {
      tick(1, 0.001);
      if (!last(name).empty()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
  // the view of the file runs; its session's configuration
  bool stopped = false;   // the session before it was asked to stop
  std::optional<session::SessionConfig> view() {
    stopped = false;
    for (int i = 0; i < 3; ++i) {
      tick();
      auto q = m->take_requests();
      stopped = stopped || q.stop_session;
      if (!q.start_session) continue;
      m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""}, session::SessionStats{});
      return q.start_session;
    }
    return std::nullopt;
  }
  std::optional<session::SessionConfig> open() {
    m->apply(nav_action(AppState::Replays));
    m->post_command("spectate_file " + test::S(file()));
    return view();
  }
  void at(int round, uint32_t n) {
    session::ReplayProgress& p = link->prog;
    p.started = p.key_valid = p.can_next_round = true;
    p.key_e = kRoom, p.key_n = n, p.sets = n, p.round = round, p.t_ms = n * 1000 / 60;
    m->match_karne(UiKarne{});
    tick();
  }
  void point(uint32_t n, bool full = true) {
    session::RoundPoint p;
    p.epoch = kHere, p.n = n, p.full = full, p.box = state(kHere, n);
    m->on_round_point(std::move(p));
    tick();
  }
  void act(UiActionKind k, const std::string& text = {}, int value = 0) {
    m->apply(make_action(k, text, value));
    tick();
  }
  UiReplayPlayer player() const { return m->snapshot().replay.player; }
  bool analysed(const std::vector<uint32_t>& starts) {
    hl::AnalysisResult r;
    r.kind = hl::SourceKind::Server;
    r.content = replay::replay_content_id(file().u8string());
    r.replay_size = uint64_t(fs::file_size(file()));
    for (uint32_t n : starts) r.round_starts.push_back({kRoom, n});
    r.end = {kRoom, 30000};
    r.sets = r.updates = 30000;
    r.ended = true;
    std::string why;
    return hl::analysis_save((dir.dir / "data" / "replay_analysis").u8string(), r, &why);
  }
  void stored(const std::vector<uint32_t>& at_n, uint32_t epoch, const std::string& stat = kOwn) {
    std::vector<srep::PointBox> v;
    for (uint32_t n : at_n) v.push_back({n, true, state(epoch, n, stat)});
    const std::vector<uint8_t> b = srep::build_points(kId, epoch, v);
    CHECK(!b.empty());
    test::write_file(points(), std::string(b.begin(), b.end()));
  }
  size_t count_stored() const {
    const std::string s = test::read_file(points());
    srep::Points p;
    std::string why;
    return srep::parse_points(std::vector<uint8_t>(s.begin(), s.end()), kId, &p, &why) ? p.entries.size() : 0;
  }
};

}  // namespace

// H-441 4: no points and never analysed: the view takes every round start as it passes it, «Önceki tur» goes there at once, and the points stay
// beside the replay for the next opening
TEST(p_cila4_a_watched_server_replay_gets_its_points) {
  Rig r("cila4-watch");
  auto c = r.open();
  CHECK(c && c->round_points && !c->durum && r.m->round_point_take() != nullptr);
  if (!c) return;
  r.at(1, 120);
  r.point(100);
  r.at(2, 2100);
  r.point(2000);
  CHECK(r.player().can_prev_round);
  r.at(3, 4500);
  r.point(4000);
  CHECK_EQ(r.opened.size(), size_t(1));
  r.act(UiActionKind::ReplayPrevRound);
  c = r.view();
  CHECK(r.stopped);
  CHECK(r.opened.size() == 2 && r.opened[1].point_chain && r.opened[1].point_chain->size() == 1 && r.opened[1].point_n == 2000 && r.opened[1].point_round == 2 &&
        r.opened[1].point_epoch == kHere);
  CHECK(c && c->durum && !c->round_points && r.m->round_point_take() == nullptr);   // a view that starts at a state takes none
  CHECK(r.wait("srep_take_saved"));
  CHECK_EQ(r.count_stored(), size_t(3));
  CHECK(!fs::exists(r.points().u8string() + ".new"));
  // forward beyond the last known round: from there, not from the start
  r.at(2, 2100);
  r.act(UiActionKind::ReplayNextRound);
  CHECK(r.opened.size() == 3 && r.opened.back().point_n == 4000 && r.opened.back().point_round == 3);
  (void)r.view();
  r.act(UiActionKind::ReplayExit);
  r.m->take_requests();
  // the next opening: there at once; it goes on taking, the file may end at round 3
  c = r.open();
  CHECK(c && c->round_points);
  CHECK(r.last("srep_points").find("\"points\":3") != std::string::npos);
  r.at(1, 120);
  r.act(UiActionKind::ReplayNextRound);
  CHECK(r.opened.back().point_n == 2000 && r.opened.back().point_round == 2);
}

// a server's own points (the room's session): nothing is taken; another build's, or ones that did not load here: new ones are
TEST(p_cila4_who_takes) {
  Rig r("cila4-who");
  r.stored({100, 2000}, kRoom);
  auto c = r.open();
  CHECK(c && !c->round_points && r.m->round_point_take() == nullptr);
  r.act(UiActionKind::ReplayExit);
  r.m->take_requests();
  r.stored({100, 2000}, kRoom, std::string(64, 'b'));
  c = r.open();
  CHECK(c && c->round_points && !r.player().can_prev_round);
  r.act(UiActionKind::ReplayExit);
  r.m->take_requests();
  // its own points do not load: said once, the view plays on, the next view from the start takes new ones and they replace the file
  r.stored({100, 2000, 4000}, kRoom);
  c = r.open();
  CHECK(c && !c->round_points);
  r.at(1, 120);
  r.act(UiActionKind::ReplayNextRound);
  (void)r.view();
  r.at(1, 50);
  r.link->prog.points_failed = true;
  r.act(UiActionKind::ReplayNextRound);
  CHECK(r.last("srep_points_off").find("load") != std::string::npos);
  r.act(UiActionKind::ReplayExit);
  r.m->take_requests();
  c = r.open();
  CHECK(c && c->round_points);
  r.at(1, 120);
  r.point(100);
  r.ev.clear();
  r.act(UiActionKind::ReplayExit);
  CHECK(r.wait("srep_take_saved"));
  CHECK_EQ(r.count_stored(), size_t(1));
}

// a round start without a state ends the taking there: point i stays round i + 1. No room on the disk: the points still serve this view
TEST(p_cila4_a_missed_round_and_a_full_disk) {
  Rig r("cila4-missed");
  CHECK(r.open().has_value());
  r.at(1, 120);
  r.point(100);
  r.at(3, 4500);
  r.point(4000);   // round 2's never came
  CHECK(r.m->round_point_take() == nullptr);
  CHECK(r.last("srep_take_off").find("missed") != std::string::npos);
  r.act(UiActionKind::ReplayExit);
  r.m->take_requests();
  CHECK(r.wait("srep_take_saved"));
  CHECK_EQ(r.count_stored(), size_t(1));
  fs::remove(r.points());
  fs::create_directories(r.points().u8string() + ".new");
  r.ev.clear();
  CHECK(r.open().has_value());
  r.at(1, 120);
  r.point(100);
  r.at(2, 2100);
  r.point(2000);
  r.at(2, 3000);
  r.act(UiActionKind::ReplayPrevRound);
  CHECK(r.opened.back().point_n == 100 && r.opened.back().point_round == 1);
  CHECK(r.wait("srep_take_saved"));
  CHECK(r.last("srep_take_saved").find("\"ok\":false") != std::string::npos && !fs::exists(r.points()));
}

// REV-3: the server's points lack round 3; the analysis knows the rounds: the later points keep their numbers, and round 3 is reached from round 2's
TEST(p_cila4_a_missing_point_shifts_no_round) {
  Rig r("cila4-rev3");
  r.stored({100, 2000, 6000, 8000}, kRoom);
  CHECK(r.analysed({101, 2001, 4001, 6001, 8001}));
  CHECK(r.open().has_value());
  r.at(4, 6500);
  r.act(UiActionKind::ReplayNextRound);
  CHECK(r.opened.back().point_n == 8000 && r.opened.back().point_round == 5);
  (void)r.view();
  r.at(4, 6500);
  r.act(UiActionKind::ReplayPrevRound);   // round 3: from round 2's point, then forward
  CHECK(r.opened.back().point_n == 2000 && r.opened.back().point_round == 2);
  CHECK(r.link->ctl.jump == 1 && r.link->ctl.jump_n == 4001);
  (void)r.view();
  r.at(2, 3000);
  const UiReplayPlayer p = r.player();
  CHECK(p.seeking && p.seek_pct >= 45 && p.seek_pct <= 55);   // (3000 - 2000) / (4001 - 2000)
  r.at(3, 4001);
  CHECK(!r.player().seeking);
  r.at(2, 2500);
  const size_t n = r.opened.size();
  r.act(UiActionKind::ReplayNextRound);   // forward to round 3, not past it to round 4's point
  CHECK(r.opened.size() == n && r.link->ctl.jump_n == 4001);
}

// desktops: a server replay that was watched is analysed by itself once the menus are idle, with all its points; the player's own wishes come first
TEST(p_cila4_the_analysis_by_itself) {
  Rig r("cila4-auto", true);
  CHECK(r.open().has_value());
  r.at(1, 120);
  r.point(100);
  r.act(UiActionKind::ReplayExit);
  CHECK(r.wait("srep_take_saved"));
  r.m->take_requests();
  std::optional<AnalysisRequest> q;
  for (int i = 0; i < 60 && !q; ++i) {
    r.tick();
    q = r.m->take_requests().start_analysis;
  }
  CHECK(q.has_value());
  if (!q) return;
  CHECK(q->server && q->points_have == 1);
  CHECK_EQ(q->points_path, r.points().u8string());
  UiFrameInput in = r.m->snapshot();
  CHECK(in.replay.list.analysis.state == UiAnalysisState::None);   // no card
  CHECK(r.open().has_value());                                     // watching again: it goes, quietly
  CHECK(r.last("replay_analysis_end").find("\"auto\":true") != std::string::npos);
  r.act(UiActionKind::ReplayExit);
  // analysed: nothing to do
  CHECK(r.analysed({101}));
  r.boot();
  CHECK(r.open().has_value());
  r.act(UiActionKind::ReplayExit);
  r.m->take_requests();
  r.tick(100);
  CHECK(!r.m->take_requests().start_analysis);
  Rig phone("cila4-noauto");   // elsewhere «Analiz» stays the player's
  CHECK(phone.open().has_value());
  phone.act(UiActionKind::ReplayExit);
  phone.m->take_requests();
  phone.tick(100);
  CHECK(!phone.m->take_requests().start_analysis);
}

// PA-6: «Analiz» in the list of the replay being watched: the playback ends and the job starts with its card
TEST(p_cila4_analyse_what_is_being_watched) {
  Rig r("cila4-here");
  CHECK(r.open().has_value());
  r.at(1, 120);
  CHECK(r.player().can_analyse);
  r.m->apply(make_action(UiActionKind::ReplayAnalyse, {}, 2));
  auto q = r.m->take_requests();
  CHECK(q.stop_session && q.start_analysis && q.start_analysis->server);
  r.tick();
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && in.replay.list.analysis.state == UiAnalysisState::Running);
  Rig done("cila4-here-done");
  CHECK(done.analysed({101}));
  CHECK(done.open().has_value());
  done.at(1, 120);
  CHECK(!done.player().can_analyse);
}

// [3.7 Q-TELEFON3] REV-CILA4-1: while the watched replay is analysed by itself its row in «Sunucu» says so, and «Analiz» there shows that job: nothing
// starts again; from then on it is the player's own (its card, its end, İptal)
TEST(qtel3_a_server_row_says_that_it_is_being_analysed_and_shows_the_job) {
  Rig r("qtel3-row", true);
  CHECK(r.open().has_value());
  r.act(UiActionKind::ReplayExit);
  r.m->take_requests();
  auto e = r.row();
  CHECK(e && e->cached && !e->ozet_auto);
  CHECK(r.by_itself().has_value());
  e = r.row();
  CHECK(e && e->ozet_auto && !e->analysed);
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
  AnalysisReport rep;
  rep.state = AnalysisReport::State::Running;
  rep.fraction = 0.4;
  r.m->on_analysis(rep);
  r.act(UiActionKind::ReplayAnalyse, kId, 1);
  auto q = r.m->take_requests();
  CHECK(!q.start_analysis && !q.cancel_analysis);
  UiReplayList l = r.m->snapshot().replay.list;
  CHECK(l.analysis.state == UiAnalysisState::Running && l.analysis.fraction > 0.39f && l.analysis.server && l.analysis.path == kId);
  CHECK(l.analysis.title.find("Ali") != std::string::npos && l.server.tab && l.server.entries.size() == 1 && !l.server.entries[0].ozet_auto);
  r.act(UiActionKind::ReplayAnalyse, kId, 1);   // (its card is over the rows; asked again it is simply busy)
  CHECK(!r.m->take_requests().start_analysis);
  rep.state = AnalysisReport::State::Done;
  r.m->on_analysis(rep);
  r.tick();
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::Done);
  // İptal on the card stops it and it does not come back by itself
  Rig c("qtel3-cancel", true);
  CHECK(c.open().has_value());
  c.act(UiActionKind::ReplayExit);
  c.m->take_requests();
  CHECK(c.by_itself().has_value());
  c.act(UiActionKind::ReplayAnalyse, kId, 1);
  c.act(UiActionKind::ReplayAnalyseCancel);
  CHECK(c.m->take_requests().cancel_analysis);
  rep.state = AnalysisReport::State::Cancelled;
  c.m->on_analysis(rep);
  CHECK(!c.by_itself(100).has_value());
  // another replay's «Analiz» still takes the emulator: the automatic job goes and waits
  Rig o("qtel3-other", true);
  const std::string id2(64, 'f');
  write_server_file(o.file().parent_path() / (id2 + ".b5r"), id2);
  CHECK(o.open().has_value());
  o.act(UiActionKind::ReplayExit);
  o.m->take_requests();
  CHECK(o.by_itself().has_value());
  o.m->post_command("replay_analyse_server " + id2);
  o.tick();
  q = o.m->take_requests();
  CHECK(q.cancel_analysis && q.start_analysis && q.start_analysis->points_id == id2);
}

// [3.7 Q-TELEFON3] REV-CILA4-2: «Analiz» while watching a server replay: behind the card is the tab that lists the replay
TEST(qtel3_analyse_while_watching_stays_on_the_replays_tab) {
  for (const bool kept : {false, true}) {
    for (const bool from_server : {false, true}) {
      Rig r(std::string("qtel3-tab") + (kept ? "k" : "c") + (from_server ? "s" : "d"));
      r.m->apply(nav_action(AppState::Replays));
      if (kept) r.m->post_command("srep_keep_now " + kId), r.tick();
      CHECK(fs::exists(r.file(kept)));
      if (from_server) CHECK(r.row().has_value());
      r.m->post_command("spectate_file " + test::S(r.file(kept)));
      CHECK(r.view().has_value());
      r.at(1, 120);
      r.act(UiActionKind::ReplayAnalyse, {}, 2);
      const UiFrameInput in = r.m->snapshot();
      CHECK(in.state == AppState::Replays && in.replay.list.analysis.state == UiAnalysisState::Running);
      CHECK_EQ(in.replay.list.server.tab, !kept || from_server);   // only cached: «Sunucu»; kept: on both, the one it was opened from
      CHECK(r.wait("srep_list") == in.replay.list.server.tab);     // the list behind the card is there when the card goes
    }
  }
}

// REV-2: «Kaydet» while a finished clip's card is up: «Tekrara dön» finds the replay where it is now
TEST(p_cila4_keep_under_the_clips_card) {
  Rig r("cila4-keep");
  CHECK(r.open().has_value());
  r.at(2, 3000);
  r.m->apply(make_action(UiActionKind::ReplayClip, {}, 0));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Done;
  rep.path = q.start_video_export->out_path;
  r.m->on_video_export(rep);
  r.m->post_command("srep_keep_now " + kId);
  r.tick();
  CHECK(fs::exists(r.file(true)) && !fs::exists(r.file()));
  r.act(UiActionKind::ReplayClipResume);
  CHECK(r.last("replay_clip_resume").find("\"playing\":true") != std::string::npos);
  CHECK(fs::u8path(r.opened.back().file_path).parent_path().filename() == "kept");
}

// ── the finished video ──
namespace {
struct Photos final : VideoShelf {
  bool fail = false, sheet = false;
  std::vector<std::string> library, twins, gone;
  int64_t short_by = 0;
  Access access() override { return Access::Granted; }
  void ask() override {}
  bool direct() const override { return false; }
  bool sharing() const override { return sheet; }
  int64_t take_short() override { return std::exchange(short_by, 0); }
  void save(const std::string& p) override {
    if (!fail) library.push_back(fs::u8path(p).filename().u8string()), fs::remove(fs::u8path(p));
  }
  Save saved(std::string* e) override { return *e = "no", fail ? Save::Failed : Save::Done; }
  std::string keep(const std::string& p) override {
    CHECK(fs::exists(fs::u8path(p)));   // before the move
    twins.push_back(p + ".twin");
    test::write_file(fs::u8path(twins.back()), "twin");
    return twins.back();
  }
  void let_go(const std::string& t) override { gone.push_back(t), fs::remove(fs::u8path(t)); }
};
struct Phone {
  test::Scratch dir;
  struct Plat final : PlatformServices {
    double t = 100;
    std::vector<std::string> shared;
    Os os() const override { return Os::IOS; }
    double now_s() const override { return t; }
    std::string local_ip() const override { return "10.0.0.83"; }
    void open_folder(const std::string&) override {}
    void open_fix(FixKind) override {}
    void set_clipboard(const std::string&) override {}
    bool share_file(const std::string& p, const std::string&) override { return shared.push_back(p), true; }
    std::string display_path(const std::string& p) const override { return p; }
  } plat;
  std::shared_ptr<Photos> photos = std::make_shared<Photos>();
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  std::string replay;
  explicit Phone(const std::string& name) : dir(name) {
    cfg.v3_setup = false;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.os = Os::IOS;
    cfg.base_dir = (dir.dir / "data").u8string();
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of({});
    cfg.static_identity = kOwn;
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = cfg.video_export = true;
    cfg.video_shelf = photos;
    cfg.free_space = [](const std::string&) { return int64_t(500) * 1000000000; };
    boot();
    const fs::path d = dir.dir / "data" / "replays";
    fs::create_directories(d);
    replay = test::S(d / "20261025-120000_oda.blt2rep");
    replay::ReplayHeader h;
    h.room_kind = "lan";
    h.created_unix = 1792000000;
    h.local_slots = {0};
    h.players = {replay::ReplayPlayer{0, "Ali"}};
    replay::RecorderSink s(replay, h);
    s.identity(kOwn, std::string(64, 'c'), "jit");
    session::ReplaySeedPoint at;
    at.ds_epoch = 7, at.next_n = 1, at.frame = 100;
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n", meta = "blt2-replay-meta 1\nconsumed 1\n";
    s.seed(at, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(4096, 0x5A)}, session::ReplayBlob{"layerc_session", {lc.begin(), lc.end()}},
                session::ReplayBlob{"meta", {meta.begin(), meta.end()}}});
    for (uint32_t n = 1; n <= 40; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7, st.n = n, st.frame = 100 + n, st.recv_bitmap = 1, st.data_len = 4, st.data = {1, 2, 3, 4};
      s.set(st);
    }
    CHECK(s.finish(true));
  }
  void boot() {
    AppServices svc;
    svc.platform = &plat;
    m.reset();
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
  }
  void run(double s) {
    for (const double to = plat.t + s; plat.t < to;) m->tick(plat.t += 0.1);
  }
  std::string video() {
    m->apply(nav_action(AppState::Replays));
    run(0.2);
    m->apply(make_action(UiActionKind::ReplayExport, replay, video_export_value(DisplayFilter::Xbrz, true)));
    auto q = m->take_requests();
    CHECK(q.start_video_export.has_value());
    if (!q.start_video_export) return {};
    const std::string out = q.start_video_export->out_path;
    fs::create_directories(fs::u8path(out).parent_path());
    test::write_file(fs::u8path(out), "whole video");
    VideoExportReport rep;
    rep.state = VideoExportReport::State::Done;
    rep.path = out;
    m->on_video_export(rep);
    return out;
  }
  int said(const std::string& what) {   // toasts of this text in the next seconds
    int n = 0;
    bool was = false;
    for (int i = 0; i < 100; ++i) {
      run(0.1);
      bool is = false;
      for (const auto& t : m->snapshot().toasts) is = is || t.text.tr.find(what) != std::string::npos;
      n += is && !was;
      was = is;
    }
    return n;
  }
};
}  // namespace

// GAL-2: the video is in Photos (which the app may not read) and its card can share it again, as often as the player likes; nothing is added to
// Photos for it, and its twin goes with the card
TEST(p_cila4_share_again_after_photos) {
  Phone p("cila4-share");
  const std::string out = p.video();
  CHECK(p.plat.shared == std::vector<std::string>{out});   // by itself
  p.photos->sheet = true;
  p.run(1);
  CHECK(p.photos->library.empty() && p.photos->twins.empty());
  p.photos->sheet = false;
  p.run(1);
  CHECK(p.photos->library.size() == 1 && p.photos->twins.size() == 1 && !fs::exists(fs::u8path(out)));
  UiReplayExport card = p.m->snapshot().replay.list.export_job;
  CHECK(card.clip_share == 2 && card.place == "Fotoğraflar'a kaydedildi.");
  for (int i = 0; i < 2; ++i) p.m->apply(make_action(UiActionKind::ReplayClipShare));
  p.run(1);
  CHECK(p.plat.shared.size() == 3 && p.plat.shared[1] == p.photos->twins[0] && p.plat.shared[2] == p.photos->twins[0]);
  CHECK(p.photos->library.size() == 1 && p.photos->gone.empty());
  p.photos->sheet = true;   // still up while the card closes: it reads the twin
  p.m->apply(make_action(UiActionKind::ReplayExportClose));
  p.run(1);
  CHECK(p.photos->gone.empty());
  p.photos->sheet = false;
  p.run(1);
  CHECK(p.photos->gone == p.photos->twins);
  // the card was closed before the move: no twin stays
  p.photos->sheet = true;
  p.video();
  p.m->apply(make_action(UiActionKind::ReplayExportClose));
  p.photos->sheet = false;
  p.run(1);
  CHECK(p.photos->library.size() == 2 && p.photos->gone == p.photos->twins);
}

// REV-CILA3-1: Photos always fails: "in Files" is said for a video once, not at every start
TEST(p_cila4_in_files_is_said_once) {
  Phone p("cila4-files");
  p.photos->fail = true;
  const std::string out = p.video();
  p.run(1);
  const std::string files = std::string("Dosyalar uygulamasında: ") + kAppTitle + " › clips";
  CHECK_EQ(p.m->snapshot().replay.list.export_job.place, files);
  CHECK(p.photos->gone == p.photos->twins);
  for (int i = 0; i < 3; ++i) {
    p.boot();
    CHECK_EQ(p.said("Dosyalar uygulamasında"), 0);
  }
  CHECK(fs::exists(fs::u8path(out)));
  p.photos->fail = false;
  p.boot();
  CHECK_EQ(p.said("Fotoğraflar'a kaydedildi."), 1);
  CHECK(!fs::exists(fs::u8path(out)) && p.m->settings().videos_told.empty() && p.m->settings().videos_waiting.empty());
}

// GAL-6: older videos wait for space: Tekrarlar says how much, with the known message
TEST(p_cila4_older_videos_need_space) {
  Phone p("cila4-short");
  p.photos->short_by = 350 * 1000000;
  p.run(1);
  CHECK(p.m->snapshot().toasts.empty());   // not over the home screen
  p.m->apply(nav_action(AppState::Replays));
  CHECK_EQ(p.said("Yer yetmiyor: bu video için yaklaşık 351 MB"), 1);
  CHECK_EQ(p.said("Yer yetmiyor"), 0);
}
