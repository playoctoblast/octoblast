// app20/tests/fuzz/fuzz_splr.cpp -- [SEC-4 r3] target splr: the C++ SPLR v1 decoder (spect/splr.h), the set stream a
// spectator gets from the relay and a server replay holds. Same input layout and invariants as the libFuzzer harness
// spect/tests/splr_fuzz.cpp (SEY-6): byte 0-1 = count (1..600), byte 2 = split selector, the rest one chunk's data,
// decoded as one record or as two records of one decoder; each record sits in a heap block of exactly its size; an
// accepted record yields exactly `count` well-formed sets.
// Seeds: the ENCODED streams of net/blt2-net/tests/golden/splr_v1_vectors.txt (synthetic).
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "fz.h"
#include "spect/splr.h"

using namespace blt2::spect;

namespace {
void check(const std::vector<SplrSet>& o, size_t from, size_t count) {
  FZ_CHECK("splr", o.size() == from + count);
  for (size_t i = from; i < o.size(); ++i) {
    const SplrSet& s = o[i];
    int c = 0;
    for (int a = 0; a < 8; ++a) c += (s.bitmap >> a) & 1;
    FZ_CHECK("splr", s.bitmap <= 0xFF && s.size == c * s.data_len && s.size <= kSplrRecMax);
  }
}

SplrError run(SplrDecoder& d, const uint8_t* p, size_t n, size_t count, std::vector<SplrSet>& o) {
  std::unique_ptr<uint8_t[]> exact(new uint8_t[n ? n : 1]);
  if (n) std::memcpy(exact.get(), p, n);
  const size_t from = o.size();
  const SplrError e = d.decode(n ? exact.get() : nullptr, n, count, o);
  if (e == SplrError::Ok) check(o, from, count);
  blt2::fz::note(e == SplrError::Ok);
  return e;
}
}  // namespace

FZ_TARGET(splr, 64 * 1024, nullptr) {
  if (size < 3) return;
  const size_t count = 1 + (static_cast<size_t>(data[0]) | static_cast<size_t>(data[1]) << 8) % 600;
  const uint8_t sel = data[2];
  data += 3;
  size -= 3;
  SplrDecoder d;
  std::vector<SplrSet> o;
  if (sel < 128 || size == 0 || count < 2) {
    run(d, data, size, count, o);
  } else {
    const size_t cut = sel % (size + 1);
    const size_t c1 = 1 + sel % (count - 1);
    if (run(d, data, cut, c1, o) == SplrError::Ok) run(d, data + cut, size - cut, count - c1, o);
  }
}

FZ_SEEDS(splr) {
  std::vector<blt2::fz::Bytes> out;
  size_t sets = 0;
  for (const std::string& l : blt2::fz::golden_lines("splr_v1_vectors.txt")) {
    if (l.rfind("SETS ", 0) == 0) sets = std::strtoul(l.c_str() + 5, nullptr, 10);
    if (l.rfind("ENCODED ", 0) == 0 && sets >= 1 && sets <= 600) {
      blt2::fz::Bytes b;
      blt2::fz::put16(b, uint32_t(sets - 1));
      b.push_back(0);   // one record
      const blt2::fz::Bytes enc = blt2::fz::unhex(l.substr(8));
      b.insert(b.end(), enc.begin(), enc.end());
      out.push_back(b);
    }
  }
  return out;
}
