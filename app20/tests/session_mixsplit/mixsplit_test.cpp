// app20/tests/session_mixsplit/mixsplit_test.cpp -- [3.5 SES-AYRI-1] the music / effects split of the core's mixer
// (wp2/patches/0006-spu-music-effects-gain.patch) on a REAL melonDS SPU with SYNTHETIC data only: square / ramp PCM16
// samples written into main RAM, and a synthetic ARM7 sound-driver work area (channel records, players, tracks) written
// into ARM7 WRAM with the layout the classifier reads. No ROM, no BIOS file (FreeBIOS), no driver code runs.
//
// Checked:
//   * unity: the split path forced on at 100 / 100 gives the stock output sample for sample (loud mixes that clip included);
//   * 0 % music = the stock output of the effect channels alone, 0 % effects = that of the music channels alone (bit exact);
//   * the combine step: exact at unity, linear (floor) below it, never amplifies;
//   * the sticky owner: a release tail (record's callback cleared, same note) keeps its player's decision; a restart with a
//     new source address and no owner goes to the effects (ambiguous);
//   * no work area: every channel passes at full volume (0 % music changes nothing);
//   * a lost work area (layout gone) is seen and the channels pass again;
//   * the emulated state never sees the gains: the sound capture unit's RAM writes and the whole savestate are byte-identical;
//   * audio_gain.h's priority-list parser.
// Run: session_mixsplit_test (exit 0 = PASS).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "NDS.h"
#include "SPU.h"
#include "Savestate.h"
#include "session/audio_gain.h"

using namespace melonDS;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                \
  do {                                                                          \
    if (!(c)) {                                                                 \
      ++g_fail;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
    }                                                                           \
  } while (0)

// the driver work area layout (as in the patch)
constexpr u32 kChStride = 84, kPlStride = 36, kTrStride = 64;
constexpr u32 kPlBase = 16 * kChStride, kTrBase = kPlBase + 16 * kPlStride;
constexpr u32 kWA = 0x2400;   // offset in ARM7 WRAM (any 4-aligned place)
constexpr u32 kA7 = 0x03800000;

constexpr u32 kSampleBase = 0x02100000;   // the synthetic PCM16 samples in main RAM
constexpr u32 kSampleWords = 256;         // 512 samples per source
constexpr u32 kCaptureDst = 0x02200000;

struct Chan {
  int n;          // hardware channel
  int player;     // owning player (-1: none)
  int src;        // which synthetic source (0..7)
  int vol = 100;  // 0..127
  int pan = 64;
};

class Rig {
 public:
  std::unique_ptr<NDS> nds;
  bool area = true;

  Rig() {
    NDSArgs a;
    a.JIT = std::nullopt;
    nds = std::make_unique<NDS>(std::move(a));
    nds->Reset();
    std::memset(nds->ARM7WRAM, 0, nds->ARM7WRAMSize);
    // 8 sources: different square / ramp waves
    for (u32 s = 0; s < 8; ++s)
      for (u32 i = 0; i < kSampleWords * 2; ++i) {
        const s16 v = (s & 1) ? s16(((i * (37 + s * 11)) & 0x3FF) * 24 - 12000) : s16(((i / (3 + s)) & 1) ? 9000 + 800 * s : -9000 - 600 * s);
        std::memcpy(nds->MainRAM + ((kSampleBase - 0x02000000) + s * kSampleWords * 4 + i * 2), &v, 2);
      }
    nds->SPU.SetPowerCnt(1);
    nds->SPU.Write32(0x04000504, 0x200);
    nds->SPU.Write32(0x04000500, 0x807F);   // enable, master volume 127
  }
  u8* wa() { return nds->ARM7WRAM + kWA; }
  void build_area(const std::vector<std::pair<int, int>>& players /* (player, prio) */) {
    for (u32 k = 0; k < 16; ++k) {
      u8* r = wa() + k * kChStride;
      r[0] = u8(k);
      r[1] = 0;
    }
    for (auto [p, prio] : players) {
      u8* pl = wa() + kPlBase + u32(p) * kPlStride;
      pl[0] = 1;   // active
      pl[4] = u8(prio);
      std::memset(pl + 8, 0xFF, 16);
      pl[8] = u8(p);   // player p owns track p
      wa()[kTrBase + u32(p) * kTrStride] = 1;   // the track is active
    }
  }
  // the driver record of channel n: owned by `player`'s track (callback data -> track), or X (active, callback cleared)
  void own(int n, int player) {
    u8* r = wa() + u32(n) * kChStride;
    r[3] = 1;
    const u32 cbd = player >= 0 ? kA7 + kWA + kTrBase + u32(player) * kTrStride : 0;
    std::memcpy(r + 76, &cbd, 4);
  }
  void release(int n) { wa()[u32(n) * kChStride + 3] = 0; }   // record inactive (class D while the hardware plays)
  void start(const Chan& c) {
    const u32 base = 0x04000400 + 0x10 * u32(c.n);
    nds->SPU.Write32(base + 4, kSampleBase + u32(c.src) * kSampleWords * 4);
    nds->SPU.Write32(base + 8, 0xFE00u);   // timer reload; loop start 0
    nds->SPU.Write32(base + 0xC, kSampleWords);
    nds->SPU.Write32(base, 0x80000000u | (1u << 29) | (1u << 27) | (u32(c.pan) << 16) | u32(c.vol));   // start, PCM16, loop
  }
  void stop(int n) { nds->SPU.Write32(0x04000400 + 0x10 * u32(n), 0); }
  // `n` mixer samples; the output collected
  void run(int n, std::vector<s16>& out) {
    std::vector<s16> buf(2048);
    for (int i = 0; i < n; ++i) {
      nds->SPU.Mix(1024);
      if ((i & 63) == 63) {
        for (;;) {
          const int got = nds->SPU.ReadOutput(buf.data(), 1024);
          if (got <= 0) break;
          out.insert(out.end(), buf.begin(), buf.begin() + got * 2);
        }
      }
    }
  }
};

// a scene: music player 0 (prio 64) on channels 0, 4; effect player 1 (prio 96) on 2, 5; effect player 2 (prio 98) on 9;
// channel 7 plays without any record (class D, never owned: ambiguous -> effect)
struct Scene {
  std::vector<Chan> music{{0, 0, 0, 110, 20}, {4, 0, 1, 90, 100}};
  std::vector<Chan> effects{{2, 1, 2, 120, 64}, {5, 1, 3, 70, 10}, {9, 2, 4, 127, 127}};
  std::vector<Chan> loose{{7, -1, 5, 60, 64}};
};

void setup(Rig& r, const Scene& sc, bool with_music, bool with_effects, bool with_loose = true) {
  r.build_area({{0, 64}, {1, 96}, {2, 98}});
  for (const Chan& c : sc.music) r.own(c.n, c.player);
  for (const Chan& c : sc.effects) r.own(c.n, c.player);
  if (with_music)
    for (const Chan& c : sc.music) r.start(c);
  if (with_effects)
    for (const Chan& c : sc.effects) r.start(c);
  if (with_loose)
    for (const Chan& c : sc.loose) r.start(c);
}

void configure(Rig& r, u32 gm, u32 ge, bool forced) {
  const u8 prio[] = {64};
  r.nds->SPU.SetMixMusicPriorities(prio, 1);
  r.nds->SPU.SetMixSplitForced(forced);
  r.nds->SPU.SetMixGains(gm, ge);
}

size_t first_diff(const std::vector<s16>& a, const std::vector<s16>& b) {
  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i)
    if (a[i] != b[i]) return i;
  return a.size() == b.size() ? size_t(-1) : n;
}

double rms(const std::vector<s16>& v) {
  double s = 0;
  for (s16 x : v) s += double(x) * x;
  return v.empty() ? 0 : std::sqrt(s / double(v.size()));
}

constexpr int kN = 20000;   // mixer samples per run (~0.6 s)
constexpr u32 U = SPU::MixGainUnity;

void test_combine() {
  // exact at unity, for every sign mix and the extremes the mixer can produce (16 channels x 2^19)
  const s32 vals[] = {0, 1, -1, 7, -7, 12345, -12345, 1 << 22, -(1 << 22), (1 << 23) - 1, -(1 << 23), 98765, -54321};
  for (s32 m : vals)
    for (s32 e : vals)
      for (s32 p : vals) CHECK(SPU::MixSplitCombine(m, e, p, U, U) == m + e + p);
  // linear: one class at gain g is floor(x * g / 32768) (s64 arithmetic shift = floor), the others untouched
  for (s32 m : vals)
    for (u32 g : {0u, 1u, 8192u, 16384u, 32767u}) {
      const s64 want = (s64(m) * g) >> 15;
      CHECK(SPU::MixSplitCombine(m, 0, 0, g, U) == want);
      CHECK(SPU::MixSplitCombine(0, m, 0, U, g) == want);
      CHECK(SPU::MixSplitCombine(0, 0, m, g, g) == m);   // PASS never scales
      CHECK(std::abs(SPU::MixSplitCombine(m, 0, 0, g, U)) <= std::abs(m));   // never amplifies
    }
  CHECK(SPU::MixSplitCombine(1000, -1000, 5, 0, U) == -995);
  CHECK(SPU::MixSplitCombine(1000, -1000, 5, U, 0) == 1005);
}

void test_unity_bit_exact() {
  Scene sc;
  for (int loud = 0; loud < 2; ++loud) {
    if (loud) {   // a mix that clips: 12 channels at full volume
      sc.music.clear();
      sc.effects.clear();
      for (int n = 0; n < 12; ++n) (n % 2 ? sc.effects : sc.music).push_back(Chan{n, n % 2 ? 1 : 0, n % 8, 127, n * 10});
    }
    Rig a, b;
    setup(a, sc, true, true);
    setup(b, sc, true, true);
    configure(a, U, U, false);
    configure(b, U, U, true);
    CHECK(!a.nds->SPU.MixSplitActive());
    CHECK(b.nds->SPU.MixSplitActive());
    std::vector<s16> oa, ob;
    a.run(kN, oa);
    b.run(kN, ob);
    CHECK(oa.size() > 10000);
    CHECK(first_diff(oa, ob) == size_t(-1));
    int clipped = 0;
    for (s16 x : oa) clipped += (x == 32767 || x == -32768);
    if (loud) CHECK(clipped > 100);   // the loud case really clips
    const SPU::MixSplitStats& st = b.nds->SPU.GetMixSplitStats();
    CHECK(st.Region == 1 && st.Offset == kWA);
    CHECK(st.ChanSamples[SPU::MixDirectMusic] > 0);
    CHECK(st.ChanSamples[SPU::MixDirectEffect] > 0);
    std::printf("unity%s: %zu samples identical (clipped %d); direct music %llu effect %llu ambiguous %llu\n", loud ? " loud" : "",
                oa.size(), clipped, (unsigned long long)st.ChanSamples[SPU::MixDirectMusic],
                (unsigned long long)st.ChanSamples[SPU::MixDirectEffect], (unsigned long long)st.ChanSamples[SPU::MixAmbiguous]);
  }
}

void test_class_silence() {
  Scene sc;
  // music 0 % == only the effect channels (and the loose one: an effect) in the stock path
  {
    Rig a, ref;
    setup(a, sc, true, true);
    setup(ref, sc, false, true);
    configure(a, 0, U, false);
    configure(ref, U, U, false);
    std::vector<s16> oa, oref;
    a.run(kN, oa);
    ref.run(kN, oref);
    CHECK(first_diff(oa, oref) == size_t(-1));
    std::printf("music 0%%: %zu samples == effects alone (rms %.0f)\n", oa.size(), rms(oa));
  }
  // effects 0 % == only the music channels
  {
    Rig a, ref;
    setup(a, sc, true, true);
    setup(ref, sc, true, false, false);
    configure(a, U, 0, false);
    configure(ref, U, U, false);
    std::vector<s16> oa, oref;
    a.run(kN, oa);
    ref.run(kN, oref);
    CHECK(first_diff(oa, oref) == size_t(-1));
    std::printf("effects 0%%: %zu samples == music alone (rms %.0f)\n", oa.size(), rms(oa));
  }
  // both 0 %: silence (the bias is 0x200: the output is 0)
  {
    Rig a;
    setup(a, sc, true, true);
    configure(a, 0, 0, false);
    std::vector<s16> oa;
    a.run(kN, oa);
    CHECK(rms(oa) == 0.0);
  }
  // a middle value scales: music at 50 % (q15 8192) has less energy than at 100 %, more than at 0 %
  {
    Rig a, b;
    setup(a, sc, true, false, false);
    setup(b, sc, true, false, false);
    configure(a, blt2::session::volume_to_q15(50), U, false);
    configure(b, U, U, false);
    std::vector<s16> oa, ob;
    a.run(kN, oa);
    b.run(kN, ob);
    const double ra = rms(oa), rb = rms(ob);
    CHECK(ra > 0.2 * rb && ra < 0.3 * rb);   // 8192 / 32768 = 0.25 of the amplitude
    std::printf("music 50%%: rms %.0f of %.0f (%.3f)\n", ra, rb, ra / rb);
  }
}

void test_sticky_and_ambiguous() {
  // channel 0 belongs to the music player; then its record's callback is cleared (X: a released track's tail, the same
  // note goes on) and later the record goes inactive (D): it stays MUSIC -> silent at music 0 %.
  Rig a;
  a.build_area({{0, 64}, {1, 96}});
  a.own(0, 0);
  a.start(Chan{0, 0, 0, 120, 64});
  configure(a, 0, U, false);
  std::vector<s16> o1, o2, o3, o4;
  a.run(4000, o1);
  a.own(0, -1);   // X
  a.run(4000, o2);
  a.release(0);   // D
  a.run(4000, o3);
  CHECK(rms(o1) == 0.0 && rms(o2) == 0.0 && rms(o3) == 0.0);
  const SPU::MixSplitStats& st = a.nds->SPU.GetMixSplitStats();
  CHECK(st.ChanSamples[SPU::MixInheritedMusic] > 6000);
  // a new note from another source with no owner on that channel: ambiguous -> EFFECT (heard at music 0 %)
  a.stop(0);
  a.nds->SPU.Mix(1024);
  a.start(Chan{0, -1, 3, 120, 64});
  a.run(4000, o4);
  CHECK(rms(o4) > 1000.0);
  CHECK(st.ChanSamples[SPU::MixAmbiguous] > 3000);
  std::printf("sticky: inherited music %llu, ambiguous %llu\n", (unsigned long long)st.ChanSamples[SPU::MixInheritedMusic],
              (unsigned long long)st.ChanSamples[SPU::MixAmbiguous]);
  // the same channel re-keyed by the EFFECT player (restart, same source as before): decided again at once
  Rig b;
  b.build_area({{0, 64}, {1, 96}});
  b.own(0, 0);
  b.start(Chan{0, 0, 0, 120, 64});
  configure(b, 0, U, false);
  std::vector<s16> p1, p2;
  b.run(3000, p1);
  b.stop(0);
  b.nds->SPU.Mix(1024);
  b.own(0, 1);
  b.start(Chan{0, 1, 0, 120, 64});
  b.run(3000, p2);
  CHECK(rms(p1) == 0.0);
  // the first output block may still hold the stop's tail of the blip filter; after it the effect is heard
  CHECK(rms(std::vector<s16>(p2.begin() + std::min<size_t>(p2.size(), 256), p2.end())) > 1000.0);
}

void test_no_area_passes() {
  Scene sc;
  Rig a, ref;
  for (const Chan& c : sc.music) a.start(c), ref.start(c);
  for (const Chan& c : sc.effects) a.start(c), ref.start(c);
  configure(a, 0, 0, false);   // nothing is classified: every channel passes at full volume
  configure(ref, U, U, false);
  std::vector<s16> oa, oref;
  a.run(kN, oa);
  ref.run(kN, oref);
  CHECK(first_diff(oa, oref) == size_t(-1));
  const SPU::MixSplitStats& st = a.nds->SPU.GetMixSplitStats();
  CHECK(st.Region == -1);
  CHECK(st.ChanSamples[SPU::MixUnverified] > 0);
  CHECK(st.ChanSamples[SPU::MixDirectMusic] == 0);
  std::printf("no work area: %zu samples == stock; unverified %llu, scans %u\n", oa.size(),
              (unsigned long long)st.ChanSamples[SPU::MixUnverified], st.Scans);
  // a work area that appears later is found (verified on the next scan) and then used
  setup(a, sc, false, false, false);
  std::vector<s16> ob;
  a.run(3000, ob);
  CHECK(a.nds->SPU.GetMixSplitStats().Region == 1);
  std::vector<s16> oc;
  a.run(3000, oc);
  CHECK(rms(oc) == 0.0);   // both 0 %: silent once classified
  // the area is lost (overwritten): seen within 1024 samples, every channel passes again
  std::memset(a.wa(), 0x55, kChStride * 16);
  std::vector<s16> od, oe;
  a.run(2048, od);
  a.run(3000, oe);
  CHECK(a.nds->SPU.GetMixSplitStats().Losses == 1);
  CHECK(a.nds->SPU.GetMixSplitStats().Region == -1);
  CHECK(rms(oe) > 1000.0);
}

void test_emulated_state_untouched() {
  // the capture unit 0 records the (unscaled) left mix into main RAM; with music and effects at 0 % the RAM it writes and
  // the whole savestate are the same as in the stock path
  Scene sc;
  Rig a, ref;
  for (Rig* r : {&a, &ref}) {
    setup(*r, sc, true, true);
    r->nds->SPU.Write32(0x04000510, kCaptureDst);
    r->nds->SPU.Write32(0x04000514, 0x400);   // 4 KiB
    r->nds->SPU.Write32(0x04000400 + 0x10 * 1 + 8, 0xFE00u);   // capture 0 runs on channel 1's timer
    r->nds->SPU.Write32(0x04000508, 0x80);    // start, loop, from the mixer
  }
  configure(a, 0, 0, false);
  configure(ref, U, U, false);
  std::vector<s16> oa, oref;
  a.run(kN, oa);
  ref.run(kN, oref);
  CHECK(rms(oa) == 0.0);
  CHECK(rms(oref) > 1000.0);
  const u8* ca = a.nds->MainRAM + (kCaptureDst - 0x02000000);
  const u8* cr = ref.nds->MainRAM + (kCaptureDst - 0x02000000);
  bool nonzero = false;
  for (int i = 0; i < 0x1000; ++i) nonzero = nonzero || cr[i];
  CHECK(nonzero);
  CHECK(std::memcmp(ca, cr, 0x1000) == 0);
  CHECK(std::memcmp(a.nds->MainRAM, ref.nds->MainRAM, a.nds->MainRAMMask + 1) == 0);
  Savestate sa, sr;
  CHECK(a.nds->DoSavestate(&sa));
  CHECK(ref.nds->DoSavestate(&sr));
  CHECK(sa.Length() == sr.Length() && sa.Length() > 1000000);
  // the savestate sections must be byte-identical; the RTC section holds the host clock of the console's creation (two
  // consoles made a few ms apart differ there in the stock core too), so it is compared with a stock-vs-stock control
  auto diff_sections = [](const Savestate& x, const Savestate& y) {
    std::string out;
    const u8* a = static_cast<const u8*>(x.Buffer());
    const u8* b = static_cast<const u8*>(y.Buffer());
    for (u32 o = 0x10; o + 16 <= x.Length();) {
      u32 len;
      std::memcpy(&len, a + o + 4, 4);
      if (len < 16 || o + len > x.Length()) break;
      if (std::memcmp(a + o, b + o, len) != 0) out += std::string(reinterpret_cast<const char*>(a + o), 4) + " ";
      o += len;
    }
    return out;
  };
  const std::string d_split = diff_sections(sa, sr);
  Rig c1, c2;
  for (Rig* r : {&c1, &c2}) setup(*r, sc, true, true), configure(*r, U, U, false);
  std::vector<s16> t1, t2;
  c1.run(kN, t1);
  c2.run(kN, t2);
  Savestate s1, s2;
  CHECK(c1.nds->DoSavestate(&s1) && c2.nds->DoSavestate(&s2));
  const std::string d_ctrl = diff_sections(s1, s2);
  CHECK(d_split == d_ctrl);
  CHECK(d_split.find("SPU.") == std::string::npos);
  std::printf("savestate sections that differ: gains 0/0 vs stock [%s], stock vs stock control [%s]\n", d_split.c_str(), d_ctrl.c_str());
  std::printf("state: capture RAM equal (4 KiB, non-zero), main RAM equal, savestates equal (%u bytes)\n", sa.Length());
}

void test_toggle_back_to_stock() {
  // music 0 % for a while, then 100 / 100 (the stock path again): the blips' level is brought back to the stock output in one
  // step, so after the filter's tail the output is the stock one again (no lasting offset, no drift)
  Scene sc;
  Rig a, ref;
  setup(a, sc, true, true);
  setup(ref, sc, true, true);
  configure(a, 0, U, false);
  configure(ref, U, U, false);
  std::vector<s16> oa, oref;
  a.run(8000, oa);
  ref.run(8000, oref);
  CHECK(first_diff(oa, oref) != size_t(-1));
  a.nds->SPU.SetMixGains(U, U);
  CHECK(!a.nds->SPU.MixSplitActive());
  std::vector<s16> pa, pref;
  a.run(kN, pa);
  ref.run(kN, pref);
  double d2 = 0, r2 = 0;
  int maxd = 0;
  for (size_t i = pa.size() / 2; i < std::min(pa.size(), pref.size()); ++i) {
    const int d = int(pa[i]) - int(pref[i]);
    d2 += double(d) * d;
    r2 += double(pref[i]) * pref[i];
    maxd = std::max(maxd, std::abs(d));
  }
  CHECK(maxd <= 2);
  CHECK(d2 <= 1e-6 * r2);
  std::printf("toggle: after the switch back, max |diff| %d LSB in the second half (rms ratio %.2g)\n", maxd, std::sqrt(d2 / std::max(1.0, r2)));
}

void test_priority_list() {
  using blt2::session::mix_music_priorities;
  CHECK(mix_music_priorities(nullptr) == std::vector<uint8_t>{64});
  CHECK(mix_music_priorities("") == std::vector<uint8_t>{64});
  CHECK((mix_music_priorities("64, 70,80") == std::vector<uint8_t>{64, 70, 80}));
  CHECK((mix_music_priorities("x64;300,-1,99") == std::vector<uint8_t>{64, 99}));
}

}  // namespace

int main() {
  test_combine();
  test_unity_bit_exact();
  test_class_silence();
  test_sticky_and_ambiguous();
  test_no_area_passes();
  test_emulated_state_untouched();
  test_toggle_back_to_stock();
  test_priority_list();
  if (g_fail) {
    std::fprintf(stderr, "session_mixsplit: FAIL (%d)\n", g_fail);
    return 1;
  }
  std::printf("session_mixsplit: PASS\n");
  return 0;
}
