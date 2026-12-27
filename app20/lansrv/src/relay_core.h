// app20/lansrv/src/relay_core.h -- the relay core of the in-process LAN server: "virtual air" for the game's local
// wireless (ruling 69 F4, docs/V3_HOST_ROUNDOK_PLAN.md §3 F2 and F4; docs/V3_LANSRV.md commit 5).
//
// Port of net/blt2-net/src/relay.rs (stage 2, v3/s2-net 1d57e4c, with the review fix R-1; since docs/V3_LANSRV.md
// §16 also the 2.2 relay hotfix bounds R-1b, R-1c and R-1d as v3/s2-net 0444950 has them) and its V22 child module
// vstation.rs, the LAN subset, decision for decision. Sans-IO, behind the RelayCore seam of relay_port.h: drive it
// with on_datagram() for every received UDP datagram, poll() for timers and flush() after each batch; send what
// take_out() returns. The IO shell is server.cpp.
//
//   * R-1d memory bounds: a per-seat history keeps at most HIST_MAX slots (trim before push) and parks only its
//     newest leg, shrunk; all histories within cfg.hist_bytes_max; each session's backlog within
//     cfg.r_backlog_max_bytes (2 MiB); all R lanes within cfg.r_held_max (largest holders dropped first, QUEUE_CAP);
//     counters.mem shows when a bound acted.
//
//   * sessions: HELLO (ticket lookup first, per-IP table and per-ticket bucket, key derivation, tag), WELCOME, REJECT,
//     replay window, path validation with the 3x anti-amplification cap, liveness (STALLED after t_stall, dropped
//     after t_drop), BYE;
//   * rooms: <= 8 stations, slot <-> session, the parent, bss_epoch, the beacon cache and its pushes, the
//     association broker (ASSOC_REQ held until the parent's BSS of that epoch runs with entry open, up to
//     t_connect), assoc_epoch per association, deauth on RESET/END, epochs scoped to the parent's session;
//   * forwarding: WM_ROUND to each associated child (only its packets), WM_REPLY to the parent (one per round, in
//     order, within REPLY_WINDOW), the R lane with the relay-side backlog and void_r tombstones;
//   * DataSharing: one Sequencer per room and ds_epoch, F-lane set delivery with redundancy, fill, gap/arrival kicks
//     and the drain after a graceful close (DS_CLOSE FINAL), input acks; automatic L at every DS_OPEN (auto_l.h);
//   * K1: a child lost in a running match becomes a statue (the relay answers its rounds);
//   * V3-HOSTMIG F2 (per room: the relay flag AND the creator's caps): a parent lost in a running match (silent for
//     k1_drop, its BYE, a violation or queue cap, or an ENDED with DataSharing open) becomes a host statue when at
//     least host_statue_min_live live real children remain: synthetic empty WM_ROUNDs every FRAME_US (the first in
//     the same poll), the cached beacon kept, no LOST, no DS_CLOSE, the parent ticket retired (REJECT ROOM_CLOSED),
//     ASSOC_REQ refused; a RESET always takes the native deauth path; RelayEvent HostStatue / ParentLost for the
//     lobby;
//   * V22 online party (owner answer 4): virtual stations driven by their owner's PARTY_INPUT (vstation.h).
//
// Left out (plan §3 F4 "LAN subset"): the mid-match L change modes (ladapt: off by default in blt2-server, and its
// tick-ratio measurement only writes the event log), the event log, the RTT trace, the server-side impairment, the
// stats JSON. None of them changes a datagram the relay sends with blt2-server's LAN defaults. (3.5 LANSRV-OZET: the
// tick-ratio windows now run when asked for, for the slow-player mark and the end-of-match summary: relay_slow.h.) Voice (B2V/1) never
// reaches the relay core, as in server.rs: the IO shell hands it to the voice hub on its own thread (voice_hub.h,
// voice_shell.h; ruling 71, docs/V3_LANSRV.md §17).
//
// Drift contract: vectors/relay*.txt are transcripts of the Rust Relay (Relay::new_seeded, public API only,
// app20/lansrv/vectors/gen relay_vec.rs): every datagram in, every datagram out (length and hash64), every relay
// event and the counters; ctest lansrv_relay replays them.
//
// Iteration order: Rust keeps sessions and rooms in HashMaps (a per-instance random order); here they are ordered
// maps. Per destination the datagram stream does not depend on that order (the generator checks each transcript
// over several Relay instances); the vectors compare the outputs stably sorted by destination and the events as a
// sorted set.
//
// Single-threaded: owned by the server thread. The automatic-L background worker (AutoLWorker) only receives copies.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "auto_l.h"
#include "dsseq.h"
#include "lan_limits.h"
#include "relay_link.h"
#include "relay_port.h"
#include "relay_seed.h"   // 3.6 DURUM-LANSRV
#include "relay_slow.h"
#include "rng.h"
#include "stats.h"
#include "vstation.h"
#include "wm_net_codec.h"
#include "wm_net_crypto.h"

namespace lansrv {

namespace b5 {   // 3.7 P-YEREL-LANSRV (replay_rec.h)
struct Capture;
struct RelayState;
struct PointMsg;   // 3.7 Y-NOKTA
}  // namespace b5
namespace rpnt {   // 3.7 Y-NOKTA (replay_points.h)
struct PointBox;
}  // namespace rpnt
namespace spect {   // 3.5 LANSRV-PAR (relay_spect.h)
struct RelaySpect;
struct SpectCounters;
struct Item;
struct SpecReq;
enum class SDrop : uint8_t;
}  // namespace spect

constexpr uint32_t K1_CATCHUP_ROUNDS = 32;   // K1-RACE: newest unanswered rounds answered at once
constexpr size_t HELLO_IP_SLOTS = 4096;      // per-IP HELLO rate-limit table (fixed memory)
constexpr uint32_t REPLY_WINDOW = 1536;      // M3b: a reply must answer one of the newest 1536 rounds
constexpr uint64_t SET_KEY = 1ull << 63;     // OutItem key flag of DS_SET items (low bits = set index)
constexpr uint64_t INPUT_ACK_KEY = 1ull << 62;
constexpr size_t KICK_DATAGRAMS = 2;         // M8: a kick makes due the oldest sets filling this many datagrams
constexpr size_t SET_FILL_MAX = 32;          // M8: fill sets offered per datagram at most
constexpr uint64_t DS_DRAIN_US = 2000000;    // M6: a drain resends this long after a graceful close at most
// R-1d: the running total of history bytes only adds growth (a freed or shrunk segment is not subtracted); a growth
// it refuses recounts the exact total, at most this often (in between, the growth is refused)
constexpr uint64_t HIST_RECOUNT_US = 100000;
// R-1d: a record held on an R lane (relay-side backlog, the link's unacked window) counts its encoded length plus
// this much for its own allocations; a received record waiting in the link's reorder buffer counts as
// R_IN_REC_BYTES (decoded, up to MAX_RECORD bytes of data)
constexpr size_t R_REC_OVERHEAD = 256;
constexpr size_t R_IN_REC_BYTES = 2 * wmnet::MAX_RECORD + R_REC_OVERHEAD;

struct Addr {
  Ip4 ip = 0;
  uint16_t port = 0;
  bool operator==(const Addr& o) const { return ip == o.ip && port == o.port; }
  bool operator!=(const Addr& o) const { return !(*this == o); }
  bool operator<(const Addr& o) const { return ip != o.ip ? ip < o.ip : port < o.port; }
  std::string str() const { return ip4_str(ip) + ":" + std::to_string(port); }
};

// relay.rs RelayConfig, the LAN subset (RelayConfig::lan() defaults; TEST build: K1, party and hostmig on).
struct RelayConfig {
  uint8_t mode = wmnet::mode::LAN;
  uint64_t t_drop_us = 5000000;
  uint64_t t_stall_us = 500000;
  uint64_t t_connect_us = 10000000;
  LinkConfig link;
  uint64_t beacon_push_us = 1000000;
  uint64_t stats_push_us = 1000000;
  bool strict = false;  // never aborts here (R-2); the relay keeps it off
  uint32_t max_violations = 32;
  double hello_burst = 20.0;
  double hello_per_s = 10.0;
  // SEC1-15 (relay.rs hello_fail_burst/hello_fail_per_s): the per-ticket budget of HELLOs whose tag fails
  double hello_fail_burst = 20.0;
  double hello_fail_per_s = 10.0;
  // SEC1-12 (relay.rs hello_future_ms): a HELLO this many ms ahead of the wall clock is refused (0 = off).
  // SEC5-REV-1: 0 = RelayConfig::lan() (this server is always a LAN host: its clock is often wrong); the Rust
  // dedicated() value is 15 min, which the vectors carry as a cfg key
  uint64_t hello_future_ms = 0;
  uint64_t path_retry_us = 250000;
  uint32_t path_max_tries = 8;
  uint64_t tick_us = 1000;
  size_t max_sets_per_flush = 16;
  size_t set_redundancy = 4;
  bool set_fill = true;
  uint64_t ds_gap_kick_us = 50000;
  uint32_t ds_backoff_max_shift = 1;
  uint64_t ds_kick_after_us = FRAME_US - 2000;
  // relay-side R backlog per session: exceeding either bound disconnects that member (QUEUE_CAP). R-1d: 2 MiB (was
  // 8 MiB); the largest backlog in all evidence is 330 records (~0.36 MB)
  size_t r_backlog_max = 16384;
  size_t r_backlog_max_bytes = size_t(2) << 20;
  // R-1d: all automatic-L histories together (live and parked, by allocated capacity) stay within this; a live
  // history that would grow past it keeps its capacity and drops its oldest entry instead (mem.hist_refused). An
  // honest 8-player room holds at most ~4 MiB
  size_t hist_bytes_max = size_t(64) << 20;
  // R-1d: all sessions' R lanes together (backlog, the link's unacked window and its reorder buffer; see
  // R_REC_OVERHEAD) stay within this; above it the sessions holding the most are disconnected (QUEUE_CAP), largest
  // first, until the rest holds at most 3/4 of it (mem.r_held_drops). 48 MiB covers the honest worst (128 players of
  // 16 rooms in a simultaneous 4.5 s outage hold ~46 MiB)
  size_t r_held_max = size_t(48) << 20;
  bool log = false;
  size_t assoc_batch = 0;  // tests only (--hold-assoc N)
  bool k1_statue = true;
  uint64_t k1_drop_us = K1_DROP_US;
  bool party = true;
  bool host_statue = true;
  size_t host_statue_min_live = HOSTMIG_MIN_LIVE;
  // v3.1 NAME-SEAT (relay.rs RelayConfig::seat_map): RelayEvent::SeatMap for the lobby, checked every poll, sent on
  // change. Off here as in RelayConfig::lan() (the transcripts that do not name it stay as they were); blt2-lansrv
  // and the in-process server turn it on (--seat-map, default on).
  bool seat_map = false;
  // 3.5 LANSRV-OZET (relay.rs RelayConfig::slow_mark / match_summary, relay_slow.h): RelayEvent::SlowMark for the lobby
  // (the player the room waits for) and RelayEvent::MatchLcap (the end-of-match summary with the ceiling suggestion).
  // Off here as in RelayConfig::lan(); blt2-lansrv takes --slow-mark (default off, as blt2-server) and --match-summary
  // (default on, as blt2-server); the in-process server of a Switch-hosted room turns both on.
  bool slow_mark = false;
  bool match_summary = false;
  // 3.7 Y-LANESIT (relay.rs RelayConfig::slow_mark_subst, NET-L B9-3): the slow mark's "replaced" rule, hot / severe
  // substitutes per window. 10 / 60 here as in RelayConfig::lan(); blt2-lansrv `--slow-mark-subst H,S`; the in-process
  // server of a device-hosted room takes ruling 296's 60 / 300 (the live units' `--slow-mark-subst 60,300`).
  uint64_t slow_mark_subst_hot = MARK_SUBST_HOT;
  uint64_t slow_mark_subst_severe = MARK_SUBST_SEVERE;
  // 3.5 LANSRV-PAR (relay.rs RelayConfig::spectate / rejoin; relay_spect.h): the set store and the returning stations of
  // REJOIN-1 in a LAN room. Off here as in RelayConfig::lan(); blt2-lansrv's `--rejoin on` turns both on (as blt2-server
  // `--mode lan --rejoin on`), and so does the in-process server of a Switch-hosted room.
  bool spectate = false;
  bool rejoin = false;
  // 3.5 BOT-2 (relay.rs RelayConfig::takeover, BOT-1): a newcomer's ticket (add_rejoiner with spect::TAKE_AID) and its
  // TAKE_READY (the lowest free computer seat, Sequencer::take_seat). Off (default, as blt2-server) = the relay before
  // it, byte for byte; blt2-lansrv `--takeover on` (needs `--rejoin on`) and InProcSpec::takeover turn it on.
  bool takeover = false;
  // 3.6 DURUM-LANSRV (relay.rs RelayConfig::seed, DURUM-ROLE; relay_seed.h): the lobby may give the match parent an uploader
  // ticket and a newcomer a ticket that receives the round-start state (SPEC_SEED, seed_wire.h); the relay keeps the room's
  // newest base and J containers. Off (default, as blt2-server) = the relay before it, byte for byte (no seed role exists;
  // SPEC_SEED stays a protocol error); blt2-lansrv `--seed on` (needs `--rejoin on`) and InProcSpec::seed turn it on.
  bool seed = false;
  // 3.6 C-LAN-GEC (relay.rs RelayConfig::late_fill / late_margin_us / late_stale / late_rtt_k; relay_late.cpp): B15 late
  // fill, a set closes at its deadline with substitutes for the late members. Off here as in RelayConfig::lan() (every
  // transcript that does not name it stays as it was); blt2-lansrv takes --late-fill on|off (default off, as blt2-server),
  // --late-margin-ms, --late-stale, --late-rtt-k; the in-process server of a device-hosted room turns it on.
  bool late_fill = false;
  int64_t late_margin_us = -5000;            // latefill.rs LATE_MARGIN_US_DEFAULT
  uint64_t late_stale = LATE_STALE_DEFAULT;  // dsseq_late.rs LATE_STALE_DEFAULT (30)
  double late_rtt_k = 2.0;                   // latefill.rs LATE_RTT_K_DEFAULT
  AutoLConfig autol;  // policy, l_session, l_first_step, async_l; R-1/R-1b/R-1c bounds (l_fill_max, l_replay_rows_max,
                      // l_job_rows_max, l_open_min_us)
};

// relay.rs PartyCounters (V22)
struct PartyCounters {
  uint64_t rooms = 0, virtuals = 0, assoc_req = 0, assoc_ok = 0, assoc_refused = 0, replies = 0, left = 0,
           owner_left = 0, statues = 0, ds_driven = 0, inputs_rx = 0, inputs_not_owner = 0, inputs_stale = 0,
           nv_mismatch = 0, driven_fallback = 0;
  bool is_zero() const;
};

// relay.rs HostmigCounters (V3-HOSTMIG F2)
struct HostmigCounters {
  uint64_t statues = 0, refused = 0, ended_ds_open = 0, ended = 0, phantom_rounds = 0, phantom_round_copies = 0,
           phantom_replies = 0, beacons_kept = 0, hello_retired = 0, assoc_refused = 0, flag2_mismatch = 0,
           parent_lost = 0;
  bool is_zero() const;
};

// relay.rs MemCounters (R-1d): how often the global memory bounds acted (hist_bytes_max, r_held_max)
struct MemCounters {
  uint64_t hist_refused = 0;  // a live automatic-L history kept its capacity instead of growing
  uint64_t r_held_drops = 0;  // sessions disconnected (QUEUE_CAP) by r_held_max (also in r_cap_violations)
  bool is_zero() const { return hist_refused == 0 && r_held_drops == 0; }
};

// 3.6 C-LAN-GEC: relay.rs latefill::LateCounters (absent from fields() and the stats JSON while all 0)
struct LateCounters {
  uint64_t sessions = 0, sets_filled = 0, substituted = 0, late_inputs = 0, carried = 0, waits_set_busy = 0,
           waits_not_idle = 0, waits_stale = 0, waits_no_record = 0;
  bool is_zero() const {
    return sessions == 0 && sets_filled == 0 && substituted == 0 && late_inputs == 0 && carried == 0 &&
           waits_set_busy == 0 && waits_not_idle == 0 && waits_stale == 0 && waits_no_record == 0;
  }
};

// relay.rs RelayCounters (without the ladapt / tick-ratio counters: not in the LAN subset)
struct RelayCounters {
  uint64_t rx_dgrams = 0, rx_bytes = 0, tx_dgrams = 0, tx_bytes = 0, malformed = 0, oversized = 0,
           unknown_session = 0, bad_tag = 0, replayed = 0;
  uint64_t hello_rx = 0, hello_ok = 0, hello_unknown_ticket = 0, hello_bad_tag = 0, hello_replay = 0, hello_stale = 0,
           hello_rate_limited = 0, hello_rejected = 0, hello_dev_nonprivate = 0, hello_retransmit = 0;
  uint64_t sessions_created = 0, sessions_timeout = 0, sessions_left = 0, sessions_replaced = 0,
           sessions_violation = 0, sessions_room_closed = 0;
  uint64_t violations = 0, record_errors = 0, path_migrations = 0, path_validated = 0, path_reverted = 0,
           amp_limited = 0, items_kept = 0, items_dropped = 0, stale_epoch_drops = 0;
  uint64_t rounds_rx = 0, rounds_fanout = 0, replies_fwd = 0, assoc_req = 0, assoc_ok = 0, assoc_fail = 0,
           assoc_timeout = 0, assoc_held = 0, assoc_resp_unclaimed = 0, disassoc = 0, beacons_rx = 0,
           beacons_pushed = 0;
  uint64_t ds_opened = 0, ds_closed = 0, ds_close_final = 0, ds_drains = 0, ds_drains_done = 0, ds_drains_expired = 0,
           ds_drain_resent = 0, ds_halted = 0, ds_late_joins = 0, ds_sets_composed = 0, ds_sets_sent = 0,
           ds_sets_resent = 0, ds_resend_echo = 0, ds_resend_timer = 0, ds_resend_overdue = 0, ds_sets_redundant = 0,
           ds_sets_fill = 0, ds_resend_gap = 0, ds_gap_kicks = 0, ds_arrival_kicks = 0, ds_inputs_rx = 0,
           ds_input_errors = 0, ds_window_overrun = 0;
  uint64_t i1_asserts = 0, i2_asserts = 0, i3_asserts = 0, r_cap_violations = 0, r_backlogged = 0, r_backlog_peak = 0,
           replies_without_round = 0, hello_ticket_limited = 0, epoch_resets = 0;
  uint64_t echo_replies = 0, replies_out_of_order = 0, replies_out_of_window = 0, child_leave_replies_kept = 0,
           beacon_push_skipped_stalled = 0;
  uint64_t k1_statues = 0, k1_ghost_replies = 0, k1_assoc_refused = 0, k1_statues_removed = 0, k1_fallback_native = 0;
  PartyCounters party;
  HostmigCounters hostmig;
  MemCounters mem;  // R-1d (absent from fields() and the stats JSON while all 0)
  LateCounters late_fill;   // 3.6 C-LAN-GEC (absent from fields() and the stats JSON while all 0)
  // serde's field order and names (the vectors print them as key=value); auto_l_* come from AutoL::counters
  std::vector<std::pair<std::string, uint64_t>> fields() const;
};

// V3-HOSTMIG F2: a room's host statue (relay.rs HostStatueSnap)
struct HostStatueSnap {
  uint8_t slot = 0;
  uint64_t since_us = 0;
  std::string why;
  uint8_t flag2 = 0;
  std::optional<uint8_t> lead;
  uint64_t period_us = FRAME_US;
  uint32_t round = 0;
  uint8_t flags = 0;
  uint64_t phantom_rounds = 0;
};

struct SessionSnap {
  uint64_t session_id = 0;
  uint32_t room = 0;
  uint8_t slot = 0, role = 0;
  Addr addr;
  bool validated = false;
  uint64_t srtt_us = 0, rttvar_us = 0, min_rtt_us = 0;
  uint32_t rx_loss_ppm = 0;
  size_t r_backlog = 0;
};

struct RoomSnap {
  uint32_t room = 0;
  std::string name;
  size_t sessions = 0;
  uint32_t bss_epoch = 0;
  size_t associated = 0;
  std::optional<uint32_t> ds_epoch, ds_l;
  std::optional<uint64_t> ds_newest;
  bool ds_halted = false;
  std::optional<SeqAsserts> ds_asserts;
  std::optional<SeqStats> ds_stats;
  uint16_t k1_statues = 0;
  std::vector<uint8_t> k1_statue_slots;
  std::vector<PartySnap> party;
  bool hostmig = false;
  std::optional<HostStatueSnap> host_statue;
};

struct RelaySnapshot {
  RelayCounters counters;
  AutoLCounters autol;
  HistSummary added_latency_us, processing_us;
  size_t sessions = 0, rooms = 0;
  std::vector<SessionSnap> per_session;
  std::vector<RoomSnap> per_room;
};

class Relay final : public RelayCore {
 public:
  explicit Relay(RelayConfig cfg);                 // OS randomness (path challenges)
  Relay(RelayConfig cfg, uint64_t seed);           // deterministic randomness (Relay::new_seeded: tests, vectors)
  ~Relay() override;

  RelayConfig cfg;
  RelayCounters counters;
  AutoL autol;

  // ---- RelayPort (the lobby)
  std::optional<uint32_t> open_room(uint64_t now, const std::string& name, const std::vector<RelayMember>& members,
                                    uint64_t ttl_us, bool dev, const RoomOptions& opt) override;
  void close_room(uint32_t room) override { close_room_at(last_now_, room); }
  void set_virtuals(uint32_t room, const std::vector<VirtualSpec>& v) override { set_virtuals_at(last_now_, room, v); }
  // v3.1 LCAP (relay_lcap.rs set_room_l_max): the relay room's own ceiling, clamped to [L_MIN, the policy's max]; a
  // fixed --l has none
  void set_room_l_max(uint32_t room, uint32_t l_max) override;
  bool party_supported() const override { return cfg.party; }
  // 3.5 LANSRV-PAR (relay_spect.cpp): REJOIN-1's returning stations in a LAN room
  bool set_spect(uint32_t room, const std::array<uint8_t, 8>& watch8, uint8_t engine) override;
  bool add_rejoiner(uint32_t room, uint8_t spect, const wmnet::Ticket& ticket, uint8_t aid) override {
    return add_rejoiner_at(last_now_, room, spect, ticket, aid);
  }
  void remove_spectator(uint32_t room, uint8_t spect) override { remove_spectator_at(last_now_, room, spect); }
  bool add_rejoiner_at(uint64_t now, uint32_t room, uint8_t spect, const wmnet::Ticket& ticket, uint8_t aid);
  void remove_spectator_at(uint64_t now, uint32_t room, uint8_t spect);
  void spect_seed(uint64_t seed);   // tests, vectors: deterministic spectator challenges (relay.rs spect_seed)
  // 3.6 DURUM-LANSRV (relay_seed.cpp; relay_spect.rs add_spectator, relay_seed.rs public API): a plain spectator ticket (the
  // match parent's uploader), the seed role of a ticket, the host's answer; observation for tests and vectors
  bool add_spectator(uint32_t room, uint8_t spect, const wmnet::Ticket& ticket) override {
    return add_spectator_at(last_now_, room, spect, ticket);
  }
  bool seed_role(uint32_t room, uint8_t spect, uint8_t role) override { return seed_role_at(last_now_, room, spect, role); }
  bool seed_answer(uint32_t room, uint8_t spect, bool accept) override {
    return seed_answer_at(last_now_, room, spect, accept);
  }
  bool add_spectator_at(uint64_t now, uint32_t room, uint8_t spect, const wmnet::Ticket& ticket);
  bool seed_role_at(uint64_t now, uint32_t room, uint8_t spect, uint8_t role);
  bool seed_answer_at(uint64_t now, uint32_t room, uint8_t spect, bool accept);
  const seed::SeedCounters* seed_counters() const;
  void seed_caps(size_t room, size_t relay);   // tests: smaller seed memory caps (0 = the constants)
  std::optional<uint32_t> seed_ds_epoch(uint32_t room) const;
  size_t seed_bytes(std::optional<uint32_t> room) const;
  std::pair<std::optional<seed::Key>, std::optional<seed::Key>> seed_stored(uint32_t room) const;
  const char* seed_joiner(uint32_t room, uint8_t spect) const;   // nullptr = none
  const spect::SpectCounters* spect_counters() const;
  // 3.7 P-YEREL-LANSRV (relay_b5.cpp; relay_b5.rs public API): the LAN room's match recording. replays_enable applies on a
  // spectating relay that is dedicated or a LAN relay with --rejoin on (the C++ program is LAN only); a closed session goes
  // to `offer` (the writer's queue; never blocks) or, without one, waits in take_replay_captures (tests, vectors).
  bool set_spect_sim(uint32_t room, const std::array<uint8_t, 8>& sim8) override;
  void replays_enable(bool on);
  bool replays_on() const;
  void replays_sink(std::function<bool(b5::Capture&&)> offer, std::function<size_t()> queued_bytes);
  std::vector<b5::Capture> take_replay_captures();
  uint64_t replay_mac_overflow() const;
  // 3.7 Y-NOKTA (relay_b5.rs replay_points_enable / replay_points_on / replay_points_counts / take_replay_points /
  // replay_point_lost): the round points of the recorded sessions (`--replay-points on`, only while replays are on). A chosen
  // point goes to the sink (the writer's queue; never blocks; a refusal makes the next point full) or, without one, waits in
  // take_replay_points (tests, vectors). Counts: (points handed over, points not kept, rooms with a stream, waiting round starts)
  void replay_points_enable(bool on);
  bool replay_points_on() const;
  void replay_points_sink(std::function<bool(b5::PointMsg&&)> offer);
  std::tuple<uint64_t, uint64_t, size_t, size_t> replay_points_counts() const;
  std::vector<b5::PointMsg> take_replay_points();
  void replay_point_lost(uint32_t room);
  size_t spect_session_count() const;
  size_t spect_store_bytes(std::optional<uint32_t> room) const;

  // relay.rs open_room (host migration follows cfg.host_statue: dev rooms, tools) and open_room_hostmig
  uint32_t open_room_cfg(uint64_t now, const std::string& name, const std::vector<RelayMember>& members,
                         uint64_t ttl_us, bool dev);
  uint32_t open_room_hostmig(uint64_t now, const std::string& name, const std::vector<RelayMember>& members,
                             uint64_t ttl_us, bool dev, bool hostmig);
  void close_room_at(uint64_t now, uint32_t room);
  void set_virtuals_at(uint64_t now, uint32_t room, const std::vector<VirtualSpec>& v);

  // ---- RelayCore (the IO shell)
  void on_datagram(uint64_t now, Ip4 src_ip, uint16_t src_port, const uint8_t* data, size_t n) override;
  void poll(uint64_t now) override;
  void flush(uint64_t now) override;
  uint64_t next_wakeup(uint64_t now) const override;
  std::vector<Outgoing> take_out() override;
  std::vector<RelayEvent> take_events() override;
  size_t sessions() const override { return sessions_.size(); }
  size_t rooms() const override { return rooms_.size(); }
  void background(uint64_t now) override;

  // ---- automatic L in the background (relay.rs take_l_jobs / set_l_result_why; the IO shell or background())
  std::vector<LJob> take_l_jobs(uint64_t now);
  void set_l_result(uint32_t room, uint32_t l, uint64_t at_us, double ms, std::string why);

  // ---- R-1d accounting (diagnostics, tests): exact totals, recounted from the sessions and rooms
  size_t hist_bytes() const;
  size_t r_held_bytes() const;

  // ---- diagnostics, tests
  RelaySnapshot snapshot() const;
  std::optional<std::string> room_name(uint32_t id) const;
  std::optional<uint64_t> ds_newest(uint32_t room) const;
  const SessHistStore& session_history() const { return autol.sess; }
  size_t hello_limiter_slots() const { return hello_ip_limit_.slots(); }
  // The snapshot as blt2-server's --stats-json writes it (serde's RelaySnapshot shape, read by netprobe
  // --server-stats): counters (party / hostmig when not zero), the latency summaries, sessions, rooms, per_room;
  // per_session is left empty (netprobe does not read it); R-3 adds "rtt_sessions" (room, slot, srtt/rttvar/min RTT).
  std::string snapshot_json() const;
  // relay.rs record_latency / record_processing (the IO shell, after each send / each received datagram)
  void record_latency(uint64_t us) override;
  void record_processing(uint64_t us) override { proc_latency.add(us); }
  Hist latency, proc_latency;

 private:
  enum class DropWhy : uint8_t { Timeout, Left, Replaced, Violation, QueueCap, RoomClosed,
                                 BuildMismatch /* E12-2: the host pinned another build; the child gets REJECT 4 */ };
  static const char* drop_name(DropWhy w);

  struct TicketEntry {
    wmnet::Ticket ticket;
    uint32_t room = 0;
    uint8_t slot = 0, role = 0;
    bool dev = false;
    uint64_t expires_us = 0;
    bool used = false;
    std::optional<uint64_t> live;
    uint64_t last_hello_ms = 0;
    std::deque<uint64_t> retired;
    std::pair<double, uint64_t> hello_bucket{0.0, 0};  // VERIFIED HELLOs (SEC1-15)
    std::pair<double, uint64_t> hello_fail_bucket{0.0, 0};   // HELLOs whose tag failed (SEC1-15)
    bool retired_statue = false;  // F2: the holder became a host statue
  };
  struct PathState {
    bool validated = false;
    std::optional<std::array<uint8_t, 8>> challenge;
    uint64_t sent_us = 0;
    uint32_t tries = 0;
    uint64_t bytes_in = 0, bytes_out = 0;
    std::optional<Addr> prev_addr;
  };
  struct SessDs {
    uint32_t epoch = 0;
    uint8_t aid = 0;
    uint64_t k = 0;
    std::map<uint64_t, std::pair<uint64_t, uint32_t>> tx;  // set n -> (last tx, count)
    uint64_t ack_next = 0;
    uint32_t ack_sack = 0;
    bool input_ack_dirty = false;
    uint64_t input_ack_since = 0, last_echo_sent = 0, last_ack_rx = 0;
    bool started = false, scan_needed = false;
    uint64_t next_scan_us = 0;
    bool gap_kick = false;
    uint64_t last_set_tx_us = 0, ack_moved_us = 0;
  };
  struct DsDrain {
    SessDs sd;
    uint64_t final_n = 0, until = 0;
  };
  struct Backlogged {
    Record rec;
    uint64_t tag = 0;
    bool sparse = false;
    uint64_t origin = 0;
    size_t len = 0;
  };
  struct Session {
    uint64_t id = 0;
    Addr addr;
    std::unique_ptr<Link> link;
    std::deque<Backlogged> r_backlog;
    size_t r_backlog_bytes = 0;
    uint32_t room = 0;
    uint8_t slot = 0, role = 0;
    std::array<uint8_t, 16> ticket_id{};
    PathState path;
    bool stalled = false;
    std::vector<OutItem> items;
    uint32_t violations = 0;
    std::optional<SessDs> ds;
    std::optional<DsDrain> ds_drain;
    HistSeg hist;
    std::vector<HistSeg> hist_prev;
  };
  struct Assoc {
    uint8_t slot = 0;
    uint32_t assoc_epoch = 0;
    uint64_t rounds_out = 0, replies_in = 0;
    uint32_t last_round_out = 0, last_reply_round = 0;
    bool statue = false;
  };
  struct PendingAssoc {
    uint8_t child_slot = 0;
    wmnet::AssocReq req;
    uint32_t assoc_epoch = 0;
    uint64_t deadline_us = 0;
    bool forwarded = false;
  };
  struct RingSet {
    uint64_t n = 0;
    std::vector<uint8_t> framed;
    uint64_t origin = 0;
  };
  // 3.5 LANSRV-PAR (relay_spect.rs Pending): composed sets of the open session not yet in the spectator store
  // (n, recv_bitmap, data, composition time); only in a room whose store is live (set_spect)
  struct SpectPending {
    std::vector<std::tuple<uint32_t, uint16_t, std::vector<uint8_t>, uint64_t>> sets;
    uint64_t lost = 0;
  };
  // 3.6 C-LAN-GEC (latefill.rs SetClock / RoomLate, without the event-log parts): per set with at least one input, the
  // arrival of its first input and the earliest need-by time of the stations whose input is there
  struct SetClock {
    uint64_t first = 0;
    std::optional<uint64_t> need;
  };
  struct RoomLate {
    std::map<uint64_t, SetClock> clocks;
    std::optional<uint64_t> waited;   // the set whose wait was counted last (one count per set)
    LateStats synced;                 // the sequencer's totals already added to the relay counters
    std::optional<uint64_t> deadline(uint64_t n, int64_t margin_us) const;
  };
  struct RoomDs {
    uint32_t epoch = 0;
    std::unique_ptr<Sequencer> seq;
    uint8_t port = 0;
    uint16_t data_len = 0, aid_bitmap = 0;
    uint8_t flags = 0;
    std::deque<RingSet> ring;
    std::unique_ptr<DsTrack> track;   // 3.5 LANSRV-OZET: only with cfg.slow_mark or cfg.match_summary
    std::unique_ptr<SpectPending> spect;   // 3.5 LANSRV-PAR: only in a room with a live set store
    RoomLate late;                         // 3.6 C-LAN-GEC: empty with late fill off
  };
  struct Room {
    std::string name;
    std::array<std::optional<uint64_t>, 8> slot_session;
    std::array<std::optional<uint8_t>, 8> slot_role;
    uint32_t bss_epoch = 0;
    bool started = false, entry_open = false;
    uint8_t max_entry = 0;
    uint16_t parent_max = 0, child_max = 0;
    std::optional<std::pair<wmnet::Beacon, std::vector<uint8_t>>> beacon;
    std::array<std::optional<Assoc>, 8> assoc;
    std::array<std::optional<uint8_t>, 8> slot_aid;
    uint32_t next_assoc_epoch = 1;
    std::vector<PendingAssoc> pending;
    std::optional<RoomDs> ds;
    std::optional<RoomDs> ds_drain;
    uint32_t last_ds_epoch = 0;
    std::optional<std::pair<std::array<uint8_t, 8>, std::array<uint8_t, 20>>> build;
    // 3.5 LANSRV-PAR, E12-2 (relay.rs CILA-SRV): `build` came from the room's PARENT (the host); a pin set by a child
    // that connected first is replaced by the host's HELLO, and the children of another build get REJECT 4
    bool build_by_parent = false;
    std::array<std::optional<std::pair<std::array<uint8_t, 8>, std::array<uint8_t, 20>>>, 8> slot_build;
    LRoomCache lcache;
    std::array<std::vector<HistSeg>, 8> slot_hist;
    bool awaiting_parent_start = false;
    bool hostmig = false;                  // F2: host migration is on for this room
    std::optional<HostStatueSnap> hs;      // F2: the host statue standing here
    uint64_t hs_next_us = 0;               // F2: the next synthetic round
    std::optional<std::pair<uint32_t, uint8_t>> hs_last_round;  // F2: the parent's newest real round (round, flags)
    std::array<uint8_t, 8> seat_sent{{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};  // NAME-SEAT: the last SeatMap
    uint8_t ds_slots_sent = 0;   // 3.7 X-GIRIS: the last DsSlots
    std::array<uint8_t, 8> mark_sent{};   // B9: the last SlowMark levels (by lobby slot)
    std::optional<uint64_t> parent_sid() const;
    std::vector<uint64_t> sessions() const;
    std::array<uint8_t, 8> seat_map() const;  // NAME-SEAT (relay.rs Room::seat_map)
  };
  using TicketId = std::array<uint8_t, 16>;

  void fill_rand(uint8_t* b, size_t n);
  void log_line(const std::string& s) const;

  // receive
  void note_source(uint64_t sid, const Addr& src, bool newest, size_t len);
  bool hello_rate_ok(uint64_t now, Ip4 ip, const TicketId& id);
  void send_reject(uint64_t now, const Addr& src, const wmnet::Ticket& t, uint64_t sid, uint8_t reason);
  // SEC-3: `data` is the receive copy (opened in place by the link that takes it)
  void on_hello(uint64_t now, const Addr& src, const wmnet::Header& h, uint8_t* data, size_t n);
  Record welcome_record(uint8_t role, uint8_t slot) const;
  void note_sess_rtt(uint64_t now, uint32_t room_id, uint8_t slot, uint32_t rtt_us, bool in_ds);

  // receive (the body of on_datagram; the wrapper applies R-1d's R-lane bound once the datagram is handled)
  void on_datagram_inner(uint64_t now, Ip4 src_ip, uint16_t src_port, uint8_t* data, size_t n);

  // R-1d: the automatic-L history and R-lane memory bounds (relay.rs hist_push, hist_may_grow, r_held_of,
  // r_held_check)
  void hist_push(uint64_t now, uint64_t sid, uint32_t seq);
  bool hist_may_grow(uint64_t now, size_t add);
  static size_t r_held_of(const Session& s);
  void r_held_check(uint64_t now);

  // helpers
  void violation(uint64_t now, uint64_t sid, const char* what);
  bool queue_r(uint64_t now, uint64_t sid, const Record& rec, uint64_t tag, bool sparse, uint64_t origin);
  void queue_item(uint64_t sid, const Record& rec, uint8_t prio, uint64_t origin);
  void member_event(uint64_t now, uint32_t room, uint8_t slot, uint8_t event, uint8_t reason, uint16_t silent_ms);
  void drop_session(uint64_t now, uint64_t sid, DropWhy why);
  void child_gone(uint64_t now, uint32_t room_id, uint8_t slot, uint8_t origin);
  bool k1_eligible(uint64_t sid) const;
  bool k1_statue(uint64_t now, uint32_t room_id, uint8_t slot, uint8_t origin);
  bool room_hostmig(uint32_t room_id) const;
  bool hs_room_ok(const Room& room) const;
  bool hs_eligible(uint64_t sid) const;
  bool host_statue(uint64_t now, uint32_t room_id, uint8_t slot, std::optional<uint32_t> pds, DropWhy why,
                   const TicketId& ticket_id);
  void phantom_rounds(uint64_t now, uint32_t room_id);
  void host_statue_poll(uint64_t now);
  void parent_gone(uint64_t now, uint32_t room_id);
  void cleanup_assoc(uint64_t now, uint32_t room_id, uint8_t aid, std::optional<wmnet::Disassoc> notify_child,
                     bool keep_replies = false);
  void assoc_fail(uint64_t now, uint32_t room_id, uint8_t slot, uint16_t req_id, uint32_t bss, uint8_t result);
  void scan_all(uint32_t room_id);

  // R lane
  void handle_r(uint64_t now, uint64_t sid, Record rec);
  void on_parent_state(uint64_t now, uint32_t room_id, const wmnet::ParentState& p);
  void forward_parent_state(uint64_t now, uint32_t room_id, const wmnet::ParentState& p);
  void deauth_all(uint64_t now, uint32_t room_id, uint32_t bss);
  void on_assoc_req(uint64_t now, uint32_t room_id, uint8_t slot, const wmnet::AssocReq& a);
  void release_pending(uint64_t now, uint32_t room_id);
  void on_assoc_resp(uint64_t now, uint64_t psid, uint32_t room_id, const wmnet::AssocResp& a);
  void disassoc_unclaimed_ok(uint64_t now, uint64_t psid, uint32_t room_id, const wmnet::AssocResp& a);
  void on_parent_disassoc(uint64_t now, uint64_t psid, uint32_t room_id, const wmnet::Disassoc& d);
  void on_child_disassoc(uint64_t now, uint32_t room_id, uint8_t slot, const wmnet::Disassoc& d);
  void on_round(uint64_t now, uint64_t psid, uint32_t room_id, const wmnet::WmRound& r);
  void on_reply(uint64_t now, uint64_t csid, uint32_t room_id, uint8_t slot, const wmnet::WmReply& r);

  // DataSharing
  std::pair<uint32_t, std::string> choose_l(uint64_t now, uint32_t room_id, const LMembers& members);
  LMembers room_members_for_l(uint32_t room_id) const;
  // `spike`: l_input's L9 first-game spike filter
  LInput make_l_input(uint32_t room_id, const LMembers& members, bool spike = false) const;
  // relay.rs l_rows_bound (R1B-DOS-1): the most rows make_l_input can build, from lengths only
  size_t l_rows_bound(uint32_t room_id, const LMembers& members) const;
  void on_ds_open_parent(uint64_t now, uint64_t psid, uint32_t room_id, const wmnet::DsOpen& d);
  void ds_notify_member(uint64_t now, uint32_t room_id, uint8_t aid, uint64_t sid, uint64_t k, uint64_t j,
                        const wmnet::DsOpen& d, uint32_t l);
  void ds_late_join(uint64_t now, uint32_t room_id, uint8_t aid, uint64_t csid);
  void on_ds_open_child(uint64_t now, uint64_t sid, uint32_t room_id, const wmnet::DsOpen& d);
  void ds_close(uint64_t now, uint32_t room_id, uint8_t reason);
  void on_ds_input(uint64_t now, uint64_t sid, const wmnet::DsInput& d);
  void on_ds_ack(uint64_t now, uint64_t sid, const wmnet::DsAck& a);
  static void push_ring(RoomDs& ds, const ComposedSet& set, uint64_t origin);
  static size_t hs_live(const Room& room);
  static size_t hs_live_players(const Room& room);  // QC-PARTY
  static bool hs_real_live(const Room& room, uint8_t aid);

  // U / C lanes
  void handle_unreliable(uint64_t now, uint64_t sid, Record rec);
  void on_beacon(uint64_t now, uint32_t room_id, const wmnet::Beacon& b);

  // timers, flush
  void push_stats();
  void seat_map_poll();  // v3.1 NAME-SEAT (relay.rs seat_map_poll)
  // 3.5 LANSRV-OZET (relay_slow.h; relay_slow_hooks.cpp): ladapt.rs ds_tick windows, slowmark.rs, relay_lcap.rs
  void ds_track_open(RoomDs& ds, uint64_t now, uint32_t l);
  void ds_tick(uint64_t now, uint32_t room_id);                    // the windows that are due (after inputs, every poll)
  void ds_tick_close(uint64_t now, uint32_t room_id, RoomDs& ds);  // the session's last windows (before it leaves its room)
  void slow_mark_window(uint32_t room_id, std::optional<double> ratio, const std::array<uint64_t, 8>& wait_us);
  void slow_mark_poll();
  void lcap_closed(uint32_t room_id, const RoomDs& ds);
  // 3.6 C-LAN-GEC (relay_late.cpp; latefill.rs `impl Relay` without the event log): the deadline clocks after a DS_INPUT,
  // closing what is due, the poll, the counters, the session's close
  void lf_input(uint64_t now, uint32_t room_id, uint64_t sid, uint8_t aid, uint64_t first_i, uint64_t count);
  void lf_try_close(uint64_t now, uint32_t room_id);
  void lf_poll(uint64_t now);
  void lf_sync(RoomDs& ds);
  void lf_closed(RoomDs& ds);
  bool flush_session(uint64_t now, uint64_t sid);
  static void purge_backlog(Session& s, const std::function<bool(uint8_t, uint64_t)>& pred);

  // V22 party glue (relay_party.cpp; vstation.rs `impl Relay`)
  bool party_is_virtual(uint32_t room, uint8_t slot) const;
  void party_close_room(uint32_t room);
  std::vector<PartySnap> party_snap(uint32_t room) const;
  void party_parent_state(uint64_t now, uint32_t room, const wmnet::ParentState& p);
  void party_beacon(uint32_t room, const wmnet::Beacon& b);
  void party_assoc_fail(uint64_t now, uint32_t room, uint8_t slot, uint16_t req_id, uint32_t bss, uint8_t result);
  void party_assoc_resp(uint64_t now, uint64_t psid, uint32_t room_id, const wmnet::AssocResp& a);
  std::optional<std::tuple<uint8_t, uint8_t, uint8_t>> party_owner_aid(uint32_t room_id, uint8_t vslot) const;
  void party_ds_join_virtual(uint64_t now, uint32_t room_id, uint8_t vslot, uint8_t aid);
  std::vector<uint8_t> party_ds_open_members(uint32_t room_id, uint16_t bitmap) const;
  std::vector<ComposedSet> party_ds_opened(uint32_t room_id, const std::vector<uint8_t>& virtual_aids);
  void party_ds_join_owner(uint32_t room_id, uint8_t aid, uint8_t slot);
  void party_input(uint64_t now, uint64_t sid, const wmnet::PartyInput& p);
  void party_parent_disassoc(uint64_t now, uint32_t room_id, uint8_t slot, const wmnet::Disassoc& d);
  void party_round(uint64_t now, uint64_t psid, uint32_t room_id, const wmnet::WmRound& r,
                   const std::vector<std::tuple<uint8_t, uint32_t, uint8_t>>& targets);
  void party_owner_gone(uint64_t now, uint32_t room_id, uint8_t slot, uint8_t origin, bool statue);
  void party_poll(uint64_t now);
  void party_stats_entries(uint32_t room_id, std::vector<wmnet::StatsEntry>* entries) const;

  // ---- 3.5 LANSRV-PAR: the spectator lane of returning stations (relay_spect.cpp; relay_spect.rs `impl Relay`)
  bool spect_has(uint64_t sid) const;
  std::unique_ptr<SpectPending> spect_pending_for(uint32_t room) const;
  void spect_ds_open(uint64_t now, uint32_t room_id, const wmnet::DsOpen& d, uint16_t bitmap, uint32_t l);
  void spect_drain(uint32_t room_id);
  void spect_cut(uint32_t room_id);
  void spect_push(uint32_t room_id, spect::Item it);
  void spect_event(uint32_t room_id, uint8_t kind, uint8_t aid, uint8_t reason, uint32_t arg, std::optional<uint64_t> n);
  void spect_ds_close(uint32_t room_id, uint8_t reason);
  void spect_statue(uint32_t room_id, uint8_t kind, uint8_t aid, const std::vector<ComposedSet>& sets);
  void spect_join(uint32_t room_id, uint8_t aid, uint64_t k);
  void spect_child_left(uint32_t room_id, uint8_t slot, uint8_t origin);
  void spect_aid_left(uint32_t room_id, uint8_t aid, uint8_t origin);
  void spect_parent_lost(uint32_t room_id);
  void spect_parent_started(uint32_t room_id, uint32_t bss, const std::array<uint8_t, 6>& mac);
  void spect_assoc(uint32_t room_id, uint32_t bss, uint8_t aid, const std::array<uint8_t, 6>& mac,
                   const std::array<uint8_t, wmnet::SSID_LEN>& ssid);
  void spect_reply(uint32_t room_id, uint32_t bss, uint8_t aid, const std::vector<wmnet::Packet>& pkts);
  void spect_round(uint32_t room_id, const wmnet::WmRound& r);
  void spect_close_room(uint64_t now, uint32_t room_id);
  void spect_bound(uint32_t room_id);
  bool spect_prune(uint32_t room_id);
  void spect_gc(uint32_t room_id);
  bool spect_hello(uint64_t now, const Addr& src, const wmnet::Header& h, uint8_t* data, size_t n);
  bool spect_flagless(const TicketId& ticket_id);
  void spect_note_source(uint64_t sid, const Addr& src, bool newest, size_t len);
  void spect_datagram(uint64_t now, const Addr& src, const wmnet::Header& h, uint8_t* data, size_t n);
  void spect_rejoin_ready(uint64_t sid, uint32_t ds_epoch, uint32_t n);
  void spect_take_ready(uint64_t now, uint64_t sid, uint32_t ds_epoch, uint32_t n, uint8_t com_mask,
                        uint8_t free_mask);   // 3.5 BOT-2, GEC-1 (free_mask)
  void take_done_events(uint32_t room_id);                                                           // 3.5 BOT-2
  void spect_rejoin_keys(uint64_t sid, uint32_t room_id, uint32_t ds_epoch, uint32_t first_n,
                         const std::vector<uint16_t>& keys);
  void spect_req(uint64_t now, uint64_t sid, const spect::SpecReq& q);
  void spect_no_history(uint64_t sid, uint32_t epoch, uint32_t n);
  void spect_start(uint64_t now, uint64_t sid, uint32_t serial, size_t idx, uint32_t first_n);
  void spect_drop(uint64_t now, uint64_t sid, spect::SDrop why);
  void spect_poll(uint64_t now);
  void spect_flush(uint64_t now);
  void spect_flush_one(uint64_t now, uint64_t sid);
  void spect_fill(uint64_t now, uint64_t sid);
  void spect_fill_rand(uint8_t* b, size_t n);
  // ---- 3.6 DURUM-LANSRV: the round-start state transfer (relay_seed.cpp; relay_seed.rs `impl Relay`)
  uint32_t seed_welcome_flags(const TicketId& tid) const;
  void seed_session(uint64_t now, uint64_t sid, const TicketId& tid);
  bool seed_allowed(uint64_t sid, const seed::SeedRec& r) const;
  void seed_session_gone(uint64_t sid);
  void seed_forget(uint32_t room, uint8_t spect);
  void seed_room_end(uint32_t room, uint8_t code);
  void seed_close_room(uint32_t room);
  bool seed_rx(uint64_t now, uint64_t sid, const seed::SeedRec& rec);   // false: protocol error (3.6 SEED-KUYRUK)
  std::pair<size_t, bool> seed_queued(uint64_t sid) const;               // 3.6 SEED-KUYRUK: queued STATUS bytes, full
  void seed_refuse(uint64_t sid, uint8_t code, uint32_t xfer, seed::Key key);
  void seed_open(uint64_t now, uint64_t sid, uint32_t room, const seed::SeedOpen& o);
  bool seed_evict(uint32_t keep);
  void seed_drop_upload(uint32_t room, std::optional<uint8_t> code);
  void seed_data(uint64_t now, uint64_t sid, uint32_t room, uint32_t xfer, uint32_t offset, const std::vector<uint8_t>& data);
  void seed_end(uint64_t now, uint64_t sid, uint32_t room, uint32_t xfer, uint32_t size);
  void seed_grant(uint64_t now, uint32_t room, uint8_t spect);
  void seed_new_j(uint64_t now, uint32_t room);
  void seed_round_start(uint64_t now, uint32_t room);
  void seed_miss(uint32_t room, uint8_t spect);
  void seed_joiner_end(uint32_t room, uint8_t spect, seed::JState::K to, uint8_t code, const char* ev);
  bool seed_ready(uint64_t now, uint64_t sid, uint32_t room, seed::Key key);
  std::optional<uint64_t> seed_sid(uint32_t room, uint8_t spect) const;
  void seed_push(uint64_t sid, std::vector<uint8_t> body);
  void seed_event(uint32_t room, uint8_t spect, const char* state);
  void seed_poll(uint64_t now);
  void seed_up_gone(uint64_t now, uint32_t room);   // 3.7 N-CILA (KI-2)
  void seed_pump(uint64_t now, uint64_t sid);
  std::unique_ptr<spect::RelaySpect> spect_;
  // 3.7 P-YEREL-LANSRV (relay_b5.cpp)
  void b5_session_end(uint32_t room_id);
  void b5_room_closing(uint32_t room_id);
  bool b5_capture(uint32_t room_id, uint8_t end);
  // 3.7 Y-NOKTA (relay_b5.rs): the point policy's hooks (seed_end: an R stored, a replay point taken; seed_open / seed_data:
  // the base a replay point must name, the round start that waits for it) and the end of a room's point stream
  void b5_point(uint32_t room, uint32_t ds_epoch, uint32_t n, const std::shared_ptr<const std::vector<uint8_t>>& data);
  bool b5_replay_point(uint32_t room, uint32_t ds_epoch, uint32_t n, const std::shared_ptr<const std::vector<uint8_t>>& data);
  std::optional<std::tuple<uint32_t, uint32_t, std::array<uint8_t, 32>>> b5_point_last(uint32_t room) const;
  std::optional<std::pair<uint32_t, uint32_t>> b5_point_waiting(uint32_t room) const;
  std::optional<uint32_t> b5_points_close(uint32_t room, std::optional<uint32_t> ds_epoch);
  std::function<bool(const rpnt::PointBox&)> b5_point_emit(uint32_t room);
  std::unique_ptr<b5::RelayState> b5_;

  std::map<uint64_t, Session> sessions_;
  std::map<TicketId, TicketEntry> tickets_;
  std::map<uint32_t, Room> rooms_;
  std::map<uint32_t, PartyRoom> party_;
  std::vector<Outgoing> out_;
  std::vector<RelayEvent> events_;
  std::optional<Rng> seeded_;
  RateTable hello_ip_limit_;
  uint32_t next_room_id_ = 1;
  uint64_t last_beacon_push_ = 0, last_stats_push_ = 0;
  std::optional<uint64_t> cur_echo_sent_;
  uint64_t last_now_ = 0;
  // background automatic L (cfg.autol.async_l): the worker, created on the first job
  std::unique_ptr<AutoLWorker> worker_;
  uint64_t last_l_poll_ = 0;
  // R-1d: upper bound of all automatic-L history bytes (adds growth; recounted by hist_may_grow) and when it was last
  // recounted; upper bound of all R-lane bytes (adds what is queued or buffered; recounted by r_held_check at every
  // poll)
  size_t hist_bytes_ub_ = 0;
  std::optional<uint64_t> hist_recount_us_;
  size_t r_held_ub_ = 0;
};

}  // namespace lansrv
