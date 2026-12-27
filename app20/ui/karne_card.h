// app20/ui/karne_card.h -- [3.6 D-KARNE] the Oyun Karnesi's rows and the "Kim kimi patlattı?" matrix of a tally as one JSON object.
// Plain C++17, std only, no ImGui: the session's `karne_card` debug command (session/emu_session.cpp) prints it for the gates and for
// tools/b5r_karne.py (a stored server replay played headless), and app_tests checks it. It is built with the very functions the
// overlay draws from (ui/karne_rows.h karne_rows, ui/olum_matris.h matris_build), so two stations whose tallies are equal print the
// same bytes, and so does the replay of the match. Per seat numbers only: no names (a recording's names stay out of reports).
// The Kumarbaz row is not in it: the bets are the UI's (ui/bahis.h); the session's tally has kahin_on == false.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "ui/karne_rows.h"
#include "ui/olum_matris.h"
#include "ui/ui_input.h"

namespace blt2 {

inline const char* karne_row_kind_name(KarneRowKind k) {
  switch (k) {
    case KarneRowKind::Collector: return "collector";
    case KarneRowKind::Streak: return "streak";
    case KarneRowKind::Kills: return "kills";
    case KarneRowKind::KickCombo: return "kick_combo";
    case KarneRowKind::ThrowCombo: return "throw_combo";
    case KarneRowKind::ComboMaster: return "combo_master";
    case KarneRowKind::MostWalked: return "most_walked";
    case KarneRowKind::LeastWalked: return "least_walked";
    case KarneRowKind::KeyCarrier: return "key_carrier";
    case KarneRowKind::KeyGoal: return "key_goal";
    case KarneRowKind::KeyThief: return "key_thief";
    case KarneRowKind::Nemesis: return "nemesis";
    case KarneRowKind::DeadClub: return "dead_club";
    case KarneRowKind::Kumarbaz: return "kumarbaz";
    case KarneRowKind::SelfEnemy: return "self_enemy";
    case KarneRowKind::Survivor: return "survivor";
    case KarneRowKind::BombFactory: return "bomb_factory";
    case KarneRowKind::TargetBoard: return "target_board";
    case KarneRowKind::Untouchable: return "untouchable";
    case KarneRowKind::Thrower: return "thrower";
    case KarneRowKind::GraveShooter: return "grave_shooter";
    case KarneRowKind::KeyExpert: return "key_expert";
  }
  return "?";
}

// {"game":G,"live":B,"show":B,"rounds":R,"n":N,"key_mode":B,"present":[8],"rows":[{"row":NAME,"any":B,"value":V,"mask":M,"victim":[8]}...],
//  "matris":{"n":N,"cell":[[n]x n],"other":[n],"kills":[n],"died":[n],"leader":L,"top":A,"feud":A,"self":A}} with A = {"any","who","whom","value","others"}
inline std::string karne_card_json(const UiKarne& k) {
  std::string o;
  auto b = [](bool v) { return v ? "true" : "false"; };
  auto num = [&](long long v) { o += std::to_string(v); };
  auto list = [&](auto get, int n) {
    o += "[";
    for (int i = 0; i < n; ++i) {
      if (i) o += ",";
      num(get(i));
    }
    o += "]";
  };
  o += "{\"game\":";
  num(k.game);
  o += ",\"live\":";
  o += b(k.live);
  o += ",\"show\":";
  o += b(k.show);
  o += ",\"rounds\":";
  num(k.rounds);
  o += ",\"n\":";
  num(k.n_players);
  o += ",\"key_mode\":";
  o += b(k.key_mode);
  o += ",\"present\":";
  list([&](int s) { return k.seat[size_t(s)].present ? 1 : 0; }, kMaxPlayers);
  o += ",\"rows\":[";
  const std::vector<KarneRow> rows = karne_rows(k);
  for (size_t i = 0; i < rows.size(); ++i) {
    const KarneRow& r = rows[i];
    if (i) o += ",";
    o += "{\"row\":\"";
    o += karne_row_kind_name(r.kind);
    o += "\",\"any\":";
    o += b(r.any);
    o += ",\"value\":";
    num(r.value);
    o += ",\"mask\":";
    num(r.mask);
    if (r.kind == KarneRowKind::Nemesis) {
      o += ",\"victim\":";
      list([&](int s) { return r.victim[size_t(s)]; }, kMaxPlayers);
    }
    o += "}";
  }
  o += "],\"matris\":";
  const MatrisView m = matris_build(k);
  const int n = std::max(0, std::min(m.n, kMaxPlayers));
  o += "{\"n\":";
  num(n);
  o += ",\"cell\":[";
  for (int a = 0; a < n; ++a) {
    if (a) o += ",";
    list([&](int v) { return m.cell[size_t(a)][size_t(v)]; }, n);
  }
  o += "],\"other\":";
  list([&](int v) { return m.other[size_t(v)]; }, n);
  o += ",\"kills\":";
  list([&](int v) { return m.kills[size_t(v)]; }, n);
  o += ",\"died\":";
  list([&](int v) { return m.died[size_t(v)]; }, n);
  o += ",\"leader\":";
  num(m.leader);
  auto award = [&](const char* name, const MatrisAward& a) {
    o += ",\"";
    o += name;
    o += "\":{\"any\":";
    o += b(a.any);
    o += ",\"who\":";
    num(a.who);
    o += ",\"whom\":";
    num(a.whom);
    o += ",\"value\":";
    num(a.value);
    o += ",\"others\":";
    num(a.others);
    o += "}";
  };
  award("top", m.top);
  award("feud", m.feud);
  award("self", m.self);
  o += "}}";
  return o;
}

}  // namespace blt2
