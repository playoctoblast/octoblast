// app20/app/replay/highlights.cpp -- see highlights.h ([3.6 G-ONE-CIKAN]).
#include "app/replay/highlights.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <map>

namespace blt2::replay::hl {

namespace {

bool same_span(const Key& a, const Key& b) { return a.epoch == b.epoch; }
// b - a in sets, both in one epoch (0 when b is before a)
uint32_t gap(const Key& a, const Key& b) { return b.n > a.n ? b.n - a.n : 0u; }
int popcount8(uint8_t m) {
  int c = 0;
  for (; m; m = uint8_t(m & (m - 1))) ++c;
  return c;
}
double seconds_of(uint32_t n) { return double(n) / kSetsPerSecond; }
// [3.7 R-TEKRAR, H-372] a seat's bit, 0 for a seat outside 0..7: a stored primitive (HLEV) may carry -1, and 1u << -1 is
// undefined (the live detector only writes 0..7, so its masks are the same as before)
uint8_t seat_bit(int s) { return s >= 0 && s < kMaxPlayers ? uint8_t(1u << s) : uint8_t(0); }
bool seat_ok(int s) { return s >= 0 && s < kMaxPlayers; }

}  // namespace

const char* kind_name(Kind k) {
  switch (k) {
    case Kind::DoubleDeath: return "double_death";
    case Kind::MultiKill: return "multi_kill";
    case Kind::Streak: return "streak";
    case Kind::KickKill: return "kick_kill";
    case Kind::ThrowKill: return "throw_kill";
    case Kind::StealExit: return "steal_exit";
    case Kind::StealExitLast: return "steal_exit_last";
    case Kind::TripleDeath: return "triple_death";
    case Kind::KeyScramble: return "key_scramble";
    case Kind::KickDuel: return "kick_duel";
    case Kind::MutualKill: return "mutual_kill";
    case Kind::TakeAlong: return "take_along";
    case Kind::ThiefKilled: return "thief_killed";
    case Kind::MixedCombo: return "mixed_combo";
    case Kind::LastStanding: return "last_standing";
    case Kind::Unlucky: return "unlucky";
    case Kind::Freeloader: return "freeloader";
  }
  return "?";
}

bool kind_starred(Kind k) {   // rulings 386, 388
  switch (k) {
    case Kind::DoubleDeath:
    case Kind::StealExit:
    case Kind::KeyScramble:
    case Kind::LastStanding: return false;
    default: return true;
  }
}

// ── the detector ──────────────────────────────────────────────────────────────────────────────────────────────────

void Detector::add(const PrimEv& e) {
  if (prims_.size() >= kMaxEvents) {
    overflow_ = true;
    return;
  }
  prims_.push_back(e);
}

// [3.7 P-VIDEO2] a round begins (or the playback landed in it): later than kKeyRoundTicks somebody may have had the key already, and then
// nothing is said about the key in this round
void Detector::key_round(const UiKarne& k) {
  key_known_ = k.round_open && k.round_tick <= kKeyRoundTicks;
  key_open_ = key_known_ ? k.key_holders : 0;
  key_prev_ = 0;
}

void Detector::rebase(const UiKarne& k) {
  key_round(k);   // [3.7 P-VIDEO2] what happened before this read is not known
  prev_ = k;
  have_ = true;
  round_open_ = k.round_open;
  round_key_ = k.round_key;
}

void Detector::update(const UiKarne& k, const Key& at) {
  ++updates_;
  if (!have_ || k.game != prev_.game) {   // a new game: its counts start at zero
    const uint32_t bombs = have_ && k.tracker == prev_.tracker ? prev_.bomb_kills_total : 0u;   // [3.7 P-ANLAR] counted over the session
    prev_ = UiKarne{};
    prev_.game = k.game;
    prev_.bomb_kills_total = bombs;
    have_ = true;
    round_open_ = false;
  }
  const int round = k.rounds + (k.round_open ? 1 : 0);
  if (k.round_open && (!round_open_ || k.round_key != round_key_)) {
    rounds_.push_back(RoundAt{k.game, round, at});
    key_round(k);   // [3.7 P-VIDEO2]
  }
  round_open_ = k.round_open;
  round_key_ = k.round_key;
  auto mk = [&](Prim what, int seat, int other) {
    PrimEv e;
    e.what = what;
    e.at = at;
    e.game = k.game;
    e.round = round;
    e.seat = int8_t(seat);
    e.other = int8_t(other);
    return e;
  };
  auto rise = [](uint32_t now, uint32_t before) { return now > before ? now - before : 0u; };
  for (int s = 0; s < kMaxPlayers; ++s) {   // kills, by the matrix (team kills are not in it: OLM-5)
    const UiKarneSeat &q = k.seat[size_t(s)], &p = prev_.seat[size_t(s)];
    for (int v = 0; v < kMaxPlayers; ++v)
      for (uint32_t i = rise(q.kills_on[size_t(v)], p.kills_on[size_t(v)]); i > 0; --i) {
        add(mk(Prim::Kill, s, v));
        ++tot_.kills[size_t(s)];
      }
  }
  for (int s = 0; s < kMaxPlayers; ++s) {   // deaths (any cause) with the round's killer of that seat
    const UiKarneSeat &q = k.seat[size_t(s)], &p = prev_.seat[size_t(s)];
    for (uint32_t i = rise(q.deaths, p.deaths); i > 0; --i) {
      add(mk(Prim::Death, s, k.death_killer[size_t(s)]));
      ++tot_.deaths[size_t(s)];
    }
  }
  if (k.round_open && key_known_) {   // [3.7 P-VIDEO2] before the steals and goals: a step of several ticks keeps "takes it, goes out"
    for (int s = 0; s < kMaxPlayers; ++s)
      if ((key_open_ >> s) & 1u) add(mk(Prim::KeyTake, s, s));   // had it when the round was first read
    key_prev_ |= key_open_;
    key_open_ = 0;
    for (int s = 0; s < kMaxPlayers; ++s)
      if (((k.key_holders & ~key_prev_) >> s) & 1u) add(mk(Prim::KeyTake, s, -1));
    key_prev_ = k.key_holders;
  }
  for (int s = 0; s < kMaxPlayers; ++s) {
    const UiKarneSeat &q = k.seat[size_t(s)], &p = prev_.seat[size_t(s)];
    for (uint32_t i = rise(q.kick_kills, p.kick_kills); i > 0; --i) {
      add(mk(Prim::KickKill, s, -1));
      ++tot_.kick_kills[size_t(s)];
    }
    for (uint32_t i = rise(q.throw_kills, p.throw_kills); i > 0; --i) {
      add(mk(Prim::ThrowKill, s, -1));
      ++tot_.throw_kills[size_t(s)];
    }
    for (uint32_t i = rise(q.key_steals, p.key_steals); i > 0; --i) {
      add(mk(Prim::Steal, s, -1));
      ++tot_.steals[size_t(s)];
    }
    for (uint32_t i = rise(q.goals, p.goals); i > 0; --i) {
      add(mk(Prim::Goal, s, -1));
      ++tot_.goals[size_t(s)];
    }
  }
  // [3.7 P-ANLAR] the bombs kicked / thrown more than once whose kill is new (the ring holds the last kBombKillRing of them)
  const uint32_t fresh = std::min<uint32_t>(rise(k.bomb_kills_total, prev_.bomb_kills_total), uint32_t(kBombKillRing));
  for (uint32_t i = k.bomb_kills_total - fresh; i != k.bomb_kills_total; ++i) {
    const UiBombKill& b = k.bomb_kills[size_t(i % uint32_t(kBombKillRing))];
    for (int j = 0; j < std::min<int>(b.n, kBombLinks); ++j)
      add(mk(b.link[size_t(j)].thrown ? Prim::BombThrow : Prim::BombKick, b.link[size_t(j)].seat, b.victim));
  }
  prev_ = k;
}

// ── composite events ──────────────────────────────────────────────────────────────────────────────────────────────

namespace {
// [3.7 P-ANLAR] one bomb's kicks and throws in their order, ending with the death of `victim` (BombKick / BombThrow entries)
struct BombChain {
  const PrimEv* at = nullptr;
  int victim = -1;
  std::vector<std::pair<int, bool>> links;   // seat, thrown
};
}  // namespace

std::vector<Event> detect(const std::vector<PrimEv>& prims) {
  std::vector<Event> out;
  auto same_round = [](const PrimEv& a, const PrimEv& b) { return a.game == b.game && a.round == b.round && same_span(a.at, b.at); };
  std::vector<const PrimEv*> deaths, all_kills, kills[kMaxPlayers], kicks[kMaxPlayers], throws_[kMaxPlayers], steals, goals, takes;
  std::vector<BombChain> chains;
  std::map<std::pair<uint32_t,uint32_t>,uint8_t> doors;
  for (const PrimEv& e : prims) {
    if (!seat_ok(e.seat)) continue;   // [H-372] every entry needs its seat (a stored one may say -1)
    switch (e.what) {
      case Prim::Death: deaths.push_back(&e); break;
      case Prim::Kill:
        kills[e.seat].push_back(&e);
        all_kills.push_back(&e);
        break;
      case Prim::KickKill: kicks[e.seat].push_back(&e); break;
      case Prim::ThrowKill: throws_[e.seat].push_back(&e); break;
      case Prim::Steal: steals.push_back(&e); break;
      case Prim::DoorDeath: doors[{e.at.epoch,e.at.n}] |= seat_bit(e.seat); break;
      case Prim::Goal: goals.push_back(&e); break;
      case Prim::KeyTake: takes.push_back(&e); break;
      case Prim::BombKick:
      case Prim::BombThrow: {
        const bool more = !chains.empty() && chains.back().victim == e.other && same_round(*chains.back().at, e) &&
                          chains.back().at->at.n == e.at.n && chains.back().at + chains.back().links.size() == &e;
        if (!more) chains.push_back(BombChain{&e, e.other, {}});
        chains.back().links.emplace_back(e.seat, e.what == Prim::BombThrow);
        break;
      }
    }
  }
  // groups of one list: each element within `g` of the previous one, same round
  auto groups = [&](const std::vector<const PrimEv*>& v, uint32_t g) {
    std::vector<std::vector<const PrimEv*>> r;
    for (const PrimEv* e : v) {
      if (!r.empty() && same_round(*r.back().back(), *e) && gap(r.back().back()->at, e->at) <= g) r.back().push_back(e);
      else r.push_back({e});
    }
    return r;
  };
  auto base = [](Kind kind, const PrimEv& first, const PrimEv& last) {
    Event x;
    x.kind = kind;
    x.first = first.at;
    x.last = last.at;
    x.game = first.game;
    x.round = first.round;
    return x;
  };
  // 2 / 7: deaths close together. A group (each death within the window of the previous) holding three seats within one window is a
  // triple death, else a double one
  for (const auto& g : groups(deaths, kDeathWindow)) {
    uint8_t victims = 0;
    int most = 0;
    for (size_t i = 0; i < g.size(); ++i) {
      victims = uint8_t(victims | seat_bit(g[i]->seat));
      uint8_t w = 0;
      for (size_t j = i; j < g.size() && gap(g[i]->at, g[j]->at) <= kDeathWindow; ++j) w = uint8_t(w | seat_bit(g[j]->seat));
      most = std::max(most, popcount8(w));
    }
    if (popcount8(victims) < 2) continue;
    Event x = base(most >= 3 ? Kind::TripleDeath : Kind::DoubleDeath, *g.front(), *g.back());
    x.seats = victims;
    x.count = popcount8(victims);
    x.score = 2.0 + 1.0 * (x.count - 2);
    out.push_back(x);
  }
  // 10 / 14: one bomb, several seats
  std::vector<const PrimEv*> told;   // the kick / throw kills these events replace
  for (size_t i = 0; i < chains.size(); ++i) {
    const BombChain& c = chains[i];
    uint8_t kickers = 0, throwers = 0;
    int nk = 0, last_kicker = -1, last_thrower = -1;
    for (const auto& l : c.links) {
      (l.second ? throwers : kickers) = uint8_t((l.second ? throwers : kickers) | seat_bit(l.first));
      nk += l.second ? 0 : 1;
      (l.second ? last_thrower : last_kicker) = l.first;
    }
    const bool duel = popcount8(kickers) >= 2;
    const bool mixed = kickers != 0 && throwers != 0 && popcount8(uint8_t(kickers | throwers)) >= 2;
    auto tell = [&](const std::vector<const PrimEv*>* lists, int seat) {
      if (!seat_ok(seat)) return;
      for (const PrimEv* e : lists[seat])
        if (same_round(*e, *c.at) && e->at.n == c.at->at.n && std::find(told.begin(), told.end(), e) == told.end()) {
          told.push_back(e);
          return;
        }
    };
    if (duel || mixed) tell(kicks, last_kicker);
    if (mixed) tell(throws_, last_thrower);
    auto add = [&](Kind kind, int count, double score) {
      // a second victim of the same bomb is the same event (the same kicks at nearly the same moment)
      for (Event& e : out)
        if (e.kind == kind && e.game == c.at->game && e.round == c.at->round && same_span(e.first, c.at->at) && e.count == count &&
            e.seat == last_kicker && gap(e.last, c.at->at) <= kMultiKillGap) {
          e.last = c.at->at;
          e.seats = uint8_t(e.seats | seat_bit(c.victim));
          e.victims = uint8_t(e.victims | seat_bit(c.victim));   // [3.7 P-VIDEO1]
          return;
        }
      Event x = base(kind, *c.at, *c.at);
      x.seat = int8_t(last_kicker);
      x.seats = uint8_t(kickers | throwers | seat_bit(c.victim));
      x.victims = seat_bit(c.victim);
      x.count = count;
      x.score = score;
      out.push_back(x);
    };
    if (duel) add(Kind::KickDuel, nk, 3.5 + 0.5 * (nk - 2));
    if (mixed) add(Kind::MixedCombo, int(c.links.size()), 3.5 + 0.5 * (double(c.links.size()) - 2));
  }
  for (int s = 0; s < kMaxPlayers; ++s) {
    // 1: multi-kill, and the kill moments of the streak
    const auto moments = groups(kills[s], kMultiKillGap);
    for (const auto& g : moments) {
      uint8_t victims = 0;
      for (const PrimEv* e : g) victims = uint8_t(victims | seat_bit(e->other));
      if (g.size() < 2) continue;
      Event x = base(Kind::MultiKill, *g.front(), *g.back());
      x.seat = int8_t(s);
      x.seats = uint8_t(victims | (1u << s));
      x.victims = victims;
      x.count = int(g.size());
      x.score = 3.0 + 1.5 * (x.count - 2);
      out.push_back(x);
    }
    // 3: kill moments of one round, each within kStreakGap of the previous, no death of the killer in between
    auto died_between = [&](const Key& a, const Key& b, const PrimEv& ref) {
      for (const PrimEv* d : deaths)
        if (d->seat == s && same_round(*d, ref) && key_less(a, d->at) && key_less(d->at, b)) return true;
      return false;
    };
    size_t i = 0;
    while (i < moments.size()) {
      size_t j = i;
      int total = int(moments[i].size());
      uint8_t victims = 0;
      for (const PrimEv* e : moments[i]) victims = uint8_t(victims | seat_bit(e->other));
      while (j + 1 < moments.size() && same_round(*moments[j].back(), *moments[j + 1].front()) &&
             gap(moments[j].back()->at, moments[j + 1].front()->at) <= kStreakGap &&
             !died_between(moments[j].back()->at, moments[j + 1].front()->at, *moments[j].back())) {
        ++j;
        total += int(moments[j].size());
        for (const PrimEv* e : moments[j]) victims = uint8_t(victims | seat_bit(e->other));
      }
      if (j > i && total >= kStreakKills) {
        Event x = base(Kind::Streak, *moments[i].front(), *moments[j].back());
        x.seat = int8_t(s);
        x.seats = uint8_t(victims | (1u << s));
        x.victims = victims;
        x.count = total;
        x.score = 2.0 + 1.0 * (total - kStreakKills);
        out.push_back(x);
      }
      i = j + 1;
    }
    // 4 / 5
    auto combos = [&](const std::vector<const PrimEv*>& list, Kind kind, double score) {
      std::vector<const PrimEv*> left;
      for (const PrimEv* e : list)
        if (std::find(told.begin(), told.end(), e) == told.end()) left.push_back(e);
      for (const auto& g : groups(left, kComboGap)) {
        Event x = base(kind, *g.front(), *g.back());
        x.seat = int8_t(s);
        x.seats = uint8_t(1u << s);
        for (const PrimEv* d : deaths)   // who died: the seats that died at those very moments
          for (const PrimEv* e : g)
            if (same_round(*d, *e) && d->at.n == e->at.n) x.seats = uint8_t(x.seats | seat_bit(d->seat)), x.victims = uint8_t(x.victims | seat_bit(d->seat));
        x.count = int(g.size());
        x.score = score + 0.5 * (x.count - 1);
        out.push_back(x);
      }
    };
    combos(kicks[s], Kind::KickKill, 2.0);
    combos(throws_[s], Kind::ThrowKill, 2.5);
  }
  // 16: the seat's first key of the round, held from there to the exit
  std::vector<const PrimEv*> first_take;   // every seat's first KeyTake of every round, log order
  {
    const PrimEv* last[kMaxPlayers] = {};
    for (const PrimEv* e : takes) {
      if (!last[e->seat] || !same_round(*last[e->seat], *e)) first_take.push_back(e);
      last[e->seat] = e;
    }
  }
  auto first_key = [&](const PrimEv& g) -> const PrimEv* {
    auto it = std::upper_bound(takes.begin(), takes.end(), g.at, [](const Key& k, const PrimEv* e) { return key_less(k, e->at); });
    bool other = false;   // somebody else had it after ...
    Key at;
    while (it != takes.begin()) {
      const PrimEv* e = *--it;
      if (!same_round(*e, g) || gap(e->at, g.at) > kFreeWindow) return nullptr;
      if (e->seat != g.seat) {
        if (!other && key_less(e->at, g.at)) other = true, at = e->at;
        continue;
      }
      if (e->other == e->seat || (other && key_less(e->at, at))) return nullptr;   // ... this take, or it had the key from the start
      return std::binary_search(first_take.begin(), first_take.end(), e) ? e : nullptr;
    }
    return nullptr;
  };
  // 6 / 8 / 16: each goal once: the key's last thief before it, when he is the one at the exit
  for (const PrimEv* g : goals) {
    if (const PrimEv* t = first_key(*g)) {   // [3.7 P-VIDEO2] it says all of it (ruling 391)
      Event x = base(Kind::Freeloader, *t, *g);
      x.seat = g->seat;
      x.seats = seat_bit(g->seat);
      x.count = 1;
      x.score = 4.5;
      out.push_back(x);
      continue;
    }
    const PrimEv* st = nullptr;
    for (const PrimEv* e : steals) {
      if (key_less(g->at, e->at)) break;
      if (same_round(*e, *g)) st = e;
    }
    if (!st || st->seat != g->seat || gap(st->at, g->at) > kExitMax) continue;
    const bool last = gap(st->at, g->at) <= kExitLast;
    Event x = base(last ? Kind::StealExitLast : Kind::StealExit, *st, *g);
    x.seat = g->seat;
    x.seats = seat_bit(g->seat);
    x.count = 1;
    x.score = last ? 4.0 : 2.0;
    out.push_back(x);
  }
  // 9: the key going round and round
  for (const auto& g : groups(steals, kScrambleGap)) {
    if (int(g.size()) < kScrambleSteals) continue;
    Event x = base(Kind::KeyScramble, *g.front(), *g.back());
    for (const PrimEv* e : g) x.seats = uint8_t(x.seats | seat_bit(e->seat));
    x.count = int(g.size());
    x.score = 2.0 + 0.1 * (x.count - kScrambleSteals);
    out.push_back(x);
  }
  for (size_t i = 0; i < all_kills.size(); ++i) {
    const PrimEv& a = *all_kills[i];
    if (!seat_ok(a.other)) continue;
    // 11: two seats killing each other (the pair once: from its earlier kill)
    for (size_t j = i + 1; j < all_kills.size() && same_round(a, *all_kills[j]) && gap(a.at, all_kills[j]->at) <= kMutualWindow; ++j) {
      const PrimEv& b = *all_kills[j];
      if (b.seat != a.other || b.other != a.seat) continue;
      Event x = base(Kind::MutualKill, a, b);
      x.seats = uint8_t(seat_bit(a.seat) | seat_bit(b.seat));
      x.count = 2;
      x.score = 3.5;
      out.push_back(x);
      break;
    }
    // 13: the thief killed (his last steal before the kill)
    const PrimEv* st = nullptr;
    for (const PrimEv* e : steals) {
      if (key_less(a.at, e->at)) break;
      if (e->seat == a.other && same_round(*e, a)) st = e;
    }
    const auto near = doors.find({a.at.epoch,a.at.n});
    if (near != doors.end() && (near->second & seat_bit(a.other))) continue;
    if (st && a.seat != a.other && gap(st->at, a.at) <= kThiefWindow) {
      Event x = base(Kind::ThiefKilled, *st, a);
      x.seat = a.seat;
      x.seats = uint8_t(seat_bit(a.seat) | seat_bit(a.other));
      x.victims = seat_bit(a.other);
      x.count = 1;
      x.score = 3.0;
      out.push_back(x);
    }
  }
  // 12: an own-bomb death, and that seat's kills with it, right before it or right after it ([3.7 P-TELEFON] ruling 431: the order does not
  // matter; a bomb may go off when its owner is dead already)
  for (const PrimEv* d : deaths) {
    if (d->other != d->seat) continue;
    Event x;
    for (const PrimEv* e : kills[d->seat]) {
      if (!same_round(*e, *d) || e->other == d->seat) continue;
      const bool after = key_less(d->at, e->at);
      if ((after ? gap(d->at, e->at) : gap(e->at, d->at)) > kAlongWindow) continue;
      if (x.count == 0) {
        x = after ? base(Kind::TakeAlong, *d, *e) : base(Kind::TakeAlong, *e, *d);
        x.seat = d->seat;
        x.seats = seat_bit(d->seat);
        x.score = 3.0;
      }
      if (key_less(x.last, e->at)) x.last = e->at;
      x.seats = uint8_t(x.seats | seat_bit(e->other));
      x.victims = uint8_t(x.victims | seat_bit(e->other));
      ++x.count;
    }
    if (x.count > 0) out.push_back(x);
  }
  // Same death, one title. Keep the pickup in the edit log even for long carries.
  for (const auto* d : deaths) {
    auto near = doors.find({d->at.epoch,d->at.n});
    if (near == doors.end() || !(near->second & seat_bit(d->seat))) continue;
    Event x = base(Kind::Unlucky,*d,*d);
    x.seat = d->seat;
    x.seats = x.victims = seat_bit(d->seat);
    x.count = 1;
    x.score = 4.5;
    out.push_back(x);
  }
  // 15: the round that leaves one standing
  {
    const PrimEv* ref = nullptr;
    uint8_t victims = 0;
    for (const PrimEv* d : deaths) {
      if (!ref || !same_round(*ref, *d)) victims = 0;
      ref = d;
      const uint8_t now = uint8_t(victims | seat_bit(d->seat));
      if (popcount8(now) == kLastDeaths && popcount8(victims) < kLastDeaths) {
        Event x = base(Kind::LastStanding, *d, *d);
        const uint8_t alive = uint8_t(~now);
        for (int s = 0; s < kMaxPlayers; ++s)
          if (alive == seat_bit(s)) x.seat = int8_t(s);
        x.seats = alive;
        x.count = kLastDeaths;
        x.score = 2.0;
        out.push_back(x);
      }
      victims = now;
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const Event& a, const Event& b) { return key_less(a.first, b.first); });
  return out;
}

// ── talk peaks ────────────────────────────────────────────────────────────────────────────────────────────────────

std::vector<TalkPeak> talk_peaks(const std::vector<TalkMark>& marks, const Key& end) {
  std::vector<TalkPeak> out;
  // [3.7 R-TEKRAR, H-371] the sets scanned over ALL epochs together: the cap was per epoch, so a crafted file of many
  // epochs (2048 epochs of two markers 10.7 M sets apart, ~5 KB) cost a 50 h scan each, ~44 s on the app thread. An honest
  // recording scans its talk stretches only (far below 50 h in all), so its peaks are the same; past the budget an epoch
  // gives no peaks.
  uint64_t budget = kTalkSetsMax;
  size_t i = 0;
  while (i < marks.size()) {
    // one epoch at a time
    size_t j = i;
    while (j < marks.size() && marks[j].ds_epoch == marks[i].ds_epoch) ++j;
    const uint32_t epoch = marks[i].ds_epoch, n0 = marks[i].n;
    uint32_t n1 = marks[j - 1].n + 1;
    if (marks[j - 1].mask != 0) n1 = std::max(n1, end.epoch == epoch && end.n >= n1 ? end.n + 1 : marks[j - 1].n + kTalkSmooth);
    // at most ~50 h of sets per epoch, and what is left of the budget
    const uint32_t len = uint32_t(std::min<uint64_t>(std::min<uint32_t>(n1 - n0, kTalkSetsMax), budget));
    if (len == 0) {
      i = j;
      continue;
    }
    budget -= len;
    std::vector<uint8_t> mask(len, 0);
    for (size_t k = i; k < j; ++k) {
      const uint32_t a = marks[k].n - n0, b = k + 1 < j ? marks[k + 1].n - n0 : len;
      for (uint32_t x = a; x < std::min(b, len); ++x) mask[x] = marks[k].mask;
    }
    std::vector<uint32_t> pre(len + 1, 0);
    for (uint32_t x = 0; x < len; ++x) pre[x + 1] = pre[x] + uint32_t(popcount8(mask[x]));
    const uint32_t half = kTalkSmooth / 2;
    auto avg = [&](uint32_t x) {
      const uint32_t a = x > half ? x - half : 0, b = std::min(len, x + half);
      return b > a ? double(pre[b] - pre[a]) / double(kTalkSmooth) : 0.0;
    };
    std::vector<TalkPeak> seg;
    uint32_t x = 0;
    while (x < len) {
      if (avg(x) < kTalkPeakMin) {
        ++x;
        continue;
      }
      TalkPeak p;
      p.rise = Key{epoch, n0 + x};
      uint32_t best = x;
      double bd = avg(x);
      int most = 0;
      uint8_t seats = 0;
      while (x < len && avg(x) >= kTalkPeakMin) {
        const double d = avg(x);
        if (d > bd) bd = d, best = x;
        most = std::max(most, popcount8(mask[x]));
        seats = uint8_t(seats | mask[x]);
        ++x;
      }
      p.peak = Key{epoch, n0 + best};
      p.fall = Key{epoch, n0 + x};
      p.density = bd;
      p.max_at_once = most;
      p.seats = seats;
      seg.push_back(p);
    }
    // merge peaks closer than kTalkPeakSep (while the merged stretch stays within kTalkPeakSpan), then keep those with two
    // seats talking at once
    std::vector<TalkPeak> merged;
    for (const TalkPeak& p : seg) {
      if (!merged.empty() && gap(merged.back().fall, p.rise) < kTalkPeakSep && gap(merged.back().rise, p.fall) <= kTalkPeakSpan) {
        TalkPeak& m = merged.back();
        if (p.density > m.density) m.density = p.density, m.peak = p.peak;
        m.fall = p.fall;
        m.max_at_once = std::max(m.max_at_once, p.max_at_once);
        m.seats = uint8_t(m.seats | p.seats);
      } else {
        merged.push_back(p);
      }
    }
    for (TalkPeak& p : merged) {
      if (p.max_at_once < 2) continue;
      p.score = 2.0 * p.density + 1.0 * p.max_at_once;
      out.push_back(p);
    }
    i = j;
  }
  return out;
}

// ── ranking ───────────────────────────────────────────────────────────────────────────────────────────────────────

std::vector<Clip> rank(const std::vector<Event>& events, const std::vector<TalkPeak>& peaks, const std::vector<Detector::RoundAt>& rounds) {
  std::vector<Clip> cand;
  std::vector<bool> used(events.size(), false);
  auto back = [](const Key& k, uint32_t d) { return Key{k.epoch, k.n > d ? k.n - d : 0u}; };
  auto fwd = [](const Key& k, uint32_t d) { return Key{k.epoch, k.n + d}; };
  auto add_event = [&](Clip& c, size_t e) {
    const Event& x = events[e];
    c.events.push_back(int(e));
    c.event_score += x.score;
    c.seats = uint8_t(c.seats | x.seats);
    if (key_less(back(x.first, kEventLead), c.start)) c.start = back(x.first, kEventLead);
    if (key_less(c.end, fwd(x.last, kClipTail))) c.end = fwd(x.last, kClipTail);
    used[e] = true;
  };
  // [3.7 R-TEKRAR, H-371] events and round starts in key order (detect() and the recordings give them so) are searched, not
  // scanned once per talk peak / clip: a crafted file of ~9000 peaks with 65536 events or round starts cost ~0.5 s each.
  // The same events, in the same order, as the full scan (out of order input still takes the full scan).
  const bool ev_sorted = std::is_sorted(events.begin(), events.end(), [](const Event& a, const Event& b) { return key_less(a.first, b.first); });
  const bool rounds_sorted =
      std::is_sorted(rounds.begin(), rounds.end(), [](const Detector::RoundAt& a, const Detector::RoundAt& b) { return key_less(a.at, b.at); });
  for (size_t p = 0; p < peaks.size(); ++p) {
    const TalkPeak& t = peaks[p];
    Clip c;
    c.start = back(t.peak, kTalkLead);
    const Key tail = key_less(t.fall, fwd(t.peak, kTalkTail)) ? t.fall : fwd(t.peak, kTalkTail);
    c.end = fwd(tail, kClipTail);
    c.talk_score = t.score;
    c.talk_peak = int(p);
    c.seats = t.seats;
    size_t e0 = 0, e1 = events.size();
    if (ev_sorted) {   // both bounds lie in the peak's epoch: the events between them are those the scan takes
      const Key lo = back(t.peak, kTalkEventReach);
      e0 = size_t(std::lower_bound(events.begin(), events.end(), lo, [](const Event& x, const Key& k) { return key_less(x.first, k); }) -
                  events.begin());
      e1 = size_t(std::upper_bound(events.begin(), events.end(), tail, [](const Key& k, const Event& x) { return key_less(k, x.first); }) -
                  events.begin());
    }
    for (size_t e = e0; e < e1; ++e) {
      const Event& x = events[e];
      if (x.first.epoch != t.peak.epoch || key_less(x.first, back(t.peak, kTalkEventReach)) || key_less(tail, x.first)) continue;
      add_event(c, e);
    }
    if (!c.events.empty()) c.both_bonus = 3.0;
    cand.push_back(c);
  }
  for (size_t e = 0; e < events.size(); ++e) {
    if (used[e]) continue;
    Clip c;
    c.start = back(events[e].first, kEventLead);
    c.end = fwd(events[e].last, kClipTail);
    add_event(c, e);
    cand.push_back(c);
  }
  // merge overlapping candidates (one epoch)
  std::sort(cand.begin(), cand.end(), [](const Clip& a, const Clip& b) { return key_less(a.start, b.start); });
  std::vector<Clip> m;
  for (Clip& c : cand) {
    if (!m.empty() && m.back().end.epoch == c.start.epoch && !key_less(m.back().end, c.start) &&
        gap(m.back().start, key_less(m.back().end, c.end) ? c.end : m.back().end) <= kClipMax) {
      Clip& b = m.back();
      if (key_less(b.end, c.end)) b.end = c.end;
      b.event_score += c.event_score;
      b.talk_score = std::max(b.talk_score, c.talk_score);
      if (c.talk_peak >= 0 && (b.talk_peak < 0 || peaks[size_t(c.talk_peak)].score > peaks[size_t(b.talk_peak)].score)) b.talk_peak = c.talk_peak;
      b.both_bonus = std::max(b.both_bonus, c.both_bonus);
      b.seats = uint8_t(b.seats | c.seats);
      b.events.insert(b.events.end(), c.events.begin(), c.events.end());
    } else {
      m.push_back(std::move(c));
    }
  }
  for (Clip& c : m) {
    std::sort(c.events.begin(), c.events.end());
    c.events.erase(std::unique(c.events.begin(), c.events.end()), c.events.end());
    if (!c.events.empty() && c.talk_peak >= 0) c.both_bonus = 3.0;   // a merge may join talk and events
    for (int e : c.events)
      if (std::find(c.kinds.begin(), c.kinds.end(), events[size_t(e)].kind) == c.kinds.end()) c.kinds.push_back(events[size_t(e)].kind);
    c.score = c.event_score + c.talk_score + c.both_bonus;
    if (!c.events.empty()) {
      c.game = events[size_t(c.events.front())].game;
      c.round = events[size_t(c.events.front())].round;
    } else {
      const Key at = c.talk_peak >= 0 ? peaks[size_t(c.talk_peak)].peak : c.start;
      if (rounds_sorted) {   // the last round start at or before `at`, as the scan finds it
        const auto r = std::upper_bound(rounds.begin(), rounds.end(), at, [](const Key& k, const Detector::RoundAt& x) { return key_less(k, x.at); });
        if (r != rounds.begin()) c.game = std::prev(r)->game, c.round = std::prev(r)->round;
      } else {
        for (const Detector::RoundAt& r : rounds)
          if (!key_less(at, r.at)) c.game = r.game, c.round = r.round;
      }
    }
  }
  std::stable_sort(m.begin(), m.end(), [](const Clip& a, const Clip& b) {
    if (a.score != b.score) return a.score > b.score;
    return key_less(a.start, b.start);
  });
  if (m.size() > kMaxClips) m.resize(kMaxClips);
  for (size_t r = 0; r < m.size(); ++r) m[r].rank = int(r + 1);
  return m;
}

// ── output ────────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {
std::string seats_json(uint8_t m) {
  std::string o = "[";
  for (int s = 0; s < kMaxPlayers; ++s)
    if ((m >> s) & 1u) o += (o.size() > 1 ? "," : "") + std::to_string(s);
  return o + "]";
}
std::string seats_text(uint8_t m) {
  std::string o;
  for (int s = 0; s < kMaxPlayers; ++s)
    if ((m >> s) & 1u) o += (o.empty() ? "P" : " P") + std::to_string(s + 1);
  return o.empty() ? "-" : o;
}
std::string key_json(const char* name, const Key& k) {
  char b[96];
  std::snprintf(b, sizeof b, "\"%s\":{\"epoch\":%u,\"n\":%u,\"s\":%.1f}", name, k.epoch, k.n, seconds_of(k.n));
  return b;
}
std::string mmss(uint32_t n) {
  const uint32_t t = uint32_t(seconds_of(n));
  char b[32];
  std::snprintf(b, sizeof b, "%u:%02u", t / 60u, t % 60u);
  return b;
}
}  // namespace

std::string to_json(const Detector& d, const std::vector<Event>& ev, const std::vector<TalkPeak>& peaks, const std::vector<Clip>& clips,
                    const std::vector<TalkMark>& marks, const std::string& source) {
  std::string o = "{\"version\":1,\"source\":\"";
  for (char c : source) {   // a file name: keep it printable JSON
    if (c == '"' || c == '\\') o += '\\';
    if (uint8_t(c) >= 0x20) o += c;
  }
  char b[256];
  std::snprintf(b, sizeof b, "\",\"updates\":%llu,\"prims\":%zu,\"overflow\":%s,\"talk_marks\":%zu,", (unsigned long long)d.updates(),
                d.prims().size(), d.overflow() ? "true" : "false", marks.size());
  o += b;
  const Detector::Totals& t = d.totals();
  auto arr = [&](const char* name, const std::array<uint32_t, kMaxPlayers>& a) {
    o += "\"";
    o += name;
    o += "\":[";
    for (int s = 0; s < kMaxPlayers; ++s) o += (s ? "," : "") + std::to_string(a[size_t(s)]);
    o += "],";
  };
  o += "\"totals\":{";
  arr("kills", t.kills);
  arr("deaths", t.deaths);
  arr("kick_kills", t.kick_kills);
  arr("throw_kills", t.throw_kills);
  arr("steals", t.steals);
  arr("goals", t.goals);
  o.back() = '}';
  o += ",\"rounds\":[";
  for (size_t i = 0; i < d.rounds().size(); ++i) {
    const Detector::RoundAt& r = d.rounds()[i];
    std::snprintf(b, sizeof b, "%s{\"game\":%u,\"round\":%d,", i ? "," : "", r.game, r.round);
    o += b + key_json("at", r.at) + "}";
  }
  o += "],\"events\":[";
  for (size_t i = 0; i < ev.size(); ++i) {
    const Event& e = ev[i];
    std::snprintf(b, sizeof b, "%s{\"i\":%zu,\"kind\":\"%s\",\"game\":%u,\"round\":%d,\"seat\":%d,\"count\":%d,\"score\":%.2f,\"seats\":", i ? "," : "",
                  i, kind_name(e.kind), e.game, e.round, int(e.seat), e.count, e.score);
    o += b + seats_json(e.seats) + "," + key_json("first", e.first) + "," + key_json("last", e.last) + "}";
  }
  o += "],\"talk_peaks\":[";
  for (size_t i = 0; i < peaks.size(); ++i) {
    const TalkPeak& p = peaks[i];
    std::snprintf(b, sizeof b, "%s{\"i\":%zu,\"density\":%.3f,\"max_at_once\":%d,\"score\":%.2f,\"seats\":", i ? "," : "", i, p.density,
                  p.max_at_once, p.score);
    o += b + seats_json(p.seats) + "," + key_json("rise", p.rise) + "," + key_json("peak", p.peak) + "," + key_json("fall", p.fall) + "}";
  }
  o += "],\"clips\":[";
  for (size_t i = 0; i < clips.size(); ++i) {
    const Clip& c = clips[i];
    std::snprintf(b, sizeof b, "%s{\"rank\":%d,\"game\":%u,\"round\":%d,\"score\":%.2f,\"parts\":{\"events\":%.2f,\"talk\":%.2f,\"both\":%.2f},",
                  i ? "," : "", c.rank, c.game, c.round, c.score, c.event_score, c.talk_score, c.both_bonus);
    o += b + key_json("start", c.start) + "," + key_json("end", c.end) + ",\"kinds\":[";
    for (size_t k = 0; k < c.kinds.size(); ++k) o += std::string(k ? "," : "") + "\"" + kind_name(c.kinds[k]) + "\"";
    o += "],\"seats\":" + seats_json(c.seats) + ",\"talk_peak\":" + std::to_string(c.talk_peak) + ",\"events\":[";
    for (size_t k = 0; k < c.events.size(); ++k) o += (k ? "," : "") + std::to_string(c.events[k]);
    o += "]}";
  }
  o += "]}";
  return o;
}

std::string to_text(const std::vector<Event>& ev, const std::vector<TalkPeak>& peaks, const std::vector<Clip>& clips) {
  std::string o;
  char b[320];
  std::snprintf(b, sizeof b, "Highlights: %zu clips (%zu events, %zu talk peaks)\n", clips.size(), ev.size(), peaks.size());
  o += b;
  for (const Clip& c : clips) {
    std::string kinds;
    for (Kind k : c.kinds) kinds += (kinds.empty() ? "" : "+") + std::string(kind_name(k));
    if (c.talk_peak >= 0) kinds += kinds.empty() ? "talk" : "+talk";
    std::snprintf(b, sizeof b, "%2d. game %u round %d  %s-%s (sets %u-%u)  score %.1f = events %.1f + talk %.1f + both %.1f  [%s]  %s\n",
                  c.rank, c.game, c.round, mmss(c.start.n).c_str(), mmss(c.end.n).c_str(), c.start.n, c.end.n, c.score, c.event_score,
                  c.talk_score, c.both_bonus, kinds.c_str(), seats_text(c.seats).c_str());
    o += b;
  }
  return o;
}

}  // namespace blt2::replay::hl
