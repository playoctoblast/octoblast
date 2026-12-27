// app20/ui/screens/own_key.cpp -- [3.7 Z-ANAHTAR] "Spiker" (from Ayarlar): the player's own Claude key (rulings 455-457; docs/v37/Z-ANAHTAR.md).
// One layout for every window, the Sunucular model (servers.cpp): a column of rows that scrolls. With no key: a field drawn as dots, «Yapıştır»
// (the phones' way; a computer has ⌘V / Ctrl+V in the field as well) and «Kaydet». With a key: its last four characters, «Dene» and «Sil», which asks
// first. The typed text goes to the app once and the field is emptied; nothing here keeps or shows a key. Every text is PROPOSED.
#include <algorithm>

#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"
#include "ui/widgets.h"

namespace blt2::ui::screens {

namespace {

void say(MPanel& pn, const std::string& text, ImU32 colr, float size = 14.5f) {
  pn.note(text, colr, size);
  pn.hook([text](Ctx&) {
    if (!state().prewarm) BLT2_TEST_TEXT("own_key:" + text);
  });
}

}  // namespace

void own_key_drop_typed() { set_field_text("own_key", std::string(512, ' ')), set_field_text("own_key", std::string()); }   // over the old bytes, then empty

void draw_own_key(Ctx& c) {
  const UiOwnKey& k = c.in.own_key;
  UiState& st = state();
  const bool mob = mobile_layout(c), here = k.kept == OwnKeyKept::Here;
  if (!here) st.own_key_ask = false;
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Spiker", "Commentator");
  t.icon = TitleIcon{Icon::Chat, rgb(181, 123, 255), rgb(106, 43, 214)};
  Rect body, col;
  bool back = false;
  if (mob) {
    const MobileChrome ch = mobile_chrome(c, t);
    back = ch.back;
    body = col = ch.body;
  } else {
    const Chrome ch = chrome(c, t, true, true);
    back = ch.back;
    body = ch.body;
    const float w = std::min(body.w(), 820.0f);
    col = Rect{body.cx() - w / 2, body.y0, body.cx() + w / 2, body.y1};
  }
  const float W = col.w() - 12;
  const float bh = c.in.platform.mobile() ? 54.0f : 50.0f;
  const bool busy = k.busy;
  MPanel pn(c, W, std::string());   // one panel: its texts are read on it, never on the picture behind
  const float w = pn.content_w(), gap = 10;
  const bool stacked = !here && w < 430;                                // a phone upright: the buttons under the field
  pn.custom(26, [=](Ctx& cc, const Rect& r) {
    paint_icon(cc.p, ImVec2(r.x0 + 9, r.cy()), Icon::Lock, 18, here ? col::kGreen : col::kYellow);
    const std::string title = here ? cc.T("Claude anahtarın kayıtlı: ", "Your Claude key is stored: ") + ("•••• " + cc.in.own_key.tail) : std::string(cc.T("Claude anahtarın", "Your Claude key"));
    cc.p.text(ImVec2(r.x0 + 26, r.cy()), Align::LeftCenter, Face::Black, 16.5f, col::kText, cc.p.fit(title, Face::Black, 16.5f, r.w() - 26));
  });
  pn.custom(here ? bh : stacked ? 56 + gap + bh : 56, [=](Ctx& cc, const Rect& r) {
    UiState& s = state();
    if (here) {
      const float bw = std::min(240.0f, (w - gap) / 2);
      const Rect a = Rect::xywh(r.x0, r.y0, bw, bh), b = Rect::xywh(r.x0 + bw + gap, r.y0, bw, bh);
      if (s.own_key_ask) {
        if (button(cc, a, "own_key_erase_yes", Btn::Danger, std::nullopt, cc.T("Evet, sil", "Yes, remove"), 17).clicked) {
          s.own_key_ask = false;
          cc.emit(UiActionKind::OwnKeyErase);
        }
        if (button(cc, b, "own_key_erase_no", Btn::Nav, std::nullopt, cc.T("Vazgeç", "Cancel"), 17).clicked) s.own_key_ask = false;
        return;
      }
      const char* const l = cc.in.own_key.checking ? cc.T("Deneniyor…", "Trying…") : cc.T("Dene", "Try it");
      if (button(cc, a, "own_key_check", busy ? Btn::Off : Btn::Yellow, std::nullopt, l, 17, false, !busy).clicked && !busy) cc.emit(UiActionKind::OwnKeyCheck);
      if (button(cc, b, "own_key_erase", busy ? Btn::Off : Btn::Nav, std::nullopt, cc.T("Sil", "Remove"), 17, false, !busy).clicked && !busy) s.own_key_ask = true;
      return;
    }
    const float two = stacked ? w : std::min(250.0f, w * 0.44f), bw = (two - gap) / 2;
    const FieldResult f = text_field(cc, Rect::xywh(r.x0, r.y0, stacked ? w : w - two - gap, 56), "own_key", std::string(), "sk-ant-…", 17, 250, false, false, false, true);
    const float bx = stacked ? r.x0 : r.x0 + w - two, by = stacked ? r.y0 + 56 + gap : r.y0 + (56 - bh) / 2;
    if (button(cc, Rect::xywh(bx, by, bw, bh), "own_key_paste", busy ? Btn::Off : Btn::Yellow, std::nullopt, cc.T("Yapıştır", "Paste"), 17, false, !busy).clicked && !busy) {
      cc.emit(UiActionKind::OwnKeyPaste);
      own_key_drop_typed();
    }
    const bool can = !busy && !f.text.empty();
    if ((button(cc, Rect::xywh(bx + bw + gap, by, bw, bh), "own_key_save", can ? Btn::Yellow : Btn::Off, std::nullopt, cc.T("Kaydet", "Save"), 17, false, can).clicked || f.submitted) && can) {
      cc.emit(UiActionKind::OwnKeySave, 0, -1, f.text);
      own_key_drop_typed();
    }
  });
  pn.gap(4);
  if (const std::string& n = k.note.get(c.in.settings.language); !n.empty()) say(pn, n, k.note_good ? col::kGreen : col::kRedText, 15.5f);
  // what it is for (under the controls: the d-pad finds them right below Geri), what it costs and where the key is
  say(pn, c.T("Maç videolarındaki şakaları sunucu yazdırır; bunun için bir şey yapman gerekmez. İstersen kendi Claude anahtarını ekle: sunucu yazamadığında "
              "(örneğin sunucuya gönderilmemiş bir LAN oyununda) şakaları cihazın onunla yazdırır.",
              "The server has the jokes in match videos written; you do not need to do anything. If you like, add your own Claude key: when the server cannot "
              "(a LAN game nobody sent to it, for example), your device has them written with it."), col::kSoft, 15.5f);
  say(pn, c.T("Ücretini kendi Claude hesabın öder. Film yaparken maç başına bir istek gider; kendiliğinden bir daha gönderilmez. «Dene» ücretsizdir.",
              "Your own Claude account pays. One request goes out per match, when you make a film; it is never sent again by itself. \"Try it\" is free."), col::kYellow);
  say(pn, c.T("Anahtar yalnız bu cihazda, sistemin güvenli deposunda durur; bizim sunucumuza gönderilmez. Oyuncu adları ve maçtaki olaylar Claude'a (Anthropic) gider.",
              "The key stays on this device, in the system's safe store; it is never sent to our server. Player names and match events go to Claude (Anthropic)."), col::kMuted);
  if (!here) say(pn, c.T("Anahtar buradan alınır: platform.claude.com/keys/api-keys", "Get a key at platform.claude.com/keys/api-keys"), col::kMuted);
  const std::vector<MRow> rows{pn.row()};
  if (!c.modal && back_pressed()) {   // B / Esc: the open question closes first
    if (st.own_key_ask) st.own_key_ask = false;
    else back = true;
  }
  if (back) {
    own_key_drop_typed();
    c.emit(UiActionKind::Back);
  }
  mobile_rows(c, Rect{col.x0, body.y0, col.x1, body.y1}, "m_own_key", rows);
}

}  // namespace blt2::ui::screens
