// app20/ui/screens/mobile.h -- [MUI-1] the small-screen / portrait boards of a mobile platform (phone portrait A, phone landscape C,
// tablet portrait B; tablet landscape D keeps the desktop boards). Drafts: docs/v35/MUI-0.md. Every board's draw_* function
// hands over to its mobile variant when mobile_layout(c) is true; that is only ever the case for a mobile platform
// (Ctx::f.mob, set by ui::draw), so the desktop and Switch paths are untouched.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "ui/screens/common.h"

namespace blt2::ui::screens {

// the board leaves the desktop layout for the mobile one
inline bool mobile_layout(const Ctx& c) { return c.f.mobile_small(); }

// Smallest touch target (dp = design points on every mobile window).
constexpr float kMinTouch = 48.0f;

// The board's content column: margins 16 (phone portrait), 20 (phone landscape), 32 and at most 704 wide (tablet portrait).
Rect mobile_column(const Ctx& c);

// The focus ring of a mobile control (same as the desktop ring)
inline void focus_ring_mobile(const Ctx& c, const Rect& r, float radius) { focus_ring(c, r, radius); }

// A round 48 pt button (back, menu, gear); `icon` painted at 0.5 of its size.
Hit round_button(Ctx& c, const Rect& r, const char* id, Icon icon, bool default_focus = false);

struct MobileChrome {
  Rect header;     // the header row (back button, title)
  Rect body;       // everything under it, inside the column margins
  bool back = false;
};
// Back circle + title (+ the tag pill on the right) in one 48 pt row; no word mark (the Ana ekran has the only one).
MobileChrome mobile_chrome(Ctx& c, const Title& t, const char* back_id = "back", bool back_default_focus = false, bool with_back = true);

// One labelled row's text sizes etc. shared by the mobile boards
inline float mobile_text(const Ctx& c) { return c.f.mob == Mob::TabletP ? 18.0f : 15.5f; }

// A vertical list of rows: each row has a fixed height and draws itself into the rectangle it is given. The list scrolls
// (scroll_area) when the rows are taller than `r`. The row heights are known before anything is drawn, so no row needs a dry pass.
struct MRow {
  float h = 0;                                   // height of the row
  float gap_after = 0;                           // space below it
  std::function<void(Ctx&, const Rect&)> draw;   // draws the row inside the given rect (design points of the Ctx it gets)
};
void mobile_rows(Ctx& c, const Rect& r, const char* scroll_id, const std::vector<MRow>& rows, float bottom_pad = 12.0f);
float mobile_rows_height(const std::vector<MRow>& rows);

// A panel section title row ("Ses", "Ekran"): small caps-like heading.
MRow mrow_title(const Ctx& c, const std::string& text);

// A titled panel built from lines placed top to bottom; its height is known when it is built (no dry pass), so it becomes one MRow.
// Each add_* stores a draw closure that gets the panel's content rectangle (x0..x1 inside the padding, y0 = the line's top).
class MPanel {
 public:
  MPanel(const Ctx& c, float width, const std::string& title);
  float content_w() const { return w_ - 2 * pad_; }
  float y() const { return y_; }
  void gap(float g) { y_ += g; }
  void label(const std::string& text, float size = 15.0f);                       // a small soft label
  void note(const std::string& text, ImU32 colr, float size = 14.0f);            // wrapped text
  // a label on the left and a two-cell Kapalı / Açık switch on the right (stacked when the label is wide); `on` -> emit(k)
  void onoff(const char* id, const std::string& label, bool on, bool enabled, std::function<void(Ctx&, int)> emit);
  void seg(const char* id, std::vector<std::string> labels, int sel, bool enabled, std::function<void(Ctx&, int)> emit);
  // [AND-15] with single cells greyed (segmented's disabled_mask)
  void seg(const char* id, std::vector<std::string> labels, int sel, bool enabled, uint32_t disabled_mask, std::function<void(Ctx&, int)> emit);
  void button(const char* id, Btn kind, std::optional<Icon> icon, const std::string& text, float size, std::function<void(Ctx&)> on_click, bool default_focus = false);
  void field(const char* id, std::function<std::string(const Ctx&)> value, const std::string& hint, int max_chars, std::function<void(Ctx&, const std::string&)> on_change);
  void slider(const char* id, std::function<int(const Ctx&)> value, bool dim, int max, std::function<void(Ctx&, int)> emit);
  void check(const char* id, const std::string& text, bool value, std::function<void(Ctx&)> on_click);
  void custom(float h, std::function<void(Ctx&, const Rect&)> draw);              // a closure that draws inside (x0, y, x1, y + h)
  void hook(std::function<void(Ctx&)> run);   // [3.6 B-DOKU-STANDART] a closure run where it stands in the column; takes no room
  MRow row(float gap_after = 14.0f) const;
 private:
  const Ctx& c_;
  float w_;
  float pad_ = 18;
  float y_ = 14;
  std::string title_;
  struct Item {
    float y, h;
    std::function<void(Ctx&, const Rect&)> draw;
  };
  std::vector<Item> items_;
};

// [3.7 Q-IOS5] Kontroller > "Dokunmatik tuşlar", `width` points wide (mobile platforms only)
MRow touch_buttons_panel(const Ctx& c, float width);

void draw_home_mobile(Ctx& c);
void draw_lan_internet_mobile(Ctx& c, bool internet);
void draw_settings_mobile(Ctx& c);
void draw_controls_mobile(Ctx& c);
void draw_voice_mobile(Ctx& c);

}  // namespace blt2::ui::screens
