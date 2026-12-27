// app20/tests/app_tests/test_v22_replay_portable.cpp -- [v22-replay, PLAN §8.1 ruling 59] replays carry no seal: the
// source hands out every seed the file's CRCs accept, a "seal" blob of a V1 file (dev and test builds only) is dropped,
// a damaged seed is still refused by the Reader. The app-level check (a replay copied to another data folder plays) is
// in test_v22_replay_wire.cpp. All data is synthetic.
#include <fstream>
#include <iterator>

#include "app/replay/replay_format.h"
#include "app/replay/replay_io.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
namespace fs = std::filesystem;

namespace {

const std::string kSt(64, 'a'), kCl(64, 'c');

session::ReplaySet set_of(uint32_t n) {
  session::ReplaySet s;
  s.ds_epoch = 7;
  s.n = n;
  s.frame = 95 + n;
  s.recv_bitmap = 0x3;
  s.data_len = 4;
  s.data = {uint8_t(n), 1, 2, 3, uint8_t(n >> 8), 5, 6, 7};
  return s;
}

// a finished one-seed replay; `legacy_seal`: the seed also carries a 32-byte "seal" blob, as V1 builds wrote it
void write_replay(const std::string& path, bool legacy_seal) {
  replay::ReplayHeader h;
  h.room_name = "Oda";
  h.room_kind = "lan";
  replay::RecorderSink s(path, h);
  s.identity(kSt, kCl, "jit");
  session::ReplaySeedPoint at;
  at.ds_epoch = 7;
  at.next_n = 5;
  at.frame = 100;
  std::vector<session::ReplayBlob> b(3);
  b[0].tag = "melonds_state";
  b[0].bytes.assign(70000, 0x5A);
  b[0].bytes[123] = 7;
  b[1].tag = "layerc_session";
  const std::string lc = "blt2-layerc-session 1\nnext_n 5\ndl 12\n";
  b[1].bytes.assign(lc.begin(), lc.end());
  b[2].tag = "meta";
  const std::string meta = "blt2-replay-meta 1\nconsumed 5\n";
  b[2].bytes.assign(meta.begin(), meta.end());
  if (legacy_seal) b.push_back(session::ReplayBlob{"seal", std::vector<uint8_t>(32, 0xA5)});
  s.seed(at, std::move(b));
  for (uint32_t n = 5; n <= 30; ++n) s.set(set_of(n));
  s.finish(true);
}

// one byte of the first SEED chunk's payload flipped, the CRC left as it was (a damaged or hand-edited file)
bool damage_first_seed(const std::string& in_path, const std::string& out_path) {
  std::ifstream f(fs::u8path(in_path), std::ios::binary);
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  replay::ReplayHeader h;
  size_t off = 0;
  if (replay::fmt::decode_prefix(b.data(), b.size(), &h, &off) != replay::fmt::HeaderResult::Ok) return false;
  while (off + replay::fmt::kChunkHead <= b.size()) {
    const replay::fmt::ChunkHead ch = replay::fmt::decode_chunk_head(b.data() + off);
    const size_t end = off + replay::fmt::kChunkHead + ch.comp_len;
    if (end > b.size() || ch.comp_len == 0) return false;
    if (ch.fourcc == replay::fmt::kSeed) {
      b[off + replay::fmt::kChunkHead + ch.comp_len / 2] ^= 0x10;
      std::ofstream o(fs::u8path(out_path), std::ios::binary | std::ios::trunc);
      o.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
      return bool(o);
    }
    off = end;
  }
  return false;
}

void check_plays(const std::string& path) {
  std::string err;
  replay::ReaderSource src;
  CHECK(src.open(path, &err));
  std::vector<session::ReplayBlob> b;
  CHECK(src.load_seed(0, &b));
  CHECK(src.error().empty());
  CHECK_EQ(b.size(), size_t(3));
  bool no_seal = true;
  for (const auto& x : b) no_seal = no_seal && x.tag != "seal";
  CHECK(no_seal);
  if (b.size() == 3) CHECK(b[0].tag == "melonds_state" && b[0].bytes.size() == 70000 && b[0].bytes[123] == 7);
  session::ReplaySet s;
  uint32_t want = 5;
  bool order_ok = true;
  while (src.next(&s)) order_ok = order_ok && s.n == want++;
  CHECK(order_ok);
  CHECK_EQ(want, 31u);
  CHECK(src.load_seed(0, &b) && b.size() == 3);   // again (a later "Sonraki tur" or DataSharing session reads it afresh)
}

}  // namespace

TEST(v22_replay_portable_plays_without_a_key) {
  test::Scratch d("portable-plain");
  const std::string path = test::S(d.dir / "plain.blt2rep");
  write_replay(path, false);
  replay::Reader r;
  CHECK(r.open(path));
  std::vector<replay::SeedBlob> raw;
  CHECK(r.load_seed(0, &raw) && raw.size() == 3);   // nothing is added to a seed any more
  check_plays(path);
  // no key file is made anywhere (the store never creates seal.key since ruling 59)
  CHECK(!fs::exists(d.dir / "seal.key"));
}

TEST(v22_replay_portable_ignores_a_v1_seal_blob) {
  test::Scratch d("portable-v1");
  const std::string path = test::S(d.dir / "v1.blt2rep");
  write_replay(path, true);
  replay::Reader r;
  CHECK(r.open(path));
  std::vector<replay::SeedBlob> raw;
  CHECK(r.load_seed(0, &raw) && raw.size() == 4 && raw.back().tag == "seal");   // the file still carries it
  check_plays(path);                                                             // the source drops it
}

TEST(v22_replay_portable_refuses_a_damaged_seed) {
  test::Scratch d("portable-crc");
  const std::string good = test::S(d.dir / "good.blt2rep");
  const std::string bad = test::S(d.dir / "bad.blt2rep");
  write_replay(good, false);
  CHECK(damage_first_seed(good, bad));
  std::string err;
  replay::ReaderSource src;
  CHECK(!src.open(bad, &err));   // the CRC check stays: no seed before the damaged part
  CHECK(!err.empty());
}
