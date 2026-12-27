// app20/tests/app_tests/test_sonan_ring.cpp -- [SONAN2 R1, 3.5 SONAN-35] ROM-free check of the Son An recorder's round
// decision (ui/sonan/ring.cpp): synthetic RAM snapshots, no ROM, no emulator. The deciding kill and the rise of the
// "decided" word land in the same snapshot, one frame apart in either order, or the word is stale. SONAN-35 (ruling 169):
// every survivor's clip ends 1 s after the round-ending frame and all of them cover the same span; a death clip keeps its
// 7 s + 1 s.
#include <vector>

#include "test_main.h"
#include "ui/sonan/ring.h"

using namespace blt2;
using namespace blt2::ui;
using namespace blt2::ui::sonan;

namespace {
struct Sim {
  Recorder r;
  uint64_t f = 0;
  std::vector<uint32_t> top = std::vector<uint32_t>(256 * 192, 0xFF102030u), bot = std::vector<uint32_t>(256 * 192, 0xFF302010u);
  Sim() { r.configure(Knobs{}); }
  void step(int n, std::vector<bool> alive, bool decided, bool round_end = false) {
    UiRamSnapshot s;
    s.valid = true;
    s.n_players = n;
    s.decided = decided;
    for (int i = 0; i < n; ++i) {
      s.slot[size_t(i)].valid = true;
      s.slot[size_t(i)].alive = alive[size_t(i)];
      s.slot[size_t(i)].dying = !alive[size_t(i)];
      s.slot[size_t(i)].x = int16_t(40 + 20 * i);
      s.slot[size_t(i)].y = 100;
    }
    ++f;
    r.observe(top.data(), bot.data(), f, s, round_end, true, double(f) / 60.0);
  }
  void run(int n, std::vector<bool> alive, bool decided, int frames) {
    for (int i = 0; i < frames; ++i) step(n, alive, decided);
  }
  const ClipInfo* clip_of(int slot) const {
    for (int i = 0; i < r.clips(); ++i)
      if (r.clip(i).slot == slot) return &r.clip(i);
    return nullptr;
  }
};
}  // namespace

TEST(sonan_decision_same_snapshot_as_last_kill) {
  Sim s;
  s.run(2, {true, true}, false, 600);
  s.step(2, {true, false}, true);   // slot 1 dies and the word rises in the same snapshot
  s.run(2, {true, false}, true, 120);
  s.step(2, {true, false}, true, true);
  const ClipInfo* v = s.clip_of(1);
  const ClipInfo* w = s.clip_of(0);
  CHECK(v != nullptr && w != nullptr);
  if (v && w) {
    CHECK(v->died);                       // the victim is a death, not a survivor
    CHECK(v->death_at >= 0 && v->death_at < v->frames);
    CHECK(v->frames - v->death_at >= 1);  // its +1 s is not cut at the rise
    CHECK(!w->died);
    CHECK(w->frames > 0);
  }
}

TEST(sonan_decision_one_frame_after_last_kill) {
  Sim s;
  s.run(2, {true, true}, false, 600);
  s.step(2, {true, false}, false);
  s.step(2, {true, false}, true);
  s.run(2, {true, false}, true, 120);
  s.step(2, {true, false}, true, true);
  const ClipInfo* v = s.clip_of(1);
  CHECK(v != nullptr && v->died);
  CHECK(s.clip_of(0) != nullptr && !s.clip_of(0)->died);
}

TEST(sonan_decision_read_one_frame_before_last_kill) {
  Sim s;
  s.run(2, {true, true}, false, 600);
  s.step(2, {true, true}, true);    // the word is read first ...
  s.step(2, {true, false}, true);   // ... the kill one snapshot later: still within the grace
  s.run(2, {true, false}, true, 120);
  s.step(2, {true, false}, true, true);
  const ClipInfo* v = s.clip_of(1);
  CHECK(v != nullptr && v->died);
  CHECK(s.clip_of(0) != nullptr && !s.clip_of(0)->died);
}

TEST(sonan_survivors_end_one_second_after_the_round_ending_frame_and_share_the_span) {
  Sim s;   // 3 survivors and one earlier death; stale word first, then the real rise
  const Knobs k;
  s.run(4, {true, true, true, true}, true, 10);   // stale word: ignored
  s.run(4, {true, true, true, true}, false, 600);
  s.run(4, {true, true, true, false}, false, 40);   // slot 3 dies long before the end
  s.run(4, {true, true, true, false}, false, 400);
  s.run(4, {true, true, true, false}, true, 400);   // the rise, then well over a second of end sequence
  s.step(4, {true, true, true, false}, true, true);
  CHECK(s.r.stats().decided_at > 0);
  // nothing recorded after the round-ending frame's step + 1 s (post + 1 crops), however long the end sequence runs
  CHECK_EQ(s.r.stats().rec_frames - s.r.stats().decided_at, uint64_t(k.post() + 1));
  CHECK_EQ(s.r.stats().tail_frames, uint64_t(k.post() + 1));
  const ClipInfo* a = s.clip_of(0);
  const ClipInfo* b = s.clip_of(1);
  const ClipInfo* c = s.clip_of(2);
  const ClipInfo* d = s.clip_of(3);
  CHECK(a && b && c && d);
  if (a && b && c && d) {
    for (const ClipInfo* x : {a, b, c}) {
      CHECK(!x->died);
      CHECK_EQ(x->frames, k.cap());                       // 8 s in all
      CHECK_EQ(x->frames, a->frames);                     // the same first and last crop
      CHECK_EQ(x->end_at, a->end_at);
      CHECK(x->end_at >= 0);
      CHECK_EQ(x->frames - 1 - x->end_at, k.post());      // the round-ending frame, then 1 s after it
    }
    CHECK(d->died);
    CHECK_EQ(d->frames, k.cap());
    CHECK_EQ(d->frames - d->death_at, k.post());          // a dead player's 7 s before + 1 s after is unchanged
    CHECK_EQ(d->death_at, k.pre());
    CHECK_EQ(d->end_at, -1);
  }
}

TEST(sonan_survivor_tail_survives_an_invalid_ram_view_and_a_late_kill) {
  Sim s;
  const Knobs k;
  s.run(2, {true, true}, false, 600);
  s.run(2, {true, true}, true, 12);        // decided; both alive for 12 frames (more than the grace)
  s.run(2, {true, false}, true, 6);        // slot 1 is killed in the victory sequence: still a survivor of the round
  for (int i = 0; i < 100; ++i) {          // the RAM view reads invalid from here on (a transition): the tail still gets its 31 crops
    UiRamSnapshot bad;
    ++s.f;
    s.r.observe(s.top.data(), s.bot.data(), s.f, bad, false, true, double(s.f) / 60.0);
  }
  s.step(2, {true, false}, true, true);
  CHECK_EQ(s.r.stats().tail_frames, uint64_t(k.post() + 1));
  const ClipInfo* a = s.clip_of(0);
  const ClipInfo* b = s.clip_of(1);
  CHECK(a && b);
  if (a && b) {
    CHECK(!a->died && !b->died);
    CHECK_EQ(a->frames, b->frames);
    CHECK_EQ(a->end_at, b->end_at);
    CHECK_EQ(a->frames - 1 - a->end_at, k.post());
  }
}

TEST(sonan_survivors_without_a_decision_share_one_span_and_a_late_starter_trims_it) {
  Sim s;   // the word never rises: the old behaviour, recording to the round-end screen; two survivors, one starts late
  s.run(2, {true, true}, false, 600);
  UiRamSnapshot snap;   // slot 2 appears alive 100 frames before the end
  for (int i = 0; i < 100; ++i) {
    snap.valid = true;
    snap.n_players = 3;
    for (int j = 0; j < 3; ++j) {
      snap.slot[size_t(j)].valid = true;
      snap.slot[size_t(j)].alive = true;
      snap.slot[size_t(j)].x = int16_t(40 + 20 * j);
      snap.slot[size_t(j)].y = 100;
    }
    ++s.f;
    s.r.observe(s.top.data(), s.bot.data(), s.f, snap, false, true, double(s.f) / 60.0);
  }
  s.step(3, {true, true, true}, false, true);
  const ClipInfo* a = s.clip_of(0);
  const ClipInfo* b = s.clip_of(2);
  CHECK(a && b);
  if (a && b) {
    CHECK_EQ(a->frames, b->frames);       // one span for every survivor
    CHECK(a->frames < Knobs{}.cap());     // the late starter has fewer than 8 s: everyone is cut to it
    CHECK_EQ(a->end_at, -1);              // no decision seen: no round-ending mark
  }
}

TEST(sonan_memory_budget_per_player_and_for_eight) {
  Sim s;
  const Knobs k;
  CHECK_EQ(k.cap(), 239);
  CHECK_EQ(k.slot_bytes(), size_t(128 * 128 * 2));
  s.run(8, {true, true, true, true, true, true, true, true}, false, 30);
  CHECK_EQ(s.r.stats().bytes, size_t(8) * 239 * 128 * 128 * 2);   // 62,652,416 B = 59.75 MiB for 8 players, 7.47 MiB each
}

TEST(sonan_a_player_alive_again_after_the_decision_keeps_its_death_clip) {   // [SONAN-35 RV-3]
  Sim s;
  s.run(2, {true, true}, false, 600);
  s.run(2, {true, false}, false, 80);      // slot 1 dies; its +1 s is recorded and the clip frozen
  s.run(2, {true, false}, true, 10);       // the round is decided
  s.run(2, {true, true}, true, 120);       // slot 1 reads alive again (a respawn after the decision): not a thaw
  s.step(2, {true, true}, true, true);
  const ClipInfo* v = s.clip_of(1);
  const ClipInfo* w = s.clip_of(0);
  CHECK(v != nullptr && w != nullptr);
  if (v && w) {
    CHECK(v->died);
    CHECK(v->death_at >= 0);
    CHECK_EQ(v->frames - v->death_at, Knobs{}.post());
    CHECK(!w->died);
    CHECK_EQ(w->frames - 1 - w->end_at, Knobs{}.post());
  }
}
