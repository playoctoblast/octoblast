// app20/session/spect_link.h -- [SEY-8] the spectator's link to the relay (docs/v35/SEY-8.md; protocol: the frozen
// docs/v31/SEY_PROTOCOL.md §5 on w9/sey4, the relay side is net/blt2-net/src/relay_spect.rs, the reference client
// net/blt2-net/src/spect_client.rs). Session-internal; the app reaches it only through session_api.h
// (spectator_link_start, SpectatorLink, SessionConfig::spectator).
//
// One B2W/2 session with the SPECTATOR flag: HELLO (ticket keys, watch8, ROM SHA-1), WELCOME role 2, one SPEC_REQ, then
// the relay's R records in order: SPEC_OPEN, SPEC_ASSOC, SPEC_SETS (SPLR v1, app20/spect/splr.h), SPEC_SETUP, SPEC_EVENT.
// The datagram layer, the tags, the replay window and the R lane's reorder and acks are the members' own (wp2/net_src
// wm_net_link, used unchanged); the spectator's record types are parsed here (the frozen codec refuses them). A network
// thread owns the socket; the emulation thread reads the received sessions through the mutex-guarded accessors below.
// Nothing here is written to disk: the setup block (friend tokens) and the association tables (MACs, names, colours) live
// in RAM only, for the life of the link (ruling 140 item 1, SEY_PROTOCOL §13).
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>

#include "session/session_api.h"

namespace blt2::session::spect {

// ---- the lane's records (SEY_PROTOCOL §5.3; byte layouts as spect_wire.rs) ----
struct Open {
  uint32_t ds_epoch = 0, bss_epoch = 0;
  uint8_t port = 0, l = 0;
  uint16_t aid_bitmap = 0, data_len = 0;
  uint8_t ds_flags = 0, host_engine = 0, spec_flags = 0, codec = 0;
  uint32_t first_n = 0, live_n = 0;
};
struct AssocTable {
  uint32_t bss_epoch = 0;
  uint8_t aid_mask = 0, kind = 0;   // kind 1 LOBBY, 2 MATCH
  std::array<std::array<uint8_t, 6>, 8> mac{};
  std::array<std::array<uint8_t, 30>, 8> info{};
};
struct Event {
  uint32_t ds_epoch = 0, n = 0;
  uint8_t kind = 0, aid = 0xFF, reason = 0;
  uint32_t arg = 0;
};
namespace ev {
constexpr uint8_t CLOSE = 1, JOIN = 2, LEFT = 3, K1 = 4, HOST_STATUE = 5, PARENT_LOST = 6, ROOM_END = 7, NO_HISTORY = 8;
// [REJOIN-1] to a returning station only: its seat takes its keys from set n (REJOIN_LIVE), or its REJOIN_READY was refused
constexpr uint8_t REJOIN_LIVE = 9, REJOIN_REFUSED = 10;
}
// [REJOIN-1] the returning station's uplink records (net/blt2-net/src/spect_wire.rs): REJOIN_READY (R lane), REJOIN_KEYS
// (U lane, at most kRejoinKeysMax sets per record)
constexpr uint8_t kRejoinReady = 0x11, kRejoinKeys = 0x68;
// [BOT-1] a newcomer for a computer player's seat (docs/v35/BOT-1.md): TAKE_READY (R lane) `ds_epoch u32 | n u32 |
// com_mask u8 | free_mask u8 | 0 u16`; the answer is REJOIN_LIVE (the seat) or REJOIN_REFUSED (5 no free seat, 6 host gone).
// [GEC-1] free_mask = the EMPTY seats (0 = BOT-1's record byte for byte); the relay gives an empty seat first.
constexpr uint8_t kTakeReady = 0x12;
std::vector<uint8_t> take_ready_body(uint32_t ds_epoch, uint32_t n, uint8_t com_mask, uint8_t free_mask = 0);
constexpr size_t kRejoinKeysMax = 16;
// [3.7 M-DONUS RJ-TOUCH] a REJOIN_KEYS record whose ds_epoch carries this bit is the returning station's DS touch for the same run of
// sets (the room's ds_epoch | kRejoinTouchTag; ds_epoch is a small counter that never reaches bit 31): one u16 per set, x | y << 8 (the
// DS bottom screen, x < 256, y < 192), kRejoinTouchNone = not touching. A 3.6 relay (Rust or C++ lansrv) ignores a REJOIN_KEYS record
// of another ds_epoch without a word (relay_spect.rs spect_rejoin_keys), so it is sent to every relay: a 3.7 relay puts the point into
// the seat's record (dsseq.rs party_record_touch), a 3.6 one builds the seat's records as before (keys only, no touch)
constexpr uint32_t kRejoinTouchTag = 0x80000000u;
constexpr uint16_t kRejoinTouchNone = 0xFFFF;
std::vector<uint8_t> rejoin_ready_body(uint32_t ds_epoch, uint32_t n);
std::vector<uint8_t> rejoin_keys_body(uint32_t ds_epoch, uint32_t first_n, const std::vector<uint16_t>& keys);
namespace host_engine {
constexpr uint8_t JIT_A64 = 0, INTERP = 1, JIT_X64 = 2;
}

// Pure decoders (tests: app20/tests/app_tests/test_sey8_spect.cpp). False = malformed (the relay never sends it: the
// link then ends with BYE PROTOCOL).
bool decode_open(const uint8_t* b, size_t n, Open* o);
bool decode_assoc(const uint8_t* b, size_t n, uint32_t* ds_epoch, uint32_t* at_n, std::vector<AssocTable>* tabs);
bool decode_setup(const uint8_t* b, size_t n, uint32_t* ds_epoch, uint32_t* at_n, std::vector<uint8_t>* block);
struct SetsHead {
  uint32_t ds_epoch = 0, first_n = 0, live_n = 0;
  uint16_t count = 0;
  uint8_t flags = 0, codec = 0;
  uint64_t t_us = 0;
  const uint8_t* data = nullptr;
  size_t data_len = 0;
};
bool decode_sets(const uint8_t* b, size_t n, SetsHead* s);
bool decode_event(const uint8_t* b, size_t n, Event* e);
// the 64-hex watch identity -> watch8 bytes; false when it is not 64 lower-case hex digits
bool watch8_of(const std::string& watch, std::array<uint8_t, 8>* out);
// SPEC_REQ body (12 bytes) and the spectator HELLO payload (220 bytes after the header, before the tag)
std::vector<uint8_t> spec_req_body(uint8_t flags, uint32_t resume_epoch, uint32_t resume_n);
std::vector<uint8_t> hello_payload(const std::array<uint8_t, 16>& ticket_id, const std::array<uint8_t, 8>& watch8,
                                   const std::array<uint8_t, 20>& rom_sha1, uint64_t client_time_ms);
// the whole HELLO datagram: the header's 36 bytes, the payload sealed with k_c2s (SEC-3, B2W/3: its first 20 bytes stay
// clear), the 16-byte tag; `key` is a wmnet::LaneKey (opaque here so this header stays free of the frozen codec's)
std::vector<uint8_t> hello_datagram(const uint8_t header36[36], const std::vector<uint8_t>& payload, const void* mac_key);

// ---- [3.6 DURUM-UYGULAMA] SPEC_SEED (0x10): the round-start state transfer's record (net/blt2-net/src/seed_wire.rs,
// docs/v36/DURUM-ROLE.md §3; golden vectors net/blt2-net/tests/golden/seed_records.txt). Only a seed session
// (SpectatorConfig::seed) whose WELCOME carried SERVER_FLAG_SEED sends or takes one; a plain spectator refuses it as before.
constexpr uint8_t kSpecSeed = 0x10;
constexpr uint32_t kServerFlagSeed = 0x00000004;
namespace seed {
constexpr uint8_t OPEN = 1, DATA = 2, END = 3, STATUS = 4, READY = 5;
constexpr uint8_t FULL = 1, DELTA = 2;   // box_kind
constexpr uint8_t PT_J = 1, PT_R = 2;    // point
constexpr uint8_t PT_P = 3;              // [G-SUNUCU-NOKTA] the host's replay point (uploader to relay only; always a delta)
constexpr size_t kOpenBytes = 72, kDataHead = 12, kDataMax = 1056, kBoxHead = 112;
constexpr uint32_t kFullMax = 4u << 20, kDeltaMax = 1u << 20;
namespace st {   // STATUS codes
constexpr uint8_t STORED = 0, TOO_LARGE = 1, BAD_SHA = 2, IDENTITY = 3, NO_SESSION = 4, NO_BASE = 5, FULL = 6, BAD_DATA = 7,
                  TIMEOUT = 8, HEADER = 9, MISSED = 10, HOST_GONE = 11, MATCH_END = 12, REFUSED = 13, GRANTED = 14,
                  FAILED = 15, READY_OK = 16, READY_BAD = 17, MAX = 17;
}
}  // namespace seed
struct SeedRec {
  uint8_t sub = 0;
  uint8_t box_kind = 0, point = 0;   // OPEN
  uint8_t code = 0;                  // STATUS
  uint32_t xfer = 0, ds_epoch = 0, n = 0, size = 0, offset = 0, base_epoch = 0, base_n = 0;
  std::array<uint8_t, 32> sha256{};
  std::array<uint8_t, 8> watch8{};
  std::vector<uint8_t> data;         // DATA
};
// The body (after the record's 7-byte framing); strict decode as seed_wire.rs decode_body (reserved bytes zero, exact
// lengths, R only full, a full container names no base, size >= the container head, DATA 1..=kDataMax bytes).
std::vector<uint8_t> encode_seed(const SeedRec& r);
bool decode_seed(const uint8_t* b, size_t n, SeedRec* r);
// What a seed session received: a whole container (OPEN .. END: `ok` = END's size = the bytes = OPEN's size; the agent
// checks the sha256) or a STATUS.
struct SeedIn {
  bool box = false;
  SeedRec open;                      // box: its OPEN; else the STATUS
  std::vector<uint8_t> bytes;
  bool ok = false;
};

// ---- one DataSharing session as this spectator received it ----
struct Watched {
  Open open;
  std::vector<AssocTable> tables;     // the newest SPEC_ASSOC: [0] MATCH, [1] LOBBY when known
  bool have_assoc = false;
  std::vector<std::vector<uint8_t>> setups;   // every SPEC_SETUP block, in order (normally one)
  std::deque<ReplaySet> sets;         // decoded, not handed out yet, consecutive from next_out
  uint32_t next_out = 0;              // the next set n to hand out
  uint32_t next_in = 0;               // the next set n expected from the relay
  std::deque<Event> events;           // not taken yet
  uint32_t host_statue_n = UINT32_MAX;   // [3.7 N-CILA] HOST_STATUE received (taken or not): its set
  bool closed = false;                // CLOSE received
  uint32_t final_n = 0;
  uint64_t t_us_last = 0;             // t_us of the newest SPEC_SETS
  uint32_t live_n = 0;
};

class Link final : public SpectatorLink {
 public:
  explicit Link(const SpectatorConfig& c);
  ~Link() override;
  bool start(std::string* err);
  // [B5-2] true when this link plays a stored replay file (SpectatorConfig::file_path): no catch-up, no live edge
  bool file_mode() const { return file_; }
  const SpectatorConfig& config() const { return cfg_; }   // [G-SUNUCU-NOKTA] the point a stored replay starts at
  SpectatorStatus status() const override;
  void stop() override;
  // [B5-FMT2] a stored file's player controls and progress (under mu_), its format (1 B5-1, 2 B5-FMT2; 0 = live)
  void set_replay_controls(const ReplayControls& c) override;
  ReplayControls replay_controls() const override;
  void report_replay(const ReplayProgress& p) override;
  ReplayProgress replay_progress() const override;
  int file_format() const override { return file_format_; }

  // ---- the emulation thread (the rebuild) ----
  // the oldest session that is not finished: its SPEC_OPEN, tables and first setup (false = not all received yet)
  bool current(Open* o, std::vector<AssocTable>* tabs, std::vector<uint8_t>* setup) const;
  // the next set of the current session (false = not yet, or the session has no more)
  bool next_set(ReplaySet* s);
  // the current session's events up to and including set n (moved out)
  std::vector<Event> take_events(uint32_t up_to_n);
  bool current_closed(uint32_t* final_n) const;   // CLOSE received and every set handed out
  bool closed_received(uint32_t* final_n) const;  // CLOSE received (sets may be left)
  uint64_t buffered() const;                       // decoded sets of the current session not handed out
  uint32_t current_epoch() const;
  uint32_t live_n() const;
  uint32_t host_statue_n() const;                  // [3.7 N-CILA] the current session's HOST_STATUE set, known on receipt (none: max)
  bool newer_session() const;                      // a later session's SPEC_OPEN arrived
  void finish_current();                           // the rebuild of the current session is over: drop it
  void request_next_session();                     // SPEC_REQ NEXT_SESSION (stop streaming the current one)
  bool failed(std::string* why) const;
  bool room_end() const;
  // [REJOIN-1] a returning station: REJOIN_READY (once; asks for its seat from set n of session ds_epoch) and its keys
  // for a run of consecutive sets (REJOIN_KEYS, sent with the next datagram; the newest runs only)
  void rejoin_ready(uint32_t ds_epoch, uint32_t n);
  // [BOT-1] a newcomer: TAKE_READY (once; asks for the lowest free computer seat of com_mask from set n)
  void take_ready(uint32_t ds_epoch, uint32_t n, uint8_t com_mask, uint8_t free_mask = 0);   // [GEC-1] free_mask
  void rejoin_keys(uint32_t ds_epoch, uint32_t first_n, const std::vector<uint16_t>& keys);

  // ---- [3.6 DURUM-UYGULAMA] a seed session (SpectatorConfig::seed != 0; any thread) ----
  bool seed_welcomed() const { return seed_welcomed_.load(); }   // WELCOME carried SERVER_FLAG_SEED
  void seed_send(const std::vector<SeedRec>& recs);               // queued in order on our R lane (a window of kSeedWindow)
  size_t seed_out_pending() const;                                // queued or not yet acked by the relay
  void seed_drop_out();                                           // forget what is queued and not framed yet
  bool seed_take(SeedIn* out);                                    // the oldest received container / STATUS
  uint64_t seed_rebinds() const;                                  // binds after the first (records in flight were lost)
  void seed_rx_progress(uint64_t* done, uint64_t* total) const;   // the container being received: bytes in / OPEN.size
  // SPEC_REQ FROM_START with this resume key (a newcomer: the set stream from its J on)
  void request_from(uint32_t ds_epoch, uint32_t n);
  static constexpr size_t kSeedWindow = 96;      // seed records unacked at most (about 100 KB; the relay reorders 512)
  static constexpr size_t kSeedInMax = 24;       // received entries kept for the agent (older containers dropped first)

 private:
  void on_seed_locked(SeedRec&& r);   // [3.6 DURUM-UYGULAMA] under mu_
  void run();
  bool start_file(std::string* err);   // [B5-2]
  void run_file();                     // [B5-2]
  void on_datagram(uint64_t now, uint8_t* d, size_t n);   // SEC-3: opened in place
  void on_record(uint8_t t, const uint8_t* body, size_t len);
  void fail(const std::string& why);
  void fail_locked(const std::string& why);
  Watched* cur_locked();
  Watched* by_epoch_locked(uint32_t e);

  SpectatorConfig cfg_;
  struct Impl;
  std::unique_ptr<Impl> im_;
  std::thread th_;
  std::atomic<bool> stop_{false};
  mutable std::mutex mu_;
  std::deque<Watched> sessions_;
  std::vector<uint32_t> done_;   // sessions whose rebuild is over: their late records are dropped
  SpectatorStatus st_;
  std::string fail_;
  bool room_end_ = false;
  bool file_ = false;                                    // [B5-2] a stored replay file is the source
  std::vector<std::pair<uint8_t, std::vector<uint8_t>>> frecs_;   // [B5-2] the file's records, in order
  bool file_open_ended_ = false;                         // [B5-2] the file has no CLOSE: ROOM_END after the last record
  int file_format_ = 0;                                  // [B5-FMT2] 1 = BLT2SRP1, 2 = BLT2SRP2 (0: a live link)
  ReplayControls rctl_;                                  // [B5-FMT2] under mu_
  ReplayProgress rprog_;                                 // [B5-FMT2] under mu_
  uint32_t pending_req_flags_ = 0;   // a SPEC_REQ to send (0 = none)
  std::vector<std::vector<uint8_t>> take_ready_out_;     // [BOT-1] TAKE_READY bodies (under mu_)
  std::vector<std::vector<uint8_t>> rejoin_ready_out_;   // [REJOIN-1] REJOIN_READY bodies to frame on the R lane (under mu_)
  std::vector<std::vector<uint8_t>> rejoin_keys_out_;    // [REJOIN-1] REJOIN_KEYS bodies to send (under mu_)
  // [3.6 DURUM-UYGULAMA] the seed session (under mu_ unless atomic)
  std::atomic<bool> seed_welcomed_{false};
  std::deque<std::vector<uint8_t>> seed_out_;            // SPEC_SEED bodies not framed yet
  size_t seed_inflight_ = 0;                             // framed, not acked
  std::deque<SeedIn> seed_in_;
  bool seed_asm_on_ = false;                             // a container being received
  SeedRec seed_asm_open_;
  std::vector<uint8_t> seed_asm_;
  uint64_t seed_rebinds_ = 0;
  bool seed_req_sent_ = false;
  uint32_t seed_req_e_ = 0, seed_req_n_ = 0;
};

}  // namespace blt2::session::spect
