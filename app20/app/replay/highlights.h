// app20/app/replay/highlights.h -- [3.6 G-ONE-CIKAN] highlight moments of a match recording ("Öne çıkan anlar", part 1:
// detectors, talk peaks, the ranked list; docs/v36/G-ONE-CIKAN-1.md). No UI here: part 2 shows the list in the replay player.
//
// Plain C++17 + ui/ui_input.h (UiKarne): app_tests, the desktop host's scan hook and, later, the replay player use it as is.
//
// Inputs, both keyed by the recording's set number (ds_epoch, n) -- the key the replay player's round points and jumps use:
//   * the Maç Karnesi tally after every game tick of a playback (session/karne_ram.*, read through EngineSession::read_karne):
//     the detector never reads emulated RAM itself, it only differences the card's own counters (kills_on, deaths, kick /
//     throw kills, key steals, goals), so every count it reports IS the card's count (team kills are not kills: OLM-5, the
//     tally already leaves them out of kills_on). It never changes the tally (a copy of the view goes in).
//   * the voice activity markers (device recordings: TALK chunks, format_rev 5; server recordings: the `.b5t` beside the
//     `.b5r`): which seats were heard talking from which set on. Only who and when, never audio.
//
// Events (each with its set key, round and seats; windows in sets, one set per DS frame = 59.8261 per second). [3.7 P-ANLAR] the
// owner's list of 17 Dec 2026 (rulings 386-388; docs/v37/P-ANLAR.md): an event is a big one (a star) by what it is; talk around it
// (app/replay/analysis.h) only lifts the starless ones. All windows lie inside one round.
//   1  multi_kill        ★ one killer credited with >= 2 victims, each within kMultiKillGap (0.5 s) of the previous
//   2  triple_death      ★ >= 3 seats die within kDeathWindow (1 s), whatever the cause
//   3  streak            ★ one seat's kills >= kStreakKills (3), each within kStreakGap (8 s) of the previous, no death in between
//   4  kick_kill         ★ a kill whose bomb the seat had kicked (the card's Tekme kombosu credit; one death is enough)
//   5  throw_kill        ★ the same for a thrown bomb (Fırlatma kombosu)
//   6  steal_exit_last   ★ the thief himself goes through the exit within kExitLast (2 s) of his steal
//   7  double_death        2 seats die within kDeathWindow
//   8  steal_exit          the thief himself goes through the exit 2 to 5 s (kExitMax) after his steal
//   9  key_scramble        >= kScrambleSteals (6) key steals, each within kScrambleGap (3 s) of the previous: one event
//   10 kick_duel         ★ one bomb kicked by >= 2 different seats kills somebody (count = its kicks)
//   11 mutual_kill       ★ two seats kill each other within kMutualWindow (3 s)
//   12 take_along        ★ a seat dies by its own bomb and kills somebody within kAlongWindow (1 s) before or after it ([3.7 P-TELEFON]
//                          ruling 431: the order does not matter)
//   13 thief_killed      ★ a seat kills the key's thief within kThiefWindow (3 s) of his steal
//   14 mixed_combo       ★ one bomb thrown by a seat and kicked by another kills somebody
//   15 last_standing       kLastDeaths (7) seats die in one round
//   16 freeloader        ★ [3.7 P-VIDEO2] (ruling 391, «Beleşçi») a seat gets the key for the first time in the round, stolen or picked up,
//                          keeps it and goes through the exit itself within kFreeWindow (1.5 s)
//   17 unlucky           ★ [3.7 P-OZET3] (rulings 409, 410, «Bahtsız») the key's holder dies at most kDoorReach (4) tiles from the exit and nobody
//                          else alive was nearer to it during the second before (analysis.h DoorWatch: «Analiz» only, a live match's own log has none)
// A goal counts once, for the last thief before it when he is the one at the exit; a freeloader's goal is that and no steal_exit*. A kick_duel / mixed_combo replaces the kick_kill
// and throw_kill of the same death. Killing a team mate is no kill (OLM-5), as on the card.
// Talk peaks: the per-set number of seats talking, smoothed over kTalkSmooth (5 s); a peak = a local maximum of the smoothed
// count of at least kTalkPeakMin (0.6 seats on average) with >= 2 seats talking at once somewhere in its window; stretches
// closer than kTalkPeakSep (15 s) merged while the merged stretch stays within kTalkPeakSpan (20 s), so steady chatter does
// not chain into one peak. Clip of a peak: from kTalkLead (10 s, the owner's "about 10 s before") before the peak's maximum to
// kClipTail (3 s) after the stretch ends, at most kTalkTail (5 s) after the maximum. Clip of events without talk: kEventLead
// (5 s) before the first event to 3 s after the last. A talk peak whose lead window holds events gives ONE clip with both,
// which scores highest (owner: "a talk peak together with a game event ranks highest"). Overlapping clips merge while the
// merged clip stays within kClipMax (30 s).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "app/replay/replay_seam.h"
#include "ui/ui_input.h"

namespace blt2::replay::hl {

constexpr double kSetsPerSecond = 59.8261;
constexpr uint32_t sets_of(double seconds) { return uint32_t(seconds * kSetsPerSecond + 0.5); }

constexpr uint32_t kDeathWindow = sets_of(1.0);   // [3.7 P-ANLAR] 2 / 3 deaths, first to last
constexpr uint32_t kMultiKillGap = sets_of(0.5);
constexpr uint32_t kComboGap = sets_of(0.5);
constexpr uint32_t kStreakGap = sets_of(8.0);
constexpr int kStreakKills = 3;
constexpr uint32_t kExitLast = sets_of(2.0);      // [3.7 P-ANLAR] the thief's own exit: a last-moment one (★) ...
constexpr uint32_t kExitMax = sets_of(5.0);       // ... or a plain one
constexpr uint32_t kScrambleGap = sets_of(3.0);
constexpr int kScrambleSteals = 6;
constexpr uint32_t kMutualWindow = sets_of(3.0);
constexpr uint32_t kAlongWindow = sets_of(1.0);
constexpr uint32_t kThiefWindow = sets_of(3.0);
constexpr int kLastDeaths = 7;
constexpr uint32_t kFreeWindow = sets_of(1.5);    // [3.7 P-VIDEO2] the first key of the round to the exit
constexpr uint32_t kKeyRoundTicks = 120;          // ... a round first read later than this (game ticks) says nothing about who had the key before
constexpr uint32_t kTalkSmooth = sets_of(5.0);
constexpr double kTalkPeakMin = 0.6;
constexpr uint32_t kTalkPeakSep = sets_of(15.0);
constexpr uint32_t kTalkPeakSpan = sets_of(20.0);
constexpr uint32_t kTalkTail = sets_of(5.0);
constexpr uint32_t kClipMax = sets_of(30.0);
constexpr uint32_t kTalkLead = sets_of(10.0);
constexpr uint32_t kEventLead = sets_of(5.0);
constexpr uint32_t kClipTail = sets_of(3.0);
constexpr uint32_t kTalkEventReach = sets_of(12.0);   // events this far before a peak's maximum (up to its clip end) belong to its clip
constexpr uint32_t kTalkSetsMax = 50u * 3600u * 60u;   // [3.7 R-TEKRAR] talk_peaks scans at most ~50 h of sets in all
constexpr size_t kMaxEvents = 1u << 16;
constexpr size_t kMaxClips = 20;

// a position in the recording
struct Key {
  uint32_t epoch = 0;
  uint32_t n = 0;
};
inline bool key_less(const Key& a, const Key& b) { return a.epoch != b.epoch ? a.epoch < b.epoch : a.n < b.n; }

// the numbers go to the UI only (UiHighlight::kinds); nothing on disk holds them
enum class Kind : uint8_t {
  DoubleDeath, MultiKill, Streak, KickKill, ThrowKill, StealExit, StealExitLast, TripleDeath, KeyScramble, KickDuel, MutualKill, TakeAlong,
  ThiefKilled, MixedCombo, LastStanding, Freeloader, Unlucky
};
const char* kind_name(Kind k);
bool kind_starred(Kind k);   // a big event by itself (the owner's list)

// one primitive change of the card (the detector's raw log). The numbers are on disk (HLEV, .hla): only ever add at the end.
// [3.7 P-ANLAR] BombKick / BombThrow: what happened to the bomb that killed `other`, one entry per kick / throw in their order, all at
// the death's key; only for a bomb with two or more of them (UiKarne::bomb_kills)
// [3.7 P-VIDEO2] KeyTake: a seat has the key and had not before (stolen or picked up; UiKarne::key_holders), every time; only for a round
// read from its start
enum class Prim : uint8_t { Kill, Death, KickKill, ThrowKill, Steal, Goal, BombKick, BombThrow, KeyTake, DoorDeath };
// DoorDeath is analysis-only. Live HLEV ends at KeyTake.
constexpr Prim kAnalysisPrimLast = Prim::DoorDeath;
constexpr Prim kPrimLast = Prim::KeyTake;
struct PrimEv {
  Prim what = Prim::Kill;
  Key at;
  uint32_t game = 0;
  int round = 0;          // 1-based round of the game (0 = outside a round)
  int8_t seat = -1;       // Kill / KickKill / ThrowKill: the credited seat; Death: the victim; Steal / Goal: the seat
  int8_t other = -1;      // Kill: the victim; Death: the killer (death_killer; -1 none, the seat itself = own bomb);
                          // BombKick / BombThrow: the victim (`seat` = who kicked / threw)
                          // KeyTake: -1; the seat itself = it had the key already when the round was first read
};

struct Event {
  Kind kind = Kind::DoubleDeath;
  Key first, last;        // the first and the last primitive change of the event
  uint32_t game = 0;
  int round = 0;
  int8_t seat = -1;       // the actor (killer, kicker, thief); -1 = several (deaths, a scramble, two seats killing each other)
  uint8_t seats = 0;      // every seat involved (bit = seat)
  uint8_t victims = 0;    // [3.7 P-VIDEO1] of them the ones somebody hit (0: no one, or nobody in particular: a double death), for the captions
  int count = 0;          // deaths, victims, kills, steals; kick_duel / mixed_combo: the bomb's kicks (and throws)
  double score = 0;
};

struct TalkPeak {
  Key rise, peak, fall;   // where the smoothed count rose above kTalkPeakMin, its maximum, where it fell below
  double density = 0;     // the smoothed maximum (seats talking on average over kTalkSmooth)
  int max_at_once = 0;    // most seats talking in one set inside [rise, fall]
  uint8_t seats = 0;      // every seat that talked inside [rise, fall]
  double score = 0;
};

struct Clip {
  int rank = 0;
  Key start, end;
  uint32_t game = 0;
  int round = 0;
  double score = 0, event_score = 0, talk_score = 0, both_bonus = 0;
  std::vector<Kind> kinds;   // distinct, in time order
  std::vector<int> counts;   // [3.7 P-ANLAR] per kind: the largest Event::count (rank_events only)
  uint8_t seats = 0;
  int talk_peak = -1;        // index into the peaks (-1 = none)
  std::vector<int> events;   // indices into the events
  // [3.7 P-ANALIZ] the talk around the clip's events (app/replay/analysis.h talk_around; rank_events only)
  bool star = false;         // [3.7 P-ANLAR] a big event in it (kind_starred), or a lot of talk around a starless one
  bool talk = false;         // [3.7 P-ANLAR] a lot of talk around one of its events (analysis.h TalkAround::big)
  uint8_t talkers = 0;       // the seats heard around the events (bit = DS aid; apart from `seats`)
  uint32_t overlap = 0;      // sets with >= 2 seats talking at once inside the window
};

// The detector: feed it the card after every game tick (or every playback step: a step that ran several ticks folds them).
class Detector {
 public:
  // `at` = the recording's last consumed set at this moment. A new game (UiKarne::game changed) starts from zero counts.
  void update(const UiKarne& k, const Key& at);
  // [G-ONE-CIKAN-2] take `k` as the counts already seen, without a change (a playback that jumped, a scorecard restored
  // mid-match: the counts that jump are not events)
  void rebase(const UiKarne& k);
  const std::vector<PrimEv>& prims() const { return prims_; }
  // the totals the detector saw (sums of the card's increments), per seat: to compare with the card's own final numbers
  struct Totals {
    std::array<uint32_t, kMaxPlayers> kills{}, deaths{}, kick_kills{}, throw_kills{}, steals{}, goals{};
  };
  const Totals& totals() const { return tot_; }
  uint64_t updates() const { return updates_; }
  // round starts seen (game, round, key) in order
  struct RoundAt {
    uint32_t game = 0;
    int round = 0;
    Key at;
  };
  const std::vector<RoundAt>& rounds() const { return rounds_; }
  bool overflow() const { return overflow_; }

 private:
  void add(const PrimEv& e);
  bool have_ = false;
  UiKarne prev_{};
  uint64_t updates_ = 0;
  std::vector<PrimEv> prims_;
  std::vector<RoundAt> rounds_;
  Totals tot_;
  bool overflow_ = false;
  bool round_open_ = false;
  uint16_t round_key_ = 0;
  // [3.7 P-VIDEO2] the key of the open round: whether it was read from its start, and who had it at the last read
  void key_round(const UiKarne& k);
  bool key_known_ = false;
  uint8_t key_open_ = 0, key_prev_ = 0;
};

// The composite events of a primitive log (time order).
std::vector<Event> detect(const std::vector<PrimEv>& prims);
// The talk peaks of a marker list (keys non-decreasing; a mask holds until the next marker; `end` = the recording's last set,
// where the last mask stops).
std::vector<TalkPeak> talk_peaks(const std::vector<TalkMark>& marks, const Key& end);
// The ranked clips (best first, at most kMaxClips; overlapping candidates merged). `rounds` places a talk-only clip in a round.
std::vector<Clip> rank(const std::vector<Event>& events, const std::vector<TalkPeak>& peaks, const std::vector<Detector::RoundAt>& rounds);

// The whole result as JSON (one object) and as readable text (English; seats as P1..P8, never names).
std::string to_json(const Detector& d, const std::vector<Event>& ev, const std::vector<TalkPeak>& peaks, const std::vector<Clip>& clips,
                    const std::vector<TalkMark>& marks, const std::string& source);
std::string to_text(const std::vector<Event>& ev, const std::vector<TalkPeak>& peaks, const std::vector<Clip>& clips);

}  // namespace blt2::replay::hl
