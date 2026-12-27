// app20/tests/app_tests/test_v22_replay_wire.cpp -- [v22-replay] the replay wiring of app/ (docs/V22_REPLAY_WIRE.md),
// offline: the session seams over the .blt2rep Recorder / Reader (RecorderSink, ReaderSource) and AppMachine's recording
// lifecycle (room launch -> sink in the SessionConfig -> "Tekrarı kaydet" -> the game's Quit -> END, kept/), the
// Tekrarlar board (list, compat, pin / unpin / delete), Oynat (SessionKind::Replay, the bar's controls through the source,
// Çık back to the board), the settings keys, a build without playback and a playback error. All data is synthetic.
#include <algorithm>
#include <functional>

#include "app/app_api.h"
#include "app/json.h"
#include "app/lobby_chan.h"   // [B5-FMT2] sha256 of a test file
#include "app/replay/replay_io.h"
#include "app/replay/replay_store.h"
#include "test_main.h"
#include "test_util.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define RW_PORT "26700"
#else
#define RW_PORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

const std::string kStatic(64, 'a');
const std::string kClass(64, 'c');

class RwPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class RwLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  void seat() {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" RW_PORT;
    s.room_id = "ODA-9";
    s.slot = 0;
    s.room.room_id = "ODA-9";
    s.room.room_name = "Ayşe'nin odası";
    for (int i = 0; i < 2; ++i) {
      LobbyPlayer p;
      p.slot = i;
      p.name = i == 0 ? "Ayşe" : "Mert";
      p.is_host = i == 0;
      s.room.players.push_back(p);
    }
    snap = s;
  }
};

struct RwRig {
  test::Scratch dir;
  RwPlatform plat;
  RwLobby lobby;
  std::unique_ptr<AppMachine> m;
  // `os` and `tweak` (v3.1 replaykeep): the Switch rig, and a hook on the AppConfig/settings file before the machine starts
  // `tweak` ([REPLAY-IDX] MRG-RFMT-1): a last change of the AppConfig (a spectator link factory) before the machine starts
  explicit RwRig(const std::string& name, bool playback = true, Os os = Os::MacOs, const std::string& settings_json = "",
                 const std::function<void(AppConfig&)>& tweak = nullptr)
      : dir(name) {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    if (!settings_json.empty()) {
      fs::create_directories(dir.dir / "data");
      test::write_file(dir.dir / "data" / "launcher_settings.json", settings_json);
    }
    cfg.static_identity = kStatic;
    cfg.long_identity = kClass + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = playback;
    if (tweak) tweak(cfg);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  fs::path replays() const { return dir.dir / "data" / "replays"; }
  // a room launch through the lobby; returns the session config the host would create
  std::optional<session::SessionConfig> launch() {
    lobby.seat();
    LobbyEvent j;
    j.kind = LobbyEvent::Kind::Joined;
    j.job = "host";
    lobby.pending.push_back(j);
    tick();
    LobbyEvent l;
    l.kind = LobbyEvent::Kind::Launch;
    l.server_addr = "127.0.0.1:" RW_PORT;
    LaunchInstruction li;
    li.assigned_slot = 0;
    li.player_name = "Ayse";
    li.net_mode = "wm";
    li.ticket = "b2t1.aa.bb";
    li.role = "parent";
    li.host_slot = 0;
    li.relay_addr = "127.0.0.1:" RW_PORT;
    l.launch = li;
    lobby.pending.push_back(l);
    tick();
    return m->take_requests().start_session;
  }
  std::vector<AutoEvent> events(const std::string& name) {
    std::vector<AutoEvent> v;
    for (auto& e : m->take_events())
      if (e.event == name) v.push_back(e);
    return v;
  }
};

session::ReplaySet set_of(uint32_t epoch, uint32_t n, uint32_t frame) {
  session::ReplaySet s;
  s.ds_epoch = epoch;
  s.n = n;
  s.frame = frame;
  s.recv_bitmap = 0x3;
  s.data_len = 4;
  s.data = {uint8_t(n), 1, 2, 3, uint8_t(n >> 8), 5, 6, 7};
  return s;
}

// `legacy_seal`: the seed also carries a 32-byte "seal" blob, as V1 builds (dev and test only) wrote it
std::vector<session::ReplayBlob> seed_blobs(bool legacy_seal = false) {
  std::vector<session::ReplayBlob> b(3);
  b[0].tag = "melonds_state";
  b[0].bytes.assign(4096, 0x5A);
  b[1].tag = "layerc_session";
  const std::string lc = "blt2-layerc-session 1\nnext_n 5\n";
  b[1].bytes.assign(lc.begin(), lc.end());
  b[2].tag = "meta";
  const std::string meta = "blt2-replay-meta 1\nconsumed 5\n";
  b[2].bytes.assign(meta.begin(), meta.end());
  if (legacy_seal) b.push_back(session::ReplayBlob{"seal", std::vector<uint8_t>(32, 0xA5)});
  return b;
}

// the session's side of a recorded match: identity, a seed after set 4, sets 3..60 (3 and 4 before the seed: the reader
// starts the replay at 5), a round start, a round end
void record_match(session::ReplaySink& s, bool legacy_seal = false) {
  s.identity(kStatic, kClass, "jit");
  s.set(set_of(7, 3, 98));
  s.set(set_of(7, 4, 99));
  session::ReplaySeedPoint at;
  at.ds_epoch = 7;
  at.next_n = 5;
  at.frame = 100;
  s.seed(at, seed_blobs(legacy_seal));
  for (uint32_t n = 5; n <= 60; ++n) s.set(set_of(7, n, 95 + n));
  session::ReplayMark m;
  m.ds_epoch = 7;
  m.n = 10;
  m.kind = session::ReplayMarkKind::RoundStart;
  s.mark(m);
  m.n = 50;
  m.kind = session::ReplayMarkKind::RoundEnd;
  s.mark(m);
}

}  // namespace

TEST(v22_replay_io_round_trip) {
  test::Scratch d("rw-io");
  const std::string path = test::S(d.dir / "m.blt2rep");
  replay::ReplayHeader h;
  h.room_name = "Oda";
  h.room_kind = "lan";
  auto sink = std::make_shared<replay::RecorderSink>(path, h);
  CHECK(!sink->started());
  record_match(*sink);
  CHECK(sink->started() && sink->has_seed() && !sink->failed());
  std::string err;
  CHECK(sink->finish(true, &err));
  CHECK(fs::exists(fs::u8path(path)) && !fs::exists(fs::u8path(path + ".part")));
  replay::ReaderSource src;
  CHECK(src.open(path, &err));
  CHECK_EQ(src.header().static_id, kStatic);
  CHECK_EQ(src.header().class_id, kClass);
  CHECK_EQ(src.header().engine, std::string("jit"));
  CHECK_EQ(src.seeds().size(), size_t(1));
  if (!src.seeds().empty()) CHECK(src.seeds()[0].ds_epoch == 7 && src.seeds()[0].next_n == 5 && src.seeds()[0].frame == 100);
  CHECK_EQ(src.marks().size(), size_t(2));
  CHECK_EQ(src.rounds(), 1);
  CHECK(src.total_ms() > 0);
  std::vector<session::ReplayBlob> blobs;
  CHECK(src.load_seed(0, &blobs));
  CHECK_EQ(blobs.size(), size_t(3));
  if (blobs.size() == 3) CHECK(blobs[0].tag == "melonds_state" && blobs[0].bytes.size() == 4096 && blobs[1].tag == "layerc_session");
  // next() continues at the seed's next_n, in order, to the last set
  session::ReplaySet s;
  uint32_t want = 5;
  bool order_ok = true;
  while (src.next(&s)) {
    order_ok = order_ok && s.ds_epoch == 7 && s.n == want && s.data.size() == 8 && s.data[0] == uint8_t(want);
    ++want;
  }
  CHECK(order_ok);
  CHECK_EQ(want, 61u);
  // the controls and the progress pass through the source
  src.controls_mut().speed = 4;
  CHECK_EQ(src.controls().speed, 4);
  session::ReplayProgress p;
  p.round = 2;
  src.report(p);
  CHECK_EQ(src.progress().round, 2);
  // a session that never reached a match: nothing kept
  const std::string path2 = test::S(d.dir / "none.blt2rep");
  auto empty = std::make_shared<replay::RecorderSink>(path2, h);
  empty->identity(kStatic, kClass, "interp");
  empty->set(set_of(1, 0, 10));
  CHECK(!empty->finish(false, &err));
  CHECK(!fs::exists(fs::u8path(path2)) && !fs::exists(fs::u8path(path2 + ".part")));
}

TEST(v22_replay_wire_records_a_room_match) {
  RwRig r("rw-rec");
  auto cfg = r.launch();
  CHECK(cfg && cfg->kind == session::SessionKind::RoomHost && cfg->replay_sink != nullptr);
  if (!cfg || !cfg->replay_sink) return;
  CHECK(r.events("replay_record").size() == 1);
  // the session (here: the test) starts it with its identity and records a match
  record_match(*cfg->replay_sink);
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Match && in.match.replay_recording && !in.match.replay_kept);
  // Tab menu "Tekrarı kaydet"
  r.m->apply(make_action(UiActionKind::ReplayKeepCurrent));
  in = r.m->snapshot();
  CHECK(in.match.replay_kept);
  CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Bu oyun kalıcı olarak saklanacak.");
  // the game's own Quit: a clean END, the kept replay in kept/
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::GameQuit, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  CHECK(r.m->take_requests().stop_session);
  const auto rec = r.events("replay_recorded");
  CHECK_EQ(rec.size(), size_t(1));
  if (!rec.empty()) {
    json::Value d;
    CHECK(json::parse(rec[0].detail_json, d));
    CHECK(d.find("ok")->as_bool() && d.find("clean")->as_bool() && d.find("kept")->as_bool());
  }
  CHECK_EQ(test::entries(r.replays() / "kept").size(), size_t(1));
  // Tekrarlar lists it: compatible, complete, kept
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  in = r.m->snapshot();
  CHECK(in.state == AppState::Replays);
  CHECK_EQ(in.replay.list.entries.size(), size_t(1));
  if (!in.replay.list.entries.empty()) {
    const UiReplayEntry& e = in.replay.list.entries[0];
    CHECK(e.compat == UiReplayCompat::Ok && e.pinned && !e.partial && e.rounds == 1 && e.room_kind == "lan");
    CHECK_EQ(e.players.size(), size_t(2));
    CHECK_EQ(e.room_name, std::string("Ayşe'nin odası"));
    // Kalıcıdan çıkar, Sil
    r.m->apply(make_action(UiActionKind::ReplayUnpin, e.path));
    r.tick();
    CHECK(r.m->snapshot().replay.list.entries.size() == 1 && !r.m->snapshot().replay.list.entries[0].pinned);
    r.m->apply(make_action(UiActionKind::ReplayDelete, r.m->snapshot().replay.list.entries[0].path));
    r.tick();
    CHECK(r.m->snapshot().replay.list.entries.empty());
  }
  CHECK(r.m->snapshot().replay.list.recording_on && r.m->snapshot().replay.list.keep_auto == 50);   // [v31 replaykeep]
  CHECK(r.m->snapshot().settings.replay_keep == 50 && r.m->snapshot().settings.replay_cap_mb == 2000);
}

// [3.7 CO-1] the Tab menu's "Tekrarı kaydet" is a switch: the second press turns it off again (the file is then an automatic one)
TEST(v22_replay_wire_keep_toggles_off_again) {
  RwRig r("rw-keep-off");
  auto cfg = r.launch();
  CHECK(cfg && cfg->replay_sink != nullptr);
  if (!cfg || !cfg->replay_sink) return;
  record_match(*cfg->replay_sink);
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  r.m->apply(make_action(UiActionKind::ReplayKeepCurrent));
  CHECK(r.m->snapshot().match.replay_kept);
  r.m->apply(make_action(UiActionKind::ReplayKeepCurrent));
  CHECK(!r.m->snapshot().match.replay_kept && r.m->snapshot().match.replay_recording);
  CHECK_EQ(r.events("replay_unkeep").size(), size_t(1));
  r.m->apply(make_action(UiActionKind::ReplayKeepCurrent));   // and on again
  CHECK(r.m->snapshot().match.replay_kept);
  r.m->apply(make_action(UiActionKind::ReplayKeepCurrent));
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::GameQuit, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  CHECK(r.m->take_requests().stop_session);
  CHECK_EQ(test::entries(r.replays() / "kept").size(), size_t(0));
  CHECK_EQ(test::entries(r.replays()).size() >= size_t(1), true);
}

// [v35 PARTY-REC] a Parti Modu match (2..8 players on this device) is recorded like a room match: the launch carries a
// sink (kind "party", every local player in the header), the session's identity() starts the file, the match shows the
// Tab menu's "Tekrarı kaydet" (match.replay_recording), the finished file is listed as "party"; "Oyunları kaydet" off or a
// one-player board (a Single session: no DataSharing, no sets) gives no sink. Desktop and the Switch rig alike.
namespace {
std::optional<session::SessionConfig> party_launch(RwRig& r, int players) {
  r.m->apply(nav_action(AppState::Party));
  r.tick();
  for (int i = 1; i < players; ++i) r.m->post_command("party_add Test pad");
  r.tick();
  r.m->apply(make_action(UiActionKind::PartyStart));
  return r.m->take_requests().start_session;
}
void party_rec_case(Os os, const char* tag) {
  RwRig r(std::string("rw-party-") + tag, true, os);
  auto cfg = party_launch(r, 3);
  CHECK(cfg && cfg->kind == session::SessionKind::Party && cfg->party_players == 3 && cfg->replay_sink != nullptr);
  if (!cfg || !cfg->replay_sink) return;
  const auto started = r.events("replay_record");
  CHECK_EQ(started.size(), size_t(1));
  if (!started.empty()) {
    json::Value d;
    CHECK(json::parse(started[0].detail_json, d));
    CHECK(d.find("kind")->as_string() == "party");
  }
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.match.replay_recording);   // the session has not called identity() yet: nothing records
  record_match(*cfg->replay_sink);     // the session: identity (starts the file), a seed, sets, marks
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Party && in.match.replay_recording && !in.match.replay_kept);   // the Tab menu row
  r.m->apply(make_action(UiActionKind::ReplayKeepCurrent));
  CHECK(r.m->snapshot().match.replay_kept);
  // "Oyundan çık" (no game Quit): the file is finished, not clean, and listed
  r.m->apply(make_action(UiActionKind::LeaveRoom));
  const auto rec = r.events("replay_recorded");
  CHECK_EQ(rec.size(), size_t(1));
  if (!rec.empty()) {
    json::Value d;
    CHECK(json::parse(rec[0].detail_json, d));
    CHECK(d.find("ok")->as_bool() && d.find("seeded")->as_bool() && d.find("kept")->as_bool());
  }
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  in = r.m->snapshot();
  CHECK_EQ(in.replay.list.entries.size(), size_t(1));
  if (!in.replay.list.entries.empty()) {
    const UiReplayEntry& e = in.replay.list.entries[0];
    CHECK(e.compat == UiReplayCompat::Ok && !e.partial && e.room_kind == "party");
    CHECK_EQ(e.players.size(), size_t(3));
  }
}
}  // namespace

TEST(v35_party_rec_party_match_is_recorded_desktop) { party_rec_case(Os::MacOs, "mac"); }
TEST(v35_party_rec_party_match_is_recorded_switch) { party_rec_case(Os::Switch, "sw"); }

TEST(v35_party_rec_no_sink_when_off_or_alone) {
  {
    RwRig r("rw-party-off", true, Os::MacOs, "{\"replay_record\": false}");
    auto cfg = party_launch(r, 2);
    CHECK(cfg && cfg->kind == session::SessionKind::Party && cfg->replay_sink == nullptr);
    CHECK(r.events("replay_record").empty());
    CHECK(!r.m->snapshot().match.replay_recording);
  }
  {
    RwRig r("rw-party-alone");
    auto cfg = party_launch(r, 1);   // BAŞLAT with only the host: a Single session ([REPLAY-SP] since 3.5 it records too)
    CHECK(cfg && cfg->kind == session::SessionKind::Single && cfg->replay_sink != nullptr);
  }
}

// [REPLAY-SP, ruling 177] a single-player match is recorded like a room's: the launch carries a sink (kind "single", one
// player), the session starts the file with identity(), the Tab menu's "Tekrarı kaydet" shows once a round was seeded (a
// single-player session in the menus or the story has recorded nothing), the finished file is listed as "single" with a
// compatible identity and plays as an input stream on the engine of the recording. "Oyunları kaydet" off: no sink.
namespace {
session::ReplaySet stream_set_of(uint32_t epoch, uint32_t n, uint32_t frame, uint16_t keys) {
  session::ReplaySet t;
  t.ds_epoch = epoch;
  t.n = n;
  t.frame = frame;
  t.recv_bitmap = 1;
  t.data_len = 11;
  t.data = {uint8_t(keys & 0xFF), uint8_t(keys >> 8), 0, 0, 0, 0, 0, uint8_t(frame & 0xFF), uint8_t(frame >> 8), 0, 0};
  return t;
}
// a single-player recording as the session writes it: a seed per round (next_n 1), one tick per frame, round marks
void record_single(session::ReplaySink& s, const char* engine) {
  s.identity(kStatic, kClass, engine);
  for (uint32_t round = 1; round <= 2; ++round) {
    session::ReplaySeedPoint at;
    at.ds_epoch = round;
    at.next_n = 1;
    at.frame = 100 * round;
    s.seed(at, seed_blobs(false));
    session::ReplayMark m;
    m.ds_epoch = round;
    m.n = 0;
    m.kind = session::ReplayMarkKind::RoundStart;
    s.mark(m);
    for (uint32_t n = 1; n <= 30; ++n) s.set(stream_set_of(round, n, 100 * round + n - 1, uint16_t(n & 1)));
  }
}
}  // namespace

TEST(v35_replay_sp_single_match_is_recorded) {
  RwRig r("rw-single");
  auto cfg = party_launch(r, 1);
  CHECK(cfg && cfg->kind == session::SessionKind::Single && cfg->replay_sink != nullptr);
  if (!cfg || !cfg->replay_sink) return;
  const auto started = r.events("replay_record");
  CHECK_EQ(started.size(), size_t(1));
  if (!started.empty()) {
    json::Value d;
    CHECK(json::parse(started[0].detail_json, d));
    CHECK(d.find("kind")->as_string() == "single");
  }
  cfg->replay_sink->identity(kStatic, kClass, "jit");   // the session starts the file ...
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  UiFrameInput in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Single && !in.match.replay_recording);   // ... but no round yet: no Tab row
  session::ReplaySeedPoint at;
  at.ds_epoch = 1;
  at.next_n = 1;
  at.frame = 100;
  cfg->replay_sink->seed(at, seed_blobs(false));   // a round started
  in = r.m->snapshot();
  CHECK(in.match.replay_recording && !in.match.replay_kept);
  for (uint32_t n = 1; n <= 30; ++n) cfg->replay_sink->set(stream_set_of(1, n, 99 + n, 0));
  r.m->apply(make_action(UiActionKind::LeaveRoom));
  const auto rec = r.events("replay_recorded");
  CHECK_EQ(rec.size(), size_t(1));
  if (!rec.empty()) {
    json::Value d;
    CHECK(json::parse(rec[0].detail_json, d));
    CHECK(d.find("ok")->as_bool() && d.find("seeded")->as_bool());
  }
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  in = r.m->snapshot();
  CHECK_EQ(in.replay.list.entries.size(), size_t(1));
  if (!in.replay.list.entries.empty()) {
    const UiReplayEntry& e = in.replay.list.entries[0];
    CHECK(e.compat == UiReplayCompat::Ok && !e.partial && e.room_kind == "single" && e.room_name.empty());
    CHECK_EQ(e.players.size(), size_t(1));
    CHECK_EQ(e.players[0].name, std::string("Ayşe"));
  }
}

TEST(v35_replay_sp_single_off_and_plays_as_stream) {
  {
    RwRig r("rw-single-off", true, Os::MacOs, "{\"replay_record\": false}");
    auto cfg = party_launch(r, 1);
    CHECK(cfg && cfg->kind == session::SessionKind::Single && cfg->replay_sink == nullptr);
    CHECK(r.events("replay_record").empty());
  }
  // a single-player file plays as an input stream, a room's file as sets; both on the platform's own replay engine (Auto)
  struct Case {
    const char* kind;
    const char* engine;
    bool stream;
    session::EngineChoice want;
  };
  // (the engine is the platform's: a single-player recording plays on any engine, the input being keyed by the game's own
  // iteration counter; Auto = the room engine on every architecture, x86_64 included since 3.7 Y-X64TEKRAR)
  const Case cases[] = {{"single", "jit", true, session::EngineChoice::Auto},
                        {"single", "interp", true, session::EngineChoice::Auto},
                        {"lan", "jit", false, session::EngineChoice::Auto}};
  for (const Case& c : cases) {
    RwRig r(std::string("rw-single-play-") + c.kind + c.engine);
    replay::ReplayHeader h;
    h.static_id = kStatic;
    h.class_id = kClass;
    h.room_kind = c.kind;
    h.created_unix = 1792000000;
    h.local_slots = {0};
    h.players = {replay::ReplayPlayer{0, "Ayşe"}};
    const std::string path = test::S(r.replays() / "x.blt2rep");
    fs::create_directories(r.replays());
    {
      replay::RecorderSink s(path, h);
      if (std::string(c.kind) == "single") record_single(s, c.engine);
      else record_match(s);
      CHECK(s.finish(true));
    }
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    r.m->apply(make_action(UiActionKind::ReplayPlay, path));
    auto q = r.m->take_requests();
    CHECK(q.start_session && q.start_session->kind == session::SessionKind::Replay && q.start_session->replay_source);
    if (!q.start_session || !q.start_session->replay_source) continue;
    CHECK(q.start_session->replay_source->input_stream() == c.stream);
    CHECK(q.start_session->engine == c.want);
    // the stream: one tick per frame from the seed's next_n, in order
    auto src = q.start_session->replay_source;
    if (c.stream) {
      CHECK_EQ(src->seeds().size(), size_t(2));
      std::vector<session::ReplayBlob> blobs;
      CHECK(src->load_seed(0, &blobs));
      session::ReplaySet t;
      uint32_t n = 0;
      while (src->next(&t) && t.ds_epoch == 1) {
        ++n;
        CHECK(t.n == n && t.recv_bitmap == 1 && t.data_len == 11 && t.data.size() == 11 && t.data[0] == uint8_t(n & 1));
      }
      CHECK_EQ(n, 30u);
    }
  }
}

// [v31 replaykeep] a finished recording prunes the folder to the platform's retention (desktop 50 / Switch 20), the
// settings file overrides it, kept/ and non-replay files are not counted, and the event names what went.
namespace {
void old_replays(const fs::path& dir, int n) {
  fs::create_directories(dir);
  for (int i = 0; i < n; ++i) {
    replay::ReplayHeader h;
    h.static_id = kStatic;
    h.class_id = kClass;
    h.room_name = "Eski";
    h.room_kind = "lan";
    h.created_unix = 1700000000 + i * 100;
    h.local_slots = {0};
    h.players = {replay::ReplayPlayer{0, "Ayşe"}};
    const std::string p = test::S(dir / replay::file_name_for(h.created_unix, "Eski", 0));
    replay::Recorder rec;
    CHECK(rec.start(p, h));
    replay::ReplayTick t;
    t.ds_epoch = 1, t.n = 0, t.frame = 1, t.recv_bitmap = 1, t.data_len = 4;
    t.data.assign(4, 0);
    rec.put_tick(t);
    rec.put_seed(replay::SeedPoint{1, 1, 1}, {replay::SeedBlob{"melonds_state", std::vector<uint8_t>(64, 1)}});
    CHECK(rec.finish(true));
  }
}
size_t replay_files(const fs::path& dir) {
  size_t n = 0;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec)) n += e.is_regular_file(ec) && e.path().extension() == ".blt2rep" ? 1 : 0;
  return n;
}
}  // namespace

TEST(v31_replaykeep_prunes_after_a_match_per_platform) {
  struct Case {
    const char* name;
    Os os;
    const char* settings;
    size_t before, after;
    int deleted;
  };
  const Case cases[] = {
      {"rwk-desktop", Os::MacOs, "", 53, 50, 4},      // 53 old + the new one = 54 -> 50 stay, 4 go
      {"rwk-switch", Os::Switch, "", 25, 20, 6},      // 25 + 1 = 26 -> 20
      {"rwk-override", Os::MacOs, "{\"replay_keep_matches\": 8}", 12, 8, 5},   // 12 + 1 -> 8
      {"rwk-legacy-key", Os::MacOs, "{\"replay_keep\": 3}", 12, 13, 0},       // the 3.0 key (3 / 5 / 10) is ignored
  };
  for (const Case& c : cases) {
    RwRig r(c.name, true, c.os, c.settings);
    old_replays(r.replays(), int(c.before));
    // a replay the player keeps, a save-like file and a foreign file next to them
    fs::create_directories(r.replays() / "kept");
    old_replays(r.replays() / "kept", 3);
    test::write_file(r.replays() / "notes.txt", "x");
    test::write_file(r.dir.dir / "data" / "blt2_slot0.sav", "SAVE");
    auto cfg = r.launch();
    CHECK(cfg && cfg->replay_sink != nullptr);
    if (!cfg || !cfg->replay_sink) continue;
    record_match(*cfg->replay_sink);
    r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                          session::SessionStats{});
    r.m->on_session_event(session::SessionEvent{session::SessionEventKind::GameQuit, session::SessionPhase::InGame, -1, ""},
                          session::SessionStats{});
    CHECK_EQ(replay_files(r.replays()), c.after);
    CHECK_EQ(replay_files(r.replays() / "kept"), size_t(3));
    CHECK(fs::exists(r.replays() / "notes.txt") && fs::exists(r.dir.dir / "data" / "blt2_slot0.sav"));
    std::vector<AutoEvent> recd, pr;   // take_events() drains: split one batch
    for (auto& e : r.m->take_events()) {
      if (e.event == "replay_recorded") recd.push_back(e);
      if (e.event == "replay_pruned") pr.push_back(e);
    }
    CHECK_EQ(pr.size(), c.deleted > 0 ? size_t(1) : size_t(0));
    if (!pr.empty()) {
      json::Value d;
      CHECK(json::parse(pr[0].detail_json, d));
      CHECK_EQ(d.find("deleted")->as_int(), c.deleted);
      CHECK_EQ(d.find("paths")->size(), size_t(c.deleted));
    }
    // the new match is the newest one and is still there
    bool newest_ok = false;
    for (const auto& e : recd) {
      json::Value rd;
      newest_ok = newest_ok || (json::parse(e.detail_json, rd) && rd.find("ok") != nullptr && rd.find("ok")->as_bool());
    }
    CHECK(newest_ok);
  }
}

TEST(v22_replay_wire_plays_a_replay) {
  RwRig r("rw-play");
  // a finished replay in the folder
  fs::create_directories(r.replays());
  const std::string path = test::S(r.replays() / "20261025-120000_oda.blt2rep");
  replay::ReplayHeader h;
  h.room_name = "Oda";
  h.room_kind = "lan";
  h.created_unix = 1792000000;
  h.local_slots = {1};
  h.players = {replay::ReplayPlayer{0, "Ayşe"}, replay::ReplayPlayer{1, "Mert"}};
  {
    replay::RecorderSink s(path, h);
    record_match(s);
    CHECK(s.finish(true));
  }
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  CHECK_EQ(r.m->snapshot().replay.list.entries.size(), size_t(1));
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  auto q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Replay && q.start_session->replay_source);
  CHECK(r.m->state() == AppState::Booting);
  if (!q.start_session || !q.start_session->replay_source) return;
  auto src = q.start_session->replay_source;
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Match && in.match.kind == MatchKind::Replay);
  CHECK(in.match.roster[0].present && in.match.roster[1].present && in.match.roster[1].is_me && !in.match.roster[0].is_me);
  CHECK_EQ(in.replay.player.room_name, std::string("Oda"));
  CHECK_EQ(in.replay.player.rounds, 1);
  // the bar's controls reach the session through the source; no Tab menu in a replay (KI-5)
  r.m->apply(make_action(UiActionKind::MenuOpen));
  CHECK(r.m->state() == AppState::Match);
  r.m->apply(make_action(UiActionKind::ReplaySetSpeed, {}, 4));
  r.m->apply(make_action(UiActionKind::ReplayTogglePause));
  r.m->apply(make_action(UiActionKind::ReplayNextRound));
  const session::ReplayControls ctl = src->controls();
  CHECK(ctl.speed == 4 && ctl.paused && ctl.next_round == 1);
  session::ReplayProgress p;
  p.started = true;
  p.round = 1;
  p.t_ms = 1234;
  p.can_next_round = true;
  src->report(p);
  in = r.m->snapshot();
  CHECK(in.replay.player.paused && in.replay.player.speed == 4 && in.replay.player.t_ms == 1234 && in.replay.player.can_next_round);
  // Çık: the session stops, Tekrarlar again with that row focused
  r.m->apply(make_action(UiActionKind::ReplayExit));
  CHECK(r.m->take_requests().stop_session);
  in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && in.replay.list.focus_path == path && in.back_to == AppState::Home);
  // a playback error (e.g. a later seed that does not load): back to the board with a toast
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  CHECK(r.m->take_requests().start_session.has_value());
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::Error, session::SessionPhase::Booting, -1, "replay: boom"},
                        session::SessionStats{});
  in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && !in.problem && !in.toasts.empty() && in.toasts.back().text.tr == "Tekrar yarıda kaldı.");
}

// [v22-replay, PLAN §8.1 ruling 59] no seal: a replay recorded by one install plays on another install (another data
// folder, the same build identity), and so does a V1 file that still carries its seal blob; a damaged copy is still
// refused at Oynat ("Tekrar açılamadı.", no session). No key file is made in either data folder.
TEST(v22_replay_wire_plays_a_replay_from_another_install) {
  RwRig a("rw-port-a");
  auto cfg = a.launch();
  CHECK(cfg && cfg->replay_sink != nullptr);
  if (!cfg || !cfg->replay_sink) return;
  record_match(*cfg->replay_sink);
  a.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  a.m->on_session_event(session::SessionEvent{session::SessionEventKind::GameQuit, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  CHECK(a.m->take_requests().stop_session);
  std::string recorded;
  for (const std::string& f : test::entries(a.replays()))
    if (f.size() > 8 && f.substr(f.size() - 8) == ".blt2rep") recorded = f;
  CHECK(!recorded.empty());
  if (recorded.empty()) return;
  // install B: its own data folder; the file copied in as a player would (a friend's replay), plus a V1 file and a cut copy
  RwRig b("rw-port-b");
  fs::create_directories(b.replays());
  const fs::path copied = b.replays() / recorded;
  fs::copy_file(a.replays() / recorded, copied);
  const std::string v1 = test::S(b.replays() / "20261025-110000_v1.blt2rep");
  {
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
    h.created_unix = 1792000000;
    replay::RecorderSink s(v1, h);
    record_match(s, true);
    CHECK(s.finish(true));
  }
  const std::string cut = test::S(b.replays() / "20261025-110100_cut.blt2rep");
  {
    const std::string bytes = test::read_file(copied);
    test::write_file(fs::u8path(cut), bytes.substr(0, 200));   // the header only: no seed
  }
  b.m->apply(nav_action(AppState::Replays));
  b.tick();
  bool listed = false;
  for (const UiReplayEntry& e : b.m->snapshot().replay.list.entries)
    if (e.path == test::S(copied)) listed = e.compat == UiReplayCompat::Ok && !e.partial;
  CHECK(listed);
  for (const std::string& path : {test::S(copied), v1}) {
    b.m->apply(make_action(UiActionKind::ReplayPlay, path));
    auto q = b.m->take_requests();
    CHECK(q.start_session && q.start_session->kind == session::SessionKind::Replay && q.start_session->replay_source);
    if (!q.start_session || !q.start_session->replay_source) continue;
    auto src = q.start_session->replay_source;
    std::vector<session::ReplayBlob> blobs;
    CHECK(src->load_seed(0, &blobs));
    CHECK_EQ(blobs.size(), size_t(3));   // the V1 seal blob is dropped
    if (blobs.size() == 3) CHECK(blobs[0].tag == "melonds_state" && blobs[1].tag == "layerc_session" && blobs[2].tag == "meta");
    session::ReplaySet s;
    CHECK(src->next(&s) && s.ds_epoch == 7 && s.n == 5);
    b.m->apply(make_action(UiActionKind::ReplayExit));
    CHECK(b.m->take_requests().stop_session);
    CHECK(b.m->state() == AppState::Replays);
  }
  b.m->take_events();
  b.m->apply(make_action(UiActionKind::ReplayPlay, cut));
  CHECK(!b.m->take_requests().start_session.has_value());
  const UiFrameInput in = b.m->snapshot();
  CHECK(in.state == AppState::Replays && !in.toasts.empty() && in.toasts.back().text.tr == "Tekrar açılamadı.");
  CHECK_EQ(b.events("replay_play_failed").size(), size_t(1));
  CHECK(!fs::exists(a.replays() / "seal.key") && !fs::exists(b.replays() / "seal.key"));
}

TEST(v22_replay_wire_settings_and_switches) {
  // [v31 replaykeep] the retention overrides: absent = 0 (platform default), written only when set, odd values read as 0
  {
    Settings d;
    CHECK(d.replay_keep_matches == 0 && d.replay_cap_mb == 0);
    const std::string def = settings_to_json(d);
    CHECK(def.find("replay_keep_matches") == std::string::npos && def.find("replay_cap_mb") == std::string::npos);
    Settings o;
    o.replay_keep_matches = 120;
    o.replay_cap_mb = 4000;
    Settings back2;
    std::string e2;
    CHECK(settings_from_json(settings_to_json(o), back2, &e2));
    CHECK(back2.replay_keep_matches == 120 && back2.replay_cap_mb == 4000);
    Settings odd2;
    CHECK(settings_from_json("{\"replay_keep_matches\": 0, \"replay_cap_mb\": 7}", odd2, &e2));
    CHECK(odd2.replay_keep_matches == 0 && odd2.replay_cap_mb == 0);
    CHECK(settings_from_json("{\"replay_keep_matches\": \"many\", \"replay_cap_mb\": 1.5}", odd2, &e2));
    CHECK(odd2.replay_keep_matches == 0 && odd2.replay_cap_mb == 0);
    CHECK(settings_from_json("{\"replay_keep_matches\": 5000, \"replay_cap_mb\": 1000000}", odd2, &e2));
    CHECK(odd2.replay_keep_matches == 0 && odd2.replay_cap_mb == 0);
  }
  // the settings keys round trip; old files read as on / 5; odd values snap to 5
  Settings s;
  CHECK(s.replay_record && s.replay_keep == 5);
  s.replay_record = false;
  s.replay_keep = 10;
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK(!back.replay_record && back.replay_keep == 10);
  Settings odd;
  CHECK(settings_from_json("{\"replay_keep\": 7, \"replay_record\": \"yes\"}", odd, &err));
  CHECK(odd.replay_keep == 5 && odd.replay_record);
  // "Oyunları kaydet" off: a room launch carries no sink
  RwRig r("rw-off");
  r.m->apply(make_action(UiActionKind::SetReplayRecord, {}, 0));
  r.m->apply(make_action(UiActionKind::SetReplayKeep, {}, 3));
  CHECK(!r.m->snapshot().settings.replay_record);
  CHECK(r.m->snapshot().settings.replay_keep == 50);   // [v31 replaykeep] the 3.0 choice is ignored; the UI shows the effective count
  auto cfg = r.launch();
  CHECK(cfg && !cfg->replay_sink);
  // a build without playback: Oynat is greyed and refused with a toast
  RwRig n("rw-noplay", false);
  CHECK(!n.m->snapshot().replay.list.can_play);
  n.m->apply(make_action(UiActionKind::ReplayPlay, "/nowhere.blt2rep"));
  CHECK(!n.m->take_requests().start_session.has_value());
  CHECK(!n.m->snapshot().toasts.empty() && n.m->snapshot().toasts.back().text.tr == "Bu sürüm tekrar oynatamıyor.");
  // the enum names the automation and the host's `action` verb use
  CHECK_EQ(std::string(to_string(UiActionKind::ReplayPlay)), std::string("replay_play"));
  CHECK_EQ(std::string(to_string(UiActionKind::SetReplayKeep)), std::string("set_replay_keep"));
  CHECK_EQ(std::string(to_string(AppState::Replays)), std::string("replays"));
}

// [REPLAY-FMT, NS-1 / KARNE-4] a room match whose server seats the players out of slot order (slot 0 = aid 1, slot 1 = aid 0,
// as on 6 Nov): the recording gets the seat map from the lobby (a SEAT chunk), and its replay shows each name at the bomber
// (seat) it played, exactly as the live match did (roster by seat, seats.from_server), with "(sen)" on this device's player
TEST(v35_replay_fmt_seat_map_recorded_and_played_by_seat) {
  RwRig r("rw-seats");
  auto cfg = r.launch();
  CHECK(cfg && cfg->replay_sink != nullptr);
  if (!cfg || !cfg->replay_sink) return;
  // the match runs; the server reports the aids (LobbyPlayer.aid) on the next room update
  r.lobby.snap->room.in_game = true;
  r.lobby.snap->room.players[0].aid = 1;
  r.lobby.snap->room.players[1].aid = 0;
  LobbyEvent ch;
  ch.kind = LobbyEvent::Kind::RoomChanged;
  r.lobby.pending.push_back(ch);
  r.tick();
  record_match(*cfg->replay_sink);
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  UiFrameInput in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Room && in.match.seats.from_server && in.match.roster[0].name == "Mert" &&
        in.match.roster[1].name == "Ayşe");   // the live match, by seat
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::GameQuit, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  CHECK(r.m->take_requests().stop_session);
  std::string path;
  for (const auto& e : fs::directory_iterator(r.replays()))
    if (e.path().extension() == ".blt2rep") path = e.path().u8string();
  CHECK(!path.empty());
  if (path.empty()) return;
  {
    replay::Reader rd;
    CHECK(rd.open(path));
    CHECK_EQ(rd.header().format_rev, replay::kFormatRev);
    CHECK_EQ(rd.seat_maps().size(), size_t(1));
    const std::vector<replay::SeatEntry> s = rd.seats();
    CHECK(s.size() == 2 && s[0] == (replay::SeatEntry{0, 1, "Mert"}) && s[1] == (replay::SeatEntry{1, 0, "Ayşe"}));
  }
  r.lobby.snap.reset();
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  auto q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Replay);
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  in = r.m->snapshot();
  CHECK(in.state == AppState::Match && in.match.kind == MatchKind::Replay);
  CHECK(in.match.seats.from_server);
  CHECK(in.match.roster[0].present && in.match.roster[0].name == "Mert" && in.match.roster[0].slot == 1 && !in.match.roster[0].is_me);
  CHECK(in.match.roster[1].present && in.match.roster[1].name == "Ayşe" && in.match.roster[1].slot == 0 && in.match.roster[1].is_me);
  CHECK(in.match.seats.aid_for_slot(0) == 1 && in.match.seats.slot_for_aid(0) == 1);
  r.m->apply(make_action(UiActionKind::ReplayExit));
}

// [REPLAY-FMT] a replay without a seat map (3.1 and older files, Party, single player): the roster is by slot (seat = slot),
// as before
TEST(v35_replay_fmt_old_file_roster_by_slot) {
  RwRig r("rw-noseats");
  fs::create_directories(r.replays());
  const std::string path = test::S(r.replays() / "20261025-120000_oda.blt2rep");
  replay::ReplayHeader h;
  h.room_name = "Oda";
  h.room_kind = "lan";
  h.created_unix = 1792000000;
  h.local_slots = {1};
  h.format_rev = 1;
  h.players = {replay::ReplayPlayer{0, "Ayşe"}, replay::ReplayPlayer{1, "Mert"}};
  {
    replay::RecorderSink s(path, h);
    record_match(s);
    CHECK(s.finish(true));
  }
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  CHECK(r.m->take_requests().start_session.has_value());
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  const UiFrameInput in = r.m->snapshot();
  CHECK(!in.match.seats.from_server);
  CHECK(in.match.roster[0].name == "Ayşe" && in.match.roster[1].name == "Mert" && in.match.roster[1].is_me);
  CHECK(in.match.seats.aid_for_slot(0) == 0 && in.match.seats.aid_for_slot(1) == 1);
}

// [REPLAY-IDX] MRG-RFMT-1 (the REPLAY-FMT merge check): in AppMachine::snapshot() the watching branch (SEY-9: a spectator view
// runs) and a replay's seat map (REPLAY-FMT: roster by seat from the file) exclude each other. A replay with a seat map plays
// (roster by seat, no spectator panel); after Çık a spectator view starts (roster from the room's players, seat = slot, no
// name of the replay's file); "Oynat" while the view runs is refused and the snapshot stays the viewer's.
namespace {
class FakeLink final : public session::SpectatorLink {
 public:
  session::SpectatorStatus status() const override {
    session::SpectatorStatus s;
    s.link = "bound";
    s.ready = true;
    s.ds_epoch = 3;
    s.players = 2;
    s.host_engine = 0;
    return s;
  }
  void stop() override {}
};
}  // namespace

TEST(mrg_rfmt1_watcher_and_replay_seat_map_exclude_each_other) {
  RwRig r("rw-mrg-rfmt1", true, Os::MacOs, "", [](AppConfig& c) {
    c.watch_identity = std::string(64, '7');
    c.spectator_link = [](const session::SpectatorConfig&, std::string*) { return std::make_shared<FakeLink>(); };
  });
  fs::create_directories(r.replays());
  const std::string path = test::S(r.replays() / "20261122-120000_oda.blt2rep");
  {
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
    h.created_unix = 1795000000;
    h.local_slots = {0};
    h.players = {replay::ReplayPlayer{0, "Ayşe"}, replay::ReplayPlayer{1, "Mert"}};
    replay::RecorderSink s(path, h);
    s.seats({replay::SeatEntry{0, 1, "Mert"}, replay::SeatEntry{1, 0, "Ayşe"}});
    record_match(s);
    CHECK(s.finish(true));
  }
  // 1. the replay: roster by seat from the file, no spectator panel
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  CHECK(r.m->take_requests().start_session.has_value());
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  UiFrameInput in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Replay);
  CHECK(!in.match.spect.active);
  CHECK(in.match.seats.from_server);
  CHECK(in.match.roster[0].name == "Mert" && in.match.roster[1].name == "Ayşe");
  // a watch request while the replay runs starts no view (a session is open): the snapshot stays the replay's
  r.m->post_command("spectate_ticket 127.0.0.1:" RW_PORT " b2t1.aa.bb");
  r.tick();
  in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Replay && !in.match.spect.active && in.match.seats.from_server);
  r.m->apply(make_action(UiActionKind::ReplayExit));
  CHECK(r.m->take_requests().stop_session);
  r.tick();
  // 2. the spectator view (the link above is ready): the viewer's branch, nothing of the replay's seat map
  r.tick();
  auto q = r.m->take_requests();
  bool started = q.start_session.has_value() && q.start_session->kind == session::SessionKind::Party && q.start_session->spectator;
  if (!started) {   // the view starts at the tick after the replay's session is gone
    r.tick();
    q = r.m->take_requests();
    started = q.start_session.has_value() && q.start_session->spectator;
  }
  CHECK(started);
  if (!started) return;
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  in = r.m->snapshot();
  CHECK(in.match.spect.active);
  CHECK(in.match.kind == MatchKind::Room);
  CHECK(!in.match.seats.from_server);   // seat = slot: the replay's map is not used
  for (const UiMember& mem : in.match.roster) CHECK(mem.name != "Mert");
  // 3. "Oynat" while the view runs: refused (a session is open), the snapshot stays the viewer's
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  CHECK(!r.m->take_requests().start_session.has_value());
  in = r.m->snapshot();
  CHECK(in.match.spect.active && in.match.kind == MatchKind::Room && !in.match.seats.from_server);
}

// [B5-FMT2] a stored SERVER replay plays through the device player (owner, 23 Nov 2026, decision 2): the snapshot shows the
// replay bar (MatchKind::Replay, "Sunucu", the file's length), the bar's pause / speed / "Sonraki tur" go to the link as the
// player's controls, the rebuild's progress comes back, a normal end stays paused on the last frame ("Tekrar bitti") until
// Çık, which goes back to Tekrarlar; no Tab menu meanwhile.
namespace {
class FakeFileLink final : public session::SpectatorLink {
 public:
  session::ReplayControls ctl;
  session::ReplayProgress prog;
  int sets_calls = 0;
  session::SpectatorStatus status() const override {
    session::SpectatorStatus s;
    s.link = "bound";
    s.ready = true;
    s.ds_epoch = 9;
    s.players = 3;
    s.host_engine = 0;
    return s;
  }
  void stop() override {}
  void set_replay_controls(const session::ReplayControls& c) override { ctl = c; }
  session::ReplayControls replay_controls() const override { return ctl; }
  void report_replay(const session::ReplayProgress& p) override { prog = p; }
  session::ReplayProgress replay_progress() const override { return prog; }
  int file_format() const override { return 2; }
};
// a structurally valid format-2 file (the app's check_file reads its header: length, format)
void write_fmt2_file(const fs::path& p, const std::string& id) {
  std::vector<uint8_t> body;
  auto rec = [&](uint8_t t, size_t len) {
    body.push_back(t);
    body.push_back(uint8_t(len));
    body.push_back(uint8_t(len >> 8));
    for (size_t i = 0; i < len; ++i) body.push_back(uint8_t(i * 3 + t));
  };
  rec(0x0B, 40);
  rec(0x0F, 24);
  rec(0x0C, 30);
  rec(0x0D, 50);
  const std::string head = "BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",\"match_id\":\"" + id +
                           "\",\"created_unix\":1795000000,\"ds_epoch\":7,\"sets\":30630,\"duration_ms\":512000,\"sets_sha256\":\"" + std::string(64, '1') +
                           "\",\"players\":[{\"aid\":0,\"name\":\"Ali\"},{\"aid\":1,\"name\":\"Bea\"},{\"aid\":2,\"name\":\"Cem\"}],\"watch\":\"" +
                           std::string(16, '7') + "\",\"engine\":\"jit-a64\",\"end\":\"close\",\"records\":4}\n";
  std::vector<uint8_t> f(head.begin(), head.end());
  f.insert(f.end(), body.begin(), body.end());
  const lchan::Key32 d = lchan::sha256(std::string(f.begin(), f.end()));
  f.push_back(0x00);
  f.push_back(0x20);
  f.push_back(0x00);
  f.insert(f.end(), d.begin(), d.end());
  test::write_file(p, std::string(f.begin(), f.end()));
}
}  // namespace

TEST(b5fmt2_a_server_replay_plays_through_the_device_player) {
  auto link = std::make_shared<FakeFileLink>();
  RwRig r("rw-b5fmt2-player", true, Os::MacOs, "", [link](AppConfig& c) {
    c.watch_identity = std::string(64, '7');
    c.spectator_link = [link](const session::SpectatorConfig& sc, std::string*) -> std::shared_ptr<session::SpectatorLink> {
      return sc.file_path.empty() ? nullptr : link;
    };
  });
  const fs::path file = r.dir.dir / "data" / "server_replays" / (std::string(64, 'e') + ".b5r");
  fs::create_directories(file.parent_path());
  write_fmt2_file(file, std::string(64, 'e'));
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->post_command("spectate_file " + test::S(file));
  r.tick();
  auto q = r.m->take_requests();
  if (!q.start_session) {
    r.tick();
    q = r.m->take_requests();
  }
  CHECK(q.start_session.has_value() && q.start_session->spectator);
  if (!q.start_session) return;
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  UiFrameInput in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Replay);   // the device player's bar, not the room panel
  CHECK_EQ(in.replay.player.room_name, std::string("Sunucu"));
  CHECK_EQ(in.replay.player.total_ms, uint32_t(512000));   // the file header's length
  CHECK_EQ(in.replay.player.rounds, 0);                    // not known before the end
  CHECK(!in.replay.player.paused && in.replay.player.speed == 1);
  // the bar's actions are the player's controls on the link
  r.m->apply(make_action(UiActionKind::ReplayTogglePause));
  CHECK(link->ctl.paused);
  r.m->apply(make_action(UiActionKind::ReplayTogglePause));
  CHECK(!link->ctl.paused);
  r.m->apply(make_action(UiActionKind::ReplaySetSpeed, {}, 4));
  CHECK_EQ(link->ctl.speed, 4);
  r.m->apply(make_action(UiActionKind::ReplaySetSpeed, {}, 2));
  CHECK_EQ(link->ctl.speed, 2);
  r.m->apply(make_action(UiActionKind::ReplayNextRound));
  CHECK_EQ(link->ctl.next_round, uint32_t(1));
  // the same by the automation verbs (the gates)
  r.m->post_command("replay_pause on");
  r.tick();
  CHECK(link->ctl.paused);
  r.m->post_command("replay_pause off");
  r.m->post_command("replay_speed 1");
  r.m->post_command("replay_next");
  r.tick();
  CHECK(!link->ctl.paused && link->ctl.speed == 1 && link->ctl.next_round == 2);
  // the rebuild's progress on the bar
  link->prog.round = 2;
  link->prog.t_ms = 154000;
  link->prog.seeking = true;
  link->prog.can_next_round = true;
  in = r.m->snapshot();
  CHECK(in.replay.player.round == 2 && in.replay.player.t_ms == 154000 && in.replay.player.seeking && in.replay.player.can_next_round);
  CHECK(in.replay.player.speed == 1 && !in.replay.player.paused);
  // no Tab menu on a replay
  r.m->apply(make_action(UiActionKind::MenuOpen));
  CHECK(r.m->state() == AppState::Match);
  // a normal end: paused on the last frame, "Tekrar bitti", the session stays until Çık
  link->prog.seeking = false;
  link->prog.ended = true;
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::SpectateEnd, session::SessionPhase::InGame, -1, "closed"},
                        session::SessionStats{});
  r.tick();
  CHECK(!r.m->take_requests().stop_session);
  in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Replay && in.replay.player.ended && !in.replay.player.can_next_round);
  r.m->apply(make_action(UiActionKind::ReplayExit));
  CHECK(r.m->take_requests().stop_session);
  r.tick();
  CHECK(r.m->state() == AppState::Replays);
}

// [3.7 P-ANLAR] a server replay kept on this device: it is listed among the player's own, plays by its path, gives a clip with the settings
// of the window («Paylaş») and a video («Videoya çevir»), «Tekrara dön» goes back to the moment, Sil takes its files
TEST(anlar_a_kept_server_replay_is_one_of_the_devices_own) {
  auto link = std::make_shared<FakeFileLink>();
  std::string opened;
  RwRig r("rw-anlar-kept", true, Os::MacOs, "", [link, &opened](AppConfig& c) {
    c.watch_identity = std::string(64, '7');
    c.video_export = true;
    c.clip_export = true;
    c.spectator_link = [link, &opened](const session::SpectatorConfig& sc, std::string*) -> std::shared_ptr<session::SpectatorLink> {
      opened = sc.file_path;
      return sc.file_path.empty() ? nullptr : link;
    };
  });
  const fs::path dir = r.dir.dir / "data" / "server_replays" / "kept";
  fs::create_directories(dir);
  const std::string id(64, 'e');
  const fs::path file = dir / (id + ".b5r");
  write_fmt2_file(file, id);
  test::write_file(dir / (id + ".b5t"), "markers");
  test::write_file(dir / (std::string(64, 'f') + ".b5r"), "not a replay");
  const std::string path = test::S(file);
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  UiFrameInput in = r.m->snapshot();
  const auto row = [](const UiFrameInput& i, const std::string& p) -> const UiReplayEntry* {
    for (const UiReplayEntry& e : i.replay.list.entries)
      if (e.path == p) return &e;
    return nullptr;
  };
  const UiReplayEntry* e = row(in, path);
  CHECK(e != nullptr);
  if (!e) return;
  CHECK(e->server && e->pinned && e->room_kind == "server" && e->compat == UiReplayCompat::Ok && e->duration_ms == 512000 && e->players.size() == 3);
  const UiReplayEntry* bad = row(in, test::S(dir / (std::string(64, 'f') + ".b5r")));
  CHECK(bad && bad->compat == UiReplayCompat::Damaged);
  // Kaydet / Kalıcıdan çıkar never touch it
  r.m->apply(make_action(UiActionKind::ReplayUnpin, path));
  CHECK(fs::exists(file));
  r.m->take_requests();
  const auto start = [&r]() {
    auto q = r.m->take_requests();
    if (!q.start_session) {
      r.tick();
      q = r.m->take_requests();
    }
    return q.start_session.has_value() && q.start_session->spectator;
  };
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  r.tick();
  CHECK(start());
  CHECK_EQ(opened, path);
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""}, session::SessionStats{});
  in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Replay && in.replay.player.can_clip);
  CHECK(in.replay.player.video_filter == DisplayFilter::Xbrz && in.replay.player.video_framed);   // the first time: xBRZ, framed
  // «Paylaş» -> Başla: CRT, framed, music 40, effects 70
  link->prog.started = true;
  link->prog.key_valid = true;
  link->prog.key_e = 7;
  link->prog.key_n = 9000;
  link->prog.t_ms = 150000;
  r.m->apply(make_action(UiActionKind::ReplayClip, {}, video_export_value(DisplayFilter::Crt, true, 40, 70)));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.stop_session);
  if (!q.start_video_export) return;
  const VideoExportRequest v = *q.start_video_export;
  CHECK(v.server && v.spect.file_path == path && v.cfg.kind == session::SessionKind::Party && v.cfg.replay_source == nullptr);
  CHECK(v.clip.on && !v.clip.jump && v.clip.at_e == 7 && v.clip.at_n == 9000 && v.clip.from_n < 9000 && v.clip.to_n > 9000);
  CHECK(v.spect.point_chain == nullptr);   // no round points beside it: from set 0
  CHECK(v.framed && v.filter == DisplayFilter::Crt && v.music == 40 && v.effects == 70);
  CHECK(v.text.seat_map && v.text.names[0] == "Ali" && v.text.names[2] == "Cem" && v.text.room == "Sunucu");
  in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && in.replay.list.export_job.state == UiExportState::Running);
  CHECK(in.replay.list.video_filter == DisplayFilter::Crt && in.replay.list.video_framed);   // one choice for both windows
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Done;
  rep.path = v.out_path;
  r.m->on_video_export(rep);
  r.tick();
  // «Tekrara dön»: the view again, run to the moment, paused
  link->ctl = session::ReplayControls{};
  link->prog = session::ReplayProgress{};
  r.m->apply(make_action(UiActionKind::ReplayClipResume));
  r.tick();
  CHECK(start());
  CHECK(link->ctl.paused && link->ctl.jump == 1 && link->ctl.jump_e == 7 && link->ctl.jump_n == 9000);
  r.m->apply(make_action(UiActionKind::ReplayExit));
  r.m->take_requests();
  r.tick();
  // «Videoya çevir»
  r.m->apply(make_action(UiActionKind::ReplayExport, path, video_export_value(DisplayFilter::Standard, false)));
  q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (q.start_video_export) {
    CHECK(q.start_video_export->server && q.start_video_export->spect.file_path == path && !q.start_video_export->clip.on && !q.start_video_export->framed);
    CHECK_EQ(q.start_video_export->total_ms, uint32_t(512000));
  }
  rep.state = VideoExportReport::State::Cancelled;
  r.m->on_video_export(rep);
  r.m->apply(make_action(UiActionKind::ReplayExportClose));
  r.tick();
  // Sil
  r.m->apply(make_action(UiActionKind::ReplayDelete, path));
  r.tick();
  CHECK(!fs::exists(file) && !fs::exists(dir / (id + ".b5t")));
  CHECK(row(r.m->snapshot(), path) == nullptr);
  // a path outside the kept folder is not its to delete
  const fs::path other = r.dir.dir / "data" / (id + ".b5r");
  write_fmt2_file(other, id);
  r.m->apply(make_action(UiActionKind::ReplayDelete, test::S(other)));
  CHECK(fs::exists(other));
}

// [B5-FMT2] a divergence still ends the view with the card (never paused on a wrong picture)
TEST(b5fmt2_a_diverged_server_replay_still_ends_with_the_card) {
  auto link = std::make_shared<FakeFileLink>();
  RwRig r("rw-b5fmt2-diverged", true, Os::MacOs, "", [link](AppConfig& c) {
    c.watch_identity = std::string(64, '7');
    c.spectator_link = [link](const session::SpectatorConfig&, std::string*) -> std::shared_ptr<session::SpectatorLink> { return link; };
  });
  const fs::path file = r.dir.dir / "data" / "server_replays" / (std::string(64, 'f') + ".b5r");
  fs::create_directories(file.parent_path());
  write_fmt2_file(file, std::string(64, 'f'));
  r.m->post_command("spectate_file " + test::S(file));
  r.tick();
  r.tick();
  (void)r.m->take_requests();
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::SpectateEnd, session::SessionPhase::InGame, -1,
                                              "diverged: this seat's record of input 5 is not the host's (set 7)"},
                        session::SessionStats{});
  CHECK(r.m->take_requests().stop_session);
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.problem.has_value());
}
