// app20/lansrv/src/relay_spect.h -- 3.5 LANSRV-PAR: the relay's set store and spectator lane, for the RETURNING
// STATION of REJOIN-1 in a LAN room (net/blt2-net/src/relay_spect.rs, spect_wire.rs; docs/v35/REJOIN-1.md,
// REJOIN-LAN.md; frozen protocol docs/v31/SEY_PROTOCOL.md §5). A port decision for decision of the Rust relay's
// spectator core with what a LAN room uses: on a LAN relay the lobby adds only returning stations (RejoinRoom), never a
// plain spectator (ruling 140 item 10), and B5 server replays are dedicated-only (relay_b5.rs), so neither is here.
//
// Switches: RelayConfig::spectate (the store) and RelayConfig::rejoin (returning stations); blt2-lansrv's `--rejoin on`
// sets both, as blt2-server's `--mode lan --rejoin on`. Off = nothing here runs: no ticket exists, every hook returns at
// its first line, RoomDs::spect stays empty and the relay's datagrams, events and counters are those before.
//
// Personal data (§13): the setup block, the MACs, the MB request pieces and SSIDs live only in this RAM store for the
// life of the session; nothing here logs them.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "relay_core.h"
#include "relay_seed.h"   // 3.6 DURUM-LANSRV
#include "splr_enc.h"

namespace lansrv::spect {

// ---- spect_wire.rs constants
constexpr uint16_t HELLO_FLAG_SPECTATOR = 0x0001;
constexpr uint8_t ROLE_SPECTATOR = 2;
constexpr uint32_t SERVER_FLAG_SPECTATE = 0x00000002;
constexpr uint8_t REJECT_FULL = 8;
namespace srt {
constexpr uint8_t SPEC_REQ = 0x0A, SPEC_OPEN = 0x0B, SPEC_SETUP = 0x0C, SPEC_SETS = 0x0D, SPEC_EVENT = 0x0E,
                  SPEC_ASSOC = 0x0F, REJOIN_READY = 0x11, REJOIN_KEYS = 0x68,
                  TAKE_READY = 0x12;   // 3.5 BOT-2 (spect_wire.rs, BOT-1): a newcomer asks for a computer seat (R lane)
}
// 3.5 BOT-2 (spect_wire.rs TAKE_AID, BOT-1): the aid of a newcomer's ticket (add_rejoiner; no seat yet: its TAKE_READY gets one)
constexpr uint8_t TAKE_AID = 0xFE;
constexpr size_t REJOIN_KEYS_MAX = 16;
// 3.7 M-DONUS (RJ-TOUCH; spect_wire.rs REJOIN_TOUCH_TAG): a REJOIN_KEYS record of ds_epoch | this bit is the run's touch
constexpr uint32_t REJOIN_TOUCH_TAG = 0x80000000u;
namespace rejoin_refused {
constexpr uint8_t NOT_STATUE = 1, NO_SESSION = 2, TAKEN = 3, OFF = 4;
constexpr uint8_t NO_SEAT = 5, HOST_GONE = 6;   // 3.5 BOT-2 (BOT-1): no free computer seat; the parent is a host statue
}
constexpr size_t SPECT_PER_ROOM = 8, SPECT_PER_SERVER = 32;
constexpr uint32_t CHUNK_SETS = 600;
constexpr uint16_t BATCH_MS = 100;
constexpr uint64_t BATCH_US = uint64_t(BATCH_MS) * 1000;
constexpr size_t BATCH_SOFT_MAX = 448;
constexpr size_t SETS_HEAD = 24;
constexpr size_t SETS_DATA_MAX = wmnet::MAX_RECORD - 7 - SETS_HEAD;
constexpr size_t SETUP_BYTES = 0x128;
constexpr size_t ASSOC_ENTRY_BYTES = 36;
constexpr size_t ASSOC_TABLE_BYTES = 8 + 8 * ASSOC_ENTRY_BYTES;
constexpr size_t SPECT_INFLIGHT_MAX = size_t(256) << 10;
constexpr size_t SPECT_QUEUE_CAP = size_t(512) << 10;
constexpr uint64_t CATCHUP_BYTES_PER_S = uint64_t(128) << 10;
constexpr uint64_t CATCHUP_BYTES_PER_S_RELAY = uint64_t(1) << 20;
constexpr size_t STORE_ROOM_MAX = size_t(16) << 20;
constexpr size_t STORE_RELAY_MAX = size_t(64) << 20;
namespace req_flags {
constexpr uint8_t FROM_START = 0x01, NEXT_SESSION = 0x02;
}
namespace open_flags {
constexpr uint8_t RESUME = 0x01;
}
namespace sets_flags {
constexpr uint8_t CHUNK_START = 0x01, CHUNK_END = 0x02;
}
namespace ev {
constexpr uint8_t CLOSE = 1, JOIN = 2, LEFT = 3, K1 = 4, HOST_STATUE = 5, PARENT_LOST = 6, ROOM_END = 7, NO_HISTORY = 8,
                  REJOIN_LIVE = 9, REJOIN_REFUSED = 10, NO_AID = 0xFF;
}
namespace table_kind {
constexpr uint8_t LOBBY = 1, MATCH = 2;
}
inline bool host_engine_valid(uint8_t v) { return v <= 2; }

// relay_spect.rs PENDING_MAX, TICKETS_MAX, BSS_KEEP, SETUPS_MAX, ASSOCS_MAX, EVENTS_MAX, ITEM_OVERHEAD, CLOSING_US,
// CATCHUP_BURST_DIV
constexpr size_t PENDING_MAX = 1024, TICKETS_MAX = 1024, BSS_KEEP = 4, SETUPS_MAX = 16, ASSOCS_MAX = 64,
                 EVENTS_MAX = 1024, ITEM_OVERHEAD = 64;
constexpr uint64_t CLOSING_US = 2000000;
constexpr uint64_t CATCHUP_BURST_DIV = 4;

// ---- the lane's records (spect_wire.rs)
struct SpecReq {
  uint8_t flags = 0, codecs = 0;
  uint32_t resume_epoch = 0, resume_n = 0;
};
struct SpecOpen {
  uint32_t ds_epoch = 0, bss_epoch = 0;
  uint8_t port = 0, l = 0;
  uint16_t aid_bitmap = 0, data_len = 0;
  uint8_t ds_flags = 0, host_engine = 0, spec_flags = 0, codec = 0;
  uint32_t first_n = 0, live_n = 0;
};
struct AssocTable {
  uint32_t bss_epoch = 0;
  uint8_t aid_mask = 0, kind = 0;
  std::array<std::pair<std::array<uint8_t, 6>, std::array<uint8_t, 30>>, 8> entries{};
  bool operator==(const AssocTable& o) const {
    return bss_epoch == o.bss_epoch && aid_mask == o.aid_mask && kind == o.kind && entries == o.entries;
  }
};
struct SpecAssoc {
  uint32_t ds_epoch = 0, at_n = 0;
  std::vector<AssocTable> tables;
};
struct SpecEvent {
  uint32_t ds_epoch = 0, n = 0;
  uint8_t kind = 0, aid = 0, reason = 0;
  uint32_t arg = 0;
};
std::vector<uint8_t> open_body(const SpecOpen& x);
std::vector<uint8_t> setup_body(uint32_t ds_epoch, uint32_t at_n, const std::vector<uint8_t>& block);
std::vector<uint8_t> assoc_body(const SpecAssoc& x);
std::vector<uint8_t> sets_body(uint32_t ds_epoch, uint32_t first_n, uint16_t count, uint8_t flags, uint8_t codec,
                               uint64_t t_us, uint32_t live_n, const std::vector<uint8_t>& data);
std::vector<uint8_t> event_body(const SpecEvent& x);

// MP frame helpers (relay_spect.rs subpackets / find_setup_block / find_mb_piece)
std::vector<std::pair<uint8_t, std::pair<const uint8_t*, size_t>>> subpackets(const std::vector<uint8_t>& f);
std::optional<std::vector<uint8_t>> find_setup_block(const std::vector<uint8_t>& f);
std::optional<std::pair<size_t, std::array<uint8_t, 6>>> find_mb_piece(const std::vector<uint8_t>& f);

// relay_spect.rs SpectCounters (observation only; serde names in fields())
struct SpectCounters {
  uint64_t hello_rx = 0, hello_ok = 0, hello_unknown_ticket = 0, hello_flag_mismatch = 0, hello_rate_limited = 0,
           hello_bad_tag = 0, hello_stale = 0, hello_retransmit = 0, hello_no_build = 0, reject_version = 0,
           reject_room_closed = 0, reject_build = 0, reject_full = 0, tickets_added = 0, tickets_refused = 0,
           rx_dgrams = 0, tx_dgrams = 0, tx_bytes = 0, drop_left = 0, drop_timeout = 0, drop_protocol = 0,
           drop_queue_cap = 0, drop_replaced = 0, drop_room_closed = 0, drop_removed = 0, requests = 0,
           opens_sent = 0, resumes = 0, no_history = 0, sets_records = 0, catchup_records = 0, live_records = 0,
           record_bytes = 0, sessions_captured = 0, batches = 0, setups = 0, assocs = 0, events = 0,
           chunks_pruned = 0, pending_lost = 0, path_validated = 0;
  uint64_t rejoin_tickets = 0, rejoin_ready = 0, rejoin_live = 0, rejoin_refused = 0, rejoin_keys_rx = 0,
           rejoin_keys_taken = 0, rejoin_stops = 0;
  // 3.5 BOT-2 (BOT-1, `--takeover on`): newcomers' tickets, TAKE_READYs, seats given / refused, seats named by the parent
  uint64_t take_tickets = 0, take_ready = 0, take_live = 0, take_refused = 0, take_done = 0;
  // 3.7 P-YEREL-LANSRV (relay_b5.rs, `--replays on`): sessions handed to the replay writer, not handed (incomplete: pruned
  // or broken store), dropped (the capture budget was full)
  uint64_t b5_captures = 0, b5_incomplete = 0, b5_dropped = 0;
  std::vector<std::pair<std::string, uint64_t>> fields() const;
};

struct SpectTicket {
  wmnet::Ticket ticket;
  uint32_t room = 0;
  uint8_t spect = 0;
  std::optional<uint64_t> live;
  uint64_t last_hello_ms = 0;
  std::deque<uint64_t> retired;
  std::pair<double, uint64_t> bucket{0.0, 0}, fail_bucket{0.0, 0};
  std::optional<uint8_t> rejoin;   // REJOIN-1: a returning station's ticket for that seat (3.5 BOT-2: TAKE_AID = a newcomer's)
  uint8_t seed = 0;                // 3.6 DURUM-LANSRV: the ticket's seed role (seed::seed_role; NONE unless RelayConfig::seed)
};

struct BssTab {
  std::optional<uint64_t> psid;
  std::array<uint8_t, 6> parent_mac{};
  uint8_t mask = 0;
  std::array<std::array<uint8_t, 6>, 8> macs{};
  std::array<std::array<uint8_t, wmnet::SSID_LEN>, 8> ssid{};
  std::array<std::array<uint8_t, 30>, 8> mb{};
  std::array<uint8_t, 8> mb_pieces{};
  AssocTable table(uint32_t bss, uint8_t kind) const;
};

struct Item {
  enum class K : uint8_t { Batch, Setup, Assoc, Event } k = K::Batch;
  // Batch
  uint32_t first_n = 0;
  uint16_t count = 0;
  uint8_t flags = 0;
  uint64_t t_us = 0;
  std::vector<uint8_t> data;   // Batch data / Setup block
  uint32_t at_n = 0;           // Setup
  SpecAssoc assoc;             // Assoc
  SpecEvent event;             // Event
  size_t bytes() const;
};

struct OpenBatch {
  uint32_t first_n = 0, last_n = 0;
  uint16_t count = 0;
  uint64_t t_us = 0, started_us = 0;
  bool chunk_start = false;
};

struct SessStore {
  uint32_t serial = 0;
  SpecOpen open;
  uint64_t open_us = 0;
  std::optional<uint32_t> newest;
  bool closed = false, broken = false;
  std::deque<Item> items;
  size_t base = 0;
  splr::Splr1 enc;
  std::optional<OpenBatch> batch;
  std::optional<uint32_t> chunk;
  bool fresh_chunk = false;
  std::vector<std::tuple<size_t, uint32_t, std::vector<uint8_t>>> setups;
  std::vector<std::pair<size_t, SpecAssoc>> assocs;
  size_t events = 0, bytes = 0;

  size_t end() const { return base + items.size(); }
  uint32_t live_n() const { return newest.value_or(0); }
  size_t push_item(Item it, SpectCounters& c);
  size_t close_batch(SpectCounters& c);
  size_t add_set(uint32_t n, uint16_t bitmap, const std::vector<uint8_t>& data, uint64_t t, SpectCounters& c);
  size_t prune_front();
  std::optional<size_t> chunk_index(uint32_t c) const;
};

struct SpectRoom {
  std::array<uint8_t, 8> watch8{};
  std::optional<std::array<uint8_t, 8>> sim8;   // 3.7 P-YEREL-LANSRV (REPLAY-SIMID): the parent's sim8 (set_spect_sim)
  uint8_t host_engine = 0;
  std::array<std::optional<std::array<uint8_t, 16>>, 8> slots;
  std::map<uint32_t, BssTab> bss;
  std::optional<std::vector<uint8_t>> pending_setup;
  uint32_t next_serial = 1;
  std::deque<SessStore> sessions;
  std::optional<uint32_t> open;
  size_t bytes = 0;

  const SessStore* store(uint32_t serial) const;
  SessStore* store_mut(uint32_t serial);
  SessStore* open_store_mut();
  std::vector<AssocTable> assoc_tables(uint32_t bss) const;
  BssTab& tab_mut(uint32_t bss, std::optional<uint64_t> psid);
};

struct SState {
  enum class K : uint8_t { Bound, Wait, Stream, Closing } k = K::Bound;
  uint32_t min = 0;                       // Wait
  uint32_t serial = 0;                    // Stream
  size_t next = 0;                        // Stream
  bool live = false;                      // Stream
  uint64_t until = 0;                     // Closing
};

// An uplink record a returning station sends (spect_wire.rs Up)
struct Up {
  enum class K : uint8_t { Req, RejoinReady, RejoinKeys, TakeReady, Seed, Nop, Bye, SackExt, Echo, PathResponse } k = K::Nop;
  std::optional<uint32_t> rseq;
  SpecReq req;
  uint32_t ds_epoch = 0, n = 0;   // RejoinReady (n), RejoinKeys (first_n), TakeReady (n)
  uint8_t com_mask = 0;           // TakeReady (3.5 BOT-2)
  uint8_t free_mask = 0;          // TakeReady (3.5 GEC-1: the empty seats, in the byte reserved before)
  std::vector<uint16_t> keys;     // RejoinKeys
  wmnet::Echo echo;
  std::array<uint8_t, 8> path{};
  seed::SeedRec seed;             // 3.6 DURUM-LANSRV: SPEC_SEED (read only from a session with a seed role)
};
// serde_json of dsseq.rs Rejoin (the relay's REJOIN stop / end of session lines; the keys are not written)
std::string rejoin_json(const Rejoin& r);

// spect_wire.rs parse_uplink: false = anything outside the allowed set, or malformed (the whole datagram)
bool parse_uplink(const uint8_t* payload, size_t n, std::vector<Up>* out);

struct PathSt {
  bool validated = false;
  std::optional<std::array<uint8_t, 8>> challenge;
  uint64_t sent_us = 0;
  uint32_t tries = 0;
  uint64_t bytes_in = 0, bytes_out = 0;
  std::optional<Addr> prev_addr;
};

struct SpectSession {
  uint64_t id = 0;
  Addr addr;
  std::unique_ptr<Link> link;
  PathSt path;
  uint32_t room = 0;
  uint8_t spect = 0;
  std::array<uint8_t, 16> ticket_id{};
  SState state;
  std::deque<std::pair<uint8_t, std::vector<uint8_t>>> backlog;
  size_t backlog_bytes = 0;
  std::map<uint32_t, Up> req_side;
  std::vector<OutItem> items;
  std::pair<double, uint64_t> bucket{0.0, 0};
  std::optional<uint8_t> rejoin;
  std::optional<uint64_t> rejoin_from;
  uint64_t rtt_due = 0;   // 3.6 A-YERINE-GEC (H-120, relay_spect.rs rtt_due): the next SpectRtt of a driving session
};

enum class SDrop : uint8_t { Left, Timeout, Protocol, QueueCap, Replaced, RoomClosed, Removed };

struct RelaySpect {
  std::map<uint64_t, SpectSession> sessions;
  std::map<std::array<uint8_t, 16>, SpectTicket> tickets;
  std::map<uint32_t, SpectRoom> rooms;
  SpectCounters counters;
  std::optional<Rng> rand;
  RateTable hello_ip;
  size_t store_bytes = 0;
  std::pair<double, uint64_t> relay_bucket{0.0, 0};
  size_t room_max = STORE_ROOM_MAX, relay_max = STORE_RELAY_MAX;
  seed::SeedState seed;   // 3.6 DURUM-LANSRV: the round-start state transfer (nothing unless RelayConfig::seed)
  RelaySpect(double hello_burst, double hello_per_s) : hello_ip(256, hello_burst, hello_per_s) {}
  size_t bound_in_room(std::optional<uint32_t> room) const;
};

}  // namespace lansrv::spect
