// app20/session/v22_ram.h -- the v2.2 reads of emulated main RAM and the profile-name rule (docs/U3_RAM_V22.md,
// docs/V22_S1.md; PLAN 8.1 rulings 49-50). Track A, session/.
//
// Plain C++17, std only (no emulator, no SDL): app_tests, session_ram_view_test and the stub build compile it as is.
// Every function takes the 4 MiB ARM9 main RAM (mask 0x3FFFFF) as bytes and only READS it; the one place that changes
// emulated RAM is the real session, which applies the (address, value) pairs of ProfileNamer::step with ARM9Write16
// (U3I-5 decision 1b). All addresses belong to the EU YB2P ROM: the caller checks rom_known first.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "ui/ui_input.h"

namespace blt2::session::v22 {

// ── addresses (U3_RAM_V22.md 1) ───────────────────────────────────────────────────────────────────────────────────
constexpr uint32_t kRamSize = 0x400000u;
constexpr uint32_t kSceneCur = 0x0210DE00u;       // u32: 0x01 menus, 0x13 Results, 0x14 The Result, 0x18 battle, ...
constexpr uint32_t kScenePending = 0x0210DE08u;   // u32: 0x24 = nothing queued
constexpr uint32_t kSceneResults = 0x13u;
constexpr uint32_t kSceneNone = 0x24u;
constexpr uint32_t kWlWorkPtr = 0x0210DCFCu;      // u32 -> WLWork (rooms / party)
constexpr uint32_t kSaveWorkPtr = 0x0210DCE8u;    // u32 -> the battle-profile save work (0 until the profile loads)
constexpr uint32_t kSlotKinds = 0x0210E0ACu;      // u8 x8: 0 none, 1 human, 4/5 COM
constexpr uint32_t kSlotTeams = 0x0210E0B5u;      // u8 x8: 0..3 Team 1..4, 4 none

constexpr uint16_t kKeyA = 1u << 0;               // DS key bits (wp2 sdl_io)
constexpr uint16_t kKeyB = 1u << 1;
// [3.7 T-CILA6 TURBO-FIRLATMA, ruling 357] what the turbo bomb reads of the local player (read_turbo_seat), beside the scene it reads
// (kSceneCur). The Maç Karnesi's addresses (karne_ram.h keeps its own copy; docs/evidence/bomb_owner_20261107 static_report §3).
// V-SABIT class (B): a player-visible feature (the turbo bomb).
constexpr uint32_t kTbSlotTable = 0x02137584u;    // 8 x u32 -> bomber object, index = seat (DS aid); bomber +0x04 / +0x06 s16 field px
constexpr uint32_t kTbBombTable = 0x0213771Cu;    // 127 x u32 -> bomb object (0 = free); bomb +0x10 / +0x14 s32 (px in bits 8..23),
constexpr int kTbBombSlots = 127;                 //   +0x42 state (2 kicked, 3 flame, 4 held, 5 thrown, 8 revenge), +0x189 holder (seat + 1)
constexpr uint32_t kTbBlockPtr = 0x02139DC0u;     // u32 == kTbBlockSelf while the round statistics block is valid
constexpr uint32_t kTbBlockSelf = 0x02139DC4u;
constexpr uint32_t kTbBombsSet = 0x02139E10u;     // u16[8]: bombs put down this round, by seat (valid with the block)

// a main-RAM pointer as the game stores it: 0x02000000..0x023FFFFF, 4-aligned
bool ram_pointer(uint32_t p);

// ── [3.7 T-CILA6 TURBO-FIRLATMA] the turbo bomb only PUTS DOWN bombs (ruling 357) ─────────────────────────────────────────────
// The local player's seat as the turbo sees it before a frame: `stand` = a bomb lies at rest on the player's cell (field px >> 4 of the
// bomber and of the bomb; not kicked, in flame, held, thrown or a revenge bomb), `carry` = the player holds a bomb (+0x42 == 4, holder
// == seat + 1), `placed` = the game's bombs-put-down counter of the seat this round (counter_ok: the block is valid). valid = false:
// no bomber object for the seat (menus, a seat without a player).
struct TurboSeat {
  bool valid = false;
  bool stand = false;
  bool carry = false;
  bool counter_ok = false;
  uint16_t placed = 0;
  int col = -1, row = -1;
};
TurboSeat read_turbo_seat(const uint8_t* ram, uint32_t size, int seat);
// the local station's seat: WLWork +0x12E & 7 in a room / Party match session (WLWork +0x12F == 7), else 0 (single player: P1)
int read_own_seat(const uint8_t* ram, uint32_t size);

// The pulse rule. While the bomb key is held where the turbo acts (`active`: the setting / room on, the battle scene) and the player
// neither stands on a bomb nor carries one, the turbo presses A for at least `half` frames and keeps it down until the placement shows
// in RAM (the seat's counter rose, or the player stands on the new bomb) or `wait` frames passed, then lets it up `half` frames, and
// again. The game sees the key L frames late (the lockstep key delay), so a fixed rhythm would send its next press onto the bomb just
// put down: with the glove that LIFTS it. On a bomb or carrying one the turbo does not act (on = false): the real key passes through
// (hold -> lift and keep, release -> throw), and a turbo that resumes with the key down starts with a release (no lift from a stale
// press). A bomb that shows under the player while the turbo has A up (a press let up before its bomb showed, a bomb landing on the
// player) keeps A up until the player lets the key go: the turbo's release never turns into a press on that bomb. `wait` = the frames the placement took the last times (the most seen, + kWaitSlack, at most kWaitMax), kWaitUnknown before
// any (a returning seat: kWaitUnknownRejoin, its keys go through the relay). Pure: no clock, no RAM; one call per emulated frame.
class BombTurboRule {
 public:
  static constexpr uint32_t kWaitUnknown = 16, kWaitUnknownRejoin = 24, kWaitSlack = 3, kWaitMax = 30;
  struct Out {
    bool on = false;   // the turbo sets A this frame (false: A as the player holds it)
    bool a = false;    // A pressed (with on)
  };
  Out step(bool held, bool active, int half, const TurboSeat& s, bool rejoin_seat = false);
  void reset() { *this = BombTurboRule(); }
  uint32_t learned() const { return learned_; }       // frames from a press to its placement (the most seen; 0 = none yet)
  uint64_t passes() const { return pass_frames_; }   // frames the real key passed through (on a bomb / carrying)
  uint64_t stands() const { return stand_frames_; }   // of them, standing on a bomb
  uint64_t carries() const { return carry_frames_; }
  uint64_t placed_seen() const { return placed_seen_; }   // placements the rule saw after its presses
  uint64_t timeouts() const { return timeouts_; }         // presses let up without a placement seen

 private:
  enum class Ph : uint8_t { Idle, Press, Release };
  void begin_press(const TurboSeat& s);
  Out step_(bool held, bool active, int half, const TurboSeat& s, bool rejoin_seat);
  Ph ph_ = Ph::Idle;
  uint32_t n_ = 0;          // frames in the phase
  uint32_t since_ = 0;      // frames since the last press began (counts on through its release)
  bool open_ = false;       // the last press's placement not seen yet
  bool counter0_ = false;
  uint16_t placed0_ = 0;
  bool pass_prev_ = false;  // the previous frame passed the real key through
  bool up_latch_ = false;   // passing through, but A stays up until the key is let go (the turbo had it up)
  Out last_;                // the previous frame's output
  uint32_t learned_ = 0;
  uint64_t pass_frames_ = 0, stand_frames_ = 0, carry_frames_ = 0, placed_seen_ = 0, timeouts_ = 0;
};

// ── V21-OK: the round-end waiting screen (U3_RAM_V22.md 3) ───────────────────────────────────────────────────────
struct OkFrame {
  bool waiting = false;        // Results shown, not released yet: scene 0x13 && pending 0x24
  bool room = false;           // WLWork phase 7 (a room or a party match session)
  uint8_t members = 0;         // aid bitmap, WLWork +0 (| 1: aid 0 = the host); room only
  uint8_t pressed = 0;         // aids whose shared record flag (WLWork +0x1CC +0x20*aid +0x0A) has bit 2; room only
  int own_aid = 0;             // WLWork +0x12E
  bool local_pressed = false;  // WLWork +0x13A != 0 or comm +0x131 == 9: this station entered the start barrier
};
OkFrame read_ok(const uint8_t* ram, uint32_t size);

enum class OkMode : uint8_t { Single, Party, Room };

// UiOkWait from the per-frame reads. Room: one mark per member aid (the seat; lobby slot != aid in general, the app maps them with UiSeatMap, ui_input.h), Pressed sticky until the screen goes;
// Party (Y1): only P1 (the console decides; the virtual players copy the host's bit); Single: P1 only. `local_a` = the
// local player pressed A since the previous update (it restarts the reminder clock, see UiOkWait::seconds).
class OkTracker {
 public:
  void update(const OkFrame& f, OkMode mode, double now_s, bool local_a);
  UiOkWait view(double now_s) const;
  void reset() { *this = OkTracker(); }
  const OkFrame& last() const { return f_; }
  uint8_t sticky() const { return sticky_; }

 private:
  bool active_ = false;
  double since_ = 0;
  uint8_t sticky_ = 0;
  OkFrame f_;
  OkMode mode_ = OkMode::Single;
};

// ── [v3-t1] F1 (ruling 69): the round-start countdown (docs/V3_HOST_ROUNDOK_PLAN.md 3 F1 and 11, docs/V3_T1.md) ──
// After the host (aid 0) pressed OK on a round's Results, every station counts kRoundOkSets consumed DataSharing sets;
// then each station still waiting presses A for its own player through its own input (publish_input), never a RAM
// write. The deadline is an index in the consumed-set stream, so it never depends on the wall clock and every station
// shows the same countdown at the same set. When everyone presses earlier the game starts the round at once, as today.
constexpr uint32_t kRoundOkSets = 598;          // deadline after aid 0's bit-2 rise (10.00 s at 59.8261 sets/s; ruling 99, was 897 = 14.99 s)
constexpr uint32_t kRoundOkRetrySets = 240;     // a try is checked this many sets after its first A set (> the
                                                // deciding round's own bit-2 delay 2L + 136 = 154 at L = 9)
constexpr uint32_t kRoundOkDeferSets = 240;     // a human A edge this recent defers a due injection (once per episode)
constexpr int kRoundOkMaxTries = 3;
constexpr uint32_t kRoundOkReleaseSets = 2;     // try 1: A, LEFT and RIGHT forced released (an A edge needs a release)
constexpr uint32_t kRoundOkPressSets = 2;       // every try: A held (1 set is enough, E-ROUNDOK E3)
constexpr uint32_t kRoundOkRightSets = 1;       // tries 2 and 3: RIGHT (A released) toggles the Results cursor
constexpr double kDsSetsPerSecond = 59.8261;    // DS frame rate = one set per frame without stalls
constexpr uint16_t kKeyRight = 1u << 4;
constexpr uint16_t kKeyLeft = 1u << 5;

// What one emulated frame left in RAM (read after it ran): Results waiting, own aid, aid 0's and the own shared record
// flag, the barrier. Read whether or not the screen waits (the bit-2 edge is followed in every consumed record).
struct RoundOkRead {
  bool waiting = false;        // read_ok: scene 0x13, pending 0x24, WLWork phase 7 (a room's or party's match session)
  int own_aid = 0;             // WLWork +0x12E
  uint8_t aid0_flag = 0;       // aid 0's shared record flag, WLWork +0x1CC +0x0A (bit 2 = OK pressed)
  bool own_bit2 = false;       // the own aid's shared record flag has bit 2
  bool barrier = false;        // WLWork +0x13A != 0: this station entered the start barrier
};
RoundOkRead read_round_ok(const uint8_t* ram, uint32_t size);

// One emulated frame for RoundOk::frame.
struct RoundOkFrame {
  uint64_t consumed = 0;       // the station's consumed-set count after the frame (the session's second Step observer)
  RoundOkRead r;
  uint16_t human = 0;          // the human keys the frame ran with (devices and the debug port; never the auto walk,
                               // the key script or the F1 terms)
};

// The keys forced released / pressed in the next frame (publish_input: mask |= release, then mask &= ~press). Released
// wins over the host devices, the debug port and the walk.
struct RoundOkTerms {
  uint16_t release = 0;
  uint16_t press = 0;
  bool any() const { return release != 0 || press != 0; }
};

// The F1 rule, frame by frame: a pure function of the frames it is given (no clock, no RAM, no globals), so two
// stations given the same consumed records press at the same consumed index.
//  * n_rise = the consumed index of the latest 0->1 edge of aid 0's bit 2 in the consumed records (frames whose count
//    went up); it is frozen once armed.
//  * Armed on the first frame of a waiting episode with aid 0's bit 2 set: deadline D = n_rise + sets, kept until the
//    waiting ends (also if aid 0's bit 2 drops). The countdown is (D - consumed) / kDsSetsPerSecond on every station.
//  * At consumed >= D a station acts only if it is not aid 0, its own bit 2 is clear and +0x13A is clear:
//      try 1:     A, LEFT, RIGHT released for kRoundOkReleaseSets frames that consumed a set, then A for
//                 kRoundOkPressSets;
//      tries 2-3: if kRoundOkRetrySets sets after a try's first A set the station still waits with its own bit 2 and
//                 +0x13A clear: RIGHT (A, LEFT released) for 1 set, then A from the very next consumed set.
//    On Results LEFT and RIGHT each toggle the cursor between OK and Breakdown (default OK), and A on Breakdown is
//    ignored: try 1 lands on OK; if the cursor was on Breakdown, try 2 brings it back; if try 1 failed on OK for any
//    other reason, try 2 goes to Breakdown and try 3 back to OK.
//  * A human A edge in the last kRoundOkDeferSets sets before an injection is due postpones it to that edge +
//    kRoundOkDeferSets, at most once per waiting episode (a deciding-round A shows up only ~L+134 sets later).
//  * Stall frames (no consumed set) advance nothing; only frames that consumed a set count.
//  * Everything resets when the waiting ends; a consumed count that goes backwards (a new session) resets all.
class RoundOk {
 public:
  enum class Phase : uint8_t { Idle, Armed, Release, Right, Press, Check, Done };
  enum class End : uint8_t { None, Host, Pressed, GaveUp };   // why a Done episode stopped acting

  void configure(bool on, uint32_t sets = kRoundOkSets);
  void frame(const RoundOkFrame& f);
  RoundOkTerms terms() const;
  // seconds left until the waiting stations are pressed for; -1 = no countdown (off or not armed); 0 after D
  float countdown_s() const;
  int64_t remaining_sets() const;   // D - consumed (>= 0), -1 when not armed

  bool on() const { return on_; }
  uint32_t sets() const { return sets_; }
  Phase phase() const { return phase_; }
  End end() const { return end_; }
  bool armed() const { return armed_; }
  bool have_rise() const { return have_rise_; }
  uint64_t n_rise() const { return n_rise_; }
  uint64_t deadline() const { return deadline_; }
  uint64_t due() const { return due_; }
  uint64_t consumed() const { return consumed_; }
  int tries() const { return tries_; }
  bool deferred() const { return deferred_; }
  uint64_t presses() const { return presses_; }          // A sets injected since configure (all episodes)
  uint64_t episodes_armed() const { return episodes_; }
  uint64_t last_try_consumed() const { return last_try_at_; }   // consumed index at the start of the last try
  int last_try() const { return last_try_; }                    // 0 = none yet

 private:
  void end_episode();
  void start_try(uint64_t consumed);
  bool may_act(const RoundOkRead& r) const { return r.own_aid != 0 && !r.own_bit2 && !r.barrier; }
  void due_reached(const RoundOkFrame& f);

  bool on_ = false;
  uint32_t sets_ = kRoundOkSets;
  uint64_t consumed_ = 0;
  bool aid0_prev_ = false;
  bool have_rise_ = false;
  uint64_t n_rise_ = 0;
  uint16_t human_prev_ = 0;
  // the waiting episode
  bool armed_ = false;
  Phase phase_ = Phase::Idle;
  End end_ = End::None;
  uint64_t deadline_ = 0, due_ = 0;
  uint32_t cnt_ = 0;                // frames that consumed a set in the current Release / Right / Press phase
  int tries_ = 0;
  bool deferred_ = false;
  bool have_human_a_ = false;
  uint64_t human_a_at_ = 0;         // consumed index of the latest human A edge in this episode
  bool have_first_a_ = false;
  uint64_t first_a_ = 0;            // consumed index of the current try's first A set
  // totals
  uint64_t presses_ = 0, episodes_ = 0, last_try_at_ = 0;
  int last_try_ = 0;
};
const char* to_string(RoundOk::Phase p);
const char* to_string(RoundOk::End e);

// ── V22-BGUARD: the screens where B leaves the room (U3_RAM_V22.md 4) ────────────────────────────────────────────
struct GuardScreen {
  bool active = false;   // B here leaves the room
  bool host = false;     // ... and closes it for everyone (the host's Recruiting)
};
// client "Join ... Please wait.": role +0x136 == 1, phase +0x12F == 8, comm +0x131 == 10;
// host "Recruiting":               role == 0, phase == 3, comm == 3
GuardScreen read_guard(const uint8_t* ram, uint32_t size);
// The bottom bar's "(B) Back" touch button on the lower screen (pixel x 0..255, y 0..191): the bar's left part.
bool guard_touch_is_back(int x, int y);

// ── V22-TEAMS (U3_RAM_V22.md 5) ──────────────────────────────────────────────────────────────────────────────────
void read_teams(const uint8_t* ram, uint32_t size, UiTeams& out);

// ── U3I-5 decision 1b: the profile name (U3_RAM_V22.md 6) ────────────────────────────────────────────────────────
constexpr int kNameUnits = 11;                     // R +0x6A .. +0x7F: 10 characters + the terminator
constexpr uint32_t kRecordName = 0x6Au;
constexpr uint32_t kRecordSize = 0x7E0u;
constexpr uint32_t kRecordCrc = 0x7DEu;            // u16 CRC-16/XMODEM over +0x000..+0x7DD
using NameUnits = std::array<uint16_t, kNameUnits>;

NameUnits name_units(const std::string& ascii);    // printable ASCII only, at most 10, zero padded (UTF-16LE units)
std::string name_text(const NameUnits& n);          // for logs: ASCII, '?' for anything else
bool same_name(const NameUnits& a, const NameUnits& b);   // equal up to the first terminator
uint16_t crc16_xmodem(const uint8_t* p, size_t n);

struct ProfileRef {
  bool valid = false;          // S is a RAM pointer, "HuBBP207" at S+8, the active pointer is S+0x10 or S+0x7F0
  uint32_t save_work = 0;      // S = *(u32*)0x0210DCE8
  uint32_t record = 0;         // R = *(u32*)(S + 0xFD0)
  bool copy_b = false;         // R == S + 0x7F0
  bool crc_ok = false;         // R's CRC matches its bytes (a fully loaded record)
  NameUnits name{};            // R + 0x6A
  int wl_phase = 0;            // WLWork +0x12F (0 = no wireless session open; 0 also without WLWork)
};
ProfileRef read_profile(const uint8_t* ram, uint32_t size);

// The writes that put `want` into R's name field and keep R's CRC valid, as (address, u16) pairs; empty when nothing
// changes or the record is not a valid, fully loaded one.
std::vector<std::pair<uint32_t, uint16_t>> profile_name_writes(const uint8_t* ram, uint32_t size, const ProfileRef& p,
                                                               const NameUnits& want);

// The name the game will load from a save file image: "HuBBP207" at 0x1000, record A at 0x1008, B at 0x17E8; B when
// its CRC is valid, else A (U3_RAM_V22.md 6.3).
struct SaveProfile {
  bool present = false;
  bool copy_b = false;
  bool crc_ok = false;
  NameUnits name{};
};
SaveProfile read_save_profile(const std::vector<uint8_t>& sav);

// The emulated cartridge's backup memory (the save image the game reads and writes, melonDS NDS::GetNDSSave): `want`
// into the name field of every profile copy (A 0x1008, B 0x17E8) whose CRC is valid there, and that copy's CRC
// recomputed. Returns the number of copies changed. Why (found on the real game, docs/V22_S1.md 4.3): the game's own
// saves write only the regions it changed (the room start: friend roster + CRC), so a name changed in RAM alone would
// reach the save file as the old name under a CRC of the new one -- both copies invalid. With the card's copies
// patched at the same moment, every later partial save leaves both copies valid; the file itself changes only when
// the game writes (single player: never).
int save_name_patch(uint8_t* sav, uint32_t len, const NameUnits& want);

// One backup per save file, next to it: <dir>/backup/<stem>-YYYYMMDD-HHMMSS.sav (local time). Returns true when a
// backup exists afterwards (made now or by an earlier run: any <stem>-*.sav in backup/); *made = this call copied it.
// SW-A1, Switch only: the copy is plain reads and writes with a size check, and an earlier file counts only when it has
// the save's size (session/switch/save_file_switch.h).
bool backup_save_once(const std::string& save_path, std::string* backup_path, bool* made, std::string* error);

// The rule of decision 1b, frame by frame (same on every station): write `want` into the active record once per
// profile load, only while no wireless session is open (WLWork phase 0: before Recruiting / Join take their copies),
// only into a record whose CRC is valid and that read the same on two consecutive checks (fully loaded). Re-armed when
// the save work pointer goes away (a new load).
class ProfileNamer {
 public:
  enum class State : uint8_t { Off, Waiting, Done, TooLate };
  void configure(const NameUnits& want, bool enabled);
  std::vector<std::pair<uint32_t, uint16_t>> step(const uint8_t* ram, uint32_t size);
  State state() const { return state_; }
  // [v3.5 AUTOWALK REV-1] the rule is about to write: Waiting AND the last step saw a fully valid record with phase 0 that
  // still has another name (so the write follows within one or two steps). A record that is invalid or whose CRC does not
  // match (a broken save) is Waiting for good: nothing for the auto walk to wait for.
  bool pending() const { return state_ == State::Waiting && ready_; }
  const NameUnits& want() const { return want_; }
  const NameUnits& old_name() const { return old_; }
  int writes() const { return writes_; }
  uint32_t record() const { return last_record_; }

 private:
  State state_ = State::Off;
  NameUnits want_{};
  NameUnits old_{};
  NameUnits seen_{};
  uint32_t seen_record_ = 0, last_record_ = 0;
  int stable_ = 0;
  bool ready_ = false;   // [v3.5 AUTOWALK] see pending()
  int writes_ = 0;
};
const char* to_string(ProfileNamer::State s);

// ── [v3 T2] ruling 69 F2: the match goes on after its host left (docs/V3_HOST_ROUNDOK_PLAN.md §3 F2 "Session") ─────────
// Once the app says the match's host became a relay host statue (set_match_host_gone), the game plays on through the
// scenes below (the stage 0 spike's HM-E3: battle 0x18, Results 0x13, the round loader 0x16, the round end 0x17); every
// other scene (The Result 0x14, the rematch Confirm Rules 0x12, the battle-setup screens 0x01, ...) waits for the host's
// keys, which nobody sends any more: the station ends its own session there (MatchOverHostGone). A watchdog ends it too
// after kHostGoneWatchdogS without progress -- a consumed set while in battle, a scene change elsewhere -- for a host-driven
// screen missing from the list or a sequencer that stopped (stage 2 RF-1). The DS tick keeps counting on those waiting
// screens (HM-E3), so neither the tick nor a frame count is progress. Pure: no clock, no RAM (the caller passes them).
constexpr double kHostGoneWatchdogS = 60.0;
constexpr uint32_t kSceneBattle = 0x18u, kSceneRoundLoad = 0x16u, kSceneRoundEnd = 0x17u, kSceneTheResult = 0x14u,
                   kSceneConfirmRules = 0x12u;
bool host_gone_plays_on(uint32_t scene);   // 0x13, 0x16, 0x17, 0x18
struct HostGoneVerdict {
  bool end = false;
  const char* why = "";      // "scene" (a host-driven scene) | "watchdog"
  uint32_t scene = 0;        // the scene of the frame that ended it
};
class HostGoneWatch {
 public:
  // on: the lobby says the host is a statue (from then on until the session ends; off again only for a new match)
  void arm(bool on, double now_s);
  bool armed() const { return armed_; }
  bool ended() const { return ended_; }
  // after every emulated frame: the current scene, the sets this frame consumed, the clock. Returns end = true once.
  HostGoneVerdict step(uint32_t scene, uint64_t consumed_this_frame, double now_s);

 private:
  bool armed_ = false;
  bool ended_ = false;
  uint32_t scene_ = 0xFFFFFFFFu;
  double progress_s_ = 0;
};

}  // namespace blt2::session::v22
