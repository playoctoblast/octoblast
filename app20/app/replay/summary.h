// app20/app/replay/summary.h -- [3.7 P-OZET] «Maç özeti»: the automatic summary video of an analysed replay (ruling 376, part 2;
// docs/v37/P-OZET.md).
//
// Pure logic, no session and no drawing (app_tests check every rule):
//   * the pick rule: every ★ moment of the analysed list, at most 180 s with the end card (ruling 408; too many ★: the lowest-scored go,
//     whole, and the plan's log says which); starless ones, the best first, only while the video is shorter than 45 s;
//   * the story of a moment (ruling 407; docs/v37/P-OZET3.md): what has to be on the screen for somebody who did not see the match. A list
//     row says when something happened; a story says which parts of its round to show: the set-up, the event, the result. Its takes are
//     ranges of one round, in the round's order, never the same set twice;
//   * the end card: who won (the most rounds won over the replay's games; a team battle names the team's bombers in their team colour) and up to
//     three lines of the Maç Karnesi (analysis.h GameCard).
// direction.h turns a story's pictures into the film (slow motion, camera, sound). The video is made from the replay through the headless
// session, as «Video oluştur»: nothing here touches a session.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "app/replay/analysis.h"
#include "app/replay/highlights.h"
#include "app/replay/moments.h"

namespace blt2::replay::summary {

using hl::Key;

// ── the plan ───────────────────────────────────────────────────────────────────────────────────────────────────────
constexpr double kMinS = 45.0;                        // starless moments only while the video is shorter
constexpr double kMaxS = 180.0;                       // the whole video, end card included
constexpr double kCardS = 3.0;                        // the end card
constexpr uint32_t kCardFrames = uint32_t(kCardS * hl::kSetsPerSecond + 0.5);
constexpr int kMaxFrames = int(kMaxS * hl::kSetsPerSecond);
constexpr int kFadeFrames = 15;                       // at each end of a story: 0.25 s to black, 0.25 s back
constexpr int kDissolveFrames = 12;                   // between two takes of a story, 0.2 s, never black
constexpr int kSlowFactor = 3;
constexpr uint32_t kSlowCost = 86;                    // pictures one slow part adds (direction.h timeline)
constexpr double kPicturesPerSet = 1.03;              // the planner's margin: a set can last two pictures (docs/v37/P-OZET3.md)

struct Moment {             // one row of the analysed list (highlight_list.h Row) and its round
  size_t row = 0;           // its index in the list
  Key start, end;           // its clip
  Key at;                   // the decisive set (n = 0: not known, the clip's end less kClipTail is taken)
  bool star = false;
  double score = 0;
  int round = 0;
  std::vector<hl::Event> events;   // none: the cut around `at` alone
  std::vector<hl::PrimEv> log;     // the round's, in time order
  uint32_t first = 0, last = 0;    // the round's sets (last = 0: not known)
};

enum class Show : uint8_t {
  Fall,                     // an earlier elimination, short, at normal speed (mask = who falls)
  Key,                      // where the key's story starts (mask = who takes it)
  Act                       // an event of the moment, slow
};
struct Beat {
  Show show = Show::Act;
  uint32_t at = 0;
  uint8_t mask = 0;
  hl::Event event;          // Act
  int moment = 0;           // index into Story::moments
};
struct Take {               // sets (from, to] of the story's epoch
  uint32_t from = 0, to = 0;
};
struct Story {
  uint32_t epoch = 0;
  std::vector<size_t> moments;     // indices into Plan::chosen; more than one: moments of one round that tell one story
  std::vector<uint32_t> starts;    // per moment: the first set of its own part (its caption)
  bool star = false;
  double score = 0;                // of its best moment
  std::vector<Take> takes;         // apart, rising
  std::vector<Beat> beats;         // rising
  std::vector<hl::PrimEv> log;     // the round's
  uint32_t frames() const;         // estimated pictures of the film
  double pictures(const std::vector<hl::ClockMark>& clock, bool any_epoch) const;   // [3.7 P-CILA3] the same from the analysis' clock
};
// the stories of the moments, in the match's order (`end` as pick)
// how much an event tells of its own; of two at (nearly) the same moment, or too far apart for the camera, the higher one is the story's
int rank(hl::Kind k);
std::vector<Story> stories(const std::vector<Moment>& ms, const Key& end = Key{});

struct Plan {
  std::vector<Moment> chosen;       // the match's order
  std::vector<Story> stories;
  std::vector<std::string> log;     // English: what was left out and why (the app's log, the job's event)
  int stars = 0, stars_dropped = 0; // the list's ★ moments, of them the ones that did not fit
  uint64_t out_frames() const;      // the stories as the video shows them, the end card not counted
  uint32_t total_ms() const;        // the whole video: the stories and the end card
  // [3.7 P-CILA3] the length the player is told: with the analysis' clock (without one: total_ms()). It chooses nothing
  uint32_t shown_ms(const std::vector<hl::ClockMark>& clock, bool any_epoch) const;
};
struct Targets {
  double min_s = kMinS, max_s = kMaxS, card_s = kCardS;
};
// `all` in any order; `end` = the match's last set (n = 0: not known). An empty list: an empty plan (no button: the caller says why)
Plan pick(const std::vector<Moment>& all, const Key& end = Key{}, const Targets& t = Targets{});

constexpr int kPicW = 256, kPicH = 384;               // the stacked picture the positions are in (top screen over the bottom one)
struct View {               // a rectangle of the stacked picture, scaled to the whole game area
  float x = 0, y = 0, w = kPicW, h = kPicH;
  bool whole() const { return w >= float(kPicW) - 0.01f && h >= float(kPicH) - 0.01f; }
};
// the rectangle at factor z (1 = the whole picture) around (cx, cy), moved inside the picture
View view_at(float cx, float cy, float z);

// ── the end card ───────────────────────────────────────────────────────────────────────────────────────────────────
struct CardLine {
  int kind = 0;                     // 1 kills, 2 streak, 3 key steals, 4 combo kills
  uint8_t seats = 0;                // who (the most; a tie names them all)
  uint32_t value = 0;
};
struct EndCard {
  bool known = false;               // the analysis kept the games' cards (version 4)
  uint8_t winners = 0;              // the most rounds won over the games (bit = DS aid); 0 = nobody won a round
  uint32_t wins = 0;
  bool teams = false;               // the last game was a team battle: `team` colours the names
  int8_t team = -1;                 // the winners' team when they are one team
  std::array<int8_t, 8> seat_team{{-1, -1, -1, -1, -1, -1, -1, -1}};
  bool key_mode = false;
  int games = 0, rounds = 0;
  std::vector<CardLine> lines;      // at most 3, in kind order
};
EndCard end_card(const std::vector<hl::GameCard>& games);
// the card's texts in the player's language (names: by seat, "" = "P<n>")
std::string card_title(Lang lang, const EndCard& c);   // "Kazanan" / "Kazananlar" / "Berabere" ...
std::string seat_list(uint8_t seats, const std::array<std::string, 8>& names);
std::string card_line_text(Lang lang, const CardLine& l, const std::array<std::string, 8>& names);

// the video's name: the replay's stem + "-ozet.mp4" (clip_window.h file_name_ok)
std::string file_name(const std::string& replay_stem);

}  // namespace blt2::replay::summary
