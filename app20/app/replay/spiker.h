// app20/app/replay/spiker.h -- [3.7 Z-FILM] the match commentator («Spiker», rulings 453-458, 462; docs/v37/SPIKER_PROTOCOL.md, docs/v37/Z-FILM.md).
//
// One funny line per starred moment of a match, written by the internet server's commentator (Claude) once per match and shown in the films made of
// it («Maç özeti», «Video oluştur»). Pure logic, no network, no drawing and no session:
//   * moments(): the list a server is given (protocol §3), numbers only, from the ANALYSIS (the primitive log, the scenes), never from the film's
//     captions; and every moment's key (§4), which both sides make from the list's own fields;
//   * the lines of the two requests and the answers. Every field of an answer is hostile here: bounds, the keys' form and the check of a text (§5);
//   * the file the lines are kept in: <data>/replay_spiker/<content>.json (content = the replay file's SHA-256, as the analysis' and the marks'), so
//     the next film of the replay uses the same lines, offline too;
//   * match_ids(): the server's id of the match a DEVICE recording holds (net/blt2-net/src/replay_store.rs match_id): the recording has the sets
//     64..663 the id is made of, and the console state at its start still has the battle setup block (members, rule, seed);
//   * Box: where the film's job waits for the lines the app asks for.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "app/replay/analysis.h"
#include "app/replay/highlight_list.h"

namespace blt2::replay::spiker {

constexpr int kListVersion = 1;
constexpr size_t kMomentsMax = 64, kKindsMax = 8, kHitsMax = 8, kFactsMax = 12, kTextMax = 45;
constexpr int kNobody = 8;
constexpr uint32_t kWindowFrom = 64;           // the first set a match id is made from: a recording that has it has the match from its start
constexpr size_t kRequestMax = 16 * 1024;

struct Moment {
  int row = -1;                              // index into the rows it was made from
  int g = 1, r = 1;                          // game of the recording, round of the game
  uint32_t epoch = 0, n = 0;                 // its last event's set
  int s = 0;                                 // seconds since the round began
  std::vector<int> k;                        // kinds (highlights.h Kind), time order
  std::vector<std::pair<int, int>> h;        // [who, whom] of every death
  int x = -1;                                // who went through the exit
  int o = 0;                                 // which key scramble of its round
  uint8_t c = 0;                             // computer players at that moment
  std::vector<std::pair<int, int>> f;        // facts [code, value]
  double score = 0;
  std::string key() const;                   // "" = none
  bool operator==(const Moment& m) const {
    return g == m.g && r == m.r && n == m.n && s == m.s && k == m.k && h == m.h && x == m.x && o == m.o && c == m.c && f == m.f;
  }
};
struct Match {                               // what the list is made from
  const std::vector<hl::Row>* rows = nullptr;     // of the whole list, match order
  std::vector<hl::PrimEv> prims;                  // the log, key order
  std::vector<hl::Key> round_starts;              // round k = [k - 1]
  std::vector<uint32_t> round_games;              // per round start a number that changes with the game (empty: one game)
  std::vector<hl::Scene> scenes;                  // analysis version 8 (older: empty, fewer facts)
  // without scenes: from each set on, the seats a person of the room is known to have held (a device recording's SEAT chunks, set order). A seat that
  // a later entry names and the one of the moment does not was a computer then
  std::vector<std::pair<hl::Key, uint8_t>> held;
  std::vector<hl::GameCard> cards;                // the games' last cards (rounds won: only when they and the log agree)
  bool whole = false;                             // the recording begins with the match, not in the middle of it
};
// who was a computer player when the row's last event happened (H-498): a seat's name is asked AT THE MOMENT, a person can take it later. Only what is
// sure: 0 when neither the scenes nor `held` say it (a seat nobody has a name for is one anyway)
uint8_t cpus(const Match& m, const hl::Row& row);
// the list: every ★ row that has a key, in the order the protocol asks for, no key twice (the first in time), at most kMomentsMax (the best-scored)
std::vector<Moment> moments(const Match& m);

std::string get_line(const std::string& id);
std::string write_line(const std::string& id, const std::vector<Moment>& m);   // "" when it would pass kRequestMax

struct Line {
  std::string k, tr, en;
  int s = -1;                                // [3.7 Z-ANAHTAR] the seat whose own words the line is (protocol §2), -1 = the commentator's
  bool operator==(const Line& o) const { return k == o.k && tr == o.tr && en == o.en && s == o.s; }
};
struct Lines {
  std::string id, style;
  std::vector<Line> lines;
};
struct Answer {
  enum class Kind : uint8_t { Lines, None, Writing, Failed, NotFound, Refused, Bad } kind = Kind::Bad;
  Lines lines;
  int wait_ms = 2000;                        // Writing
  std::string code;                          // Refused / NotFound: the Error's code
};
// `names` = the match's players, for the check of a text
Answer parse_answer(const std::string& line, const std::string& id, const std::vector<std::string>& names);
bool key_ok(const std::string& k);           // "g1r3d2", "g1r12x", "g2r9k1"
bool text_ok(const std::string& s, const std::vector<std::string>& names);   // protocol §5 (golden: net/blt2-net/tests/golden/spiker_check.txt)

// ── the store ──────────────────────────────────────────────────────────────────────────────────────────────────────
std::string path_of(const std::string& dir, const std::string& content);       // "" for a content that is not 64 lower-case hex
bool save(const std::string& dir, const std::string& content, uint64_t replay_size, const Lines& l, std::string* why);
bool load(const std::string& dir, const std::string& content, uint64_t replay_size, Lines* l);   // strict: a damaged or foreign file is no file
bool drop(const std::string& dir, const std::string& content);
int prune(const std::string& dir, const std::vector<uint64_t>& replay_sizes);  // files of replays that are gone, stray .tmp files; how many went
// a lines file as the store writes it, or {"lines":[{"k","tr","en"},...]} alone (the tests' one-film-per-style file); no check of the names
bool read_file(const std::string& path, Lines* l, std::string* why);

// ── the match id of a device recording ─────────────────────────────────────────────────────────────────────────────
// Empty: a single-player file, a recording that begins after set 64 (a player who came in later), a match of under 664 sets, or a console state
// without the setup block. Normally one id; more when the state still holds an earlier match's block too. Slow (reads a 19 MB state): a worker's
struct MatchIds {
  uint32_t epoch = 0;                        // the DataSharing session they belong to
  std::vector<std::string> ids;
};
MatchIds match_ids(const std::string& replay_path);

// ── the hand-over to the job ───────────────────────────────────────────────────────────────────────────────────────
// How long a film waits for lines that are being written, from the moment it was ordered. Measured on the TEST server with the real Claude
// (25 Dec 2026): 31 s for 14 scenes; a match has up to 26, so about 58 s, and half as much again for a slow day. Then the film is made without lines
constexpr double kWaitS = 90.0;
class Box {
 public:
  using Clock = std::chrono::steady_clock;
  explicit Box(double wait_s = kWaitS) : until_(Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(wait_s))) {}
  void settle(std::vector<Line> l);          // the lines, or none; only the first call counts
  bool settled() const;                      // the lines are there, or it is known that none come, or the time is up
  // waits until settled() or `cancel`; the lines (key -> line), always the same ones for one film
  const std::map<std::string, Line>& take(const std::atomic<bool>& cancel);
  bool waiting() const { return waiting_.load(std::memory_order_relaxed); }   // the job stands still for it right now
  bool late() const;                         // the time was up before anybody settled it

 private:
  mutable std::mutex mu_;
  std::condition_variable cv_;
  bool done_ = false, taken_ = false, late_ = false;
  std::map<std::string, Line> lines_;
  Clock::time_point until_;
  std::atomic<bool> waiting_{false};
};

}  // namespace blt2::replay::spiker
