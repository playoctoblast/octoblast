// app20/tests/session_karne/karne_test.cpp -- the Oyun Karnesi tally (session/karne_ram.*) and its rows (ui/karne_rows.h) on
// synthetic RAM: a battle of 4..8 bombers is written byte by byte at the addresses of the EU image, frames are fed to the
// tracker, and the card is read back. No ROM, no emulator. The real-RAM proof (a bot match, the 6 Nov replay) is in
// docs/v31/w1_KARNE.md and tools/karne_demo.py.
#include "session/karne_ram.h"
#include <utility>

#include "ui/karne_rows.h"
#include "ui/olum_matris.h"   // [3.5 OLUM-MATRIS] the matrix built from the tracker's view
#include "ui/karne_card.h"    // [3.6 D-KARNE] the card as JSON

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace blt2;
namespace kr = blt2::session::karne;

// the row of a kind ([CILA-UI] the card gained rows, so tests look rows up by kind, not by position)
static const KarneRow& R(const std::vector<KarneRow>& rows, KarneRowKind kind) {
  for (const KarneRow& r : rows)
    if (r.kind == kind) return r;
  static const KarneRow none{};
  return none;
}

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {
struct Ram {
  std::vector<uint8_t> r = std::vector<uint8_t>(0x400000, 0);
  void w8(uint32_t a, uint8_t v) { r[a & 0x3FFFFF] = v; }
  void w16(uint32_t a, uint16_t v) { w8(a, uint8_t(v)); w8(a + 1, uint8_t(v >> 8)); }
  void w32(uint32_t a, uint32_t v) { w16(a, uint16_t(v)); w16(a + 2, uint16_t(v >> 16)); }
  uint8_t u8(uint32_t a) const { return r[a & 0x3FFFFF]; }
  uint32_t bomber(int s) const { return 0x0227D900u + 0x300u * uint32_t(s); }
  uint32_t bomb(int i) const { return 0x02280000u + 0x200u * uint32_t(i); }
  void battle(int n, uint32_t mode = 0) {
    w32(kr::kSceneCur, 0x18);
    w32(kr::kRules, mode << 23);
    w8(kr::kPlayerCount, uint8_t(n));
    w32(kr::kBlockPtr, kr::kBlockSelf);
    for (int s = 0; s < n; ++s) {
      w32(kr::kSlotTable + 4u * uint32_t(s), bomber(s));
      w16(bomber(s) + 0x1C8, uint16_t(s));
      w16(bomber(s) + 0x1CA, 1);
      w16(bomber(s) + 0x04, uint16_t(8 + 16 * (1 + s)));   // cell s + 1
      w16(bomber(s) + 0x06, uint16_t(8 + 16 * 3));         // row 3 (x / 16 = cell)
    }
  }
  void scene(uint32_t s) { w32(kr::kSceneCur, s); }
  // a bomb in table slot i: owner number, cell, state, arms (l, r, u, d), kicker, holder
  void put_bomb(int i, int owner, int col, int row, int state, int l, int rr, int u, int d, int kicker = 0, int holder = 0, int fuse = 100) {
    const uint32_t p = bomb(i);
    w32(kr::kBombTable + 4u * uint32_t(i), p);
    w8(p + 0x17C, uint8_t(owner));
    w8(p + 0x42, uint8_t(state));
    w16(p + 0x178, uint16_t(fuse));
    w32(p + 0x10, uint32_t(col) << 12);
    w32(p + 0x14, uint32_t(row) << 12);
    w8(p + 0x16C, uint8_t(int8_t(l))); w8(p + 0x16D, uint8_t(int8_t(rr))); w8(p + 0x16E, uint8_t(int8_t(u))); w8(p + 0x16F, uint8_t(int8_t(d)));
    w8(p + 0x17F, uint8_t(kicker));
    w8(p + 0x189, uint8_t(holder));
  }
  void clear_bomb(int i) { w32(kr::kBombTable + 4u * uint32_t(i), 0); }
  void kill(int victim, int killer_number) {
    w16(bomber(victim) + 0x1CA, 6);
    w8(bomber(victim) + 0x1D6, uint8_t(killer_number));
  }
};
void frame(kr::Tracker& t, const Ram& r, uint64_t& f, int n = 1) {
  for (int i = 0; i < n; ++i) t.update(r.r.data(), uint32_t(r.r.size()), ++f);
}
}  // namespace

int main() {
  // ── guards: a wrong size / scene / pointer reads nothing ────────────────────────────────────────────────────────
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    frame(t, r, f, 5);
    CHECK(t.view().game == 0 && !t.view().show);
    std::vector<uint8_t> small(0x1000, 0);
    t.update(small.data(), uint32_t(small.size()), 1);
    CHECK(t.view().game == 0);
    r.battle(4);
    r.w16(r.bomber(2) + 0x1C8, 7);   // slot id mismatch: the battle guard fails
    frame(t, r, f, 5);
    CHECK(t.view().game == 0);
  }
  // ── a 4-player game of two rounds: kills, streak, kick and throw credit, items, steps, The Result, reset ──────────
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    frame(t, r, f, 3);
    CHECK(t.view().game == 1 && t.view().live && !t.view().show && t.view().n_players == 4);
    // items: seat 1 picks three, seat 3 one
    r.w8(r.bomber(1) + 0x1CF, 1);
    frame(t, r, f);
    r.w8(r.bomber(1) + 0x1CF, 3);
    r.w8(r.bomber(3) + 0x1CF, 1);
    frame(t, r, f);
    // walking: the game's step table
    r.w16(kr::kStepsTable + 2, 30);
    r.w16(kr::kStepsTable + 6, 10);
    frame(t, r, f);
    // seat 0's plain bomb (number 1) in its flame kills seat 2 (cell 3, row 3): a kill, no combo
    r.put_bomb(0, 1, 1, 3, 3, 0, 3, 0, 0);
    frame(t, r, f);
    r.kill(2, 1);
    frame(t, r, f);
    UiKarne k = t.view();
    CHECK(k.seat[0].kills == 1 && k.seat[0].streak == 1 && k.seat[0].kick_kills == 0 && k.seat[0].combo_kills == 0);
    CHECK(k.seat[1].items == 3 && k.seat[3].items == 1 && k.seat[0].items == 0);
    CHECK(k.seat[0].kills_on[2] == 1 && k.seat[0].kills_on[1] == 0 && k.seat[2].dead_frames >= 1 && k.seat[0].dead_frames == 0);   // [CILA-UI]
    // seat 1 (number 2) kicked seat 0's bomb (number 1) -> a 2nd bomb of seat 0 kicked by 2, kills seat 3 (cell 4)
    r.clear_bomb(0);
    r.put_bomb(1, 1, 2, 3, 2, 0, 0, 0, 0, /*kicker*/ 2);
    frame(t, r, f);
    r.put_bomb(1, 1, 2, 3, 3, 0, 2, 0, 0, 2);
    frame(t, r, f);
    r.put_bomb(1, 1, 2, 3, 3, 0, 2, 0, 0, 0);   // the kicker field is back to 0 after the roll stopped: the latch keeps it
    frame(t, r, f);
    r.kill(3, 1);
    frame(t, r, f);
    k = t.view();
    CHECK(k.seat[0].kills == 2 && k.seat[0].streak == 2);                          // credit follows the placer
    CHECK(k.seat[0].kills_on[3] == 1 && k.seat[0].kills_on[2] == 1 && k.seat[2].dead_frames >= 4 && k.seat[3].dead_frames >= 1);   // [CILA-UI]
    CHECK(k.seat[1].kick_kills == 1 && k.seat[1].combo_kills == 1 && k.seat[0].kick_kills == 0);   // ... the combo the kicker
    // seat 0 dies to its own bomb: a self-kill (no kill), the run is cut; seat 1 dies to a thrown bomb of seat 0's
    r.clear_bomb(1);
    r.put_bomb(2, 1, 5, 3, 5, 0, 0, 0, 0, 0, /*holder*/ 1);
    frame(t, r, f);
    r.put_bomb(2, 1, 5, 3, 3, 0, 0, 0, 0, 0, 1);
    frame(t, r, f);
    r.kill(0, 1);   // self
    frame(t, r, f);
    k = t.view();
    CHECK(k.seat[0].kills == 2 && k.seat[0].streak == 2);
    // the killer byte lags the state by a frame: still credited
    r.put_bomb(3, 3, 1, 3, 3, 0, 0, 0, 0);    // seat 2's (number 3) bomb on cell 1 where seat 0 stood... (already dead) -> use seat 1
    r.w16(r.bomber(1) + 0x1CA, 6);
    frame(t, r, f);
    r.w8(r.bomber(1) + 0x1D6, 3);   // seat 2 is already dead: a posthumous kill still counts, and cannot extend a run
    frame(t, r, f, 2);
    k = t.view();
    CHECK(k.seat[2].kills == 1 && k.seat[2].streak == 0);
    // round ends: Results, the walked cells count, then the next round
    r.scene(0x17);
    frame(t, r, f);
    r.scene(0x13);
    frame(t, r, f);
    k = t.view();
    CHECK(k.rounds == 1 && k.seat[1].steps == 30 && k.seat[3].steps == 10 && !k.show);
    // round 2 (rounds-played counter 1): the same game
    r.w16(kr::kRoundsPlayed, 1);
    r.battle(4);
    for (int s = 0; s < 4; ++s) { r.w8(r.bomber(s) + 0x1CF, 0); r.w8(r.bomber(s) + 0x1D6, 0); }
    for (int i = 0; i < 6; ++i) r.clear_bomb(i);
    r.w16(kr::kStepsTable + 2, 0); r.w16(kr::kStepsTable + 6, 0);
    frame(t, r, f, 2);
    CHECK(t.view().game == 1);
    r.w16(kr::kStepsTable + 2, 5);
    frame(t, r, f);
    r.scene(0x13); frame(t, r, f);
    k = t.view();
    CHECK(k.rounds == 2 && k.seat[1].steps == 35);
    // The Result
    r.scene(0x14);
    frame(t, r, f);
    k = t.view();
    CHECK(k.show && k.rounds == 2);
    const std::vector<KarneRow> rows = karne_rows(k);
    CHECK(rows.size() == 17);   // no key rows; + Baş belası and Ölüler kulübü (ruling 161) + the seven titles of KARNE-2
    CHECK(rows[0].kind == KarneRowKind::Collector && rows[0].any && rows[0].mask == (1u << 1) && rows[0].value == 3);
    CHECK(rows[2].kind == KarneRowKind::Kills && rows[2].mask == (1u << 0) && rows[2].value == 2);
    CHECK(R(rows, KarneRowKind::KickCombo).mask == (1u << 1) && R(rows, KarneRowKind::KickCombo).value == 1);
    CHECK(R(rows, KarneRowKind::ThrowCombo).kind == KarneRowKind::ThrowCombo);
    CHECK(R(rows, KarneRowKind::MostWalked).mask == (1u << 1));
    CHECK((R(rows, KarneRowKind::LeastWalked).mask & (1u << 0)) && (R(rows, KarneRowKind::LeastWalked).mask & (1u << 2)));   // seats 0 and 2 walked 0
    // stays up on The Result, goes away when it leaves; the next game restarts from zero
    frame(t, r, f, 3);
    CHECK(t.view().show);
    r.scene(0x12);
    frame(t, r, f);
    CHECK(!t.view().show && t.view().game == 1 && t.view().rounds == 2);
    r.w16(kr::kRoundsPlayed, 0);
    for (int s = 0; s < 8; ++s) r.w16(kr::kStepsTable + 2u * uint32_t(s), 0);   // the game zeroes the table at a round start
    r.battle(4);
    frame(t, r, f);
    k = t.view();
    CHECK(k.game == 2 && k.rounds == 0 && k.seat[0].kills == 0 && k.seat[1].items == 0 && k.seat[1].steps == 0);
  }
  // ── a trade: two bombers kill each other in one frame; each kill counts toward the peak whatever the slot order ──
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    frame(t, r, f, 3);
    r.kill(0, 2);   // seat 0 dies to seat 1's bomb
    r.kill(1, 1);   // seat 1 dies to seat 0's bomb, the same frame
    frame(t, r, f, 2);
    const UiKarne k = t.view();
    CHECK(k.seat[0].kills == 1 && k.seat[0].streak == 1 && k.seat[1].kills == 1 && k.seat[1].streak == 1);
  }
  // ── throw credit + combo credit once per kill + an unmatched bomb ───────────────────────────────────────────────
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    frame(t, r, f, 2);
    // seat 2 (number 3) holds seat 1's (number 2) bomb and throws it (state 4 then 5); it kills seat 0 (cell 1)
    r.put_bomb(0, 2, 6, 6, 4, 0, 0, 0, 0, 0, 3);
    frame(t, r, f);
    r.put_bomb(0, 2, 6, 6, 5, 0, 0, 0, 0, 0, 3);
    frame(t, r, f);
    r.put_bomb(0, 2, 1, 3, 3, 0, 2, 0, 0, 0, 3);
    frame(t, r, f);
    r.kill(0, 2);
    frame(t, r, f);
    UiKarne k = t.view();
    CHECK(k.seat[1].kills == 1 && k.seat[2].throw_kills == 1 && k.seat[2].combo_kills == 1 && k.seat[1].throw_kills == 0);
    CHECK(t.debug().thrown_bombs[2] == 1);
    // a death with no bomb to be found: a kill, no combo, counted as unmatched
    r.clear_bomb(0);
    frame(t, r, f, 12);
    r.kill(3, 2);
    frame(t, r, f);
    k = t.view();
    CHECK(k.seat[1].kills == 2 && t.debug().combo_unmatched == 1);
    // killer 0 (a block, the clock): nobody gets a kill
    Ram r2;
    kr::Tracker t2;
    uint64_t f2 = 0;
    r2.battle(4);
    frame(t2, r2, f2, 2);
    r2.w16(r2.bomber(1) + 0x1CA, 6);
    frame(t2, r2, f2, 5);
    CHECK(t2.view().seat[0].kills + t2.view().seat[2].kills + t2.view().seat[3].kills == 0 && t2.debug().no_killer_deaths == 1);
  }
  // ── [CILA-UI] Ölüler kulübü: the frames spent dead stop counting when the round is decided; Baş belası counts a pair per kill ──
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    frame(t, r, f, 2);
    r.kill(1, 1);          // seat 0 (number 1) kills seat 1, twice over two rounds below
    frame(t, r, f, 10);
    const uint32_t before = t.view().seat[1].dead_frames;
    CHECK(before >= 10 && before <= 11);
    r.w16(kr::kDecided, 959);
    frame(t, r, f, 20);
    CHECK(t.view().seat[1].dead_frames == before);       // decided: the end-of-round show is not dead time
    r.scene(0x13);
    frame(t, r, f);
    // round 2: seat 0 kills seat 1 again; a self-kill adds nothing to the pair table
    r.battle(4);
    r.w16(kr::kRoundsPlayed, 1);   // the second round of the same game
    r.w16(kr::kDecided, 0);
    frame(t, r, f, 3);
    r.kill(1, 1);
    frame(t, r, f, 5);
    r.kill(0, 1);          // self kill of seat 0
    frame(t, r, f, 5);
    r.scene(0x14);
    frame(t, r, f);
    const UiKarne k = t.view();
    CHECK(k.seat[0].kills_on[1] == 2 && k.seat[0].kills_on[0] == 0 && k.seat[1].dead_frames > before);
    const KarneRow nm = R(karne_rows(k), KarneRowKind::Nemesis);
    CHECK(!nm.any);   // [KARNE-2] two kills on one rival are below the owner's threshold (4): the dash
    const std::string js = t.json();
    CHECK(js.find("\"dead_frames\":[") != std::string::npos && js.find("\"kills_on\":[[0,2,") != std::string::npos);
  }
  // ── key mode (rules mode 4): carry time, steals, goals ──────────────────────────────────────────────────────────
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4, 4);
    frame(t, r, f, 2);
    r.w8(r.bomber(1) + 0x1E1, 8);          // seat 1 takes the key
    frame(t, r, f, 100);                   // ... for 101 frames
    r.w8(r.bomber(1) + 0x1E1, 0);          // seat 3 steals it in one frame
    r.w8(r.bomber(3) + 0x1E1, 8);
    frame(t, r, f, 50);
    r.w8(r.bomber(3) + 0x1E1, 0);          // seat 3 lets it go (not a steal) ... seat 0 picks it up later
    frame(t, r, f, 5);
    r.w8(r.bomber(0) + 0x1E1, 8);
    frame(t, r, f, 10);
    r.w8(r.bomber(0) + 0x2B4, 1);          // seat 0 reaches the goal
    r.w16(kr::kDecided, 959);              // the round is decided: the clock stops
    frame(t, r, f, 30);
    r.scene(0x13);
    frame(t, r, f);
    r.scene(0x14);
    frame(t, r, f);
    const UiKarne k = t.view();
    CHECK(k.key_mode && k.show);
    CHECK(k.seat[1].key_frames == 100 && k.seat[3].key_frames == 50 && k.seat[0].key_frames == 10);
    CHECK(k.seat[3].key_steals == 1 && k.seat[0].key_steals == 0 && k.seat[1].key_steals == 0);
    CHECK(k.seat[0].goals == 1);
    const std::vector<KarneRow> rows = karne_rows(k);
    CHECK(rows.size() == 21);   // [ANAHTAR-KARNE] + Uzman hırsız
    CHECK(!R(rows, KarneRowKind::KeyExpert).any && R(rows, KarneRowKind::KeyExpert).mask == 0);   // nobody carried a stolen key to the goal here
    CHECK(R(rows, KarneRowKind::KeyCarrier).mask == (1u << 1) && R(rows, KarneRowKind::KeyCarrier).value == 17);   // 100 / 59.8261 = 1.67 s
    CHECK(R(rows, KarneRowKind::KeyGoal).mask == 1u);
    CHECK(R(rows, KarneRowKind::KeyThief).mask == (1u << 3));
  }
  // ── [ANAHTAR-HUD] the live key carrier (key_holders) and [ANAHTAR-KARNE, ruling 206] the "Uzman hırsız" counting rule ──────────────
  {
    // helpers: the key byte, the goal flag, the round's decision
    auto key = [](Ram& r, int s, int v) { r.w8(r.bomber(s) + 0x1E1, uint8_t(v)); };
    auto holders = [](const kr::Tracker& t) { return int(t.view().key_holders); };
    // (1) the carrier follows the key in the same update; nobody carries it -> 0; the floor pick-up is not a steal
    {
      kr::Tracker t;
      Ram r;
      uint64_t f = 0;
      r.battle(4, 4);
      frame(t, r, f, 2);
      CHECK(holders(t) == 0);                                  // no key seen yet
      key(r, 1, 8);                                            // seat 1 picks the key up from the floor
      frame(t, r, f);
      CHECK(holders(t) == (1 << 1) && t.view().key_mode && t.view().seat[1].key_steals == 0);
      key(r, 1, 0);                                            // it drops: nobody carries it
      frame(t, r, f, 3);
      CHECK(holders(t) == 0);
      key(r, 2, 8);                                            // seat 2 picks it up 3 frames later: from the floor, no steal
      frame(t, r, f);
      CHECK(holders(t) == (1 << 2) && t.view().seat[2].key_steals == 0);
      key(r, 2, 0);                                            // steal in ONE frame: 2 -> 0 while 0 -> 8
      key(r, 0, 8);
      frame(t, r, f);
      CHECK(holders(t) == (1 << 0) && t.view().seat[0].key_steals == 1);   // the very frame the key changed hands
      r.scene(0x13);                                           // the round ended: nothing is carried
      frame(t, r, f);
      CHECK(holders(t) == 0);
      r.scene(0x18);                                           // the next round starts without the key byte set
      for (int s2 = 0; s2 < 4; ++s2) key(r, s2, 0);
      frame(t, r, f, 2);
      CHECK(holders(t) == 0 && t.view().round_open);
    }
    // (2) a plain stage never shows a carrier (the byte is never 8; the UI also needs key_mode)
    {
      kr::Tracker t;
      Ram r;
      uint64_t f = 0;
      r.battle(4, 0);
      frame(t, r, f, 30);
      CHECK(holders(t) == 0 && !t.view().key_mode);
    }
    // (3) Uzman hırsız: a clean steal-to-goal counts; the chain breaks on any frame without the key; floor pick-ups start none
    auto goal_round = [&](kr::Tracker& t, Ram& r, uint64_t& f, int seat, bool key_stays) {
      r.w8(r.bomber(seat) + 0x2B4, 1);
      if (!key_stays) key(r, seat, 0);
      r.w16(kr::kDecided, 959);
      frame(t, r, f, 3);
    };
    int played = 0;   // the game's rounds-played counter (a counter at 0 after a round would start a new game)
    auto next_round = [&](kr::Tracker& t, Ram& r, uint64_t& f) {
      r.scene(0x13);
      frame(t, r, f);
      r.w16(kr::kDecided, 0);
      r.w16(kr::kRoundsPlayed, uint16_t(++played));
      r.battle(4, 4);
      for (int s2 = 0; s2 < 4; ++s2) { key(r, s2, 0); r.w8(r.bomber(s2) + 0x2B4, 0); }
      frame(t, r, f, 2);
    };
    {
      kr::Tracker t;
      Ram r;
      uint64_t f = 0;
      r.battle(4, 4);
      frame(t, r, f, 2);
      // round 1: seat 1 picks the key up from the floor, seat 3 steals it, carries it, reaches the goal -> seat 3: 1 expert theft
      key(r, 1, 8); frame(t, r, f, 20);
      key(r, 1, 0); key(r, 3, 8); frame(t, r, f, 40);
      goal_round(t, r, f, 3, true);
      CHECK(t.view().seat[3].key_steals == 1 && t.view().seat[3].key_expert == 1 && t.view().seat[1].key_expert == 0);
      next_round(t, r, f);
      // round 2: seat 0 takes it from the floor, reaches the goal: a goal, not a theft
      key(r, 0, 8); frame(t, r, f, 30);
      goal_round(t, r, f, 0, true);
      CHECK(t.view().seat[0].goals == 1 && t.view().seat[0].key_expert == 0);
      next_round(t, r, f);
      // round 3: seat 2 steals from seat 1, drops it (one frame without the key), picks it up from the floor, reaches the goal: no
      key(r, 1, 8); frame(t, r, f, 10);
      key(r, 1, 0); key(r, 2, 8); frame(t, r, f, 10);
      CHECK(t.view().seat[2].key_steals == 1);
      key(r, 2, 0); frame(t, r, f, 1);
      key(r, 2, 8); frame(t, r, f, 10);
      goal_round(t, r, f, 2, true);
      CHECK(t.view().seat[2].key_expert == 0 && t.view().seat[2].goals == 1);
      next_round(t, r, f);
      // round 4: seat 0 steals from 1, seat 3 steals it from seat 0, seat 0 steals it BACK and reaches the goal: seat 0 counts one
      // (the chain of its first steal broke when it lost the key; the second steal started a new one); seat 3's lost chain counts nothing
      key(r, 1, 8); frame(t, r, f, 5);
      key(r, 1, 0); key(r, 0, 8); frame(t, r, f, 5);
      key(r, 0, 0); key(r, 3, 8); frame(t, r, f, 5);
      key(r, 3, 0); key(r, 0, 8); frame(t, r, f, 5);
      goal_round(t, r, f, 0, true);
      CHECK(t.view().seat[0].key_steals == 2 && t.view().seat[0].key_expert == 1);   // two steals by seat 0, one chain survived to the goal
      CHECK(t.view().seat[3].key_steals == 2 && t.view().seat[3].key_expert == 1);   // seat 3's round-4 chain broke (round 1's count stays)
      next_round(t, r, f);
      // round 5: the thief is eliminated carrying it: key and goal are gone for him; a floor pick-up by another seat ends the round on a goal
      key(r, 1, 8); frame(t, r, f, 5);
      key(r, 1, 0); key(r, 2, 8); frame(t, r, f, 5);        // seat 2 steals from seat 1
      key(r, 2, 0); r.kill(2, 0); frame(t, r, f, 6);         // seat 2 dies: the key falls to the floor
      key(r, 3, 8); frame(t, r, f, 5);                       // seat 3 picks it up from the floor: not a steal
      goal_round(t, r, f, 3, true);
      CHECK(t.view().seat[2].key_expert == 0 && t.view().seat[2].key_steals == 2);      // eliminated with the key: no goal for it
      CHECK(t.view().seat[3].key_expert == 1 && t.view().seat[3].key_steals == 2 && t.view().seat[3].goals == 2);   // the floor pick-up: a goal, no theft
      next_round(t, r, f);
      // round 6: a steal in one round, the goal in the next: nothing carries over a round boundary
      key(r, 1, 8); frame(t, r, f, 5);
      key(r, 1, 0); key(r, 0, 8); frame(t, r, f, 5);          // seat 0 steals in round 6, no goal
      next_round(t, r, f);                                    // round 7: seat 0 takes the key from the floor and reaches the goal
      key(r, 0, 8); frame(t, r, f, 5);
      const int before = t.view().seat[0].key_expert;
      goal_round(t, r, f, 0, true);
      CHECK(t.view().seat[0].key_expert == before);
      next_round(t, r, f);
      // round 8: the steal and the goal in ONE frame (the door sits next to the carrier) counts; the key byte already 0 at the goal frame
      // (the door may take the key in the frame the flag rises) counts too
      key(r, 1, 8); frame(t, r, f, 5);
      key(r, 1, 0); key(r, 2, 8); r.w8(r.bomber(2) + 0x2B4, 1); r.w16(kr::kDecided, 959); frame(t, r, f, 3);
      CHECK(t.view().seat[2].key_expert == 1);
      next_round(t, r, f);
      key(r, 1, 8); frame(t, r, f, 5);
      key(r, 1, 0); key(r, 3, 8); frame(t, r, f, 5);
      const int s3_before = t.view().seat[3].key_expert;
      goal_round(t, r, f, 3, false);                          // the key byte drops to 0 in the goal frame
      CHECK(t.view().seat[3].key_expert == s3_before + 1);
      r.scene(0x13); frame(t, r, f);
      r.scene(0x14); frame(t, r, f);
      const UiKarne k = t.view();
      CHECK(k.show && k.key_mode);
      const KarneRow ex = R(karne_rows(k), KarneRowKind::KeyExpert);
      CHECK(ex.any);
      uint32_t best = 0;
      for (int s2 = 0; s2 < 4; ++s2) best = std::max<uint32_t>(best, k.seat[size_t(s2)].key_expert);
      CHECK(ex.value == best && best >= 1);
      for (int s2 = 0; s2 < 4; ++s2) CHECK(((ex.mask >> s2) & 1u) == (k.seat[size_t(s2)].key_expert == best ? 1u : 0u));   // ties as the other rows
    }
  }
  // ── ruling 126: both key stages show the key rows, by stage id alone (mode 0) and by mode 4; a plain stage does not ──
  for (uint32_t stage : {16u, 17u, 5u}) {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4, 0);
    r.w32(kr::kRules, stage << 16);
    frame(t, r, f, 3);
    CHECK(t.view().key_mode == (stage == 16u || stage == 17u));
  }
  // ── rows: ties, "nobody", the key rows only in key mode ─────────────────────────────────────────────────────────
  {
    UiKarne k;
    k.n_players = 3;
    k.rounds = 2;
    for (int s = 0; s < 3; ++s) k.seat[size_t(s)].present = true;
    auto rows = karne_rows(k);
    CHECK(rows.size() == 17);
    for (const KarneRow& r : rows) CHECK(!r.any);            // an empty game: nobody leads anything
    k.seat[0].steps = k.seat[1].steps = k.seat[2].steps = 100;
    rows = karne_rows(k);
    CHECK(R(rows, KarneRowKind::MostWalked).any && karne_mask_count(R(rows, KarneRowKind::MostWalked).mask) == 3 && !R(rows, KarneRowKind::LeastWalked).any);   // all equal: nobody walked "least"
    k.seat[2].steps = 40;
    rows = karne_rows(k);
    CHECK(R(rows, KarneRowKind::LeastWalked).any && R(rows, KarneRowKind::LeastWalked).mask == (1u << 2) && R(rows, KarneRowKind::LeastWalked).value == 40);
    k.seat[1].kills = 2; k.seat[2].kills = 2; k.seat[0].streak = 1; k.seat[1].streak = 2;
    rows = karne_rows(k);
    CHECK(karne_mask_count(rows[2].mask) == 2 && rows[2].value == 2);
    CHECK(rows[1].any && rows[1].mask == (1u << 1));          // streak needs >= 2
    k.key_mode = true;
    CHECK(karne_rows(k).size() == 21);
  }
  // ── [CILA-UI, ruling 161] Baş belası (one rival killed most often, >= 2) and Ölüler kulübü (most time dead) ──────
  {
    UiKarne k;
    k.n_players = 4;
    for (int s = 0; s < 4; ++s) k.seat[size_t(s)].present = true;
    CHECK(!R(karne_rows(k), KarneRowKind::Nemesis).any && !R(karne_rows(k), KarneRowKind::DeadClub).any);
    k.seat[1].kills_on[2] = 1; k.seat[0].kills_on[3] = 1;                // one kill on a rival is not a nemesis
    CHECK(!R(karne_rows(k), KarneRowKind::Nemesis).any);
    k.seat[1].kills_on[2] = 3; k.seat[1].kills_on[0] = 2; k.seat[0].kills_on[3] = 3;   // [KARNE-2] owner 22 Nov: three kills are still below the threshold
    CHECK(!R(karne_rows(k), KarneRowKind::Nemesis).any && kNemesisMin == 4);
    k.seat[1].kills_on[2] = 4;                                          // seat 1 killed seat 2 four times
    KarneRow n = R(karne_rows(k), KarneRowKind::Nemesis);
    CHECK(n.any && n.mask == (1u << 1) && n.value == 4 && n.victim[1] == 2);
    k.seat[0].kills_on[3] = 4;                                          // a tie: both killers lead, each with its rival
    n = R(karne_rows(k), KarneRowKind::Nemesis);
    CHECK(n.mask == uint8_t((1u << 0) | (1u << 1)) && n.victim[0] == 3 && n.victim[1] == 2);
    k.seat[3].present = false;                                          // a rival that is not in the game does not count
    n = R(karne_rows(k), KarneRowKind::Nemesis);
    CHECK(n.mask == (1u << 1) && n.value == 4);
    // Ölüler kulübü: the value is tenths of a second; under one second nobody
    k.seat[0].dead_frames = 50;
    CHECK(!R(karne_rows(k), KarneRowKind::DeadClub).any);
    k.seat[0].dead_frames = 1196; k.seat[2].dead_frames = 600;          // 20.0 s and 10.0 s (59.8261 fps)
    KarneRow d = R(karne_rows(k), KarneRowKind::DeadClub);
    CHECK(d.any && d.mask == 1u && d.value == 200);
    k.seat[2].dead_frames = 1196;
    CHECK(karne_mask_count(R(karne_rows(k), KarneRowKind::DeadClub).mask) == 2);
    // the split over the two panels
    CHECK(karne_left_count(10) == 5 && karne_left_count(11) == 6 && karne_left_count(13) == 7 && karne_left_count(14) == 7 && karne_left_count(0) == 0);
  }
  // ── [KARNE-2, owner 22 Nov] the seven titles of the old draft on synthetic RAM: counts and rows ─────────────────────
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    frame(t, r, f, 3);
    // Bomba fabrikası: the game's counter S+0x20 (u16[8], monotone in the round)
    r.w16(kr::kBombsSetTable + 2 * 1, 4);
    r.w16(kr::kBombsSetTable + 2 * 3, 2);
    frame(t, r, f);
    r.w16(kr::kBombsSetTable + 2 * 1, 7);
    frame(t, r, f);
    // Atıcı: the game's throw counter S+0xB4; kicks (S+0xA4) are not counted
    r.w16(kr::kThrowsTable + 2 * 2, 3);
    r.w16(kr::kKicksTable + 2 * 0, 9);
    frame(t, r, f);
    // seat 0 dies to its own bomb: Kendi kendinin düşmanı (killer byte = own number 1)
    r.put_bomb(0, 1, 1, 3, 3, 0, 0, 0, 0);
    frame(t, r, f);
    r.kill(0, 1);
    frame(t, r, f, 2);
    // seat 1 dies to seat 2's bomb (number 3): Hedef tahtası for seat 1, a kill for seat 2
    r.put_bomb(1, 3, 2, 3, 3, 0, 0, 0, 0);
    frame(t, r, f);
    r.kill(1, 3);
    frame(t, r, f, 2);
    // seat 3 dies to seat 2's REVENGE bomb (bit 7 of the killer byte): seat 2 is dead? no: seat 2 is alive here, the flag alone counts
    r.put_bomb(2, 3, 4, 3, 3, 0, 0, 0, 0);
    frame(t, r, f);
    r.kill(3, 3 | 0x80);
    frame(t, r, f, 2);
    // the round is decided: alive time stops
    r.w16(kr::kDecided, 959);
    const uint32_t alive2_before = t.view().seat[2].alive_frames;
    frame(t, r, f, 30);
    CHECK(t.view().seat[2].alive_frames == alive2_before);
    r.scene(0x13);
    frame(t, r, f);
    r.scene(0x14);
    frame(t, r, f);
    const UiKarne k = t.view();
    CHECK(k.show && k.rounds == 1);
    CHECK(k.seat[1].bombs_set == 7 && k.seat[3].bombs_set == 2 && k.seat[0].bombs_set == 0);
    CHECK(k.seat[2].throws == 3 && k.seat[0].throws == 0);                 // kicks do not count
    CHECK(k.seat[0].self_kills == 1 && k.seat[0].deaths == 1 && k.seat[0].kills == 0);
    CHECK(k.seat[1].self_kills == 0 && k.seat[1].deaths == 1 && k.seat[3].deaths == 1 && k.seat[2].deaths == 0);
    CHECK(k.seat[2].kills == 2 && k.seat[2].grave_kills == 1 && k.seat[0].grave_kills == 0);
    CHECK(k.seat[2].alive_frames > k.seat[0].alive_frames && k.seat[2].alive_frames > 0);
    // the rows
    const std::vector<KarneRow> rows = karne_rows(k);
    CHECK(R(rows, KarneRowKind::SelfEnemy).any && R(rows, KarneRowKind::SelfEnemy).mask == 1u && R(rows, KarneRowKind::SelfEnemy).value == 1);
    CHECK(R(rows, KarneRowKind::TargetBoard).any && karne_mask_count(R(rows, KarneRowKind::TargetBoard).mask) == 2 && R(rows, KarneRowKind::TargetBoard).value == 1);   // seats 1 and 3, once each
    CHECK(R(rows, KarneRowKind::GraveShooter).mask == (1u << 2) && R(rows, KarneRowKind::GraveShooter).value == 1);
    CHECK(R(rows, KarneRowKind::BombFactory).mask == (1u << 1) && R(rows, KarneRowKind::BombFactory).value == 7);
    CHECK(R(rows, KarneRowKind::Thrower).mask == (1u << 2) && R(rows, KarneRowKind::Thrower).value == 3);
    CHECK(R(rows, KarneRowKind::Untouchable).mask == (1u << 2));             // only seat 2 never died
    CHECK(!R(rows, KarneRowKind::Survivor).any || R(rows, KarneRowKind::Survivor).mask == (1u << 2));   // 9 frames: under one second = the dash
    CHECK(!R(rows, KarneRowKind::Survivor).any);
    // the cross-checks: the tracker's own bomb count (distinct bombs seen) and the flag counters
    CHECK(t.debug().revenge_flag_deaths == 1 && t.debug().killer_dead_credits == 0);
    const std::string js = t.json();
    CHECK(js.find("\"bombs_set\":[0,7,0,2,") != std::string::npos && js.find("\"grave_kills\":[0,0,1,0,") != std::string::npos &&
          js.find("\"revenge_flag_deaths\":1") != std::string::npos);
  }
  // ── [KARNE-2] row rules on a hand-made card: Hayatta kalma uzmanı (>= 1 s), Dokunulmaz (all or nobody = the dash) ──────
  {
    UiKarne k;
    k.n_players = 4;
    k.rounds = 3;
    for (int s = 0; s < 4; ++s) k.seat[size_t(s)].present = true;
    CHECK(!R(karne_rows(k), KarneRowKind::Untouchable).any);                 // nobody died at all: the whole table is untouchable, so none stands out
    k.seat[0].deaths = 2; k.seat[1].deaths = 1; k.seat[2].deaths = 0; k.seat[3].deaths = 0;
    KarneRow u = R(karne_rows(k), KarneRowKind::Untouchable);
    CHECK(u.any && u.mask == uint8_t((1u << 2) | (1u << 3)));                // several: all of them are shown
    k.seat[2].deaths = 1; k.seat[3].deaths = 1;
    CHECK(!R(karne_rows(k), KarneRowKind::Untouchable).any);                 // everybody died at least once
    k.rounds = 0;
    k.seat[3].deaths = 0;
    CHECK(!R(karne_rows(k), KarneRowKind::Untouchable).any);                 // no counted round: no title
    // Survivor: the value is tenths of a second like the Ölüler kulübü
    k.seat[1].alive_frames = 50;
    CHECK(!R(karne_rows(k), KarneRowKind::Survivor).any);
    k.seat[1].alive_frames = 1196; k.seat[2].alive_frames = 600;
    KarneRow sv = R(karne_rows(k), KarneRowKind::Survivor);
    CHECK(sv.any && sv.mask == (1u << 1) && sv.value == 200);
    // Hedef tahtası = the victim's column of kills_on (other players' kills only)
    k.seat[0].kills_on[2] = 2; k.seat[1].kills_on[2] = 1; k.seat[3].kills_on[1] = 2;
    KarneRow tb = R(karne_rows(k), KarneRowKind::TargetBoard);
    CHECK(tb.any && tb.mask == (1u << 2) && tb.value == 3);
    // the split of the full card: 17 rows 9 / 8, 18 rows 9 / 9, 20 rows 10 / 10, 21 rows 11 / 10
    CHECK(karne_left_count(17) == 9 && karne_left_count(18) == 9 && karne_left_count(20) == 10 && karne_left_count(21) == 11);
  }
  // ── the Turkish accusative suffix after the apostrophe ───────────────────────────────────────────────────────────
  {
    const std::pair<const char*, const char*> cases[] = {
        {"Mert", "i"},   {"Ekin", "i"},     {"sinan", "\xC4\xB1"}, {"Ay\xC5\x9F" "e", "yi"}, {"Ali", "yi"},  {"tkn", "yi"},
        {"CPU", "yu"},   {"Bartholomew", "i"}, {"G\xC3\xB6kçe", "yi"}, {"Murat", "\xC4\xB1"}, {"Oya", "y\xC4\xB1"}, {"P1", "i"},
        {"P2", "yi"},    {"P3", "\xC3\xBC"},  {"P6", "y\xC4\xB1"},   {"P9", "u"},          {"\xC5\x9E" "ule", "yi"}, {"Kerem", "i"},
        {"Burak", "\xC4\xB1"}, {"Ufuk", "u"}, {"\xC3\x96mer", "i"}, {"Z\xC3\xBChre", "yi"}, {"", "i"}, {"Mert!", "i"}};
    for (const auto& cs : cases) CHECK(tr_accusative_suffix(cs.first) == cs.second);
  }
  // ── off switch: the tracker reads nothing ────────────────────────────────────────────────────────────────────────
  {
    kr::Tracker t;
    t.set_enabled(false);
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    frame(t, r, f, 5);
    CHECK(t.view().game == 0 && !t.view().show);
  }
  // ── [v3.1 B13] Ölüler Bahsi: the round key, the winners mask at the round's end, undecided rounds, draws, the serial ──────
  {
    kr::Tracker t, t2;
    CHECK(t.view().tracker != 0 && t.view().tracker != t2.view().tracker);   // one serial per session
    const uint32_t first = t.view().tracker;
    Ram r;
    uint64_t f = 0;
    CHECK(!t.view().round_open && t.view().results_total == 0);
    // round 0 of game 1 (rounds played = 0): open, key = game 1 << 8 | 0; the round is cut short (no decision, a stale mask)
    r.battle(4);
    r.w16(kr::kRoundsPlayed, 0);
    r.w8(kr::kWinnersMask, 0x08);   // left over from nothing / an earlier round
    frame(t, r, f, 3);
    CHECK(t.view().round_open && t.view().round_key == 0x0100);
    r.scene(0x13);
    frame(t, r, f, 1);
    CHECK(!t.view().round_open && t.view().results_total == 1);
    CHECK(!t.view().results[0].valid && t.view().results[0].winner_mask == 0 && t.view().results[0].key == 0x0100);   // never decided: settles nothing
    CHECK(t.view().seat[3].round_wins == 0);   // [3.7 W-LIDER] a stale mask of an undecided round wins nobody a round
    // round 1: decided, seat 2 wins (the award writes the mask during the battle scene), then the Results scene
    r.battle(4);
    r.w16(kr::kRoundsPlayed, 1);
    frame(t, r, f, 3);
    CHECK(t.view().round_open && t.view().round_key == 0x0101);
    CHECK(t.view().round_tick == 3);   // [3.6 D-KAHIN] the round's tick: the opening tick is 1, a pick made now carries 3
    r.kill(3, 1);                      // seat 3 is dying when the round is decided
    r.w16(kr::kDecided, 959);
    r.w8(kr::kWinnersMask, 0x04);
    frame(t, r, f, 3);
    CHECK(t.view().round_tick == 6);   // the tick runs on after the decision (the round stays open until the scene changes)
    r.w16(r.bomber(0) + 0x1CA, 6);     // seat 0 dies AFTER the decision: still alive at it
    frame(t, r, f, 1);
    r.scene(0x17);
    frame(t, r, f, 1);
    CHECK(t.view().results_total == 2 && t.view().results[1].valid && t.view().results[1].winner_mask == 0x04 && t.view().results[1].key == 0x0101);
    CHECK(t.view().results[1].end_tick == 4);         // [3.6 D-KAHIN] decided on the round's 4th tick
    CHECK(t.view().results[1].alive_end == 0x07);     // seats 0..2 not dying at the decision, seat 3 dying
    CHECK(t.view().round_tick == 0);                  // no round open: nothing to carry
    CHECK(t.view().results[0].end_tick == 0 && t.view().results[0].alive_end == 0);   // the cut-short round: unknown
    CHECK(t.view().seat[2].round_wins == 1 && t.view().seat[0].round_wins == 0 && t.view().seat[3].round_wins == 0);   // [3.7 W-LIDER]
    r.w16(kr::kDecided, 0);
    // round 2: a draw (the game writes mask 0): valid, no winner
    r.battle(4);
    r.w16(kr::kRoundsPlayed, 2);
    frame(t, r, f, 2);
    r.w16(kr::kDecided, 959);
    r.w8(kr::kWinnersMask, 0x00);
    frame(t, r, f, 2);
    r.scene(0x13);
    frame(t, r, f, 1);
    CHECK(t.view().results_total == 3 && t.view().results[2].valid && t.view().results[2].winner_mask == 0 && t.view().results[2].key == 0x0102);
    {   // [3.7 W-LIDER] a draw wins nobody a round; the count survives a save / restore (version 2)
      int wins = 0;
      for (int s = 0; s < 4; ++s) wins += t.view().seat[size_t(s)].round_wins;
      CHECK(wins == 1);
      const std::vector<uint8_t> blob = t.save();
      kr::Tracker back;
      CHECK(back.restore(blob.data(), blob.size()) && back.view().seat[2].round_wins == 1 && back.card_fnv() == t.card_fnv());
    }
    // a second game: The Result, then a battle with rounds played 0: the key's game byte moves on
    r.w16(kr::kDecided, 0);
    r.scene(0x14);
    frame(t, r, f, 2);
    r.battle(4);
    r.w16(kr::kRoundsPlayed, 0);
    frame(t, r, f, 2);
    CHECK(t.view().round_open && t.view().round_key == 0x0200 && t.view().game == 2);
    CHECK(t.view().seat[2].round_wins == 0);   // [3.7 W-LIDER] a new game counts again
    CHECK(t.view().tracker == first && t.view().results_total == 3);   // the serial and the count run on within a session
    // a new session (reset) is a new tracker for the board
    t.reset();
    CHECK(t.view().tracker != first && t.view().results_total == 0 && !t.view().round_open);
    // the ring keeps the newest kBahisResultRing rounds
    kr::Tracker u;
    uint64_t g = 0;
    for (int i = 0; i < kBahisResultRing + 3; ++i) {
      r.w16(kr::kDecided, 0);
      r.battle(4);
      r.w16(kr::kRoundsPlayed, uint16_t(i));
      frame(u, r, g, 1);
      r.w16(kr::kDecided, 959);
      r.w8(kr::kWinnersMask, uint8_t(1u << (i % 4)));
      frame(u, r, g, 1);
      r.scene(0x13);
      frame(u, r, g, 1);
    }
    const UiKarne v = u.view();
    CHECK(v.results_total == uint32_t(kBahisResultRing + 3));
    const uint32_t last = v.results_total - 1;
    CHECK(v.results[last % kBahisResultRing].winner_mask == uint8_t(1u << (last % 4)) && v.results[last % kBahisResultRing].valid);
    // a disabled tracker reports no round
    kr::Tracker off;
    off.set_enabled(false);
    r.battle(4);
    frame(off, r, g, 3);
    CHECK(!off.view().round_open);
  }
  // ── [3.5 CILA-ORTAK] KARNE-3: two bombs of ONE owner whose flames overlap on the victim's cell ─────────────────────
  // The credit is a pure function of the RAM frames: a kicked / thrown flame beats a plain one whatever the table order; among
  // two kicked flames the earlier table slot wins (ring order), the same on every station. One combo per kill, never both.
  {
    // slot_a / slot_b: the table slots of the two bombs; kick_a / kick_b: the kicker numbers (0 = plain); returns the card
    auto run = [](int slot_a, int slot_b, int kick_a, int kick_b) {
      kr::Tracker t;
      Ram r;
      uint64_t f = 0;
      r.battle(4);
      frame(t, r, f, 2);
      // bomb A (cell 2, arm right 2) and bomb B (cell 6, arm left 2) both cover cell 4 of row 3: seat 3 stands there
      if (kick_a) r.put_bomb(slot_a, 1, 2, 3, 2, 0, 0, 0, 0, kick_a);
      if (kick_b) r.put_bomb(slot_b, 1, 6, 3, 2, 0, 0, 0, 0, kick_b);
      frame(t, r, f);
      r.put_bomb(slot_a, 1, 2, 3, 3, 0, 2, 0, 0, kick_a);
      r.put_bomb(slot_b, 1, 6, 3, 3, -2, 0, 0, 0, kick_b);   // arm l is a signed offset
      frame(t, r, f);
      r.kill(3, 1);
      frame(t, r, f);
      return t.view();
    };
    UiKarne k = run(0, 1, 0, 2);   // A plain, B kicked by number 2 (seat 1)
    CHECK(k.seat[0].kills == 1 && k.seat[1].kick_kills == 1 && k.seat[1].combo_kills == 1 && k.seat[0].combo_kills == 0);
    k = run(1, 0, 0, 2);           // the same with the slots swapped: the same credit
    CHECK(k.seat[0].kills == 1 && k.seat[1].kick_kills == 1 && k.seat[1].combo_kills == 1 && k.seat[0].combo_kills == 0);
    k = run(0, 1, 2, 3);           // both kicked (numbers 2 and 3): the first slot's flame is credited, only one combo
    CHECK(k.seat[1].kick_kills == 1 && k.seat[2].kick_kills == 0 && k.seat[1].combo_kills == 1 && k.seat[2].combo_kills == 0);
    k = run(1, 0, 2, 3);           // slots swapped: the other kicker (table order decides, nothing else)
    CHECK(k.seat[2].kick_kills == 1 && k.seat[1].kick_kills == 0 && k.seat[2].combo_kills == 1 && k.seat[1].combo_kills == 0);
    // two trackers fed the same frames agree on every field (what the digests compare between stations)
    const UiKarne k1 = run(0, 1, 2, 3), k2 = run(0, 1, 2, 3);
    bool same = k1.n_players == k2.n_players;
    for (int i = 0; i < 8; ++i)
      same = same && k1.seat[i].kills == k2.seat[i].kills && k1.seat[i].kick_kills == k2.seat[i].kick_kills &&
             k1.seat[i].throw_kills == k2.seat[i].throw_kills && k1.seat[i].combo_kills == k2.seat[i].combo_kills;
    CHECK(same);
  }
  // ── [3.5 OLUM-MATRIS] attribution on the tracker's own reads, then the matrix built from its view: the killer byte decides
  //    (the placer of a kicked bomb, the thrower of a revenge bomb, own number = own bomb, 0 or a number above the player count =
  //    no player cause = "diğer"); the rounds of a game add up; the next game starts from zero ──
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    frame(t, r, f, 3);
    r.kill(1, 1);                                     // seat 0's bomb kills seat 1
    frame(t, r, f, 2);
    r.put_bomb(0, 1, 2, 3, 2, 0, 0, 0, 0, 4);         // seat 0's bomb, kicked by seat 3 ...
    frame(t, r, f);
    r.put_bomb(0, 1, 2, 3, 3, 0, 2, 0, 0, 4);
    frame(t, r, f);
    r.kill(2, 1);                                     // ... kills seat 2: the game credits the placer (seat 0), not the kicker
    frame(t, r, f, 2);
    r.kill(3, 4);                                     // seat 3 by its own bomb
    frame(t, r, f, 6);
    r.scene(0x13);
    frame(t, r, f);
    // round 2 of the same game
    r.battle(4);
    r.w16(kr::kRoundsPlayed, 1);
    frame(t, r, f, 3);
    r.kill(0, 0);                                     // seat 0: no killer byte (a falling block): "diğer" after the wait
    frame(t, r, f, 6);
    r.kill(1, 3 | 0x80);                              // seat 1 by seat 2's revenge bomb (bit 7)
    frame(t, r, f, 2);
    r.kill(2, 7);                                     // seat 2 by "number 7" in a 4-player game: no player of this game
    frame(t, r, f, 6);
    UiKarne k = t.view();
    MatrisView m = matris_build(k);
    CHECK(m.n == 4 && m.round_now == 2 && m.rounds == 1);
    CHECK(m.cell[0][1] == 1 && m.cell[0][2] == 1 && m.cell[3][2] == 0);   // the kicked bomb: the placer's
    CHECK(m.cell[3][3] == 1 && m.kills[3] == 0);                         // own bomb: the diagonal, not a kill
    CHECK(m.cell[2][1] == 1);                                            // the revenge bomb: its thrower
    CHECK(m.has_other && m.other[0] == 1 && m.other[2] == 1 && m.other[1] == 0);
    CHECK(m.died[0] == 1 && m.died[1] == 2 && m.died[2] == 2 && m.died[3] == 1);
    CHECK(m.kills[0] == 2 && m.leader == 0 && m.top.any && m.top.who == 0 && m.top.value == 2);
    CHECK(!m.feud.any && m.self.any && m.self.who == 3);
    // The Result keeps the game's numbers
    r.scene(0x14);
    frame(t, r, f);
    k = t.view();
    CHECK(k.show && matris_build(k).died[1] == 2);
    // the next game (a battle after The Result): every count from zero
    r.battle(4);
    r.w16(kr::kRoundsPlayed, 0);
    frame(t, r, f, 3);
    k = t.view();
    m = matris_build(k);
    CHECK(k.game == 2 && m.round_now == 1 && m.kills[0] == 0 && m.died[1] == 0 && !m.has_other && m.cell[0][1] == 0);
  }
  // ── [3.5 UI-KUCUK, ruling 228; 3.6 D-SAHIP-CEVAP OLM-5 supersedes it, owner 9 Dec 2026] a team battle: a kill on a team mate was counted like
  //    any other kill in 3.5; now it is a death only (the game still credits the placer, the tracker knows the teams from the game's own bytes:
  //    kinds 0x0210E0AC + s != 0, teams 0x0210E0B5 + s: seats 0 and 1 = team 1, seats 2 and 3 = team 2). The opponent kill counts as always ──
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(4);
    for (int s = 0; s < 4; ++s) {
      r.w8(0x0210E0ACu + uint32_t(s), 1);
      r.w8(0x0210E0B5u + uint32_t(s), uint8_t(s / 2));
    }
    frame(t, r, f, 3);
    r.kill(1, 1);    // seat 0 blows up its team mate seat 1: a death, no kill
    frame(t, r, f, 2);
    r.kill(2, 1);    // ... and an opponent, seat 2: a kill
    frame(t, r, f, 6);
    const UiKarne k = t.view();
    CHECK(k.seat[0].kills == 1 && k.seat[0].kills_on[1] == 0 && k.seat[0].kills_on[2] == 1 && k.seat[0].streak == 1);
    const MatrisView m = matris_build(k);
    CHECK(m.cell[0][1] == 0 && m.cell[0][2] == 1 && m.kills[0] == 1 && m.died[1] == 1 && m.died[2] == 1);
    CHECK(m.leader == 0 && m.has_other && m.other[1] == 1 && m.other[2] == 0);   // the team kill is a death with no player cause (the "diğer" row)
  }
  // ── [3.6 D-KARNE, H-148] a round the tally opens while the game's player count still reads lower (the battle's set-up seen half way)
  //    keeps the game's seats: the count grows inside the round, and a later short read never drops seats from the card or the matrix ──
  {
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(8);
    frame(t, r, f, 3);
    r.kill(1, 7);     // seat 6 blows up seat 1
    frame(t, r, f, 6);
    r.scene(0x13);    // the round ends
    frame(t, r, f, 2);
    CHECK(t.view().rounds == 1 && t.view().n_players == 8);
    r.w16(r.bomber(1) + 0x1CA, 1);
    r.w32(kr::kRoundsPlayed, 1);
    r.battle(8);
    r.w8(kr::kPlayerCount, 5);   // round 2 opens with the count at 5 ...
    frame(t, r, f, 2);
    UiKarne k = t.view();
    CHECK(k.n_players == 8 && k.seat[5].present && k.seat[7].present && t.n_short() == 1);
    MatrisView m = matris_build(k);
    CHECK(m.n == 8 && m.kills[6] == 1 && m.cell[6][1] == 1 && !m.has_other);
    r.w8(kr::kPlayerCount, 8);   // ... and reads 8 again
    frame(t, r, f, 2);
    r.kill(2, 8);     // seat 7 blows up seat 2 in round 2
    frame(t, r, f, 6);
    k = t.view();
    m = matris_build(k);
    CHECK(k.n_players == 8 && m.kills[7] == 1 && m.cell[7][2] == 1 && m.died[2] == 1 && !m.has_other);
  }
  {   // the first round of a game opened at a count of 5 that grows to 8 inside the round: the late seats join from that tick
    kr::Tracker t;
    Ram r;
    uint64_t f = 0;
    r.battle(8);
    r.w8(kr::kPlayerCount, 5);
    frame(t, r, f, 2);
    CHECK(t.view().n_players == 5 && !t.view().seat[6].present);
    r.w8(kr::kPlayerCount, 8);
    frame(t, r, f, 1);
    UiKarne k = t.view();
    CHECK(k.n_players == 8 && k.seat[6].present && t.n_grow() == 1);
    r.kill(0, 7);     // seat 6 blows up seat 0: credited (killer < the game's seats)
    frame(t, r, f, 6);
    k = t.view();
    CHECK(k.seat[6].kills == 1 && k.seat[6].kills_on[0] == 1 && k.seat[0].deaths == 1);
  }
  // ── [3.6 D-KARNE, H-137/H-148] a frame-end sample that is not a game tick (a DataSharing session between Steps: the battle's set-up,
  //    the frames after a round) never reads the battle: no round opens, nothing is counted; a round still closes and The Result shows ──
  {
    kr::Tracker t;
    Ram r;
    r.battle(8);
    r.w8(kr::kPlayerCount, 5);   // the set-up half way (another station's frame boundary may fall elsewhere)
    for (int i = 0; i < 4; ++i) t.update(r.r.data(), uint32_t(r.r.size()), uint64_t(i), false);
    CHECK(!t.view().round_open && t.view().n_players == 0 && t.view().seat[0].alive_frames == 0);
    r.w8(kr::kPlayerCount, 8);
    t.update(r.r.data(), uint32_t(r.r.size()), 10, true);   // the first game tick of the battle (a Step): the settled count
    CHECK(t.view().round_open && t.view().n_players == 8 && t.view().seat[7].alive_frames == 1 && t.n_short() == 0 && t.n_grow() == 0);
    t.update(r.r.data(), uint32_t(r.r.size()), 11, false);   // a frame-end sample inside the round counts nothing
    CHECK(t.view().seat[7].alive_frames == 1);
    r.scene(0x14);   // The Result, seen by a frame-end sample: the round closes and the card shows
    t.update(r.r.data(), uint32_t(r.r.size()), 12, false);
    CHECK(!t.view().round_open && t.view().rounds == 1 && t.view().show);
  }
  // ── [3.6 D-KARNE] the card as JSON (ui/karne_card.h, the `karne_card` debug command and tools/b5r_karne.py): rows by name, the matrix,
  //    deterministic bytes for equal tallies ──
  {
    kr::Tracker a, b;
    Ram r;
    uint64_t fa = 0, fb = 0;
    r.battle(4);
    frame(a, r, fa, 3);
    frame(b, r, fb, 3);
    r.kill(2, 1);
    frame(a, r, fa, 6);
    frame(b, r, fb, 6);
    r.scene(kr::kSceneTheResult);
    frame(a, r, fa, 2);
    frame(b, r, fb, 2);
    const std::string ja = karne_card_json(a.view()), jb = karne_card_json(b.view());
    CHECK(ja == jb);
    CHECK(ja.find("\"show\":true") != std::string::npos && ja.find("\"n\":4") != std::string::npos);
    CHECK(ja.find("{\"row\":\"kills\",\"any\":true,\"value\":1,\"mask\":1}") != std::string::npos);
    CHECK(ja.find("\"matris\":{\"n\":4,\"cell\":[[0,0,1,0],[0,0,0,0],[0,0,0,0],[0,0,0,0]]") != std::string::npos);
    CHECK(ja.find("\"top\":{\"any\":true,\"who\":0,\"whom\":-1,\"value\":1,\"others\":0}") != std::string::npos);
    CHECK(ja.find("kumarbaz") == std::string::npos);
  }
  // ── [3.6 D-SAHIP-CEVAP OLM-5 + K9] killing a team mate is no kill (a death only); the killer of each seat's last death is on the card ──
  {
    constexpr uint32_t kKinds = 0x0210E0ACu, kTeams = 0x0210E0B5u;
    // team setting: the seats' kinds (1 human, 4 COM) and teams (0..3, 4 none); the same bytes the game writes at Set Players -> OK
    auto set_teams = [](Ram& r, std::initializer_list<int> teams) {
      int s = 0;
      for (int t : teams) {
        r.w8(kKinds + uint32_t(s), 1);
        r.w8(kTeams + uint32_t(s), uint8_t(t));
        ++s;
      }
    };
    // a 4-player battle with the teams given; seat 0 (number 1) blows up seat 1 (a team mate when teams are on), then seat 2 (an enemy)
    auto play = [&](bool teams_on) {
      kr::Tracker t;
      Ram r;
      uint64_t f = 0;
      r.battle(4);
      if (teams_on) set_teams(r, {0, 0, 1, 1});
      frame(t, r, f, 3);
      r.put_bomb(0, 1, 2, 3, 3, 0, 3, 0, 0, /*kicker*/ 3);   // seat 0's bomb in its flame, kicked by seat 2 (number 3): covers cells 2..5, row 3
      frame(t, r, f);
      r.kill(1, 1);   // seat 1 (cell 2) dies to number 1
      frame(t, r, f, 4);
      UiKarne k = t.view();
      std::array<UiKarne, 2> out{k, k};
      r.kill(2, 1);   // seat 2 (cell 3) dies to number 1
      frame(t, r, f, 4);
      r.kill(3, 4);   // seat 3 (cell 4) dies to its own bomb (number 4)
      frame(t, r, f, 4);
      out[1] = t.view();
      return std::make_pair(out, t.debug());
    };
    {   // teams {0, 0, 1, 1}: seat 1 is seat 0's team mate
      const auto [k, dbg] = play(true);
      CHECK(k[0].seat[0].kills == 0 && k[0].seat[0].kills_on[1] == 0 && k[0].seat[0].streak == 0 && k[0].seat[1].deaths == 1);   // a death, no kill
      CHECK(k[0].seat[2].kick_kills == 0 && k[0].seat[2].combo_kills == 0 && k[0].seat[0].kick_kills == 0);                       // no kick credit either
      CHECK(dbg.team_kill_deaths[1] == 1 && dbg.self_kills[1] == 0 && dbg.no_killer_deaths == 0);
      CHECK(k[0].death_killer[1] == 0 && k[0].death_killer[0] == -1 && k[0].death_killer[2] == -1);                              // the killer is still named
      // the enemy kill (seat 2, team 1) and the self-kill (seat 3) are what they were
      CHECK(k[1].seat[0].kills == 1 && k[1].seat[0].kills_on[2] == 1 && k[1].seat[0].streak == 1 && k[1].seat[0].kills_on[1] == 0);
      CHECK(k[1].seat[3].self_kills == 1 && k[1].seat[3].deaths == 1 && k[1].seat[2].deaths == 1 && k[1].seat[1].deaths == 1);
      CHECK(k[1].death_killer[2] == 0 && k[1].death_killer[3] == 3 && k[1].death_killer[1] == 0);   // a self-kill names the seat itself
      CHECK(dbg.team_kill_deaths[3] == 0 && dbg.deaths[1] == 1);
      // the Kim kimi matrix: the team kill is a death with no player cause ("diğer"), no cell
      const MatrisView mv = matris_build(k[1]);
      CHECK(mv.cell[0][1] == 0 && mv.cell[0][2] == 1 && mv.other[1] == 1 && mv.kills[0] == 1 && mv.died[1] == 1);
    }
    {   // the same play with no team bytes: seat 1's death is a kill like always (3.5 behaviour), the kick credit goes to seat 2
      const auto [k, dbg] = play(false);
      CHECK(k[0].seat[0].kills == 1 && k[0].seat[0].kills_on[1] == 1 && k[0].seat[0].streak == 1 && k[0].seat[2].kick_kills == 1);
      CHECK(dbg.team_kill_deaths[1] == 0);
      CHECK(k[0].death_killer[1] == 0);
    }
    {   // a team battle with a COM seat and a seat on no team (kind 1 team 4): the unassigned seat fights alone, so its kills count
      kr::Tracker t;
      Ram r;
      uint64_t f = 0;
      r.battle(4);
      set_teams(r, {0, 0, 4, 1});
      r.w8(kKinds + 1, 4);   // seat 1 is a COM
      frame(t, r, f, 3);
      r.kill(0, 3);   // seat 2 (no team) kills seat 0: a kill
      frame(t, r, f, 4);
      r.kill(1, 1);   // seat 0 (dead, team 0) kills its COM team mate seat 1: a death only
      frame(t, r, f, 4);
      UiKarne k = t.view();
      CHECK(k.seat[2].kills == 1 && k.seat[2].kills_on[0] == 1 && k.seat[0].kills == 0 && k.seat[1].deaths == 1 && t.debug().team_kill_deaths[1] == 1);
      CHECK(k.seat[0].grave_kills == 0);
    }
    {   // bytes that are not a team battle: every seat on one team (not allowed by the game) and all seats "no team"
      kr::Tracker t;
      Ram r;
      uint64_t f = 0;
      r.battle(4);
      set_teams(r, {0, 0, 0, 0});
      frame(t, r, f, 3);
      r.kill(1, 1);
      frame(t, r, f, 4);
      CHECK(t.view().seat[0].kills == 1 && t.debug().team_kill_deaths[1] == 0);
      kr::Tracker t2;
      Ram r2;
      uint64_t f2 = 0;
      r2.battle(4);
      set_teams(r2, {4, 4, 4, 4});
      frame(t2, r2, f2, 3);
      r2.kill(1, 1);
      frame(t2, r2, f2, 4);
      CHECK(t2.view().seat[0].kills == 1 && t2.debug().team_kill_deaths[1] == 0);
    }
    {   // the killers belong to a round: a new round forgets them; a death with no player cause (killer byte 0) says -1; equal on two stations
      kr::Tracker a, b;
      Ram r;
      uint64_t fa = 0, fb = 0;
      r.battle(4);
      frame(a, r, fa, 3);
      frame(b, r, fb, 3);
      r.kill(1, 1);
      r.kill(2, 0);
      frame(a, r, fa, 6);
      frame(b, r, fb, 6);
      UiKarne k = a.view();
      CHECK(k.death_killer[1] == 0 && k.death_killer[2] == -1 && k.death_killer[0] == -1 && k.death_killer == b.view().death_killer);
      r.scene(0x16);   // the round ends
      frame(a, r, fa, 2);
      CHECK(!a.view().round_open && a.view().death_killer[1] == 0);   // still there for the Son An board that shows now
      Ram r2;
      r2.battle(4);   // the next round: everybody alive again
      r2.w16(kr::kRoundsPlayed, 1);
      frame(a, r2, fa, 2);
      const std::array<int8_t, kMaxPlayers> none{{-1, -1, -1, -1, -1, -1, -1, -1}};
      CHECK(a.view().round_open && a.view().death_killer == none);
    }
  }
  // ── [3.7 P-ANLAR] a bomb's history (Tekme düellosu, Karışık kombo): every kick and throw in order, only for a kill, nothing on disk ──
  {
    // steps: (state, kicker number, holder number); then the flame, and seat `victim` dies by it; the bomb belongs to seat 0
    struct St { int state, kick, hold; };
    auto run = [](const std::vector<St>& steps, int victim, int killer_number, kr::Tracker& t) {
      Ram r;
      uint64_t f = 0;
      r.battle(4);
      frame(t, r, f, 3);
      for (const St& s : steps) {
        r.put_bomb(0, 1, 2, 3, s.state, 0, 0, 0, 0, s.kick, s.hold);
        frame(t, r, f);
      }
      r.put_bomb(0, 1, 2, 3, 3, -2, 3, 0, 0);
      frame(t, r, f);
      if (victim >= 0) r.kill(victim, killer_number);
      frame(t, r, f, 5);
      return t.view();
    };
    auto text = [](const UiKarne& k) {
      std::string s;
      if (k.bomb_kills_total != 1) return "total " + std::to_string(k.bomb_kills_total);
      const UiBombKill& b = k.bomb_kills[0];
      for (int i = 0; i < b.n; ++i) s += std::string(b.link[size_t(i)].thrown ? "t" : "k") + std::to_string(int(b.link[size_t(i)].seat));
      return s + ">" + std::to_string(int(b.victim));
    };
    kr::Tracker t;
    CHECK(text(run({{0, 0, 0}, {2, 2, 0}, {0, 0, 0}, {2, 3, 0}, {0, 0, 0}, {2, 2, 0}, {0, 0, 0}}, 2, 1, t)) == "k1k2k1>2");   // A -> B -> A
    CHECK(t.view().seat[1].kick_kills == 1 && t.view().seat[2].kick_kills == 0);   // the card: the last kicker only, as before
    kr::Tracker t1;   // the same seat again and again (walking against the bomb): one link, so no history
    CHECK(text(run({{2, 2, 0}, {0, 0, 0}, {2, 2, 0}, {0, 0, 0}, {2, 2, 0}, {0, 0, 0}}, 2, 1, t1)) == "total 0");
    kr::Tracker t2;   // thrown by seat 3, kicked by seat 1
    CHECK(text(run({{4, 0, 4}, {5, 0, 4}, {5, 0, 4}, {0, 0, 4}, {2, 2, 4}, {0, 0, 4}}, 2, 1, t2)) == "t3k1>2");
    kr::Tracker t3;   // kicked over without a stop in between, and the placer dies by his own bomb
    CHECK(text(run({{2, 2, 0}, {2, 3, 0}, {0, 0, 0}}, 0, 1, t3)) == "k1k2>0");
    kr::Tracker t4;   // nobody dies
    CHECK(text(run({{2, 2, 0}, {0, 0, 0}, {2, 3, 0}, {0, 0, 0}}, -1, 0, t4)) == "total 0");
    kr::Tracker t5;   // another seat's bomb killed (no flame of that seat at the cell): not this bomb's history
    CHECK(text(run({{2, 2, 0}, {0, 0, 0}, {2, 3, 0}, {0, 0, 0}}, 2, 4, t5)) == "total 0");
    // the saved tally and the card's digest know nothing of it: a container of an older build loads, and the digest stays comparable
    const std::vector<uint8_t> blob = t.save();
    kr::Tracker back;
    CHECK(kr::Tracker::kSaveVersion == 2 && back.restore(blob.data(), blob.size()) && back.card_fnv() == t.card_fnv() && back.view().bomb_kills_total == 0);
    CHECK(t.json().find("bomb_kills") == std::string::npos);
  }
  std::printf("session_karne_test: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
