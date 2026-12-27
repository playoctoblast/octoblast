// app20/session/durum_app.cpp -- see durum_app.h ([3.6 DURUM-UYGULAMA], H-146).
#include "session/durum_app.h"

#include <cstring>

namespace blt2::session::durum_app {

namespace {
void put16(std::vector<uint8_t>& v, uint16_t x) {
  v.push_back(uint8_t(x));
  v.push_back(uint8_t(x >> 8));
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
}  // namespace

bool encode(const Parts& p, std::vector<uint8_t>* out) {
  if (!out || p.app.size() > kAppPartMax || kHead + p.karne.size() + p.app.size() > kMax) return false;
  std::vector<uint8_t> v;
  v.reserve(kHead + p.karne.size() + p.app.size());
  v.push_back('B');
  v.push_back('2');
  v.push_back('D');
  v.push_back('A');
  put16(v, kVersion);
  put16(v, 0);
  put32(v, uint32_t(p.karne.size()));
  put32(v, uint32_t(p.app.size()));
  v.insert(v.end(), p.karne.begin(), p.karne.end());
  v.insert(v.end(), p.app.begin(), p.app.end());
  *out = std::move(v);
  return true;
}

bool decode(const uint8_t* b, size_t n, Parts* out) {
  if (!b || !out || n < kHead || n > kMax) return false;
  if (std::memcmp(b, "B2DA", 4) != 0) return false;
  if ((b[4] | (b[5] << 8)) != kVersion || b[6] || b[7]) return false;
  const uint64_t kl = le32(b + 8), al = le32(b + 12);
  if (al > kAppPartMax || kHead + kl + al != n) return false;
  Parts p;
  p.karne.assign(b + kHead, b + kHead + kl);
  p.app.assign(reinterpret_cast<const char*>(b + kHead + kl), size_t(al));
  *out = std::move(p);
  return true;
}

uint64_t fnv(const void* p, size_t n) {
  const uint8_t* b = static_cast<const uint8_t*>(p);
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t i = 0; i < n; ++i) {
    h ^= b[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

}  // namespace blt2::session::durum_app
