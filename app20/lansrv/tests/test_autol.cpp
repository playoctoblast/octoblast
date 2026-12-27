// app20/lansrv/tests/test_autol.cpp -- ctest lansrv_autol: automatic L (auto_l.h, replaysim.h) against
//   * stage 2's golden vectors (net/blt2-net/tests/golden/lansrv/l_vectors.json, the F4 drift contract also checked
//     by cargo test golden_lansrv): compute_l_explained, session_l, l_from_rtt_quantile;
//   * the interim vectors/autol.txt (net/blt2-net relay.rs compute_l_explained / session_l / SlotSessHist /
//     parse_l_policy and replaysim.rs, bit for bit, plus R-1's fill budget, R-1c's replay row cap and R-1b's
//     SeriesLink lookups);
// plus the choice policy (AutoL::choose, R-1b's DS_OPEN reuse, R-1c's jobs), HistSeg's capacity rule (R-1d) and the
// background worker.
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "app/json.h"
#include "auto_l.h"
#include "relay_link.h"  // DS_FRAME_HZ
#include "replaysim.h"
#include "rng.h"
#include "test_main.h"

using namespace lansrv;

namespace {

uint64_t bits(double d) {
  uint64_t u;
  std::memcpy(&u, &d, 8);
  return u;
}
double fb(const std::string& s) {
  uint64_t u = lt::u64(s);
  double d;
  std::memcpy(&d, &u, 8);
  return d;
}

// vectors/gen/src/autol_vec.rs Seg::entries
HistSeg seg_entries(const std::string& spec) {
  auto f = lt::split(spec, ',');
  const uint64_t seed = lt::u64(f[0]), start = lt::u64(f[1]), dur = lt::u64(f[2]), period = lt::u64(f[3]),
                 jit_t = lt::u64(f[4]), base = lt::u64(f[5]), jitter = lt::u64(f[6]), spike_pm = lt::u64(f[7]),
                 spike = lt::u64(f[8]), loss_pm = lt::u64(f[9]), zero_pm = lt::u64(f[10]);
  const uint32_t step = f.size() > 11 ? static_cast<uint32_t>(lt::u64(f[11])) : 1;  // R-1 cases: seq jumps
  Rng r(seed);
  HistSeg out;
  uint64_t t = start;
  uint32_t seq = 1;
  while (t < start + dur) {
    uint64_t rtt = base + r.below(jitter + 1);
    if (r.below(1000) < spike_pm) rtt += r.below(spike + 1);
    if (r.below(1000) < zero_pm) rtt = 0;
    const bool lost = r.below(1000) < loss_pm;
    if (!lost) out.push_back(HistEntry{t, seq, static_cast<uint32_t>(rtt)});
    seq += step;  // wrapping, as Rust's wrapping_add
    t += period + r.below(jit_t + 1);
  }
  return out;
}

struct MemberStore {
  uint8_t slot;
  char kind;
  std::vector<HistSeg> prev;
  HistSeg cur;
  bool has_cur;
};

std::vector<MemberStore> parse_members(const std::string& s) {
  std::vector<MemberStore> out;
  if (s == "-") return out;
  for (const auto& m : lt::split(s, ';')) {
    auto p = lt::split(m, '/');
    MemberStore ms;
    ms.slot = static_cast<uint8_t>(std::stoul(p[0]));
    ms.kind = p[1][0];
    if (p[2] != "-")
      for (const auto& sg : lt::split(p[2], '+')) ms.prev.push_back(seg_entries(sg));
    ms.has_cur = p[3] != "-";
    if (ms.has_cur) ms.cur = seg_entries(p[3]);
    out.push_back(std::move(ms));
  }
  return out;
}

// the relay's lookup: L = live session (prev + cur), P = parked history only (when non-empty), N = not found
std::vector<LMemberHist> views(const std::vector<MemberStore>& ms) {
  std::vector<LMemberHist> v;
  for (const auto& m : ms) {
    LMemberHist h;
    h.slot = m.slot;
    if (m.kind == 'L') {
      h.prev = &m.prev;
      h.cur = &m.cur;
    } else if (m.kind == 'P' && !m.prev.empty()) {
      h.prev = &m.prev;
    }
    v.push_back(h);
  }
  return v;
}

uint64_t series_hash(const LInput& in) {
  std::vector<uint8_t> b;
  auto put64 = [&](uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  for (const auto& s : in.series) {
    put64(s.size());
    for (const auto& row : s) {
      put64(bits(row.first));
      if (row.second) {
        b.push_back(1);
        put64(bits(*row.second));
      } else {
        b.push_back(0);
      }
    }
  }
  return hash64(b.data(), b.size());
}

uint64_t f64s_hash(const std::vector<double>& v) {
  std::vector<uint8_t> b;
  for (double x : v) {
    const uint64_t u = bits(x);
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(u >> (8 * i)));
  }
  return hash64(b.data(), b.size());
}

// vectors/gen autol_vec.rs slink_series
std::vector<Sample> slink_series(uint64_t seed, size_t n, uint32_t mode) {
  Rng r(seed);
  double t = 0.0;
  std::vector<Sample> v;
  for (size_t k = 0; k < n; ++k) {
    t += 4.0 + static_cast<double>(r.below(3));
    const double d = 1.0 + static_cast<double>(r.below(40)) * 0.5;
    bool lost;
    switch (mode) {
      case 0:
        lost = k >= n / 4 && k < n / 4 + n / 2;
        break;
      case 1:
        lost = k >= n - n * 3 / 10;
        break;
      case 2:
        lost = true;
        break;
      case 3:
        lost = r.chance(0.97);
        break;
      default:
        lost = (k >= 1 && k <= 16384) || k > 16385;
        break;
    }
    v.emplace_back(t, lost ? std::nullopt : std::optional<double>(d));
  }
  return v;
}

std::string result_str(const ReplayResult& r) {
  std::ostringstream o;
  for (size_t i = 0; i < r.ticks.size(); ++i) o << (i ? "," : "") << r.ticks[i];
  o << " " << bits(r.speed_min) << " " << bits(r.speed_mean) << " " << bits(r.p_loop_exceed) << " ";
  for (int i = 0; i < 7; ++i) o << (i ? "," : "") << r.stall_hist[i];
  o << " " << r.stall_frames << " " << r.longest_stall << " " << r.sets_composed << " " << r.seq_asserts << " "
    << bits(r.frames);
  return o.str();
}

}  // namespace

TEST(autol, vectors) {
  int n = 0, mism = 0;
  auto miss = [&](const std::string& l, const std::string& want, const std::string& got) {
    ++mism;
    CHECK_MSG(false, "autol vector: " + l.substr(0, 160) + "\n    want: " + want.substr(0, 400) + "\n    got:  " +
                         got.substr(0, 400));
  };
  for (const auto& l : lt::vector_lines("autol.txt")) {
    auto [lhs, rhs] = lt::arrow(l);
    auto a = lt::split(lhs);
    const std::string& op = a[0];
    std::string got;
    if (op == "lcase") {
      const uint32_t min = static_cast<uint32_t>(std::stoul(a[1])), max = static_cast<uint32_t>(std::stoul(a[2]));
      const double hist = fb(a[3]);
      auto store = parse_members(a.size() > 4 ? a[4] : "-");
      const LInput in = l_input(views(store), hist);
      std::string mi;
      for (size_t i = 0; i < in.members.size(); ++i) {
        const auto& m = in.members[i];
        mi += (i ? "," : "") + std::to_string(std::get<0>(m)) + ":" + std::to_string(std::get<1>(m)) + ":" +
              std::to_string(std::get<2>(m)) + ":" + std::to_string(bits(std::get<3>(m)));
      }
      const LDetail d = compute_l_detail(in, min, max);
      std::string per = "-";
      if (d.branch == 2) {
        per.clear();
        for (size_t i = 0; i < d.per_l.size(); ++i)
          per += (i ? "," : "") + std::to_string(std::get<0>(d.per_l[i])) + ":" +
                 std::to_string(bits(std::get<1>(d.per_l[i]))) + ":" + std::to_string(bits(std::get<2>(d.per_l[i])));
      }
      got = std::to_string(series_hash(in)) + " " + std::to_string(f64s_hash(in.all_rtt)) + " " +
            (in.span_ok ? "1" : "0") + " " + (mi.empty() ? "-" : mi) + " | " + std::to_string(d.l) + " " +
            std::to_string(d.branch) + " " + (d.met ? "1" : "0") + " " + per;
      // compute_l_explained and compute_l agree with the detail
      CHECK_EQ(compute_l_explained(in, min, max).first, d.l);
      CHECK_EQ(compute_l(in, min, max), d.l);
    } else if (op == "lcasex") {
      // R-1c / RR-4: the bounds as config (l_fill_max, the replay's row cap), with the explanation
      const uint32_t fill = static_cast<uint32_t>(std::stoul(a[1]));
      const size_t cap = static_cast<size_t>(lt::u64(a[2]));
      const uint32_t min = static_cast<uint32_t>(std::stoul(a[3])), max = static_cast<uint32_t>(std::stoul(a[4]));
      const double hist = fb(a[5]);
      auto store = parse_members(a.size() > 6 ? a[6] : "-");
      const LInput in = l_input(views(store), hist, fill);
      std::string mi;
      for (size_t i = 0; i < in.members.size(); ++i) {
        const auto& m = in.members[i];
        mi += (i ? "," : "") + std::to_string(std::get<0>(m)) + ":" + std::to_string(std::get<1>(m)) + ":" +
              std::to_string(std::get<2>(m)) + ":" + std::to_string(bits(std::get<3>(m)));
      }
      const LDetail d = compute_l_detail(in, min, max, cap);
      std::string per = "-";
      if (d.branch == 2) {
        per.clear();
        for (size_t i = 0; i < d.per_l.size(); ++i)
          per += (i ? "," : "") + std::to_string(std::get<0>(d.per_l[i])) + ":" +
                 std::to_string(bits(std::get<1>(d.per_l[i]))) + ":" + std::to_string(bits(std::get<2>(d.per_l[i])));
      }
      const auto ex = compute_l_explained_max(in, min, max, cap);
      CHECK_EQ(ex.first, d.l);
      if (cap == L_REPLAY_ROWS_MAX) CHECK(compute_l_explained(in, min, max) == ex);
      got = std::to_string(series_hash(in)) + " " + std::to_string(f64s_hash(in.all_rtt)) + " " +
            (in.span_ok ? "1" : "0") + " " + (mi.empty() ? "-" : mi) + " | " + std::to_string(d.l) + " " +
            std::to_string(d.branch) + " " + (d.met ? "1" : "0") + " " + per + " | " + ex.second;
    } else if (op == "slink") {
      // R-1b part 1: SeriesLink lookups through runs of lost samples (next_ok), the wrap, nothing received
      const uint64_t seed = lt::u64(a[1]);
      const size_t n = static_cast<size_t>(lt::u64(a[2]));
      const uint32_t mode = static_cast<uint32_t>(std::stoul(a[3]));
      const double off = fb(a[4]);
      const std::vector<Sample> sr = slink_series(seed, n, mode);
      size_t lost = 0;
      for (const auto& x : sr) lost += x.second ? 0 : 1;
      SeriesLink link(sr, off);
      const double span = (sr.empty() ? 1.0 : sr.back().first) + 8.0;
      Rng r(seed ^ 0x51);
      std::vector<double> dv, av;
      for (int k = 0; k < 300; ++k) {
        const double t = r.uniform(-span, 2.0 * span);
        dv.push_back(link.sample_delay(t));
      }
      double t = -span;
      for (int k = 0; k < 300; ++k) {
        t += r.uniform(0.0, span / 100.0);
        av.push_back(link.arrival(t));
      }
      got = std::to_string(f64s_hash(dv)) + " " + std::to_string(f64s_hash(av)) + " " + std::to_string(lost) + " " +
            std::to_string(n - lost);
    } else if (op == "replay" || op == "synth") {
      ReplayCfg cfg;
      Links ups, downs;
      if (op == "replay") {
        auto store = parse_members(a[1]);
        const LInput in = l_input(views(store), 60.0);
        cfg.n = std::stoul(a[2]);
        cfg.l = static_cast<uint32_t>(std::stoul(a[3]));
        cfg.pacing = a[4] == "E" ? Pacing::Even : Pacing::Paired;
        cfg.seconds = fb(a[5]);
        cfg.seed = lt::u64(a[6]);
        cfg.delta_ms = fb(a[7]);
        if (a[8] != "-") {
          std::vector<double> ph;
          for (const auto& x : lt::split(a[8], ',')) ph.push_back(fb(x));
          cfg.phases = ph;
        }
        for (size_t i = 0; i < cfg.n; ++i)
          ups.push_back(std::make_unique<SeriesLink>(in.series[0], static_cast<double>(i) * 777.0));
        for (size_t i = 0; i < cfg.n; ++i)
          downs.push_back(std::make_unique<SeriesLink>(in.series[0], static_cast<double>(i) * 333.0 + 50.0));
      } else {
#if !defined(__APPLE__)
        continue;  // SynthLink jitter goes through libm's log: the vectors are the macOS libm's
#endif
        const uint64_t seed = lt::u64(a[1]);
        cfg.n = std::stoul(a[2]);
        cfg.l = static_cast<uint32_t>(std::stoul(a[3]));
        const double base = fb(a[4]), jit = fb(a[5]), rate = fb(a[6]), secs = fb(a[7]);
        Rng rng(seed);
        const double h = secs * 1000.0 + 2000.0;
        std::vector<std::unique_ptr<SynthLink>> u0, d0;
        for (size_t i = 0; i < cfg.n; ++i) u0.push_back(std::make_unique<SynthLink>(rng, base, jit, rate, std::make_pair(100.0, 300.0), h));
        for (size_t i = 0; i < cfg.n; ++i) d0.push_back(std::make_unique<SynthLink>(rng, base, jit, rate, std::make_pair(100.0, 300.0), h));
        for (size_t i = 0; i < cfg.n; ++i) d0[i]->set_outages(u0[i]->outages());
        for (auto& x : u0) ups.push_back(std::move(x));
        for (auto& x : d0) downs.push_back(std::move(x));
        cfg.pacing = Pacing::Even;
        cfg.seconds = secs;
        cfg.seed = seed;
        cfg.delta_ms = 8.0;
      }
      got = result_str(run(cfg, ups, downs));
    } else if (op == "sess") {
      const std::string spec = a[1];
      const uint64_t pm = lt::u64(a[2]);
      HistSeg e = seg_entries(spec);
      SlotSessHist h;
      Rng rr(lt::u64(lt::split(spec, ',')[0]) ^ 0x55);
      for (const auto& x : e) h.add(x.t_us, x.rtt_us, rr.below(1000) < pm);
      got = std::to_string(h.total_us) + " " + std::to_string(h.match_us) + " " + std::to_string(h.samples) + " " +
            std::to_string(h.last_us) + " " + std::to_string(bits(h.quantile_ms(0.5))) + " " +
            std::to_string(bits(h.quantile_ms(0.99))) + " " + std::to_string(bits(h.quantile_ms(0.995))) + " " +
            std::to_string(bits(h.quantile_ms(0.999)));
    } else if (op == "lcasef") {
      // v3.1 L9: l_input with the first game's spike filter, the clipped members, the L and its explanation
      const uint32_t min = static_cast<uint32_t>(std::stoul(a[1])), max = static_cast<uint32_t>(std::stoul(a[2]));
      const double hist = fb(a[3]);
      auto store = parse_members(a.size() > 4 ? a[4] : "-");
      const LInput in = l_input(views(store), hist, L_FILL_MAX, true);
      std::string mi, sp;
      for (size_t i = 0; i < in.members.size(); ++i) {
        const auto& m = in.members[i];
        mi += (i ? "," : "") + std::to_string(std::get<0>(m)) + ":" + std::to_string(std::get<1>(m)) + ":" +
              std::to_string(std::get<2>(m)) + ":" + std::to_string(bits(std::get<3>(m)));
      }
      for (size_t i = 0; i < in.spikes.size(); ++i) {
        const auto& [slot, top, clip, cnt] = in.spikes[i];
        sp += (i ? "," : "") + std::to_string(slot) + ":" + std::to_string(top) + ":" + std::to_string(clip) + ":" +
              std::to_string(cnt);
      }
      const auto ex = compute_l_explained(in, min, max);
      got = std::to_string(series_hash(in)) + " " + std::to_string(f64s_hash(in.all_rtt)) + " " +
            (in.span_ok ? "1" : "0") + " " + (mi.empty() ? "-" : mi) + " | " + (sp.empty() ? "-" : sp) + " | " +
            std::to_string(ex.first) + " " + ex.second + spike_note(in);
    } else if (op == "sessf") {
      // v3.1 L9: the segments' entries one after the other into one SlotSessHist
      const auto specs = lt::split(a[1], '+');
      const uint64_t pm = lt::u64(a[2]);
      SlotSessHist h;
      Rng rr(lt::u64(lt::split(specs[0], ',')[0]) ^ 0x55);
      for (const auto& sp : specs) {
        HistSeg e = seg_entries(sp);
        for (const auto& x : e) h.add(x.t_us, x.rtt_us, rr.below(1000) < pm);
      }
      const auto [s1, s2] = h.sec_top2_ms();
      got = std::to_string(bits(h.quantile_ms(SESS_Q))) + " " + std::to_string(bits(s1)) + " " +
            std::to_string(bits(s2)) + " " + std::to_string(bits(h.spike_tail_ms(SESS_Q)));
    } else if (op == "srule") {
      std::vector<SessMember> ms;
      for (size_t i = 3; i < a.size(); ++i) {
        if (a[i] == "-") continue;
        auto f = lt::split(a[i], ',');
        ms.push_back(SessMember{static_cast<uint8_t>(std::stoul(f[0])), fb(f[1]), fb(f[2]), fb(f[3]), fb(f[4])});
      }
      auto r = session_l(ms, static_cast<uint32_t>(std::stoul(a[1])), static_cast<uint32_t>(std::stoul(a[2])));
      got = r ? std::to_string(r->first) + " " + r->second : "none";
    } else if (op == "policy") {
      std::optional<std::string> lv;
      if (a[1] != "-") lv = a[1].substr(1, a[1].size() - 2);
      LPolicy p;
      std::string err;
      got = parse_l_policy(lv, static_cast<uint32_t>(std::stoul(a[2])), &p, &err) ? p.debug() : "err";
    } else {
      miss(l, "?", "unknown op");
      continue;
    }
    ++n;
    if (got != rhs) miss(l, rhs, got);
  }
  CHECK(n >= 70);
  CHECK_EQ(mism, 0);
}

// R-1 (stage 2 review): l_input's lost-datagram fill is bounded per member. Before the fix the first shape asked
// for ~1.6 G rows (~38 GB: bad_alloc or OOM on the relay thread; in the Switch's in-process server, the host's
// game); real histories are filled exactly as before. relay.rs l_input_fill_tests checks the same in Rust and
// autol.txt's R-1 lcase lines pin both bit for bit.
namespace {
HistSeg step_seg(uint32_t n, uint64_t period_us, uint32_t step) {
  HistSeg h;
  for (uint32_t i = 0; i < n; ++i) h.push_back(HistEntry{1000000 + uint64_t(i) * period_us, 1 + i * step, 2000});
  return h;
}
size_t lost_rows(const std::vector<std::pair<double, std::optional<double>>>& s) {
  size_t k = 0;
  for (const auto& r : s) k += r.second ? 0 : 1;
  return k;
}
LInput one_member(const HistSeg& cur) {
  std::vector<LMemberHist> mh(1);
  mh[0].slot = 1;
  mh[0].cur = &cur;
  return l_input(mh, 60.0);
}
}  // namespace

TEST(autol, lost_fill_is_bounded) {
  // every seq +99,999 at HIST_MAX entries 3 ms apart (inside the 60 s window): nothing fits the budget
  const HistSeg bomb = step_seg(static_cast<uint32_t>(HIST_MAX), 3000, 99999);
  LInput in = one_member(bomb);
  CHECK_EQ(in.series.size(), size_t(1));
  if (in.series.size() == 1) {
    CHECK_EQ(in.series[0].size(), HIST_MAX);
    CHECK_EQ(lost_rows(in.series[0]), size_t(0));
  }
  // and the whole automatic-L run on it stays bounded (the M5 replay branch, L within [2, 9])
  const auto l = compute_l_explained(in, 2, 9);
  CHECK(l.first >= 2 && l.first <= 9);
  // +5,000: three gaps fit (3 x 4,999), the rest stay unfilled
  in = one_member(step_seg(static_cast<uint32_t>(HIST_MAX), 3000, 5000));
  CHECK_EQ(lost_rows(in.series[0]), size_t(3 * 4999));
  // eight members with an earlier segment each: the budget is per member, across its segments
  std::vector<std::vector<HistSeg>> prev(8);
  std::vector<HistSeg> cur(8);
  std::vector<LMemberHist> mh(8);
  for (uint8_t s = 0; s < 8; ++s) {
    prev[s].push_back(step_seg(4000, 3000, 9000));
    cur[s] = step_seg(4000, 3000, 9000);
    mh[s].slot = s;
    mh[s].prev = &prev[s];
    mh[s].cur = &cur[s];
  }
  in = l_input(mh, 60.0);
  CHECK_EQ(in.series.size(), size_t(8));
  for (const auto& s : in.series) CHECK_EQ(lost_rows(s), size_t(L_FILL_MAX / 8999 * 8999));
}

TEST(autol, real_losses_are_filled_as_before) {
  // one lost datagram between every pair over HIST_MAX + 1 entries: exactly the budget, all filled
  LInput in = one_member(step_seg(static_cast<uint32_t>(HIST_MAX) + 1, 3000, 2));
  CHECK_EQ(lost_rows(in.series[0]), size_t(L_FILL_MAX));
  CHECK_EQ(in.series[0].size(), HIST_MAX + 1 + L_FILL_MAX);
  // one more lost datagram no longer fits: that gap stays unfilled
  HistSeg h = step_seg(static_cast<uint32_t>(HIST_MAX) + 1, 3000, 2);
  h.back().seq += 1;
  in = one_member(h);
  CHECK_EQ(lost_rows(in.series[0]), size_t(L_FILL_MAX) - 1);
  // a lobby-like history with a 2 s outage (120 lost) and scattered single losses: every loss filled, in order
  HistSeg g;
  uint64_t t = 1000000;
  uint32_t seq = 1;
  size_t lost = 0;
  for (uint32_t i = 0; i < 3000; ++i) {
    g.push_back(HistEntry{t, seq, 3000});
    const uint32_t skip = i == 1800 ? 120 : (i % 50 == 7 ? 1 : 0);
    lost += skip;
    seq += 1 + skip;
    t += 16715ull * (1 + skip);
  }
  in = one_member(g);
  CHECK_EQ(lost_rows(in.series[0]), lost);
  bool ordered = true;
  for (size_t i = 1; i < in.series[0].size(); ++i) ordered = ordered && in.series[0][i].first > in.series[0][i - 1].first;
  CHECK(ordered);
}

// The choice at a DS_OPEN: fixed, the M5 rule, max with the session rule, the first-game step, the cache.
TEST(autol, choose_policy) {
  AutoL al;
  LRoomCache rc;
  const LMembers members = {{0, 11}, {1, 12}};
  int built = 0;
  auto no_hist = [&](bool) {
    ++built;
    return LInput{};
  };
  // no history: the M5 rule says 4; no session history; the first game adds one step (4 > 2, < 9)
  auto r = al.choose(1000, rc, "ODA-001", members, no_hist);
  CHECK_EQ(r.first, 5u);
  CHECK(r.second.find("first game +1") != std::string::npos);
  // the session rule pushes it up when the room's history is bad (p99.5 ~ 150 ms over minutes of matches); this part
  // runs with --l-max 9 (the protocol bound), as relay_scenarios.rs's session test sets auto(9) itself (ruling 92)
  for (uint64_t t = 1; t <= 4000; ++t)
    for (uint8_t s = 0; s < 2; ++s) al.sess.note(t * 16700, "ODA-001", s, t % 100 == 0 ? 160000 : 20000, true);
  al.sess.on_ds_open("ODA-001");
  al.cfg.policy = LPolicy::automatic(L_MAX);
  r = al.choose(4000 * 16700, rc, "ODA-001", members, no_hist);
  CHECK(r.first >= 7);
  CHECK(r.second.find("session policy") != std::string::npos);
  CHECK(r.second.find("first game") == std::string::npos);
  // ruling 92: the default policy stops the same room at L_AUTO_MAX_DEFAULT (5, 83 ms)
  al.cfg.policy = LPolicy::default_policy();
  r = al.choose(4000 * 16700, rc, "ODA-001", members, no_hist);
  CHECK_EQ(r.first, L_AUTO_MAX_DEFAULT);
  CHECK(r.second.find("session policy") != std::string::npos);
  // legacy: the M5 rule alone
  al.cfg.l_session = false;
  r = al.choose(4000 * 16700, rc, "ODA-001", members, no_hist);
  CHECK_EQ(r.first, L_NO_HISTORY);
  // fixed
  al.cfg.policy = LPolicy::fixed_l(3);
  r = al.choose(0, rc, "x", members, no_hist);
  CHECK_EQ(r.first, 3u);
  CHECK_EQ(r.second, std::string("fixed --l 3"));
  // a fresh, full background result for the same members is used; another member list is not
  al.cfg = AutoLConfig{};
  al.cfg.async_l = true;
  rc = LRoomCache{};
  auto full_input = [&](bool = false) {
    LInput in;
    in.span_ok = true;
    in.members = {std::make_tuple(uint8_t(0), size_t(10), size_t(10), 60.0), std::make_tuple(uint8_t(1), size_t(10), size_t(10), 60.0)};
    return in;
  };
  auto job = al.take_job(50000000, 7, rc, true, members, full_input, 0);
  CHECK(job.has_value());
  CHECK(!al.take_job(55000000, 7, rc, true, members, full_input, 0).has_value());  // 10 s apart
  al.set_result(rc, 6, 50000000, 1.0, "bg");
  r = al.choose(60000000, rc, "ODA-002", members, full_input);
  CHECK(r.second.find("background result") != std::string::npos);
  CHECK_EQ(al.counters.auto_l_cached, uint64_t(1));
  // R-1b: another DS_OPEN of the room inside 10 s with the SAME member list reuses that choice
  r = al.choose(65000000, rc, "ODA-002", members, full_input);
  CHECK(r.second.find("reused: one per 10 s, R-1b") != std::string::npos);
  CHECK_EQ(al.counters.auto_l_cached, uint64_t(1));
  // EQ-1 (3.5): another member list reuses it only inside 2 s (1 s after the choice), not 5 s after it
  r = al.choose(61000000, rc, "ODA-002", LMembers{{0, 11}}, full_input);
  CHECK(r.second.find("reused: one per 10 s, R-1b") != std::string::npos);
  r = al.choose(65000000, rc, "ODA-002", LMembers{{0, 11}}, full_input);
  CHECK(r.second.find("computed now") != std::string::npos);
  CHECK(r.second.find("reused") == std::string::npos);
  CHECK_EQ(al.counters.auto_l_cache_member_miss, uint64_t(1));
  // that choice is the room's new one: the same list 5 s later reuses it, from 10 s on it is chosen again
  r = al.choose(70000000, rc, "ODA-002", LMembers{{0, 11}}, full_input);
  CHECK(r.second.find("reused: one per 10 s, R-1b") != std::string::npos);
  r = al.choose(76000000, rc, "ODA-002", LMembers{{0, 11}}, full_input);
  CHECK(r.second.find("computed now") != std::string::npos);
  CHECK_EQ(al.counters.auto_l_cache_member_miss, uint64_t(2));
}

// v3.1 L9 (relay.rs session_rule / sess_short / choose_l): while a room name's history is short (the first game and
// its rematches until 60 s of match data) a member's isolated spike is left out of the session rule (and the text says
// so); with a long history it is not; l_spike_filter off is the 3.0 rule.
TEST(autol, short_history_spike_filter) {
  const LMembers members = {{0, 11}};
  auto no_hist = [&](bool) { return LInput{}; };
  // 10 s of lobby at 20-29 ms with one 84-ms hold in second 5
  auto lobby = [](AutoL& al, const std::string& name) {
    uint64_t t = 1000000, f = 0;
    while (t < 11000000) {
      t += 16715;
      ++f;
      const uint32_t rtt = (t / 1000000 == 5 && t % 1000000 < 70000) ? 84000 : 20000 + uint32_t(f * 7 % 10) * 1000;
      al.sess.note(t, name, 0, rtt, false);
    }
  };
  AutoL on;
  on.cfg.policy = LPolicy::automatic(L_MAX);
  on.cfg.l_session = true;
  lobby(on, "R");
  const auto* h = on.sess.get("R");
  CHECK(h && h->slots[0]);
  if (h && h->slots[0]) {
    CHECK_EQ(h->slots[0]->quantile_ms(SESS_Q), 85.0);
    CHECK_EQ(h->slots[0]->spike_tail_ms(SESS_Q), 30.0);
  }
  std::string note;
  auto sr = on.sess.rule(11000000, "R", {0}, 2, 9, true, &note);
  CHECK(sr.has_value());
  CHECK_EQ(note, std::string("slot0 p99.5 85 -> 30 ms"));
  std::string none = "x";
  CHECK(on.sess.rule(11000000, "R", {0}, 2, 9, false, &none).has_value());
  CHECK(none.empty());
  AutoL off = on;
  off.cfg.l_spike_filter = false;
  LRoomCache rc1, rc2;
  const auto a = on.choose(11000000, rc1, "R", members, no_hist);
  const auto b = off.choose(11000000, rc2, "R", members, no_hist);
  CHECK(a.first < b.first);
  CHECK(a.second.rfind("isolated spikes left out (slot0 p99.5 85 -> 30 ms) | first game +1: ", 0) == 0);
  CHECK(b.second.find("isolated spikes") == std::string::npos);
  // a rematch with a short history still leaves it out; after 60 s of match data (margin 1) the rule is the plain p99.5
  on.sess.on_ds_open("R");
  CHECK(on.sess.short_history(11000000, "R", {0}));
  note.clear();
  on.sess.rule(11000000, "R", {0}, 2, 9, true, &note);
  CHECK(!note.empty());
  for (uint64_t t = 11000000; t < 72000000; t += 16715) on.sess.note(t, "R", 0, 22000, true);
  CHECK(!on.sess.short_history(72000000, "R", {0}));
  note = "x";
  on.sess.rule(72000000, "R", {0}, 2, 9, true, &note);
  CHECK(note.empty());
  CHECK(on.sess.short_history(72000000, "nobody", {0}));
  // SecTop: one spike; a burst across a second boundary is one moment; two spikes three seconds apart are not isolated
  auto top = [](std::initializer_list<uint64_t> spike_at) {
    SecTop st;
    for (uint64_t k = 10; k < 80; ++k) {
      bool sp = false;
      for (uint64_t x : spike_at) sp = sp || k == x;
      st.add(k / 10, sp ? 90000 : 22000);
    }
    return st;
  };
  const auto iso = std::make_optional(std::make_pair(uint32_t(90000), uint32_t(22000)));
  CHECK(top({45}).isolated() == iso);
  CHECK(top({39, 40}).isolated() == iso);
  CHECK(!top({25, 55}).isolated().has_value());
  CHECK(!top({}).isolated().has_value());
}

// R-1b (relay.rs choose_l_m5_open): with an automatic policy the M5 choice is made at most once per room per
// cfg.l_open_min_us; a DS_OPEN inside the interval gets the room's previous choice with relay.rs's explanation
// prefix, no replay; a fixed L is never a replay and never reused; other rooms are not affected.
TEST(autol, ds_open_reuse_once_per_interval) {
  AutoL al;
  al.cfg.l_session = false;  // the M5 part alone (legacy), so the text is the M5 rule's
  LRoomCache rc, other;
  const LMembers members = {{0, 11}, {1, 12}};
  int built = 0;
  auto no_hist = [&](bool) {
    ++built;
    return LInput{};
  };
  auto r1 = al.choose(100000000, rc, "R", members, no_hist);
  CHECK_EQ(al.counters.auto_l_runs, uint64_t(1));
  CHECK_EQ(built, 1);
  CHECK(r1.second.find("computed now") != std::string::npos);
  auto r2 = al.choose(100700000, rc, "R", members, no_hist);
  CHECK_EQ(r2.first, r1.first);
  CHECK_EQ(r2.second, "legacy (--l-policy legacy): auto (DS_OPEN 0.7 s after this room's previous choice, reused: "
                      "one per 10 s, R-1b): " + r1.second.substr(std::string("legacy (--l-policy legacy): ").size()));
  CHECK_EQ(al.counters.auto_l_runs, uint64_t(1));
  CHECK_EQ(built, 1);
  CHECK_EQ(al.counters.auto_l_last, r1.first);
  // just under the interval: reused; at the interval: chosen again
  al.choose(100000000 + L_OPEN_MIN_US - 1, rc, "R", members, no_hist);
  CHECK_EQ(al.counters.auto_l_runs, uint64_t(1));
  auto r3 = al.choose(100000000 + L_OPEN_MIN_US, rc, "R", members, no_hist);
  CHECK_EQ(al.counters.auto_l_runs, uint64_t(2));
  CHECK(r3.second.find("reused") == std::string::npos);
  // another room is chosen on its own
  al.choose(100000001, other, "S", members, no_hist);
  CHECK_EQ(al.counters.auto_l_runs, uint64_t(3));
  // the interval as config (RR-4)
  al.cfg.l_open_min_us = 1000000;
  auto r4 = al.choose(100000000 + L_OPEN_MIN_US + 500000, rc, "R", members, no_hist);
  CHECK(r4.second.find("reused: one per 1 s, R-1b") != std::string::npos);
  // a fixed L: never reused
  al.cfg.policy = LPolicy::fixed_l(3);
  LRoomCache fx;
  CHECK_EQ(al.choose(1, fx, "F", members, no_hist).second, std::string("fixed --l 3"));
  CHECK_EQ(al.choose(2, fx, "F", members, no_hist).second, std::string("fixed --l 3"));
  CHECK(!fx.l_open_last.has_value());
}

// R-1c (relay.rs take_l_jobs): one background job per room at a time; the jobs out hold at most
// cfg.l_job_rows_max rows (a job alone always fits); a skipped room counts as asked (next try in 10 s); the job
// carries cfg.l_replay_rows_max; an answer frees the room's place.
TEST(autol, background_jobs_bounded) {
  AutoL al;
  al.cfg.async_l = true;
  al.cfg.l_job_rows_max = 150;
  al.cfg.l_replay_rows_max = 777;
  LRoomCache ra, rb;
  const LMembers m = {{0, 1}};
  auto input_rows = [](size_t n) {
    return [n] {
      LInput in;
      in.series.push_back(std::vector<std::pair<double, std::optional<double>>>(n, {0.0, 1.0}));
      return in;
    };
  };
  auto ja = al.take_job(20000000, 1, ra, true, m, input_rows(100), 100);
  CHECK(ja.has_value());
  CHECK_EQ(ja->replay_rows_max, size_t(777));
  CHECK_EQ(al.l_jobs_out.size(), size_t(1));
  // room 1 again 10 s later: its job is still out
  CHECK(!al.take_job(30000000, 1, ra, true, m, input_rows(100), 100).has_value());
  // room 2: 100 + 60 > 150: skipped, and counted as asked
  CHECK(!al.take_job(30000000, 2, rb, true, m, input_rows(60), 60).has_value());
  CHECK_EQ(rb.last_l_job, uint64_t(30000000));
  CHECK(!al.take_job(35000000, 2, rb, true, m, input_rows(10), 10).has_value());  // not due
  // room 1 answered: room 2 alone fits even above the bound
  al.job_answered(1);
  auto jb = al.take_job(40000000, 2, rb, true, m, input_rows(400), 400);
  CHECK(jb.has_value());
  CHECK_EQ(al.l_jobs_out.at(2), size_t(400));
  // next to it nothing fits, not even one row (400 > 150 already)
  CHECK(!al.take_job(40000000, 1, ra, true, m, input_rows(1), 1).has_value());
  al.job_answered(2);
  CHECK(al.l_jobs_out.empty());
}

// R1B-DOS-1 (3.5, relay.rs l_rows_bound): the row budget is checked on the caller's upper bound BEFORE the input is
// built: a job that cannot fit never calls the input builder.
TEST(autol, row_budget_checked_before_the_input_is_built) {
  AutoL al;
  al.cfg.async_l = true;
  al.cfg.l_job_rows_max = 150;
  LRoomCache ra, rb;
  const LMembers m = {{0, 1}};
  int built = 0;
  auto input_rows = [&built](size_t n) {
    return [&built, n] {
      ++built;
      LInput in;
      in.series.push_back(std::vector<std::pair<double, std::optional<double>>>(n, {0.0, 1.0}));
      return in;
    };
  };
  CHECK(al.take_job(20000000, 1, ra, true, m, input_rows(100), 120).has_value());
  CHECK_EQ(built, 1);
  // 100 out + a bound of 786432 > 150: skipped without building the (huge) input, and counted as asked
  CHECK(!al.take_job(30000000, 2, rb, true, m, input_rows(786432), 786432).has_value());
  CHECK_EQ(built, 1);
  CHECK_EQ(rb.last_l_job, uint64_t(30000000));
  CHECK_EQ(al.l_jobs_out.size(), size_t(1));
}

// The worker computes with the job's row cap (relay.rs compute_l_explained_max(job.replay_rows_max)).
TEST(autol, worker_honours_the_row_cap) {
  LJob j;
  j.room = 4;
  j.at_us = 9;
  j.replay_rows_max = 10;
  for (int s = 0; s < 2; ++s) {
    std::vector<std::pair<double, std::optional<double>>> ser;
    for (int k = 0; k < 400; ++k) ser.emplace_back(k * 16.7, 3.0);
    j.input.series.push_back(ser);
    j.input.members.emplace_back(uint8_t(s), size_t(400), size_t(400), 6.7);
    for (int k = 0; k < 400; ++k) j.input.all_rtt.push_back(6.0);
  }
  AutoLWorker w;
  w.submit(j);
  std::vector<AutoLWorker::Result> got;
  for (int i = 0; i < 400 && got.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    got = w.take_results();
  }
  CHECK_EQ(got.size(), size_t(1));
  if (!got.empty()) {
    CHECK(got[0].why.find("history of 800 rows > 10 (R-1c, no replay)") == 0);
    CHECK(got[0].why == compute_l_explained_max(j.input, j.min, j.max, 10).second);
  }
}

// R-1d: HistSeg follows relay.rs's VecDeque capacity (the global history budget counts capacity). The numbers are
// those of a Rust probe on this toolchain (rustc 1.99, VecDeque<(u64, u32, u32)>): growth 0, 4, 8, ..., 16384 with
// trim-before-push at HIST_MAX; shrink_to_fit -> len; the next push after a shrink grows to max(2 cap, len + 1, 4).
TEST(autol, histseg_capacity_follows_vecdeque) {
  HistSeg h;
  CHECK_EQ(h.capacity(), size_t(0));
  std::vector<size_t> caps;
  size_t last = 0;
  for (uint32_t i = 0; i < 40000; ++i) {
    while (h.size() >= HIST_MAX) h.pop_front();
    h.push_back(HistEntry{i, i, 0});
    if (h.capacity() != last) caps.push_back(last = h.capacity());
  }
  const std::vector<size_t> want = {4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384};
  CHECK(caps == want);
  CHECK_EQ(h.size(), HIST_MAX);
  CHECK_EQ(h.front().seq, uint32_t(40000 - HIST_MAX));
  CHECK_EQ(h.back().seq, uint32_t(39999));
  const size_t ns[] = {0, 1, 3, 4, 5, 7, 9, 100, 1000, 9000, 16384};
  const size_t cap0[] = {0, 4, 4, 4, 8, 8, 16, 128, 1024, 16384, 16384};
  const size_t after[] = {4, 4, 6, 8, 10, 14, 18, 200, 2000, 18000, 32768};
  for (size_t k = 0; k < sizeof(ns) / sizeof(ns[0]); ++k) {
    HistSeg g;
    for (size_t i = 0; i < ns[k]; ++i) g.push_back(HistEntry{i, uint32_t(i), 0});
    CHECK_EQ(g.capacity(), cap0[k]);
    g.shrink_to_fit();
    CHECK_EQ(g.capacity(), ns[k]);
    bool same = true;
    for (size_t i = 0; i < ns[k]; ++i) same = same && g[i].seq == uint32_t(i);
    CHECK(same);
    g.push_back(HistEntry{0, 0, 0});
    CHECK_EQ(g.capacity(), after[k]);
  }
  // a wrapped buffer keeps its capacity and order; a moved-from one is empty with capacity 0 (std::mem::take)
  HistSeg w;
  for (uint32_t i = 0; i < 8; ++i) w.push_back(HistEntry{i, i, 0});
  w.pop_front();
  w.push_back(HistEntry{9, 9, 0});
  CHECK_EQ(w.capacity(), size_t(8));
  CHECK_EQ(w.front().seq, 1u);
  CHECK_EQ(w.back().seq, 9u);
  HistSeg m = std::move(w);
  CHECK_EQ(w.capacity(), size_t(0));
  CHECK(w.empty());
  CHECK_EQ(m.size(), size_t(8));
  HistSeg c = m;
  CHECK_EQ(c.capacity(), size_t(8));
  CHECK_EQ(c[7].seq, 9u);
}

TEST(autol, worker_computes_off_thread) {
  AutoLWorker w;
  LJob j;
  j.room = 3;
  j.at_us = 42;
  w.submit(j);
  std::vector<AutoLWorker::Result> got;
  for (int i = 0; i < 200 && got.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    got = w.take_results();
  }
  CHECK_EQ(got.size(), size_t(1));
  if (!got.empty()) {
    CHECK_EQ(got[0].room, 3u);
    CHECK_EQ(got[0].l, L_NO_HISTORY);
    CHECK_EQ(got[0].at_us, uint64_t(42));
  }
}

// ------------------------------------------------------------------ stage 2 golden vectors

TEST(autol, golden_l_vectors) {
  using blt2::app::json::Value;
  Value g;
  std::string err;
  if (!blt2::app::json::parse(lt::read_file(lt::golden_dir() + "/l_vectors.json"), g, &err)) {
    CHECK_MSG(false, "l_vectors.json: " + err);
    return;
  }
  CHECK_EQ(g["format"].as_int(), int64_t(1));  // a reader must reject an unknown format
  if (g["format"].as_int() != 1) return;
  CHECK_EQ(g["constants"]["L_NO_HISTORY"].as_int(), int64_t(L_NO_HISTORY));
  CHECK_EQ(bits(g["constants"]["SESS_Q"].as_double()), bits(SESS_Q));
  CHECK_EQ(bits(g["constants"]["DS_FRAME_HZ"].as_double()), bits(DS_FRAME_HZ));
  int n = 0, why_same = 0, why_total = 0;
  for (const Value& c : g["compute_l"].items()) {
    LInput in;
    in.span_ok = c["span_ok"].as_bool();
    const double step = static_cast<double>(c["step_ms"].as_int());
    for (const Value& sv : c["series"].items()) {
      std::vector<std::pair<double, std::optional<double>>> ser;
      size_t k = 0;
      for (const std::string& tok : lt::split(sv.as_string())) {
        const double t = static_cast<double>(k) * step;
        if (tok == "-") {
          ser.emplace_back(t, std::nullopt);
        } else {
          const double v = std::strtod(tok.c_str(), nullptr);
          ser.emplace_back(t, v);
          in.all_rtt.push_back(v);
        }
        ++k;
      }
      in.series.push_back(std::move(ser));
    }
    for (const Value& m : c["members"].items()) {
      const auto& a = m.items();
      in.members.emplace_back(static_cast<uint8_t>(a[0].as_int()), static_cast<size_t>(a[1].as_int()),
                              static_cast<size_t>(a[2].as_int()), a[3].as_double());
    }
    const auto r = compute_l_explained(in, static_cast<uint32_t>(c["min"].as_int()), static_cast<uint32_t>(c["max"].as_int()));
    ++n;
    CHECK_MSG(int64_t(r.first) == c["l"].as_int(),
              "golden compute_l " + c["name"].as_string() + ": want " + std::to_string(c["l"].as_int()) + " got " +
                  std::to_string(r.first) + " (" + r.second + ")");
    // `why` is informative in the README (number formatting may differ in C++); this port writes it byte for
    // byte, so it is checked too (stricter: a text-only Rust change shows up here)
    ++why_total;
    if (r.second == c["why"].as_string()) {
      ++why_same;
    } else {
      CHECK_MSG(false, "golden compute_l " + c["name"].as_string() + " why\n    rust: " + c["why"].as_string() +
                           "\n    c++:  " + r.second);
    }
  }
  for (const Value& c : g["session_l"].items()) {
    std::vector<SessMember> ms;
    for (const Value& m : c["members"].items())
      ms.push_back(SessMember{static_cast<uint8_t>(m["slot"].as_int()), m["p50_ms"].as_double(), m["q_ms"].as_double(),
                              m["total_s"].as_double(), m["match_s"].as_double()});
    const auto r = session_l(ms, static_cast<uint32_t>(c["min"].as_int()), static_cast<uint32_t>(c["max"].as_int()));
    ++n;
    const std::string got = r ? std::to_string(r->first) : "null";
    const std::string want = c["l"].is_null() ? "null" : std::to_string(c["l"].as_int());
    CHECK_MSG(got == want, "golden session_l " + c["name"].as_string() + ": want " + want + " got " + got);
    ++why_total;
    const std::string wwhy = c["why"].is_null() ? "null" : c["why"].as_string();
    const std::string gwhy = r ? r->second : "null";
    if (gwhy == wwhy) {
      ++why_same;
    } else {
      CHECK_MSG(false, "golden session_l " + c["name"].as_string() + " why\n    rust: " + wwhy + "\n    c++:  " + gwhy);
    }
  }
  for (const Value& c : g["l_from_rtt_quantile"].items()) {
    const double q = c["rtt_q_ms"].as_double();
    ++n;
    CHECK_EQ(int64_t(l_from_rtt_quantile(q)), c["l"].as_int());
    CHECK_EQ(int64_t(l_from_rtt_quantile_uncapped(q)), c["uncapped"].as_int());
  }
  std::printf("  golden l_vectors.json: %d cases, why text identical in %d/%d\n", n, why_same, why_total);
  CHECK(n >= 20);
}
