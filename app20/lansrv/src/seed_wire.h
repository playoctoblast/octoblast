// app20/lansrv/src/seed_wire.h -- 3.6 DURUM-LANSRV (docs/v36/DURUM-LANSRV.md; design docs/v36/E-DURUM-TASARIM.md §6 row 3):
// the byte-for-byte twin of net/blt2-net/src/seed_wire.rs (3.6 DURUM-ROLE, docs/v36/DURUM-ROLE.md §2, §4): SPEC_SEED (0x10),
// the spectator lane's record that carries the round-start state container ("B2DZ" v1, app20/session/durum_box.*) from the
// match parent to the relay and from the relay to a newcomer.
//
// One R-lane record type, five sub-records (the body's first byte), little-endian like every record of the lane:
//
//   sub 1 OPEN   72 bytes  sub u8, box_kind u8 (1 full, 2 delta), point u8 (1 J, 2 R, 3 P), flags u8 = 0, xfer u32, ds_epoch u32,
//                          n u32, size u32, sha256 [32], base_epoch u32, base_n u32, watch8 [8], reserved u32 = 0
//   sub 2 DATA   13..      sub u8, 0 u8, 0 u16, xfer u32, offset u32, data [1..=SEED_DATA_MAX]
//   sub 3 END    16        sub u8, 0 u8, 0 u16, xfer u32, size u32, 0 u32
//   sub 4 STATUS 16        sub u8, code u8, 0 u16, xfer u32, ds_epoch u32, n u32
//   sub 5 READY  16        sub u8, 0 u8, 0 u16, ds_epoch u32, n u32, 0 u32
//
// The decoder is strict (reserved bytes zero, exact lengths) and refuses exactly the BAD lines of the Rust golden vectors
// (net/blt2-net/tests/golden/seed_records.txt; ctest lansrv_seed reads that file). The caps and timers carry the Rust
// constants' names and values; SEED_RELAY_MAX_LAN is this server's own global cap (a device hosts one room, see below).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "wm_net_codec.h"

namespace lansrv::seed {

// the record type (srt::SPEC_SEED_RESERVED before 3.6)
constexpr uint8_t SPEC_SEED = 0x10;

namespace sub {
constexpr uint8_t OPEN = 1, DATA = 2, END = 3, STATUS = 4, READY = 5;
}
namespace box_kind {
constexpr uint8_t FULL = 1, DELTA = 2;
}
namespace point {
constexpr uint8_t J = 1;   // Results entry
constexpr uint8_t R = 2;   // round start
constexpr uint8_t P = 3;   // 3.7 Y-NOKTA (seed_wire.rs G-SUNUCU-NOKTA): a replay point (a round start as a delta against the
                           // previous one; uploader to relay only, and only to a relay that keeps round points)
}
// STATUS codes (seed_wire.rs status)
namespace status {
constexpr uint8_t STORED = 0, TOO_LARGE = 1, BAD_SHA = 2, IDENTITY = 3, NO_SESSION = 4, NO_BASE = 5, FULL = 6, BAD_DATA = 7,
                  TIMEOUT = 8, HEADER = 9, MISSED = 10, HOST_GONE = 11, MATCH_END = 12, REFUSED = 13, GRANTED = 14,
                  FAILED = 15, READY_OK = 16, READY_BAD = 17, MAX = 17;
}
// The seed role of a spectator ticket (RelayCmd::SeedRole.role)
namespace seed_role {
constexpr uint8_t NONE = 0;
constexpr uint8_t HOST = 1;    // the match parent's uploader (lobby SeedHost)
constexpr uint8_t ASKED = 2;   // a newcomer that asked (SpectateRoom take + seed)
constexpr uint8_t OWN = 3;     // a player returning to its own seat (RejoinRoom + seed): granted without a question
// DURUM-YOLLAR (seed_wire.rs WATCH): a spectator that watches from the next round (SpectateRoom "now" + seed), granted without
// a question on a plain ticket. This server has no plain spectators (SPECT_OFF), so its lobby never marks one; the relay
// takes the role as the Rust relay does.
constexpr uint8_t WATCH = 4;
}

// The WELCOME flag of a session whose ticket has a seed role (spect_wire.rs SERVER_FLAG_SEED = SERVER_FLAG_SEED_RESERVED)
constexpr uint32_t SERVER_FLAG_SEED = 0x00000004;

// The core's caps (app20/session/durum_box.h kCapFullBytes / kCapDeltaBytes)
constexpr size_t SEED_FULL_MAX = size_t(4) << 20;
constexpr size_t SEED_DELTA_MAX = size_t(1) << 20;
// The container's fixed header (kFixedHeader): the relay reads it once these bytes arrived
constexpr size_t SEED_BOX_HEAD = 112;
// The container's state SHA-256 and a delta's base state SHA-256 (byte ranges of the fixed header)
constexpr size_t BOX_STATE_SHA = 24, BOX_BASE_SHA = 64, BOX_SHA_LEN = 32;
// DATA head; data per record at most (MAX_RECORD - framing 7 - head 12)
constexpr size_t SEED_DATA_HEAD = 12;
constexpr size_t SEED_DATA_MAX = wmnet::MAX_RECORD - 7 - SEED_DATA_HEAD;
constexpr size_t SEED_OPEN_BYTES = 72;
// Seed memory of one room (stored base + delta + the transfer in flight) and of the relay (every room)
constexpr size_t SEED_ROOM_MAX = size_t(6) << 20;
constexpr size_t SEED_RELAY_MAX = size_t(64) << 20;
// 3.6 DURUM-LANSRV: the global cap of THIS server. lansrv runs inside the host device's app (Switch, Android, PS4, iOS,
// the desktop's LAN child) and hosts that device's one LAN room; the lobby allows more rooms, so the cap holds two rooms'
// stores (the room playing + one more, e.g. a second room on the same host), not the dedicated server's 64 MiB: 12 MiB next
// to the ~19 MB raw state the device's own core already keeps (design §7 R5). A third room's upload evicts the least
// recently used idle store first (the Rust rule), else it is refused FULL and that room goes on without a newcomer.
constexpr size_t SEED_RELAY_MAX_LAN = size_t(2) * SEED_ROOM_MAX;
// An upload with no DATA for this long is dropped (STATUS TIMEOUT)
constexpr uint64_t SEED_UPLOAD_IDLE_US = 10000000;
// Ruling 287 item 4: a newcomer that is not READY within one minute of its J tries the next round
constexpr uint64_t SYNC_CAP_US = 60000000;
// 3.7 N-CILA (seed_wire.rs SEED_UP_GONE_US): a room whose uploader has no live session this long ends the newcomers that still
// wait for a state (HOST_GONE: they play from set 0)
constexpr uint64_t SEED_UP_GONE_US = 15000000;
// The same cap in DataSharing sets (59.8261 sets/s): what a newcomer's ring must hold (job 5: kRingMax)
constexpr uint32_t SYNC_CAP_SETS = 3590;
// Js a newcomer may miss before it gets FAILED
constexpr uint32_t SEED_MISSES_MAX = 3;
// Down-link pacing of the seed records per newcomer (dedicated relay; a LAN relay) and for the relay as a whole
constexpr uint64_t SEED_BYTES_PER_S = uint64_t(192) << 10;
constexpr uint64_t SEED_BYTES_PER_S_LAN = uint64_t(1) << 20;
constexpr uint64_t SEED_BYTES_PER_S_RELAY = uint64_t(2) << 20;
// Seed records enter a session's link only while its unacked R bytes are below this
constexpr size_t SEED_INFLIGHT_MAX = size_t(128) << 10;
// 3.6 SEED-KUYRUK (H-304): the items a session's seed queue may hold (STATUS records waiting for the link's R window,
// containers; a container is one item, its bytes are the room store's). More: the session is dropped (BYE QUEUE_CAP).
constexpr size_t SEED_QUEUE_MAX = 256;

struct SeedOpen {
  uint8_t box_kind = 0, point = 0;
  uint32_t xfer = 0, ds_epoch = 0, n = 0, size = 0;
  std::array<uint8_t, 32> sha256{};
  uint32_t base_epoch = 0, base_n = 0;
  std::array<uint8_t, 8> watch8{};

  size_t cap() const { return box_kind == box_kind::FULL ? SEED_FULL_MAX : SEED_DELTA_MAX; }
  std::pair<uint32_t, uint32_t> key() const { return {ds_epoch, n}; }
  std::pair<uint32_t, uint32_t> base_key() const { return {base_epoch, base_n}; }
  bool operator==(const SeedOpen& o) const {
    return box_kind == o.box_kind && point == o.point && xfer == o.xfer && ds_epoch == o.ds_epoch && n == o.n &&
           size == o.size && sha256 == o.sha256 && base_epoch == o.base_epoch && base_n == o.base_n && watch8 == o.watch8;
  }
};

struct SeedRec {
  uint8_t sub = 0;                      // sub::OPEN .. sub::READY
  SeedOpen open;                        // OPEN
  uint32_t xfer = 0, offset = 0;        // DATA (xfer, offset), END (xfer), STATUS (xfer)
  std::vector<uint8_t> data;            // DATA
  uint32_t size = 0;                    // END
  uint8_t code = 0;                     // STATUS
  uint32_t ds_epoch = 0, n = 0;         // STATUS, READY

  static SeedRec make_open(const SeedOpen& o);
  static SeedRec make_data(uint32_t xfer, uint32_t offset, std::vector<uint8_t> data);
  static SeedRec make_end(uint32_t xfer, uint32_t size);
  static SeedRec make_status(uint8_t code, uint32_t xfer, uint32_t ds_epoch, uint32_t n);
  static SeedRec make_ready(uint32_t ds_epoch, uint32_t n);

  std::vector<uint8_t> encode_body() const;
  // Strict decode of a SPEC_SEED body (seed_wire.rs SeedRec::decode_body); false = refused
  static bool decode_body(const uint8_t* body, size_t n, SeedRec* out);
  // an uplink record of the match parent's uploader (OPEN, DATA, END) / of a newcomer (READY)
  bool from_uploader() const { return sub == sub::OPEN || sub == sub::DATA || sub == sub::END; }
  bool from_newcomer() const { return sub == sub::READY; }
  bool operator==(const SeedRec& o) const;
};

// What the relay reads in a container's fixed header (B2DZ v1, durum_box.h; offsets as tools/durum/b2dz.py)
struct BoxHead {
  uint16_t version = 0;
  uint8_t kind = 0, point = 0;
  uint32_t epoch = 0, n = 0, base_epoch = 0, base_n = 0, total = 0;
  uint8_t ls = 0, lc = 0, lg = 0;   // the identity strings' lengths (static id, room class, game SHA-1 hex)
};

// The container's fixed header, if `b` holds at least SEED_BOX_HEAD bytes of a B2DZ v1 container
std::optional<BoxHead> box_head(const std::vector<uint8_t>& b);
// The game SHA-1 (hex, 40) the container names, once its identity strings arrived (not UTF-8 = nullopt)
std::optional<std::string> box_game_sha1(const std::vector<uint8_t>& b, const BoxHead& h);
// The checks of a container's header against its OPEN: nullopt = good, else the STATUS code (HEADER). A replay point (OPEN point
// P) is a round-start container (header point R).
std::optional<uint8_t> box_check(const BoxHead& h, const SeedOpen& o);

std::string hex(const uint8_t* b, size_t n);

}  // namespace lansrv::seed
