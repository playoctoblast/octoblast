// app20/lansrv/src/inproc.cpp -- see inproc.h.
#include "inproc.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <thread>

#include "auto_l.h"
#include "replay_rec.h"
#include "voice_shell.h"

namespace lansrv {

InProcConfig inproc_config(const InProcSpec& spec) {
  // main_lansrv.cpp for `--mode lan --port P --idle-exit-secs N --party on [--advertise-ip IP] [--k1 on --hostmig X]`,
  // step by step (no environment: the app's own values are explicit)
  InProcConfig c;
  ServerOptions& so = c.so;
  LobbyConfig& lc = so.lobby_cfg;
  RelayConfig& rc = c.rc;
  AutoLConfig& lcfg = rc.autol;
  lcfg.async_l = true;  // server.rs: automatic L in the background worker
  c.k1 = true;          // TEST builds; `--k1 on` when the app passes hostmig
  c.hostmig = spec.hostmig != "off";
  so.t_drop_us = 5000 * 1000;  // --t-drop-ms default
  std::string err;
  LPolicy pol;
  // `--l` absent, `--l-max 9` (relay_child.cpp, v3.1 LCAP ruling 93): the room's creator picks the ceiling up to 150 ms;
  // a room without a pick keeps 83 ms (lobby lcap_room_ceiling: L_AUTO_MAX_DEFAULT = 5, ruling 92)
  if (parse_l_policy(std::nullopt, L_MAX, &pol, &err)) lcfg.policy = pol;
  // --l-policy session (default), --l-first-step 1 (default), --set-redundancy 4, --hold-assoc 0: RelayConfig defaults
  lcfg.on_worker_start = spec.worker_thread_start;
  so.log = false;
  so.bind_ip = spec.bind_ip.empty() ? "0.0.0.0" : spec.bind_ip;
  so.lobby = true;
  if (spec.idle_exit_s > 0) so.idle_exit_s = spec.idle_exit_s;
  if (!spec.advertise_ip.empty() && spec.advertise_ip != "127.0.0.1") {
    so.advertise_ip = spec.advertise_ip;  // relay_child.cpp passes --advertise-ip only for a real address
    so.advertise_given = true;
  } else {
    so.advertise_ip = net::detect_local_ip().value_or("127.0.0.1");
  }
  lc.mode = 0;
  lc.local_ip = so.advertise_ip;
  lc.party = spec.party;
  lc.hostmig = c.hostmig;
  lc.host_leave_closes = spec.host_leave_closes;   // 3.5 SW-ODA
  lc.lcap = true;              // v3.1 LCAP + B10 (blt2-server --lcap on)
  lc.bets = true;              // v3.1 B13 (blt2-server --bets on)
  lc.l_max_bound = L_MAX;      // the policy's max above
  lc.suspend_us = so.t_drop_us;  // one pause threshold for the IO shell and the lobby's heartbeat
  // the v3 abuse limits keep their defaults (the app passes none); req_burst > 0
  rc.hello_burst = std::max(rc.hello_burst, 1.0);
  VoiceShellConfig vcfg;
  // v3.1 VOICE8: the talker cap (0 = kDefaultVoiceTalkers, 7 since 3.6 H-095; 4 is the 3.0 line); the room cap follows it as in
  // blt2-lansrv without --voice-room-kbps
  const uint8_t talkers = static_cast<uint8_t>(std::clamp(spec.voice_talkers > 0 ? spec.voice_talkers : kDefaultVoiceTalkers, 1, 8));
  if (spec.console_caps) {
    vcfg = VoiceShellConfig::switch_host(talkers);  // R5 / RR-4 (V3_LANSRV.md §17.3)
  } else {
    vcfg.hub.max_speakers = talkers;
    vcfg.hub.room_kbps = room_kbps_for_speakers(talkers);
  }
  vcfg.hub.hello_burst = rc.hello_burst;
  vcfg.hub.hello_per_s = rc.hello_per_s;
  vcfg.on_thread_start = spec.worker_thread_start;
  if (spec.voice) so.voice = vcfg;
  so.port = spec.port;
  so.discovery = true;
  so.log_fn = spec.log;
  rc.t_drop_us = so.t_drop_us;
  rc.k1_statue = c.k1;
  rc.k1_drop_us = K1_DROP_US;
  rc.party = spec.party;
  rc.host_statue = c.hostmig;
  rc.host_statue_min_live = HOSTMIG_MIN_LIVE;
  rc.seat_map = true;   // v3.1 NAME-SEAT (blt2-server --seat-map, default on)
  // 3.5 LANSRV-OZET (LCAP-1, B9-1): a Switch-hosted room shows the slow-player mark and the end-of-match summary as a
  // server room does (the live units run --slow-mark on, ruling 151; --match-summary is on by default)
  rc.slow_mark = true;
  rc.match_summary = !lcfg.policy.fixed;
  // 3.5 LANSRV-PAR (RV-2, owner 23 Nov: one feature on every platform): the match return in a Switch-hosted room, as the
  // desktop app's LAN child (relay_child.cpp `--rejoin on` with BLT2_SPECTATE's default on, REJOIN-LAN). The keys need
  // the match parent's watch identity and engine (a host that sends none gets none: nothing changes for its room).
  rc.spectate = spec.rejoin;
  rc.rejoin = spec.rejoin;
  lc.spectate = spec.rejoin;
  lc.rejoin = spec.rejoin;
  // 3.5 BOT-2 (BOT-1, owner 23 Nov: one feature on every platform): a newcomer may take a computer seat in a Switch-hosted
  // room as in the desktop app's LAN child (relay_child.cpp `--takeover on` with BLT2_TAKEOVER and the match return)
  rc.takeover = spec.rejoin && spec.takeover;
  lc.takeover = rc.takeover;
  // 3.6 DURUM-LANSRV (DURUM-ROLE): the round-start state in a device-hosted room, as blt2-lansrv `--seed on`; off by default
  rc.seed = spec.rejoin && spec.seed;
  lc.seed = rc.seed;
  // 3.7 Y-NOKTA (YUKLENEN-TEKRAR-NOKTA, H-410): a recorded room keeps the round points as the desktop child's
  // `--replays on --replay-points on` (Y-LANESIT): its SeedHost answer says `points`, the match parent sends its replay points
  lc.replay_points = rc.seed && !spec.replay_dir.empty() && spec.replay_points;
  // 3.6 C-LAN-GEC (owner decision P6, H-094): B15 late fill in a device-hosted room, as the live server units
  // (`--late-fill on`, default margin / stale / rtt k) and the desktop app's LAN child (relay_child.cpp `--late-fill on`)
  rc.late_fill = true;
  // 3.7 Y-LANESIT (LAN-KARAR296, H-403): ruling 296's settings, as the live server unit (`--slow-mark-subst 60,300
  // --late-stale 60`) and the desktop app's LAN child (relay_child.cpp): the "replaced" rule of the slow mark counts 60 / 300
  // substitutes per window, and a silent member's last keys carry on for 60 sets (1 s) instead of 30
  rc.slow_mark_subst_hot = 60;
  rc.slow_mark_subst_severe = 300;
  rc.late_stale = 60;
  rc.log = so.log;
  if (spec.console_caps) {
    // RR-4 (V3_LANSRV.md §12.6, §16.3): the VPS-sized memory bounds shrunk for one console hosting one room of 8.
    // Evidence for the sizes: the largest R backlog seen is 330 records (~0.36 MB), an honest 8-player room's
    // automatic-L histories hold at most ~4 MiB, an honest 8-player outage holds ~3 MiB of R lanes. Above a bound the
    // relay acts as on the VPS (QUEUE_CAP for that member, the oldest history entry dropped), never differently.
    rc.r_backlog_max = 2048;
    rc.r_backlog_max_bytes = size_t(1) << 20;
    rc.hist_bytes_max = size_t(8) << 20;
    rc.r_held_max = size_t(8) << 20;
    lc.max_rooms = 8;   // a console hosts its own room (and a re-homed one); 8 rooms x 8 seats bound the sessions
    lc.max_conns = 32;  // short lobby connections (one request each)
  }
  return c;
}

std::string inproc_describe(const InProcConfig& c) {
  // v3.1 VOICE8: the talker cap and its room cap next to the voice sizes
  std::string voice = "off";
  if (c.so.voice) {
    voice = c.so.voice->queue_cap == VoiceShellConfig().queue_cap ? "on" : "on (console sizes)";
    voice += " " + std::to_string(c.so.voice->hub.max_speakers) + " talkers / " + std::to_string(c.so.voice->hub.room_kbps) +
             " kbps";
  }
  char b[704];
  // 3.7 Y-LANESIT: the return, the take, the state transfer and ruling 296's two values next to the rest (console logs show
  // what an LDN room runs: LDN-KATIL-DURUM, LAN-KARAR296)
  std::snprintf(b, sizeof b,
                "lobby tcp %s:%u, relay udp, advertise %s, t_drop %llu ms, L %s, k1 %s, party %s, hostmig %s (min live %zu), "
                "rejoin %s, take %s, seed %s, points %s, late fill %s (stale %llu), mark subst %llu/%llu, "
                "voice %s, idle exit %s, caps: backlog %zu rec / %zu KiB, hist %zu MiB, R held %zu MiB, rooms %zu",
                c.so.bind_ip.c_str(), unsigned(c.so.port), c.so.advertise_ip.c_str(),
                static_cast<unsigned long long>(c.so.t_drop_us / 1000), c.rc.autol.policy.debug().c_str(),
                c.rc.k1_statue ? "on" : "off", c.rc.party ? "on" : "off", c.rc.host_statue ? "on" : "off",
                c.rc.host_statue_min_live,
                c.rc.rejoin ? "on" : "off", c.rc.takeover ? "on" : "off", c.rc.seed ? "on" : "off",
                c.so.lobby_cfg.replay_points ? "on" : "off",   // 3.7 Y-CILA: the SeedHost answer's "points"
                c.rc.late_fill ? "on" : "off", static_cast<unsigned long long>(c.rc.late_stale),
                static_cast<unsigned long long>(c.rc.slow_mark_subst_hot),
                static_cast<unsigned long long>(c.rc.slow_mark_subst_severe),
                voice.c_str(),
                c.so.idle_exit_s ? (std::to_string(static_cast<int>(*c.so.idle_exit_s)) + " s").c_str() : "never",
                c.rc.r_backlog_max, c.rc.r_backlog_max_bytes / 1024, c.rc.hist_bytes_max >> 20, c.rc.r_held_max >> 20,
                c.so.lobby_cfg.max_rooms);
  return b;
}

struct InProcServer::StatsBox {
  std::mutex mu;
  ServerStats st;
};

InProcServer::InProcServer() = default;
InProcServer::~InProcServer() { stop(); }

bool InProcServer::start(const InProcSpec& spec, ThreadOps ops, std::string* err) {
  stop();
  InProcConfig c = inproc_config(spec);
  // 3.7 P-YEREL-LANSRV: the match recording (blt2-server --replays on in a LAN child); a folder that cannot be opened only
  // turns it off (the room still works; the line says why). 3.7 Y-CILA: the folder is created here, before the server, so
  // the lobby's SeedHost answer says "points" only when the recording really runs (Y-NOKTA REV-1); the stored files are
  // read on the writer's thread (P-YEREL-LANSRV KI-3: a slow SD card does not hold "Oda Kur").
  writer_.reset();
  std::unique_ptr<b5::Store> store;
  b5::StoreConfig scfg;
  std::function<void(const std::string&)> say = spec.log;
  if (!say) say = [](const std::string& l) {
    std::printf("%s\n", l.c_str());
    std::fflush(stdout);
  };
  if (!spec.replay_dir.empty() && c.rc.rejoin && c.rc.spectate) {
    scfg.dir = spec.replay_dir;
    scfg.max_age_days = std::clamp<uint64_t>(spec.replay_days, 1, 36500);
    scfg.max_bytes = std::clamp<uint64_t>(spec.replay_max_mb, 1, uint64_t(1) << 20) << 20;
    scfg.max_files = std::clamp<size_t>(spec.replay_max_files, 1, 1000000);
    std::string se;
    store = b5::Store::open_folder(scfg, &se);
    if (!store) say("[blt2-lansrv] replays=off (the folder could not be opened: " + se + ")");
  }
  if (!store) c.so.lobby_cfg.replay_points = false;   // Y-NOKTA REV-1: no recording, no points
  describe_ = inproc_describe(c);
  port_ = c.so.port;
  auto server = std::make_unique<Server>(c.so, std::make_unique<Relay>(c.rc));
  std::string e;
  errno = 0;
  if (!server->open(&e)) {
    // relay_child.cpp's words, so the app shows the same problem card (app_state.cpp: "kullan" -> PortInUse)
    if (err) {
      const std::string p = std::to_string(port_);
      *err = (e.find("in use") != std::string::npos || e.find("Address already") != std::string::npos ||
              e.find("WSA error 10048") != std::string::npos)
                 ? "Port " + p + " baska bir program tarafindan kullaniliyor / port " + p + " is in use: " + e
                 : "LAN sunucusu acilamadi / the LAN server could not start: " + e;
    }
    return false;
  }
  advertise_ = server->advertise_ip();
  Relay* relay = static_cast<Relay*>(&server->relay());  // made just above as a Relay
  if (store) {
    say("[blt2-lansrv] replays=on (at most " + std::to_string(scfg.max_files) + " files / " +
        std::to_string(scfg.max_bytes >> 20) + " MiB / " + std::to_string(scfg.max_age_days) +
        " days; the stored files are read on the writer's thread)");
    writer_ = std::make_unique<b5::Writer>(std::move(store), spec.worker_thread_start, say, [say](b5::Store& st) {
      st.load(b5::unix_now());
      const auto u = st.usage();
      say("[blt2-lansrv] replays folder: " + std::to_string(u.first) + " files, " + std::to_string(u.second >> 10) + " KiB");
    });
    b5::Writer* w = writer_.get();
    relay->replays_sink([w](b5::Capture&& cap) { return w->offer(std::move(cap)); }, [w]() { return w->queued_bytes(); });
    relay->replays_enable(true);
    // 3.7 Y-NOKTA: the round points beside each recording (`<id>.b5p`, the file the desktop child's blt2-server writes)
    if (spec.replay_points) {
      relay->replay_points_sink([w](b5::PointMsg&& m) { return w->offer_point(std::move(m)); });
      relay->replay_points_enable(true);
    }
  }
  server_ = std::move(server);
  stats_box_ = std::make_shared<StatsBox>();
  stop_ = false;
  loop_done_ = false;
  pending_gap_ = 0;
  if (!ops.spawn) {
    auto th = std::make_shared<std::thread>();
    ops.spawn = [th](std::function<void()> body) {
      *th = std::thread(std::move(body));
      return true;
    };
    ops.join = [th]() {
      if (th->joinable()) th->join();
    };
  }
  ops_ = ops;
  Server* srv = server_.get();
  std::shared_ptr<StatsBox> box = stats_box_;
  const uint64_t t_drop = c.so.t_drop_us;
  const bool hostmig = c.hostmig;
  const uint64_t drain_us = (spec.host_leave_closes ? uint64_t(spec.stop_drain_ms) : 0) * 1000;
  std::function<uint64_t()> sleep_clock = spec.sleep_clock_us ? spec.sleep_clock_us : std::function<uint64_t()>(net::wall_clock_us);
  const uint64_t cost_every = spec.cost_log_s > 0 ? static_cast<uint64_t>(spec.cost_log_s * 1e6) : 0;
  std::function<uint64_t()> cpu_fn = spec.thread_cpu_us;
#if defined(CLOCK_THREAD_CPUTIME_ID) && !defined(_WIN32) && !defined(__SWITCH__)
  if (!cpu_fn) {
    cpu_fn = []() -> uint64_t {
      timespec ts{};
      clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
      return static_cast<uint64_t>(ts.tv_sec) * 1000000u + static_cast<uint64_t>(ts.tv_nsec) / 1000u;
    };
  }
#endif
  std::function<void(const std::string&)> cost_log = spec.log;
  const bool ok = ops_.spawn([this, srv, relay, box, t_drop, hostmig, drain_us, sleep_clock, cost_every, cpu_fn, cost_log]() {
    uint64_t last_copy = 0;
    uint64_t raw_prev = net::raw_clock_us(), wall_prev = sleep_clock();
    uint64_t next_cost = raw_prev + cost_every, cost_rx = 0, cost_tx = 0, cost_cpu = cpu_fn ? cpu_fn() : 0, cost_vns = 0;
    uint64_t cost_t0 = raw_prev;
    uint64_t host_closes = srv->lobby().host_closes_with_members(), host_close_at = 0;   // 3.7 Q-CILA1 LAN46
    while (!stop_.load(std::memory_order_relaxed)) {
      if (cost_every) {
        const uint64_t now_raw = net::raw_clock_us();
        if (now_raw >= next_cost) {
          // the server thread's own cost since the last line (R-7, relay_cost on a console)
          const ServerStats& st = srv->stats();
          const uint64_t cpu = cpu_fn ? cpu_fn() : 0;
          const auto vs = srv->voice_snapshot();
          const uint64_t vns = vs ? vs->proc_ns_total : 0;
          const uint64_t drx = st.udp_rx - cost_rx, dtx = st.udp_tx - cost_tx;
          if (relay->sessions() > 0 || drx > 0) {
            const RelaySnapshot sn = relay->snapshot();
            char b[400], cpu_s[32] = "n/a", per_s[32] = "n/a";
            const double dcpu_ms = double(cpu - cost_cpu) / 1000.0;
            if (cpu_fn) std::snprintf(cpu_s, sizeof cpu_s, "%.1f", dcpu_ms);
            if (cpu_fn && drx > 0) std::snprintf(per_s, sizeof per_s, "%.1f", dcpu_ms * 1000.0 / double(drx));
            std::snprintf(b, sizeof b,
                          "[blt2-lansrv] cost: %llu rx / %llu tx datagrams in %.1f s; server thread CPU %s ms (%s us per "
                          "received datagram); voice thread %.1f ms; sessions %zu, rooms %zu; auto-L runs %llu, last %.1f ms (L %u)",
                          (unsigned long long)drx, (unsigned long long)dtx, double(now_raw - cost_t0) / 1e6, cpu_s, per_s,
                          double(vns - cost_vns) / 1e6, sn.sessions, sn.rooms, (unsigned long long)sn.autol.auto_l_runs,
                          sn.autol.auto_l_ms_last, sn.autol.auto_l_last);
            if (cost_log) {
              cost_log(b);
            } else {
              std::printf("%s\n", b);
              std::fflush(stdout);
            }
          }
          cost_rx = st.udp_rx;
          cost_tx = st.udp_tx;
          cost_cpu = cpu;
          cost_vns = vns;
          cost_t0 = now_raw;
          next_cost = now_raw + cost_every;
        }
      }
      if (const uint64_t g = pending_gap_.exchange(0, std::memory_order_relaxed)) srv->note_suspension(g);
      const uint64_t raw = net::raw_clock_us();
      if (raw >= raw_prev + 1000000) {
        // a sleep-clock gap the raw clock did not show (a console's sleep, if its tick stops there) is a suspension of
        // that length, as the lobby's heartbeat already counts a wall-clock gap for the rooms (lobby.rs); here it also
        // renews the sockets. Only with host migration, as the heartbeat (a T1-style server keeps rooms and sockets).
        const uint64_t wall = sleep_clock();
        const uint64_t draw = raw - raw_prev, dwall = wall > wall_prev ? wall - wall_prev : 0;
        if (hostmig && dwall > draw + t_drop) srv->note_suspension(dwall - draw);
        raw_prev = raw;
        wall_prev = wall;
      }
      const bool more = srv->step(50);
      const uint64_t t = net::raw_clock_us();
      if (const uint64_t hc = srv->lobby().host_closes_with_members(); hc != host_closes) host_closes = hc, host_close_at = t;
      if (!more || t >= last_copy + 1000000) {
        last_copy = t;
        std::lock_guard<std::mutex> g(box->mu);
        box->st = srv->stats();
      }
      if (!more) break;
    }
    if (drain_us && stop_.load(std::memory_order_relaxed)) {
      // 3.5 SW-ODA: the app stops its server (StopLanServer, closing): the rooms close first and the lobby keeps answering
      // for a moment, so every member's next poll gets the closed-room answer instead of a dead socket
      // 3.7 Q-CILA1 LAN46: also when the host device's own member closed a room with members less than the drain ago (the hidden
      // app leaves its room and stops its server 0.2 s later): the members' next poll (every 1.2 s) still gets "Oda bulunamadi."
      const uint64_t now0 = net::raw_clock_us();
      uint64_t until = 0;
      if (srv->lobby().close_all_rooms() > 0) until = now0 + drain_us;
      else if (host_close_at != 0 && now0 < host_close_at + drain_us) until = host_close_at + drain_us;
      while (net::raw_clock_us() < until && srv->step(50)) {
      }
    }
    loop_done_.store(true);
  });
  if (!ok) {
    server_.reset();
    writer_.reset();
    if (err) *err = "LAN sunucusu baslatilamadi / the LAN server thread did not start";
    return false;
  }
  started_ = true;
  return true;
}

void InProcServer::stop() {
  if (!started_) {
    server_.reset();
    writer_.reset();
    return;
  }
  stop_.store(true);
  if (ops_.join) ops_.join();
  started_ = false;
  if (server_ && stats_box_) {  // the loop has ended: the final counters for stats()
    std::lock_guard<std::mutex> g(stats_box_->mu);
    stats_box_->st = server_->stats();
  }
  server_.reset();  // the voice thread stops, the sockets close (Server::~Server)
  writer_.reset();  // 3.7 P-YEREL-LANSRV: the matches the closing rooms handed over are written, then its thread ends
}

void InProcServer::note_suspension(uint64_t gap_us) {
  uint64_t cur = pending_gap_.load(std::memory_order_relaxed);
  while (gap_us > cur && !pending_gap_.compare_exchange_weak(cur, gap_us, std::memory_order_relaxed)) {
  }
}

ServerStats InProcServer::stats() const {
  if (!stats_box_) return ServerStats{};
  std::lock_guard<std::mutex> g(stats_box_->mu);
  return stats_box_->st;
}

}  // namespace lansrv
