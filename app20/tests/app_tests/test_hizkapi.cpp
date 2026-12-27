// app20/tests/app_tests/test_hizkapi.cpp -- [3.5 HIZ-KAPI] the device speed test and the server gate (docs/v35/HIZ-KAPI.md; rulings 200, 201):
// the threshold and the statistics, the stored record and its key, the gate decision, the settings keys, the lobby wire (CreateRoom /
// JoinRoom "speed", byte for byte), the generated input scripts, and the app's rules against mock services: a server room needs a
// pass (the card, no request sent), a LAN room only warns, a pass opens both, a console is exempt, the server's SPEED_GATE answer opens
// the card, the test's report is stored per build and device, a cancel stores nothing. Offline.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/json.h"
#include "app/speedtest.h"
#include "test_main.h"
#include "test_util.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define HDEFPORT "26700"
#else
#define HDEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace st = blt2::app::speedtest;

namespace {

class HPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os_ = Os::MacOs;
  std::string copied;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string& s) override { copied = s; }
  std::string display_path(const std::string& p) const override { return p; }
};

class HLobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  bool private_flag = false;
  std::optional<std::string> code;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string& addr, const std::string&, const std::string&) override {
    calls.push_back(std::string("create ") + (private_flag ? "private " : "public ") + addr);
  }
  void join_room(const std::string& addr, const std::string& room, const std::string&) override {
    calls.push_back("join " + addr + " " + room + (code ? " code=" + *code : std::string(" nocode")));
    code.reset();   // the real client consumes it
  }
  void leave(bool sync) override {
    calls.push_back(sync ? "leave sync" : "leave");
    snap.reset();
  }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_room_private(bool on) override { private_flag = on; }
  void set_join_code(const std::optional<std::string>& c) override { code = c; }
  void set_speed(const std::optional<bool>& s) override { speed = s; }
  std::optional<bool> speed;
  void kick_seat(int slot) override { calls.push_back("kick " + std::to_string(slot)); }
  bool busy(const std::string& tag) const override { return tag == "join" && join_busy; }
  bool join_busy = false;
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  void seat(int my_slot, std::vector<std::pair<int, bool>> players, std::optional<std::string> join_code = std::nullopt) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" HDEFPORT;
    s.room_id = "ODA-7";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    s.room.join_code = join_code;
    for (auto& [slot, host] : players) {
      LobbyPlayer p;
      p.slot = slot;
      p.name = "P" + std::to_string(slot);
      p.is_host = host;
      s.room.players.push_back(p);
    }
    snap = s;
  }
  void push(LobbyEvent::Kind k, const std::string& job = "", ProblemCode pc = ProblemCode::Other, const std::string& detail = "") {
    LobbyEvent e;
    e.kind = k;
    e.job = job;
    e.problem = pc;
    e.server_addr = "127.0.0.1:" HDEFPORT;
    e.detail = detail;
    pending.push_back(e);
  }
};

class HLan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};


const std::string kLan = "127.0.0.1:" HDEFPORT;
const std::string kInet = "203.0.113.7:" HDEFPORT;
const char* const kDevice = "mac/8c/16g/jit";

struct HRig {
  test::Scratch dir;
  HPlatform plat;
  HLobby lobby;
  HLan lan;
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  explicit HRig(const std::string& name, bool supported = true, bool gate = true, const char* result = nullptr, Os os = Os::MacOs) : dir(name) {
    plat.os_ = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    env["BLT2_INTERNET_SERVER"] = kInet;
    if (result != nullptr) env["BLT2_SPEED_RESULT"] = result;
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.version = "3.5";
    cfg.short_identity = "abcd1234";
    cfg.speed_supported = supported;
    cfg.speed_gate = gate;
    cfg.speed_device = kDevice;
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayse"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  bool has_call(const std::string& c) const { return std::find(lobby.calls.begin(), lobby.calls.end(), c) != lobby.calls.end(); }
  bool any_call_with(const std::string& s) const {
    for (const auto& c : lobby.calls)
      if (c.find(s) != std::string::npos) return true;
    return false;
  }
};

st::Result result_of(std::vector<float> ms, int attempts = 1) {
  st::Result r;
  r.st = st::compute_stats(ms);
  r.verdict = st::judge(r.st);
  r.attempts = attempts;
  return r;
}

}  // namespace

TEST(hizkapi_threshold_is_in_one_place_and_the_boundaries_are_exact) {
  CHECK(st::kPassMinFps == 120.0 && st::kPassMaxP99Ms == 16.7 && st::kWindowFrames == 720);
  // ruling 208: 720 frames at 8.33 ms = 120.05 fps, p99 8.33: a pass; 8.34 ms = 119.9 fps: a fail; the old 80 fps line (12.5 ms) now fails
  CHECK(st::judge(st::compute_stats(std::vector<float>(720, 8.33f))) == st::Verdict::Pass);
  CHECK(st::judge(st::compute_stats(std::vector<float>(720, 8.34f))) == st::Verdict::Fail);
  CHECK(st::judge(st::compute_stats(std::vector<float>(720, 12.5f))) == st::Verdict::Fail);
  // the average passes but 2 % of the frames are slow: p99 over 16.7 ms is a fail ("99 % of the frames under 16.7 ms")
  std::vector<float> v(720, 3.0f);
  for (int i = 0; i < 15; ++i) v[size_t(i) * 40] = 40.0f;   // 15 of 720 = 2.08 %
  CHECK(st::judge(st::compute_stats(v)) == st::Verdict::Fail);
  CHECK(st::compute_stats(v).fps > 120.0);
  // 1 % of the frames slow (7 of 720 = 0.97 %): the 99th percentile is still a fast frame: a pass
  std::vector<float> w(720, 3.0f);
  for (int i = 0; i < 7; ++i) w[size_t(i) * 90] = 40.0f;
  CHECK(st::judge(st::compute_stats(w)) == st::Verdict::Pass);
  // exactly 16.7 ms at p99 is not "under 16.7": a fail
  CHECK(st::judge(st::compute_stats(std::vector<float>(720, 16.7f))) == st::Verdict::Fail);
  // a window shorter than kMinValidFrames is INVALID, never a fail (the workload did not run)
  CHECK(st::judge(st::compute_stats(std::vector<float>(100, 3.0f))) == st::Verdict::Invalid);
  CHECK(st::judge(st::compute_stats({})) == st::Verdict::Invalid);
}

TEST(hizkapi_statistics_use_nearest_rank_percentiles) {
  std::vector<float> v;
  for (int i = 1; i <= 1000; ++i) v.push_back(float(i) * 0.01f);   // 0.01 .. 10.00 ms
  const st::Stats s = st::compute_stats(v);
  CHECK(s.frames == 1000);
  CHECK(std::fabs(s.p50_ms - 5.00) < 1e-3 && std::fabs(s.p99_ms - 9.90) < 1e-3 && std::fabs(s.p999_ms - 9.99) < 1e-3 && std::fabs(s.max_ms - 10.0) < 1e-3);
  CHECK(std::fabs(s.avg_ms - 5.005) < 1e-3 && std::fabs(s.fps - 1000.0 / 5.005) < 0.1);
  CHECK(s.over_167 == 0);
}

TEST(hizkapi_best_of_two_a_pass_wins_else_the_better_fail) {
  st::Result slow = result_of(std::vector<float>(720, 20.0f)), faster = result_of(std::vector<float>(720, 14.0f)), pass = result_of(std::vector<float>(720, 5.0f));
  CHECK(st::better(pass, slow) && !st::better(slow, pass));
  CHECK(st::better(faster, slow) && !st::better(slow, faster));
  st::Result bad;
  bad.verdict = st::Verdict::Invalid;
  CHECK(st::better(slow, bad));   // a real fail beats an invalid run
}

TEST(hizkapi_record_round_trips_and_an_invalid_run_stores_nothing) {
  const st::Result pass = result_of(std::vector<float>(720, 5.0f));
  const st::Record rec = st::record_of(pass, "3.5/abcd1234", kDevice, 1700000000);
  CHECK(rec.present && rec.verdict == st::Verdict::Pass && rec.key == "3.5/abcd1234" && rec.device == kDevice);
  st::Record back;
  CHECK(st::record_from_json(st::record_to_json(rec), &back));
  CHECK(back.present && back.verdict == st::Verdict::Pass && back.key == rec.key && back.device == rec.device && back.at_unix == 1700000000);
  CHECK(std::fabs(back.fps - 200.0) < 0.1);
  st::Result inv;
  inv.verdict = st::Verdict::Invalid;
  CHECK(!st::record_of(inv, "k", "d", 1).present);
  // malformed records read as "none"
  for (const char* bad : {"", "{}", "[]", "{\"key\":\"k\",\"device\":\"d\",\"verdict\":\"maybe\"}", "{\"key\":\"\",\"device\":\"d\",\"verdict\":\"pass\"}", "nonsense"}) {
    st::Record x;
    CHECK(!st::record_from_json(bad, &x));
  }
  CHECK_EQ(st::device_key("mac", 8, 16384, "jit"), std::string("mac/8c/16g/jit"));
  CHECK_EQ(st::device_key("android", 0, 0, "jit"), std::string("android/1c/1g/jit"));
}

TEST(hizkapi_a_pass_stored_under_an_older_threshold_is_not_trusted) {   // ruling 208: 80 -> 120
  // a pass of the 80 fps era: 95 fps (12.5 ms would have been a pass then), same build key and device
  st::Record old;
  old.present = true; old.key = "K"; old.device = "D"; old.verdict = st::Verdict::Pass; old.fps = 95.0; old.p99_ms = 11.0;
  CHECK(!st::record_passes(old));
  CHECK(!st::send_flag(true, old, "K", "D"));
  CHECK(st::gate_for(st::Room::Server, true, old, "K", "D").gate == st::Gate::Refuse && st::gate_for(st::Room::Server, true, old, "K", "D").why == st::Why::Failed);
  CHECK(st::gate_for(st::Room::Lan, true, old, "K", "D").gate == st::Gate::Warn);
  // the same pass with numbers that meet the new line is trusted, also through the JSON round trip (fps 1 decimal, p99 2 decimals)
  st::Record ok = old;
  ok.fps = 120.04; ok.p99_ms = 16.69;
  st::Record back;
  CHECK(st::record_from_json(st::record_to_json(ok), &back) && st::record_passes(back) && st::send_flag(true, back, "K", "D"));
  // just under the line, or a slow p99: not trusted; a pass with no numbers at all (a hand-edited file) is not trusted either
  ok.fps = 119.8;
  CHECK(!st::record_passes(ok));
  ok.fps = 130.0; ok.p99_ms = 16.8;
  CHECK(!st::record_passes(ok));
  ok.fps = 0; ok.p99_ms = 0;
  CHECK(!st::record_passes(ok));
  // a stored fail is never turned into a pass, and an absent record never passes
  st::Record fail = old;
  fail.verdict = st::Verdict::Fail; fail.fps = 500.0; fail.p99_ms = 1.0;
  CHECK(!st::record_passes(fail) && !st::record_passes(st::Record{}));
}

TEST(hizkapi_the_gate_decision_table) {
  const st::Record pass = st::record_of(result_of(std::vector<float>(720, 5.0f)), "K", "D", 1);
  const st::Record fail = st::record_of(result_of(std::vector<float>(720, 20.0f)), "K", "D", 1);
  const st::Record none;
  using R = st::Room;
  using G = st::Gate;
  using W = st::Why;
  auto g = [](R room, bool sup, const st::Record& rec, const char* key = "K", const char* dev = "D") { return st::gate_for(room, sup, rec, key, dev); };
  // a console (not supported): always allowed, no test
  for (const st::Record* rec : {&pass, &fail, &none})
    for (R room : {R::Lan, R::Server}) CHECK(g(room, false, *rec).gate == G::Allow && g(room, false, *rec).why == W::Exempt);
  // a current pass opens both
  CHECK(g(R::Server, true, pass).gate == G::Allow && g(R::Lan, true, pass).gate == G::Allow);
  // a current fail: the server refuses, the LAN warns
  CHECK(g(R::Server, true, fail).gate == G::Refuse && g(R::Server, true, fail).why == W::Failed);
  CHECK(g(R::Lan, true, fail).gate == G::Warn && g(R::Lan, true, fail).why == W::Failed);
  // never tested: the server refuses, the LAN warns
  CHECK(g(R::Server, true, none).gate == G::Refuse && g(R::Server, true, none).why == W::Missing);
  CHECK(g(R::Lan, true, none).gate == G::Warn && g(R::Lan, true, none).why == W::Missing);
  // another build or another device: stale (asked again), even after a pass
  CHECK(g(R::Server, true, pass, "K2").gate == G::Refuse && g(R::Server, true, pass, "K2").why == W::Stale);
  CHECK(g(R::Server, true, pass, "K", "D2").why == W::Stale && g(R::Lan, true, pass, "K", "D2").gate == G::Warn);
  // the flag a lobby request carries
  CHECK(st::send_flag(false, none, "K", "D"));      // a console sends true
  CHECK(st::send_flag(true, pass, "K", "D"));
  CHECK(!st::send_flag(true, fail, "K", "D") && !st::send_flag(true, none, "K", "D") && !st::send_flag(true, pass, "K2", "D"));
}

TEST(hizkapi_the_scripts_are_valid_deterministic_and_the_party_loop_is_closed) {
  const std::string p1 = st::p1_script(), party = st::party_script();
  CHECK_EQ(p1, st::p1_script());
  CHECK_EQ(party, st::party_script());
  // P1: "<frame> key <KEYS> <frames>", frames ascending inside the macro, every key name known to BLT2_KEY_SCRIPT
  std::istringstream in(p1);
  std::string line;
  size_t keys = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    unsigned long long f = 0;
    char word[16] = {0}, k[32] = {0};
    int n = 0;
    CHECK(std::sscanf(line.c_str(), "%llu %15s %31s %d", &f, word, k, &n) == 4);
    CHECK_EQ(std::string(word), std::string("key"));
    CHECK(n >= 1 && n <= 48);
    ++keys;
  }
  CHECK(keys > 30);
  CHECK(st::macro_end_frame() > 3000 && st::macro_end_frame() < 5000);
  // the party script: a loop and lines for players 2..8 only (P1 is the console)
  CHECK(party.find("\nloop 480\n") != std::string::npos);
  std::istringstream pin(party);
  int per_player[9] = {0};
  while (std::getline(pin, line)) {
    if (line.empty() || line[0] == '#' || line.compare(0, 4, "loop") == 0) continue;
    int tick = 0, pl = 0;
    char keysname[64] = {0};
    CHECK(std::sscanf(line.c_str(), "%d %d %63s", &tick, &pl, keysname) == 3);
    CHECK(tick >= 0 && tick < 480 && pl >= 2 && pl <= 8);
    ++per_player[pl];
  }
  for (int pl = 2; pl <= 8; ++pl) CHECK(per_player[pl] >= 6);
  CHECK(per_player[0] == 0 && per_player[1] == 0);
}

TEST(hizkapi_the_lobby_lines_carry_speed_after_private_and_code_and_old_lines_are_unchanged) {
  ClientRequest c;
  c.kind = ClientRequest::Kind::CreateRoom;
  c.room_name = "R";
  c.player_name = "A";
  const std::string base = "{\"CreateRoom\":{\"room_name\":\"R\",\"player_name\":\"A\",\"client_ip_override\":null";
  CHECK_EQ(to_json_line(c), base + "}}");   // no speed: byte-identical to 3.1
  c.speed = true;
  CHECK_EQ(to_json_line(c), base + ",\"speed\":true}}");
  c.private_room = true;
  CHECK_EQ(to_json_line(c), base + ",\"private\":true,\"speed\":true}}");
  c.speed = false;
  CHECK_EQ(to_json_line(c), base + ",\"private\":true,\"speed\":false}}");
  ClientRequest j;
  j.kind = ClientRequest::Kind::JoinRoom;
  j.room_id = "ODA-001";
  j.player_name = "B";
  j.join_code = "ABC234";
  j.speed = true;
  CHECK_EQ(to_json_line(j), std::string("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"B\",\"client_ip_override\":null,\"code\":\"ABC234\",\"speed\":true}}"));
  ClientRequest back;
  std::string err;
  CHECK(parse_request(to_json_line(j), back, &err) && back.speed == std::optional<bool>(true) && back.join_code == std::optional<std::string>("ABC234"));
  CHECK(parse_request(to_json_line(c), back, &err) && back.speed == std::optional<bool>(false));
  // a non-boolean value reads as absent, never an error
  CHECK(parse_request("{\"JoinRoom\":{\"room_id\":\"a\",\"player_name\":\"b\",\"client_ip_override\":null,\"speed\":\"yes\"}}", back, &err));
  CHECK(!back.speed);
  // the server's refusal code maps to the speed problem
  CHECK(problem_from_lobby_error("x", std::optional<std::string>("SPEED_GATE")) == ProblemCode::SpeedGate);
}

TEST(hizkapi_settings_keep_the_verdict_only_once_set_and_read_garbage_as_none) {
  Settings s;
  std::string out = settings_to_json(s);
  CHECK(out.find("speed_result") == std::string::npos && out.find("speed_offered") == std::string::npos);   // a default file is unchanged
  s.speed = st::record_of(result_of(std::vector<float>(720, 5.0f)), "3.5/abcd1234", kDevice, 123);
  s.speed_offered = true;
  out = settings_to_json(s);
  CHECK(out.find("\"speed_result\"") != std::string::npos && out.find("\"speed_offered\": true") != std::string::npos);
  Settings back;
  std::string err;
  CHECK(settings_from_json(out, back, &err));
  CHECK(back.speed.present && back.speed.verdict == st::Verdict::Pass && back.speed.key == "3.5/abcd1234" && back.speed_offered);
  Settings bad;
  CHECK(settings_from_json("{\"speed_result\":{\"verdict\":\"pass\"},\"speed_offered\":\"x\"}", bad, &err));
  CHECK(!bad.speed.present && !bad.speed_offered);
}

TEST(hizkapi_a_server_room_needs_a_pass_a_lan_room_only_warns) {
  HRig r("hk-gate");   // supported, gate on, no verdict yet
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
  UiFrameInput in = r.m->snapshot();
  // the app does not refuse a server room itself: the request goes out with the honest flag, the relay decides
  CHECK(in.speed.stage == 0 && r.has_call("join " + kInet + " ODA-9 nocode") && r.lobby.speed == std::optional<bool>(false));
  // creating a server room: the same (the card opens only when the relay answers SPEED_GATE)
  r.m->apply(nav_action(AppState::Internet));
  r.m->post_command("inet_host");
  r.tick();
  CHECK(r.m->snapshot().speed.stage == 0 && r.any_call_with("create"));
  // a LAN room: a warning toast, and the request goes out
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-1", 0, -1, kLan));
  in = r.m->snapshot();
  CHECK(in.speed.stage == 0 && r.has_call("join " + kLan + " ODA-1 nocode"));
  CHECK(std::any_of(in.toasts.begin(), in.toasts.end(), [](const UiToast& t) { return t.kind == ToastKind::Warn; }));   // the warning
  CHECK(r.lobby.speed == std::optional<bool>(false));   // the flag the request carried: no pass
}

TEST(hizkapi_a_pass_opens_both_a_fail_closes_the_server_and_an_update_asks_again) {
  HRig p("hk-pass", true, true, "pass");
  p.m->apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
  CHECK(p.m->snapshot().speed.stage == 0 && p.has_call("join " + kInet + " ODA-9 nocode"));
  CHECK(p.lobby.speed == std::optional<bool>(true));
  HRig f("hk-fail", true, true, "fail");
  f.m->apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
  UiFrameInput in = f.m->snapshot();
  CHECK(in.speed.stage == 0 && f.has_call("join " + kInet + " ODA-9 nocode") && f.lobby.speed == std::optional<bool>(false));   // goes out; the relay refuses
  CHECK(in.speed.has_last && !in.speed.last_pass && std::fabs(in.speed.last_fps - 40.0f) < 0.1f);
  f.m->apply(make_action(UiActionKind::SpeedClose));
  f.m->apply(make_action(UiActionKind::JoinRoom, "ODA-1", 0, -1, kLan));   // LAN: warns, goes on
  CHECK(f.has_call("join " + kLan + " ODA-1 nocode"));
  // the settings file keeps the verdict for the build and the device: a new build reads it as stale
  {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (p.dir.dir / "data").u8string();
    env["BLT2_INTERNET_SERVER"] = kInet;
    AppConfig c2 = p.cfg;
    c2.env = test::env_of(env);
    c2.short_identity = "ffff0000";   // another build of the same version
    HLobby lob;
    HLan lan;
    AppServices svc;
    svc.platform = &p.plat;
    svc.lobby = &lob;
    svc.lan = &lan;
    AppMachine m2(c2, svc);
    m2.apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
    CHECK(m2.snapshot().speed.stage == 0 && !lob.calls.empty());
    CHECK(lob.speed == std::optional<bool>(false));   // an old pass does not carry over
    AppConfig c3 = p.cfg;   // the same build: still a pass
    c3.env = test::env_of(env);
    HLobby lob3;
    AppServices svc3 = svc;
    svc3.lobby = &lob3;
    AppMachine m3(c3, svc3);
    m3.apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
    CHECK(m3.snapshot().speed.stage == 0 && lob3.speed == std::optional<bool>(true));
  }
}

TEST(hizkapi_consoles_and_gate_off_runs_are_exempt_and_send_true) {
  HRig c("hk-console", false, true, nullptr, Os::Switch);   // not supported: no test, always allowed
  c.m->apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
  CHECK(c.m->snapshot().speed.stage == 0 && c.has_call("join " + kInet + " ODA-9 nocode") && c.lobby.speed == std::optional<bool>(true));
  c.m->apply(make_action(UiActionKind::SpeedAsk));
  CHECK(c.m->snapshot().speed.stage == 0);   // the test cannot even be opened there
  HRig off("hk-off", true, false);   // an automated TEST app (or BLT2_SPEED_GATE=0): no rules, the flag is true
  off.m->apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
  CHECK(off.m->snapshot().speed.stage == 0 && off.has_call("join " + kInet + " ODA-9 nocode") && off.lobby.speed == std::optional<bool>(true));
}

TEST(hizkapi_the_servers_refusal_opens_the_card_and_the_test_report_is_stored) {
  HRig r("hk-report", true, true, "pass");   // the app believes it passed; the server (an older verdict, a modified relay...) says no
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
  r.lobby.push(LobbyEvent::Kind::Failed, "join", ProblemCode::SpeedGate, "Cihaz hiz denemesini gecemedi");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.speed.stage == 1 && !in.problem);   // the speed card, not a problem card
  r.m->apply(make_action(UiActionKind::SpeedClose));
  // "Şimdi dene" asks the host for the job: the request carries a party session of 8 players on a throw-away save, never the player's save
  r.m->apply(make_action(UiActionKind::SpeedStart));
  AppRequests q = r.m->take_requests();
  CHECK(q.start_speedtest.has_value());
  if (q.start_speedtest) {
    const SpeedRequest& sr = *q.start_speedtest;
    CHECK(sr.cfg.kind == session::SessionKind::Party && sr.cfg.party_players == 8 && sr.attempts == st::kMaxAttempts);
    CHECK(sr.cfg.save_path.find("speedtest-tmp") != std::string::npos && sr.cfg.save_path.find("blt2_slot") == std::string::npos);
  }
  CHECK(r.m->snapshot().speed.stage == 2);
  r.m->apply(make_action(UiActionKind::SpeedStart));   // a second press while it runs starts nothing
  CHECK(!r.m->take_requests().start_speedtest.has_value());
  // the report: a fail is stored with the build and device, the card shows it
  SpeedReport rep;
  rep.state = SpeedReport::State::Running;
  rep.progress = 0.5;
  r.m->on_speedtest(rep);
  CHECK(r.m->snapshot().speed.stage == 2 && std::fabs(r.m->snapshot().speed.progress - 0.5f) < 1e-3f);
  rep.state = SpeedReport::State::Done;
  rep.result = result_of(std::vector<float>(720, 20.0f), 2);
  r.m->on_speedtest(rep);
  in = r.m->snapshot();
  CHECK(in.speed.stage == 4 && std::fabs(in.speed.fps - 50.0f) < 0.1f && in.speed.has_last && !in.speed.last_pass);
  CHECK(r.m->settings().speed.present && r.m->settings().speed.verdict == st::Verdict::Fail && r.m->settings().speed.key == "3.5/abcd1234");
  // "Tekrar dene" starts again; a pass is stored and opens the server rooms
  r.m->apply(make_action(UiActionKind::SpeedStart));
  CHECK(r.m->take_requests().start_speedtest.has_value());
  rep.state = SpeedReport::State::Done;
  rep.result = result_of(std::vector<float>(720, 5.0f), 1);
  r.m->on_speedtest(rep);
  CHECK(r.m->snapshot().speed.stage == 3 && r.m->settings().speed.verdict == st::Verdict::Pass);
  r.m->apply(make_action(UiActionKind::SpeedClose));
  r.lobby.calls.clear();
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-9", 0, -1, kInet));
  CHECK(r.has_call("join " + kInet + " ODA-9 nocode") && r.lobby.speed == std::optional<bool>(true));
  // the verdict survives a restart (the settings file), and a cancelled or invalid run stores nothing
  r.m->apply(make_action(UiActionKind::SpeedStart));   // cannot start inside a room: no request
  SpeedReport inv;
  inv.state = SpeedReport::State::Done;
  inv.result.verdict = st::Verdict::Invalid;
  r.m->on_speedtest(inv);
  CHECK(r.m->settings().speed.verdict == st::Verdict::Pass);
}

TEST(hizkapi_a_cancel_or_an_invalid_run_keeps_the_old_verdict) {
  HRig r("hk-cancel", true, true, "fail");
  r.m->apply(make_action(UiActionKind::SpeedAsk));
  CHECK(r.m->snapshot().speed.stage == 1);
  r.m->apply(make_action(UiActionKind::SpeedStart));
  CHECK(r.m->take_requests().start_speedtest.has_value());
  r.m->apply(make_action(UiActionKind::SpeedCancel));
  CHECK(r.m->take_requests().cancel_speedtest);
  SpeedReport rep;
  rep.state = SpeedReport::State::Cancelled;
  r.m->on_speedtest(rep);
  CHECK(r.m->snapshot().speed.stage == 0 && r.m->settings().speed.verdict == st::Verdict::Fail);
  // an invalid run: the card says it could not run, the stored verdict stays
  r.m->apply(make_action(UiActionKind::SpeedAsk));
  r.m->apply(make_action(UiActionKind::SpeedStart));
  (void)r.m->take_requests();
  rep.state = SpeedReport::State::Done;
  rep.result.verdict = st::Verdict::Invalid;
  rep.result.why = "the battle did not start";
  r.m->on_speedtest(rep);
  CHECK(r.m->snapshot().speed.stage == 5 && r.m->settings().speed.verdict == st::Verdict::Fail);
}

TEST(hizkapi_the_first_run_offer_comes_once_and_never_in_automation) {
  HRig a("hk-first");
  a.cfg.speed_first_run = true;
  {   // a machine with the first-run flag: the offer card on the first tick at Home, then never again
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (a.dir.dir / "data").u8string();
    AppConfig c = a.cfg;
    c.env = test::env_of(env);
    HLobby lob;
    HLan lan;
    AppServices svc;
    svc.platform = &a.plat;
    svc.lobby = &lob;
    svc.lan = &lan;
    {
      AppMachine m(c, svc);
      m.tick(1.0);
      m.tick(1.1);
      CHECK(m.snapshot().speed.stage == 1 && m.snapshot().speed.why == 0);
      m.apply(make_action(UiActionKind::SpeedClose));
      m.tick(2.0);
      CHECK(m.snapshot().speed.stage == 0);   // not asked again in this run
    }
    AppMachine again(c, svc);   // a restart: the offer was shown, the settings file knows
    again.tick(1.0);
    CHECK(again.snapshot().speed.stage == 0);
  }
  HRig q("hk-quiet");   // speed_first_run false (automation, tests): never offered by itself
  q.tick();
  q.tick();
  CHECK(q.m->snapshot().speed.stage == 0);
}
