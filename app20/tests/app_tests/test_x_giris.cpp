// [3.7 X-GIRIS] joining late, coming back, taking over (docs/v37/X-GIRIS.md): the host's START that waits for the members on their way
// (H-125), the member the match started without (H-125, H-213), the room's cushion without a lobby seat (H-222), a newcomer's speaking
// mark (H-106), the background rule of a returned player's seat (H-353), the way back into the room after the match (H-036).
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/json.h"
#include "app/replay/replay_io.h"
#include "app/strings.h"
#include "host/common/start_gate.h"
#include "session/session_api.h"
#include "session/v22_ram.h"
#include "spect/lobby_spect.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/bg_policy.h"

using namespace blt2;
using namespace blt2::app;

// ───────────────────────────── the pure rule ─────────────────────────────
namespace {
using Rule = host::common::StartGateRule;
struct GateRun {
  Rule r;
  Rule::In in;
  int pressed_frames = 0, blocked = 0, press_edges = 0;
  bool last = false;
  Rule::Out o;
  void frames(int n) {
    for (int i = 0; i < n; ++i) {
      in.now += 1.0 / 60;
      o = r.step(in);
      pressed_frames += o.press;
      blocked += o.block;
      press_edges += o.press && !last;
      last = o.press;
    }
  }
  void tap(int n = 6) {
    in.start = true;
    frames(n);
    in.start = false;
  }
};
}  // namespace

TEST(xgiris_the_start_waits_for_a_member_on_its_way_and_is_not_lost) {
  GateRun g;
  g.in.open = true;
  g.in.need = 2;
  g.in.joined = 1;
  g.frames(60);
  CHECK(g.o.view.waiting && !g.o.view.pressed && !g.o.block);   // nobody pressed: only the word on the screen
  g.tap();
  CHECK_EQ(g.blocked, 6);   // the game never saw the press
  CHECK_EQ(g.pressed_frames, 0);
  g.frames(120);
  CHECK(g.o.view.waiting && g.o.view.pressed && g.o.view.left_s > 7.0f && g.o.view.left_s < 8.1f);
  g.in.joined = 2;   // the phone is in: the settle time, then the held press, once
  g.frames(Rule::kSettleFrames - 1);
  CHECK_EQ(g.pressed_frames, 0);
  CHECK(!g.o.view.waiting);
  g.frames(60);
  CHECK_EQ(g.press_edges, 1);
  CHECK_EQ(g.pressed_frames, Rule::kPressFrames);
  CHECK(!g.r.timed_out());
  g.tap();   // a later press goes straight to the game
  CHECK_EQ(g.blocked, 6);
}

TEST(xgiris_the_start_waits_at_most_ten_seconds) {
  GateRun g;
  g.in.open = true;
  g.in.need = 2;
  g.in.joined = 1;
  g.frames(1200);   // the time before the press does not count
  g.tap();
  g.frames(int(9.8 * 60) - 6);
  CHECK_EQ(g.pressed_frames, 0);
  g.frames(60);
  CHECK_EQ(g.press_edges, 1);
  CHECK(g.r.timed_out());
  CHECK(!g.o.view.waiting);
  // the game did not take it: the next press is not held again for the same Recruiting
  g.frames(60);
  g.tap();
  CHECK_EQ(g.blocked, 6);
}

TEST(xgiris_who_is_gone_holds_nobody_and_off_is_off) {
  GateRun g;
  g.in.open = true;
  g.in.need = 2;
  g.in.joined = 1;
  g.tap();
  g.in.need = 1;   // the member on its way left: the others are in
  g.frames(Rule::kSettleFrames + 5);
  CHECK_EQ(g.press_edges, 1);
  // B while it waits: the question comes up, the held start is dropped
  GateRun b;
  b.in = Rule::In{};
  b.in.open = true;
  b.in.need = 2;
  b.in.joined = 1;
  b.tap();
  b.in.cancel = true;
  b.frames(3);
  b.in.cancel = false;
  CHECK(!b.r.step(b.in).view.pressed);
  b.in.joined = 2;
  b.frames(300);
  CHECK_EQ(b.pressed_frames, 0);
  // every other screen, and need 0: nothing is held
  for (const bool open : {false, true}) {
    GateRun n;
    n.in.open = open;
    n.in.need = open ? 0 : 2;
    n.tap(30);
    CHECK_EQ(n.blocked, 0);
    CHECK_EQ(n.pressed_frames, 0);
    CHECK(!n.o.view.waiting);
  }
  // a member that joins, leaves and joins again starts the settle time anew, never the ten seconds
  GateRun f;
  f.in.open = true;
  f.in.need = 1;
  f.tap();
  for (int i = 0; i < 12 && f.press_edges == 0; ++i) {
    f.in.joined = i & 1;
    f.frames(60);
  }
  CHECK_EQ(f.press_edges, 1);
  CHECK(f.in.now < 10.6);
}

TEST(xgiris_only_a_tap_on_the_games_ok_is_a_start_press) {
  auto at = [](int x, int y, bool on = true) {
    return host::common::start_tap("{\"keyboard\":0,\"mouse_down\":true,\"mouse_touch\":" + std::string(on ? "true" : "false") + ",\"mouse_x\":" + std::to_string(x) +
                                   ",\"mouse_y\":" + std::to_string(y) + ",\"debug_touch\":false}");
  };
  CHECK(at(215, 160) && at(190, 184) && at(162, 184));
  CHECK(!at(215, 160, false) && !at(128, 96) && !at(60, 184) && !at(215, 100) && !at(156, 160));
  CHECK(!host::common::start_tap("{\"error\":\"no session\"}"));
}

TEST(xgiris_recruiting_is_read_from_the_games_lobby_table) {
  std::vector<uint8_t> ram(0x400000, 0);
  const uint32_t wl = 0x02300000;
  auto w8 = [&](uint32_t a, uint8_t v) { ram[a & 0x3FFFFF] = v; };
  auto w32 = [&](uint32_t a, uint32_t v) { for (int i = 0; i < 4; ++i) w8(a + uint32_t(i), uint8_t(v >> (8 * i))); };
  session::ram_view::Recruit r;
  CHECK(!session::ram_view::read_recruit(ram.data(), 0x400000, true, r));
  w32(session::v22::kWlWorkPtr, wl);
  w8(wl + 0x12F, 3), w8(wl + 0x131, 3);   // host, Recruiting
  w8(wl + 0x2CC, 1), w8(wl + 0x2CC + 0x1E, 1), w8(wl + 0x2CC + 3 * 0x1E, 1), w8(wl + 0x2CC + 4 * 0x1E, 2);
  CHECK(session::ram_view::read_recruit(ram.data(), 0x400000, true, r));
  CHECK_EQ(int(r.in), 0x0A);   // aids 1 and 3; the host itself does not count, an entry that is not 1 neither
  CHECK(!session::ram_view::read_recruit(ram.data(), 0x400000, false, r));
  UiRamSnapshot snap;
  CHECK(!session::ram_view::read(ram.data(), 0x400000, true, snap));   // no battle: no seats ...
  CHECK(snap.wl_phase == 3 && snap.wl_comm == 3);                       // ... but the wireless phase is told
  w8(wl + 0x12F, 7);
  CHECK(!session::ram_view::read_recruit(ram.data(), 0x400000, true, r) && r.in == 0);
}

// ───────────────────────────── the app ─────────────────────────────
namespace {
const std::string kWatch = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";
const std::string kKey = "00112233445566778899aabbccddeeff";
const std::string kSrv = "127.0.0.1:26790";

class Plat final : public PlatformServices {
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
class Lobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string& a, const std::string& r, const std::string&) override { calls.push_back("join " + a + " " + r); }
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> o;
    o.swap(pending);
    return o;
  }
};
class Lan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};
class Link final : public session::SpectatorLink {
 public:
  session::SpectatorStatus status() const override { return st; }
  void stop() override {}
  session::SpectatorStatus st;
};
class Client final : public LobbyClient {
 public:
  std::mutex mu;
  std::vector<std::string> reqs;
  std::optional<uint32_t> cush;
  std::string refuse;                 // a code SpectateRoom answers with
  std::vector<RoomSummary> rooms;     // ListRooms
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    using K = ClientRequest::Kind;
    std::lock_guard<std::mutex> lock(mu);
    LobbyResult r;
    r.ok = true;
    if (q.kind == K::ListRooms) {
      reqs.push_back("List");
      r.response.kind = ServerResponse::Kind::RoomList;
      r.response.rooms = rooms;
      return r;
    }
    if (q.kind == K::LeaveSpectate) {
      reqs.push_back("Leave");
      r.response.kind = ServerResponse::Kind::LeftRoom;
      return r;
    }
    if (q.kind == K::SpectateRoom) {
      reqs.push_back("Spectate:" + q.spect_mode + ":" + q.room_id);
      if (!refuse.empty()) {
        r.response.kind = ServerResponse::Kind::Error;
        r.response.code = refuse;
        return r;
      }
    } else if (q.kind == K::RejoinRoom) {
      reqs.push_back("Rejoin");
    } else if (q.kind != K::PollSpectate) {
      r.ok = false;
      return r;
    }
    blt2::spect::lobby::Spectating x;
    x.room_id = "ODA-7";
    x.spect = 1;
    x.spect_token = "6e51c0f9a8b34d2e90af11c37b5d8a42";
    x.view.room_name = "Oda";
    x.view.in_game = true;
    x.view.spectators_max = 8;
    x.view.state = "ticket";
    x.view.cush = cush;
    blt2::spect::lobby::SpectLaunch l;
    l.ticket = "b2t1." + std::string(32, 'a') + "." + std::string(64, 'b');
    l.relay_room = 3;
    x.launch = l;
    std::string line = blt2::spect::lobby::to_json_line(x);
    const std::string at = "\"room_id\":\"ODA-7\",";
    if (q.kind == K::RejoinRoom) line.insert(line.find(at) + at.size(), "\"rejoin\":{\"aid\":1,\"key\":\"ffeeddccbbaa99887766554433221100\"},");
    r.response.kind = ServerResponse::Kind::Spectating;
    r.response.raw = line;
    return r;
  }
  size_t count(const std::string& w) {
    std::lock_guard<std::mutex> lock(mu);
    size_t n = 0;
    for (const auto& x : reqs) n += x.rfind(w, 0) == 0;
    return n;
  }
};

struct Rig {
  test::Scratch dir;
  Plat plat;
  Lobby lobby;
  Lan lan;
  Client client;
  std::shared_ptr<Link> link = std::make_shared<Link>();
  int links = 0;
  std::unique_ptr<AppMachine> m;
  explicit Rig(const std::string& name, bool kept_key = false, const std::string& key_file = {}, bool analysis = false) : dir(name) {
    std::error_code ec;
    std::filesystem::create_directories(dir.dir / "data", ec);
    if (kept_key) {
      std::ofstream f(keyfile(), std::ios::trunc | std::ios::binary);
      f << "blt2-rejoin/1\nserver=" << kSrv << "\nroom=ODA-7\nslot=1\nkey=" << kKey << "\nwritten=" << static_cast<long long>(std::time(nullptr)) << "\n";
    }
    if (!key_file.empty()) std::ofstream(keyfile(), std::ios::trunc | std::ios::binary) << key_file;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.watch_identity = kWatch;
    if (analysis) {   // [3.7 Q-TELEFON3]
      cfg.static_identity = std::string(64, 'a');
      cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
      cfg.replay_playback = cfg.replay_analysis = cfg.auto_analysis = true;
    }
    cfg.spectator_link = [this](const session::SpectatorConfig&, std::string*) -> std::shared_ptr<session::SpectatorLink> {
      ++links;
      return link;
    };
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    svc.lobby_client = &client;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  std::filesystem::path keyfile() const { return dir.dir / "data" / "blt2-rejoin.txt"; }
  void tick(double dt = 0.1) { m->tick(plat.t += dt); }
  void secs(double s) {
    for (double x = 0; x < s; x += 0.1) tick();
  }
  bool wait_for(const std::function<bool()>& f) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
      tick(0.02);
      if (f()) return true;
      if (std::chrono::steady_clock::now() >= end) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  // three members (Ali hosts), the match launched for `slot`
  void launch(int slot, bool rejoin_key = true) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = kSrv;
    s.room_id = "ODA-7";
    s.slot = slot;
    s.token = "tok";
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    int i = 0;
    for (const char* n : {"Ali", "Veli", "Can"}) {
      LobbyPlayer p;
      p.slot = i;
      p.name = n;
      p.is_host = i++ == 0;
      s.room.players.push_back(p);
    }
    lobby.snap = s;
    LobbyEvent j;
    j.kind = LobbyEvent::Kind::Joined;
    j.job = "join";
    j.server_addr = kSrv;
    lobby.pending.push_back(j);
    tick();
    LobbyEvent l;
    l.kind = LobbyEvent::Kind::Launch;
    l.server_addr = kSrv;
    LaunchInstruction li;
    li.room_id = "ODA-7";
    li.assigned_slot = slot;
    li.player_name = "Can";
    li.net_mode = "wm";
    li.ticket = "b2t1.aa.bb";
    li.role = slot == 0 ? "parent" : "child";
    li.host_slot = 0;
    li.relay_addr = kSrv;
    if (rejoin_key) li.rejoin = kKey;
    l.launch = li;
    lobby.pending.push_back(l);
    lobby.snap->room.in_game = true;
    tick();
    CHECK(m->state() == AppState::Booting);
    in_game();
  }
  void in_game() {
    session::SessionEvent ev;
    ev.kind = session::SessionEventKind::PhaseChanged;
    ev.phase = session::SessionPhase::InGame;
    m->on_session_event(ev, {});
    CHECK(m->state() == AppState::Match);
  }
  void view(int ds_l, bool joined = false, StartGateView g = {}, bool moving = false) {
    MatchEntryView v;
    v.ds_l = ds_l;
    v.joined = joined;
    v.moving = moving;
    v.gate = g;
    m->on_match_entry(v);
  }
  void changed() {
    LobbyEvent e;
    e.kind = LobbyEvent::Kind::RoomChanged;
    lobby.pending.push_back(e);
  }
  bool toast(const std::string& tr) const {
    for (const auto& t : m->snapshot().toasts)
      if (t.text.get(Lang::Tr) == tr) return true;
    return false;
  }
};
const char* kLeftOutTr = "Oyuna yetişemedin, oyun sensiz başladı.";
}  // namespace

TEST(xgiris_only_the_matchs_host_waits_and_only_for_who_can_come) {
  Rig r("xg-need");
  r.launch(0);
  r.tick();
  auto q = r.m->take_requests();
  CHECK(q.start_gate && q.start_gate->need == 2 && q.start_gate->gone == 0);
  r.lobby.snap->room.players[1].aid = 1;
  StartGateView g;
  g.waiting = g.pressed = true;
  g.left_s = 7.5f;
  g.in = 1u << 1;
  r.view(-1, false, g);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.match.start_wait.waiting && in.match.start_wait.pressed);
  CHECK_EQ(in.match.start_wait.names.size(), size_t(1));
  CHECK_EQ(in.match.start_wait.names[0], std::string("Can"));
  // XG-REV-1: one is in but the server has not told whose aid it is: nobody is named who may be that one
  r.lobby.snap->room.players[1].aid.reset();
  r.tick();
  r.view(-1, false, g);
  CHECK(r.m->snapshot().match.start_wait.names.empty());
  r.lobby.snap->room.players[1].aid = 1;
  r.tick();
  r.view(-1, false, g);
  // Can's app is closed: nobody waits for it; Veli goes too, its place in the game's lobby table does not count
  r.lobby.snap->room.players[2].net_state = "gone";
  r.tick();
  q = r.m->take_requests();
  CHECK(q.start_gate && q.start_gate->need == 1 && q.start_gate->gone == 0);
  r.lobby.snap->room.players[1].net_state = "gone";
  r.tick();
  q = r.m->take_requests();
  CHECK(q.start_gate && q.start_gate->need == 0 && q.start_gate->gone == 2);
  // the match runs: never again
  r.lobby.snap->room.players[1].net_state = "connected";
  r.view(5);
  r.tick();
  q = r.m->take_requests();
  CHECK(q.start_gate && q.start_gate->need == 0);
  CHECK(!r.m->snapshot().match.start_wait.waiting);
  // a member never holds anything
  Rig c("xg-need-child");
  c.launch(2);
  c.tick();
  CHECK(!c.m->take_requests().start_gate.has_value());
}

TEST(xgiris_a_member_the_match_started_without_is_told_and_offered_a_seat) {
  Rig r("xg-left");
  r.launch(2);
  CHECK(std::filesystem::exists(r.keyfile()));
  (void)r.m->take_requests();
  r.lobby.snap->room.left_out = LeftOut{{2}, std::nullopt};
  r.changed();
  r.secs(2.5);
  CHECK(r.m->state() == AppState::Match);   // a moment's list (a slow re-association) is no verdict
  r.secs(1.0);
  CHECK(r.m->take_requests().stop_session);
  CHECK(r.m->state() == AppState::Room);
  CHECK(r.toast(kLeftOutTr));
  CHECK(!std::filesystem::exists(r.keyfile()));   // no bomber of its own in that match: "Oyuna dön" could only fail
  UiRoom room = r.m->snapshot().room;
  CHECK(room.out_of_game && room.left_out && !room.can_return && !room.can_take);
  r.lobby.snap->room.left_out->seats = 5;   // the battle runs: its free seats are known
  r.tick();
  room = r.m->snapshot().room;
  CHECK(room.can_take && !room.can_watch);
  r.m->apply(make_action(UiActionKind::LeftOutGo, {}, 1));
  CHECK(r.wait_for([&] { return r.links == 1; }));
  CHECK_EQ(r.client.count("Spectate:take:ODA-7"), size_t(1));
  CHECK(r.lobby.snap.has_value());   // the room's seat is kept
  CHECK(!r.m->snapshot().room.can_take);
  r.link->st.ds_epoch = 3;
  r.link->st.ready = true;
  r.link->st.players = 2;
  CHECK(r.wait_for([&] { return r.m->state() == AppState::Booting; }));
  r.in_game();
  // the match ends: back in the room, ready for the next one
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::SpectateEnd;
  ev.text = "closed";
  r.lobby.snap->room.in_game = false;
  r.lobby.snap->room.left_out.reset();
  r.m->on_session_event(ev, {});
  r.changed();
  r.tick();
  CHECK(r.m->state() == AppState::Room);
  CHECK(!r.m->snapshot().room.out_of_game && !r.m->snapshot().room.left_out);
}

TEST(xgiris_no_seat_left_keeps_the_room_and_the_offer) {
  Rig r("xg-none");
  r.launch(2);
  r.lobby.snap->room.left_out = LeftOut{{2}, 1};
  r.secs(4);
  r.client.refuse = "TAKE_NONE";
  r.m->apply(make_action(UiActionKind::LeftOutGo, {}, 1));
  std::string first;   // the card while the request is on its way, then the refusal
  CHECK(r.wait_for([&] {
    const auto p = r.m->snapshot().problem;
    if (p && first.empty()) first = p->title.get(Lang::Tr);
    return p && p->title.get(Lang::Tr) == "Bu oyunda boş yer kalmadı.";
  }));
  CHECK(first != "Sonraki oyun bekleniyor.");
  CHECK(r.m->state() == AppState::Room && r.lobby.snap.has_value());
  CHECK(r.m->snapshot().room.can_take);
}

TEST(xgiris_who_plays_or_waits_in_the_hosts_lobby_is_never_left_out) {
  Rig r("xg-in");
  r.launch(2);
  r.lobby.snap->room.left_out = LeftOut{{1}, std::nullopt};   // somebody else
  r.view(-1, true);
  r.secs(60);   // the host takes its time in the game's lobby
  CHECK(r.m->state() == AppState::Match);
  r.view(-1, false, {}, true);   // the start: saving, the re-association: the session is open, the server lists it for that long ...
  r.lobby.snap->room.left_out = LeftOut{{1, 2}, std::nullopt};
  r.secs(15);
  CHECK(r.m->state() == AppState::Match);
  r.view(5);           // ... and in
  r.lobby.snap->room.left_out = LeftOut{{2}, 3};   // (a wrong word of the server does not end a game that runs here)
  r.secs(60);
  CHECK(r.m->state() == AppState::Match);
}

// Out of the host's lobby again, but no match has opened: the player backed out of it, or the host did. Nobody is thrown out, nothing untrue is
// said, the key stays; the game's own room list still leads back in. (A server before 3.7 never says more than this: the same.)
TEST(xgiris_backing_out_of_the_games_lobby_is_not_left_out) {
  Rig r("xg-back-out");
  r.launch(2);
  (void)r.m->take_requests();
  r.view(-1, true);
  r.secs(5);
  r.view(-1, false);   // B, Evet (or the host's): the game's room list
  r.secs(180);
  CHECK(r.m->state() == AppState::Match);
  CHECK(!r.m->take_requests().stop_session);
  CHECK(!r.toast(kLeftOutTr));
  CHECK(std::filesystem::exists(r.keyfile()));
  r.view(-1, true);    // the lobby is open again and it goes back in: it plays
  r.secs(5);
  r.view(5);
  r.secs(60);
  CHECK(r.m->state() == AppState::Match);
  // ... and when it stays on the list while the host starts, the server's word ends the wait
  Rig l("xg-back-out-late");
  l.launch(2);
  l.view(-1, true);
  l.tick();
  l.view(-1, false);
  l.secs(60);
  CHECK(l.m->state() == AppState::Match);
  l.lobby.snap->room.left_out = LeftOut{{2}, 4};
  l.secs(4);
  CHECK(l.m->state() == AppState::Room);
  CHECK(l.toast(kLeftOutTr));
  CHECK(l.m->snapshot().room.can_take);
}

// A member in the background or behind a locked screen while its game was on its way: the relay gave it up, then the match opened without it.
// Its session is over either way round; it never had a bomber, so no "Oyuna dön" (REJOIN_ENDED) but the free seat.
TEST(xgiris_a_member_that_dropped_on_its_way_is_offered_a_seat_not_a_return) {
  for (const bool opened_first : {false, true}) {
    for (const bool joined : {false, true}) {
      Rig r("xg-stop" + std::to_string(int(opened_first)) + std::to_string(int(joined)));
      r.launch(2);
      r.view(-1, joined);
      r.tick();
      r.lobby.snap->room.players[0].net_state = r.lobby.snap->room.players[1].net_state = "connected";
      r.lobby.snap->room.players[2].net_state = "gone";
      if (opened_first) r.lobby.snap->room.left_out = LeftOut{{2}, 4};
      r.changed();
      r.secs(5);
      CHECK(r.m->state() == AppState::Room);
      CHECK(!r.m->snapshot().rejoin.offer && !r.m->snapshot().room.can_return);
      CHECK(!std::filesystem::exists(r.keyfile()));
      CHECK_EQ(r.toast(kLeftOutTr), opened_first);   // not before the match is open
      CHECK_EQ(r.m->snapshot().room.can_take, opened_first);
      r.lobby.snap->room.left_out = LeftOut{{2}, 4};
      r.secs(0.3);
      const UiRoom room = r.m->snapshot().room;
      CHECK(room.out_of_game && room.left_out && room.can_take && !room.can_return);
      CHECK(r.toast(kLeftOutTr));
      r.m->apply(make_action(UiActionKind::LeftOutGo, {}, 1));
      CHECK(r.wait_for([&] { return r.links == 1; }));
      CHECK_EQ(r.client.count("Spectate:take:ODA-7"), size_t(1));
      CHECK_EQ(r.client.count("Rejoin"), size_t(0));
    }
  }
  // the player's own "Odadan çık" on the way: the same button, but nobody tells it that it came too late
  Rig q("xg-quit");
  q.launch(2);
  q.view(-1, false);
  q.tick();
  q.lobby.snap->server_addr = "10.0.0.5:26790";   // (not this device's own LAN server: its leave would close the room)
  q.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(q.m->state() == AppState::Room);
  q.lobby.snap->room.players[1].net_state = "connected";
  q.lobby.snap->room.players[2].net_state = "gone";
  q.lobby.snap->room.players[2].gone_why = "left";
  q.lobby.snap->room.left_out = LeftOut{{2}, 4};
  q.changed();
  q.secs(1);
  CHECK(q.m->snapshot().room.can_take && !q.m->snapshot().room.can_return);
  CHECK(!q.toast(kLeftOutTr));
}

// ... while one whose game was in the match keeps its return, as before
TEST(xgiris_a_member_that_played_keeps_its_return) {
  Rig r("xg-played");
  r.launch(2);
  r.view(-1, true);
  r.tick();
  r.view(5);
  r.secs(10);
  r.lobby.snap->room.players[1].net_state = "connected";
  r.lobby.snap->room.players[2].net_state = "gone";
  r.changed();
  r.secs(5);
  CHECK(r.m->state() == AppState::Room);
  CHECK(r.m->snapshot().room.can_return && !r.m->snapshot().room.can_take && !r.m->snapshot().room.left_out);
  CHECK(!r.toast(kLeftOutTr));
  CHECK(std::filesystem::exists(r.keyfile()));
  // L not known (the layer's epoch did not move): the battle on its screen says it too, also after the round
  Rig b("xg-played-ram");
  b.launch(2);
  MatchEntryView v;
  v.battle = true;
  b.m->on_match_entry(v);
  b.tick();
  b.view(-1);
  b.lobby.snap->server_addr = "10.0.0.5:26790";   // (not this device's own LAN server: its leave would close the room)
  b.m->apply(make_action(UiActionKind::LeaveRoom));
  b.lobby.snap->room.players[1].net_state = "connected";
  b.lobby.snap->room.players[2].net_state = "gone";
  b.changed();
  b.secs(1);
  CHECK(b.m->snapshot().room.can_return);
}

// the same for an app that was killed and started again: its key file says whether its game was in the match
TEST(xgiris_a_restarted_app_offers_the_return_only_when_it_had_played) {
  auto text = [](const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  };
  std::string on_the_way, played;
  {
    Rig r("xg-file");
    r.launch(2);
    r.view(-1, true);
    r.tick();
    on_the_way = text(r.keyfile());
    r.view(5);
    r.tick();
    played = text(r.keyfile());
  }
  CHECK(on_the_way.find("\nentered=0\n") != std::string::npos);
  CHECK(played.find("\nentered=1\n") != std::string::npos);
  for (const bool in : {false, true}) {
    Rig r(std::string("xg-restart") + (in ? "1" : "0"), false, in ? played : on_the_way);
    r.secs(1);
    CHECK_EQ(r.m->snapshot().rejoin.offer, in);
    CHECK_EQ(std::filesystem::exists(r.keyfile()), in);
  }
  Rig old("xg-restart-old", true);   // a file of an older app does not say it: offered, as before
  old.secs(1);
  CHECK(old.m->snapshot().rejoin.offer);
}

// kicked on its way: the card as for every device without a return, no red button on the list
TEST(xgiris_a_member_kicked_on_its_way_is_offered_no_return) {
  Rig r("xg-kick-way");
  r.launch(2);
  r.view(-1, false);
  r.tick();
  LobbyEvent e;
  e.kind = LobbyEvent::Kind::Ended;
  e.problem = ProblemCode::Kicked;
  e.server_addr = kSrv;
  r.lobby.snap.reset();
  r.lobby.pending.push_back(e);
  r.secs(1);
  CHECK(!r.m->snapshot().rejoin.offer);
  CHECK(r.m->snapshot().problem && r.m->snapshot().problem->code == ProblemCode::Kicked);
}

// H-213: a member whose session never came up has no bomber in the match: "Oyuna dön" is not offered (the server answers REJOIN_ENDED:
// net/blt2-net tests/lobby_spect.rs a_member_the_match_left_out_...), a free seat is
TEST(xgiris_a_member_that_never_connected_is_offered_a_seat_not_a_return) {
  Rig r("xg-nobind");
  r.launch(2);
  r.lobby.snap->room.players[1].net_state = "connected";
  r.lobby.snap->room.players[2].net_state = "gone";
  r.lobby.snap->room.players[2].gone_why = "nobind";
  r.lobby.snap->room.left_out = LeftOut{{2}, 4};
  r.changed();
  r.secs(8);
  CHECK(r.m->state() == AppState::Room);
  const UiRoom room = r.m->snapshot().room;
  CHECK(room.out_of_game && !room.can_return && room.can_take);
  CHECK(!r.m->snapshot().rejoin.offer);
}

// H-222
TEST(xgiris_a_player_without_a_lobby_seat_gets_the_rooms_cushion) {
  for (const bool take : {false, true}) {
    for (const int cush : {4, 0, -1}) {
      Rig r(std::string(take ? "xg-cush-take" : "xg-cush-rj") + std::to_string(cush + 1), true);
      if (cush >= 0) r.client.cush = uint32_t(cush);
      const int own = r.m->late_cushion_in_force();
      CHECK(own != 4 && own != 0);
      if (take) r.m->post_command("take ODA-7 " + kSrv);
      else r.m->apply(make_action(UiActionKind::RejoinMatch));
      CHECK(r.wait_for([&] { return r.links == 1; }));
      r.tick();
      CHECK_EQ(r.m->late_cushion_in_force(), cush >= 0 ? cush : own);   // not said (Oyuncu, an older server): its own, as before
      const auto q = r.m->take_requests();
      CHECK_EQ(q.late_cushion_max.has_value(), cush >= 0);
    }
  }
}

// H-036
namespace {
void play_back(Rig& r) {   // a restarted app returns, plays, the match ends
  r.m->apply(make_action(UiActionKind::RejoinMatch));
  CHECK(r.wait_for([&] { return r.links == 1; }));
  r.link->st.ds_epoch = 3;
  r.link->st.ready = true;
  r.link->st.players = 3;
  CHECK(r.wait_for([&] { return r.m->state() == AppState::Booting; }));
  r.in_game();
  r.link->st.rejoin_live_aid = 1;
  r.tick();
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::SpectateEnd;
  ev.text = "closed";
  r.m->on_session_event(ev, {});
}
RoomSummary row(bool in_game, int players) {
  RoomSummary s;
  s.room_id = "ODA-7";
  s.room_name = "Oda";
  s.player_count = players;
  s.max_players = 8;
  s.in_game = in_game;
  return s;
}
}  // namespace

TEST(xgiris_a_returned_player_goes_back_into_its_room) {
  Rig r("xg-back", true);
  r.client.rooms = {row(true, 2)};
  play_back(r);
  CHECK(r.m->state() == AppState::Home);
  CHECK(r.wait_for([&] { return r.client.count("List") >= 1; }));
  CHECK(r.lobby.calls.empty());   // the match is still closing there
  {
    std::lock_guard<std::mutex> l(r.client.mu);
    r.client.rooms = {row(false, 2)};
  }
  CHECK(r.wait_for([&] { return !r.lobby.calls.empty(); }));
  CHECK_EQ(r.lobby.calls[0], "join " + kSrv + " ODA-7");
  r.secs(5);
  CHECK_EQ(r.lobby.calls.size(), size_t(1));
}

// [3.7 Q-TELEFON3] a recording that waits to be analysed by itself (P-OZET, P-CILA4) stays waiting while the app is on its way back into its room, and in
// the room whose match started without this device
namespace {
void recording(Rig& r) {
  const std::filesystem::path d = r.dir.dir / "data" / "replays";
  std::filesystem::create_directories(d);
  const std::string p = test::S(d / "20261025-120000_oda.blt2rep");
  blt2::replay::ReplayHeader h;
  h.room_kind = "lan";
  h.created_unix = 1792000000;
  h.local_slots = {0};
  h.players = {blt2::replay::ReplayPlayer{0, "Ali"}};
  blt2::replay::RecorderSink s(p, h);
  s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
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
  r.m->post_command("replay_auto_analysis " + p);
}
bool analysis_in(Rig& r, double s) {   // one starts within s seconds
  for (double x = 0; x < s; x += 0.1) {
    r.tick();
    if (r.m->take_requests().start_analysis) return true;
  }
  return false;
}
}  // namespace
TEST(qtel3_no_analysis_by_itself_on_the_way_into_a_room) {
  Rig r("qtel3-back", true, {}, true);
  r.client.rooms = {row(true, 2)};
  play_back(r);
  recording(r);
  CHECK(!analysis_in(r, 10));   // Ana ekran, its match is still closing: the room comes next
  r.m->apply(nav_action(AppState::Settings));   // the player goes elsewhere: nobody waits for the room any more
  CHECK(analysis_in(r, 6));
  Rig l("qtel3-left", false, {}, true);
  l.launch(2);
  recording(l);
  l.lobby.snap->room.left_out = LeftOut{{2}, 5};
  CHECK(!analysis_in(l, 5));
  CHECK(l.m->state() == AppState::Room && l.m->snapshot().room.left_out);
  CHECK(!analysis_in(l, 10));
  l.m->apply(make_action(UiActionKind::LeftOutGo, {}, 1));   // the seat request, then the match
  CHECK(l.wait_for([&] { return l.links == 1; }));
  CHECK(!analysis_in(l, 5));
}

TEST(xgiris_no_room_to_go_back_to_says_why) {
  struct Case {
    std::vector<RoomSummary> rooms;
    ProblemCode code;
  };
  int i = 0;
  for (const Case& c : {Case{{}, ProblemCode::RoomClosed}, Case{{row(false, 8)}, ProblemCode::RoomFull}, Case{{row(true, 2)}, ProblemCode::RoomInGame}}) {
    Rig r("xg-back-no" + std::to_string(i++), true);
    r.client.rooms = c.rooms;
    play_back(r);
    CHECK(r.wait_for([&] { return r.m->snapshot().problem.has_value(); }));
    CHECK(r.m->snapshot().problem->code == c.code);
    CHECK(r.m->state() == AppState::Home);
    CHECK(r.lobby.calls.empty());
  }
  // the player went on to another screen meanwhile: nothing pulls it back
  Rig r("xg-back-other", true);
  r.client.rooms = {row(true, 2)};
  play_back(r);
  r.tick();
  r.m->apply(nav_action(AppState::Settings));
  r.client.rooms = {row(false, 2)};
  r.secs(5);
  CHECK(r.lobby.calls.empty());
}

// the others: the member that never came in "could not connect", it did not leave a standing bomber behind
TEST(xgiris_the_others_read_that_it_did_not_get_in) {
  Rig r("xg-others");
  r.launch(1);
  r.changed();
  r.tick();
  r.lobby.snap->room.left_out = LeftOut{{2}, std::nullopt};
  r.lobby.snap->room.players[2].net_state = "gone";
  r.lobby.snap->room.players[2].gone_why = "left";
  r.changed();
  r.tick();
  CHECK(r.toast("Can oyuna bağlanamadı; oyun onsuz sürüyor."));
  CHECK(!r.toast(str::member_left_match("Can").get(Lang::Tr)));
}

// H-106
TEST(xgiris_a_newcomers_roster_entry_has_its_own_voice_seat) {
  Rig r("xg-voice");
  r.launch(1);
  r.lobby.snap->room.players[0].aid = 0;
  r.lobby.snap->room.players[1].aid = 1;
  r.lobby.snap->room.left_out = LeftOut{{2}, 3};
  CHECK_EQ(r.m->snapshot().match.roster[2].name, std::string("Can"));   // the first seconds of every match list the ones still coming in
  r.lobby.snap->room.players[2].net_state = "gone";
  Taker a;
  a.name = "Yeni";
  a.aid = 2;
  a.done = true;
  a.voice = 3;
  Taker b = a;
  b.name = "Eski";
  b.aid = 4;
  b.voice.reset();   // a server before 3.7
  r.lobby.snap->room.takers = std::vector<Taker>{a, b};
  const UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.match.roster[2].name, std::string("Yeni"));   // (the left out member is no bomber: it does not stand on seat 2)
  CHECK_EQ(in.match.roster[2].slot, 3);
  CHECK_EQ(in.match.roster[4].name, std::string("Eski"));
  CHECK_EQ(in.match.roster[4].slot, -1);   // no mark rather than the host's
}

// H-353
TEST(xgiris_a_returned_players_seat_is_a_network_match_in_the_background) {
  UiFrameInput in;
  in.state = AppState::Match;
  in.match.kind = MatchKind::Party;
  auto away = [&](double s) {
    ui::BgPolicy p;
    ui::BgOut all;
    for (double t = 0; t < s; t += 0.25) {
      in.timing.time_s = 10 + t;
      const ui::BgOut o = p.step(ui::bg_view(in, t < 0.5 ? 0 : 1, t < 0.5 ? 0u : 1u));
      for (int i = 0; i < o.n; ++i) all.add(o.action[i]);
    }
    return std::make_pair(all, p);
  };
  auto local = away(8);
  CHECK(local.first.n >= 1 && local.first.action[0] == UiActionKind::MenuOpen);   // Parti Modu on this device: paused
  in.match.menu_runs = true;   // a returned player's seat: its session never pauses, the others play on
  auto net = away(8);
  CHECK(net.first.n >= 1 && net.first.action[0] == UiActionKind::LeaveRoom);
  CHECK(ui::BgPolicy::room_match(ui::bg_view(in, 1, 1)));
}

TEST(xgiris_the_new_fields_on_the_wire) {
  const std::string line =
      R"({"RoomState":{"room":{"room_id":"ODA-1","room_name":"x","max_players":8,"in_game":true,"players":[],"chat":[],)"
      R"("takers":[{"name":"Y","aid":2,"done":true,"voice":3},{"name":"Z","voice":9}],"left_out":{"slots":[2,9,"x"],"seats":3}},"launch":null}})";
  ServerResponse r;
  std::string err;
  CHECK(parse_response(line, r, &err));
  CHECK(r.room.left_out && r.room.left_out->slots == std::vector<int>{2} && r.room.left_out->seats == std::optional<int>(3));
  CHECK(r.room.takers && (*r.room.takers)[0].voice == std::optional<int>(3) && !(*r.room.takers)[1].voice);
  for (const char* bad : {R"("left_out":{"slots":[]})", R"("left_out":7)", R"("left_out":{"seats":3})"}) {
    ServerResponse b;
    CHECK(parse_response(std::string(R"({"RoomState":{"room":{"room_id":"ODA-1","room_name":"x","max_players":8,"in_game":true,"players":[],"chat":[],)") + bad + R"(},"launch":null}})", b, &err));
    CHECK(!b.room.left_out);
  }
}
