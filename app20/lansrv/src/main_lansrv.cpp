// app20/lansrv/src/main_lansrv.cpp -- blt2-lansrv: the C++ LAN server as a desktop program (ruling 69 F4,
// plan §3 F4 "Builds"; docs/V3_LANSRV.md commit 4).
//
// It takes blt2-server's LAN command line, so the app's relay child can start it unchanged
// (BLT2_SERVER_BIN=blt2-lansrv: `--mode lan --port P --idle-exit-secs N --pidfile F --party on [--advertise-ip IP]`)
// and the desktop gates can compare the two servers. The shipped LAN server stays the Rust child.
//   * accepted and used: [PORT] --mode lan --bind --port --no-lobby --advertise-ip --idle-exit-secs --pidfile
//     --run-secs --log --t-drop-ms --k1 --k1-drop-ms --l --l-max --l-policy --l-first-step --l-spike-filter --party
//     --hostmig --lcap --slow-mark --match-summary --hostmig-min-live --set-redundancy --ds-recovery --hold-assoc --hello-burst --hello-rate
//     --dev-room (repeatable)
//     --dev-secret --dev-stations, the v3 abuse limits, BLT2_K1 / BLT2_PARTY / BLT2_HOSTMIG (the flag wins);
//   * defaults of a TEST build (blt2-server without live-release): K1 on, party on, hostmig on (min live 2);
//   * accepted for compatibility, no effect in the LAN subset: --strict (the relay never panics, R-2) --tick-log
//     --stats-interval, --l-adapt off / --l-raise off, --evlog off;
//   * --stats-json PATH [--stats-interval S]: the relay snapshot in blt2-server's JSON shape (netprobe --server-stats);
//   * V3-VOICE (ruling 71; docs/V3_LANSRV.md §17), as blt2-server: --voice on|off (or BLT2_VOICE=1|0; the flag wins;
//     default on), --voice-member-kbps (64, 16..512), --voice-speakers (7, 1..8; 3.6 H-095, was 4; v3.1 VOICE8: also --voice-talkers,
//     which wins), --voice-room-kbps (3584 at the 7 default talkers, 64..2^20; without it 512 per talker above 4, never below 2048), --voice-global-kbps
//     (32768, 64..2^24), 60 datagrams/s per member, the HELLO limit of
//     --hello-burst/--hello-rate, --voice-stats-json PATH every --stats-interval;
//   * 3.6 C-LAN-GEC (relay_late.cpp), as blt2-server: --late-fill on|off (default off; B15 late fill),
//     --late-margin-ms N (-5, clamped -50..50), --late-stale N (30, 1..60), --late-rtt-k K (2, 0..4); --late-log v1|v2
//     is accepted with no effect (the records are the event log's, not in the LAN subset);
//   * 3.7 Y-LANESIT (relay_slow.h), as blt2-server: --slow-mark-subst HOT,SEVERE (10,60; 1 <= HOT <= SEVERE <= 600);
//   * 3.7 X-ARAC: --event-log PATH is accepted with no effect and says so on stderr (the desktop app passes it to its LAN
//     child, which may be this program in a test; this server writes no event log);
//   * refused (not in the LAN subset): --mode dedicated, --l-adapt round|live, --sim, --rtt-trace, --stats-log,
//     --evlog stdout.
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "auto_l.h"
#include "relay_core.h"
#include "replay_rec.h"   // 3.7 P-YEREL-LANSRV
#include "server.h"
#include "voice_shell.h"

using namespace lansrv;

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

class Args {
 public:
  explicit Args(std::vector<std::string> items) : items_(std::move(items)), used_(items_.size(), false) {}
  std::optional<std::string> get(const std::string& key) {
    std::optional<std::string> out;
    const std::string eq = key + "=";
    for (size_t i = 0; i < items_.size(); ++i) {
      if (items_[i] == key && i + 1 < items_.size()) {
        used_[i] = used_[i + 1] = true;
        out = items_[i + 1];
      } else if (items_[i].compare(0, eq.size(), eq) == 0) {
        used_[i] = true;
        out = items_[i].substr(eq.size());
      }
    }
    return out;
  }
  std::vector<std::string> get_all(const std::string& key) {
    std::vector<std::string> out;
    const std::string eq = key + "=";
    for (size_t i = 0; i < items_.size(); ++i) {
      if (items_[i] == key && i + 1 < items_.size()) {
        used_[i] = used_[i + 1] = true;
        out.push_back(items_[i + 1]);
        ++i;
      } else if (items_[i].compare(0, eq.size(), eq) == 0) {
        used_[i] = true;
        out.push_back(items_[i].substr(eq.size()));
      }
    }
    return out;
  }
  bool has(const std::string& flag) {
    bool f = false;
    for (size_t i = 0; i < items_.size(); ++i)
      if (items_[i] == flag) used_[i] = f = true;
    return f;
  }
  std::vector<std::string> unused() const {
    std::vector<std::string> u;
    for (size_t i = 0; i < items_.size(); ++i)
      if (!used_[i]) u.push_back(items_[i]);
    return u;
  }

 private:
  std::vector<std::string> items_;
  std::vector<bool> used_;
};

[[noreturn]] void usage() {
  std::fprintf(stderr,
               "usage: blt2-lansrv [PORT] [--mode lan] [--bind IP] [--port N] [--no-lobby] [--advertise-ip IP]\n"
               "       [--idle-exit-secs S] [--pidfile PATH] [--run-secs S] [--log] [--t-drop-ms N]\n"
               "       [--l 2|auto|N<=9] [--l-max 2..9 (5)] [--l-policy session|legacy] [--l-first-step 0..3] [--l-first-steady-ms N (12)]\n"
               "       [--l-spike-filter on|off (on)]\n"
               "       [--k1 on|off] [--k1-drop-ms N] [--party on|off] [--hostmig on|off] [--hostmig-min-live N (2)]\n"
               "       [--seat-map on|off (on)] [--bets on|off (on)] [--slow-mark on|off (off)] [--match-summary on|off (on)]\n"
               "       [--host-leave-closes on|off (off; 3.5 SW-ODA: the room closes when the server device's own member leaves)]\n"
               "       [--rejoin on|off (off)] [--takeover on|off (off; needs --rejoin on)]\n"
               "       [--seed on|off (= --rejoin; 3.6 DURUM-ROLE: the round-start state from the match parent to a newcomer; needs --rejoin on)]\n"
               "       [--replays on|off (off; 3.7 P-YEREL-LANSRV: the LAN matches recorded for the host's upload; needs --rejoin on)]\n"
               "       [--replay-dir PATH] [--replay-days N (90)] [--replay-max-mb N (2048)] [--replay-max-files N (10000)]\n"
               "       [--replay-points on|off (off; 3.7 Y-NOKTA: the round points beside each recording, <id>.b5p; needs --replays on)]\n"
               "       [--bind-secs N (40; 3.6 A-BAGLANAMAYAN: a started match drops a seat whose relay session is not up after N s; 0 = off)]\n"
               "       [--late-fill on|off (off)] [--late-margin-ms N (-5)] [--late-stale N (30)] [--late-rtt-k K (2)]\n"
               "       [--slow-mark-subst HOT,SEVERE (10,60)]\n"
               "       [--set-redundancy 1..4] [--ds-recovery fast|legacy] [--hold-assoc N] [--hello-burst F] [--hello-rate F]\n"
               "       [--dev-room NAME]... [--dev-secret TEXT] [--dev-stations N] [--version]\n"
               "       voice: [--voice on|off] [--voice-member-kbps N] [--voice-talkers|--voice-speakers N (7, 1..8)]\n"
               "       [--voice-room-kbps N]\n"
               "       [--voice-global-kbps N] [--voice-stats-json PATH]\n"
               "       v3 abuse limits as blt2-server (--max-conns, --req-burst, ... --rate-limit-loopback)\n"
               "       blt2-server's LAN command line; the C++ LAN server of ruling 69 F4 (docs/V3_LANSRV.md)\n");
  std::exit(2);
}

[[noreturn]] void refuse(const std::string& what) {
  std::fprintf(stderr, "[blt2-lansrv] %s is not in the LAN subset of this server\n", what.c_str());
  std::exit(2);
}

double num(Args& a, const std::string& key, double d) {
  auto v = a.get(key);
  if (!v) return d;
  char* end = nullptr;
  const double x = std::strtod(v->c_str(), &end);
  if (!end || *end != 0 || v->empty()) {
    std::fprintf(stderr, "bad value for %s: %s\n", key.c_str(), v->c_str());
    std::exit(2);
  }
  return x;
}

uint64_t unum(Args& a, const std::string& key, uint64_t d) {
  auto v = a.get(key);
  if (!v) return d;
  char* end = nullptr;
  const unsigned long long x = std::strtoull(v->c_str(), &end, 10);
  if (!end || *end != 0 || v->empty() || (*v)[0] == '-') {
    std::fprintf(stderr, "bad value for %s: %s\n", key.c_str(), v->c_str());
    std::exit(2);
  }
  return x;
}

int64_t inum(Args& a, const std::string& key, int64_t d) {
  auto v = a.get(key);
  if (!v) return d;
  char* end = nullptr;
  const long long x = std::strtoll(v->c_str(), &end, 10);
  if (!end || *end != 0 || v->empty()) {
    std::fprintf(stderr, "bad value for %s: %s\n", key.c_str(), v->c_str());
    std::exit(2);
  }
  return x;
}

template <class T>
T clampv(T v, T lo, T hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

std::optional<bool> on_off(Args& a, const std::string& key) {
  auto v = a.get(key);
  if (!v) return std::nullopt;
  if (*v == "on") return true;
  if (*v == "off") return false;
  usage();
}

std::optional<bool> env_on_off(const char* name) {
  const char* e = std::getenv(name);
  if (!e) return std::nullopt;
  if (!std::strcmp(e, "1") || !std::strcmp(e, "on")) return true;
  if (!std::strcmp(e, "0") || !std::strcmp(e, "off")) return false;
  return std::nullopt;
}

}  // namespace

int main(int argc, char** argv) {
  Args args(std::vector<std::string>(argv + 1, argv + argc));
  if (args.has("--help") || args.has("-h")) usage();
  if (args.has("--version") || args.has("-V")) {
    // VERS-R2 (CILA-SRV): the wire protocol is the one of the Rust blt2-server of the same tree (its lobby lines and relay
    // are byte-identical to the stored vectors); no release number here that would go stale at the next release
    std::printf("blt2-lansrv 0.7 (C++ LAN server, ruling 69 F4 stage 5 commits 1-7, voice hub of ruling 71; same "
                "protocol as the blt2-server of this tree)\n");
    return 0;
  }
  const std::string mode = args.get("--mode").value_or("lan");
  if (mode == "dedicated") refuse("--mode dedicated");
  if (mode != "lan") usage();

  ServerOptions so;
  LobbyConfig& lc = so.lobby_cfg;
  RelayConfig rc;  // RelayConfig::lan() of a TEST build
  AutoLConfig& lcfg = rc.autol;
  lcfg.async_l = true;  // server.rs: automatic L in the background worker
  bool k1 = true;  // TEST builds (relay::K1_DEFAULT without live-release)
  if (auto e = env_on_off("BLT2_K1")) k1 = *e;
  if (auto f = on_off(args, "--k1")) k1 = *f;
  const uint64_t k1_drop_ms = clampv<uint64_t>(unum(args, "--k1-drop-ms", K1_DROP_US / 1000), 500, 60000);
  so.t_drop_us = unum(args, "--t-drop-ms", 5000) * 1000;
  bool party = true;  // PARTY_DEFAULT in TEST builds
  if (auto e = env_on_off("BLT2_PARTY")) party = *e;
  if (auto f = on_off(args, "--party")) party = *f;
  bool host_leave_closes = false;   // 3.5 SW-ODA: the in-process servers (Switch, Android) run it on; this child does not unless told
  if (auto f = on_off(args, "--host-leave-closes")) host_leave_closes = *f;
  bool hostmig = true;  // F2: on in TEST builds (relay::HOSTMIG_DEFAULT without live-release; D3 lifted by commit 5)
  if (auto e = env_on_off("BLT2_HOSTMIG")) hostmig = *e;
  if (auto f = on_off(args, "--hostmig")) hostmig = *f;
  const size_t min_live = clampv<uint64_t>(unum(args, "--hostmig-min-live", HOSTMIG_MIN_LIVE), 1, 7);
  bool seat_map = true;  // v3.1 NAME-SEAT: the slot -> aid map for the lobby (blt2-server --seat-map, default on)
  if (auto f = on_off(args, "--seat-map")) seat_map = *f;
  bool bets = true;  // v3.1 B13: the dead players' bets in the lobby (blt2-server --bets, default on)
  if (auto f = on_off(args, "--bets")) bets = *f;
  bool lcap = true;  // v3.1 LCAP + B10: rooms created with l_max get their own ceiling (blt2-server --lcap, default on)
  if (auto f = on_off(args, "--lcap")) lcap = *f;
  // 3.5 LANSRV-OZET: the end-of-match summary (blt2-server --match-summary, default on) and the slow-player mark
  // (blt2-server --slow-mark, default off): relay_slow.h
  bool match_summary = true;
  if (auto f = on_off(args, "--match-summary")) match_summary = *f;
  bool slow_mark = false;
  if (auto f = on_off(args, "--slow-mark")) slow_mark = *f;
  // 3.5 LANSRV-PAR (blt2-server --rejoin, REJOIN-LAN): the match return in a LAN room; `--rejoin on` alone switches the
  // set store on (a LAN room is never watchable: SpectateRoom answers SPECT_OFF); default off as blt2-server in LAN
  // mode. `--spectate on` alone is refused there, as blt2-server.
  bool rejoin = false;
  if (auto f = on_off(args, "--rejoin")) rejoin = *f;
  bool spectate = rejoin;
  if (auto f = on_off(args, "--spectate")) {
    if (*f && !rejoin) {
      std::fprintf(stderr, "--spectate is for --mode dedicated only (a LAN server takes --rejoin on alone)\n");
      return 2;
    }
    spectate = *f;
  }
  if (rejoin && !spectate) spectate = true;
  // 3.5 BOT-2 (blt2-server --takeover, BOT-1): a newcomer takes a computer player's seat at a round start; default off as
  // blt2-server, needs `--rejoin on` (the set store and the returning stations' drive)
  bool takeover = false;
  if (auto f = on_off(args, "--takeover")) takeover = *f;
  if (takeover && !rejoin) {
    std::fprintf(stderr, "--takeover needs --rejoin on\n");
    return 2;
  }
  // 3.6 DURUM-LANSRV (blt2-server --seed, DURUM-ROLE): the round-start state on the spectator lane; needs `--rejoin on` (its
  // tickets are the returning stations' / newcomers')
  // [DURUM-YOLLAR] ruling 288: the default follows --rejoin (on exactly when the return is on), as blt2-server
  bool seed_on = rejoin;
  if (auto f = on_off(args, "--seed")) seed_on = *f;
  if (seed_on && !rejoin) {
    std::fprintf(stderr, "--seed needs --rejoin on\n");
    return 2;
  }
  // 3.7 P-YEREL-LANSRV (replay_store.rs flags, the LAN half of 3.7 P-YEREL): `--replays on --replay-dir PATH` records every
  // finished match of a LAN room with the return on, as the Rust LAN child does (relay_child.cpp passes the same line)
  std::optional<b5::StoreConfig> replay_cfg;
  bool replay_points = false;   // 3.7 Y-NOKTA
  {
    bool rep = false;
    if (auto v = args.get("--replays")) {
      if (*v == "on") {
        rep = true;
      } else if (*v != "off") {
        std::fprintf(stderr, "--replays on|off, not %s\n", v->c_str());
        return 2;
      }
    }
    const std::optional<std::string> dir = args.get("--replay-dir");
    const uint64_t days = unum(args, "--replay-days", b5::MAX_AGE_DAYS_DEFAULT);
    const uint64_t mb = unum(args, "--replay-max-mb", b5::MAX_BYTES_DEFAULT >> 20);
    const uint64_t files = unum(args, "--replay-max-files", b5::MAX_FILES_DEFAULT);
    if (rep) {
      if (!rejoin || !spectate) {
        std::fprintf(stderr, "--replays on needs --mode dedicated and --spectate on, or --mode lan and --rejoin on (B5-1: the "
                             "server records from the spectator store)\n");
        return 2;
      }
      if (!dir || dir->empty()) {
        std::fprintf(stderr, "--replays on needs --replay-dir PATH\n");
        return 2;
      }
      if (days == 0 || mb == 0 || files == 0) {
        std::fprintf(stderr, "--replay-days, --replay-max-mb and --replay-max-files must be at least 1\n");
        return 2;
      }
      b5::StoreConfig c;
      c.dir = *dir;
      c.max_age_days = std::min<uint64_t>(days, 36500);
      c.max_bytes = std::min<uint64_t>(mb, uint64_t(1) << 20) << 20;
      c.max_files = static_cast<size_t>(std::min<uint64_t>(files, 1000000));
      replay_cfg = c;
    }
    // 3.7 Y-LANESIT: the desktop LAN child's line carries `--replay-points on`; 3.7 Y-NOKTA (H-410): this server writes them
    // too, the same `<id>.b5p` as blt2-server (replay_points.h; relay vector relay_seed_points.txt)
    if (auto pv = args.get("--replay-points")) {
      if (*pv != "on" && *pv != "off") {
        std::fprintf(stderr, "--replay-points on|off, not %s\n", pv->c_str());
        return 2;
      }
      if (*pv == "on" && !rep) {
        std::fprintf(stderr, "--replay-points on needs --replays on\n");
        return 2;
      }
      replay_points = *pv == "on";
    }
  }
  std::string err;
  // ruling 92: --l-max defaults to 5 (83 ms) as in blt2-server; N stays limited to 2..9 (L_MAX, parse_l_policy)
  const uint32_t l_max = static_cast<uint32_t>(unum(args, "--l-max", L_AUTO_MAX_DEFAULT));
  if (!parse_l_policy(args.get("--l"), l_max, &lcfg.policy, &err)) {
    std::fprintf(stderr, "%s\n", err.c_str());
    return 2;
  }
  if (auto p = args.get("--l-policy")) {
    if (*p == "session") {
      lcfg.l_session = true;
    } else if (*p == "legacy") {
      lcfg.l_session = false;
    } else {
      usage();
    }
  }
  lcfg.l_first_step = static_cast<uint32_t>(std::min<uint64_t>(unum(args, "--l-first-step", 1), 3));
  lcfg.l_first_steady_ms = clampv<double>(num(args, "--l-first-steady-ms", lcfg.l_first_steady_ms), 0.0, 100.0);   // 3.7 N-GECIKME
  if (auto f = on_off(args, "--l-spike-filter")) lcfg.l_spike_filter = *f;   // v3.1 L9 (default on)
  if (auto v = args.get("--l-adapt")) {
    if (*v != "off") refuse("--l-adapt " + *v);
  }
  if (auto v = args.get("--l-raise")) {
    if (*v == "on") refuse("--l-raise on");
    if (*v != "off") usage();
  }
  if (auto v = args.get("--evlog")) {
    if (*v == "stdout") refuse("--evlog stdout");
    if (*v != "off") usage();
  }
  for (const char* k : {"--sim", "--rtt-trace", "--stats-log"})
    if (args.get(k)) refuse(k);
  // [3.7 X-ARAC] the desktop app asks its LAN child for an event log (O-025); this server has none and runs without it
  if (args.get("--event-log")) std::fprintf(stderr, "blt2-lansrv: --event-log has no effect (no event log in the LAN subset)\n");
  // V3-VOICE (env, then the flag; default on), caps clamped as blt2-server's
  bool voice_on = true;
  if (auto e = env_on_off("BLT2_VOICE")) voice_on = *e;
  if (auto f = on_off(args, "--voice")) voice_on = *f;
  VoiceShellConfig vcfg;
  vcfg.hub.max_speakers = static_cast<uint8_t>(kDefaultVoiceTalkers);   // [3.6 H-095] 7 unless a flag says otherwise (hub.rs server_default)
  vcfg.hub.member_kbps = static_cast<uint32_t>(clampv<uint64_t>(unum(args, "--voice-member-kbps", vcfg.hub.member_kbps), 16, 512));
  vcfg.hub.max_speakers = static_cast<uint8_t>(clampv<uint64_t>(unum(args, "--voice-speakers", vcfg.hub.max_speakers), 1, 8));
  // v3.1 VOICE8, as blt2-server: --voice-talkers is the same cap (it wins); without --voice-room-kbps the room's egress
  // cap follows it (room_kbps_for_speakers: 2048 up to 4 talkers, 512 per talker above)
  vcfg.hub.max_speakers = static_cast<uint8_t>(clampv<uint64_t>(unum(args, "--voice-talkers", vcfg.hub.max_speakers), 1, 8));
  vcfg.hub.room_kbps = room_kbps_for_speakers(vcfg.hub.max_speakers);
  vcfg.hub.room_kbps = static_cast<uint32_t>(clampv<uint64_t>(unum(args, "--voice-room-kbps", vcfg.hub.room_kbps), 64, 1u << 20));
  vcfg.hub.global_kbps =
      static_cast<uint32_t>(clampv<uint64_t>(unum(args, "--voice-global-kbps", vcfg.hub.global_kbps), 64, 1u << 24));
  const std::optional<std::string> voice_stats_json = args.get("--voice-stats-json");
  // the relay snapshot as JSON every --stats-interval seconds (blt2-server's shape; netprobe --server-stats)
  const std::optional<std::string> stats_json = args.get("--stats-json");
  const double stats_interval = num(args, "--stats-interval", 5.0);
  const std::vector<std::string> dev_rooms = args.get_all("--dev-room");
  const std::optional<std::string> dev_secret = args.get("--dev-secret");
  const uint64_t dev_stations = unum(args, "--dev-stations", 8);
  rc.set_redundancy = clampv<uint64_t>(unum(args, "--set-redundancy", rc.set_redundancy), 1, 4);
  if (auto v = args.get("--ds-recovery")) {
    if (*v == "legacy") {
      // M8 before: no fill, no gap resend, backoff up to 8x (A/B tests)
      rc.set_fill = false;
      rc.ds_gap_kick_us = 0;
      rc.ds_backoff_max_shift = 3;
    } else if (*v != "fast") {
      usage();
    }
  }
  rc.assoc_batch = std::min<uint64_t>(unum(args, "--hold-assoc", 0), 7);
  // accepted for compatibility, no effect here
  for (const char* k : {"--tick-log", "--l-adapt-up", "--l-adapt-calm", "--l-adapt-calm-bursts",
                        "--rtt-trace-max-mb", "--event-log-max-mb", "--event-log-keep"})
    (void)args.get(k);
  (void)args.has("--strict");  // R-2: the relay keeps its sequencers non-strict (a violation halts, nothing panics)
  so.log = args.has("--log");
  so.bind_ip = args.get("--bind").value_or("0.0.0.0");
  std::optional<uint16_t> port_flag;
  if (auto p = args.get("--port")) port_flag = static_cast<uint16_t>(std::atoi(p->c_str()));
  so.lobby = !args.has("--no-lobby");
  if (auto r = args.get("--run-secs")) so.run_secs = std::atof(r->c_str());
  if (auto r = args.get("--idle-exit-secs")) {
    const double v = std::atof(r->c_str());
    if (v > 0) so.idle_exit_s = v;
  }
  so.pidfile = args.get("--pidfile");
  if (auto a = args.get("--advertise-ip")) {
    so.advertise_ip = *a;
    so.advertise_given = true;
  } else {
    so.advertise_ip = net::detect_local_ip().value_or("127.0.0.1");
  }
  // v3 abuse limits (blt2-server limit_flags)
  auto rate = [&](const char* key, double d) {
    const double v = num(args, key, d);
    if (!(v >= 0) || v != v) {
      std::fprintf(stderr, "bad value for %s\n", key);
      std::exit(2);
    }
    return v;
  };
  lc.mode = 0;
  lc.local_ip = so.advertise_ip;
  lc.party = party;
  lc.hostmig = hostmig;
  lc.host_leave_closes = host_leave_closes;
  lc.bind_secs = clampv<uint64_t>(unum(args, "--bind-secs", lc.bind_secs), 0, 600);   // 3.6 A-BAGLANAMAYAN (H-110)
  // v3.1 LCAP: a room's ceiling never exceeds this server's --l-max; a fixed --l has none (blt2-server)
  lc.bets = bets;
  lc.spectate = spectate;   // 3.5 LANSRV-PAR: the lobby's RejoinRoom and the return keys follow the relay's flags
  lc.rejoin = rejoin;
  lc.takeover = takeover;   // 3.5 BOT-2: the lobby's takeover registrations follow the relay's flag
  lc.seed = seed_on;        // 3.6 DURUM-LANSRV: the lobby's SeedHost / JoinAnswer follow the relay's flag
  lc.replay_points = seed_on && replay_points;   // 3.7 Y-NOKTA: a SeedHost answer says `points`
  lc.lcap = lcap && !lcfg.policy.fixed;
  lc.l_max_bound = lcfg.policy.max;
  lc.suspend_us = so.t_drop_us;  // one pause threshold for the IO shell and the lobby's heartbeat
  lc.max_conns = clampv<uint64_t>(unum(args, "--max-conns", lc.max_conns), 1, 65536);
  lc.max_conns_per_ip = clampv<uint64_t>(unum(args, "--max-conns-per-ip", lc.max_conns_per_ip), 1, 65536);
  lc.req_burst = rate("--req-burst", lc.req_burst);
  lc.req_per_s = rate("--req-rate", lc.req_per_s);
  lc.max_rooms = clampv<uint64_t>(unum(args, "--max-rooms", lc.max_rooms), 1, 4096);
  lc.max_rooms_per_ip = clampv<uint64_t>(unum(args, "--max-rooms-per-ip", lc.max_rooms_per_ip), 1, 4096);
  lc.max_players_per_ip = clampv<uint64_t>(unum(args, "--max-players-per-ip", lc.max_players_per_ip), 1, 32768);
  lc.create_burst = rate("--create-burst", lc.create_burst);
  lc.create_per_s = rate("--create-rate", lc.create_per_s);
  lc.join_burst = rate("--join-burst", lc.join_burst);
  lc.join_per_s = rate("--join-rate", lc.join_per_s);
  lc.chat_burst = rate("--chat-burst", lc.chat_burst);
  lc.chat_per_s = rate("--chat-rate", lc.chat_per_s);
  lc.strike_limit = static_cast<uint32_t>(unum(args, "--strike-limit", lc.strike_limit));
  lc.strike_window_secs = clampv<uint64_t>(unum(args, "--strike-window-secs", lc.strike_window_secs), 1, 86400);
  lc.ban_secs = clampv<uint64_t>(unum(args, "--ban-secs", lc.ban_secs), 1, 86400);
  if (args.has("--rate-limit-loopback")) lc.rate_exempt_loopback = false;
  if (lc.req_burst <= 0.0) {
    lc.req_burst = 1e12;
    lc.req_per_s = 1e12;
  }
  rc.hello_burst = std::max(rate("--hello-burst", rc.hello_burst), 1.0);
  rc.hello_per_s = rate("--hello-rate", rc.hello_per_s);
  // v3 integration (blt2-server): the voice HELLO path of the same port obeys the same per-source HELLO limit
  vcfg.hub.hello_burst = rc.hello_burst;
  vcfg.hub.hello_per_s = rc.hello_per_s;
  if (voice_on) so.voice = vcfg;
  // 3.6 C-LAN-GEC (blt2-server: B15 late fill, the flag only; default off; the same clamps; read before the unknown-argument check)
  if (auto f = on_off(args, "--late-fill")) rc.late_fill = *f;
  rc.late_margin_us = clampv<int64_t>(inum(args, "--late-margin-ms", rc.late_margin_us / 1000), -50, 50) * 1000;
  rc.late_stale = clampv<uint64_t>(unum(args, "--late-stale", rc.late_stale), 1, 60);
  rc.late_rtt_k = clampv<double>(num(args, "--late-rtt-k", rc.late_rtt_k), 0.0, 4.0);
  if (auto v = args.get("--late-log")) {
    if (*v != "v1" && *v != "v2") usage();
  }
  // 3.7 Y-LANESIT (blt2-server NET-L B9-3): the slow mark's "replaced" rule, hot / severe substitutes per window (10,60)
  if (auto v = args.get("--slow-mark-subst")) {
    const size_t comma = v->find(',');
    const std::string hs = comma == std::string::npos ? std::string() : v->substr(0, comma);
    const std::string ss = comma == std::string::npos ? std::string() : v->substr(comma + 1);
    auto digits = [](const std::string& t) {
      return !t.empty() && t.size() <= 6 && std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    if (!digits(hs) || !digits(ss)) usage();
    const uint64_t h = std::strtoull(hs.c_str(), nullptr, 10), sv = std::strtoull(ss.c_str(), nullptr, 10);
    if (h < 1 || sv < h || sv > 600) usage();
    rc.slow_mark_subst_hot = h;
    rc.slow_mark_subst_severe = sv;
  }
  std::vector<std::string> positional, rest;
  for (const auto& u : args.unused()) (u.compare(0, 2, "--") == 0 ? rest : positional).push_back(u);
  if (!rest.empty()) {
    std::fprintf(stderr, "unknown arguments:");
    for (const auto& r : rest) std::fprintf(stderr, " %s", r.c_str());
    std::fprintf(stderr, "\n");
    usage();
  }
  so.port = port_flag ? *port_flag
                      : (!positional.empty() ? static_cast<uint16_t>(std::atoi(positional[0].c_str())) : DEFAULT_LOBBY_PORT);
  so.discovery = true;

  rc.t_drop_us = so.t_drop_us;
  rc.k1_statue = k1;
  rc.k1_drop_us = k1_drop_ms * 1000;
  rc.party = party;
  rc.host_statue = hostmig;
  rc.host_statue_min_live = min_live;
  rc.seat_map = seat_map;
  rc.match_summary = match_summary && !lcfg.policy.fixed;   // lcap::recommend needs an automatic policy (relay_lcap.rs)
  rc.slow_mark = slow_mark;
  rc.spectate = spectate;   // 3.5 LANSRV-PAR
  rc.rejoin = rejoin;
  rc.takeover = takeover;   // 3.5 BOT-2
  rc.seed = seed_on;        // 3.6 DURUM-LANSRV
  rc.log = so.log;
  auto relay = std::make_unique<Relay>(rc);
  // netprobe's dev rooms (blt2-server --dev-room): tickets from the dev secret, slot 0 the parent; host migration
  // follows the relay's flag
  for (const auto& name : dev_rooms) {
    if (!dev_secret) {
      std::fprintf(stderr, "--dev-room needs --dev-secret\n");
      return 2;
    }
    std::vector<RelayMember> members;
    for (uint8_t s = 0; s < std::min<uint64_t>(dev_stations, 8); ++s)
      members.push_back(RelayMember{wmnet::Ticket::dev(*dev_secret, name, s), s,
                                    s == 0 ? wmnet::role::PARENT : wmnet::role::CHILD});
    const uint32_t id = relay->open_room_cfg(1, name, members, UINT64_MAX / 4, true);
    std::fprintf(stderr, "[blt2-lansrv] dev room '%s' -> relay room %u\n", name.c_str(), id);
  }
  Relay* relay_ptr = relay.get();
  // 3.7 P-YEREL-LANSRV: the writer outlives the server (declared first: destroyed last, after the rooms' last captures)
  std::unique_ptr<b5::Writer> replay_writer;
  if (replay_cfg) {
    std::string re;
    auto store = b5::Store::open(*replay_cfg, &re, b5::unix_now());
    if (!store) {
      std::fprintf(stderr, "[blt2-lansrv] --replay-dir acilamadi: %s\n", re.c_str());
      return 1;
    }
    const auto u = store->usage();
    std::printf("[blt2-lansrv] replays=on dir=%s (%zu files, %llu KiB; at most %zu files / %llu MiB / %llu days)\n",
                replay_cfg->dir.c_str(), u.first, static_cast<unsigned long long>(u.second >> 10), replay_cfg->max_files,
                static_cast<unsigned long long>(replay_cfg->max_bytes >> 20),
                static_cast<unsigned long long>(replay_cfg->max_age_days));
    replay_writer = std::make_unique<b5::Writer>(std::move(store), nullptr, [](const std::string& l) {
      std::fprintf(stderr, "%s\n", l.c_str());
      std::fflush(stderr);
    });
    b5::Writer* w = replay_writer.get();
    relay_ptr->replays_sink([w](b5::Capture&& cap) { return w->offer(std::move(cap)); }, [w]() { return w->queued_bytes(); });
    relay_ptr->replays_enable(true);
    if (replay_points) {   // 3.7 Y-NOKTA
      relay_ptr->replay_points_sink([w](b5::PointMsg&& m) { return w->offer_point(std::move(m)); });
      relay_ptr->replay_points_enable(true);
      std::printf("[blt2-lansrv] replay points=on (<id>.b5p beside each recording)\n");
    }
  }
  Server server(so, std::move(relay));
  auto write_json = [](const std::string& path, const std::string& j) {
    const std::string tmp = path + ".tmp";
    if (FILE* f = std::fopen(tmp.c_str(), "wb")) {
      std::fwrite(j.data(), 1, j.size(), f);
      std::fclose(f);
      std::rename(tmp.c_str(), path.c_str());
    }
  };
  const std::optional<std::string> voice_json = voice_on ? voice_stats_json : std::nullopt;
  if (stats_json || voice_json) {
    Server* srv = &server;
    server.set_periodic(
        [relay_ptr, srv, stats_json, voice_json, write_json](uint64_t) {
          if (stats_json) write_json(*stats_json, relay_ptr->snapshot_json());
          if (voice_json) {
            if (auto v = srv->voice_snapshot()) write_json(*voice_json, v->json());
          }
        },
        static_cast<uint64_t>(std::max(stats_interval, 0.05) * 1e6));
  }
  if (!server.open(&err)) {
    std::fprintf(stderr, "[blt2-lansrv] %s\n", err.c_str());
    return 1;
  }
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
#if !defined(_WIN32)
  std::signal(SIGHUP, on_signal);
  std::signal(SIGPIPE, SIG_IGN);
#endif
  const std::string voice_desc = voice_on ? "on(member " + std::to_string(vcfg.hub.member_kbps) + " kbps, " +
                                                 std::to_string(vcfg.hub.max_speakers) + " speakers, room " +
                                                 std::to_string(vcfg.hub.room_kbps) + " kbps)"
                                           : std::string("off");
  std::printf("[blt2-lansrv] mode=lan lobby=%s relay=udp %s:%u advertise=%s t_drop=%llums L=%s k1=%s k1_drop=%llums "
              "party=%s hostmig=%s voice=%s\n",
              so.lobby ? ("tcp " + so.bind_ip + ":" + std::to_string(so.port)).c_str() : "off", so.bind_ip.c_str(),
              unsigned(so.port), server.advertise_ip().c_str(), static_cast<unsigned long long>(so.t_drop_us / 1000),
              lcfg.policy.debug().c_str(), k1 ? "on" : "off", static_cast<unsigned long long>(k1_drop_ms),
              party ? "on" : "off", hostmig ? ("on(min live " + std::to_string(min_live) + ")").c_str() : "off",
              voice_desc.c_str());
  std::printf("[blt2-lansrv] limits: %s\n", lc.limits_line().c_str());
  if (seed_on) {
    std::printf("[blt2-lansrv] seed=on (DURUM-ROLE: the round-start state to newcomers; room %zu MiB, relay %zu MiB, sync cap %llu s)\n",
                seed::SEED_ROOM_MAX >> 20, seed::SEED_RELAY_MAX_LAN >> 20,
                static_cast<unsigned long long>(seed::SYNC_CAP_US / 1000000));
  }
  {   // SEC-2: as blt2-server's lobby_key line (a LAN server's key is made per run)
    const auto pubs = server.channel().publics();
    std::printf("[blt2-lansrv] lobby_key=%s (per-run) proto=B2L/3 legacy=refused\n",
                pubs.empty() ? "NONE(no OS random source)" : blt2::app::lchan::fingerprint(pubs[0]).c_str());
  }
  std::fflush(stdout);
  server.run(g_stop);
  const ServerStats& st = server.stats();
  std::printf("[blt2-lansrv] done: requests=%llu accepted=%llu refused=%llu strikes=%llu udp_rx=%llu discovery=%llu "
              "voice_dropped=%llu suspensions=%llu rooms_moved=%llu\n",
              (unsigned long long)st.requests, (unsigned long long)st.tcp_accepted, (unsigned long long)st.tcp_refused,
              (unsigned long long)st.strikes, (unsigned long long)st.udp_rx, (unsigned long long)st.discovery_replies,
              (unsigned long long)st.voice_dropped, (unsigned long long)st.suspensions, (unsigned long long)st.rooms_moved);
  if (auto vs = server.voice_snapshot()) {
    const VoiceCounters& c = vs->counters;
    std::printf("[blt2-lansrv] voice: sessions_created=%llu frames_in=%llu frames_fwd=%llu drops member=%llu "
                "speaker=%llu room=%llu queue=%llu bad_tag=%llu budget=%llu cpu_ms=%.1f\n",
                (unsigned long long)c.sessions_created, (unsigned long long)c.frames_in, (unsigned long long)c.frames_fwd,
                (unsigned long long)c.drop_member_cap, (unsigned long long)c.drop_speaker_cap,
                (unsigned long long)c.drop_room_cap, (unsigned long long)c.drop_queue_full,
                (unsigned long long)c.drop_bad_tag, (unsigned long long)vs->drop_send_budget,
                double(vs->proc_ns_total) / 1e6);
    if (voice_json) write_json(*voice_json, vs->json());
  }
  return 0;
}
