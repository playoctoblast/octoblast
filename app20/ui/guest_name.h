// app20/ui/guest_name.h -- [3.7 T-CILA4] ruling 317 (EN-OYUNCU): the servers (relay, lansrv) name an unnamed room guest "Oyuncu N"
// (and a spectator they cannot name "OyuncuN"), in Turkish for everyone. The English UI draws such a name as "Player N". Display only:
// nothing is sent back and the Turkish UI is unchanged. A player who really typed "Oyuncu N" is shown as "Player N" too (accepted by
// the owner with the ruling).
#pragma once

#include <string>

#include "ui/ctx.h"

namespace blt2::ui {

// "Oyuncu" + an optional space + 1..2 digits (exactly; nothing before or after) -> "Player " + the digits. Anything else unchanged.
inline std::string guest_name_en(const std::string& n) {
  static constexpr char kTr[] = "Oyuncu";
  constexpr size_t kTrLen = sizeof kTr - 1;
  if (n.size() < kTrLen + 1 || n.compare(0, kTrLen, kTr) != 0) return n;
  size_t i = kTrLen;
  if (n[i] == ' ') ++i;
  const size_t digits = n.size() - i;
  if (digits < 1 || digits > 2) return n;
  for (size_t k = i; k < n.size(); ++k) {
    if (n[k] < '0' || n[k] > '9') return n;
  }
  return "Player " + n.substr(i);
}

inline std::string guest_name_shown(const Ctx& c, const std::string& n) { return c.lang == Lang::En ? guest_name_en(n) : n; }

}  // namespace blt2::ui
