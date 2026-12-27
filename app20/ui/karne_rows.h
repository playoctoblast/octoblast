// app20/ui/karne_rows.h -- the rows of the Oyun Karnesi (v3.1 KARNE, PLAN 8.1 rulings 101-102): which seats take each row.
// Plain C++17, no ImGui: the overlay (ui/overlay/karne.cpp) draws it and app_tests / the session test check it.
//
// A row is a title plus the seat(s) that lead it and the value they share. Ties show every tied seat (the overlay prints
// the first names and "+N"). A row nobody qualifies for stays in the list with `any == false` ("—"), so the card keeps
// its shape from game to game. The key rows (Anahtar ...) exist only when the game was a key-mode game.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "ui/ui_input.h"

namespace blt2 {

enum class KarneRowKind : uint8_t {
  Collector,    // Eşya toplayıcı       most items picked up
  Streak,       // Seri                 longest run of kills with no own death (>= 2)
  Kills,        // En çok öldüren       most kills
  KickCombo,    // Tekme kombosu        most kills with a bomb the seat kicked
  ThrowCombo,   // Fırlatma kombosu     most kills with a bomb the seat threw
  ComboMaster,  // Kombo ustası         most kills with kicked or thrown bombs together
  MostWalked,   // En çok yürüyen       most steps
  LeastWalked,  // En az yürüyen        fewest steps (only when the seats differ)
  KeyCarrier,   // Anahtar taşıyıcı     longest time holding the key (= being sick); value in 0.1 s
  KeyGoal,      // Hedefe ulaşan        most rounds that reached the goal
  KeyThief,     // Anahtar hırsızı      most steals of the key
  Nemesis,      // Baş belası           the seat that killed one single rival most often (>= 4 times, owner 22 Nov); `victim` names the rival
  DeadClub,     // Ölüler kulübü        most time spent dead; value in 0.1 s
  Kumarbaz,     // Kumarbaz             the Ölüler Bahsi's champion (most points of the picks that came true; was the Kâhin row, ruling 161)
  // [KARNE-2, owner 22 Nov] the seven titles of the old draft (definitions: session/karne_ram.cpp "KARNE-2", docs/v35/KARNE-2.md)
  SelfEnemy,    // Kendi kendinin düşmanı  most deaths by one's own bomb (>= 1)
  Survivor,     // Hayatta kalma uzmanı    most time alive in the rounds (>= 1 s); value in 0.1 s
  BombFactory,  // Bomba fabrikası         most bombs put down
  TargetBoard,  // Hedef tahtası           most deaths by other players' bombs (>= 1)
  Untouchable,  // Dokunulmaz              never died in the whole game (every seat that did not; nobody stands out when all did not die)
  Thrower,      // Atıcı                   most bombs thrown (kicks do not count)
  GraveShooter, // Mezardan vuran          most kills made after one's own death (revenge / ghost rule)
  // [ANAHTAR-KARNE, ruling 206] key mode only; listed right after the KeyThief row
  KeyExpert,    // Uzman hırsız            most thefts of the key carried to the goal without losing it again (session/karne_ram.h)
};

struct KarneRow {
  KarneRowKind kind = KarneRowKind::Collector;
  bool any = false;       // somebody leads the row
  uint32_t value = 0;     // the leaders' shared value (KeyCarrier: tenths of a second)
  uint8_t mask = 0;       // bit s = seat s leads
  std::array<int8_t, kMaxPlayers> victim{{-1, -1, -1, -1, -1, -1, -1, -1}};   // Nemesis: the rival each leading seat killed most often
};

constexpr double kKarneFps = 59.8261;   // DS frames per second (key carry time)

inline int karne_mask_count(uint8_t m) {
  int n = 0;
  for (; m; m = uint8_t(m & (m - 1))) ++n;
  return n;
}

// Baş belası: the (killer, victim) pair with the most kills, at least kNemesisMin (owner 22 Nov: 4, was 2); every killer that reaches the maximum leads, with its
// first rival at the maximum. Nobody qualifies = "—".
constexpr uint32_t kNemesisMin = 4;
inline KarneRow nemesis_row(const UiKarne& k) {
  KarneRow r;
  r.kind = KarneRowKind::Nemesis;
  uint32_t best = 0;
  for (int a = 0; a < kMaxPlayers; ++a) {
    if (!k.seat[size_t(a)].present) continue;
    for (int v = 0; v < kMaxPlayers; ++v)
      if (v != a && k.seat[size_t(v)].present && k.seat[size_t(a)].kills_on[size_t(v)] > best) best = k.seat[size_t(a)].kills_on[size_t(v)];
  }
  if (best < kNemesisMin) return r;
  r.any = true;
  r.value = best;
  for (int a = 0; a < kMaxPlayers; ++a) {
    if (!k.seat[size_t(a)].present) continue;
    for (int v = 0; v < kMaxPlayers; ++v) {
      if (v == a || !k.seat[size_t(v)].present || k.seat[size_t(a)].kills_on[size_t(v)] != best) continue;
      r.mask = uint8_t(r.mask | (1u << a));
      r.victim[size_t(a)] = int8_t(v);
      break;
    }
  }
  return r;
}

// The split of a card of n rows over the two side panels (ruling 161: balanced, no second page): the left panel takes the first
// half (the larger one when n is odd), the right panel the rest.
inline int karne_left_count(int n) { return (n + 1) / 2; }

// The Turkish accusative suffix that follows the apostrophe of a name ("Mert" -> "i", "Ekin" -> "i", "sinan" -> "ı", "Ayşe" -> "yi",
// "CPU" -> "yu", "P3" -> "ü", "tkn" -> "yi": consonant letters are read with a final "e"). The last vowel of the name picks the
// vowel (a ı -> ı; e i -> i; o u -> u; ö ü -> ü), a name that ends in a vowel takes the buffer "y". A name that ends in a digit
// follows the digit's spoken form (sıfır bir iki üç dört beş altı yedi sekiz dokuz).
inline std::string tr_accusative_suffix(const std::string& name) {
  // code points, trailing blanks and punctuation dropped
  std::vector<uint32_t> cp;
  for (size_t i = 0; i < name.size();) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    uint32_t u = c;
    int n = 1;
    if (c >= 0xF0 && i + 3 < name.size() + 0) { u = ((c & 0x07u) << 18) | ((name[i + 1] & 0x3Fu) << 12) | ((name[i + 2] & 0x3Fu) << 6) | (name[i + 3] & 0x3Fu); n = 4; }
    else if (c >= 0xE0 && i + 2 < name.size() + 0) { u = ((c & 0x0Fu) << 12) | ((name[i + 1] & 0x3Fu) << 6) | (name[i + 2] & 0x3Fu); n = 3; }
    else if (c >= 0xC0 && i + 1 < name.size() + 0) { u = ((c & 0x1Fu) << 6) | (name[i + 1] & 0x3Fu); n = 2; }
    cp.push_back(u);
    i += size_t(n);
  }
  auto is_letter = [](uint32_t u) {
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u >= 0xC0;
  };
  while (!cp.empty() && !is_letter(cp.back())) cp.pop_back();
  // vowel class: 0 = ı, 1 = i, 2 = u, 3 = ü, -1 = not a vowel
  auto vowel = [](uint32_t u) -> int {
    switch (u) {
      case 'a': case 'A': case 0xE2: case 0xC2: case 0x131: case 'I': return 0;   // a â ı I
      case 'e': case 'E': case 'i': case 0x130: case 0xEE: case 0xCE: return 1;   // e i İ î
      case 'o': case 'O': case 'u': case 'U': case 0xFB: case 0xDB: return 2;      // o u û
      case 0xF6: case 0xD6: case 0xFC: case 0xDC: return 3;                        // ö Ö ü Ü
      default: return -1;
    }
  };
  static const char* const kVowel[4] = {"\xC4\xB1", "i", "u", "\xC3\xBC"};   // ı i u ü
  if (cp.empty()) return "i";
  const uint32_t last = cp.back();
  if (last >= '0' && last <= '9') {
    // spoken form of the digit: {vowel class of its last vowel, ends in a vowel}
    static const struct { int v; bool end_vowel; } kDigit[10] = {{0, false}, {1, false}, {1, true}, {3, false}, {3, false},
                                                                 {1, false}, {0, true}, {1, true}, {1, false}, {2, false}};
    const auto& d = kDigit[last - '0'];
    return std::string(d.end_vowel ? "y" : "") + kVowel[d.v];
  }
  int lv = -1;
  for (size_t i = cp.size(); i-- > 0;) {
    lv = vowel(cp[i]);
    if (lv >= 0) break;
  }
  const bool ends_vowel = vowel(last) >= 0;
  if (lv < 0) return "yi";   // no vowel at all (tkn, xyz): the letters are read "te ke ne" ...
  return std::string(ends_vowel ? "y" : "") + kVowel[lv];
}

// Hedef tahtası: the seat's deaths by other players' bombs = the column of kills_on (every killer's kills on this seat)
inline uint32_t karne_killed_by_others(const UiKarne& k, const UiKarneSeat& q) {
  const int s = int(&q - k.seat.data());
  uint32_t sum = 0;
  if (s < 0 || s >= kMaxPlayers) return 0;
  for (int a = 0; a < kMaxPlayers; ++a)
    if (a != s) sum += k.seat[size_t(a)].kills_on[size_t(s)];
  return sum;
}

inline std::vector<KarneRow> karne_rows(const UiKarne& k) {
  std::vector<KarneRow> rows;
  auto lead = [&](KarneRowKind kind, auto get, uint32_t min_value, bool want_max) {
    KarneRow r;
    r.kind = kind;
    bool first = true;
    uint32_t best = 0;
    for (int s = 0; s < kMaxPlayers; ++s) {
      if (!k.seat[size_t(s)].present) continue;
      const uint32_t v = uint32_t(get(k.seat[size_t(s)]));
      if (first || (want_max ? v > best : v < best)) best = v, first = false, r.mask = 0;
      if (v == best) r.mask = uint8_t(r.mask | (1u << s));
    }
    r.value = best;
    r.any = !first && (want_max ? best >= min_value : true);
    if (!r.any) r.mask = 0;
    rows.push_back(r);
  };
  lead(KarneRowKind::Collector, [](const UiKarneSeat& q) { return q.items; }, 1, true);
  lead(KarneRowKind::Streak, [](const UiKarneSeat& q) { return q.streak; }, 2, true);
  lead(KarneRowKind::Kills, [](const UiKarneSeat& q) { return q.kills; }, 1, true);
  rows.push_back(nemesis_row(k));   // [CILA-UI, ruling 161]
  // [KARNE-2] who died by whose bomb: own bomb, others' bombs, kills made from the grave
  lead(KarneRowKind::SelfEnemy, [](const UiKarneSeat& q) { return q.self_kills; }, 1, true);
  lead(KarneRowKind::TargetBoard, [&](const UiKarneSeat& q) { return karne_killed_by_others(k, q); }, 1, true);
  lead(KarneRowKind::GraveShooter, [](const UiKarneSeat& q) { return q.grave_kills; }, 1, true);
  lead(KarneRowKind::KickCombo, [](const UiKarneSeat& q) { return q.kick_kills; }, 1, true);
  lead(KarneRowKind::ThrowCombo, [](const UiKarneSeat& q) { return q.throw_kills; }, 1, true);
  lead(KarneRowKind::ComboMaster, [](const UiKarneSeat& q) { return q.combo_kills; }, 1, true);
  lead(KarneRowKind::Thrower, [](const UiKarneSeat& q) { return q.throws; }, 1, true);                  // [KARNE-2]
  lead(KarneRowKind::BombFactory, [](const UiKarneSeat& q) { return q.bombs_set; }, 1, true);           // [KARNE-2]
  lead(KarneRowKind::MostWalked, [](const UiKarneSeat& q) { return q.steps; }, 1, true);
  lead(KarneRowKind::LeastWalked, [](const UiKarneSeat& q) { return q.steps; }, 0, false);
  // fewest steps: only a row when the seats differ (everybody equal = nobody is "the least")
  {
    KarneRow& r = rows.back();
    if (r.any && karne_mask_count(r.mask) == k.n_players) r.any = false, r.mask = 0;
  }
  // [CILA-UI, ruling 161] Ölüler kulübü: the most time spent dead (at least one second)
  lead(KarneRowKind::DeadClub, [](const UiKarneSeat& q) { return uint32_t(double(q.dead_frames) * 10.0 / kKarneFps + 0.5); }, 10, true);
  // [KARNE-2] Hayatta kalma uzmanı: the most time alive (at least one second); Dokunulmaz: no death at all
  lead(KarneRowKind::Survivor, [](const UiKarneSeat& q) { return uint32_t(double(q.alive_frames) * 10.0 / kKarneFps + 0.5); }, 10, true);
  {
    KarneRow r;
    r.kind = KarneRowKind::Untouchable;
    int present = 0;
    for (int s = 0; s < kMaxPlayers; ++s) {
      if (!k.seat[size_t(s)].present) continue;
      ++present;
      if (k.seat[size_t(s)].deaths == 0) r.mask = uint8_t(r.mask | (1u << s));
    }
    // nobody died: the whole table is untouchable, nobody stands out ("—"); a game without a counted round has no such seat either
    r.any = k.rounds > 0 && r.mask != 0 && karne_mask_count(r.mask) < present;
    if (!r.any) r.mask = 0;
    rows.push_back(r);
  }
  if (k.key_mode) {
    lead(KarneRowKind::KeyCarrier, [](const UiKarneSeat& q) { return uint32_t(double(q.key_frames) * 10.0 / kKarneFps + 0.5); }, 1, true);
    lead(KarneRowKind::KeyGoal, [](const UiKarneSeat& q) { return q.goals; }, 1, true);
    lead(KarneRowKind::KeyThief, [](const UiKarneSeat& q) { return q.key_steals; }, 1, true);
    lead(KarneRowKind::KeyExpert, [](const UiKarneSeat& q) { return q.key_expert; }, 1, true);   // [ANAHTAR-KARNE]
  }
  // [v3.1 B13] the Kumarbaz (was Kâhin): the room's server takes the dead players' bets and some were judged this game; nobody scoring = "—"
  if (k.kahin_on) lead(KarneRowKind::Kumarbaz, [](const UiKarneSeat& q) { return q.kahin_pts; }, 1, true);
  return rows;
}

}  // namespace blt2
