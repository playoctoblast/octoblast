// app20/ui/theme.h -- the U2 design tokens (approved canvas context/u2/design, launcher/src/ui.rs) as ImGui colours,
// the widescreen scale rule and a few colour helpers. Owner: track B. Header only, no state.
#pragma once

#include <algorithm>
#include <cstdint>

#include "imgui.h"
#include "ui/ui_input.h"   // [MUI-1] Mob, mobile_class

namespace blt2::ui {

constexpr ImU32 rgb(int r, int g, int b) { return IM_COL32(r, g, b, 255); }
constexpr ImU32 rgba(int r, int g, int b, int a) { return IM_COL32(r, g, b, a); }

inline ImU32 with_alpha(ImU32 c, float a) {
  const int al = int(float((c >> IM_COL32_A_SHIFT) & 0xFF) * a + 0.5f);
  return (c & ~IM_COL32_A_MASK) | (ImU32(std::clamp(al, 0, 255)) << IM_COL32_A_SHIFT);
}

// linear mix of two colours, alpha included (egui lerp_color)
inline ImU32 mix(ImU32 a, ImU32 b, float t) {
  auto ch = [&](int sh) {
    const float x = float((a >> sh) & 0xFF), y = float((b >> sh) & 0xFF);
    return ImU32(std::clamp(x + (y - x) * t + 0.5f, 0.0f, 255.0f)) << sh;
  };
  return ch(IM_COL32_R_SHIFT) | ch(IM_COL32_G_SHIFT) | ch(IM_COL32_B_SHIFT) | ch(IM_COL32_A_SHIFT);
}

// egui's gamma_multiply on an opaque colour: scales every channel (premultiplied fade)
inline ImU32 fade(ImU32 c, float k) { return mix(c & ~IM_COL32_A_MASK, c, k); }

namespace col {
// launcher/src/ui.rs "U2 look" (premultiplied egui values converted to straight alpha)
constexpr ImU32 kBg = rgb(11, 16, 48);
constexpr ImU32 kPanel = rgba(17, 26, 62, 214);          // rgba(17,26,62,.84)
constexpr ImU32 kPanelSolid = rgb(17, 26, 62);
constexpr ImU32 kPanelBorder = rgb(46, 60, 126);
constexpr ImU32 kPanelShadow = rgba(11, 16, 48, 204);
constexpr ImU32 kRow = rgb(26, 36, 82);
constexpr ImU32 kRowHover = rgb(34, 48, 105);
constexpr ImU32 kSlotEmpty = rgba(13, 21, 51, 153);
constexpr ImU32 kDash = rgb(58, 74, 140);
constexpr ImU32 kField = rgb(11, 16, 48);
constexpr ImU32 kText = rgb(255, 255, 255);
constexpr ImU32 kSoft = rgb(201, 211, 245);
constexpr ImU32 kMuted = rgb(184, 195, 230);
constexpr ImU32 kFaint = rgb(141, 154, 199);
constexpr ImU32 kAccent = rgb(255, 199, 44);
constexpr ImU32 kAccentTop = rgb(255, 213, 79);
constexpr ImU32 kAccentHover = rgb(255, 222, 120);
constexpr ImU32 kAccentEdge = rgb(183, 121, 31);
constexpr ImU32 kOnAccent = rgb(35, 26, 0);
constexpr ImU32 kFocus = rgb(255, 210, 63);
constexpr ImU32 kGreen = rgb(74, 222, 128);
constexpr ImU32 kGoTop = rgb(21, 135, 62);
constexpr ImU32 kGoBottom = rgb(15, 111, 51);
constexpr ImU32 kGoEdge = rgb(10, 78, 36);
constexpr ImU32 kGoBorder = rgb(67, 209, 114);
constexpr ImU32 kYellow = rgb(255, 199, 44);
constexpr ImU32 kRed = rgb(229, 72, 77);
constexpr ImU32 kRedText = rgb(255, 138, 142);
constexpr ImU32 kGreyDot = rgb(98, 106, 126);
constexpr ImU32 kErrorBg = rgb(58, 22, 36);
constexpr ImU32 kErrorBorder = rgb(240, 104, 110);
constexpr ImU32 kErrorText = rgb(246, 222, 226);
constexpr ImU32 kInk = rgb(22, 15, 61);
constexpr ImU32 kLogoBlue = rgb(30, 64, 175);
constexpr ImU32 kHoverBlue = rgb(79, 163, 255);
constexpr ImU32 kOutlineBlue = rgb(79, 141, 255);
constexpr ImU32 kFocusPurple = rgb(160, 107, 255);
constexpr ImU32 kDim = rgba(5, 8, 24, 150);               // modal scrim
constexpr ImU32 kChipGreenBg = rgb(20, 53, 42);
constexpr ImU32 kChipYellowBg = rgb(58, 50, 18);
constexpr ImU32 kChipBlueBg = rgb(34, 48, 95);
constexpr ImU32 kChipRedBg = rgb(64, 20, 30);
constexpr ImU32 kLogBg = rgb(14, 21, 52);
}  // namespace col

// Player colours P1..P8 = the game's fixed bomber colours by slot: white, black, red, blue, green, yellow, pink, aqua.
constexpr ImU32 kPlayer[8] = {rgb(244, 246, 251), rgb(43, 47, 58),  rgb(229, 72, 77),  rgb(59, 130, 246),
                              rgb(52, 199, 89),   rgb(255, 199, 44), rgb(244, 114, 182), rgb(34, 211, 238)};
inline ImU32 player_col(int slot) { return kPlayer[((slot % 8) + 8) % 8]; }
// the card border of a joined player (P2's black needs a light ring)
inline ImU32 player_border(int slot) { return slot == 1 ? rgb(135, 144, 181) : player_col(slot); }
// readable text colour for a player colour (chat names, tags): black/white become the near-white
inline ImU32 player_text(int slot) {
  if (slot < 0) return col::kSoft;
  return (slot % 8) <= 1 ? rgb(244, 246, 251) : mix(player_col(slot), col::kText, 0.25f);
}

// Connection quality from a round trip in ms: <= 50 green, <= 150 yellow (the PLAN 8 Q2 ceiling), else red; < 0 unknown.
inline ImU32 rtt_color(float rtt_ms) {
  if (rtt_ms < 0) return col::kGreyDot;
  if (rtt_ms <= 50.0f) return col::kGreen;
  if (rtt_ms <= 150.0f) return col::kYellow;
  return col::kRed;
}

// The widescreen rule (NotOda, ui.rs frame_for): design base 1280x800 points, s = clamp(min(W/1280, H/800), 1, 2) on
// the window in OS points; content <= 1600 points, narrow < 1180 points wide, compact < 760 points high. The UI draws
// in framebuffer pixels, so one design point = s * dpi_scale pixels.
struct Frame {
  float scale = 1;   // s
  float px = 1;      // framebuffer pixels per design point (s * dpi)
  float w = 1280;    // window in design points
  float h = 800;
  bool narrow = false;
  bool compact = false;
  Mob mob = Mob::None;
  bool phone_p() const { return mob == Mob::PhoneP; }
  bool portrait() const { return mob == Mob::PhoneP || mob == Mob::TabletP; }   // a mobile portrait window (phone or tablet)
  bool phone() const { return mob == Mob::PhoneP || mob == Mob::PhoneL; }
  bool mobile_small() const { return mob == Mob::PhoneP || mob == Mob::PhoneL || mob == Mob::TabletP; }   // boards that leave the desktop layout
};

inline Frame frame_for(int fb_w, int fb_h, float dpi) {
  if (dpi <= 0) dpi = 1;
  const float win_w = std::max(1.0f, float(fb_w) / dpi), win_h = std::max(1.0f, float(fb_h) / dpi);
  Frame f;
  f.scale = std::clamp(std::min(win_w / 1280.0f, win_h / 800.0f), 1.0f, 2.0f);
  f.px = f.scale * dpi;
  f.w = float(fb_w) / f.px;
  f.h = float(fb_h) / f.px;
  f.narrow = f.w < 1180.0f;
  f.compact = f.h < 760.0f;
  return f;
}


}  // namespace blt2::ui
