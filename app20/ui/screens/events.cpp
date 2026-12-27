// app20/ui/screens/events.cpp -- [3.5 EVT-UI] "Etkinlikler": the event calendar of the internet server (ruling 164; docs/v35/EVT-UI.md),
// the line on Ana ekran, and the reminder card. One layout for every window: a column of rows (a toolbar, the "Yeni etkinlik" form,
// one card per event, the notes) that scrolls, so the same code fits a wide desktop window, a narrow one and a portrait phone
// (MUI-1). Every control is a hit() item: mouse, keyboard, touch and the pad reach it the same way (DPAD-1 geometry).
// The Turkish / English texts here are approved (owner, 24 Nov 2026: the 40-row table of docs/v35/EVT-UI.md section 4; and the two of
// EVT-BELKI: TR "Belki" / "1 belki: ...", EN "Tentative" / "1 tentative: ...", docs/v35/EVT-BELKI.md).
// The app has already turned every time into this device's own zone and every number into text; nothing here computes a date.
#include <algorithm>
#include <cstdio>

#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"
#include "ui/widgets.h"

namespace blt2::ui::screens {

namespace {

bool utf8_blank(const std::string& s) {   // nothing but spaces (the app trims and cleans the title again)
  for (unsigned char ch : s)
    if (ch != ' ' && ch != '\t') return false;
  return true;
}

// what a server refusal or a failure says (approved 24 Nov 2026 with the table of EVT-UI.md section 4)
const char* note_text(const Ctx& c, const std::string& code) {
  if (code == "time") return c.T("Zaman geçmişte ya da 90 günden ileride olamaz.", "The time is in the past or more than 90 days ahead.");
  if (code == "notfound") return c.T("Etkinlik bulunamadı (silinmiş olabilir).", "Event not found (it may have been deleted).");
  if (code == "denied") return c.T("Bu etkinliği yalnızca açan cihaz değiştirebilir.", "Only the device that created this event can change it.");
  if (code == "full") return c.T("Takvim dolu; daha sonra tekrar dene.", "The calendar is full; try again later.");
  if (code == "answers_full") return c.T("Bu etkinliğin katılım listesi dolu.", "This event's attendance list is full.");
  if (code == "limit") return c.T("Bugün çok fazla etkinlik açıldı; yarın tekrar dene.", "Too many events from this connection; try again tomorrow.");
  if (code == "busy") return c.T("Sunucu meşgul; biraz sonra tekrar dene.", "Server busy; try again shortly.");
  if (code == "net") return c.T("Sunucuya ulaşılamadı.", "Could not reach the server.");
  return c.T("Etkinlik bilgileri geçersiz.", "Invalid event request.");
}

// kind: 1 coming, 2 not coming, 3 maybe
std::string names_of(const UiEventRow& r, int kind) {
  std::string s;
  for (const UiEventAnswer& a : r.answers) {
    if ((a.yes ? 1 : a.maybe ? 3 : 2) != kind) continue;
    if (!s.empty()) s += ", ";
    s += a.name;
  }
  return s;
}

std::string yes_line(const Ctx& c, const UiEventRow& r) {
  return std::to_string(r.yes_n) + c.T(" geliyor: ", " coming: ") + names_of(r, 1);
}
std::string maybe_line(const Ctx& c, const UiEventRow& r) {
  return std::to_string(r.maybe_n) + c.T(" belki: ", " tentative: ") + names_of(r, 3);
}
std::string no_line(const Ctx& c, const UiEventRow& r) {
  return std::to_string(r.no_n) + c.T(" gelemiyor: ", " not coming: ") + names_of(r, 2);
}

bool narrow_col(float w) { return w < 640.0f; }

// one event card: `dry` only measures (the rows of a list need their heights before anything is drawn). Returns the height.
float event_card(Ctx& c, const Rect& rc, const UiEventRow& r, bool confirm, bool dry) {
  const Painter& p = c.p;
  const bool mob = mobile_layout(c) && c.f.mob != Mob::TabletP;
  const float pad = mob ? 16.0f : 20.0f;
  const float inner = rc.w() - 2 * pad;
  const float tsz = mob ? 22.0f : 26.0f;
  const float bh = mob ? 48.0f : 50.0f;
  const std::string idsuf = r.id.substr(0, 8);
  float y = rc.y0 + pad;
  const float title_h = p.block_height(r.title, Face::Display, tsz, inner);
  if (!dry) p.text_block(ImVec2(rc.x0 + pad, y), r.title, Face::Display, tsz, col::kText, inner);
  y += title_h + 6;
  // when · until
  const std::string wu = r.when + "  ·  " + r.until;
  const float when_h = p.block_height(wu, Face::Black, 17, inner);
  if (!dry) p.text_block(ImVec2(rc.x0 + pad, y), wu, Face::Black, 17, r.soon ? col::kYellow : col::kHoverBlue, inner);
  y += when_h + 6;
  // who made it, and its note
  std::string by = std::string(c.T("Açan: ", "By ")) + r.creator;
  if (!dry) p.text(ImVec2(rc.x0 + pad, y + 10), Align::LeftCenter, Face::Bold, 14, col::kFaint, p.fit(by, Face::Bold, 14, inner));
  y += 22;
  if (!r.text.empty()) {
    const float h = p.block_height(r.text, Face::Bold, 15.5f, inner);
    if (!dry) p.text_block(ImVec2(rc.x0 + pad, y), r.text, Face::Bold, 15.5f, col::kSoft, inner);
    y += h + 4;
  }
  y += 6;
  // who comes
  if (r.yes_n == 0 && r.no_n == 0 && r.maybe_n == 0) {
    const char* none = c.T("Henüz cevap yok.", "No answers yet.");
    if (!dry) p.text(ImVec2(rc.x0 + pad, y + 10), Align::LeftCenter, Face::Bold, 15, col::kMuted, none);
    y += 24;
  } else {
    if (r.yes_n > 0) {
      const std::string s = yes_line(c, r);
      const float h = p.block_height(s, Face::Bold, 15.5f, inner);
      if (!dry) p.text_block(ImVec2(rc.x0 + pad, y), s, Face::Bold, 15.5f, col::kGreen, inner);
      y += h + 4;
    }
    if (r.maybe_n > 0) {   // [3.5 EVT-BELKI] between the coming and the not-coming lines (the order of the buttons)
      const std::string s = maybe_line(c, r);
      const float h = p.block_height(s, Face::Bold, 15.5f, inner);
      if (!dry) p.text_block(ImVec2(rc.x0 + pad, y), s, Face::Bold, 15.5f, col::kYellow, inner);
      y += h + 4;
    }
    if (r.no_n > 0) {
      const std::string s = no_line(c, r);
      const float h = p.block_height(s, Face::Bold, 15.5f, inner);
      if (!dry) p.text_block(ImVec2(rc.x0 + pad, y), s, Face::Bold, 15.5f, col::kMuted, inner);
      y += h + 4;
    }
  }
  y += 10;
  const bool can_cal = c.in.events.can_calendar;
  if (confirm) {
    const char* q = c.T("Etkinlik iptal edilsin mi?", "Cancel this event?");
    const float qh = p.block_height(q, Face::Display, 20, inner);
    if (!dry) p.text_block(ImVec2(rc.x0 + pad, y), q, Face::Display, 20, col::kText, inner);
    y += qh + 10;
    if (!dry) {
      const float gap = 12, bw = (inner - gap) / 2;
      ImGui::PushID(("evt_c_" + idsuf).c_str());
      const bool no = button(c, Rect::xywh(rc.x0 + pad, y, bw, bh), "keep", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 18, true).clicked;
      const bool yes = button(c, Rect::xywh(rc.x0 + pad + bw + gap, y, bw, bh), "do", Btn::Danger, std::nullopt, c.T("Evet, iptal et", "Yes, cancel it"), 18).clicked;
      ImGui::PopID();
      if (yes) {
        c.emit(UiActionKind::EventCancel, 0, -1, r.id);
        state().evt_confirm.clear();
      } else if (no) {
        state().evt_confirm.clear();
      }
    }
    y += bh + pad;
    return y - rc.y0;
  }
  // the buttons: Geliyorum, Belki (when the server knows it), Gelemiyorum, then Takvime ekle and İptal et; one row when it is wide, two columns otherwise
  const bool can_maybe = c.in.events.can_maybe;   // [3.5 EVT-BELKI] a server that knows "Belki"; otherwise the card is the old one
  const int n = 2 + (can_maybe ? 1 : 0) + (can_cal ? 1 : 0) + (r.mine ? 1 : 0);
  int cols = narrow_col(rc.w()) ? 2 : n;
  const float gap = 10;
  auto col_w = [&](int k) { return (inner - gap * float(k - 1)) / float(k); };
  auto label_size = [&](int k) { return col_w(k) < 170.0f ? 15.0f : 17.0f; };   // a narrow window (a desktop at 360 wide): the labels still fit their buttons
  // [3.6 J-CILA-UI] fewer columns while a label (with its icon) would be cut: "Add to calendar" at 1280x720, "Gelemiyorum" / "Takvime ekle" on a
  // 360-dp phone
  {
    const char* labels[] = {c.T("Geliyorum", "I'm coming"), c.T("Belki", "Tentative"), c.T("Gelemiyorum", "I can't come"), c.T("Takvime ekle", "Add to calendar"),
                            c.T("İptal et", "Cancel event")};
    const bool shown[] = {true, can_maybe, true, can_cal, r.mine};
    auto fits = [&](int k) {
      const float z = label_size(k);
      for (int i = 0; i < 5; ++i)
        if (shown[i] && c.p.measure(heavy_face(z), z, labels[i]).x + (i == 4 ? 0.0f : z * 0.9f + 10) + 20 > col_w(k)) return false;
      return true;
    };
    while (cols > 1 && !fits(cols)) cols = cols > 2 ? (cols + 1) / 2 : 1;
  }
  const int rows = (n + cols - 1) / cols;
  const float bw = col_w(cols);
  const float bsz = label_size(cols);
  if (!dry) {
    ImGui::PushID(("evt_" + idsuf).c_str());
    int k = 0;
    auto place = [&](const char* id, Btn kind, std::optional<Icon> ic, const char* text, bool focusable) {
      const float bx = rc.x0 + pad + float(k % cols) * (bw + gap), by2 = y + float(k / cols) * (bh + gap);
      ++k;
      return button(c, Rect::xywh(bx, by2, bw, bh), id, kind, ic, text, bsz, false, focusable);
    };
    const bool idle = !r.busy;
    if (place("yes", idle ? (r.my_answer == 1 ? Btn::Go : Btn::Nav) : Btn::Off, r.my_answer == 1 ? std::optional<Icon>(Icon::Check) : std::nullopt,
              c.T("Geliyorum", "I'm coming"), idle).clicked)
      c.emit(UiActionKind::EventAnswer, r.my_answer == 1 ? 0 : 1, -1, r.id);
    if (can_maybe &&
        place("maybe", idle ? (r.my_answer == 3 ? Btn::Yellow : Btn::Nav) : Btn::Off, r.my_answer == 3 ? std::optional<Icon>(Icon::Check) : std::nullopt,
              c.T("Belki", "Tentative"), idle).clicked)
      c.emit(UiActionKind::EventAnswer, r.my_answer == 3 ? 0 : 3, -1, r.id);
    if (place("no", idle ? (r.my_answer == 2 ? Btn::Danger : Btn::Nav) : Btn::Off, r.my_answer == 2 ? std::optional<Icon>(Icon::Close) : std::nullopt,
              c.T("Gelemiyorum", "I can't come"), idle).clicked)
      c.emit(UiActionKind::EventAnswer, r.my_answer == 2 ? 0 : 2, -1, r.id);
    if (can_cal && place("cal", Btn::Outline, Icon::Clock, c.T("Takvime ekle", "Add to calendar"), true).clicked) c.emit(UiActionKind::EventCalendar, 0, -1, r.id);
    if (r.mine && place("cancel", idle ? Btn::Outline : Btn::Off, std::nullopt, c.T("İptal et", "Cancel event"), idle).clicked) state().evt_confirm = r.id;
    ImGui::PopID();
  }
  y += float(rows) * bh + float(rows - 1) * gap + pad;
  return y - rc.y0;
}

// a small stepper "−  label  +" in `r`: -1 / 0 / +1
int stepper(Ctx& c, const Rect& r, const char* id, const std::string& label, bool can_dec, bool can_inc) {
  const Painter& p = c.p;
  const float bw = 56;
  int out = 0;
  char a[40], b[40];
  std::snprintf(a, sizeof a, "%s_m", id);
  std::snprintf(b, sizeof b, "%s_p", id);
  if (button(c, Rect::xywh(r.x0, r.y0, bw, r.h()), a, can_dec ? Btn::Nav : Btn::Off, std::nullopt, "−", 24, false, can_dec).clicked) out = -1;
  if (button(c, Rect::xywh(r.x1 - bw, r.y0, bw, r.h()), b, can_inc ? Btn::Nav : Btn::Off, std::nullopt, "+", 24, false, can_inc).clicked) out = 1;
  const Rect mid{r.x0 + bw + 6, r.y0, r.x1 - bw - 6, r.y1};
  p.rect_filled(mid, 14, col::kField);
  p.rect_stroke(mid, 14, 2, col::kOutlineBlue);
  p.text(mid.center(), Align::CenterCenter, Face::Black, 19, col::kText, p.fit(label, Face::Black, 19, mid.w() - 12));
  return out;
}

// the "Yeni etkinlik" panel
MRow form_row(Ctx& c, float W) {
  MRow row;
  const float pad = 18, fh = 48, gap = 12;
  const bool two = W >= 520.0f;
  row.h = pad + 26 + gap + fh + gap + fh + gap + (two ? fh : fh + gap + fh) + gap + fh + gap + fh + pad;
  row.gap_after = 14;
  row.draw = [pad, fh, gap, two](Ctx& cc, const Rect& rc) {
    UiState& st = state();
    const UiEvents& ev = cc.in.events;
    const Painter& p = cc.p;
    panel(cc, rc, 20);
    const float x0 = rc.x0 + pad, w = rc.w() - 2 * pad;
    float y = rc.y0 + pad;
    p.text(ImVec2(x0, y + 13), Align::LeftCenter, Face::Display, 22, col::kText, cc.T("Yeni etkinlik", "New event"));
    y += 26 + gap;
    FieldResult ft = text_field(cc, Rect::xywh(x0, y, w, fh), "evt_title", st.evt_title, cc.T("Başlık", "Title"), 18, 40, false, st.evt_focus_title);
    st.evt_focus_title = false;
    st.evt_title = ft.text;
    y += fh + gap;
    const int ndays = int(ev.days.size());
    const int d = std::clamp(st.evt_day, 0, std::max(0, ndays - 1));
    const std::string dl = ndays > 0 ? ev.days[size_t(d)] : std::string("-");
    if (const int s = stepper(cc, Rect::xywh(x0, y, w, fh), "evt_day", dl, d > 0, d + 1 < ndays)) st.evt_day = std::clamp(d + s, 0, std::max(0, ndays - 1));
    y += fh + gap;
    const int hh = st.evt_minutes / 60, mm = st.evt_minutes % 60;
    char hb[16], mb[16];
    std::snprintf(hb, sizeof hb, "%02d", hh);
    std::snprintf(mb, sizeof mb, "%02d", mm);
    const float half = (w - gap) / 2;
    if (two) {
      if (const int s = stepper(cc, Rect::xywh(x0, y, half, fh), "evt_h", hb, true, true)) st.evt_minutes = ((hh + s + 24) % 24) * 60 + mm;
      if (const int s = stepper(cc, Rect::xywh(x0 + half + gap, y, half, fh), "evt_mi", mb, true, true)) st.evt_minutes = hh * 60 + ((mm + 5 * s + 60) % 60);
      y += fh + gap;
    } else {
      if (const int s = stepper(cc, Rect::xywh(x0, y, w, fh), "evt_h", hb, true, true)) st.evt_minutes = ((hh + s + 24) % 24) * 60 + mm;
      y += fh + gap;
      if (const int s = stepper(cc, Rect::xywh(x0, y, w, fh), "evt_mi", mb, true, true)) st.evt_minutes = hh * 60 + ((mm + 5 * s + 60) % 60);
      y += fh + gap;
    }
    FieldResult fn = text_field(cc, Rect::xywh(x0, y, w, fh), "evt_note", st.evt_note, cc.T("Not (isteğe bağlı)", "Note (optional)"), 17, 100);
    st.evt_note = fn.text;
    y += fh + gap;
    const bool ok = !utf8_blank(st.evt_title) && !ev.busy;
    const float bw = (w - gap) / 2;
    if (button(cc, Rect::xywh(x0, y, bw, fh), "evt_make", ok ? Btn::Yellow : Btn::Off, Icon::Check, cc.T("Etkinliği aç", "Create event"), 18, false, ok).clicked) {
      cc.emit(UiActionKind::EventCreate, st.evt_minutes, st.evt_day, st.evt_title, st.evt_note);
      st.evt_form = false;
      st.evt_title.clear();
      st.evt_note.clear();
      set_field_text("evt_title", "");
      set_field_text("evt_note", "");
    }
    if (button(cc, Rect::xywh(x0 + bw + gap, y, bw, fh), "evt_form_close", Btn::Nav, std::nullopt, cc.T("Vazgeç", "Cancel"), 18).clicked) st.evt_form = false;
  };
  (void)c;
  return row;
}

MRow text_row(Ctx& c, const std::string& text, ImU32 colr, float size, float W, bool centered, float pad_v = 4.0f) {
  MRow r;
  const float h = c.p.block_height(text, Face::Bold, size, W - 8);
  r.h = h + 2 * pad_v;
  r.gap_after = 8;
  r.draw = [=](Ctx& cc, const Rect& rc) { cc.p.text_block(ImVec2(centered ? rc.cx() : rc.x0 + 4, rc.y0 + pad_v), text, Face::Bold, size, colr, W - 8, centered); };
  return r;
}

}  // namespace

void draw_events(Ctx& c) {
  const UiEvents& ev = c.in.events;
  UiState& st = state();
  const bool mob = mobile_layout(c);
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Etkinlikler", "Events");
  t.icon = TitleIcon{Icon::Clock, rgb(255, 160, 64), rgb(229, 72, 77)};
  Rect body;
  Rect col;
  if (mob) {
    const MobileChrome ch = mobile_chrome(c, t);
    if (ch.back) c.emit(UiActionKind::Back);
    body = ch.body;
    col = body;
  } else {
    const Chrome ch = chrome(c, t, true, true);
    if (ch.back) c.emit(UiActionKind::Back);
    body = ch.body;
    const float w = std::min(body.w(), 860.0f);
    col = Rect{body.cx() - w / 2, body.y0, body.cx() + w / 2, body.y1};
  }
  const float W = col.w() - 12;
  if (!st.evt_form_init) {   // the form's opening choice, once per visit
    st.evt_day = ev.default_day;
    st.evt_minutes = ev.default_minutes;
    st.evt_form_init = true;
  }
  if (!st.evt_confirm.empty() &&   // the question of an event that is gone (cancelled elsewhere, swept): forgotten
      std::none_of(ev.rows.begin(), ev.rows.end(), [&](const UiEventRow& r) { return r.id == st.evt_confirm; }))
    st.evt_confirm.clear();
  std::vector<MRow> rows;
  {   // the toolbar
    MRow r;
    r.h = 52;
    r.gap_after = 14;
    r.draw = [](Ctx& cc, const Rect& rc) {
      UiState& s2 = state();
      const float gap = 12;
      const bool two = rc.w() < 480.0f;
      const float nb = two ? (rc.w() - gap) / 2 : 250.0f, rb = two ? (rc.w() - gap) / 2 : 190.0f;
      if (button(cc, Rect::xywh(rc.x0, rc.y0, nb, 52), "evt_new", s2.evt_form ? Btn::Off : Btn::Yellow, Icon::Plus, cc.T("Yeni etkinlik", "New event"), 18, true, !s2.evt_form).clicked) {
        s2.evt_form = true;
        s2.evt_day = cc.in.events.default_day;
        s2.evt_minutes = cc.in.events.default_minutes;
        s2.evt_focus_title = true;
      }
      if (button(cc, Rect::xywh(rc.x0 + nb + gap, rc.y0, rb, 52), "evt_refresh", Btn::Nav, Icon::Retry, cc.T("Yenile", "Refresh"), 18).clicked)
        cc.emit(UiActionKind::EventsRefresh);
    };
    rows.push_back(r);
  }
  if (!ev.note.empty()) {   // the server's refusal, once; the cross dismisses it
    MRow r;
    const std::string text = note_text(c, ev.note);
    const float th = c.p.block_height(text, Face::Bold, 16, W - 24 - 56);
    r.h = std::max(56.0f, th + 24);
    r.gap_after = 12;
    r.draw = [text](Ctx& cc, const Rect& rc) {
      cc.p.rect_filled(rc, 16, col::kErrorBg);
      cc.p.rect_stroke(rc, 16, 2, col::kErrorBorder);
      cc.p.text_block(ImVec2(rc.x0 + 14, rc.y0 + 12), text, Face::Bold, 16, col::kErrorText, rc.w() - 24 - 56);
      if (icon_button(cc, Rect::xywh(rc.x1 - 52, rc.cy() - 24, 48, 48), "evt_note_close", Icon::Close).clicked) cc.emit(UiActionKind::EventNoteClose);
    };
    rows.push_back(r);
  }
  if (st.evt_form) rows.push_back(form_row(c, W));
  if (ev.state == UiEvtState::Failed) {
    rows.push_back(text_row(c, note_text(c, ev.problem == "busy" ? "busy" : "net") + std::string(" ") + c.T("Yenile ile tekrar dene.", "Try Refresh."), col::kRedText, 16, W, false));
  }
  if (ev.rows.empty()) {
    MRow r;
    r.h = 150;
    r.gap_after = 8;
    const bool loading = ev.state == UiEvtState::Loading;
    r.draw = [loading](Ctx& cc, const Rect& rc) {
      const Painter& p = cc.p;
      const ImVec2 cc0(rc.cx(), rc.y0 + 44);
      p.circle_filled(cc0, 32, col::kRow);
      p.dashed_rrect(Rect::center_size(cc0, 64, 64), 32, col::kDash, 2);
      if (loading) paint_spinner(p, cc0, 20, ImGui::GetTime(), col::kHoverBlue);
      else paint_icon(p, cc0, Icon::Clock, 28, col::kHoverBlue);
      const char* head = loading ? cc.T("Etkinlikler alınıyor…", "Getting the events…") : cc.T("Yaklaşan etkinlik yok.", "No upcoming events.");
      p.text(ImVec2(rc.cx(), rc.y0 + 104), Align::CenterCenter, Face::Display, 22, col::kText, p.fit(head, Face::Display, 22, rc.w() - 8));
      if (!loading) p.text(ImVec2(rc.cx(), rc.y0 + 134), Align::CenterCenter, Face::Bold, 15, col::kMuted, p.fit(cc.T("Yeni etkinlik ile bir oyun gecesi aç.", "Open a game night with New event."), Face::Bold, 15, rc.w() - 8));
    };
    rows.push_back(r);
  }
  for (const UiEventRow& er : ev.rows) {
    MRow r;
    const bool confirm = st.evt_confirm == er.id;
    r.h = event_card(c, Rect::xywh(0, 0, W, 10), er, confirm, true);
    r.gap_after = 14;
    UiEventRow copy = er;
    r.draw = [copy](Ctx& cc, const Rect& rc) {
      const bool conf = state().evt_confirm == copy.id;
      panel(cc, rc, 22);
      if (copy.soon) cc.p.rect_stroke(rc, 22, 3, col::kYellow);
      event_card(cc, rc, copy, conf, false);
    };
    rows.push_back(r);
  }
  {   // the zone note: times are this device's own
    const std::string z = ev.utc_only ? c.T("Bu cihazın saat dilimi bilinmiyor; saatler UTC.", "This device's time zone is unknown; times are UTC.")
                                      : c.T("Saatler bu cihazın saat dilimine göre.", "Times use this device's time zone.");
    rows.push_back(text_row(c, z, col::kFaint, 14, W, false));
  }
  if (!c.modal && back_pressed()) {   // B / Esc: the open form or confirm closes first, then the board
    if (st.evt_form) st.evt_form = false;
    else if (!st.evt_confirm.empty()) st.evt_confirm.clear();
    else c.emit(UiActionKind::Back);
  }
  mobile_rows(c, Rect{col.x0, body.y0, col.x1, body.y1}, "m_events", rows);
}

// The line on Ana ekran: the nearest event (or "none yet"); a click opens the board. Returns its height.
float events_home_line(Ctx& c, const Rect& r) {
  const Painter& p = c.p;
  const UiEvents& ev = c.in.events;
  const Hit h = hit(c, r, "home_events", true, false);
  p.rect_filled(r.translate(0, 5), 18, col::kPanelShadow);
  p.rect_filled(r, 18, h.hovered ? col::kRowHover : col::kPanelSolid);
  p.rect_stroke(r, 18, 2.5f, ev.home_soon ? col::kYellow : col::kPanelBorder);
  const ImVec2 ic(r.x0 + 34, r.cy());
  p.circle_filled(ic, 20, ev.home_soon ? col::kYellow : rgb(29, 62, 143));
  paint_icon(p, ic, Icon::Clock, 22, ev.home_soon ? col::kOnAccent : col::kText);
  const float tx = r.x0 + 68, right = r.x1 - 50;
  const bool small = r.h() < 70;
  if (ev.home_have) {
    const std::string head = c.T("Yaklaşan etkinlik", "Next event");
    p.text(ImVec2(tx, r.y0 + (small ? 15.0f : 18.0f)), Align::LeftCenter, Face::Bold, 13, col::kFaint, head);
    const std::string line = ev.home_when + "  ·  " + ev.home_title;
    const float uw = p.measure(Face::Black, 15, ev.home_until).x;
    const bool stack = right - tx < 420.0f || c.f.narrow;
    if (stack) {
      p.text(ImVec2(tx, r.y0 + (small ? 34.0f : 38.0f)), Align::LeftCenter, Face::Black, 17, col::kText, p.fit(line, Face::Black, 17, right - tx));
      // the time left goes on the head line, right aligned
      p.text(ImVec2(right, r.y0 + (small ? 15.0f : 18.0f)), Align::RightCenter, Face::Black, 14, ev.home_soon ? col::kYellow : col::kHoverBlue, p.fit(ev.home_until, Face::Black, 14, (right - tx) - p.measure(Face::Bold, 13, head).x - 12));
    } else {
      p.text(ImVec2(tx, r.y0 + (small ? 34.0f : 38.0f)), Align::LeftCenter, Face::Black, 18, col::kText, p.fit(line, Face::Black, 18, right - tx - uw - 16));
      p.text(ImVec2(right, r.y0 + (small ? 34.0f : 38.0f)), Align::RightCenter, Face::Black, 15, ev.home_soon ? col::kYellow : col::kHoverBlue, ev.home_until);
    }
  } else if (ev.pending) {   // [3.7 X-ODA H-129] no answer yet: the title alone, no claim about the list
    p.text(ImVec2(tx, r.cy()), Align::LeftCenter, Face::Black, 18, col::kText, c.T("Etkinlikler", "Events"));
  } else {
    p.text(ImVec2(tx, r.cy() - 11), Align::LeftCenter, Face::Black, 18, col::kText, c.T("Etkinlikler", "Events"));
    p.text(ImVec2(tx, r.cy() + 12), Align::LeftCenter, Face::Bold, 14, col::kMuted, p.fit(c.T("Yaklaşan etkinlik yok.", "No upcoming events."), Face::Bold, 14, right - tx));
  }
  paint_icon(p, ImVec2(r.x1 - 28, r.cy()), Icon::Chevron, 20, col::kText);
  if (h.focused) focus_ring(c, r, 18);
  if (h.clicked) c.emit(nav_action(AppState::Events));
  return r.h();
}

// The reminder card (an event's time has come while the app is open): a modal over the board.
void draw_event_reminder(Ctx& c) {
  const Painter& p = c.p;
  const UiEvents& ev = c.in.events;
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(520.0f, c.f.w - 32);
  const float inner = w - 2 * 28;
  const char* head = c.T("Etkinlik zamanı geldi", "It's time for the event");
  const float head_h = p.block_height(head, Face::Display, 28, inner);
  const float title_h = p.block_height(ev.rem_title, Face::Black, 22, inner);
  const float bh = c.f.compact || c.f.mobile_small() ? 52.0f : 56.0f;
  const bool stack = inner < 400.0f;
  const float h = 28 + 56 + head_h + 8 + title_h + 6 + 24 + 22 + (stack ? 2 * bh + 12 : bh) + 28;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kYellow);
  float y = r.y0 + 28;
  const ImVec2 ic(r.cx(), y + 26);
  p.circle_filled(ic, 26, col::kYellow);
  paint_icon(p, ic, Icon::Clock, 30, col::kOnAccent);
  y += 56 + 4;
  p.text_block(ImVec2(r.cx(), y), head, Face::Display, 28, col::kText, inner, true);
  y += head_h + 8;
  p.text_block(ImVec2(r.cx(), y), ev.rem_title, Face::Black, 22, col::kYellow, inner, true);
  y += title_h + 6;
  p.text(ImVec2(r.cx(), y + 12), Align::CenterCenter, Face::Bold, 16, col::kSoft, p.fit(ev.rem_when, Face::Bold, 16, inner));
  y += 24 + 22;
  const float gap = 12;
  ImGui::PushID("evt_reminder");
  bool go = false, ok = false;
  if (stack) {
    go = button(c, Rect::xywh(r.x0 + 28, y, inner, bh), "go", Btn::Yellow, Icon::Clock, c.T("Etkinlikler", "Events"), 19, true).clicked;
    ok = button(c, Rect::xywh(r.x0 + 28, y + bh + gap, inner, bh), "ok", Btn::Nav, std::nullopt, c.T("Tamam", "OK"), 19).clicked;
  } else {
    const float bw = (inner - gap) / 2;
    go = button(c, Rect::xywh(r.x0 + 28, y, bw, bh), "go", Btn::Yellow, Icon::Clock, c.T("Etkinlikler", "Events"), 19, true).clicked;
    ok = button(c, Rect::xywh(r.x0 + 28 + bw + gap, y, bw, bh), "ok", Btn::Nav, std::nullopt, c.T("Tamam", "OK"), 19).clicked;
  }
  ImGui::PopID();
  if (go) c.emit(UiActionKind::EventReminderClose, 1);
  else if (ok || back_pressed()) c.emit(UiActionKind::EventReminderClose, 0);
}

}  // namespace blt2::ui::screens
