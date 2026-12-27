// app20/app/replay/spiker.cpp -- see spiker.h ([3.7 Z-FILM]).
#include "app/replay/spiker.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/replay/replay_seam.h"
#include "app/replay/server_replays.h"

namespace blt2::replay::spiker {

namespace fs = std::filesystem;
namespace json = app::json;
using hl::Key;
using hl::Kind;
using hl::Prim;

namespace {
uint8_t bit(int q) { return q >= 0 && q < kMaxPlayers ? uint8_t(1u << q) : uint8_t(0); }
int count(uint8_t m) {
  int n = 0;
  for (; m; m = uint8_t(m & (m - 1))) ++n;
  return n;
}
bool style_ok(const std::string& s) {
  return !s.empty() && s.size() <= 32 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; });   // the styles are the server's
}
}  // namespace

// ── the list ───────────────────────────────────────────────────────────────────────────────────────────────────────

std::string Moment::key() const {
  std::string what;
  if (!h.empty()) {
    int low = kMaxPlayers;
    for (const auto& p : h) low = std::min(low, p.second);
    what = "d" + std::to_string(low);
  } else if (x >= 0) {
    what = "x";
  } else if (o > 0) {
    what = "k" + std::to_string(o);
  } else {
    return {};
  }
  return "g" + std::to_string(g) + "r" + std::to_string(r) + what;
}

namespace {

// fact 19: the rounds the moment's own seats had won in this game before this round. Said only when nothing can be missing: the recording begins with the
// match, the game is the key game of single players, and the exits of the log are the card's rounds won, seat for seat
void won(const Match& in, const Key& start, const Moment& m, std::vector<std::pair<int, int>>* f) {
  if (!in.whole || in.round_games.size() != in.round_starts.size()) return;
  const auto round_of = [&](const Key& at) { return size_t(std::upper_bound(in.round_starts.begin(), in.round_starts.end(), at, hl::key_less) - in.round_starts.begin()); };
  const size_t now = round_of(start);
  if (now < 2 || in.round_games[now - 2] != in.round_games[now - 1]) return;   // the game's first round
  const uint32_t game = in.round_games[now - 1];
  const auto card = std::find_if(in.cards.begin(), in.cards.end(), [&](const hl::GameCard& c) { return c.game == game; });
  if (card == in.cards.end() || !card->key_mode || card->teams) return;
  std::array<int, kMaxPlayers> all{}, before{};
  for (const hl::PrimEv& p : in.prims) {
    const size_t r = p.what == Prim::Goal && p.seat >= 0 && p.seat < kMaxPlayers ? round_of(p.at) : 0;
    if (r == 0 || in.round_games[r - 1] != game) continue;
    ++all[size_t(p.seat)];
    before[size_t(p.seat)] += r < now;
  }
  for (int q = 0; q < kMaxPlayers; ++q)
    if (all[size_t(q)] != int(card->seat[size_t(q)].wins)) return;
  uint8_t about = bit(m.x);
  for (const auto& p : m.h) about = uint8_t(about | bit(p.second));
  int said = 0;
  for (int q = 0; q < kMaxPlayers && said < 3; ++q)
    if ((about & bit(q)) && before[size_t(q)] < 100) f->emplace_back(19, 100 * q + before[size_t(q)]), ++said;
}

// What the commentator may say beyond who hit whom (protocol §3). Only what the log or a scene says for certain, the telling ones first
void facts(const Match& in, const hl::Row& row, uint32_t first, Moment* m) {
  std::vector<std::pair<int, int>> f;
  const auto add = [&](int code, int value, int lo, int hi) {
    if (value >= lo && value <= hi) f.emplace_back(code, value);
  };
  // the scenes of its deaths, and the last one of the moment
  const hl::Scene *death = nullptr, *last = nullptr;
  const hl::PrimEv* fallen = nullptr;
  for (const hl::PrimEv& p : in.prims)
    if (p.what == Prim::Death && p.at.epoch == m->epoch && p.at.n >= first && p.at.n <= m->n) {
      fallen = &p;
      break;
    }
  for (const hl::Scene& s : in.scenes) {
    if (s.at.epoch != m->epoch || s.at.n < first || s.at.n > m->n) continue;
    if (fallen && s.at.n == fallen->at.n) death = &s;
    last = &s;
  }
  const auto next = std::upper_bound(in.round_starts.begin(), in.round_starts.end(), Key{m->epoch, m->n}, hl::key_less);
  const Key start = next == in.round_starts.begin() ? Key{m->epoch, 0} : *(next - 1);
  uint8_t dead = 0;   // of the round so far, by the log: the card can count a death a few pictures before the bomber starts to fall
  for (const hl::PrimEv& p : in.prims)
    if (p.what == Prim::Death && p.at.epoch == m->epoch && p.at.n <= m->n && !hl::key_less(p.at, start)) dead = uint8_t(dead | bit(p.seat));
  // ruling 464: how many are left is always said, first (the one who went out is alive too)
  const uint8_t left = last ? uint8_t((last->alive & ~dead) | bit(m->x)) : uint8_t(0);
  if (last) add(8, count(left), 0, 8);
  // what becomes of the round: this exit ends it, something else happens in it later, or nobody is left
  const bool later = std::any_of(in.prims.begin(), in.prims.end(), [&](const hl::PrimEv& p) {
    return p.at.epoch == m->epoch && p.at.n > m->n && (next == in.round_starts.end() || hl::key_less(p.at, *next)) && (p.what == Prim::Death || p.what == Prim::Steal || p.what == Prim::Goal);
  });
  if (m->x >= 0) add(17, 1, 1, 1);
  else if (later) add(17, 0, 0, 0);
  else if (last && left == 0) add(17, 2, 2, 2);
  const auto tiles = [](const hl::Scene& s, int a, int b) {   // counted along the tiles, two seats
    if (a < 0 || b < 0 || a >= kMaxPlayers || b >= kMaxPlayers || s.x[size_t(a)] < 0 || s.x[size_t(b)] < 0) return -1;
    return std::abs(s.x[size_t(a)] - s.x[size_t(b)]) + std::abs(s.y[size_t(a)] - s.y[size_t(b)]);
  };
  const auto to_door = [](const hl::Scene& s, int q) {
    if (q < 0 || q >= kMaxPlayers || s.door_x < 0 || s.x[size_t(q)] < 0) return -1;
    return std::abs(s.x[size_t(q)] - s.door_x) + std::abs(s.y[size_t(q)] - s.door_y);
  };
  for (const hl::Event& e : row.events) {
    if (e.kind == Kind::StealExit || e.kind == Kind::StealExitLast) add(12, int(double(e.last.n - e.first.n) * 10 / hl::kSetsPerSecond + 0.5), 0, 50);
    if (e.kind == Kind::KeyScramble) add(6, e.count, 2, 99);
    if (e.kind == Kind::KickDuel || e.kind == Kind::MixedCombo) add(11, e.count, 2, 99);
    if (e.kind == Kind::LastStanding) add(7, e.seat, 0, 7);
  }
  if (death && !m->h.empty()) {
    const int whom = m->h.front().second, who = m->h.front().first;
    const bool carried = (death->holders & bit(whom)) != 0;
    if (carried) {
      add(14, whom, 0, 7);
      const hl::PrimEv* got = nullptr;   // how it came by the key
      bool taken_again = false;
      for (const hl::PrimEv& p : in.prims) {
        if (p.at.epoch != m->epoch) continue;
        if (p.at.n < fallen->at.n && (p.what == Prim::KeyTake || p.what == Prim::Steal) && p.seat == whom && (!got || p.what == Prim::Steal || got->at.n < p.at.n)) got = &p;
        if (p.what == Prim::KeyTake && p.at.n >= fallen->at.n && p.at.n <= fallen->at.n + hl::sets_of(3.0)) taken_again = true;
      }
      if (got && got->what == Prim::Steal && !hl::key_less(got->at, start)) add(13, whom, 0, 7);
      if (!taken_again && m->x < 0) add(5, 1, 1, 1);
    }
    if (const int d = to_door(*death, whom); d >= 0 && (carried || d <= 3)) add(2, d, 0, 31);
    if (who < kNobody && who != whom) add(1, tiles(*death, who, whom), 0, 31);
  }
  const hl::Scene* stolen = nullptr;   // from whom the key was stolen: the last steal of the moment, one holder before it
  int thief = -1;
  for (const hl::PrimEv& p : in.prims)
    if (p.what == Prim::Steal && p.at.epoch == m->epoch && p.at.n >= first && p.at.n <= m->n) {
      stolen = nullptr, thief = p.seat;
      for (const hl::Scene& s : in.scenes)
        if (s.at.epoch == p.at.epoch && s.at.n == p.at.n) stolen = &s;
    }
  if (stolen && count(stolen->holders) == 1)
    for (int q = 0; q < kMaxPlayers; ++q)
      if (stolen->holders == bit(q) && q != thief) add(18, q, 0, 7);
  // [3.7 Z-ANAHTAR] (ZD2-R1) a key scramble in which nobody dies or leaves: who took the key from whom, else no seat of it is named and nobody can speak.
  // Every thief of the moment once, the last one first (at most three)
  if (m->h.empty() && m->x < 0 && m->o > 0) {
    int said = 0;
    for (auto p = in.prims.rbegin(); p != in.prims.rend() && said < 3; ++p) {
      if (p->what != Prim::Steal || p->at.epoch != m->epoch || p->at.n < first || p->at.n > m->n || p->seat < 0) continue;
      const std::pair<int, int> t{13, int(p->seat)};
      if (std::find(f.begin(), f.end(), t) == f.end()) add(t.first, t.second, 0, 7), ++said;
    }
  }
  won(in, start, *m, &f);
  if (last && last->door_x >= 0) {   // who is at the exit when it is over (not the one who goes through it)
    int at = 0, on = -1, beside = -1;
    for (int q = 0; q < kMaxPlayers; ++q) {
      if (!(last->alive & bit(q)) || (dead & bit(q)) || q == m->x) continue;
      const int d = to_door(*last, q);
      if (d < 0 || d > 1) continue;
      ++at;
      (d == 0 ? on : beside) = q;
    }
    add(3, on, 0, 7);
    if (at >= 2) add(15, at, 2, 8);
    else add(4, beside, 0, 7);
  }
  for (const auto& p : f)   // the same pair once
    if (m->f.size() < kFactsMax && std::find(m->f.begin(), m->f.end(), p) == m->f.end()) m->f.push_back(p);
}

}  // namespace

uint8_t cpus(const Match& in, const hl::Row& row) {
  Key at;
  uint32_t first = UINT32_MAX;
  for (const hl::Event& e : row.events) {
    first = std::min(first, e.first.n);
    if (at.n == 0 || hl::key_less(at, e.last)) at = e.last;
  }
  const hl::Scene* s = nullptr;
  for (const hl::Scene& x : in.scenes)
    if (x.at.epoch == at.epoch && x.at.n >= first && x.at.n <= at.n) s = &x;
  if (s) return s->cpu;
  uint8_t ever = 0, then = 0;
  bool known = false;
  for (const auto& h : in.held) {
    ever = uint8_t(ever | h.second);
    if (!hl::key_less(at, h.first)) then = uint8_t(then | h.second), known = true;
  }
  return known ? uint8_t(ever & ~then) : uint8_t(0);
}

std::vector<Moment> moments(const Match& in) {
  std::vector<Moment> out;
  if (!in.rows || in.round_starts.empty()) return out;
  // recording round -> game and round of the game
  const auto place = [&](int round, int* g, int* r) {
    *g = 1, *r = round;
    if (in.round_games.size() != in.round_starts.size() || size_t(round) > in.round_games.size()) return;
    int game = 1, since = 1;
    for (int i = 2; i <= round; ++i)
      if (in.round_games[size_t(i - 1)] != in.round_games[size_t(i - 2)]) ++game, since = i;
    *g = game, *r = round - since + 1;
  };
  const std::vector<hl::Row>& rows = *in.rows;
  std::map<int, int> scrambles;   // of a round, every row's: a row without a star counts too
  for (size_t i = 0; i < rows.size(); ++i) {
    const hl::Row& row = rows[i];
    int nth = 0;
    for (const hl::Event& e : row.events)
      if (e.kind == Kind::KeyScramble) nth = ++scrambles[row.round];
    if (!row.star || row.events.empty() || row.round < 1 || size_t(row.round) > in.round_starts.size() || row.kinds.empty()) continue;
    Moment m;
    m.row = int(i);
    m.score = row.score;
    place(row.round, &m.g, &m.r);
    m.epoch = row.events.front().last.epoch;
    uint32_t first = UINT32_MAX;
    for (const hl::Event& e : row.events) first = std::min(first, e.first.n), m.n = std::max(m.n, e.last.n);
    const Key start = in.round_starts[size_t(row.round) - 1];
    if (start.epoch == m.epoch && m.n > start.n) m.s = int(std::min(999.0, double(m.n - start.n) / hl::kSetsPerSecond));
    for (Kind k : row.kinds)
      if (m.k.size() < kKindsMax && std::find(m.k.begin(), m.k.end(), int(k)) == m.k.end()) m.k.push_back(int(k));
    for (const hl::PrimEv& p : in.prims) {
      if (p.at.epoch != m.epoch || p.at.n < first || p.at.n > m.n) continue;
      if (p.what == Prim::Goal && p.seat >= 0) m.x = p.seat;
      if (p.what != Prim::Death || p.seat < 0 || m.h.size() >= kHitsMax) continue;
      if (std::any_of(m.h.begin(), m.h.end(), [&](const auto& q) { return q.second == p.seat; })) continue;
      m.h.emplace_back(p.other >= 0 && p.other < kMaxPlayers ? int(p.other) : kNobody, int(p.seat));
    }
    if (std::find(m.k.begin(), m.k.end(), int(Kind::KeyScramble)) != m.k.end() && nth >= 1 && nth <= 9) m.o = nth;
    m.c = cpus(in, row);
    facts(in, row, first, &m);
    if (m.g > 64 || m.r > 99 || m.key().empty()) continue;
    out.push_back(std::move(m));
  }
  std::stable_sort(out.begin(), out.end(), [](const Moment& a, const Moment& b) { return a.g != b.g ? a.g < b.g : a.r != b.r ? a.r < b.r : a.n < b.n; });
  std::vector<std::string> seen;
  out.erase(std::remove_if(out.begin(), out.end(), [&](const Moment& m) {
    const std::string k = m.key();
    if (std::find(seen.begin(), seen.end(), k) != seen.end()) return true;
    seen.push_back(k);
    return false;
  }), out.end());
  while (out.size() > kMomentsMax) out.erase(std::min_element(out.begin(), out.end(), [](const Moment& a, const Moment& b) { return a.score < b.score; }));
  return out;
}

std::string get_line(const std::string& id) { return "{\"SpikerGet\":{\"id\":\"" + id + "\"}}"; }

std::string write_line(const std::string& id, const std::vector<Moment>& v) {
  std::string s = "{\"SpikerWrite\":{\"id\":\"" + id + "\",\"v\":" + std::to_string(kListVersion) + ",\"m\":[";
  const auto pairs = [](const std::vector<std::pair<int, int>>& p) {
    std::string t = "[";
    for (size_t i = 0; i < p.size(); ++i) t += (i ? ",[" : "[") + std::to_string(p[i].first) + "," + std::to_string(p[i].second) + "]";
    return t + "]";
  };
  for (size_t i = 0; i < v.size(); ++i) {
    const Moment& m = v[i];
    s += std::string(i ? "," : "") + "{\"g\":" + std::to_string(m.g) + ",\"r\":" + std::to_string(m.r) + ",\"n\":" + std::to_string(m.n) + ",\"s\":" + std::to_string(m.s) + ",\"k\":[";
    for (size_t j = 0; j < m.k.size(); ++j) s += (j ? "," : "") + std::to_string(m.k[j]);
    s += "]";
    if (!m.h.empty()) s += ",\"h\":" + pairs(m.h);
    if (m.x >= 0) s += ",\"x\":" + std::to_string(m.x);
    if (m.o > 0) s += ",\"o\":" + std::to_string(m.o);
    if (m.c != 0) s += ",\"c\":" + std::to_string(int(m.c));
    if (!m.f.empty()) s += ",\"f\":" + pairs(m.f);
    s += "}";
  }
  s += "]}}";
  return s.size() <= kRequestMax ? s : std::string();
}

// ── the answers ────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {

// strict UTF-8 -> code points; false: not UTF-8
bool code_points(const std::string& s, std::vector<uint32_t>* out) {
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    const int n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
    if (n == 0 || i + size_t(n) > s.size()) return false;
    uint32_t u = n == 1 ? c : c & (0xFFu >> (n + 1));
    for (int k = 1; k < n; ++k) {
      const uint8_t d = uint8_t(s[i + size_t(k)]);
      if ((d & 0xC0) != 0x80) return false;
      u = (u << 6) | (d & 0x3F);
    }
    if ((n == 3 && (u < 0x800 || (u >= 0xD800 && u < 0xE000))) || (n == 4 && (u < 0x10000 || u > 0x10FFFF))) return false;
    out->push_back(u);
    i += size_t(n);
  }
  return true;
}
bool in(uint32_t u, uint32_t a, uint32_t b) { return u >= a && u <= b; }
// event_store::is_dropped
bool dropped(uint32_t u) {
  return u < 0x20 || in(u, 0x7F, 0x9F) || u == 0xAD || u == 0x061C || u == 0x180E || in(u, 0x200B, 0x200F) || in(u, 0x2028, 0x202E) || in(u, 0x2060, 0x206F) || u == 0xFEFF ||
         in(u, 0xFFF9, 0xFFFB) || in(u, 0xE0000, 0xE007F);
}
bool ascii_letter(uint32_t u) { return in(u, 'a', 'z') || in(u, 'A', 'Z'); }
bool digit(uint32_t u) { return in(u, '0', '9'); }
bool latin(uint32_t u) { return in(u, 0xC0, 0x24F) && u != 0xD7 && u != 0xF7; }
// a letter: a Latin one, or any character outside the plain punctuation (it can only come from a name)
bool letter(uint32_t u) { return ascii_letter(u) || latin(u) || (u > 0x24F && !in(u, 0x2000, 0x2BFF) && !in(u, 0x3000, 0x3004) && !in(u, 0x1F000, 0x1FAFF)); }
bool plain(uint32_t u) {
  if (ascii_letter(u) || digit(u) || latin(u)) return true;
  if (u < 0x80) return u != 0 && std::strchr(" .,!?:;'\"()-+/%&", int(u)) != nullptr;
  for (uint32_t x : {0xABu, 0xBBu, 0x2013u, 0x2014u, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2026u})
    if (u == x) return true;
  return false;
}

bool read_lines(const json::Value* items, const std::vector<std::string>* names, std::vector<Line>* out) {
  if (!items || !items->is_array() || items->items().size() > kMomentsMax) return false;
  for (const json::Value& it : items->items()) {
    const json::Value *k = it.find("k"), *tr = it.find("tr"), *en = it.find("en");
    if (!k || !tr || !en || !k->is_string() || !tr->is_string() || !en->is_string() || !key_ok(k->as_string())) return false;
    Line l{k->as_string(), tr->as_string(), en->as_string()};
    if (const json::Value* s = it.find("s"); s && s->is_int() && s->as_int() >= 0 && s->as_int() < kMaxPlayers) l.s = int(s->as_int());   // [3.7 Z-ANAHTAR] a wrong one costs only the name
    if (names && (!text_ok(l.tr, *names) || !text_ok(l.en, *names))) continue;   // that line is left out, the others stay
    if (std::any_of(out->begin(), out->end(), [&](const Line& o) { return o.k == l.k; })) continue;
    out->push_back(std::move(l));
  }
  return true;
}

}  // namespace

bool key_ok(const std::string& k) {
  size_t i = 0;
  const auto number = [&](int max) {
    const size_t from = i;
    int v = 0;
    while (i < k.size() && k[i] >= '0' && k[i] <= '9' && i - from < 3) v = v * 10 + (k[i++] - '0');
    return i > from && k[from] != '0' && v <= max;
  };
  if (k.size() > 12 || k.empty() || k[i++] != 'g' || !number(64) || i >= k.size() || k[i++] != 'r' || !number(99) || i >= k.size()) return false;
  const char what = k[i++];
  if (what == 'x') return i == k.size();
  if (i + 1 != k.size()) return false;
  return what == 'd' ? k[i] >= '0' && k[i] <= '7' : what == 'k' && k[i] >= '1' && k[i] <= '9';
}

bool text_ok(const std::string& s, const std::vector<std::string>& names) {
  std::vector<uint32_t> v, of_names;
  if (!code_points(s, &v) || v.empty() || v.size() > kTextMax || v.front() == ' ' || v.back() == ' ' || std::none_of(v.begin(), v.end(), letter)) return false;
  for (const std::string& n : names) code_points(n, &of_names);
  for (uint32_t u : v)
    if (dropped(u) || !(plain(u) || std::find(of_names.begin(), of_names.end(), u) != of_names.end())) return false;
  std::string low = s;
  for (char& c : low) c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
  if (low.find("//") != std::string::npos || low.find("www.") != std::string::npos) return false;
  for (size_t i = 1; i + 2 < v.size(); ++i)
    if (v[i] == '.' && (letter(v[i - 1]) || digit(v[i - 1])) && ascii_letter(v[i + 1]) && ascii_letter(v[i + 2])) return false;
  const auto word = [&](size_t i) { return i < v.size() && (letter(v[i]) || digit(v[i])); };
  for (size_t i = 0; i + 1 < v.size(); ++i) {   // the prompt's own code of a seat, alone
    if ((v[i] != 'P' && v[i] != 'B') || !in(v[i + 1], '1', '8') || word(i + 2) || (i > 0 && word(i - 1))) continue;
    const std::string code{char(v[i]), char(v[i + 1])};
    if (std::none_of(names.begin(), names.end(), [&](const std::string& n) { return n.find(code) != std::string::npos; })) return false;
  }
  return true;
}

Answer parse_answer(const std::string& line, const std::string& id, const std::vector<std::string>& names) {
  Answer a;
  json::Value v;
  if (line.size() > (64u << 10) || !json::parse(line, v, nullptr) || !v.is_object()) return a;
  const auto of_match = [&](const json::Value& b) {
    const json::Value* i = b.find("id");
    return i && i->is_string() && i->as_string() == id;
  };
  if (const json::Value* b = v.find("SpikerLines"); b && b->is_object()) {
    const json::Value* style = b->find("style");
    if (!of_match(*b) || !read_lines(b->find("lines"), &names, &a.lines.lines)) return Answer{};
    a.lines.id = id;
    if (style && style->is_string() && style_ok(style->as_string())) a.lines.style = style->as_string();
    a.kind = Answer::Kind::Lines;
  } else if (const json::Value* st = v.find("SpikerState"); st && st->is_object()) {
    if (!of_match(*st)) return a;
    const std::string s = (*st)["state"].str_or("");
    a.kind = s == "none" ? Answer::Kind::None : s == "writing" ? Answer::Kind::Writing : Answer::Kind::Failed;   // an unknown state: failed (§2)
    a.wait_ms = int(std::clamp<int64_t>((*st)["wait_ms"].as_int(2000), 500, 10000));
  } else if (const json::Value* e = v.find("Error"); e && e->is_object()) {
    a.code = (*e)["code"].str_or("");
    a.kind = a.code == "SPIKER_NOT_FOUND" ? Answer::Kind::NotFound : Answer::Kind::Refused;
  }
  return a;
}

// ── the store ──────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {
constexpr const char* kFormat = "blt2-spiker 1";
constexpr std::uintmax_t kFileMax = 64u << 10;
bool read_whole(const fs::path& p, std::string* out) {
  std::error_code ec;
  const auto n = fs::file_size(p, ec);
  if (ec || n == 0 || n > kFileMax) return false;
  std::ifstream f(p, std::ios::binary);
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return bool(f) || f.eof();
}
}  // namespace

std::string path_of(const std::string& dir, const std::string& content) {
  if (dir.empty() || !app::srep::id_valid(content)) return {};
  return (fs::u8path(dir) / fs::u8path(content + ".json")).u8string();
}

bool save(const std::string& dir, const std::string& content, uint64_t replay_size, const Lines& l, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string p = path_of(dir, content);
  if (p.empty()) {
    *why = "bad content id";
    return false;
  }
  json::Value v = json::Value::object(), items = json::Value::array();
  for (const Line& x : l.lines) {
    json::Value o = json::Value::object();
    o.set("k", x.k);
    if (x.s >= 0) o.set("s", x.s);   // [3.7 Z-ANAHTAR]
    o.set("tr", x.tr);
    o.set("en", x.en);
    items.push(std::move(o));
  }
  v.set("format", kFormat);
  v.set("replay_size", int64_t(replay_size));
  v.set("id", l.id);
  v.set("style", l.style);
  v.set("lines", std::move(items));
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  const fs::path tmp = fs::u8path(p + ".tmp");
  bool good = false;
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (f) f << json::dump(v) << "\n";
    f.flush();
    good = bool(f);
  }
  if (good) fs::rename(tmp, fs::u8path(p), ec);
  if (good && !ec) return true;
  fs::remove(tmp, ec);
  *why = "write failed";
  return false;
}

bool read_file(const std::string& path, Lines* l, std::string* why) {
  std::string text, w;
  if (!why) why = &w;
  json::Value v;
  if (!read_whole(fs::u8path(path), &text) || !json::parse(text, v, why) || !v.is_object()) {
    if (why->empty()) *why = "unreadable";
    return false;
  }
  Lines o;
  if (!read_lines(v.find("lines"), nullptr, &o.lines)) {
    *why = "the lines";
    return false;
  }
  o.id = v["id"].str_or("");
  o.style = v["style"].str_or("");
  *l = std::move(o);
  return true;
}

bool load(const std::string& dir, const std::string& content, uint64_t replay_size, Lines* l) {
  const std::string p = path_of(dir, content);
  std::string text;
  json::Value v;
  if (p.empty() || !read_whole(fs::u8path(p), &text) || !json::parse(text, v, nullptr) || !v.is_object()) return false;
  if (v["format"].str_or("") != kFormat || v["replay_size"].as_int(-1) != int64_t(replay_size)) return false;
  return read_file(p, l, nullptr);
}

bool drop(const std::string& dir, const std::string& content) {
  std::error_code ec;
  const std::string p = path_of(dir, content);
  return !p.empty() && fs::remove(fs::u8path(p), ec);
}

int prune(const std::string& dir, const std::vector<uint64_t>& replay_sizes) {
  int n = 0;
  std::error_code ec;
  std::vector<fs::path> gone;
  if (dir.empty()) return 0;
  for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    const bool tmp = name.size() == 64 + 9 && name.compare(64, 9, ".json.tmp") == 0;
    if ((!tmp && (name.size() != 64 + 5 || name.compare(64, 5, ".json") != 0)) || !app::srep::id_valid(name.substr(0, 64))) continue;   // not ours
    std::string text;
    json::Value v;
    const bool good = !tmp && read_whole(it->path(), &text) && json::parse(text, v, nullptr) && v.is_object();
    const int64_t size = good ? v["replay_size"].as_int(-1) : -1;
    if (size < 0 || std::find(replay_sizes.begin(), replay_sizes.end(), uint64_t(size)) == replay_sizes.end()) gone.push_back(it->path());
  }
  for (const fs::path& p : gone) n += fs::remove(p, ec) ? 1 : 0;
  return n;
}

// ── the match id of a device recording ─────────────────────────────────────────────────────────────────────────────

namespace {

// net/blt2-net/src/replay_store.rs: the setup block and the id's window
constexpr size_t kSetupBytes = 0x128, kSetupEntry = 0x24, kSetupName = 0x02, kNameUnits = 11;
constexpr size_t kMembers = 0x120, kRule = 0x122, kSeedOff = 0x124;
constexpr uint32_t kWindowTo = 664;

std::vector<uint8_t> utf16(const std::string& name, size_t units) {
  std::vector<uint32_t> cps;
  std::vector<uint8_t> b;
  if (!code_points(name, &cps)) return b;
  for (uint32_t u : cps) {
    if (u > 0xFFFF || b.size() >= units * 2) break;
    b.push_back(uint8_t(u)), b.push_back(uint8_t(u >> 8));
  }
  return b;
}

// the setup blocks still in the console's memory: eight name entries where exactly the members have a name
void find_blocks(const std::vector<uint8_t>& st, const std::vector<std::string>& names, std::vector<std::array<uint8_t, 7>>* out) {
  for (const std::string& name : names) {
    const std::vector<uint8_t> pat = utf16(name, kNameUnits - 1);
    if (pat.size() < 2) continue;
    for (auto it = st.begin(); (it = std::search(it, st.end(), pat.begin(), pat.end())) != st.end(); ++it) {
      const size_t at = size_t(it - st.begin());
      for (size_t aid = 0; aid < size_t(kMaxPlayers); ++aid) {
        const size_t back = kSetupName + kSetupEntry * aid;
        if (at < back || at - back + kSetupBytes > st.size()) continue;
        const uint8_t* b = st.data() + (at - back);
        const uint8_t members = b[kMembers];
        if (!(members & 1u) || !(members & bit(int(aid))) || count(members) < 2) continue;
        bool good = true;
        for (size_t a = 0; a < size_t(kMaxPlayers) && good; ++a) {
          const uint8_t* n = b + kSetupEntry * a + kSetupName;
          good = (n[0] | n[1]) != 0 ? (members & bit(int(a))) != 0 : (members & bit(int(a))) == 0;
        }
        if (!good) continue;
        std::array<uint8_t, 7> k{{members, b[kRule], b[kRule + 1], b[kSeedOff], b[kSeedOff + 1], b[kSeedOff + 2], b[kSeedOff + 3]}};
        if (std::find(out->begin(), out->end(), k) == out->end() && out->size() < 4) out->push_back(k);
      }
    }
    if (!out->empty()) return;
  }
}

}  // namespace

MatchIds match_ids(const std::string& replay_path) {
  MatchIds r;
  Reader rd;
  if (!rd.open(replay_path) || rd.header().room_kind == "single" || rd.seeds().empty()) return r;
  const uint32_t epoch = rd.seeds().front().ds_epoch;
  const auto put16 = [](std::string& s, uint32_t v) { s += char(v & 0xFF), s += char((v >> 8) & 0xFF); };
  const auto put32 = [&](std::string& s, uint32_t v) { put16(s, v), put16(s, v >> 16); };
  std::string window;   // the sets as splr::Set::canonical writes them
  uint32_t due = kWindowFrom;
  ReplayTick t;
  for (bool more = rd.seek(epoch, kWindowFrom); more && due < kWindowTo; ) {
    if (!rd.next(&t) || t.ds_epoch != epoch || t.n != due) return r;   // a later start, a hole or a short match: no id
    put32(window, t.ds_epoch), put32(window, t.n), put16(window, t.recv_bitmap), put16(window, t.data_len);
    window.append(t.data.begin(), t.data.end());
    ++due;
  }
  if (due != kWindowTo) return r;
  std::vector<SeedBlob> blobs;
  if (!rd.load_seed(0, &blobs)) return r;
  std::vector<std::string> names;
  for (const ReplayPlayer& p : rd.header().players) names.push_back(p.name);
  for (const SeatEntry& s : rd.seats()) names.push_back(s.name);
  std::stable_sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });   // the rarest text first
  std::vector<std::array<uint8_t, 7>> blocks;
  for (const SeedBlob& b : blobs)
    if (b.tag == "melonds_state") find_blocks(b.bytes, names, &blocks);
  const app::lchan::Key32 w = app::lchan::sha256(window);
  for (const auto& b : blocks) {
    std::string s = "blt2-match 1";
    put32(s, epoch);
    s.append(b.begin(), b.end());
    s.append(w.begin(), w.end());
    const app::lchan::Key32 h = app::lchan::sha256(s);
    r.ids.push_back(app::lchan::hex(h.data(), h.size()));
  }
  r.epoch = epoch;
  return r;
}

// ── the hand-over ──────────────────────────────────────────────────────────────────────────────────────────────────

void Box::settle(std::vector<Line> l) {
  {
    std::lock_guard<std::mutex> g(mu_);
    if (done_) return;
    done_ = true;
    for (Line& x : l) lines_.emplace(x.k, x);
  }
  cv_.notify_all();
}

bool Box::settled() const {
  std::lock_guard<std::mutex> g(mu_);
  return done_ || Clock::now() >= until_;
}

bool Box::late() const {
  std::lock_guard<std::mutex> g(mu_);
  return late_;
}

const std::map<std::string, Line>& Box::take(const std::atomic<bool>& cancel) {
  std::unique_lock<std::mutex> g(mu_);
  if (taken_) return lines_;
  while (!done_ && !cancel.load() && Clock::now() < until_) {
    waiting_.store(true);
    cv_.wait_for(g, std::chrono::milliseconds(100));   // short: the job must hear a cancel
  }
  waiting_.store(false);
  if (!done_ && !cancel.load()) late_ = true;
  done_ = taken_ = true;   // from here on the film keeps what it has: lines that come later are the next film's
  return lines_;
}

}  // namespace blt2::replay::spiker
