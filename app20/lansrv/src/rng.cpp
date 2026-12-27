// app20/lansrv/src/rng.cpp -- see rng.h (port of net/blt2-net/src/rng.rs and util::os_random).
#include "rng.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#elif defined(__SWITCH__)
#include <switch.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS]
#if TARGET_OS_OSX
#include <sys/random.h>
#else
#include <stdlib.h>   // [IOS-OS] the iOS SDK has no <sys/random.h> / getentropy: arc4random_buf (the same CSPRNG, as app/lobby_chan.cpp)
#endif
#endif
#endif

namespace lansrv {

namespace {
inline uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
}  // namespace

uint64_t splitmix64(uint64_t* x) {
  *x += 0x9E3779B97F4A7C15ull;
  uint64_t z = *x;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

Rng::Rng(uint64_t seed) {
  uint64_t x = seed;
  for (auto& w : s_) w = splitmix64(&x);
}

Rng Rng::derive(uint64_t seed, uint64_t label) {
  uint64_t x = seed ^ (label * 0xD6E8FEB86659FD93ull);
  (void)splitmix64(&x);
  return Rng(splitmix64(&x));
}

uint64_t Rng::next_u64() {
  const uint64_t result = rotl(s_[1] * 5, 7) * 9;
  const uint64_t t = s_[1] << 17;
  s_[2] ^= s_[0];
  s_[3] ^= s_[1];
  s_[1] ^= s_[2];
  s_[0] ^= s_[3];
  s_[2] ^= t;
  s_[3] = rotl(s_[3], 45);
  return result;
}

double Rng::f64() { return static_cast<double>(next_u64() >> 11) * (1.0 / static_cast<double>(1ull << 53)); }

double Rng::exp(double mean) {
  if (mean <= 0.0) return 0.0;
  const double u = 1.0 - f64();  // (0, 1]
  return -std::log(u) * mean;
}

double Rng::normal() {
  const double u1 = 1.0 - f64();
  const double u2 = f64();
  return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * 3.14159265358979323846 * u2);
}

void Rng::fill(uint8_t* out, size_t n) {
  size_t i = 0;
  while (i < n) {
    const uint64_t v = next_u64();
    for (int b = 0; b < 8 && i < n; ++b, ++i) out[i] = static_cast<uint8_t>(v >> (8 * b));
  }
}

uint64_t hash64(const uint8_t* data, size_t n) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < n; ++i) {
    h ^= data[i];
    h *= 0x00000100000001B3ull;
  }
  uint64_t x = h;
  return splitmix64(&x);
}

uint64_t set_hash(uint64_t n, uint16_t recv_bitmap, const uint8_t* data, size_t len) {
  std::string b;
  b.reserve(10 + len);
  for (int i = 0; i < 8; ++i) b.push_back(static_cast<char>(n >> (8 * i)));
  b.push_back(static_cast<char>(recv_bitmap));
  b.push_back(static_cast<char>(recv_bitmap >> 8));
  b.append(reinterpret_cast<const char*>(data), len);
  return hash64(reinterpret_cast<const uint8_t*>(b.data()), b.size());
}

namespace {
std::atomic<bool> g_force_fail{false};  // testing::force_os_random_failure
std::atomic<bool> g_logged{false};      // the failure is logged once per process

bool os_random_raw(uint8_t* out, size_t n) {
  if (g_force_fail.load(std::memory_order_relaxed)) return false;
#if defined(_WIN32)
  return BCryptGenRandom(nullptr, out, static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__SWITCH__)
  // libnx: the system CSRNG service (spl:csrng); the in-process server calls csrngInitialize before it starts
  // (commit 7, host/switch/lan_host_switch.cpp). Without it this fails every time; then libnx's randomGet (ChaCha20
  // seeded from the kernel's RandomEntropy, no service) is used instead, so R-2's refusal path stays a last resort.
  if (R_SUCCEEDED(csrngGetRandomBytes(out, n))) return true;
  randomGet(out, n);
  return true;
#elif defined(__APPLE__) && !TARGET_OS_OSX
  arc4random_buf(out, n);   // [IOS-OS] never fails
  return true;
#else
  size_t done = 0;
  while (done < n) {
    const size_t k = (n - done) > 256 ? 256 : (n - done);  // getentropy takes at most 256 bytes
    if (getentropy(out + done, k) != 0) return false;
    done += k;
  }
  return true;
#endif
}
}  // namespace

namespace testing {
void force_os_random_failure(bool on) { g_force_fail.store(on, std::memory_order_relaxed); }
}  // namespace testing

bool os_random(uint8_t* out, size_t n) {
  if (os_random_raw(out, n)) return true;
  // R-2: no abort (it would kill the host's game on the Switch); nothing half-random leaves here
  std::fill(out, out + n, uint8_t(0));
  if (!g_logged.exchange(true)) std::fprintf(stderr, "[blt2-lansrv] OS random source unavailable: refusing\n");
  return false;
}

bool os_random_u64(uint64_t* out) {
  uint8_t b[8];
  const bool ok = os_random(b, 8);
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(b[i]) << (8 * i);
  *out = v;
  return ok;
}

std::string hex(const uint8_t* p, size_t n) {
  static const char* D = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    s.push_back(D[p[i] >> 4]);
    s.push_back(D[p[i] & 15]);
  }
  return s;
}

bool random_token(std::string* out) {
  uint8_t b[16];
  if (!os_random(b, sizeof b)) {
    out->clear();
    return false;
  }
  *out = hex(b, sizeof b);
  return true;
}

bool random_ticket(wmnet::Ticket* out) {
  wmnet::Ticket t;
  if (!os_random(t.id.data(), t.id.size()) || !os_random(t.secret.data(), t.secret.size())) {
    *out = wmnet::Ticket{};
    return false;
  }
  *out = t;
  return true;
}

}  // namespace lansrv
