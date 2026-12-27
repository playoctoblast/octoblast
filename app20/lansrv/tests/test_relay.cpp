// app20/lansrv/tests/test_relay.cpp -- ctest lansrv_relay: the relay core (relay_core.h) against the Rust relay's
// transcripts (vectors/relay_<name>.txt, app20/lansrv/vectors/gen relay_vec.rs): every datagram the Rust relay got
// goes into the C++ relay at the same relay time, and every datagram out (destination, length, hash64), every relay
// event, the counters, the auto-L explanation and the room/session snapshots must be the same; the IO shell's
// background-L polls (J/j/A lines: take_l_jobs, each job's input, the worker's answer) too. Plus unit checks of what
// the transcripts do not show (the seam, the background worker, the R-1..R-1d defaults and the stats JSON).
#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <tuple>

#include "relay_core.h"
#include "relay_spect.h"   // 3.5 LANSRV-PAR (spect::SpectCounters)
#include "replay_points.h" // 3.7 Y-NOKTA (rpnt::build)
#include "replay_rec.h"    // 3.7 P-YEREL-LANSRV (b5::Capture, build_file)
#include "test_main.h"

using namespace lansrv;

namespace {

Addr parse_addr(const std::string& s) {
  const size_t c = s.rfind(':');
  Addr a;
  a.ip = ip4_parse(s.substr(0, c)).value_or(0);
  a.port = static_cast<uint16_t>(std::stoul(s.substr(c + 1)));
  return a;
}

std::string ev_text(const RelayEvent& e) {
  switch (e.kind) {
    case RelayEvent::Kind::RoomEmpty:
      return "room_empty " + std::to_string(e.room);
    case RelayEvent::Kind::MemberState:
      return "member " + std::to_string(e.room) + " " + std::to_string(e.slot) + " " + e.state + " " +
             std::to_string(e.rtt_ms);
    case RelayEvent::Kind::MemberLeft:   // 3.5 VI-1
      return "member_left " + std::to_string(e.room) + " " + std::to_string(e.slot);
    case RelayEvent::Kind::HostStatue:
      return "host_statue " + std::to_string(e.room) + " " + std::to_string(e.slot);
    case RelayEvent::Kind::ParentLost:
      return "parent_lost " + std::to_string(e.room) + " " + std::to_string(e.slot);
    case RelayEvent::Kind::SeatMap: {   // v3.1 NAME-SEAT
      std::string t = "seat_map " + std::to_string(e.room) + " ";
      for (size_t i = 0; i < e.aids.size(); ++i) t += (i ? "," : "") + std::to_string(e.aids[i]);
      return t;
    }
    case RelayEvent::Kind::SpectState:   // 3.5 LANSRV-PAR: a returning station's session
      return "spect_state " + std::to_string(e.room) + " " + std::to_string(e.slot) + " " + e.state;
    case RelayEvent::Kind::SpectRtt:     // 3.6 A-YERINE-GEC (H-120)
      return "spect_rtt " + std::to_string(e.room) + " " + std::to_string(e.slot) + " " + std::to_string(e.rtt_ms);
    case RelayEvent::Kind::DsSlots:   // 3.7 X-GIRIS
      return "ds_slots " + std::to_string(e.room) + " " + std::to_string(unsigned(e.slot));
    case RelayEvent::Kind::SlowMark: {   // v3.1 B9 (3.5 LANSRV-OZET)
      std::string t = "slow_mark " + std::to_string(e.room) + " ";
      for (size_t i = 0; i < e.marks.size(); ++i) t += (i ? "," : "") + std::to_string(e.marks[i]);
      return t;
    }
    case RelayEvent::Kind::MatchLcap: {   // v3.1 B10 (gen relay_vec.rs ev_text; 3.5 LANSRV-OZET)
      auto list = [](const std::vector<std::string>& v) {
        std::string t;
        for (size_t i = 0; i < v.size(); ++i) t += (i ? "," : "") + v[i];
        return v.empty() ? std::string("-") : t;
      };
      std::vector<std::string> sl, rr;
      for (uint8_t s : e.slots) sl.push_back(std::to_string(unsigned(s)));
      for (const auto& r : e.rtt)
        rr.push_back(std::to_string(unsigned(r.slot)) + ":" + std::to_string(r.p50_ms) + ":" + std::to_string(r.q_ms) + ":" +
                     std::to_string(r.hist_s) + ":" + std::to_string(r.match_s));
      return "match_lcap " + std::to_string(e.room) + " secs=" + std::to_string(e.secs) + " slow_pct=" + std::to_string(e.slow_pct) +
             " l_used=" + std::to_string(e.l_used) + " l_max=" + std::to_string(e.l_max) + " wanted_l=" + std::to_string(e.wanted_l) +
             " rec_l=" + std::to_string(e.rec_l) + " cause=" + e.cause + " slots=" + list(sl) +
             " late_fill=" + std::to_string(e.late_fill ? 1 : 0) + " rtt=" + list(rr);
    }
  }
  return "?";
}

// 3.7 Y-NOKTA: lowercase hex of bytes (relay_vec.rs hexs)
std::string hexs(const uint8_t* b, size_t n) {
  static const char* x = "0123456789abcdef";
  std::string o;
  for (size_t k = 0; k < n; ++k) {
    o.push_back(x[b[k] >> 4]);
    o.push_back(x[b[k] & 15]);
  }
  return o;
}

std::string hex16(uint64_t v) {
  char b[24];
  std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(v));
  return b;
}

std::string opt_str(const std::optional<uint64_t>& v) { return v ? std::to_string(*v) : "-"; }

uint64_t dbits(double d) {
  uint64_t u;
  std::memcpy(&u, &d, 8);
  return u;
}

// vectors/gen autol_vec.rs series_hash / f64s_hash (as test_autol.cpp): an LInput's series and RTT samples
uint64_t series_hash(const LInput& in) {
  std::vector<uint8_t> b;
  auto put64 = [&](uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  for (const auto& s : in.series) {
    put64(s.size());
    for (const auto& row : s) {
      put64(dbits(row.first));
      if (row.second) {
        b.push_back(1);
        put64(dbits(*row.second));
      } else {
        b.push_back(0);
      }
    }
  }
  return hash64(b.data(), b.size());
}

uint64_t f64s_hash(const std::vector<double>& v) {
  std::vector<uint8_t> b;
  for (double x : v) {
    const uint64_t u = dbits(x);
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(u >> (8 * i)));
  }
  return hash64(b.data(), b.size());
}

// relay_vec.rs Net::l_jobs: one job as a j line
std::string job_line(const LJob& j) {
  size_t rows = 0;
  for (const auto& s : j.input.series) rows += s.size();
  std::string mi;
  for (size_t i = 0; i < j.input.members.size(); ++i) {
    const auto& m = j.input.members[i];
    mi += (i ? "," : "") + std::to_string(std::get<0>(m)) + ":" + std::to_string(std::get<1>(m)) + ":" +
          std::to_string(std::get<2>(m)) + ":" + std::to_string(dbits(std::get<3>(m)));
  }
  return "j " + std::to_string(j.room) + " " + std::to_string(j.at_us) + " " + std::to_string(rows) + " " +
         std::to_string(j.min) + " " + std::to_string(j.max) + " " + std::to_string(j.replay_rows_max) + " " +
         std::to_string(series_hash(j.input)) + " " + std::to_string(f64s_hash(j.input.all_rtt)) + " " +
         (j.input.span_ok ? "1" : "0") + " " + (mi.empty() ? "-" : mi);
}

// Rust's f64 Display for the values a config line carries (20 -> "20", 0.5 -> "0.5", 60 -> "60")
bool parse_cfg(const std::string& line, RelayConfig* c, std::string* err) {
  const auto items = lt::split(line);
  for (size_t i = 1; i < items.size(); ++i) {
    const size_t eq = items[i].find('=');
    const std::string k = items[i].substr(0, eq), v = items[i].substr(eq + 1);
    auto u = [&] { return std::stoull(v); };
    if (k == "t_drop_us") c->t_drop_us = u();
    else if (k == "t_stall_us") c->t_stall_us = u();
    else if (k == "t_connect_us") c->t_connect_us = u();
    else if (k == "beacon_push_us") c->beacon_push_us = u();
    else if (k == "stats_push_us") c->stats_push_us = u();
    else if (k == "max_violations") c->max_violations = static_cast<uint32_t>(u());
    else if (k == "hello_burst") c->hello_burst = std::stod(v);
    else if (k == "hello_per_s") c->hello_per_s = std::stod(v);
    else if (k == "path_retry_us") c->path_retry_us = u();
    else if (k == "path_max_tries") c->path_max_tries = static_cast<uint32_t>(u());
    else if (k == "tick_us") c->tick_us = u();
    else if (k == "max_sets_per_flush") c->max_sets_per_flush = u();
    else if (k == "set_redundancy") c->set_redundancy = u();
    else if (k == "set_fill") c->set_fill = u() != 0;
    else if (k == "ds_gap_kick_us") c->ds_gap_kick_us = u();
    else if (k == "ds_backoff_max_shift") c->ds_backoff_max_shift = static_cast<uint32_t>(u());
    else if (k == "ds_kick_after_us") c->ds_kick_after_us = u();
    else if (k == "r_backlog_max") c->r_backlog_max = u();
    else if (k == "r_backlog_max_bytes") c->r_backlog_max_bytes = u();
    else if (k == "assoc_batch") c->assoc_batch = u();
    else if (k == "k1_statue") c->k1_statue = u() != 0;
    else if (k == "k1_drop_us") c->k1_drop_us = u();
    else if (k == "party") c->party = u() != 0;
    else if (k == "host_statue") c->host_statue = u() != 0;
    else if (k == "host_statue_min_live") c->host_statue_min_live = u();
    else if (k == "l_session") c->autol.l_session = u() != 0;
    else if (k == "l_first_step") c->autol.l_first_step = static_cast<uint32_t>(u());
    else if (k == "l_first_steady_ms") c->autol.l_first_steady_ms = std::stod(v);   // 3.7 N-GECIKME (only when not lan()'s)
    else if (k == "strict") c->strict = u() != 0;
    // the 2.2 relay hotfix bounds (written only when not RelayConfig::lan()'s) and the IO shell's async L
    else if (k == "hist_bytes_max") c->hist_bytes_max = u();
    else if (k == "r_held_max") c->r_held_max = u();
    else if (k == "l_fill_max") c->autol.l_fill_max = static_cast<uint32_t>(u());
    else if (k == "l_replay_rows_max") c->autol.l_replay_rows_max = u();
    else if (k == "l_job_rows_max") c->autol.l_job_rows_max = u();
    else if (k == "l_open_min_us") c->autol.l_open_min_us = u();
    else if (k == "async_l") c->autol.async_l = u() != 0;
    else if (k == "seat_map") c->seat_map = u() != 0;   // v3.1 NAME-SEAT
    else if (k == "l_spike_filter") c->autol.l_spike_filter = u() != 0;   // v3.1 L9
    else if (k == "hello_future_ms") c->hello_future_ms = u();   // SEC5-REV-1 (written only when not lan()'s 0)
    else if (k == "slow_mark") c->slow_mark = u() != 0;          // 3.5 LANSRV-OZET (written only when on)
    else if (k == "match_summary") c->match_summary = u() != 0;  // 3.5 LANSRV-OZET (written only when on)
    else if (k == "spectate") c->spectate = u() != 0;            // 3.5 LANSRV-PAR (written only when on)
    else if (k == "rejoin") c->rejoin = u() != 0;                // 3.5 LANSRV-PAR (written only when on)
    else if (k == "takeover") c->takeover = u() != 0;            // 3.5 BOT-2 (written only when on)
    else if (k == "seed") c->seed = u() != 0;                    // 3.6 DURUM-LANSRV (written only when on)
    // 3.6 C-LAN-GEC: B15 late fill (written only when on; then all four, late_rtt_k as its f64 bits)
    else if (k == "late_fill") c->late_fill = u() != 0;
    else if (k == "late_margin_us") c->late_margin_us = std::stoll(v);
    else if (k == "late_stale") c->late_stale = u();
    else if (k == "slow_mark_subst") {   // 3.7 Y-LANESIT (written only when not 10,60): H,S
      const size_t comma = v.find(',');
      c->slow_mark_subst_hot = std::stoull(v.substr(0, comma));
      c->slow_mark_subst_severe = std::stoull(v.substr(comma + 1));
    }
    else if (k == "late_rtt_k") {
      const uint64_t b = u();
      std::memcpy(&c->late_rtt_k, &b, 8);
    }
    else if (k == "mode") c->mode = static_cast<uint8_t>(u());
    else if (k == "l") {
      const auto p = lt::split(v, ':');
      if (p[0] == "fixed") {
        c->autol.policy = LPolicy::fixed_l(static_cast<uint32_t>(std::stoul(p[1])));
      } else {
        c->autol.policy = LPolicy::automatic(static_cast<uint32_t>(std::stoul(p[2])));
        c->autol.policy.min = static_cast<uint32_t>(std::stoul(p[1]));
        c->autol.policy.history_s = std::stod(p[3]);
      }
    } else {
      *err = "unknown cfg key " + k;
      return false;
    }
  }
  return true;
}

std::string room_line(const RoomSnap& r) {
  std::string hs = "-";
  if (r.host_statue) {
    const HostStatueSnap& h = *r.host_statue;
    char f2[8];
    std::snprintf(f2, sizeof f2, "%02x", unsigned(h.flag2));
    hs = std::to_string(h.slot) + "/" + h.why + "/" + f2 + "/" + (h.lead ? std::to_string(*h.lead) : "-") + "/" +
         std::to_string(h.round) + "/" + std::to_string(h.flags) + "/" + std::to_string(h.phantom_rounds) + "/" +
         std::to_string(h.since_us);
  }
  std::string st = "-";
  if (r.ds_stats) {
    const SeqStats& s = *r.ds_stats;
    st = std::to_string(s.sets_composed) + "/" + std::to_string(s.statues) + "/" + std::to_string(s.statue_records) +
         "/" + std::to_string(s.party_records) + "/" + std::to_string(s.late_joins) + "/" +
         std::to_string(s.host_statues) + "/" + std::to_string(s.host_statue_records) + "/" +
         std::to_string(s.host_lead_changes);
  }
  std::string party;
  for (const auto& p : r.party)
    party += (party.empty() ? "" : ",") + std::to_string(p.slot) + ":" + std::to_string(p.owner_slot) + ":" + p.state +
             ":" + (p.aid ? std::to_string(*p.aid) : "-") + ":" + (p.mb_done ? "1" : "0");
  std::string slots = "[";
  for (size_t i = 0; i < r.k1_statue_slots.size(); ++i) slots += (i ? ", " : "") + std::to_string(r.k1_statue_slots[i]);
  slots += "]";
  char k1[16];
  std::snprintf(k1, sizeof k1, "%#x", unsigned(r.k1_statues));
  if (r.k1_statues == 0) std::snprintf(k1, sizeof k1, "0x0");
  return "R room=" + std::to_string(r.room) + " name=" + r.name + " sessions=" + std::to_string(r.sessions) +
         " bss=" + std::to_string(r.bss_epoch) + " associated=" + std::to_string(r.associated) +
         " ds=" + (r.ds_epoch ? std::to_string(*r.ds_epoch) : "-") + " l=" + (r.ds_l ? std::to_string(*r.ds_l) : "-") +
         " newest=" + opt_str(r.ds_newest) + " halted=" + (r.ds_halted ? "1" : "0") + " k1=" + k1 +
         " k1_slots=" + slots + " hostmig=" + (r.hostmig ? "1" : "0") + " hs=" + hs + " stats=" + st +
         " party=" + (party.empty() ? "-" : party);
}

std::string session_line(const SessionSnap& s) {
  return "Q room=" + std::to_string(s.room) + " slot=" + std::to_string(s.slot) + " role=" + std::to_string(s.role) +
         " id=" + hex16(s.session_id) + " addr=" + s.addr.str() + " validated=" + (s.validated ? "1" : "0") +
         " srtt=" + std::to_string(s.srtt_us) + " backlog=" + std::to_string(s.r_backlog);
}

struct ReplayResult {
  size_t steps = 0, ins = 0, outs = 0, events = 0, jobs = 0;
  size_t b5_files = 0;   // 3.7 P-YEREL-LANSRV: BF lines whose file was byte-identical
  size_t b5p_files = 0;  // 3.7 Y-NOKTA: BP lines whose `.b5p` was byte-identical
  bool ok = true;
};

// Replays one transcript; reports the first difference and stops there (a cascade says nothing more).
// `switches_off` (3.5 LANSRV-OZET): the transcript's slow_mark / match_summary switches are turned off and the events they
// make are dropped from what is expected: every datagram, snapshot and counter must stay as it was.
ReplayResult replay(const std::string& file, bool switches_off = false) {
  ReplayResult res;
  const auto lines = lt::vector_lines(file);
  std::unique_ptr<Relay> relay;
  RelayConfig cfg;
  uint64_t seed = 0, next_step = 0, step_us = 1000;
  std::map<uint32_t, LJob> jobs_out;  // the jobs of the J lines, until their A line
  std::vector<b5::Capture> b5_caps;   // 3.7 P-YEREL-LANSRV: the BC line's captures, for its BF lines
  std::vector<b5::PointMsg> pt_msgs;  // 3.7 Y-NOKTA: the PT line's messages, for its PM lines
  size_t pt_at = 0;
  std::map<uint32_t, std::vector<rpnt::PointBox>> pt_kept;   // the points per room as the writer's stream keeps them
  size_t i = 0;
  auto bad = [&](const std::string& what) {
    lt::fail(__FILE__, __LINE__, file + " line " + std::to_string(i) + ": " + what);
    res.ok = false;
  };
  auto run_step = [&](uint64_t now, std::vector<Outgoing>* out, std::vector<std::string>* evs) {
    relay->poll(now);
    relay->flush(now);
    *out = relay->take_out();
    std::stable_sort(out->begin(), out->end(), [](const Outgoing& a, const Outgoing& b) {
      return Addr{a.dst_ip, a.dst_port} < Addr{b.dst_ip, b.dst_port};
    });
    evs->clear();
    for (const auto& e : relay->take_events()) evs->push_back(ev_text(e));
    std::sort(evs->begin(), evs->end());
  };
  // the steps the transcript does not list before `now`: nothing out, no event
  auto catch_up = [&](uint64_t now) {
    std::vector<Outgoing> out;
    std::vector<std::string> evs;
    for (; relay && next_step < now && res.ok; next_step += step_us) {
      run_step(next_step, &out, &evs);
      if (!out.empty() || !evs.empty())
        bad("unlisted step " + std::to_string(next_step) + " gave " + std::to_string(out.size()) + " datagram(s) (first to " +
            (out.empty() ? std::string("-") : Addr{out[0].dst_ip, out[0].dst_port}.str()) + ") and " +
            std::to_string(evs.size()) + " event(s)" + (evs.empty() ? "" : " (" + evs[0] + ")"));
    }
  };
  while (i < lines.size() && res.ok) {
    const std::string& l = lines[i];
    const auto f = lt::split(l);
    if (f.empty()) {
      ++i;
      continue;
    }
    const std::string& op = f[0];
    if (op == "scenario") {
      ++i;
    } else if (op == "cfg") {
      std::string err;
      if (!parse_cfg(l, &cfg, &err)) bad(err);
      if (switches_off) cfg.slow_mark = cfg.match_summary = false;
      ++i;
    } else if (op == "seed") {
      seed = lt::u64(f[1]);
      ++i;
    } else if (op == "clock") {
      next_step = lt::u64(f[1]);
      step_us = lt::u64(f[2]);
      relay = std::make_unique<Relay>(cfg, seed);
      ++i;
    } else if (op == "O") {
      const uint64_t now = lt::u64(f[1]);
      catch_up(now);
      std::vector<RelayMember> members;
      for (size_t k = 6; k < f.size(); ++k) {
        const auto p = lt::split(f[k], ':');
        RelayMember m;
        m.slot = static_cast<uint8_t>(std::stoul(p[0]));
        m.role = static_cast<uint8_t>(std::stoul(p[1]));
        if (!wmnet::Ticket::parse(p[2], &m.ticket)) bad("ticket " + p[2]);
        members.push_back(m);
      }
      const uint64_t ttl = lt::u64(f[3]);
      const bool dev = f[4] == "1";
      if (f[5] == "cfg") {
        relay->open_room_cfg(now, f[2], members, ttl, dev);
      } else {
        relay->open_room_hostmig(now, f[2], members, ttl, dev, f[5] == "1");
      }
      ++i;
    } else if (op == "V") {
      std::vector<VirtualSpec> v;
      for (size_t k = 3; k < f.size(); ++k) {
        const auto p = lt::split(f[k], ':');
        VirtualSpec s;
        s.slot = static_cast<uint8_t>(std::stoul(p[0]));
        s.owner_slot = static_cast<uint8_t>(std::stoul(p[1]));
        s.color = static_cast<uint8_t>(std::stoul(p[2]));
        const auto nb = lt::unhex(p[3]);
        s.name.assign(nb.begin(), nb.end());
        v.push_back(s);
      }
      catch_up(lt::u64(f[1]));
      relay->set_virtuals_at(lt::u64(f[1]), static_cast<uint32_t>(lt::u64(f[2])), v);
      ++i;
    } else if (op == "X") {   // 3.5 LANSRV-PAR: relay.spect_seed
      relay->spect_seed(lt::u64(f[1]));
      ++i;
    } else if (op == "P") {   // 3.5 LANSRV-PAR: set_spect(room, watch8, engine) -> applied
      catch_up(lt::u64(f[1]));
      const auto w = lt::unhex(f[3]);
      std::array<uint8_t, 8> w8{};
      for (size_t k = 0; k < 8 && k < w.size(); ++k) w8[k] = w[k];
      const bool ok = relay->set_spect(static_cast<uint32_t>(lt::u64(f[2])), w8, static_cast<uint8_t>(lt::u64(f[4])));
      if (ok != (f[5] == "1")) bad("set_spect answered " + std::to_string(ok));
      ++i;
    } else if (op == "Y") {   // 3.5 LANSRV-PAR: add_rejoiner(now, room, spect, ticket, aid) -> applied
      const uint64_t now = lt::u64(f[1]);
      catch_up(now);
      wmnet::Ticket t;
      if (!wmnet::Ticket::parse(f[5], &t)) bad("ticket " + f[5]);
      const bool ok = relay->add_rejoiner_at(now, static_cast<uint32_t>(lt::u64(f[2])), static_cast<uint8_t>(lt::u64(f[3])), t,
                                             static_cast<uint8_t>(lt::u64(f[4])));
      if (ok != (f[6] == "1")) bad("add_rejoiner answered " + std::to_string(ok));
      ++i;
    } else if (op == "AS") {   // 3.6 DURUM-LANSRV: add_spectator(now, room, spect, ticket) -> applied
      const uint64_t now = lt::u64(f[1]);
      catch_up(now);
      wmnet::Ticket t;
      if (!wmnet::Ticket::parse(f[4], &t)) bad("ticket " + f[4]);
      const bool ok = relay->add_spectator_at(now, static_cast<uint32_t>(lt::u64(f[2])), static_cast<uint8_t>(lt::u64(f[3])), t);
      if (ok != (f[5] == "1")) bad("add_spectator answered " + std::to_string(ok));
      ++i;
    } else if (op == "G") {   // 3.6 DURUM-LANSRV: seed_role(now, room, spect, role) -> applied
      const uint64_t now = lt::u64(f[1]);
      catch_up(now);
      const bool ok = relay->seed_role_at(now, static_cast<uint32_t>(lt::u64(f[2])), static_cast<uint8_t>(lt::u64(f[3])),
                                          static_cast<uint8_t>(lt::u64(f[4])));
      if (ok != (f[5] == "1")) bad("seed_role answered " + std::to_string(ok));
      ++i;
    } else if (op == "N") {   // 3.6 DURUM-LANSRV: seed_answer(now, room, spect, accept) -> applied
      const uint64_t now = lt::u64(f[1]);
      catch_up(now);
      const bool ok = relay->seed_answer_at(now, static_cast<uint32_t>(lt::u64(f[2])), static_cast<uint8_t>(lt::u64(f[3])),
                                            f[4] == "1");
      if (ok != (f[5] == "1")) bad("seed_answer answered " + std::to_string(ok));
      ++i;
    } else if (op == "M") {   // 3.6 DURUM-LANSRV: seed_caps(room, relay) (0 = the constants)
      catch_up(lt::u64(f[1]));
      relay->seed_caps(lt::u64(f[2]), lt::u64(f[3]));
      ++i;
    } else if (op == "KD") {   // 3.6 DURUM-LANSRV: the seed counters
      std::map<std::string, std::string> want, got;
      for (size_t k = 1; k < f.size(); ++k) {
        const size_t eq = f[k].find('=');
        want[f[k].substr(0, eq)] = f[k].substr(eq + 1);
      }
      if (const auto* sc = relay->seed_counters())
        for (const auto& [k, v] : sc->fields()) got[k] = std::to_string(v);
      if (got != want) {
        std::string diff;
        for (const auto& [k, v] : want)
          if (!got.count(k) || got[k] != v) diff += " " + k + "=" + (got.count(k) ? got[k] : "-") + "(want " + v + ")";
        for (const auto& [k, v] : got)
          if (!want.count(k)) diff += " " + k + "=" + v + "(extra)";
        bad("seed counters:" + diff);
      }
      ++i;
    } else if (op == "B5") {   // 3.7 P-YEREL-LANSRV: replays_enable(true) -> replays_on()
      catch_up(lt::u64(f[1]));
      relay->replays_enable(true);
      if (relay->replays_on() != (f[2] == "1")) bad("replays_on " + std::to_string(relay->replays_on()));
      ++i;
    } else if (op == "PS") {   // 3.7 P-YEREL-LANSRV: set_spect_sim(room, sim8) -> applied (REPLAY-SIMID)
      catch_up(lt::u64(f[1]));
      const auto w = lt::unhex(f[3]);
      std::array<uint8_t, 8> s8{};
      for (size_t k = 0; k < 8 && k < w.size(); ++k) s8[k] = w[k];
      const bool ok = relay->set_spect_sim(static_cast<uint32_t>(lt::u64(f[2])), s8);
      if (ok != (f[4] == "1")) bad("set_spect_sim answered " + std::to_string(ok));
      ++i;
    } else if (op == "BC") {   // 3.7 P-YEREL-LANSRV: take_replay_captures (count, end:records:last_n:bytes:mac_overflow)
      catch_up(lt::u64(f[1]));
      b5_caps = relay->take_replay_captures();
      std::string got = std::to_string(b5_caps.size());
      for (const auto& c : b5_caps)
        got += " " + std::to_string(unsigned(c.end)) + ":" + std::to_string(c.items.size()) + ":" +
               (c.last_n ? std::to_string(*c.last_n) : std::string("-")) + ":" + std::to_string(c.bytes) + ":" +
               std::to_string(relay->replay_mac_overflow());
      std::string want = f[2];
      for (size_t k = 3; k < f.size(); ++k) want += " " + f[k];
      if (got != want) bad("captures got '" + got + "' want '" + want + "'");
      ++i;
    } else if (op == "BQ") {   // 3.7 Y-NOKTA: replay_points_enable(true) -> replay_points_on()
      catch_up(lt::u64(f[1]));
      relay->replay_points_enable(true);
      if (relay->replay_points_on() != (f[2] == "1")) bad("replay_points_on " + std::to_string(relay->replay_points_on()));
      ++i;
    } else if (op == "PT") {   // 3.7 Y-NOKTA: take_replay_points (count) and replay_points_counts (sent dropped rooms waiting)
      catch_up(lt::u64(f[1]));
      pt_msgs = relay->take_replay_points();
      pt_at = 0;
      const auto [ps, pd, pr, pw] = relay->replay_points_counts();
      const std::string got = std::to_string(pt_msgs.size()) + " " + std::to_string(ps) + " " + std::to_string(pd) + " " +
                              std::to_string(pr) + " " + std::to_string(pw);
      const std::string want = f[2] + " " + f[3] + " " + f[4] + " " + f[5] + " " + f[6];
      if (got != want) bad("points got '" + got + "' want '" + want + "'");
      ++i;
    } else if (op == "PM") {   // 3.7 Y-NOKTA: one message of the PT line (room P ds_epoch n bytes sha256 | room A)
      if (pt_at >= pt_msgs.size()) {
        bad("PM " + std::to_string(pt_at) + " of " + std::to_string(pt_msgs.size()) + " messages");
      } else {
        const b5::PointMsg& m = pt_msgs[pt_at++];
        std::string got = std::to_string(m.room) + (m.abort ? " A" : " P");
        if (!m.abort) {
          std::array<uint8_t, 32> d{};
          wmnet::sha256(m.point.data->data(), m.point.data->size(), d.data());
          got += " " + std::to_string(m.point.ds_epoch) + " " + std::to_string(m.point.n) + " " +
                 std::to_string(m.point.data->size()) + " " + hexs(d.data(), d.size());
          pt_kept[m.room].push_back(m.point);
        } else {
          pt_kept.erase(m.room);
        }
        std::string want = f[1];
        for (size_t k = 2; k < f.size(); ++k) want += " " + f[k];
        if (got != want) bad("point message got '" + got + "' want '" + want + "'");
      }
      ++i;
    } else if (op == "BR") {   // 3.7 Y-NOKTA: capture k's points_room (the stream it finishes) or "-"
      const size_t k = lt::u64(f[1]);
      if (k >= b5_caps.size()) {
        bad("BR of capture " + f[1] + " of " + std::to_string(b5_caps.size()));
      } else {
        const auto& pr = b5_caps[k].points_room;
        const std::string got = pr ? std::to_string(*pr) : std::string("-");
        if (got != f[2]) bad("capture " + f[1] + " points_room " + got + " want " + f[2]);
      }
      ++i;
    } else if (op == "BP") {   // 3.7 Y-NOKTA: replay_points::build(match id, the room's points): the Rust writer's `.b5p`
      const uint32_t room = static_cast<uint32_t>(lt::u64(f[1]));
      const auto idb = lt::unhex(f[2]);
      rpnt::Id id{};
      for (size_t k = 0; k < 32 && k < idb.size(); ++k) id[k] = idb[k];
      size_t dropped = 0;
      const auto file = rpnt::build(id, pt_kept[room], &dropped);
      const auto want = lt::unhex(f[4]);
      if (!file) {
        bad("BP " + f[1] + ": no file (" + std::to_string(pt_kept[room].size()) + " points)");
      } else if (std::to_string(dropped) != f[3]) {
        bad("BP " + f[1] + ": dropped " + std::to_string(dropped) + " want " + f[3]);
      } else if (*file != want) {
        size_t at = 0;
        while (at < file->size() && at < want.size() && (*file)[at] == want[at]) ++at;
        bad("BP " + f[1] + ": the .b5p differs at byte " + std::to_string(at) + " (" + std::to_string(file->size()) + " vs " +
            std::to_string(want.size()) + " bytes)");
      } else {
        std::string why;
        if (!rpnt::parse(*file, &why)) bad("BP " + f[1] + ": the C++ reader refuses it: " + why);
        ++res.b5p_files;
      }
      ++i;
    } else if (op == "BF") {   // 3.7 P-YEREL-LANSRV: replay_store::build_file(capture k, created): the Rust writer's bytes
      const size_t k = lt::u64(f[1]);
      if (k >= b5_caps.size()) {
        bad("BF of capture " + f[1] + " of " + std::to_string(b5_caps.size()));
      } else {
        b5::Refuse why = b5::Refuse::None;
        std::string detail;
        const auto file = b5::build_file(b5_caps[k], lt::u64(f[2]), &why, &detail);
        if (f[3].rfind("refused:", 0) == 0) {
          static const char* names[] = {"None", "NoSetup", "TooShort", "Bad", "TooLarge"};
          if (file || f[3].substr(8) != names[static_cast<int>(why)])
            bad("BF " + f[1] + ": want " + f[3] + ", got " + (file ? std::string("a file") : std::string(names[static_cast<int>(why)])));
        } else {
          const auto want = lt::unhex(f[3]);
          if (!file) {
            bad("BF " + f[1] + ": refused (" + detail + "), the Rust writer stored " + std::to_string(want.size()) + " bytes");
          } else if (*file != want) {
            size_t at = 0;
            while (at < file->size() && at < want.size() && (*file)[at] == want[at]) ++at;
            bad("BF " + f[1] + ": the file differs at byte " + std::to_string(at) + " (" + std::to_string(file->size()) + " vs " +
                std::to_string(want.size()) + " bytes)");
          } else {
            ++res.b5_files;
          }
        }
      }
      ++i;
    } else if (op == "Z") {   // 3.5 LANSRV-PAR: remove_spectator(now, room, spect)
      const uint64_t now = lt::u64(f[1]);
      catch_up(now);
      relay->remove_spectator_at(now, static_cast<uint32_t>(lt::u64(f[2])), static_cast<uint8_t>(lt::u64(f[3])));
      ++i;
    } else if (op == "C") {
      catch_up(lt::u64(f[1]));
      relay->close_room_at(lt::u64(f[1]), static_cast<uint32_t>(lt::u64(f[2])));
      ++i;
    } else if (op == "S") {
      const uint64_t now = lt::u64(f[1]);
      std::vector<Outgoing> out;
      std::vector<std::string> evs;
      catch_up(now);
      if (!res.ok) break;
      next_step = now + step_us;
      ++res.steps;
      ++i;
      while (i < lines.size() && lines[i].compare(0, 2, "i ") == 0) {
        const auto g = lt::split(lines[i]);
        const Addr a = parse_addr(g[1]);
        const auto d = lt::unhex(g[2]);
        relay->on_datagram(now, a.ip, a.port, d.data(), d.size());
        ++res.ins;
        ++i;
      }
      run_step(now, &out, &evs);
      std::vector<std::string> want_o, want_e, got_o;
      while (i < lines.size() && lines[i].compare(0, 2, "o ") == 0) want_o.push_back(lines[i++]);
      while (i < lines.size() && lines[i].compare(0, 2, "e ") == 0) {
        const std::string e = lines[i++].substr(2);
        if (switches_off && (e.rfind("slow_mark ", 0) == 0 || e.rfind("match_lcap ", 0) == 0)) continue;
        want_e.push_back(e);
      }
      for (const auto& o : out)
        got_o.push_back("o " + Addr{o.dst_ip, o.dst_port}.str() + " " + std::to_string(o.bytes.size()) + " " +
                        hex16(hash64(o.bytes.data(), o.bytes.size())));
      res.outs += got_o.size();
      res.events += evs.size();
      if (got_o != want_o) {
        size_t k = 0;
        while (k < got_o.size() && k < want_o.size() && got_o[k] == want_o[k]) ++k;
        bad("step " + std::to_string(now) + ": datagram " + std::to_string(k) + " differs: got '" +
            (k < got_o.size() ? got_o[k] : "<none>") + "' want '" + (k < want_o.size() ? want_o[k] : "<none>") + "' (" +
            std::to_string(got_o.size()) + " vs " + std::to_string(want_o.size()) + ")");
      } else if (evs != want_e) {
        std::string g, w;
        for (const auto& e : evs) g += "[" + e + "]";
        for (const auto& e : want_e) w += "[" + e + "]";
        bad("step " + std::to_string(now) + ": events got " + g + " want " + w);
      }
    } else if (op == "K") {
      std::map<std::string, std::string> want, got;
      for (size_t k = 1; k < f.size(); ++k) {
        const size_t eq = f[k].find('=');
        want[f[k].substr(0, eq)] = f[k].substr(eq + 1);
      }
      for (const auto& [k, v] : relay->counters.fields()) got[k] = std::to_string(v);
      const AutoLCounters& ac = relay->autol.counters;
      got["auto_l_runs"] = std::to_string(ac.auto_l_runs);
      got["auto_l_cached"] = std::to_string(ac.auto_l_cached);
      got["auto_l_cache_member_miss"] = std::to_string(ac.auto_l_cache_member_miss);
      got["auto_l_last"] = std::to_string(ac.auto_l_last);
      std::string diff;
      for (const auto& [k, v] : want) {
        auto it = got.find(k);
        if (it == got.end()) {
          diff += " " + k + "=" + v + "(missing)";
        } else if (it->second != v) {
          diff += " " + k + "=" + it->second + "(want " + v + ")";
        }
      }
      for (const auto& [k, v] : got)
        if (!want.count(k)) diff += " " + k + "=" + v + "(extra)";
      if (!diff.empty()) bad("counters:" + diff);
      ++i;
    } else if (op == "KS") {   // 3.5 LANSRV-PAR: the spectator lane's counters
      std::map<std::string, std::string> want, got;
      for (size_t k = 1; k < f.size(); ++k) {
        const size_t eq = f[k].find('=');
        want[f[k].substr(0, eq)] = f[k].substr(eq + 1);
      }
      if (const auto* sc = relay->spect_counters())
        for (const auto& [k, v] : sc->fields()) got[k] = std::to_string(v);
      if (got != want) {
        std::string diff;
        for (const auto& [k, v] : want)
          if (!got.count(k) || got[k] != v) diff += " " + k + "=" + (got.count(k) ? got[k] : "-") + "(want " + v + ")";
        for (const auto& [k, v] : got)
          if (!want.count(k)) diff += " " + k + "=" + v + "(extra)";
        bad("spect counters:" + diff);
      }
      ++i;
    } else if (op == "W") {
      const std::string want = l.size() > 2 ? l.substr(2) : "";
      if (relay->autol.counters.auto_l_why != want)
        bad("auto_l_why got '" + relay->autol.counters.auto_l_why + "' want '" + want + "'");
      ++i;
    } else if (op == "R" || op == "Q") {
      const RelaySnapshot snap = relay->snapshot();
      std::vector<std::string> got;
      for (const auto& r : snap.per_room) got.push_back(room_line(r));
      for (const auto& s : snap.per_session) got.push_back(session_line(s));
      std::vector<std::string> want;
      while (i < lines.size() && (lines[i].compare(0, 2, "R ") == 0 || lines[i].compare(0, 2, "Q ") == 0))
        want.push_back(lines[i++]);
      if (got != want) {
        size_t k = 0;
        while (k < got.size() && k < want.size() && got[k] == want[k]) ++k;
        bad("snapshot line " + std::to_string(k) + ": got '" + (k < got.size() ? got[k] : "<none>") + "' want '" +
            (k < want.size() ? want[k] : "<none>") + "'");
      }
    } else if (op == "J") {
      // the IO shell's background-L poll after the step at `now` (every step <= now has run)
      const uint64_t now = lt::u64(f[1]);
      catch_up(now + 1);
      if (!res.ok) break;
      std::vector<LJob> jobs = relay->take_l_jobs(now);
      std::vector<std::string> got, want;
      for (const auto& j : jobs) got.push_back(job_line(j));
      ++i;
      while (i < lines.size() && lines[i].compare(0, 2, "j ") == 0) want.push_back(lines[i++]);
      if (want.size() != lt::u64(f[2])) bad("J line count " + f[2] + " but " + std::to_string(want.size()) + " j lines");
      std::sort(got.begin(), got.end());
      std::sort(want.begin(), want.end());
      if (got != want) {
        size_t k = 0;
        while (k < got.size() && k < want.size() && got[k] == want[k]) ++k;
        bad("jobs at " + std::to_string(now) + ": got '" + (k < got.size() ? got[k] : "<none>") + "' want '" +
            (k < want.size() ? want[k] : "<none>") + "' (" + std::to_string(got.size()) + " vs " +
            std::to_string(want.size()) + ")");
      }
      res.jobs += jobs.size();
      for (auto& j : jobs) jobs_out[j.room] = std::move(j);
    } else if (op == "A") {
      // the worker's answer: this side's own compute_l_explained_max of its job must give the same L and why
      const uint32_t room = static_cast<uint32_t>(lt::u64(f[1]));
      const uint32_t lv = static_cast<uint32_t>(lt::u64(f[2]));
      const uint64_t at = lt::u64(f[3]);
      size_t p = 0;
      for (int k = 0; k < 4 && p != std::string::npos; ++k) p = l.find(' ', p + 1);
      const std::string why = p == std::string::npos ? "" : l.substr(p + 1);
      auto it = jobs_out.find(room);
      if (it == jobs_out.end()) {
        bad("answer for room " + std::to_string(room) + " without its job");
      } else {
        const auto r = compute_l_explained_max(it->second.input, it->second.min, it->second.max,
                                               it->second.replay_rows_max);
        if (r.first != lv || r.second != why || it->second.at_us != at)
          bad("answer for room " + std::to_string(room) + ": got L=" + std::to_string(r.first) + " '" + r.second +
              "' want L=" + std::to_string(lv) + " '" + why + "'");
        jobs_out.erase(it);
      }
      relay->set_l_result(room, lv, at, 1.0, why);
      ++i;
    } else if (op == "end") {
      ++i;
    } else {
      bad("unknown op " + op);
    }
  }
  return res;
}

const char* const kScenarios[] = {"hello",         "hello_sec",   "hello_lan_clock",   "match",       "k1",          "hm_statue",  "hm_reset",
                                  "hm_ended",      "hm_ended2",   "hm_retired",  "hm_before_ds", "hm_off",
                                  "lossy",         "auto_l",      "party",       "party_hm",
                                  // QC-PARTY (3.5): host migration counts players
                                  "party_hm_players", "party_hm_single",
                                  // the 2.2 relay hotfix bounds (docs/V3_LANSRV.md §16)
                                  "auto_l_bounds", "auto_l_jobs", "mem_hist",    "backlog_cap", "mem_r_held",
                                  "hm_r_held",
                                  // v3.1 NAME-SEAT (RelayEvent::SeatMap)
                                  "seatmap",       "seatmap_party",
                                  // v3.1 L9 (the first game's spike filter)
                                  "auto_l_spike",
                                  // 3.5 LANSRV-OZET: the slow-player mark (B9) and the match summary (B10)
                                  "slow_calm",     "slow_steady", "slow_spiky",
                                  // 3.5 LANSRV-PAR: E12-2, the room's build pinned by the host; REJOIN-1 in a LAN room
                                  "e12",           "rejoin_k1",   "rejoin_host",
                                  // 3.5 BOT-2: BOT-1's takeover of a computer seat in a LAN room
                                  "take",          "take_host",   "take_off",      "take_free",
                                  // 3.6 C-LAN-GEC: B15 late fill in the C++ relay
                                  "late_fill",     "late_stall",  "late_two",      "late_stale",
                                  // 3.7 Y-LANESIT: ruling 296's settings (slow_mark_subst 60,300, late_stale 60)
                                  "late_296",
                                  // 3.7 N-GECIKME: the first game's L of a steady / an uneven lobby, everybody marked
                                  "first_steady",  "first_uneven", "late_both",
                                  // 3.6 DURUM-LANSRV: the round-start state (net/blt2-net/tests/seed.rs on the LAN harness)
                                  "seed_flow",     "seed_refuse", "seed_slow",     "seed_answer", "seed_host_gone",
                                  "seed_match_end", "seed_off",
                                  // 3.7 N-CILA (KI-2): the uploader is gone, the host plays on
                                  "seed_up_gone",
                                  // 3.6 SEED-KUYRUK (H-304): the stray-READY and refused-OPEN floods end the session
                                  "seed_flood",
                                  // 3.7 P-YEREL-LANSRV: the LAN match recording (relay_b5 + the Rust writer's file, byte for byte)
                                  "b5_lan",
                                  // 3.7 Y-NOKTA (H-410): the round points of a recorded LAN session (.b5p, byte for byte)
                                  "seed_points"};

}  // namespace

TEST(relay, transcripts) {
  size_t steps = 0, ins = 0, outs = 0, events = 0, ok = 0;
  for (const char* sc : kScenarios) {
    const ReplayResult r = replay(std::string("relay_") + sc + ".txt");
    std::printf("  relay_%s: %s (%zu steps, %zu in, %zu out, %zu events%s%s%s)\n", sc, r.ok ? "same" : "DIFFERENT",
                r.steps, r.ins, r.outs, r.events, r.jobs ? (", " + std::to_string(r.jobs) + " L jobs").c_str() : "",
                r.b5_files ? (", " + std::to_string(r.b5_files) + " B5 file(s) byte-identical").c_str() : "",
                r.b5p_files ? (", " + std::to_string(r.b5p_files) + " .b5p file(s) byte-identical").c_str() : "");
    steps += r.steps;
    ins += r.ins;
    outs += r.outs;
    events += r.events;
    ok += r.ok ? 1 : 0;
  }
  std::printf("  %zu/%zu transcripts, %zu steps, %zu datagrams in, %zu out, %zu events\n", ok,
              sizeof(kScenarios) / sizeof(kScenarios[0]), steps, ins, outs, events);
}

// 3.5 LANSRV-OZET: the slow-player mark and the match summary are observation only. With the two switches off the same
// inputs give the same datagrams, snapshots and counters as with them on, and no SlowMark / MatchLcap event.
TEST(relay, slow_mark_and_summary_switches_off) {
  for (const char* sc : {"slow_steady", "slow_spiky", "slow_calm"}) {
    const ReplayResult r = replay(std::string("relay_") + sc + ".txt", true);
    std::printf("  relay_%s with the switches off: %s (%zu steps, %zu datagrams out)\n", sc, r.ok ? "same" : "DIFFERENT", r.steps, r.outs);
    CHECK(r.ok);
    CHECK(r.steps > 1000);
  }
}

// The seam: the lobby's RelayPort calls (open with the room's hostmig, virtual stations, close) and the IO shell's
// RelayCore calls work through the base classes; party_supported() follows the party flag (owner answer 4).
TEST(relay, seam_and_party_supported) {
  RelayConfig c;
  Relay r(c, 1);
  RelayPort& port = r;
  CHECK(port.party_supported());
  wmnet::Ticket t0 = wmnet::Ticket::dev("s", "R", 0), t1 = wmnet::Ticket::dev("s", "R", 1);
  RoomOptions on;
  on.hostmig = true;
  auto id = port.open_room(10, "R", {{t0, 0, 0}, {t1, 1, 1}}, 600000000, false, on);
  CHECK(id.has_value());
  CHECK_EQ(r.rooms(), size_t(1));
  CHECK(r.snapshot().per_room[0].hostmig);
  port.set_virtuals(*id, {VirtualSpec{2, 1, "P", 3}});
  CHECK_EQ(r.snapshot().per_room[0].party.size(), size_t(1));
  port.close_room(*id);
  CHECK_EQ(r.rooms(), size_t(0));
  RoomOptions off;
  auto id2 = port.open_room(20, "R2", {{t0, 0, 0}}, 600000000, false, off);
  CHECK(!r.snapshot().per_room[0].hostmig);
  (void)id2;
  // hostmig off at the relay: a room asking for it does not get it
  RelayConfig c2;
  c2.host_statue = false;
  c2.party = false;
  Relay r2(c2, 1);
  CHECK(!r2.party_supported());
  r2.open_room(1, "X", {{t0, 0, 0}}, 1000, false, on);
  CHECK(!r2.snapshot().per_room[0].hostmig);
  // set_virtuals is ignored with party off
  r2.set_virtuals_at(1, 1, {VirtualSpec{2, 0, "P", 3}});
  CHECK(r2.snapshot().per_room[0].party.empty());
}

// The automatic-L background path (server.rs relay loop): with async_l a room whose parent runs a BSS without
// DataSharing gets a job every 10 s on the low-priority worker; its result is cached for the DS_OPEN.
TEST(relay, background_l_jobs) {
  RelayConfig c;
  c.autol.async_l = true;
  Relay r(c, 1);
  wmnet::Ticket t0 = wmnet::Ticket::dev("s", "R", 0);
  r.open_room_cfg(1, "R", {{t0, 0, 0}}, 600000000, true);
  // no parent session: no job
  CHECK(r.take_l_jobs(20000000).empty());
  r.background(30000000);  // no job either; the worker is never started
  CHECK_EQ(r.autol.counters.auto_l_runs, uint64_t(0));
}

// The 2.2 relay hotfix bounds (docs/V3_LANSRV.md §16): the C++ defaults are relay.rs RelayConfig::lan()'s (the
// transcripts write a bound field only where it differs from them, so a wrong default here would only show where a
// bound acts), and the R-1d counters stay out of the stats JSON until a bound acted.
TEST(relay, hotfix_bound_defaults) {
  const RelayConfig c;
  CHECK_EQ(c.r_backlog_max_bytes, size_t(2) << 20);  // R-1d: 2 MiB (was 8 MiB)
  CHECK_EQ(c.hist_bytes_max, size_t(64) << 20);      // R-1d
  CHECK_EQ(c.r_held_max, size_t(48) << 20);          // R-1d
  CHECK_EQ(c.autol.l_fill_max, L_FILL_MAX);          // R-1, = HIST_MAX
  CHECK_EQ(c.autol.l_fill_max, uint32_t(16384));
  CHECK_EQ(c.autol.l_replay_rows_max, size_t(1) << 18);  // R-1c
  CHECK_EQ(c.autol.l_job_rows_max, size_t(1) << 20);     // R-1c
  CHECK_EQ(c.autol.l_open_min_us, uint64_t(10000000));   // R-1b
  CHECK_EQ(R_IN_REC_BYTES, 2 * wmnet::MAX_RECORD + 256);
  CHECK_EQ(HIST_ENTRY_BYTES, size_t(16));
  Relay r(c, 1);
  CHECK(r.snapshot_json().find("\"mem\"") == std::string::npos);
  r.counters.mem.r_held_drops = 2;
  CHECK(r.snapshot_json().find(",\"mem\":{\"hist_refused\":0,\"r_held_drops\":2}") != std::string::npos);
  bool has = false;
  for (const auto& [k, v] : r.counters.fields()) has = has || (k == "mem.r_held_drops" && v == 2);
  CHECK(has);
}

// R-1c: an answer for a room that has closed since still frees its place among the jobs out (relay.rs
// set_l_result_why removes the room before looking it up).
TEST(relay, closed_room_answer_frees_its_job) {
  RelayConfig c;
  c.autol.async_l = true;
  Relay r(c, 1);
  r.autol.l_jobs_out[5] = 1234;  // a job handed out for room 5, which no longer exists
  r.set_l_result(5, 3, 1000, 1.0, "late");
  CHECK(r.autol.l_jobs_out.empty());
  CHECK_EQ(r.autol.counters.auto_l_runs, uint64_t(0));  // no room: no result applied
}

namespace {
// The client half of a B2W/2 session, enough to drive the relay's per-datagram history (R-1d) with real datagrams:
// a HELLO, then DATA datagrams with no records (each a new seq). No poll(): no timers, nobody times out.
struct Station {
  wmnet::Ticket ticket;
  std::unique_ptr<Link> link;
  Addr addr;
};

Station station_hello(Relay& r, uint64_t now, const std::string& room, uint8_t slot, uint64_t sid, uint64_t client_ms,
                      const Addr& a, const std::array<uint8_t, 8>* build = nullptr) {
  Station st;
  st.ticket = wmnet::Ticket::dev("s", room, slot);
  const wmnet::SessionKeys keys = st.ticket.session_keys(sid);
  st.link = std::make_unique<Link>(LinkConfig{}, sid, keys.c2s, keys.s2c);
  st.addr = a;
  wmnet::Hello h;
  h.ticket_id = st.ticket.id;
  h.mac = {0, 9, 0xBF, 0, 0, slot};
  h.client_time_ms = client_ms;
  if (build) h.build_hash = *build;   // [3.5 VERS-35] the room class the station carries
  const auto d = wmnet::build_hello(st.link->make_header(now, wmnet::KIND_HELLO), h, st.link->tx_key());
  r.on_datagram(now, a.ip, a.port, d.data(), d.size());
  return st;
}

void station_data(Relay& r, uint64_t now, Station& st) {
  const auto d = st.link->build_raw(now, {});
  r.on_datagram(now, st.addr.ip, st.addr.port, d.data(), d.size());
}

uint32_t open_dev_room(Relay& r, const std::string& name) {
  std::vector<RelayMember> ms;
  for (uint8_t s = 0; s < 8; ++s) ms.push_back({wmnet::Ticket::dev("s", name, s), s, s == 0 ? wmnet::role::PARENT : wmnet::role::CHILD});
  return r.open_room_cfg(1, name, ms, 600000000, true);
}

Addr test_addr(uint8_t host) { return Addr{(10u << 24) | (9u << 16) | host, 40000}; }
}  // namespace

// R-1d through real datagrams (relay.rs mem_bound_tests, which the transcripts cannot reach: a full history needs
// 16,384 datagrams of one session): a full history keeps HIST_MAX slots (trim before push; push-then-trim doubled
// it); a replaced session parks only its newest leg, shrunk to its length (the cap was 4 legs); all histories stay
// within hist_bytes_max, the refusals counted. hist_bytes() counts allocated capacity as relay.rs hist_bytes does.
TEST(relay, r1d_history_bounds_with_real_datagrams) {
  constexpr size_t E = HIST_ENTRY_BYTES;
  {
    Relay r(RelayConfig{}, 1);
    open_dev_room(r, "M");
    Station s0 = station_hello(r, 1000, "M", 0, 0x100, 10, test_addr(1));
    CHECK_EQ(r.sessions(), size_t(1));
    uint64_t now = 2000;
    for (int k = 0; k < 20000; ++k, now += 1000) station_data(r, now, s0);
    CHECK_EQ(r.hist_bytes(), HIST_MAX * E);
    Station s1 = station_hello(r, now, "M", 1, 0x200, 10, test_addr(2));
    for (int k = 0; k < 300; ++k, now += 1000) station_data(r, now, s1);
    CHECK_EQ(r.hist_bytes(), (HIST_MAX + 512) * E);
    // slot 1's runner restarts: the old session's history is parked shrunk (300 slots) and carried into the new one
    Station s1b = station_hello(r, now, "M", 1, 0x201, 20, test_addr(2));
    CHECK_EQ(r.counters.sessions_replaced, uint64_t(1));
    CHECK_EQ(r.hist_bytes(), (HIST_MAX + 300) * E);
    for (int k = 0; k < 100; ++k, now += 1000) station_data(r, now, s1b);
    CHECK_EQ(r.hist_bytes(), (HIST_MAX + 300 + 128) * E);
    // again: [the earlier leg, its own] -> only the newest leg stays (100 slots)
    Station s1c = station_hello(r, now, "M", 1, 0x202, 30, test_addr(2));
    CHECK_EQ(r.counters.sessions_replaced, uint64_t(2));
    CHECK_EQ(r.hist_bytes(), (HIST_MAX + 100) * E);
    CHECK(r.counters.mem.is_zero());
    (void)s1c;
  }
  {
    // eight seats, the budget three full segments: growth past it is refused (mem.hist_refused)
    RelayConfig c;
    c.hist_bytes_max = 3 * HIST_MAX * E;
    Relay r(c, 1);
    open_dev_room(r, "B");
    std::vector<Station> st;
    for (uint8_t s = 0; s < 8; ++s) st.push_back(station_hello(r, 1000, "B", s, 0x300 + s, 10, test_addr(10 + s)));
    CHECK_EQ(r.sessions(), size_t(8));
    uint64_t now = 2000;
    for (size_t k = 0; k < HIST_MAX + 2000; ++k, now += 1000)
      for (auto& x : st) station_data(r, now, x);
    CHECK(r.hist_bytes() <= c.hist_bytes_max + HIST_MAX * E);
    CHECK(r.hist_bytes() < 8 * HIST_MAX * E);
    CHECK(r.counters.mem.hist_refused > 0);
    CHECK_EQ(r.counters.mem.r_held_drops, uint64_t(0));
  }
}

namespace {
uint64_t wall_now_ms() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}
}  // namespace

// SEC5-REV-1 (relay_scenarios.rs lan_relay_accepts_clients_whatever_the_host_clock, far_future_hello_time_is_refused):
// LAN default: no future bound (the host's clock may be an hour off either way); with the dedicated value (15 min) 14
// minutes ahead is accepted and 16 minutes gets REJECT STALE_HELLO.
TEST(relay, hello_future_bound_is_dedicated_only) {
  const uint64_t now = wall_now_ms();
  CHECK_EQ(RelayConfig{}.hello_future_ms, uint64_t(0));
  int k = 0;
  for (uint64_t t : {now + 3600000, now - 3600000, now + 86400000}) {
    Relay r(RelayConfig{}, 1);
    open_dev_room(r, "L");
    Station s = station_hello(r, 1000, "L", 1, 0x500 + k++, t, test_addr(2));
    CHECK_EQ(r.sessions(), size_t(1));
    CHECK_EQ(r.counters.hello_rejected, uint64_t(0));
    (void)s;
  }
  RelayConfig c;
  c.hello_future_ms = 900000;
  {
    Relay r(c, 1);
    open_dev_room(r, "D");
    Station ok = station_hello(r, 1000, "D", 1, 0x600, now + 14 * 60000, test_addr(2));
    CHECK_EQ(r.sessions(), size_t(1));
    Station bad = station_hello(r, 2000, "D", 2, 0x601, now + 16 * 60000, test_addr(3));
    CHECK_EQ(r.sessions(), size_t(1));
    CHECK_EQ(r.counters.hello_rejected, uint64_t(1));
    CHECK_EQ(r.counters.hello_stale, uint64_t(1));
    (void)ok;
    (void)bad;
  }
}

// SEC5-REV-3 (relay_scenarios.rs forged_hellos_from_the_holders_address_are_bounded_too): forged HELLOs from the
// holder's own last verified address are charged to the failed-tag budget too: 20 tag checks, the rest refused.
TEST(relay, forged_hellos_from_the_holders_address_are_bounded) {
  RelayConfig c;
  c.hello_burst = 1000.0;  // the per-source table (also sized by it) must not be what refuses the forgeries
  Relay r(c, 1);
  open_dev_room(r, "F");
  Station holder = station_hello(r, 1000, "F", 1, 0x700, 10, test_addr(2));
  CHECK_EQ(r.sessions(), size_t(1));
  const wmnet::Ticket real = wmnet::Ticket::dev("s", "F", 1);
  wmnet::Ticket forged = real;
  forged.secret.fill(0x42);
  for (uint64_t k = 0; k < 200; ++k) {
    const wmnet::SessionKeys keys = forged.session_keys(0xF000 + k);
    Link l(LinkConfig{}, 0xF000 + k, keys.c2s, keys.s2c);
    wmnet::Hello h;
    h.ticket_id = real.id;
    h.client_time_ms = 99;
    const auto d = wmnet::build_hello(l.make_header(2000, wmnet::KIND_HELLO), h, l.tx_key());
    r.on_datagram(2000, holder.addr.ip, holder.addr.port, d.data(), d.size());
  }
  CHECK_EQ(r.counters.hello_bad_tag, uint64_t(20));
  CHECK_EQ(r.counters.hello_ticket_limited, uint64_t(180));
  (void)holder;
}

// 3.5 LANSRV-PAR: the SPLR v1 encoder of the set store (splr_enc.h) against the 13 golden vectors of SEY-6
// (net/blt2-net/tests/golden/splr_v1_vectors.txt, splr.rs encode_stream: the run flushed every BATCH sets), byte for byte.
TEST(relay, splr_encoder_golden_vectors) {
  const std::string path = std::string(LANSRV_GOLDEN_DIR) + "/../splr_v1_vectors.txt";
  std::FILE* fp = std::fopen(path.c_str(), "rb");
  CHECK(fp != nullptr);
  if (!fp) return;
  std::string text;
  char buf[4096];
  for (size_t k; (k = std::fread(buf, 1, sizeof buf, fp)) > 0;) text.append(buf, k);
  std::fclose(fp);
  struct V {
    std::vector<std::tuple<uint32_t, uint32_t, uint16_t, uint16_t, std::vector<uint8_t>>> sets;
    std::vector<uint8_t> enc;
    size_t batch = 0;
  };
  std::vector<V> vs;
  std::optional<V> cur;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t e = text.find('\n', pos);
    if (e == std::string::npos) e = text.size();
    const std::string line = text.substr(pos, e - pos);
    pos = e + 1;
    if (line.rfind("VECTOR ", 0) == 0) {
      cur = V{};
    } else if (!cur) {
      continue;
    } else if (line.rfind("SET ", 0) == 0) {
      const auto w = lt::split(line.substr(4));
      cur->sets.emplace_back(static_cast<uint32_t>(lt::u64(w[0])), static_cast<uint32_t>(lt::u64(w[1])),
                             static_cast<uint16_t>(std::stoul(w[2], nullptr, 16)), static_cast<uint16_t>(lt::u64(w[3])),
                             w[4] == "-" ? std::vector<uint8_t>() : lt::unhex(w[4]));
    } else if (line.rfind("BATCH ", 0) == 0) {
      cur->batch = static_cast<size_t>(lt::u64(line.substr(6)));
    } else if (line.rfind("ENCODED ", 0) == 0) {
      cur->enc = lt::unhex(line.substr(8));
    } else if (line == "END") {
      vs.push_back(std::move(*cur));
      cur.reset();
    }
  }
  CHECK_EQ(vs.size(), size_t(13));
  size_t same = 0;
  for (const V& v : vs) {
    lansrv::splr::Encoder enc;
    std::vector<uint8_t> out;
    for (size_t i = 0; i < v.sets.size(); ++i) {
      const auto& [ep, n, bm, dl, data] = v.sets[i];
      CHECK(enc.push(ep, n, bm, dl, data.data(), data.size(), &out) == lansrv::splr::EncError::None);
      if (v.batch > 0 && (i + 1) % v.batch == 0 && i + 1 < v.sets.size()) enc.flush(&out);
    }
    enc.flush(&out);
    same += out == v.enc ? 1 : 0;
  }
  std::printf("  SPLR encoder: %zu/%zu golden vectors byte for byte\n", same, vs.size());
  CHECK_EQ(same, vs.size());
}

// [3.5 VERS-35] a 3.1 app and a 3.5 app never share a room: the HELLO carries the room class (8 bytes of it), the host's pins the room and
// a child of another class gets REJECT BUILD_MISMATCH on its own link (E12-2). The 3.1 value is the live FreeBIOS class
// a2256438361c... (docs/v31/w1_VERS.md); the 3.5 value is any other (the real one comes from `blt2 --print-identity`, VERS-35 report).
TEST(relay, vers35_a_31_class_and_a_35_class_never_share_a_room) {
  const std::array<uint8_t, 8> c31 = {0xa2, 0x25, 0x64, 0x38, 0x36, 0x1c, 0xfa, 0x99};
  const std::array<uint8_t, 8> c35 = {0x35, 0x00, 0x35, 0x00, 0x35, 0x00, 0x35, 0x00};
  for (int dir = 0; dir < 2; ++dir) {   // 0: a 3.5 room, 3.1 child; 1: a 3.1 room, 3.5 child
    const auto& host_class = dir == 0 ? c35 : c31;
    const auto& child_class = dir == 0 ? c31 : c35;
    Relay r(RelayConfig{}, 1);
    open_dev_room(r, "V");
    Station host = station_hello(r, 1000, "V", 0, 0x900 + dir, 10, test_addr(1), &host_class);
    CHECK_EQ(r.sessions(), size_t(1));
    Station odd = station_hello(r, 1100, "V", 1, 0xa00 + dir, 10, test_addr(2), &child_class);
    CHECK_EQ(r.sessions(), size_t(1));   // refused: not admitted
    Station same = station_hello(r, 1200, "V", 2, 0xb00 + dir, 10, test_addr(3), &host_class);
    CHECK_EQ(r.sessions(), size_t(2));   // a child of the host's class is admitted
    (void)host;
    (void)odd;
    (void)same;
  }
}
