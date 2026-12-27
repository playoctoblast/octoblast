// app20/lansrv/src/relay_core.cpp -- see relay_core.h. Sessions, rooms, HELLO, liveness, K1, the F2 host statue and
// the R lane (relay.rs up to `on_reply`); DataSharing, timers and flush are in relay_ds.cpp, the V22 glue in
// relay_party.cpp. Each function names its relay.rs original; comments that explain a decision are relay.rs's.
#include "relay_core.h"
#include "relay_spect.h"   // 3.5 LANSRV-PAR
#include "replay_rec.h"    // 3.7 P-YEREL-LANSRV (b5::RelayState, complete for ~Relay)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace lansrv {

using namespace wmnet;

namespace {
inline uint64_t sat_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }
inline uint64_t sat_add(uint64_t a, uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

// util::unix_ms (SEC1-12: the HELLO time bound looks at the wall clock)
uint64_t wall_ms_now() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

OutItem control_item(const Record& r) {
  OutItem it;
  it.bytes = encode_framed(std::nullopt, r);
  it.prio = prio::CONTROL;
  it.key = 0;
  it.origin_us = 0;
  return it;
}
}  // namespace

// ------------------------------------------------------------------ counters

bool PartyCounters::is_zero() const {
  return rooms == 0 && virtuals == 0 && assoc_req == 0 && assoc_ok == 0 && assoc_refused == 0 && replies == 0 &&
         left == 0 && owner_left == 0 && statues == 0 && ds_driven == 0 && inputs_rx == 0 && inputs_not_owner == 0 &&
         inputs_stale == 0 && nv_mismatch == 0 && driven_fallback == 0;
}

bool HostmigCounters::is_zero() const {
  return statues == 0 && refused == 0 && ended_ds_open == 0 && ended == 0 && phantom_rounds == 0 &&
         phantom_round_copies == 0 && phantom_replies == 0 && beacons_kept == 0 && hello_retired == 0 &&
         assoc_refused == 0 && flag2_mismatch == 0 && parent_lost == 0;
}

std::vector<std::pair<std::string, uint64_t>> RelayCounters::fields() const {
  std::vector<std::pair<std::string, uint64_t>> f = {
      {"rx_dgrams", rx_dgrams}, {"rx_bytes", rx_bytes}, {"tx_dgrams", tx_dgrams}, {"tx_bytes", tx_bytes},
      {"malformed", malformed}, {"oversized", oversized}, {"unknown_session", unknown_session}, {"bad_tag", bad_tag},
      {"replayed", replayed}, {"hello_rx", hello_rx}, {"hello_ok", hello_ok},
      {"hello_unknown_ticket", hello_unknown_ticket}, {"hello_bad_tag", hello_bad_tag}, {"hello_replay", hello_replay},
      {"hello_stale", hello_stale}, {"hello_rate_limited", hello_rate_limited}, {"hello_rejected", hello_rejected},
      {"hello_dev_nonprivate", hello_dev_nonprivate}, {"hello_retransmit", hello_retransmit},
      {"sessions_created", sessions_created}, {"sessions_timeout", sessions_timeout}, {"sessions_left", sessions_left},
      {"sessions_replaced", sessions_replaced}, {"sessions_violation", sessions_violation},
      {"sessions_room_closed", sessions_room_closed}, {"violations", violations}, {"record_errors", record_errors},
      {"path_migrations", path_migrations}, {"path_validated", path_validated}, {"path_reverted", path_reverted},
      {"amp_limited", amp_limited}, {"items_kept", items_kept}, {"items_dropped", items_dropped},
      {"stale_epoch_drops", stale_epoch_drops}, {"rounds_rx", rounds_rx}, {"rounds_fanout", rounds_fanout},
      {"replies_fwd", replies_fwd}, {"assoc_req", assoc_req}, {"assoc_ok", assoc_ok}, {"assoc_fail", assoc_fail},
      {"assoc_timeout", assoc_timeout}, {"assoc_held", assoc_held}, {"assoc_resp_unclaimed", assoc_resp_unclaimed},
      {"disassoc", disassoc}, {"beacons_rx", beacons_rx}, {"beacons_pushed", beacons_pushed},
      {"ds_opened", ds_opened}, {"ds_closed", ds_closed}, {"ds_close_final", ds_close_final}, {"ds_drains", ds_drains},
      {"ds_drains_done", ds_drains_done}, {"ds_drains_expired", ds_drains_expired},
      {"ds_drain_resent", ds_drain_resent}, {"ds_halted", ds_halted}, {"ds_late_joins", ds_late_joins},
      {"ds_sets_composed", ds_sets_composed}, {"ds_sets_sent", ds_sets_sent}, {"ds_sets_resent", ds_sets_resent},
      {"ds_resend_echo", ds_resend_echo}, {"ds_resend_timer", ds_resend_timer},
      {"ds_resend_overdue", ds_resend_overdue}, {"ds_sets_redundant", ds_sets_redundant},
      {"ds_sets_fill", ds_sets_fill}, {"ds_resend_gap", ds_resend_gap}, {"ds_gap_kicks", ds_gap_kicks},
      {"ds_arrival_kicks", ds_arrival_kicks}, {"ds_inputs_rx", ds_inputs_rx}, {"ds_input_errors", ds_input_errors},
      {"ds_window_overrun", ds_window_overrun}, {"i1_asserts", i1_asserts}, {"i2_asserts", i2_asserts},
      {"i3_asserts", i3_asserts}, {"r_cap_violations", r_cap_violations}, {"r_backlogged", r_backlogged},
      {"r_backlog_peak", r_backlog_peak}, {"replies_without_round", replies_without_round},
      {"hello_ticket_limited", hello_ticket_limited}, {"epoch_resets", epoch_resets},
      {"echo_replies", echo_replies}, {"replies_out_of_order", replies_out_of_order},
      {"replies_out_of_window", replies_out_of_window}, {"child_leave_replies_kept", child_leave_replies_kept},
      {"beacon_push_skipped_stalled", beacon_push_skipped_stalled}, {"k1_statues", k1_statues},
      {"k1_ghost_replies", k1_ghost_replies}, {"k1_assoc_refused", k1_assoc_refused},
      {"k1_statues_removed", k1_statues_removed}, {"k1_fallback_native", k1_fallback_native},
  };
  if (!party.is_zero()) {
    const std::pair<const char*, uint64_t> p[] = {
        {"rooms", party.rooms}, {"virtuals", party.virtuals}, {"assoc_req", party.assoc_req},
        {"assoc_ok", party.assoc_ok}, {"assoc_refused", party.assoc_refused}, {"replies", party.replies},
        {"left", party.left}, {"owner_left", party.owner_left}, {"statues", party.statues},
        {"ds_driven", party.ds_driven}, {"inputs_rx", party.inputs_rx}, {"inputs_not_owner", party.inputs_not_owner},
        {"inputs_stale", party.inputs_stale}, {"nv_mismatch", party.nv_mismatch},
        {"driven_fallback", party.driven_fallback}};
    for (const auto& x : p) f.emplace_back(std::string("party.") + x.first, x.second);
  }
  if (!hostmig.is_zero()) {
    const std::pair<const char*, uint64_t> h[] = {
        {"statues", hostmig.statues}, {"refused", hostmig.refused}, {"ended_ds_open", hostmig.ended_ds_open},
        {"ended", hostmig.ended}, {"phantom_rounds", hostmig.phantom_rounds},
        {"phantom_round_copies", hostmig.phantom_round_copies}, {"phantom_replies", hostmig.phantom_replies},
        {"beacons_kept", hostmig.beacons_kept}, {"hello_retired", hostmig.hello_retired},
        {"assoc_refused", hostmig.assoc_refused}, {"flag2_mismatch", hostmig.flag2_mismatch},
        {"parent_lost", hostmig.parent_lost}};
    for (const auto& x : h) f.emplace_back(std::string("hostmig.") + x.first, x.second);
  }
  if (!mem.is_zero()) {
    f.emplace_back("mem.hist_refused", mem.hist_refused);
    f.emplace_back("mem.r_held_drops", mem.r_held_drops);
  }
  if (!late_fill.is_zero()) {   // 3.6 C-LAN-GEC (latefill.rs LateCounters, absent while all 0)
    const std::pair<const char*, uint64_t> l[] = {
        {"sessions", late_fill.sessions}, {"sets_filled", late_fill.sets_filled},
        {"substituted", late_fill.substituted}, {"late_inputs", late_fill.late_inputs}, {"carried", late_fill.carried},
        {"waits_set_busy", late_fill.waits_set_busy}, {"waits_not_idle", late_fill.waits_not_idle},
        {"waits_stale", late_fill.waits_stale}, {"waits_no_record", late_fill.waits_no_record}};
    for (const auto& x : l) f.emplace_back(std::string("late_fill.") + x.first, x.second);
  }
  return f;
}

// ------------------------------------------------------------------ room helpers

std::optional<uint64_t> Relay::Room::parent_sid() const {
  for (size_t s = 0; s < 8; ++s)
    if (slot_role[s] && *slot_role[s] == role::PARENT) return slot_session[s];
  return std::nullopt;
}

std::vector<uint64_t> Relay::Room::sessions() const {
  std::vector<uint64_t> v;
  for (const auto& x : slot_session)
    if (x) v.push_back(*x);
  return v;
}

// v3.1 NAME-SEAT: aid 0 for the parent's slot, the association's aid for every child and V22 virtual station, also
// while it stands as a K1 statue (a live association of the same slot wins over its statue).
std::array<uint8_t, 8> Relay::Room::seat_map() const {
  std::array<uint8_t, 8> m;
  m.fill(NO_AID);
  for (size_t s = 0; s < 8; ++s)
    if (slot_role[s] && *slot_role[s] == role::PARENT) m[s] = 0;
  for (const bool live : {false, true}) {
    for (size_t aid = 1; aid < 8; ++aid) {
      const auto& a = assoc[aid];
      if (a && a->statue != live && a->slot < 8) m[a->slot] = static_cast<uint8_t>(aid);
    }
  }
  return m;
}

void Relay::seat_map_poll() {
  for (auto& [id, r] : rooms_) {   // an ordered map: rooms in id order
    const std::array<uint8_t, 8> m = r.seat_map();
    if (m != r.seat_sent) {
      r.seat_sent = m;
      RelayEvent e;
      e.kind = RelayEvent::Kind::SeatMap;
      e.room = id;
      e.aids = m;
      events_.push_back(e);
    }
    // 3.7 X-GIRIS (relay.rs seat_map_poll): who is in the open DataSharing session
    const unsigned bits = r.ds ? r.ds->aid_bitmap : 0u;
    uint8_t slots = 0;
    for (size_t s = 0; s < 8; ++s)
      if (m[s] < 8 && (bits & (1u << m[s]))) slots = static_cast<uint8_t>(slots | (1u << s));
    if (slots != r.ds_slots_sent) {
      r.ds_slots_sent = slots;
      RelayEvent e;
      e.kind = RelayEvent::Kind::DsSlots;
      e.room = id;
      e.slot = slots;
      events_.push_back(e);
    }
  }
}

const char* Relay::drop_name(DropWhy w) {
  switch (w) {
    case DropWhy::Timeout:
      return "timeout";
    case DropWhy::Left:
      return "left";
    case DropWhy::Replaced:
      return "replaced";
    case DropWhy::Violation:
      return "violation";
    case DropWhy::QueueCap:
      return "queue_cap";
    case DropWhy::RoomClosed:
      return "room_closed";
    case DropWhy::BuildMismatch:
      return "build_mismatch";
  }
  return "other";
}

// ------------------------------------------------------------------ construction

Relay::Relay(RelayConfig c) : cfg(std::move(c)), hello_ip_limit_(HELLO_IP_SLOTS, cfg.hello_burst, cfg.hello_per_s) {
  autol.cfg = cfg.autol;
  if (!cfg.late_fill) autol.cfg.l_first_steady_ms = 0.0;   // 3.7 N-GECIKME: as before without late fill
  if (cfg.spectate) spect_ = std::make_unique<spect::RelaySpect>(cfg.hello_burst, cfg.hello_per_s);   // LANSRV-PAR
}

Relay::Relay(RelayConfig c, uint64_t seed)
    : cfg(std::move(c)), seeded_(Rng(seed)), hello_ip_limit_(HELLO_IP_SLOTS, cfg.hello_burst, cfg.hello_per_s) {
  autol.cfg = cfg.autol;
  if (!cfg.late_fill) autol.cfg.l_first_steady_ms = 0.0;   // 3.7 N-GECIKME: as before without late fill
  if (cfg.spectate) spect_ = std::make_unique<spect::RelaySpect>(cfg.hello_burst, cfg.hello_per_s);   // LANSRV-PAR
}

Relay::~Relay() = default;

void Relay::fill_rand(uint8_t* b, size_t n) {
  if (seeded_) {
    seeded_->fill(b, n);
  } else if (!os_random(b, n)) {
    // R-2: never abort; a path challenge only proves the address (the session keys protect the session)
    Rng r(static_cast<uint64_t>(last_now_) ^ 0x9E3779B97F4A7C15ull ^ reinterpret_cast<uintptr_t>(this));
    r.fill(b, n);
  }
}

void Relay::log_line(const std::string& s) const {
  if (cfg.log) std::fprintf(stderr, "[relay] %s\n", s.c_str());
}

void Relay::record_latency(uint64_t us) { latency.add(us); }

namespace {
std::string json_str(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      o.push_back('\\');
      o.push_back(static_cast<char>(c));
    } else if (c < 0x20) {
      char b[8];
      std::snprintf(b, sizeof b, "\\u%04x", c);
      o += b;
    } else {
      o.push_back(static_cast<char>(c));
    }
  }
  return o + "\"";
}

std::string json_hist(const HistSummary& h) {
  char b[256];
  std::snprintf(b, sizeof b,
                "{\"count\":%llu,\"min\":%llu,\"mean\":%.3f,\"p50\":%llu,\"p90\":%llu,\"p99\":%llu,\"p999\":%llu,\"max\":%llu}",
                (unsigned long long)h.count, (unsigned long long)h.min, h.mean, (unsigned long long)h.p50,
                (unsigned long long)h.p90, (unsigned long long)h.p99, (unsigned long long)h.p999, (unsigned long long)h.max);
  return b;
}

template <class T>
std::string json_opt(const std::optional<T>& v) {
  return v ? std::to_string(*v) : "null";
}
}  // namespace

std::string Relay::snapshot_json() const {
  const RelaySnapshot s = snapshot();
  std::string o = "{\"counters\":{";
  std::string party, hostmig, mem, late;
  bool first = true;
  for (const auto& [k, v] : s.counters.fields()) {
    if (k.compare(0, 6, "party.") == 0) {
      party += (party.empty() ? "" : ",") + json_str(k.substr(6)) + ":" + std::to_string(v);
    } else if (k.compare(0, 8, "hostmig.") == 0) {
      hostmig += (hostmig.empty() ? "" : ",") + json_str(k.substr(8)) + ":" + std::to_string(v);
    } else if (k.compare(0, 4, "mem.") == 0) {
      mem += (mem.empty() ? "" : ",") + json_str(k.substr(4)) + ":" + std::to_string(v);
    } else if (k.compare(0, 10, "late_fill.") == 0) {
      late += (late.empty() ? "" : ",") + json_str(k.substr(10)) + ":" + std::to_string(v);
    } else {
      o += (first ? "" : ",") + json_str(k) + ":" + std::to_string(v);
      first = false;
    }
  }
  char b[96];
  std::snprintf(b, sizeof b, "%.3f", s.autol.auto_l_ms_last);
  o += ",\"auto_l_runs\":" + std::to_string(s.autol.auto_l_runs) + ",\"auto_l_cached\":" +
       std::to_string(s.autol.auto_l_cached) + ",\"auto_l_cache_member_miss\":" +
       std::to_string(s.autol.auto_l_cache_member_miss) + ",\"auto_l_last\":" + std::to_string(s.autol.auto_l_last) +
       ",\"auto_l_ms_last\":" + b + ",\"auto_l_why\":" + json_str(s.autol.auto_l_why);
  if (!party.empty()) o += ",\"party\":{" + party + "}";
  if (!hostmig.empty()) o += ",\"hostmig\":{" + hostmig + "}";
  if (!mem.empty()) o += ",\"mem\":{" + mem + "}";  // R-1d: absent until a bound acted
  if (!late.empty()) o += ",\"late_fill\":{" + late + "}";  // 3.6 C-LAN-GEC: absent while all 0
  o += "},\"added_latency_us\":" + json_hist(s.added_latency_us) + ",\"processing_us\":" + json_hist(s.processing_us);
  o += ",\"sessions\":" + std::to_string(s.sessions) + ",\"rooms\":" + std::to_string(s.rooms) +
       ",\"per_session\":[],\"per_room\":[";
  for (size_t i = 0; i < s.per_room.size(); ++i) {
    const RoomSnap& r = s.per_room[i];
    std::string slots;
    for (size_t k = 0; k < r.k1_statue_slots.size(); ++k) slots += (k ? "," : "") + std::to_string(r.k1_statue_slots[k]);
    o += std::string(i ? "," : "") + "{\"room\":" + std::to_string(r.room) + ",\"name\":" + json_str(r.name) +
         ",\"sessions\":" + std::to_string(r.sessions) + ",\"bss_epoch\":" + std::to_string(r.bss_epoch) +
         ",\"associated\":" + std::to_string(r.associated) + ",\"ds_epoch\":" + json_opt(r.ds_epoch) +
         ",\"ds_l\":" + json_opt(r.ds_l) + ",\"ds_newest\":" + json_opt(r.ds_newest) +
         ",\"ds_halted\":" + (r.ds_halted ? "true" : "false") + ",\"k1_statues\":" + std::to_string(r.k1_statues) +
         ",\"k1_statue_slots\":[" + slots + "]" + (r.hostmig ? ",\"hostmig\":true" : "") + "}";
  }
  // R-3 diagnostics (additive; netprobe ignores unknown keys): the server's own RTT estimate of every session, the
  // value its clock produces (a 15.6 ms Windows tick quantized it to 0 or ~15.6 ms)
  o += "],\"rtt_sessions\":[";
  for (size_t i = 0; i < s.per_session.size(); ++i) {
    const SessionSnap& x = s.per_session[i];
    o += std::string(i ? "," : "") + "{\"room\":" + std::to_string(x.room) + ",\"slot\":" + std::to_string(x.slot) +
         ",\"srtt_us\":" + std::to_string(x.srtt_us) + ",\"rttvar_us\":" + std::to_string(x.rttvar_us) +
         ",\"min_rtt_us\":" + std::to_string(x.min_rtt_us) + "}";
  }
  return o + "]}";
}

// ------------------------------------------------------------------ rooms API

uint32_t Relay::open_room_cfg(uint64_t now, const std::string& name, const std::vector<RelayMember>& members,
                              uint64_t ttl_us, bool dev) {
  return open_room_hostmig(now, name, members, ttl_us, dev, cfg.host_statue);
}

uint32_t Relay::open_room_hostmig(uint64_t now, const std::string& name, const std::vector<RelayMember>& members,
                                  uint64_t ttl_us, bool dev, bool hostmig) {
  last_now_ = std::max(last_now_, now);
  const uint32_t id = next_room_id_++;
  Room room;
  room.name = name;
  room.hostmig = hostmig && cfg.host_statue;
  for (const auto& m : members) {
    if (m.slot > MAX_SLOT) continue;
    room.slot_role[m.slot] = m.role;
    TicketEntry t;
    t.ticket = m.ticket;
    t.room = id;
    t.slot = m.slot;
    t.role = m.role;
    t.dev = dev;
    t.expires_us = sat_add(now, ttl_us);
    tickets_[m.ticket.id] = std::move(t);
  }
  rooms_.emplace(id, std::move(room));
  return id;
}

std::optional<uint32_t> Relay::open_room(uint64_t now, const std::string& name, const std::vector<RelayMember>& members,
                                         uint64_t ttl_us, bool dev, const RoomOptions& opt) {
  // the lobby passes the room's own host-migration switch (the creator's caps), ANDed with the relay's flag
  return open_room_hostmig(now, name, members, ttl_us, dev, opt.hostmig);
}

// v3.1 LCAP (relay_lcap.rs Relay::set_room_l_max): the room's own ceiling, clamped to [L_MIN, the policy's max]
void Relay::set_room_l_max(uint32_t room, uint32_t l_max) {
  if (autol.cfg.policy.fixed) return;
  auto it = rooms_.find(room);
  if (it == rooms_.end()) return;
  it->second.lcache.l_max = std::min(std::max(l_max, L_MIN), autol.cfg.policy.max);
}

void Relay::close_room_at(uint64_t now, uint32_t id) {
  spect_close_room(now, id);   // 3.5 LANSRV-PAR
  auto it = rooms_.find(id);
  std::vector<uint64_t> sids = it != rooms_.end() ? it->second.sessions() : std::vector<uint64_t>{};
  for (uint64_t sid : sids) drop_session(now, sid, DropWhy::RoomClosed);
  for (auto t = tickets_.begin(); t != tickets_.end();) {
    if (t->second.room == id) {
      t = tickets_.erase(t);
    } else {
      ++t;
    }
  }
  rooms_.erase(id);
  party_close_room(id);
}

std::optional<std::string> Relay::room_name(uint32_t id) const {
  auto it = rooms_.find(id);
  if (it == rooms_.end()) return std::nullopt;
  return it->second.name;
}

std::vector<Outgoing> Relay::take_out() {
  std::vector<Outgoing> o;
  o.swap(out_);
  return o;
}

std::vector<RelayEvent> Relay::take_events() {
  std::vector<RelayEvent> e;
  e.swap(events_);
  return e;
}

uint64_t Relay::next_wakeup(uint64_t now) const { return sessions_.empty() ? now + 50000 : now + cfg.tick_us; }

std::optional<uint64_t> Relay::ds_newest(uint32_t room) const {
  auto it = rooms_.find(room);
  if (it == rooms_.end()) return std::nullopt;
  const RoomDs* d = it->second.ds ? &*it->second.ds : (it->second.ds_drain ? &*it->second.ds_drain : nullptr);
  if (!d) return std::nullopt;
  return d->seq->newest();
}

RelaySnapshot Relay::snapshot() const {
  RelaySnapshot snap;
  snap.counters = counters;
  snap.autol = autol.counters;
  snap.added_latency_us = latency.summary();
  snap.processing_us = proc_latency.summary();
  snap.sessions = sessions_.size();
  snap.rooms = rooms_.size();
  for (const auto& [id, s] : sessions_) {
    SessionSnap x;
    x.session_id = s.id;
    x.room = s.room;
    x.slot = s.slot;
    x.role = s.role;
    x.addr = s.addr;
    x.validated = s.path.validated;
    x.srtt_us = s.link->rtt.srtt_us();
    x.rttvar_us = s.link->rtt.rttvar_us();
    x.min_rtt_us = s.link->rtt.min_us();
    x.rx_loss_ppm = s.link->stats.rx_loss_ppm();
    x.r_backlog = s.r_backlog.size();
    snap.per_session.push_back(x);
  }
  std::stable_sort(snap.per_session.begin(), snap.per_session.end(), [](const SessionSnap& a, const SessionSnap& b) {
    return a.room != b.room ? a.room < b.room : a.slot < b.slot;
  });
  for (const auto& [id, r] : rooms_) {
    RoomSnap x;
    x.room = id;
    x.name = r.name;
    x.sessions = r.sessions().size();
    x.bss_epoch = r.bss_epoch;
    for (const auto& a : r.assoc) x.associated += a ? 1 : 0;
    if (r.ds) {
      x.ds_epoch = r.ds->epoch;
      x.ds_l = r.ds->seq->l;
      x.ds_newest = r.ds->seq->newest();
      x.ds_halted = r.ds->seq->is_halted();
      x.ds_asserts = r.ds->seq->asserts;
      x.ds_stats = r.ds->seq->stats;
    }
    for (uint8_t a = 1; a <= MAX_AID; ++a)
      if (r.assoc[a] && r.assoc[a]->statue) x.k1_statues = static_cast<uint16_t>(x.k1_statues | (1u << a));
    for (const auto& a : r.assoc)
      if (a && a->statue) x.k1_statue_slots.push_back(a->slot);
    x.party = party_snap(id);
    x.hostmig = r.hostmig;
    x.host_statue = r.hs;
    snap.per_room.push_back(std::move(x));
  }
  return snap;
}

// ------------------------------------------------------------------ automatic L in the background

std::vector<LJob> Relay::take_l_jobs(uint64_t now) {
  std::vector<LJob> jobs;
  if (autol.cfg.policy.fixed || !autol.cfg.async_l) return jobs;
  std::vector<uint32_t> ids;
  for (const auto& [id, r] : rooms_) ids.push_back(id);
  for (uint32_t id : ids) {
    Room& r = rooms_.at(id);
    const bool eligible = r.started && !r.ds && r.parent_sid().has_value();
    if (!eligible || now < r.lcache.last_l_job + 10000000) continue;
    const LMembers members = room_members_for_l(id);
    auto job = autol.take_job(now, id, r.lcache, true, members, [&] { return make_l_input(id, members); },
                              l_rows_bound(id, members));
    if (job) jobs.push_back(std::move(*job));
  }
  return jobs;
}

void Relay::set_l_result(uint32_t room, uint32_t l, uint64_t at_us, double ms, std::string why) {
  // R-1c: the room's job is answered (also when the room has closed since)
  autol.job_answered(room);
  auto it = rooms_.find(room);
  if (it == rooms_.end()) return;
  autol.set_result(it->second.lcache, l, at_us, ms, std::move(why));
}

void Relay::background(uint64_t now) {
  // server.rs relay loop: jobs every 1 s to the low-priority worker; results applied on this thread
  if (!autol.cfg.async_l) return;
  if (now >= last_l_poll_ + 1000000) {
    last_l_poll_ = now;
    // R-1c: answers first, so a room whose job is done is not taken as busy
    if (worker_)
      for (auto& r : worker_->take_results()) set_l_result(r.room, r.l, r.at_us, r.ms, std::move(r.why));
    for (auto& j : take_l_jobs(now)) {
      if (!worker_) worker_ = std::make_unique<AutoLWorker>(autol.cfg.on_worker_start);
      worker_->submit(std::move(j));
    }
  }
  if (worker_)
    for (auto& r : worker_->take_results()) set_l_result(r.room, r.l, r.at_us, r.ms, std::move(r.why));
}

// ------------------------------------------------------------------ receive

void Relay::note_sess_rtt(uint64_t now, uint32_t room_id, uint8_t slot, uint32_t rtt_us, bool in_ds) {
  if (slot >= 8 || rtt_us == 0) return;
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return;
  autol.sess.note(now, it->second.name, slot, rtt_us, in_ds);
}

void Relay::on_datagram(uint64_t now, Ip4 src_ip, uint16_t src_port, const uint8_t* data, size_t n) {
  // SEC-3 (B2W/3): a receive copy that the session's link opens in place (an oversized datagram is counted by the
  // inner function on its length alone)
  uint8_t buf[MAX_DATAGRAM];
  if (n <= MAX_DATAGRAM) std::memcpy(buf, data, n);
  on_datagram_inner(now, src_ip, src_port, buf, n);
  // R-1d: the R lanes' global bound, once the datagram is fully handled (a session is not disconnected in the middle
  // of one)
  if (r_held_ub_ > cfg.r_held_max) r_held_check(now);
}

void Relay::on_datagram_inner(uint64_t now, Ip4 src_ip, uint16_t src_port, uint8_t* data, size_t n) {
  last_now_ = std::max(last_now_, now);
  const Addr src{src_ip, src_port};
  ++counters.rx_dgrams;
  counters.rx_bytes += n;
  // v3 (V3-PUB): an oversized datagram is dropped before any parsing (counted on its own and as malformed)
  if (n > MAX_DATAGRAM) {
    ++counters.oversized;
    ++counters.malformed;
    return;
  }
  Header h;
  if (Header::decode(data, n, &h) != WireError::None) {
    ++counters.malformed;
    return;
  }
  if (h.kind == KIND_HELLO) {
    on_hello(now, src, h, data, n);
    return;
  }
  const uint64_t sid = h.session_id;
  // 3.5 LANSRV-PAR (SEY-5): a spectator session (a returning station; never in `sessions_`)
  if (cfg.spectate && spect_has(sid)) {
    spect_datagram(now, src, h, data, n);
    return;
  }
  RecvInfo info;
  uint64_t prev_rx_us = 0;
  {
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) {
      ++counters.unknown_session;
      return;
    }
    Session& s = it->second;
    if (!s.link->precheck(h.seq)) {
      ++s.link->stats.replayed;
      ++counters.replayed;
      return;
    }
    prev_rx_us = s.link->last_rx_us;
    const RecvError e = s.link->receive(now, h, data, n, &info);
    if (e == RecvError::BadTag) {
      ++counters.bad_tag;
      return;
    }
    if (e == RecvError::Replay) {
      ++counters.replayed;
      return;
    }
  }
  // address handling (NAT rebinding / roaming)
  note_source(sid, src, info.newest, n);
  // M8 close-out ruling 2: the lobby room's whole-session RTT history, one sample per new datagram
  {
    const Session& s = sessions_.at(sid);
    if (s.hist.empty() || s.hist.back().seq < h.seq) {
      note_sess_rtt(now, s.room, s.slot, static_cast<uint32_t>(s.link->rtt.latest_us()), s.ds.has_value());
    }
  }
  hist_push(now, sid, h.seq);
  {
    Session& s = sessions_.at(sid);
    // M8: the first datagram after a silence of the station's uplink, or any datagram of a station that still
    // misses sets while nothing carries one to it: its unacked sets go out again now
    const uint64_t gap = cfg.ds_gap_kick_us;
    if (s.ds && gap > 0) {
      if (prev_rx_us > 0 && sat_sub(now, prev_rx_us) >= gap) {
        s.ds->gap_kick = true;
        s.ds->scan_needed = true;
        ++counters.ds_gap_kicks;
      }
    }
    if (s.stalled) {
      s.stalled = false;
      const uint32_t room = s.room;
      const uint8_t slot = s.slot;
      member_event(now, room, slot, member_event::RESUMED, 0, 0);
    }
  }
  // V22: with the party flag off a PARTY_INPUT is an unknown record, exactly as before V22 (the datagram is dropped)
  std::vector<Framed> frames;
  WireError pe = parse_records(data + HEADER_LEN, n - HEADER_LEN - TAG_LEN, &frames);
  if (pe == WireError::None && !cfg.party) {
    for (const auto& f : frames)
      if (std::holds_alternative<PartyInput>(f.rec)) pe = WireError::UnknownRecord;
  }
  if (pe != WireError::None) {
    ++counters.record_errors;
    violation(now, sid, "malformed records");
    return;
  }
  cur_echo_sent_ = info.echo_sent_us;
  for (auto& f : frames) {
    if (!sessions_.count(sid)) return;
    if (f.rseq) {
      std::vector<Record> recs;
      {
        Link& link = *sessions_.at(sid).link;
        const size_t held = link.r_in_buffered();
        link.recv_r(now, *f.rseq, std::move(f.rec), &recs);
        // R-1d: a record now waiting for an earlier one
        r_held_ub_ += sat_sub(link.r_in_buffered(), held) * R_IN_REC_BYTES;
      }
      for (auto& r : recs) {
        if (!sessions_.count(sid)) return;
        handle_r(now, sid, std::move(r));
      }
    } else {
      handle_unreliable(now, sid, std::move(f.rec));
    }
  }
  // M8 arrival rule (after this datagram's DS_ACK was applied): the station is alive, its set ack has not moved for
  // two frames while sets are unacked (it waits for a set: downlink silence), and nothing carried a set to it for
  // about a frame: its window goes out again now, about once per frame
  const uint64_t fr = cfg.link.frame_us;
  if (cfg.set_fill && cfg.ds_gap_kick_us > 0) {
    auto it = sessions_.find(sid);
    if (it != sessions_.end() && it->second.ds) {
      SessDs& sd = *it->second.ds;
      if (!sd.gap_kick && !sd.tx.empty() && now >= sd.ack_moved_us + 2 * fr &&
          now >= sd.last_set_tx_us + cfg.ds_kick_after_us) {
        sd.gap_kick = true;
        sd.scan_needed = true;
        ++counters.ds_arrival_kicks;
      }
    }
  }
}

void Relay::note_source(uint64_t sid, const Addr& src, bool newest, size_t len) {
  auto it = sessions_.find(sid);
  if (it == sessions_.end()) return;
  Session& s = it->second;
  if (src != s.addr) {
    if (newest && !s.path.validated && s.path.prev_addr && *s.path.prev_addr == src) {
      // the previous, validated path is alive and newer: undo a migration that was not validated
      s.addr = src;
      s.path.validated = true;
      s.path.challenge.reset();
      s.path.prev_addr.reset();
      ++counters.path_reverted;
    } else if (newest) {
      const Addr old = s.addr;
      if (s.path.validated) s.path.prev_addr = old;
      s.addr = src;
      s.path.validated = false;
      s.path.bytes_in = 0;
      s.path.bytes_out = 0;
      s.path.challenge.reset();
      s.path.tries = 0;
      s.path.sent_us = 0;
      ++counters.path_migrations;
    }
  }
  if (!s.path.validated && src == s.addr) s.path.bytes_in += len;
}

// SEC1-15 (relay.rs hello_rate_ok): before the tag check: the per-source table and the ticket's FAILED-tag budget,
// peeked (a HELLO that verifies costs it nothing) for every source, the holder's last verified address included
// (SEC5-REV-3: a spoofer on that address would otherwise get unbounded tag checks).
bool Relay::hello_rate_ok(uint64_t now, Ip4 ip, const TicketId& id) {
  if (!hello_ip_limit_.allow(now, ip)) return false;
  auto it = tickets_.find(id);
  if (it == tickets_.end()) return false;
  auto peek = it->second.hello_fail_bucket;
  if (!bucket_take(&peek, now, cfg.hello_fail_burst, cfg.hello_fail_per_s)) {
    ++counters.hello_ticket_limited;
    return false;
  }
  return true;
}

void Relay::send_reject(uint64_t now, const Addr& src, const Ticket& t, uint64_t sid, uint8_t reason) {
  const SessionKeys keys = t.session_keys(sid);
  Link l(cfg.link, sid, keys.s2c, keys.c2s);
  // SEC-3 (Rust send_reject): a random seq in the upper half, so two REJECTs (and a later session's seq 1, 2, ...)
  // never share a nonce under this s2c key
  uint8_t rb[4];
  fill_rand(rb, 4);
  l.set_next_seq(0x80000000u | ((uint32_t(rb[0]) | uint32_t(rb[1]) << 8 | uint32_t(rb[2]) << 16 | uint32_t(rb[3]) << 24) & 0x7FFFFFFEu));
  Reject r;
  r.reason = reason;
  for (auto& d : l.build(now, {control_item(r)}, false).datagrams) out_.push_back({src.ip, src.port, std::move(d.bytes), 0});
  ++counters.hello_rejected;
}

Record Relay::welcome_record(uint8_t role_, uint8_t slot) const {
  Welcome w;
  w.proto = PROTO_VERSION;
  w.role = role_;
  w.slot = slot;
  w.mode = cfg.mode;
  w.max_stations = static_cast<uint8_t>(MAX_STATIONS);
  w.t_drop_ms = static_cast<uint32_t>(cfg.t_drop_us / 1000);
  w.server_flags = cfg.party ? server_flags::PARTY : 0;
  return w;
}

void Relay::on_hello(uint64_t now, const Addr& src, const Header& h, uint8_t* data, size_t n) {
  ++counters.hello_rx;
  // SEC-3 (B2W/3): proto, flags and ticket_id are the HELLO's clear part; the rest (MAC, build, ROM hash, clock) is
  // read from an opened copy once the tag verified
  uint16_t hflags = 0;
  TicketId tid{};
  if (!wmnet::hello_clear(data, n, &hflags, &tid)) {
    ++counters.malformed;
    return;
  }
  if (hflags != 0) {
    // 3.5 LANSRV-PAR (SEY-5): a spectator HELLO (flags SPECTATOR): a returning station
    if (cfg.spectate && spect_hello(now, src, h, data, n)) return;
    ++counters.malformed;
    return;
  }
  // Unknown ticket: one lookup, no state kept (cheapest check first; an off-path flood from spoofed sources ends here)
  if (!tickets_.count(tid)) {
    if (cfg.spectate && spect_flagless(tid)) return;
    ++counters.hello_unknown_ticket;
    return;
  }
  if (!hello_rate_ok(now, src.ip, tid)) {
    ++counters.hello_rate_limited;
    return;
  }
  const uint64_t sid = h.session_id;
  auto tit = tickets_.find(tid);
  if (tit == tickets_.end()) return;
  const Ticket ticket = tit->second.ticket;
  const uint32_t room_id = tit->second.room;
  const uint8_t slot = tit->second.slot, role_ = tit->second.role;
  const std::optional<uint64_t> live = tit->second.live;
  const bool dev = tit->second.dev;
  if (dev && !ip4_is_private(src.ip)) {
    ++counters.hello_dev_nonprivate;
    return;
  }
  const SessionKeys keys = ticket.session_keys(sid);
  uint8_t plain[HELLO_LEN];
  std::memcpy(plain, data, n);  // n == HELLO_LEN (Header::decode)
  if (!wmnet::open_datagram(keys.c2s, plain, n)) {
    ++counters.hello_bad_tag;
    bucket_take(&tit->second.hello_fail_bucket, now, cfg.hello_fail_burst, cfg.hello_fail_per_s);  // SEC1-15
    return;
  }
  Hello hello;
  if (Hello::decode(plain + HEADER_LEN, n - HEADER_LEN - TAG_LEN, &hello) != WireError::None) {
    ++counters.malformed;
    return;
  }
  // SEC1-15: authenticated: the verified-HELLO bucket (hello_ticket_limited counts its refusals too)
  if (!bucket_take(&tit->second.hello_bucket, now, cfg.hello_burst, cfg.hello_per_s)) {
    ++counters.hello_ticket_limited;
    ++counters.hello_rate_limited;
    return;
  }
  // V3-HOSTMIG F2: the old host of a host statue never rebinds into the statue's seat (authenticated HELLOs only)
  if (tit->second.retired_statue) {
    ++counters.hostmig.hello_retired;
    send_reject(now, src, ticket, sid, reject_reason::ROOM_CLOSED);
    return;
  }
  // HELLO retransmission for the live session (a fresh seq; from a new address it migrates the session like any
  // newest datagram, e.g. when the client's NAT mapping changed before WELCOME)
  if (live && *live == sid) {
    auto sit = sessions_.find(sid);
    if (sit == sessions_.end()) return;
    Session& s = sit->second;
    std::optional<RecvInfo> fresh;
    if (s.link->precheck(h.seq)) {
      RecvInfo info;
      if (s.link->receive(now, h, data, n, &info) == RecvError::None) fresh = info;
    }
    bool accepted = false;
    if (fresh && (src == s.addr || fresh->newest)) {
      note_source(sid, src, fresh->newest, n);
      accepted = true;
    }
    if (accepted) {
      ++counters.hello_retransmit;
      const Record w = welcome_record(role_, slot);
      auto s2 = sessions_.find(sid);
      if (s2 == sessions_.end()) return;
      s2->second.items.push_back(control_item(w));
    } else {
      ++counters.hello_replay;
    }
    return;
  }
  {
    const TicketEntry& t = tickets_.at(tid);
    if (std::find(t.retired.begin(), t.retired.end(), sid) != t.retired.end()) {
      ++counters.hello_replay;
      return;
    }
    if (hello.client_time_ms <= t.last_hello_ms) {
      ++counters.hello_stale;
      return;
    }
    // SEC1-12: a time far ahead of the relay's wall clock (authenticated, so the refusal is answered; counted
    // with the stale HELLOs)
    if (cfg.hello_future_ms > 0 &&
        hello.client_time_ms > wall_ms_now() + cfg.hello_future_ms) {
      ++counters.hello_stale;
      send_reject(now, src, ticket, sid, reject_reason::STALE_HELLO);
      return;
    }
    if (!t.used && now > t.expires_us) {
      send_reject(now, src, ticket, sid, reject_reason::EXPIRED);
      return;
    }
  }
  if (sessions_.count(sid) || spect_has(sid)) {
    // session id collision with another ticket's session
    ++counters.hello_replay;
    return;
  }
  if (hello.proto != PROTO_VERSION) {
    send_reject(now, src, ticket, sid, reject_reason::VERSION);
    return;
  }
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end()) {
    send_reject(now, src, ticket, sid, reject_reason::ROOM_CLOSED);
    return;
  }
  {
    Room& room = rit->second;
    const auto build = std::make_pair(hello.build_hash, hello.rom_sha1);
    // E12-2 (relay.rs on_hello, CILA-SRV): the host (the PARENT) decides the room's build. A child that connects before
    // the host is admitted whatever its build (a provisional pin); the host's HELLO then replaces the pin and every
    // child of another build gets REJECT BUILD_MISMATCH on its own link, never the host. Once the host has pinned the
    // room, a HELLO of another build is refused as before.
    std::vector<uint64_t> evict;
    if (role_ == role::PARENT) {
      if (room.build && *room.build != build && room.build_by_parent) {
        send_reject(now, src, ticket, sid, reject_reason::BUILD_MISMATCH);
        return;
      }
      if (!room.build_by_parent) {
        // provisional pin (set by an earlier child): evict every admitted child whose build differs from the host's,
        // even when the pin already equals the host's build
        for (size_t sl = 0; sl < 8; ++sl)
          if (room.slot_build[sl] && room.slot_session[sl] && *room.slot_build[sl] != build && sl != slot)
            evict.push_back(*room.slot_session[sl]);
        room.build = build;
      }
      room.build_by_parent = true;
    } else {
      if (room.build && *room.build != build && room.build_by_parent) {
        send_reject(now, src, ticket, sid, reject_reason::BUILD_MISMATCH);
        return;
      }
      if (!room.build) room.build = build;
    }
    room.slot_build[slot] = build;
    for (uint64_t other : evict) drop_session(now, other, DropWhy::BuildMismatch);
  }
  // accept: replace a previous live session of this ticket
  if (live) drop_session(now, *live, DropWhy::Replaced);
  auto link = std::make_unique<Link>(cfg.link, sid, keys.s2c, keys.c2s);
  if (link->receive(now, h, data, n, nullptr) != RecvError::None) return;
  std::array<uint8_t, 8> ch{};
  fill_rand(ch.data(), ch.size());
  Session s;
  s.id = sid;
  s.addr = src;
  s.link = std::move(link);
  s.room = room_id;
  s.slot = slot;
  s.role = role_;
  s.ticket_id = tid;
  s.path.validated = false;
  s.path.challenge = ch;
  s.path.sent_us = now;
  s.path.tries = 1;
  s.path.bytes_in = n;
  // carry the slot's recent history over (M5): at most HIST_US old
  rit = rooms_.find(room_id);
  if (rit != rooms_.end()) {
    std::vector<HistSeg> prev = std::move(rit->second.slot_hist[slot]);
    rit->second.slot_hist[slot].clear();
    prev.erase(std::remove_if(prev.begin(), prev.end(),
                              [&](const HistSeg& seg) { return seg.empty() || sat_sub(now, seg.back().t_us) > HIST_US; }),
               prev.end());
    s.hist_prev = std::move(prev);
  }
  s.items.push_back(control_item(welcome_record(role_, slot)));
  PathChallenge pc;
  pc.data = ch;
  s.items.push_back(control_item(pc));
  // current beacon for scanners
  if (rit != rooms_.end() && role_ == role::CHILD && rit->second.beacon) {
    OutItem it;
    it.bytes = rit->second.beacon->second;
    it.prio = prio::U;
    s.items.push_back(std::move(it));
  }
  sessions_.emplace(sid, std::move(s));
  {
    TicketEntry& t = tickets_.at(tid);
    t.live = sid;
    t.used = true;
    t.last_hello_ms = hello.client_time_ms;
  }
  rit = rooms_.find(room_id);
  if (rit != rooms_.end()) rit->second.slot_session[slot] = sid;
  ++counters.hello_ok;
  ++counters.sessions_created;
  if (cfg.log) {
    char b[160];
    std::snprintf(b, sizeof b, "session %016llx room %u slot %u role %u from %s", static_cast<unsigned long long>(sid),
                  room_id, unsigned(slot), unsigned(role_), src.str().c_str());
    log_line(b);
  }
  member_event(now, room_id, slot, member_event::JOINED, 0, 0);
  RelayEvent ev;
  ev.kind = RelayEvent::Kind::MemberState;
  ev.room = room_id;
  ev.slot = slot;
  ev.state = "connected";
  ev.rtt_ms = 0;
  events_.push_back(ev);
}

// ------------------------------------------------------------------ helpers

void Relay::violation(uint64_t now, uint64_t sid, const char* what) {
  ++counters.violations;
  bool over = false;
  auto it = sessions_.find(sid);
  if (it != sessions_.end()) {
    ++it->second.violations;
    over = it->second.violations > cfg.max_violations;
  }
  if (cfg.log) std::fprintf(stderr, "[relay] violation by %016llx: %s\n", static_cast<unsigned long long>(sid), what);
  if (over) drop_session(now, sid, DropWhy::Violation);
}

bool Relay::queue_r(uint64_t now, uint64_t sid, const Record& rec, uint64_t tag, bool sparse, uint64_t origin) {
  const size_t max_n = cfg.r_backlog_max, max_b = cfg.r_backlog_max_bytes;
  bool over = false;
  {
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) return false;
    Session& s = it->second;
    if (s.r_backlog.empty()) {
      const size_t before = s.link->r_unacked_bytes();
      if (s.link->queue_r(rec, tag, sparse, origin)) {
        // R-1d: what all R lanes hold (checked after the datagram)
        r_held_ub_ += s.link->r_unacked_bytes() - before + R_REC_OVERHEAD;
        return true;
      }
    }
    const size_t len = encode_framed(uint32_t(0), rec).size();
    if (s.r_backlog.size() >= max_n || s.r_backlog_bytes + len > max_b) {
      over = true;
    } else {
      r_held_ub_ += len + R_REC_OVERHEAD;
      s.r_backlog_bytes += len;
      s.r_backlog.push_back(Backlogged{rec, tag, sparse, origin, len});
      ++counters.r_backlogged;
      counters.r_backlog_peak = std::max<uint64_t>(counters.r_backlog_peak, s.r_backlog.size());
    }
  }
  if (over) {
    ++counters.r_cap_violations;
    drop_session(now, sid, DropWhy::QueueCap);
    return false;
  }
  return true;
}

// R-1d: bytes held on a session's R lanes (see R_REC_OVERHEAD).
size_t Relay::r_held_of(const Session& s) {
  return s.r_backlog_bytes + s.r_backlog.size() * R_REC_OVERHEAD + s.link->r_unacked_bytes() +
         s.link->r_unacked() * R_REC_OVERHEAD + s.link->r_in_buffered() * R_IN_REC_BYTES;
}

size_t Relay::r_held_bytes() const {
  size_t total = 0;
  for (const auto& [id, s] : sessions_) total += r_held_of(s);
  return total;
}

// R-1d: all sessions' R lanes together hold at most cfg.r_held_max. Above it the sessions holding the most are
// disconnected (QUEUE_CAP), largest first (ties: the larger session id first, as relay.rs sorts (held, sid)
// descending), until the rest holds at most 3/4 of it. Recounts r_held_ub_. Called at every poll and after a
// datagram that took the running total over the bound.
void Relay::r_held_check(uint64_t now) {
  const size_t total = r_held_bytes();
  r_held_ub_ = total;
  if (total <= cfg.r_held_max) return;
  std::vector<std::pair<size_t, uint64_t>> by_size;
  for (const auto& [id, s] : sessions_) by_size.emplace_back(r_held_of(s), s.id);
  std::sort(by_size.begin(), by_size.end(), [](const auto& a, const auto& b) { return b < a; });
  const size_t low = cfg.r_held_max / 4 * 3;
  size_t left = total;
  for (const auto& [held, sid] : by_size) {
    if (left <= low) break;
    left -= held;
    ++counters.r_cap_violations;
    ++counters.mem.r_held_drops;
    drop_session(now, sid, DropWhy::QueueCap);
  }
  r_held_ub_ = r_held_bytes();
}

// One automatic-L history sample per datagram with a new highest seq; the history keeps HIST_US (>= the 60 s
// automatic L uses, PLAN §3.6), with a hard cap for memory. R-1d: the oldest entries go before the push (the same
// entries stay as with push-then-trim), so a full history keeps HIST_MAX slots (256 KB) instead of doubling to
// 512 KB; and it grows only while all histories fit cfg.hist_bytes_max (otherwise it keeps its capacity and drops
// its oldest entry).
void Relay::hist_push(uint64_t now, uint64_t sid, uint32_t seq) {
  bool full = false;
  size_t cap = 0;
  {
    Session& s = sessions_.at(sid);
    if (!(s.hist.empty() || s.hist.back().seq < seq)) return;
    while (s.hist.size() >= HIST_MAX || (!s.hist.empty() && sat_sub(now, s.hist.front().t_us) > HIST_US))
      s.hist.pop_front();
    full = s.hist.size() == s.hist.capacity();
    cap = s.hist.capacity();
  }
  const bool grow = !full || cap == 0 || hist_may_grow(now, cap * HIST_ENTRY_BYTES);
  Session& s = sessions_.at(sid);
  if (!grow) s.hist.pop_front();
  s.hist.push_back(HistEntry{now, seq, static_cast<uint32_t>(s.link->rtt.latest_us())});
  hist_bytes_ub_ += (s.hist.capacity() - cap) * HIST_ENTRY_BYTES;
}

// R-1d: may a live history grow by `add` bytes within cfg.hist_bytes_max? hist_bytes_ub_ only adds growth, so a no
// is checked against an exact recount (at most every HIST_RECOUNT_US).
bool Relay::hist_may_grow(uint64_t now, size_t add) {
  const size_t max = cfg.hist_bytes_max;
  if (hist_bytes_ub_ + add <= max) return true;
  if (!hist_recount_us_ || sat_sub(now, *hist_recount_us_) >= HIST_RECOUNT_US) {
    hist_recount_us_ = now;
    hist_bytes_ub_ = hist_bytes();
    if (hist_bytes_ub_ + add <= max) return true;
  }
  ++counters.mem.hist_refused;
  return false;
}

// R-1d: bytes allocated by all automatic-L histories (every session's live and earlier segments, every room's
// parked segments).
size_t Relay::hist_bytes() const {
  size_t total = 0;
  for (const auto& [id, s] : sessions_) {
    total += s.hist.capacity() * HIST_ENTRY_BYTES;
    for (const auto& g : s.hist_prev) total += g.capacity() * HIST_ENTRY_BYTES;
  }
  for (const auto& [id, r] : rooms_)
    for (const auto& segs : r.slot_hist)
      for (const auto& g : segs) total += g.capacity() * HIST_ENTRY_BYTES;
  return total;
}

void Relay::queue_item(uint64_t sid, const Record& rec, uint8_t prio_, uint64_t origin) {
  auto it = sessions_.find(sid);
  if (it == sessions_.end()) return;
  Session& s = it->second;
  if (s.items.size() >= 128) {
    // latest-wins lanes: drop the oldest unreliable item
    auto pos = std::find_if(s.items.begin(), s.items.end(), [](const OutItem& i) { return i.prio >= prio::U; });
    if (pos == s.items.end()) return;
    s.items.erase(pos);
  }
  OutItem i;
  i.bytes = encode_framed(std::nullopt, rec);
  i.prio = prio_;
  i.key = 0;
  i.origin_us = origin;
  s.items.push_back(std::move(i));
}

void Relay::member_event(uint64_t now, uint32_t room, uint8_t slot, uint8_t event, uint8_t reason, uint16_t silent_ms) {
  auto it = rooms_.find(room);
  if (it == rooms_.end()) return;
  const Room& r = it->second;
  const uint8_t aid = r.slot_aid[slot & 7] ? *r.slot_aid[slot & 7] : NO_AID;
  uint32_t ae = 0;
  if (r.slot_aid[slot & 7] && r.assoc[*r.slot_aid[slot & 7]]) ae = r.assoc[*r.slot_aid[slot & 7]]->assoc_epoch;
  std::vector<uint64_t> targets;
  for (size_t s = 0; s < 8; ++s)
    if (s != slot && r.slot_session[s]) targets.push_back(*r.slot_session[s]);
  MemberEvent m;
  m.slot = slot;
  m.aid = aid;
  m.event = event;
  m.reason = reason;
  m.silent_ms = silent_ms;
  m.assoc_epoch = ae;
  const Record rec = m;
  for (uint64_t t : targets) queue_r(now, t, rec, 0, false, 0);
}

void Relay::scan_all(uint32_t room_id) {
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return;
  for (uint64_t x : it->second.sessions()) {
    auto s = sessions_.find(x);
    if (s != sessions_.end() && s->second.ds) s->second.ds->scan_needed = true;
  }
}

void Relay::drop_session(uint64_t now, uint64_t sid, DropWhy why) {
  auto it = sessions_.find(sid);
  if (it == sessions_.end()) return;
  Session s = std::move(it->second);
  sessions_.erase(it);
  switch (why) {
    case DropWhy::Timeout:
      ++counters.sessions_timeout;
      break;
    case DropWhy::Left:
    case DropWhy::BuildMismatch:
      ++counters.sessions_left;
      break;
    case DropWhy::Replaced:
      ++counters.sessions_replaced;
      break;
    case DropWhy::Violation:
    case DropWhy::QueueCap:
      ++counters.sessions_violation;
      break;
    case DropWhy::RoomClosed:
      ++counters.sessions_room_closed;
      break;
  }
  if (cfg.log) {
    char b[120];
    std::snprintf(b, sizeof b, "drop session %016llx slot %u (%s)", static_cast<unsigned long long>(sid),
                  unsigned(s.slot), drop_name(why));
    log_line(b);
  }
  if (why == DropWhy::Left) {   // 3.5 VI-1 (relay.rs drop_session)
    RelayEvent le;
    le.kind = RelayEvent::Kind::MemberLeft;
    le.room = s.room;
    le.slot = s.slot;
    events_.push_back(le);
  }
  std::optional<uint8_t> bye;
  switch (why) {
    case DropWhy::Replaced:
      bye = bye_reason::REPLACED;
      break;
    case DropWhy::Violation:
      bye = bye_reason::PROTOCOL;
      break;
    case DropWhy::QueueCap:
      bye = bye_reason::QUEUE_CAP;
      break;
    case DropWhy::RoomClosed:
      bye = bye_reason::ROOM_CLOSED;
      break;
    case DropWhy::Timeout:
      bye = bye_reason::TIMEOUT;
      break;
    case DropWhy::Left:
      break;
    case DropWhy::BuildMismatch:
      bye = 0;
      break;
  }
  if (bye) {
    // E12-2: a child of another build than its host's gets the REJECT of the HELLO path (on its own link)
    std::vector<OutItem> items;
    if (why == DropWhy::BuildMismatch) {
      Reject rj;
      rj.reason = reject_reason::BUILD_MISMATCH;
      items.push_back(control_item(rj));
    } else {
      Bye b;
      b.reason = *bye;
      items.push_back(control_item(b));
    }
    for (auto& d : s.link->build(now, items, false).datagrams)
      out_.push_back({s.addr.ip, s.addr.port, std::move(d.bytes), 0});
  }
  {
    auto t = tickets_.find(s.ticket_id);
    if (t != tickets_.end()) {
      if (t->second.live && *t->second.live == sid) t->second.live.reset();
      t->second.retired.push_back(sid);
      if (t->second.retired.size() > 32) t->second.retired.pop_front();
    }
  }
  const uint32_t room_id = s.room;
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end()) {
      Room& room = rit->second;
      if (room.slot_session[s.slot] && *room.slot_session[s.slot] == sid) room.slot_session[s.slot].reset();
      // keep this slot's history for its next session (M5): the lobby -> match hop needs the one previous leg (a
      // runner opens a new relay session at every WM INITIALIZE). R-1d: keep only the newest leg (cap 4 -> 1), so a
      // seat holds at most a live + a parked segment; a parked history never grows again: shrink it (same entries)
      std::vector<HistSeg> segs = std::move(s.hist_prev);
      HistSeg last = std::move(s.hist);
      last.shrink_to_fit();
      segs.push_back(std::move(last));
      segs.erase(std::remove_if(segs.begin(), segs.end(),
                                [&](const HistSeg& seg) { return seg.empty() || sat_sub(now, seg.back().t_us) > HIST_US; }),
                 segs.end());
      while (segs.size() > 1) segs.erase(segs.begin());
      room.slot_hist[s.slot] = std::move(segs);
    }
  }
  if (s.role == role::CHILD) {
    const uint8_t origin = why == DropWhy::Left ? disassoc_origin::CHILD : disassoc_origin::RELAY_TIMEOUT;
    child_gone(now, room_id, s.slot, origin);
  } else if (why != DropWhy::Replaced && why != DropWhy::RoomClosed && room_hostmig(room_id) &&
             host_statue(now, room_id, s.slot, s.ds ? std::optional<uint32_t>(s.ds->epoch) : std::nullopt, why,
                         s.ticket_id)) {
    // V3-HOSTMIG F2: the relay plays aid 0 from now on
  } else {
    // V3-HOSTMIG F2: the lobby hears of a parent lost mid-BSS (not a routine re-init, not after its RESET/ENDED)
    bool parent_lost = false;
    if (why != DropWhy::Replaced && why != DropWhy::RoomClosed) {
      auto rit = rooms_.find(room_id);
      parent_lost = rit != rooms_.end() && rit->second.hostmig && rit->second.started;
    }
    parent_gone(now, room_id);
    if (parent_lost) {
      ++counters.hostmig.parent_lost;
      RelayEvent ev;
      ev.kind = RelayEvent::Kind::ParentLost;
      ev.room = room_id;
      ev.slot = s.slot;
      events_.push_back(ev);
    }
  }
  const uint8_t ev = why == DropWhy::Left ? member_event::LEFT : member_event::GONE;
  member_event(now, room_id, s.slot, ev, static_cast<uint8_t>(why), 0);
  {
    RelayEvent e;
    e.kind = RelayEvent::Kind::MemberState;
    e.room = room_id;
    e.slot = s.slot;
    e.state = "gone";
    events_.push_back(e);
  }
  auto rit = rooms_.find(room_id);
  if (rit != rooms_.end() && rit->second.sessions().empty()) {
    RelayEvent e;
    e.kind = RelayEvent::Kind::RoomEmpty;
    e.room = room_id;
    events_.push_back(e);
  }
}

// A child's association ends because of the child (origin CHILD: its DISASSOC, a re-association, its BYE) or
// because the relay dropped it (RELAY_TIMEOUT). The parent is told with a DISASSOC queued behind everything already
// queued for it. M3b: when the CHILD leaves, its WM_REPLYs still queued on the parent's link are kept.
void Relay::child_gone(uint64_t now, uint32_t room_id, uint8_t slot, uint8_t origin) {
  if (k1_statue(now, room_id, slot, origin)) {
    party_owner_gone(now, room_id, slot, origin, true);
    return;
  }
  spect_child_left(room_id, slot, origin);   // 3.5 LANSRV-PAR
  uint8_t aid = 0;
  std::optional<uint64_t> parent;
  uint32_t bss = 0, ae = 0;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    Room& room = rit->second;
    room.pending.erase(std::remove_if(room.pending.begin(), room.pending.end(),
                                      [&](const PendingAssoc& p) { return p.child_slot == slot; }),
                       room.pending.end());
    if (!room.slot_aid[slot]) return;
    aid = *room.slot_aid[slot];
    ae = room.assoc[aid] ? room.assoc[aid]->assoc_epoch : 0;
    parent = room.parent_sid();
    bss = room.bss_epoch;
  }
  if (parent) {
    Disassoc d;
    d.bss_epoch = bss;
    d.assoc_epoch = ae;
    d.aid = aid;
    d.origin = origin;
    d.reason = 3;
    d.child_slot = slot;
    queue_r(now, *parent, d, 0, true, now);
  }
  const bool keep_replies = origin == disassoc_origin::CHILD;
  cleanup_assoc(now, room_id, aid, std::nullopt, keep_replies);
  party_owner_gone(now, room_id, slot, origin, false);
}

bool Relay::k1_eligible(uint64_t sid) const {
  if (!cfg.k1_statue) return false;
  auto sit = sessions_.find(sid);
  if (sit == sessions_.end()) return false;
  const Session& s = sit->second;
  if (s.role != role::CHILD || !s.ds) return false;
  auto rit = rooms_.find(s.room);
  if (rit == rooms_.end()) return false;
  const Room& room = rit->second;
  if (!room.ds) return false;
  const RoomDs& ds = *room.ds;
  return ds.epoch == s.ds->epoch && !ds.seq->is_halted() && ds.seq->member_kj(s.ds->aid).has_value() &&
         room.slot_aid[s.slot] && *room.slot_aid[s.slot] == s.ds->aid && ds.data_len == K1_RECORD_LEN;
}

bool Relay::k1_statue(uint64_t now, uint32_t room_id, uint8_t slot, uint8_t origin) {
  if (!cfg.k1_statue) return false;
  uint8_t aid = 0;
  uint32_t ae = 0;
  std::optional<uint64_t> parent, csid;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return false;
    const Room& room = rit->second;
    if (!room.slot_aid[slot]) return false;
    aid = *room.slot_aid[slot];
    if (!room.assoc[aid]) return false;
    // V3-HOSTMIG F2: under a host statue there is no parent session
    parent = room.parent_sid();
    if (!parent && !room.hs) return false;
    const bool running = room.started && room.ds && !room.ds->seq->is_halted() &&
                         room.ds->seq->member_kj(aid).has_value() && !room.ds->seq->is_statue(aid);
    if (!running) return false;
    ae = room.assoc[aid]->assoc_epoch;
    csid = room.slot_session[slot];
  }
  std::vector<ComposedSet> sets;
  SeqError err;
  {
    RoomDs& ds = *rooms_.at(room_id).ds;
    err = ds.seq->set_statue(aid, &sets);
    if (err == SeqError::Ok)
      for (const auto& set : sets) push_ring(ds, set, now);
  }
  if (err != SeqError::Ok) {
    ++counters.k1_fallback_native;
    std::fprintf(stderr, "[relay] room %u K1: slot %u (aid %u) lost in the match but cannot be a statue (%s): native path\n",
                 room_id, unsigned(slot), unsigned(aid), seq_error_name(err));
    return false;
  }
  ++counters.k1_statues;
  counters.ds_sets_composed += sets.size();
  spect_statue(room_id, spect::ev::K1, aid, sets);   // 3.5 LANSRV-PAR
  std::vector<uint32_t> catchup;
  {
    Room& room = rooms_.at(room_id);
    room.pending.erase(std::remove_if(room.pending.begin(), room.pending.end(),
                                      [&](const PendingAssoc& p) { return p.child_slot == slot; }),
                       room.pending.end());
    room.slot_aid[slot].reset();
    if (room.assoc[aid]) {
      Assoc& a = *room.assoc[aid];
      a.statue = true;
      // K1-RACE: the rounds it had not answered (the newest is the host's round in flight), then the counters as if
      // it had answered them
      uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(sat_sub(a.rounds_out, a.replies_in), K1_CATCHUP_ROUNDS));
      n = std::min<uint32_t>(n, a.last_round_out > a.last_reply_round ? a.last_round_out - a.last_reply_round : 0);
      const uint32_t last = a.last_round_out;
      a.replies_in = a.rounds_out;
      a.last_reply_round = std::max(last, a.last_reply_round);
      for (uint32_t r = last - n + 1; n > 0 && r <= last; ++r) {
        catchup.push_back(r);
        if (r == last) break;
      }
    }
  }
  // the child's own session, when it still exists (it sent DISASSOC itself): flush what depends on its association
  if (csid) {
    auto sit = sessions_.find(*csid);
    if (sit != sessions_.end()) {
      auto pred = [ae](uint8_t t, uint64_t tag) { return t == rt::WM_ROUND && tag == ae; };
      sit->second.link->void_r(pred);
      purge_backlog(sit->second, pred);
      sit->second.ds.reset();
    }
  }
  // K1-RACE (v2.2 polish 1): its unanswered rounds get the statue's empty reply now, ahead of the RESUMED below
  const uint64_t tag = (static_cast<uint64_t>(aid) << 32) | ae;
  const uint32_t bss = rooms_.at(room_id).bss_epoch;
  // V3-HOSTMIG F2: no parent (a host statue) = nobody to answer or tell
  if (parent) {
    for (uint32_t round : catchup) {
      ++counters.k1_ghost_replies;
      WmReply w;
      w.bss_epoch = bss;
      w.assoc_epoch = ae;
      w.round = round;
      w.aid = aid;
      queue_r(now, *parent, w, tag, false, now);
    }
    // the parent had this child STALLED (layer A: not waited for); the relay answers for it from now on
    MemberEvent m;
    m.slot = slot;
    m.aid = aid;
    m.event = member_event::RESUMED;
    m.reason = 0;
    m.silent_ms = 0;
    m.assoc_epoch = ae;
    queue_r(now, *parent, m, 0, false, 0);
  }
  if (!sets.empty()) scan_all(room_id);
  std::fprintf(stderr,
               "[relay] room %u K1: slot %u (aid %u, origin %u) gone in the match: statue (sets unblocked %zu, rounds "
               "answered %zu)\n",
               room_id, unsigned(slot), unsigned(aid), unsigned(origin), sets.size(), catchup.size());
  return true;
}

bool Relay::room_hostmig(uint32_t room_id) const {
  auto it = rooms_.find(room_id);
  return it != rooms_.end() && it->second.hostmig;
}

bool Relay::hs_real_live(const Room& room, uint8_t a) {
  if (!room.assoc[a]) return false;
  const Assoc& x = *room.assoc[a];
  return !x.statue && room.slot_session[x.slot] && room.ds && room.ds->seq->member_kj(a).has_value() &&
         !room.ds->seq->is_statue(a);
}

size_t Relay::hs_live(const Room& room) {
  size_t n = 0;
  for (uint8_t a = 1; a <= MAX_AID; ++a)
    if (hs_real_live(room, a)) ++n;
  return n;
}

// QC-PARTY (3.5, ruling 161): live players besides the parent: the live real children plus the V22 virtual stations
// driven by one of them. A station of the parent, or of an owner that is gone, does not count.
size_t Relay::hs_live_players(const Room& room) {
  size_t n = 0;
  for (uint8_t a = 1; a <= MAX_AID; ++a) {
    if (hs_real_live(room, a)) {
      ++n;
      continue;
    }
    if (!room.assoc[a] || room.assoc[a]->statue || !room.ds || !room.ds->seq->member_kj(a).has_value() ||
        room.ds->seq->is_statue(a))
      continue;
    auto o = room.ds->seq->driven_owner(a);
    if (o && *o >= 1 && *o <= MAX_AID && hs_real_live(room, *o)) ++n;
  }
  return n;
}

bool Relay::hs_room_ok(const Room& room) const {
  return room.hostmig && !room.hs && room.started && room.ds && !room.ds->seq->is_halted() &&
         room.ds->data_len == K1_RECORD_LEN && hs_live(room) >= 1 &&
         hs_live_players(room) >= std::max<size_t>(cfg.host_statue_min_live, 1);
}

bool Relay::hs_eligible(uint64_t sid) const {
  auto sit = sessions_.find(sid);
  if (sit == sessions_.end()) return false;
  const Session& s = sit->second;
  if (s.role != role::PARENT) return false;
  auto rit = rooms_.find(s.room);
  if (rit == rooms_.end()) return false;
  const Room& room = rit->second;
  return hs_room_ok(room) && room.ds && s.ds && s.ds->epoch == room.ds->epoch;
}

bool Relay::host_statue(uint64_t now, uint32_t room_id, uint8_t slot, std::optional<uint32_t> pds, DropWhy why,
                        const TicketId& ticket_id) {
  auto refuse = [&](const std::string& w) {
    ++counters.hostmig.refused;
    std::fprintf(stderr, "[relay] room %u HOSTMIG: parent slot %u lost: no host statue (%s): native path\n", room_id,
                 unsigned(slot), w.c_str());
    return false;
  };
  bool ok = false, epoch_ok = false;
  size_t live = 0, real_live = 0;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return false;
    const Room& room = rit->second;
    epoch_ok = room.ds && pds && room.ds->epoch == *pds;
    ok = !room.hs && room.started && room.ds && !room.ds->seq->is_halted() && room.ds->data_len == K1_RECORD_LEN;
    live = hs_live_players(room);
    real_live = hs_live(room);
  }
  if (!ok || !epoch_ok) return refuse("no running DataSharing session of this parent");
  const size_t min_live = std::max<size_t>(cfg.host_statue_min_live, 1);
  if (real_live < 1 || live < min_live) {
    // the message text of a room without virtual stations stays as it was
    if (live == real_live) return refuse(std::to_string(live) + " live children < min " + std::to_string(min_live));
    return refuse(std::to_string(live) + " live players (" + std::to_string(real_live) + " real) < min " + std::to_string(min_live));
  }
  std::vector<ComposedSet> sets;
  uint8_t flag2 = 0;
  std::optional<uint8_t> parent_f2;
  SeqError err;
  {
    RoomDs& ds = *rooms_.at(room_id).ds;
    parent_f2 = ds.seq->parent_last_flag2();
    err = ds.seq->set_host_statue(min_live, &sets, &flag2);
    if (err == SeqError::Ok)
      for (const auto& set : sets) push_ring(ds, set, now);
  }
  if (err != SeqError::Ok) return refuse(std::string("sequencer: ") + seq_error_name(err));
  ++counters.hostmig.statues;
  counters.ds_sets_composed += sets.size();
  spect_statue(room_id, spect::ev::HOST_STATUE, 0, sets);   // 3.5 LANSRV-PAR
  if (parent_f2 && *parent_f2 != 0 && *parent_f2 != flag2) ++counters.hostmig.flag2_mismatch;
  // the old host never rebinds into the statue's seat
  {
    auto t = tickets_.find(ticket_id);
    if (t != tickets_.end()) t->second.retired_statue = true;
  }
  std::optional<uint8_t> lead;
  uint16_t members = 0;
  {
    Room& room = rooms_.at(room_id);
    lead = room.ds ? room.ds->seq->lead_aid() : std::nullopt;
    members = room.ds ? room.ds->seq->members_bitmap() : 0;
    uint32_t round = 0;
    for (const auto& a : room.assoc)
      if (a) round = std::max(round, a->last_round_out);
    const uint8_t flags = room.hs_last_round ? room.hs_last_round->second : 0;
    HostStatueSnap hs;
    hs.slot = slot;
    hs.since_us = now;
    hs.why = drop_name(why);
    hs.flag2 = flag2;
    hs.lead = lead;
    hs.period_us = FRAME_US;
    hs.round = round;
    hs.flags = flags;
    hs.phantom_rounds = 0;
    room.hs = hs;
    room.hs_next_us = now;
  }
  if (!sets.empty()) scan_all(room_id);
  // V22: the parent's virtual stations stand as statues with it
  const uint8_t origin = why == DropWhy::Left ? disassoc_origin::CHILD : disassoc_origin::RELAY_TIMEOUT;
  party_owner_gone(now, room_id, slot, origin, true);
  std::fprintf(stderr,
               "[relay] room %u HOSTMIG: parent slot %u gone (%s) in the match: host statue (flag2 %02x, members %02x, "
               "lead aid %s, live %zu, sets unblocked %zu)\n",
               room_id, unsigned(slot), drop_name(why), unsigned(flag2), unsigned(members),
               lead ? std::to_string(*lead).c_str() : "None", live, sets.size());
  RelayEvent ev;
  ev.kind = RelayEvent::Kind::HostStatue;
  ev.room = room_id;
  ev.slot = slot;
  events_.push_back(ev);
  // the first synthetic round in the same poll as the decision
  phantom_rounds(now, room_id);
  return true;
}

// V3-HOSTMIG F2: when due, one empty WM_ROUND to every live associated child (its own assoc_epoch, the room's
// bss_epoch, the next round number, the parent's last round flags), counted as on_round counts so the children's
// replies pass the reply checks.
void Relay::phantom_rounds(uint64_t now, uint32_t room_id) {
  uint32_t bss = 0, round = 0;
  uint8_t flags = 0;
  std::vector<std::pair<uint32_t, uint64_t>> targets;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    Room& room = rit->second;
    if (!room.hs) return;
    HostStatueSnap& hs = *room.hs;
    if (now < room.hs_next_us) return;
    // keep the cadence; after a long gap start it again from now
    room.hs_next_us = now > room.hs_next_us + 4 * hs.period_us ? now + hs.period_us : room.hs_next_us + hs.period_us;
    hs.round = hs.round + 1;
    ++hs.phantom_rounds;
    round = hs.round;
    flags = hs.flags;
    for (uint8_t aid = 1; aid <= MAX_AID; ++aid) {
      if (!room.assoc[aid]) continue;
      Assoc& a = *room.assoc[aid];
      if (a.statue) continue;
      if (!room.slot_session[a.slot]) continue;  // a virtual station: nobody answers for it
      ++a.rounds_out;
      a.last_round_out = std::max(a.last_round_out, round);
      targets.emplace_back(a.assoc_epoch, *room.slot_session[a.slot]);
    }
    bss = room.bss_epoch;
  }
  ++counters.hostmig.phantom_rounds;
  for (const auto& [ae, sid] : targets) {
    ++counters.hostmig.phantom_round_copies;
    WmRound r;
    r.bss_epoch = bss;
    r.assoc_epoch = ae;
    r.round = round;
    r.flags = flags;
    queue_r(now, sid, r, ae, false, now);
  }
}

// V3-HOSTMIG F2 (poll): every host statue's synthetic rounds; a statue whose DataSharing session closed (halted by a
// native child loss) ends as parent_gone ends a parent.
void Relay::host_statue_poll(uint64_t now) {
  std::vector<uint32_t> ids;
  for (const auto& [id, r] : rooms_)
    if (r.hs) ids.push_back(id);
  for (uint32_t rid : ids) {
    auto rit = rooms_.find(rid);
    const bool ended = rit != rooms_.end() && !rit->second.ds;
    if (!ended) {
      phantom_rounds(now, rid);
      continue;
    }
    uint8_t slot = 0;
    if (rit != rooms_.end() && rit->second.hs) {
      slot = rit->second.hs->slot;
      rit->second.hs.reset();
    }
    ++counters.hostmig.ended;
    std::fprintf(stderr, "[relay] room %u HOSTMIG: DataSharing closed under the host statue: native end (LOST)\n", rid);
    const bool started = rit != rooms_.end() && rit->second.started;
    parent_gone(now, rid);
    if (started) {
      ++counters.hostmig.parent_lost;
      RelayEvent ev;
      ev.kind = RelayEvent::Kind::ParentLost;
      ev.room = rid;
      ev.slot = slot;
      events_.push_back(ev);
    }
  }
}

void Relay::parent_gone(uint64_t now, uint32_t room_id) {
  spect_parent_lost(room_id);   // 3.5 LANSRV-PAR
  std::vector<uint64_t> children;
  uint32_t bss = 0;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    Room& room = rit->second;
    room.started = false;
    room.entry_open = false;
    room.beacon.reset();
    children = room.sessions();
    bss = room.bss_epoch;
  }
  std::vector<uint8_t> aids;
  for (uint8_t a = 1; a <= MAX_AID; ++a) {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end() && rit->second.assoc[a]) aids.push_back(a);
  }
  for (uint8_t a : aids) cleanup_assoc(now, room_id, a, std::nullopt);
  ds_close(now, room_id, ds_close_reason::HALTED);
  std::vector<std::pair<uint8_t, uint16_t>> pend;
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end()) {
      for (const auto& p : rit->second.pending) pend.emplace_back(p.child_slot, p.req.req_id);
      rit->second.pending.clear();
    }
  }
  for (const auto& [slot, req_id] : pend) assoc_fail(now, room_id, slot, req_id, bss, assoc_result::NO_PARENT);
  ParentState st;
  st.bss_epoch = bss;
  st.state = parent_state::LOST;
  st.entry_open = false;
  st.max_entry = 0;
  st.parent_max = 0;
  st.child_max = 0;
  const Record rec = st;
  for (uint64_t c : children) queue_r(now, c, rec, 0, true, now);
  party_parent_state(now, room_id, st);
  // Epochs are scoped to the parent's session (PROTOCOL.md §6): the next parent session may count bss_epoch and
  // ds_epoch from 1 again.
  auto rit = rooms_.find(room_id);
  if (rit != rooms_.end()) {
    rit->second.bss_epoch = 0;
    rit->second.last_ds_epoch = 0;
    rit->second.lcache.cached_l.reset();
    rit->second.awaiting_parent_start = true;
    ++counters.epoch_resets;
  }
}

// Remove association `aid`; flush the per-link queues that depend on its assoc_epoch; halt DataSharing if it was a
// member. `keep_replies`: the child left by itself; its queued WM_REPLYs stay on the parent's link (see child_gone).
void Relay::cleanup_assoc(uint64_t now, uint32_t room_id, uint8_t aid, std::optional<Disassoc> notify_child,
                          bool keep_replies) {
  std::optional<uint64_t> child_sid, parent_sid;
  uint32_t ae = 0;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    Room& room = rit->second;
    if (!room.assoc[aid]) return;
    const Assoc a = *room.assoc[aid];
    room.assoc[aid].reset();
    if (a.statue) {
      // K1: the statue's slot has no association of its own (a new session there is not this child)
      ++counters.k1_statues_removed;
      std::fprintf(stderr, "[relay] room %u K1: statue aid %u (slot %u) removed\n", room_id, unsigned(aid), unsigned(a.slot));
      parent_sid = room.parent_sid();
    } else {
      room.slot_aid[a.slot].reset();
      child_sid = room.slot_session[a.slot];
      parent_sid = room.parent_sid();
    }
    ae = a.assoc_epoch;
  }
  ++counters.disassoc;
  if (child_sid) {
    auto sit = sessions_.find(*child_sid);
    if (sit != sessions_.end()) {
      auto pred = [ae](uint8_t t, uint64_t tag) { return t == rt::WM_ROUND && tag == ae; };
      sit->second.link->void_r(pred);
      purge_backlog(sit->second, pred);
    }
    if (notify_child) queue_r(now, *child_sid, *notify_child, 0, true, now);
    sit = sessions_.find(*child_sid);
    if (sit != sessions_.end()) sit->second.ds.reset();
  }
  if (parent_sid) {
    if (keep_replies) {
      ++counters.child_leave_replies_kept;
    } else {
      auto sit = sessions_.find(*parent_sid);
      if (sit != sessions_.end()) {
        const uint64_t tag = (static_cast<uint64_t>(aid) << 32) | ae;
        auto pred = [tag](uint8_t t, uint64_t tg) { return t == rt::WM_REPLY && tg == tag; };
        sit->second.link->void_r(pred);
        purge_backlog(sit->second, pred);
      }
    }
  }
  // DataSharing: losing a member halts the sequencer
  bool halted = false;
  {
    Room& room = rooms_.at(room_id);
    if (room.ds && room.ds->seq->member_kj(aid)) {
      room.ds->seq->leave(aid);
      halted = true;
    }
  }
  if (halted) {
    ++counters.ds_halted;
    ds_close(now, room_id, ds_close_reason::HALTED);
  }
}

void Relay::assoc_fail(uint64_t now, uint32_t room_id, uint8_t slot, uint16_t req_id, uint32_t bss, uint8_t result) {
  std::optional<uint64_t> c;
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end()) c = rit->second.slot_session[slot & 7];
  }
  if (!c) {
    if (party_is_virtual(room_id, slot)) party_assoc_fail(now, room_id, slot, req_id, bss, result);
    return;
  }
  ++counters.assoc_fail;
  AssocResp r;
  r.bss_epoch = bss;
  r.assoc_epoch = 0;
  r.req_id = req_id;
  r.child_slot = slot;
  r.result = result;
  r.aid = 0;
  r.parent_max = 0;
  r.child_max = 0;
  queue_r(now, *c, r, 0, true, now);
}

void Relay::purge_backlog(Session& s, const std::function<bool(uint8_t, uint64_t)>& pred) {
  size_t freed = 0;
  std::deque<Backlogged> keep;
  for (auto& b : s.r_backlog) {
    if (pred(record_type(b.rec), b.tag)) {
      freed += b.len;
    } else {
      keep.push_back(std::move(b));
    }
  }
  s.r_backlog.swap(keep);
  s.r_backlog_bytes -= freed;
}

// ------------------------------------------------------------------ R lane

void Relay::handle_r(uint64_t now, uint64_t sid, Record rec) {
  uint32_t room_id = 0;
  uint8_t slot = 0, role_ = 0;
  {
    const Session& s = sessions_.at(sid);
    room_id = s.room;
    slot = s.slot;
    role_ = s.role;
  }
  const bool parent = role_ == role::PARENT, child = role_ == role::CHILD;
  if (std::holds_alternative<Nop>(rec)) return;
  if (auto* p = std::get_if<ParentState>(&rec); p && parent) return on_parent_state(now, room_id, *p);
  if (auto* a = std::get_if<AssocReq>(&rec); a && child) return on_assoc_req(now, room_id, slot, *a);
  if (auto* a = std::get_if<AssocResp>(&rec); a && parent) return on_assoc_resp(now, sid, room_id, *a);
  if (auto* d = std::get_if<Disassoc>(&rec)) {
    if (parent) return on_parent_disassoc(now, sid, room_id, *d);
    if (child) return on_child_disassoc(now, room_id, slot, *d);
  }
  if (auto* r = std::get_if<WmRound>(&rec); r && parent) return on_round(now, sid, room_id, *r);
  if (auto* r = std::get_if<WmReply>(&rec); r && child) return on_reply(now, sid, room_id, slot, *r);
  if (auto* d = std::get_if<DsOpen>(&rec)) {
    if (parent) return on_ds_open_parent(now, sid, room_id, *d);
    if (child) return on_ds_open_child(now, sid, room_id, *d);
  }
  if (auto* d = std::get_if<DsClose>(&rec)) {
    if (parent) {
      auto rit = rooms_.find(room_id);
      if (rit != rooms_.end() && rit->second.ds && rit->second.ds->epoch == d->ds_epoch) {
        ds_close(now, room_id, ds_close_reason::PARENT_CLOSED);
      } else {
        ++counters.stale_epoch_drops;
      }
      return;
    }
    if (child) {
      auto sit = sessions_.find(sid);
      if (sit != sessions_.end() && sit->second.ds) sit->second.ds->started = false;
      return;
    }
  }
  violation(now, sid, "R record not allowed for this role");
}

void Relay::on_parent_state(uint64_t now, uint32_t room_id, const ParentState& p) {
  uint32_t cur = 0;
  bool started = false;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    cur = rit->second.bss_epoch;
    started = rit->second.started;
  }
  switch (p.state) {
    case parent_state::STARTED: {
      if (p.bss_epoch < cur) {
        ++counters.stale_epoch_drops;
        return;
      }
      // START_PARENT of a new epoch without RESET: implicit reset
      if (started && p.bss_epoch > cur) deauth_all(now, room_id, cur);
      Room& room = rooms_.at(room_id);
      if (p.bss_epoch > room.bss_epoch) room.beacon.reset();
      room.bss_epoch = p.bss_epoch;
      room.started = true;
      room.awaiting_parent_start = false;
      room.entry_open = p.entry_open;
      room.max_entry = p.max_entry;
      room.parent_max = p.parent_max;
      room.child_max = p.child_max;
      spect_parent_started(room_id, p.bss_epoch, p.mac);   // 3.5 LANSRV-PAR
      forward_parent_state(now, room_id, p);
      release_pending(now, room_id);
      break;
    }
    case parent_state::ENTRY:
      if (p.bss_epoch != cur || !started) {
        ++counters.stale_epoch_drops;
        return;
      }
      rooms_.at(room_id).entry_open = p.entry_open;
      forward_parent_state(now, room_id, p);
      release_pending(now, room_id);
      break;
    case parent_state::MP_STARTED:
    case parent_state::MP_ENDED: {
      if (p.bss_epoch != cur) {
        ++counters.stale_epoch_drops;
        return;
      }
      Room& room = rooms_.at(room_id);
      if (p.parent_max != 0) room.parent_max = p.parent_max;
      if (p.child_max != 0) room.child_max = p.child_max;
      forward_parent_state(now, room_id, p);
      break;
    }
    case parent_state::RESET:
    case parent_state::ENDED: {
      if (p.bss_epoch != cur) {
        ++counters.stale_epoch_drops;
        return;
      }
      if (room_hostmig(room_id)) {
        // V3-HOSTMIG F2, plan finding 1 / HM-E4: a RESET (the in-game Quit) always takes the native path; an ENDED
        // with DataSharing still open (no RESET before it: an app teardown) is the parent's drop: a host statue
        bool ds_open = false;
        std::optional<uint64_t> psid;
        {
          const Room& r = rooms_.at(room_id);
          ds_open = r.ds && !r.ds->seq->is_halted();
          psid = r.parent_sid();
        }
        if (p.state == parent_state::ENDED && started && ds_open && psid && hs_eligible(*psid)) {
          ++counters.hostmig.ended_ds_open;
          drop_session(now, *psid, DropWhy::Left);
          return;
        }
      }
      deauth_all(now, room_id, cur);
      Room& room = rooms_.at(room_id);
      room.started = false;
      room.entry_open = false;
      room.beacon.reset();
      forward_parent_state(now, room_id, p);
      break;
    }
    default: {
      // LOST is relay-generated only
      auto rit = rooms_.find(room_id);
      if (rit != rooms_.end()) {
        if (auto ps = rit->second.parent_sid()) violation(now, *ps, "PARENT_STATE LOST from runner");
      }
      break;
    }
  }
}

void Relay::forward_parent_state(uint64_t now, uint32_t room_id, const ParentState& p) {
  std::vector<uint64_t> targets;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    const Room& room = rit->second;
    for (size_t s = 0; s < 8; ++s)
      if (room.slot_role[s] && *room.slot_role[s] == role::CHILD && room.slot_session[s])
        targets.push_back(*room.slot_session[s]);
  }
  const Record rec = p;
  for (uint64_t t : targets) queue_r(now, t, rec, 0, true, now);
  party_parent_state(now, room_id, p);
}

// RESET / END_PARENT / implicit epoch change: deauth every child of epoch `bss` (reason 3), clear the beacon cache,
// close DataSharing. M6 fix: DataSharing is closed first, with the last composed set (DS_CLOSE FINAL), so the close
// precedes each child's DISASSOC on its R lane.
void Relay::deauth_all(uint64_t now, uint32_t room_id, uint32_t bss) {
  ds_close(now, room_id, ds_close_reason::RESET);
  std::vector<std::tuple<uint8_t, uint8_t, uint32_t>> aids;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    for (uint8_t a = 1; a <= MAX_AID; ++a)
      if (rit->second.assoc[a]) aids.emplace_back(a, rit->second.assoc[a]->slot, rit->second.assoc[a]->assoc_epoch);
  }
  for (const auto& [aid, slot, ae] : aids) {
    Disassoc d;
    d.bss_epoch = bss;
    d.assoc_epoch = ae;
    d.aid = aid;
    d.origin = disassoc_origin::PARENT;
    d.reason = 3;
    d.child_slot = slot;
    cleanup_assoc(now, room_id, aid, d);
  }
  // pending requests for the old epoch are stale
  std::vector<std::pair<uint8_t, uint16_t>> stale;
  {
    Room& room = rooms_.at(room_id);
    room.beacon.reset();
    std::vector<PendingAssoc> keep;
    for (auto& p : room.pending) {
      if (p.req.bss_epoch <= bss) {
        stale.emplace_back(p.child_slot, p.req.req_id);
      } else {
        keep.push_back(std::move(p));
      }
    }
    room.pending.swap(keep);
  }
  for (const auto& [slot, req] : stale) assoc_fail(now, room_id, slot, req, bss, assoc_result::STALE);
}

void Relay::on_assoc_req(uint64_t now, uint32_t room_id, uint8_t slot, const AssocReq& a) {
  ++counters.assoc_req;
  std::optional<uint64_t> csid;
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end()) csid = rit->second.slot_session[slot & 7];
  }
  if ((a.child_slot != NO_SLOT && a.child_slot != slot) || a.assoc_epoch != 0) {
    if (csid) violation(now, *csid, "ASSOC_REQ fields");
    return;
  }
  auto drop_pending = [&](Room& room) {
    room.pending.erase(std::remove_if(room.pending.begin(), room.pending.end(),
                                      [&](const PendingAssoc& p) { return p.child_slot == slot; }),
                       room.pending.end());
  };
  // K1: the station of a statue never comes back into that match
  {
    Room& room = rooms_.at(room_id);
    bool statue_slot = false;
    for (const auto& x : room.assoc)
      if (x && x->statue && x->slot == slot) statue_slot = true;
    if (statue_slot) {
      const uint32_t bss = room.bss_epoch;
      ++counters.k1_assoc_refused;
      drop_pending(room);
      assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::REFUSED);
      return;
    }
    // V3-HOSTMIG F2: nobody can accept an association under a host statue
    if (room.hs) {
      const uint32_t bss = room.bss_epoch;
      ++counters.hostmig.assoc_refused;
      drop_pending(room);
      assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::REFUSED);
      return;
    }
  }
  // an association still in place: the child re-associates
  if (rooms_.at(room_id).slot_aid[slot & 7]) child_gone(now, room_id, slot, disassoc_origin::CHILD);
  uint32_t bss = 0;
  bool started = false, entry = false, awaiting = false;
  {
    Room& room = rooms_.at(room_id);
    drop_pending(room);
    bss = room.bss_epoch;
    started = room.started;
    entry = room.entry_open;
    awaiting = room.awaiting_parent_start;
  }
  if (awaiting) {
    assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::NO_PARENT);
    return;
  }
  if (a.bss_epoch < bss) {
    assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::STALE);
    return;
  }
  Room& room = rooms_.at(room_id);
  PendingAssoc pa;
  pa.child_slot = slot;
  pa.req = a;
  pa.assoc_epoch = 0;
  pa.deadline_us = now + cfg.t_connect_us;
  pa.forwarded = false;
  room.pending.push_back(std::move(pa));
  if (started && entry && a.bss_epoch == bss && room.parent_sid()) {
    release_pending(now, room_id);
  } else {
    ++counters.assoc_held;
  }
}

// Forward held ASSOC_REQs whose epoch is now the parent's, with entry open.
void Relay::release_pending(uint64_t now, uint32_t room_id) {
  std::vector<std::pair<uint64_t, AssocReq>> fwd;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    Room& room = rit->second;
    const auto parent = room.parent_sid();
    if (!parent) return;
    if (!room.started || !room.entry_open) return;
    if (cfg.assoc_batch > 0) {
      size_t ready = 0, associated = 0;
      for (const auto& p : room.pending) ready += (!p.forwarded && p.req.bss_epoch == room.bss_epoch) ? 1 : 0;
      for (const auto& a : room.assoc) associated += a ? 1 : 0;
      if (associated == 0 && ready < cfg.assoc_batch) return;
      std::stable_sort(room.pending.begin(), room.pending.end(),
                       [](const PendingAssoc& x, const PendingAssoc& y) { return x.child_slot < y.child_slot; });
    }
    const uint32_t bss = room.bss_epoch;
    uint32_t next = room.next_assoc_epoch;
    for (auto& p : room.pending) {
      if (!p.forwarded && p.req.bss_epoch == bss) {
        p.forwarded = true;
        p.assoc_epoch = next++;
        AssocReq r = p.req;
        r.child_slot = p.child_slot;
        r.assoc_epoch = p.assoc_epoch;
        fwd.emplace_back(*parent, r);
      }
    }
    room.next_assoc_epoch = next;
  }
  for (const auto& [p, r] : fwd) queue_r(now, p, r, 0, true, now);
}

void Relay::on_assoc_resp(uint64_t now, uint64_t psid, uint32_t room_id, const AssocResp& a) {
  bool found = false;
  AssocReq preq;   // 3.5 LANSRV-PAR: the pending request's MAC and SSID (the spectator store's association table)
  {
    Room& room = rooms_.at(room_id);
    auto pos = std::find_if(room.pending.begin(), room.pending.end(), [&](const PendingAssoc& p) {
      return p.forwarded && p.child_slot == a.child_slot && p.req.req_id == a.req_id && p.assoc_epoch == a.assoc_epoch;
    });
    if (pos != room.pending.end()) {
      preq = pos->req;
      room.pending.erase(pos);
      found = true;
    }
  }
  if (!found) {
    ++counters.stale_epoch_drops;
    disassoc_unclaimed_ok(now, psid, room_id, a);
    return;
  }
  uint32_t bss = 0;
  std::optional<uint64_t> csid;
  {
    const Room& room = rooms_.at(room_id);
    bss = room.bss_epoch;
    csid = room.slot_session[a.child_slot & 7];
  }
  if (a.bss_epoch != bss) {
    ++counters.stale_epoch_drops;
    assoc_fail(now, room_id, a.child_slot, a.req_id, bss, assoc_result::STALE);
    return;
  }
  if (a.result == assoc_result::OK) spect_assoc(room_id, a.bss_epoch, a.aid, preq.mac, preq.ssid);   // 3.5 LANSRV-PAR
  if (!csid && party_is_virtual(room_id, a.child_slot)) {
    party_assoc_resp(now, psid, room_id, a);
    return;
  }
  if (a.result == assoc_result::OK) {
    bool ok = false;
    {
      const Room& room = rooms_.at(room_id);
      ok = a.aid >= 1 && !room.assoc[a.aid & 7] && csid.has_value();
    }
    if (!ok) {
      violation(now, psid, "ASSOC_RESP aid invalid or in use");
      assoc_fail(now, room_id, a.child_slot, a.req_id, bss, assoc_result::REFUSED);
      disassoc_unclaimed_ok(now, psid, room_id, a);
      return;
    }
    {
      Room& room = rooms_.at(room_id);
      Assoc x;
      x.slot = a.child_slot;
      x.assoc_epoch = a.assoc_epoch;
      room.assoc[a.aid] = x;
      room.slot_aid[a.child_slot & 7] = a.aid;
    }
    ++counters.assoc_ok;
    const uint64_t c = *csid;
    queue_r(now, c, a, 0, true, now);
    // late join into a running DataSharing session
    ds_late_join(now, room_id, a.aid, c);
  } else {
    ++counters.assoc_fail;
    if (csid) queue_r(now, *csid, a, 0, true, now);
  }
}

// An OK ASSOC_RESP that the relay does not apply -- its request expired after T_connect, the child cancelled it or
// left meanwhile -- was already applied by the parent, so it is told the association is gone (M3a fix round 2).
void Relay::disassoc_unclaimed_ok(uint64_t now, uint64_t psid, uint32_t room_id, const AssocResp& a) {
  if (a.result != assoc_result::OK || a.aid < 1 || a.aid > MAX_AID) return;
  uint32_t bss = 0;
  bool in_place = false;
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) return;
    bss = rit->second.bss_epoch;
    in_place = rit->second.assoc[a.aid] && rit->second.assoc[a.aid]->assoc_epoch == a.assoc_epoch;
  }
  if (in_place || a.bss_epoch != bss) return;
  ++counters.assoc_resp_unclaimed;
  Disassoc d;
  d.bss_epoch = a.bss_epoch;
  d.assoc_epoch = a.assoc_epoch;
  d.aid = a.aid;
  d.origin = disassoc_origin::RELAY_TIMEOUT;
  d.reason = 3;
  d.child_slot = a.child_slot;
  queue_r(now, psid, d, 0, true, now);
}

void Relay::on_parent_disassoc(uint64_t now, uint64_t psid, uint32_t room_id, const Disassoc& d) {
  bool ok = false;
  {
    const Room& room = rooms_.at(room_id);
    ok = d.bss_epoch == room.bss_epoch && d.aid <= MAX_AID && room.assoc[d.aid] &&
         (d.assoc_epoch == 0 || room.assoc[d.aid]->assoc_epoch == d.assoc_epoch);
  }
  if (!ok || d.aid == 0) {
    ++counters.stale_epoch_drops;
    (void)psid;
    return;
  }
  uint8_t slot = 0;
  uint32_t ae = 0;
  {
    const Assoc& a = *rooms_.at(room_id).assoc[d.aid];
    slot = a.slot;
    ae = a.assoc_epoch;
  }
  Disassoc fwd = d;
  fwd.assoc_epoch = ae;
  fwd.child_slot = slot;
  fwd.origin = disassoc_origin::PARENT;
  spect_aid_left(room_id, d.aid, disassoc_origin::PARENT);   // 3.5 LANSRV-PAR
  cleanup_assoc(now, room_id, d.aid, fwd);
  if (party_is_virtual(room_id, slot)) party_parent_disassoc(now, room_id, slot, fwd);
}

void Relay::on_child_disassoc(uint64_t now, uint32_t room_id, uint8_t slot, const Disassoc& d) {
  bool ok = false;
  {
    const Room& room = rooms_.at(room_id);
    if (room.slot_aid[slot & 7]) {
      const uint8_t aid = *room.slot_aid[slot & 7];
      const Assoc& a = *room.assoc[aid];
      ok = (d.assoc_epoch == 0 || d.assoc_epoch == a.assoc_epoch) && (d.aid == aid || d.aid == 0);
    }
  }
  // a child cancelling a pending request -- unless the DISASSOC names an older association (records carrying an old
  // epoch are dropped): a child leaving a stale OK ASSOC_RESP must not cancel the request it has pending meanwhile
  if (ok || d.assoc_epoch == 0) {
    Room& room = rooms_.at(room_id);
    room.pending.erase(std::remove_if(room.pending.begin(), room.pending.end(),
                                      [&](const PendingAssoc& p) { return p.child_slot == slot; }),
                       room.pending.end());
  }
  if (!ok) {
    ++counters.stale_epoch_drops;
    return;
  }
  child_gone(now, room_id, slot, disassoc_origin::CHILD);
}

void Relay::on_round(uint64_t now, uint64_t psid, uint32_t room_id, const WmRound& r) {
  ++counters.rounds_rx;
  uint32_t bss = 0;
  bool started = false;
  uint16_t pmax = 0;
  {
    const Room& room = rooms_.at(room_id);
    bss = room.bss_epoch;
    started = room.started;
    pmax = room.parent_max;
  }
  if (r.bss_epoch != bss || !started) {
    ++counters.stale_epoch_drops;
    return;
  }
  if (r.assoc_epoch != 0) {
    violation(now, psid, "WM_ROUND assoc_epoch from parent");
    return;
  }
  size_t total = 0;
  for (const auto& p : r.pkts) total += p.data.size();
  if (pmax != 0 && total > pmax) {
    violation(now, psid, "WM_ROUND larger than parent_max");
    return;
  }
  spect_round(room_id, r);   // 3.5 LANSRV-PAR
  // V3-HOSTMIG F2: the header a host statue's rounds continue from
  {
    Room& room = rooms_.at(room_id);
    if (room.hostmig) room.hs_last_round = std::make_pair(r.round, r.flags);
  }
  std::vector<std::pair<uint8_t, uint32_t>> ghosts;
  std::vector<std::tuple<uint8_t, uint32_t, uint8_t>> virt;
  std::vector<std::tuple<uint8_t, uint32_t, uint64_t>> targets;
  {
    Room& room = rooms_.at(room_id);
    for (uint8_t aid = 1; aid <= MAX_AID; ++aid) {
      if (!room.assoc[aid]) continue;
      Assoc& a = *room.assoc[aid];
      if (a.statue) {
        // K1: answered below by the relay
        ++a.rounds_out;
        ++a.replies_in;
        a.last_round_out = std::max(a.last_round_out, r.round);
        a.last_reply_round = r.round;
        ghosts.emplace_back(aid, a.assoc_epoch);
        continue;
      }
      if (!room.slot_session[a.slot]) {
        // V22: a virtual station answers below (vstation)
        virt.emplace_back(aid, a.assoc_epoch, a.slot);
        continue;
      }
      // counted so that a child can never reply more often than it was polled (see on_reply)
      ++a.rounds_out;
      a.last_round_out = std::max(a.last_round_out, r.round);
      targets.emplace_back(aid, a.assoc_epoch, *room.slot_session[a.slot]);
    }
  }
  // K1: a statue answers every round at once with an empty reply (the ARM7 auto-reply with nothing queued)
  for (const auto& [aid, ae] : ghosts) {
    ++counters.k1_ghost_replies;
    const uint64_t tag = (static_cast<uint64_t>(aid) << 32) | ae;
    WmReply w;
    w.bss_epoch = r.bss_epoch;
    w.assoc_epoch = ae;
    w.round = r.round;
    w.aid = aid;
    queue_r(now, psid, w, tag, false, now);
  }
  if (!virt.empty()) party_round(now, psid, room_id, r, virt);
  for (const auto& [aid, ae, csid] : targets) {
    WmRound c;
    c.bss_epoch = r.bss_epoch;
    c.assoc_epoch = ae;
    c.round = r.round;
    c.flags = r.flags;
    for (const auto& p : r.pkts)
      if (p.dest & (1u << aid)) c.pkts.push_back(p);
    ++counters.rounds_fanout;
    queue_r(now, csid, c, ae, false, now);
  }
}

void Relay::on_reply(uint64_t now, uint64_t csid, uint32_t room_id, uint8_t slot, const WmReply& r) {
  bool ok = false;
  std::optional<uint64_t> parent;
  uint16_t cmax = 0;
  uint64_t outstanding = 0;
  uint32_t last_reply = 0, last_out = 0;
  {
    const Room& room = rooms_.at(room_id);
    const auto& a = room.assoc[std::min<uint8_t>(r.aid, MAX_AID)];
    ok = r.aid >= 1 && r.aid <= MAX_AID && room.started && r.bss_epoch == room.bss_epoch && room.slot_aid[slot & 7] &&
         *room.slot_aid[slot & 7] == r.aid && a && a->assoc_epoch == r.assoc_epoch;
    outstanding = a ? sat_sub(a->rounds_out, a->replies_in) : 0;
    parent = room.parent_sid();
    cmax = room.child_max;
    last_reply = a ? a->last_reply_round : 0;
    last_out = a ? a->last_round_out : 0;
  }
  if (!ok) {
    ++counters.stale_epoch_drops;
    return;
  }
  size_t total = 0;
  for (const auto& p : r.pkts) total += p.data.size();
  if (cmax != 0 && total > static_cast<size_t>(cmax) + 2) {
    violation(now, csid, "WM_REPLY larger than child_max+2");
    return;
  }
  // a child answers each round once (ARM7 auto-reply): a reply with no round outstanding is the child's fault and is
  // not forwarded, so it can never fill the parent's R queue
  if (outstanding == 0) {
    ++counters.replies_without_round;
    violation(now, csid, "WM_REPLY without an outstanding round");
    return;
  }
  // M3b: one reply per round, in round order, to a round it was sent, within the reply window
  if (r.round <= last_reply || r.round > last_out) {
    ++counters.replies_out_of_order;
    violation(now, csid, "WM_REPLY round out of order");
    return;
  }
  if (last_out - r.round >= REPLY_WINDOW) {
    ++counters.replies_out_of_window;
    violation(now, csid, "WM_REPLY older than the reply window");
    return;
  }
  {
    Room& room = rooms_.at(room_id);
    if (room.assoc[r.aid]) {
      ++room.assoc[r.aid]->replies_in;
      room.assoc[r.aid]->last_reply_round = r.round;
    }
  }
  spect_reply(room_id, r.bss_epoch, r.aid, r.pkts);   // 3.5 LANSRV-PAR
  if (parent) {
    const uint64_t tag = (static_cast<uint64_t>(r.aid) << 32) | r.assoc_epoch;
    ++counters.replies_fwd;
    queue_r(now, *parent, r, tag, false, now);
  } else if (rooms_.at(room_id).hs) {
    // V3-HOSTMIG F2: an answer to a synthetic round
    ++counters.hostmig.phantom_replies;
  }
}

}  // namespace lansrv
