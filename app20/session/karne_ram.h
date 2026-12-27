// app20/session/karne_ram.h -- the "Maç Karnesi" tally (v3.1 KARNE, PLAN 8.1 rulings 101-102; docs/v31/w1_KARNE.md).
//
// Plain C++17, std only (no emulator, no SDL): app_tests, session_karne_test and the stub build compile it as is.
// The tracker only READS the 4 MiB ARM9 main RAM (mask 0x3FFFFF) once per game tick (3.6 D-KARNE) and never writes it; every
// device runs its own copy over the same lockstep state. All addresses are the EU YB2P ROM's (the caller checks
// rom_known first). Sources of every offset: docs/evidence/bomb_owner_20261107/REPORT.md (+ static_report.md 3.1-3.3),
// the same RAM reads the Python analysis of the 6 Nov match used (docs/evidence/canli30_20261106/son_mac/tools).
//
// What is counted (the owner's rows, ruling 101):
//   items       bomber +0x1CF (items picked this life) rises, summed
//   kills       victim +0x1D6 low 7 bits = killer number (slot + 1) at the death (+0x1CA becomes 6); the game credits the
//               PLACER of the bomb, also after a kick or a throw (static_report 5b)
//   streak      kills in a row without an own death
//   kick/throw  the killing bomb = a bomb of the credited owner (+0x17C) in its flame (+0x42 == 3) whose arms
//               (+0x16C..+0x16F) cover the victim's cell; its last kicker (+0x17F, latched while the bomb lives) and last
//               holder/thrower (+0x189, latched while held or flying) get the combo credit
//   steps       the game's per-round table 0x02139E20 (cells walked), summed over rounds
//   key mode    holder (+0x1E1 == 8) frames, steals (the key changes hands in one frame), goal flag (+0x2B4)
//   Uzman hırsız [ANAHTAR-KARNE, ruling 206] a steal counts for the seat's chain; the chain survives as long as the seat's key byte
//               stays 8 frame after frame (any frame without the key, a death included, ends it; a new steal starts one); the first
//               frame of a round in which the goal flag of a seat with a live chain rises counts one "expert theft" for it. The chain
//               is checked against the state BEFORE the frame (the door may take the key in the same frame the goal flag rises).
//               Round-local: closing a round clears every chain. A key picked up from the floor starts no chain (not a steal).
//   team kills  [3.6 D-SAHIP-CEVAP OLM-5, owner 9 Dec] in a TEAM battle (the game's team bytes 0x0210E0AC / 0x0210E0B5, the same on every station) a
//               death whose killer is on the victim's own team is NOT a kill: the killer's kills, kills_on, streak, kick / throw / combo credit and
//               grave kills do not move. The victim's death still counts (deaths); it is neither a self-kill nor one of "other players'" kills (the
//               Kim kimi matrix files it under "diğer"); Debug::team_kill_deaths counts it. Without teams nothing changes.
//   killer      [3.6 D-SAHIP-CEVAP K9] UiKarne::death_killer: the killer read above, per seat, for the round that is open or was closed last
//   bahis       [v3.1 B13] the Ölüler Bahsi's inputs: the open round's key, and at every round's end the game's winners mask
//               0x0210E1E0 (read at the first frame after the battle scene; only for a round the game decided, so a stale
//               mask of an earlier round is never taken for a cut-short round's result); [3.6 D-KAHIN] the open round's tick
//               count, the tick of the decision and the seats not dying at it (bomber +0x1CA != 6, as alive_frames)
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ui/ui_input.h"

namespace blt2::session::karne {

constexpr uint32_t kRamSize = 0x400000u;

// ── addresses ────────────────────────────────────────────────────────────────────────────────────────────────────
constexpr uint32_t kSceneCur = 0x0210DE00u;       // u32: 0x18 battle, 0x13 Results, 0x14 The Result (end of the game)
constexpr uint32_t kRules = 0x0210E094u;          // u32: stage bits 16..22, mode bits 23..25
constexpr uint32_t kRoundsPlayed = 0x0210E0A0u;   // u16: rounds played (0 during the first round)
constexpr uint32_t kPlayerCount = 0x021375F4u;    // u8, 2..8 in a battle
constexpr uint32_t kSlotTable = 0x02137584u;      // 8 x u32 -> bomber object
constexpr uint32_t kBombTable = 0x0213771Cu;      // 127 x u32 -> bomb object (0 = free)
constexpr int kBombSlots = 127;
constexpr uint32_t kBlockPtr = 0x02139DC0u;       // u32 == 0x02139DC4 while the round statistics block is valid
constexpr uint32_t kBlockSelf = 0x02139DC4u;
constexpr uint32_t kDecided = 0x02139DD0u;        // u16: nonzero from the moment the round is decided until it ends
constexpr uint32_t kBombsSetTable = 0x02139E10u;  // u16[8]: bombs put down this round (S+0x20; == the bomb table, 64/64 slot-rounds) [KARNE-2]
constexpr uint32_t kStepsTable = 0x02139E20u;     // u16[8]: cells walked this round
constexpr uint32_t kKicksTable = 0x02139E94u;     // u16[8]: bombs kicked this round (debug cross-check only)
constexpr uint32_t kThrowsTable = 0x02139EA4u;    // u16[8]: bombs thrown this round (debug cross-check only)
constexpr uint32_t kKillerTable = 0x02139EE4u;    // u8[8]: killer number of each slot (this round's last death)
constexpr uint32_t kWinnersMask = 0x0210E1E0u;    // u8: winners of the last round, bit s = seat s; 0 = a draw (29/29 rounds,
                                                  // docs/evidence/bomb_owner_20261107; v3.1 B13 Ölüler Bahsi)
constexpr uint32_t kSceneBattle = 0x18u;
constexpr uint32_t kSceneTheResult = 0x14u;
constexpr uint32_t kRuleModeKey = 4u;             // (rules >> 23) & 7 == 4: the key / goal stages
// Key stages by the rules word's stage field (bits 16..22, 0-based internal index = menu number - 1): menu 17 "Escape" (plain key:
// find the hidden key and the door; skulls come from blocks) = internal 16, menu 18 (no skulls from blocks; the carried key gives the
// skull curse) = internal 17. Measured: internal 17 with mode 4 (docs/evidence/bomb_owner_20261107/static_report.md); internal 16 is
// the owner's ruling 126 (not measured here). Either one, or any rules mode 4, turns the key rows on.
constexpr uint32_t kKeyStageEscape = 16u;
constexpr uint32_t kKeyStageCurse = 17u;
constexpr uint8_t kKeyHeld = 8u;                  // bomber +0x1E1

class Tracker {
 public:
  Tracker();
  // forget the game (a new session)
  void reset();
  void set_enabled(bool e) { enabled_ = e; }
  bool enabled() const { return enabled_; }
  // After one GAME TICK [3.6 D-KARNE, H-137] (the session calls it where the game has finished a tick: at the next DataSharing Step
  // when the game ticked since the previous one, or once per emulated frame outside DataSharing; never in a lockstep stall frame, so
  // the frame-count rows and the short windows below count the same ticks on every station). `frame` = the session's DS frame
  // counter (debug text only). `tick` = false: a frame-end sample of a session that runs DataSharing while no Step runs (the battle's
  // set-up and the frames after a round, where every station's frame boundary falls elsewhere in the game's work, JIT or interpreter):
  // the battle scene is not read then (no round opens, nothing is counted); the other scenes are (a round closes, The Result shows).
  void update(const uint8_t* ram, uint32_t size, uint64_t frame, bool tick = true);
  // The card as it stands (UiKarne contract in ui/ui_input.h).
  UiKarne view() const;
  // Debug: one JSON object (the `karne` debug command): the tally, the cross-check counters, the guards.
  std::string json() const;
  // [3.6 DURUM-UYGULAMA, H-146] the whole tally as bytes (the host's app blob in a state container) and back (a station that
  // loaded the host's state): every field but this tracker's own serial and enabled flag, so the card, the kill matrix, the
  // rounds' results and the per-frame memory go on exactly from the host's. restore() reads untrusted bytes: exact length,
  // version, every bool 0/1, every count, index and player number (bombs, flames: 0..8) in range; false = nothing changed. Layout: docs/v36/DURUM-UYGULAMA.md §4.
  // [3.7 W-LIDER] version 2: + UiKarneSeat::round_wins after key_expert (a 3.6 blob is refused: a 3.7 room has its own identity)
  static constexpr uint16_t kSaveVersion = 2;
  std::vector<uint8_t> save() const;
  bool restore(const uint8_t* p, size_t n);
  // [3.6 DURUM-UYGULAMA] FNV-1a 64 of the card as every station tallies it (view() without this tracker's serial and the UI's
  // Kâhin fields): equal on every station of a match that saw the same frames; the gates compare it at every boundary
  uint64_t card_fnv() const;
  uint32_t serial() const { return serial_; }
  // [3.6 D-KARNE, H-148] diagnostics, not in json() / save(): rounds opened while the game's player count read lower than the game's
  // seats, and the times the count grew inside an open round (both 0 when every round opens after the battle's set-up)
  uint32_t n_short() const { return n_short_; }
  uint32_t n_grow() const { return n_grow_; }

  // counters of the tally that the card does not show; the tests compare them with the game's own tables
  struct Debug {
    std::array<uint32_t, kMaxPlayers> kicked_bombs{};   // distinct bombs seen kicked, by last kicker
    std::array<uint32_t, kMaxPlayers> thrown_bombs{};   // distinct bombs seen thrown, by thrower
    std::array<uint32_t, kMaxPlayers> game_kicks{};     // the game's own kick counter (round maxima, summed)
    std::array<uint32_t, kMaxPlayers> game_throws{};    // the game's own throw counter
    std::array<uint32_t, kMaxPlayers> deaths{};
    std::array<uint32_t, kMaxPlayers> self_kills{};
    uint32_t no_killer_deaths = 0;
    uint32_t combo_unmatched = 0;                      // deaths with a killer whose bomb could not be found in a flame
    uint32_t battle_frames = 0;
    uint32_t guard_fail_frames = 0;                    // scene 0x18 but the battle guard failed
    std::array<uint32_t, kMaxPlayers> key_events{};    // key taken (0 -> 8) per seat
    // [KARNE-2] cross-checks of the seven titles (the card does not show them)
    std::array<uint32_t, kMaxPlayers> bombs_seen{};    // distinct bombs seen appearing in the bomb table, by owner (vs the game's counter)
    uint32_t revenge_flag_deaths = 0;                  // deaths whose killer byte had bit 7 set (any killer)
    uint32_t killer_dead_credits = 0;                  // kills credited to a killer that was already dead (the other reading of "from the grave")
    uint32_t revenge_bomb_frames = 0;                  // frames with a bomb in state 8 (the code's "revenge bomb") in the table
    // [3.6 D-SAHIP-CEVAP OLM-5] deaths by a killer on the victim's own team (a team battle): deaths, not kills; diagnostics only, not in save()
    std::array<uint32_t, kMaxPlayers> team_kill_deaths{};
  };
  const Debug& debug() const { return d_; }

 private:
  struct Bomb {                      // the latch of one bomb-table slot
    uint32_t ptr = 0;
    uint8_t owner = 0;
    uint16_t fuse = 0;
    uint8_t state = 0;
    uint8_t kicker = 0;              // last kicker's number (slot + 1), 0 = never kicked
    uint8_t holder = 0;              // last holder/thrower's number, valid when `thrown`
    bool thrown = false;
    bool counted_kick = false;
    bool counted_throw = false;
  };
  struct Flame {                     // an exploding bomb in the last frames
    uint8_t owner = 0;
    int8_t col = 0, row = 0;
    int8_t arm[4] = {0, 0, 0, 0};
    uint8_t kicker = 0, holder = 0;
    bool thrown = false;
    uint64_t frame = 0;
  };
  // [3.7 P-ANLAR] every kick and throw of one bomb in their order, for «Öne çıkan anlar» only (UiKarne::bomb_kills): the latches above
  // keep the last kicker / thrower alone. Not in save() (a container is cut where no bomb is live, so kSaveVersion stays and older
  // containers load), not in card_fnv(), not in json()
  struct History {
    uint8_t kick = 0, state = 0;     // the bomb's kicker byte and state one tick before
    uint8_t n = 0;
    std::array<UiBombLink, kBombLinks> link{};
  };
  struct Pending {                   // a death whose killer byte is not written yet
    bool on = false;
    int left = 0;
    int col = 0, row = 0;
  };
  // [KARNE-2] the seven titles' additions, kept apart from the older code (separate functions, called from update())
  void karne2_frame(const uint8_t* ram, uint32_t size, const uint32_t* obj, int n, bool decided);   // per frame, battle only
  void karne2_death(int victim, int killer, bool revenge_flag);   // from on_death
  bool team_mates(int a, int b) const { return a != b && a >= 0 && b >= 0 && a < kMaxPlayers && b < kMaxPlayers && team_[size_t(a)] >= 0 && team_[size_t(a)] == team_[size_t(b)]; }
  void karne2_close_round();                                       // from close_round
  void karne2_fold_view(UiKarne& k) const;                         // from view()

  void start_game();
  void close_round(uint8_t winners_mask);
  void on_death(int s, int killer_number, int col, int row);
  void note_flames(const uint8_t* ram, uint32_t size);
  void note_history(History& h, uint8_t kick, uint8_t state, uint8_t holder) const;   // [3.7 P-ANLAR]

  bool enabled_ = true;
  // game
  uint32_t game_ = 0;
  bool live_ = false;
  bool finished_ = false;            // The Result seen since this game's last round
  bool scene_the_result_ = false;
  int rounds_ = 0;
  int n_ = 0;
  bool key_mode_ = false;
  std::array<UiKarneSeat, kMaxPlayers> seat_{};
  std::array<uint16_t, kMaxPlayers> cur_streak_{};
  // round
  bool round_open_ = false;
  uint32_t round_frames_ = 0;
  // [v3.1 B13] the round's key, whether the game decided it, the closed rounds' results (ring), this tracker's serial
  uint16_t round_key_ = 0;
  bool round_decided_ = false;
  // [3.6 D-KAHIN] the round's decision tick (round_frames_ at the first tick the game marked it decided; 0 = not yet) and the seats
  // alive then: the Ölüler Bahsi's 5-second rule and "the picked player died" (UiBahisResult::end_tick / alive_end). Not in save():
  // a state container is cut on the Results screen, when no round is open (docs/v36/D-KAHIN.md)
  uint32_t round_end_tick_ = 0;
  uint8_t round_alive_end_ = 0;
  uint32_t results_total_ = 0;
  std::array<UiBahisResult, kBahisResultRing> results_{};
  uint32_t serial_ = 0;
  std::array<uint16_t, kMaxPlayers> round_steps_{};
  std::array<uint16_t, kMaxPlayers> round_kicks_{};
  std::array<uint16_t, kMaxPlayers> round_throws_{};
  std::array<uint16_t, kMaxPlayers> round_bombs_{};   // [KARNE-2] the game's bombs-put-down counter, largest value of the round
  std::array<bool, kMaxPlayers> round_goal_{};
  // per frame memory
  std::array<uint8_t, kMaxPlayers> prev_items_{};
  std::array<uint16_t, kMaxPlayers> prev_state_{};
  std::array<bool, kMaxPlayers> have_prev_{};
  std::array<uint8_t, kMaxPlayers> prev_key_{};
  std::array<Pending, kMaxPlayers> pend_{};
  std::array<uint64_t, kMaxPlayers> lost_key_tick_{};   // tick of the last key loss (0 = none)
  // [ANAHTAR-KARNE] who carries the key now (bit s; the card's own read of +0x1E1 == 8) and, per seat, whether the carry that is going on
  // began with a STEAL and has not been interrupted since (a frame without the key ends it): the "Uzman hırsız" chain, round-local
  uint8_t key_now_ = 0;
  std::array<bool, kMaxPlayers> steal_chain_{};
  std::array<Bomb, kBombSlots> bomb_{};
  static constexpr int kFlameRing = 96;     // flames kept (a few frames of up to 127 bombs rarely exceed this)
  std::array<Flame, kFlameRing> flames_{};
  int flame_next_ = 0;
  std::array<History, kBombSlots> hist_{};          // [3.7 P-ANLAR] of bomb_[i] / flames_[i]
  std::array<History, kFlameRing> flame_hist_{};
  uint32_t bomb_kills_total_ = 0;
  std::array<UiBombKill, kBombKillRing> bomb_kills_{};
  uint64_t frame_ = 0;               // the caller's frame counter (text only)
  uint64_t tick_ = 0;                // our own monotone update counter (all logic)
  std::array<bool, kMaxPlayers> final_dead_{};   // the death was tallied; cleared when the bomber lives again
  std::array<bool, kMaxPlayers> dead_before_{};  // final_dead_ at the start of this update: who may still extend a run
  std::array<bool, kMaxPlayers> run_ends_{};     // deaths tallied in this update: their runs end after all its kills are counted
  Debug d_;
  // [3.6 D-SAHIP-CEVAP] the game's team per seat (0..3, -1 = no team / no team battle), read again every battle tick from the lockstep RAM; and
  // the killer of each seat's last death of the round (-1 none; the seat itself = its own bomb), for UiKarne::death_killer. Neither is saved: the
  // team is re-read at once, the killers belong to a round that a state container does not cut (docs/v36/D-SAHIP-CEVAP.md)
  std::array<int8_t, kMaxPlayers> team_{{-1, -1, -1, -1, -1, -1, -1, -1}};
  std::array<int8_t, kMaxPlayers> death_killer_{{-1, -1, -1, -1, -1, -1, -1, -1}};
  uint32_t n_short_ = 0;             // [3.6 D-KARNE] diagnostics only (see n_short())
  uint32_t n_grow_ = 0;
};

}  // namespace blt2::session::karne
