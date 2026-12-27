// app20/ui/screens/bg_card.cpp -- [AND-11] the card a mobile app shows when it comes back from the background and something
// happened meanwhile (ui/bg_policy.h; docs/v35/AND-11.md). UI-local: "Tamam" or B closes it, no app action.
// Texts: "Oyun duraklatıldı" is the owner's (ruling 173); the other three cards were approved by the owner on 28 Nov 2026
// exactly as they stand here (TEXT-OYUN-2).
#include <algorithm>

#include "ui/bg_policy.h"
#include "ui/screens/common.h"
#include "ui/screens/screens.h"
#include "ui/widgets.h"

namespace blt2::ui::screens {

namespace {

struct BgText {
  const char* title;
  const char* line;
};

BgText bg_text(const Ctx& c, BgCard k) {
  switch (k) {
    case BgCard::Paused:
      return {c.T("Oyun duraklatıldı", "Game paused"),
              c.T("Uygulama arka plana geçince oyun durdu. Devam etmek için Devam'a bas.",
                  "The game stopped when the app went to the background. Press Resume to go on.")};
    case BgCard::LeftMatch:
      return {c.T("Oyundan çıktın", "You left the game"),
              c.T("Uygulama arka planda kaldığı için oyundan çıktın. Diğerleri oynamaya devam ediyor.",
                  "The app stayed in the background, so you left the game. The others play on.")};
    case BgCard::LeftRoom:
      return {c.T("Odadan çıktın", "You left the room"),
              c.T("Uygulama uzun süre arka planda kaldığı için odadan çıktın. İstersen yeniden katılabilirsin.",
                  "The app stayed in the background for a long time, so you left the room. You can join again.")};
    case BgCard::RoomClosed:
      return {c.T("Odan kapandı", "Your room was closed"),
              c.T("Oda bu cihazda açıktı. Uygulama arka planda kaldığı için oda herkes için kapandı.",
                  "The room ran on this device. The app stayed in the background, so it closed for everyone.")};
    case BgCard::None: break;
  }
  return {"", ""};
}

bool g_closed = false;

void draw_card(Ctx& c, BgCard k) {
  const Painter& p = c.p;
  const BgText t = bg_text(c, k);
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(560.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const float title_h = p.block_height(t.title, Face::Display, 28, inner);
  const float line_h = p.block_height(t.line, Face::Bold, 17, inner, 23);
  const float bh = c.f.compact || c.f.mobile_small() ? 52.0f : 56.0f;
  const float h = 30 + title_h + 14 + line_h + 28 + bh + 30;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kYellow);
  float y = r.y0 + 30;
  p.text_block(ImVec2(r.x0 + 30, y), t.title, Face::Display, 28, col::kText, inner);
  y += title_h + 14;
  p.text_block(ImVec2(r.x0 + 30, y), t.line, Face::Bold, 17, col::kSoft, inner, false, 23);
  y += line_h + 28;
  ImGui::PushID("bg_card");
  const bool ok = button(c, Rect::xywh(r.x0 + 30, y, inner, bh), "ok", Btn::Yellow, Icon::Check, c.T("Tamam", "OK"), 20, true).clicked;
  ImGui::PopID();
  if (state().prewarm) return;
  if (ok || back_pressed()) g_closed = true;
}

}  // namespace

bool draw_bg_card(Ctx& c, BgCard k) {
  g_closed = false;
  card_layer(c, [k](Ctx& cc) { draw_card(cc, k); });
  return g_closed;
}

}  // namespace blt2::ui::screens
