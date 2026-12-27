// app20/app/replay/highlight_list.h -- [3.6 G-ONE-CIKAN-2] the «Öne çıkan anlar» list of one playback (docs/v36/G-ONE-CIKAN-2.md).
//
// Plain C++17 over app/replay/highlights.h (the detectors, talk peaks and ranking of part 1). One List per playback, owned by the
// app (app_state.cpp); every platform's player uses it as is. Where its inputs come from:
//   * a device recording of format_rev 6: the detector's primitive log written while the match was live (HLEV chunks,
//     replay_format.h): set_stored() at open, the list is COMPLETE before the first frame plays (nothing is fed);
//   * any other recording (a rev 2-5 device file, a server replay): feed() after every playback step with the card and the
//     playback's position; the list grows while the file plays, with what was played so far. A playback that jumps (a
//     round point, «Önceki tur», a highlight row) starts a new SEGMENT: its first reads only set the counts (a jump is not
//     an event), and a stretch already fed is never counted twice (the covered stretches are kept);
//   * the voice activity markers (TALK chunks / the server's `.b5t`) and the round starts (the file's round_start marks, a
//     server replay's `.b5p` points, or the rounds the playback reports) at open.
// The rows are the clips in the match's order ([3.7 P-ANLAR]; at most kMaxRowsComplete) with the round they fall in by the
// RECORDING's round count (the player's own "Tur k" counter), the seconds into that round, the event kinds, the seats and whether talk
// marks them. A row's jump target is its start key. Read-only: nothing here changes a session, the tally or a recording.
// [3.7 P-ANALIZ] (ruling 375, H-426 option A) a row is always a game event: talk alone makes no row; talk around an event gives its
// star and talkers (analysis.h rank_events). A complete list also comes from «Analiz» (the whole file played headless: set_stored with
// its primitives, the rounds it saw when the file gives none).
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "app/replay/highlights.h"
#include "app/replay/moments.h"   // [3.7 P-VIDEO1] Who

namespace blt2::replay::hl {

struct Row {
  Key start, end;           // the clip (start = the jump target)
  int round = 0;            // 1-based, by the recording's round starts (0 = before the first)
  uint32_t at_s = 0;        // seconds from that round's start to the clip's start
  std::vector<Kind> kinds;  // distinct event kinds, time order
  std::vector<int> counts;  // [3.7 P-ANLAR] per kind: deaths / kills / steals; a kick duel: the bomb's kicks
  uint8_t seats = 0;        // bit = DS aid (the seat the replay shows)
  bool talk = false;        // [3.7 P-ANLAR] a lot of talk around one of its events (analysis.h TalkAround::big): the talk icon
  double score = 0;
  bool star = false;        // [3.7 P-ANLAR] a big event: by itself, or by the talk around it (analysis.h rank_events)
  uint8_t talkers = 0;      // [3.7 P-ANALIZ] who was heard around it (bit = DS aid; apart from `seats`)
  std::vector<moments::Who> who;   // [3.7 P-VIDEO1] per event of the clip, time order: who did it to whom (the video's captions)
  // [3.7 P-OZET] the decisive moment of the clip and the seats the «Maç özeti» zooms on there (decisive_of; bit = DS aid)
  Key at;
  uint8_t focus = 0;
  std::vector<Event> events;   // keep sub-event timing and distinct roles for summary editing
};

// [3.7 P-OZET] the decisive moment of the events `of` (indices into `ev`): the last change of the best-scored one (a tie: the later one), and
// the seats the «Maç özeti» zooms on there: who did it and to whom (moments::who_of). False: no event.
bool decisive_of(const std::vector<Event>& ev, const std::vector<int>& of, Key* at, uint8_t* focus);

class List {
 public:
  // ---- inputs at open ----
  void set_stored(std::vector<PrimEv> prims);         // a complete list: feed() does nothing from now on
  void set_talk(std::vector<TalkMark> marks);         // keys non-decreasing
  // the recording's round starts (sorted; round k = keys[k-1]); [3.7 P-CILA4] `more` = only the first ones: the playback adds the rest
  void set_round_starts(std::vector<Key> keys, bool more = false);
  bool complete() const { return complete_; }
  // ---- feeding during playback ----
  // After every step: the card, the playback's last consumed set, its state-load counter (a change = a jump: new segment) and
  // the round the player shows (round starts it reports are learned when none were given at open).
  void feed(const UiKarne& k, const Key& at, uint32_t loads, int round);
  // ---- the rows ----
  // Recomputed when an input changed, at most every `min_gap_s` seconds while feeding (the ranking is < 1 ms; `now_s` any clock).
  const std::vector<Row>& rows(double now_s, double min_gap_s = 0.5);
  uint64_t version() const { return version_; }      // a new value = the rows changed
  // facts for the app's events and the gates
  size_t prims() const { return prims_.size(); }
  size_t talk_marks() const { return talk_.size(); }
  size_t round_starts() const { return round_keys_.size(); }
  uint64_t fed() const { return fed_; }
  uint64_t segments() const { return segments_; }
  uint64_t skipped() const { return skipped_; }       // primitives of a stretch already covered (not counted twice)
  // the round of a key by the round starts (1-based, 0 before the first) and the key where it starts
  int round_of(const Key& k, Key* start = nullptr) const;
  // [3.7 P-ANALIZ] the primitive log (key order) and the round starts, for the analysis job's result
  const std::vector<PrimEv>& prim_log() const { return prims_; }
  const std::vector<Key>& round_keys() const { return round_keys_; }

 private:
  void end_segment();
  bool covered(const Key& k) const;   // inside a stretch fed before the running segment
  void add_prim(PrimEv e);
  void recompute();
  bool complete_ = false;
  std::vector<PrimEv> prims_;          // key order
  std::vector<TalkMark> talk_;
  std::vector<Key> round_keys_;
  bool rounds_given_ = false;
  // the running segment
  Detector seg_;
  bool seg_on_ = false;
  Key seg_first_, seg_last_;
  uint32_t seg_loads_ = 0, seg_tracker_ = 0;
  int seg_settle_ = 0;                 // reads left that only set the counts
  int seg_round_ = 0;
  std::vector<std::pair<Key, Key>> covered_;   // stretches of finished segments (merged, sorted)
  Key max_key_;
  // the rows
  std::vector<Row> rows_;
  bool dirty_ = true;
  double last_s_ = -1e18;
  uint64_t version_ = 0, fed_ = 0, segments_ = 0, skipped_ = 0;
};

// a stored primitive (HLEV, replay_seam.h HlPrim) <-> the detector's (no game / round: the player numbers rounds by the
// recording's round starts)
HlPrim to_stored(const PrimEv& e);
PrimEv from_stored(const HlPrim& s);

}  // namespace blt2::replay::hl
