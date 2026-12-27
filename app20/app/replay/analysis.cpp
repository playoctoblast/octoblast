// app20/app/replay/analysis.cpp -- see analysis.h ([3.7 P-ANALIZ]).
#include "app/replay/analysis.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

#include "app/lobby_chan.h"   // sha256

namespace fs = std::filesystem;

namespace blt2::replay::hl {

namespace {

int pop8(uint8_t m) {
  int c = 0;
  for (; m; m = uint8_t(m & (m - 1))) ++c;
  return c;
}
bool mark_less(const TalkMark& a, const TalkMark& b) { return a.ds_epoch != b.ds_epoch ? a.ds_epoch < b.ds_epoch : a.n < b.n; }

}  // namespace

// ── talk around an event ──────────────────────────────────────────────────────────────────────────────────────────

TalkAround talk_around(const std::vector<TalkMark>& marks, const Key& first, const Key& last) {
  TalkAround out;
  if (marks.empty()) return out;
  const uint32_t e = first.epoch;
  const uint32_t a = first.n > kStarLead ? first.n - kStarLead : 0u;
  const uint32_t lastn = last.epoch == e && last.n > first.n ? last.n : first.n;
  const uint32_t b = lastn + kStarTail;   // exclusive
  // the marker in force at `a`: the last one of the epoch at or before it (else the epoch's first one inside the window)
  TalkMark probe;
  probe.ds_epoch = e;
  probe.n = a;
  auto it = std::upper_bound(marks.begin(), marks.end(), probe, mark_less);
  if (it != marks.begin() && std::prev(it)->ds_epoch == e) --it;
  uint32_t seat_sets[kMaxPlayers] = {};
  for (; it != marks.end() && it->ds_epoch == e && it->n < b; ++it) {
    const auto nx = std::next(it);
    const uint32_t stop = (nx != marks.end() && nx->ds_epoch == e) ? nx->n : it->n + kTalkSmooth;   // the epoch's last mask fades
    const uint32_t s0 = std::max(it->n, a), s1 = std::min(stop, b);
    if (s1 <= s0 || it->mask == 0) continue;
    const uint32_t len = s1 - s0;
    for (int s = 0; s < kMaxPlayers; ++s)
      if ((it->mask >> s) & 1u) seat_sets[s] += len;
    if (pop8(it->mask) >= 2) out.overlap += len;
  }
  for (int s = 0; s < kMaxPlayers; ++s)
    if (seat_sets[s] >= kTalkerMin) out.talkers = uint8_t(out.talkers | (1u << s));
  out.big = out.overlap >= kStarOverlap && pop8(out.talkers) >= kBigTalkers;
  return out;
}

std::vector<Clip> rank_events(const std::vector<Event>& events, const std::vector<TalkMark>& marks, size_t cap) {
  auto back = [](const Key& k, uint32_t d) { return Key{k.epoch, k.n > d ? k.n - d : 0u}; };
  auto fwd = [](const Key& k, uint32_t d) { return Key{k.epoch, k.n + d}; };
  std::vector<size_t> order(events.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return key_less(events[x].first, events[y].first); });
  // one clip per event, merged while they overlap and the merged clip stays within kClipMax (rank()'s rule)
  std::vector<Clip> m;
  for (size_t e : order) {
    const Event& x = events[e];
    const Key s = back(x.first, kEventLead), t = fwd(x.last, kClipTail);
    if (!m.empty() && m.back().game == x.game && m.back().round == x.round && m.back().end.epoch == s.epoch && !key_less(m.back().end, s) &&
        (key_less(m.back().end, t) ? t.n : m.back().end.n) - m.back().start.n <= kClipMax) {
      Clip& c = m.back();
      if (key_less(c.end, t)) c.end = t;
      c.events.push_back(int(e));
      c.event_score += x.score;
      c.seats = uint8_t(c.seats | x.seats);
      continue;
    }
    Clip c;
    c.start = s;
    c.end = t;
    c.events.push_back(int(e));
    c.event_score = x.score;
    c.seats = x.seats;
    c.game = x.game;
    c.round = x.round;
    m.push_back(std::move(c));
  }
  for (Clip& c : m) {
    Key f = events[size_t(c.events.front())].first, l = events[size_t(c.events.front())].last;
    for (int e : c.events) {
      if (key_less(events[size_t(e)].first, f)) f = events[size_t(e)].first;
      if (key_less(l, events[size_t(e)].last)) l = events[size_t(e)].last;
      const auto kd = std::find(c.kinds.begin(), c.kinds.end(), events[size_t(e)].kind);
      if (kd == c.kinds.end()) {
        c.kinds.push_back(events[size_t(e)].kind);
        c.counts.push_back(events[size_t(e)].count);
      } else {
        int& n = c.counts[size_t(kd - c.kinds.begin())];
        n = std::max(n, events[size_t(e)].count);
      }
      // [3.7 P-ANLAR] a big event has its star; talk around a starless one gives it one
      const bool big = talk_around(marks, events[size_t(e)].first, events[size_t(e)].last).big;
      c.talk = c.talk || big;
      c.star = c.star || big || kind_starred(events[size_t(e)].kind);
    }
    const TalkAround ta = talk_around(marks, f, l);
    c.talkers = ta.talkers;
    c.overlap = ta.overlap;
    c.score = c.event_score;
  }
  if (m.size() > cap) {   // too many: the starless ones of the lowest score go first
    std::stable_sort(m.begin(), m.end(), [](const Clip& a, const Clip& b) { return a.star != b.star ? a.star : a.score > b.score; });
    m.resize(cap);
  }
  // [3.7 P-ANLAR] the match's order (round, then time: a round's keys all come before the next one's); the star is only a mark
  std::stable_sort(m.begin(), m.end(), [&](const Clip& a, const Clip& b) {
    return key_less(events[size_t(a.events.front())].first, events[size_t(b.events.front())].first);
  });
  for (size_t r = 0; r < m.size(); ++r) m[r].rank = int(r + 1);
  return m;
}

namespace {
using session::ram_view::ExitField;
constexpr int8_t kFar = 100;   // no way there, or no history
// every tile's way to the exit, in tiles
std::array<int8_t, ExitField::kColumns * ExitField::kRows> ways(const ExitField& f) {
  constexpr int w = ExitField::kColumns, h = ExitField::kRows;
  std::array<int8_t, w * h> d;
  d.fill(kFar);
  if (!f.map) {
    for (int i = 0; i < w * h; ++i) d[size_t(i)] = int8_t(std::abs(i % w - f.column) + std::abs(i / w - f.row));
    return d;
  }
  if (f.covered()) return d;
  std::array<int, w * h> queue;
  int head = 0, tail = 0;
  queue[size_t(tail++)] = f.row * w + f.column;
  d[size_t(queue[0])] = 0;
  while (head < tail) {
    const int i = queue[size_t(head++)], x = i % w, y = i / w;
    const int8_t next = int8_t(std::min<int>(kFar, d[size_t(i)] + 1));
    for (const auto& [a, b] : {std::pair{x - 1, y}, std::pair{x + 1, y}, std::pair{x, y - 1}, std::pair{x, y + 1}}) {
      if (a < 0 || a >= w || b < 0 || b >= h || f.solid[b * w + a] || d[size_t(b * w + a)] <= next) continue;
      d[size_t(b * w + a)] = next;
      queue[size_t(tail++)] = b * w + a;
    }
  }
  return d;
}
}  // namespace

uint8_t DoorWatch::update(const UiKarne& k, const UiRamSnapshot& ram, const ExitField& field) {
  const int column = field.column, row = field.row;
  victim = -1;
  if (!k.round_open || !k.key_mode || !ram.valid || ram.n_players < 2 || ram.n_players > kMaxPlayers ||
      column < 0 || column >= 15 || row < 0 || row >= 21) {
    samples = holders = 0;
    return 0;
  }
  const uint32_t now = k.round_tick;
  if (game != k.game || round != k.round_key || column != gate_x || row != gate_y || now < tick || now-tick > 1) {
    samples = holders = 0;
  } else if (samples && now == tick) return 0;
  game = k.game;
  round = k.round_key;
  gate_x = column;
  gate_y = row;
  tick = now;
  // Stacked DS centres (16,32)..(240,352).
  const auto way = ways(field);
  auto range = [&](const UiRamSlot& p) {
    const int x = (p.x+8)/16-1, y = (p.y+8)/16-2;
    return p.valid && p.visible && x>=0 && x<15 && y>=0 && y<21
        ? int(way[size_t(y*ExitField::kColumns+x)]) : -1;
  };
  uint8_t found = 0;
  // Read the previous 60 ticks BEFORE replacing the oldest. Include team mates
  // and players dying simultaneously. The key byte clears on entry into dying.
  for (int i = 0; i < ram.n_players; ++i) {
    const auto& p = ram.slot[i];
    if (!p.dying || !(holders & (1u<<i))) continue;
    victim = i;
    tiles = range(p);
    nearest = kFar;
    other = -1;
    for (unsigned t = 0; t < std::min(samples,second); ++t)
      for (int j = 0; j < ram.n_players; ++j)
        if (j != i && distance[t][j] < nearest) {
          nearest = distance[t][j];
          other = j;
        }
    ++carriers;
    if (tiles < 0 || tiles > kDoorReach) continue;
    ++reached;
    if (samples >= second && nearest >= kDoorReach) {
      ++alone;
      found |= uint8_t(1u<<i);
    }
  }
  auto& slot = distance[samples++ % second];
  slot.fill(kFar);
  for (int i = 0; i < ram.n_players; ++i) {
    const auto& p = ram.slot[i];
    if (!p.valid || p.alive) slot[i] = int8_t(range(p));
  }
  holders = k.key_holders;
  return found;
}

bool SceneWatch::update(const UiKarne& k, const UiRamSnapshot& ram, const session::ram_view::ExitField& field, const Key& at, Scene* out) {   // [3.7 Z-FILM]
  constexpr uint8_t kReads = 30;
  uint32_t counts = 0;
  for (const UiKarneSeat& s : k.seat) counts += uint32_t(s.deaths) + s.goals + s.key_steals;
  const bool same = have_ && game_ == k.game && counts >= counts_;
  if (!same) holders_ = 0;
  const bool now = same && counts > counts_;
  have_ = true;
  game_ = k.game;
  counts_ = counts;
  if (ram.valid)
    for (int q = 0; q < kMaxPlayers; ++q) {
      const UiRamSlot& p = ram.slot[size_t(q)];
      const uint8_t bit = uint8_t(1u << q);
      const bool cpu = q < ram.n_players && p.valid && p.kind == RamKind::Cpu;
      if (cpu == ((cpu_ & bit) != 0)) kind_run_[size_t(q)] = 0;
      else if (++kind_run_[size_t(q)] >= kReads) cpu_ = uint8_t(cpu_ ^ bit), kind_run_[size_t(q)] = 0;
    }
  if (now) {
    Scene s;
    s.at = at;
    s.cpu = cpu_;
    s.holders = holders_;
    if (ram.valid) {
      if (k.key_mode && field.map && !field.covered() && field.column >= 0 && field.column < 15 && field.row >= 0 && field.row < 21)
        s.door_x = int8_t(field.column), s.door_y = int8_t(field.row);
      for (int q = 0; q < std::min(ram.n_players, int(kMaxPlayers)); ++q) {
        const UiRamSlot& p = ram.slot[size_t(q)];
        const int x = (p.x + 8) / 16 - 1, y = (p.y + 8) / 16 - 2;   // as DoorWatch
        if (p.valid && p.alive && !p.dying) s.alive = uint8_t(s.alive | (1u << q));
        if (!p.valid || !p.visible || x < 0 || x >= 15 || y < 0 || y >= 21) continue;
        s.x[size_t(q)] = int8_t(x), s.y[size_t(q)] = int8_t(y);
      }
    }
    *out = s;
  }
  holders_ = k.round_open ? k.key_holders : uint8_t(0);
  return now;
}

std::vector<PrimEv> with_doors(const std::vector<PrimEv>& log, const std::vector<PrimEv>& doors) {
  std::vector<std::vector<int8_t>> after(log.size());
  for (const PrimEv& d : doors) {
    size_t best = log.size();
    uint32_t off = sets_of(0.2) + 1;
    for (size_t i = 0; i < log.size(); ++i) {
      const PrimEv& e = log[i];
      if (e.what != Prim::Death || e.seat != d.seat || e.at.epoch != d.at.epoch) continue;
      const uint32_t o = e.at.n > d.at.n ? e.at.n - d.at.n : d.at.n - e.at.n;
      if (o < off) off = o, best = i;
    }
    if (best < log.size() && std::find(after[best].begin(), after[best].end(), d.seat) == after[best].end()) after[best].push_back(d.seat);
  }
  std::vector<PrimEv> out;
  out.reserve(log.size() + doors.size());
  for (size_t i = 0; i < log.size() && out.size() < kMaxEvents; ++i) {
    out.push_back(log[i]);
    for (int8_t seat : after[i]) {
      if (out.size() >= kMaxEvents) break;
      PrimEv d = log[i];
      d.what = Prim::DoorDeath;
      d.seat = seat;
      d.other = -1;
      out.push_back(d);
    }
  }
  return out;
}

bool game_card_of(const UiKarne& k, const UiTeams& teams, GameCard* out) {   // [3.7 P-OZET]
  if (k.game == 0 || k.n_players < 2 || k.n_players > kMaxPlayers || k.rounds < 1) return false;
  GameCard g;
  g.game = k.game;
  g.players = uint8_t(k.n_players);
  g.key_mode = k.key_mode;
  g.teams = teams.on;
  g.rounds = uint16_t(std::min(k.rounds, 0xFFFF));
  for (int s = 0; s < k.n_players; ++s) {
    const UiKarneSeat& x = k.seat[size_t(s)];
    CardSeat& c = g.seat[size_t(s)];
    c.wins = x.round_wins;
    c.kills = x.kills;
    c.deaths = x.deaths;
    c.streak = x.streak;
    c.steals = x.key_steals;
    c.goals = x.goals;
    c.combo = x.combo_kills;
    c.team = teams.on && teams.team[size_t(s)] >= 0 && teams.team[size_t(s)] <= 3 ? teams.team[size_t(s)] : int8_t(-1);
  }
  *out = g;
  return true;
}

// ── the result file ───────────────────────────────────────────────────────────────────────────────────────────────

namespace {

constexpr char kMagic[8] = {'B', 'L', 'T', '2', 'H', 'L', 'A', '\n'};

void put16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back(uint8_t(v));
  b.push_back(uint8_t(v >> 8));
}
void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}
void put64(std::vector<uint8_t>& b, uint64_t v) {
  for (int i = 0; i < 8; ++i) b.push_back(uint8_t(v >> (8 * i)));
}
struct Rd {
  const std::vector<uint8_t>& b;
  size_t at = 0;
  bool ok = true;
  bool need(size_t n) {
    if (!ok || b.size() - at < n) ok = false;
    return ok;
  }
  uint8_t u8() { return need(1) ? b[at++] : 0; }
  uint16_t u16() {
    if (!need(2)) return 0;
    const uint16_t v = uint16_t(b[at] | (b[at + 1] << 8));
    at += 2;
    return v;
  }
  uint32_t u32() {
    if (!need(4)) return 0;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t(b[at + size_t(i)]) << (8 * i);
    at += 4;
    return v;
  }
  uint64_t u64() {
    if (!need(8)) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t(b[at + size_t(i)]) << (8 * i);
    at += 8;
    return v;
  }
};
bool hex_ok(const std::string& s) {
  if (s.size() != 64) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}
int nib(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

}  // namespace

std::vector<uint8_t> analysis_encode(const AnalysisResult& r) {
  std::vector<uint8_t> b(kMagic, kMagic + 8);
  put16(b, kAnalysisVersion);
  b.push_back(uint8_t(r.kind));
  b.push_back(uint8_t((r.ended ? 1u : 0u) | (r.overflow ? 2u : 0u)));
  for (size_t i = 0; i < 32; ++i) b.push_back(hex_ok(r.content) ? uint8_t(nib(r.content[2 * i]) << 4 | nib(r.content[2 * i + 1])) : uint8_t(0));
  put64(b, r.replay_size);
  put64(b, r.sets);
  put64(b, r.updates);
  put32(b, r.wall_ms);
  put32(b, r.end.epoch);
  put32(b, r.end.n);
  const size_t nr = std::min(r.round_starts.size(), kAnalysisMaxRounds), np = std::min(r.prims.size(), kAnalysisMaxPrims);
  put32(b, uint32_t(nr));
  put32(b, uint32_t(np));
  for (size_t i = 0; i < nr; ++i) {
    put32(b, r.round_starts[i].epoch);
    put32(b, r.round_starts[i].n);
  }
  for (size_t i = 0; i < np; ++i) {
    const HlPrim& p = r.prims[i];
    b.push_back(p.what);
    b.push_back(uint8_t(p.seat));
    b.push_back(uint8_t(p.other));
    b.push_back(0);
    put32(b, p.ds_epoch);
    put32(b, p.n);
  }
  // [3.7 P-OZET] version 4: the games' cards (the last kAnalysisMaxGames)
  const size_t ng = std::min(r.cards.size(), kAnalysisMaxGames), g0 = r.cards.size() - ng;
  put32(b, uint32_t(ng));
  for (size_t i = g0; i < r.cards.size(); ++i) {
    const GameCard& g = r.cards[i];
    put32(b, g.game);
    b.push_back(g.players);
    b.push_back(uint8_t((g.key_mode ? 1u : 0u) | (g.teams ? 2u : 0u)));
    put16(b, g.rounds);
    for (const CardSeat& c : g.seat) {
      b.push_back(uint8_t(c.team));
      for (uint16_t v : {c.wins, c.kills, c.deaths, c.streak, c.steals, c.goals, c.combo}) put16(b, v);
    }
  }
  // [3.7 P-CILA3] version 7: the clock
  const size_t nc = r.clock.size() <= kAnalysisMaxClock ? r.clock.size() : 0;
  put32(b, uint32_t(nc));
  for (size_t i = 0; i < nc; ++i) {
    put32(b, r.clock[i].at.epoch);
    put32(b, r.clock[i].at.n);
    put32(b, r.clock[i].pictures);
  }
  // [3.7 Z-FILM] version 8: the scenes, the rounds' games
  const size_t ns = std::min(r.scenes.size(), kAnalysisMaxScenes), nrg = r.round_games.size() == r.round_starts.size() ? nr : 0;
  put32(b, uint32_t(ns));
  for (size_t i = 0; i < ns; ++i) {
    const Scene& s = r.scenes[i];
    put32(b, s.at.epoch);
    put32(b, s.at.n);
    for (uint8_t v : {s.alive, s.cpu, s.holders, uint8_t(0), uint8_t(s.door_x), uint8_t(s.door_y)}) b.push_back(v);
    for (size_t q = 0; q < size_t(kMaxPlayers); ++q) b.push_back(uint8_t(s.x[q])), b.push_back(uint8_t(s.y[q]));
  }
  put32(b, uint32_t(nrg));
  for (size_t i = 0; i < nrg; ++i) put32(b, r.round_games[i]);
  const app::lchan::Key32 h = app::lchan::sha256(std::string(b.begin(), b.end()));
  b.insert(b.end(), h.begin(), h.end());
  return b;
}

double pictures_between(const std::vector<ClockMark>& clock, const Key& from, const Key& to, bool any_epoch) {   // [3.7 P-CILA3]
  if (to.n <= from.n) return 0;
  const double sets = double(to.n - from.n);
  if (!any_epoch && from.epoch != to.epoch) return sets;
  std::vector<ClockMark>::const_iterator lo = clock.begin(), hi = clock.end();
  if (!any_epoch) {   // this session's marks
    lo = std::partition_point(lo, hi, [&](const ClockMark& m) { return m.at.epoch < from.epoch; });
    hi = std::partition_point(lo, hi, [&](const ClockMark& m) { return m.at.epoch == from.epoch; });
  }
  if (hi - lo < 2) return sets;
  const auto at = [&](uint32_t n) {   // outside the marks: one picture a set
    if (n <= lo->at.n) return double(lo->pictures) - double(lo->at.n - n);
    if (n >= (hi - 1)->at.n) return double((hi - 1)->pictures) + double(n - (hi - 1)->at.n);
    const auto b = std::partition_point(lo, hi, [&](const ClockMark& m) { return m.at.n <= n; }), a = b - 1;
    return a->pictures + double(b->pictures - a->pictures) * double(n - a->at.n) / double(b->at.n - a->at.n);
  };
  return at(to.n) - at(from.n);
}

bool analysis_decode(const std::vector<uint8_t>& b, AnalysisResult* r, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const size_t head = 8 + 2 + 2 + 32 + 8 * 3 + 4 * 3 + 4 * 2;
  if (b.size() < head + 32 || b.size() > kAnalysisMaxBytes) {
    *why = "size";
    return false;
  }
  if (std::memcmp(b.data(), kMagic, 8) != 0) {
    *why = "magic";
    return false;
  }
  const app::lchan::Key32 h = app::lchan::sha256(std::string(b.begin(), b.end() - 32));
  if (!std::equal(h.begin(), h.end(), b.end() - 32)) {
    *why = "checksum";
    return false;
  }
  Rd d{b, 8};
  const uint16_t ver = d.u16();
  if (ver < kAnalysisVersionMin || ver > kAnalysisVersion) {
    *why = "version " + std::to_string(ver);
    return false;
  }
  AnalysisResult o;
  o.version = ver;
  const uint8_t last = ver >= 5 ? uint8_t(kAnalysisPrimLast) : ver >= 3 ? uint8_t(kPrimLast) : uint8_t(Prim::BombThrow);   // [3.7 P-VIDEO2] what that version can hold
  const uint8_t kind = d.u8(), flags = d.u8();
  if (kind != uint8_t(SourceKind::Device) && kind != uint8_t(SourceKind::Server)) {
    *why = "kind";
    return false;
  }
  if ((flags & ~3u) != 0) {
    *why = "flags";
    return false;
  }
  o.kind = SourceKind(kind);
  o.ended = (flags & 1u) != 0;
  o.overflow = (flags & 2u) != 0;
  static const char* kHex = "0123456789abcdef";
  for (int i = 0; i < 32; ++i) {
    const uint8_t x = d.u8();
    o.content.push_back(kHex[x >> 4]);
    o.content.push_back(kHex[x & 15]);
  }
  o.replay_size = d.u64();
  o.sets = d.u64();
  o.updates = d.u64();
  o.wall_ms = d.u32();
  o.end.epoch = d.u32();
  o.end.n = d.u32();
  const uint32_t nr = d.u32(), np = d.u32();
  if (!d.ok || nr > kAnalysisMaxRounds || np > kAnalysisMaxPrims) {
    *why = "counts";
    return false;
  }
  const size_t body = head + size_t(nr) * 8 + size_t(np) * 12;
  size_t ng = 0;   // [3.7 P-OZET] version 4: the cards' count after the primitives
  if (ver >= 4) {
    if (b.size() < body + 4 + 32) {
      *why = "length";
      return false;
    }
    ng = size_t(b[body]) | size_t(b[body + 1]) << 8 | size_t(b[body + 2]) << 16 | size_t(b[body + 3]) << 24;
    if (ng > kAnalysisMaxGames) {
      *why = "counts";
      return false;
    }
  }
  const size_t cards_end = body + (ver >= 4 ? 4 + ng * kGameCardBytes : 0);
  size_t nc = 0;   // [3.7 P-CILA3] version 7: the clock's count after the cards
  if (ver >= 7) {
    if (b.size() < cards_end + 4 + 32) {
      *why = "length";
      return false;
    }
    nc = size_t(b[cards_end]) | size_t(b[cards_end + 1]) << 8 | size_t(b[cards_end + 2]) << 16 | size_t(b[cards_end + 3]) << 24;
    if (nc > kAnalysisMaxClock) {
      *why = "counts";
      return false;
    }
  }
  size_t end = cards_end + (ver >= 7 ? 4 + nc * 12 : 0);
  size_t ns = 0, nrg = 0;   // [3.7 Z-FILM] version 8
  if (ver >= 8) {
    const auto count = [&](size_t* n, size_t max, size_t each) {
      if (b.size() < end + 4 + 32) return false;
      *n = size_t(b[end]) | size_t(b[end + 1]) << 8 | size_t(b[end + 2]) << 16 | size_t(b[end + 3]) << 24;
      end += 4 + (*n <= max ? *n * each : 0);
      return *n <= max;
    };
    if (!count(&ns, kAnalysisMaxScenes, kSceneBytes) || !count(&nrg, nr, 4) || (nrg != 0 && nrg != nr)) {
      *why = "counts";
      return false;
    }
  }
  if (b.size() != end + 32) {
    *why = "length";
    return false;
  }
  o.round_starts.reserve(nr);
  for (uint32_t i = 0; i < nr; ++i) {
    Key k;
    k.epoch = d.u32();
    k.n = d.u32();
    o.round_starts.push_back(k);
  }
  o.prims.reserve(np);
  for (uint32_t i = 0; i < np; ++i) {
    HlPrim p;
    p.what = d.u8();
    p.seat = int8_t(d.u8());
    p.other = int8_t(d.u8());
    const uint8_t pad = d.u8();
    p.ds_epoch = d.u32();
    p.n = d.u32();
    if (p.what > last || pad != 0 || p.seat < -1 || p.seat >= kMaxPlayers || p.other < -1 || p.other >= kMaxPlayers) {
      *why = "prim " + std::to_string(i);
      return false;
    }
    o.prims.push_back(p);
  }
  if (ver >= 4) {   // [3.7 P-OZET]
    d.u32();
    for (size_t i = 0; i < ng; ++i) {
      GameCard g;
      g.game = d.u32();
      g.players = d.u8();
      const uint8_t f = d.u8();
      g.rounds = d.u16();
      if ((f & ~3u) != 0 || g.players < 2 || g.players > kMaxPlayers) {
        *why = "card " + std::to_string(i);
        return false;
      }
      g.key_mode = (f & 1u) != 0;
      g.teams = (f & 2u) != 0;
      for (CardSeat& c : g.seat) {
        c.team = int8_t(d.u8());
        if (c.team < -1 || c.team > 3) {
          *why = "card " + std::to_string(i);
          return false;
        }
        c.wins = d.u16(), c.kills = d.u16(), c.deaths = d.u16(), c.streak = d.u16(), c.steals = d.u16(), c.goals = d.u16(), c.combo = d.u16();
      }
      o.cards.push_back(g);
    }
  }
  if (ver >= 7) {   // [3.7 P-CILA3] rising: a clock never runs back
    d.u32();
    for (size_t i = 0; i < nc; ++i) {
      ClockMark m;
      m.at.epoch = d.u32();
      m.at.n = d.u32();
      m.pictures = d.u32();
      if (!o.clock.empty() && (!key_less(o.clock.back().at, m.at) || m.pictures < o.clock.back().pictures)) {
        *why = "clock " + std::to_string(i);
        return false;
      }
      o.clock.push_back(m);
    }
  }
  if (ver >= 8) {   // [3.7 Z-FILM]
    d.u32();
    for (size_t i = 0; i < ns; ++i) {
      Scene s;
      s.at.epoch = d.u32();
      s.at.n = d.u32();
      s.alive = d.u8(), s.cpu = d.u8(), s.holders = d.u8();
      const uint8_t pad = d.u8();
      s.door_x = int8_t(d.u8()), s.door_y = int8_t(d.u8());
      bool good = pad == 0 && s.door_x >= -1 && s.door_x < 15 && s.door_y >= -1 && s.door_y < 21 && (o.scenes.empty() || !key_less(s.at, o.scenes.back().at));
      for (size_t q = 0; q < size_t(kMaxPlayers); ++q) {
        s.x[q] = int8_t(d.u8()), s.y[q] = int8_t(d.u8());
        good = good && s.x[q] >= -1 && s.x[q] < 15 && s.y[q] >= -1 && s.y[q] < 21;
      }
      if (!good) {
        *why = "scene " + std::to_string(i);
        return false;
      }
      o.scenes.push_back(s);
    }
    d.u32();
    for (size_t i = 0; i < nrg; ++i) o.round_games.push_back(d.u32());
  }
  if (!d.ok) {
    *why = "short";
    return false;
  }
  *r = std::move(o);
  return true;
}

// ── the store ─────────────────────────────────────────────────────────────────────────────────────────────────────

std::string analysis_path(const std::string& dir, const std::string& content) {
  if (dir.empty() || !hex_ok(content)) return {};
  return (fs::u8path(dir) / fs::u8path(content + ".hla")).u8string();
}

bool analysis_save(const std::string& dir, const AnalysisResult& r, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string p = analysis_path(dir, r.content);
  if (p.empty()) {
    *why = "bad content id";
    return false;
  }
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  const std::vector<uint8_t> b = analysis_encode(r);
  const fs::path tmp = fs::u8path(p + ".tmp");
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) {
      *why = "cannot write";
      return false;
    }
    f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
    if (!f) {
      f.close();
      fs::remove(tmp, ec);
      *why = "write failed";
      return false;
    }
  }
  fs::rename(tmp, fs::u8path(p), ec);
  if (ec) {
    fs::remove(tmp, ec);
    *why = "rename failed";
    return false;
  }
  return true;
}

bool analysis_load(const std::string& dir, const std::string& content, uint64_t replay_size, AnalysisResult* r, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string p = analysis_path(dir, content);
  if (p.empty()) {
    *why = "bad content id";
    return false;
  }
  std::error_code ec;
  const fs::path fp = fs::u8path(p);
  const auto n = fs::file_size(fp, ec);
  if (ec) {
    *why = "missing";
    return false;
  }
  AnalysisResult o;
  bool good = n <= kAnalysisMaxBytes;
  if (good) {
    std::ifstream f(fp, std::ios::binary);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    good = analysis_decode(b, &o, why);
  } else {
    *why = "size";
  }
  if (good && (o.content != content || o.replay_size != replay_size || !o.ended)) {
    *why = "another replay";
    good = false;
  }
  if (!good) {
    if (why->rfind("version", 0) != 0) fs::remove(fp, ec);   // damaged or foreign: gone (another version: left for that build)
    return false;
  }
  *r = std::move(o);
  return true;
}

bool analysis_drop(const std::string& dir, const std::string& content) {
  const std::string p = analysis_path(dir, content);
  if (p.empty()) return false;
  std::error_code ec;
  return fs::remove(fs::u8path(p), ec);
}

namespace {
// a result's head (the replay size sits at a fixed place: after magic, version, kind, flags, content); false: too short / no result
bool read_head(const fs::path& p, uint16_t* ver, uint64_t* size) {
  std::ifstream f(p, std::ios::binary);
  uint8_t h[52] = {};
  f.read(reinterpret_cast<char*>(h), sizeof h);
  if (!f || std::memcmp(h, kMagic, 8) != 0) return false;
  *ver = uint16_t(h[8] | (h[9] << 8));
  *size = 0;
  for (int i = 0; i < 8; ++i) *size |= uint64_t(h[44 + i]) << (8 * i);
  return true;
}
bool is_result_name(const std::string& n) { return n.size() == 64 + 4 && n.compare(64, 4, ".hla") == 0 && hex_ok(n.substr(0, 64)); }
}  // namespace

std::vector<uint64_t> analysis_sizes(const std::string& dir) {
  std::vector<uint64_t> out;
  std::error_code ec;
  for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
    uint16_t ver = 0;
    uint64_t sz = 0;
    if (is_result_name(it->path().filename().u8string()) && read_head(it->path(), &ver, &sz) && ver >= kAnalysisVersionFull &&
        ver <= kAnalysisVersion)
      out.push_back(sz);
  }
  return out;
}

int analysis_prune(const std::string& dir, const std::vector<uint64_t>& replay_sizes) {
  int n = 0;
  std::error_code ec;
  std::vector<fs::path> gone;
  for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    std::error_code e2;
    if (!it->is_regular_file(e2)) continue;
    if (name.size() == 64 + 8 && name.compare(64, 8, ".hla.tmp") == 0 && hex_ok(name.substr(0, 64))) {
      gone.push_back(it->path());
      continue;
    }
    if (!is_result_name(name)) continue;
    uint16_t ver = 0;
    uint64_t sz = 0;
    if (!read_head(it->path(), &ver, &sz) || std::find(replay_sizes.begin(), replay_sizes.end(), sz) == replay_sizes.end()) gone.push_back(it->path());
  }
  for (const fs::path& p : gone) {
    std::error_code e3;
    if (fs::remove(p, e3)) ++n;
  }
  return n;
}

LiveLogCheck compare_live_log(const std::vector<HlPrim>& live, const std::vector<HlPrim>& all, int live_rev) {
  LiveLogCheck c;
  c.compared = true;
  // [3.7 P-ANLAR] a 3.6 recording's log knows no bomb histories: ours are left out then (and counted). By the file's revision, never
  // by what the log holds: a newer recording that lost them must show as a difference
  // [3.7 P-VIDEO2] the same for who got the key (a file before rev 8)
  const uint8_t last = live_rev < kFormatRevBombs ? uint8_t(Prim::Goal) : live_rev < kFormatRevKeys ? uint8_t(Prim::BombThrow) : uint8_t(kPrimLast);
  std::vector<HlPrim> ours = all;
  ours.erase(std::remove_if(ours.begin(), ours.end(), [last](const HlPrim& p) { return p.what > last; }), ours.end());
  c.extra = all.size() - ours.size();
  c.live = live.size();
  c.ours = ours.size();
  c.same = live.size() == ours.size();
  for (size_t i = 0; c.same && i < live.size(); ++i) {
    const HlPrim &a = live[i], &b = ours[i];
    if (a.what != b.what || a.seat != b.seat || a.other != b.other || a.ds_epoch != b.ds_epoch) c.same = false;
    else c.max_off = std::max(c.max_off, a.n > b.n ? a.n - b.n : b.n - a.n);
  }
  return c;
}

std::string analysis_facts_json(const AnalysisResult& r, const LiveLogCheck& live) {
  char b[480], l[160] = "";
  if (live.compared)
    std::snprintf(l, sizeof l, ",\"live_log\":{\"same\":%s,\"live\":%zu,\"ours\":%zu,\"max_off\":%u,\"extra\":%zu}", live.same ? "true" : "false",
                  live.live, live.ours, live.max_off, live.extra);
  std::snprintf(b, sizeof b,
                "{\"kind\":\"%s\",\"prims\":%zu,\"rounds\":%zu,\"sets\":%llu,\"updates\":%llu,\"end\":[%u,%u],\"ended\":%s,\"overflow\":%s,"
                "\"wall_ms\":%u,\"cards\":%zu%s}",
                r.kind == SourceKind::Server ? "server" : "device", r.prims.size(), r.round_starts.size(), (unsigned long long)r.sets,
                (unsigned long long)r.updates, r.end.epoch, r.end.n, r.ended ? "true" : "false", r.overflow ? "true" : "false", r.wall_ms,
                r.cards.size(), l);
  return b;
}

}  // namespace blt2::replay::hl
