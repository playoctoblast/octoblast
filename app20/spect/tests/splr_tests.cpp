// app20/spect/tests/splr_tests.cpp -- tests of the C++ SPLR v1 decoder (SEY-6).
//
//   splr_tests vectors FILE   the 13 golden vectors (net/blt2-net/tests/golden/splr_v1_vectors.txt): every ENCODED
//                             (and SINGLE_BATCH) decodes to exactly the SET lines, SHA-256 equal; every truncation is
//                             refused; the batched vector also decodes batch by batch (its NOTE's byte offsets)
//   splr_tests strict         the refusal table (same inputs and errors as the Rust unit test strict_forms_are_refused)
//   splr_tests random N SEED  seeded mutation harness without libFuzzer: N mutated vectors and random buffers, never a
//                             crash (run it under ASan/UBSan), accepted outputs well formed
//   splr_tests cases FILE     differential: per line "C <count> <hex>" print "OK <sha256 of the decoded sets>" or
//                             "ERR <error>"; the Rust example splr_cases prints the same for the same file
//   splr_tests stream FILE    a stream file written by the Rust example splr_stream (records of the relay's batches):
//                             print "STREAM sets=<n> records=<r> sha256=<canonical hash>"
//
// Synthetic data only in git; stream files of real recordings stay in the build folder.
#include "spect/splr.h"
#include "voice/crypto.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace blt2::spect;

namespace {

int g_fail = 0;
#define CHECK(c, ...)                                   \
  do {                                                  \
    if (!(c)) {                                         \
      ++g_fail;                                         \
      std::fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
      std::fprintf(stderr, __VA_ARGS__);                \
      std::fprintf(stderr, "\n");                       \
    }                                                   \
  } while (0)

std::vector<uint8_t> unhex(const std::string& s, bool* ok) {
  std::vector<uint8_t> o;
  *ok = true;
  if (s == "-") return o;
  if (s.size() % 2) {
    *ok = false;
    return o;
  }
  for (size_t i = 0; i < s.size(); i += 2) {
    char* end = nullptr;
    const std::string b = s.substr(i, 2);
    const long v = std::strtol(b.c_str(), &end, 16);
    if (end != b.c_str() + 2) {
      *ok = false;
      return o;
    }
    o.push_back(static_cast<uint8_t>(v));
  }
  return o;
}

std::string hex(const uint8_t* b, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += d[b[i] >> 4];
    s += d[b[i] & 15];
  }
  return s;
}

void canonical(const SplrSet& s, blt2::voice::Sha256& h) {
  uint8_t hdr[12];
  for (int i = 0; i < 4; ++i) hdr[i] = static_cast<uint8_t>(s.epoch >> (8 * i));
  for (int i = 0; i < 4; ++i) hdr[4 + i] = static_cast<uint8_t>(s.n >> (8 * i));
  hdr[8] = static_cast<uint8_t>(s.bitmap);
  hdr[9] = static_cast<uint8_t>(s.bitmap >> 8);
  hdr[10] = static_cast<uint8_t>(s.data_len);
  hdr[11] = static_cast<uint8_t>(s.data_len >> 8);
  h.update(hdr, sizeof hdr);
  h.update(s.data.data(), s.size);
}

std::string sets_sha(const std::vector<SplrSet>& v) {
  blt2::voice::Sha256 h;
  for (const SplrSet& s : v) canonical(s, h);
  uint8_t d[32];
  h.final(d);
  return hex(d, 32);
}

struct Vec {
  std::string name, sha;
  size_t count = 0;
  struct S {
    uint32_t e, n;
    uint16_t b, l;
    std::vector<uint8_t> d;
  };
  std::vector<S> sets;
  std::vector<uint8_t> enc, single;
  std::string note;
  bool has_single = false;
};

bool read_vectors(const char* path, std::vector<Vec>& out) {
  std::ifstream f(path);
  if (!f) return false;
  std::string line;
  Vec cur;
  bool in = false;
  while (std::getline(f, line)) {
    bool ok = true;
    if (line.rfind("VECTOR ", 0) == 0) {
      cur = Vec();
      cur.name = line.substr(7);
      in = true;
    } else if (!in) {
      continue;
    } else if (line.rfind("NOTE ", 0) == 0) {
      cur.note = line.substr(5);
    } else if (line.rfind("SETS ", 0) == 0) {
      cur.count = std::strtoul(line.c_str() + 5, nullptr, 10);
    } else if (line.rfind("SHA256 ", 0) == 0) {
      cur.sha = line.substr(7);
    } else if (line.rfind("SET ", 0) == 0) {
      std::istringstream is(line.substr(4));
      Vec::S s;
      std::string bm, dh;
      unsigned long l;
      is >> s.e >> s.n >> bm >> l >> dh;
      s.b = static_cast<uint16_t>(std::strtoul(bm.c_str(), nullptr, 16));
      s.l = static_cast<uint16_t>(l);
      s.d = unhex(dh, &ok);
      cur.sets.push_back(s);
    } else if (line.rfind("ENCODED ", 0) == 0) {
      cur.enc = unhex(line.substr(8), &ok);
    } else if (line.rfind("SINGLE_BATCH ", 0) == 0) {
      cur.single = unhex(line.substr(13), &ok);
      cur.has_single = true;
    } else if (line == "END") {
      out.push_back(cur);
      in = false;
    }
    if (!ok) return false;
  }
  return true;
}

bool same(const std::vector<SplrSet>& got, const Vec& v) {
  if (got.size() != v.sets.size()) return false;
  for (size_t i = 0; i < got.size(); ++i) {
    const SplrSet& g = got[i];
    const Vec::S& w = v.sets[i];
    if (g.epoch != w.e || g.n != w.n || g.bitmap != w.b || g.data_len != w.l || g.size != w.d.size()) return false;
    if (g.size && std::memcmp(g.data.data(), w.d.data(), g.size) != 0) return false;
  }
  return true;
}

// byte offsets of the batch ends from the NOTE ("... at byte offsets [23, 26]")
std::vector<size_t> note_cuts(const std::string& note) {
  std::vector<size_t> c;
  const size_t a = note.find("byte offsets [");
  if (a == std::string::npos) return c;
  const char* p = note.c_str() + a + 14;
  while (*p && *p != ']') {
    char* e = nullptr;
    const unsigned long v = std::strtoul(p, &e, 10);
    if (e == p) break;
    c.push_back(v);
    p = e;
    while (*p == ',' || *p == ' ') ++p;
  }
  return c;
}

int cmd_vectors(const char* path) {
  std::vector<Vec> vs;
  if (!read_vectors(path, vs)) {
    std::fprintf(stderr, "cannot read %s\n", path);
    return 2;
  }
  CHECK(vs.size() == 13, "13 vectors, got %zu", vs.size());
  for (const Vec& v : vs) {
    CHECK(v.sets.size() == v.count, "%s: set count", v.name.c_str());
    std::vector<SplrSet> got;
    SplrDecoder d;
    const SplrError e = d.decode(v.enc.data(), v.enc.size(), v.count, got);
    CHECK(e == SplrError::Ok, "%s: decode %s", v.name.c_str(), splr_error_name(e));
    CHECK(same(got, v), "%s: decoded sets differ", v.name.c_str());
    CHECK(sets_sha(got) == v.sha, "%s: SHA-256 %s", v.name.c_str(), sets_sha(got).c_str());
    if (v.has_single) {
      std::vector<SplrSet> g2;
      SplrDecoder d2;
      CHECK(d2.decode(v.single.data(), v.single.size(), v.count, g2) == SplrError::Ok && same(g2, v),
            "%s: single batch", v.name.c_str());
      // the relay's batches as separate records of one chunk
      std::vector<size_t> cuts = note_cuts(v.note);
      CHECK(cuts.size() == 2, "%s: batch offsets in NOTE", v.name.c_str());
      cuts.push_back(v.enc.size());
      std::vector<SplrSet> g3;
      SplrDecoder d3;
      size_t from = 0, sets = 0;
      for (size_t i = 0; i < cuts.size(); ++i) {
        const size_t cnt = i + 1 < cuts.size() ? 6 : v.count - sets;
        CHECK(d3.decode(v.enc.data() + from, cuts[i] - from, cnt, g3) == SplrError::Ok, "%s: batch %zu", v.name.c_str(), i);
        from = cuts[i];
        sets += cnt;
      }
      CHECK(same(g3, v), "%s: batch by batch", v.name.c_str());
    }
    for (size_t cut = 0; cut < v.enc.size(); ++cut) {
      std::vector<SplrSet> g;
      SplrDecoder dc;
      CHECK(dc.decode(v.enc.data(), cut, v.count, g) != SplrError::Ok, "%s: truncation %zu accepted", v.name.c_str(), cut);
    }
    std::printf("%s %-24s sets=%zu bytes=%zu\n", g_fail ? "FAIL" : "OK  ", v.name.c_str(), v.count, v.enc.size());
  }
  std::printf("VECTORS %zu fail=%d\n", vs.size(), g_fail);
  return g_fail ? 1 : 0;
}

SplrError dec(std::initializer_list<uint8_t> b, size_t count) {
  std::vector<uint8_t> v(b);
  std::vector<SplrSet> o;
  SplrDecoder d;
  return d.decode(v.data(), v.size(), count, o);
}

int cmd_strict() {
  struct C {
    std::initializer_list<uint8_t> b;
    size_t count;
    SplrError want;
    const char* what;
  };
  const C cs[] = {
      {{0x20, 0, 1}, 1, SplrError::Run, "a run never starts a chunk"},
      {{0x03, 1, 0, 0}, 1, SplrError::ChunkStart, "no L at the chunk start"},
      {{0x47, 1, 0, 0, 0}, 1, SplrError::Flags, "flag bit 6"},
      {{0x07, 1, 0, 0, 0x8d, 0x04}, 1, SplrError::Size, "data_len 525"},
      {{0x07, 1, 0, 0x03, 0x80, 0x02, 0}, 1, SplrError::Size, "2 x 256"},
      {{0x17, 1, 0, 0, 32, 1}, 1, SplrError::RngFlag, "bitmap 0: no RNG mode"},
      {{0x17, 1, 0, 1, 32, 0, 0}, 1, SplrError::K, "k 0"},
      {{0x17, 1, 0, 1, 32, 255, 0}, 1, SplrError::K, "k 255"},
      {{0x07, 1, 0, 1, 4, 0x02}, 1, SplrError::SeatMask, "one seat, mask bit 1"},
      {{0x07, 1, 0, 1, 4, 0x01, 0x10, 9}, 1, SplrError::ChangeMask, "byte 4 of a 4-byte record"},
      {{0x07, 1, 0, 1, 4, 0x01, 0x00}, 1, SplrError::ChangeMask, "empty change mask"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x08, 1}, 2, SplrError::Dn, "dn 1 under N"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x01, 1, 5, 0x00}, 2, SplrError::Epoch, "E with the same epoch"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x01, 2, 0, 0x00}, 2, SplrError::Ok, "E with a new epoch"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x20, 1, 1}, 2, SplrError::RunArgs, "k > 0 outside RNG mode"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x20, 0, 0}, 2, SplrError::RunArgs, "m = 0"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x20, 0, 2}, 2, SplrError::RunArgs, "a run longer than the record"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x21, 0, 1}, 2, SplrError::Run, "run flags not 0x20"},
      {{0x07, 1, 0, 1, 4, 0x00, 0x00}, 1, SplrError::LeftOver, "a byte left over"},
      {{0x07, 1, 0, 1, 4, 0x00}, 2, SplrError::Truncated, "a set missing"},
      {{0x07, 0x80, 0x00, 0, 1, 4, 0x00}, 1, SplrError::Varint, "not minimal"},
      {{0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0x10, 0, 1, 4, 0x00}, 1, SplrError::Varint, "epoch above u32"},
      {{0x07, 1, 0, 1, 4, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02}, 1, SplrError::Varint,
       "change mask above u64"},
      {{}, 0, SplrError::Count, "count 0"},
      {{}, 601, SplrError::Count, "count 601"},
  };
  for (const C& c : cs) {
    const SplrError e = dec(c.b, c.count);
    CHECK(e == c.want, "%s: got %s want %s", c.what, splr_error_name(e), splr_error_name(c.want));
  }
  // a decoder keeps its state across the records of a chunk; reset() starts a new chunk
  {
    const uint8_t a[] = {0x07, 1, 0, 1, 4, 0x01, 0x01, 7};   // set 0: seat 0 = 07 00 00 00
    const uint8_t b[] = {0x20, 0, 2};                         // sets 1, 2 idle
    std::vector<SplrSet> o;
    SplrDecoder d;
    CHECK(d.decode(a, sizeof a, 1, o) == SplrError::Ok, "carry: first");
    CHECK(d.decode(b, sizeof b, 2, o) == SplrError::Ok, "carry: run in the next record");
    CHECK(o.size() == 3 && o[2].n == 2 && o[2].size == 4 && o[2].data[0] == 7, "carry: sets");
    d.reset();
    CHECK(d.decode(b, sizeof b, 2, o) == SplrError::Run, "after reset a run cannot start");
  }
  std::printf("STRICT cases=%zu fail=%d\n", sizeof cs / sizeof cs[0], g_fail);
  return g_fail ? 1 : 0;
}

uint64_t g_rng = 1;
uint64_t rnd() {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return g_rng;
}

void check_accepted(const std::vector<SplrSet>& o, size_t count) {
  CHECK(o.size() == count, "accepted: %zu sets for %zu", o.size(), count);
  for (const SplrSet& s : o) {
    int c = 0;
    for (int a = 0; a < 8; ++a) c += (s.bitmap >> a) & 1;
    CHECK(s.bitmap <= 0xFF && s.size == c * s.data_len && s.size <= kSplrRecMax, "accepted: malformed set");
  }
}

int cmd_random(const char* vpath, unsigned long n, unsigned long seed) {
  std::vector<Vec> vs;
  if (!read_vectors(vpath, vs) || vs.empty()) return 2;
  g_rng = seed | 1;
  unsigned long accepted = 0;
  for (unsigned long it = 0; it < n; ++it) {
    std::vector<uint8_t> b;
    size_t count;
    if (rnd() % 4 == 0) {
      b.resize(rnd() % 1100);
      for (uint8_t& x : b) x = static_cast<uint8_t>(rnd());
      count = 1 + rnd() % 600;
    } else {
      const Vec& v = vs[rnd() % vs.size()];
      b = v.enc;
      const int muts = 1 + static_cast<int>(rnd() % 5);
      for (int m = 0; m < muts; ++m) {
        const size_t i = b.empty() ? 0 : rnd() % (b.size() + 1);
        switch (rnd() % 4) {
          case 0: if (i < b.size()) b[i] ^= static_cast<uint8_t>(rnd() | 1); break;
          case 1: b.insert(b.begin() + static_cast<long>(i), static_cast<uint8_t>(rnd())); break;
          case 2: if (i < b.size()) b.erase(b.begin() + static_cast<long>(i)); break;
          default: b.resize(i); break;
        }
      }
      count = v.count + rnd() % 3;
      if (count > 600) count = 600;
    }
    std::vector<SplrSet> o;
    SplrDecoder d;
    // the buffer in a heap block of exactly its size, so ASan sees any read past it
    std::unique_ptr<uint8_t[]> exact(new uint8_t[b.size() ? b.size() : 1]);
    if (!b.empty()) std::memcpy(exact.get(), b.data(), b.size());
    if (d.decode(exact.get(), b.size(), count, o) == SplrError::Ok) {
      ++accepted;
      check_accepted(o, count);
    }
  }
  std::printf("RANDOM n=%lu accepted=%lu fail=%d\n", n, accepted, g_fail);
  return g_fail ? 1 : 0;
}

int cmd_cases(const char* path) {
  std::ifstream f(path);
  if (!f) return 2;
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("C ", 0) != 0) continue;
    std::istringstream is(line.substr(2));
    unsigned long count;
    std::string h;
    is >> count >> h;
    bool ok;
    const std::vector<uint8_t> b = unhex(h.empty() ? "-" : h, &ok);
    if (!ok) return 2;
    std::vector<SplrSet> o;
    SplrDecoder d;
    const SplrError e = d.decode(b.data(), b.size(), count, o);
    if (e == SplrError::Ok)
      std::printf("OK %s\n", sets_sha(o).c_str());
    else
      std::printf("ERR %s\n", splr_error_name(e));
  }
  return 0;
}

uint32_t le(const uint8_t* p, int n) {
  uint32_t v = 0;
  for (int i = 0; i < n; ++i) v |= static_cast<uint32_t>(p[i]) << (8 * i);
  return v;
}

// stream file: "SPLRS1\0\0", then per record: u16 count, u8 flags (bit 0 CHUNK_START), u32 first_n, u16 len, data
int cmd_stream(const char* path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return 2;
  std::vector<uint8_t> all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (all.size() < 8 || std::memcmp(all.data(), "SPLRS1\0\0", 8) != 0) return 2;
  blt2::voice::Sha256 h;
  SplrDecoder d;
  size_t p = 8, records = 0, sets = 0, max_rec = 0;
  int64_t chunk = -1;
  std::vector<SplrSet> o;
  while (p < all.size()) {
    if (all.size() - p < 9) return std::fprintf(stderr, "short header\n"), 1;
    const uint32_t count = le(&all[p], 2), flags = all[p + 2], first_n = le(&all[p + 3], 4), len = le(&all[p + 7], 2);
    p += 9;
    if (all.size() - p < len) return std::fprintf(stderr, "short record\n"), 1;
    if ((flags & 1) || chunk != static_cast<int64_t>(first_n / kSplrChunkSets)) d.reset();
    chunk = first_n / kSplrChunkSets;
    o.clear();
    const SplrError e = d.decode(&all[p], len, count, o);
    if (e != SplrError::Ok) {
      std::printf("STREAM error %s at record %zu (n %u)\n", splr_error_name(e), records, first_n);
      return 1;
    }
    for (size_t i = 0; i < o.size(); ++i) {
      if (o[i].n != first_n + i) return std::printf("STREAM n %u in a record from %u\n", o[i].n, first_n), 1;
      canonical(o[i], h);
    }
    if (len > max_rec) max_rec = len;
    p += len;
    sets += o.size();
    ++records;
  }
  uint8_t dg[32];
  h.final(dg);
  std::printf("STREAM sets=%zu records=%zu max_record=%zu sha256=%s\n", sets, records, max_rec, hex(dg, 32).c_str());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string c = argc > 1 ? argv[1] : "";
  if (c == "vectors" && argc >= 3) return cmd_vectors(argv[2]);
  if (c == "strict") return cmd_strict();
  if (c == "random" && argc >= 5) return cmd_random(argv[2], std::strtoul(argv[3], nullptr, 10), std::strtoul(argv[4], nullptr, 10));
  if (c == "cases" && argc >= 3) return cmd_cases(argv[2]);
  if (c == "stream" && argc >= 3) return cmd_stream(argv[2]);
  std::fprintf(stderr, "usage: splr_tests vectors FILE | strict | random VECTORS N SEED | cases FILE | stream FILE\n");
  return 2;
}
