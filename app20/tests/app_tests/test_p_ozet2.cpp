// app20/tests/app_tests/test_p_ozet2.cpp -- [3.7 P-OZET2, P-OZET3] «Maç özeti»: what a moment's story shows and how it is filmed
// (app/replay/summary.h, direction.h; docs/v37/P-OZET3.md). A synthetic round of 8 seats: pictures, positions, deaths, a key and an exit.
#include "app/replay/direction.h"
#include "test_main.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

using namespace blt2;
namespace {
namespace d = replay::summary;
namespace hl = replay::hl;
using hl::Kind;
using hl::Prim;
constexpr double fps = hl::kSetsPerSecond;
constexpr uint32_t s_(double seconds) { return hl::sets_of(seconds); }

struct Round {
  std::vector<d::Source> src;
  d::Moment m;
  int stride;
  explicit Round(int stride_ = 1, uint32_t at = 1500) : src(size_t(2400 * stride_)), stride(stride_) {
    for (int i = 0; i < int(src.size()); ++i) {
      auto& f = src[size_t(i)];
      f.set = 1 + uint32_t(i / stride);
      f.ram.valid = true;
      f.ram.n_players = 8;
      for (int q = 0; q < 8; ++q) {
        auto& p = f.ram.slot[size_t(q)];
        p.valid = true;
        p.x = int16_t(q == 0 ? 216 : 40 + 14 * q);   // seat 0 far from the others
        p.y = int16_t(q == 0 ? 330 : 48 + 8 * q);
      }
    }
    m.at = {7, at};
    m.start = {7, at - s_(5)};
    m.end = {7, at + s_(3)};
    m.star = true;
    m.round = 1;
    m.first = 1, m.last = 2400;
  }
  hl::Event& event(Kind kind, uint32_t last, uint32_t first = 0) {
    hl::Event e;
    e.kind = kind;
    e.first = {7, first ? first : last};
    e.last = {7, last};
    e.seat = 0;
    e.score = 3;
    m.events.push_back(e);
    m.score += 3;
    return m.events.back();
  }
  void prim(Prim what, uint32_t set, int seat, int other = -1) {
    hl::PrimEv p{what, {7, set}, 1, 1, int8_t(seat), int8_t(other)};
    m.log.insert(std::upper_bound(m.log.begin(), m.log.end(), p, [](const auto& a, const auto& b) { return a.at.n < b.at.n; }), p);
  }
  // the seat starts to die `early` sets before the card counts it
  void death(int q, uint32_t set, int killer = 0, uint32_t early = 1) {
    prim(Prim::Death, set, q, killer);
    if (killer != q) prim(Prim::Kill, set, killer, q);
    for (auto& f : src) {
      if (f.set < set - early) continue;
      auto& p = f.ram.slot[size_t(q)];
      p.alive = false;
      p.dying = true;
      if (f.set > set + 60) p.visible = false;
    }
  }
  void place(int q, uint32_t from, int x, int y) {
    for (auto& f : src)
      if (f.set >= from) f.ram.slot[size_t(q)].x = int16_t(x), f.ram.slot[size_t(q)].y = int16_t(y + 8);
  }
  d::Story story() const { return d::stories({m}, hl::Key{7, 2400}).front(); }
  d::Film film(const d::Story& st) const {
    d::Film f;
    for (const auto& t : st.takes) {
      f.start.push_back(int(f.src.size()));
      for (const auto& s : src)
        if (s.set > t.from && s.set <= t.to) f.src.push_back(s);
    }
    return f;
  }
  d::Edit edit(size_t look = 0) const {
    const auto st = story();
    return d::direct(film(st), st, d::look_of(look, 9, st));
  }
};

void bounds(const d::Edit& e) {   // the picture's edges and the camera's limits
  const auto& a = e.frames;
  double vx = 0, vy = 0, vz = 0;
  CHECK(!a.empty());
  for (size_t i = 0; i < a.size(); ++i) {
    const auto& f = a[i];
    CHECK(f.z >= 1 && f.z <= 2.05);
    CHECK(std::abs(f.x - 128) + 128 / f.z <= 128.00001);
    CHECK(std::abs(f.y - 192) + 192 / f.z <= 192.00001);
    if (!i) continue;
    const auto& p = a[i - 1];
    CHECK(f.source >= p.source);
    const double dx = f.x - p.x, dy = f.y - p.y, dz = f.z - p.z;
    CHECK(std::hypot(dx, dy) * fps <= 180 && std::abs(dz) * fps <= 1.8);
    CHECK(std::hypot(dx - vx, dy - vy) * fps * fps <= 800 && std::abs(dz - vz) * fps * fps <= 9);
    vx = dx, vy = dy, vz = dz;
  }
}
bool in_view(const d::Frame& f, double x, double y) { return std::abs(x - f.x) <= 128 / f.z + 1e-6 && std::abs(y - f.y) <= 192 / f.z + 1e-6; }
// the set-up's approach: wide, 2.0 to 2.5 s, over before the event
void approach(const d::Edit& e) {
  CHECK(e.approach_from >= 0 && !e.hits.empty());
  if (e.approach_from < 0 || e.hits.empty()) return;
  const double s = (e.approach_to - e.approach_from) / fps;
  CHECK(s >= 1.99 && s <= 2.6);
  CHECK(e.approach_to < e.hits[0].video);
  CHECK(e.frames[size_t(e.approach_from)].z <= 1.27);
}
const d::Frame& at(const d::Edit& e, int j) { return e.frames[size_t(std::clamp(j, 0, int(e.frames.size()) - 1))]; }
}  // namespace

TEST(p_ozet2_clocks) {
  for (int stride : {1, 2}) {
    Round r(stride);
    r.event(Kind::MultiKill, 1500).victims = 2;
    r.death(1, 1500);
    const auto e = r.edit();
    bounds(e);
    const auto& a = e.frames;
    CHECK(e.hits.size() == 1);
    if (e.hits.empty()) continue;
    const int t = e.hits[0].video;
    CHECK_EQ(r.film(r.story()).src[size_t(e.hits[0].source)].set, 1499u);
    CHECK(std::abs((a[61].source - a[0].source) / 61. - 1) <= .02);
    CHECK(std::abs((at(e, t + 60).source - at(e, t - 42).source) / 102. - 1. / 3) <= .02);
    int in = 0, out = 0, flat = 0;
    for (size_t j = 1; j < a.size(); ++j) {
      if (a[j].speed == 1. / 3) ++flat;
      if (a[j].speed < a[j - 1].speed) CHECK(int(j) < t);
      if (a[j].speed > a[j - 1].speed) CHECK(int(j) > t);
      if (a[j].speed > 1. / 3 && a[j].speed < 1) (int(j) < t ? in : out)++;
    }
    CHECK(std::abs(in - .36 * fps) <= 1 && std::abs(out - .36 * fps) <= 1);
    CHECK(std::abs(flat - 1.8 * fps) <= 1);
    const auto again = r.edit();   // the same recording, the same film
    CHECK(again.frames.size() == a.size());
    for (size_t j = 0; j < a.size() && j < again.frames.size(); ++j)
      CHECK(a[j].source == again.frames[j].source && a[j].x == again.frames[j].x && a[j].y == again.frames[j].y && a[j].z == again.frames[j].z);
  }
}

// ruling 407: the joke of a last-standing scene is the others falling one by one, then the last one, then the one who is left
TEST(p_ozet3_last_standing_shows_the_falls) {
  Round r;
  const uint32_t falls[] = {300, 500, 700, 900, 1200, 1490, 1500};
  for (int q = 1; q < 8; ++q) r.death(q, falls[q - 1]);
  auto& e = r.event(Kind::LastStanding, 1500);
  e.seats = 1;
  const auto st = r.story();
  int shown = 0;
  for (const auto& b : st.beats) shown += b.show == d::Show::Fall ? 1 : 0;
  CHECK_EQ(shown, 3);   // 700, 900, 1200
  CHECK_EQ(st.takes.size(), size_t(4));
  for (uint32_t n : {700u, 900u, 1200u, 1490u, 1500u})
    CHECK(std::any_of(st.takes.begin(), st.takes.end(), [&](const auto& t) { return t.from + 40 <= n && t.to >= n + 40; }));
  const auto film = r.film(st);
  const auto edit = r.edit();
  bounds(edit);
  approach(edit);
  for (uint32_t n : {700u, 900u, 1200u}) {   // each fall at normal speed, in the picture
    const int i = int(std::find_if(film.src.begin(), film.src.end(), [&](const auto& s) { return s.set == n; }) - film.src.begin());
    const auto f = std::find_if(edit.frames.begin(), edit.frames.end(), [&](const auto& x) { return x.source == i; });
    CHECK(f != edit.frames.end() && f->speed == 1);
    const auto& p = film.src[size_t(i)].ram.slot[n == 700 ? 3 : n == 900 ? 4 : 5];
    if (f != edit.frames.end()) CHECK(in_view(*f, p.x, p.y - 8));
  }
  CHECK_EQ(edit.hits.size(), size_t(1));
  const int t = edit.hits[0].video;
  CHECK(at(edit, t).speed == 1. / 3 && at(edit, t).z > 1.2 && (at(edit, t).mask & 0xC0) == 0xC0);
  CHECK(std::any_of(edit.frames.begin() + t + 60, edit.frames.end(), [](const auto& f) { return f.mask == 1 && f.z > 1.1 && in_view(f, 216, 322); }));
  CHECK(at(edit, 1 << 20).z < 1.05);   // the field has opened
  // nobody left to show (no place known): the camera does not go looking for somebody else
  for (auto& f : r.src) f.ram.slot[0].visible = false;
  for (const auto& f : r.edit().frames) CHECK(!(f.mask & 1));
}

// a story never shows a set twice and never goes back: the eliminations the moment before has shown make the two one story
TEST(p_ozet3_one_round_one_story) {
  Round r;
  const uint32_t falls[] = {300, 700, 900, 905, 1200, 1490, 1500};
  for (int q = 1; q < 8; ++q) r.death(q, falls[q - 1]);
  r.event(Kind::LastStanding, 1500).seats = 1;
  d::Moment first = r.m;
  first.at = {7, 905};
  first.events.clear();
  hl::Event two;
  two.kind = Kind::DoubleDeath, two.first = {7, 900}, two.last = {7, 905}, two.seats = 0x18;
  first.events = {two};
  const auto v = d::stories({first, r.m}, hl::Key{7, 2400});
  CHECK_EQ(v.size(), size_t(1));
  CHECK(v[0].moments.size() == 2 && v[0].starts.size() == 2 && v[0].starts[1] > v[0].starts[0]);
  for (size_t i = 1; i < v[0].takes.size(); ++i) CHECK(v[0].takes[i].from >= v[0].takes[i - 1].to);
  int acts = 0;
  for (const auto& b : v[0].beats) acts += b.show == d::Show::Act ? 1 : 0;
  CHECK_EQ(acts, 2);
  first.round = 2, first.first = first.last = 0;   // another round: another story
  CHECK_EQ(d::stories({first, r.m}).size(), size_t(2));
}

TEST(p_ozet2_groups) {
  for (Kind k : {Kind::MultiKill, Kind::DoubleDeath, Kind::TripleDeath}) {
    Round r;
    auto& ev = r.event(k, 1500, k == Kind::DoubleDeath ? 1488 : 1476);
    const bool two = k == Kind::DoubleDeath;
    ev.seats = two ? 6 : k == Kind::MultiKill ? 15 : 14;
    ev.victims = k == Kind::MultiKill ? 14 : 0;
    if (!two) r.death(3, 1476);
    r.death(2, 1488);
    r.death(1, 1500);
    const auto e = r.edit();
    bounds(e);
    approach(e);
    CHECK_EQ(e.hits.size(), size_t(1));
    if (e.hits.empty()) continue;
    const int t = e.hits[0].video;
    for (int j = t - 24; j <= t + 24; ++j) {
      CHECK(at(e, j).mask == (two ? 6 : 14) && at(e, j).z > 1.3);
      for (int q = 1; q <= (two ? 2 : 3); ++q) CHECK(in_view(at(e, j), 40 + 14 * q, 40 + 8 * q));
    }
    // every death of the group is in the slow part
    const auto film = r.film(r.story());
    for (uint32_t n : {two ? 1487u : 1475u, 1487u, 1499u})
      CHECK(std::any_of(e.frames.begin(), e.frames.end(), [&](const auto& f) { return film.src[size_t(f.source)].set == n && f.speed <= .3334; }));
  }
}

TEST(p_ozet2_interventions_and_kills) {
  for (Kind k : {Kind::KickKill, Kind::ThrowKill, Kind::KickDuel, Kind::MixedCombo, Kind::ThiefKilled, Kind::Streak, Kind::MutualKill, Kind::TakeAlong}) {
    Round r;
    r.place(0, 0, 216, 80);   // near enough to go from the one who sends the bomb to where it ends
    const bool own = k == Kind::TakeAlong || k == Kind::MutualKill;
    auto& ev = r.event(k, 1500, own ? 1440 : k == Kind::Streak ? 1100 : k == Kind::ThiefKilled ? 1380 : 1500);
    ev.victims = own ? 2 : k == Kind::Streak ? 0x0E : 2;
    ev.seats = uint8_t(ev.victims | 1);
    if (k == Kind::KickDuel || k == Kind::MixedCombo) {
      r.prim(k == Kind::KickDuel ? Prim::BombKick : Prim::BombThrow, 1500, 3, 1);
      r.prim(Prim::BombKick, 1500, 0, 1);
    }
    if (k == Kind::ThiefKilled) r.prim(Prim::Steal, 1380, 1);
    if (k == Kind::Streak) r.death(3, 1100), r.death(2, 1300);
    if (own) {
      r.death(1, 1440);
      r.death(0, 1500, k == Kind::TakeAlong ? 0 : 1);
    } else {
      r.death(1, 1500);
    }
    r.death(5, 1500, 4);   // somebody else, at the same moment: not this story's
    const auto e = r.edit();
    bounds(e);
    approach(e);
    CHECK_EQ(e.hits.size(), size_t(1));
    if (e.hits.empty()) continue;
    const auto& f = at(e, e.hits[0].video);
    CHECK((f.mask & (own ? 1 : 2)) && !(f.mask & 0x20));
    CHECK(f.z > 1.12);   // two who die far apart are both in the picture
    if (k == Kind::KickKill || k == Kind::ThrowKill || k == Kind::KickDuel || k == Kind::MixedCombo) {   // first the one who sends the bomb
      CHECK(std::any_of(e.frames.begin(), e.frames.end(), [](const auto& q) { return q.role == std::string("actor") && (q.mask & 1) && in_view(q, 216, 80); }));
    }
    if (k == Kind::Streak) CHECK_EQ(r.story().beats.size(), size_t(3));   // the kills before, then the last one
  }
}

TEST(p_ozet2_keys) {
  for (Kind k : {Kind::StealExit, Kind::StealExitLast, Kind::Freeloader, Kind::KeyScramble}) {
    Round r;
    const bool scramble = k == Kind::KeyScramble;
    const uint32_t steal = 1400;
    r.event(k, 1500, steal).seats = 1;
    r.prim(k == Kind::Freeloader ? Prim::KeyTake : Prim::Steal, steal, scramble ? 2 : 0);
    if (scramble) r.prim(Prim::Steal, 1450, 1);
    r.prim(scramble ? Prim::Steal : Prim::Goal, 1500, 0);
    for (auto& f : r.src) {
      const int w = std::clamp(int(f.set) - int(steal), 0, 100);
      f.ram.slot[0].x = int16_t(42 + w * 3 / 2);
      f.ram.slot[0].y = 128;
      f.ram.slot[4].x = 60, f.ram.slot[4].y = 128;
      f.holders = f.set >= steal ? 1 : k == Kind::Freeloader ? 0 : 0x10;   // seat 4 had it
      f.goals[0] = !scramble && f.set >= 1502;
      f.doorX = 192, f.doorY = 120;
    }
    const auto e = r.edit();
    bounds(e);
    approach(e);
    CHECK_EQ(e.hits.size(), size_t(1));
    if (e.hits.empty()) continue;
    const auto film = r.film(r.story());
    const auto& t = at(e, e.hits[0].video);
    CHECK(t.mask & 1);
    CHECK_EQ(film.src[size_t(e.hits[0].source)].set, scramble ? 1500u : 1502u);
    if (scramble) continue;
    bool owner = false;
    for (const auto& f : e.frames) {
      const auto& s = film.src[size_t(f.source)];
      owner = owner || (s.set < steal && f.z > 1.2 && (f.mask & 0x10));
      if (s.set >= steal && s.set <= 1502) CHECK(f.z > 1 && in_view(f, s.ram.slot[0].x, s.ram.slot[0].y - 8));   // the runner, all the way
    }
    CHECK(owner == (k != Kind::Freeloader));   // who had the key before
    CHECK(in_view(t, 192, 120));
  }
}

// the one who sends the bomb is at the other end of the field: both are in the wide shot, then the camera is at the blast in time
TEST(p_ozet3_far_hitter) {
  Round r;
  auto& ev = r.event(Kind::ThrowKill, 1500);
  ev.victims = 2, ev.seats = 3;
  r.prim(Prim::BombThrow, 1500, 0, 1);
  r.death(1, 1500);
  const auto e = r.edit();
  bounds(e);
  approach(e);
  CHECK(!e.hits.empty() && at(e, e.hits[0].video).z > 1.4 && at(e, e.hits[0].video).mask == 2);
  CHECK(in_view(at(e, 30), 216, 322) && in_view(at(e, 30), 54, 48));
}

// a story that goes on after an event: the field opens again, the camera does not stay on the place everybody has left
TEST(p_ozet3_between_two_events) {
  Round r;
  r.event(Kind::MultiKill, 1000, 1000).victims = 6;
  auto& two = r.event(Kind::KickKill, 1500);
  two.victims = two.seats = 8;
  r.death(1, 1000);
  r.death(2, 998);
  r.death(3, 1500);
  const auto e = r.edit();
  bounds(e);
  CHECK_EQ(e.hits.size(), size_t(2));
  if (e.hits.size() != 2) return;
  double wide = 9;
  for (int j = e.hits[0].video; j < e.hits[1].video; ++j) wide = std::min(wide, at(e, j).z);
  CHECK(wide < 1.1 && at(e, e.hits[1].video).z > 1.15);
}

// «Bahtsız» (ruling 410): the exit is in the picture before he dies, empty; and it is still there afterwards
TEST(p_ozet3_unlucky) {
  Round r;
  auto& e = r.event(Kind::Unlucky, 1500);
  e.seats = e.victims = 1;
  r.prim(Prim::KeyTake, 900, 0);
  r.death(0, 1500, 0);
  r.prim(Prim::DoorDeath, 1500, 0);
  for (auto& f : r.src) {
    f.ram.slot[0].x = int16_t(std::clamp(216 - (int(f.set) - 1300), 88, 216));
    f.ram.slot[0].y = 328;
    f.holders = f.set >= 900 && f.set < 1499 ? 1 : 0;
    f.doorX = 48, f.doorY = 320;
  }
  const auto st = r.story();
  CHECK_EQ(st.takes.size(), size_t(2));   // he takes the key, long before; the way to the exit
  const auto a = r.edit();
  bounds(a);
  approach(a);
  CHECK(!a.hits.empty() && a.hits[0].shot == std::string("door"));
  if (a.hits.empty()) return;
  const int t = a.hits[0].video;
  for (int j = t - int(1.5 * fps); j <= t + int(1.0 * fps); ++j) CHECK(in_view(at(a, j), 48, 320));
  for (int j = t - 40; j <= t + 40; ++j) CHECK(in_view(at(a, j), r.film(st).src[size_t(at(a, j).source)].ram.slot[0].x, 320));
}

TEST(p_ozet2_loss_and_edges) {
  Round r;
  auto& ev = r.event(Kind::DoubleDeath, 1500);
  ev.seats = 6;
  r.death(1, 1500);
  r.death(2, 1497);
  r.place(1, 0, 0, 0);
  bounds(r.edit());
  r.place(2, 0, 255, 372);   // the two far corners: the last one is shown, big enough to see
  const auto wide = r.edit();
  bounds(wide);
  CHECK(in_view(at(wide, wide.hits[0].video), 0, 0) && at(wide, wide.hits[0].video).z > 1.1);
  for (auto& f : r.src) f.ram.slot[1].visible = f.ram.slot[2].visible = false;   // no place known: the whole field
  for (const auto& f : r.edit().frames) CHECK(f.z == 1);
  for (auto& f : r.src) f.ram.valid = false, f.ram.slot[1].visible = true;
  const auto lost = r.edit();
  CHECK(lost.frames.size() > 320 && lost.hits.size() == 1);
  for (const auto& f : lost.frames) CHECK(f.z == 1);
  // a recording that ends early, or gives nothing
  const auto st = r.story();
  auto film = r.film(st);
  for (size_t n : {size_t(0), size_t(1), size_t(5), size_t(30), size_t(200)}) {
    auto cut = film;
    cut.src.resize(std::min(n, cut.src.size()));
    const auto e = d::direct(cut, st, d::look_of(0, 1, st));
    CHECK(e.frames.empty() == (n == 0));
    for (const auto& f : e.frames) CHECK(f.source >= 0 && f.source < int(n) && std::isfinite(f.z));
    d::sound(e, {std::vector<int16_t>(100)}, 32728);
  }
}

// two stories in a row never open and close the same way, whatever their kinds; a last-standing story opens the field at its end
TEST(p_ozet2_follow_and_variation) {
  Round r;
  r.event(Kind::MultiKill, 1500).victims = 2;
  r.death(1, 1500);
  auto last = r;
  last.m.events[0].kind = Kind::LastStanding;
  for (int kinds = 0; kinds < 64; ++kinds)
    for (size_t i = 0; i + 1 < 6; ++i) {
      const auto a = d::look_of(i, 6, (kinds >> i & 1 ? last : r).story()), b = d::look_of(i + 1, 6, (kinds >> (i + 1) & 1 ? last : r).story());
      CHECK(std::strcmp(d::name(a), d::name(b)) != 0 && a.open != b.open && std::abs(a.approach - b.approach) > .15);
      if (kinds >> i & 1) CHECK(a.close == d::Look::Pull);
    }
  const auto a = r.edit(0), b = r.edit(1), c = r.edit(2);
  CHECK(std::hypot(a.frames[0].x - b.frames[0].x, a.frames[0].y - b.frames[0].y) > 5 && b.frames[0].z > 1.05 && b.frames[0].z < 1.25);
  CHECK(a.frames.back().z < 1.05 && b.frames.back().z > 1.4 && c.frames.back().z > 1.4);
  // the close shot creeps in, it never stands still
  const int t = b.hits[0].video;
  for (int j = t; j < int(b.frames.size()) - 30; j += 10) CHECK(b.frames[size_t(j + 30)].z > b.frames[size_t(j)].z + .003);
  // a seat that trembles does not shake the camera; one that jumps does not break its limits
  Round k;
  k.event(Kind::StealExit, 1500, 1300).seats = 1;
  k.prim(Prim::Steal, 1300, 0);
  k.prim(Prim::Goal, 1500, 0);
  for (auto& f : k.src) {
    f.ram.slot[0].x = int16_t(128 + (f.set % 2 ? 4 : -4));
    f.ram.slot[0].y = 200;
    f.goals[0] = f.set >= 1500;
  }
  const auto e = k.edit();
  bounds(e);
  const auto film = k.film(k.story());
  double lo = 1e9, hi = -1e9;
  for (const auto& f : e.frames)
    if (film.src[size_t(f.source)].set > 1380 && film.src[size_t(f.source)].set < 1480) lo = std::min(lo, f.x), hi = std::max(hi, f.x);
  CHECK(hi - lo < 1);
  for (auto& f : k.src)
    if (f.set >= 1400) f.ram.slot[0].x = 20;
  bounds(k.edit());
}

// ruling 406: the sound slows down with the picture (a third of the speed, a third of the pitch), at its own level, without a gap
TEST(p_ozet2_sound) {
  Round r;
  r.event(Kind::MultiKill, 1500).victims = 2;
  r.death(1, 1500);
  const auto e = r.edit();
  constexpr int hz = 32728;
  const int n = int(r.film(r.story()).src.size() * hz / fps) + hz;
  std::vector<int16_t> pcm(size_t(2 * n));
  for (int i = 0; i < n; ++i) pcm[size_t(2 * i)] = int16_t(20000 * std::sin(i * 6.28318530718 * 440 / hz));
  const auto a = d::sound(e, {pcm}, hz);
  CHECK(a.size() == size_t(2 * std::lround(e.frames.size() * hz / fps)));
  const int t = int(e.hits[0].video * hz / fps);
  const auto pitch = [&](int from) {
    int up = 0;
    for (int i = from; i < from + hz / 2; ++i) {
      if (a[size_t(2 * i)] <= 0 && a[size_t(2 * i + 2)] > 0) ++up;
      CHECK(!a[size_t(2 * i + 1)]);
    }
    return up * 2;
  };
  CHECK(std::abs(pitch(hz / 2) - 440) <= 4);
  CHECK(std::abs(pitch(t - hz / 5) - 147) <= 4);
  for (int i = hz / 3; i + hz / 3 < int(a.size() / 2); i += hz / 60) {   // never quieter, never a jump
    int top = 0;
    for (int k = i; k < i + hz / 60 * 2; ++k) top = std::max(top, int(a[size_t(2 * k)]));
    CHECK(top > 19000 && top < 21000);
  }
  for (int i = 1; i < int(a.size() / 2); ++i) CHECK(std::abs(a[size_t(2 * i)] - a[size_t(2 * i - 2)]) < 1800);
  // where a sound is in the recording, it is in the film: a click at the event
  std::fill(pcm.begin(), pcm.end(), int16_t(0));
  const int click = int(std::lround(e.hits[0].source * hz / fps));
  for (int k = 0; k < 30; ++k) pcm[size_t(2 * (click + k))] = 20000;
  const auto b = d::sound(e, {pcm}, hz);
  const int peak = int(std::max_element(b.begin(), b.end()) - b.begin()) / 2;
  CHECK(std::abs(peak - t) < hz * .05);
  std::fill(pcm.begin(), pcm.end(), int16_t(0));
  for (int16_t v : d::sound(e, {pcm}, hz)) CHECK(!v);
}

// black between two stories, a dissolve (never black) between two takes, the sound with both
TEST(p_ozet3_fades_and_dissolves) {
  Round r;
  const uint32_t falls[] = {300, 500, 700, 900, 1200, 1490, 1500};
  for (int q = 1; q < 8; ++q) r.death(q, falls[q - 1]);
  r.event(Kind::LastStanding, 1500).seats = 1;
  const auto st = r.story();
  const auto film = r.film(st);
  const auto e = d::direct(film, st, d::look_of(0, 9, st));
  const int n = int(e.frames.size());
  CHECK(e.frames[0].light == 0 && e.frames[size_t(n - 1)].light == 0 && e.frames[size_t(d::kFadeFrames)].light == 1);
  int under = 0;
  for (int j = 0; j < n; ++j) {
    const auto& f = e.frames[size_t(j)];
    if (j >= d::kFadeFrames && j < n - d::kFadeFrames) CHECK(f.light == 1);
    if (f.under < 0) continue;
    ++under;
    CHECK(f.under < f.source && f.mix > 0 && f.mix < 1 && f.speed == 1);
  }
  CHECK_EQ(e.cuts.size(), st.takes.size());
  CHECK_EQ(under, d::kDissolveFrames * int(e.cuts.size() - 1));
  std::vector<std::vector<int16_t>> pcm;
  for (const auto& c : e.cuts) pcm.emplace_back(size_t(2 * int((c.count + 2) * 32728 / fps)), int16_t(10000));
  const auto a = d::sound(e, pcm, 32728);
  CHECK(a.front() == 0 && std::abs(a.back()) < 700);
  for (size_t k = 32728; k + 32728 < a.size(); ++k) CHECK(a[k] >= 9900 && a[k] < 14300);   // equal power: never a hole at a joint
  const auto last = d::direct(film, st, d::look_of(8, 9, st), true, false);   // the last one stays up for the end card
  CHECK(last.frames.back().light == 1 && last.frames.back().z < 1.02);
}

// [3.7 Q-CILA2 SES-SIRA] a take that gave no picture has no place in the film; the takes after it keep their own sound
TEST(p_ozet2_a_take_without_pictures_moves_no_sound) {
  Round r;
  const uint32_t falls[] = {300, 500, 700, 900, 1200, 1490, 1500};
  for (int q = 1; q < 8; ++q) r.death(q, falls[q - 1]);
  r.event(Kind::LastStanding, 1500).seats = 1;
  const auto st = r.story();
  auto film = r.film(st);
  CHECK(film.start.size() >= 2);
  const auto whole = d::direct(film, st, d::look_of(0, 9, st));
  std::vector<std::vector<int16_t>> pcm;   // every take its own level
  for (size_t i = 0; i < whole.cuts.size(); ++i) pcm.emplace_back(size_t(2 * int((whole.cuts[i].count + 2) * 32728 / fps)), int16_t(3000 * int(i + 1)));
  const auto want = d::sound(whole, pcm, 32728);
  for (size_t at = 0; at <= film.start.size(); ++at) {   // an empty take before each one, and at the end
    auto f = film;
    auto s = pcm;
    f.start.insert(f.start.begin() + std::ptrdiff_t(at), at < film.start.size() ? film.start[at] : int(film.src.size()));
    s.insert(s.begin() + std::ptrdiff_t(at), std::vector<int16_t>{});
    const auto e = d::direct(f, st, d::look_of(0, 9, st));
    CHECK_EQ(e.cuts.size(), whole.cuts.size());
    CHECK(d::sound(e, s, 32728) == want);
  }
}

TEST(p_ozet2_team_kill_credit) {
  hl::Detector detector;
  UiKarne k;
  k.game = 1;
  k.live = true;
  k.n_players = 4;
  detector.update(k, {1, 100});
  k.seat[1].deaths++;
  k.death_killer[1] = 0;  // the team mate is in death_killer only
  detector.update(k, {1, 101});
  bool death = false;
  for (const auto& p : detector.prims()) {
    CHECK(p.what != Prim::Kill);
    death |= p.what == Prim::Death;
  }
  CHECK(death);
}

// two events of one row: near ones share a slow part, apart ones get one each, with the camera travelling in between
TEST(p_ozet2_merged_actions) {
  Round r;
  r.event(Kind::MultiKill, 1500).victims = 2;
  auto& first = r.event(Kind::KickKill, 1380);
  first.victims = first.seats = 12;
  r.death(2, 1380);
  r.death(3, 1380);
  r.death(1, 1500);
  const auto e = r.edit();
  CHECK_EQ(e.hits.size(), size_t(2));
  bounds(e);
  for (const auto& h : e.hits) {
    CHECK(at(e, h.video).speed == 1. / 3);
    CHECK((at(e, h.video).mask & (h.kind == Kind::KickKill ? 12 : 2)) != 0);
  }
  Round near;
  near.event(Kind::MultiKill, 1500).victims = 2;
  near.event(Kind::KickKill, 1480).victims = 2;
  near.death(1, 1500);
  CHECK_EQ(near.edit().hits.size(), size_t(1));
}

// two events at the two ends of the field, too close in time for the camera: the stronger one is told, the other one passes in the wide shot
TEST(p_ozet3_too_far_apart) {
  Round r;
  auto& first = r.event(Kind::TakeAlong, 1420, 1420);
  first.seats = 6, first.victims = 4, first.seat = 1;
  r.event(Kind::ThiefKilled, 1500, 1460).victims = 1;
  r.prim(Prim::Steal, 1460, 0);
  r.death(1, 1420, 1);
  r.death(2, 1420, 1);
  r.death(0, 1500, 3);
  const auto e = r.edit();
  bounds(e);
  approach(e);
  CHECK(e.hits.size() == 1 && e.hits[0].kind == Kind::ThiefKilled);
  if (!e.hits.empty())
    for (int j = e.hits[0].video - 24; j <= e.hits[0].video + 24; ++j) CHECK(in_view(at(e, j), 216, 322));
}

// what fits is decided story by story: the lowest score of what is left goes, whole; nothing passes the end
TEST(p_ozet2_global_selection) {
  std::vector<d::Story> v(4);
  for (size_t i = 0; i < v.size(); ++i) {
    v[i].star = i != 1;
    v[i].score = i == 1 ? 100 : i == 3 ? 2 : 5;
    v[i].takes = {{0, 291}};   // 300 pictures by the plan
  }
  d::Ledger all(v, 1200);
  for (size_t i = 0; i < 4; ++i) CHECK(all.take(i, 300));
  CHECK(all.used() == 1200 && all.dropped() == 0);
  d::Ledger tight(v, 1100);   // the starless one goes first, although its score is the best
  CHECK(tight.take(0, 300));
  CHECK(!tight.wanted(1) && !tight.take(1, 300));
  CHECK(tight.take(2, 300) && tight.take(3, 300));
  d::Ledger longer(v, 1200);   // a story runs long: the weakest of the later ones pays
  CHECK(longer.take(0, 300) && !longer.wanted(1) == false);
  CHECK(longer.take(1, 500) == false);
  CHECK(longer.take(2, 700));
  CHECK(!longer.wanted(3) && longer.used() == 1000);
}

// [3.7 P-CILA4] IKINCI-TUR / BIRLESIK-KAPSAM: the caption names what the film shows (direction.h shows())
TEST(p_cila4_the_caption_names_what_is_shown) {
  Round r;   // a double death near the left top at 25 s; seats 6 and 7 fight for the key far below, 6 s earlier
  hl::Event two = r.event(Kind::DoubleDeath, 1510, 1500);
  two.seats = 0x06;
  two.seat = -1;
  two.score = 9;
  r.m.events.back() = two;
  r.death(1, 1500, 3), r.death(2, 1510, 3);
  hl::Event scramble = r.event(Kind::KeyScramble, 1140, 1100);
  scramble.seats = 0xC0;
  r.m.events.back() = scramble;
  r.place(6, 1, 230, 340), r.place(7, 1, 236, 350);
  for (uint32_t n : {1100u, 1120u, 1140u}) r.prim(Prim::Steal, n, n == 1120 ? 7 : 6);
  const auto st = r.story();
  const auto f = r.film(st);
  const auto e = d::direct(f, st, d::look_of(0, 9, st));
  CHECK(!e.hits.empty());
  CHECK(d::shows(f, st, e, r.m.events[0]));    // what the camera goes to
  CHECK(!d::shows(f, st, e, r.m.events[1]));   // before the film begins
  {   // the other one falls in the wide opening, at rest (1x) or already on the move (1.13x): too far away to be what the film shows
    hl::Event early = two;
    early.kind = Kind::KickKill;
    early.seats = early.victims = 0x40;
    early.first = early.last = {7, st.takes.front().from + 20};
    auto st1 = st;
    st1.log.insert(st1.log.begin(), hl::PrimEv{Prim::Death, early.last, 1, 1, 6, 5});
    for (size_t look : {size_t(0), size_t(1)}) CHECK(!d::shows(f, st1, d::direct(f, st1, d::look_of(look, 9, st1)), early));
  }
  // the same death told twice (two victims of one bomb): both words stay
  hl::Event multi = two;
  multi.kind = Kind::MultiKill;
  multi.seat = 3;
  multi.victims = 0x06;
  CHECK(d::shows(f, st, e, multi));
  // somebody who dies at the same time at the other end of the field is not in the close picture
  hl::Event far = two;
  far.kind = Kind::KickKill;
  far.seats = far.victims = 0x40;
  far.first = far.last = {7, 1510};
  r.prim(Prim::Death, 1510, 6, 5);
  auto st2 = st;
  st2.log = r.m.log;
  CHECK(!d::shows(f, st2, e, far));
}
