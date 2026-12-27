// app20/session/auto_walk.h -- [v3.1 REC-AUTO] the auto walk of a room or party session (NDS_AUTO_BATTLE_ROLE: the
// session presses through the game's own menus to the host's Recruiting / the client's Join), docs/v31/w1_REC-AUTO.md.
//
// 1.0 keyed every press on the DS frame (frontend.cpp step_auto_battle_inputs). That holds while the game takes the
// same path on every boot. It does not when the battle profile in the save is broken: a session that ends inside the
// game's save storm (about 100 writes when a player joins a room; ~2.2 s on the Switch's SD card) leaves both profile
// copies with a bad CRC for most of that window, and the next boot shows the game's
// save-corrupted error screen (scene 0x0D) when Battle Mode opens. The frame-keyed DOWN / A then land on that screen and on the menu's
// fade-in, and the game stays on the battle Main Menu (console C3, 4-5 Nov 2026: ACIK_ISLER W20-KONSOL30-C3 "Kalan").
//
// This walk keeps the boot part (title, Battle Mode; DS frames 1200-1561) exactly as 1.0, then waits for the game's
// state: the battle Main Menu is up when the scene is 0x01 with nothing pending (U3_RAM_V22.md 1). The error screen
// (scene 0x0D, nothing pending) gets A until it goes. The menu presses (DOWN, A, then A for the host or DOWN, A for the
// client) keep 1.0's frames whenever the menu was up at least kMenuSettle frames before the DOWN (every normal boot,
// a fresh save included); a later menu moves them by the delay. Every step is logged ("[walk] host: ..." on stderr:
// app20.log on the Switch) so a console run shows where a walk stopped.
//
// Plain C++17, std only, no emulator and no clock: app_tests drive it on synthetic RAM. The session reads the RAM
// after a frame and passes it to step() before the next one. Input only: it never writes emulated RAM, and nothing it
// does reaches the lockstep match (the walk ends before DataSharing opens).
//
// [v3.1 SWBOOT-C1] (PLAN 8.1 ruling 119, docs/v31/w1_SWBOOTC1.md) Version::C1, the default since then: the boot steps
// and the error / late-menu paths stay as above, but the battle menus are pressed by the game's fade state instead of
// 1.0's frames 2140 / 2170 / 2265 / 2290. The game fades each menu in from white or black (MASTER_BRIGHT, read by the
// session from the GPU's registers) and takes input once the fade is over: the Main Menu's DOWN from 1 frame after
// the fade-in, the Multiplayer menu's A / DOWN from the frame it ends (measured, interpreter and arm64 JIT); every
// press keeps a margin (kC1*). Every A that opens a screen must start a fade within kC1TakeWindow, else the walk
// stops and the player walks by hand. The Recruit / Join A waits for the profile-name rule (ProfileNamer) at most
// kC1NamerWait. C1 also owns the boot fast-forward: turbo_wanted() is a one-way latch that turns off for good when
// the game's WM session starts (INITIALIZE), when the walk is done, stops or gives up; the session also keeps 1.0's
// cap (frame 2320), so a stuck walk never keeps the player on the boot screen longer than 1.0 did. Version::Walk10
// (BLT2_WALK_C1=0, the Switch NRO token walk10) is REC-AUTO's walk byte for byte: the A/B and the way back.
//
// [v3.1 SWBOOT-C2] (PLAN 8.1 ruling 129, docs/v31/w1_SWBOOTC2.md) C1 with C2 on (the default; BLT2_WALK_C2=0 / the NRO
// token noc2 turns it off) also presses the boot screens by the game's fades instead of 1.0's frames 1200 / 1360 / 1450 /
// 1550. The scene words read 0x00 until the battle overlay, so the signal is MASTER_BRIGHT alone: the logos keep engine A
// white (frames 224-821), the opening animation fades up from that white and takes a held key, its skip goes to white and
// the title fades in from it; the title takes a new press once its fade-in is over and leaves to black; Select Mode
// fades in from black, takes a Battle Mode tap from the last frame of its fade-in, a second one >= 5 frames after the
// first, and leaves to white; then REC-AUTO's WaitMenu (0x01, a fresh save's 0x23, a broken save's 0x0D). Each press goes
// only on its confirmed screen, once: every one must start its fade in the expected colour inside a window that keeps
// the measured times plus a margin (kC2*), else the walk stops ("walk to the room by hand"; the boot screen ends with
// the latch). No opening animation seen by kC2ArmBy (the signal missing): C2 disarms before its first press and the boot
// steps run on 1.0's frames.
//
// [3.5 KUCUK-4] (PLAN 8.1 ruling 255: alone in Parti Modu the game opens at its menu, past the intro) Role::Menu,
// the single-player session started by the player (Parti, BAŞLAT with one player): C2's boot steps exactly as above (the
// opening animation's and the title's A+START by the fades, under the boot fast-forward), and the walk is done the frame
// Select Mode's fade-in is over: no Battle Mode tap, the player chooses from the game's own menu. The fast-forward latch
// ends there. Without C1+C2 (BLT2_WALK_C1=0 / BLT2_WALK_C2=0) or when the fades are not seen (C2 disarmed) it presses
// nothing at all: the boot runs as before. Host and Client are unchanged byte for byte.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace blt2::session::walk {

enum class Role : uint8_t { Off, Host, Client, Menu };
// [v3.1 SWBOOT-C1] Walk10 = REC-AUTO (1.0's menu frames, the session's turbo to 2320); C1 = the menus by the fade state
enum class Version : uint8_t { Walk10, C1 };

constexpr uint16_t kKeyA = 1u << 0, kKeyStart = 1u << 3, kKeyDown = 1u << 7;   // DS key bits (wp2 sdl_io)
constexpr uint32_t kSceneMenu = 0x01u;        // the battle menus (Main Menu, Multiplayer, ...)
constexpr uint32_t kSceneError = 0x0Du;       // the game's save-corrupted error screen
constexpr uint32_t kSceneNothing = 0x24u;     // the pending scene when nothing is queued
constexpr uint64_t kPressFrames = 12;         // every press is held 12 frames (1.0)
constexpr uint64_t kMenuWatchFrom = 1562;     // the boot steps end here (the second Battle Mode touch)
constexpr uint64_t kMenuStable = 2;           // the Main Menu reads for this many frames in a row before it counts
constexpr uint64_t kMenuSettle = 120;         // the DOWN comes at least this long after the Main Menu is up (normal
                                              // boots: 467 frames with a valid profile, 253 with a fresh save)
constexpr uint64_t kErrorSettle = 60;         // the error screen gets its first A after it stood this long
constexpr uint64_t kErrorRetry = 60;          // ... and another every 60 frames while it stays (the A starts no fade)
constexpr int kErrorTries = 30;               // about half a minute of tries (A only dismisses it)
constexpr uint64_t kMenuDeadline = kMenuWatchFrom + 3600;   // no Main Menu one minute after the boot steps: stop
constexpr uint64_t kDoneGrace = 300;          // Recruiting / Join this long after the last press, else say so

// 1.0's frames of the menu presses (step_auto_battle_inputs): the walk keeps them on a normal boot
constexpr uint64_t kDownAt = 2140, kMenuAAt = 2170, kHostAAt = 2265, kClientDownAt = 2265, kClientAAt = 2290;

// [v3.1 SWBOOT-C1] MASTER_BRIGHT (0x0400006C engine A, 0x0400106C engine B): bits 14-15 the mode (0 off, 1 up = to
// white, 2 down = to black), bits 0-4 the factor (0-16). "Clear" = no brightness change on the screen.
constexpr bool bright_clear(uint16_t v) { return ((v >> 14) & 3u) == 0 || (v & 0x1Fu) == 0; }
// C1's frames, from the frame the walk sees a fade over (docs/v31/w1_SWBOOTC1.md 3, measured on the arm64 JIT in app rooms
// and on the interpreter: the Main Menu takes DOWN from +1, the Multiplayer menu takes A / DOWN from +0, an A right on
// a DOWN's release is taken; an A that opens a screen starts its fade 3 frames after the press). Each gap keeps about
// 20 frames over that (a frame of the boot fast-forward costs ~4 ms on the Switch).
struct C1Gaps {
  uint64_t down_after_fade = 20;   // Main Menu DOWN after its fade-in is over (the game: +1)
  uint64_t a_after_down = 20;      // A after a DOWN (12 frames held, 8 released; the game: on the release)
  uint64_t after_mp_fade = 20;     // host Recruit A / client Join DOWN after the Multiplayer menu's fade-in (the game: +0)
  uint64_t join_a_after_down = 20; // client Join A after its DOWN
};
constexpr uint64_t kC1DownFloor = 40;     // the Main Menu DOWN never before the menu up + this (its fade is 30 frames)
constexpr uint64_t kC1FadeWait = 120;     // no fade-in over this long after the menu up: the DOWN anyway (REC-AUTO's settle)
constexpr uint64_t kC1TakeWindow = 20;    // an A that opens a screen starts a fade within this, else it was not taken
constexpr uint64_t kC1MpWait = 200;       // the Multiplayer menu's fade-in is over this long after its A, else stop
constexpr uint64_t kC1NamerWait = 120;    // the Recruit / Join A waits at most this for the profile name
// [v3.5 AUTOWALK] a press the game did not take (no fade within the window) is pressed again instead of ending the walk:
// each of the two A presses up to kC1Retries more times; past that the walk stops as before (docs/v35/AUTOWALK.md C1-1).
// A client that landed on Recruiting (a lost Join DOWN, C1-2) still stops: B out of Recruiting ends the app's session
// (the game's WM_End), so backing out cannot rejoin
constexpr int kC1Retries = 2;
// [v3.5 AUTOWALK REV-2] the client's A pulse on the room list (emu_session autojoin::c1_press): from b0 + open_after (b0 = the
// first sampled frame that saw the parent's beacon) every `pulse` frames for pulse_on, until the walk sees the client in a
// room (the session stops asking) or kC1JoinCloseAfter frames after b0 (was 510: a join slower than that, a loaded or
// distant host, stayed on the list), always below `cap`
constexpr uint64_t kC1JoinCloseAfter = 1500;
constexpr bool c1_join_pulse(uint64_t vb, uint64_t b0, uint64_t open_after, uint64_t pulse, uint64_t pulse_on, uint64_t cap) {
  return b0 != 0 && pulse != 0 && vb >= b0 + open_after && vb < b0 + kC1JoinCloseAfter && vb < cap &&
         ((vb - (b0 + open_after)) % pulse) < pulse_on;
}

// [v3.1 SWBOOT-C2] the boot screens by the fade state. Frames are the walk's (the view is the frame before); the measured
// values are this Mac's arm64 JIT in app rooms (every gap 0 taken, the second tap 13 after the first) and the
// interpreter traces of the research (docs/v31/w1_SWBOOTC2.md 2).
struct C2Gaps {
  uint64_t intro = 0;    // the animation's A+START after its fade-up is seen (a held key counts: the 12-frame hold is the margin)
  uint64_t title = 20;   // the title's A+START after its fade-in is seen over (taken at 0; interpreter: from 1 frame before)
  uint64_t tap1 = 20;    // the first Battle Mode tap after Select Mode's fade-in is seen over (taken at 0; interp.: from -2)
  uint64_t tap2 = 20;    // the second tap after the first (12 held; taken at 13; the game: >= 5 after the first, after a release)
};
constexpr uint64_t kC2WatchFrom = 300;    // engine A's white counts from here (the logos keep it white 224-821)
constexpr uint64_t kC2WhiteRun = 120;     // ... this many frames in a row before its end counts as the opening animation
constexpr uint64_t kC2ArmBy = 1150;       // no opening animation by then: C2 disarms (nothing pressed), 1.0's frames 1200-1561
constexpr uint64_t kC2IntroWhite = 92;    // the animation's press reaches white within this (measured +5 in its fade-up, +62
                                          // once it plays: 1.0's press at 1200)
constexpr uint64_t kC2TitleWait = 90;     // the title's fade-in (12 white + 30 frames) is over within this after the white
constexpr uint64_t kC2TakeWindow = 20;    // the title press starts the fade to black within this (measured +3)
constexpr uint64_t kC2TitleBlack = 62;    // ... and the screen is black within this (measured +33)
constexpr uint64_t kC2SelectWait = 90;    // Select Mode's fade-in (21 black + 30 frames) is over within this after the black
constexpr uint64_t kC2TapTake = 34;       // the tap that opens Battle Mode starts the fade to white within this (measured +15)
constexpr uint64_t kC2TapWhite = 74;      // ... and the screen is white within this (measured +45)
constexpr int kC2Retries = 2;             // [v3.5 AUTOWALK C2-1] a boot press not taken is pressed again this many times
// a MASTER_BRIGHT value as the walk reads it: no change, fading to / full white (mode 1), to / full black (mode 2), mode 3
enum class Tone : uint8_t { Clear, ToWhite, White, ToBlack, Black, Other };
constexpr Tone tone(uint16_t v) {
  return bright_clear(v) ? Tone::Clear
         : ((v >> 14) & 3u) == 1 ? ((v & 0x1Fu) >= 16 ? Tone::White : Tone::ToWhite)
         : ((v >> 14) & 3u) == 2 ? ((v & 0x1Fu) >= 16 ? Tone::Black : Tone::ToBlack)
                                 : Tone::Other;
}

// What the walk reads from emulated RAM after a frame (read_view).
struct View {
  uint32_t scene = 0;            // u32 0x0210DE00
  uint32_t pending = 0;          // u32 0x0210DE08
  bool host_recruiting = false;  // WLWork role 0, phase 3, comm 3 (v22::read_guard: the host's Recruiting)
  bool client_waiting = false;   // WLWork role 1, phase 8, comm 10 (v22::read_guard: the client joined, waiting)
  // [v3.1 SWBOOT-C1] filled by the session (not RAM; read_view leaves them as they are here)
  uint16_t bright_a = 0, bright_b = 0;   // MASTER_BRIGHT of both engines after the frame
  bool wm_active = false;                // layer A's WM session is active (nds_wm_hle_blocks_turbo: INITIALIZE on)
  bool namer_waiting = false;            // the profile-name rule has not written the app's name yet (ProfileNamer)
};
// From the 4 MiB ARM9 main RAM (EU YB2P addresses; any other size reads as all zero).
View read_view(const uint8_t* ram, uint32_t size);

// One frame's walk input.
struct Input {
  uint16_t keys = 0;   // DS key bits pressed
  bool touch = false;
  uint16_t tx = 0, ty = 0;
};

class AutoWalk {
 public:
  enum class Stage : uint8_t { Off, Boot, WaitMenu, Menu, Done, Stopped };

  // [v3.1 SWBOOT-C2] `c2` (with Version::C1 only): the boot screens by the fade state
  void configure(Role role, Version version = Version::Walk10, const C1Gaps& gaps = C1Gaps{}, bool c2 = false,
                 const C2Gaps& c2gaps = C2Gaps{});
  // `frame` = the DS frame about to run (NDS::NumFrames before it); `v` = the RAM after the frame before it;
  // `human` = the session's count of the player's own presses so far (keys, pads, mouse, debug port).
  Input step(uint64_t frame, const View& v, uint64_t human);
  // the log lines of the last step() ("[walk] host: ..."), for the session to print
  const std::vector<std::string>& lines() const { return lines_; }

  Stage stage() const { return stage_; }
  Role role() const { return role_; }
  Version version() const { return version_; }
  // [v3.1 SWBOOT-C1] the boot fast-forward: Walk10 always (the session's frame-2320 limit decides, as 1.0); C1 a one-way
  // latch, off for good once the WM session started, the walk is done, stopped or gave up (the session keeps 2320 too)
  bool turbo_wanted() const { return role_ != Role::Off && (version_ == Version::Walk10 || turbo_on_); }
  uint64_t wm_frame() const { return wm_at_; }            // C1: the frame the WM session was first seen active (0 = not)
  // step() reads `v` only while this is true (the session skips the RAM read for the rest of the session)
  bool needs_view() const {
    return stage_ == Stage::Boot || stage_ == Stage::WaitMenu || (stage_ == Stage::Menu && !done_logged_);
  }
  // frames the menu presses moved after 1.0's (0 on a normal boot); the client's join window moves with them
  uint64_t shift() const { return shift_; }
  // the client's last walk press is over: its join window (emu_session autojoin) may press from here on
  bool client_join_open(uint64_t frame) const;
  // C1: the frame the client's Join A ends (its join window samples the parent's beacons from here; 0 = not yet)
  uint64_t join_open_frame() const { return role_ == Role::Client && final_at_ != 0 ? final_at_ + kPressFrames : 0; }
  uint64_t menu_frame() const { return menu_at_; }       // the frame the Main Menu counted as up (0 = not yet)
  int error_presses() const { return error_tries_; }     // A presses on the error screen
  // [v3.1 SWBOOT-C2] C2's progress: Off (C1 alone, Walk10), Logos .. SelectOut, Done (handed over to WaitMenu),
  // Disarmed (no signal: 1.0's boot frames), Stopped (a confirmation failed: the walk stopped)
  enum class C2Step : uint8_t { Off, Logos, Intro, Title, TitleOut, Select, SelectOut, Done, Disarmed, Stopped };
  C2Step c2_step() const { return c2_; }
  // [v3.5 AUTOWALK] test only (BLT2_WALK_DROP): the first press of these is not sent, as if the game had lost it
  enum Drop : uint32_t { kDropMpA = 1, kDropFinalA = 2, kDropJoinDown = 4, kDropIntro = 8, kDropTitle = 16, kDropTap = 32 };
  void set_test_drops(uint32_t mask) { drop_ = mask; }
  uint64_t c2_handover() const { return c2_done_at_; }   // the frame C2 handed over to WaitMenu (0 = not)

 private:
  void log(uint64_t frame, const std::string& what);
  Input boot_input(uint64_t frame);
  Input menu_input(uint64_t frame, const View& v);
  void watch_menu(uint64_t frame, const View& v, uint64_t human, Input& in);
  Input c1_menu_input(uint64_t frame, const View& v);   // [v3.1 SWBOOT-C1]
  void c1_stop(uint64_t frame, const std::string& why);
  void c1_latch(uint64_t frame, const View& v);
  Input c2_input(uint64_t frame, const View& v);   // [v3.1 SWBOOT-C2]
  void c2_stop(uint64_t frame, const std::string& why);

  Role role_ = Role::Off;
  Stage stage_ = Stage::Off;
  std::vector<std::string> lines_;
  int boot_logged_ = 0;          // boot steps logged so far (4)
  int menu_logged_ = 0;          // menu steps logged so far (3)
  uint64_t stable_ = 0;          // frames in a row the Main Menu read
  uint64_t menu_at_ = 0;
  uint64_t shift_ = 0;
  uint64_t last_scene_ = ~0ull;  // the last scene logged while waiting
  uint64_t error_seen_ = 0;      // the frame the error screen was first read (0 = not on it)
  uint64_t error_next_ = 0;      // the frame of the next A on it
  uint64_t error_until_ = 0;     // the A held until this frame
  int error_tries_ = 0;
  bool recovering_ = false;      // off 1.0's frames (error screen, a late menu): the player's keys take over
  uint64_t human_at_ = 0;        // the press count when the recovery started
  bool done_logged_ = false;
  // [v3.1 SWBOOT-C1]
  Version version_ = Version::Walk10;
  C1Gaps gaps_{};
  bool turbo_on_ = false;        // the fast-forward latch (C1)
  uint64_t wm_at_ = 0;           // the frame the WM session was seen active
  uint64_t fade_done_ = 0;       // the Main Menu's fade-in over (seen at this frame)
  uint64_t down_at_ = 0;         // the Main Menu DOWN
  uint64_t a_at_ = 0;            // the Multiplayer A
  uint64_t a_taken_ = 0;         // its fade started (seen at this frame)
  uint64_t mp_clear_ = 0;        // the Multiplayer menu's fade-in over
  uint64_t jdown_at_ = 0;        // the client's Join DOWN
  uint64_t final_plan_ = 0;      // the Recruit / Join A as planned (the namer guard may hold it)
  uint64_t final_at_ = 0;        // the Recruit / Join A as pressed
  uint64_t final_taken_ = 0;     // its fade started
  bool namer_logged_ = false;
  // [v3.1 SWBOOT-C2]
  C2Step c2_ = C2Step::Off;
  C2Gaps c2gaps_{};
  uint64_t c2_white_run_ = 0;    // engine A white this many frames in a row (from kC2WatchFrom)
  uint64_t c2_from_ = 0;         // the frame the current wait started (the press, the white, the black)
  uint64_t c2_intro_at_ = 0, c2_title_at_ = 0, c2_tap1_at_ = 0, c2_tap2_at_ = 0;   // the presses (0 = not planned)
  uint64_t c2_last_tap_ = 0;     // the tap the fade to white is expected from
  bool c2_fading_ = false;       // the press's fade has started
  uint64_t c2_done_at_ = 0;
  // [v3.5 AUTOWALK] retries of a press the game did not take, the test drops
  int a_tries_ = 0, final_tries_ = 0;
  int c2_intro_tries_ = 0, c2_title_tries_ = 0, c2_tap_tries_ = 0;
  uint32_t drop_ = 0;
};

const char* to_string(AutoWalk::Stage s);
const char* to_string(Version v);

}  // namespace blt2::session::walk
