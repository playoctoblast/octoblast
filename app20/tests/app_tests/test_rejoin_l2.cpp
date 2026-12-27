// [3.5 REJOIN-L2] the rebuild's own-record check (app20/session/spect_own_check.h, docs/v35/REJOIN-L2.md): aid 0's record
// that is exactly the relay's late-fill substitute of one of this seat's own recent records is not a divergence; every other
// difference still ends the view "diverged" (a different RNG word, a message, a substitute of nothing this seat sent, a
// source older than the relay's staleness cap). ROM-free: synthetic 32-byte records, both arrival orders, L = 1..9.
#include <cstdint>
#include <string>
#include <vector>

#include "session/spect_own_check.h"
#include "test_main.h"

using blt2::session::spect_rt::OwnRecordCheck;

namespace {

// a real host record of input i: the game's flag (bit 3 and bit 0 set, as measured), flag2, an RNG word and a TP block
// that change with i; a message in +0x10.. on every 4th input
std::vector<uint8_t> real_rec(uint64_t i) {
  std::vector<uint8_t> r(32, 0);
  for (size_t k = 0; k < 8; ++k) r[k] = uint8_t(i * 7u + k);   // TP block
  r[8] = uint8_t(i & 0xFF);                                      // keys (not compared)
  r[10] = 0x09;
  r[11] = uint8_t(i >> 3);
  r[12] = uint8_t(0xA8 + i);
  r[13] = 0xD3;
  if (i % 4 == 0)
    for (size_t k = 16; k < 32; ++k) r[k] = uint8_t(i + k);
  return r;
}

// the relay's late-fill substitute (dsseq_late.rs late_substitute): the newest real record's TP block, keys and flag2,
// flag 0x08 | its bit 0, the RNG word `seed` (a real record's of the same set), no message (bytes 0x10.. zero)
std::vector<uint8_t> substitute(const std::vector<uint8_t>& newest, const std::vector<uint8_t>& seed) {
  std::vector<uint8_t> r(32, 0);
  for (size_t k = 0; k < 10; ++k) r[k] = newest[k];
  r[10] = uint8_t(0x08 | (newest[10] & 0x01));
  r[11] = newest[11];
  for (size_t k = 12; k < 16; ++k) r[k] = seed[k];
  return r;
}
std::vector<uint8_t> sub_of(uint64_t i, uint64_t newest) { return substitute(real_rec(newest), real_rec(i)); }

// one rebuild at room delay L: the stream's set L + i carries aid 0's record of input i (`stream(i)`); this seat pushes
// its own (real) record of input i. own_first: the own record comes before the set (else the set is handed first, as the
// rebuild hands up to 4 sets ahead).
template <class F>
OwnRecordCheck run(uint32_t L, uint64_t inputs, bool own_first, F stream) {
  OwnRecordCheck c(L);
  for (uint64_t i = 0; i < inputs; ++i) {
    if (own_first) {
      c.own(i, real_rec(i), false);
      c.host(i, stream(i));
    } else {
      c.host(i, stream(i));
      c.own(i, real_rec(i), false);
    }
    c.trim(i + 1);
  }
  for (uint64_t i = inputs; i < inputs + 10; ++i) c.own(i, real_rec(i), false);   // the verdicts that wait for newer inputs
  return c;
}

}  // namespace

TEST(rejoin_l2_substitute_not_compared_any_l) {
  for (uint32_t L = 1; L <= 9; ++L) {
    for (int order = 0; order < 2; ++order) {
      // a record with a message (input 124) substituted from input 123, a run of 5 substitutes from
      // input 299 (the relay's newest), one from input 400 that reached the relay before input 399 (reordered), one from an
      // input 60 back (the staleness cap)
      OwnRecordCheck c = run(L, 600, order == 0, [&](uint64_t i) {
        if (i == 124) return sub_of(124, 123);
        if (i >= 300 && i < 305) return sub_of(i, 299);
        if (i == 399) return sub_of(399, 400);
        if (i == 500) return sub_of(500, 440);
        return real_rec(i);
      });
      CHECK(c.bad().empty());
      // 5 differ under the comparison (+0x0A bits 1-2, +0x0B..): inputs 124, 300, 304 (message / flag2), 399 (flag2), 500
      // (message); the substitutes of 301-303 equal this seat's own records there (the TP block is not compared)
      CHECK_EQ(c.relay_skipped(), uint64_t(5));
      CHECK_EQ(c.checks(), uint64_t(600) - blt2::session::spect_rt::kCheckFrom);   // every input from the start window on
      CHECK_EQ(c.waiting(), size_t(0));
    }
  }
}

TEST(rejoin_l2_real_difference_still_diverges_any_l) {
  for (uint32_t L = 1; L <= 9; ++L) {
    for (int order = 0; order < 2; ++order) {
      // a real record (no bit 3) that differs from this seat's own: the rebuild is not the host's game
      OwnRecordCheck c = run(L, 200, order == 0, [&](uint64_t i) {
        std::vector<uint8_t> r = real_rec(i);
        if (i == 177) r[20] ^= 0x01;
        return r;
      });
      const std::string want = "this seat's record of input 177 is not the host's (set " + std::to_string(177 + L) + ")";
      CHECK_EQ(c.bad(), want);
    }
  }
}

TEST(rejoin_l2_almost_substitutes_diverge) {
  // a record that is NOT exactly a substitute of this seat's own recent records is a divergence: another RNG word, a
  // message, bit 3 clear, another TP block, flag2 off, a source older than 60 inputs, a source more than 8 inputs ahead
  // (input 200 carries a message, so the true substitute of input 199 differs from this seat's record there)
  struct Case {
    const char* what;
    std::vector<uint8_t> (*make)(uint64_t i);
  };
  const Case cases[] = {
      {"rng", [](uint64_t i) { auto s = sub_of(i, i - 1); s[13] ^= 1; return s; }},
      {"message", [](uint64_t i) { auto s = sub_of(i, i - 1); s[20] = 1; return s; }},
      {"bit3", [](uint64_t i) { auto s = sub_of(i, i - 1); s[10] &= 0xF7; return s; }},
      {"tp", [](uint64_t i) { auto s = sub_of(i, i - 1); s[3] ^= 0x40; return s; }},
      {"flag2", [](uint64_t i) { auto s = sub_of(i, i - 1); s[11] ^= 0x01; return s; }},
      {"stale", [](uint64_t i) { return sub_of(i, i - 61); }},
      {"ahead", [](uint64_t i) { return sub_of(i, i + 9); }},
  };
  for (const Case& k : cases) {
    for (uint32_t L = 1; L <= 9; ++L) {
      for (int order = 0; order < 2; ++order) {
        OwnRecordCheck c = run(L, 300, order == 0, [&](uint64_t i) { return i == 200 ? k.make(i) : real_rec(i); });
        CHECK_EQ(c.bad(), "this seat's record of input 200 is not the host's (set " + std::to_string(200 + L) + ")");
      }
    }
  }
}

TEST(rejoin_l2_flag_bits_compared_as_before) {
  // bits 1 / 2 of the flag (message, barrier) are compared; bit 0 and the keys are not (unchanged since SEY-8)
  OwnRecordCheck a(2);
  std::vector<uint8_t> h = real_rec(205);
  h[10] = 0x00;   // bit 0 differs only
  h[8] ^= 0xFF;   // keys differ only
  a.own(205, real_rec(205), false);
  a.host(205, h);
  CHECK(a.bad().empty());
  OwnRecordCheck b(2);
  std::vector<uint8_t> h2 = real_rec(205);
  h2[10] |= 0x04;   // the barrier bit
  b.own(205, real_rec(205), false);
  b.host(205, h2);
  CHECK(b.bad().empty());   // the verdict waits for the next 8 own records (a substitute source ahead)
  for (uint64_t i = 206; i <= 213; ++i) b.own(i, real_rec(i), false);
  CHECK(!b.bad().empty());
}

TEST(rejoin_l2_view_skip_unchanged) {
  // REJOIN-1 route A: records pushed under the returning child's view are not compared, in both orders
  OwnRecordCheck c(4);
  std::vector<uint8_t> other = real_rec(9);
  other[20] ^= 0x55;
  c.own(9, real_rec(9), true);
  c.host(9, other);
  c.host(10, other);
  c.own(10, real_rec(10), true);   // the set first: kept pending, then the view push drops it
  CHECK(c.bad().empty());
  CHECK_EQ(c.view_skipped(), uint64_t(2));
  CHECK_EQ(c.checks(), uint64_t(0));
}

TEST(rejoin_l2_start_window_then_strict) {
  // the measured start: the host's record of input 2 with RNG word 0, this seat's with the game's RNG (and any other start
  // difference): not compared before input kCheckFrom; from there every record is, a later RNG word of 0 included
  using blt2::session::spect_rt::kCheckFrom;
  for (uint32_t L = 1; L <= 9; ++L) {
    for (int order = 0; order < 2; ++order) {
      OwnRecordCheck c = run(L, 400, order == 0, [&](uint64_t i) {
        std::vector<uint8_t> r = real_rec(i);
        if (i == 2) r[12] = r[13] = r[14] = r[15] = 0;
        if (i == 60) r[20] ^= 0x10;
        if (i == kCheckFrom + 30) r[12] = r[13] = r[14] = r[15] = 0;
        return r;
      });
      CHECK_EQ(c.cold_skipped(), kCheckFrom);
      CHECK_EQ(c.bad(), "this seat's record of input " + std::to_string(kCheckFrom + 30) + " is not the host's (set " +
                            std::to_string(kCheckFrom + 30 + L) + ")");
      OwnRecordCheck d = run(L, 400, order == 0, [&](uint64_t i) {
        std::vector<uint8_t> r = real_rec(i);
        if (i == 2) r[12] = r[13] = r[14] = r[15] = 0;
        return r;
      });
      CHECK(d.bad().empty());
      CHECK_EQ(d.checks(), uint64_t(400) - kCheckFrom);
    }
  }
}

// [3.6 C-DOKUNMA] the relay now also fills a late host whose newest record TOUCHES (owner decision P5, H-155): the
// substitute repeats that record's TP block (stylus down at x, y; +0x04 touch 1, +0x06 validity 0) with flag 0x08 | bit 0.
// The rebuild's check needs no change (is_substitute_of never asked for an idle record): a run of touching substitutes,
// from a held stylus and from a drag, is not a divergence; a touching record that is not such a substitute still is.
TEST(cdokunma_touching_substitutes_not_compared) {
  auto touch_rec = [](uint64_t i, bool drag) {
    std::vector<uint8_t> r = real_rec(i);
    const uint16_t x = drag ? uint16_t(20 + i % 200) : 128, y = drag ? uint16_t(30 + i % 150) : 96;
    const uint8_t tp[8] = {uint8_t(x), uint8_t(x >> 8), uint8_t(y), uint8_t(y >> 8), 1, 0, 0, 0};
    for (size_t k = 0; k < 8; ++k) r[k] = tp[k];
    r[10] = 0x09;
    return r;
  };
  for (int drag = 0; drag < 2; ++drag) {
    for (uint32_t L = 1; L <= 9; ++L) {
      OwnRecordCheck c(L);
      uint64_t want_skipped = 0;
      for (uint64_t i = 0; i < 400; ++i) {
        std::vector<uint8_t> own = touch_rec(i, drag != 0);
        std::vector<uint8_t> host = own;
        // inputs 200..219 late at the relay: filled from the newest touching record received (input 199)
        if (i >= 200 && i < 220) {
          host = substitute(touch_rec(199, drag != 0), own);
          std::vector<uint8_t> a = own, b = host;
          // differs under the comparison (flag2 / message) or not: count what the check must skip
          bool same = (a[10] & 0x06) == (b[10] & 0x06);
          for (size_t k = 11; same && k < 32; ++k) same = a[k] == b[k];
          if (!same) ++want_skipped;
        }
        c.own(i, own, false);
        c.host(i, host);
        c.trim(i + 1);
      }
      for (uint64_t i = 400; i < 410; ++i) c.own(i, touch_rec(i, drag != 0), false);
      CHECK(c.bad().empty());
      CHECK(want_skipped > 0);
      CHECK_EQ(c.relay_skipped(), want_skipped);
      CHECK_EQ(c.waiting(), size_t(0));
    }
  }
  // a touching record that is no substitute of this seat's records (a TP point it never sent) still diverges
  OwnRecordCheck c(5);
  for (uint64_t i = 0; i < 300; ++i) {
    std::vector<uint8_t> own = touch_rec(i, true), host = own;
    if (i == 250) {
      host = substitute(touch_rec(249, true), own);
      host[0] ^= 0x40;   // x moved: no own record has this point
      host[11] ^= 0x01;  // and it differs under the comparison
    }
    c.own(i, own, false);
    c.host(i, host);
    c.trim(i + 1);
  }
  for (uint64_t i = 300; i < 310; ++i) c.own(i, touch_rec(i, true), false);
  CHECK(!c.bad().empty());
}
