// app20/tests/fuzz/fz_main.cpp -- [SEC-4 r3] the seeded driver of the fuzz targets (fz.h).
//
//   sec4_fuzz --list
//   sec4_fuzz <target>|all [--iters N] [--seed S] [--secs T]      (env BLT2_FZ_ITERS / BLT2_FZ_SEED / BLT2_FZ_SECS)
//   sec4_fuzz --write-seeds <dir> [<target>]                       (libFuzzer corpora: <dir>/<target>/seed-NNN)
//   sec4_fuzz --replay <target> <file>...                         (one input per file, e.g. a libFuzzer crash file)
//
// Every input is a seed (or nothing, or random bytes) changed by 1..8 deterministic mutations (bit flips, interesting
// bytes and lengths, inserts, deletes, duplicates, truncation, splices with another seed, dictionary tokens). The same
// seed gives the same inputs on every machine and compiler. On a crash the input being run is written to
// $BLT2_FZ_CRASH_DIR (default the working directory) as crash-<target>.bin from the signal handler, so a ctest failure
// can be replayed with --replay. Exit 0 = every input ran.
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#include "fz.h"

namespace {

using blt2::fz::Bytes;
using blt2::fz::Target;

struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed ? seed : 0x9E3779B97F4A7C15ull) {}
  uint64_t next() {   // splitmix64
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  size_t below(size_t n) { return n ? size_t(next() % n) : 0; }
  bool one_in(size_t n) { return below(n) == 0; }
};

const uint8_t kInteresting8[] = {0x00, 0x01, 0x02, 0x07, 0x08, 0x0F, 0x10, 0x1F, 0x20, 0x3F, 0x40, 0x7E, 0x7F, 0x80, 0x81,
                                 0xC0, 0xFE, 0xFF, '"', '\\', '{', '}', '[', ']', ':', ',', '0', '-', 'e', '\n', '\r'};
const uint32_t kInteresting32[] = {0u, 1u, 2u, 7u, 8u, 15u, 16u, 63u, 64u, 127u, 128u, 255u, 256u, 511u, 512u, 513u,
                                   1023u, 1024u, 1083u, 1148u, 1200u, 4095u, 4096u, 0x7FFFu, 0x8000u, 0xFFFFu,
                                   0x10000u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFEu, 0xFFFFFFFFu};

void mutate(Rng& r, Bytes& b, const std::vector<Bytes>& seeds, const Target& t) {
  const size_t cap = t.max_len;
  switch (r.below(13)) {
    case 0:   // bit flip
      if (!b.empty()) b[r.below(b.size())] ^= uint8_t(1u << r.below(8));
      break;
    case 1:   // random byte
      if (!b.empty()) b[r.below(b.size())] = uint8_t(r.next());
      break;
    case 2:   // interesting byte
      if (!b.empty()) b[r.below(b.size())] = kInteresting8[r.below(sizeof kInteresting8)];
      break;
    case 3: {   // interesting u16 / u32, either byte order, sometimes the buffer's own length
      if (b.size() < 2) break;
      uint32_t v = r.one_in(4) ? uint32_t(b.size() + r.below(3)) - 1u : kInteresting32[r.below(sizeof kInteresting32 / 4)];
      const size_t w = (r.one_in(2) || b.size() < 4) ? 2 : 4;
      const size_t at = r.below(b.size() - w + 1);
      const bool be = r.one_in(4);
      for (size_t i = 0; i < w; ++i) b[at + i] = uint8_t(v >> (8 * (be ? w - 1 - i : i)));
      break;
    }
    case 4: {   // insert random bytes
      const size_t k = 1 + r.below(r.one_in(8) ? 128 : 8);
      const size_t at = r.below(b.size() + 1);
      Bytes ins(k);
      for (auto& c : ins) c = uint8_t(r.next());
      b.insert(b.begin() + long(at), ins.begin(), ins.end());
      break;
    }
    case 5: {   // delete a range
      if (b.empty()) break;
      const size_t at = r.below(b.size());
      const size_t k = 1 + r.below(std::min<size_t>(b.size() - at, r.one_in(8) ? 256 : 8));
      b.erase(b.begin() + long(at), b.begin() + long(at + k));
      break;
    }
    case 6: {   // duplicate a range
      if (b.empty()) break;
      const size_t at = r.below(b.size());
      const size_t k = 1 + r.below(std::min<size_t>(b.size() - at, 64));
      Bytes c(b.begin() + long(at), b.begin() + long(at + k));
      const size_t to = r.below(b.size() + 1);
      b.insert(b.begin() + long(to), c.begin(), c.end());
      break;
    }
    case 7:   // truncate
      if (!b.empty()) b.resize(r.below(b.size()));
      break;
    case 8: {   // splice with another seed
      if (seeds.empty()) break;
      const Bytes& o = seeds[r.below(seeds.size())];
      const size_t a = r.below(b.size() + 1), c = r.below(o.size() + 1);
      Bytes n(b.begin(), b.begin() + long(a));
      n.insert(n.end(), o.begin() + long(c), o.end());
      b.swap(n);
      break;
    }
    case 9: {   // a dictionary token
      if (!t.dict || !t.dict[0]) {
        if (!b.empty()) b[r.below(b.size())] += uint8_t(r.one_in(2) ? 1 : 0xFF);
        break;
      }
      size_t nd = 0;
      while (t.dict[nd]) ++nd;
      const char* tok = t.dict[r.below(nd)];
      const size_t at = r.below(b.size() + 1);
      if (r.one_in(2) && at < b.size()) {
        for (size_t i = 0; tok[i] && at + i < b.size(); ++i) b[at + i] = uint8_t(tok[i]);
      } else {
        b.insert(b.begin() + long(at), tok, tok + std::strlen(tok));
      }
      break;
    }
    case 10: {   // copy a range over another place
      if (b.size() < 2) break;
      const size_t from = r.below(b.size()), to = r.below(b.size());
      const size_t k = 1 + r.below(std::min(b.size() - from, b.size() - to));
      std::memmove(b.data() + to, b.data() + from, k);
      break;
    }
    case 11:   // +/- small
      if (!b.empty()) b[r.below(b.size())] += uint8_t(int(r.below(33)) - 16);
      break;
    default: {   // append
      const size_t k = 1 + r.below(16);
      for (size_t i = 0; i < k; ++i) b.push_back(uint8_t(r.next()));
      break;
    }
  }
  if (b.size() > cap) b.resize(cap);
}

// the crash file: the input being run, written from the signal handler (async-signal-safe calls only)
const char* g_target = "";
const Bytes* g_cur = nullptr;
char g_crash_path[1024];

void on_crash(int sig) {
#ifndef _WIN32
  if (g_cur) {
    const int fd = ::open(g_crash_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
      const ssize_t w = ::write(fd, g_cur->data(), g_cur->size());
      (void)w;
      ::close(fd);
    }
    static const char m[] = "sec4_fuzz: crash; the input is in the crash file (see BLT2_FZ_CRASH_DIR)\n";
    const ssize_t w2 = ::write(2, m, sizeof m - 1);
    (void)w2;
  }
#endif
  std::signal(sig, SIG_DFL);
  std::raise(sig);
}

void arm(const Target& t) {
  g_target = t.name;
  const char* dir = std::getenv("BLT2_FZ_CRASH_DIR");
  std::snprintf(g_crash_path, sizeof g_crash_path, "%s/crash-%s.bin", dir && *dir ? dir : ".", t.name);
  std::signal(SIGSEGV, on_crash);
  std::signal(SIGABRT, on_crash);
  std::signal(SIGFPE, on_crash);
  std::signal(SIGILL, on_crash);
#ifdef SIGBUS
  std::signal(SIGBUS, on_crash);
#endif
}

uint64_t fnv(uint64_t h, const Bytes& b) {
  for (uint8_t c : b) h = (h ^ c) * 0x100000001B3ull;
  return (h ^ b.size()) * 0x100000001B3ull;
}

int run_target(const Target& t, uint64_t seed, uint64_t iters, double secs) {
  arm(t);
  std::vector<Bytes> seeds = t.seeds();
  for (auto& s : seeds)
    if (s.size() > t.max_len) s.resize(t.max_len);
  Rng r(seed ^ fnv(0xCBF29CE484222325ull, Bytes(t.name, t.name + std::strlen(t.name))));
  const auto t0 = std::chrono::steady_clock::now();
  uint64_t h = 0xCBF29CE484222325ull, i = 0;
  Bytes cur;
  // every seed as it is, then the mutated inputs
  for (const Bytes& s : seeds) {
    g_cur = &s;
    t.one(s.data(), s.size());
    h = fnv(h, s);
  }
  for (; i < iters; ++i) {
    if (secs > 0 && (i & 255) == 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > secs)
      break;
    const size_t pick = r.below(16);
    if (pick == 0 || seeds.empty()) {
      cur.assign(r.below(std::min<size_t>(t.max_len, 512) + 1), 0);
      for (auto& c : cur) c = uint8_t(r.next());
    } else {
      cur = seeds[r.below(seeds.size())];
    }
    const size_t muts = 1 + r.below(r.one_in(4) ? 32 : 8);
    for (size_t m = 0; m < muts; ++m) mutate(r, cur, seeds, t);
    g_cur = &cur;
    t.one(cur.data(), cur.size());
    h = fnv(h, cur);
  }
  g_cur = nullptr;
  const uint64_t acc = blt2::fz::accepted();
  blt2::fz::accepted() = 0;
  const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("sec4_fuzz %-12s seed %llu: %zu seeds + %llu inputs, %llu accepted, 0 crashes, input digest %016llx (%.1f s)\n",
              t.name, (unsigned long long)seed, seeds.size(), (unsigned long long)i, (unsigned long long)acc,
              (unsigned long long)h, el);
  std::fflush(stdout);
  return 0;
}

const Target* find(const std::string& n) {
  for (const Target& t : blt2::fz::registry())
    if (n == t.name) return &t;
  return nullptr;
}

uint64_t env_u64(const char* k, uint64_t d) {
  const char* v = std::getenv(k);
  return v && *v ? std::strtoull(v, nullptr, 0) : d;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> a(argv + 1, argv + argc);
  if (a.empty() || a[0] == "--list") {
    for (const Target& t : blt2::fz::registry()) std::printf("%s\n", t.name);
    return a.empty() ? 2 : 0;
  }
  if (a[0] == "--write-seeds" && a.size() >= 2) {
    int n = 0;
    for (const Target& t : blt2::fz::registry()) {
      if (a.size() >= 3 && a[2] != t.name) continue;
      const std::string dir = a[1] + "/" + t.name;
      const std::string mk = "mkdir -p '" + dir + "'";
      if (std::system(mk.c_str()) != 0) return 1;
      int k = 0;
      for (const Bytes& s : t.seeds()) {
        char nm[32];
        std::snprintf(nm, sizeof nm, "/seed-%03d", k++);
        std::ofstream(dir + nm, std::ios::binary).write(reinterpret_cast<const char*>(s.data()), std::streamsize(s.size()));
        ++n;
      }
    }
    std::printf("wrote %d seed files\n", n);
    return 0;
  }
  if (a[0] == "--replay" && a.size() >= 3) {
    const Target* t = find(a[1]);
    if (!t) return 2;
    arm(*t);
    for (size_t k = 2; k < a.size(); ++k) {
      std::ifstream f(a[k], std::ios::binary);
      Bytes b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      g_cur = &b;
      t->one(b.data(), b.size());
      std::printf("%s: ok (%zu bytes)\n", a[k].c_str(), b.size());
    }
    return 0;
  }
  uint64_t iters = env_u64("BLT2_FZ_ITERS", 20000), seed = env_u64("BLT2_FZ_SEED", 4242);
  double secs = double(env_u64("BLT2_FZ_SECS", 0));
  for (size_t k = 1; k + 1 < a.size(); k += 2) {
    if (a[k] == "--iters") iters = std::strtoull(a[k + 1].c_str(), nullptr, 0);
    else if (a[k] == "--seed") seed = std::strtoull(a[k + 1].c_str(), nullptr, 0);
    else if (a[k] == "--secs") secs = std::strtod(a[k + 1].c_str(), nullptr);
  }
  if (a[0] == "all") {
    for (const Target& t : blt2::fz::registry()) run_target(t, seed, iters, secs);
    return 0;
  }
  const Target* t = find(a[0]);
  if (!t) {
    std::fprintf(stderr, "unknown target %s (--list)\n", a[0].c_str());
    return 2;
  }
  return run_target(*t, seed, iters, secs);
}
