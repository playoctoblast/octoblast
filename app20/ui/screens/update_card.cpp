// app20/ui/screens/update_card.cpp -- [3.5 SURUM-BILDIRIM] the "Yeni sürüm var" card (docs/v35/SURUM-BILDIRIM.md, ruling 265).
//
// UI-local, like the AND-11 card (bg_card.cpp): ui.cpp shows it over a board (never in a game) once per app start, from the first
// frame an internet server's announced build (UiFrameInput::update) is above this app's own build number, until "Tamam" (mouse,
// touch, the pad's A, Enter) or B / Esc closes it; it never comes back in this run. Only a notice: the download line is drawn as
// plain text in its own box and nothing on the card opens, downloads or runs anything. The texts are OWNER-APPROVED (1 Dec 2026, docs/v35/METIN-35.md); only the with-download-line variant is PROPOSED.
#include <algorithm>

#include "ui/screens/build_label.h"
#include "ui/screens/common.h"
#include "ui/screens/screens.h"
#include "ui/widgets.h"

namespace blt2::ui::screens {

namespace {

bool g_closed = false;

void draw_card(Ctx& c) {
  const Painter& p = c.p;
  const UiUpdate& u = c.in.update;
  const std::string title = std::string(c.T("Yeni sürüm var: ", "New version available: ")) + u.version;
  const std::string own = build_label_text(c);
  const bool dl = !u.download.empty();
  // OWNER-APPROVED 1 Dec 2026 (no download line). The with-download variant is PROPOSED (the owner did not see it).
  const std::string line = std::string(c.T("Bu cihazdaki oyun: ", "This device has ")) + own +
                           (dl ? c.T(". Yeni versiyonu edinmelisin:", ". You need to get the new version:")
                               : c.T(". Yeni versiyonu edinmelisin.", ". You need to get the new version."));
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(560.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const float title_h = p.block_height(title, Face::Display, 28, inner);
  const float line_h = p.block_height(line, Face::Bold, 17, inner, 23);
  const float dl_h = dl ? p.block_height(u.download, Face::Bold, 18, inner - 32, 24) + 24 : 0.0f;
  const float bh = c.f.compact || c.f.mobile_small() ? 52.0f : 56.0f;
  const float h = 30 + title_h + 14 + line_h + (dl ? 12 + dl_h : 0.0f) + 24 + bh + 30;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kYellow);
  float y = r.y0 + 30;
  p.text_block(ImVec2(r.x0 + 30, y), title, Face::Display, 28, col::kText, inner);
  y += title_h + 14;
  p.text_block(ImVec2(r.x0 + 30, y), line, Face::Bold, 17, col::kSoft, inner, false, 23);
  y += line_h;
  if (dl) {   // the server's line: text only, in a box (never a link)
    y += 12;
    const Rect box = Rect::xywh(r.x0 + 30, y, inner, dl_h);
    p.rect_filled(box, 14, rgb(28, 40, 92));
    p.text_block(ImVec2(box.x0 + 16, box.y0 + 12), u.download, Face::Bold, 18, col::kYellow, inner - 32, false, 24);
    y += dl_h;
  }
  y += 24;
  ImGui::PushID("update_card");
  const bool ok = button(c, Rect::xywh(r.x0 + 30, y, inner, bh), "update_ok", Btn::Yellow, Icon::Check, c.T("Tamam", "OK"), 20, true).clicked;
  ImGui::PopID();
  if (state().prewarm) return;
  if (ok || back_pressed()) g_closed = true;
}

}  // namespace

bool draw_update_card(Ctx& c) {
  g_closed = false;
  card_layer(c, [](Ctx& cc) { draw_card(cc); });
  return g_closed;
}

}  // namespace blt2::ui::screens
