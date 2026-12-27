// app20/ui/screens/home_view.h -- [3.6 I-EKRAN] the content of the Ana ekran, shared by the desktop board (home.cpp) and the phone /
// tablet-portrait board (mobile.cpp draw_home_mobile): which cards exist on this platform, their badge (or "BIOS gerekli"), icon,
// title, text, colours and target, the question and the TEST pill. The layouts only place and size them; a card added to `cards`
// shows on both.
#pragma once

#include <string>
#include <vector>

#include "ui/screens/common.h"

namespace blt2::ui::screens {

struct HomeCard {
  int index = 0;            // 0 Parti Modu, 1 LAN'da Oyna, 2 İnternetten Oyna (the hit id "home_card<index>")
  std::string badge;        // "1–8 kişi", or "BIOS gerekli" while the BIOS blocks rooms
  bool bios_lock = false;   // the badge is the red lock chip
  Icon icon = Icon::Gamepad;
  std::string title, desc;
  ImU32 top = 0, bottom = 0, edge = 0;
  AppState to = AppState::Home;
};
struct HomeView {
  std::vector<HomeCard> cards;   // [AND-OS] rulings s24, s49: no Parti Modu card where there is no local play
  std::string question;          // "Nasıl oynamak istersin?"
  std::string test_pill;         // WP3: "TEST 3.5 · abcd1234" ("" on a live build)
};
HomeView home_view(const Ctx& c);
// a press on a card
inline void home_open(Ctx& c, const HomeCard& k) { c.emit(nav_action(k.to)); }

}  // namespace blt2::ui::screens
