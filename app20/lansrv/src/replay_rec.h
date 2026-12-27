// app20/lansrv/src/replay_rec.h -- 3.7 P-YEREL-LANSRV: the LAN server's match recording (docs/v37/P-YEREL-LANSRV.md).
//
// The C++ twin of what net/blt2-net/src/replay_store.rs does for a desktop LAN room's child (`blt2-server --mode lan
// --rejoin on --replays on --replay-dir <data>/lan_replays`, 3.7 P-YEREL): the relay's set store hands one closed
// DataSharing session over (relay_b5.cpp, the twin of relay_b5.rs), and a writer thread turns it into the B5 file the
// host can upload with "Sunucuya gönder" (B5_PROTOCOL.md B.2 file, B.8 format 2, B.9 upload). The file is byte for byte
// the one replay_store.rs writes for the same capture and creation time (checked against the Rust crate by the relay
// vector vectors/relay_b5_lan.txt): magic BLT2SRP2, the header JSON in serde's field order and escapes, SPEC_OPEN first,
// the store's records with live_n = the last set, the trailer (0x00, 32, SHA-256 of every byte before it).
//
// What a LAN room's child of the desktop does NOT do either, so it is not here: the lobby never lists or serves these
// files (no ListReplays / GetReplay / uploads on a LAN server), no newcomer names (a LAN lobby never sends TakerName:
// lobby_spect.rs only while its own replays are on, which is the dedicated server's). The voice markers (`<id>.b5t`) are
// not written: the upload sends the `.b5r` (and its `.b5p`) only.
//
// 3.7 Y-NOKTA (YUKLENEN-TEKRAR-NOKTA, H-410): the round points (`--replay-points on`, as the desktop LAN child since 3.7
// Y-LANESIT): the relay's point policy (relay_b5.cpp, rpnt::Track) hands every chosen round-start container to the writer as
// it comes (PointMsg, the same queue as the captures, in order); the writer appends it to the room's stream in tmp/
// (rpnt::Stream) and the session's capture finishes it into `<id>.b5p` beside the `.b5r` (after it; both count in max_bytes;
// eviction and the rescan keep or drop them together), byte for byte the file replay_store.rs writes (relay vector
// relay_seed_points.txt).
//
// Off the session and the relay thread: the relay only moves (or copies) the session's store items into a Capture and
// offers it to the Writer's queue (bounded in bytes and items, never blocks; a full queue drops the recording, counted).
// Decoding, hashing, the file, the flush and the folder sweep run on the Writer's own thread. Crash safety as in Rust:
// tmp/<...>.part, flushed (fsync where the platform has it), renamed into place; leftover .part files go at start.
//
// Personal data (SEY §13): friend tokens of the setup block are zeroed and every MAC of the association tables is a
// virtual one (one stable virtual MAC per device for the whole relay room, B5-FMT2), their info bytes zeroed, before
// anything leaves the relay's store; nothing here logs a name or an address.
#pragma once

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "relay_spect.h"
#include "replay_points.h"   // 3.7 Y-NOKTA: the round points beside the file (<id>.b5p)

namespace lansrv::b5 {

// ---- replay_store.rs constants
constexpr char MAGIC2[] = "BLT2SRP2";          // 8 bytes, then a space, the header JSON and LF
constexpr size_t MAGIC_LEN = 8;
constexpr uint32_t HEADER_REV = 1;              // key "watch8"
constexpr uint32_t HEADER_REV_SIM = 2;          // key "sim8" (REPLAY-SIMID) or newcomers (GEC-1)
constexpr size_t HEADER_MAX = 4096;
constexpr char SUFFIX[] = ".b5r";
constexpr uint8_t TRAILER = 0x00;
constexpr size_t TRAILER_LEN = 35;
constexpr uint32_t ID_WIN_FROM = 64, ID_WIN_TO = 664, MIN_SETS = ID_WIN_TO;
constexpr uint64_t MAX_AGE_DAYS_DEFAULT = 90;
constexpr uint64_t MAX_BYTES_DEFAULT = uint64_t(2048) << 20;
constexpr size_t MAX_FILES_DEFAULT = 10000;
constexpr uint64_t FILE_MAX_DEFAULT = uint64_t(8) << 20;
constexpr size_t INFLIGHT_BYTES_MAX = size_t(12) << 20;
constexpr size_t QUEUE_ITEMS_MAX = 64;
constexpr uint64_t RESCAN_SECS = 60, SWEEP_SECS = 3600;
constexpr uint8_t END_CLOSE = 1, END_ROOM_CLOSED = 2;
constexpr size_t STABLE_MACS_MAX = 256;
constexpr double DS_FRAME_HZ = 59.8261;         // lib.rs DS_FRAME_HZ
// the setup block
constexpr size_t SETUP_ENTRY = 0x24, SETUP_NAME_OFF = 0x02, SETUP_NAME_UNITS = 11, SETUP_TOKEN_OFF = 0x18,
                 SETUP_TOKEN_LEN = 0x0C, SETUP_MEMBERS_OFF = 0x120, SETUP_RULE_OFF = 0x122, SETUP_SEED_OFF = 0x124;
// 3.7 P-YEREL-LANSRV: what a device-hosted LAN room keeps in <data>/lan_replays (lan_host_switch.cpp passes them; the desktop
// child gets 100 files / 512 MiB from relay_child.cpp, both with the default 90 days)
constexpr uint64_t DEVICE_MAX_MB = 256;
constexpr size_t DEVICE_MAX_FILES = 100;

using Mac = std::array<uint8_t, 6>;
using Id = std::array<uint8_t, 32>;

// ---- sanitising (replay_store.rs; SEY §13)
void sanitize_setup(std::vector<uint8_t>* block);
Mac virtual_mac(uint8_t kind, uint8_t aid);
Mac stable_mac(uint16_t k);
bool is_stable_mac(const Mac& m);
void sanitize_assoc(spect::SpecAssoc* a);
// the relay's half: real MACs -> the room's stable virtual MACs (map: first-seen order); returns entries over the cap
size_t sanitize_assoc_stable(spect::SpecAssoc* a, std::vector<Mac>* map);

struct Player {
  uint8_t aid = 0;
  std::string name;
};
// the members of a setup block (aid, the name cleaned like a lobby player name)
std::vector<Player> setup_players(const std::vector<uint8_t>& block);
// B5 addendum §B.3: SHA-256("blt2-match 1" ‖ u32le ds_epoch ‖ u8 members ‖ u16le rule ‖ u32le seed ‖ W)
Id match_id(uint32_t ds_epoch, const std::vector<uint8_t>& block, const Id& window);
uint64_t duration_ms(uint32_t sets);
std::string hex(const uint8_t* b, size_t n);

// ---- what the relay hands over (replay_store.rs Capture, restricted to a LAN room: no newcomers, no voice)
struct Capture {
  spect::SpecOpen open;            // first_n 0; live_n is set when the file is written
  std::vector<spect::Item> items;  // the store's items in the lane's order (Batch / Setup / Assoc / Event)
  std::optional<uint32_t> last_n;  // the newest composed set of the session
  uint8_t end = END_CLOSE;
  std::array<uint8_t, 8> watch8{};
  std::optional<std::array<uint8_t, 8>> sim8;
  size_t bytes = 0;                // the relay store's byte count of the session (the queue's accounting)
  // 3.7 Y-NOKTA (replay_store.rs Capture::points_room): the relay room whose point stream this capture finishes (the points
  // went to the writer before it, PointMsg); stored beside the `.b5r` as `<id>.b5p`. nullopt = no `.b5p` (the default).
  std::optional<uint32_t> points_room;
};

// 3.7 Y-NOKTA (replay_store.rs PointMsg): a round point of a recorded session on its way to the writer, or the end of a room's
// stream without a capture (the session was not recorded, a new session began).
struct PointMsg {
  bool abort = false;
  uint32_t room = 0;
  rpnt::PointBox point;   // abort == false
};
// A room's point stream idle this long (no point, no capture: a lost end) is dropped by the hourly sweep.
constexpr uint64_t STREAM_IDLE_SECS = 6 * 3600;
// Point messages the writer queue holds (bytes count with the captures' against INFLIGHT_BYTES_MAX).
constexpr size_t POINT_QUEUE_ITEMS = 1024;

// ---- the set stream walk (replay_store.rs SetWalk)
struct WalkResult {
  uint32_t sets = 0;
  Id all{};
  std::optional<Id> window;        // sets 64..663
  std::optional<Id> prefix;        // the first prefix_upto sets, if asked and reached
};

enum class Refuse : uint8_t { None, NoSetup, TooShort, Bad, TooLarge };

struct Prepared {
  Id id{};
  std::vector<uint8_t> head;       // magic, space, JSON, LF
  uint64_t size = 0;               // the file's exact size
  uint32_t sets = 0;
  Id sets_sha256{};
  uint64_t created_unix = 0;
  WalkResult walk;
};

// Pass 1 (replay_store.rs prepare): the set stream checked, the id, the header, the exact size. nullopt + why.
std::optional<Prepared> prepare(const Capture& cap, uint64_t created_unix, Refuse* why, std::string* detail);
// Pass 2: the whole file through `put` (header line, records, trailer); returns the trailer's SHA-256.
Id write_records(const Capture& cap, const Prepared& p, const std::function<bool(const uint8_t*, size_t)>& put, bool* ok);
// The file in memory (tests, the vectors).
std::optional<std::vector<uint8_t>> build_file(const Capture& cap, uint64_t created_unix, Refuse* why = nullptr,
                                               std::string* detail = nullptr);
// The walk alone (tests and the store's "extended" check).
bool walk_sets(const Capture& cap, std::optional<uint32_t> prefix_upto, WalkResult* out, std::string* why);

// ---- the folder (replay_store.rs Store: the parts a LAN host's folder needs)
struct StoreConfig {
  std::string dir;
  uint64_t max_age_days = MAX_AGE_DAYS_DEFAULT;
  uint64_t max_bytes = MAX_BYTES_DEFAULT;
  size_t max_files = MAX_FILES_DEFAULT;
  uint64_t file_max = FILE_MAX_DEFAULT;
};

struct Entry {
  Id id{};
  uint64_t created_unix = 0, bytes = 0;
  uint32_t sets = 0;
  Id sets_sha256{};
  Id sha256{};
  // 3.7 Y-NOKTA: the `<id>.b5p` beside it (bytes, its trailer's SHA-256), counted in the store's bytes
  std::optional<std::pair<uint64_t, Id>> points;
  uint64_t disk_bytes() const { return bytes + (points ? points->first : 0); }
};

enum class Outcome : uint8_t { Stored, Extended, Exists, Conflict, Refused, WriteError };
const char* outcome_name(Outcome o);

struct StoreCounters {
  uint64_t stored = 0, extended = 0, exists = 0, conflict = 0, refused_no_setup = 0, refused_short = 0, refused_bad = 0,
           refused_large = 0, write_errors = 0, evicted_age = 0, evicted_cap = 0, removed_outside = 0, loaded = 0,
           bad_files = 0, tmp_removed = 0;
  // 3.7 Y-NOKTA (replay_store.rs): `.b5p` files written, points left out of them, `.b5p` write errors, points appended to a
  // stream, streams dropped (no capture, idle, no room), `.b5p` files removed because they were bad or had no `.b5r`
  uint64_t points_written = 0, points_dropped = 0, points_errors = 0, points_streamed = 0, streams_aborted = 0,
           points_bad_files = 0;
};

class Store {
 public:
  // Open (create) the folder, remove leftover temporary files, load every stored file, then sweep. nullptr + err.
  static std::unique_ptr<Store> open(const StoreConfig& cfg, std::string* err, uint64_t now_unix);
  // 3.7 Y-CILA (P-YEREL-LANSRV KI-3, P-YEREL-PARTI PP-2): open() in two halves. open_folder creates the folder and its
  // tmp/ only (cheap: the caller learns at once whether recording works); load removes the leftover temporary files, reads
  // the stored files' headers (at most max_files) and sweeps, and runs on the writer's thread (Writer's on_store), so a slow
  // SD card does not hold "Oda Kur" or the UI thread. open() = open_folder + load.
  static std::unique_ptr<Store> open_folder(const StoreConfig& cfg, std::string* err);
  void load(uint64_t now_unix);
  Outcome ingest(const Capture& cap, uint64_t now_unix, Id* id_out = nullptr, std::string* detail = nullptr);
  void rescan();
  void sweep(uint64_t now_unix);
  // 3.7 Y-NOKTA (replay_store.rs Store::point / point_abort / streams_usage / streams_sweep): one point of `room`'s recorded
  // session appended to the room's stream in tmp/ at once (a stream of another session is dropped first); a room's stream
  // dropped; (streams, bytes on disk); streams idle for STREAM_IDLE_SECS dropped
  void point(uint32_t room, const rpnt::PointBox& p);
  void point_abort(uint32_t room);
  std::pair<size_t, uint64_t> streams_usage() const;
  void streams_sweep(uint64_t now_unix);
  // the round points of a stored match, checked (nullopt without a `.b5p` or with a bad one)
  std::optional<std::vector<uint8_t>> read_points(const Id& id) const;
  std::pair<size_t, uint64_t> usage() const;
  std::optional<Entry> entry(const Id& id) const;
  const StoreConfig& cfg() const { return cfg_; }
  StoreCounters counters;

 private:
  explicit Store(StoreConfig c) : cfg_(std::move(c)) {}
  std::string path_of(const Id& id) const;
  bool remove_id(const Id& id);
  bool make_room(uint64_t bytes, const Id& keep);
  bool write_atomic(const Capture& cap, const Prepared& p, Id* sha, std::string* err);
  void insert(const Entry& e);
  void erase(const Id& id);
  std::string points_path(const Id& id) const;   // 3.7 Y-NOKTA
  std::unique_ptr<rpnt::Stream> take_stream(const Capture& cap);
  std::optional<std::pair<uint64_t, Id>> finish_points(std::unique_ptr<rpnt::Stream> s, const Id& id);
  struct OpenStream {
    std::unique_ptr<rpnt::Stream> s;
    uint64_t last_unix = 0;
  };
  std::map<uint32_t, OpenStream> streams_;   // 3.7 Y-NOKTA: per relay room, the point stream being written
  StoreConfig cfg_;
  std::map<Id, Entry> by_id_;
  std::set<std::pair<uint64_t, Id>> order_;   // oldest first
  uint64_t total_ = 0;
  uint64_t tmp_seq_ = 0;
};

uint64_t unix_now();

// ---- the relay's half (relay_b5.rs B5State: the parts a LAN room uses)
struct RelayState {
  bool on = false;
  std::vector<Capture> out;   // without a sink (tests, vectors)
  size_t out_bytes = 0;
  std::function<bool(Capture&&)> offer;
  std::function<size_t()> queued;
  std::map<uint32_t, std::vector<Mac>> macs;   // B5-FMT2: the room's real MACs in first-seen order (memory only)
  uint64_t mac_overflow = 0;
  // 3.7 Y-NOKTA (relay_b5.rs B5State: points_on, points, points_out, points_sent, points_dropped): the round points of the
  // recorded sessions (`--replay-points on`); per relay room the point policy of its session; without a sink the messages
  // wait in points_out (tests, vectors)
  bool points_on = false;
  std::map<uint32_t, rpnt::Track> points;
  std::vector<PointMsg> points_out;
  std::function<bool(PointMsg&&)> offer_point;
  uint64_t points_sent = 0, points_dropped = 0;
};

// ---- the writer thread (replay_store.rs spawn_writer + ReplaySink)
class Writer {
 public:
  // on_start: the thread's first call (a console pins/lowers it; empty = the platform default); log: one line per
  // stored / refused recording (ids and counts only); on_store (3.7 Y-CILA): called once on the writer's thread, after
  // on_start and before any capture or point, with the store (Store::load for a store from open_folder, and its log line).
  // The thread (3.7 Y-CILA PP-3): a std::thread on a desktop; on the Switch a libnx thread and on the PS4 a pthread, each
  // with an explicit WRITER_STACK (the platform default stack is small or undocumented there).
  Writer(std::unique_ptr<Store> store, std::function<void()> on_start, std::function<void(const std::string&)> log,
         std::function<void(Store&)> on_store = {});
  ~Writer();   // stops after the queued captures are written
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;
  // hand a capture over, or drop it (budget / queue full): never blocks on the writing
  bool offer(Capture&& cap);
  // 3.7 Y-NOKTA (replay_store.rs ReplaySink::offer_point): hand a round point (or a stream's end) over, or drop it (queue
  // full; its bytes count with the captures'). Points and captures keep their order (one queue: a capture finishes its
  // room's stream). False = lost: the relay starts the stream over with a full point.
  bool offer_point(PointMsg&& m);
  size_t queued_bytes() const;
  uint64_t offered() const;
  uint64_t dropped() const;
  // tests: wait until the queue is empty and the current capture written
  void flush();
  // tests / logs: a copy of the store's counters and usage (under the store's lock: waits for a write in progress)
  StoreCounters store_counters() const;
  std::pair<size_t, uint64_t> store_usage() const;

 private:
  void loop();
  bool spawn();
  void join();
  std::unique_ptr<Store> store_;
  std::function<void()> on_start_;
  std::function<void(const std::string&)> log_;
  std::function<void(Store&)> on_store_;
  // 3.7 Y-CILA (P-YEREL-LANSRV REV-1): two locks. mu_ guards the queue and its counters only (offer, offer_point,
  // queued_bytes: the relay thread's calls at a session close never wait for a file write, as the Rust twin's channel);
  // store_mu_ guards the store (the writer's work: ingest, points, rescan, sweep; the tests' counter reads). Order:
  // store_mu_ is never taken while mu_ is held.
  mutable std::mutex mu_;
  mutable std::mutex store_mu_;
  std::condition_variable cv_, idle_cv_;
  struct Item {   // 3.7 Y-NOKTA: a capture or a point message, in the order they came
    std::optional<Capture> cap;
    PointMsg pt;
  };
  std::deque<Item> q_;
  size_t q_points_ = 0;
  size_t queued_ = 0;
  bool busy_ = false, stop_ = false;
  uint64_t offered_ = 0, dropped_ = 0;
  std::thread th_;
  struct NativeThread;                   // 3.7 Y-CILA PP-3: the console thread (replay_rec.cpp)
  std::unique_ptr<NativeThread> nth_;
};

// 3.7 Y-CILA (P-YEREL-PARTI PP-3): the writer thread's stack on a console, set explicitly instead of the platform default
// (decoding, hashing and the file buffers use the heap; this leaves ample room for the filesystem calls)
constexpr size_t WRITER_STACK = size_t(256) << 10;

// test seam: the rename the store uses (default std::rename); a test sets an fsdev-like one (never onto an existing file)
namespace testing {
extern int (*rename_fn)(const char* from, const char* to);
}

}  // namespace lansrv::b5
