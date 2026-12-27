// app20/tests/fuzz/fz.h -- [SEC-4 r3] one fuzz target, two drivers (docs/v35/SEC-4.md).
//
// A target is a function over a byte buffer plus a list of synthetic seed inputs (made by our own encoders, never from
// a ROM or a capture). The same source file builds into:
//   * the seeded driver `sec4_fuzz` (fz_main.cpp): any compiler, a fixed seed, a deterministic mutator over the seeds,
//     a bounded number of inputs; registered as ctest `sec4_fuzz_<name>` in the app's test build (tests/fuzz/
//     sec4_seeded.cmake). With BLT2_FZ_ITERS / --iters it is also the "long mode";
//   * a libFuzzer binary `fz_<name>` (tests/fuzz/CMakeLists.txt with -DFZ_LIBFUZZER=1 and FZ_ONLY=<name>), seeded with
//     `sec4_fuzz --write-seeds <dir>`.
// A target reports a broken invariant with FZ_CHECK (abort with a message); a crash, a sanitizer report or an abort
// is a finding. Targets keep no state between inputs unless they say so.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace blt2::fz {

using Bytes = std::vector<uint8_t>;
using OneFn = void (*)(const uint8_t* data, size_t size);
using SeedsFn = std::vector<Bytes> (*)();

struct Target {
  const char* name;
  OneFn one;
  SeedsFn seeds;
  size_t max_len;        // the mutator never makes a longer input
  const char* const* dict;   // optional tokens (null-terminated list), spliced in by the mutator
};

inline std::vector<Target>& registry() {
  static std::vector<Target> r;
  return r;
}

struct Reg {
  Reg(const char* name, OneFn one, SeedsFn seeds, size_t max_len, const char* const* dict) {
    registry().push_back(Target{name, one, seeds, max_len, dict});
  }
};

// Inputs a target's main decoder accepted (printed by the seeded driver: a target whose inputs are all refused tests
// little behind its first check).
inline uint64_t& accepted() {
  static uint64_t n = 0;
  return n;
}
inline void note(bool ok) { accepted() += ok ? 1 : 0; }

[[noreturn]] inline void fail(const char* target, const char* file, int line, const char* what) {
  std::fprintf(stderr, "FZ_CHECK failed in %s (%s:%d): %s\n", target, file, line, what);
  std::fflush(stderr);
  std::abort();
}

inline Bytes bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
inline std::string str(const uint8_t* d, size_t n) { return std::string(reinterpret_cast<const char*>(d), n); }

// small little-endian writers for building seeds
inline void put8(Bytes& b, uint32_t v) { b.push_back(uint8_t(v)); }
inline void put16(Bytes& b, uint32_t v) {
  b.push_back(uint8_t(v));
  b.push_back(uint8_t(v >> 8));
}
inline void put32(Bytes& b, uint32_t v) {
  put16(b, v & 0xFFFF);
  put16(b, v >> 16);
}
inline void put64(Bytes& b, uint64_t v) {
  put32(b, uint32_t(v));
  put32(b, uint32_t(v >> 32));
}

// The synthetic golden files of this tree (net/blt2-net/tests/golden: lines our own servers and encoders produce, no
// ROM content) as seed material. FZ_GOLDEN_DIR is set by the build; an empty list when the file is missing.
inline std::vector<std::string> golden_lines(const char* file) {
  std::vector<std::string> out;
#ifdef FZ_GOLDEN_DIR
  std::ifstream f(std::string(FZ_GOLDEN_DIR) + "/" + file);
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty() && line[0] != '#') out.push_back(line);
  }
#else
  (void)file;
#endif
  return out;
}
// hex digits -> bytes (other characters skipped; an odd trailing digit dropped)
inline Bytes unhex(const std::string& s) {
  Bytes out;
  int hi = -1;
  for (char c : s) {
    int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
    if (v < 0) continue;
    if (hi < 0) {
      hi = v;
    } else {
      out.push_back(uint8_t(hi << 4 | v));
      hi = -1;
    }
  }
  return out;
}

// A tiny cursor over the input for targets that read operations from it.
struct Cursor {
  const uint8_t* d;
  size_t n, p = 0;
  Cursor(const uint8_t* data, size_t size) : d(data), n(size) {}
  bool more() const { return p < n; }
  uint8_t u8() { return p < n ? d[p++] : 0; }
  uint16_t u16() { return uint16_t(u8() | (u8() << 8)); }
  uint32_t u32() { return uint32_t(u16()) | (uint32_t(u16()) << 16); }
  Bytes take(size_t k) {
    k = k < n - p ? k : n - p;
    Bytes v(d + p, d + p + k);
    p += k;
    return v;
  }
  Bytes rest() { return take(n - p); }
};

}  // namespace blt2::fz

#define FZ_CAT2(a, b) a##b
#define FZ_CAT(a, b) FZ_CAT2(a, b)

#if defined(FZ_LIBFUZZER)
#define FZ_LIBFUZZER_ENTRY(NAME)                                                       \
  extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {            \
    if (size > FZ_CAT(fz_max_, NAME)) return 0;                                         \
    FZ_CAT(fz_one_, NAME)(data, size);                                                  \
    return 0;                                                                           \
  }
#else
#define FZ_LIBFUZZER_ENTRY(NAME)
#endif

// FZ_TARGET(name, max_len, dict) { ... body over `data`, `size` ... }   followed by   FZ_SEEDS(name) { return {...}; }
#define FZ_TARGET(NAME, MAXLEN, DICT)                                                                          \
  static void FZ_CAT(fz_one_, NAME)(const uint8_t* data, size_t size);                                        \
  static std::vector<blt2::fz::Bytes> FZ_CAT(fz_seeds_, NAME)();                                              \
  static constexpr size_t FZ_CAT(fz_max_, NAME) = (MAXLEN);                                                   \
  static const blt2::fz::Reg FZ_CAT(fz_reg_, NAME)(#NAME, FZ_CAT(fz_one_, NAME), FZ_CAT(fz_seeds_, NAME), (MAXLEN), (DICT)); \
  FZ_LIBFUZZER_ENTRY(NAME)                                                                                    \
  static void FZ_CAT(fz_one_, NAME)(const uint8_t* data, size_t size)

#define FZ_SEEDS(NAME) static std::vector<blt2::fz::Bytes> FZ_CAT(fz_seeds_, NAME)()

#define FZ_CHECK(TARGET, COND)                                              \
  do {                                                                      \
    if (!(COND)) blt2::fz::fail(TARGET, __FILE__, __LINE__, #COND);         \
  } while (0)
