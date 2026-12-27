// app20/app/bios.cpp -- SHA-1 for the Kurulum's ROM check (and a firmware size rule the Kurulum uses to turn files away).
//
// [E-FREEBIOS] ruling 283 (7 Dec 2026: no real BIOS is needed): every build runs melonDS's built-in FreeBIOS with
// the generated firmware. Track D's real-BIOS search (the bios/ folders, the SHA-1 allow-list for bios7/bios9, the cards
// and the room block) lived here and is removed; the name stays so the build lists of every platform are unchanged.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "app/app_api.h"

namespace blt2::app {

namespace fs = std::filesystem;

namespace {

fs::path P(const std::string& s) { return fs::u8path(s); }

// FIPS 180-4 SHA-1 (a 20 KiB check at start and on "Tekrar kontrol et"; speed does not matter)
struct Sha1 {
  uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
  uint8_t block[64] = {};
  size_t used = 0;
  uint64_t bits = 0;

  static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

  void compress() {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
      w[i] = uint32_t(block[4 * i]) << 24 | uint32_t(block[4 * i + 1]) << 16 | uint32_t(block[4 * i + 2]) << 8 | uint32_t(block[4 * i + 3]);
    }
    for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
      uint32_t f, k;
      if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999u;
      else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1u;
      else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
      else f = b ^ c ^ d, k = 0xCA62C1D6u;
      const uint32_t t = rol(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = rol(b, 30);
      b = a;
      a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
  }
  void update(const uint8_t* p, size_t n) {
    bits += uint64_t(n) * 8;
    while (n > 0) {
      const size_t take = std::min(n, sizeof block - used);
      std::memcpy(block + used, p, take);
      used += take, p += take, n -= take;
      if (used == sizeof block) {
        compress();
        used = 0;
      }
    }
  }
  std::string hex() {
    const uint64_t total = bits;
    const uint8_t one = 0x80;
    update(&one, 1);
    const uint8_t zero = 0;
    while (used != 56) update(&zero, 1);
    for (int i = 7; i >= 0; --i) block[used++] = uint8_t(total >> (8 * i));
    compress();
    char out[41];
    for (int i = 0; i < 5; ++i) std::snprintf(out + 8 * i, 9, "%08x", h[i]);
    return std::string(out, 40);
  }
};

}  // namespace

std::string sha1_hex(const void* data, size_t size) {
  Sha1 s;
  s.update(static_cast<const uint8_t*>(data), size);
  return s.hex();
}

// [v3-pub] the Kurulum's ROM check: streamed in 1 MiB pieces (a 64 MiB image never sits in memory twice)
bool sha1_file_hex(const std::string& path, std::string* hex, uint64_t* bytes) {
  std::ifstream in(P(path), std::ios::binary);
  if (!in) return false;
  Sha1 s;
  std::vector<char> buf(1u << 20);
  uint64_t n = 0;
  while (in) {
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const std::streamsize got = in.gcount();
    if (got <= 0) break;
    s.update(reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(got));
    n += static_cast<uint64_t>(got);
  }
  if (in.bad()) return false;
  if (hex) *hex = s.hex();
  if (bytes) *bytes = n;
  return true;
}

// [v3-pub round 2] a trimmed ROM: the SHA-1 of the first `n` bytes and whether every byte after them is `fill`, one pass
bool sha1_file_prefix_hex(const std::string& path, uint64_t n, std::string* hex, bool* tail_is_fill, uint8_t fill) {
  std::ifstream in(P(path), std::ios::binary);
  if (!in) return false;
  Sha1 s;
  std::vector<char> buf(1u << 20);
  uint64_t pos = 0;
  bool tail_ok = true;
  while (in) {
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const std::streamsize got = in.gcount();
    if (got <= 0) break;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(buf.data());
    const uint64_t len = static_cast<uint64_t>(got);
    const uint64_t head = pos < n ? std::min<uint64_t>(n - pos, len) : 0;   // the bytes of this piece inside the prefix
    if (head > 0) s.update(b, static_cast<size_t>(head));
    for (uint64_t i = head; i < len && tail_ok; ++i) tail_ok = b[i] == fill;
    pos += len;
  }
  if (in.bad() || pos < n) return false;   // shorter than the prefix: the caller's size check, never a hash of less
  if (hex) *hex = s.hex();
  if (tail_is_fill) *tail_is_fill = tail_ok;
  return true;
}

bool bios_firmware_size_ok(uint64_t size) { return size == 0x20000 || size == 0x40000 || size == 0x80000; }

}  // namespace blt2::app
