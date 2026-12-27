// app20/ui/screens/speed_card.cpp -- [3.5 HIZ-KAPI] (docs/v35/HIZ-KAPI.md, rulings 200 and 201) the device speed-test card.
// One card over any board that is not a match, drawn the same on every platform that runs the test (the Switch and the PS4 never open it):
//   OFFER    the first-run offer, a server room that needs a pass, the server's refusal, or Gelişmiş's entry: "Şimdi dene" / "Sonra"
//   RUNNING  a progress bar and "Vazgeç" (the test cannot be closed, only cancelled)
//   PASS     what was measured, "Tamam"
//   FAIL     what was measured and what was needed, "Tekrar dene" / "Kapat" (LAN rooms stay open)
//   ERROR    the test could not run: "Tekrar dene" / "Kapat"
// Pad, keyboard and touch use the card's own buttons (the first one has the default focus; B / Esc is "Sonra" / "Kapat" / "Vazgeç").
// The texts were approved by the owner on 27 Nov 2026 (TEXT-35; the list is in docs/v35/HIZ-KAPI.md and TEXT-35_ONAY.md).
#include <algorithm>
#include <cstdio>

#include "imgui_internal.h"
#include "ui/screens/common.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

std::string fmt(const char* f, double a, double b = 0) {
  char buf[200];
  std::snprintf(buf, sizeof buf, f, a, b);
  return buf;
}

void draw_card(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  const UiSpeed& sp = c.in.speed;
  const bool tr = c.lang != Lang::En;
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(580.0f, c.f.w - 40);
  const float inner = w - 2 * 30;

  std::string title, body;
  const char* b1 = nullptr;   // the first (default-focus) button
  const char* b2 = nullptr;   // the second
  ImU32 border = col::kFocus;
  switch (sp.stage) {
    case 1:   // OFFER
      title = sp.why == 1 ? (tr ? "Sunucu odaları için hız denemesi gerekli" : "Server rooms need a speed test")
              : sp.why == 2 ? (tr ? "Bu cihaz sunucu odaları için yeterince hızlı değil" : "This device is not fast enough for server rooms")
              : sp.why == 3 ? (tr ? "Uygulama güncellendi: hız denemesi yenilenecek" : "The app was updated: the speed test is taken again")
                            : (tr ? "Cihazının hızını deneyelim" : "Let's test your device's speed");
      body = sp.why == 2 && sp.has_last
                 ? (tr ? fmt("Geçen deneme %.0f kare/sn gösterdi; en az %.0f gerekiyor. Başka uygulamaları kapatıp tekrar deneyebilirsin. LAN odaları her zaman açık.", sp.last_fps, sp.min_fps)
                       : fmt("The last test showed %.0f frames/s; at least %.0f are needed. Close other apps and try again. LAN rooms are always open.", sp.last_fps, sp.min_fps))
                 : (tr ? "Kısa bir deneme (en çok bir buçuk dakika): 8 kişilik bir oyun ekrana çizilmeden oynatılır. Geçersen sunucu odalarına girebilirsin. LAN odaları her zaman açık."
                       : "A short test (up to a minute and a half): an 8-player game is played without drawing it. If you pass you can join server rooms. LAN rooms are always open.");
      b1 = tr ? "Şimdi dene" : "Try now";
      b2 = tr ? "Sonra" : "Later";
      break;
    case 2:   // RUNNING
      title = tr ? "Hız denemesi sürüyor" : "Speed test running";
      body = std::string(sp.measuring ? (tr ? "Ölçülüyor…" : "Measuring…") : (tr ? "Hazırlanıyor…" : "Getting ready…")) +
             (sp.attempts > 1 && sp.attempt > 1 ? (tr ? fmt("  (deneme %.0f/%.0f)", sp.attempt, sp.attempts) : fmt("  (try %.0f/%.0f)", sp.attempt, sp.attempts)) : std::string());
      b1 = tr ? "Vazgeç" : "Cancel";
      break;
    case 3:   // PASS
      title = tr ? "Hız denemesini geçtin" : "You passed the speed test";
      body = tr ? fmt("Ölçülen: %.0f kare/sn. Sunucu odalarına girebilirsin.", sp.fps) : fmt("Measured: %.0f frames/s. You can join server rooms.", sp.fps);
      b1 = tr ? "Tamam" : "OK";
      break;
    case 4:   // FAIL
      title = tr ? "Bu cihaz sunucu odaları için yeterince hızlı değil" : "This device is not fast enough for server rooms";
      body = tr ? fmt("Ölçülen: %.0f kare/sn (en az %.0f gerekiyor). Sunucu odalarına girilemez; LAN odaları açık. Başka uygulamaları kapatıp tekrar deneyebilirsin.", sp.fps, sp.min_fps)
                : fmt("Measured: %.0f frames/s (at least %.0f needed). Server rooms are closed to this device; LAN rooms are open. Close other apps and try again.", sp.fps, sp.min_fps);
      b1 = tr ? "Tekrar dene" : "Try again";
      b2 = tr ? "Kapat" : "Close";
      border = col::kErrorBorder;
      break;
    default:  // 5: ERROR
      title = tr ? "Hız denemesi çalışamadı" : "The speed test could not run";
      body = tr ? "Bir şey ters gitti. Tekrar dene." : "Something went wrong. Try again.";
      b1 = tr ? "Tekrar dene" : "Try again";
      b2 = tr ? "Kapat" : "Close";
      border = col::kErrorBorder;
      break;
  }
  const float title_h = p.block_height(title.c_str(), Face::Display, 28, inner - 40);   // the width the title is drawn with (room for the gauge icon)
  const float body_h = p.block_height(body.c_str(), Face::Bold, 17, inner, 23);
  const float bh = c.f.mobile_small() ? 56.0f : (c.f.compact ? 50.0f : 56.0f);
  const float bar_h = sp.stage == 2 ? 30.0f : 0.0f;
  // [3.6 J-CILA-UI] TX-1: two buttons share the row by their labels' widths ("Şimdi dene" | "Sonra" on a 360-dp phone card cut the first
  // to "Şimdi de…" in equal halves); when the two labels cannot both fit beside each other, the buttons stack (full width each)
  const float gap = 16;
  auto label_room = [&](const char* s) { return p.measure(heavy_face(20), 20, s).x + 20 + 4; };   // button(): 20 points of padding
  float bw1 = (inner - gap) / 2, bw2 = bw1;
  bool stacked = false;
  if (b2 != nullptr && (label_room(b1) > bw1 || label_room(b2) > bw2)) {
    if (label_room(b1) + gap + label_room(b2) <= inner) bw1 = std::max(label_room(b1), inner - gap - label_room(b2)), bw2 = inner - gap - bw1;
    else stacked = true, bw1 = bw2 = inner;
  }
  const float h = 30 + title_h + 14 + body_h + 20 + bar_h + 12 + bh + 30 + (stacked ? bh + 12 : 0.0f);
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, border);
  float y = r.y0 + 30;
  paint_icon(p, ImVec2(r.x1 - 44, r.y0 + 46), Icon::Gauge, 24, col::kSoft);
  p.text_block(ImVec2(r.x0 + 30, y), title.c_str(), Face::Display, 28, col::kText, inner - 40);
  y += title_h + 14;
  p.text_block(ImVec2(r.x0 + 30, y), body.c_str(), Face::Bold, 17, col::kSoft, inner, false, 23);
  y += body_h + 20;
  if (sp.stage == 2) {   // the progress bar
    const Rect bar = Rect::xywh(r.x0 + 30, y, inner, 14);
    p.rect_filled(bar, 7, col::kField);
    p.rect_stroke(bar, 7, 1.5f, col::kPanelBorder);
    const float f = std::clamp(sp.progress, 0.0f, 1.0f);
    if (f > 0.01f) p.rect_filled(Rect::xywh(bar.x0, bar.y0, std::max(14.0f, bar.w() * f), bar.h()), 7, col::kYellow);
    y += bar_h;
  }
  y += 12;
  ImGui::PushID("speed_card");
  bool first_hit = false, second_hit = false;
  if (b2 != nullptr) {
    first_hit = button(c, Rect::xywh(r.x0 + 30, y, bw1, bh), "b1", Btn::Yellow, std::nullopt, b1, 20, true).clicked;   // no icon: "Tekrar dene" must fit a phone card
    const Rect r2 = stacked ? Rect::xywh(r.x0 + 30, y + bh + 12, bw2, bh) : Rect::xywh(r.x0 + 30 + bw1 + gap, y, bw2, bh);
    second_hit = button(c, r2, "b2", Btn::Nav, std::nullopt, b2, 20).clicked;
  } else {
    first_hit = button(c, Rect::xywh(r.x0 + 30, y, inner, bh), "b1", sp.stage == 2 ? Btn::Nav : Btn::Yellow, sp.stage == 3 ? Icon::Check : std::optional<Icon>(), b1, 20, true).clicked;
  }
  ImGui::PopID();
  if (st.prewarm) return;
  const bool back = back_pressed();
  switch (sp.stage) {
    case 1:
      if (first_hit) c.emit(UiActionKind::SpeedStart);
      else if (second_hit || back) c.emit(UiActionKind::SpeedClose);
      break;
    case 2:
      if (first_hit || back) c.emit(UiActionKind::SpeedCancel);
      break;
    case 3:
      if (first_hit || back) c.emit(UiActionKind::SpeedClose);
      break;
    default:
      if (first_hit) c.emit(UiActionKind::SpeedStart);
      else if (second_hit || back) c.emit(UiActionKind::SpeedClose);
      break;
  }
}

}  // namespace

void draw_speed_card(Ctx& c) { card_layer(c, [](Ctx& cc) { draw_card(cc); }); }

}  // namespace blt2::ui::screens
