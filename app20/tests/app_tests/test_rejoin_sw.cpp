// [3.5 REJOIN-SW] the return card only where the return can run (docs/v35/REJOIN-SW.md, finding CO-3): a build whose host gave the
// app no spectator link (and a watch identity) keeps no return key and offers no "Oyuna geri dön"; a build with the link offers it,
// the return's fast replay counts as a catch-up for the host's clock rules, and a link that cannot be made ends the return with a
// card instead of an endless "Oyuna dönülüyor". Offline: a mock lobby client answers RejoinRoom, a mock spectator link.
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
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
const std::string kKey = "00112233445566778899aabbccddeeff";
const std::string kNextKey = "ffeeddccbbaa99887766554433221100";

class FakePlatform final : public PlatformServices {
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

class FakeLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> pending;   // [3.7 Q-ARKAPLAN] Rig::room
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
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
  session::SeedStatus seed_status() const override { return seed; }   // [3.7 Q-ARKAPLAN DA-2]
  session::SpectatorStatus st;
  session::SeedStatus seed;
  bool stopped = false;
};

// the room's server: RejoinRoom (the key is spent, the answer carries the next one and the ticket), PollSpectate, LeaveSpectate
class ReturnClient final : public LobbyClient {
 public:
  std::mutex mu;
  std::vector<std::string> reqs;
  std::string seen_key, seen_watch;
  std::optional<uint32_t> turbo;   // [3.7 M-PARTI2] the room's turbo the answers tell (absent: off / a 3.6 server)
  int rejoin_delay_ms = 0;         // [T-CILA3] the RejoinRoom answer comes this late (the request is logged at once)
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    using K = ClientRequest::Kind;
    if (q.kind == K::RejoinRoom) {
      {
        std::lock_guard<std::mutex> lock(mu);
        reqs.push_back("Rejoin");
        seen_key = q.rejoin_key;
        seen_watch = q.watch.value_or("");
      }
      if (rejoin_delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(rejoin_delay_ms));
    }
    std::lock_guard<std::mutex> lock(mu);
    LobbyResult r;
    r.ok = true;
    if (q.kind == K::RejoinRoom) {
      // logged above (before the delay)
    } else if (q.kind == K::PollSpectate) {
      reqs.push_back("Poll");
    } else if (q.kind == K::SpectateRoom) {   // [3.7 M-PARTI2] a newcomer for a seat ("Yerine geç": mode "take")
      reqs.push_back("Spectate:" + q.spect_mode);
    } else if (q.kind == K::LeaveSpectate) {
      reqs.push_back("Leave");
      r.response.kind = ServerResponse::Kind::LeftRoom;
      return r;
    } else {
      r.ok = false;
      r.error.message = "unexpected";
      return r;
    }
    blt2::spect::lobby::Spectating x;
    x.room_id = "ODA-7";
    x.spect = 1;
    x.spect_token = "6e51c0f9a8b34d2e90af11c37b5d8a42";
    x.view.room_name = "Oda";
    x.view.in_game = true;
    x.view.spectators = 1;
    x.view.spectators_max = 8;
    x.view.state = "ticket";
    x.view.turbo = turbo;
    blt2::spect::lobby::SpectLaunch l;
    l.ticket = "b2t1." + std::string(32, 'a') + "." + std::string(64, 'b');
    l.relay_room = 3;
    x.launch = l;
    std::string line = blt2::spect::lobby::to_json_line(x);
    const std::string at = "\"room_id\":\"ODA-7\",";
    const size_t p = line.find(at);
    if (p != std::string::npos && q.kind == K::RejoinRoom)
      line.insert(p + at.size(), "\"rejoin\":{\"aid\":1,\"key\":\"" + kNextKey + "\"},");
    r.response.kind = ServerResponse::Kind::Spectating;
    r.response.raw = line;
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
  ReturnClient client;
  std::shared_ptr<FakeLink> link = std::make_shared<FakeLink>();
  bool link_works = true;   // the host's spectator_link answers with the link (else: "this build cannot watch" = null)
  int links_made = 0;
  std::unique_ptr<AppMachine> m;
  explicit Rig(const std::string& name, bool with_link, bool link_works_ = true, bool with_seed = false) : dir(name), link_works(link_works_) {
    std::error_code ec;
    std::filesystem::create_directories(dir.dir / "data", ec);
    {   // a kept return key, as rejoin_store writes it
      std::ofstream f(dir.dir / "data" / "blt2-rejoin.txt", std::ios::trunc | std::ios::binary);
      f << "blt2-rejoin/1\nserver=127.0.0.1:26790\nroom=ODA-7\nslot=1\nkey=" << kKey << "\nwritten=" << static_cast<long long>(std::time(nullptr))
        << "\n";
    }
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.watch_identity = kWatch;
    if (with_link) {
      cfg.spectator_link = [this](const session::SpectatorConfig&, std::string* e) -> std::shared_ptr<session::SpectatorLink> {
        ++links_made;
        if (!link_works) {
          if (e) *e = "this build cannot watch";
          return nullptr;
        }
        return link;
      };
    }
    if (with_seed) {   // [3.7 Q-ARKAPLAN DA-2] the return with the round-start state (every real build)
      cfg.durum_link = [this](const session::SpectatorConfig&, std::string*) -> std::shared_ptr<session::SpectatorLink> {
        ++links_made;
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
  void room(const std::string& mine) {   // [3.7 Q-ARKAPLAN] this device sits in ODA-7, whose game runs; its own relay state
    LobbySnapshot s;
    s.server_addr = "127.0.0.1:26790";
    s.room_id = "ODA-7";
    s.slot = 1;
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    s.room.max_players = 8;
    s.room.in_game = true;
    for (int i = 0; i < 2; ++i) {
      LobbyPlayer p;
      p.slot = i;
      p.name = i == 0 ? "Ali" : "Veli";
      p.is_host = i == 0;
      p.net_state = i == 0 ? std::string("connected") : mine;
      s.room.players.push_back(p);
    }
    s.in_session = true;
    lobby.snap = s;
    LobbyEvent e;
    e.kind = LobbyEvent::Kind::RoomChanged;
    e.server_addr = s.server_addr;
    lobby.pending.push_back(e);
  }
  std::filesystem::path keyfile() const { return dir.dir / "data" / "blt2-rejoin.txt"; }
  void tick() { m->tick(plat.t += 0.1); }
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

}  // namespace

// the CO-3 case: no spectator link in this build (the Switch before SEY-10, the PS4): the kept key is dropped at start, no card
TEST(rejoin_sw_a_build_without_the_link_offers_no_return_and_forgets_the_key) {
  Rig r("rjsw-nolink", false);
  CHECK(!std::filesystem::exists(r.keyfile()));   // the file is deleted: nothing will ever offer it
  CHECK(r.m->state_json().find("\"rejoin\"") == std::string::npos);
  r.tick();
  const UiFrameInput in = r.m->snapshot();
  CHECK(!in.problem || in.problem->recheck_emit != 1);   // no "Oyuna geri dön"
  CHECK(!in.rejoin.offer);   // [3.5 DONUS-DUGME] and no red button either
  CHECK(r.client.count("Rejoin") == 0);
}

// the same file with the link: the card offers the return (REJOIN-1, unchanged)
TEST(rejoin_sw_a_build_with_the_link_offers_the_return) {
  Rig r("rjsw-link", true);
  CHECK(std::filesystem::exists(r.keyfile()));
  const UiFrameInput in = r.m->snapshot();
  // [3.5 DONUS-DUGME] ruling 269: no card; ONE red button "Oyuna dön" (UiRejoin::offer) on the board
  CHECK(!in.problem);
  CHECK(in.rejoin.offer);
  CHECK(r.m->state_json().find("\"button\":true") != std::string::npos);
}

// the return runs: RejoinRoom with the kept key and the watch identity, the progress card with "Vazgeç", the replay counts as a
// catch-up (the host's clock and watchdog rules) without being a watcher's view, the answer's next key replaces the spent one
TEST(rejoin_sw_the_return_counts_as_a_catch_up_and_keeps_the_next_key) {
  Rig r("rjsw-run", true);
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links_made == 1; }));
  CHECK_EQ(r.client.seen_key, kKey);
  CHECK_EQ(r.client.seen_watch, kWatch);
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->recheck_emit == 2);   // "Vazgeç"
  CHECK(in.match.spect.catching_up);
  CHECK(!in.match.spect.active);
  std::ifstream f(r.keyfile());
  std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  CHECK(all.find("key=" + kNextKey) != std::string::npos);
}

// [3.7 Q-ARKAPLAN DA-2] the return with the round-start state: the state is in long before the round ends (it is loaded only there). The
// card said "Oyun durumu alınıyor: %100" for minutes; it says that the player is in from the next round
TEST(arkaplan_the_return_card_says_ready_once_the_state_is_in) {
  Rig r("rjsw-ready", true, true, true);
  r.link->seed.role = 2;
  r.link->seed.phase = "receiving";
  r.link->seed.bytes_total = 1000;
  r.link->seed.bytes_done = 400;
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links_made == 1; }));
  r.link->st.ds_epoch = 3;   // the room's stream is open: the return's session starts (the strip over the game needs one)
  r.link->st.ready = true;
  r.link->st.players = 3;
  CHECK(r.wait_for([&] { return r.m->state() == AppState::Booting; }));
  const auto line = [&](const std::string& tr) {
    return r.wait_for([&] {
      const UiFrameInput i = r.m->snapshot();
      return i.problem && i.problem->recheck_emit == 2 && i.problem->action.tr == tr;
    });
  };
  CHECK(line("Oyun durumu alınıyor: %40"));
  CHECK_EQ(r.m->snapshot().durum.xfer, 2);
  r.link->seed.bytes_done = 1000;
  CHECK(line("Hazır: sonraki turda oyundasın."));
  CHECK_EQ(r.m->snapshot().durum.xfer, 4);   // the strip over the game says the same
  r.link->seed.phase = "granted";   // the grant repeated for the next round's state, everything of this one held
  CHECK(line("Hazır: sonraki turda oyundasın."));
  r.link->seed.misses = 1;
  CHECK(line("Yetişemedin: sonraki turda yeniden deneniyor."));
}

// [3.7 Q-ARKAPLAN] a returned game left again (Tab menu; a phone hidden for 4 s). The room went on saying "Açılıyor…" without «Oyuna dön»
// until the match ended: rejoin_start clears "this device left the game" and only the first leaving set it
TEST(arkaplan_a_returned_game_left_again_offers_the_return_again) {
  for (const bool live : {true, false}) {
    Rig r(live ? "rjsw-again-live" : "rjsw-again", true);
    r.room("gone");
    r.tick();
    r.m->apply(make_action(UiActionKind::RejoinMatch));
    CHECK(r.wait_for([&] { return r.links_made == 1; }));
    if (live) {   // the seat is this device's again
      r.link->st.rejoin_live_aid = 1;
      r.room("connected");
      CHECK(r.wait_for([&] { return r.m->state_json().find("\"live\":true") != std::string::npos; }));
    }
    r.m->apply(make_action(UiActionKind::RejoinGiveUp));   // what the leave of a returned game runs (end_session)
    r.tick();
    CHECK(r.m->snapshot().room.out_of_game);               // "Oyun sürüyor", not "Açılıyor…"
    if (live) {
      CHECK(!r.m->snapshot().room.can_return);             // the server still has it in its seat
      r.room("gone");
    }
    CHECK(r.wait_for([&] { return r.m->snapshot().room.can_return; }));
    r.m->apply(make_action(UiActionKind::RejoinMatch));    // and it works
    CHECK(r.wait_for([&] { return r.links_made == 2; }));
    CHECK_EQ(r.client.seen_key, kNextKey);
    CHECK(!r.m->snapshot().room.out_of_game);
  }
}

// ... and the return from the home page (the app was closed in the match): no room to ask, the button is there at once
TEST(arkaplan_a_return_from_the_home_page_left_again_keeps_its_button) {
  Rig r("rjsw-again-home", true);
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links_made == 1; }));
  CHECK(!r.m->snapshot().rejoin.offer);
  r.m->apply(make_action(UiActionKind::RejoinGiveUp));
  r.tick();
  CHECK(r.m->snapshot().rejoin.offer);
}

// a link that cannot be made (the app could not start the spectator lane): the return ends with the card, no endless progress card
TEST(rejoin_sw_a_return_whose_link_cannot_start_ends_with_a_card) {
  Rig r("rjsw-linkfail", true, false);
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links_made == 1; }));
  CHECK(r.wait_for([&] {
    const UiFrameInput i = r.m->snapshot();
    return i.problem && i.problem->recheck_emit != 2;
  }));
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->title.tr == "Oyuna dönülemedi.");
  CHECK(!in.match.spect.catching_up);
  CHECK(r.m->state_json().find("\"going\":true") == std::string::npos);
  CHECK(r.wait_for([&] { return r.client.count("Leave") == 1; }));   // the lobby registration is given back
}

// [T-CILA3 IZLE-YETIM-LATE-REJOIN] a RejoinRoom answered after "Vazgeç" is sent a LeaveSpectate at once (before, its registration lived
// until the lobby's 30 s timeout); the view does not start and the give-up's state stays
TEST(rejoin_sw_a_late_answer_after_vazgec_is_left_at_once) {
  Rig r("rjsw-late", true);
  r.client.rejoin_delay_ms = 400;
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.client.count("Rejoin") == 1; }));
  r.m->apply(make_action(UiActionKind::RejoinGiveUp));   // "Vazgeç" before the answer
  CHECK_EQ(r.client.count("Leave"), size_t(0));          // no seat known yet: nothing to leave now
  CHECK(r.wait_for([&] { return r.client.count("Leave") == 1; }));   // the late answer arrives: its seat is given back
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK_EQ(r.client.count("Leave"), size_t(1));
  CHECK_EQ(r.links_made, 0);                                // the view never started
  CHECK(r.m->state_json().find("\"going\":true") == std::string::npos);
}

// [3.7 T-CILA7 REJOIN-KEY] the late answer carries the next key (the server spent the one sent): the app keeps it, so the next
// «Oyuna dön» sends a key the server takes (before: the spent key again, REJOIN_DENIED). The offer state stays as it was.
TEST(rejoin_sw_a_late_answer_after_vazgec_keeps_the_next_key) {
  Rig r("rjsw-late-key", true);
  r.client.rejoin_delay_ms = 400;
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.client.count("Rejoin") == 1; }));
  CHECK_EQ(r.client.seen_key, kKey);
  r.m->apply(make_action(UiActionKind::RejoinGiveUp));
  CHECK(r.wait_for([&] { return r.client.count("Leave") == 1; }));
  for (int i = 0; i < 5; ++i) r.tick();
  std::ifstream f(r.keyfile());
  const std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  CHECK(all.find("key=" + kNextKey) != std::string::npos);   // the file holds the key the server handed out
  bool late_key = false;
  for (const auto& e : r.m->take_events()) late_key = late_key || e.event == "rejoin_late_key";
  CHECK(late_key);
  CHECK(r.m->state_json().find("\"have\":true") != std::string::npos);
  // the second try sends the new key
  r.client.rejoin_delay_ms = 0;
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.client.count("Rejoin") == 2; }));
  CHECK_EQ(r.client.seen_key, kNextKey);
}

// the same answer in time (no give-up): nothing is left, the view starts (the path is unchanged for a live return)
TEST(rejoin_sw_an_answer_in_time_is_not_left) {
  Rig r("rjsw-intime", true);
  r.client.rejoin_delay_ms = 100;
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links_made == 1; }));
  for (int i = 0; i < 10; ++i) r.tick();
  CHECK_EQ(r.client.count("Leave"), size_t(0));
}

// [3.7 M-DONUS RJ-MENU-PAUSE, H-103] the returning player's Tab menu blocks its keys but never pauses its core: before 3.7 the menu
// paused a returner's own catch-up (a watcher's stream already went on, [SEY-9]); the hosts read `menu_runs` for their `paused`
TEST(rejoin_sw_the_tab_menu_does_not_pause_the_return) {
  Rig r("rjsw-menu", true);
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links_made == 1; }));
  r.link->st.ds_epoch = 3;
  r.link->st.ready = true;
  r.link->st.players = 3;
  CHECK(r.wait_for([&] { return r.m->state() == AppState::Booting; }));
  (void)r.m->take_requests();
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::PhaseChanged;
  ev.phase = session::SessionPhase::InGame;
  r.m->on_session_event(ev, {});
  CHECK(r.m->state() == AppState::Match);
  r.m->apply(make_action(UiActionKind::MenuOpen));
  CHECK(r.m->state() == AppState::MatchMenu);
  const AppRequests menu = r.m->take_requests();
  CHECK(menu.input_blocked == std::optional<bool>(true));   // its keys and touch are released while the menu is open
  CHECK(menu.paused != std::optional<bool>(true));          // the core runs on
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.match.menu_runs);
  CHECK(in.match.kind == MatchKind::Party);   // a Party session: the hosts' `paused` (MatchMenu && kind != Room) needs menu_runs
  CHECK(r.m->state_json().find("\"menu_pauses\":false") != std::string::npos);   // the gates' readout
  r.m->apply(make_action(UiActionKind::MenuClose));
  CHECK(r.m->state() == AppState::Match);
}

// [3.7 M-PARTI2, H-384] the turbo bomb of a returning player's and a newcomer's seat follows the room (the comment of
// AppMachine::bomb_turbo_in_force): before 3.7 their Party-kind session read as a local Party and the turbo was always off.
namespace {
// the return (or the take) up to its running Party session on the room's stream
void start_view(Rig& r, bool take) {
  if (take) r.m->post_command("take ODA-7 127.0.0.1:26790");
  else r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links_made == 1; }));
  r.link->st.ds_epoch = 3;
  r.link->st.ready = true;
  r.link->st.players = 3;
  CHECK(r.wait_for([&] { return r.m->state() == AppState::Booting; }));
  (void)r.m->take_requests();
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::PhaseChanged;
  ev.phase = session::SessionPhase::InGame;
  r.m->on_session_event(ev, {});
  CHECK(r.m->state() == AppState::Match);
  if (!take) CHECK(r.m->snapshot().match.kind == MatchKind::Party);   // (a newcomer's screen reads as a room view: its session is Party-kind too)
}
}  // namespace

TEST(parti2_a_returning_players_seat_follows_the_rooms_turbo) {
  for (const bool setting : {true, false}) {
    Rig r(setting ? "p2-turbo-rj" : "p2-turbo-rj-off", true);
    r.client.turbo = 3u;   // a 3.7 server: the room has the turbo on, 3 frames
    r.m->apply(make_action(UiActionKind::SetBombTurbo, {}, setting ? 1 : 0));
    start_view(r, false);
    CHECK_EQ(r.m->bomb_turbo_in_force(), setting ? 3 : 0);   // the room's value, only with the player's own setting on
    CHECK(r.m->state_json().find(setting ? "\"turbo_in_force\":3" : "\"turbo_in_force\":0") != std::string::npos);
  }
}

TEST(parti2_a_newcomers_seat_follows_the_rooms_turbo) {
  Rig r("p2-turbo-take", true);
  r.client.turbo = 2u;
  r.m->apply(make_action(UiActionKind::SetBombTurbo, {}, 1));
  start_view(r, true);
  CHECK_EQ(r.client.count("Spectate:take"), size_t(1));
  CHECK_EQ(r.m->bomb_turbo_in_force(), 2);
}

// a server that says nothing (3.6, or a room with the turbo off): off, unless this device still sits in that very room, whose state
// carries the room's turbo (a returner whose link dropped while its lobby seat lived on: the room screen's "Oyuna dön")
TEST(parti2_without_the_answers_turbo_the_lobby_room_decides) {
  {
    Rig r("p2-turbo-none", true);
    r.m->apply(make_action(UiActionKind::SetBombTurbo, {}, 1));
    start_view(r, false);
    CHECK_EQ(r.m->bomb_turbo_in_force(), 0);
  }
  for (const bool same_room : {true, false}) {
    Rig r(same_room ? "p2-turbo-lobby" : "p2-turbo-lobby-other", true);
    LobbySnapshot snap;
    snap.in_session = true;
    snap.server_addr = "127.0.0.1:26790";
    snap.room_id = same_room ? "ODA-7" : "ODA-8";
    snap.slot = 1;
    snap.room.room_id = snap.room_id;
    snap.room.in_game = true;
    RoomLcap lc;
    lc.turbo = 4;
    snap.room.lcap = lc;
    r.lobby.snap = snap;
    r.m->apply(make_action(UiActionKind::SetBombTurbo, {}, 1));
    start_view(r, false);
    CHECK_EQ(r.m->bomb_turbo_in_force(), same_room ? 4 : 0);
  }
}
