// app20/tests/app_tests/test_cila2_net.cpp -- [v3.1 CILA2-NET] polish round 2, the client items (docs/v31/w1_CILA2NET.md):
//   REV-CILA-1  a re-home that gives up or is cancelled brings the parked Parti-board party back (as leaving a room does)
//   G-V5        a RoomSummary whose `features` holds a non-string item is still read (the item is skipped)
//   B1-F1d      the desktop save backup goes through "<dst>.part": no .part is left, a stale one is never a backup
//   W3-V-5      the automation port's sockets (host/desktop/debug_port.cpp) are close-on-exec
//   KI-S2-10    the automation port survives a client that goes away in the middle of a reply (no SIGPIPE)
// Offline against mock services (as test_b11_room_local.cpp); the debug port test uses 127.0.0.1 only.

// the automation port is compiled into this test (app_tests does not link the host library); first, so that on Windows
// winsock2.h comes before anything that could pull in windows.h
#include "host/desktop/debug_port.cpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "app/app_api.h"
#include "session/v22_ram.h"
#include "test_main.h"
#include "test_util.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#endif

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define CILA2_DEFPORT "26700"
#else
#define CILA2_DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class C2Platform final : public PlatformServices {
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

class C2Lobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string& addr, const std::string&, const std::string&) override { calls.push_back("create " + addr); }
  void join_room(const std::string& addr, const std::string& room, const std::string&) override { calls.push_back("join " + addr + " " + room); }
  void leave(bool sync) override {
    calls.push_back(sync ? "leave sync" : "leave");
    snap.reset();
  }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_local_players(const std::vector<LocalPlayerSpec>&) override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
};

class C2Lan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};

struct C2Rig {
  test::Scratch dir;
  C2Platform plat;
  C2Lobby lobby;
  C2Lan lan;
  std::unique_ptr<AppMachine> m;
  explicit C2Rig(const std::string& name) : dir(name) {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  static PadInfo pad(int id, const char* name) {
    PadInfo p;
    p.id = id;
    p.name = name;
    p.path = "/dev/p" + std::to_string(id);
    return p;
  }
  void plug(const PadInfo& p) {
    RawInput add;
    add.kind = RawInput::Kind::PadAdded;
    add.pad = p;
    m->on_raw_input(add);
  }
  // a two-player party on the Parti board, then the board is left (the party stays parked there)
  void board_party_of_two() {
    plug(pad(10, "A"));
    plug(pad(11, "B"));
    m->apply(nav_action(AppState::Party));
    m->apply(make_action(UiActionKind::PartyAdd));
    m->apply(nav_action(AppState::Home));
  }
  // a LAN room with host migration on one machine (Ali hosts on 28720); `me` is this device's seat; `lan` = which
  // seats could serve the room (desktops), the others are Switches
  void join_hostmig_room(int me, std::vector<std::pair<std::string, bool>> seats) {
    m->apply(nav_action(AppState::Lan));
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "10.0.0.83:28720";
    s.room_id = "ODA-001";
    s.slot = me;
    s.token = "tok";
    s.room.room_id = "ODA-001";
    s.room.room_name = "Oda";
    s.room.max_players = 8;
    for (size_t i = 0; i < seats.size(); ++i) {
      LobbyPlayer p;
      p.slot = int(i);
      p.name = seats[i].first;
      p.is_host = i == 0;
      p.ip = "10.0.0.83";
      SeatCaps c;
      c.hostmig = true;
      c.parent = c.lan_server = seats[i].second;
      if (seats[i].second) c.lan_port = 28720 + int(i);
      p.caps = c;
      s.room.players.push_back(p);
    }
    lobby.snap = s;
    LobbyEvent e;
    e.kind = LobbyEvent::Kind::Joined;
    e.job = "join";
    e.server_addr = s.server_addr;
    lobby.pending.push_back(e);
    tick();
  }
  void lose_server() {
    LobbyEvent e;
    e.kind = LobbyEvent::Kind::ServerLost;
    e.server_addr = lobby.snap->server_addr;
    e.room = lobby.snap->room;
    e.slot = lobby.snap->slot;
    e.detail = "server lost";
    lobby.snap.reset();
    lobby.pending.push_back(e);
    tick();
  }
};

}  // namespace

// ───────────────────────────── REV-CILA-1: the parked party comes back after a re-home ─────────────────────────────

TEST(cila2_rehome_give_up_brings_the_board_party_back) {
  C2Rig r("cila2-rh-giveup");
  r.board_party_of_two();
  CHECK_EQ(r.m->snapshot().party.count, 2);
  r.join_hostmig_room(1, {{"Ali", true}, {"Ayşe", false}});   // this device is a Switch-like seat: no successor at all
  CHECK(r.m->state() == AppState::Room);
  CHECK_EQ(r.m->snapshot().party.count, 1);   // [B11-R1] a plain room: only P1 in the working list
  r.lose_server();
  CHECK(r.m->state() == AppState::Lan);
  CHECK(r.m->snapshot().problem && r.m->snapshot().problem->code == ProblemCode::RoomClosed);
  CHECK_EQ(r.m->snapshot().party.count, 2);   // the board's party is back (was 1 before CILA2)
  CHECK(!r.m->snapshot().party_room.active);
}

TEST(cila2_rehome_cancel_brings_the_board_party_back) {
  C2Rig r("cila2-rh-cancel");
  r.board_party_of_two();
  r.join_hostmig_room(2, {{"Ali", true}, {"Veli", true}, {"Ayşe", false}});   // Veli would serve the room
  CHECK_EQ(r.m->snapshot().party.count, 1);
  r.lose_server();
  CHECK(r.m->state() == AppState::Room);
  CHECK(r.m->snapshot().room.rehome.active && !r.m->snapshot().room.rehome.me);
  CHECK_EQ(r.m->snapshot().party.count, 1);   // still in the room while it moves
  r.m->apply(make_action(UiActionKind::LeaveRoom));   // Odadan çık while it moves: rehome_cancel
  CHECK(r.m->state() == AppState::Lan);
  CHECK(!r.m->snapshot().room.rehome.active);
  CHECK_EQ(r.m->snapshot().party.count, 2);   // the board's party is back (was 1 before CILA2)
}

// ───────────────────────────── G-V5: a future server's non-string `features` item ─────────────────────────────

TEST(cila2_room_summary_skips_a_non_string_feature) {
  ServerResponse r;
  std::string err;
  // a 3.5 server might list a structured feature next to the strings: the room is still listed
  CHECK(parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"features":["party",{"name":"voice2","v":2},7,null,"hostmig"]}]}})J",
                       r, &err));
  CHECK_EQ(r.rooms.size(), size_t(1));
  if (!r.rooms.empty()) {
    CHECK(r.rooms[0].features.has_value());
    if (r.rooms[0].features) {
      CHECK_EQ(r.rooms[0].features->size(), size_t(2));
      CHECK(r.rooms[0].features == std::optional<std::vector<std::string>>(std::vector<std::string>{"party", "hostmig"}));
    }
    CHECK(r.rooms[0].supports_party());
  }
  // the other rooms of the list are not lost either
  CHECK(parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"features":[{}]},{"room_id":"D","room_name":"E","host_name":"F","player_count":2,"max_players":8,"in_game":false}]}})J",
                       r, &err));
  CHECK_EQ(r.rooms.size(), size_t(2));
  if (r.rooms.size() == 2) CHECK(r.rooms[0].features && r.rooms[0].features->empty());
  // still strict where it was: `features` itself must be an array, the other fields keep their types
  CHECK(!parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"features":"party"}]}})J", r, &err));
  CHECK(!parse_response(R"J({"RoomList":{"rooms":[{"room_id":7,"room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"features":["party"]}]}})J", r, &err));
}

// ───────────────────────────── B1-F1d: the desktop backup goes through a .part file ─────────────────────────────

TEST(cila2_desktop_backup_goes_through_a_part_file) {
  test::Scratch dir("cila2-backup");
  const fs::path save = dir.dir / "saves" / "blt2_slot0.sav";
  fs::create_directories(save.parent_path() / "backup");
  std::string img(0x2000, '\0');
  for (size_t i = 0; i < img.size(); ++i) img[i] = char(i * 7 + 3);
  test::write_file(save, img);
  // what an interrupted copy (a full disk) leaves now: a .part, which the scan never takes as the backup
  const fs::path stale = save.parent_path() / "backup" / "blt2_slot0-20261110-010203.sav.part";
  test::write_file(stale, img.substr(0, 100));
  std::string path, err;
  bool made = false;
  CHECK(session::v22::backup_save_once(test::S(save), &path, &made, &err));
  CHECK(made);
  CHECK(fs::path(path).extension() == ".sav");
  CHECK_EQ(test::read_file(fs::path(path)), img);   // a whole byte copy
  // no .part of this copy stays behind (the stale one has another name and is left alone: it is not a backup)
  size_t parts = 0, savs = 0;
  for (const auto& e : test::entries(save.parent_path() / "backup")) {
    if (e.size() > 5 && e.compare(e.size() - 5, 5, ".part") == 0) ++parts;
    if (e.size() > 4 && e.compare(e.size() - 4, 4, ".sav") == 0) ++savs;
  }
  CHECK_EQ(parts, size_t(1));
  CHECK_EQ(savs, size_t(1));
  CHECK(fs::exists(stale));
  // "once": the next start keeps it
  std::string path2;
  bool made2 = true;
  CHECK(session::v22::backup_save_once(test::S(save), &path2, &made2, &err));
  CHECK(!made2);
  CHECK_EQ(path2, path);
}

// A copy cut short (a file-size limit stands in for a full disk): the backup fails and leaves nothing that the next
// start would take as made; the next start (no limit) makes the whole copy. Before CILA2 the cut copy stayed as
// "<stem>-<stamp>.sav" and every later start took it as the backup.
TEST(cila2_desktop_backup_cut_short_is_not_a_backup) {
#if !defined(_WIN32)
  test::Scratch dir("cila2-backup-short");
  const fs::path save = dir.dir / "saves" / "blt2_slot0.sav";
  fs::create_directories(save.parent_path());
  std::string img(0x8000, '\0');
  for (size_t i = 0; i < img.size(); ++i) img[i] = char(i * 13 + 1);
  test::write_file(save, img);
  std::string path, err;
  bool made = true;
  rlimit old{};
  getrlimit(RLIMIT_FSIZE, &old);
  rlimit lim = old;
  lim.rlim_cur = 4096;   // a write past 4 KB fails (EFBIG; SIGXFSZ ignored meanwhile)
  void (*old_sig)(int) = signal(SIGXFSZ, SIG_IGN);
  setrlimit(RLIMIT_FSIZE, &lim);
  const bool ok = session::v22::backup_save_once(test::S(save), &path, &made, &err);
  setrlimit(RLIMIT_FSIZE, &old);
  signal(SIGXFSZ, old_sig);
  CHECK(!ok);
  CHECK(!made);
  for (const auto& e : test::entries(save.parent_path() / "backup")) {
    std::fprintf(stderr, "  left behind: %s\n", e.c_str());
    CHECK(false);   // neither a .sav nor a .part
  }
  CHECK(session::v22::backup_save_once(test::S(save), &path, &made, &err));
  CHECK(made);
  CHECK_EQ(test::read_file(fs::path(path)), img);
#endif
}

// [3.5 CILA-ORTAK PART-LEFT / B1-F1d-OLD] a cut-short "<stem>-<stamp>.sav" that a build before B1-F1d left behind is not the
// backup: the scan skips it and a whole copy is made; a whole earlier backup still counts ("once").
TEST(cilaortak_cut_short_old_backup_is_not_taken_as_the_backup) {
  test::Scratch dir("cilaortak-oldpart");
  const fs::path save = dir.dir / "saves" / "blt2_slot0.sav";
  const fs::path bdir = save.parent_path() / "backup";
  fs::create_directories(bdir);
  std::string img(0x2000, '\0');
  for (size_t i = 0; i < img.size(); ++i) img[i] = char(i * 5 + 9);
  test::write_file(save, img);
  const fs::path cut = bdir / "blt2_slot0-20261001-000000.sav";
  const fs::path empty = bdir / "blt2_slot0-20261002-000000.sav";
  test::write_file(cut, img.substr(0, 4096));
  test::write_file(empty, "");
  std::string path, err;
  bool made = false;
  CHECK(session::v22::backup_save_once(test::S(save), &path, &made, &err));
  CHECK(made);   // a real copy was made: neither the short nor the empty file stood as the backup
  CHECK(path != cut.string() && path != empty.string());
  CHECK_EQ(test::read_file(fs::path(path)), img);
  CHECK_EQ(test::read_file(cut).size(), size_t(4096));   // the old files are left alone
  CHECK(fs::exists(empty));
  // the next start: the whole copy is found, nothing new is made
  std::string path2;
  bool made2 = true;
  CHECK(session::v22::backup_save_once(test::S(save), &path2, &made2, &err));
  CHECK(!made2);
  CHECK_EQ(test::read_file(fs::path(path2)), img);
}

// ───────────────────────────── W3-V-5 / KI-S2-10: the automation port ─────────────────────────────

namespace {

#if !defined(_WIN32)
int c2_free_port() {
  const int s = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = 0;
  socklen_t n = sizeof a;
  int port = 0;
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && getsockname(s, reinterpret_cast<sockaddr*>(&a), &n) == 0)
    port = ntohs(a.sin_port);
  close(s);
  return port;
}

int c2_connect(int port) {
  const int c = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(uint16_t(port));
  if (connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    close(c);
    return -1;
  }
  return c;
}

std::vector<std::shared_ptr<host::DebugPort::Request>> c2_wait_request(host::DebugPort& dp) {
  std::vector<std::shared_ptr<host::DebugPort::Request>> rq;
  for (int i = 0; i < 400 && rq.empty(); ++i) {
    rq = dp.take();
    if (rq.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return rq;
}

// the open sockets of this process whose local port is `port`, with their close-on-exec flag
std::vector<bool> c2_sockets_on(int port) {
  std::vector<bool> out;
  for (int fd = 3; fd < 4096; ++fd) {
    sockaddr_in a{};
    socklen_t n = sizeof a;
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n) != 0 || a.sin_family != AF_INET || ntohs(a.sin_port) != port) continue;
    out.push_back((fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
  }
  return out;
}
#endif

}  // namespace

TEST(cila2_debug_port_sockets_are_close_on_exec) {
#if !defined(_WIN32)
  host::DebugPort dp;
  const int port = c2_free_port();
  std::string err;
  CHECK(port > 0 && dp.start(port, &err));
  const int c = c2_connect(port);
  CHECK(c >= 0);
  const char req[] = "state\n";
  CHECK(send(c, req, sizeof req - 1, 0) == ssize_t(sizeof req - 1));
  auto rq = c2_wait_request(dp);   // the client was accepted: its server-side socket exists
  CHECK_EQ(rq.size(), size_t(1));
  const std::vector<bool> socks = c2_sockets_on(port);   // the listener and the accepted client
  CHECK(socks.size() >= 2);
  CHECK(std::all_of(socks.begin(), socks.end(), [](bool cloexec) { return cloexec; }));
  for (auto& r : rq) r->answer("{\"ok\":true}");
  close(c);
  dp.stop();
#endif
}

// [CILA-TOOLS KI-2] the peer is a PROCESS that sends a request and never reads, then is killed (SIGKILL) while the port is
// blocked in a large send(): the kernel resets the connection mid-write. Raw syscalls only in the child (threads exist).
TEST(cila2_debug_port_survives_a_peer_process_killed_mid_write) {
#if !defined(_WIN32)
  host::DebugPort dp;
  const int port = c2_free_port();
  std::string err;
  CHECK(port > 0 && dp.start(port, &err));
  for (int round = 0; round < 3; ++round) {
    const pid_t peer = fork();
    if (peer == 0) {
      const int c = socket(AF_INET, SOCK_STREAM, 0);
      sockaddr_in a{};
      a.sin_family = AF_INET;
      a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      a.sin_port = htons(uint16_t(port));
      if (c < 0 || connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) _exit(2);
      const char req[] = "state\n";
      if (send(c, req, sizeof req - 1, 0) != ssize_t(sizeof req - 1)) _exit(3);
      for (;;) pause();   // never reads
    }
    CHECK(peer > 0);
    if (peer <= 0) break;
    auto rq = c2_wait_request(dp);
    CHECK_EQ(rq.size(), size_t(1));
    // 4 MB: more than the socket buffers hold, so the port's send() blocks mid-write while the peer sleeps
    for (auto& r : rq) r->answer(std::string(size_t(4) << 20, 'x'));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    kill(peer, SIGKILL);
    int st = 0;
    CHECK_EQ(waitpid(peer, &st, 0), peer);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
  }
  // this process is still alive (SIGPIPE would have ended it) and the port still serves
  const int c = c2_connect(port);
  CHECK(c >= 0);
  if (c >= 0) {
    const char req[] = "ping\n";
    CHECK(send(c, req, sizeof req - 1, 0) == ssize_t(sizeof req - 1));
    auto rq = c2_wait_request(dp);
    CHECK_EQ(rq.size(), size_t(1));
    for (auto& r : rq) r->answer("{\"ok\":true}");
    std::string got;
    char buf[256];
    for (int i = 0; i < 100 && got.find('\n') == std::string::npos; ++i) {
      const ssize_t n = recv(c, buf, sizeof buf, 0);
      if (n <= 0) break;
      got.append(buf, size_t(n));
    }
    CHECK_EQ(got, std::string("{\"ok\":true}\n"));
    close(c);
  }
  dp.stop();
#endif
}

TEST(cila2_debug_port_survives_a_client_that_leaves_mid_reply) {
#if !defined(_WIN32)
  host::DebugPort dp;
  const int port = c2_free_port();
  std::string err;
  CHECK(port > 0 && dp.start(port, &err));
  for (int round = 0; round < 3; ++round) {
    const int c = c2_connect(port);
    CHECK(c >= 0);
    if (c < 0) break;
    const char req[] = "state\n";
    CHECK(send(c, req, sizeof req - 1, 0) == ssize_t(sizeof req - 1));
    auto rq = c2_wait_request(dp);
    CHECK_EQ(rq.size(), size_t(1));
    linger lg{1, 0};   // the client goes away with a reset before it reads the reply
    setsockopt(c, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
    close(c);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    // 4 MB: the port's send() fails part way (EPIPE / ECONNRESET); before CILA2 that SIGPIPE ended the process
    for (auto& r : rq) r->answer(std::string(size_t(4) << 20, 'x'));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
  }
  // still alive and still serving
  const int c = c2_connect(port);
  CHECK(c >= 0);
  if (c >= 0) {
    const char req[] = "ping\n";
    CHECK(send(c, req, sizeof req - 1, 0) == ssize_t(sizeof req - 1));
    auto rq = c2_wait_request(dp);
    CHECK_EQ(rq.size(), size_t(1));
    for (auto& r : rq) r->answer("{\"ok\":true}");
    std::string got;
    char buf[256];
    for (int i = 0; i < 100 && got.find('\n') == std::string::npos; ++i) {
      const ssize_t n = recv(c, buf, sizeof buf, 0);
      if (n <= 0) break;
      got.append(buf, size_t(n));
    }
    CHECK_EQ(got, std::string("{\"ok\":true}\n"));
    close(c);
  }
  dp.stop();
#endif
}
