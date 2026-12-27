// app20/tests/app_tests/test_r_tekrar.cpp -- [3.7 R-TEKRAR] crafted replay files stay harmless in «Öne çıkan anlar»
// (docs/v37/R-TEKRAR.md): H-371 a ~5 KB TALK chunk of 2048 epochs no longer costs a 50 h scan per epoch (44 s in 3.6), the
// talk budget leaves honest marker lists as they were, and H-372 a stored primitive with seat -1 shifts nothing. Synthetic
// data only: every file is generated here (the P21 probe's shapes, docs/v36 big verification), no recording is read.
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "app/replay/highlight_list.h"
#include "app/replay/highlight_play.h"
#include "app/replay/highlights.h"
#include "app/replay/replay_format.h"
#include "app/replay/replay_io.h"
#include "app/replay/replay_seam.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::replay;
using namespace blt2::test;
namespace fs = std::filesystem;

namespace {

ReplayHeader crafted_hdr() {
  ReplayHeader h;
  h.app_version = "3.6.0";
  h.static_id = std::string(64, 'a');
  h.class_id = std::string(64, 'c');
  h.engine = "interp";
  h.channel = "test";
  h.room_kind = "lan";
  h.room_name = "Oda";
  h.players = {ReplayPlayer{0, "P1", 0}, ReplayPlayer{1, "P2", 1}};
  h.local_slots = {0};
  h.input_delay_L = 2;
  return h;
}

// a recording as a crafted one looks: a seed, 24 ticks of epoch 1, a round mark, the extra chunks given, an END
std::string write_crafted(const fs::path& dir, const std::string& name, const std::vector<std::pair<uint32_t, fmt::Bytes>>& extra) {
  fmt::Bytes f = fmt::encode_prefix(crafted_hdr());
  SeedPoint sp;
  sp.ds_epoch = 1, sp.next_n = 10, sp.frame = 100;
  const fmt::Bytes seed = fmt::encode_seed(sp, {SeedBlob{"melonds_state", fmt::Bytes(96, 0x5A)}, SeedBlob{"layerc_session", fmt::Bytes{'{', '}'}}});
  CHECK(fmt::encode_chunk(fmt::kSeed, seed.data(), seed.size(), 1, f));
  fmt::TickEncoder te;
  fmt::Bytes body;
  for (uint32_t k = 0; k < 24; ++k) {
    ReplayTick t;
    t.ds_epoch = 1, t.n = 10 + k, t.frame = 100 + k, t.recv_bitmap = 0x03, t.data_len = 4;
    t.data.assign(8, uint8_t(k));
    te.add(t, body);
  }
  const fmt::Bytes ticks = fmt::tick_payload(te.count(), body);
  CHECK(fmt::encode_chunk(fmt::kTick, ticks.data(), ticks.size(), 1, f));
  const fmt::Bytes marks = fmt::encode_marks({{1, 10, MarkKind::RoundStart, 0}});
  CHECK(fmt::encode_chunk(fmt::kMark, marks.data(), marks.size(), 1, f));
  for (const auto& c : extra) CHECK(fmt::encode_chunk(c.first, c.second.data(), c.second.size(), 19, f));
  ReplayEnd e;
  e.ticks = 24, e.frames = 23, e.duration_ms = fmt::duration_ms_for_frames(23), e.rounds = 1, e.clean = true;
  const fmt::Bytes end = fmt::encode_end(e);
  CHECK(fmt::encode_chunk(fmt::kEnd, end.data(), end.size(), 1, f));
  const std::string path = (dir / name).u8string();
  write_file(path, std::string(f.begin(), f.end()));
  return path;
}

// the P21-1 shape: per epoch two markers 10.7 M sets (~50 h) apart, every seat talking
std::vector<TalkMark> crafted_talk(uint32_t epochs) {
  std::vector<TalkMark> v;
  for (uint32_t e = 0; e < epochs; ++e) {
    v.push_back(TalkMark{2 + e, 0, 0xFF});
    v.push_back(TalkMark{2 + e, 10700000u, 0xFF});
  }
  return v;
}

double ms_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

TEST(r_tekrar_crafted_talk_file_opens_without_the_long_scan) {
  // H-371: one TALK chunk of 2048 epochs (4096 markers, the chunk's cap), ~5 KB on disk. 3.6 scanned ~50 h of sets per
  // epoch at open (44 s in Release on the app thread); the shared budget is spent by the first two epochs.
  Scratch sc("r_tekrar_talk");
  const fmt::Bytes raw = fmt::encode_talk(crafted_talk(2048));
  const std::string path = write_crafted(sc.dir, "talk.blt2rep", {{fmt::kTalk, raw}});
  CHECK(fs::file_size(path) < 8192);
  ReaderSource src;
  std::string err;
  CHECK(src.open(path, &err));
  CHECK_EQ(src.talk().size(), size_t(4096));
  const auto t0 = std::chrono::steady_clock::now();
  hl::Playback pb;
  pb.open_device(src);
  const double ms = ms_since(t0);
  CHECK(pb.on());
  // generous for Debug / sanitizer / VM builds (one 50 h scan); 3.6 needed 2048 of them
  CHECK(ms < 10000.0);
  // the peaks: the first epoch takes ~10.7 M sets of the 10.8 M budget, the second the rest; the other 2046 give none
  const std::vector<TalkMark> marks = crafted_talk(2048);
  const auto peaks = hl::talk_peaks(marks, {1, 33});
  CHECK(!peaks.empty() && peaks.size() <= 2);
  for (const hl::TalkPeak& p : peaks) CHECK(p.peak.epoch == 2u || p.peak.epoch == 3u);
}

TEST(r_tekrar_talk_budget_leaves_honest_lists_as_they_were) {
  // an evening of several epochs (a rejoin starts a new epoch) with steady chatter and talk peaks: the peaks of the whole
  // list are those of each epoch alone, in order (no epoch is cut: the budget is far away)
  std::vector<std::vector<TalkMark>> epochs;
  for (uint32_t e = 1; e <= 4; ++e) {
    std::vector<TalkMark> v;
    for (int c = 0; c < 60; ++c) {   // 60 cycles of 40 s per epoch (40 min)
      const double b = 40.0 * c;
      const std::vector<std::pair<double, uint8_t>> script = {{0, 0x02}, {2, 0}, {8, 0x05}, {13, 0}, {20, 0x01}, {21.5, 0}, {26, uint8_t(0x07 << (e % 3))}, {30, 0}};
      for (const auto& s : script) v.push_back({e, hl::sets_of(b + s.first + 1.0), s.second});
    }
    epochs.push_back(v);
  }
  std::vector<TalkMark> all;
  std::vector<hl::TalkPeak> each;
  const hl::Key end{4, hl::sets_of(60 * 40.0 + 5.0)};
  for (const auto& v : epochs) {
    all.insert(all.end(), v.begin(), v.end());
    const auto p = hl::talk_peaks(v, end);
    each.insert(each.end(), p.begin(), p.end());
  }
  const auto whole = hl::talk_peaks(all, end);
  CHECK(whole.size() >= 4 * 60);
  CHECK_EQ(whole.size(), each.size());
  for (size_t i = 0; i < whole.size() && i < each.size(); ++i) {
    CHECK(whole[i].rise.epoch == each[i].rise.epoch && whole[i].rise.n == each[i].rise.n);
    CHECK(whole[i].peak.n == each[i].peak.n && whole[i].fall.n == each[i].fall.n);
    CHECK(whole[i].density == each[i].density && whole[i].max_at_once == each[i].max_at_once && whole[i].seats == each[i].seats);
  }
  // and the ranking on top of them is the same as well
  const auto ra = hl::rank({}, whole, {}), rb = hl::rank({}, each, {});
  CHECK_EQ(hl::to_text({}, whole, ra), hl::to_text({}, each, rb));
}

TEST(r_tekrar_talk_budget_is_shared_by_the_epochs) {
  // two epochs of 30 h talking each: the second is scanned only up to the 50 h shared budget (3.6: 30 h each)
  const uint32_t l = 30u * 3600u * 60u;
  const std::vector<TalkMark> marks = {{1, 0, 0xFF}, {1, l, 0x00}, {2, 0, 0x03}, {2, l, 0x00}};
  const auto peaks = hl::talk_peaks(marks, {2, l + 10});
  CHECK_EQ(peaks.size(), size_t(2));
  if (peaks.size() == 2) {
    CHECK_EQ(peaks[0].fall.epoch, 1u);
    CHECK_EQ(peaks[0].fall.n, l + 1);   // the whole first epoch
    CHECK_EQ(peaks[1].fall.epoch, 2u);
    CHECK_EQ(peaks[1].fall.n, hl::kTalkSetsMax - (l + 1));   // what the first one left
  }
}

TEST(r_tekrar_seat_minus_one_from_a_file_shifts_nothing) {
  // H-372: decode_hlev takes seat / other -1..7; a crafted rev-6 file whose death, steal and goal say seat -1 and whose
  // kills name victim -1. Those deaths, steals and goals are left out, a victim -1 adds no seat bit (3.6: 1u << -1).
  Scratch sc("r_tekrar_hlev");
  const std::vector<HlPrim> v = {
      HlPrim{1, 1, 12, -1, -1},   // death of seat -1
      HlPrim{1, 1, 13, 2, -1},    // death of seat 2
      HlPrim{0, 1, 14, 3, -1},    // seat 3 kills victim -1
      HlPrim{0, 1, 15, 3, -1},    // and again: a multi-kill of seat 3
      HlPrim{4, 1, 16, -1, -1},   // a key steal of seat -1
      HlPrim{5, 1, 17, -1, -1},   // a goal of seat -1
  };
  std::vector<HlPrim> back;
  const fmt::Bytes raw = fmt::encode_hlev(v);
  CHECK(fmt::decode_hlev(raw.data(), raw.size(), &back));   // the reader still takes the chunk (the format is unchanged)
  const std::string path = write_crafted(sc.dir, "hlev.blt2rep", {{fmt::kHlev, raw}});
  ReaderSource src;
  std::string err;
  CHECK(src.open(path, &err));
  CHECK(src.highlights_complete());
  CHECK_EQ(src.highlights().size(), v.size());
  hl::Playback pb;
  pb.open_device(src);
  CHECK(pb.on() && pb.complete());
  CHECK_EQ(pb.rows().size(), size_t(1));
  if (!pb.rows().empty()) CHECK_EQ(unsigned(pb.rows()[0].seats), 0x08u);   // seat 3 alone
  // the detector itself: one multi-kill (seat 3, two victims, no victim bit), no double death, no steal event
  std::vector<hl::PrimEv> prims;
  for (const HlPrim& s : back) prims.push_back(hl::from_stored(s));
  const auto ev = hl::detect(prims);
  CHECK_EQ(ev.size(), size_t(1));
  if (!ev.empty()) {
    CHECK(ev[0].kind == hl::Kind::MultiKill);
    CHECK_EQ(int(ev[0].seat), 3);
    CHECK_EQ(unsigned(ev[0].seats), 0x08u);
    CHECK_EQ(ev[0].count, 2);
  }
}
