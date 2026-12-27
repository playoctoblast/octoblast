// app20/ui/paint.h -- painting in design points on an ImDrawList (owner: track B). The U2 egui code paints in design
// points and lets egui's zoom scale them; ImGui has no zoom, so the Painter maps every coordinate and size to
// framebuffer pixels itself (px = base + p * S) and rasterises text at the final pixel size (sharp at any scale).
#pragma once

#include <set>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

#include "imgui.h"
#include "ui/fonts.h"
#include "ui/theme.h"

namespace blt2::ui {

struct Rect {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  static Rect xywh(float x, float y, float w, float h) { return Rect{x, y, x + std::max(w, 0.0f), y + std::max(h, 0.0f)}; }
  static Rect center_size(ImVec2 c, float w, float h) { return Rect{c.x - w * 0.5f, c.y - h * 0.5f, c.x + w * 0.5f, c.y + h * 0.5f}; }
  float w() const { return x1 - x0; }
  float h() const { return y1 - y0; }
  float cx() const { return (x0 + x1) * 0.5f; }
  float cy() const { return (y0 + y1) * 0.5f; }
  ImVec2 center() const { return ImVec2(cx(), cy()); }
  ImVec2 min() const { return ImVec2(x0, y0); }
  Rect shrink(float d) const { return Rect{x0 + d, y0 + d, x1 - d, y1 - d}; }
  Rect shrink2(float dx, float dy) const { return Rect{x0 + dx, y0 + dy, x1 - dx, y1 - dy}; }
  Rect expand(float d) const { return shrink(-d); }
  Rect translate(float dx, float dy) const { return Rect{x0 + dx, y0 + dy, x1 + dx, y1 + dy}; }
  bool contains(ImVec2 p) const { return p.x >= x0 && p.x < x1 && p.y >= y0 && p.y < y1; }
};

enum class Align { LeftCenter, CenterCenter, RightCenter, LeftTop, CenterTop, LeftBottom };

struct Painter {
  ImDrawList* dl = nullptr;
  float S = 1;            // pixels per design point
  ImVec2 base{0, 0};      // pixel position of design (0, 0)

  ImVec2 px(float x, float y) const { return ImVec2(base.x + x * S, base.y + y * S); }
  ImVec2 px(ImVec2 p) const { return px(p.x, p.y); }
  float to_design_x(float pxx) const { return (pxx - base.x) / S; }
  float to_design_y(float pxy) const { return (pxy - base.y) / S; }

  // shapes
  void rect_filled(const Rect& r, float radius, ImU32 c, ImDrawFlags flags = 0) const;
  void rect_stroke(const Rect& r, float radius, float width, ImU32 c) const;  // inside the rect (egui StrokeKind::Inside)
  void rect_stroke_mid(const Rect& r, float radius, float width, ImU32 c) const;
  void gradient_rrect(const Rect& r, float radius, ImU32 top, ImU32 bottom, ImDrawFlags flags = 0) const;
  void glow(const Rect& r, float radius, ImU32 c, float blur) const;          // soft shadow around r (egui Shadow, approx)
  void circle_filled(ImVec2 c, float r, ImU32 col) const;
  void circle_stroke(ImVec2 c, float r, float width, ImU32 col) const;
  void line(ImVec2 a, ImVec2 b, float width, ImU32 col) const;
  void polyline(const std::vector<ImVec2>& pts, float width, ImU32 col, bool closed = false) const;
  void convex(const std::vector<ImVec2>& pts, ImU32 col) const;
  void dashed_rrect(const Rect& r, float radius, ImU32 col, float width, float dash = 7, float gap = 5) const;
  void image(ImTextureRef tex, const Rect& r, ImVec2 uv0, ImVec2 uv1, ImU32 tint = IM_COL32_WHITE) const;

  // text. Sizes are em sizes in design points; `heavy` picks the face by size (fonts.h heavy_face).
  ImVec2 measure(Face f, float size, std::string_view s) const;  // single line, design points (height = line box)
  // one line placed by its visual centre (cap-height middle) or top; returns the design rect of the text
  Rect text(ImVec2 anchor, Align a, Face f, float size, ImU32 col, std::string_view s) const;
  // top-left text block wrapped at `width`; returns its height. `center`: lines centred on anchor.x
  float text_block(ImVec2 pos, std::string_view s, Face f, float size, ImU32 col, float width, bool center = false,
                   float line_h = 0) const;
  float block_height(std::string_view s, Face f, float size, float width, float line_h = 0) const;
  // [3.7 V-LISANS] the lines text_block would draw, as views into `s`: a long text wraps once and draws only what is visible
  std::vector<std::string_view> wrapped(std::string_view s, Face f, float size, float width) const;
  // "…" cut so the text fits `max_w`
  std::string fit(std::string_view s, Face f, float size, float max_w) const;
  // text with the logo's hard outline ring and drop (ui.rs outlined_text)
  Rect outlined_text(ImVec2 top_left, Face f, float size, std::string_view s, ImU32 fill, ImU32 outline, float w) const;
};

// ui::prewarm: while set, every (face, pixel size) the Painter uses is recorded, so the glyphs can be rasterised up front
extern bool g_record_sizes;
extern std::set<std::pair<int, float>> g_used_sizes;

inline float line_height(Face f, float size) { return size * (f == Face::Display ? 1.15f : 1.3f); }
std::vector<std::string_view> wrap_lines(std::string_view s, Face f, float size_px, float width_px);

// ── icons and painted art (art.cpp) ──
enum class Icon {
  Gamepad, Wifi, Globe, Gear, Plus, Back, Chevron, ChevronUp, ChevronDown, Play, Chat, Send, Lock, Shield, Keyboard,
  Close, Check, Clock, Pencil, Retry, External, WifiOff, Info, Folder, Copy, Sound, SoundOff, Fullscreen, Tag, Exit, Gauge,
  Mic, MicOff,  // [v3-voice] voice chat: speaking / muted marks, the Sesli sohbet board
  Eye,          // [SEY-9] spectators: the İzle button and the notice cards
  Trophy        // [3.7 W-LIDER] the leaderboard: the Liderlik button and the board's title
};
void paint_icon(const Painter& p, ImVec2 c, Icon icon, float size, ImU32 col);
// the player avatar (the app icon's octopus) in the colour of seat `slot`; `size` as the room and Party portraits use it: the figure
// takes 1.18 x 1.28 of it, from 0.76 above `c` to 0.53 below
void paint_avatar(const Painter& p, ImVec2 c, float size, int slot);
void paint_avatar_empty(const Painter& p, ImVec2 c, float size, ImU32 line, ImU32 fill);   // the same figure as a contour: an empty seat
// The word mark with the cartoon bomb. `public_brand` ([v3 polish 1], UiIdentity::public_brand): "OCTOBLAST" (the public
// v3 channel) instead of the 2.x mark.
Rect paint_logo(const Painter& p, ImVec2 top_left, float h, bool public_brand = false);
void paint_spinner(const Painter& p, ImVec2 c, float r, double t, ImU32 col);
void paint_pad(const Painter& p, const Rect& r, const char* lit);
void paint_crown(const Painter& p, ImVec2 c, ImU32 col);
// hint text with the PlayStation face symbols drawn as shapes (no shipped face has ○ △ □ ✕)
void paint_hint(const Painter& p, ImVec2 left_center, Face f, float size, ImU32 col, std::string_view s, float max_w);
// [3.5 PS4-12] the same, plus the chips {L1} {R1} {L2} {R2} {L3} {R3} {OPTIONS} {PAD} (touch pad click); width / centred variants
float hint_width(const Painter& p, Face f, float size, std::string_view s, float max_w);
void paint_hint_centered(const Painter& p, ImVec2 center, Face f, float size, ImU32 col, std::string_view s, float max_w);
std::string hint_plain(std::string_view s);
// top-left word-wrapped block of such hint text (the PS4's lines); returns its height (draw = false only measures)
float hint_block(const Painter& p, ImVec2 pos, std::string_view s, Face f, float size, ImU32 col, float width, float line_h = 0, bool draw = true);

// [DPAD-0] test hook (ui_host --focus-map): the texts Painter::text drew in the last frame with their centres in framebuffer
// pixels, so the map can name each focusable item by its label. Off unless record_texts(true); changes nothing on screen.
struct TextRec {
  std::string s;
  float cx = 0, cy = 0;
  float w = 0;   // [MUI-1] the text's width in framebuffer pixels (the layout check)
  bool scrolled = false;   // [MUI-1] drawn inside a scrolling child window
  bool clipped = false;    // [3.6 J-CILA-UI] partly outside the draw list's clip rect (a panel or window edge cuts the glyphs)
};
void record_texts(bool on);
void note_symbol(const char* utf8, float cx, float cy, float w);   // framebuffer pixels; [3.7 Q-KOL] a button symbol drawn as a shape (art.cpp hint_run) joins the frame's texts as its character
const std::vector<TextRec>& frame_texts();
// [3.6 J-CILA-UI] ui_host --cut-report: the texts Painter::fit shortened with "…" in the last frame (recorded with record_texts)
struct CutRec {
  std::string s, shown;
};
const std::vector<CutRec>& frame_cuts();
void texts_begin_frame();

}  // namespace blt2::ui
