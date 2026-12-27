// app20/app/replay/analysis.h -- [3.7 P-ANALIZ] «Analiz»: the whole replay played headless, its full highlight list kept next to
// the replays, and the talk stars (owner ruling 375; docs/v37/P-ANALIZ.md).
//
// Plain C++17 over app/replay/highlights.h: app_tests, the app (app_state.cpp), the host's analysis job and the replay tool use it.
//
// Three parts:
//   * talk_around / rank_events: the rows of «Öne çıkan anlar». A row is a game event (or a group of events within one clip); talk
//     alone never makes a row (row ONE-CIKAN-KONUSMA, H-426 option A). [3.7 P-ANLAR] (rulings 386-388) a row is STARRED (★) when one
//     of its events is a big one by itself (highlights.h kind_starred), or when there was a lot of talk around a starless event: at
//     least kBigTalkers (3) different seats heard and, in all, at least kStarOverlap sets with two or more of them at once, inside
//     [first - kStarLead, last + kStarTail] of that event (docs/v37/P-ANALIZ.md §3 has the evidence for the window). The star is only
//     a mark: the rows come in the match's order (round, then time), and rows of two rounds never merge.
//   * AnalysisResult + analysis_encode / analysis_decode: what one analysis run found (the detector's full primitive log, the round
//     starts, the end of the playback), as a strict, versioned, checksummed file.
//   * the store: <DataDirs.root>/replay_analysis/<content>.hla, <content> = SHA-256 of the replay file (.blt2rep or .b5r; the same key
//     as the round index, so a pinned (moved), renamed or copied file finds its result). The replay file itself is never written.
//     A result records its replay's size: analysis_prune() removes those whose replay is gone (as RoundIndex::prune).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "app/replay/highlights.h"
#include "app/replay/replay_seam.h"
#include "session/session_api.h"

namespace blt2::replay::hl {

// ── talk around an event, the star ────────────────────────────────────────────────────────────────────────────────
constexpr uint32_t kStarLead = sets_of(2.0);     // the window starts this far before the clip's first event
constexpr uint32_t kStarTail = sets_of(6.0);     // ... and ends this far after its last one
constexpr uint32_t kStarOverlap = sets_of(1.5);  // sets with >= 2 seats talking at once inside the window for a star
constexpr uint32_t kTalkerMin = sets_of(0.4);    // a seat is a talker of the clip when heard this long inside the window
constexpr int kBigTalkers = 3;                   // [3.7 P-ANLAR] different seats heard for a lot of talk (ruling 387; not all at once)
constexpr size_t kMaxRowsComplete = 100;         // rows of a complete list (analysed / stored): every round's events

struct TalkAround {
  uint8_t talkers = 0;    // seats heard >= kTalkerMin inside the window (bit = DS aid)
  uint32_t overlap = 0;   // sets with >= 2 seats talking at once inside the window
  bool big = false;       // a lot of talk: overlap >= kStarOverlap and >= kBigTalkers talkers
};
// `marks` in key order (a mask holds until the next marker of its epoch; the epoch's last mask holds kTalkSmooth sets at most).
// The window lies in first's epoch; marks of other epochs are not read.
TalkAround talk_around(const std::vector<TalkMark>& marks, const Key& first, const Key& last);

// The rows: one clip per event (kEventLead before, kClipTail after; overlapping clips of one round merged while within kClipMax), no
// talk-only clip, in time order; at most `cap` (too many: the starless ones of the lowest score go first). A clip's game and round are
// its first event's.
std::vector<Clip> rank_events(const std::vector<Event>& events, const std::vector<TalkMark>& marks, size_t cap);

// ── the analysis result ────────────────────────────────────────────────────────────────────────────────────────────
constexpr uint16_t kAnalysisVersion = 8;   // [3.7 Z-FILM] 8: the scenes and the rounds' games (Scene). [3.7 P-CILA3] 7: the playback's clock (ClockMark). [3.7 P-TELEFON] 6: take_along in both orders (ruling 431; no new entry). 5: DoorDeath (analysis only)
                                            // [3.7 P-ANLAR] 2: BombKick / BombThrow entries; [3.7 P-VIDEO2] 3: KeyTake entries;
                                           // [3.7 P-OZET] 4: the games' final cards (GameCard: the «Maç özeti» end card)
                                           // a new detector / format: a new number; older than kAnalysisVersionMin reads as "not analysed"
// [3.7 P-VIDEO2] a result of version 2 still gives its list and its marks (no «Beleşçi» in it: nobody said who got the key); the row offers
// «Analiz» again (AnalysisResult::version < kAnalysisVersion)
constexpr uint16_t kAnalysisVersionMin = 2;
// [3.7 P-CILA3] from this version on the list and the «Maç özeti» are this build's: no «Analiz» is asked again. A result without a clock
// (version 6) only has a less exact length
// [3.7 Z-FILM] 8: without the scenes nobody knows who was a computer at a moment (H-498: the film's titles named the person who took the seat
// later) and the commentator's list would be written once and for all with half its facts. Versions 6 and 7 are TEST builds' only
constexpr uint16_t kAnalysisVersionFull = 8;
constexpr size_t kAnalysisMaxPrims = kMaxEvents;    // as the detector's own cap
constexpr size_t kAnalysisMaxRounds = 4096;
constexpr size_t kAnalysisMaxGames = 64;     // [3.7 P-OZET] cards kept (a replay of more games keeps its last ones)
constexpr size_t kGameCardBytes = 8 + kMaxPlayers * 15;
constexpr size_t kAnalysisMaxClock = 65536;  // [3.7 P-CILA3] marks kept (4.5 h of sets); a longer replay has no clock
constexpr size_t kAnalysisMaxScenes = 8192;  // [3.7 Z-FILM] scenes kept (the first ones)
constexpr size_t kSceneBytes = 8 + 4 + 2 + kMaxPlayers * 2;
constexpr size_t kAnalysisMaxBytes =
    64 + 32 + 8 * 8 + kAnalysisMaxRounds * 8 + kAnalysisMaxPrims * 12 + 4 + kAnalysisMaxGames * kGameCardBytes + 4 + kAnalysisMaxClock * 12 +
    8 + kAnalysisMaxScenes * kSceneBytes + kAnalysisMaxRounds * 4 + 32;

// [3.7 P-CILA3] how many pictures a playback of the file has shown when a set was consumed. In a busy fight the game takes a set only every
// second picture, and between two rounds it shows pictures without any set, so a video is longer than its sets. Four marks a
// second, the last one at the playback's end.
constexpr uint32_t kClockStep = sets_of(0.25);
struct ClockMark {
  Key at;
  uint32_t pictures = 0;
  bool operator==(const ClockMark& o) const { return at.epoch == o.at.epoch && at.n == o.at.n && pictures == o.pictures; }
};
// the pictures of the sets (from, to]: read from the clock, between two marks in proportion. The sets themselves where the clock does not
// reach. `any_epoch`: a server replay (its rebuild's session number may be another one)
double pictures_between(const std::vector<ClockMark>& clock, const Key& from, const Key& to, bool any_epoch);

// [3.7 Z-FILM] the field when the card counted a death, a steal or an exit: what the commentator's list may say about a moment beyond the
// log (docs/v37/SPIKER_PROTOCOL.md §3, "send only what the analysis is sure of"). Tiles of the 15 x 21 field, -1 = not seen
struct Scene {
  Key at;                    // the set the change was counted at (as the PrimEv's)
  uint8_t alive = 0;         // bit = seat: alive and not dying
  uint8_t cpu = 0;           // a computer player (its kind was read as one for the last half second)
  uint8_t holders = 0;       // who had the key right before it
  int8_t door_x = -1, door_y = -1;   // the exit; -1 also while it is under its brick
  std::array<int8_t, kMaxPlayers> x{{-1, -1, -1, -1, -1, -1, -1, -1}}, y{{-1, -1, -1, -1, -1, -1, -1, -1}};
  bool operator==(const Scene& o) const {
    return at.epoch == o.at.epoch && at.n == o.at.n && alive == o.alive && cpu == o.cpu && holders == o.holders && door_x == o.door_x && door_y == o.door_y && x == o.x &&
           y == o.y;
  }
};
// Fed after every step of the analysis, before the next one: true = something was counted now, *out is its scene
class SceneWatch {
 public:
  bool update(const UiKarne& k, const UiRamSnapshot& ram, const session::ram_view::ExitField& field, const Key& at, Scene* out);

 private:
  uint32_t game_ = 0, counts_ = 0;
  uint8_t holders_ = 0, cpu_ = 0;
  std::array<uint8_t, kMaxPlayers> kind_run_{};   // reads in a row that disagree with cpu_
  bool have_ = false;
};

// [3.7 P-OZET] one game of the replay as its Maç Karnesi stood at the game's last read (The Result, or the replay's end): the numbers the
// «Maç özeti» end card names the winner and its karne lines from. Read only from the card the session already tallies (UiKarne) and the
// game's team setting (UiTeams); nothing here reads emulated state itself.
struct CardSeat {
  uint16_t wins = 0, kills = 0, deaths = 0, streak = 0, steals = 0, goals = 0, combo = 0;
  int8_t team = -1;        // 0..3 in a team battle, else -1
  bool operator==(const CardSeat& o) const {
    return wins == o.wins && kills == o.kills && deaths == o.deaths && streak == o.streak && steals == o.steals && goals == o.goals && combo == o.combo &&
           team == o.team;
  }
};
struct GameCard {
  uint32_t game = 0;        // UiKarne::game
  uint8_t players = 0;      // the game's player count (2..8)
  bool key_mode = false, teams = false;
  uint16_t rounds = 0;
  std::array<CardSeat, kMaxPlayers> seat{};
  bool operator==(const GameCard& o) const {
    return game == o.game && players == o.players && key_mode == o.key_mode && teams == o.teams && rounds == o.rounds && seat == o.seat;
  }
};
// the card of the game `k` describes (false: no game, a seat count out of 2..8, no round)
bool game_card_of(const UiKarne& k, const UiTeams& teams, GameCard* out);

// [3.7 P-OZET3] «Bahtsız» (rulings 409, 410): the key's holder dies at most kDoorReach tiles from the exit and nobody else who is alive was
// closer than that to it during the second before. Fed after every step of the analysis (the exit's tile is not in the card, so a live match's
// own log cannot have it). A step that skips a tick starts the second anew: no history, no «Bahtsız». A distance is counted along the tiles one
// can walk on, so an exit still under its brick is near to nobody; when the map cannot be read it is |dx| + |dy|.
constexpr int kDoorReach = 4;
struct DoorWatch {
  static constexpr unsigned second = sets_of(1);
  std::array<std::array<int8_t,kMaxPlayers>,second> distance{};
  unsigned samples = 0;
  int gate_x = -1, gate_y = -1;
  int victim = -1, tiles = -1, nearest = -1, other = -1;
  uint32_t game = 0, tick = 0;
  uint16_t round = 0;
  uint8_t holders = 0;
  int carriers = 0, reached = 0, alone = 0;   // (not "near": windows.h makes that word a macro)
  uint8_t update(const UiKarne& k, const UiRamSnapshot& ram, const session::ram_view::ExitField& field);   // the seats it happened to now (bits)
};
// the log with a DoorDeath right after the death each one belongs to: the seat's nearest within 0.2 s (the card counts a death a few ticks
// before or after it starts); one without its death is left out, and the log stays within kMaxEvents
std::vector<PrimEv> with_doors(const std::vector<PrimEv>& log, const std::vector<PrimEv>& doors);

enum class SourceKind : uint8_t { Device = 1, Server = 2 };
struct AnalysisResult {
  uint16_t version = kAnalysisVersion;   // [3.7 P-VIDEO2] of the file it was read from (always written as kAnalysisVersion)
  SourceKind kind = SourceKind::Device;
  std::string content;              // 64 hex: SHA-256 of the replay file
  uint64_t replay_size = 0;         // its size (prune: a result of no listed size is stale)
  std::vector<HlPrim> prims;        // the detector's whole log, key order
  std::vector<Key> round_starts;    // the round starts the playback reported (round k = [k - 1])
  Key end;                          // the playback's last consumed set
  uint64_t sets = 0;                // sets consumed
  uint64_t updates = 0;             // card reads fed to the detector
  uint32_t wall_ms = 0;             // how long the run took
  bool ended = false;               // the playback reached the file's end (a result is only stored when true)
  bool overflow = false;            // the detector's cap was reached (the log is cut)
  std::vector<GameCard> cards;      // [3.7 P-OZET] version 4: every game's final card, in order (older versions: none)
  std::vector<ClockMark> clock;     // [3.7 P-CILA3] version 7: the playback's clock (older versions, a very long replay: empty)
  std::vector<Scene> scenes;        // [3.7 Z-FILM] version 8, key order
  std::vector<uint32_t> round_games;   // [3.7 Z-FILM] version 8: per round start the game it belongs to (UiKarne::game; empty: not known)
};
std::vector<uint8_t> analysis_encode(const AnalysisResult& r);
// strict: magic, version, bounded counts, the exact length, the SHA-256 trailer; *why says what failed
bool analysis_decode(const std::vector<uint8_t>& b, AnalysisResult* r, std::string* why);

// ── the store ──────────────────────────────────────────────────────────────────────────────────────────────────────
// "" for a content that is not 64 lower-case hex
std::string analysis_path(const std::string& dir, const std::string& content);
// writes <content>.hla.tmp and renames it (the directory is created); false + *why otherwise
bool analysis_save(const std::string& dir, const AnalysisResult& r, std::string* why);
// reads and checks it: false when missing, damaged, of another version, content or size (a damaged / foreign one is deleted)
bool analysis_load(const std::string& dir, const std::string& content, uint64_t replay_size, AnalysisResult* r, std::string* why);
bool analysis_drop(const std::string& dir, const std::string& content);
// the replay sizes the stored results this build shows as analysed (kAnalysisVersionFull and later) name (heads only): the app hashes only files of such a size
std::vector<uint64_t> analysis_sizes(const std::string& dir);
// deletes results whose replay is gone (no replay of the size the result records) and stray .tmp files; returns how many
int analysis_prune(const std::string& dir, const std::vector<uint64_t>& replay_sizes);

// The recording station's own log of the live match (HLEV, device files of format_rev 6) against the analysis' one: the same changes
// in the same order (what, seat, other), and how far apart their keys are at most (the station read its card once per step). Facts
// only: a difference says that this playback did not repeat the live match (the gates fail on it, the log line names it).
struct LiveLogCheck {
  bool compared = false, same = false;
  size_t live = 0, ours = 0;
  size_t extra = 0;   // [3.7 P-ANLAR] our BombKick / BombThrow / KeyTake entries left out (a file older than them, whose log never has them)
  uint32_t max_off = 0;
};
// `live_rev` = the recording's format_rev: before kFormatRevBombs our bomb entries are left out, from it on a missing one is a difference
// ([3.7 P-VIDEO2] the same with kFormatRevKeys and the KeyTake entries)
LiveLogCheck compare_live_log(const std::vector<HlPrim>& live, const std::vector<HlPrim>& ours, int live_rev = kFormatRev);

// one line of facts (events / gates): {"kind":..,"prims":..,"rounds":..,"sets":..,"end":[e,n],"ended":..,"wall_ms":..}
// (+ "live_log":{"same":..,"live":..,"ours":..,"max_off":..} when compared)
std::string analysis_facts_json(const AnalysisResult& r, const LiveLogCheck& live = LiveLogCheck{});

}  // namespace blt2::replay::hl
