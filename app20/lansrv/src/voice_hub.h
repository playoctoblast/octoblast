// app20/lansrv/src/voice_hub.h -- the voice hub of the in-process LAN server: sans-IO port of the Rust relay's voice
// forwarding (net/blt2-net/src/voice/hub.rs, V3-VOICE; ruling 71: Switch-hosted LAN rooms carry voice like a
// desktop's; docs/V3_LANSRV.md §17).
//
// Drive it with on_datagram() for every B2V/1 datagram the IO shell handed over, on_cmd() for the lobby's room
// directory, poll() for timeouts; send what take_out() returns. The IO shell is voice_shell.h (its own low-priority
// thread behind a bounded queue, so nothing here can delay the relay or the lobby).
//
// What it does with a frame (decision for decision as hub.rs): authenticate (per-session keys from the member's
// lobby token), check the member's caps (datagrams and bytes per second), the room's speaker cap (at most
// max_speakers members heard at once) and the room's and server's egress caps, then forward one copy to each other
// member with a live voice session, sealed with that member's key. Nothing is kept after the forward: no mixing, no
// recording, no buffer of past frames.
//
// Untrusted input (plan review R4): every datagram is parsed with explicit length checks before any field is read
// (parse_header: 24..640 bytes; the bodies: exact lengths, room_id 1..32 printable ASCII, slot <= 7, opus_len <= 400
// and consuming the body exactly). Unauthenticated datagrams are dropped silently and cost O(log n): an unknown
// session id or room/slot is one map lookup; HELLO key derivations are rate-limited per source IP (fixed table)
// before the tag is checked. Sessions exist only after an authenticated HELLO (at most cfg.max_sessions); rooms only
// from the lobby's directory. ctest lansrv_voice_fuzz and the libFuzzer target lansrv_voice_fuzzer drive this file.
//
// Drift contract: vectors/voice_*.txt are transcripts of the Rust VoiceHub (public API, app20/lansrv/vectors/gen
// voice_vec.rs): every datagram and directory command in, every datagram out (full bytes, in order), the counters
// after every operation; ctest lansrv_voice replays them byte for byte.
//
// Deviations from hub.rs (docs/V3_LANSRV.md §17.5): IPv4 only (D6; Rust keys an IPv6 source by its /64); the HELLO
// table's slot hash is lansrv's RateTable (D7), with a fixed key for the transcripts; sessions and rooms live in
// ordered maps (D18; only poll() iterates them, and it sends nothing).
//
// Single-threaded: owned by the voice thread (voice_shell.cpp) or a test.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "lan_limits.h"
#include "voice_talkers.h"   // [3.6 H-095] kDefaultVoiceTalkers
#include "voice/wire.h"

namespace lansrv {

// hub.rs HubConfig, defaults and meaning unchanged. RR-4: every cap is a field, so the in-process server of a
// hosting Switch (commit 7) can shrink them; VoiceShellConfig::switch_host() is the proposal (voice_shell.h).
// [3.6 H-095] this struct keeps hub.rs HubConfig::default()'s LOW-LEVEL values (4 talkers: the drift vectors' cfg lines name them);
// a server's default is kDefaultVoiceTalkers (7), set by main_lansrv.cpp / inproc.cpp / VoiceShellConfig::switch_host.
struct HubConfig {
  uint32_t member_kbps = 64;       // per member: sustained datagram bytes per second, as kbit/s
  double member_pps = 60.0;        // per member: datagrams per second (a 20 ms frame stream is 50)
  uint8_t max_speakers = 4;        // members of one room heard at the same time
  uint32_t room_kbps = 2048;       // per room: forwarded bytes per second, as kbit/s
  uint32_t global_kbps = 32 * 1024;  // whole server: forwarded bytes per second, as kbit/s
  size_t max_sessions = 1024;
  uint64_t session_timeout_us = 15000000;  // a session silent this long is dropped (clients ping every 2 s)
  uint64_t speaker_hold_us = 400000;       // a member counts as talking this long after its last audio frame
  double hello_burst = 20.0;               // HELLO key derivations per source (burst, refill per second), before
  double hello_per_s = 10.0;               // the tag is checked; blt2-lansrv sets them from --hello-burst/--hello-rate
  uint64_t hello_future_ms = 0;            // SEC1-12 / SEC5-REV-1 (hub.rs): a HELLO this far ahead of the clock is refused; 0 = off (LAN)
};

// v3.1 VOICE8 (hub.rs room_kbps_for_speakers): the room egress cap that goes with a talker cap when no
// --voice-room-kbps is given: 512 kbit/s per talker, never below the 2048 default (1..4 talkers keep it). 7 talkers x 7
// listeners at Opus 24 kbps forward ~1.9 Mbit/s, so the 4-talker cap would cut them at the first louder spurt.
uint32_t room_kbps_for_speakers(uint8_t speakers);

// From the lobby (lobby.cpp voice_sync, as lobby.rs): the full list of a room's seated real players and their lobby
// tokens, or the room is gone.
struct VoiceCmd {
  enum class Kind : uint8_t { Room, CloseRoom };
  Kind kind = Kind::Room;
  std::string room_id;
  std::vector<std::pair<uint8_t, std::string>> members;  // Room: (slot, token)
  static VoiceCmd room(std::string id, std::vector<std::pair<uint8_t, std::string>> m) {
    VoiceCmd c;
    c.kind = Kind::Room;
    c.room_id = std::move(id);
    c.members = std::move(m);
    return c;
  }
  static VoiceCmd close(std::string id) {
    VoiceCmd c;
    c.kind = Kind::CloseRoom;
    c.room_id = std::move(id);
    return c;
  }
};

// hub.rs VoiceCounters (serde names and order via fields()).
struct VoiceCounters {
  uint64_t rx_dgrams = 0, rx_bytes = 0, tx_dgrams = 0, tx_bytes = 0, frames_in = 0, frames_fwd = 0;
  uint64_t drop_bad = 0, drop_unknown = 0, drop_bad_tag = 0, drop_replayed = 0, drop_hello_rate = 0;
  uint64_t drop_path = 0;  // SEC1-14 (hub.rs): a move to another IP refused / audio held back on an unvalidated path
  uint64_t drop_member_cap = 0, drop_speaker_cap = 0, drop_room_cap = 0, drop_global_cap = 0, drop_queue_full = 0;
  uint64_t sessions_created = 0, sessions_replaced = 0, sessions_timed_out = 0, sessions_removed = 0, rejects = 0;
  std::vector<std::pair<const char*, uint64_t>> fields() const;
};

// hub.rs VoiceSnapshot (+ the IO shell's own counters, absent from the Rust shape while 0).
struct VoiceSnapshot {
  VoiceCounters counters;
  size_t sessions = 0, rooms = 0;
  uint64_t proc_ns_total = 0, proc_dgrams = 0;
  uint64_t drop_send_budget = 0, send_errors = 0;  // voice_shell.h: the sendto budget (R5), failed sends
  std::string json() const;                        // blt2-server --voice-stats-json shape
};

struct VoiceOut {
  Ip4 ip = 0;
  uint16_t port = 0;
  std::vector<uint8_t> bytes;
};

// The B2V/1 bodies the hub decodes that the client-side wire (app20/voice/wire.h, reused read-only) does not:
// HELLO and PING (mod.rs Hello::decode, decode_ping). Canonical: exact lengths, reserved bytes zero.
struct HelloBody {
  std::string room_id;
  uint8_t slot = 0;
  uint64_t client_time_ms = 0;
  uint16_t proto = 0;
};
std::optional<HelloBody> decode_hello(const uint8_t* b, size_t n);
std::optional<std::pair<uint32_t, bool>> decode_ping(const uint8_t* b, size_t n);  // (nonce, talking)

constexpr size_t VOICE_HELLO_RATE_SLOTS = 4096;  // hub.rs HELLO_RATE_SLOTS: memory does not grow with the sources

class VoiceHub {
 public:
  explicit VoiceHub(HubConfig cfg);
  // Tests and transcripts: a fixed slot-hash key for the HELLO table (D7), so which slot a source lands in is fixed.
  VoiceHub(HubConfig cfg, uint64_t hello_table_key);

  void on_cmd(uint64_t now, const VoiceCmd& cmd);
  void on_datagram(uint64_t now, Ip4 ip, uint16_t port, const uint8_t* d, size_t n);
  void poll(uint64_t now);
  std::vector<VoiceOut> take_out();
  bool has_out() const { return !out_.empty(); }

  size_t session_count() const { return sessions_.size(); }
  size_t room_count() const { return rooms_.size(); }
  VoiceSnapshot snapshot() const;
  const HubConfig& config() const { return cfg_; }

  VoiceCounters counters;

 private:
  using Bucket = std::pair<double, uint64_t>;  // (tokens, last_us); last_us == 0: starts full
  struct Session {
    std::string room_id;
    uint8_t slot = 0;
    Ip4 ip = 0;
    uint16_t port = 0;
    blt2::voice::Keys keys;
    blt2::voice::ReplayWindow rx;
    uint32_t tx_seq = 0;
    uint64_t last_rx_us = 0;
    // SEC1-14 (hub.rs VPath): when an authenticated datagram last came from (ip, port); the state of that address
    uint64_t addr_rx_us = 0;
    bool path_validated = true;
    uint64_t path_in = 0, path_out = 0;
    uint32_t path_dgrams = 0;
    uint64_t path_since_us = 0;
    Bucket pkts{0.0, 0}, bytes{0.0, 0};
  };
  struct Room {
    std::array<std::optional<std::string>, 8> tokens;
    std::array<std::optional<uint64_t>, 8> sessions;
    std::array<uint64_t, 8> talk_us{};         // last audio frame forwarded per slot (0 = none / spurt ended)
    std::array<uint64_t, 8> last_client_ms{};  // the newest accepted client_time of each seat (stale HELLO check)
    Bucket egress{0.0, 0};
  };

  // SEC-3 (hub.rs next_seq_base): the s2c seq base of the next new session, steps of 2^20 in the low quarter
  uint32_t next_seq_base_ = 0;

  static uint8_t members_bitmap(const Room& r);
  uint8_t talking_bitmap(const Room& r, uint64_t now) const;
  void send(uint64_t id, uint8_t kind, const std::vector<uint8_t>& body);
  // hub.rs note_path (SEC1-14): false = drop the datagram
  bool note_path(Session& s, uint64_t now, Ip4 ip, uint16_t port, bool newest, size_t len);
  void drop_session(uint64_t id, std::optional<uint8_t> bye);
  void on_hello(uint64_t now, Ip4 ip, uint16_t port, const uint8_t* d, size_t n, const blt2::voice::Header& h);
  void on_frame(uint64_t now, uint64_t id, const uint8_t* d, size_t n);
  std::vector<uint8_t> welcome(const std::string& room_id) const;

  HubConfig cfg_;
  std::map<std::string, Room> rooms_;
  std::map<uint64_t, Session> sessions_;
  RateTable hello_rate_;
  Bucket global_{0.0, 0};
  std::vector<VoiceOut> out_;
};

}  // namespace lansrv
