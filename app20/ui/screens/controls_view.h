// app20/ui/screens/controls_view.h -- [3.6 I-EKRAN] the content of Kontroller, shared by the desktop board (controls.cpp) and the
// phone / tablet-portrait board (mobile_boards.cpp draw_controls_mobile): the eight players, the selected player's head (which pad,
// Varsayılana dön, the keyboard / pad switch), Hareket, the note, the binding rows and the actions. The layouts only place and size
// them (a list on the left vs a chip strip; two columns of rows vs one). A binding row added to `bindings` shows on both.
#pragma once

#include <array>
#include <string>
#include <vector>

#include "ui/screens/common.h"

namespace blt2::ui::screens {

struct ControlsPlayer {
  std::string name;    // "P1 · Ada", "P2 · Oyuncu 2", "P3"
  std::string sub;     // "Klavye + 1. kontrolcü", "2. kontrolcü", "Kontrolcü takılı değil"
  bool joined = false;
};

struct ControlsBinding {
  std::string target;  // the DS button / action ("A", "UP")
  std::string badge;   // the yellow badge: the button or an arrow
  std::string line1;   // the key / pad button bound now
  std::string line2;   // "DS Yukarı", "DS tuşu A", the pad hint; while listening "Kontrolcüde bir tuşa bas…"
  std::string button;  // "Değiştir" / "İptal"
  std::string id;      // bind_<player>_<target>_<pad>
  bool is_pad = false;
  bool listening = false;
};

struct ControlsView {
  int player = 0;                            // the selected player
  std::array<ControlsPlayer, 8> players;
  bool kb_view = false;                      // P1's keyboard page
  std::string head;                          // "P1 · Klavye", "P3 · 3. kontrolcü"
  bool pad_name_row = false;
  std::string pad_name;                      // the pad's name, "Kontrolcü takılı değil"
  bool other_row = false;                    // "Kontrolcüyü ayarla" / "Klavyeyi ayarla" / "Başka kontrolcü seç"
  std::string other;
  bool other_enabled = false;
  bool movement_row = false;                 // Hareket (a pad page)
  std::vector<std::string> movement;         // Yön tuşları / Sol çubuk / İkisi
  int movement_sel = 0;
  std::string note;                          // the yellow-letter note of a pad page
  bool note_glyphs = false;                  // the PS4's note names its buttons ({R2}): hint_block
  std::vector<ControlsBinding> bindings;
  bool no_pad = false;                       // listening on a pad page with no pad connected
  std::string no_pad_text;
};
ControlsView controls_view(const Ctx& c);
// the actions
void controls_pick(Ctx& c, const ControlsView& v, int player);
void controls_defaults(Ctx& c, const ControlsView& v);
void controls_other(Ctx& c, const ControlsView& v);
void controls_movement(Ctx& c, const ControlsView& v, int cell);
void controls_bind(Ctx& c, const ControlsView& v, const ControlsBinding& b);

}  // namespace blt2::ui::screens
