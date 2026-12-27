// app20/tests/app_tests/test_l26_yastik_ses.cpp -- [L26-YASTIK-SES] session/net_late.h: the skip planner that takes the
// catch-up's audio surplus out in a few small cuts at quiet points (rulings 223 / 224), and the dynamic cushion of the
// late-fill catch-up (ruling 215). docs/v35/L26-YASTIK-SES.md.
#include <cmath>
#include <cstdint>
#include <vector>

#include "session/net_late.h"
#include "test_main.h"

namespace nl = blt2::session::netlate;
using nl::LayerC;
using nl::SkipCut;
using nl::SkipPlanner;
using nl::Tracker;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHz = 32728.5;

std::vector<int16_t> tone(uint32_t n, double hz, double amp, uint32_t phase0 = 0) {
  std::vector<int16_t> v(2 * n);
  for (uint32_t i = 0; i < n; ++i) {
    const double x = amp * std::sin(2.0 * kPi * hz * double(i + phase0) / kHz);
    v[2 * i] = int16_t(std::lround(x));
    v[2 * i + 1] = int16_t(std::lround(0.5 * x));
  }
  return v;
}

std::vector<int16_t> noise(uint32_t n, double amp, uint32_t seed) {
  std::vector<int16_t> v(2 * n);
  uint32_t x = seed * 2654435761u + 1u;
  for (auto& s : v) {
    x = x * 1664525u + 1013904223u;
    s = int16_t(std::lround(amp * (double(x >> 8) / double(1u << 24) * 2.0 - 1.0)));
  }
  return v;
}

int max_step(const std::vector<int16_t>& v) {
  int m = 0;
  for (size_t f = 1; f < v.size() / 2; ++f)
    for (int ch = 0; ch < 2; ++ch) m = std::max(m, std::abs(int(v[2 * f + ch]) - int(v[2 * (f - 1) + ch])));
  return m;
}

// Cuts `want` frames out of `in` (held whole) and returns the output; *cut gets the cut.
std::vector<int16_t> cut_once(const std::vector<int16_t>& in, uint32_t want, SkipCut* cut) {
  SkipPlanner p;
  p.hold(in.data(), uint32_t(in.size() / 2));
  p.cut_at_quietest(want, false, cut);
  std::vector<int16_t> out;
  p.flush(out);
  return out;
}

// Everything outside [pos, pos + fade) of the output is the input with [pos + fade, pos + fade + len) taken out, bit
// for bit.
bool bit_exact_outside(const std::vector<int16_t>& in, const std::vector<int16_t>& out, const SkipCut& c) {
  const size_t F = nl::kSkipFade, n_in = in.size() / 2, n_out = out.size() / 2;
  if (n_out + c.len != n_in) return false;
  for (size_t f = 0; f < c.out_pos; ++f)
    if (out[2 * f] != in[2 * f] || out[2 * f + 1] != in[2 * f + 1]) return false;
  for (size_t f = c.out_pos + F; f < n_out; ++f)
    if (out[2 * f] != in[2 * (f + c.len)] || out[2 * f + 1] != in[2 * (f + c.len) + 1]) return false;
  return true;
}

// The device queue of a net-paced station, drained at 547 frames per real frame (an early frame at factor 2: half).
struct Station {
  SkipPlanner p;
  double surplus = 0.0, device = 2048.0;
  uint64_t in = 0, out = 0, dropped = 0;
  uint32_t dev_max = 0;
  std::vector<uint64_t> planned_at;   // output frame of every planned cut
  void frame(const std::vector<int16_t>& blk, bool early) {
    const uint32_t n = uint32_t(blk.size() / 2);
    in += n;
    std::vector<int16_t> o;
    SkipCut c;
    const uint32_t k = p.step(blk.data(), n, surplus, uint32_t(device), 2048, 2048 + 4096, o, &c);
    surplus = std::max(0.0, surplus - double(k));
    if (c.made && !c.forced) planned_at.push_back(out + c.out_pos);
    if (device > 2048 + 4096) dropped += o.size() / 2;
    else device += double(o.size() / 2), out += o.size() / 2;
    dev_max = std::max(dev_max, uint32_t(device));
    device = std::max(0.0, device - (early ? 273.5 : 547.0));
    if (early) surplus += 273.5;
    surplus = std::min(surplus, std::max(0.0, device + p.held() - 2048.0));   // the pacer's clamp
  }
};

}  // namespace

// Limits: no cut above kSkipMax, none in a buffer too short for the fade, frames are conserved, a cut of silence leaves
// silence.
TEST(l26s_skip_cut_limits) {
  SkipCut c;
  std::vector<int16_t> shortv = noise(100, 8000.0, 1);
  std::vector<int16_t> o = cut_once(shortv, 500, &c);
  CHECK(!c.made);
  CHECK(o == shortv);
  std::vector<int16_t> big = noise(4096, 8000.0, 2);
  o = cut_once(big, 5000, &c);
  CHECK(c.made);
  CHECK(c.len <= nl::kSkipMax && c.len + nl::kSkipAlign >= nl::kSkipMax);
  CHECK_EQ(o.size() / 2 + c.len, size_t(4096));
  std::vector<int16_t> z(2 * 3000, 0);
  o = cut_once(z, 1309, &c);
  CHECK_EQ(c.len, 1309U);   // silence: every phase matches, the longest is kept
  for (int16_t v : o) CHECK_EQ(v, int16_t(0));
}

// Everything outside the join's fade is the original audio, bit for bit (noise, a tone, a mix).
TEST(l26s_skip_bit_exact_outside_the_cut) {
  for (int kind = 0; kind < 3; ++kind) {
    std::vector<int16_t> in = kind == 0 ? noise(3500, 12000.0, 3) : tone(3500, kind == 1 ? 523.0 : 97.0, 15000.0);
    if (kind == 2) {
      const std::vector<int16_t> b = noise(3500, 3000.0, 4);
      for (size_t i = 0; i < in.size(); ++i) in[i] = int16_t(in[i] + b[i]);
    }
    SkipCut c;
    const std::vector<int16_t> out = cut_once(in, 1200, &c);
    CHECK(c.made);
    CHECK(bit_exact_outside(in, out, c));
  }
}

// The cut lands in the quietest stretch: a 50 ms dip (-30 dB) inside loud noise takes the whole cut and its fade, and
// the cut counts as quiet (<= -6 dB against its second).
TEST(l26s_skip_quiet_point) {
  std::vector<int16_t> in = noise(4096, 16000.0, 5);
  const uint32_t d0 = 2100, d1 = d0 + 1636;   // the dip
  for (uint32_t f = d0; f < d1; ++f)
    for (int ch = 0; ch < 2; ++ch) in[2 * f + ch] = int16_t(in[2 * f + ch] / 32);
  SkipPlanner p;
  std::vector<int16_t> pre = noise(30000, 16000.0, 6);   // the surrounding second
  p.hold(pre.data(), 30000);
  std::vector<int16_t> sink;
  p.flush(sink);
  p.hold(in.data(), 4096);
  SkipCut c;
  CHECK(p.cut_at_quietest(1309, false, &c) > 0);
  CHECK(c.out_pos >= d0 && c.out_pos + nl::kSkipFade + c.len <= d1);
  CHECK(c.db <= -20.0);
  CHECK_EQ(p.stats().quiet, 1ULL);
  CHECK_EQ(p.stats().forced, 0ULL);
}

// Click-free joins. For any input the join's step is at most the larger of the two sides' own steps plus
// |b - a| * pi / (2 F) (the raised cosine's slope); on tones whose period fits the phase search the cut is phase-matched
// and no step is clearly larger than the tone's own.
TEST(l26s_skip_click_free_on_tones_and_mixes) {
  const double fade = double(nl::kSkipFade);
  for (double hz : {440.0, 1000.0, 3000.0, 110.0, 55.0}) {
    const double amp = 20000.0;
    const std::vector<int16_t> in = tone(4000, hz, amp);
    SkipCut c;
    const std::vector<int16_t> out = cut_once(in, 1309, &c);
    CHECK(c.made);
    const int own = max_step(in);
    const int got = max_step(out);
    CHECK(got <= own + int(amp * kPi / fade) + 2);   // the bound
    if (hz * double(nl::kSkipAlign) >= kHz) CHECK(got <= own + own / 8 + 4);   // period <= the phase search
  }
  std::vector<int16_t> mix = tone(4000, 523.0, 9000.0);
  const std::vector<int16_t> b = tone(4000, 659.0, 9000.0, 17);
  const std::vector<int16_t> nz = noise(4000, 1500.0, 7);
  for (size_t i = 0; i < mix.size(); ++i) mix[i] = int16_t(mix[i] + b[i] + nz[i]);
  SkipCut c;
  const std::vector<int16_t> out = cut_once(mix, 1309, &c);
  CHECK(c.made);
  CHECK(max_step(out) <= max_step(mix) + int(21000.0 * kPi / fade) + 2);
}

// Spacing: planned cuts are at least kSkipSpacing of output apart, and the surplus leaves (no growth, no drops) while a
// station catches up at a third of its frames early.
TEST(l26s_skip_spacing_and_no_cap_drops_at_a_moderate_catch_up) {
  Station s;
  for (int f = 0; f < 3600; ++f) s.frame(noise(547, 6000.0, uint32_t(f)), f % 3 == 0);
  CHECK(s.p.stats().cuts > 10ULL);
  for (size_t i = 1; i < s.planned_at.size(); ++i) CHECK(s.planned_at[i] - s.planned_at[i - 1] + nl::kSkipFade >= nl::kSkipSpacing);
  CHECK_EQ(s.dropped, 0ULL);
  CHECK(s.p.stats().max_cut <= nl::kSkipMax);
  CHECK(s.surplus < double(nl::kSkipMax + nl::kSkipSearch + 2 * 547));
  CHECK_EQ(s.in, s.out + s.p.stats().frames + s.p.held());
}

// The cap: a station running EVERY frame early (the surplus grows a full half frame per frame) never reaches the cap:
// forced cuts come first, and the old block drop never happens.
TEST(l26s_skip_forced_cut_before_the_cap) {
  Station s;
  for (int f = 0; f < 1200; ++f) s.frame(noise(547, 6000.0, uint32_t(f)), true);
  CHECK(s.p.stats().forced > 0ULL);
  CHECK_EQ(s.dropped, 0ULL);
  CHECK(s.dev_max <= 2048U + 4096U);
  CHECK(s.p.stats().max_cut <= nl::kSkipMax);
}

// A queue near the cap with little booked surplus (an armed station whose queue grew otherwise): the planner holds a full
// cut's worth before the cap, so every forced cut is a whole one (not a run of block-sized ones), and nothing is dropped.
TEST(l26s_skip_forced_cuts_are_whole_ones) {
  SkipPlanner p;
  double device = 2048.0;
  uint64_t dropped = 0;
  for (int f = 0; f < 2000; ++f) {
    const std::vector<int16_t> blk = noise(547, 7000.0, uint32_t(f));
    std::vector<int16_t> o;
    SkipCut c;
    p.step(blk.data(), 547, 0.0, uint32_t(device), 2048, 2048 + 4096, o, &c);
    if (c.made) CHECK(c.len + nl::kSkipAlign >= nl::kSkipMax);
    if (device > 2048 + 4096) dropped += o.size() / 2;
    else device += double(o.size() / 2);
    device = std::max(0.0, device - 400.0);   // the device drains less than the station produces
  }
  CHECK(p.stats().forced > 10ULL);
  CHECK_EQ(p.stats().forced, p.stats().cuts);
  CHECK_EQ(dropped, 0ULL);
}

// No surplus: the planner passes every block through at once, untouched.
TEST(l26s_skip_passes_through_without_surplus) {
  SkipPlanner p;
  for (int f = 0; f < 200; ++f) {
    const std::vector<int16_t> blk = noise(547, 9000.0, uint32_t(f));
    std::vector<int16_t> o;
    CHECK_EQ(p.step(blk.data(), 547, 0.0, 2048, 2048, 6144, o), 0U);
    CHECK(o == blk);
    CHECK_EQ(p.held(), 0U);
  }
  CHECK_EQ(p.stats().cuts, 0ULL);
}

namespace {

// A station at L = 5 with sets arriving at i * F + jitter (ms), polled once per frame.
struct JSim {
  Tracker t;
  LayerC c;
  double now = 100.0;
  double next_set_ms = 0.0;   // the arrival time of the next set (ms, relative to the start)
  long long set_i = 0;
  double t0 = 0.0;
  uint32_t x = 12345;
  explicit JSim(bool arm = true) {
    c.ds_epoch = 3;
    c.L = 5;
    c.sets_rx = 1000;
    c.sets_consumed = 995;
    c.srtt_ms = 40.0;
    t.frame(now, c);
    t0 = now * 1000.0;
    if (arm) {
      c.own_lag_bad += 1;   // a visible substitute arms it
      t.frame(now, c);
    }
  }
  double rnd() {
    x = x * 1664525u + 1013904223u;
    return double(x >> 8) / double(1u << 24);
  }
  // one frame; sets whose arrival time passed are received; jitter_ms: uniform [0, jitter_ms) per set
  void frame(double jitter_ms) {
    now += 1.0 / 59.8261;
    const double tm = now * 1000.0 - t0;
    while (true) {
      const double due = double(set_i) * (1000.0 / 59.8261) + next_set_ms;
      if (due > tm) break;
      ++c.sets_rx;
      ++set_i;
      next_set_ms = rnd() * jitter_ms;
    }
    if (c.sets_rx - c.sets_consumed > 1) ++c.sets_consumed;
    t.frame(now, c);
  }
};

}  // namespace

// The estimator alone (arrival offsets set exactly, no poll quantization): fast attack, slow release, the maximum, and
// no flapping for a spread that hovers between 0.85 and 1.1 x the first threshold.
namespace {
struct CSim {
  nl::Cushion c;
  long long i = 0;
  double t_s = 0.0;
  // one set per frame whose offset spreads over [0, w] (30 values evenly: p75 - p25 = 15 / 29 w)
  void sets(int frames, double w) {
    for (int k = 0; k < frames; ++k, ++i) {
      t_s = double(i) / 59.8261;
      const double off = double((i * 7) % 30) * w / 29.0;
      c.arrival(t_s * 1000.0 + off, i);
      c.update(t_s);
    }
  }
};
}  // namespace

TEST(l26s_cushion_attack_release_max_hysteresis) {
  const double k = 29.0 / 15.0;   // w for a spread J: w = J * k
  CSim s;
  s.sets(600, 5.0 * k);   // calm (J 5 ms)
  CHECK_EQ(s.c.level(), 0);
  int to2 = -1;
  for (int f = 0; f < 300; ++f) {
    s.sets(1, 200.0 * k);   // very jittery
    if (to2 < 0 && s.c.level() == 2) to2 = f;
    CHECK(s.c.level() <= nl::kCushMax);
  }
  CHECK(to2 >= 0 && to2 <= 62);   // within about a second (both half windows jittery)
  int first_down = -1, second_down = -1;
  for (int f = 0; f < 1500; ++f) {
    s.sets(1, 5.0 * k);
    if (first_down < 0 && s.c.level() < 2) first_down = f;
    if (second_down < 0 && s.c.level() < 1) second_down = f;
  }
  // kCushReleaseS of calm after the newer half window turned calm ([C-AKIS-2] 5 s, was 10 s: 299 frames, was 598)
  const int R = int(nl::kCushReleaseS * 59.8261);
  CHECK(first_down >= R && first_down <= R + 42);
  CHECK(second_down >= first_down + R && second_down <= first_down + R + 4);   // and kCushReleaseS more for the second level
  // +1 only: a spread between T1 and T2
  CSim m;
  m.sets(200, 0.5 * (nl::kCushT1Ms + nl::kCushT2Ms) * k);
  CHECK_EQ(m.c.level(), 1);
  // hysteresis: J alternating every 1.5 s between 0.85 and 1.1 x T1 keeps level 1, no change at all
  CSim h;
  h.sets(120, 1.1 * nl::kCushT1Ms * k);
  CHECK_EQ(h.c.level(), 1);
  int changes = 0, last = h.c.level();
  for (int f = 0; f < 3600; ++f) {
    h.sets(1, ((f / 90) % 2 ? 0.85 : 1.1) * nl::kCushT1Ms * k);
    if (h.c.level() != last) ++changes, last = h.c.level();
  }
  CHECK_EQ(changes, 0);
}

// Through the tracker (arrivals seen at the frame polls): a very jittery link reaches +2 within ~1.3 s of arming data.
TEST(l26s_cushion_through_the_tracker) {
  JSim s;
  for (int f = 0; f < 300; ++f) s.frame(2.0);
  CHECK_EQ(s.t.cushion(), 0);
  int to2 = -1;
  for (int f = 0; f < 300 && to2 < 0; ++f) {
    s.frame(400.0);
    if (s.t.cushion() == 2) to2 = f;
  }
  CHECK(to2 >= 0 && to2 <= 80);
  CHECK_EQ(s.t.min_q(), 3LL);
  CHECK(s.t.jitter_ms() >= nl::kCushT2Ms);
}

// The cushion keeps sets in hand: with cushion 1 the catch-up runs early only with 2 or more queued; lag_q moves up.
TEST(l26s_cushion_moves_min_q_and_lag_q) {
  JSim a;
  for (int f = 0; f < 120; ++f) a.frame(2.0);
  const long long lag_q0 = a.t.lag_q();
  CHECK_EQ(a.t.min_q(), 1LL);
  a.t.set_cushion_override(true, 1);
  a.frame(2.0);
  CHECK_EQ(a.t.cushion(), 1);
  CHECK_EQ(a.t.min_q(), 2LL);
  CHECK_EQ(a.t.lag_q(), std::min(5LL, lag_q0 + 1));
  // the knob overrides the dynamic level both ways
  JSim b;
  b.t.set_cushion_override(true, 0);
  for (int f = 0; f < 300; ++f) b.frame(150.0);
  CHECK_EQ(b.t.cushion(), 0);
  CHECK_EQ(b.t.min_q(), 1LL);
  b.t.set_cushion_override(false, 0);
  b.frame(150.0);
  CHECK_EQ(b.t.cushion(), 2);   // the dynamic level was measured all along
  // negative knob (L26-FIX's measurement): lag_q down, min_q stays 1
  b.t.set_cushion_override(true, -1);
  b.frame(150.0);
  CHECK_EQ(b.t.min_q(), 1LL);
}

// An on-time station (never armed) is unchanged: whatever its arrivals do, every output equals a tracker with the
// cushion pinned at 0 (L26-FIX's behaviour), frame by frame.
TEST(l26s_never_armed_is_unchanged) {
  JSim a(false), ref(false);
  ref.t.set_cushion_override(true, 0);
  for (int f = 0; f < 2400; ++f) {
    const double j = (f / 300) % 2 ? 150.0 : 3.0;
    a.frame(j);
    ref.frame(j);
    CHECK(!a.t.armed());
    CHECK_EQ(a.t.catchup(), ref.t.catchup());
    CHECK_EQ(a.t.lagging(), ref.t.lagging());
    CHECK_EQ(a.t.icon(a.now), ref.t.icon(ref.now));
    CHECK_EQ(a.t.queued(), ref.t.queued());
    CHECK_EQ(a.t.lag_q(), ref.t.lag_q());
    CHECK_EQ(a.t.min_q(), ref.t.min_q());
    CHECK_EQ(a.t.cushion(), 0);
  }
  CHECK(!a.t.catchup());
  CHECK(!a.t.lagging());
}

// ── [KUCUK-2, ruling 243] the optional maximum of the cushion (Gelişmiş "Yetişme payı": 2 kare = default, 4 kare) ──
namespace {
struct MSim {   // CSim with the maximum
  nl::Cushion c;
  int max_level = 2;
  long long i = 0;
  double t_s = 0.0;
  void sets(int frames, double w) {
    for (int k = 0; k < frames; ++k, ++i) {
      t_s = double(i) / 59.8261;
      const double off = double((i * 7) % 30) * w / 29.0;
      c.arrival(t_s * 1000.0 + off, i);
      c.update(t_s, max_level);
    }
  }
};
}  // namespace

// Which stored values mean 4: exactly 4; everything else (missing, 3, 5, -1, 99) is today's 2. [KUCUK-3] 0 and 1 are choices of their own
// now (test_kucuk3.cpp), so they left this list.
TEST(kucuk2_cushion_max_of) {
  CHECK_EQ(nl::cushion_max_of(4), 4);
  for (int v : {2, 3, 5, -1, 99}) CHECK_EQ(nl::cushion_max_of(v), 2);
  nl::Tracker t;
  CHECK_EQ(t.cushion_max(), 2);
  t.set_cushion_max(4);
  CHECK_EQ(t.cushion_max(), 4);
  t.set_cushion_max(3);
  CHECK_EQ(t.cushion_max(), 2);
  // the device setting (the host stores it): a Tracker that pinned nothing follows it, one that pinned its own does not
  nl::Tracker f, pinned;
  pinned.set_cushion_max(2);
  CHECK_EQ(f.cushion_max(), 2);
  nl::set_cushion_max_setting(4);
  CHECK_EQ(nl::cushion_max_setting().load(), 4);
  CHECK_EQ(f.cushion_max(), 4);
  CHECK_EQ(pinned.cushion_max(), 2);
  nl::set_cushion_max_setting(3);   // anything but 4 is the default
  CHECK_EQ(f.cushion_max(), 2);
  nl::set_cushion_max_setting(4);
  JSim live;   // the cushion follows the stored setting through the poll (no pin)
  for (int f2 = 0; f2 < 400; ++f2) live.frame(700.0);
  CHECK_EQ(live.t.cushion(), 4);
  nl::set_cushion_max_setting(2);   // restore: the other tests expect the default
  live.frame(700.0);
  CHECK_EQ(live.t.cushion(), 2);
  CHECK_EQ(f.cushion_max(), 2);
}

// With the default maximum nothing is different: the default argument, an explicit 2 and the invalid values give the very same
// level at every set, over a jitter that visits every band (also the bands of the optional levels).
TEST(kucuk2_max2_is_unchanged) {
  const double k = 29.0 / 15.0;
  MSim a, b, c3;
  a.max_level = 2, b.max_level = 2, c3.max_level = 3;   // 3 reads as 2
  nl::Cushion d;                                         // the default argument (the pre-KUCUK-2 call)
  long long i = 0;
  const double jit[] = {5, 25, 40, 55, 70, 90, 5, 30, 150, 5};
  for (double j : jit) {
    for (int f = 0; f < 400; ++f, ++i) {
      const double t_s = double(i) / 59.8261, off = double((i * 7) % 30) * j * k / 29.0;
      d.arrival(t_s * 1000.0 + off, i);
      d.update(t_s);
      a.sets(1, j * k), b.sets(1, j * k), c3.sets(1, j * k);
      CHECK_EQ(a.c.level(), d.level());
      CHECK_EQ(b.c.level(), d.level());
      CHECK_EQ(c3.c.level(), d.level());
      CHECK(d.level() <= nl::kCushMax);
    }
  }
}

// Below the third threshold both maxima behave alike (the bands of +1 and +2 do not move); above it only the 4 reaches +3 / +4.
TEST(kucuk2_max4_levels_and_release) {
  const double k = 29.0 / 15.0;
  MSim two, four;
  four.max_level = 4;
  for (double j : {5.0, 25.0, 40.0, 30.0, 5.0, 28.0, 42.0}) {   // all below kCushT3Ms
    for (int f = 0; f < 300; ++f) {
      two.sets(1, j * k), four.sets(1, j * k);
      CHECK_EQ(two.c.level(), four.c.level());
    }
  }
  // J = 57 ms: between T3 (50) and T4 (65): +3 on the 4, +2 on the 2
  MSim a, b;
  b.max_level = 4;
  a.sets(200, 57.0 * k), b.sets(200, 57.0 * k);
  CHECK_EQ(a.c.level(), 2);
  CHECK_EQ(b.c.level(), 3);
  // J = 90 ms: +4 on the 4 (hard maximum), still +2 on the 2
  a.sets(200, 90.0 * k), b.sets(200, 90.0 * k);
  CHECK_EQ(a.c.level(), 2);
  CHECK_EQ(b.c.level(), 4);
  // release: one level per kCushReleaseS ([C-AKIS-2] 5 s, was 10 s) of J below 0.8 x the level's threshold; calm brings it
  // down 4 -> 3 -> 2 -> 1 -> 0
  const int R = int(nl::kCushReleaseS * 59.8261);
  int at[5] = {-1, -1, -1, -1, -1};
  for (int f = 0; f < 4000; ++f) {
    b.sets(1, 5.0 * k);
    for (int lv = 3; lv >= 0; --lv)
      if (at[lv] < 0 && b.c.level() <= lv) at[lv] = f;
  }
  CHECK(at[3] >= R && at[3] <= R + 42);
  for (int lv = 2; lv >= 0; --lv) CHECK(at[lv] >= at[lv + 1] + R && at[lv] <= at[lv + 1] + R + 4);
  // a spread between T2 and T3 stays at +2 on the 4 as on the 2 (hysteresis band of T3 = 40 ms: it holds a +3 down to 40 ms)
  MSim h;
  h.max_level = 4;
  h.sets(200, 42.0 * k);
  CHECK_EQ(h.c.level(), 2);
}

// The setting can be lowered while a higher level is held: the level drops to the new maximum at the next update; raising it
// again lets the estimator climb again.
TEST(kucuk2_max_lowered_midgame) {
  const double k = 29.0 / 15.0;
  MSim m;
  m.max_level = 4;
  m.sets(200, 90.0 * k);
  CHECK_EQ(m.c.level(), 4);
  m.max_level = 2;
  m.sets(1, 90.0 * k);
  CHECK_EQ(m.c.level(), 2);
  m.max_level = 4;
  m.sets(120, 90.0 * k);
  CHECK_EQ(m.c.level(), 4);
}

// Through the tracker: min_q / lag_q follow the four levels (clamped to L), the Tracker keeps the maximum across its DataSharing
// sessions' resets only because the session sets it every poll, and BLT2_LATE_LAG_MARGIN (the override) beats it.
TEST(kucuk2_tracker_max4_min_q_and_override) {
  JSim a, b;
  b.t.set_cushion_max(4);
  for (int f = 0; f < 300; ++f) {
    a.frame(2.0);
    b.frame(2.0);
  }
  CHECK_EQ(a.t.cushion(), 0);
  CHECK_EQ(b.t.cushion(), 0);
  int to4 = -1;
  for (int f = 0; f < 400; ++f) {
    a.frame(700.0);
    b.frame(700.0);
    if (to4 < 0 && b.t.cushion() == 4) to4 = f;
    CHECK(a.t.cushion() <= 2);
  }
  CHECK(to4 >= 0 && to4 <= 130);
  CHECK_EQ(a.t.cushion(), 2);
  CHECK_EQ(a.t.min_q(), 3LL);
  CHECK_EQ(b.t.min_q(), 5LL);   // 1 + 4, within L = 5
  CHECK(b.t.lag_q() >= a.t.lag_q());
  CHECK(b.t.jitter_ms() >= nl::kCushT4Ms);
  b.t.set_cushion_override(true, 1);   // the test knob wins
  b.frame(700.0);
  CHECK_EQ(b.t.cushion(), 1);
  CHECK_EQ(b.t.min_q(), 2LL);
}

// Never armed stays unchanged also with the maximum 4 (the estimator is not even fed).
TEST(kucuk2_never_armed_unchanged_with_max4) {
  JSim a(false), ref(false);
  a.t.set_cushion_max(4);
  ref.t.set_cushion_override(true, 0);
  for (int f = 0; f < 2400; ++f) {
    const double j = (f / 300) % 2 ? 150.0 : 3.0;   // the jitter of the L26-YASTIK-SES test above
    a.frame(j);
    ref.frame(j);
    CHECK(!a.t.armed());
    CHECK_EQ(a.t.catchup(), ref.t.catchup());
    CHECK_EQ(a.t.lagging(), ref.t.lagging());
    CHECK_EQ(a.t.min_q(), ref.t.min_q());
    CHECK_EQ(a.t.lag_q(), ref.t.lag_q());
    CHECK_EQ(a.t.cushion(), 0);
  }
}
