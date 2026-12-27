// app20/lansrv/src/replay_points.h -- 3.7 Y-NOKTA (YUKLENEN-TEKRAR-NOKTA, H-410): the round points of a LAN server's match
// recording, `<match_id>.b5p` beside its `.b5r`. The byte-for-byte twin of net/blt2-net/src/replay_points.rs (3.6 DURUM-TEKRAR,
// G-SUNUCU-NOKTA) and of the relay's point policy in net/blt2-net/src/relay_b5.rs (PointTrack, b5_point, b5_replay_point).
//
// A point is a round-start state container exactly as the match parent uploaded it on SPEC_SEED ("B2DZ" v1, seed_wire.h): a full
// R, or the host's replay point (seed point P: the same round start as a delta against the previous round start). The policy
// (Track) picks which: the first round start of a stream full at once, a later one waits for its replay point (taken as the
// delta) and is written full when none comes or every FULL_EVERY points. Every chosen point goes to the writer at once; the
// writer appends it to the room's stream file in tmp/ (Stream); the session's capture finishes the stream beside the `.b5r`.
//
// Layout v2 (little-endian; replay_points.rs module doc):
//   16 bytes head:   magic "BLT2SRPT", version u16 (2), flags u16 (0), ds_epoch u32
//   64 + len record: magic "PNT2", n u32, kind u8 (1 full, 2 delta), 0 u8, 0 u16, base u32 (record index of the delta's base,
//                    or u32 max), len u32, index u32, 0 u32, sha256 [32] (of the container), 0 u32; then the container
//   80 bytes trailer: magic "BLT2SRPE", count u32, 0 u32, match id [32], SHA-256 of every byte before this field [32]
//
// Used by the LAN server (relay_b5.cpp, replay_rec.cpp: rooms hosted by a Switch, Android, PS4 or blt2-lansrv) and by the Party
// recorder (party_rec.cpp: the round points of a same-device Party match, from the session's own state containers).
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "wm_net_crypto.h"

namespace lansrv::rpnt {

constexpr char MAGIC[] = "BLT2SRPT";
constexpr char RECORD_MAGIC[] = "PNT2";
constexpr char TRAILER_MAGIC[] = "BLT2SRPE";
constexpr uint16_t VERSION = 2;
constexpr char SUFFIX[] = ".b5p";
constexpr size_t HEAD = 16;
constexpr size_t RECORD = 64;
constexpr size_t TRAILER = 80;
constexpr size_t POINTS_MAX = 1024;                     // points of one match
constexpr size_t POINT_MAX = size_t(4) << 20;           // one container (the SPEC_SEED full cap, seed::SEED_FULL_MAX)
constexpr uint64_t MATCH_MAX = uint64_t(100) << 20;     // ruling 291: every byte of one match's file
constexpr uint32_t FULL_EVERY = 8;                      // a full point at least every this many points
constexpr uint32_t NO_BASE = 0xFFFFFFFFu;
constexpr uint8_t KIND_FULL = 1, KIND_DELTA = 2;

using Id = std::array<uint8_t, 32>;
using Bytes = std::shared_ptr<const std::vector<uint8_t>>;

// One point as the relay hands it over (the container's key and bytes, shared with the seed store, not copied).
struct PointBox {
  uint32_t ds_epoch = 0, n = 0;
  Bytes data;
};

// The checks of one container against its key: (kind, base key) from its header, or nullopt (why in *why).
struct BoxInfo {
  uint8_t kind = 0;
  std::optional<std::pair<uint32_t, uint32_t>> base;
};
std::optional<BoxInfo> check_box(uint32_t ds_epoch, uint32_t n, const std::vector<uint8_t>& b, const char** why = nullptr);

// The state SHA-256 a container names (offset 24..56) and a delta's base state SHA-256 (64..96).
Id state_sha(const std::vector<uint8_t>& b);
Id base_sha(const std::vector<uint8_t>& b);

// One record of a parsed file (replay_points.rs Entry).
struct Entry {
  uint32_t ds_epoch = 0, n = 0;
  uint8_t kind = 0;
  std::optional<size_t> base;
  size_t offset = 0, len = 0;
  Id sha256{};
};
struct Points {
  uint32_t ds_epoch = 0;
  std::optional<Id> match_id;
  std::vector<Entry> entries;
  size_t body = 0;
};
// Parse and check a whole file (the trailer included), as strict as replay_points.rs parse. nullopt + *why.
std::optional<Points> parse(const std::vector<uint8_t>& b, std::string* why = nullptr);
// The trailer of a whole file on disk, read cheaply (the store's index): (count, match id, its hash, file length).
struct Trailer {
  uint32_t count = 0;
  Id match_id{}, sha256{};
  uint64_t len = 0;
};
std::optional<Trailer> read_trailer(const std::string& path);

// Why a point was not written to a stream (replay_points.rs Skip).
enum class Skip : uint8_t { None, Container, Order, NoBase, Full, Io };

// One match's points on their way to disk (or into memory: `path` empty). Memory: the set and state hash of each point
// written and a running SHA-256; never a container after its write.
class Stream {
 public:
  // Create the stream file (an old file of the same name is replaced) with its head; nullptr when the file cannot be made.
  static std::unique_ptr<Stream> create(const std::string& path, uint32_t ds_epoch);
  // A stream into memory (tests, the vectors' build()).
  static std::unique_ptr<Stream> memory(uint32_t ds_epoch);
  ~Stream();
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  uint32_t ds_epoch() const { return ds_epoch_; }
  size_t count() const { return keys_.size(); }
  uint64_t bytes() const { return bytes_; }   // the head and the records (the trailer comes with finish)
  const std::string& path() const { return path_; }
  std::optional<std::pair<uint32_t, Id>> last() const;
  // Append one point (written at once). A refused point changes nothing.
  Skip append(const PointBox& p);
  // The trailer, synced, renamed to `dest`: (file bytes, the hash). A stream with no point, or a broken one, is removed
  // (nullopt); `dest` is then untouched. `rename_fn` replaces std::rename (the Switch's fsdev: never onto an existing file).
  std::optional<std::pair<uint64_t, Id>> finish(const Id& match_id, const std::string& dest,
                                                int (*rename_fn)(const char*, const char*) = nullptr);
  // A memory stream's whole file (with the trailer); nullopt without a point.
  std::optional<std::vector<uint8_t>> finish_memory(const Id& match_id);
  // Drop the stream and its file.
  void abort();

 private:
  Stream() = default;
  bool put(const uint8_t* b, size_t n);
  std::optional<size_t> base_of(uint32_t base_n, const Id& sha) const;
  std::string path_;
  std::FILE* f_ = nullptr;
  std::vector<uint8_t>* mem_ = nullptr;   // owned when memory()
  uint32_t ds_epoch_ = 0;
  std::vector<std::pair<uint32_t, Id>> keys_;
  uint64_t bytes_ = 0;
  wmnet::Sha256 hash_;
  bool broken_ = false;
};

// A whole file from the points of one match (tests, vectors): the points the stream refuses are left out (*dropped).
std::optional<std::vector<uint8_t>> build(const Id& match_id, const std::vector<PointBox>& pts, size_t* dropped = nullptr);

// ---- the relay's point policy for one room's recorded session (relay_b5.rs PointTrack + B5State::point_emit + b5_point +
// b5_replay_point + points_close). `emit` hands a chosen point to the writer (returns false when the writer lost it: the next
// point must be full); counters are the caller's (points handed over, points not kept).
class Track {
 public:
  using Emit = std::function<bool(const PointBox&)>;
  explicit Track(uint32_t ds_epoch) : epoch_(ds_epoch) {}
  uint32_t epoch() const { return epoch_; }
  size_t count() const { return count_; }
  bool waiting() const { return pending_.has_value(); }
  // the newest point handed over: (set, state SHA-256); nullopt = none yet, or one was lost on the way
  std::optional<std::pair<uint32_t, Id>> last() const { return last_; }
  // the key of the round start that waits for its replay point
  std::optional<std::pair<uint32_t, uint32_t>> pending_key() const;
  // a full R container of round start n (relay_b5.rs b5_point after the epoch check): true when it was taken
  void round_start(uint32_t n, const Bytes& data, const Emit& emit, uint64_t* sent, uint64_t* dropped);
  // the host's replay point of round start n (relay_b5.rs b5_replay_point): whether the stream took it
  bool replay_point(uint32_t ds_epoch, uint32_t n, const Bytes& data, const Emit& emit, uint64_t* sent, uint64_t* dropped);
  // the session ends with a capture of epoch `ds_epoch` (true: the waiting round start goes out first) or without one:
  // returns whether the capture names this stream (it took at least one point)
  bool close(std::optional<uint32_t> ds_epoch, const Emit& emit, uint64_t* sent, uint64_t* dropped);
  // the writer lost a point: the next one must be full
  void lost(uint64_t* dropped) {
    last_.reset();
    ++*dropped;
  }

 private:
  bool point_emit(const PointBox& p, bool full, const Emit& emit, uint64_t* sent, uint64_t* dropped);
  uint32_t epoch_;
  std::optional<std::pair<uint32_t, Id>> last_;
  uint32_t since_full_ = 0;
  std::optional<PointBox> pending_;
  size_t count_ = 0;
  uint64_t bytes_ = HEAD;
};

}  // namespace lansrv::rpnt
