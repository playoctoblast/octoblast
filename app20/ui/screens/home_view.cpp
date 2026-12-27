// app20/ui/screens/home_view.cpp -- [3.6 I-EKRAN] the content of the Ana ekran (home_view.h).
#include "ui/screens/home_view.h"

#include "ui/screens/screens.h"

namespace blt2::ui::screens {

HomeView home_view(const Ctx& c) {
  HomeView v;
  // the Party card carries the owner's phone / tablet lines (MUI-0 addendum 1 and 2)
  const bool phone = c.f.phone();
  const bool tablet_p = c.f.mob == Mob::TabletP;
  const int first = c.in.platform.can_local_play ? 0 : 1;
  for (int i = first; i < 3; ++i) {
    HomeCard k;
    switch (i) {
      case 0:
        k = {0, phone ? c.T("Tek kişilik", "Single player") : (tablet_p ? c.T("Aynı ekranda", "On one screen") : c.T("1–8 kişi", "1–8 players")), false,
             Icon::Gamepad, c.T("Parti Modu", "Party Mode"),
             phone ? c.T("Tek başına oyna. Dokunarak ya da kontrolcüyle.", "Play alone. With touch or a pad.")
                   : c.T("Kontrolcüleri tak, herkes aynı ekranda oynasın. Tek başına da olur.", "Plug in pads and everyone plays on one screen. Alone works too."),
             rgb(255, 160, 64), rgb(229, 72, 77), rgb(255, 138, 61), AppState::Party};
        break;
      case 1:
        k = {1, c.T("8 kişiye kadar", "Up to 8 players"), false, Icon::Wifi, c.T("LAN'da Oyna", "Play on LAN"),
             c.T("Aynı Wi-Fi'daki arkadaşlarla. Oda kur ya da bir odaya katıl.", "With friends on the same Wi-Fi. Create a room or join one."),
             rgb(79, 163, 255), rgb(39, 71, 216), rgb(76, 141, 255), AppState::Lan};
        break;
      default:
        k = {2, c.T("8 kişiye kadar", "Up to 8 players"), false, Icon::Globe, c.T("İnternetten Oyna", "Play Online"),
             c.T("Farklı evlerdeki arkadaşlarla. Hiçbir ağ ayarı gerekmez.", "With friends in other homes. No network settings needed."),
             rgb(181, 123, 255), rgb(106, 43, 214), rgb(160, 107, 255), AppState::Internet};
        break;
    }
    // track D: LAN and İnternet say "BIOS gerekli" while the real BIOS is missing or wrong (the screens explain)
    if (i > 0 && bios_blocks_rooms(c.in.bios)) {
      k.bios_lock = true;
      k.badge = c.T("BIOS gerekli", "BIOS needed");
    }
    v.cards.push_back(std::move(k));
  }
  v.question = c.T("Nasıl oynamak istersin?", "How do you want to play?");
  if (c.in.identity.is_test_build)   // WP3: a TEST app must never be mistaken for the live one
    v.test_pill = std::string("TEST ") + test_pill_version(c.in.identity.version) + "  \xC2\xB7  " +
                  (c.in.identity.short_id.empty() ? std::string("--------") : c.in.identity.short_id);
  return v;
}

}  // namespace blt2::ui::screens
