// app20/tests/ui_host/sonan_sim.cpp -- see sonan_sim.h ([B12] Son An prototype, ui_host --sonan-sim).
#include "sonan_sim.h"

#include <algorithm>
#include <cmath>

namespace blt2::tools {

namespace {

constexpr uint32_t kCols[8] = {0xF4F6FB, 0x2B2F3A, 0xE5484D, 0x3B82F6, 0x34C759, 0xFFC72C, 0xF472B6, 0x22D3EE};
constexpr int kDeathLegacy[8] = {-1, -1, 200, -1, -1, 420, -1, 560};   // death frames (slots 2, 5, 7); -1 survives
constexpr int kDecideLead = 72;   // [SONAN-35] the round is decided this many frames before the battle view ends (1.2 s > the 1 s tail)

// the death frame of slot s with `survivors` players left alive (1..7; 0 = the legacy table: slots 2, 5, 7 die); slots
// 0..survivors-1 live, the others die one after the other from frame 150 on (so every death clip has its 7 s before
// as far as the run is long)
int death_frame(int s, int survivors) {
  if (survivors <= 0) return kDeathLegacy[s];
  if (s < survivors) return -1;
  return 150 + 45 * (s - survivors);
}
constexpr int kDyingFrames = 40;                                 // object state 6 before the bomber disappears

// the bomber's position in the stacked 256x384 picture at frame f (a slow Lissajous path per slot, inside the field)
void pos(int s, int f, int* x, int* y) {
  const double t = double(f) / 60.0;
  const double cx = 40 + 176 * ((s % 4) + 0.5) / 4.0, cy = 210 + 150 * ((s / 4) + 0.5) / 2.0;
  *x = int(cx + 22 * std::sin(t * (0.9 + 0.13 * s) + s));
  *y = int(cy + 18 * std::cos(t * (0.7 + 0.11 * s) + 2 * s));
}

void put(std::vector<uint32_t>& top, std::vector<uint32_t>& bottom, int x, int y, uint32_t c) {
  if (x < 0 || x >= 256 || y < 0 || y >= 384) return;
  if (y < 192) top[size_t(y) * 256 + size_t(x)] = c;
  else bottom[size_t(y - 192) * 256 + size_t(x)] = c;
}

}  // namespace

void sonan_sim_frame(int frame, int battle_frames, const UiOkWait& base_ok, UiFrameInput& in, std::vector<uint32_t>& top,
                     std::vector<uint32_t>& bottom, int survivors, int players, int win_mask, bool win_valid, int killers) {
  players = players < 1 ? 1 : (players > 8 ? 8 : players);
  top.assign(256 * 192, 0xFF000000u);
  bottom.assign(256 * 192, 0xFF000000u);
  in.timing.time_s = double(frame) / 60.0;
  const bool battle = frame < battle_frames;
  // the picture: a dark top screen with a moving HUD bar (so a crop that reaches it changes too), a checkerboard field
  for (int y = 0; y < 384; ++y) {
    for (int x = 0; x < 256; ++x) {
      uint32_t c;
      if (y < 192) {
        c = 0xFF101830u | (uint32_t((y * 60) / 192) << 8);
        if (y < 16) c = ((x + frame) / 8) % 2 ? 0xFF202848u : 0xFF283058u;
      } else {
        const bool cell = (((x - 8) / 16) + ((y - 216) / 16)) % 2 == 0;
        c = (x < 8 || x >= 248 || y < 216 || y >= 376) ? 0xFF505A6Au : cell ? 0xFF2E6B3Au : 0xFF285C33u;
      }
      put(top, bottom, x, y, c);
    }
  }
  if (win_mask != -1) {   // [3.6 D-SONAN] the tracker's part: the round is open while it is fought and its result is in the ring when it ends
    UiKarne& k = in.match.karne;
    k.tracker = 1;
    k.game = 1;
    k.live = true;
    k.round_key = 0x0100;
    k.round_open = battle;
    k.results = {};
    k.results_total = 0;
    k.death_killer.fill(-1);
    if (killers > 0) {   // [3.6 D-SAHIP-CEVAP K9] the dead seats in the order they die (slot order: death_frame grows with the slot)
      int nth = 0;
      for (int s = 0; s < players; ++s) {
        if (death_frame(s, survivors) < 0) continue;
        if (killers == 1) k.death_killer[size_t(s)] = int8_t(nth % 3 == 0 ? 0 : (nth % 3 == 1 ? s : -1));
        else if (killers == 2) k.death_killer[size_t(s)] = int8_t(players - 1);
        else if (killers == 3) k.death_killer[size_t(s)] = int8_t(s);
        ++nth;
      }
    }
    if (!battle && win_mask >= 0) {
      k.results[0] = UiBahisResult{0x0100, uint8_t(win_mask & 0xFF), win_valid};
      k.results_total = 1;
    }
  }
  in.match.ram = UiRamSnapshot{};
  if (battle) {
    in.match.ram.valid = true;
    in.match.ram.n_players = players;
    in.match.ram.own_slot = 0;
    in.match.ram.decided = frame >= battle_frames - kDecideLead;   // [SONAN-35] the round-ending frame, 1.2 s before the end screen
    for (int s = 0; s < players; ++s) {
      UiRamSlot& r = in.match.ram.slot[size_t(s)];
      const int df = death_frame(s, survivors);
      const int f = df >= 0 ? std::min(frame, df) : frame;   // a dead bomber stays where it fell
      int x = 0, y = 0;
      pos(s, f, &x, &y);
      r.valid = true;
      r.x = int16_t(x);
      r.y = int16_t(y);
      r.dying = df >= 0 && frame >= df;
      r.visible = !(df >= 0 && frame >= df + kDyingFrames);
      r.alive = !r.dying && r.visible;
      r.kind = s == 0 ? RamKind::Human : RamKind::Cpu;
      r.hud_row = int8_t(s / 4);
      r.hud_col = int8_t(s % 4);
      if (!r.visible) continue;
      // the stand-in sprite: 12x16, the slot colour with a dark outline, its feet at (x, y); dying = blinking
      if (r.dying && (frame / 4) % 2) continue;
      for (int dy = -16; dy < 0; ++dy) {
        for (int dx = -6; dx < 6; ++dx) {
          const bool edge = dy == -16 || dy == -1 || dx == -6 || dx == 5;
          put(top, bottom, x + dx, y + dy, edge ? 0xFF101010u : (0xFF000000u | kCols[s]));
        }
      }
      // a bomb trail of the alive ones: a black dot that moves with the frame number (the crop's own motion)
      if (r.alive) put(top, bottom, x + 8, y - 4 - (frame / 6) % 8, 0xFF000000u);
    }
    in.match.ok_wait = UiOkWait{};
  } else {
    in.match.ok_wait = base_ok;
    if (!in.match.ok_wait.active) {
      in.match.ok_wait.active = true;
      in.match.ok_wait.mark[0] = OkMark::Waiting;
    }
    in.match.ok_wait.seconds = float(frame - battle_frames) / 60.0f;
  }
}

}  // namespace blt2::tools
