// app20/app/replay/replay_seam.h -- the replay seam (task H, v2.2 V22-REPLAY; docs/V22_REPLAY.md). Owner: task H.
// Standard library only: session/ (owner's Mac) includes this header and nothing else of app/replay.
//
// A replay is the compressed match-start state plus every station's input for every game tick: the DsSets layer C
// consumed (wm_net_codec.h `struct DsSet`), keyed by the game tick `n` (E3/E5 2.4: frame-indexed input does not carry
// across engines; the tick does). Playback re-runs the same build and class identity on the recorded sets, so it is
// exact or it is nothing: a replay plays only where `static_id` and `class_id` are equal (ReplayCompat, replay_store.h).
//
// ── The session/ side (owner's Mac, NOT implemented here; ruling 45, ACIK_ISLER V22-REPLAY) ──────────────────────
// Record (room sessions only; single player has no set stream):
//   * open:  Recorder::start(path_of_part, header) when the session reaches Running, on the emulation thread or
//            before it starts (start() opens the file and the worker; nothing of the game changes).
//   * seed:  at the E4 point (the first set consumed after a gap in the Step calls = a match start, again after
//            every later gap), at that frame's end: DoSavestate into a buffer (the adapter's WM savestate guard
//            is bypassed exactly as NDS_E4_SAVE does; the guard exists for the user's savestates, not this) and
//            the layer-C session blob (what E4 writes as segK.json). Then
//              put_seed({ds_epoch, next_n, frame}, {{"melonds_state", state}, {"layerc_session", json}}).
//   * tick:  put_tick(t) once per DsSet layer C CONSUMES (not per received set), on the emulation thread, with the
//            DS frame number it was consumed on. A K1 drop shows as a cleared recv_bitmap bit, nothing else.
//   * marks: put_mark(round_start | round_end | station_left(slot) | match_end) from the RAM view / room events.
//   * close: finish(clean) on session end (clean = the match ended normally); a crash leaves `<name>.blt2rep.part`,
//            which ReplayStore later lists as partial (it plays up to its last good chunk).
// Play (SessionKind::Replay, a new session kind on the owner's Mac):
//   * boot a fresh session of the same build (same BIOS folder), no relay, no lobby, blt2_save_detach(): nothing is
//     written to the .sav while a replay plays; at the end of frame 0 load the chosen seed's "melonds_state" and hand
//     "layerc_session" to layer C (as NDS_E4_REPLAY does), then layer C's Step serves Reader::next() sets from the
//     seed's next_n on, in order, instead of the relay's.
//   * speed: DS frames emulated per presented frame (1, 2, 4); pause = 0. Audio muted above 1x.
//   * next round: the next SEED after the current tick (load it), else run unpaced (no present, no audio) until the
//     next round_start mark, then 1x again ("İleri sarılıyor…" = UiReplayPlayer::seeking while that runs).
//     [REPLAY-FMT] Since format_rev 2 (3.5) rooms and Party record no round seeds (one per DataSharing session): the
//     unpaced run is the normal "Sonraki tur"; a rev 1 file still jumps to its round seeds.
//   * end: when next() returns false, or match_end, the player shows the last frame paused with "Çık".
// Determinism contract: the recorded sets ARE the lockstep input. A divergence on playback (same identity) is a
// lockstep finding, reported like the E7 set-replay results, not a replay bug.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace blt2::replay {

constexpr int kFormatVersion = 1;                       // header "format" and the magic's last digit
// [REPLAY-FMT] the revision of the v1 container a recorder writes (header "format_rev"; absent = 1). Additive only: a
// revision never changes how an older reader of the same format reads the file. Rev 2 (3.5): one seed per DataSharing
// session (no round seeds; "Sonraki tur" fast-forwards), the optional SEAT chunk (seat and name map), players' "aid".
// Single-player input streams keep a seed per round (REPLAY-SP: the stream is keyed per round).
// [REPLAY-SIMID] Rev 3: the header may carry the simulation identity ("sim_static", "sim_class"); when it does, a reader
// decides playability by it instead of the room identity ("static_id" / "class_id", still written, rev 1 and 2 files keep
// that rule). Nothing else changed: a rev-2 reader reads a rev-3 file as rev 2.
// [DURUM-TEKRAR] Rev 4: round points (RPNT chunks, replay_format.h): the console at every round start as a zstd patch
// against the seed (every kPointSeedEvery-th point) or against the previous point. A rev-3 reader skips RPNT (an unknown
// chunk, every one <= 64 KiB raw) and fast-forwards as before. A seed may carry the tag "inplace": the state a recording
// station loaded mid-match (DURUM-CEKIRDEK DC-4); playback loads it when it reaches its point.
// [3.6 G-ONE-CIKAN] Rev 5: voice activity markers (TALK chunks, replay_format.h): which seats were heard talking from which
// set on; never audio. Optional and outside the simulation (playback never reads them). A rev-4 reader skips TALK (an
// unknown chunk, <= 36 KiB raw) and plays the file exactly as before.
// [3.6 G-ONE-CIKAN-2] Rev 6: the highlight detector's primitive log of the live match (HLEV chunks, replay_format.h): every kill,
// death, kick / throw kill, key steal and goal the recording station's Maç Karnesi counted, keyed by set. The player builds the
// «Öne çıkan anlar» list from it at open (nothing to feed). Optional and outside the simulation (playback never reads it). A
// rev-6 file without HLEV chunks had no such change; a rev-5 reader skips HLEV (an unknown chunk, <= 45 KiB raw).
// [3.7 P-ANLAR] Rev 7: the HLEV log also holds the kicks and throws of one bomb (what 6, 7; HLEV version 2). A rev-6 file never had
// them, so its log is compared without them; a rev-6 reader leaves such a chunk out and builds the list while the file plays.
// [3.7 P-VIDEO2] Rev 8: the HLEV log also says when a seat gets the key (what 8; HLEV version 3). Older files are compared without it, as above.
constexpr int kFormatRev = 8;
constexpr int kFormatRevKeys = 8;                       // the first revision whose HLEV log has KeyTake
constexpr int kFormatRevBombs = 7;                      // the first revision whose HLEV log has BombKick / BombThrow
constexpr size_t kMaxSetBytes = 508;                    // wm_net_codec.h DS_DATA_MAX: popcount(recv_bitmap) * data_len
constexpr uint64_t kMaxChunkBytes = 64ull << 20;        // a chunk's raw (and compressed) payload, both checked on read
constexpr uint32_t kMaxHeaderBytes = 64u << 10;         // the header JSON
constexpr int kTicksPerChunk = 600;                     // ~10 s of ticks per TICK chunk (the crash-loss window)

// One consumed DsSet (wm_net_codec.h): the per-tick record. Field names as in DsSet, plus the DS frame.
struct ReplayTick {
  uint32_t ds_epoch = 0;
  uint32_t n = 0;              // game tick: (ds_epoch, n) strictly increasing within a file
  uint32_t frame = 0;          // DS frame number (since boot) the set was consumed on; non-decreasing
  uint16_t recv_bitmap = 0;    // bit aid = that station's slot is present (aids 0..7); a K1 drop clears a bit
  uint16_t data_len = 0;       // bytes per slot
  std::vector<uint8_t> data;   // popcount(recv_bitmap) * data_len bytes, slots in aid order (<= kMaxSetBytes)
  bool operator==(const ReplayTick& o) const {
    return ds_epoch == o.ds_epoch && n == o.n && frame == o.frame && recv_bitmap == o.recv_bitmap && data_len == o.data_len &&
           data == o.data;
  }
};

// Where a seed sits: the state AFTER the set `next_n - 1` was consumed, taken at the end of DS frame `frame`.
struct SeedPoint {
  uint32_t ds_epoch = 0;
  uint32_t next_n = 0;         // the first tick playback consumes after loading this seed
  uint32_t frame = 0;
  bool in_place = false;       // [DURUM-TEKRAR, read only] the seed has the "inplace" tag (a state loaded mid-match)
  uint32_t in_place_from = 0;  // [DURUM-TEKRAR] its value: the set the recording station was at when it loaded the state
};

// [DURUM-TEKRAR, rev 4] A round point: the console at the end of the first frame whose last consumed set is a round_start
// mark's (ds_epoch, mark_n), as a zstd patch (window 2^25, the base as a raw prefix, content checksum) against its base:
// the seed before it (every kPointSeedEvery-th point of a seed's chain, starting with the first) or the previous point.
// Decoding point k needs at most kPointSeedEvery patches. Blobs as a REPLAY-IDX entry: "melonds_state" (the raw state
// after decoding), "layerc_session", "meta" (the index meta text: epoch, mark_n, next_n, ram_fnv, rec_frame).
constexpr uint32_t kPointSeedEvery = 8;
enum class PointBase : uint8_t { Seed = 1, Previous = 2 };
struct PointInfo {
  uint32_t ds_epoch = 0;
  uint32_t mark_n = 0;         // the round_start mark's n (the last set consumed at the point)
  uint32_t frame = 0;          // the recorded DS frame of set mark_n
  uint32_t ordinal = 0;        // its place in the chain of its seed, 0-based
  PointBase base = PointBase::Seed;
  uint32_t base_epoch = 0, base_n = 0;   // the base's key: a seed's (ds_epoch, next_n - 1), a point's (ds_epoch, mark_n)
  uint32_t state_len = 0;      // raw state bytes
  uint32_t delta_len = 0;      // the zstd patch frame's bytes
};
// One tagged opaque blob of a seed: "melonds_state" (DoSavestate), "layerc_session" (layer C's session JSON).
// Tags: 1..32 characters [a-z0-9_]; a reader ignores tags it does not know.
struct SeedBlob {
  std::string tag;
  std::vector<uint8_t> bytes;
};

enum class MarkKind : uint8_t { RoundStart = 1, RoundEnd = 2, StationLeft = 3, MatchEnd = 4 };
struct ReplayMark {
  uint32_t ds_epoch = 0;
  uint32_t n = 0;              // the tick it belongs to
  MarkKind kind = MarkKind::RoundStart;   // a reader keeps unknown kinds (cast) and the UI ignores them
  uint8_t slot = 0;            // StationLeft: the slot that left; 0 otherwise
};

// [3.6 G-ONE-CIKAN, rev 5] one voice activity marker: from the set (ds_epoch, n) on (until the next marker) the seats in
// `mask` (bit = DS aid, the karne's seat) were heard talking. Only who and when: no audio, no level. A recorder writes one
// only when the set of talking seats changes; a seat the recording player muted, or a player with voice off, never shows.
struct TalkMark {
  uint32_t ds_epoch = 0;
  uint32_t n = 0;
  uint8_t mask = 0;
  bool operator==(const TalkMark& o) const { return ds_epoch == o.ds_epoch && n == o.n && mask == o.mask; }
};

// [3.6 G-ONE-CIKAN-2, rev 6] one primitive change of the recording station's Maç Karnesi, as the highlight detector saw it live
// (app/replay/highlights.h PrimEv without the game and round): `what` = hl::Prim (0 kill, 1 death, 2 kick kill, 3 throw kill,
// 4 key steal, 5 goal, [3.7 P-ANLAR, rev 7] 6 bomb kick, 7 bomb throw), the set it was seen at, the seat (the killer / the victim /
// the thief / the scorer / who kicked or threw: DS aid 0..7) and the other seat (a kill's or a bomb's victim, a death's killer; -1 none).
struct HlPrim {
  uint8_t what = 0;
  uint32_t ds_epoch = 0;
  uint32_t n = 0;
  int8_t seat = -1;
  int8_t other = -1;
  bool operator==(const HlPrim& o) const {
    return what == o.what && ds_epoch == o.ds_epoch && n == o.n && seat == o.seat && other == o.other;
  }
};

struct ReplayPlayer {
  int slot = 0;
  std::string name;
  int aid = -1;                // [REPLAY-FMT, optional] the DS aid (seat, bomber colour) when the writer knew it, else -1
};

// [REPLAY-FMT] NS-1 / KARNE-4: which lobby slot and name sat at which DS aid (the bomber the game draws in colour `aid`,
// ui_input.h UiSeatMap). A recorder learns the aids only after the stations associated (the lobby reports them during the
// match), so the map is a chunk of its own, written when it becomes known or changes; `ds_epoch`/`n` = the last tick
// written before it (0/0: none yet). A reader merges the chunks in file order: a later entry for an aid replaces the
// earlier one, an aid no longer listed keeps its last entry (a player who left mid-match keeps the name).
struct SeatEntry {
  uint8_t aid = 0;             // 0..7
  uint8_t slot = 0;            // the lobby slot, 0..7
  std::string name;            // UTF-8, at most kMaxSeatName bytes
  bool operator==(const SeatEntry& o) const { return aid == o.aid && slot == o.slot && name == o.name; }
};
struct SeatMap {
  uint32_t ds_epoch = 0;
  uint32_t n = 0;
  std::vector<SeatEntry> seats;   // 1..8, distinct aids
};
constexpr size_t kMaxSeatName = 64;
// The header JSON (replay_format.h has the byte layout). Unknown keys are kept on read and ignored.
struct ReplayHeader {
  int format = kFormatVersion;
  std::string app_version;     // UiIdentity::version
  std::string static_id;       // IdentityProbe::static_id (64 hex)
  std::string class_id;        // IdentityProbe::id (64 hex): includes the BIOS/firmware hashes
  std::string engine;          // "interp" | "jit"
  std::string channel;         // "test" | "live"
  int64_t created_unix = 0;
  std::string room_name;
  std::string room_kind;       // "lan" | "internet" | "party"
  std::vector<int> local_slots;            // the slots that played on this machine
  std::vector<ReplayPlayer> players;       // every seat with a name, slot order
  int input_delay_L = -1;
  int format_rev = kFormatRev;             // [REPLAY-FMT] what a reader read (absent in the file = 1)
  // [REPLAY-SIMID, rev 3] the simulation identity (session/sim_identity.h; 64 hex each, "" = absent: the room-identity rule)
  std::string sim_static;
  std::string sim_class;
};

// The END chunk: written by finish(); a file without it is partial.
struct ReplayEnd {
  uint64_t ticks = 0;          // TICK records written
  uint64_t frames = 0;         // last frame - first frame
  uint32_t duration_ms = 0;    // frames at 59.8261 Hz
  uint16_t rounds = 0;         // round_start marks
  bool clean = false;          // the match ended normally (finish(true))
};

// ── Recorder: emulation thread in, worker thread out ──────────────────────────────────────────────────────────
// put_* never block on I/O or compression: they append to an in-memory batch (put_tick: a few varints and the slot
// bytes) and hand full batches to the worker with one short mutex hold. The worker compresses (zstd) and appends
// chunks to `<final>.part`, flushing after each; finish() drains, writes END and renames the .part to its final name.
// If the worker falls behind by more than 256 MiB of queued input, or a write fails, recording stops (failed() =
// true, the .part keeps what was written) and put_* become no-ops: the game never waits for the disk.
class Recorder {
 public:
  Recorder();
  ~Recorder();                 // finish(false) if still open
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  // `final_path` ends in ".blt2rep"; the file is written as final_path + ".part". false + error if it cannot open.
  bool start(const std::string& final_path, const ReplayHeader& header, std::string* error = nullptr);
  void put_seed(const SeedPoint& at, std::vector<SeedBlob> blobs);   // moved in: no copy of a 19 MiB state
  void put_tick(const ReplayTick& t);
  void put_mark(const ReplayMark& m);
  // [REPLAY-FMT] a SEAT chunk at this point of the file (after the ticks put so far); entries are validated (aid and slot
  // 0..7, distinct aids, names cut to kMaxSeatName at a UTF-8 boundary); an empty list is ignored. Same thread as put_tick.
  void put_seats(std::vector<SeatEntry> seats);
  // [DURUM-TEKRAR] a round point at the round_start mark (at.ds_epoch, at.next_n - 1): the blobs "melonds_state" (raw),
  // "layerc_session", "meta", moved in. The worker encodes it as a patch against its base (the last seed for every
  // kPointSeedEvery-th point of the seed's chain, else the previous point) and writes it as RPNT chunks. A point before
  // any seed, one that is not after the last point, or whose patch is larger than kMaxPointDelta is not written (counted).
  // The worker keeps the previous point's raw state (one console state) and the last seed's compressed chunk.
  void put_point(const SeedPoint& at, std::vector<SeedBlob> blobs);
  // [3.6 G-ONE-CIKAN] the seats (bit = DS aid) heard talking from now on: a TALK entry keyed by the last tick put (none
  // before the first tick; an unchanged mask writes nothing). Batched with the ticks (a TALK chunk follows each TICK chunk
  // that has entries) so the file order stays time order and no extra TICK chunk is cut. Same thread as put_tick.
  void put_talk(uint8_t mask);
  uint64_t talk_marks() const;   // TALK entries accepted
  // [3.6 G-ONE-CIKAN-2] highlight primitives (HLEV, rev 6), batched like TALK (an HLEV chunk follows the TICK chunk it falls
  // after); entries are validated (what 0..7, seats -1..7, keys not before the last one put). Same thread as put_tick.
  void put_hl(const std::vector<HlPrim>& v);
  uint64_t hl_prims() const;      // HLEV entries accepted
  struct PointStats {
    uint64_t written = 0, dropped = 0, bytes = 0;     // points written, not written, RPNT bytes on disk
    uint64_t seed_based = 0, chain = 0;
    uint64_t delta_max = 0;
    double encode_ms_max = 0;
  };
  PointStats point_stats() const;   // any thread
  // Drains the queue, writes END, closes and renames. Returns false (and keeps the .part) on any write error.
  bool finish(bool clean, std::string* error = nullptr);

  bool recording() const;      // started and not finished
  bool failed() const;
  uint64_t ticks() const;      // put_tick calls accepted
  uint64_t bytes_written() const;   // compressed bytes on disk so far (worker side)
  std::string part_path() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

// ── Reader: playback ──────────────────────────────────────────────────────────────────────────────────────────
// open() validates the whole file once (every chunk's length bounds, zstd frame, CRC32, record syntax, tick order) and
// keeps an index; data is decompressed again on demand. A chunk that fails ends the file there: everything before
// it plays (partial()). Unknown chunk types are skipped.
// NoChunks: the header reads but no SEED does (nothing to play from).
enum class OpenError : uint8_t { None, NotFound, NotReplay, FutureFormat, BadHeader, NoChunks };

class Reader {
 public:
  Reader();
  ~Reader();
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;

  bool open(const std::string& path, OpenError* err = nullptr, std::string* detail = nullptr);
  // The same on a buffer (tests and tools).
  bool open_bytes(std::vector<uint8_t> bytes, OpenError* err = nullptr, std::string* detail = nullptr);
  const ReplayHeader& header() const;
  bool partial() const;                    // no END chunk, a truncated tail or a damaged chunk
  const ReplayEnd* end() const;            // nullptr without END
  uint64_t valid_bytes() const;            // the file up to the end of the last good chunk

  const std::vector<SeedPoint>& seeds() const;            // file order = time order
  // The blobs of seed k (decompressed and CRC-checked again). false if the chunk no longer reads.
  bool load_seed(size_t k, std::vector<SeedBlob>* out) const;
  const std::vector<ReplayMark>& marks() const;
  uint64_t tick_count() const;             // TICK records in the good part
  // [REPLAY-FMT] the SEAT chunks in file order, and the seat map they add up to (see SeatMap) merged with the header
  // players' aids (an older file: both empty)
  const std::vector<SeatMap>& seat_maps() const;
  std::vector<SeatEntry> seats() const;    // by aid, ascending
  // [REPLAY-FMT] what open() decompressed: SEED chunks and raw bytes of every chunk (the work "Oynat" waits for)
  uint32_t open_seed_chunks() const;
  uint64_t open_raw_bytes() const;

  // [DURUM-TEKRAR] the round points of the good part (sorted by key; a point whose RPNT pieces are not complete and
  // consistent, or whose mark is past the last tick, is left out), and the decoded point k: the blobs "melonds_state" (the
  // raw state), "layerc_session", "meta". load_point decodes at most kPointSeedEvery patches from the seed (fewer when the
  // last decoded state is on the chain: it is kept, one console state). false + *why when the chain does not decode.
  const std::vector<PointInfo>& points() const;
  bool load_point(size_t k, std::vector<SeedBlob>* out, std::string* why = nullptr) const;
  struct PointLoad {
    uint32_t patches = 0;      // patches applied by the last load_point
    bool from_cache = false;   // it started from the kept state
    double ms = 0;             // its wall time (decompress + patches)
  };
  PointLoad last_point_load() const;
  uint32_t points_refused() const;   // RPNT points left out at open
  // [3.6 G-ONE-CIKAN, rev 5] the voice activity markers of the good part, in file order (keys non-decreasing); a TALK chunk
  // that does not decode is left out (counted), never the file: markers are optional and outside the simulation
  const std::vector<TalkMark>& talk() const;
  uint32_t talk_refused() const;
  // [3.6 G-ONE-CIKAN-2, rev 6] the highlight primitives of the good part (file order, keys non-decreasing); an HLEV chunk that does
  // not decode is left out (counted) and the list is then incomplete (highlights_complete() false: the player feeds it again)
  const std::vector<HlPrim>& highlights() const;
  uint32_t highlights_refused() const;

  // Sequential ticks. seek(seed k) positions next() at the first tick with (ds_epoch, n) >= (epoch, next_n).
  bool next(ReplayTick* out);
  void rewind();
  bool seek_to_seed(size_t k);
  bool seek(uint32_t ds_epoch, uint32_t n);   // first tick >= (ds_epoch, n); false if none

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

}  // namespace blt2::replay
