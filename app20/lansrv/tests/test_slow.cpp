// app20/lansrv/tests/test_slow.cpp -- ctest lansrv_slow (3.5 LANSRV-OZET): the rules of the slow-player mark (B9) and the match
// summary (B10) in src/relay_slow.cpp against the Rust crate's answers (vectors/slow.txt, gen slow_vec.rs; f64 compared as
// IEEE bits), the Rust unit tests of slowmark.rs / lcap.rs ported, and the switches (everything off by default).
#include <cstring>
#include <set>

#include "relay_core.h"
#include "relay_slow.h"
#include "test_main.h"

using namespace lansrv;

namespace {

double fbits(const std::string& s) {
  const uint64_t u = std::stoull(s);
  double d;
  std::memcpy(&d, &u, 8);
  return d;
}
uint64_t bits_of(double d) {
  uint64_t u;
  std::memcpy(&u, &d, 8);
  return u;
}
std::string join_u(const std::vector<uint64_t>& v, const char* sep) {
  std::string t;
  for (size_t i = 0; i < v.size(); ++i) t += (i ? sep : "") + std::to_string(v[i]);
  return t;
}

std::string run_tick(const std::string& lhs) {
  const auto a = lt::split(lhs);   // tick from to cross times
  const uint64_t from = lt::u64(a[1]), to = lt::u64(a[2]);
  std::deque<uint64_t> ts;
  for (const auto& x : lt::split(a[4], ',')) ts.push_back(lt::u64(x));
  const LrWindow w = tick_stats(ts, from, to, a[3] == "1");
  return std::to_string(bits_of(w.ratio)) + " " + std::to_string(w.bursts) + " " + std::to_string(w.n) + " " +
         std::to_string(w.active_us) + " " + std::to_string(w.long_gaps) + " " + std::to_string(w.long_us) + " " +
         std::to_string(w.pauses) + " " + std::to_string(w.pause_us);
}

std::string run_credit(const std::string& lhs) {
  WinAcc w(0);
  const std::string body = lhs.substr(lhs.find(' ') + 1);
  for (const auto& step : lt::split(body, ';')) {
    const auto bar = step.find('|');
    const uint64_t prev = lt::u64(step.substr(0, bar));
    std::vector<std::pair<uint8_t, uint64_t>> arr;
    const std::string rest = step.substr(bar + 1);
    if (!rest.empty())
      for (const auto& x : lt::split(rest, ',')) {
        const auto c = x.find(':');
        arr.emplace_back(static_cast<uint8_t>(std::stoul(x.substr(0, c))), lt::u64(x.substr(c + 1)));
      }
    w.credit(arr.data(), arr.size(), prev);
  }
  std::string rows;
  for (size_t a = 0; a < 8; ++a) {
    const MemberWin& m = w.m[a];
    if (m.last == 0) continue;
    rows += (rows.empty() ? "" : " ") + std::to_string(a) + ":" + std::to_string(m.last) + "/" + std::to_string(m.wait_us) + "/" +
            std::to_string(m.wait_max_us) + "/" + std::to_string(m.w1) + "/" + std::to_string(m.w3);
  }
  return rows.empty() ? "-" : rows;
}

std::string run_mark(const std::string& lhs) {
  MarkTracker t;
  std::string out;
  const std::string body = lhs.substr(lhs.find(' ') + 1);
  for (const auto& win : lt::split(body, ';')) {
    const auto f = lt::split(win, '/');   // ratio / waits / active / subst
    MarkWin w;
    if (f[0] != "-") w.ratio = fbits(f[0]);
    const auto ws = lt::split(f[1], ',');
    for (size_t a = 0; a < 8; ++a) w.wait_us[a] = lt::u64(ws[a]);
    std::array<bool, 8> active{};
    for (size_t a = 0; a < 8; ++a) active[a] = f[2][a] == '1';
    if (f[3] != "-") {
      std::array<uint64_t, 8> s{};
      const auto ss = lt::split(f[3], ',');
      for (size_t a = 0; a < 8; ++a) s[a] = lt::u64(ss[a]);
      w.subst = s;
    }
    const bool changed = t.window(w, active);
    std::string lv;
    for (uint8_t x : t.levels()) lv += std::to_string(x);
    out += (out.empty() ? "" : ";") + std::string(changed ? "1" : "0") + lv;
  }
  return out;
}

std::string run_acc(const std::string& lhs) {
  DsAcc a;
  const std::string body = lhs.substr(lhs.find(' ') + 1);
  for (const auto& win : lt::split(body, ';')) {
    const auto f = lt::split(win);   // judged ratio waits
    std::vector<std::array<uint64_t, 4>> waits;
    if (f[2] != "-")
      for (const auto& x : lt::split(f[2], ',')) {
        const auto p = lt::split(x, ':');
        waits.push_back({lt::u64(p[0]), lt::u64(p[1]), lt::u64(p[2]), lt::u64(p[3])});
      }
    a.window(f[0] == "1", fbits(f[1]), waits);
  }
  std::string out = std::to_string(a.judged) + " " + std::to_string(a.slow);
  for (double x : a.wait_ms) out += " " + std::to_string(bits_of(x));
  for (double x : a.wait_slow_ms) out += " " + std::to_string(bits_of(x));
  for (uint32_t x : a.w1) out += " " + std::to_string(x);
  for (uint32_t x : a.w3) out += " " + std::to_string(x);
  return out;
}

std::string run_rec(const std::string& lhs) {
  const auto a = lt::split(lhs);   // rec judged slow secs l_used ceiling late members
  LcapMatch x;
  x.judged = static_cast<uint32_t>(lt::u64(a[1]));
  x.slow = static_cast<uint32_t>(lt::u64(a[2]));
  x.secs = static_cast<uint32_t>(lt::u64(a[3]));
  x.l_used = static_cast<uint32_t>(lt::u64(a[4]));
  x.ceiling = static_cast<uint32_t>(lt::u64(a[5]));
  x.late_fill = a[6] == "1";
  for (const auto& m : lt::split(a[7], ',')) {
    const auto p = lt::split(m, ':');
    LcapMember mm;
    mm.slot = static_cast<uint8_t>(lt::u64(p[0]));
    mm.p50_ms = fbits(p[1]);
    mm.q_ms = fbits(p[2]);
    mm.hist_s = fbits(p[3]);
    mm.match_s = fbits(p[4]);
    mm.wait_ms = fbits(p[5]);
    mm.wait_slow_ms = fbits(p[6]);
    mm.w1 = static_cast<uint32_t>(lt::u64(p[7]));
    mm.w3 = static_cast<uint32_t>(lt::u64(p[8]));
    mm.subst = lt::u64(p[9]);
    x.members.push_back(mm);
  }
  const auto r = lcap_recommend(x);
  if (!r) return "none";
  std::string sl;
  for (size_t i = 0; i < r->slots.size(); ++i) sl += (i ? "," : "") + std::to_string(unsigned(r->slots[i]));
  return std::to_string(r->slow_pct) + " " + std::to_string(r->wanted_l) + " " + std::to_string(r->rec_l) + " " + r->cause + " " +
         (sl.empty() ? "-" : sl);
}

}  // namespace

TEST(slow, rust_vectors) {
  const auto lines = lt::vector_lines("slow.txt");
  std::set<std::string> ops;
  size_t n = 0, bad = 0;
  for (const std::string& l : lines) {
    const auto [lhs, want] = lt::arrow(l);
    const std::string op = lhs.substr(0, lhs.find(' '));
    std::string got;
    if (op == "tick") got = run_tick(lhs);
    else if (op == "credit") got = run_credit(lhs);
    else if (op == "mark") got = run_mark(lhs);
    else if (op == "acc") got = run_acc(lhs);
    else if (op == "rec") got = run_rec(lhs);
    else {
      CHECK_MSG(false, "unknown vector op " + op);
      continue;
    }
    ops.insert(op);
    ++n;
    if (got != want && bad++ < 6) CHECK_MSG(false, op + ": " + lhs.substr(0, 240) + "\n    want: " + want + "\n    got:  " + got);
  }
  std::printf("  slow.txt: %zu cases, %zu ops, %zu different\n", n, ops.size(), bad);
  CHECK_EQ(ops.size(), size_t(5));
  CHECK(n >= 1500);
  CHECK_EQ(bad, size_t(0));
}

// ---- slowmark.rs unit tests, ported

namespace {
const std::array<bool, 8> ALL = {true, true, true, true, true, true, true, true};
MarkWin win(double ratio, size_t blame, uint64_t ms) {
  MarkWin w;
  w.ratio = ratio;
  w.wait_us[blame] = ms * 1000;
  return w;
}
MarkWin calm() {
  MarkWin w;
  w.ratio = 1.0;
  return w;
}
}  // namespace

TEST(slow, two_hot_windows_raise_and_it_falls_after_three_calm) {
  MarkTracker t;
  t.window(win(0.90, 3, 900), ALL);
  CHECK_EQ(int(t.levels()[3]), 0);
  t.window(win(0.91, 3, 900), ALL);
  CHECK_EQ(int(t.levels()[3]), 1);
  t.window(win(0.92, 3, 900), ALL);
  CHECK_EQ(int(t.levels()[3]), 2);
  for (size_t a = 0; a < 8; ++a)
    if (a != 3) CHECK_EQ(int(t.levels()[a]), 0);
  t.window(calm(), ALL);
  CHECK_EQ(int(t.levels()[3]), 2);
  t.window(calm(), ALL);
  CHECK_EQ(int(t.levels()[3]), 1);
  t.window(calm(), ALL);
  CHECK_EQ(int(t.levels()[3]), 0);
}

TEST(slow, no_flicker_on_an_alternating_pattern) {
  MarkTracker t;
  std::vector<int> seen;
  for (int i = 0; i < 20; ++i) {
    t.window(i % 2 == 0 ? win(0.90, 2, 800) : calm(), ALL);
    seen.push_back(t.levels()[2]);
  }
  size_t first = 0;
  while (first < seen.size() && seen[first] == 0) ++first;
  CHECK(first <= 2);
  for (size_t i = first; i < seen.size(); ++i) CHECK(seen[i] > 0);
}

TEST(slow, a_severe_window_marks_at_once_and_a_fast_room_marks_nobody) {
  MarkTracker t;
  t.window(win(0.70, 5, 3000), ALL);
  CHECK_EQ(int(t.levels()[5]), 1);
  MarkTracker u;
  for (int i = 0; i < 6; ++i) u.window(win(0.99, 5, 3000), ALL);
  for (uint8_t l : u.levels()) CHECK_EQ(int(l), 0);
}

TEST(slow, blame_needs_the_longest_wait_a_minimum_and_half_of_all) {
  MarkTracker t;
  for (int i = 0; i < 3; ++i) {
    MarkWin w = win(0.8, 1, 600);
    w.wait_us[2] = 600000;
    w.wait_us[4] = 400000;
    t.window(w, ALL);   // two share the blame: neither has half
    MarkWin v = win(0.8, 1, 700);
    v.wait_us[2] = 700000;
    t.window(v, ALL);   // a tie: nobody
    t.window(win(0.8, 6, 200), ALL);   // too small a wait
  }
  for (uint8_t l : t.levels()) CHECK_EQ(int(l), 0);
}

// 3.7 Y-LANESIT (slowmark.rs with_subst, NET-L B9-3; ruling 296's 60 / 300 in a device-hosted room): the "replaced" rule
// counts the configured substitutes per window; the default tracker keeps 10 / 60
TEST(slow, the_replaced_rule_follows_the_configured_counts) {
  auto subst = [](uint8_t aid, uint64_t n) {
    MarkWin w;
    std::array<uint64_t, 8> s{};
    s[aid] = n;
    w.subst = s;
    return w;
  };
  MarkTracker dflt, k296(60, 300);
  for (int i = 0; i < 3; ++i) {
    dflt.window(subst(4, 30), ALL);
    k296.window(subst(4, 30), ALL);
  }
  CHECK_EQ(int(dflt.levels()[4]), 2);   // 30 >= 10, three hot windows
  CHECK_EQ(int(k296.levels()[4]), 0);   // 30 < 60: no evidence against the member
  MarkTracker sev(60, 300);
  sev.window(subst(4, 300), ALL);
  CHECK_EQ(int(sev.levels()[4]), 1);    // one severe window marks at once
  MarkTracker hot(60, 300);
  hot.window(subst(4, 299), ALL);
  CHECK_EQ(int(hot.levels()[4]), 0);    // hot but not severe: one window is not enough
  hot.window(subst(4, 60), ALL);
  CHECK_EQ(int(hot.levels()[4]), 1);
  MarkTracker clamp(0, 0);              // as with_subst: hot at least 1, severe at least hot
  clamp.window(subst(4, 1), ALL);
  CHECK_EQ(int(clamp.levels()[4]), 1);
}

// 3.7 N-GECIKME (slowmark.rs everybody_marked_is_nobody_marked)
TEST(slow, everybody_marked_is_nobody_marked) {
  struct Case {
    size_t n, m;
    bool shown;
  };
  for (const Case& c : {Case{1, 1, true}, {2, 1, true}, {2, 2, false}, {3, 2, true}, {3, 3, false}, {4, 2, true}, {4, 3, false},
                        {4, 4, false}, {7, 5, true}, {7, 6, false}, {7, 7, false}, {8, 6, true}, {8, 7, false}}) {
    std::array<bool, 8> live{};
    std::array<uint8_t, 8> lv{};
    for (size_t a = 0; a < c.n; ++a) live[a] = true;
    for (size_t a = 0; a < c.m; ++a) lv[a] = static_cast<uint8_t>(1 + a % 2);
    CHECK(marks_shown(lv, live) == (c.shown ? lv : std::array<uint8_t, 8>{}));
  }
  // a statue or a virtual station (not live) neither counts nor hides the rule
  CHECK(marks_shown({2, 1, 1, 1, 0, 0, 0, 0}, {true, true, true, true, false, false, false, false}) == (std::array<uint8_t, 8>{}));
}

TEST(slow, a_window_without_evidence_holds_and_a_gone_member_loses_its_mark) {
  MarkTracker t;
  t.window(win(0.70, 5, 3000), ALL);
  CHECK_EQ(int(t.levels()[5]), 1);
  for (int i = 0; i < 5; ++i) CHECK(!t.window(MarkWin{}, ALL));
  CHECK_EQ(int(t.levels()[5]), 1);
  auto act = ALL;
  act[5] = false;
  CHECK(t.window(calm(), act));
  CHECK_EQ(int(t.levels()[5]), 0);
}

// ---- lcap.rs unit tests, ported (the stepper's helpers are the lobby's; here the recommendation)

namespace {
LcapMember mem(uint8_t slot, double p50, double q) {
  LcapMember m;
  m.slot = slot;
  m.p50_ms = p50;
  m.q_ms = q;
  m.hist_s = 600.0;
  m.match_s = 300.0;
  return m;
}
LcapMatch room(std::vector<LcapMember> ms, uint32_t judged, uint32_t slow, uint32_t ceiling) {
  LcapMatch x;
  x.judged = judged;
  x.slow = slow;
  x.secs = judged * 10;
  x.l_used = ceiling;
  x.ceiling = ceiling;
  x.members = std::move(ms);
  return x;
}
}  // namespace

TEST(slow, too_short_has_no_summary_and_a_calm_room_keeps_the_smallest_ceiling) {
  CHECK(!lcap_recommend(room({mem(0, 20, 30), mem(1, 25, 35)}, 2, 0, 5)));
  auto r = lcap_recommend(room({mem(0, 20, 30), mem(1, 25, 40), mem(2, 30, 45)}, 30, 0, 5));
  CHECK(r && r->cause == "none" && r->rec_l == 4 && r->slow_pct == 0);
  r = lcap_recommend(room({mem(0, 20, 30), mem(1, 60, 70)}, 30, 0, 4));
  CHECK(r && r->cause == "none" && r->rec_l == 4);
  r = lcap_recommend(room({mem(0, 2, 5), mem(1, 3, 6), mem(2, 4, 8)}, 30, 0, 5));
  CHECK(r && r->cause == "none" && r->rec_l == 2);   // LCAP33: calm short links are told 33 ms
}

TEST(slow, one_spiky_link_is_named_not_covered) {
  std::vector<LcapMember> ms = {mem(0, 25, 35), mem(1, 33, 45), mem(2, 41, 55), mem(6, 45, 132)};
  for (auto& m : ms) {
    m.wait_slow_ms = m.slot == 6 ? 9000.0 : 300.0;
    m.wait_ms = m.wait_slow_ms + 100.0;
  }
  const auto r = lcap_recommend(room(ms, 30, 10, 5));
  CHECK(r && r->cause == "link" && r->slots == std::vector<uint8_t>{6} && r->rec_l == 5 && r->wanted_l >= 9 && r->slow_pct == 33);
  // CILA RV-1: a ceiling of 7 stays 7, a ceiling of 3 becomes the others' 4
  CHECK(lcap_recommend(room(ms, 30, 10, 7))->rec_l == 7);
  CHECK(lcap_recommend(room(ms, 30, 10, 3))->rec_l == 4);
}

TEST(slow, a_steady_long_round_trip_raises_the_ceiling_and_everyone_far_is_the_network) {
  std::vector<LcapMember> ms = {mem(0, 25, 35), mem(1, 100, 108)};
  ms[1].wait_slow_ms = 20000.0;
  auto r = lcap_recommend(room(ms, 30, 30, 5));
  CHECK(r && r->cause == "ceiling" && r->rec_l == 7);
  std::vector<LcapMember> far = {mem(0, 150, 160), mem(1, 155, 165)};
  far[0].wait_slow_ms = 1000.0;
  far[1].wait_slow_ms = 1000.0;
  r = lcap_recommend(room(far, 30, 30, 9));
  CHECK(r && r->cause == "network" && r->rec_l == 9);
}

TEST(slow, slow_device_is_a_player_cause) {
  std::vector<LcapMember> ms = {mem(0, 25, 35), mem(1, 30, 40), mem(2, 28, 38)};
  ms[2].wait_slow_ms = 8000.0;
  ms[2].w1 = 900;
  ms[2].w3 = 20;
  ms[0].wait_slow_ms = 200.0;
  auto r = lcap_recommend(room(ms, 30, 6, 5));
  CHECK(r && r->cause == "player" && r->slots == std::vector<uint8_t>{2} && r->rec_l == 5);
  ms[2].w1 = 30;
  ms[2].w3 = 28;
  r = lcap_recommend(room(ms, 30, 6, 5));
  CHECK(r && r->cause == "hiccup" && r->slots.empty() && r->rec_l == 5);
}

// ---- the switches: everything is off in a plain RelayConfig (RelayConfig::lan()), on only when asked for

TEST(slow, off_by_default) {
  RelayConfig c;
  CHECK(!c.slow_mark);
  CHECK(!c.match_summary);
  Relay r(c, 1);
  r.poll(1000);
  CHECK(r.take_events().empty());
}
