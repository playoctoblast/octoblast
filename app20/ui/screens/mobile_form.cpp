// app20/ui/screens/mobile_form.cpp -- [MUI-1] MPanel: the titled panel of the mobile boards (Ayarlar, Kontroller, Sesli sohbet, ...).
// Every control is at least 48 pt high; the panel's height is the sum of its lines, known when it is built.
#include <algorithm>

#include "ui/screens/mobile.h"

namespace blt2::ui::screens {

MPanel::MPanel(const Ctx& c, float width, const std::string& title) : c_(c), w_(width), title_(title) {
  if (!title.empty()) y_ = 54;
}

void MPanel::label(const std::string& text, float size) {
  const float h = 28;
  items_.push_back({y_, h, [text, size](Ctx& cc, const Rect& r) { cc.p.text(ImVec2(r.x0, r.cy()), Align::LeftCenter, Face::Black, size, col::kSoft, cc.p.fit(text, Face::Black, size, r.w())); }});
  y_ += h + 2;
}

void MPanel::note(const std::string& text, ImU32 colr, float size) {
  const float lh = size * 1.36f;
  const float h = c_.p.block_height(text, Face::Bold, size, content_w(), lh);
  items_.push_back({y_, h, [text, colr, size, lh](Ctx& cc, const Rect& r) { cc.p.text_block(ImVec2(r.x0, r.y0), text, Face::Bold, size, colr, r.w(), false, lh); }});
  y_ += h + 8;
}

void MPanel::onoff(const char* id, const std::string& label_text, bool on, bool enabled, std::function<void(Ctx&, int)> emit) {
  const float w = content_w();
  const float sw = 176;
  const bool stacked = c_.p.measure(Face::Black, 15, label_text).x > w - sw - 10;
  const float h = stacked ? 28 + 58 : 58;
  const std::string idx = id;
  items_.push_back({y_, h, [=](Ctx& cc, const Rect& r) {
    const Painter& p = cc.p;
    Rect seg;
    if (stacked) {
      p.text(ImVec2(r.x0, r.y0 + 14), Align::LeftCenter, Face::Black, 15, col::kSoft, p.fit(label_text, Face::Black, 15, r.w()));
      seg = Rect::xywh(r.x0, r.y0 + 28, r.w(), 58);
    } else {
      p.text(ImVec2(r.x0, r.cy()), Align::LeftCenter, Face::Black, 15, col::kSoft, p.fit(label_text, Face::Black, 15, r.w() - sw - 10));
      seg = Rect::xywh(r.x1 - sw, r.y0, sw, 58);
    }
    const int sel = on ? 1 : 0;
    const int k = segmented(cc, seg, idx.c_str(), {cc.T("Kapalı", "Off"), cc.T("Açık", "On")}, sel, enabled);
    if (k >= 0 && k != sel) emit(cc, k);
  }});
  y_ += h + 6;
}

void MPanel::seg(const char* id, std::vector<std::string> labels, int sel, bool enabled, std::function<void(Ctx&, int)> emit) {
  seg(id, std::move(labels), sel, enabled, 0u, std::move(emit));
}

void MPanel::seg(const char* id, std::vector<std::string> labels, int sel, bool enabled, uint32_t disabled_mask, std::function<void(Ctx&, int)> emit) {
  const std::string idx = id;
  items_.push_back({y_, 58, [=](Ctx& cc, const Rect& r) {
    std::vector<std::string_view> v(labels.begin(), labels.end());
    const int k = segmented(cc, Rect::xywh(r.x0, r.y0, r.w(), 58), idx.c_str(), v, sel, enabled, disabled_mask);
    if (k >= 0 && k != sel) emit(cc, k);
  }});
  y_ += 58 + 8;
}

void MPanel::button(const char* id, Btn kind, std::optional<Icon> icon, const std::string& text, float size, std::function<void(Ctx&)> on_click, bool default_focus) {
  const std::string idx = id;
  items_.push_back({y_, 54, [=](Ctx& cc, const Rect& r) {
    if (ui::button(cc, Rect::xywh(r.x0, r.y0, r.w(), 54), idx.c_str(), kind, icon, text, size, default_focus).clicked) on_click(cc);
  }});
  y_ += 54 + 8;
}

void MPanel::field(const char* id, std::function<std::string(const Ctx&)> value, const std::string& hint, int max_chars, std::function<void(Ctx&, const std::string&)> on_change) {
  const std::string idx = id;
  items_.push_back({y_, 54, [=](Ctx& cc, const Rect& r) {
    const FieldResult fr = text_field(cc, Rect::xywh(r.x0, r.y0, r.w(), 54), idx.c_str(), value(cc), hint, 18, max_chars);
    if (fr.changed) on_change(cc, fr.text);
  }});
  y_ += 54 + 8;
}

void MPanel::slider(const char* id, std::function<int(const Ctx&)> value, bool dim, int max, std::function<void(Ctx&, int)> emit) {
  const std::string idx = id;
  items_.push_back({y_, 54, [=](Ctx& cc, const Rect& r) {
    const int nv = ui::slider(cc, Rect::xywh(r.x0, r.y0, r.w(), 54), idx.c_str(), value(cc), dim, false, max);
    if (nv >= 0) emit(cc, nv);
  }});
  y_ += 54 + 8;
}

void MPanel::check(const char* id, const std::string& text, bool value, std::function<void(Ctx&)> on_click) {
  const std::string idx = id;
  items_.push_back({y_, 48, [=](Ctx& cc, const Rect& r) {
    if (checkbox(cc, Rect::xywh(r.x0, r.y0, r.w(), 48), idx.c_str(), value, text)) on_click(cc);
  }});
  y_ += 48 + 2;
}

void MPanel::custom(float h, std::function<void(Ctx&, const Rect&)> draw) {
  items_.push_back({y_, h, std::move(draw)});
  y_ += h + 6;
}

void MPanel::hook(std::function<void(Ctx&)> run) {
  items_.push_back({y_, 0, [run = std::move(run)](Ctx& cc, const Rect&) { run(cc); }});
}

MRow MPanel::row(float gap_after) const {
  MRow r;
  r.h = y_ + 12;
  r.gap_after = gap_after;
  const std::vector<Item> items = items_;
  const std::string title = title_;
  const float pad = pad_;
  r.draw = [items, title, pad](Ctx& cc, const Rect& rc) {
    panel(cc, rc, 20);
    if (!title.empty()) cc.p.text(ImVec2(rc.x0 + pad, rc.y0 + 28), Align::LeftCenter, Face::Display, 22, col::kText, cc.p.fit(title, Face::Display, 22, rc.w() - 2 * pad));
    for (const Item& it : items) it.draw(cc, Rect{rc.x0 + pad, rc.y0 + it.y, rc.x1 - pad, rc.y0 + it.y + it.h});
  };
  return r;
}

}  // namespace blt2::ui::screens
