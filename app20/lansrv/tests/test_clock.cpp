// app20/lansrv/tests/test_clock.cpp -- ctest lansrv_clock: the raw clock (R-3) and QpcTickMerge, the Windows merge of
// QueryPerformanceCounter and GetTickCount64, driven with synthetic readings on every platform.
#include <algorithm>
#include <chrono>
#include <thread>

#include "net_os.h"
#include "test_main.h"

using namespace lansrv;

// A QPC that runs on its own, ahead of a tick counter that moves in 15.625 ms steps: v follows QPC to the microsecond.
TEST(clock, merge_keeps_qpc_resolution) {
  net::QpcTickMerge m;
  const uint64_t boot = 5000000000ull;  // the tick counter's origin: 83 minutes of uptime
  uint64_t prev = 0, minstep = ~0ull;
  for (uint64_t q = 1000; q < 400000; q += 137) {
    const uint64_t tick = boot + (q / 15625) * 15625;  // quantized
    const uint64_t v = m.merge(q, tick);
    CHECK(v >= prev);
    if (prev) minstep = std::min(minstep, v - prev);
    prev = v;
  }
  CHECK_EQ(minstep, 137u);  // not one 15,625 us step: sub-ms resolution
  // v is the tick at the first call plus the QPC distance
  net::QpcTickMerge m2;
  const uint64_t a = m2.merge(2000, 90000000), b = m2.merge(2000 + 421, 90000000);
  CHECK_EQ(a, 90000000u);
  CHECK_EQ(b - a, 421u);
}

// QPC stopped during a sleep, the tick counter did not: v jumps to the tick, so the server sees the suspension.
TEST(clock, merge_follows_tick_across_sleep) {
  net::QpcTickMerge m;
  const uint64_t t0 = 10000000;
  const uint64_t v0 = m.merge(0, t0);
  const uint64_t v1 = m.merge(1000000, t0 + 1000000 + 8000);  // 1 s later, tick 8 ms ahead (its quantization): no jump
  CHECK_EQ(v1 - v0, 1000000u);
  const uint64_t v2 = m.merge(1000100, t0 + 1000100 + 60000000);  // a 60 s sleep: QPC advanced 100 us, the tick 60 s
  CHECK(v2 - v1 >= 59900000u && v2 - v1 <= 60100000u);
  const uint64_t v3 = m.merge(1000100 + 5000, t0 + 1000100 + 60000000 + 16000);
  CHECK_EQ(v3 - v2, 5000u);  // back to QPC resolution afterwards
}

// QPC ahead of the tick (the usual drift, or a counter started before the first reading) never moves v backwards.
TEST(clock, merge_never_backwards) {
  net::QpcTickMerge m;
  uint64_t prev = m.merge(500, 100000);
  uint64_t seed = 12345;
  uint64_t q = 500, tick = 100000;
  for (int i = 0; i < 20000; ++i) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    q += (seed >> 33) % 3000;
    tick += (seed >> 20) % 2500;  // an independent, noisy tick
    const uint64_t v = m.merge(q, tick);
    CHECK(static_cast<int64_t>(v - prev) >= 0);
    prev = v;
  }
  // QPC far ahead of the tick at the first call (offset wraps): still the QPC distance
  net::QpcTickMerge w;
  const uint64_t a = w.merge(9000000, 1000), b = w.merge(9000000 + 250, 1000 + 16000);
  CHECK_EQ(b - a, 250u);
}

// The platform clock: monotonic, and finer than the Windows tick counter's 15.625 ms (the R-3 symptom).
TEST(clock, raw_clock_monotonic_and_fine) {
  uint64_t prev = net::raw_clock_us();
  std::vector<uint64_t> deltas;
  for (int i = 0; i < 4000; ++i) {
    const uint64_t t = net::raw_clock_us();
    CHECK(t >= prev);
    if (t > prev) deltas.push_back(t - prev);
    prev = t;
    if (i % 100 == 99) std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  CHECK(deltas.size() >= 30);  // 40 sleeps of 300 us (12 ms in all): a 15.6 ms clock shows at most one or two steps
  std::sort(deltas.begin(), deltas.end());
  CHECK(!deltas.empty() && deltas.front() < 1000);  // the smallest step is sub-millisecond
  // a 2 ms busy wait (not a sleep: Windows sleeps in 15.6 ms steps) measured against steady_clock: a 15.6 ms tick
  // counter reads 0 or 15.6 ms here
  int good = 0;
  for (int i = 0; i < 20; ++i) {
    const auto s0 = std::chrono::steady_clock::now();
    const uint64_t a = net::raw_clock_us();
    std::chrono::steady_clock::time_point s1;
    do {
      s1 = std::chrono::steady_clock::now();
    } while (s1 - s0 < std::chrono::milliseconds(2));
    const uint64_t d = net::raw_clock_us() - a;
    const long long ref = std::chrono::duration_cast<std::chrono::microseconds>(s1 - s0).count();
    if (static_cast<long long>(d) > ref - 400 && static_cast<long long>(d) < ref + 400) ++good;
  }
  CHECK(good >= 19);
  // the wall clock is epoch microseconds
  CHECK(net::wall_clock_us() > 1700000000ull * 1000000ull);
}
