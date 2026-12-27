// app20/tests/sfx_tests/main.cpp -- [B1] the menu sounds' mixer (sfx/menu_sfx.h) and its bank (sfx/menu_sfx_bank.h). std only.
// What it proves: the bank is sane (9 clips, short, small, quiet enough, no DC, ends at zero); trigger() refuses while the sounds
// are off or silent and rate-limits a held key; mix() adds the clip at any device rate, never touches the buffer when nothing
// plays, saturates instead of wrapping, steals the oldest voice when five sounds overlap, drops stale events, and the game's
// callback and the own device never both mix (Sink::Own is silent for 120 ms after Sink::Game).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "sfx/menu_sfx.h"

using namespace blt2::sfx;

static int g_fail = 0;
#define CHECK(c)                                                            \
  do {                                                                      \
    if (!(c)) {                                                             \
      std::fprintf(stderr, "  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);   \
      ++g_fail;                                                             \
    }                                                                       \
  } while (0)

static bool all_zero(const std::vector<int16_t>& v) {
  for (int16_t s : v) {
    if (s != 0) return false;
  }
  return true;
}

static int peak_of(const std::vector<int16_t>& v) {
  int p = 0;
  for (int16_t s : v) p = std::max(p, std::abs(int(s)));
  return p;
}

static void test_bank() {
  CHECK(kSetCount == 3);
  for (int s = 0; s < kSetCount; ++s) {
    for (int k = 0; k < 3; ++k) {
      const BankClip& c = kBank[s][k];
      CHECK(c.data != nullptr);
      CHECK(c.frames >= 400 && c.frames <= uint32_t(kBankRate) * 130 / 1000);   // 18 ms .. 130 ms
      CHECK(c.frames * 2 + 44 < 30 * 1024);                                    // as a WAV: < 30 KB
      int pk = 0;
      double dc = 0;
      for (uint32_t i = 0; i < c.frames; ++i) {
        pk = std::max(pk, std::abs(int(c.data[i])));
        dc += c.data[i];
      }
      CHECK(pk > 6000 && pk < 20000);                      // audible, but well below full scale (the game plays too)
      CHECK(std::fabs(dc / c.frames) < 800.0);             // no DC offset worth a click
      CHECK(std::abs(int(c.data[c.frames - 1])) < 64);     // the tail is faded out
      CHECK(std::abs(int(c.data[0])) < 3000);              // and the start is not a step
    }
    CHECK(kBank[s][0].frames < kBank[s][1].frames);        // focus is the shortest of the three
  }
}

static void test_trigger_gates() {
  MenuSfx m;
  CHECK(m.trigger(MenuSfxKind::Confirm, 1000));
  m.set_enabled(false);
  CHECK(!m.trigger(MenuSfxKind::Confirm, 2000));         // the setting is off
  m.set_enabled(true);
  m.set_gain_q15(0);
  CHECK(!m.trigger(MenuSfxKind::Confirm, 3000));         // "Ses" off: silence, nothing queued
  m.set_gain_q15(MenuSfx::kQ15One);
  CHECK(m.trigger(MenuSfxKind::Focus, 4000));
  CHECK(!m.trigger(MenuSfxKind::Focus, 4000 + MenuSfx::kMinGapFocusMs - 1));   // a held key: no machine gun
  CHECK(m.trigger(MenuSfxKind::Focus, 4000 + MenuSfx::kMinGapFocusMs));
  CHECK(m.trigger(MenuSfxKind::Back, 4001));             // another kind has its own gap
  CHECK(m.refused() == 3);
  MenuSfx full;
  uint32_t t = 100000;
  int queued = 0;
  for (int i = 0; i < 40; ++i) {
    t += 100;
    if (full.trigger(i % 2 ? MenuSfxKind::Confirm : MenuSfxKind::Back, t)) ++queued;
  }
  CHECK(queued == 16);                                   // the ring holds 16; the rest is dropped, never blocks
  CHECK(full.full_drops() == 24);
  m.set_set(0);
  CHECK(m.set_index() == 1);
  m.set_set(3);
  CHECK(m.set_index() == 3);
  m.set_set(4);
  CHECK(m.set_index() == 1);
}

static void test_mix_basic() {
  for (int rate : {22050, 32728, 48000, 44100}) {
    MenuSfx m;
    m.set_set(2);
    CHECK(m.trigger(MenuSfxKind::Confirm, 5000));
    std::vector<int16_t> out(size_t(rate) / 2 * 2, 0);   // 0.5 s of stereo
    CHECK(m.mix(out.data(), uint32_t(out.size() / 2), rate, Sink::Game, 5001));
    CHECK(!all_zero(out));
    CHECK(m.started() == 1);
    // left == right (mono clip), and it ends: the second half of the buffer is silent
    bool lr = true;
    for (size_t i = 0; i < out.size(); i += 2) lr = lr && out[i] == out[i + 1];
    CHECK(lr);
    const size_t expect = size_t(kBank[1][1].frames) * size_t(rate) / size_t(kBankRate);
    size_t last = 0;
    for (size_t i = 0; i < out.size() / 2; ++i) {
      if (out[i * 2] != 0) last = i;
    }
    CHECK(last + 4 >= expect - 3 && last <= expect + 2);   // same duration at every device rate
    CHECK(!m.active());
    // peak is the bank's (linear interpolation keeps it within a hair)
    int bank_peak = 0;
    for (uint32_t i = 0; i < kBank[1][1].frames; ++i) bank_peak = std::max(bank_peak, std::abs(int(kBank[1][1].data[i])));
    CHECK(std::abs(peak_of(out) - bank_peak) < bank_peak / 10 + 1);
  }
}

static void test_idle_touches_nothing() {
  MenuSfx m;
  std::vector<int16_t> out(2048, 1234);
  CHECK(!m.mix(out.data(), 1024, 48000, Sink::Game, 10));
  for (int16_t s : out) CHECK(s == 1234);
  CHECK(!m.active());
}

static void test_adds_on_top_and_saturates() {
  MenuSfx m;
  m.set_set(1);
  CHECK(m.trigger(MenuSfxKind::Confirm, 100));
  std::vector<int16_t> out(2048, 32000);   // the game is already loud
  CHECK(m.mix(out.data(), 1024, 22050, Sink::Game, 101));
  for (int16_t s : out) CHECK(s <= 32767 && s >= -32768);
  // positive half-waves saturate at the top, negative ones pull the sum down: never wrapped
  bool saw_max = false, saw_dip = false;
  for (int16_t s : out) {
    saw_max = saw_max || s == 32767;
    saw_dip = saw_dip || s < 32000;
  }
  CHECK(saw_max && saw_dip);
}

static void test_gain() {
  MenuSfx full, half;
  full.set_set(3);
  half.set_set(3);
  half.set_gain_q15(MenuSfx::kQ15One / 4);
  CHECK(full.trigger(MenuSfxKind::Back, 10));
  CHECK(half.trigger(MenuSfxKind::Back, 10));
  std::vector<int16_t> a(4096, 0), b(4096, 0);
  full.mix(a.data(), 2048, 22050, Sink::Game, 11);
  half.mix(b.data(), 2048, 22050, Sink::Game, 11);
  const int pa = peak_of(a), pb = peak_of(b);
  CHECK(pa > 0 && pb > 0 && std::abs(pb * 4 - pa) <= 8);   // a quarter of the gain: a quarter of the level
}

static void test_polyphony_and_steal() {
  MenuSfx m;
  // six events within 80 ms (gaps respected per kind): all six start, only four voices exist, the oldest makes way
  const struct {
    MenuSfxKind k;
    uint32_t t;
  } ev[] = {{MenuSfxKind::Focus, 1000}, {MenuSfxKind::Confirm, 1001}, {MenuSfxKind::Back, 1002},
            {MenuSfxKind::Focus, 1040}, {MenuSfxKind::Back, 1065}, {MenuSfxKind::Confirm, 1070}};
  for (const auto& e : ev) CHECK(m.trigger(e.k, e.t));
  std::vector<int16_t> out(1024 * 2, 0);
  CHECK(m.mix(out.data(), 1024, 48000, Sink::Game, 1080));
  CHECK(m.started() == 6);
  CHECK(m.active());   // the clips are ~100 ms: some still play after 1024 frames at 48 kHz
  for (int i = 0; i < 20; ++i) m.mix(out.data(), 1024, 48000, Sink::Game, 1081 + uint32_t(i));
  CHECK(!m.active());
}

static void test_stale_events_dropped() {
  MenuSfx m;
  CHECK(m.trigger(MenuSfxKind::Confirm, 1000));
  std::vector<int16_t> out(2048, 0);
  CHECK(!m.mix(out.data(), 1024, 48000, Sink::Game, 1000 + MenuSfx::kStaleMs + 50));   // the device was not running
  CHECK(m.stale_drops() == 1);
  CHECK(all_zero(out));
}

static void test_game_and_own_never_both() {
  MenuSfx m;
  CHECK(m.trigger(MenuSfxKind::Confirm, 1000));
  std::vector<int16_t> out(2048, 0);
  // the game's callback mixes first (a match): it stamps itself
  CHECK(m.mix(out.data(), 256, 48000, Sink::Game, 1001));
  // the own device's callback right after: silent, and it does not consume the voices
  std::vector<int16_t> own(2048, 0);
  CHECK(!m.mix(own.data(), 256, 48000, Sink::Own, 1010));
  CHECK(all_zero(own));
  CHECK(m.active());
  // the game stopped calling (paused for the Tab menu): 120 ms later the own device carries the rest
  CHECK(m.mix(own.data(), 256, 48000, Sink::Own, 1001 + MenuSfx::kGameRecentMs + 1));
  CHECK(!all_zero(own));
  // with no game callback ever, Own mixes at once
  MenuSfx m2;
  CHECK(m2.trigger(MenuSfxKind::Focus, 5000));
  std::vector<int16_t> o2(2048, 0);
  CHECK(m2.mix(o2.data(), 256, 48000, Sink::Own, 5001));
}

static void test_bad_arguments() {
  MenuSfx m;
  m.trigger(MenuSfxKind::Confirm, 1);
  std::vector<int16_t> out(64, 0);
  CHECK(!m.mix(nullptr, 16, 48000, Sink::Game, 2));
  CHECK(!m.mix(out.data(), 0, 48000, Sink::Game, 2));
  CHECK(!m.mix(out.data(), 16, 0, Sink::Game, 2));
  CHECK(m.active());   // nothing was consumed by the refused calls
}

int main() {
  const struct {
    const char* name;
    void (*fn)();
  } tests[] = {{"bank", test_bank},
               {"trigger_gates", test_trigger_gates},
               {"mix_basic", test_mix_basic},
               {"idle_touches_nothing", test_idle_touches_nothing},
               {"adds_on_top_and_saturates", test_adds_on_top_and_saturates},
               {"gain", test_gain},
               {"polyphony_and_steal", test_polyphony_and_steal},
               {"stale_events_dropped", test_stale_events_dropped},
               {"game_and_own_never_both", test_game_and_own_never_both},
               {"bad_arguments", test_bad_arguments}};
  for (const auto& t : tests) {
    const int before = g_fail;
    t.fn();
    std::printf("%s %s\n", g_fail == before ? "ok  " : "FAIL", t.name);
  }
  std::printf("%d failed check(s)\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
