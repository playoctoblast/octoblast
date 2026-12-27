// app20/ui/paint.cpp -- the Painter (owner: track B): shapes and text in design points on an ImDrawList.
#include "ui/paint.h"

#include <cfloat>
#include <cmath>
#include <set>
#include <utility>

#include "imgui_internal.h"  // ShadeVertsLinearColorGradientKeepAlpha, ImTextCharFromUtf8

namespace blt2::ui {

bool g_record_sizes = false;
std::set<std::pair<int, float>> g_used_sizes;

namespace {

float size_px(const Painter& p, Face f, float size) {
  // whole pixels: fewer distinct baked sizes in the atlas (ImGui 1.92 bakes per size), glyphs on the pixel grid
  const float px = std::max(1.0f, std::round(size * face(f).k * p.S));
  if (g_record_sizes) g_used_sizes.insert(std::make_pair(int(f), px));
  return px;
}

int utf8_len(const char* s, const char* end) {
  unsigned int c = 0;
  const int n = ImTextCharFromUtf8(&c, s, end);
  return n > 0 ? n : 1;
}

}  // namespace

void Painter::rect_filled(const Rect& r, float radius, ImU32 c, ImDrawFlags flags) const {
  if (r.w() <= 0 || r.h() <= 0 || (c & IM_COL32_A_MASK) == 0) return;
  dl->AddRectFilled(px(r.x0, r.y0), px(r.x1, r.y1), c, radius * S, flags);
}

void Painter::rect_stroke(const Rect& r, float radius, float width, ImU32 c) const {
  const float h = width * 0.5f;
  const Rect in = r.shrink(h);
  if (in.w() <= 0 || in.h() <= 0) return;
  dl->AddRect(px(in.x0, in.y0), px(in.x1, in.y1), c, std::max(0.0f, radius - h) * S, width * S);
}

void Painter::rect_stroke_mid(const Rect& r, float radius, float width, ImU32 c) const {
  dl->AddRect(px(r.x0, r.y0), px(r.x1, r.y1), c, radius * S, width * S);
}

void Painter::gradient_rrect(const Rect& r, float radius, ImU32 top, ImU32 bottom, ImDrawFlags flags) const {
  if (r.w() <= 0 || r.h() <= 0) return;
  const int v0 = dl->VtxBuffer.Size;
  const ImVec2 a = px(r.x0, r.y0), b = px(r.x1, r.y1);
  dl->AddRectFilled(a, b, top | IM_COL32_A_MASK, radius * S, flags);
  ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, ImVec2(a.x, a.y), ImVec2(a.x, b.y), top, bottom);
}

void Painter::glow(const Rect& r, float radius, ImU32 c, float blur) const {
  const int n = 5;
  const float a = float((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
  for (int i = 0; i < n; ++i) {
    const float t = float(i) / float(n);              // 0 = outermost
    const float e = blur * 0.5f * (1.0f - t);
    rect_filled(r.expand(e), radius + e, with_alpha(c | IM_COL32_A_MASK, a * 0.32f * (0.35f + t)));
  }
}

void Painter::circle_filled(ImVec2 c, float r, ImU32 col) const {
  if (r <= 0) return;
  dl->AddCircleFilled(px(c), r * S, col);
}

void Painter::circle_stroke(ImVec2 c, float r, float width, ImU32 col) const {
  if (r <= 0) return;
  dl->AddCircle(px(c), r * S, col, 0, width * S);
}

void Painter::line(ImVec2 a, ImVec2 b, float width, ImU32 col) const { dl->AddLine(px(a), px(b), col, width * S); }

void Painter::polyline(const std::vector<ImVec2>& pts, float width, ImU32 col, bool closed) const {
  if (pts.size() < 2) return;
  ImVec2 tmp[96];
  const int n = std::min<int>(int(pts.size()), 96);
  for (int i = 0; i < n; ++i) tmp[i] = px(pts[size_t(i)]);
  dl->AddPolyline(tmp, n, col, width * S, closed ? ImDrawFlags_Closed : ImDrawFlags_None);
}

void Painter::convex(const std::vector<ImVec2>& pts, ImU32 col) const {
  if (pts.size() < 3) return;
  ImVec2 tmp[64];
  const int n = std::min<int>(int(pts.size()), 64);
  for (int i = 0; i < n; ++i) tmp[i] = px(pts[size_t(i)]);
  dl->AddConvexPolyFilled(tmp, n, col);
}

void Painter::dashed_rrect(const Rect& r, float radius, ImU32 col, float width, float dash, float gap) const {
  // walk the rounded outline (4 straight edges + 4 quarter arcs) and emit dashes
  const float rad = std::min({radius, r.w() * 0.5f, r.h() * 0.5f});
  std::vector<ImVec2> pts;
  const ImVec2 cs[4] = {{r.x1 - rad, r.y0 + rad}, {r.x1 - rad, r.y1 - rad}, {r.x0 + rad, r.y1 - rad}, {r.x0 + rad, r.y0 + rad}};
  const float a0s[4] = {-90, 0, 90, 180};
  for (int k = 0; k < 4; ++k) {
    for (int i = 0; i <= 8; ++i) {
      const float a = (a0s[k] + 90.0f * float(i) / 8.0f) * 3.14159265f / 180.0f;
      pts.push_back(ImVec2(cs[k].x + rad * std::cos(a), cs[k].y + rad * std::sin(a)));
    }
  }
  pts.push_back(pts.front());
  float carry = 0;   // distance into the current dash/gap pattern
  bool on = true;
  for (size_t i = 0; i + 1 < pts.size(); ++i) {
    ImVec2 a = pts[i];
    const ImVec2 b = pts[i + 1];
    float seg = std::hypot(b.x - a.x, b.y - a.y);
    while (seg > 1e-4f) {
      const float left = (on ? dash : gap) - carry;
      const float step = std::min(left, seg);
      const ImVec2 n(a.x + (b.x - a.x) * (step / seg), a.y + (b.y - a.y) * (step / seg));
      if (on) dl->AddLine(px(a), px(n), col, width * S);
      a = n;
      seg -= step;
      carry += step;
      if (carry >= (on ? dash : gap) - 1e-4f) {
        carry = 0;
        on = !on;
      }
    }
  }
}

void Painter::image(ImTextureRef tex, const Rect& r, ImVec2 uv0, ImVec2 uv1, ImU32 tint) const {
  dl->AddImage(tex, px(r.x0, r.y0), px(r.x1, r.y1), uv0, uv1, tint);
}

// ── text ──

std::vector<std::string_view> wrap_lines(std::string_view s, Face f, float spx, float width_px) {
  std::vector<std::string_view> out;
  ImFont* font = face(f).font;
  size_t start = 0;
  while (start <= s.size()) {
    size_t nl = s.find('\n', start);
    if (nl == std::string_view::npos) nl = s.size();
    const char* p = s.data() + start;
    const char* end = s.data() + nl;
    if (p == end) out.push_back(std::string_view(p, 0));
    while (p < end) {
      const char* e = width_px > 0 ? font->CalcWordWrapPosition(spx, p, end, width_px) : end;
      if (e <= p) e = p + utf8_len(p, end);
      const char* le = e;
      while (le > p && (le[-1] == ' ')) --le;
      out.push_back(std::string_view(p, size_t(le - p)));
      p = e;
      while (p < end && *p == ' ') ++p;
    }
    if (nl >= s.size()) break;
    start = nl + 1;
  }
  return out;
}

ImVec2 Painter::measure(Face f, float size, std::string_view s) const {
  if (s.empty()) return ImVec2(0, line_height(f, size));  // ImGui reads a null begin/end pair as a C string
  const float spx = size_px(*this, f, size);
  const ImVec2 t = face(f).font->CalcTextSizeA(spx, FLT_MAX, 0.0f, s.data(), s.data() + s.size());
  return ImVec2(t.x / S, line_height(f, size));
}

namespace {
bool g_record_texts = false;
std::vector<TextRec> g_texts;
std::vector<CutRec> g_cuts;   // [3.6 J-CILA-UI]
}  // namespace
void record_texts(bool on) { g_record_texts = on; }
void note_symbol(const char* utf8, float cx, float cy, float w) {
  if (g_record_texts) g_texts.push_back(TextRec{utf8, cx, cy, w});
}
const std::vector<TextRec>& frame_texts() { return g_texts; }
const std::vector<CutRec>& frame_cuts() { return g_cuts; }
void texts_begin_frame() { g_texts.clear(), g_cuts.clear(); }

Rect Painter::text(ImVec2 anchor, Align a, Face f, float size, ImU32 col, std::string_view s) const {
  const FaceInfo& fi = face(f);
  const float spx = size_px(*this, f, size);
  const float w = s.empty() ? 0.0f : fi.font->CalcTextSizeA(spx, FLT_MAX, 0.0f, s.data(), s.data() + s.size()).x / S;
  const float lh = line_height(f, size);
  float x = anchor.x;
  if (a == Align::CenterCenter || a == Align::CenterTop) x -= w * 0.5f;
  if (a == Align::RightCenter) x -= w;
  float cap_mid = anchor.y;
  if (a == Align::LeftTop || a == Align::CenterTop) cap_mid = anchor.y + lh * 0.5f;
  if (a == Align::LeftBottom) cap_mid = anchor.y - lh * 0.5f;
  const float top_px = base.y + cap_mid * S - (fi.asc - fi.cap * 0.5f) * size * S;
  if (!s.empty()) dl->AddText(fi.font, spx, ImVec2(std::floor(base.x + x * S + 0.5f), std::floor(top_px + 0.5f)), col, s.data(), s.data() + s.size());
  if (g_record_texts && !s.empty()) {
    ImGuiWindow* cw = ImGui::GetCurrentWindowRead();
    // [3.6 J-CILA-UI] partly cut by the clip rect (wholly outside = not shown at all, e.g. scrolled away: not a cut)
    const ImVec2 cmin = dl->GetClipRectMin(), cmax = dl->GetClipRectMax();
    const float tx0 = base.x + x * S, tx1 = tx0 + w * S, ty0 = base.y + (cap_mid - lh * 0.5f) * S, ty1 = ty0 + lh * S;
    const bool visible = tx1 > cmin.x && tx0 < cmax.x && ty1 > cmin.y && ty0 < cmax.y;
    const float cap_h = fi.cap * size * S;   // the glyphs' own height: the line box's air above and below may be clipped harmlessly
    const float gy0 = base.y + cap_mid * S - cap_h * 0.5f, gy1 = gy0 + cap_h;
    const bool clipped = visible && (tx0 < cmin.x - 1.0f || tx1 > cmax.x + 1.0f || gy0 < cmin.y - 1.0f || gy1 > cmax.y + 1.0f);
    g_texts.push_back(TextRec{std::string(s), base.x + (x + w * 0.5f) * S, base.y + cap_mid * S, w * S, cw != nullptr && (cw->Flags & ImGuiWindowFlags_ChildWindow) != 0, clipped});
  }
  return Rect{x, cap_mid - lh * 0.5f, x + w, cap_mid + lh * 0.5f};
}

std::vector<std::string_view> Painter::wrapped(std::string_view s, Face f, float size, float width) const {
  return wrap_lines(s, f, size_px(*this, f, size), width * S);
}

float Painter::block_height(std::string_view s, Face f, float size, float width, float line_h) const {
  const float lh = line_h > 0 ? line_h : line_height(f, size);
  return float(wrap_lines(s, f, size_px(*this, f, size), width * S).size()) * lh;
}

float Painter::text_block(ImVec2 pos, std::string_view s, Face f, float size, ImU32 col, float width, bool center, float line_h) const {
  const float lh = line_h > 0 ? line_h : line_height(f, size);
  const auto lines = wrap_lines(s, f, size_px(*this, f, size), width * S);
  float y = pos.y;
  for (const auto& ln : lines) {
    text(ImVec2(pos.x, y), center ? Align::CenterTop : Align::LeftTop, f, size, col, ln);
    y += lh;
  }
  return float(lines.size()) * lh;
}

std::string Painter::fit(std::string_view s, Face f, float size, float max_w) const {
  if (measure(f, size, s).x <= max_w) return std::string(s);
  std::vector<size_t> cuts;  // codepoint boundaries
  for (size_t i = 0; i < s.size();) {
    cuts.push_back(i);
    i += size_t(utf8_len(s.data() + i, s.data() + s.size()));
  }
  for (size_t n = cuts.size(); n > 1; --n) {
    std::string t(s.substr(0, cuts[n - 1]));
    while (!t.empty() && t.back() == ' ') t.pop_back();
    t += "\xE2\x80\xA6";
    if (measure(f, size, t).x <= max_w) {
      if (g_record_texts) g_cuts.push_back(CutRec{std::string(s), t});
      return t;
    }
  }
  if (g_record_texts) g_cuts.push_back(CutRec{std::string(s), "\xE2\x80\xA6"});
  return "\xE2\x80\xA6";
}

Rect Painter::outlined_text(ImVec2 tl, Face f, float size, std::string_view s, ImU32 fill, ImU32 outline, float w) const {
  const ImVec2 d[8] = {{w, 0}, {-w, 0}, {0, w}, {0, -w}, {w, w}, {-w, w}, {w, -w}, {-w, -w}};
  text(ImVec2(tl.x, tl.y + w * 2.0f), Align::LeftTop, f, size, col::kInk, s);
  for (const ImVec2& v : d) text(ImVec2(tl.x + v.x, tl.y + v.y), Align::LeftTop, f, size, outline, s);
  Rect r = text(tl, Align::LeftTop, f, size, fill, s);
  r.y1 += w * 2.0f;
  return r;
}

}  // namespace blt2::ui
