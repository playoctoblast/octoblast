// app20/lansrv/tests/test_server.cpp -- ctest lansrv_server: the poll() IO shell on loopback (127.0.0.1:28430-28433, or
// $LANSRV_TEST_PORT_BASE+0..3 for parallel test tracks,
// docs/V3_LANSRV.md): lobby lines, an oversized line, a line ended by EOF, garbage, discovery, voice dropped,
// the per-source connection cap, and a suspension >= t_drop (sockets recreated; with --hostmig the host-migration
// rooms answer ROOM_MOVED, every other room stays).
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "chan_exchange.h"
#include "server.h"
#include "test_main.h"

using namespace lansrv;

#if !defined(_WIN32)
namespace {

// the test ports: LANSRV_TEST_PORT_BASE (default 28430) + k
uint16_t P(int k) {
  static const int base = [] {
    const char* e = std::getenv("LANSRV_TEST_PORT_BASE");
    const int v = e ? std::atoi(e) : 0;
    return v > 0 && v < 65500 ? v : 28430;
  }();
  return static_cast<uint16_t>(base + k);
}

int connect_tcp(uint16_t port) {
  int s = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(0x7F000001);
  timeval tv{3, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    ::close(s);
    return -1;
  }
  return s;
}

std::string read_all(int s) {
  std::string out;
  char b[4096];
  for (;;) {
    const ssize_t n = ::recv(s, b, sizeof b, 0);
    if (n <= 0) break;
    out.append(b, static_cast<size_t>(n));
  }
  return out;
}

// The bytes as they are (a 3.1 app's plaintext line, garbage).
std::string raw_exchange(uint16_t port, const std::string& bytes, bool shut_write = false) {
  int s = connect_tcp(port);
  if (s < 0) return "CONNECT FAILED";
  ::send(s, bytes.data(), bytes.size(), 0);
  if (shut_write) ::shutdown(s, SHUT_WR);
  std::string r = read_all(s);
  ::close(s);
  return r;
}

namespace lc = blt2::app::lchan;

std::string exchange(uint16_t port, const std::string& line, bool = false) { return lansrv_test::chan_exchange(port, line); }

std::string udp_ask(uint16_t port, const std::string& msg) {
  int u = ::socket(AF_INET, SOCK_DGRAM, 0);
  timeval tv{1, 0};
  setsockopt(u, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(0x7F000001);
  ::sendto(u, msg.data(), msg.size(), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
  char b[512];
  const ssize_t n = ::recv(u, b, sizeof b, 0);
  ::close(u);
  return n > 0 ? std::string(b, static_cast<size_t>(n)) : "";
}

struct Running {
  Server* srv;
  std::atomic<bool> stop{false};
  std::thread th;
  explicit Running(Server* s) : srv(s), th([this] { srv->run(stop); }) {}
  ~Running() {
    stop = true;
    th.join();
  }
};

ServerOptions opts(uint16_t port) {
  ServerOptions o;
  o.bind_ip = "127.0.0.1";
  o.port = port;
  o.advertise_ip = "127.0.0.1";
  o.advertise_given = true;
  o.lobby_cfg.local_ip = "127.0.0.1";
  return o;
}

}  // namespace

TEST(server, lobby_lines_discovery_and_limits) {
  Server srv(opts(P(0)), std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  Running run(&srv);
  CHECK_EQ(exchange(P(0), "\"ListRooms\"\n"), std::string("{\"RoomList\":{\"rooms\":[]}}\n"));
  // SEC-2 (deliberate change): the old vectors below are now the channel's. Inside the channel a garbage request is
  // still "Gecersiz istek." and an oversized one is refused by its frame header (ERR 6 = too large) instead of
  // "Istek cok uzun."; outside it, garbage is closed unanswered and a 3.1 line (also one ended by EOF) gets the refusal.
  CHECK_EQ(exchange(P(0), "nonsense\n"), std::string("{\"Error\":{\"message\":\"Gecersiz istek.\"}}\n"));
  CHECK_EQ(exchange(P(0), std::string(5000, 'x')), std::string("ERR 6"));
  CHECK_EQ(raw_exchange(P(0), "nonsense\n"), std::string(""));
  CHECK_EQ(raw_exchange(P(0), "\"ListRooms\"", true), lc::legacy_refusal("\"ListRooms\"", false) + "\n");
  CHECK_EQ(raw_exchange(P(0), "\"ListRooms\"\n"), lc::legacy_refusal("\"ListRooms\"", false) + "\n");
  CHECK_EQ(raw_exchange(P(0), "{\"CreateRoom\":{\"room_name\":\"T\",\"player_name\":\"A\",\"client_ip_override\":null}}\n"),
           std::string("{\"Error\":{\"message\":\"") + lc::kLegacyError + "\"}}\n");
  CHECK_EQ(srv.lobby().room_count(), size_t(0));   // the plaintext CreateRoom made nothing
  CHECK(srv.stats().legacy_refused >= 3);
  const std::string c = exchange(P(0), "{\"CreateRoom\":{\"room_name\":\"T\",\"player_name\":\"A\",\"client_ip_override\":null}}\n");
  CHECK(c.rfind("{\"JoinedRoom\":{\"assigned_slot\":0,", 0) == 0);
  CHECK_EQ(udp_ask(P(0), "BLT2_DISCOVER_V1"), std::string("BLT2_SERVER=127.0.0.1:" + std::to_string(P(0))));
  CHECK(udp_ask(P(0), "BLT2_DISCOVER_V2 abc").find("\"nonce\":\"abc\"") != std::string::npos);
  udp_ask(P(0), std::string("\xB2\x56voice", 7));  // V3-VOICE datagram: dropped unread
  udp_ask(P(0), std::string("\xB2\x57", 2));       // a (bad) B2W/2 datagram: to the relay core (the stub drops it)
  // the per-source connection cap (8): idle connections hold their slots, the 9th is closed unanswered
  std::vector<int> held;
  for (int k = 0; k < 8; ++k) held.push_back(connect_tcp(P(0)));
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  CHECK_EQ(exchange(P(0), "\"ListRooms\"\n"), std::string(""));
  for (int s : held) ::close(s);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  CHECK(exchange(P(0), "\"ListRooms\"\n").find("ODA-001") != std::string::npos);
  CHECK(srv.stats().voice_dropped >= 1);
  CHECK(srv.stats().tcp_refused >= 1);
}

// SEC1-06 (3.5): a LAN slot request needs the player token; the one a JoinedRoom reply carries.
static std::string token_of(const std::string& reply) {
  const std::string k = "\"player_token\":\"";
  const size_t p = reply.find(k);
  if (p == std::string::npos) return "";
  const size_t e = reply.find('"', p + k.size());
  return reply.substr(p + k.size(), e - p - k.size());
}

// Stage 2's rule (lobby.rs close_moved): a pause >= t_drop recreates the sockets and, with --hostmig, closes the LAN
// rooms with host migration (ROOM_MOVED); a capless T1 room stays, as blt2-server keeps it (V3_LANSRV R-8).
TEST(server, suspension_closes_hostmig_rooms_with_room_moved_and_recreates_sockets) {
  ServerOptions o = opts(P(1));
  o.lobby_cfg.hostmig = true;
  Server srv(o, std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  const std::string caps = ",\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":" + std::to_string(P(1)) + ",\"hostmig\":true}";
  std::string tok_b;
  {
    Running run(&srv);
    const std::string a = exchange(P(1), std::string("{\"CreateRoom\":{\"room_name\":\"T\",\"player_name\":\"A\","
                                                      "\"client_ip_override\":null") + caps + "}}\n");
    CHECK(a.find("ODA-001") != std::string::npos);
    const std::string b = exchange(P(1), "{\"CreateRoom\":{\"room_name\":\"U\",\"player_name\":\"B\",\"client_ip_override\":null}}\n");
    CHECK(b.find("ODA-002") != std::string::npos);
    tok_b = token_of(b);
  }
  srv.inject_gap(2000000);  // a short pause: a stall, the rooms stay
  srv.step(1);
  CHECK_EQ(srv.lobby().room_count(), size_t(2));
  srv.inject_gap(6000000);  // >= t_drop: the host-migration room moves, the T1 room stays
  srv.step(1);
  CHECK_EQ(srv.lobby().room_count(), size_t(1));
  CHECK_EQ(srv.stats().rooms_moved, uint64_t(1));
  CHECK_EQ(srv.stats().socket_recreations, uint64_t(1));
  Running run(&srv);
  const std::string p = exchange(P(1), "{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":0}}\n");
  CHECK(p.find("\"code\":\"ROOM_MOVED\"") != std::string::npos);
  CHECK(exchange(P(1), "{\"PollRoom\":{\"room_id\":\"ODA-002\",\"slot\":0,\"player_token\":\"" + tok_b + "\"}}\n")
            .find("\"RoomState\"") != std::string::npos);
  CHECK_EQ(udp_ask(P(1), "BLT2_DISCOVER_V1"), std::string("BLT2_SERVER=127.0.0.1:" + std::to_string(P(1))));
}

// --hostmig off (LobbyConfig's default): a pause >= t_drop recreates the sockets and closes nothing.
TEST(server, suspension_with_hostmig_off_keeps_every_room) {
  Server srv(opts(P(3)), std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  std::string tok_a;
  {
    Running run(&srv);
    const std::string a = exchange(P(3), "{\"CreateRoom\":{\"room_name\":\"T\",\"player_name\":\"A\",\"client_ip_override\":null,"
                                          "\"caps\":{\"parent\":true,\"lan_server\":true,\"hostmig\":true}}}\n");
    CHECK(a.find("ODA-001") != std::string::npos);
    CHECK(a.find("caps") == std::string::npos);
    tok_a = token_of(a);
  }
  srv.inject_gap(6000000);
  srv.step(1);
  CHECK_EQ(srv.lobby().room_count(), size_t(1));
  CHECK_EQ(srv.stats().rooms_moved, uint64_t(0));
  CHECK_EQ(srv.stats().socket_recreations, uint64_t(1));
  Running run(&srv);
  CHECK(exchange(P(3), "{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + tok_a + "\"}}\n")
            .find("\"RoomState\"") != std::string::npos);
}

TEST(server, idle_exit) {
  ServerOptions o = opts(P(2));
  o.idle_exit_s = 1.0;
  Server srv(o, std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  const auto t0 = std::chrono::steady_clock::now();
  std::atomic<bool> stop{false};
  srv.run(stop);  // returns by itself
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  CHECK(s >= 0.9 && s < 4.0);
}
#endif

// ---- stage 5 commit 7 (v3/lanhost, docs/V3_LANHOST.md): the in-process server of a hosting Switch ----
#include "inproc.h"

#include <fstream>
#include <sstream>

#if !defined(_WIN32)
// The app's LAN child line (relay_child.cpp) as blt2-lansrv reads it, built in-process: the TEST defaults.
TEST(server, inproc_config_is_the_app_child_line) {
  InProcSpec sp;
  sp.port = 26790;
  sp.advertise_ip = "192.168.1.50";
  sp.hostmig = "on";
  InProcConfig c = inproc_config(sp);
  LPolicy dflt;
  std::string err;
  // v3.1 LCAP (ruling 93): the child line's --l-max 9, the room's own ceiling below it (83 ms without a pick, ruling 92)
  CHECK(parse_l_policy(std::nullopt, L_MAX, &dflt, &err));
  CHECK_EQ(c.rc.autol.policy.debug(), dflt.debug());
  CHECK_EQ(c.rc.autol.policy.debug(), std::string("Auto { min: 2, max: 9, history_s: 60.0 }"));
  CHECK(c.so.lobby_cfg.lcap);
  CHECK_EQ(c.so.lobby_cfg.l_max_bound, uint32_t(9));
  CHECK(c.rc.autol.async_l);
  CHECK(c.rc.k1_statue && c.rc.host_statue && c.rc.party && c.so.lobby_cfg.hostmig && c.so.lobby_cfg.party);
  CHECK_EQ(c.rc.host_statue_min_live, size_t(HOSTMIG_MIN_LIVE));
  CHECK_EQ(c.so.t_drop_us, uint64_t(5000000));
  CHECK_EQ(c.so.lobby_cfg.suspend_us, uint64_t(5000000));
  CHECK_EQ(c.rc.t_drop_us, uint64_t(5000000));
  CHECK(c.so.idle_exit_s && *c.so.idle_exit_s == 60.0);
  CHECK(c.so.advertise_given && c.so.advertise_ip == "192.168.1.50" && c.so.lobby_cfg.local_ip == "192.168.1.50");
  CHECK(c.so.voice.has_value() && c.so.voice->queue_cap == VoiceShellConfig().queue_cap);
  CHECK_EQ(c.so.bind_ip, std::string("0.0.0.0"));
  CHECK_EQ(c.so.port, uint16_t(26790));
  // RelayConfig's own defaults stay (VPS sizes) without console_caps
  CHECK_EQ(c.rc.r_backlog_max, RelayConfig().r_backlog_max);
  CHECK_EQ(c.rc.hist_bytes_max, RelayConfig().hist_bytes_max);
  // 3.5 LANSRV-PAR (LOZ-K1): the slow-player mark and the match summary are on in-process, and the app's own LAN child
  // line (app20/app/relay_child.cpp, read as text: that file is not part of this build) starts the Rust child with the
  // same values: `--slow-mark on` (blt2-server default off) and no `--match-summary off` (default on)
  CHECK(c.rc.slow_mark);
  CHECK(c.rc.match_summary);
  // 3.5 LANSRV-PAR (RV-2): the match return is on in-process, as the app's LAN child (`--rejoin on` with BLT2_SPECTATE on)
  CHECK(c.rc.rejoin && c.rc.spectate && c.so.lobby_cfg.rejoin && c.so.lobby_cfg.spectate);
  // 3.6 C-LAN-GEC (P6, H-094): B15 late fill on in-process with the program defaults for margin and rtt k, as the app's
  // LAN child (`--late-fill on`, no margin / rtt-k flags) and the live server units. 3.7 Y-LANESIT (ruling 296): the
  // staleness cap 60 and the slow mark's substitute counts 60 / 300, as the live unit and the child
  // (`--slow-mark-subst 60,300 --late-stale 60`)
  CHECK(c.rc.late_fill);
  CHECK_EQ(c.rc.late_margin_us, RelayConfig().late_margin_us);
  CHECK_EQ(c.rc.late_stale, uint64_t(60));
  CHECK(c.rc.late_rtt_k == RelayConfig().late_rtt_k);
  CHECK_EQ(c.rc.slow_mark_subst_hot, uint64_t(60));
  CHECK_EQ(c.rc.slow_mark_subst_severe, uint64_t(300));
  CHECK_EQ(RelayConfig().late_stale, uint64_t(LATE_STALE_DEFAULT));   // the program defaults stay (blt2-lansrv, RelayConfig::lan())
  CHECK_EQ(RelayConfig().slow_mark_subst_hot, uint64_t(MARK_SUBST_HOT));
  CHECK_EQ(RelayConfig().slow_mark_subst_severe, uint64_t(MARK_SUBST_SEVERE));
  CHECK(!RelayConfig().late_fill);   // off by default (RelayConfig::lan(), blt2-lansrv without --late-fill)
  {
    std::ifstream f(std::string(LANSRV_APP20_DIR) + "/app/relay_child.cpp");
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string child = ss.str();
    CHECK(!child.empty());
    CHECK(child.find("{\"--slow-mark\", \"on\"}") != std::string::npos);
    CHECK(child.find("--match-summary") == std::string::npos);
    CHECK(child.find("{\"--l-max\", \"9\"}") != std::string::npos);   // the L bound compared above
    CHECK(child.find("{\"--rejoin\", \"on\"}") != std::string::npos);
    CHECK(child.find("{\"--late-fill\", \"on\"}") != std::string::npos);   // 3.6 C-LAN-GEC
    CHECK(child.find("--late-margin-ms") == std::string::npos && child.find("--late-rtt-k") == std::string::npos);
    // 3.7 Y-LANESIT: ruling 296's two values, the same as here
    CHECK(child.find("{\"--slow-mark-subst\", \"60,300\", \"--late-stale\", \"60\"}") != std::string::npos);
    // 3.5 BOT-2 (INT3-3): the child line passes `--takeover on` only with the match return and BLT2_TAKEOVER; the in-process
    // server follows InProcSpec::takeover the same way (off by default, as the app's switch)
    CHECK(child.find("if (opt.rejoin && opt.takeover)") != std::string::npos);
    CHECK(child.find("{\"--takeover\", \"on\"}") != std::string::npos);
  }
  CHECK(!c.rc.takeover && !c.so.lobby_cfg.takeover);
  {
    InProcSpec t = sp;
    t.takeover = true;
    InProcConfig ct = inproc_config(t);
    CHECK(ct.rc.takeover && ct.so.lobby_cfg.takeover && ct.rc.rejoin);
    t.rejoin = false;   // never without the match return (blt2-server: "--takeover needs --rejoin on")
    InProcConfig cn = inproc_config(t);
    CHECK(!cn.rc.takeover && !cn.so.lobby_cfg.takeover);
  }
  // --hostmig off: the relay and the lobby both off, K1 still on
  sp.hostmig = "off";
  c = inproc_config(sp);
  CHECK(!c.rc.host_statue && !c.so.lobby_cfg.hostmig && c.rc.k1_statue);
  // console caps (RR-4 / R5): smaller bounds and the voice sizes of VoiceShellConfig::switch_host()
  sp.hostmig = "";
  sp.console_caps = true;
  sp.advertise_ip = "127.0.0.1";  // loopback is never advertised: detected instead
  c = inproc_config(sp);
  CHECK(c.rc.host_statue);
  CHECK(!c.so.advertise_given);
  CHECK_EQ(c.rc.r_backlog_max, size_t(2048));
  CHECK_EQ(c.rc.r_backlog_max_bytes, size_t(1) << 20);
  CHECK_EQ(c.rc.hist_bytes_max, size_t(8) << 20);
  CHECK_EQ(c.rc.r_held_max, size_t(8) << 20);
  CHECK(c.so.voice && c.so.voice->queue_cap == 448 && c.so.voice->hub.max_sessions == 64);
  CHECK(!inproc_describe(c).empty());
  // [3.6 H-095] no talker count = kDefaultVoiceTalkers (7: the ONE default of every host type; 3.0/3.1 had 4 here and every
  // host passed 7 itself); 4 is the way back (the 3.0 sizes); 7 on a console: switch_host(7); 7 on the desk: the room cap only
  CHECK(kDefaultVoiceTalkers == 7);
  CHECK(c.so.voice->hub.max_speakers == 7 && c.so.voice->hub.room_kbps == 3584);
  CHECK(inproc_describe(c).find("7 talkers / 3584 kbps") != std::string::npos);
  sp.voice_talkers = 4;
  c = inproc_config(sp);
  CHECK(c.so.voice && c.so.voice->hub.max_speakers == 4 && c.so.voice->hub.room_kbps == 2048 && c.so.voice->queue_cap == 256);
  CHECK(inproc_describe(c).find("4 talkers / 2048 kbps") != std::string::npos);
  sp.voice_talkers = 7;
  c = inproc_config(sp);
  CHECK(c.so.voice && c.so.voice->hub.max_speakers == 7 && c.so.voice->hub.room_kbps == 3584 &&
        c.so.voice->queue_cap == 448 && c.so.voice->send_per_s == 2800.0);
  CHECK(inproc_describe(c).find("7 talkers / 3584 kbps") != std::string::npos);
  sp.console_caps = false;
  c = inproc_config(sp);
  CHECK(c.so.voice && c.so.voice->hub.max_speakers == 7 && c.so.voice->hub.room_kbps == 3584 &&
        c.so.voice->queue_cap == VoiceShellConfig().queue_cap && c.so.voice->send_per_s == 0.0);
}

// InProcServer on 127.0.0.1: the lobby answers, discovery answers, a reported suspension >= t_drop moves the
// host-migration room (ROOM_MOVED) and recreates the sockets, stop() frees the port; a port in use is refused.
TEST(server, inproc_server_lobby_suspension_stop) {
  std::atomic<int> started{0}, lines{0};
  InProcSpec sp;
  sp.port = P(4);
  sp.bind_ip = "127.0.0.1";
  sp.advertise_ip = "127.0.0.1";
  sp.hostmig = "on";
  sp.console_caps = true;
  sp.worker_thread_start = [&] { ++started; };
  std::atomic<int> cost_lines{0};
  sp.log = [&](const std::string& l) {
    ++lines;
    if (l.find("[blt2-lansrv] cost:") == 0) ++cost_lines;
  };
  sp.cost_log_s = 0.3;  // R-7: the cost line (only while datagrams arrive or the relay has sessions)
  InProcServer s;
  std::string err;
  CHECK(s.start(sp, {}, &err));
  CHECK(s.running());
  CHECK_EQ(exchange(P(4), "\"ListRooms\"\n"), std::string("{\"RoomList\":{\"rooms\":[]}}\n"));
  const std::string caps = ",\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":" + std::to_string(P(4)) + ",\"hostmig\":true}";
  CHECK(exchange(P(4), "{\"CreateRoom\":{\"room_name\":\"T\",\"player_name\":\"A\",\"client_ip_override\":null" + caps + "}}\n")
            .find("ODA-001") != std::string::npos);
  CHECK(udp_ask(P(4), "BLT2_DISCOVER_V2 n1").find("\"nonce\":\"n1\"") != std::string::npos);
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  CHECK(cost_lines.load() >= 1);  // the discovery datagram was received in the last interval
  CHECK(started.load() >= 1);  // the voice thread's first call went through the hook
  s.note_suspension(6000000);
  bool moved = false;
  for (int k = 0; k < 40 && !moved; ++k) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    moved = exchange(P(4), "{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":0}}\n").find("ROOM_MOVED") != std::string::npos;
  }
  CHECK(moved);
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));  // the loop copies its counters once per second
  CHECK(s.stats().external_pauses >= 1 && s.stats().socket_recreations >= 1 && s.stats().rooms_moved >= 1);
  CHECK(lines.load() >= 1);  // "loop paused ..." went to the log function, not stdout
  // a second server on the same port: refused with the relay child's words (PortInUse)
  InProcServer s2;
  std::string err2;
  CHECK(!s2.start(sp, {}, &err2));
  CHECK(err2.find("kullaniliyor") != std::string::npos);
  s.stop();
  CHECK(!s.running());
  CHECK_EQ(exchange(P(4), "\"ListRooms\"\n"), std::string("CONNECT FAILED"));
  // restart on the same port (the app's next "Oda Kur")
  CHECK(s.start(sp, {}, &err));
  CHECK_EQ(exchange(P(4), "\"ListRooms\"\n"), std::string("{\"RoomList\":{\"rooms\":[]}}\n"));
  s.stop();
}

// 3.7 Q-CILA1 LAN46: the host device's own member leaves its room (it closes at once) and the app stops the server 0.2 s later (hidden,
// ui/bg_policy.h): the stop keeps answering for the rest of the drain, so a member's next poll gets "Oda bulunamadi." (the RoomClosed
// card), not a dead socket (which sent the members into a 20 s re-home towards the gone host before the card).
TEST(server, inproc_stop_right_after_the_host_closed_its_room_still_answers) {
  InProcSpec sp;
  sp.port = P(4);
  sp.bind_ip = "127.0.0.1";
  sp.advertise_ip = "127.0.0.1";
  sp.hostmig = "on";
  sp.console_caps = true;
  sp.log = [](const std::string&) {};
  InProcServer s;
  std::string err;
  CHECK(s.start(sp, {}, &err));
  const std::string caps = ",\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":" + std::to_string(P(4)) + ",\"hostmig\":true}";
  const std::string t0 = token_of(exchange(P(4), "{\"CreateRoom\":{\"room_name\":\"T\",\"player_name\":\"A\",\"client_ip_override\":null" + caps + "}}\n"));
  const std::string t1 = token_of(exchange(P(4), "{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"B\",\"client_ip_override\":null" + caps + "}}\n"));
  CHECK(!t0.empty() && !t1.empty());
  CHECK(exchange(P(4), "{\"LeaveRoom\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}\n").find("LeftRoom") != std::string::npos);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const auto t_stop = std::chrono::steady_clock::now();
  std::thread stopper([&] { s.stop(); });
  std::this_thread::sleep_for(std::chrono::milliseconds(600));   // a member's poll after the stop began
  const std::string late = exchange(P(4), "{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}\n");
  CHECK_EQ(late, std::string("{\"Error\":{\"message\":\"Oda bulunamadi.\"}}\n"));
  stopper.join();
  const double held = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_stop).count();
  CHECK(held < 2.6);   // the drain counts from the close, not from the stop
  CHECK(!s.running());
  CHECK_EQ(exchange(P(4), "\"ListRooms\"\n"), std::string("CONNECT FAILED"));
  // alone in the room: nobody waits, the stop is at once
  CHECK(s.start(sp, {}, &err));
  const std::string u0 = token_of(exchange(P(4), "{\"CreateRoom\":{\"room_name\":\"T\",\"player_name\":\"A\",\"client_ip_override\":null" + caps + "}}\n"));
  CHECK(exchange(P(4), "{\"LeaveRoom\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + u0 + "\"}}\n").find("LeftRoom") != std::string::npos);
  const auto t2 = std::chrono::steady_clock::now();
  s.stop();
  CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t2).count() < 0.5);
}

// LS-6: a recreation that fails (the network still down) is retried every socket_retry_us until it works.
TEST(server, sockets_retried_after_a_failed_recreation) {
  ServerOptions o = opts(P(5));
  o.socket_retry_us = 200000;
  std::vector<std::string> log;
  o.log_fn = [&](const std::string& l) { log.push_back(l); };
  Server srv(o, std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  srv.inject_open_failures(2);
  srv.inject_gap(6000000);
  srv.step(1);
  CHECK(!srv.sockets_up());
  CHECK_EQ(srv.stats().socket_failures, uint64_t(1));
  for (int k = 0; k < 40 && !srv.sockets_up(); ++k) srv.step(20);  // empty poll set: the step sleeps, then retries
  CHECK(srv.sockets_up());
  CHECK_EQ(srv.stats().socket_failures, uint64_t(2));
  CHECK_EQ(srv.stats().socket_retries, uint64_t(2));
  CHECK_EQ(srv.stats().socket_recreations, uint64_t(1));
  bool saw_again = false;
  for (const auto& l : log) saw_again = saw_again || l.find("sockets open again") != std::string::npos;
  CHECK(saw_again);
  Running run(&srv);
  CHECK_EQ(exchange(P(5), "\"ListRooms\"\n"), std::string("{\"RoomList\":{\"rooms\":[]}}\n"));
}
// [3.5 CILA-SWNET NR-1] a socket layer that keeps failing (the new sockets fail as the old ones did) is not reopened at the speed
// of the loop: the first error reopens, a second one right after closes the sockets for socket_retry_us, then step() retries.
TEST(server, a_socket_layer_that_keeps_failing_is_backed_off) {
  ServerOptions o = opts(P(5));
  o.socket_retry_us = 300000;
  std::vector<std::string> log;
  o.log_fn = [&](const std::string& l) { log.push_back(l); };
  Server srv(o, std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  srv.inject_poll_errors(60);
  for (int k = 0; k < 60; ++k) srv.step(1);   // 60 hard errors, a few ms of wall clock: far inside one retry interval
  CHECK_EQ(srv.stats().socket_recreations, uint64_t(1));   // before the fix: one per error step
  CHECK_EQ(srv.stats().socket_backoffs, uint64_t(1));
  CHECK(!srv.sockets_up());
  bool saw_backoff = false;
  for (const auto& l : log) saw_backoff = saw_backoff || l.find("socket error again") != std::string::npos;
  CHECK(saw_backoff);
  for (int k = 0; k < 40 && !srv.sockets_up(); ++k) srv.step(20);   // the retry after socket_retry_us
  CHECK(srv.sockets_up());
  CHECK_EQ(srv.stats().socket_retries, uint64_t(1));
  Running run(&srv);
  CHECK_EQ(exchange(P(5), "\"ListRooms\"\n"), std::string("{\"RoomList\":{\"rooms\":[]}}\n"));
}
#endif
