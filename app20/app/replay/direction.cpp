// app20/app/replay/direction.cpp -- see direction.h ([3.7 P-OZET2, P-OZET3]).
#include "app/replay/direction.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace blt2::replay::summary {

void Box::add(int q, double x, double y) {
  mask |= uint8_t(1u << q);
  left = std::min(left, x);
  right = std::max(right, x);
  top = std::min(top, y);
  bottom = std::max(bottom, y);
}
void Box::include(const Box& b) {
  if (b.right < b.left) return;
  mask |= b.mask;
  left = std::min(left, b.left);
  right = std::max(right, b.right);
  top = std::min(top, b.top);
  bottom = std::max(bottom, b.bottom);
}

namespace {
using hl::Kind;
using hl::Prim;
constexpr double fps = hl::kSetsPerSecond;
constexpr double kPi = 3.14159265358979323846;
int ticks(double s) { return int(std::lround(s * fps)); }
uint8_t bit(int q) { return q >= 0 && q < 8 ? uint8_t(1u << q) : uint8_t(0); }
int seat_of(uint8_t mask) {   // the first of them
  int q = 0;
  while (q < 7 && !(mask & bit(q))) ++q;
  return q;
}
int count(uint8_t mask) {
  int n = 0;
  for (; mask; mask &= uint8_t(mask - 1)) ++n;
  return n;
}
bool exits(Kind k) { return k == Kind::Freeloader || k == Kind::StealExitLast || k == Kind::StealExit; }
bool intervened(Kind k) { return k == Kind::KickKill || k == Kind::ThrowKill || k == Kind::KickDuel || k == Kind::MixedCombo; }

// ── where things are ───────────────────────────────────────────────────────────────────────────────────────────────

int locate(const Film& f, uint32_t set) {
  const auto it = std::lower_bound(f.src.begin(), f.src.end(), set, [](const Source& s, uint32_t n) { return s.set < n; });
  return std::min(int(f.src.size()) - 1, int(it - f.src.begin()));
}
bool visible(const Film& f, int i, int q) {
  if (i < 0 || i >= int(f.src.size()) || !bit(q)) return false;
  const UiRamSnapshot& r = f.src[size_t(i)].ram;
  const UiRamSlot& p = r.slot[size_t(q)];
  return r.valid && q < r.n_players && p.valid && p.visible && p.x >= 0 && p.x <= 256 && p.y >= 8 && p.y <= 392;
}
bool dying(const Film& f, int i, int q) { return visible(f, i, q) && f.src[size_t(i)].ram.slot[size_t(q)].dying; }
bool living(const Film& f, int i, int q) { return visible(f, i, q) && !f.src[size_t(i)].ram.slot[size_t(q)].dying; }
// the seats of `mask` at picture i; one that is not seen there keeps its place of the last quarter second
Box positions(const Film& f, int i, uint8_t mask) {
  Box b;
  for (int q = 0; q < 8; ++q) {
    if (!(mask & bit(q))) continue;
    for (int j = i; j >= std::max(0, i - ticks(.25)); --j) {
      if (!visible(f, j, q)) continue;
      const UiRamSlot& p = f.src[size_t(j)].ram.slot[size_t(q)];
      b.add(q, p.x, p.y - 8);
      break;
    }
  }
  return b;
}
Box door(const Film& f, int i) {
  Box b;
  const Source& s = f.src[size_t(i)];
  if (s.doorX >= 0) b.left = b.right = s.doorX, b.top = b.bottom = s.doorY;
  return b;
}
bool any(const Box& b) { return b.right >= b.left; }

struct Death {
  int at = 0;
  Box box;       // nothing: it was not seen
};
// the picture a seat starts to die at: the card's count can come a few pictures before or after it
Death death(const Film& f, uint32_t set, int q) {
  const int i = locate(f, set);
  int best = -1;
  for (int j = std::max(0, i - ticks(.20)); j <= std::min(int(f.src.size()) - 1, i + ticks(.20)); ++j)
    if (dying(f, j, q) && !dying(f, j - 1, q) && (best < 0 || std::abs(j - i) < std::abs(best - i))) best = j;
  if (best < 0) return {i, {}};
  return {best, positions(f, best, bit(q))};
}

// ── an event in pictures ───────────────────────────────────────────────────────────────────────────────────────────

struct Act {
  int beat = 0;                // index into Story::beats
  Kind kind = Kind::DoubleDeath;
  int at = 0, first = 0;       // the picture it happens at; the slow part reaches back to `first`
  Box place;                   // where: nothing = not known, the camera stays wide
  Box lead;                    // what the eye needs before it (nothing: the place itself)
  int turn = -1;               // the picture the story leaves `lead` at (-1: with the event)
  uint8_t runner = 0;          // followed from `turn` to the event
  uint8_t survivor = 0;        // looked for afterwards
  double zoom = 1.6;
  const char* shot = "blast";
  const char* role = "death";
};

// the smallest useful picture around a box: `zmax`, less when the box and its margin would not fit
Pose fit(const Box& b, double zmax, double margin) {
  if (!any(b)) return {};
  const int n = count(b.mask);
  const double l = std::max(0., b.left - margin), r = std::min(256., b.right + margin);
  const double t = std::max(0., b.top - margin), u = std::min(384., b.bottom + margin);
  const double z = std::max(1., std::min({zmax, n >= 4 ? 1.35 : n == 3 ? 1.5 : 1.8, 256 / (r - l), 384 / (u - t)}));
  return {std::clamp((l + r) / 2, 128 / z, 256 - 128 / z), std::clamp((t + u) / 2, 192 / z, 384 - 192 / z), z};
}

double duration(const Pose& a, const Pose& b);   // the camera's shortest way from one to the other, seconds

Act resolve(const Film& f, const Story& st, int index) {
  const Beat& b = st.beats[size_t(index)];
  const hl::Event& e = b.event;
  Act a;
  a.beat = index;
  a.kind = e.kind;
  a.at = a.first = locate(f, b.at);
  const int end = int(f.src.size()) - 1;
  if (exits(a.kind)) {
    if (e.seat >= 0)
      for (int j = std::max(1, a.at - ticks(.20)); j <= std::min(end, a.at + ticks(.20)); ++j)
        if (f.src[size_t(j)].goals[size_t(e.seat)] > f.src[size_t(j - 1)].goals[size_t(e.seat)]) {
          a.at = a.first = j;
          break;
        }
    a.runner = bit(e.seat);
    a.place = positions(f, a.at, a.runner);
    if (any(a.place)) a.place.include(door(f, a.at));
    a.turn = locate(f, e.first.n);
    a.lead = positions(f, a.turn, a.runner);
    uint8_t owner = 0;   // who had the key until then
    for (int j = a.turn; j >= std::max(0, a.turn - ticks(.5)) && !owner; --j) owner = uint8_t(f.src[size_t(j)].holders & ~a.runner);
    if (a.kind == Kind::Freeloader && !owner) a.lead.include(positions(f, std::max(0, a.turn - ticks(1.0)), a.runner));
    else a.lead.include(positions(f, a.turn, owner));
    a.zoom = 1.55;
    a.shot = "chase";
    a.role = "goal";
    return a;
  }
  if (a.kind == Kind::KeyScramble) {
    int n = 0;
    for (auto p = st.log.rbegin(); p != st.log.rend() && n < 3; ++p) {
      if (p->what != Prim::Steal || p->at.n > e.last.n || p->at.n < e.first.n) continue;
      a.place.include(positions(f, locate(f, p->at.n), bit(p->seat)));
      if (n++ == 0) a.survivor = bit(p->seat);
    }
    a.zoom = 1.5;
    a.shot = "scramble";
    a.role = "key";
    return a;
  }
  // somebody dies. Who: the seats the event names; at the end of a round everybody of its last second
  uint8_t who = e.victims;
  if (a.kind == Kind::DoubleDeath || a.kind == Kind::TripleDeath || a.kind == Kind::MutualKill) who = e.seats;
  if (a.kind == Kind::TakeAlong) who |= bit(e.seat);
  std::vector<Death> dead;
  std::vector<int> hands;   // who touched the bomb, in order
  const uint32_t from = a.kind == Kind::LastStanding ? (e.last.n > uint32_t(ticks(1.0)) ? e.last.n - uint32_t(ticks(1.0)) : 0u) : std::min(e.first.n, e.last.n);
  for (const hl::PrimEv& p : st.log) {
    if (p.what == Prim::Death && p.at.n >= from && p.at.n <= e.last.n && (a.kind == Kind::LastStanding || (who & bit(p.seat))))
      dead.push_back(death(f, p.at.n, p.seat));
    if ((p.what == Prim::BombKick || p.what == Prim::BombThrow) && p.at.n == e.last.n && (bit(p.other) & e.victims)) hands.push_back(p.seat);
  }
  if (dead.empty())
    for (int q = 0; q < 8; ++q)
      if (who & bit(q)) dead.push_back(death(f, e.last.n, q));
  dead.erase(std::remove_if(dead.begin(), dead.end(), [](const Death& d) { return !any(d.box); }), dead.end());
  std::stable_sort(dead.begin(), dead.end(), [](const Death& x, const Death& y) { return x.at < y.at; });
  a.survivor = a.kind == Kind::LastStanding ? bit(e.seat) : uint8_t(0);
  if (dead.empty()) return a;
  a.at = a.first = dead.back().at;
  Box earlier;
  for (size_t i = dead.size(); i-- > 0;) {
    const Death& d = dead[i];
    Box both = a.place;
    both.include(d.box);
    if (a.at - d.at <= ticks(1.1) && (!any(a.place) || fit(both, 1.6, 28).z >= 1.12)) a.place = both;   // one picture shows them all
    else earlier.include(d.box);
    if (a.at - d.at <= ticks(.60) && (a.place.mask & d.box.mask)) a.first = std::min(a.first, d.at);
  }
  a.zoom = count(a.place.mask) > 1 ? 1.5 : 1.65;
  if (a.kind == Kind::Unlucky) {   // the exit is in the picture, all the way
    a.runner = bit(e.seat);
    a.place.include(door(f, a.at));
    a.lead = a.place;
    a.lead.include(positions(f, std::max(f.start.empty() ? 0 : f.start.back(), a.at - ticks(2.6)), a.runner));
    a.zoom = 1.7;
    a.shot = "door";
    return a;
  }
  if (a.kind == Kind::ThiefKilled) {
    a.runner = e.victims;
    a.turn = locate(f, e.first.n);
    a.lead = positions(f, a.turn, a.runner);
    uint8_t owner = 0;
    for (int j = a.turn; j >= std::max(0, a.turn - ticks(.5)) && !owner; --j) owner = uint8_t(f.src[size_t(j)].holders & ~a.runner);
    a.lead.include(positions(f, a.turn, owner));
    a.shot = "chase";
    return a;
  }
  if (intervened(a.kind)) {   // the one who sends the bomb, then where it ends
    const int hand = hands.empty() ? e.seat : hands.back();
    Box actor = positions(f, std::max(0, a.at - ticks(2.2)), bit(hand));
    actor.include(positions(f, std::max(0, a.at - ticks(1.4)), bit(hand)));
    if (hands.size() > 1 && hands[hands.size() - 2] != hand) actor.include(positions(f, std::max(0, a.at - ticks(2.2)), bit(hands[hands.size() - 2])));
    a.shot = "actor";
    if (any(actor)) {
      Box both = a.place;
      both.include(actor);
      if (fit(both, 1.6, 26).z >= 1.22) {
        a.place = a.lead = both;
        a.zoom = 1.5;
      } else if (duration(fit(actor, 1.5, 32), fit(a.place, a.zoom, 32)) <= 2.0) {
        a.lead = actor;
        a.turn = a.at - ticks(1.3);
      }   // across the whole field there is no way from one to the other in time: the wide shot shows both, the camera goes to the end
    }
    return a;
  }
  if (a.kind == Kind::MutualKill || a.kind == Kind::TakeAlong || a.kind == Kind::Streak) {
    a.shot = a.kind == Kind::Streak ? "streak" : "pair";
    if (any(earlier)) a.lead = earlier, a.turn = a.at - ticks(1.2);
    else if (a.kind == Kind::Streak) {
      a.lead = positions(f, std::max(0, a.at - ticks(1.8)), bit(e.seat));
      if (any(a.lead)) a.turn = a.at - ticks(1.3);
    }
  }
  if (a.kind == Kind::LastStanding) a.shot = "last";
  return a;
}

// ── the clock ──────────────────────────────────────────────────────────────────────────────────────────────────────

// Around every event the film runs at 1/3: 0.25 s of the recording before it, 0.35 s after it, with a 0.36 s cubic ramp on both sides.
// Integrating the ramp 1 - 2/3 smoothstep(u) analytically keeps the plateau at exactly one picture of the recording per three of the film.
constexpr double kRamp = .36 * fps;
double distance(double u) { return kRamp * (u - (2 - u) * u * u * u / 3); }
double rate(double u) { return 1 - (2. / 3) * u * u * (3 - 2 * u); }
struct Window {
  int first = 0, last = 0;     // pictures of the take
  double start = 0, end = 0;   // ramps included, pictures of the film
};
struct Tick {
  double at = 0, speed = 1;
};
std::vector<Tick> timeline(const std::vector<Act>& acts, int from, int length) {
  std::vector<Window> ws;
  for (const Act& a : acts) {
    if (a.at < from || a.at >= from + length) continue;
    Window w{std::max(0, a.first - from), a.at - from, 0, 0};
    if (!ws.empty() && w.first - ws.back().last < 1.08 * fps) {   // the ramps would overlap: one slow part, or the later event at normal speed
      if (w.last - ws.back().first <= .9 * fps) ws.back().last = w.last;
      continue;
    }
    ws.push_back(w);
  }
  double added = 0;
  for (Window& w : ws) {
    const double extra = 1.44 * fps + 2 * (w.last - w.first);
    w.start = w.first - .49 * fps + added;
    added += extra;
    w.end = w.last + .59 * fps + added;
  }
  const auto sample = [&](double t) {
    Tick k{t, 1};
    for (const Window& w : ws) {
      if (t < w.start) break;
      if (t < w.start + kRamp) {
        const double u = (t - w.start) / kRamp;
        return Tick{w.first - .49 * fps + distance(u), rate(u)};
      }
      if (t < w.end - kRamp) return Tick{w.first - .25 * fps + (t - w.start - kRamp) / 3, 1. / 3};
      if (t < w.end) {
        const double u = (w.end - t) / kRamp;
        return Tick{w.last + .59 * fps - distance(u), rate(u)};
      }
      k.at -= 1.44 * fps + 2 * (w.last - w.first);
    }
    return k;
  };
  double origin = 0;   // a recording that starts inside a ramp starts there
  for (int i = 0; i < 64; ++i) origin -= sample(origin).at;
  std::vector<Tick> out;
  for (int i = 0; i < length * 3 + 8; ++i) {
    const Tick k = sample(i + origin);
    if (k.at >= length - .5) break;
    out.push_back(k);
  }
  return out;
}

// ── the camera ─────────────────────────────────────────────────────────────────────────────────────────────────────

double ease(double t) {
  t = std::clamp(t, 0., 1.);
  return t * t * t * (10 + t * (-15 + 6 * t));
}
// The poses inside the picture (|x-128| + 128/z <= 128, y likewise) are a convex set: a mix of two of them never shows an edge.
Pose mix(const Pose& a, const Pose& b, double u) { return {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, a.z + (b.z - a.z) * u}; }
// the shortest move inside the limits (180 px/s, 800 px/s2, 1.8x/s, 9x/s2); the quintic's largest derivatives are 1.875 and 10/sqrt(3)
double duration(const Pose& a, const Pose& b) {
  const double d = std::hypot(a.x - b.x, a.y - b.y), z = std::abs(a.z - b.z);
  return std::max({1.875 * d / 165, std::sqrt(5.78 * d / 700), 1.875 * z / 1.6, std::sqrt(5.78 * z / 8)});
}

struct Shot {
  int begin = 0, dur = 1;        // the move to it, pictures of the film
  Pose aim;
  std::vector<Pose> path;        // followed (one per picture of the film), else `aim`
  double creep = .022;           // closer by this factor per second once the camera is there
  const char* role = "field";
  Box box;                       // kept in the picture (nothing: the whole field)
  uint8_t follow = 0;            // the box is where these seats are
  Pose at(int j) const {
    Pose p = path.empty() ? aim : path[size_t(j)];
    const double t = std::max(0., (j - begin - dur * .8) / fps);
    const double k = 1 + std::min(creep < .01 ? .02 : .12, creep * t);
    if (path.empty() && box.right >= box.left) {   // towards its box, which stays in the picture also at the field's edge
      p.x = box.x() + (p.x - box.x()) / k;
      p.y = box.y() + (p.y - box.y()) / k;
    }
    p.z *= k;
    return p;
  }
};

// a seat's way as the camera sees it: its places, smoothed over about half a second to both sides, so the camera never jerks after it
std::vector<Pose> follow(const Film& f, const std::vector<Frame>& frames, uint8_t mask, double zmax, int from, int to) {
  const int n = int(frames.size());
  std::vector<Pose> raw(static_cast<size_t>(n)), out;
  Pose last;
  bool have = false;
  int known = 0;
  for (int j = 0; j < n; ++j) {
    if (j >= from && j <= to) {
      Box b = positions(f, frames[size_t(j)].source, mask);
      if (any(b)) {
        Box d = b;   // the exit joins the picture when it is near
        d.include(door(f, frames[size_t(j)].source));
        const Pose alone = fit(b, zmax, 24), both = fit(d, zmax, 24);
        last = both.z >= zmax * .86 ? both : alone;
        if (!have) known = j;
        have = true;
      }
    }
    raw[size_t(j)] = last;
  }
  for (int j = 0; j < known; ++j) raw[size_t(j)] = raw[size_t(known)];
  constexpr int r = 40;
  std::vector<double> w;
  for (int k = -r; k <= r; ++k) w.push_back(std::exp(-k * k / (2. * 15 * 15)));
  for (int j = 0; j < n; ++j) {
    Pose p{0, 0, 0};
    double sum = 0;
    for (int k = -r; k <= r; ++k) {
      const Pose& q = raw[size_t(std::clamp(j + k, 0, n - 1))];
      const double g = w[size_t(k + r)];
      p.x += g * q.x, p.y += g * q.y, p.z += g * q.z, sum += g;
    }
    out.push_back({p.x / sum, p.y / sum, p.z / sum});
  }
  return out;
}

// What is left over the limits (moves that overlap, a seat that jumps) is spread into its neighbours; the rest of the path stays as it is.
void limit(std::vector<Frame>& f) {
  const int n = int(f.size());
  for (int pass = 0; pass < 600; ++pass) {
    bool changed = false;
    for (int i = 1; i < n - 1; ++i) {
      Frame& p = f[size_t(i)];
      const Frame& a = f[size_t(i - 1)];
      const Pose m = mix(a, f[size_t(i + 1)], .5);
      if (std::hypot(p.x - m.x, p.y - m.y) * 2 * fps * fps > 799 || std::abs(p.z - m.z) * 2 * fps * fps > 8.99 ||
          std::hypot(p.x - a.x, p.y - a.y) * fps > 179.9 || std::abs(p.z - a.z) * fps > 1.799) {
        static_cast<Pose&>(p) = mix(p, m, .65);
        changed = true;
      }
    }
    if (!changed) break;
  }
  double scale = 1;
  for (int i = 2; i < n; ++i) {
    const Pose &a = f[size_t(i - 2)], &b = f[size_t(i - 1)], &c = f[size_t(i)];
    const auto bound = [&](double value, double max) {
      if (value > max) scale = std::min(scale, max / value);
    };
    bound(std::hypot(c.x - b.x, c.y - b.y) * fps, 179.99);
    bound(std::abs(c.z - b.z) * fps, 1.7999);
    bound(std::hypot(c.x - 2 * b.x + a.x, c.y - 2 * b.y + a.y) * fps * fps, 799.9);
    bound(std::abs(c.z - 2 * b.z + a.z) * fps * fps, 8.999);
  }
  if (scale < 1)
    for (Frame& p : f) static_cast<Pose&>(p) = mix({}, p, scale);
}

// the picture of the film that first shows picture `i` of the recording (or a later one)
int video_at(const Edit& e, int i) {
  const auto p = std::lower_bound(e.frames.begin(), e.frames.end(), i, [](const Frame& f, int n) { return f.source < n; });
  return std::min(int(p - e.frames.begin()), int(e.frames.size()) - 1);
}

void camera(const Film& film, const Story& st, const std::vector<Act>& acts, Edit* e) {
  const int n = int(e->frames.size());
  std::vector<Shot> shots;
  const auto last_pose = [&](int j) { return shots.back().at(std::clamp(j, 0, n - 1)); };
  // the camera goes to `s`, and is there at picture `arrive`; never before it has left the shot before
  const auto go = [&](Shot s, int arrive, double seconds) {
    const Pose to = s.path.empty() ? s.aim : s.path[size_t(std::clamp(arrive, 0, n - 1))];
    const int at = std::clamp(arrive, 0, n - 1);
    s.dur = std::max(1, ticks(std::max(seconds, duration(last_pose(at), to))));
    s.begin = std::max(shots.empty() ? 0 : shots.back().begin + shots.back().dur / 2, arrive - s.dur);
    shots.push_back(std::move(s));
    return shots.back().begin + shots.back().dur;
  };
  const auto place = [&](const Box& b, double zmax, double margin, const char* role) {
    Shot s;
    s.aim = fit(b, zmax, margin);
    s.box = b;
    s.role = role;
    if (s.aim.z <= 1.0001) s.creep = 0;
    return s;
  };

  // the opening: at rest on the whole field, or a wide shot already moving across it
  const Box first_place = [&] {
    for (const Act& a : acts)
      if (any(a.lead) || any(a.place)) return any(a.lead) ? a.lead : a.place;
    return Box{};
  }();
  Shot open;
  open.creep = 0;
  open.dur = 1;
  if (e->look.open == Look::Sweep && any(first_place)) {
    const double z = 1.13;   // from the other side of the field
    open.aim = {std::clamp(256 - first_place.x(), 128 / z, 256 - 128 / z), std::clamp(384 - first_place.y(), 192 / z, 384 - 192 / z), z};
  }
  shots.push_back(open);

  bool approached = false;
  size_t act = 0;
  int busy = 0;   // the camera belongs to an event until then
  for (size_t i = 0; i < st.beats.size(); ++i) {
    const Beat& b = st.beats[i];
    if (b.show == Show::Fall) {   // the others falling one by one: a wide shot that leans to each of them
      const Death d = death(film, b.at, seat_of(b.mask));
      if (!any(d.box)) continue;
      const int t = video_at(*e, d.at);
      if (t < busy) continue;
      Shot s = place(d.box, approached ? 1.4 : 1.24, 40, "fall");   // before the approach the camera only leans: the way in starts wide
      s.creep = approached ? .022 : .008;
      go(s, t - ticks(.15), .9);
      busy = t + ticks(.35);
      continue;
    }
    if (b.show == Show::Key) {
      const int at = locate(film, b.at);
      const auto take_of = [&](int i) { return std::upper_bound(film.start.begin(), film.start.end(), i) - film.start.begin(); };
      if (act < acts.size() && take_of(at) == take_of(acts[act].at)) continue;   // the event's own lead shows it
      const Box k = positions(film, at, b.mask);
      if (!any(k) || video_at(*e, at) < busy) continue;
      Shot s = place(k, approached ? 1.4 : 1.24, 40, "key");
      s.creep = .008;
      go(s, video_at(*e, at) - ticks(.1), .9);
      continue;
    }
    if (act >= acts.size() || acts[act].beat != int(i)) continue;
    const Act& a = acts[act++];
    const int t = video_at(*e, a.at), slow = t - ticks(1.11) - 2 * (a.at - a.first);
    const int stop = act < acts.size() ? video_at(*e, acts[act].at) - ticks(1.6) : n;   // the next event needs the camera
    if (!any(a.place)) continue;
    const double margin = a.kind == Kind::KeyScramble || exits(a.kind) ? 26 : 32;
    const bool led = any(a.lead) && a.turn >= 0;
    const int turn = led ? video_at(*e, a.turn) : t;
    Shot lead = place(any(a.lead) ? a.lead : a.place, led ? std::min(a.zoom, 1.5) : a.zoom, margin, led ? "actor" : a.role);
    if (led && (exits(a.kind) || a.kind == Kind::ThiefKilled)) lead.role = "key";
    // the approach: over before the event, or before what leads to it
    const int due = led ? std::min(turn - ticks(.15), slow) : std::min(slow + ticks(.2), t - ticks(.5));
    if (!approached) {
      const double want = std::max(e->look.approach, duration(last_pose(due), lead.aim));
      const int room = due - (shots.size() > 1 ? shots.back().begin + shots.back().dur + ticks(.45) : ticks(e->look.open == Look::Wide ? .35 : .1));
      // a take cut short by the round's start: the approach may use the time up to the event, never less than 2 s if there is any
      const int late = t - ticks(.35);
      int arrive = due;
      if (room < ticks(want)) arrive = std::min(late, due + ticks(want) - room);
      const int there = go(lead, arrive, want);
      e->approach_from = shots.back().begin;
      e->approach_to = there;
      approached = true;
    } else {
      go(lead, due, 1.3);
    }
    if (led) {
      if (a.runner) {
        Shot run;
        run.path = follow(film, e->frames, a.runner, a.zoom, turn - ticks(.3), t);
        run.aim = run.path[size_t(t)];
        run.follow = a.runner;
        run.role = "carrier";
        run.creep = 0;
        go(run, std::min(turn + ticks(1.0), t - ticks(.2)), .9);
        go(place(a.place, a.zoom, margin, a.role), t - ticks(.05), .8);
      } else {
        go(place(a.place, a.zoom, margin, a.role), t - ticks(.45), 1.0);
      }
    } else if (a.kind == Kind::Unlucky) {
      go(place(a.place, a.zoom, 34, a.role), t - ticks(.3), 1.2);
    }
    busy = t + ticks(1.0);
    // the result: who is left, or the place itself
    if (a.survivor) {
      const int leave = t + ticks(1.05);
      const int src = e->frames[size_t(std::min(n - 1, leave))].source;
      const int seat = seat_of(a.survivor);
      bool there = living(film, src, seat);
      for (int k = 0; k < ticks(.6) && there; ++k) there = src + k >= int(film.src.size()) || living(film, src + k, seat);
      if (there && leave + ticks(1.2) < stop) {
        Shot s;
        s.path = follow(film, e->frames, a.survivor, a.kind == Kind::LastStanding ? 1.45 : 1.5, leave - ticks(.3), stop - 1);
        s.follow = a.survivor;
        s.role = a.kind == Kind::LastStanding ? "survivor" : "carrier";
        const Pose to = s.path[size_t(std::min(n - 1, leave + ticks(1.2)))];
        s.aim = to;
        const int dur = ticks(std::max(1.2, duration(last_pose(leave), to)));
        go(s, leave + dur, 1.2);
        busy = leave + dur;
      }
    } else if (i + 1 < st.beats.size()) {   // the story goes on: the place it left, then the field again, never a long look at nobody
      const int leave = t + ticks(a.kind == Kind::Unlucky ? 1.8 : 1.25);
      const int next = video_at(*e, locate(film, st.beats[i + 1].at)) - ticks(1.0);
      if (leave + ticks(1.3) < next) {
        Shot wide;
        wide.creep = 0;
        go(wide, leave + ticks(1.3), 1.3);
        busy = t + ticks(1.0);
      }
    }
  }
  if (e->look.close == Look::Pull && shots.size() > 1) {
    Shot wide;
    wide.creep = 0;
    const Pose from = last_pose(n - 1);
    const int dur = ticks(std::max(1.5, duration(from, {})));
    const int begin = std::max({busy - ticks(.1), shots.back().begin + shots.back().dur, n - kFadeFrames - dur});
    if (begin + ticks(.7) < n) {
      wide.begin = begin;
      wide.dur = std::min(dur, std::max(ticks(.7), n - 4 - begin));
      shots.push_back(wide);
    }
  }

  for (int j = 0; j < n; ++j) {
    Pose p = shots.front().at(j);
    const Shot* on = &shots.front();
    for (size_t k = 1; k < shots.size(); ++k) {
      const Shot& s = shots[k];
      if (j < s.begin) break;
      p = mix(p, s.at(j), ease(double(j - s.begin) / s.dur));
      if (j >= s.begin + s.dur / 2) on = &s;
    }
    Frame& f = e->frames[size_t(j)];
    static_cast<Pose&>(f) = p;
    f.role = on->role;
    f.box = on->follow ? positions(film, f.source, on->follow) : on->box;
    if (!any(f.box)) f.box = Box{};
    f.mask = f.box.mask;
  }
  limit(e->frames);
}

const char* const kLooks[2][2] = {{"wide-pull", "wide-rest"}, {"sweep-pull", "sweep-rest"}};
}  // namespace

const char* name(const Look& l) { return kLooks[l.open][l.close]; }

Look look_of(size_t index, size_t count, const Story& s) {
  Look l;
  l.open = index % 2 ? Look::Sweep : Look::Wide;
  l.close = index % 4 == 0 || index % 4 == 3 ? Look::Pull : Look::Rest;
  l.approach = index % 2 ? 2.4 : 2.1;
  // "the field opens around the one who is left"; and the last picture of the video is under the end card
  if (index + 1 == count || (!s.beats.empty() && s.beats.back().event.kind == Kind::LastStanding && s.beats.back().show == Show::Act)) l.close = Look::Pull;
  return l;
}

Edit direct(const Film& film, const Story& story, const Look& look, bool fade_in, bool fade_out) {
  Edit e;
  e.look = look;
  if (film.src.empty()) return e;
  std::vector<int> start = film.start;
  if (start.empty()) start.push_back(0);
  std::vector<Act> acts;
  for (size_t i = 0; i < story.beats.size(); ++i)
    if (story.beats[i].show == Show::Act) acts.push_back(resolve(film, story, int(i)));
  for (size_t i = 0; i + 1 < acts.size();) {   // two events the camera cannot both be at: the one that tells more keeps it, the other passes at normal speed
    const Act &a = acts[i], &b = acts[i + 1];
    const int turn = b.turn >= 0 ? b.turn : b.at;
    const Box& to = any(b.lead) ? b.lead : b.place;
    const bool apart = std::upper_bound(start.begin(), start.end(), a.at) != std::upper_bound(start.begin(), start.end(), b.at);
    // from 0.45 s after the first one; around it and before the second the film runs slower, which gives about a second more
    if (apart || !any(a.place) || !any(to) || duration(fit(a.place, a.zoom, 32), fit(to, 1.5, 32)) <= (turn - a.at) / fps + .6) ++i;
    else acts.erase(acts.begin() + int(i) + (rank(a.kind) > rank(b.kind) ? 1 : 0));
  }
  for (size_t i = 0; i < start.size(); ++i) {
    const int from = start[i], len = (i + 1 < start.size() ? start[i + 1] : int(film.src.size())) - from;
    if (len <= 0) continue;
    const std::vector<Tick> t = timeline(acts, from, len);
    if (t.empty()) continue;
    const int have = int(e.frames.size());
    const int lap = e.cuts.empty() ? 0 : std::min({kDissolveFrames, int(t.size()) / 3, int(e.cuts.back().clock.size()) / 3});
    Cut c;
    c.video = have - lap;
    c.from = from;
    c.count = len;
    c.take = int(i);
    for (size_t j = 0; j < t.size(); ++j) {
      Frame f;
      f.source = from + std::clamp(int(std::floor(t[j].at + .5)), 0, len - 1);
      f.speed = t[j].speed;
      if (int(j) < lap) {
        Frame& under = e.frames[size_t(c.video) + j];
        f.under = under.source;
        f.mix = double(j + 1) / (lap + 1);
        under = f;
      } else {
        e.frames.push_back(f);
      }
      c.clock.push_back(t[j].at);
    }
    e.cuts.push_back(std::move(c));
  }
  camera(film, story, acts, &e);
  const int n = int(e.frames.size());
  for (int j = 0; j < std::min(kFadeFrames, n / 2); ++j) {
    const double l = double(j) / kFadeFrames;
    if (fade_in) e.frames[size_t(j)].light = l;
    if (fade_out) e.frames[size_t(n - 1 - j)].light = l;
  }
  for (const Act& a : acts) {
    Hit h;
    h.beat = a.beat;
    h.source = a.at;
    h.video = video_at(e, a.at);
    h.kind = a.kind;
    h.shot = a.shot;
    h.zoom = e.frames[size_t(h.video)].z;
    e.hits.push_back(h);
  }
  for (size_t i = 0; i < story.moments.size(); ++i)
    e.titles.push_back(i == 0 || i >= story.starts.size() ? 0 : video_at(e, locate(film, story.starts[i] + 1)));
  return e;
}

bool shows(const Film& film, const Story& story, const Edit& edit, const hl::Event& e) {
  constexpr double kClose = 1.2;   // more than the wide openings (1 and 1.13)
  bool close = false;
  for (const Hit& h : edit.hits) {
    const hl::Event& own = story.beats[size_t(h.beat)].event;
    if (own.kind == e.kind && own.last.n == e.last.n && own.seat == e.seat) return true;
    close = close || h.zoom >= kClose;
  }
  std::vector<std::pair<uint32_t, uint8_t>> at;   // when, who
  if (e.kind == Kind::KeyScramble) {
    for (auto p = story.log.rbegin(); p != story.log.rend() && at.size() < 3; ++p)
      if (p->what == Prim::Steal && p->at.n >= e.first.n && p->at.n <= e.last.n) at.emplace_back(p->at.n, bit(p->seat));
  } else if (exits(e.kind)) {
    at.emplace_back(e.last.n, bit(e.seat));
  } else {
    for (const hl::PrimEv& p : story.log)
      if (p.what == Prim::Death && p.at.n >= std::min(e.first.n, e.last.n) && p.at.n <= e.last.n && ((e.victims | e.seats) & bit(p.seat))) at.emplace_back(p.at.n, bit(p.seat));
  }
  if (at.empty()) at.emplace_back(e.last.n, e.victims ? e.victims : uint8_t(e.seats | bit(e.seat)));
  if (film.src.empty() || edit.frames.empty()) return false;
  for (const auto& [set, who] : at) {
    const int i = locate(film, set);
    if (film.src[size_t(i)].set > set + 4 || film.src[size_t(i)].set + 4 < set) return false;   // between two takes
    const Frame& f = edit.frames[size_t(video_at(edit, i))];
    if (std::abs(f.source - i) > 4) return false;
    if (close && f.z < kClose) return false;
    const Box b = positions(film, i, who);
    if (!any(b) || b.left < f.x - 128 / f.z || b.right > f.x + 128 / f.z || b.top < f.y - 192 / f.z || b.bottom > f.y + 192 / f.z) return false;
  }
  return true;
}

// ── the commentator's bubble ───────────────────────────────────────────────────────────────────────────────────────

Area seat_area(double x, double y, const Pose& p) {
  constexpr double w = 9, up = 16, down = 10;   // a bomber with its hat, around the point the camera follows
  const double cx = 128 + (x - p.x) * p.z, cy = 192 + (y - 8 - p.y) * p.z;
  return {cx - w * p.z, cy - up * p.z, cx + w * p.z, cy + down * p.z};
}

bool upper_corner(const std::vector<Area>& event, const std::vector<Area>& who, const std::function<Area(bool)>& box, bool* over_event, bool* over_who) {
  const Area at[2] = {box(false), box(true)};
  const auto share = [](const std::vector<Area>& v, const Area& b) {
    return v.empty() ? 0. : double(std::count_if(v.begin(), v.end(), [&](const Area& a) { return a.hits(b); })) / double(v.size());
  };
  // an event right beside a corner sends the bubble to the other one too: it would lie at its feet and over what the game itself says there
  constexpr double kNear = 36;
  std::vector<Area> wide = event;
  for (Area& a : wide) a.top -= kNear, a.bottom += kNear;
  double cost[2], ev[2], people[2];
  for (int i = 0; i < 2; ++i) {
    ev[i] = share(event, at[i]), people[i] = share(who, at[i]);
    cost[i] = 3 * ev[i] + people[i] + share(wide, at[i]);
  }
  const bool up = cost[1] + .05 < cost[0];   // the lower one when it makes no difference
  if (over_event) *over_event = ev[up] > 0;
  if (over_who) *over_who = people[up] > 0;
  return up;
}

std::vector<int> told(const Story& story, const Edit& edit) {
  std::vector<std::pair<int, int>> best;   // rank, moment
  for (const Hit& h : edit.hits) {
    const Beat& b = story.beats[size_t(h.beat)];
    const auto it = std::find_if(best.begin(), best.end(), [&](const auto& x) { return x.second == b.moment; });
    if (it == best.end()) best.emplace_back(rank(b.event.kind), b.moment);
    else it->first = std::max(it->first, rank(b.event.kind));
  }
  std::stable_sort(best.begin(), best.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<int> out;
  for (const auto& x : best) out.push_back(x.second);
  return out;
}

Bubble bubble(const Film& film, const Story& story, const Edit& edit, const About& a, const std::function<Area(bool)>& box) {
  Bubble b;
  const int n = int(edit.frames.size());
  int at = -1;
  for (const Hit& h : edit.hits)
    if (story.beats[size_t(h.beat)].moment == a.moment) at = std::max(at, h.video);
  if (at < 0 || film.src.empty()) return b;
  const int i = locate(film, a.last);   // its last event can come after the one the camera is at
  if (film.src[size_t(i)].set <= a.last + 4 && film.src[size_t(i)].set + 4 >= a.last) at = std::max(at, video_at(edit, i));
  b.lit = n;
  while (b.lit > 0 && edit.frames[size_t(b.lit - 1)].light < 1) --b.lit;   // before the picture goes dark
  if (b.lit - (at + kBubbleAfter) < kBubbleMin) return b;
  b.from = at + kBubbleAfter;
  b.to = n;
  // where it happened, and where the people are, on the picture as the camera shows it while the bubble is up
  std::vector<Box> places;   // each one's own: two who fall at two ends of the field leave the middle free
  const int src = edit.frames[size_t(at)].source;
  const auto find = [&](uint8_t mask, double back) {
    for (int q = 0; q < 8; ++q)
      for (int j = src; (mask & bit(q)) && j >= std::max(0, src - ticks(back)); --j) {
        if (!visible(film, j, q)) continue;
        const UiRamSlot& p = film.src[size_t(j)].ram.slot[size_t(q)];
        Box o;
        o.add(q, p.x, p.y - 8);
        places.push_back(o);
        break;
      }
  };
  find(a.fallen, 1.0);
  if (places.empty()) find(a.seats, .25);
  std::vector<Area> event, who;
  for (int j = b.from; j < b.to; j += 3) {
    const Frame& f = edit.frames[size_t(j)];
    const auto seen = [](const Area& r) { return r.right > 0 && r.left < 256 && r.bottom > 0 && r.top < 384; };
    for (const Box& o : places)
      if (const Area r = seat_area(o.left, o.top + 8, f); seen(r)) event.push_back(r);
    for (int q = 0; q < 8; ++q) {
      if (!(a.seats & bit(q)) || !living(film, f.source, q)) continue;
      const UiRamSlot& p = film.src[size_t(f.source)].ram.slot[size_t(q)];
      const Area r = seat_area(p.x, p.y, f);
      if (seen(r)) who.push_back(r);
    }
  }
  b.upper = upper_corner(event, who, box, &b.event, &b.who);
  return b;
}

void share(const Edit& edit, const std::vector<About>& about, std::vector<Bubble>* v) {
  const auto part = [&](size_t i) { return size_t(about[i].moment) < edit.titles.size() ? edit.titles[size_t(about[i].moment)] : 0; };
  const auto readable = [](const Bubble& b) { return std::min(b.to, b.lit) - b.from >= kBubbleMin; };
  for (size_t i = 0; i < v->size(); ++i) {
    Bubble& b = (*v)[i];
    if (!b.on()) continue;
    std::vector<Bubble> before = *v;   // the ones already placed, if this one has to go
    for (size_t k = 0; k < i && b.on(); ++k) {
      Bubble& o = (*v)[k];
      if (!o.on()) continue;
      const bool first = b.from < o.from;   // b comes before o
      Bubble &a = first ? b : o, &z = first ? o : b;
      const int next = part(first ? k : i);
      const int end = next - a.from >= kBubbleMin ? std::min(next, z.from) : z.from;
      a.to = std::min(a.to, end);
      if (!readable(a) || a.from == z.from) {
        *v = before;
        (*v)[i] = Bubble{};
      }
    }
  }
}

// ── the sound ──────────────────────────────────────────────────────────────────────────────────────────────────────

std::vector<int16_t> sound(const Edit& edit, const std::vector<std::vector<int16_t>>& pcm, int hz) {
  // A windowed sinc (16 pairs) reads between the recording's samples: at 1/3 speed anything simpler adds a hiss of its own. At normal speed
  // the places are whole samples and the sound is the recording's, bit for bit.
  constexpr int kTaps = 16, kPhases = 512;
  static const std::vector<float> table = [] {
    std::vector<float> t(size_t(kPhases + 1) * kTaps);
    for (int p = 0; p <= kPhases; ++p) {
      double sum = 0;
      for (int k = 0; k < kTaps; ++k) {
        const double x = k - (kTaps / 2 - 1) - double(p) / kPhases;
        const double s = std::abs(x) < 1e-9 ? 1 : std::sin(kPi * x) / (kPi * x);
        const double w = std::abs(x) >= kTaps / 2. ? 0 : .5 + .5 * std::cos(kPi * x / (kTaps / 2.));
        t[size_t(p * kTaps + k)] = float(s * w);
        sum += s * w;
      }
      for (int k = 0; k < kTaps; ++k) t[size_t(p * kTaps + k)] = float(t[size_t(p * kTaps + k)] / sum);
    }
    return t;
  }();
  const double per = hz / fps;   // pairs per picture
  const size_t total = size_t(std::lround(double(edit.frames.size()) * per));
  std::vector<float> out(2 * total);
  for (size_t i = 0; i < edit.cuts.size(); ++i) {
    const Cut& c = edit.cuts[i];
    if (size_t(c.take) >= pcm.size()) continue;
    const std::vector<int16_t>& in = pcm[size_t(c.take)];   // by the take, not by its place: one without pictures moves nothing
    const int have = int(in.size() / 2);
    const int n = int(c.clock.size());
    // the dissolves: this take comes in over the one before and goes out under the next
    const int in_lap = i == 0 ? 0 : edit.cuts[i - 1].video + int(edit.cuts[i - 1].clock.size()) - c.video;
    const int out_lap = i + 1 == edit.cuts.size() ? 0 : c.video + n - edit.cuts[i + 1].video;
    const size_t from = size_t(std::lround(c.video * per)), to = std::min(total, size_t(std::lround((c.video + n) * per)));
    for (size_t k = from; k < to; ++k) {
      const double u = double(k) / per - c.video;
      const int j = std::clamp(int(u), 0, n - 1);
      const double step = j + 1 < n ? c.clock[size_t(j + 1)] - c.clock[size_t(j)] : j > 0 ? c.clock[size_t(j)] - c.clock[size_t(j - 1)] : 1;
      double x = (c.clock[size_t(j)] + (u - j) * step) * per;
      if (std::abs(x - std::round(x)) < 1e-3) x = std::round(x);
      const int whole = int(std::floor(x));
      const int phase = int((x - whole) * kPhases + .5);
      double g = 1;
      if (u < in_lap) g *= std::sin(.5 * kPi * std::max(0., u) / in_lap);
      if (u > n - out_lap) g *= std::cos(.5 * kPi * std::min(1., (u - (n - out_lap)) / out_lap));
      const float* w = &table[size_t(phase * kTaps)];
      for (int ch = 0; ch < 2; ++ch) {
        double v = 0;
        for (int q = 0; q < kTaps; ++q) {
          const int s = whole + q - (kTaps / 2 - 1);
          if (s >= 0 && s < have) v += double(w[q]) * in[size_t(2 * s + ch)];
        }
        out[2 * k + size_t(ch)] += float(g * v);
      }
    }
  }
  std::vector<int16_t> r(out.size());
  for (size_t k = 0; k < total; ++k) {   // the fades, with the pictures'
    const double u = double(k) / per;
    const int j = std::min(int(u), int(edit.frames.size()) - 1);
    const double a = edit.frames[size_t(j)].light, b = j + 1 < int(edit.frames.size()) ? edit.frames[size_t(j + 1)].light : a;
    const double g = a + (b - a) * (u - j);
    for (int ch = 0; ch < 2; ++ch) r[2 * k + size_t(ch)] = int16_t(std::lround(std::clamp(double(out[2 * k + size_t(ch)]) * g, -32768., 32767.)));
  }
  return r;
}

// ── what fits ──────────────────────────────────────────────────────────────────────────────────────────────────────

Ledger::Ledger(const std::vector<Story>& stories, int room) : room_(room) {
  for (const Story& s : stories) {
    Entry e;
    e.star = s.star;
    e.score = s.score;
    e.frames = int(s.frames());
    left_.push_back(e);
  }
}

bool Ledger::take(size_t i, int frames) {
  if (!wanted(i)) return false;
  left_[i].frames = frames;
  for (;;) {
    int sum = used_, others = 0;
    Entry* worst = nullptr;
    for (Entry& e : left_) {
      if (!e.in || e.done) continue;
      sum += e.frames;
      ++others;
      if (!worst || (worst->star != e.star ? worst->star : e.score <= worst->score)) worst = &e;
    }
    if (sum <= room_ || !worst) break;
    worst->in = false;
    ++dropped_;
    if (worst == &left_[i]) return false;
  }
  left_[i].done = true;
  used_ += frames;
  return true;
}
}  // namespace blt2::replay::summary
