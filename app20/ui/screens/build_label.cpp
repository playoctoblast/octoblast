// app20/ui/screens/build_label.cpp -- [3.5 SURUM-YAZI] see build_label.h.
#include "ui/screens/build_label.h"

#include "ui/build_stamp.h"
#include "ui/update_notice.h"
#include "ui/screens/mobile.h"

namespace blt2::ui::screens {

std::string build_label_text(const Ctx& c) { return build_label(c.in.identity.version, own_build_number(c)); }

std::string build_marks(const Ctx& c) {   // [CLEAN-TAK-2] R-3; [3.7 T-CILA5] the names of rulings 346/347 (owner 15 Dec 2026)
  const UiIdentity& id = c.in.identity;
  // the player sees "ağ v2" / "network v2" for the current (clean) layer and "ağ v1" / "network v1" for the old one; the identifiers
  // ("clean" / "old", wm=clean in the logs) stay as they are
  const char* layer = id.net_layer == "clean" ? c.T("ağ v2", "network v2") : id.net_layer == "old" ? c.T("ağ v1", "network v1") : nullptr;
  if (id.is_test_build) return layer ? std::string(" (TEST · ") + layer + ")" : std::string(" (TEST)");
  return id.net_layer == "old" ? std::string(" (") + layer + ")" : std::string();
}

std::string own_build_number(const Ctx& c) {
  const std::string& b = c.in.identity.build;
  return b.empty() ? build_stamp_number() : b;
}

bool update_newer(const Ctx& c) { return c.in.update.known && update_is_newer(c.in.update.build, own_build_number(c)); }

float build_label_strip(const Ctx& c) { return mobile_layout(c) ? 30.0f : 24.0f; }

Rect draw_build_label(Ctx& c, float content_bottom) {
  const std::string text = build_label_text(c);
  const Painter& p = c.p;
  const Frame& f = c.f;
  const bool mob = mobile_layout(c);
  const float right = f.w - (mob ? 28.0f : 14.0f);   // a phone's rounded corner keeps the text a little further in
  const float cy = f.h - (mob ? 18.0f : 13.0f);
  // nothing to say, or the board's own content reaches the label's line (too short a window), or a desktop window narrower than the
  // 700 points the three cards were drawn for (their texts spill out of the cards there): no label rather than an overlap
  if (text.empty() || content_bottom > cy - 8.0f || (!mob && f.w < 700.0f)) return Rect{0, 0, 0, 0};
  const float size = 12.0f;
  p.text(ImVec2(right + 1, cy + 1), Align::RightCenter, Face::Mono, size, rgba(11, 16, 48, 190), text);   // a shadow: the painting behind can be bright
  const Rect lr = p.text(ImVec2(right, cy), Align::RightCenter, Face::Mono, size, with_alpha(col::kMuted, 0.95f), text);
  if (update_newer(c)) {   // [3.5 SURUM-BILDIRIM] a small mark left of the label while a newer release is known (text only)
    const char* mark = c.T("Yeni sürüm var", "New version available");
    p.text(ImVec2(lr.x0 - 11, cy + 1), Align::RightCenter, Face::Bold, size, rgba(11, 16, 48, 190), mark);
    p.text(ImVec2(lr.x0 - 12, cy), Align::RightCenter, Face::Bold, size, col::kYellow, mark);
  }
  return lr;
}

}  // namespace blt2::ui::screens
