// app20/app/replay/replay_io.h -- [v22-replay] the session's replay seams (session_api.h ReplaySink / ReplaySource) over
// the .blt2rep Recorder and Reader (docs/V22_REPLAY_WIRE.md). app/ creates one per match and hands it to the session in
// SessionConfig; both live on the main thread (the session runs there too).
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "app/replay/highlight_list.h"
#include "app/replay/replay_index.h"
#include "app/replay/replay_seam.h"
#include "session/session_api.h"

namespace blt2::replay {

// Recording. The Recorder starts at identity(), the session's first call: the header needs the build and class identity
// and the engine of the session that records. app/ calls finish() once the session is gone.
class RecorderSink final : public session::ReplaySink {
 public:
  RecorderSink(std::string final_path, ReplayHeader header);
  ~RecorderSink() override;

  void identity(const std::string& static_id, const std::string& class_id, const std::string& engine) override;
  void sim_identity(const std::string& sim_static, const std::string& sim_class) override;   // [REPLAY-SIMID]
  void seed(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) override;
  void set(const session::ReplaySet& s) override;
  void mark(const session::ReplayMark& m) override;
  void point(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) override;   // [DURUM-TEKRAR]
  Recorder::PointStats point_stats() const { return rec_.point_stats(); }

  // END + rename to the final name. clean = the match ended normally. False (the .part stays) on an error or when
  // nothing was recorded (no seed: the file is deleted, there is nothing to play).
  bool finish(bool clean, std::string* error = nullptr);
  // [REPLAY-FMT] NS-1 / KARNE-4: the room's seat map as the lobby reports it (aid, slot, name of each seated member). Any
  // thread (app/ calls it from the lobby's room updates while the session records on its own thread): it is kept here
  // and written as a SEAT chunk by the session's thread at its next set (so its place in the file follows the ticks),
  // and only when it differs from the last one written.
  void seats(std::vector<SeatEntry> v);
  // [3.6 G-ONE-CIKAN] voice activity markers (format_rev 5): the lobby slots heard talking now (bit = slot; app/ passes the
  // voice engine's seats with voice arriving + this device's own transmission, without the seats this player muted). Any
  // thread; the session's thread maps the slots to DS aids by the last SEAT map written and puts a TALK entry at its next
  // set when the aids changed. Only who and when: no audio.
  void talk(uint8_t slot_mask);
  uint64_t talk_marks() const { return rec_.talk_marks(); }
  // [3.6 G-ONE-CIKAN-2] the Maç Karnesi after a session step (app/ calls it from one thread, with the card the host read): the live
  // highlight detector's new primitives are written as HLEV entries (format_rev 6) by the session's thread at its next set, keyed
  // by the last set put. The player builds «Öne çıkan anlar» from them at open. Read only: the card is a copy.
  void karne(const UiKarne& k);
  uint64_t hl_prims() const { return rec_.hl_prims(); }
  bool started() const { return started_; }
  bool failed() const { return start_failed_ || rec_.failed(); }
  bool has_seed() const { return seeds_ > 0; }
  uint64_t ticks() const { return rec_.ticks(); }
  const std::string& path() const { return path_; }
  const std::string& error() const { return error_; }

 private:
  Recorder rec_;
  std::string path_;
  ReplayHeader header_;
  bool started_ = false, start_failed_ = false, finished_ = false;
  int seeds_ = 0;
  std::string error_;
  // [REPLAY-FMT] the seat map handed in by app/ and not written yet; the last one written (session thread only)
  void flush_seats();
  std::mutex seats_mu_;
  std::vector<SeatEntry> seats_pending_;
  std::atomic<bool> seats_dirty_{false};
  std::vector<SeatEntry> seats_written_;
  void flush_talk();                    // [G-ONE-CIKAN] session thread
  std::atomic<uint8_t> talk_slots_{0};
  // [G-ONE-CIKAN-2] the live detector (karne()'s thread), its primitives not written yet, the last set put (session thread)
  void flush_hl();
  hl::Detector live_;
  bool live_on_ = false;
  uint32_t live_tracker_ = 0;
  std::mutex hl_mu_;
  std::vector<HlPrim> hl_pending_;
  std::atomic<bool> hl_dirty_{false};
  std::atomic<uint64_t> last_key_{0};
  std::atomic<bool> have_tick_{false};
};

// Playback. open() validates the file (Reader::open); the UI's controls go in through controls(), the session's progress
// comes back through progress().
// [v22-replay, PLAN §8.1 ruling 59] no seal: a replay plays on any install whose build identity matches (app/ checks the
// header); the file is checked by its CRCs (Reader), the session checks the console state's scheduler after every load
// and the codec rules of every set. A "seal" blob of a V1 file is dropped. error() says why a load failed.
class ReaderSource final : public session::ReplaySource {
 public:
  bool open(const std::string& path, std::string* error = nullptr);
  std::string error() const override { return error_; }

  const std::vector<session::ReplaySeedPoint>& seeds() const override { return seeds_; }
  const std::vector<session::ReplayMark>& marks() const override { return marks_; }
  // [G-ONE-CIKAN] the file's voice activity markers (format_rev 5; empty for an older file), keyed by set like the marks
  const std::vector<TalkMark>& talk() const { return reader_.talk(); }
  // [G-ONE-CIKAN-2] the live match's highlight primitives (format_rev 6, HLEV) and whether they are the whole list (a rev-6 file
  // whose HLEV chunks all decoded and that ended cleanly; an older file, a damaged chunk or a cut file: the player feeds the list while
  // it plays)
  const std::vector<HlPrim>& highlights() const { return reader_.highlights(); }
  bool highlights_complete() const { return reader_.header().format_rev >= 6 && reader_.highlights_refused() == 0 && !reader_.partial(); }
  bool load_seed(size_t k, std::vector<session::ReplayBlob>* blobs) override;
  bool next(session::ReplaySet* s) override;
  bool input_stream() const override { return reader_.header().room_kind == "single"; }   // [REPLAY-SP]
  session::ReplayControls controls() const override { return ctl_; }
  void report(const session::ReplayProgress& p) override { prog_ = p; }

  session::ReplayControls& controls_mut() { return ctl_; }
  const session::ReplayProgress& progress() const { return prog_; }
  const ReplayHeader& header() const { return reader_.header(); }
  const ReplayEnd* end() const { return reader_.end(); }
  bool partial() const { return reader_.partial(); }
  int rounds() const;          // END rounds, else the round_start marks
  std::vector<SeatEntry> seats() const { return reader_.seats(); }   // [REPLAY-FMT] by aid; empty = an older file
  const std::vector<SeatMap>& seat_maps() const { return reader_.seat_maps(); }   // [3.7 Z-FILM] who held a seat from which set on
  uint32_t open_seed_chunks() const { return reader_.open_seed_chunks(); }
  uint64_t open_raw_bytes() const { return reader_.open_raw_bytes(); }
  uint32_t total_ms() const;   // END duration, else the last tick's frame since the first seed
  const std::string& path() const { return path_; }

  // [REPLAY-IDX] the round index for this playback: app/ turns it on for a room / Party file of format_rev 2 (never a
  // rev 1 file, which jumps to its round seeds, and never a single-player stream). `content` = replay_content_id(path),
  // `ident` the running build (its engine is set by the session's index_begin), `replay_size` the file's size.
  void enable_index(std::shared_ptr<RoundIndex> idx, std::string content, IndexIdent ident, uint64_t replay_size);
  bool index_enabled() const { return bool(idx_); }
  bool index_begin(const std::string& engine) override;
  bool index_wants(const session::ReplayMark& at) const override;
  void index_store(const session::ReplayMark& at, int round, std::vector<session::ReplayBlob> blobs) override;
  bool index_load(const session::ReplayMark& at, std::vector<session::ReplayBlob>* blobs) override;
  void index_seek(const session::ReplayMark& at) override;
  void index_drop(const session::ReplayMark& at) override;
  // what this playback did with the index (the app's replay_end event; any thread)
  struct IndexCounters {
    uint64_t hits = 0, misses = 0, bad = 0, stores = 0, drops = 0;
    std::string last_bad;
    // [DURUM-TEKRAR] the file's round points: loads served from them, refused (a chain that does not decode, or a point
    // the session refused: never offered again in this playback), the most patches and the longest decode of one load
    uint64_t point_hits = 0, point_bad = 0;
    uint32_t point_patches_max = 0;
    double point_ms_max = 0, point_ms_last = 0;
    std::string point_last_bad;
  };
  // [DURUM-TEKRAR] the file has round points (format_rev 4): jumps load them, both ways
  size_t point_count() const { return reader_.points().size(); }
  IndexCounters index_counters() const;

 private:
  bool point_index(const session::ReplayMark& at, size_t* k) const;   // [DURUM-TEKRAR] the file's point at this mark
  std::vector<bool> point_refused_;                                     // [DURUM-TEKRAR] by point index
  bool points_on_ = false;
  std::shared_ptr<RoundIndex> idx_;
  std::string idx_content_;
  IndexIdent idx_ident_;
  uint64_t idx_replay_size_ = 0;
  mutable std::mutex idx_mu_;
  IndexCounters idx_cnt_;

  Reader reader_;
  std::string path_;
  std::vector<session::ReplaySeedPoint> seeds_;
  std::vector<session::ReplayMark> marks_;
  session::ReplayControls ctl_;
  session::ReplayProgress prog_;
  uint32_t last_frame_ = 0;
  std::string error_;
};

}  // namespace blt2::replay
