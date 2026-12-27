// app20/lansrv/src/relay_seed.h -- 3.6 DURUM-LANSRV (docs/v36/DURUM-LANSRV.md): the relay's state of the round-start state
// transfer, the twin of net/blt2-net/src/relay_seed.rs (3.6 DURUM-ROLE, docs/v36/DURUM-ROLE.md §2-§4). The functions are
// Relay members in relay_seed.cpp; the hooks in relay_spect.cpp are one line each, at the places relay_spect.rs has them.
//
// - Roles (the lobby's seed_role, kept with the spectator ticket): the match parent's uploader (SeedHost), a newcomer that
//   asked (SpectateRoom take + seed; it waits for the host's answer, seed_answer) and a player returning to its own seat
//   (RejoinRoom + seed; never asked, ruling 287 item 2). A session whose ticket has a role gets WELCOME SERVER_FLAG_SEED;
//   nobody else ever sees SPEC_SEED.
// - The store (per relay room): the newest base (the full container of the newest round start, R) and the newest J delta
//   against it. OPEN's size against the cap of its kind, the room's and the relay's seed memory before a byte is buffered;
//   the container's own header and game SHA-1 as soon as they arrived; its SHA-256 at END. A refusal is a STATUS to the
//   uploader: the room goes on.
// - A newcomer: granted it gets the base at once (prefetch) and, at its J, the J delta; READY with the key it loaded. Not
//   READY within SYNC_CAP_US of its J, or a round start first: MISSED, it tries the next J (SEED_MISSES_MAX times).
// - Ends: match end, host gone (host statue, parent lost), room close: every transfer and wait of the room ends with a
//   STATUS, the store goes. A newcomer that leaves (its ticket removed) is forgotten.
//
// - 3.7 Y-NOKTA (relay_seed.rs G-SUNUCU-NOKTA, 3.7 R-TEKRAR): the replay point (OPEN point P), the uploader's round start as a
//   delta against the previous round start, sent only when its lobby answer said `points` (`--replays on --replay-points on`).
//   Its base must be the newest point of the room's recording stream (relay_b5.cpp) and its key the round start that waits for
//   it; it is checked like any upload, handed to that stream at END and never stored here nor sent to anybody (STATUS STORED,
//   or NO_BASE when the stream took no point for its base).
//
// With RelayConfig::seed off no role is ever set: nothing here runs and SPEC_SEED stays the protocol error it was.
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "seed_wire.h"

namespace lansrv::seed {

using Key = std::pair<uint32_t, uint32_t>;

// relay_seed.rs SeedCounters (tests, the report)
struct SeedCounters {
  uint64_t opens = 0, stored_r = 0, stored_j = 0;
  uint64_t stored_p = 0;   // 3.7 Y-NOKTA (G-SUNUCU-NOKTA): replay points the recording's point stream took
  std::map<uint8_t, uint64_t> refused;
  uint64_t bytes_in = 0, bytes_out = 0, records_out = 0, granted = 0, answered_no = 0, ready = 0, done = 0, missed = 0,
           failed = 0, cancelled = 0, evicted = 0;
  // serde names (the transcripts' KD line); refused as refused.<code>
  std::vector<std::pair<std::string, uint64_t>> fields() const {
    std::vector<std::pair<std::string, uint64_t>> v = {
        {"opens", opens},       {"stored_r", stored_r},     {"stored_j", stored_j}, {"stored_p", stored_p}, {"bytes_in", bytes_in},
        {"bytes_out", bytes_out}, {"records_out", records_out}, {"granted", granted}, {"answered_no", answered_no},
        {"ready", ready},       {"done", done},             {"missed", missed},     {"failed", failed},
        {"cancelled", cancelled}, {"evicted", evicted}};
    for (const auto& [c, n] : refused) v.emplace_back("refused." + std::to_string(unsigned(c)), n);
    return v;
  }
};

struct Stored {
  SeedOpen open;
  std::shared_ptr<const std::vector<uint8_t>> data;
};

struct Upload {
  uint64_t sid = 0;
  SeedOpen open;
  std::vector<uint8_t> buf;
  uint64_t last_us = 0;
  bool head_ok = false, game_ok = false;
};

struct JState {
  enum class K : uint8_t { Asked, Waiting, Target, Ready, Done, Refused, Failed, Cancelled } k = K::Asked;
  Key key{0, 0};      // Target, Ready
  bool sent = false;  // Target
  bool operator==(const JState& o) const {
    if (k != o.k) return false;
    if (k == K::Target) return key == o.key && sent == o.sent;
    if (k == K::Ready) return key == o.key;
    return true;
  }
};

struct Joiner {
  JState st;
  uint32_t misses = 0;
  uint64_t deadline = 0;
  // what its current session holds or has queued (reset with every new session)
  std::optional<Key> sent_base, sent_delta;
  // 3.6 SEED-KUYRUK (H-304): a READY_BAD was sent since its state last moved to Waiting / Target (or since its session
  // began); another stray READY before that is a protocol error
  bool bad_ready = false;
  // 3.7 N-HOSTDONUS: the STATUS its transfer ended with (0 = it runs); a session that binds later hears it again
  uint8_t end = 0;
};

struct SeedRoom {
  std::optional<uint8_t> uploader;
  std::optional<Upload> upload;
  std::optional<Stored> base, delta;
  uint64_t j_at = 0;    // when the newest J was stored
  size_t bytes = 0;     // bytes held: stored + the upload's reservation
  std::map<uint8_t, Joiner> joiners;
  uint64_t last_use = 0;
  std::optional<uint64_t> up_gone_at;   // 3.7 N-CILA (KI-2): since when no uploader session is live (none = one is)
  size_t stored_bytes() const {
    return (base ? base->data->size() : 0) + (delta ? delta->data->size() : 0);
  }
};

// One queued item of a session
struct Out {
  bool is_box = false;
  std::vector<uint8_t> rec;   // an encoded record body (STATUS)
  // a container: OPEN, DATA from `off`, END
  SeedOpen open;
  std::shared_ptr<const std::vector<uint8_t>> data;
  size_t off = 0;
  bool opened = false, base = false;
};

struct SeedSess {
  uint32_t room = 0;
  uint8_t spect = 0, role = 0;
  std::deque<Out> q;
  std::pair<double, uint64_t> bucket{0.0, 0};
  uint32_t xfer = 0;
  bool over = false;   // 3.6 SEED-KUYRUK (H-304): a record found the queue full (SEED_QUEUE_MAX); BYE QUEUE_CAP at its next flush
};

// The relay's seed state (RelaySpect::seed)
struct SeedState {
  std::map<uint32_t, SeedRoom> rooms;
  std::map<uint64_t, SeedSess> sess;
  size_t bytes = 0;
  std::pair<double, uint64_t> bucket{0.0, 0};
  SeedCounters counters;
  // tests: smaller memory caps (0 = the constants; the relay's own default is relay_default)
  size_t room_max_set = 0, relay_max_set = 0;
  size_t relay_default = SEED_RELAY_MAX_LAN;
  size_t room_max() const { return room_max_set == 0 ? SEED_ROOM_MAX : room_max_set; }
  size_t relay_max() const { return relay_max_set == 0 ? relay_default : relay_max_set; }
};

}  // namespace lansrv::seed
