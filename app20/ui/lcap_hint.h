// [3.6 C-ISTEK, H-141] the owner's ceiling hint (pure; lives in ui/, which the room identity does not hash).
//
// 4 Dec live night: with 7 players the server wanted 116-166 ms while the room's ceiling stood at 50 ms, and the first two
// matches ran at 73 % and 84 % of real time. The room strip already shows the live recommendation ("Ping'e göre: 117 ms");
// before the first match the OWNER (the only one who can change the ceiling) now reads it next to his own ceiling when his
// is lower: "Ping'e göre: 117 ms, tavan 50 ms: yükselt". Never selected for him (ruling 101).
//   live_l: the server's live recommendation (L, uncapped; -1 = none yet), l_max: the ceiling in force, bound: the server's own
//   ceiling. The recommendation is cut to what the server allows; above 150 ms no ceiling is enough: [B-ONAY-278, ruling 278] the
//   hint then names the ROOM'S OWN LIMIT (83 ms when the server's bound is L 5, 150 ms when L 9): "<limit> ms bile yetmez: en
//   yükseğe çıkar" (shorter than the normal line, so it fits wherever that does).
// Empty = the recommendation fits the ceiling (or is unknown): no hint, the plain live line stays.
// The texts are approved by the owner (ruling 278, 7 Dec 2026).
#pragma once

#include <algorithm>
#include <string>

#include "ui/ui_input.h"

namespace blt2 {

inline UiText ui_lcap_raise_text(int live_l, int l_max, int bound) {
  constexpr int kMin = 2, kMax = 9;
  auto ms = [](int l) { return std::to_string((l * 50 + 1) / 3) + " ms"; };   // 33 50 67 83 100 117 133 150
  if (live_l < 0) return UiText();
  const int target = std::min(std::clamp(live_l, kMin, kMax), std::clamp(bound, kMin, kMax));
  if (target <= l_max) return UiText();
  const bool beyond = live_l > kMax;
  if (beyond) return UiText(ms(target) + " bile yetmez: en yükseğe çıkar", "Even " + ms(target) + " is not enough: set the highest");
  const std::string cap = ms(std::clamp(l_max, kMin, kMax));
  return UiText("Ping'e göre: " + ms(target) + ", tavan " + cap + ": yükselt", "By ping: " + ms(target) + ", ceiling " + cap + ": raise it");
}

}  // namespace blt2
