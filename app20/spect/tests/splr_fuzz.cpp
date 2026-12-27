// app20/spect/tests/splr_fuzz.cpp -- libFuzzer harness for the C++ SPLR v1 decoder (SEY-6).
// Input: byte 0-1 = count (1..600), byte 2 = split point selector; the rest is one chunk's data, decoded either as one
// record or as two records of one decoder (the state carried across records). Invariants: never a crash, a leak, an
// out-of-bounds read (each record sits in a heap block of exactly its size) or UB; an accepted record yields exactly
// `count` well-formed sets. Build with Homebrew LLVM (-fsanitize=fuzzer,address,undefined); see ../CMakeLists.txt.
#include "spect/splr.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

using namespace blt2::spect;

static void check(const std::vector<SplrSet>& o, size_t from, size_t count) {
  if (o.size() != from + count) std::abort();
  for (size_t i = from; i < o.size(); ++i) {
    const SplrSet& s = o[i];
    int c = 0;
    for (int a = 0; a < 8; ++a) c += (s.bitmap >> a) & 1;
    if (s.bitmap > 0xFF || s.size != c * s.data_len || s.size > kSplrRecMax) std::abort();
  }
}

static SplrError run(SplrDecoder& d, const uint8_t* p, size_t n, size_t count, std::vector<SplrSet>& o) {
  std::unique_ptr<uint8_t[]> exact(new uint8_t[n ? n : 1]);
  if (n) std::memcpy(exact.get(), p, n);
  const size_t from = o.size();
  const SplrError e = d.decode(n ? exact.get() : nullptr, n, count, o);
  if (e == SplrError::Ok) check(o, from, count);
  return e;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 3) return 0;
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
  return 0;
}
