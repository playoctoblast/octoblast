// app20/app/replay/moments.h -- [3.7 P-VIDEO1] a video of the «Öne çıkan anlar» moments the player marked (docs/v37/P-VIDEO1.md).
//
// Pure logic, no session and no drawing; every part is made to be used again by an automatic «Maç özeti»:
//   * the marks of a replay: which rows of its complete list the player marked. A mark is the moment's own window (its start and end
//     set), never a row number: a new analysis that finds the moment again keeps the mark, one that does not drops it (resolve()).
//     They live in a file of their own, <data>/replay_marks/<content>.txt (content = the replay file's SHA-256), so the replay file is
//     never written and a copy of it has the same marks.
//   * moments -> segments: the marked windows in the match's order; windows that overlap, touch, or leave less than kJoinGap between them
//     become one segment, so no second is shown twice and no cut skips a blink.
//   * the caption texts of a moment ("Tur 3 · Çoklu öldürme", "Ali → Veli, Can").
//   * Reel: what the job asks of the session (the jump to the next segment) and which of its frames go to the encoder.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "app/replay/analysis.h"
#include "app/replay/highlights.h"
#include "session/session_api.h"
#include "ui/ui_input.h"

namespace blt2::replay::moments {

using hl::Key;

// ── marks ──────────────────────────────────────────────────────────────────────────────────────────────────────────
struct Span {   // a moment's window: start < end, one DataSharing session
  Key start, end;
};
inline bool span_ok(const Span& s) { return s.start.epoch == s.end.epoch && s.start.n < s.end.n; }
// the same moment: the windows share at least half of the shorter one. `any_epoch`: a stored server replay has one session whose number
// a rebuild may name differently, only the set numbers count
bool same_moment(const Span& a, const Span& b, bool any_epoch);
// per row of the list: is it marked. `kept` gets the marks that found their row, with the row's own window (one per row, list order)
std::vector<bool> resolve(const std::vector<Span>& marks, const std::vector<Span>& rows, bool any_epoch, std::vector<Span>* kept);

constexpr int kMarksVersion = 1;
constexpr size_t kMarksMax = 100;        // the list has no more rows (analysis.h kMaxRowsComplete)
struct Marks {
  uint64_t replay_size = 0;              // of the replay file (prune: a file of no listed size is stale)
  std::vector<Span> spans;
};
std::string marks_encode(const Marks& m);
bool marks_decode(const std::string& text, Marks* m);   // strict: another version, a damaged or cut file = false
std::string marks_path(const std::string& dir, const std::string& content);   // "" for a content that is not 64 lower-case hex
// writes <content>.txt.tmp and renames it; no marks = the file goes away
bool marks_save(const std::string& dir, const std::string& content, const Marks& m, std::string* why);
bool marks_load(const std::string& dir, const std::string& content, uint64_t replay_size, Marks* m);
bool marks_drop(const std::string& dir, const std::string& content);
int marks_prune(const std::string& dir, const std::vector<uint64_t>& replay_sizes);   // also stray .tmp files; how many files went

// ── segments ───────────────────────────────────────────────────────────────────────────────────────────────────────
constexpr uint32_t kJoinGap = hl::sets_of(1.0);      // less than this between two windows: shown through, no cut
// when a segment is cut off before its last set (an odd file that shows frames and takes no sets). In a busy fight the game takes a set only
// every second frame (21 % more frames than sets in a real 13 s moment), so the limit must stay far above that
constexpr uint32_t kFramesPerSet = 3;
constexpr uint32_t kFrameMargin = hl::sets_of(3.0);
struct Segment {
  Key from, to;                   // frames of the sets (from, to]
  std::vector<size_t> moments;    // the indices given, by start
  uint32_t sets() const { return to.n - from.n; }
};
// in the match's order, whatever the order given; a window that is no window is left out. `end` (n = 0: unknown): the match's last set
std::vector<Segment> segments(const std::vector<Span>& moments, const Key& end = Key{});
uint64_t total_sets(const std::vector<Segment>& s);
// [3.7 P-CILA3] with the analysis' clock (analysis.h) the length the video really has, without one the length of its sets
uint32_t total_ms(const std::vector<Segment>& s, const std::vector<hl::ClockMark>& clock = {}, bool any_epoch = false);

// ── captions ───────────────────────────────────────────────────────────────────────────────────────────────────────
struct Who {               // one event of a moment: who did it to whom (bits = seats)
  uint8_t actors = 0, victims = 0;   // victims 0: nobody was hit (a steal and exit, a double death): the names alone
  bool operator==(const Who& o) const { return actors == o.actors && victims == o.victims; }
};
Who who_of(const hl::Event& e);
// "Ali → Veli, Can"; more events of the moment after " · "; a seat without a name is "P3". An event that says nothing new is left out
std::string who_text(const std::vector<Who>& who, const std::array<std::string, kMaxPlayers>& names);
std::string title_text(Lang lang, int round, const std::string& label);   // "Tur 3 · Çoklu öldürme"

constexpr uint32_t kCaptionSets = hl::sets_of(4.0);      // how long a caption stays
constexpr uint32_t kCaptionFade = hl::sets_of(0.25);     // in and out, inside that time
constexpr uint32_t kCaptionMin = hl::sets_of(2.0);       // a caption is read at least this long before the next one of the segment takes over
struct CaptionTime {
  uint32_t from = 0, to = 0;       // frames of the segment (0 = its first), [from, to)
};
// when the captions of a segment's moments are up, `starts` = the moments' first sets, the segment's own start first (rising)
std::vector<CaptionTime> caption_times(const Segment& s, const std::vector<uint32_t>& starts);
float caption_alpha(const CaptionTime& t, uint32_t frame);   // 0 outside
// [3.7 P-CILA3, H-442 9] where the picture that shows set `n` stands in those times: they are counted in sets, and in a busy fight a set
// lasts two pictures (counting pictures there brought a joined moment's caption up before its moment)
inline uint32_t caption_place(const Segment& s, uint32_t n) { return n > s.from.n ? n - s.from.n - 1 : 0; }

// the video's name: the replay's stem + "-secmeler.mp4" (clip_window.h file_name_ok)
std::string file_name(const std::string& replay_stem);

// ── the job's gate ─────────────────────────────────────────────────────────────────────────────────────────────────
// One video = the segments one after another over one playback (a device recording: the session's jump; a server replay: the jump
// forward, or a new view from a round point, which the job opens: restarted()). controls() is the session's ReplaySource::controls() /
// the link's, after_step() is called after every step, capturing() says whether the NEXT step's frames are encoded.
class Reel {
 public:
  // `any_epoch` as same_moment
  Reel(std::vector<Segment> segs, bool any_epoch) : s_(std::move(segs)), any_(any_epoch) {}
  session::ReplayControls controls();
  void after_step(const session::ReplayProgress& p, uint64_t encoded_in_segment);
  void restarted();                                  // a new view was opened for the current segment
  size_t index() const { return i_; }                // the segment being sought or captured
  bool capturing() const { return on_; }
  bool done() const { return i_ >= s_.size(); }
  bool just_finished() const { return finished_; }   // the last after_step() ended a segment (or the file)
  bool ended_early() const { return ended_; }        // the file ended before the last segment did
  const Segment& segment(size_t i) const { return s_[i]; }
  size_t size() const { return s_.size(); }

 private:
  bool before(const Key& a, const Key& b) const { return any_ ? a.n < b.n : hl::key_less(a, b); }
  std::vector<Segment> s_;
  bool any_ = false;
  size_t i_ = 0;
  bool asked_ = false;       // the session's first look at the counter went by
  bool delivered_ = false;   // it saw the jump of segment i_
  uint32_t count_ = 0;       // the jump counter
  bool on_ = false, finished_ = false, ended_ = false;
};

}  // namespace blt2::replay::moments
