// [SEY-9] the spectator's UI as the app drives it (docs/v35/SEY-9.md): the room list's spectator fields and the room's
// spectators (names in the lobby, the number in a match) read from the lobby lines, "İzle" (the question card with the
// estimated catch-up time on Apple Silicon, the waiting card elsewhere), the refusals, "Vazgeç", the defaults (spectating is on
// unless BLT2_SPECTATE=0) and the viewer's match overlay state. Offline: a mock lobby client, a mock spectator link.
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "app/json.h"
#include "spect/lobby_spect.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

const std::string kWatch = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";

std::vector<std::string> golden_resp() {
  std::vector<std::string> out;
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return out;
  const std::string file = blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_spect.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string line = file.substr(i, j - i);
    if (line.rfind("RESP ", 0) == 0) out.push_back(line.substr(5));
    i = j + 1;
  }
  return out;
}

class FakePlatform final : public PlatformServices {
 public:
  Os os_ = Os::MacOs;
  double t = 100.0;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class FakeLobby final : public LobbyService {
 public:
  std::optional<std::string> watch_set;
  std::optional<LobbySnapshot> snap;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_spect(const std::optional<std::string>& w, const std::optional<std::string>&) override { watch_set = w; }
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override { return {}; }
};

class FakeLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

class FakeLink final : public session::SpectatorLink {
 public:
  session::SpectatorStatus status() const override { return st; }
  void stop() override { stopped = true; }
  session::SeedStatus seed_status() const override { return seed; }   // [3.7 N-CILA]
  void seed_give_up() override { ++give_ups; }
  session::SeedStatus seed;
  std::atomic<int> give_ups{0};
  session::SpectatorStatus st;
  bool stopped = false;
};

// the internet server: one watchable room (a match 412 s old, 3 of 8 watch) and the spectator verbs
class SpecClient final : public LobbyClient {
 public:
  std::mutex mu;
  std::vector<std::string> reqs;   // "ListRooms" | "Spectate:now" | "Spectate:next" | "Poll" | "Leave"
  std::string spectate_answer = "waiting";   // "waiting" | "full" | "build" | "unwatchable"
  bool in_game = true;
  bool watchable = true;
  int spectators = 3;
  bool priv = false;                // [3.5 SEC-8] the listed room is private: SpectateRoom needs `want_code`
  std::string want_code;
  std::vector<std::string> codes;   // the codes the SpectateRoom requests carried
  int answer_delay_ms = 0;          // [T-CILA2] the SpectateRoom answer comes this late (the request is logged at once)
  bool seed_room = false;           // [3.7 T-CILA6] the running room lists "seed" (its host sends the round-start state)
  bool launch = false;              // [3.7 T-CILA6] the Spectating answer carries a ticket (the view starts)
  std::vector<bool> seeds;          // [3.7 T-CILA6] the SpectateRoom requests' `seed`
  bool down = false;                // [3.7 X-KAPI3] the server does not answer anything
  bool forgot = false;              // ... and has dropped the registration (30 s without a poll): PollSpectate answers SPECT_NOT_FOUND
  bool room_gone = false;           // ... and the room: SpectateRoom answers SPECT_NOT_FOUND
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    if (q.kind == ClientRequest::Kind::SpectateRoom && answer_delay_ms > 0) {
      {
        std::lock_guard<std::mutex> lock(mu);
        reqs.push_back("Spectate:" + q.spect_mode);
        codes.push_back(q.join_code.value_or("-"));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(answer_delay_ms));
      return answer_now(q, false);
    }
    return answer_now(q, true);
  }
  LobbyResult answer_now(const ClientRequest& q, bool log) {
    std::lock_guard<std::mutex> lock(mu);
    LobbyResult r;
    r.ok = true;
    using K = ClientRequest::Kind;
    if (down) {   // [3.7 X-KAPI3]
      if (q.kind == K::PollSpectate) reqs.push_back("Poll:down");
      if (q.kind == K::SpectateRoom) reqs.push_back("Spectate:down");
      r.ok = false;
      r.error.message = "timed out";
      return r;
    }
    if ((q.kind == K::PollSpectate && forgot) || (q.kind == K::SpectateRoom && room_gone)) {
      r.response.kind = ServerResponse::Kind::Error;
      r.response.message = "Izleyici kaydi bulunamadi.";
      r.response.code = "SPECT_NOT_FOUND";
      return r;
    }
    if (q.kind == K::SpectateRoom) forgot = false;   // a new registration
    if (q.kind == K::ListRooms) {
      reqs.push_back("ListRooms");
      r.response.kind = ServerResponse::Kind::RoomList;
      RoomSummary s;
      s.room_id = "ODA-007";
      s.room_name = "Şule'nin odası";
      s.host_name = "Şule";
      s.player_count = 4;
      s.in_game = in_game;
      s.net_proto = 2;
      if (priv) s.private_room = true;
      if (watchable) {
        s.features = std::vector<std::string>{"party", "hostmig", "spectate"};
        if (seed_room && in_game) s.features->push_back("seed");   // [3.7 T-CILA6]
        s.watch = kWatch.substr(0, 16);
        s.spectators = spectators;
        s.spectators_max = 8;
        if (in_game) s.match_age_s = 412;
      }
      r.response.rooms.push_back(s);
      return r;
    }
    if (q.kind == K::SpectateRoom || q.kind == K::PollSpectate) {
      if (log) {
        reqs.push_back(q.kind == K::SpectateRoom ? "Spectate:" + q.spect_mode : std::string("Poll"));
        if (q.kind == K::SpectateRoom) codes.push_back(q.join_code.value_or("-"));
        if (q.kind == K::SpectateRoom) seeds.push_back(q.seed);
      }
      if (q.kind == K::SpectateRoom && priv && q.join_code != std::optional<std::string>(want_code)) {   // [3.5 SEC-8]
        r.response.kind = ServerResponse::Kind::Error;
        r.response.message = "Oda kodu gerekli ya da yanlis.";
        r.response.code = "ROOM_CODE";
        return r;
      }
      if (q.kind == K::SpectateRoom && spectate_answer == "full") {
        r.response.kind = ServerResponse::Kind::Error;
        r.response.message = "Izleyici yeri yok.";
        r.response.code = "SPECT_FULL";
        return r;
      }
      if (q.kind == K::SpectateRoom && spectate_answer == "build") {
        r.response.kind = ServerResponse::Kind::Error;
        r.response.message = "x";
        r.response.code = "SPECT_BUILD";
        return r;
      }
      blt2::spect::lobby::Spectating x;
      x.room_id = "ODA-007";
      x.spect = 2;
      x.spect_token = "6e51c0f9a8b34d2e90af11c37b5d8a42";
      x.view.room_name = "Şule'nin odası";
      x.view.in_game = in_game;
      x.view.spectators = spectators;
      x.view.spectators_max = 8;
      x.view.state = spectate_answer == "unwatchable" ? "unwatchable" : "waiting";
      if (launch) x.launch = blt2::spect::lobby::SpectLaunch{std::string("127.0.0.1:9"), "b2t1." + std::string(32, 'a') + "." + std::string(64, 'b'), 1};   // [3.7 T-CILA6]
      r.response.kind = ServerResponse::Kind::Spectating;
      r.response.raw = blt2::spect::lobby::to_json_line(x);
      return r;
    }
    if (q.kind == K::LeaveSpectate) {
      reqs.push_back("Leave");
      r.response.kind = ServerResponse::Kind::LeftRoom;
      return r;
    }
    r.ok = false;
    r.error.message = "unexpected";
    return r;
  }
  size_t count(const std::string& what) {
    std::lock_guard<std::mutex> lock(mu);
    size_t n = 0;
    for (const auto& x : reqs) n += x == what;
    return n;
  }
};

struct Rig {
  test::Scratch dir;
  FakePlatform plat;
  FakeLobby lobby;
  FakeLan lan;
  SpecClient client;
  std::shared_ptr<FakeLink> link = std::make_shared<FakeLink>();
  int links_made = 0;
  std::unique_ptr<AppMachine> m;
  std::vector<session::SpectatorConfig> seed_cfgs, plain_cfgs;   // [3.7 T-CILA6] the configs the links were made with
  explicit Rig(const std::string& name, std::map<std::string, std::string> env = {}, bool with_link = true, bool with_watch = true,
               Os os = Os::MacOs, bool with_durum = false)
      : dir(name) {
    plat.os_ = os;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of(env);
    if (with_watch) cfg.watch_identity = kWatch;
    if (with_link) {
      cfg.spectator_link = [this](const session::SpectatorConfig& c, std::string*) -> std::shared_ptr<session::SpectatorLink> {
        ++links_made;
        plain_cfgs.push_back(c);
        return link;
      };
    }
    if (with_durum) {   // [3.7 T-CILA6] the state transfer's seed sessions (every real build's host fills it)
      cfg.durum_link = [this](const session::SpectatorConfig& c, std::string*) -> std::shared_ptr<session::SpectatorLink> {
        ++links_made;
        seed_cfgs.push_back(c);
        return link;
      };
      cfg.durum_join = with_link;
    }
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    svc.lobby_client = &client;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  void tick() { m->tick(plat.t += 0.1); }
  // to the internet list with the polled room (the poller runs on a worker thread)
  bool open_list() {
    m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
    m->apply(nav_action(AppState::Internet));
    return wait_for([&] { return !m->snapshot().internet.rooms.empty(); });   // the poller's worker thread, same bounded condition wait
  }
  // a condition wait: returns the moment `f` holds (a worker thread answers the action). The bound is real time, not a tick count
  // [KUCUK-TEMIZLIK 6, VIDEO-CERCEVE REV-2]: 300 ticks of 10 ms were ~3 s, which a worker thread starved under `ctest -j8` can miss;
  // 30 s only matters when the condition really never holds (the check then fails as before)
  bool wait_for(const std::function<bool()>& f) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
      tick();
      if (f()) return true;
      if (std::chrono::steady_clock::now() >= end) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
};

bool arm64_mac() {
#if defined(__APPLE__) && defined(__aarch64__)
  return true;
#else
  return false;
#endif
}

}  // namespace

TEST(sey9_room_lines_carry_the_spectator_fields) {
  const std::vector<std::string> resp = golden_resp();
  int lists = 0, details = 0, named = 0;
  for (const std::string& line : resp) {
    ServerResponse r;
    std::string err;
    if (!parse_response(line, r, &err)) continue;
    if (r.kind == ServerResponse::Kind::RoomList) {
      ++lists;
      CHECK_EQ(to_json_line(r), line);   // the 3.5 fields survive a read and a write byte for byte
      CHECK(!r.rooms.empty());
      if (r.rooms.empty()) continue;
      const RoomSummary& s = r.rooms[0];
      CHECK(s.supports_spectate());
      CHECK(s.watch && s.watch->size() == 16);
      CHECK_EQ(s.spectators.value_or(-1), 2);
      CHECK_EQ(s.spectators_max.value_or(-1), 8);
      CHECK(s.in_game ? s.match_age_s.has_value() : true);   // the age of a running match
    } else if (line.find("spectator_count") != std::string::npos &&
               (r.kind == ServerResponse::Kind::JoinedRoom || r.kind == ServerResponse::Kind::RoomState)) {
      ++details;
      CHECK_EQ(to_json_line(r), line);
      CHECK(r.room.spectator_count.has_value());
      if (!r.room.in_game) {
        ++named;
        CHECK(r.room.spectators.has_value());
        CHECK_EQ(r.room.spectators.value_or(std::vector<std::string>{}).size(), size_t(r.room.spectator_count.value_or(-1)));   // outside a match the names
      } else {
        CHECK(!r.room.spectators.has_value());   // in a match only the number
      }
    }
  }
  CHECK(lists >= 1);
  CHECK(details >= 2);
  CHECK(named >= 1);
}

TEST(sey9_spectator_fields_are_lenient_and_absent_on_a_3_1_room) {
  ServerResponse r;
  std::string err;
  const std::string line =
      "{\"RoomList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"a\",\"host_name\":\"h\",\"player_count\":1,\"max_players\":8,"
      "\"in_game\":false,\"features\":[\"party\"],\"watch\":\"zz\",\"spectators\":-3,\"spectators_max\":\"x\"}]}}";
  CHECK(parse_response(line, r, &err));
  CHECK(r.rooms.size() == 1);
  if (r.rooms.size() != 1) return;
  const RoomSummary& s = r.rooms[0];
  CHECK(!s.supports_spectate());
  CHECK(!s.watch && !s.spectators && !s.spectators_max && !s.match_age_s);   // malformed = absent, never an error
  CHECK_EQ(to_json_line(r), std::string("{\"RoomList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"a\",\"host_name\":\"h\","
                                        "\"player_count\":1,\"max_players\":8,\"in_game\":false,\"features\":[\"party\"]}]}}"));   // the 3.1 line
}

TEST(sey9_spectating_is_on_by_default_and_off_with_the_flag) {
  {
    Rig r("s9-default");
    CHECK(r.m->snapshot().platform.can_spectate);
    CHECK(r.lobby.watch_set && *r.lobby.watch_set == kWatch);   // the players' CreateRoom / JoinRoom carry `watch`
  }
  {
    Rig r("s9-off", {{"BLT2_SPECTATE", "0"}});
    CHECK(!r.m->snapshot().platform.can_spectate);
    CHECK(!r.lobby.watch_set);   // no `watch`: the 3.1 lines, byte for byte
  }
  {
    Rig r("s9-off-word", {{"BLT2_SPECTATE", "off"}});
    CHECK(!r.m->snapshot().platform.can_spectate);
  }
  {
    Rig r("s9-no-host", {}, false);   // a host without a spectator link (the Switch, the phones until SEY-10): no button
    CHECK(!r.m->snapshot().platform.can_spectate);
  }
  {
    Rig r("s9-no-id", {}, true, false);
    CHECK(!r.m->snapshot().platform.can_spectate);
  }
}

TEST(sey9_the_room_row_carries_the_watch_fields) {
  Rig r("s9-row");
  CHECK(r.open_list());
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.internet.rooms.size() == 1);
  if (in.internet.rooms.size() != 1) return;
  const UiRoomRow& row = in.internet.rooms[0];
  CHECK(row.watchable);
  CHECK_EQ(row.spectators, 3);
  CHECK_EQ(row.spectators_max, 8);
  CHECK_EQ(row.match_age_s, 412);
  CHECK(!row.watch_full());
}

TEST(sey9_izle_on_a_running_match_asks_on_apple_silicon_and_waits_elsewhere) {
  Rig r("s9-ask");
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:" + std::to_string(26790)));
  UiFrameInput in = r.m->snapshot();
  if (arm64_mac()) {
    // the question card: the estimate (1,620 frames of walk + 412 s of match at 300 DS frames per second) is about 2 minutes
    CHECK(in.problem && in.problem->notice);
    CHECK(in.problem && !in.problem->main_label.empty() && in.problem->main_emit == 1);
    CHECK(in.problem && in.problem->recheck_emit == 3);
    CHECK(in.problem && in.problem->action.get(Lang::Tr).find("yaklaşık 2 dk") != std::string::npos);
    CHECK(in.problem && in.problem->action.get(Lang::En).find("about 2 min") != std::string::npos);
    CHECK_EQ(r.client.count("Spectate:now") + r.client.count("Spectate:next"), size_t(0));   // nothing is sent before the answer
    r.m->apply(make_action(UiActionKind::SpectateNext));   // "Sonraki oyunu izle"
  }
  CHECK(r.wait_for([&] { return r.client.count("Spectate:next") == 1; }));
  CHECK_EQ(r.client.count("Spectate:now"), size_t(0));
  // registered, no ticket: the waiting card
  CHECK(r.wait_for([&] {
    const UiFrameInput i = r.m->snapshot();
    return i.problem && i.problem->notice && i.problem->title.get(Lang::Tr) == "Sonraki oyun bekleniyor.";
  }));
  in = r.m->snapshot();
  CHECK(in.problem && in.problem->recheck_emit == 4);
  // [KUCUK-TEMIZLIK 6] the waiting card is shown as soon as the watch is on, BEFORE the registration answer is processed: the Leave below
  // is only sent for a seat the answer gave (spect_stop: sp.idx >= 0), so a Cancel that beat the answer sent none (the flake: 2/80 runs
  // under load, the same check at every timeout length). The poller runs only once the seat is known: its first Poll proves the answer is in.
  CHECK(r.wait_for([&] { return r.client.count("Poll") >= 1; }));
  // "Vazgeç": the registration is left, the card goes
  r.m->apply(make_action(UiActionKind::SpectateStop));
  CHECK(r.wait_for([&] { return r.client.count("Leave") == 1; }));
  CHECK(!r.m->snapshot().problem);
}

TEST(sey9_question_card_now_joins_the_running_match) {
  if (!arm64_mac()) return;   // the mid-match join is Apple Silicon's (ruling 140 item 5)
  Rig r("s9-now");
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  r.m->apply(make_action(UiActionKind::SpectateNow));
  CHECK(r.wait_for([&] { return r.client.count("Spectate:now") == 1; }));
  CHECK(!r.m->snapshot().problem || r.m->snapshot().problem->title.get(Lang::Tr) != "Oyun sürüyor.");   // the question is gone
}

TEST(sey9_the_question_card_closed_starts_nothing) {
  if (!arm64_mac()) return;
  Rig r("s9-close");
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  CHECK(r.m->snapshot().problem.has_value());
  r.m->apply(make_action(UiActionKind::ProblemDismiss));
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK(!r.m->snapshot().problem);
  CHECK_EQ(r.client.count("Spectate:now") + r.client.count("Spectate:next"), size_t(0));
}

TEST(sey9_a_room_not_in_a_match_registers_for_the_next_one_without_asking) {
  Rig r("s9-lobby");
  r.client.in_game = false;
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  CHECK(r.wait_for([&] { return r.client.count("Spectate:next") == 1; }));   // no question: nothing runs to catch up with
  CHECK_EQ(r.client.count("Spectate:now"), size_t(0));
}

// [3.7 IZLE-YETIM H-140] ruling 289: a room still in its lobby keeps its "İzle" (watch the next game), as in 3.6
TEST(izle_yetim_lobby_room_keeps_the_watch_button) {
  Rig r("iy-lobby-row");
  r.client.in_game = false;
  CHECK(r.open_list());
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.internet.rooms.size() == 1 && in.internet.rooms[0].watchable);
}

// [3.7 IZLE-YETIM H-140] "İzle" pressed again and again while the first registration is on its way: one registration, the button is grey
TEST(izle_yetim_repeated_presses_register_once_and_the_button_is_grey) {
  Rig r("iy-repeat");
  CHECK(r.open_list());
  const std::string server = "oyun.example.net:" + std::to_string(26790);
  const bool ask = arm64_mac();
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, server));
  if (ask) {   // the question card is up: a second press is ignored, then the answer registers once
    CHECK(r.m->snapshot().internet.join_busy);
    r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, server));
    r.m->apply(make_action(UiActionKind::SpectateNext));
  } else {
    for (int i = 0; i < 4; ++i) r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, server));
  }
  CHECK(r.m->snapshot().internet.join_busy);   // the registration is on its way: grey
  for (int i = 0; i < 4; ++i) r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, server));
  CHECK(r.wait_for([&] { return r.client.count("Spectate:next") + r.client.count("Spectate:now") >= 1; }));
  for (int i = 0; i < 30; ++i) r.tick();
  CHECK(!r.m->snapshot().internet.join_busy);   // registered, watching / waiting for the next game: the rows are live again
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, server));   // the same room again: ignored
  CHECK_EQ(r.client.count("Spectate:next") + r.client.count("Spectate:now"), size_t(1));
}

// [T-CILA2 IZLE-YETIM-LATE] a registration answered after "Vazgeç" is sent a LeaveSpectate at once (it used to live until the 30 s timeout)
TEST(izle_yetim_late_answer_after_vazgec_is_left_at_once) {
  Rig r("iy-late");
  r.client.answer_delay_ms = 400;
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  if (arm64_mac()) r.m->apply(make_action(UiActionKind::SpectateNext));
  CHECK(r.wait_for([&] { return r.client.count("Spectate:next") + r.client.count("Spectate:now") == 1; }));
  r.m->apply(make_action(UiActionKind::SpectateStop));   // "Vazgeç" before the answer
  CHECK_EQ(r.client.count("Leave"), size_t(0));          // no seat known yet: nothing to leave now
  CHECK(r.wait_for([&] { return r.client.count("Leave") == 1; }));   // the late answer arrives: its seat is given back
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK_EQ(r.client.count("Leave"), size_t(1));
  CHECK(!r.m->snapshot().problem);   // nothing of that watch is on screen again
}

TEST(sey9_a_build_without_the_link_has_no_button_and_ignores_the_action) {
  Rig r("s9-nolink", {}, false);
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  for (int i = 0; i < 10; ++i) r.tick();
  CHECK(!r.m->snapshot().problem);
  CHECK_EQ(r.client.count("Spectate:now") + r.client.count("Spectate:next"), size_t(0));
}

TEST(sey9_a_refusal_is_a_card_in_plain_words) {
  Rig r("s9-full");
  r.client.spectate_answer = "full";
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  if (arm64_mac()) r.m->apply(make_action(UiActionKind::SpectateNext));
  CHECK(r.wait_for([&] {
    const UiFrameInput i = r.m->snapshot();
    return i.problem && i.problem->title.get(Lang::Tr) == "İzleyici yeri kalmadı.";
  }));
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && !in.problem->notice);   // a refusal is a red card
  CHECK(in.problem && in.problem->action.get(Lang::En) == "All 8 watch seats of this room are taken.");
}

TEST(sey9_an_unwatchable_match_says_so) {
  Rig r("s9-unwatchable");
  r.client.spectate_answer = "unwatchable";
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  if (arm64_mac()) r.m->apply(make_action(UiActionKind::SpectateNext));
  CHECK(r.wait_for([&] {
    const UiFrameInput i = r.m->snapshot();
    return i.problem && i.problem->title.get(Lang::Tr) == "Bu oyun izlenemiyor.";
  }));
}

TEST(sey9_leaving_the_list_ends_the_registration_but_the_automation_verb_keeps_it) {
  {
    Rig r("s9-leave-list");
    r.client.in_game = false;
    CHECK(r.open_list());
    r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
    CHECK(r.wait_for([&] { return r.client.count("Spectate:next") == 1; }));
    CHECK(r.wait_for([&] { return r.m->snapshot().problem.has_value(); }));
    r.m->apply(nav_action(AppState::Home));   // the player goes to the main menu: the watch ends with it
    CHECK(r.wait_for([&] { return r.client.count("Leave") == 1; }));
  }
  {
    Rig r("s9-verb");
    r.client.in_game = false;
    CHECK(r.open_list());
    r.m->post_command("spectate ODA-007 next");   // the gates' verb: not tied to the screen
    CHECK(r.wait_for([&] { return r.client.count("Spectate:next") == 1; }));
    r.m->apply(nav_action(AppState::Home));
    for (int i = 0; i < 30; ++i) r.tick();
    CHECK_EQ(r.client.count("Leave"), size_t(0));
  }
}

// [3.5 SEC-8] a private room is watched with its code too: "İzle" opens the code card (nothing is sent), a wrong code brings the card back
// with its line, the right one registers and the card is gone.
TEST(sec8_a_private_room_is_watched_with_its_code) {
  Rig r("s8-watch");
  r.client.priv = true;
  r.client.want_code = "ABC234";
  CHECK(r.open_list());
  const std::string server = "oyun.example.net:" + std::to_string(26790);
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, server));
  UiFrameInput in = r.m->snapshot();
  CHECK(in.join_code.open && in.join_code.room_id == "ODA-007" && in.join_code.error == 0);
  CHECK_EQ(r.client.count("Spectate:now") + r.client.count("Spectate:next"), size_t(0));
  r.m->apply(make_action(UiActionKind::JoinCodeSubmit, "zzz-zzz"));
  if (arm64_mac()) {   // a running match asks first (the question card); nothing was sent yet
    CHECK(r.m->snapshot().problem && r.m->snapshot().problem->main_emit == 1);
    CHECK(r.client.codes.empty());
    r.m->apply(make_action(UiActionKind::SpectateNext));
  }
  CHECK(r.wait_for([&] { return r.client.codes.size() == 1; }));
  CHECK_EQ(r.client.codes[0], std::string("ZZZZZZ"));
  CHECK(r.wait_for([&] {
    const UiFrameInput i = r.m->snapshot();
    return i.join_code.open && i.join_code.error == 1;
  }));
  r.m->apply(make_action(UiActionKind::JoinCodeSubmit, "abc 234"));
  if (arm64_mac()) {
    CHECK(r.m->snapshot().problem && r.m->snapshot().problem->main_emit == 1);
    r.m->apply(make_action(UiActionKind::SpectateNext));
  }
  CHECK(r.wait_for([&] { return r.client.codes.size() >= 2 && r.client.codes.back() == "ABC234"; }));
  CHECK(r.wait_for([&] {
    const UiFrameInput i = r.m->snapshot();
    return !i.join_code.open && i.problem && i.problem->notice;
  }));
}

// ── [3.7 T-CILA6 IZLE-SONRAKI-TUR, ruling 356] İzle on a running match whose host sends the round-start state: from the next round on
// every platform (BLT2_TEST_NO_CATCHUP=1 makes this Mac act as Windows / Intel Mac / Switch / Android), no question card ──
TEST(t_cila6_izle_on_a_seed_room_watches_from_the_next_round_everywhere) {
  for (const bool knob : {true, false}) {   // the build without the catch-up, then this build as it is (Apple Silicon: no question either)
    std::map<std::string, std::string> env;
    if (knob) env["BLT2_TEST_NO_CATCHUP"] = "1";
    Rig r(knob ? "tc6-izle-knob" : "tc6-izle", env, true, true, Os::MacOs, true);
    r.client.seed_room = true;
    r.client.launch = true;
    CHECK(r.open_list());
    r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
    const UiFrameInput in = r.m->snapshot();
    CHECK(!in.problem || in.problem->title.get(Lang::Tr) != "Oyun sürüyor.");   // no question card
    CHECK(r.wait_for([&] { return r.client.count("Spectate:now") == 1; }));
    CHECK_EQ(r.client.count("Spectate:next"), size_t(0));
    {
      std::lock_guard<std::mutex> lock(r.client.mu);
      CHECK(r.client.seeds.size() == 1 && r.client.seeds[0]);   // it asks for the state
    }
    CHECK(r.wait_for([&] { return !r.seed_cfgs.empty(); }));   // the view starts on the seed agent (the round-start state)
    if (r.seed_cfgs.empty()) continue;
    const session::SpectatorConfig& c = r.seed_cfgs.front();
    CHECK(c.seed == 2 && !c.seed_own && !c.next_session);
    CHECK_EQ(c.watch_round_only, knob || !arm64_mac());   // no replay from set 0 where the catch-up is not offered (Windows, an Intel Mac: never)
    CHECK(r.plain_cfgs.empty());
  }
}

// the same room without the transfer: as before (Apple Silicon asks, the others wait for the next match)
TEST(t_cila6_izle_without_the_transfer_waits_for_the_next_match) {
  // the room lists no "seed"
  {
    Rig r("tc6-noseed", {{"BLT2_TEST_NO_CATCHUP", "1"}}, true, true, Os::MacOs, true);
    CHECK(r.open_list());
    r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
    CHECK(r.wait_for([&] { return r.client.count("Spectate:next") == 1; }));
    CHECK_EQ(r.client.count("Spectate:now"), size_t(0));
    CHECK(r.wait_for([&] {
      const UiFrameInput i = r.m->snapshot();
      return i.problem && i.problem->notice && i.problem->title.get(Lang::Tr) == "Sonraki oyun bekleniyor.";
    }));
  }
  // the room has it, this app's transfer is switched off (BLT2_DURUM=0, the kill switch)
  {
    Rig r("tc6-durum0", {{"BLT2_TEST_NO_CATCHUP", "1"}, {"BLT2_DURUM", "0"}}, true, true, Os::MacOs, true);
    r.client.seed_room = true;
    CHECK(r.open_list());
    r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
    CHECK(r.wait_for([&] { return r.client.count("Spectate:next") == 1; }));
    CHECK_EQ(r.client.count("Spectate:now"), size_t(0));
  }
  // a build without the seed sessions at all (the desktop stub; no durum_link): never "now" off Apple Silicon
  {
    Rig r("tc6-nolink", {{"BLT2_TEST_NO_CATCHUP", "1"}});
    r.client.seed_room = true;
    CHECK(r.open_list());
    r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
    CHECK(r.wait_for([&] { return r.client.count("Spectate:next") == 1; }));
    CHECK_EQ(r.client.count("Spectate:now"), size_t(0));
  }
}

// the automation verb `spectate ROOM now` on a build without the catch-up: "now" stays only for a room with the transfer
TEST(t_cila6_spectate_now_verb_follows_the_rooms_transfer) {
  for (const bool seed : {true, false}) {
    Rig r(seed ? "tc6-verb-seed" : "tc6-verb", {{"BLT2_TEST_NO_CATCHUP", "1"}}, true, true, Os::MacOs, true);
    r.client.seed_room = seed;
    CHECK(r.open_list());
    r.m->post_command("spectate ODA-007 now");
    CHECK(r.wait_for([&] { return r.client.count(seed ? "Spectate:now" : "Spectate:next") == 1; }));
    CHECK_EQ(r.client.count(seed ? "Spectate:next" : "Spectate:now"), size_t(0));
  }
}

// [3.7 N-CILA] N-HOSTDONUS KI-2 on a server older than 3.7: this station was promised the round-start state, then the host's uploader went
// (the room's list loses "seed" while the match runs) and nobody says so. The app finds out from the list and ends the wait.
TEST(n_cila_a_wait_for_a_state_nobody_sends_ends) {
  Rig r("ncila-nosender", {}, true, true, Os::MacOs, true);
  r.client.seed_room = true;
  r.client.launch = true;
  r.link->seed.role = 2;
  r.link->seed.phase = "granted";
  r.link->seed.welcomed_seed = true;
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  CHECK(r.wait_for([&] { return !r.seed_cfgs.empty(); }));
  // the room still sends: 60 s (of the app's clock) of lists change nothing
  const double t0 = r.plat.t;
  CHECK(r.wait_for([&] { return r.plat.t > t0 + 60; }));
  CHECK_EQ(r.link->give_ups.load(), 0);
  {
    std::lock_guard<std::mutex> lock(r.client.mu);
    r.client.seed_room = false;
  }
  const double t1 = r.plat.t;
  CHECK(r.wait_for([&] { return r.link->give_ups.load() > 0; }));
  CHECK(r.plat.t >= t1 + 14.0 && r.plat.t <= t1 + 27.0);
  CHECK(!r.link->stopped);   // the view goes on (from set 0, or with the next match)
}

// ── [3.7 X-KAPI3 XG2-4] the server of a watcher stops answering ("link: no answer from the server" ends the view, ~30 s) and comes back ──
namespace {
bool spect_is(Rig& r, const char* key) {   // a yes / no field of the state JSON's "spectate"
  json::Value v;
  std::string err;
  if (!json::parse(r.m->state_json(), v, &err)) return false;
  const json::Value* sp = v.find("spectate");
  const json::Value* f = sp ? sp->find(key) : nullptr;
  return f && f->is_bool() && f->as_bool();
}
std::string card(Rig& r) {
  const UiFrameInput i = r.m->snapshot();
  return i.problem ? i.problem->title.get(Lang::Tr) + "|" + i.problem->action.get(Lang::Tr) : std::string("-");
}
const char* const kLostCard = "Bağlantı koptu|Sunucuya ulaşılamıyor.";
void set(Rig& r, bool down, bool forgot = false, bool room_gone = false) {
  std::lock_guard<std::mutex> lock(r.client.mu);
  r.client.down = down;
  r.client.forgot = forgot;
  r.client.room_gone = room_gone;
}
bool watching(Rig& r) {   // İzle on the running room, up to the view's session
  r.client.seed_room = true;
  r.client.launch = true;
  r.link->st.link = "bound";
  r.link->st.ready = true;
  r.link->st.ds_epoch = 7;
  r.link->st.players = 2;
  if (!r.open_list()) return false;
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  return r.wait_for([&] { return r.links_made == 1 && spect_is(r, "session"); });
}
void view_ends(Rig& r, const char* why) {
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::SpectateEnd;
  ev.text = why;
  r.m->on_session_event(ev, {});
}
}  // namespace

TEST(xkapi3_a_watcher_whose_server_is_gone_is_told_and_watches_again_when_it_answers) {
  for (const bool forgot : {true, false}) {   // the registration timed out meanwhile (30 s), or the server still has it
    Rig r(forgot ? "xk3-lost" : "xk3-lost-kept", {{"BLT2_TEST_NO_CATCHUP", "1"}}, true, true, Os::MacOs, true);
    CHECK(watching(r));
    set(r, true);
    r.link->st.link = "hello";
    view_ends(r, "link: no answer from the server");
    CHECK(r.link->stopped);
    CHECK(r.wait_for([&] { return card(r) == kLostCard; }));
    CHECK_EQ(r.m->snapshot().problem->action.get(Lang::En), std::string("The server cannot be reached."));
    const double t0 = r.plat.t;
    CHECK(r.wait_for([&] { return r.plat.t > t0 + 60; }));   // it stays, never "Oyuna bağlanılıyor…"
    CHECK_EQ(card(r), std::string(kLostCard));
    CHECK_EQ(r.links_made, 1);
    CHECK(r.client.count("Poll:down") > 5 && r.client.count("Spectate:down") == 0);
    // the server answers: one new registration that asks for the state, a new link, the view starts again
    r.link->st.link = "bound";
    set(r, false, forgot);
    CHECK(r.wait_for([&] { return r.links_made == 2; }));
    CHECK_EQ(r.client.count("Spectate:now"), size_t(2));
    CHECK_EQ(r.client.count("Leave"), size_t(forgot ? 0 : 1));   // the one the server still had is given back
    CHECK(r.seed_cfgs.size() == 2 && r.seed_cfgs.back().seed == 2 && r.seed_cfgs.back().watch_round_only);
    CHECK(r.wait_for([&] { return spect_is(r, "session"); }));
    CHECK(card(r) != kLostCard);
  }
}

TEST(xkapi3_the_resume_that_gets_no_answer_tries_again_and_a_gone_room_says_so) {
  Rig r("xk3-gone", {}, true, true, Os::MacOs, true);
  CHECK(watching(r));
  set(r, true);
  view_ends(r, "link: no answer from the server");
  CHECK(r.wait_for([&] { return card(r) == kLostCard; }));
  // the server answers one poll and is gone again before the new registration
  {
    std::lock_guard<std::mutex> lock(r.client.mu);
    r.client.answer_delay_ms = 300;   // (SpectateRoom waits that long, then reads `down`)
  }
  set(r, false, true);
  CHECK(r.wait_for([&] { return r.client.count("Spectate:now") == 2; }));
  set(r, true);
  const size_t polls = r.client.count("Poll:down");
  CHECK(r.wait_for([&] { return r.client.count("Poll:down") > polls + 2; }));   // the polls go on
  CHECK_EQ(card(r), std::string(kLostCard));
  set(r, false, true, true);   // back, but the room is gone
  CHECK(r.wait_for([&] { return card(r).rfind("Oda kapandı.|", 0) == 0; }));
  CHECK(!spect_is(r, "on"));
}

TEST(xkapi3_a_waiting_watcher_whose_server_is_gone_is_told_and_keeps_its_watch) {
  Rig r("xk3-wait", {{"BLT2_TEST_NO_CATCHUP", "1"}}, true, true, Os::MacOs, true);
  r.client.in_game = false;
  CHECK(r.open_list());
  r.m->apply(make_action(UiActionKind::SpectateRoom, "ODA-007", 0, -1, "oyun.example.net:26790"));
  CHECK(r.wait_for([&] { return card(r).rfind("Sonraki oyun bekleniyor.", 0) == 0; }));
  CHECK(r.wait_for([&] { return r.client.count("Poll") >= 2; }));
  set(r, true);
  CHECK(r.wait_for([&] { return card(r) == kLostCard; }));
  set(r, false, true);   // the outage was longer than the registration lives: before, "Oda kapandı." although the room is there
  CHECK(r.wait_for([&] { return card(r).rfind("Sonraki oyun bekleniyor.", 0) == 0; }));
  CHECK(r.client.count("Spectate:next") == 2 && r.client.count("Spectate:now") == 0);   // still the next game
  // a poll that merely failed for a moment changes nothing
  set(r, true);
  const double t0 = r.plat.t;
  CHECK(r.wait_for([&] { return r.plat.t > t0 + 5; }));
  CHECK(card(r).rfind("Sonraki oyun bekleniyor.", 0) == 0);
  set(r, false);
  CHECK(r.wait_for([&] { return r.plat.t > t0 + 20; }));
  CHECK(r.client.count("Spectate:next") == 2 && r.client.count("Spectate:now") == 0);   // still the next game
  // «İzlemeyi bırak» while it is lost ends the watch
  set(r, true);
  CHECK(r.wait_for([&] { return card(r) == kLostCard; }));
  r.m->apply(make_action(UiActionKind::SpectateStop));
  CHECK(r.wait_for([&] { return card(r) == "-"; }));
}
