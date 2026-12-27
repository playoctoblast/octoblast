// app20/tests/app_tests/test_x_akis.cpp -- [3.7 X-AKIS] the pace line's numbers (host/common/pace_meter.h) and the rule that skips late
// sound (sfx/game_audio.h), on synthetic times. docs/v37/X-AKIS.md.
#include <string>

#include "host/common/pace_meter.h"
#include "test_main.h"

using blt2::host::common::PaceMeter;
using blt2::sfx::LateCut;

namespace {
constexpr double kDs = 560190.0 / 33513982.0;
bool has(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }

PaceMeter::Frame at(double t, uint64_t n, bool play = true, uint32_t q = 1636) {
  PaceMeter::Frame f;
  f.t_s = t;
  f.ds_frames = n;
  f.play = play;
  f.queued = q;
  f.block = 1024;
  return f;
}

// a queue fed with one game frame every `period` s and emptied by a device of `block` frames; `add` = extra sound at `at_s`
struct Queue {
  LateCut cut;
  uint32_t q = 2048, cuts = 0, skipped = 0;
  void run(double secs, uint32_t block, double at_s = -1, uint32_t add = 0) {
    double dev = 0, game = 0, acc = 0;
    bool added = false;
    while (game < secs) {
      if (dev <= game) {
        q -= std::min(q, block);
        if (const uint32_t c = cut.after_pull(q, block, 2048)) {
          CHECK(c <= q);
          q -= c;
          ++cuts;
          skipped += c;
        }
        dev += block / 32728.0;
        continue;
      }
      acc += 32728.498 * kDs;
      q += uint32_t(acc);
      acc -= uint32_t(acc);
      if (!added && at_s >= 0 && game >= at_s) q += add, added = true;
      game += kDs;
    }
  }
};
}  // namespace

TEST(x_akis_late_sound_is_skipped_once) {
  for (uint32_t block : {256u, 328u, 512u, 1024u}) {
    Queue q;
    q.run(20, block);
    CHECK_EQ(q.cuts, 0u);                       // even play: never
    q.run(5, block, 1.0, 4300);                 // a stall made up at once: 131 ms of sound too much
    CHECK_EQ(q.cuts, 1u);
    CHECK(q.q >= 512 && q.q <= 2048 + 1024);    // back at the normal depth, not empty
    const uint32_t after = q.skipped;
    q.run(20, block);
    CHECK_EQ(q.skipped, after);
    q.run(5, block, 1.0, 26000);                // 0.8 s without a device
    CHECK_EQ(q.cuts, 2u);
    CHECK(q.q >= 512 && q.q <= 2048 + 1024);
  }
}

TEST(x_akis_a_pause_or_a_slow_device_is_not_late_sound) {
  LateCut c;
  for (int i = 0; i < 200; ++i) CHECK_EQ(c.after_pull(0, 1024, 2048), 0u);      // paused: nothing in the queue
  for (int i = 0; i < 200; ++i) CHECK_EQ(c.after_pull(uint32_t(i % 4) * 1400, 1024, 2048), 0u);   // high now and then only
  for (int i = 0; i < 15; ++i) CHECK_EQ(c.after_pull(6000, 1024, 2048), 0u);    // the start's prebuffer glides down within half a second
  CHECK_EQ(c.after_pull(2000, 1024, 2048), 0u);
}

TEST(x_akis_pace_line_even_frames) {
  PaceMeter m;
  m.begin("single", "clock");
  int lines = 0;
  for (int i = 0; i < 60 * 60 + 200; ++i)
    if (m.frame(at(i * kDs, uint64_t(i)))) {
      ++lines;
      const std::string s = m.fields();
      CHECK(has(s, "kind=single by=clock secs=60 "));
      CHECK(has(s, "gap_ms=16.7/16.7/16.7/16.7 short=0.0% long=0.0% skipped=0 "));
      CHECK(has(s, "behind_ms=50.0 first=50.0 most=50.0 queue_ms=50-50 underruns=0 cut_ms=0 block=1024"));
      m.next_line();
    }
  CHECK_EQ(lines, 1);
  CHECK(!m.end());   // 3.5 s of the next minute: no line of its own
}

TEST(x_akis_pace_line_pairs_skips_and_drift) {
  PaceMeter m;
  m.begin("party", "sound");
  double t = 0;
  uint64_t n = 0;
  for (int i = 0; i < 900; ++i) {               // pairs: 2 ms, then 31.4 ms; the sound falls behind
    t += i % 2 ? 0.002 : 0.0314;
    m.frame(at(t, ++n, true, 1000 + uint32_t(i)));
  }
  m.frame(at(t + 0.0167, n));                   // the same picture again: no interval
  m.frame(at(t + 0.0334, n + 3));               // two pictures never shown
  const std::string s = m.fields();
  CHECK(has(s, " short=50.0% ") || has(s, " short=49.9% "));
  CHECK(has(s, " long=50.0% ") || has(s, " long=50.1% "));
  CHECK(has(s, " skipped=2 "));
  CHECK(m.end());
  // a pause: the time without play is no interval, the first picture after it neither
  m.next_line();
  m.frame(at(t + 1, n + 4, false));
  m.frame(at(t + 9, n + 5));
  m.frame(at(t + 9.0167, n + 6));
  CHECK(has(m.fields(), "frames=1 "));
  CHECK(!m.end());
}

// [3.7 X-ODA H-121] the FPS badge counts pictures shown (ShownFps), not frames run
TEST(x_oda_shown_fps_counts_pictures) {
  using blt2::host::common::ShownFps;
  {   // normal play: one new picture per present, about 59.8
    ShownFps m;
    for (int i = 0; i <= 180; ++i) m.present(i * kDs, uint64_t(i), true);
    CHECK(m.fps() > 59.0f && m.fps() < 60.5f);
  }
  {   // catch-up inside one present: 72 frames run a second, 60 presents: about 60
    ShownFps m;
    for (int i = 0; i <= 180; ++i) m.present(i / 60.0, uint64_t(i * 72 / 60), true);
    CHECK(m.fps() > 59.0f && m.fps() < 60.5f);
  }
  {   // freeze plus catch-up, every catch-up frame presented: 0.3 s frozen, then 75 presents a second
    ShownFps m;
    uint64_t n = 0;
    double t = 0;
    for (int i = 0; i <= 61; ++i) m.present(t = i / 60.0, ++n, true);   // one full second closed
    t += 0.3;
    while (t < 2.2) {
      m.present(t, ++n, true);
      t += 1.0 / 75;
    }
    CHECK(m.fps() > 30.0f && m.fps() < 55.0f);
  }
  {   // the loop goes on presenting the same picture (the emulation stands still): the number falls to 0
    ShownFps m;
    for (int i = 0; i <= 90; ++i) m.present(i / 60.0, uint64_t(i), true);
    for (int i = 91; i <= 240; ++i) m.present(i / 60.0, 90, true);
    CHECK(m.fps() == 0.0f);
  }
  {   // passes that show nothing (window hidden, a kept frame) are not pictures
    ShownFps m;
    for (int i = 0; i <= 180; ++i) m.present(i / 60.0, uint64_t(i), i % 2 == 0);
    CHECK(m.fps() > 28.0f && m.fps() < 32.0f);
  }
}
