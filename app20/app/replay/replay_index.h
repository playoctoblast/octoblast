// app20/app/replay/replay_index.h -- [REPLAY-IDX] the round index of room / Party replays (docs/v35/REPLAY-IDX.md).
//
// Owner's choice of 22 Nov 2026 ("ara yol"): a 3.5 room / Party replay keeps ONE seed per DataSharing session (format_rev
// 2, REPLAY-FMT), so "Sonraki tur" has to fast-forward. When a replay plays, the session takes a snapshot of the console
// (the same three blobs as a seed: melonds_state, layerc_session, meta) at every round start it reaches; this store keeps
// them on the device, NEXT TO the replays and never inside a .blt2rep: the replay file itself does not change. A later
// "Sonraki tur" to a stored round (also in a later run of the app) loads it instead of fast-forwarding.
//
//   <DataDirs.root>/replay_index/<content>_<epoch>_<n>_<engine>.bri      one round start of one replay
//   <...>.bri.tmp                                                         being written (renamed when complete)
//
// <content> = SHA-256 of the replay file's bytes (64 hex): a renamed or copied file finds its entries, a different file
// never does. Every entry also carries the build's static identity, the class identity and the engine it was taken with;
// an entry of another build, BIOS or engine is not used (and deleted). The file is strict: magic, version, bounded
// lengths, a CRC per blob (raw bytes) and one over the whole file, the exact end; anything else reads as "not there" and
// the session fast-forwards as before. Nothing in it is trusted beyond what a seed is (session/replay.cpp runs the same
// checks on it as on a seed: the layer C text, the scheduler, the main RAM hash).
//
// Size: one entry holds one console state (~19 MiB raw, ~1.4 MB compressed: docs/v35/REPLAY-IDX.md §3). The store keeps at
// most `cap_bytes` (kIndexCapDesktop / kIndexCapSmall); prune() first removes entries whose replay is gone (no replay file
// of that size in the replay folder), then the least recently used ones.
//
// Threading: one store per app. store() hands the compression and the write to the store's own worker thread (the
// emulation thread never compresses 19 MiB); every other call runs on the caller's thread. All calls are safe from any
// thread (one mutex).
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/replay/replay_seam.h"

namespace blt2::replay {

constexpr uint64_t kIndexCapDesktop = 64ull * 1000 * 1000;   // ~45 round starts (~15 three-round matches)
constexpr uint64_t kIndexCapSmall = 24ull * 1000 * 1000;     // Switch, Android, iOS: ~17 round starts
constexpr int kIndexFileVersion = 1;
constexpr size_t kIndexMaxBlobs = 8;
constexpr uint32_t kIndexMaxHead = 4096;
constexpr uint64_t kIndexMaxReplayBytes = 512ull << 20;      // larger replay files get no index (the hash would be slow)

// What an entry must match besides its place in the replay.
struct IndexIdent {
  std::string static_id, class_id, engine;   // the running build; "interp" | "jit"
};
struct IndexKey {
  std::string content;                        // 64 hex: SHA-256 of the replay file
  uint32_t ds_epoch = 0, n = 0;               // the round_start mark (= the last set consumed at the snapshot)
};
struct IndexInfo {
  int round = 0;                              // the round the mark starts (1-based)
  uint64_t replay_size = 0;                   // the replay file's size (prune(): an entry of no listed size is stale)
};

// The entry file on its own (tests and the tool): encode / decode. decode is strict and bounded; *why says what failed.
std::vector<uint8_t> index_encode(const IndexKey& k, const IndexIdent& id, const IndexInfo& info,
                                  const std::vector<SeedBlob>& blobs, int level = 3);
// `blobs` null: the head only (prune reads the replay size without decompressing a state)
bool index_decode(const std::vector<uint8_t>& file, IndexKey* k, IndexIdent* id, IndexInfo* info, std::vector<SeedBlob>* blobs,
                  std::string* why);

// SHA-256 (64 hex) of a replay file's bytes; "" when it cannot be read or is larger than kIndexMaxReplayBytes.
std::string replay_content_id(const std::string& path);

class RoundIndex {
 public:
  RoundIndex(std::string dir, uint64_t cap_bytes);
  ~RoundIndex();   // finishes the queued writes
  RoundIndex(const RoundIndex&) = delete;
  RoundIndex& operator=(const RoundIndex&) = delete;

  const std::string& dir() const { return dir_; }
  std::string path_for(const IndexKey& k, const std::string& engine) const;

  // An entry for this key and engine exists (file present or being written). Cheap: no read.
  bool has(const IndexKey& k, const IndexIdent& id) const;
  // Reads and checks the entry: false + *why when it is missing, truncated, corrupt, of another replay, mark, build,
  // BIOS or engine; a bad entry (anything but "missing") is deleted. On success the file's time is bumped (LRU).
  bool load(const IndexKey& k, const IndexIdent& id, std::vector<SeedBlob>* blobs, std::string* why);
  // Queues the entry for the worker (compress, write .tmp, rename, prune). false = not queued (already there, the queue is
  // full: at most 2 states wait, or no directory). The blobs are moved in.
  bool store(const IndexKey& k, const IndexIdent& id, const IndexInfo& info, std::vector<SeedBlob> blobs);
  void drop(const IndexKey& k, const std::string& engine);    // that entry, if any
  int drop_content(const std::string& content);              // every entry of one replay; returns how many
  // Deletes entries whose replay is gone (`replay_sizes`: the sizes of every replay file in the folder; an entry records
  // its replay's size) and then the least recently used until the total is <= the cap. Returns how many it deleted.
  int prune(const std::vector<uint64_t>& replay_sizes);
  int prune_to_cap();                                        // the cap rule alone (after a store)
  void flush();                                              // waits until the queue is written (tests, app exit)

  struct Stats {
    uint64_t stored = 0, store_failed = 0, store_dropped = 0, loads = 0, load_bad = 0, pruned = 0;
    uint64_t last_entry_bytes = 0, last_raw_bytes = 0;
    double last_compress_ms = 0;
  };
  Stats stats() const;
  uint64_t total_bytes() const;                              // the .bri files on disk now

 private:
  struct Pending;
  void worker();
  std::string dir_;
  uint64_t cap_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::unique_ptr<Pending>> q_;
  std::set<std::string> in_flight_;   // paths queued or being written
  bool stop_ = false;
  std::thread th_;
  Stats st_;
};

}  // namespace blt2::replay
