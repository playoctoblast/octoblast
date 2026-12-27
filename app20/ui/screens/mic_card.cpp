// app20/ui/screens/mic_card.cpp -- [AND-10] the microphone permission card of the phone (ui/voice_perm.h; docs/v35/AND-10.md).
// Two buttons; the answer goes to the host as a wish (ui_voice_perm_wish). No app action.
// TEXTS: OWNER-APPROVED 1 Dec 2026 (METIN-35). Owner-facing Turkish says "oyun", never "maç".
#include <algorithm>
#include <cstdio>

#include "ui/screens/common.h"
#include "ui/screens/screens.h"
#include "ui/voice_perm.h"
#include "ui/widgets.h"

namespace blt2::ui::screens {

namespace {

bool g_closed = false;

void draw_card(Ctx& c, int kind) {
  const Painter& p = c.p;
  const bool forever = kind == 2;
  const char* title = forever ? c.T("Mikrofon izni kapalı", "Microphone is off") : c.T("Mikrofon izni verilmedi", "Microphone not allowed");
  const char* line = forever && c.in.platform.kind == PlatformKind::IOS   // [3.7 Q-IOS3] an iPad is no phone
      ? c.T("Bu cihaz artık izin sormuyor. Konuşmak için Ayarlar'dan Octoblast'a mikrofon izni ver.",
            "This device no longer asks. To talk, allow the microphone for Octoblast in Settings.")
      : forever
      ? c.T("Telefon artık izin sormuyor. Konuşmak için Ayarlar'dan Octoblast'a mikrofon izni ver.",
            "The phone no longer asks. To talk, allow the microphone for Octoblast in Settings.")
      : c.T("Sesli sohbette konuşabilmek için Octoblast'ın mikrofonu kullanmasına izin ver.",
            "To talk in voice chat, allow Octoblast to use the microphone.");
  const char* main_label = forever ? c.T("Ayarları aç", "Open settings") : c.T("Tekrar sor", "Ask again");
  const char* other_label = forever ? c.T("Tamam", "OK") : c.T("Şimdi değil", "Not now");
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(560.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const float title_h = p.block_height(title, Face::Display, 28, inner);
  const float line_h = p.block_height(line, Face::Bold, 17, inner, 23);
  const float bh = c.f.compact || c.f.mobile_small() ? 52.0f : 56.0f;
  const float h = 30 + title_h + 14 + line_h + 28 + bh + 12 + bh + 30;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kYellow);
  float y = r.y0 + 30;
  p.text_block(ImVec2(r.x0 + 30, y), title, Face::Display, 28, col::kText, inner);
  y += title_h + 14;
  p.text_block(ImVec2(r.x0 + 30, y), line, Face::Bold, 17, col::kSoft, inner, false, 23);
  y += line_h + 28;
  ImGui::PushID("mic_card");
  const bool main_b = button(c, Rect::xywh(r.x0 + 30, y, inner, bh), "main", Btn::Yellow, forever ? Icon::Gear : Icon::Mic, main_label, 20, true).clicked;
  y += bh + 12;
  const bool other = button(c, Rect::xywh(r.x0 + 30, y, inner, bh), "other", Btn::Nav, std::nullopt, other_label, 20).clicked;
  ImGui::PopID();
  if (state().prewarm) return;
  if (main_b) {
    ui_voice_perm_wish().store(forever ? 2 : 1);
    std::fprintf(stderr, "[ui] mic card (%d) closed by %s\n", kind, forever ? "settings" : "ask-again");
    g_closed = true;
  } else if (other || back_pressed()) {
    ui_voice_perm_wish().store(3);
    std::fprintf(stderr, "[ui] mic card (%d) closed by %s\n", kind, other ? (forever ? "ok" : "not-now") : "back");
    g_closed = true;
  }
}

}  // namespace

bool draw_mic_card(Ctx& c, int kind) {
  g_closed = false;
  card_layer(c, [kind](Ctx& cc) { draw_card(cc, kind); });
  return g_closed;
}

}  // namespace blt2::ui::screens
