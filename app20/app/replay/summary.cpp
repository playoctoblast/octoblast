// app20/app/replay/summary.cpp -- see summary.h ([3.7 P-OZET]).
#include "app/replay/summary.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace blt2::replay::summary {

namespace {
using hl::Kind;
using hl::Prim;

Key decisive(const Moment& m) {
  if (m.at.n != 0 && m.at.epoch == m.start.epoch) return m.at;
  Key k = m.end;   // the clip ends kClipTail after its last event
  k.n = k.n > m.start.n + hl::kClipTail ? k.n - hl::kClipTail : m.start.n;
  return k;
}

std::string clock_of(uint32_t ms) {
  char b[24];
  const uint32_t s = ms / 1000;
  std::snprintf(b, sizeof b, "%u:%02u", s / 60, s % 60);
  return b;
}

constexpr uint32_t s_(double seconds) { return hl::sets_of(seconds); }
uint8_t bit(int q) { return q >= 0 && q < 8 ? uint8_t(1u << q) : uint8_t(0); }
uint32_t back(uint32_t n, uint32_t d) { return n > d ? n - d : 0u; }
bool exits(Kind k) { return k == Kind::StealExit || k == Kind::StealExitLast || k == Kind::Freeloader; }
bool intervened(Kind k) { return k == Kind::KickKill || k == Kind::ThrowKill || k == Kind::KickDuel || k == Kind::MixedCombo; }

uint32_t apart(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

// The events of a row that get their own slow part: the strongest, then those far enough from every one already there. An event without a
// star (but the round's end) is the row's story only when the row has no other.
std::vector<hl::Event> acts_of(const Moment& m, uint32_t at) {
  std::vector<hl::Event> ev, out;
  for (const hl::Event& e : m.events)
    if (e.last.epoch == m.at.epoch || m.at.n == 0) ev.push_back(e);
  std::stable_sort(ev.begin(), ev.end(), [](const hl::Event& a, const hl::Event& b) {
    return rank(a.kind) != rank(b.kind) ? rank(a.kind) > rank(b.kind) : a.score != b.score ? a.score > b.score : a.last.n > b.last.n;
  });
  for (const hl::Event& e : ev) {
    if (out.size() == 3) break;
    if (!out.empty() && !hl::kind_starred(e.kind) && e.kind != Kind::LastStanding) continue;
    if (std::any_of(out.begin(), out.end(), [&](const hl::Event& o) { return apart(o.last.n, e.last.n) < s_(1.2); })) continue;
    out.push_back(e);
  }
  if (out.empty()) {
    hl::Event e;
    e.first.n = e.last.n = at;
    e.kind = Kind::DoubleDeath;
    out.push_back(e);
  }
  std::sort(out.begin(), out.end(), [](const hl::Event& a, const hl::Event& b) { return a.last.n < b.last.n; });
  return out;
}

// takes sorted, joined where they touch or leave less than 0.7 s out (a jump that short looks like a fault, not like an edit)
void tidy(Story* st) {
  std::sort(st->takes.begin(), st->takes.end(), [](const Take& a, const Take& b) { return a.from < b.from; });
  std::vector<Take> v;
  for (const Take& t : st->takes) {
    if (t.to <= t.from) continue;
    if (!v.empty() && t.from <= v.back().to + s_(0.7)) v.back().to = std::max(v.back().to, t.to);
    else v.push_back(t);
  }
  st->takes.swap(v);
  std::stable_sort(st->beats.begin(), st->beats.end(), [](const Beat& a, const Beat& b) { return a.at < b.at; });
}
bool inside(const Story& st, uint32_t n) {
  return std::any_of(st.takes.begin(), st.takes.end(), [&](const Take& t) { return n > t.from && n <= t.to; });
}

// one moment's story: every kind says what has to be seen before it and after it
Story story_of(const Moment& m, const Key& at, uint32_t last) {
  Story st;
  st.epoch = at.epoch;
  st.star = m.star;
  st.score = m.score;
  st.log = m.log;
  const uint32_t first = m.first;
  const auto take = [&](uint32_t n, uint32_t before, uint32_t after) {
    Take t{std::max(first, back(n, before)), std::min(last, n + after)};
    if (t.to > t.from) st.takes.push_back(t);
  };
  const auto beat = [&](Show show, uint32_t n, uint8_t mask, const hl::Event& e = {}) {
    if (n >= first && n <= last) st.beats.push_back(Beat{show, n, mask, e, 0});
  };
  const std::vector<hl::Event> acts = acts_of(m, at.n);
  uint32_t end_of_round = 0;   // the last elimination of a round that left one standing
  for (const hl::Event& e : acts) {
    const uint32_t n = e.last.n, f = std::min(e.first.n, n);
    const Kind k = e.kind;
    uint32_t before = s_(3.3), after = s_(1.9);   // a wide field, the 2.0..2.5 s approach, a breath; the slow part, the place it leaves
    if (exits(k)) {
      before = n - f + s_(k == Kind::Freeloader ? 4.0 : 2.8);   // the key's owner before (or the seat nobody looks at), the way, the exit
      after = s_(2.1);
      beat(Show::Key, f, bit(e.seat));
    } else if (k == Kind::ThiefKilled) {
      before = n - f + s_(2.8);
      after = s_(2.1);
      beat(Show::Key, f, e.victims);
    } else if (intervened(k)) {
      before = s_(4.3);
    } else if (k == Kind::MutualKill || k == Kind::TakeAlong || k == Kind::DoubleDeath || k == Kind::TripleDeath || k == Kind::MultiKill) {
      before = std::min(n - f, s_(3.0)) + s_(3.3);
      after = s_(2.1);
    } else if (k == Kind::KeyScramble) {
      uint32_t from = n;
      int left = 3;
      for (auto p = m.log.rbegin(); p != m.log.rend() && left > 0; ++p)
        if (p->what == Prim::Steal && p->at.n <= n && p->at.n >= f) from = p->at.n, --left;
      before = std::min(n - from, s_(4.0)) + s_(2.8);
    } else if (k == Kind::Streak) {
      uint32_t from = n;
      std::vector<const hl::PrimEv*> kills;
      for (const auto& p : m.log)
        if (p.what == Prim::Kill && p.seat == e.seat && p.at.n >= f && p.at.n <= n) kills.push_back(&p);
      int shown = 0;
      for (auto p = kills.rbegin(); p != kills.rend() && shown < 2; ++p) {
        if (n - (*p)->at.n <= s_(0.6)) continue;
        beat(Show::Fall, (*p)->at.n, bit((*p)->other));
        ++shown;
        if (from - (*p)->at.n <= s_(3.0) && from == n) before = n - (*p)->at.n + s_(2.0);
        else take((*p)->at.n, s_(1.1), s_(0.8));
        from = (*p)->at.n;
      }
    } else if (k == Kind::LastStanding) {
      after = s_(3.7);   // the field opens around the one who is left
      end_of_round = n;
    } else if (k == Kind::Unlucky) {
      before = s_(5.0);  // "he is surely out"
      after = s_(2.8);   // the exit, empty
      for (auto p = m.log.rbegin(); p != m.log.rend(); ++p) {
        if ((p->what != Prim::KeyTake && p->what != Prim::Steal) || p->seat != e.seat || p->at.n >= n) continue;
        beat(Show::Key, p->at.n, bit(e.seat));
        if (n - p->at.n <= s_(7.0)) before = std::max(before, n - p->at.n + s_(1.6));
        else take(p->at.n, s_(1.5), s_(1.2));
        break;
      }
    }
    take(n, before, after);
    beat(Show::Act, n, 0, e);
  }
  tidy(&st);
  if (end_of_round != 0) {   // the joke of the scene is the others falling one by one (owner, 18 Dec 2026)
    std::vector<uint32_t> falls;
    int want = 3;
    for (auto p = m.log.rbegin(); p != m.log.rend() && want > 0; ++p) {
      if (p->what != Prim::Death || p->at.n + s_(0.6) > end_of_round || p->at.n < first) continue;
      --want;
      beat(Show::Fall, p->at.n, bit(p->seat));
      if (!inside(st, p->at.n)) falls.push_back(p->at.n);
    }
    std::sort(falls.begin(), falls.end());
    for (size_t i = 0; i < falls.size(); ++i) take(falls[i], s_(i == 0 ? 1.6 : 1.1), s_(0.8));
    tidy(&st);
  }
  return st;
}

uint64_t frames_of(const std::vector<Story>& v) {
  return std::accumulate(v.begin(), v.end(), uint64_t(0), [](uint64_t a, const Story& s) { return a + s.frames(); });
}

}  // namespace

// which of two events of (nearly) the same moment tells it. The other one is on the same pictures and in the caption
int rank(Kind k) {
  switch (k) {
    case Kind::Unlucky: return 9;
    case Kind::Freeloader:
    case Kind::StealExitLast: return 8;
    case Kind::LastStanding: return 7;
    case Kind::KickDuel:
    case Kind::MixedCombo:
    case Kind::KickKill:
    case Kind::ThiefKilled:   // the key on the ground tells more than who else died with him
    case Kind::ThrowKill: return 6;
    case Kind::MutualKill:
    case Kind::TakeAlong:
    case Kind::TripleDeath:
    case Kind::MultiKill: return 5;
    case Kind::Streak: return 4;
    case Kind::StealExit: return 3;
    case Kind::DoubleDeath: return 2;
    case Kind::KeyScramble: return 1;
  }
  return 0;
}

uint32_t Story::frames() const {
  double n = 0;
  for (const Take& t : takes) n += t.to - t.from;
  n = n * kPicturesPerSet - double(kDissolveFrames) * double(takes.empty() ? 0 : takes.size() - 1);
  for (const Beat& b : beats) n += b.show == Show::Act ? kSlowCost : 0;
  return uint32_t(std::max(0.0, n) + 0.5);
}

double Story::pictures(const std::vector<hl::ClockMark>& clock, bool any_epoch) const {
  constexpr double fps = hl::kSetsPerSecond;
  double n = -double(kDissolveFrames) * double(takes.empty() ? 0 : takes.size() - 1);
  for (const Take& t : takes) {
    const auto at = [&](uint32_t set) { return hl::pictures_between(clock, Key{epoch, t.from}, Key{epoch, set}, any_epoch); };
    n += at(t.to);
    double first = 0, last = -1e9;   // the slow part so far, as direction.cpp timeline() lays them: two that would touch are one, or the later is left out
    for (const Beat& b : beats) {
      if (b.show != Show::Act || b.at <= t.from || b.at > t.to) continue;
      uint32_t from = b.at;            // several who fall within 0.6 s: the slow part starts at the first
      for (const hl::PrimEv& p : log)
        if (p.what == hl::Prim::Death && ((b.event.victims | b.event.seats) >> p.seat & 1) && p.at.n < from && p.at.n + s_(0.6) >= b.at && p.at.n >= b.event.first.n)
          from = std::max(p.at.n, t.from);
      const double a = at(from), z = at(b.at);
      // two events the camera cannot both be at (direction.cpp direct()): one of them passes at normal speed. Where they are is only known while
      // the film is made; across half the field the camera takes about 1.3 s, and it has 0.6 s more than lies between them
      if (last >= 0 && at(std::max(std::min(b.event.first.n, b.at), t.from)) - last + .6 * fps < 1.3 * fps) continue;
      if (a - last < 1.08 * fps) {
        if (z - first <= .9 * fps) n += 2 * (z - last), last = z;
        continue;
      }
      n += kSlowCost + 2 * (z - a);
      first = a, last = z;
    }
  }
  return std::max(0.0, n);
}

std::vector<Story> stories(const std::vector<Moment>& ms, const Key& end) {
  std::vector<Story> out;
  for (size_t i = 0; i < ms.size(); ++i) {
    const Key at = decisive(ms[i]);
    uint32_t last = ms[i].last ? ms[i].last : UINT32_MAX - s_(60);
    if (end.n != 0 && end.epoch == at.epoch) last = std::min(last, end.n);
    Story st = story_of(ms[i], at, last);
    if (st.takes.empty()) {   // at the very end of the recording: one set, never no window
      const uint32_t n = std::min(at.n, last);
      st.takes.push_back(Take{back(n, 1), std::max(n, 1u)});
    }
    st.moments = {i};
    st.starts = {st.takes.front().from};
    if (!out.empty() && out.back().epoch == st.epoch && ms[out.back().moments.back()].round == ms[i].round &&
        !out.back().takes.empty()) {
      // The moment before is of the same round. Nothing is shown twice, and the film never goes back in time: a last-standing story whose
      // eliminations are in the moment before it goes on from there, so the two are one story.
      Story& p = out.back();
      const uint32_t done = p.takes.back().to;
      bool dropped = false;
      std::vector<Take> left;
      for (const Take& t : st.takes) {
        if (t.to <= done || (t.from < done && t.to <= done + s_(0.7))) dropped = true;
        else left.push_back(t);
      }
      if (dropped || (!left.empty() && left.front().from <= done + s_(0.7))) {
        const int index = int(p.moments.size());
        p.starts.push_back(left.empty() ? done : std::max(done, left.front().from));
        p.moments.push_back(i);
        p.star = p.star || st.star;
        p.score = std::max(p.score, st.score);
        for (Take t : left) {
          t.from = std::max(t.from, done);
          p.takes.push_back(t);
        }
        for (Beat b : st.beats) {
          b.moment = index;
          const bool known = b.show != Show::Act && std::any_of(p.beats.begin(), p.beats.end(), [&](const Beat& x) { return apart(x.at, b.at) < s_(0.6); });
          if (!known) p.beats.push_back(std::move(b));
        }
        tidy(&p);
        continue;
      }
    }
    out.push_back(std::move(st));
  }
  for (Story& st : out)   // only what is on the screen
    st.beats.erase(std::remove_if(st.beats.begin(), st.beats.end(), [&](const Beat& b) { return !inside(st, b.at); }), st.beats.end());
  return out;
}

uint64_t Plan::out_frames() const { return frames_of(stories); }

uint32_t Plan::total_ms() const {
  if (stories.empty()) return 0;
  return uint32_t(double(out_frames() + kCardFrames) * 1000.0 / hl::kSetsPerSecond + 0.5);
}

uint32_t Plan::shown_ms(const std::vector<hl::ClockMark>& clock, bool any_epoch) const {
  if (clock.empty() || stories.empty()) return total_ms();
  double n = kCardFrames;
  for (const Story& s : stories) n += s.pictures(clock, any_epoch);
  return uint32_t(std::min(n, double(kMaxFrames)) * 1000.0 / hl::kSetsPerSecond + 0.5);   // the job leaves out what passes it (direction.h Ledger)
}

Plan pick(const std::vector<Moment>& all, const Key& end, const Targets& t) {
  Plan plan;
  const auto chosen = [&](std::vector<size_t> sel) {   // the match's order
    std::stable_sort(sel.begin(), sel.end(), [&](size_t a, size_t b) { return hl::key_less(decisive(all[a]), decisive(all[b])); });
    std::vector<Moment> v;
    for (size_t i : sel) v.push_back(all[i]);
    return v;
  };
  const auto cost = [&](const std::vector<size_t>& sel) { return double(frames_of(summary::stories(chosen(sel), end))) / hl::kSetsPerSecond + t.card_s; };
  std::vector<size_t> stars, others;
  for (size_t i = 0; i < all.size(); ++i) (all[i].star ? stars : others).push_back(i);
  plan.stars = int(stars.size());
  // the best first; a tie: the earlier one
  const auto better = [&](size_t a, size_t b) { return all[a].score != all[b].score ? all[a].score > all[b].score : hl::key_less(all[a].start, all[b].start); };
  std::stable_sort(stars.begin(), stars.end(), better);
  std::stable_sort(others.begin(), others.end(), better);
  std::vector<size_t> sel = stars;
  while (sel.size() > 1 && cost(sel) > t.max_s) {   // too many ★: the lowest-scored goes, whole, and the log says so
    const Moment& m = all[sel.back()];
    char b[160];
    std::snprintf(b, sizeof b, "star moment of round %d (row %zu, score %.1f) left out: the stars alone pass %.0f s", m.round, m.row, m.score, t.max_s);
    plan.log.push_back(b);
    sel.pop_back();
    ++plan.stars_dropped;
  }
  for (size_t i : others) {   // then the best others, only while the video is short
    if (!sel.empty() && cost(sel) >= t.min_s) break;
    sel.push_back(i);
    if (cost(sel) > t.max_s) sel.pop_back();
  }
  if (sel.empty()) return plan;
  plan.chosen = chosen(sel);
  plan.stories = summary::stories(plan.chosen, end);
  char b[160];
  std::snprintf(b, sizeof b, "%zu moments (%d of %d stars), %zu stories, %s", plan.chosen.size(), plan.stars - plan.stars_dropped, plan.stars,
                plan.stories.size(), clock_of(plan.total_ms()).c_str());
  plan.log.push_back(b);
  return plan;
}

View view_at(float cx, float cy, float z) {
  z = std::max(1.0f, z);
  View v;
  v.w = float(kPicW) / z;
  v.h = float(kPicH) / z;
  v.x = std::clamp(cx - v.w / 2, 0.0f, float(kPicW) - v.w);
  v.y = std::clamp(cy - v.h / 2, 0.0f, float(kPicH) - v.h);
  return v;
}

// ── the end card ───────────────────────────────────────────────────────────────────────────────────────────────────

EndCard end_card(const std::vector<hl::GameCard>& games) {
  EndCard c;
  if (games.empty()) return c;
  c.known = true;
  std::array<uint32_t, 8> wins{}, kills{}, streak{}, steals{}, combo{};
  for (const hl::GameCard& g : games) {
    ++c.games;
    c.rounds += g.rounds;
    c.key_mode = c.key_mode || g.key_mode;
    for (int s = 0; s < std::min<int>(g.players, 8); ++s) {
      const hl::CardSeat& x = g.seat[size_t(s)];
      wins[size_t(s)] += x.wins, kills[size_t(s)] += x.kills, steals[size_t(s)] += x.steals, combo[size_t(s)] += x.combo;
      streak[size_t(s)] = std::max<uint32_t>(streak[size_t(s)], x.streak);
    }
  }
  const hl::GameCard& last = games.back();
  c.teams = last.teams;
  for (int s = 0; s < 8; ++s) c.seat_team[size_t(s)] = last.teams && s < last.players ? last.seat[size_t(s)].team : int8_t(-1);
  const auto most = [&](const std::array<uint32_t, 8>& v, uint32_t min, uint8_t* seats) {
    uint32_t best = 0;
    for (uint32_t x : v) best = std::max(best, x);
    *seats = 0;
    if (best < min) return uint32_t(0);
    for (int s = 0; s < 8; ++s)
      if (v[size_t(s)] == best) *seats = uint8_t(*seats | (1u << s));
    return best;
  };
  c.wins = most(wins, 1, &c.winners);
  if (c.winners != 0 && c.teams) {   // one team: its colour
    int8_t t = -2;
    for (int s = 0; s < 8; ++s)
      if ((c.winners >> s) & 1u) t = (t == -2 || t == c.seat_team[size_t(s)]) ? c.seat_team[size_t(s)] : int8_t(-1);
    c.team = t < 0 ? int8_t(-1) : t;
  }
  CardLine l;
  if ((l.value = most(kills, 1, &l.seats)) != 0) l.kind = 1, c.lines.push_back(l);
  if ((l.value = most(streak, 2, &l.seats)) != 0) l.kind = 2, c.lines.push_back(l);
  if (c.key_mode && (l.value = most(steals, 1, &l.seats)) != 0) l.kind = 3, c.lines.push_back(l);
  else if ((l.value = most(combo, 1, &l.seats)) != 0) l.kind = 4, c.lines.push_back(l);
  return c;
}

std::string card_title(Lang lang, const EndCard& c) {
  const bool tr = lang == Lang::Tr;
  if (!c.known) return tr ? "Maç özeti" : "Match summary";
  if (c.winners == 0) return tr ? "Kazanan yok" : "No winner";
  int n = 0;
  for (uint8_t m = c.winners; m; m = uint8_t(m & (m - 1))) ++n;
  if (n == 1) return tr ? "Kazanan" : "Winner";
  if (c.teams && c.team >= 0) return tr ? "Kazanan takım" : "Winning team";
  return tr ? "Berabere" : "Tied";
}

std::string seat_list(uint8_t seats, const std::array<std::string, 8>& names) {
  std::string s;
  for (int a = 0; a < 8; ++a) {
    if (!((seats >> a) & 1u)) continue;
    const std::string& n = names[size_t(a)];
    s += (s.empty() ? "" : ", ") + (n.empty() ? "P" + std::to_string(a + 1) : n);
  }
  return s;
}

std::string card_line_text(Lang lang, const CardLine& l, const std::array<std::string, 8>& names) {
  const bool tr = lang == Lang::Tr;
  const char* what = "";
  switch (l.kind) {
    case 1: what = tr ? "En çok öldüren" : "Most kills"; break;
    case 2: what = tr ? "En uzun seri" : "Longest streak"; break;
    case 3: what = tr ? "En çok anahtar çalan" : "Most key steals"; break;
    case 4: what = tr ? "En çok kombo" : "Most combos"; break;
    default: return "";
  }
  return std::string(what) + ": " + seat_list(l.seats, names) + " (" + std::to_string(l.value) + ")";
}

std::string file_name(const std::string& replay_stem) {
  std::string room, date;
  // a device recording's stem: "YYYYMMDD-HHMMSS_<room>" (replay_store.cpp file_name_for)
  const bool dated = replay_stem.size() >= 16 && replay_stem[8] == '-' && replay_stem[15] == '_' &&
                     std::all_of(replay_stem.begin(), replay_stem.begin() + 8, [](char ch) { return ch >= '0' && ch <= '9'; }) &&
                     std::all_of(replay_stem.begin() + 9, replay_stem.begin() + 15, [](char ch) { return ch >= '0' && ch <= '9'; });
  if (dated) {
    room = replay_stem.substr(16);
    date = replay_stem.substr(0, 13);   // YYYYMMDD-HHMM
  } else {
    room = replay_stem;
  }
  std::string s;
  for (char ch : room) {   // as moments::file_name
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    s += ok ? ch : '-';
    if (s.size() >= 64) break;
  }
  if (s.empty()) s = "mac";
  return s + "-ozet" + (date.empty() ? std::string() : "-" + date) + ".mp4";
}

}  // namespace blt2::replay::summary
