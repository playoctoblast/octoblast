// app20/tests/app_tests/test_auto_walk.cpp -- [v3.1 REC-AUTO] session/auto_walk (docs/v31/w1_REC-AUTO.md) against a
// small model of the game's boot on synthetic RAM: the scene words and WLWork's role / phase / comm bytes at the
// addresses of v22_ram.h. The model's frames are the ones measured on this Mac with the real game (normal save 1672,
// fresh save 0x23 until 1886, broken save 0x0D from 1671, the error's A acted on 12 frames later, the Main Menu 52
// frames after that). No ROM data: every byte here is made up by the test.
//
// [v3.1 SWBOOT-C1] (docs/v31/w1_SWBOOTC1.md) The model also has the game's fades (MASTER_BRIGHT, both engines alike), its
// measured readiness and the WM session: the Main Menu fades in from white over the 30 frames that end 46 frames after
// its scene word (fresh save: 38) and takes DOWN from 2 frames after that; an A that opens a screen starts a fade to
// black 2 frames after the press; the Multiplayer menu's fade-in ends 74 frames after its A and it takes input from the
// next frame; the WM session starts 79 (Recruit) / 77 (Join) frames after the A, Recruiting / the room 93 frames after it.
// A lost Main Menu DOWN opens Single Player (its fade-in ends 80 frames after the A; A does nothing there).
//
// [v3.1 SWBOOT-C2] (docs/v31/w1_SWBOOTC2.md) With boot_model the boot screens follow the walk's presses, with the fades and
// readiness of the traces (MASTER_BRIGHT steps every 2 frames): the logos keep engine A white from 224 (engine B shows
// them: clear); the opening animation fades up from 822 and takes a held A / START from 822, its skip is white again 2 +
// 2 x (press - 822) frames later (61 once it plays), white for 12 frames, then the title fades in for 30 frames; the title
// takes a new A / START from the frame its fade is over, fades to black from 2 frames later (black at +32), stays black 21
// frames and Select Mode fades in (clear at +83); Select Mode takes a touch from the last frame of its fade-in, a second
// one >= 5 frames after the first opens Battle Mode: a fade to white from 14 frames later (white at +44), and the battle
// overlay's scene word 121 frames after that tap (1.0's taps: 1671, the frame the plain model uses).
#include <algorithm>
#include <string>
#include <vector>

#include "session/auto_walk.h"
#include "session/v22_ram.h"
#include "test_main.h"

namespace walk = blt2::session::walk;
namespace v22 = blt2::session::v22;

namespace {

struct FakeRam {
  std::vector<uint8_t> b = std::vector<uint8_t>(0x400000, 0);
  void w8(uint32_t a, uint8_t v) { b[a & 0x3FFFFF] = v; }
  void w32(uint32_t a, uint32_t v) {
    for (int i = 0; i < 4; ++i) w8(a + uint32_t(i), uint8_t(v >> (8 * i)));
  }
};

constexpr uint32_t kWl = 0x02300000;

// 1.0's step_auto_battle_inputs (the walk part; the client's join window lives in emu_session), the reference
walk::Input legacy(int role, uint64_t vb) {
  walk::Input in;
  if (vb >= 1200 && vb < 1212) { in.touch = true; in.tx = 128; in.ty = 96; in.keys = 1u | 8u; }
  else if (vb >= 1360 && vb < 1372) { in.touch = true; in.tx = 128; in.ty = 96; in.keys = 1u | 8u; }
  else if (vb >= 1450 && vb < 1462) { in.touch = true; in.tx = 196; in.ty = 96; }
  else if (vb >= 1550 && vb < 1562) { in.touch = true; in.tx = 196; in.ty = 96; }
  else if (vb >= 2140 && vb < 2152) { in.keys = 1u << 7; }
  else if (vb >= 2170 && vb < 2182) { in.keys = 1u; }
  else if (role == 1) { if (vb >= 2265 && vb < 2277) in.keys = 1u; }
  else if (role == 2) {
    if (vb >= 2265 && vb < 2277) in.keys = 1u << 7;
    else if (vb >= 2290 && vb < 2302) in.keys = 1u;
  }
  return in;
}

enum class Boot { Normal, Fresh, Broken };

constexpr uint16_t kWhite = 0x4000, kBlack = 0x8000;   // MASTER_BRIGHT modes

// The game as far as the walk sees it. step() runs one frame with the walk's input and leaves the RAM after it.
struct Game {
  FakeRam ram;
  Boot boot = Boot::Normal;
  bool host = true;
  uint64_t error_interactive_from = 0;   // A on the error screen does nothing before this frame
  bool error_never = false;              // the error screen never takes A
  uint64_t error_go = 0;                 // the frame the error screen acts on A (pending 1)
  uint64_t menu_at = 0;                  // the frame after which the Main Menu reads
  int menu_pos = 0;                      // 0 Single Player, 1 Multiplayer (Main Menu); in Multiplayer: 0 Recruit, 1 Join
  bool in_multi = false;
  bool in_single = false;                // a lost DOWN: the Main Menu's A opened Single Player (A does nothing there)
  uint64_t ready_from = 0;               // menu input before this frame is lost (fade-in)
  uint64_t room_at = 0;
  bool room_host = true;                 // the room the A opened: Recruiting (the host's) or the room list / joined
  uint64_t wm_from = 0;                  // the WM session is active after this frame (INITIALIZE; 0 = not)
  uint64_t wm_until = 0;                 // ... and Dormant again after this one (0 = never: the session keeps it)
  bool no_room = false;                  // the WM session and Recruiting never come (a give-up)
  int drop_down = 0;                     // the first n Main Menu DOWNs are lost (a negative test)
  int drop_mp_down = 0;                  // the first n Multiplayer menu DOWNs are lost
  bool drop_final_a = false;             // the Recruit / Join A is not taken
  int drop_final_n = 0;                  // [v3.5 AUTOWALK] ... only the first n presses (each press is lost whole)
  int drop_mp_a_n = 0;                   // the first n Main Menu A presses (Multiplayer) are lost
  uint64_t lost_until = 0;               // a lost press stays lost until its release
  uint64_t namer_until = 0;              // the profile-name rule waits until this frame (View::namer_waiting)
  uint64_t accepted_down = 0, accepted_a = 0, accepted_mp_down = 0, accepted_final = 0;   // the frames the game took them
  uint16_t prev_keys = 0;
  // [v3.1 SWBOOT-C2] the boot screens driven by the presses (see the top of the file)
  bool boot_model = false;
  bool no_boot_bright = false;     // MASTER_BRIGHT reads 0 until Select Mode is left (the signal missing)
  bool drop_intro = false, drop_title = false, drop_tap2 = false;   // the game does not take that press
  int drop_intro_n = 0, drop_title_n = 0, drop_tap_n = 0;           // [v3.5 AUTOWALK] ... only the first n presses / taps
  bool tap1_opens = false;         // the cursor was on Battle Mode: the first tap opens it
  bool title_to_white = false;     // the title press leaves to white (a wrong screen)
  bool story_after_title = false;  // the title press opens a screen with its own scene word (a wrong screen)
  uint64_t scene_at = 1671;        // the battle overlay's scene word (boot_model: the confirming tap + 121)
  uint64_t intro_go = 0, intro_w = 0, title_n = 0, title_go = 0, select_n = 0, tap1_go = 0, sel_go = 0, story_at = 0;
  int taps = 0;                    // touch edges Select Mode saw (after its readiness)
  bool prev_touch = false;
  struct Fade { uint64_t a, b; uint16_t mode; int f0, f1; };
  std::vector<Fade> fades{{1564, 1565, kWhite, 0, 16}};   // Select Mode's exit to white (the menus fade in from it)

  void set_scene(uint32_t s, uint32_t p) {
    ram.w32(v22::kSceneCur, s);
    ram.w32(v22::kScenePending, p);
  }
  // MASTER_BRIGHT after frame f: the last fade that started by f (its end value once it is over)
  uint16_t bright(uint64_t f) const {
    const Fade* z = nullptr;
    for (const Fade& x : fades)
      if (x.a <= f) z = &x;
    if (!z) return 0;
    const int fac = f >= z->b ? z->f1 : z->f0 + (z->f1 - z->f0) * int(f - z->a) / int(z->b - z->a);
    return fac == 0 ? 0 : uint16_t(z->mode | fac);
  }
  // the battle Main Menu's scene word at frame m: white, then 30 frames of fade-in that end at m + end (46; fresh 38)
  void menu_up(uint64_t m, uint64_t end) {
    set_scene(0x01, 0x24);
    menu_at = m;
    fades.push_back({m + end - 30, m + end, kWhite, 16, 0});
    ready_from = m + end + 2;   // the Main Menu takes DOWN 2 frames after its fade-in is over (measured)
  }
  // an A that opens a screen at frame f: a fade to black from f + 2, black at f + 40, then a fade-in that ends at f + in
  void open_screen(uint64_t f, uint64_t in) {
    fades.push_back({f + 2, f + 40, kBlack, 1, 16});
    if (in != 0) fades.push_back({f + in - 24, f + in, kBlack, 16, 0});
  }
  bool wm_active(uint64_t f) const { return wm_from != 0 && f >= wm_from && (wm_until == 0 || f < wm_until); }
  // [v3.1 SWBOOT-C2] boot_model: MASTER_BRIGHT of engine A after frame r, up to Select Mode's white (then bright())
  static uint16_t steps(uint16_t mode, uint64_t from, uint64_t r, bool down) {   // a fade begun at `from`, 2 frames a step
    const int k = int(std::min<uint64_t>(16, (r - from) / 2 + 1));
    const int fac = down ? 16 - k : k;
    return fac == 0 ? 0 : uint16_t(mode | fac);
  }
  uint16_t boot_bright(uint64_t r) const {
    if (no_boot_bright || r < 194) return 0;
    if (r < 224) return steps(kWhite, 194, r, false);                    // the logos: engine A to white
    if (r < 822) return kWhite | 16;
    if (intro_go == 0 || r <= intro_go + 1) return r < 852 ? steps(kWhite, 822, r, true) : 0;   // the animation fades up
    if (r < intro_w) return kWhite | 8;                                  // its skip: back to white
    if (r < intro_w + 12) return kWhite | 16;
    if (r < title_n) return steps(kWhite, intro_w + 12, r, true);        // the title fades in from white
    if (title_go == 0 || r < title_go + 2) return 0;                    // the title
    const uint16_t out = title_to_white ? kWhite : kBlack;
    if (r < title_go + 32) return steps(out, title_go + 2, r, false);    // the title leaves to black
    if (title_to_white || r < title_go + 53) return uint16_t(out | 16);
    if (r < select_n) return steps(kBlack, title_go + 53, r, true);      // Select Mode fades in from black
    if (sel_go == 0 || r < sel_go + 14) return 0;                       // Select Mode
    return steps(kWhite, sel_go + 14, r, false);                         // Battle Mode: to white
  }
  uint16_t bright_a(uint64_t r) const { return boot_model && (sel_go == 0 || r < sel_go + 44) ? boot_bright(r) : bright(r); }
  uint16_t bright_b(uint64_t r) const {   // engine B shows the logos (clear) while engine A stays white
    return boot_model && !no_boot_bright && r >= 260 && r < 777 ? 0 : bright_a(r);
  }
  void boot_step(uint64_t f, const walk::Input& in, uint16_t edge, bool tedge) {
    if (f == 0) {
      fades.clear();   // the menus fade in from Select Mode's white once it is pushed below
      scene_at = 0;
    }
    if (drop_intro_n > 0 && (edge & (walk::kKeyA | walk::kKeyStart)) && f >= 822) {
      --drop_intro_n;   // a lost press: its 12 frames are ignored whole
      lost_until = f + walk::kPressFrames;
    }
    if (intro_go == 0 && !drop_intro && f >= 822 && f >= lost_until && (in.keys & (walk::kKeyA | walk::kKeyStart))) {
      intro_go = f;   // a held key counts
      intro_w = f < 852 ? f + 2 + 2 * (f - 822) : f + 61;
      title_n = intro_w + 42;
    }
    if (title_n != 0 && title_go == 0 && !drop_title && f >= title_n && (edge & (walk::kKeyA | walk::kKeyStart)) &&
        drop_title_n > 0) {
      --drop_title_n;
    } else if (title_n != 0 && title_go == 0 && !drop_title && f >= title_n && (edge & (walk::kKeyA | walk::kKeyStart))) {
      title_go = f;   // a new press only
      if (!title_to_white) select_n = f + 83;
      if (story_after_title) story_at = f + 40;
    }
    if (story_at != 0 && f == story_at) set_scene(0x30, 0x24);
    if (select_n != 0 && sel_go == 0 && tedge && f + 1 >= select_n && drop_tap_n > 0) {
      --drop_tap_n;   // a lost tap
    } else if (select_n != 0 && sel_go == 0 && tedge && f + 1 >= select_n) {
      ++taps;
      if (tap1_go == 0 && !tap1_opens) {
        tap1_go = f;
      } else if (tap1_opens || (f >= tap1_go + 5 && !drop_tap2)) {
        sel_go = f;
        scene_at = f + 121;
        fades.push_back({f + 44, f + 44, kWhite, 16, 16});
      }
    }
  }
  void step(uint64_t f, const walk::Input& in) {
    const uint16_t edge = uint16_t(in.keys & ~prev_keys);
    prev_keys = in.keys;
    const bool tedge = in.touch && !prev_touch;
    prev_touch = in.touch;
    if (boot_model) boot_step(f, in, edge, tedge);
    if (scene_at != 0 && f == scene_at) {
      if (boot == Boot::Normal) set_scene(0x01, 0x01);
      if (boot == Boot::Fresh) set_scene(0x23, 0x23);
      if (boot == Boot::Broken) set_scene(0x0D, 0x0D);
    }
    if (scene_at != 0 && f == scene_at + 1) {
      if (boot == Boot::Normal) menu_up(f, 46);
      if (boot == Boot::Fresh) set_scene(0x23, 0x24);
      if (boot == Boot::Broken) set_scene(0x0D, 0x24);
    }
    if (boot == Boot::Fresh && scene_at != 0 && f == scene_at + 211) set_scene(0x23, 0x01);
    if (boot == Boot::Fresh && scene_at != 0 && f == scene_at + 215) menu_up(f, 38);
    if (boot == Boot::Broken && error_go == 0 && !error_never && f >= error_interactive_from && scene_at != 0 &&
        f > scene_at + 1 &&
        (edge & walk::kKeyA)) {
      error_go = f + 12;
    }
    if (boot == Boot::Broken && error_go != 0 && f == error_go) set_scene(0x0D, 0x01);
    if (boot == Boot::Broken && error_go != 0 && f == error_go + 52) menu_up(f, 46);
    // the menus (scene 0x01): DOWN moves the cursor, A enters / picks; nothing before the fade-in ends
    if (menu_at != 0 && f >= ready_from && room_at == 0 && !in_single) {
      if (edge & walk::kKeyDown) {
        int& drop = in_multi ? drop_mp_down : drop_down;
        if (drop > 0) --drop;
        else {
          menu_pos = 1 - menu_pos;
          (in_multi ? accepted_mp_down : accepted_down) = f;
        }
      }
      if ((edge & walk::kKeyA) && !in_multi && menu_pos == 1 && drop_mp_a_n > 0) {
        --drop_mp_a_n;   // the Multiplayer A is lost
      } else if (edge & walk::kKeyA) {
        if (!in_multi && menu_pos == 1) {
          in_multi = true;
          menu_pos = 0;
          accepted_a = f;
          open_screen(f, 74);
          ready_from = f + 75;   // the Multiplayer menu takes input from the frame after its fade-in
        } else if (!in_multi) {
          in_single = true;   // Single Player: its own fade-in; the walk's next A does nothing there
          accepted_a = f;
          open_screen(f, 80);
        } else if (drop_final_n > 0) {
          --drop_final_n;   // the Recruit / Join A is lost
        } else if (!drop_final_a) {
          accepted_final = f;
          room_host = menu_pos == 0;   // Recruit, whichever station pressed it (a client's lost DOWN: cj_1200_2)
          open_screen(f, 77);
          if (!no_room) {
            room_at = f + 93;
            wm_from = f + (room_host ? 79 : 77);
          }
        }
      }
    }
    if (room_at != 0 && f == room_at) {
      ram.w32(v22::kWlWorkPtr, kWl);
      ram.w8(kWl + 0x136, room_host ? 0 : 1);
      ram.w8(kWl + 0x12F, room_host ? 3 : 8);
      ram.w8(kWl + 0x131, room_host ? 3 : 10);
    }
  }
};

struct Run {
  std::vector<walk::Input> inputs;
  std::vector<std::string> lines;
  std::vector<bool> turbo;   // turbo_wanted() after each frame's step
  walk::AutoWalk w;
  Game g;
};

// frames [0, until): the walk's input for each frame from the RAM after the frame before; `human_at` = a press of
// the player before that frame (0 = none)
void run(Run& r, walk::Role role, uint64_t until, uint64_t human_at = 0, walk::Version ver = walk::Version::Walk10,
         const walk::C1Gaps& gaps = walk::C1Gaps{}, bool c2 = false, const walk::C2Gaps& c2gaps = walk::C2Gaps{}) {
  r.w.configure(role, ver, gaps, c2, c2gaps);
  for (const auto& l : r.w.lines()) r.lines.push_back(l);
  r.g.host = role == walk::Role::Host;
  uint64_t human = 0;
  for (uint64_t f = 0; f < until; ++f) {
    if (human_at != 0 && f == human_at) ++human;
    // as emu_session: the RAM is read only while the walk wants it; C1 also gets the fade state, the WM session and the
    // profile-name rule (step_auto_battle)
    walk::View v = r.w.needs_view() ? walk::read_view(r.g.ram.b.data(), uint32_t(r.g.ram.b.size())) : walk::View{};
    if (ver == walk::Version::C1 && r.w.needs_view() && f > 0) {
      v.bright_a = r.g.bright_a(f - 1);
      v.bright_b = r.g.bright_b(f - 1);
      v.wm_active = r.g.wm_active(f - 1);
      v.namer_waiting = f < r.g.namer_until;
    }
    const walk::Input in = r.w.step(f, v, human);
    for (const auto& l : r.w.lines()) r.lines.push_back(l);
    r.inputs.push_back(in);
    r.turbo.push_back(r.w.turbo_wanted());
    r.g.step(f, in);
  }
}

void run_c1(Run& r, walk::Role role, uint64_t until, uint64_t human_at = 0, const walk::C1Gaps& gaps = walk::C1Gaps{}) {
  run(r, role, until, human_at, walk::Version::C1, gaps);
}

// [v3.1 SWBOOT-C2] C1 with C2 on the boot model
void run_c2(Run& r, walk::Role role, uint64_t until, const walk::C2Gaps& c2gaps = walk::C2Gaps{}) {
  r.g.boot_model = true;
  run(r, role, until, 0, walk::Version::C1, walk::C1Gaps{}, true, c2gaps);
}

bool same(const walk::Input& a, const walk::Input& b) {
  return a.keys == b.keys && a.touch == b.touch && (!a.touch || (a.tx == b.tx && a.ty == b.ty));
}

int count_lines(const Run& r, const std::string& sub) {
  int n = 0;
  for (const auto& l : r.lines) n += l.find(sub) != std::string::npos ? 1 : 0;
  return n;
}

uint64_t first_press(const Run& r, uint16_t key, uint64_t from) {
  for (uint64_t f = from; f < r.inputs.size(); ++f)
    if (r.inputs[f].keys & key) return f;
  return 0;
}

}  // namespace

TEST(auto_walk_read_view) {
  FakeRam ram;
  ram.w32(v22::kSceneCur, 0x0D);
  ram.w32(v22::kScenePending, 0x24);
  walk::View v = walk::read_view(ram.b.data(), uint32_t(ram.b.size()));
  CHECK_EQ(v.scene, 0x0Du);
  CHECK_EQ(v.pending, 0x24u);
  CHECK(!v.host_recruiting && !v.client_waiting);
  ram.w32(v22::kWlWorkPtr, kWl);
  ram.w8(kWl + 0x136, 0), ram.w8(kWl + 0x12F, 3), ram.w8(kWl + 0x131, 3);
  v = walk::read_view(ram.b.data(), uint32_t(ram.b.size()));
  CHECK(v.host_recruiting && !v.client_waiting);
  ram.w8(kWl + 0x136, 1), ram.w8(kWl + 0x12F, 8), ram.w8(kWl + 0x131, 10);
  v = walk::read_view(ram.b.data(), uint32_t(ram.b.size()));
  CHECK(!v.host_recruiting && v.client_waiting);
  // any other size reads as nothing
  v = walk::read_view(ram.b.data(), 0x1000);
  CHECK_EQ(v.scene, 0u);
  CHECK(!v.host_recruiting);
}

// A normal boot and a fresh save (the game's new-profile screen 0x23 until 1886): every frame's input is 1.0's, for
// the host and for the client; the host's Recruiting opens and is logged
TEST(auto_walk_normal_and_fresh_boots_keep_the_1_0_frames) {
  for (Boot boot : {Boot::Normal, Boot::Fresh}) {
    for (int role = 1; role <= 2; ++role) {
      Run r;
      r.g.boot = boot;
      run(r, role == 1 ? walk::Role::Host : walk::Role::Client, 3000);
      int diffs = 0;
      for (uint64_t f = 0; f < 3000; ++f) diffs += same(r.inputs[f], legacy(role, f)) ? 0 : 1;
      CHECK_EQ(diffs, 0);
      CHECK_EQ(r.w.shift(), 0u);
      CHECK_EQ(r.w.error_presses(), 0);
      CHECK_EQ(r.w.menu_frame(), boot == Boot::Normal ? 1674u : 1888u);
      CHECK(r.g.room_at != 0);   // the model reached Recruiting / Join
      CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
      CHECK(!r.w.needs_view());   // no RAM read for the rest of the session
      CHECK_EQ(count_lines(r, "step 1: A+START"), 1);
      CHECK_EQ(count_lines(r, "step 4: touch Battle Mode again"), 1);
      CHECK_EQ(count_lines(r, "battle menu up"), 1);
      CHECK_EQ(count_lines(r, "step 5: DOWN"), 1);
      CHECK_EQ(count_lines(r, role == 1 ? "step 7: A (Recruit)" : "step 8: A (Join)"), 1);
      CHECK_EQ(count_lines(r, role == 1 ? "Recruiting is open" : "in a room"), 1);
      CHECK_EQ(count_lines(r, "error screen"), 0);
      // the client's join window opens right after its last press, as 1.0's (2420-2900, emu_session)
      if (role == 2) {
        CHECK(!r.w.client_join_open(2301));
        CHECK(r.w.client_join_open(2302));
      } else {
        CHECK(!r.w.client_join_open(2500));
      }
    }
  }
}

// 1.0's walk on a broken save (both profile copies bad): its DOWN falls on the error screen, its A dismisses it, the
// rest lands in the menu's fade-in: the game stays on the Main Menu. This is the console's C3 run 2.
TEST(auto_walk_model_reproduces_the_1_0_failure) {
  Game g;
  g.boot = Boot::Broken;
  g.host = true;
  for (uint64_t f = 0; f < 4000; ++f) g.step(f, legacy(1, f));
  CHECK(g.error_go == 2182);       // the trace: pending 1 after frame 2182
  CHECK(g.menu_at == 2234);        // the trace: scene 0x01 after frame 2234
  CHECK(g.room_at == 0);           // never Recruiting
  CHECK(!g.in_multi);
}

// The walk on a broken save: A on the error screen 60 frames after it shows, the Main Menu then, the menu presses on
// 1.0's frames (the menu is up long before 2140), Recruiting opens; the player's keys from then on would take over
TEST(auto_walk_broken_save_error_screen_gets_a) {
  for (int role = 1; role <= 2; ++role) {
    Run r;
    r.g.boot = Boot::Broken;
    run(r, role == 1 ? walk::Role::Host : walk::Role::Client, 4000);
    CHECK_EQ(r.w.error_presses(), 1);
    CHECK_EQ(first_press(r, walk::kKeyA, 1600), 1673u + walk::kErrorSettle);   // error read first at 1673
    CHECK_EQ(r.g.error_go, 1733u + 12u);
    CHECK_EQ(r.w.menu_frame(), r.g.menu_at + 2);
    CHECK_EQ(r.w.shift(), 0u);
    CHECK_EQ(first_press(r, walk::kKeyDown, 1800), 2140u);
    CHECK(r.g.room_at != 0);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
    CHECK_EQ(count_lines(r, "error screen (scene 0x0D"), 1);
    CHECK_EQ(count_lines(r, "A on the error screen, try 1"), 1);
    CHECK_EQ(count_lines(r, role == 1 ? "Recruiting is open" : "in a room"), 1);
  }
}

// An error screen that takes A only later: the walk presses again every kErrorRetry frames; the late Main Menu moves
// the menu presses (DOWN kMenuSettle frames after it) and the client's join window with them
TEST(auto_walk_late_menu_moves_the_menu_presses) {
  for (int role = 1; role <= 2; ++role) {
    Run r;
    r.g.boot = Boot::Broken;
    r.g.error_interactive_from = 2300;
    run(r, role == 1 ? walk::Role::Host : walk::Role::Client, 5000);
    CHECK(r.w.error_presses() > 1);
    CHECK(r.w.error_presses() <= walk::kErrorTries);
    CHECK(r.g.error_go >= 2300);
    const uint64_t m = r.w.menu_frame();
    CHECK(m > 2300);
    CHECK_EQ(r.w.shift(), m + walk::kMenuSettle - walk::kDownAt);
    CHECK_EQ(first_press(r, walk::kKeyDown, m), m + walk::kMenuSettle);
    CHECK(r.g.room_at != 0);
    CHECK_EQ(count_lines(r, "the menu presses move"), 1);
    if (role == 2) {
      CHECK(!r.w.client_join_open(walk::kClientAAt + r.w.shift() + walk::kPressFrames - 1));
      CHECK(r.w.client_join_open(walk::kClientAAt + r.w.shift() + walk::kPressFrames));
    }
    // no A is held into the menu after the error screen went: A edges only at the menu presses
    for (uint64_t f = r.g.error_go; f < m + walk::kMenuSettle; ++f) CHECK_EQ(int(r.inputs[f].keys), 0);
  }
}

// An error screen that never goes: at most kErrorTries presses, then nothing until the deadline, then the walk stops
// for good (no input at all afterwards); the client's join window never opens
TEST(auto_walk_gives_up_without_a_menu) {
  Run r;
  r.g.boot = Boot::Broken;
  r.g.error_never = true;
  run(r, walk::Role::Client, uint32_t(walk::kMenuDeadline + 600));
  CHECK_EQ(r.w.error_presses(), walk::kErrorTries);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  for (uint64_t f = walk::kMenuDeadline; f < r.inputs.size(); ++f) CHECK_EQ(int(r.inputs[f].keys), 0);
  CHECK(!r.w.client_join_open(walk::kMenuDeadline + 100));
  CHECK_EQ(count_lines(r, "the battle menu did not come"), 1);
}

// Off 1.0's frames the player's own key ends the walk (the Switch hands the pads to the game once the boot turbo
// ends); on a normal boot a key does not (1.0's behaviour kept)
TEST(auto_walk_player_key_takes_over_only_off_the_1_0_frames) {
  {
    Run r;
    r.g.boot = Boot::Broken;
    r.g.error_interactive_from = 2300;
    run(r, walk::Role::Host, 5000, 2400);   // after the error went, before the shifted DOWN
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
    CHECK_EQ(first_press(r, walk::kKeyDown, 2300), 0u);
    CHECK(r.g.room_at == 0);
    CHECK_EQ(count_lines(r, "the player pressed a key"), 1);
  }
  {
    Run r;
    r.g.boot = Boot::Normal;
    run(r, walk::Role::Host, 3000, 2000);
    int diffs = 0;
    for (uint64_t f = 0; f < 3000; ++f) diffs += same(r.inputs[f], legacy(1, f)) ? 0 : 1;
    CHECK_EQ(diffs, 0);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
  }
}

// [v3.5 AUTOWALK RA-3] The player's own key on the error screen (dismissing it, as the walk's A does) no longer ends the
// walk: it goes on to the menu and to Recruiting / the room; a key after the menu is up still takes over
TEST(auto_walk_error_screen_player_key_does_not_end_the_walk) {
  for (int c1 = 0; c1 <= 1; ++c1) {
    for (int role = 1; role <= 2; ++role) {
      Run r;
      r.g.boot = Boot::Broken;
      run(r, role == 1 ? walk::Role::Host : walk::Role::Client, 4500, 1700,
          c1 ? walk::Version::C1 : walk::Version::Walk10);   // the error screen stands from 1673, the walk's A from 1733
      CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
      CHECK(r.g.room_at != 0);
      CHECK_EQ(count_lines(r, "the player pressed a key on the error screen: the walk goes on"), 1);
      CHECK_EQ(count_lines(r, "the walk leaves the menus to the player"), 0);
    }
  }
  {
    Run r;
    r.g.boot = Boot::Broken;
    run(r, walk::Role::Host, 4500, 1850, walk::Version::C1);   // after the menu is up, before its DOWN: the old behaviour
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
    CHECK_EQ(count_lines(r, "the walk leaves the menus to the player"), 1);
  }
}

// Recruiting that does not open after the last press is said once (the console log shows where the walk ended)
TEST(auto_walk_says_when_recruiting_does_not_open) {
  Run q;
  q.g.boot = Boot::Normal;
  q.w.configure(walk::Role::Host);
  for (uint64_t f = 0; f < 3000; ++f) {
    const walk::View v = walk::read_view(q.g.ram.b.data(), uint32_t(q.g.ram.b.size()));
    q.w.step(f, v, 0);
    for (const auto& l : q.w.lines()) q.lines.push_back(l);
    q.g.step(f, walk::Input{});   // the game never sees the walk's keys
  }
  CHECK_EQ(count_lines(q, "Recruiting is not open"), 1);
  CHECK(q.w.stage() == walk::AutoWalk::Stage::Menu);
}

TEST(auto_walk_off) {
  walk::AutoWalk w;
  w.configure(walk::Role::Off);
  CHECK(w.lines().empty());
  FakeRam ram;
  const walk::View v = walk::read_view(ram.b.data(), uint32_t(ram.b.size()));
  for (uint64_t f = 0; f < 3000; ++f) {
    const walk::Input in = w.step(f, v, 0);
    CHECK(in.keys == 0 && !in.touch);
  }
  CHECK(w.stage() == walk::AutoWalk::Stage::Off);
}

// ── [v3.1 SWBOOT-C1] ────────────────────────────────────────────────────────────────────────────────────────────────

TEST(auto_walk_bright_clear) {
  CHECK(walk::bright_clear(0x0000));
  CHECK(walk::bright_clear(0x4000));    // mode up, factor 0
  CHECK(walk::bright_clear(0x0010));    // mode off
  CHECK(!walk::bright_clear(0x4010));   // white
  CHECK(!walk::bright_clear(0x8001));   // the first step to black
  CHECK(!walk::bright_clear(0xC010));   // mode 3 (reserved) with a factor counts as not clear
}

// C1 on a normal and a fresh save: the boot steps are 1.0's; every menu press comes the gap after the fade the game
// waits for (and after the model's readiness: nothing is lost), the presses before 1.0's DOWN at 2140; the host opens
// Recruiting, the client its room; the fast-forward latch turns off at the WM session's start, never earlier
TEST(auto_walk_c1_presses_by_the_fade_state) {
  for (Boot boot : {Boot::Normal, Boot::Fresh}) {
    for (int role = 1; role <= 2; ++role) {
      Run r;
      r.g.boot = boot;
      run_c1(r, role == 1 ? walk::Role::Host : walk::Role::Client, 3000);
      for (uint64_t f = 0; f < 1562; ++f) CHECK(same(r.inputs[f], legacy(role, f)));   // the boot part is 1.0's
      const walk::C1Gaps gp;                                             // the defaults
      const uint64_t up = boot == Boot::Normal ? 1674u : 1888u;          // the walk's menu up (as REC-AUTO)
      const uint64_t clear_seen = boot == Boot::Normal ? 1719u : 1925u;  // the view after the fade-in's last frame
      CHECK_EQ(r.w.menu_frame(), up);
      CHECK_EQ(first_press(r, walk::kKeyDown, 1562), clear_seen + gp.down_after_fade);
      CHECK_EQ(r.g.accepted_down, clear_seen + gp.down_after_fade);
      CHECK(r.g.accepted_down >= clear_seen + 1 + 14);                   // >= 14 frames past the game's readiness
      CHECK(gp.a_after_down >= walk::kPressFrames + 4);
      CHECK(gp.after_mp_fade >= 14 && gp.join_a_after_down >= walk::kPressFrames + 4);
      const uint64_t a = clear_seen + gp.down_after_fade + gp.a_after_down;
      CHECK_EQ(first_press(r, walk::kKeyA, clear_seen), a);
      CHECK_EQ(r.g.accepted_a, a);
      CHECK(r.g.in_multi && !r.g.in_single);
      const uint64_t mp = a + 75;   // the view after the Multiplayer menu's fade-in (a + 74)
      if (role == 1) {
        CHECK_EQ(first_press(r, walk::kKeyA, a + 12), mp + gp.after_mp_fade);
        CHECK_EQ(r.g.accepted_final, mp + gp.after_mp_fade);
        CHECK(r.g.room_host);
      } else {
        const uint64_t ja = mp + gp.after_mp_fade + gp.join_a_after_down;
        CHECK_EQ(first_press(r, walk::kKeyDown, a), mp + gp.after_mp_fade);
        CHECK_EQ(r.g.accepted_mp_down, mp + gp.after_mp_fade);
        CHECK_EQ(first_press(r, walk::kKeyA, a + 12), ja);
        CHECK_EQ(r.g.accepted_final, ja);
        CHECK(!r.g.room_host);
        CHECK(!r.w.client_join_open(ja + walk::kPressFrames - 1));
        CHECK(r.w.client_join_open(ja + walk::kPressFrames));
        CHECK_EQ(r.w.join_open_frame(), ja + walk::kPressFrames);
      }
      CHECK(r.g.accepted_final < walk::kDownAt);   // the whole menu walk before 1.0's first menu press
      CHECK(r.g.room_at != 0);
      CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
      CHECK(!r.w.needs_view());
      CHECK_EQ(r.w.shift(), 0u);
      // the latch: on through the boot, off from the frame the walk sees the WM session, never on again
      CHECK_EQ(r.w.wm_frame(), r.g.wm_from + 1);
      for (uint64_t f = 0; f < 3000; ++f) CHECK_EQ(bool(r.turbo[f]), f < r.g.wm_from + 1);
      CHECK_EQ(count_lines(r, "auto walk on (C1"), 1);
      CHECK_EQ(count_lines(r, "the menu's fade-in is over"), 1);
      CHECK_EQ(count_lines(r, "the A was taken"), 2);
      CHECK_EQ(count_lines(r, "the Multiplayer menu is up"), 1);
      CHECK_EQ(count_lines(r, "the boot fast-forward ends: the game's WM session started"), 1);
      CHECK_EQ(count_lines(r, role == 1 ? "step 7: A (Recruit)" : "step 8: A (Join)"), 1);
      CHECK_EQ(count_lines(r, role == 1 ? "Recruiting is open" : "in a room"), 1);
      CHECK_EQ(count_lines(r, "walk stops"), 0);
      // nothing pressed after the last press is over
      for (uint64_t f = r.g.accepted_final + walk::kPressFrames; f < 3000; ++f) CHECK_EQ(int(r.inputs[f].keys), 0);
    }
  }
}

// A broken save: REC-AUTO's error screen path (A 60 frames after it shows), then C1 from the menu's own fade-in
TEST(auto_walk_c1_broken_save_hands_over_to_the_menu) {
  for (int role = 1; role <= 2; ++role) {
    Run r;
    r.g.boot = Boot::Broken;
    run_c1(r, role == 1 ? walk::Role::Host : walk::Role::Client, 4000);
    CHECK_EQ(r.w.error_presses(), 1);
    CHECK_EQ(first_press(r, walk::kKeyA, 1600), 1673u + walk::kErrorSettle);
    CHECK_EQ(r.w.menu_frame(), r.g.menu_at + 2);
    CHECK_EQ(r.g.accepted_down, r.g.menu_at + 46 + 1 + walk::C1Gaps{}.down_after_fade);
    CHECK(r.g.room_at != 0);
    CHECK_EQ(int(r.g.room_host), int(role == 1));
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
    CHECK_EQ(count_lines(r, "A on the error screen, try 1"), 1);
    CHECK_EQ(count_lines(r, "the menu presses move"), 0);   // C1 has no shift
  }
}

// The fresh and broken saves' screens (0x23 / 0x0D) are waited for in WaitMenu, never a reason to stop; an error
// screen that never goes still stops at the deadline, with the latch off then (the session's frame-2320 cap ended the
// fast-forward long before: the player walks by hand, RA-3)
TEST(auto_walk_c1_error_never_stops_and_latch_ends) {
  Run r;
  r.g.boot = Boot::Broken;
  r.g.error_never = true;
  run_c1(r, walk::Role::Host, uint32_t(walk::kMenuDeadline + 600));
  CHECK_EQ(r.w.error_presses(), walk::kErrorTries);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK(r.turbo[walk::kMenuDeadline - 1]);
  CHECK(!r.turbo[walk::kMenuDeadline]);
  CHECK(!r.w.turbo_wanted());
  CHECK_EQ(count_lines(r, "the boot fast-forward ends: the walk stopped"), 1);
  for (uint64_t f = walk::kMenuDeadline; f < r.inputs.size(); ++f) CHECK_EQ(int(r.inputs[f].keys), 0);
}

// A lost Main Menu DOWN (negative test): the Multiplayer A opens Single Player instead; the walk's Recruit A starts no
// fade there. [v3.5 AUTOWALK C1-1] The Recruit A is pressed again (kC1Retries more times); when the game never takes it the
// walk stops (no further press, the latch off) instead of pressing on in an unknown screen. A lost Main Menu DOWN itself
// is not observable (the cursor is not read): this is the one case that still ends in "walk by hand".
TEST(auto_walk_c1_lost_down_stops_the_walk) {
  Run r;
  r.g.drop_down = 1;
  run_c1(r, walk::Role::Host, 3000);
  CHECK(r.g.in_single && !r.g.in_multi);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK_EQ(count_lines(r, "the A (Recruit) was not taken: pressing again"), walk::kC1Retries);
  CHECK_EQ(count_lines(r, "the A (Recruit) was not taken (no fade within"), 1);
  CHECK_EQ(count_lines(r, "the boot fast-forward ends: the walk stopped"), 1);
  CHECK(r.g.room_at == 0);
  CHECK(!r.w.turbo_wanted());
  int edges = 0;
  uint64_t last = 0;
  for (uint64_t f = r.g.accepted_a + 80; f < 3000; ++f) {
    edges += (r.inputs[f].keys & walk::kKeyA) && !(r.inputs[f - 1].keys & walk::kKeyA) ? 1 : 0;
    if (r.inputs[f].keys) last = f;
  }
  CHECK_EQ(edges, walk::kC1Retries + 1);
  CHECK(last < r.g.accepted_a + 80 + 1 + 3 * (walk::kC1TakeWindow + 2) + 40 + walk::kPressFrames);   // nothing after the last try
}

// A client whose Join DOWN is lost (the research's cj_1200_2: the station opened Recruiting as a parent): the walk sees
// the host's Recruiting on a client and stops, never "in a room". [v3.5 AUTOWALK C1-2] Backing out with B was tried on the
// real game and ends the app's session (the game's WM_End): not a way back, so the walk keeps its stop.
TEST(auto_walk_c1_client_on_recruiting_stops) {
  Run r;
  r.g.drop_mp_down = 1;
  run_c1(r, walk::Role::Client, 3000);
  CHECK(r.g.room_host);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK_EQ(count_lines(r, "the game opened Recruiting, not the room list"), 1);
  CHECK_EQ(count_lines(r, "in a room"), 0);
  CHECK(!r.w.client_join_open(2900));
  CHECK_EQ(first_press(r, 1u << 1, 0), 0u);   // no B, nothing after the stop
}

// A good boot is unchanged: no press is ever repeated
TEST(auto_walk_c1_no_repeat_on_a_normal_boot) {
  for (int role = 1; role <= 2; ++role) {
    Run r;
    run_c1(r, role == 1 ? walk::Role::Host : walk::Role::Client, 3000);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
    CHECK_EQ(count_lines(r, "pressing again"), 0);
  }
}

// [v3.5 AUTOWALK C1-1] A lost Multiplayer A / Recruit A / Join A is pressed again (up to kC1Retries more), the walk goes
// on; one press more than that is lost too and the walk stops after kC1Retries + 1 presses
TEST(auto_walk_c1_lost_a_is_pressed_again) {
  for (int role = 1; role <= 2; ++role) {
    const walk::Role rl = role == 1 ? walk::Role::Host : walk::Role::Client;
    Run plain;
    run_c1(plain, rl, 3500);
    {
      Run r;
      r.g.drop_mp_a_n = 1;
      run_c1(r, rl, 3500);
      CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
      CHECK_EQ(count_lines(r, "the A (Multiplayer) was not taken: pressing again (try 2 of 3)"), 1);
      CHECK(r.g.accepted_a > plain.g.accepted_a);
      CHECK(r.g.room_at != 0);
    }
    {
      Run r;
      r.g.drop_final_n = walk::kC1Retries;
      run_c1(r, rl, 3500);
      CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
      CHECK_EQ(count_lines(r, "pressing again"), walk::kC1Retries);
      CHECK(r.g.accepted_final > plain.g.accepted_final);
      CHECK(r.g.room_at != 0);
      CHECK_EQ(count_lines(r, "the walk stops"), 0);
    }
    {
      Run r;
      r.g.drop_final_n = walk::kC1Retries + 1;
      run_c1(r, rl, 3500);
      CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
      CHECK_EQ(count_lines(r, "pressing again"), walk::kC1Retries);
      CHECK_EQ(count_lines(r, "was not taken (no fade within"), 1);
      CHECK(r.g.room_at == 0);
    }
  }
}

// A permanently lost Recruit A (the old "not taken" test): kC1Retries + 1 presses, then the walk stops, nothing after
TEST(auto_walk_c1_final_a_not_taken) {
  Run r;
  r.g.drop_final_a = true;
  run_c1(r, walk::Role::Host, 3000);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK_EQ(count_lines(r, "step 7: A (Recruit)"), 1);
  CHECK_EQ(count_lines(r, "the A (Recruit) was not taken: pressing again"), walk::kC1Retries);
  CHECK_EQ(count_lines(r, "the A (Recruit) was not taken (no fade within"), 1);
  int edges = 0;
  for (uint64_t f = r.g.accepted_a + walk::kPressFrames; f < 3000; ++f)
    edges += (r.inputs[f].keys & walk::kKeyA) && !(r.inputs[f - 1].keys & walk::kKeyA) ? 1 : 0;
  CHECK_EQ(edges, walk::kC1Retries + 1);
}

// The profile-name rule (it writes the name once per presented step, up to ~48 frames after the profile is valid in
// the fast-forward): the Recruit / Join A waits for it, at most kC1NamerWait frames; the other presses do not wait
TEST(auto_walk_c1_waits_for_the_profile_name) {
  {
    Run plain;
    run_c1(plain, walk::Role::Host, 3000);
    Run r;
    r.g.namer_until = plain.g.accepted_final + 30;
    run_c1(r, walk::Role::Host, 3000);
    CHECK_EQ(r.g.accepted_a, plain.g.accepted_a);
    CHECK_EQ(r.g.accepted_final, plain.g.accepted_final + 30);
    CHECK_EQ(count_lines(r, "the profile name is not written yet"), 1);
    CHECK_EQ(count_lines(r, "the profile name is written"), 1);
    CHECK(r.g.room_at != 0);
  }
  {
    Run plain;
    run_c1(plain, walk::Role::Client, 3000);
    Run r;
    r.g.namer_until = 100000;   // never
    run_c1(r, walk::Role::Client, 3000);
    CHECK_EQ(r.g.accepted_mp_down, plain.g.accepted_mp_down);
    CHECK_EQ(r.g.accepted_final, plain.g.accepted_final + walk::kC1NamerWait);
    CHECK_EQ(count_lines(r, "the profile name did not come in time"), 1);
    CHECK(r.g.room_at != 0);
  }
}

// The latch is one way: a WM session that goes Dormant again (the player backed out of the list: WM_End / WM_Finish)
// never turns the fast-forward back on; a walk that gives up (Recruiting does not open) turns it off too
TEST(auto_walk_c1_latch_is_one_way) {
  {
    Run r;
    r.w.configure(walk::Role::Host, walk::Version::C1);
    // the loop of run(), with the WM session Dormant again 5 frames after it started (the walk still reads the view
    // then: Recruiting comes 14 frames after the WM session's start)
    r.g.host = true;
    for (uint64_t f = 0; f < 3000; ++f) {
      if (r.g.wm_from != 0 && r.g.wm_until == 0) r.g.wm_until = r.g.wm_from + 5;
      walk::View v = r.w.needs_view() ? walk::read_view(r.g.ram.b.data(), uint32_t(r.g.ram.b.size())) : walk::View{};
      if (r.w.needs_view() && f > 0) {
        v.bright_a = v.bright_b = r.g.bright(f - 1);
        v.wm_active = r.g.wm_active(f - 1);
      }
      r.inputs.push_back(r.w.step(f, v, 0));
      r.turbo.push_back(r.w.turbo_wanted());
      r.g.step(f, r.inputs.back());
    }
    CHECK(r.g.wm_until != 0);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
    for (uint64_t f = r.g.wm_from + 1; f < 3000; ++f) CHECK(!r.turbo[f]);
  }
  {
    Run r;
    r.g.no_room = true;   // the game takes the Recruit A but neither the WM session nor Recruiting ever come
    run_c1(r, walk::Role::Host, 3000);
    CHECK_EQ(count_lines(r, "Recruiting is not open"), 1);
    CHECK_EQ(count_lines(r, "the boot fast-forward ends: the walk gave up"), 1);
    CHECK(!r.w.turbo_wanted());
    const uint64_t give_up = r.g.accepted_final + walk::kPressFrames + walk::kDoneGrace;
    CHECK(r.turbo[give_up - 1]);
    CHECK(!r.turbo[give_up]);
  }
}

// C1: a key of the player after the boot steps ends the walk (C1 never presses on 1.0's frames), the latch with it
TEST(auto_walk_c1_player_key_takes_over) {
  Run r;
  run_c1(r, walk::Role::Host, 3000, 1740);   // between the DOWN and the Multiplayer A
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK_EQ(count_lines(r, "the player pressed a key"), 1);
  CHECK(!r.w.turbo_wanted());
  CHECK(r.g.room_at == 0);
  for (uint64_t f = 1741; f < 3000; ++f) CHECK_EQ(int(r.inputs[f].keys), 0);
}

// The readiness model against the gaps (the probes of the report, on the model): one frame less than the game takes
// loses the Main Menu DOWN (the walk then stops at the Recruit A) or the client's Join DOWN (Recruiting: stop); the
// earliest frame the game takes works; the defaults keep 19 / 20 frames of margin
TEST(auto_walk_c1_gaps_against_the_readiness) {
  {
    Run r;
    run_c1(r, walk::Role::Host, 3000, 0, walk::C1Gaps{0, 16, 16, 16});   // DOWN on the first clear frame: lost
    CHECK(r.g.accepted_down == 0);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  }
  {
    Run r;
    run_c1(r, walk::Role::Host, 3000, 0, walk::C1Gaps{1, 1, 0, 16});   // the earliest the model takes, A on the release
    CHECK_EQ(r.g.accepted_down, 1720u);
    CHECK(r.g.room_at != 0);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
  }
  {
    Run r;   // the Multiplayer menu's DOWN on the first frame it takes input (the frame its fade-in is seen over)
    walk::C1Gaps g{16, 16, 0, 16};
    run_c1(r, walk::Role::Client, 3000, 0, g);
    CHECK(r.g.accepted_mp_down != 0);   // +0 is the first frame the model takes
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
  }
}

// Walk10 (BLT2_WALK_C1=0 / walk10) leaves the fast-forward to the session's frame-2320 limit, as 1.0: always wanted
TEST(auto_walk_walk10_turbo_is_the_sessions) {
  Run r;
  run(r, walk::Role::Host, 3000);
  for (uint64_t f = 0; f < 3000; ++f) CHECK(r.turbo[f]);
  CHECK(r.w.version() == walk::Version::Walk10);
  walk::AutoWalk off;
  off.configure(walk::Role::Off, walk::Version::C1);
  CHECK(!off.turbo_wanted());
}

// ── [v3.1 SWBOOT-C2] ────────────────────────────────────────────────────────────────────────────────────────────────

namespace {

int key_edges(const Run& r, uint16_t key, uint64_t from = 0, uint64_t to = ~0ull) {
  int n = 0;
  for (uint64_t f = std::max<uint64_t>(from, 1); f < r.inputs.size() && f < to; ++f)
    n += (r.inputs[f].keys & key) && !(r.inputs[f - 1].keys & key) ? 1 : 0;
  return n;
}
int touch_edges(const Run& r, uint64_t from = 0, uint64_t to = ~0ull) {
  int n = 0;
  for (uint64_t f = std::max<uint64_t>(from, 1); f < r.inputs.size() && f < to; ++f)
    n += r.inputs[f].touch && !r.inputs[f - 1].touch ? 1 : 0;
  return n;
}
uint64_t last_input(const Run& r) {
  uint64_t last = 0;
  for (uint64_t f = 0; f < r.inputs.size(); ++f)
    if (r.inputs[f].keys || r.inputs[f].touch) last = f;
  return last;
}
bool battle_touch(const Run& r) {   // a touch on Select Mode's Battle Mode point anywhere in the run
  for (const auto& in : r.inputs)
    if (in.touch && in.tx == 196) return true;
  return false;
}
walk::Role role_of(int role) { return role == 1 ? walk::Role::Host : walk::Role::Client; }

}  // namespace

TEST(auto_walk_c2_tone) {
  CHECK(walk::tone(0x0000) == walk::Tone::Clear);
  CHECK(walk::tone(0x4000) == walk::Tone::Clear);   // mode up, factor 0
  CHECK(walk::tone(0x0010) == walk::Tone::Clear);   // mode off
  CHECK(walk::tone(0x400f) == walk::Tone::ToWhite);
  CHECK(walk::tone(0x4010) == walk::Tone::White);
  CHECK(walk::tone(0x401f) == walk::Tone::White);   // factors above 16 count as 16
  CHECK(walk::tone(0x8001) == walk::Tone::ToBlack);
  CHECK(walk::tone(0x8010) == walk::Tone::Black);
  CHECK(walk::tone(0xC008) == walk::Tone::Other);
}

// The boot model under 1.0's presses gives the plain model's timeline (the battle overlay at 1671, the Main Menu up at
// 1674 / 1888): Walk10 (a C2 request is ignored) and C1 with C2 off press 1.0's boot frames byte for byte
TEST(auto_walk_c2_boot_model_matches_1_0) {
  for (Boot boot : {Boot::Normal, Boot::Fresh}) {
    for (int role = 1; role <= 2; ++role) {
      Run r10;
      r10.g.boot_model = true;
      r10.g.boot = boot;
      run(r10, role_of(role), 3000, 0, walk::Version::Walk10, walk::C1Gaps{}, true);
      int diffs = 0;
      for (uint64_t f = 0; f < 3000; ++f) diffs += same(r10.inputs[f], legacy(role, f)) ? 0 : 1;
      CHECK_EQ(diffs, 0);
      CHECK(r10.w.c2_step() == walk::AutoWalk::C2Step::Off);
      CHECK_EQ(r10.g.intro_go, 1200u);
      CHECK_EQ(r10.g.title_go, 1360u);
      CHECK_EQ(r10.g.sel_go, 1550u);
      CHECK_EQ(r10.g.scene_at, 1671u);
      CHECK_EQ(r10.w.menu_frame(), boot == Boot::Normal ? 1674u : 1888u);
      CHECK(r10.g.room_at != 0);
      Run r1;
      r1.g.boot_model = true;
      r1.g.boot = boot;
      run(r1, role_of(role), 3000, 0, walk::Version::C1, walk::C1Gaps{}, false);
      for (uint64_t f = 0; f < walk::kMenuWatchFrom; ++f) CHECK(same(r1.inputs[f], legacy(role, f)));
      CHECK(r1.w.c2_step() == walk::AutoWalk::C2Step::Off);
      CHECK_EQ(r1.g.scene_at, 1671u);
      CHECK(r1.g.room_at != 0);
      CHECK(r1.w.stage() == walk::AutoWalk::Stage::Done);
      CHECK_EQ(count_lines(r1, "C2:"), 0);
    }
  }
}

// C2 on a normal and a fresh save, host and client: each boot press comes its gap after the fade it waits for, once
// (A+START and the touch on the opening animation and the title as 1.0, Battle Mode taps at 1.0's point), all before
// 1.0's first boot press at 1200; C2 hands over to REC-AUTO's WaitMenu on Select Mode's white and C1 walks the menus;
// ~536 frames before 1.0's timeline; the fast-forward latch stays on until the WM session starts
TEST(auto_walk_c2_presses_by_the_fade_state) {
  for (Boot boot : {Boot::Normal, Boot::Fresh}) {
    for (int role = 1; role <= 2; ++role) {
      Run r;
      r.g.boot = boot;
      run_c2(r, role_of(role), 3000);
      const walk::C2Gaps gp;   // the defaults
      CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
      CHECK_EQ(first_press(r, walk::kKeyA, 1), 823u);   // the fade-up after frame 822, seen before frame 823
      CHECK_EQ(r.g.intro_go, 823u + gp.intro);
      CHECK_EQ(r.g.title_go, r.g.title_n + 1 + gp.title);         // the title's clear frame, seen one frame later
      CHECK_EQ(r.g.tap1_go, r.g.select_n + 1 + gp.tap1);
      CHECK_EQ(r.g.sel_go, r.g.tap1_go + gp.tap2);
      CHECK_EQ(r.w.c2_handover(), r.g.sel_go + 45);                // white after sel_go + 44
      CHECK(r.g.sel_go < 1200);                                    // the whole of C2 before 1.0's first boot press
      CHECK_EQ(r.g.scene_at, r.g.sel_go + 121);
      CHECK_EQ(r.w.menu_frame(), r.g.scene_at + (boot == Boot::Normal ? 3u : 217u));
      CHECK(r.w.menu_frame() + 500 <= (boot == Boot::Normal ? 1674u : 1888u));
      // one press per screen: A edges = the opening animation + the title; touches = those two + two Battle Mode taps
      CHECK_EQ(key_edges(r, walk::kKeyA, 0, r.w.c2_handover()), 2);
      CHECK_EQ(touch_edges(r, 0, r.w.c2_handover()), 4);
      CHECK_EQ(r.g.taps, 2);
      CHECK(r.g.room_at != 0);
      CHECK_EQ(int(r.g.room_host), int(role == 1));
      CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
      CHECK_EQ(count_lines(r, "auto walk on (C1+C2"), 1);
      CHECK_EQ(count_lines(r, "C2: the opening animation fades up"), 1);
      CHECK_EQ(count_lines(r, "C2: the opening animation was skipped"), 1);
      CHECK_EQ(count_lines(r, "C2: the title is up"), 1);
      CHECK_EQ(count_lines(r, "C2: the title press was taken"), 1);
      CHECK_EQ(count_lines(r, "C2: Select Mode is up"), 1);
      CHECK_EQ(count_lines(r, "C2: the tap was taken"), 1);
      CHECK_EQ(count_lines(r, "C2: Battle Mode opens"), 1);
      CHECK_EQ(count_lines(r, "step 1: A+START and a touch (the opening animation, C2)"), 1);
      CHECK_EQ(count_lines(r, "step 2: A+START and a touch (title, C2)"), 1);
      CHECK_EQ(count_lines(r, "step 3: touch Battle Mode (C2)"), 1);
      CHECK_EQ(count_lines(r, "step 4: touch Battle Mode again (C2)"), 1);
      CHECK_EQ(count_lines(r, "walk stops"), 0);
      CHECK_EQ(count_lines(r, role == 1 ? "Recruiting is open" : "in a room"), 1);
      // the latch: on through the boot, off from the frame the walk sees the WM session
      for (uint64_t f = 0; f < 3000; ++f) CHECK_EQ(bool(r.turbo[f]), f < r.g.wm_from + 1);
      if (role == 2) CHECK(r.w.client_join_open(r.g.accepted_final + walk::kPressFrames));
      for (uint64_t f = r.g.accepted_final + walk::kPressFrames; f < 3000; ++f) CHECK_EQ(int(r.inputs[f].keys), 0);
    }
  }
}

// A broken save after C2: Select Mode's white, then REC-AUTO's error screen (A), the Main Menu, C1
TEST(auto_walk_c2_broken_save_hands_over) {
  for (int role = 1; role <= 2; ++role) {
    Run r;
    r.g.boot = Boot::Broken;
    run_c2(r, role_of(role), 4000);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK_EQ(r.w.error_presses(), 1);
    CHECK_EQ(first_press(r, walk::kKeyA, r.w.c2_handover()), r.g.scene_at + 2 + walk::kErrorSettle);
    CHECK(r.g.room_at != 0);
    CHECK_EQ(int(r.g.room_host), int(role == 1));
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
    CHECK_EQ(count_lines(r, "error screen (scene 0x0D"), 1);
    CHECK_EQ(count_lines(r, "walk stops"), 0);
  }
}

// No fade signal (MASTER_BRIGHT reads 0 through the boot: e.g. a renderer that does not keep it): C2 disarms at kC2ArmBy
// before any press and the boot steps are 1.0's frames byte for byte; C1 goes on from the menu
TEST(auto_walk_c2_disarms_without_the_signal) {
  for (int role = 1; role <= 2; ++role) {
    Run r;
    r.g.no_boot_bright = true;
    run_c2(r, role_of(role), 3000);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Disarmed);
    for (uint64_t f = 0; f < walk::kMenuWatchFrom; ++f) CHECK(same(r.inputs[f], legacy(role, f)));
    CHECK_EQ(count_lines(r, "C2: the opening animation was not seen"), 1);
    CHECK_EQ(r.g.scene_at, 1671u);
    CHECK(r.g.room_at != 0);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
  }
}

// The press on the opening animation is not taken: no white within kC2IntroWhite, the walk stops (never presses again,
// never presses the title or Select Mode), the latch ends the fast-forward
TEST(auto_walk_c2_lost_intro_press_stops) {
  Run r;
  r.g.drop_intro = true;
  run_c2(r, walk::Role::Host, 3000);
  CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Stopped);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK_EQ(count_lines(r, "C2: the press on the opening animation was not taken: A+START again"), walk::kC2Retries);
  CHECK_EQ(count_lines(r, "C2: the press on the opening animation was not taken (no white within"), 1);
  CHECK_EQ(count_lines(r, "the boot fast-forward ends: the walk stopped"), 1);
  CHECK_EQ(key_edges(r, walk::kKeyA), walk::kC2Retries + 1);   // [v3.5 AUTOWALK C2-1] pressed again, then the stop
  CHECK(last_input(r) < 823 + (walk::kC2Retries + 1) * walk::kC2IntroWhite + walk::kPressFrames);
  CHECK(!battle_touch(r));
  CHECK(!r.turbo[823 + (walk::kC2Retries + 1) * walk::kC2IntroWhite + 2]);
  CHECK(r.g.room_at == 0);
}

// [v3.5 AUTOWALK C2-1] A lost first press (the animation's, the title's, the Battle Mode taps) is pressed again and the walk
// goes on; the room is reached as on a normal boot, later by the lost press
TEST(auto_walk_c2_lost_boot_press_is_pressed_again) {
  Run plain;
  run_c2(plain, walk::Role::Host, 3000);
  CHECK(plain.w.c2_step() == walk::AutoWalk::C2Step::Done);
  {
    Run r;
    r.g.drop_intro_n = 1;
    run_c2(r, walk::Role::Host, 3500);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK_EQ(count_lines(r, "C2: the press on the opening animation was not taken: A+START again (try 2 of 3)"), 1);
    CHECK(r.g.room_at != 0 && r.g.room_at > plain.g.room_at);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
  }
  {
    Run r;
    r.g.drop_title_n = 1;
    run_c2(r, walk::Role::Client, 3500);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK_EQ(count_lines(r, "C2: the press on the title was not taken: A+START again (try 2 of 3)"), 1);
    CHECK(r.g.room_at != 0 && r.g.room_at > plain.g.room_at);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
  }
  {
    Run r;
    r.g.drop_tap_n = 2;   // both taps lost: the pair goes again
    run_c2(r, walk::Role::Host, 3500);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK_EQ(count_lines(r, "C2: the Battle Mode tap was not taken: touching again (try 2 of 3)"), 1);
    CHECK(r.g.room_at != 0 && r.g.room_at > plain.g.room_at);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
  }
  {
    Run r;
    r.g.drop_tap_n = 3;   // the taps and the retry's first tap lost: its second one is the game's first, the pair goes again
    run_c2(r, walk::Role::Host, 3500);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK_EQ(count_lines(r, "C2: the Battle Mode tap was not taken: touching again"), 2);
  }
}

// The title press is not taken (no fade to black within kC2TakeWindow): the walk stops; the title is pressed once
TEST(auto_walk_c2_lost_title_press_stops) {
  Run r;
  r.g.drop_title = true;
  run_c2(r, walk::Role::Client, 3000);
  CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Stopped);
  CHECK_EQ(count_lines(r, "C2: the press on the title was not taken: A+START again"), walk::kC2Retries);
  CHECK_EQ(count_lines(r, "C2: the press on the title was not taken (no fade to black"), 1);
  CHECK_EQ(key_edges(r, walk::kKeyA), 1 + walk::kC2Retries + 1);   // the animation's + the title's presses
  CHECK(!battle_touch(r));
  CHECK(!r.w.turbo_wanted());
}

// Wrong screens: the title leaves to white instead of black, or a screen with its own scene word opens (Story mode reads
// the save): the walk stops at once and never taps Battle Mode
TEST(auto_walk_c2_wrong_screen_stops) {
  {
    Run r;
    r.g.title_to_white = true;
    run_c2(r, walk::Role::Host, 3000);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Stopped);
    CHECK_EQ(count_lines(r, "fades to white after the title press, not to black"), 1);
    CHECK(!battle_touch(r));
    CHECK_EQ(key_edges(r, walk::kKeyA), 2);
  }
  {
    Run r;
    r.g.story_after_title = true;
    run_c2(r, walk::Role::Host, 3000);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Stopped);
    CHECK_EQ(count_lines(r, "C2: the game left its boot screens (scene 0x30"), 1);
    CHECK(!battle_touch(r));
    CHECK(last_input(r) < r.g.story_at);
    CHECK(!r.w.turbo_wanted());
  }
}

// The taps are never taken: no fade to white within kC2TapTake, the walk touches again kC2Retries times, then stops
TEST(auto_walk_c2_lost_tap_stops) {
  Run r;
  r.g.drop_tap2 = true;
  r.g.drop_tap_n = 1000;
  run_c2(r, walk::Role::Host, 3000);
  CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Stopped);
  CHECK_EQ(count_lines(r, "C2: the Battle Mode tap was not taken: touching again"), walk::kC2Retries);
  CHECK_EQ(count_lines(r, "C2: the Battle Mode tap was not taken (no fade to white"), 1);
  CHECK_EQ(touch_edges(r), 2 + 2 + 2 * walk::kC2Retries);   // the two A+START presses (touch), the two taps, the retried pairs
  CHECK(r.g.scene_at == 0);
  CHECK(!r.w.turbo_wanted());
}

// A save whose Select Mode cursor is on Battle Mode opens it on the first tap: no second tap, the walk goes on
TEST(auto_walk_c2_first_tap_opens_battle_mode) {
  Run r;
  r.g.tap1_opens = true;
  run_c2(r, walk::Role::Host, 3000);
  CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
  CHECK_EQ(r.g.taps, 1);
  CHECK_EQ(count_lines(r, "C2: Battle Mode opened on the first tap"), 1);
  CHECK_EQ(count_lines(r, "step 4: touch Battle Mode again"), 0);
  CHECK(r.g.room_at != 0);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
}

// The gaps against the model's readiness (the probes of the report, on the model): zero gaps and a second tap one frame
// after the first one's release still work; a second tap that overlaps the first (no release) is lost and stops the walk
TEST(auto_walk_c2_gaps_against_the_readiness) {
  {
    Run r;
    run_c2(r, walk::Role::Host, 3000, walk::C2Gaps{0, 0, 0, walk::kPressFrames + 1});
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK_EQ(r.g.title_go, r.g.title_n + 1);
    CHECK_EQ(r.g.tap1_go, r.g.select_n + 1);
    CHECK(r.g.room_at != 0);
  }
  {
    Run r;
    run_c2(r, walk::Role::Host, 3000, walk::C2Gaps{0, 0, 0, 4});
    // [v3.5 AUTOWALK C2-1] the overlapping second tap is lost (the game sees one tap): the walk touches again and gets in
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK_EQ(r.g.taps, 2);
    CHECK_EQ(count_lines(r, "C2: the Battle Mode tap was not taken: touching again"), 1);
  }
}

// [v3.5 AUTOWALK REV-2] the client's join pulse: nothing before b0 + open_after, 4 frames of every 8 from there, no longer
// closed at b0 + 510 (a slow join stays pulsing) but at b0 + kC1JoinCloseAfter, or at the cap
TEST(auto_walk_c1_join_pulse_goes_on_for_a_slow_join) {
  const uint64_t b0 = 2000, open = 96, pulse = 8, on = 4, cap = 6000;
  // no default arguments naming locals: GCC (MinGW) rejects them in a lambda
  auto p3 = [&](uint64_t vb, uint64_t b, uint64_t c) { return walk::c1_join_pulse(vb, b, open, pulse, on, c); };
  auto p = [&](uint64_t vb) { return p3(vb, b0, cap); };
  CHECK(!p3(b0 + open, 0, cap));   // no beacon seen yet
  CHECK(!p(b0 + open - 1));
  for (uint64_t k = 0; k < 16; ++k) CHECK_EQ(p(b0 + open + k), (k % pulse) < on);
  int pulses_after_old_close = 0;
  for (uint64_t vb = b0 + 510; vb < b0 + walk::kC1JoinCloseAfter; ++vb) pulses_after_old_close += p(vb) ? 1 : 0;
  CHECK(pulses_after_old_close > 300);   // 4 of every 8 frames: ~ (1500 - 510) / 2
  CHECK(!p(b0 + walk::kC1JoinCloseAfter));
  CHECK(!p(b0 + walk::kC1JoinCloseAfter + 100));
  for (uint64_t vb = 5990; vb < 6100; ++vb) CHECK(!p3(vb, 5000, 6000) || vb < 6000);   // the cap wins
}

// [3.5 KUCUK-4, ruling 255] the single player's intro skip (Role::Menu): C2's two boot presses exactly as the host's walk (same
// frames, same keys and touches), done the frame Select Mode's fade-in is seen over: no Battle Mode tap, nothing pressed after,
// the fast-forward latch off from there; the game stands on Select Mode
TEST(auto_walk_menu_skips_the_intro_to_select_mode) {
  for (Boot boot : {Boot::Normal, Boot::Fresh, Boot::Broken}) {
    Run host, r;
    host.g.boot = boot;
    r.g.boot = boot;
    run_c2(host, walk::Role::Host, 3000);
    run_c2(r, walk::Role::Menu, 3000);
    CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Done);
    CHECK(r.w.stage() == walk::AutoWalk::Stage::Done);
    CHECK(r.w.role() == walk::Role::Menu);
    const uint64_t done = r.w.c2_handover();
    CHECK_EQ(done, r.g.select_n + 1);   // Select Mode's clear frame, seen one frame later (the host taps at done + tap1)
    CHECK_EQ(host.g.tap1_go, done + walk::C2Gaps{}.tap1);
    // up to Select Mode the same input as the host's walk, frame for frame
    for (uint64_t f = 0; f < done; ++f) CHECK(same(r.inputs[f], host.inputs[f]));
    CHECK_EQ(r.g.intro_go, host.g.intro_go);
    CHECK_EQ(r.g.title_go, host.g.title_go);
    // nothing after: no tap, Battle Mode never opens, no menu press, no room
    CHECK(!battle_touch(r));
    CHECK_EQ(r.g.taps, 0);
    CHECK_EQ(r.g.sel_go, 0u);
    CHECK_EQ(r.g.scene_at, 0u);
    CHECK(last_input(r) < done);
    CHECK(r.g.room_at == 0);
    CHECK(!r.w.needs_view());
    // the fast-forward: on through the boot, off from the frame the walk is done (then the player sees Select Mode)
    for (uint64_t f = 0; f < 3000; ++f) CHECK_EQ(bool(r.turbo[f]), f < done);
    CHECK_EQ(count_lines(r, "intro skip on"), 1);
    CHECK_EQ(count_lines(r, "C2: Select Mode is up (its fade-in is over): the walk is done; the player chooses"), 1);
    CHECK_EQ(count_lines(r, "the boot fast-forward ends: the walk is done"), 1);
    CHECK_EQ(count_lines(r, "step 3:"), 0);
    CHECK_EQ(count_lines(r, "walk stops"), 0);
    CHECK_EQ(count_lines(r, "[walk] menu: "), count_lines(r, "[walk] "));   // every line says "menu"
    CHECK(done < 1200);   // the player's menu before 1.0's first boot press
  }
}

// [KUCUK-4] no fade signal: the menu walk presses nothing at all and stops at kC2ArmBy (the boot goes on as before, not on 1.0's
// frames: those would open Battle Mode); without C1+C2 the role is off from the start
TEST(auto_walk_menu_never_presses_without_the_signal) {
  Run r;
  r.g.no_boot_bright = true;
  run_c2(r, walk::Role::Menu, 3000);
  CHECK(r.w.c2_step() == walk::AutoWalk::C2Step::Disarmed);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK_EQ(last_input(r), 0u);
  CHECK(!r.inputs[0].touch && r.inputs[0].keys == 0);
  CHECK_EQ(r.g.intro_go, 0u);
  CHECK_EQ(count_lines(r, "no intro skip; the walk stops, nothing was pressed"), 1);
  for (uint64_t f = 0; f < 3000; ++f) CHECK_EQ(bool(r.turbo[f]), f < walk::kC2ArmBy);
  for (int c2 = 0; c2 < 2; ++c2) {
    for (walk::Version v : {walk::Version::Walk10, walk::Version::C1}) {
      if (c2 == 1 && v == walk::Version::C1) continue;   // C1+C2: the case above
      Run o;
      o.g.boot_model = true;
      run(o, walk::Role::Menu, 2000, 0, v, walk::C1Gaps{}, c2 == 1);
      CHECK(o.w.role() == walk::Role::Off && o.w.stage() == walk::AutoWalk::Stage::Off);
      CHECK(!o.w.turbo_wanted());
      CHECK_EQ(last_input(o), 0u);
      CHECK_EQ(count_lines(o, "the intro skip needs C1+C2"), 1);
    }
  }
}

// [KUCUK-4] a wrong screen after the title (Story mode's own scene word) stops the menu walk like the host's: nothing more
TEST(auto_walk_menu_stops_on_a_wrong_screen) {
  Run r;
  r.g.story_after_title = true;
  run_c2(r, walk::Role::Menu, 3000);
  CHECK(r.w.stage() == walk::AutoWalk::Stage::Stopped);
  CHECK(!battle_touch(r));
  CHECK_EQ(count_lines(r, "the game left its boot screens"), 1);
  CHECK_EQ(count_lines(r, "the boot fast-forward ends: the walk stopped"), 1);
}
