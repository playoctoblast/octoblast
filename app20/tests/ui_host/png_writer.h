// app20/tests/ui_host/png_writer.h -- dependency-free PNG writer (stored deflate blocks, no compression).
// Good enough for screenshots in tests; the file is large but valid. RGBA8, tightly packed rows.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace blt2::tools {

inline uint32_t png_crc32(const uint8_t* d, size_t n, uint32_t crc = 0) {
  static uint32_t table[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    init = true;
  }
  crc = ~crc;
  for (size_t i = 0; i < n; ++i) crc = table[(crc ^ d[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

inline void png_put32(std::vector<uint8_t>& v, uint32_t x) {
  v.push_back(uint8_t(x >> 24));
  v.push_back(uint8_t(x >> 16));
  v.push_back(uint8_t(x >> 8));
  v.push_back(uint8_t(x));
}

inline void png_chunk(std::FILE* f, const char type[5], const std::vector<uint8_t>& data) {
  std::vector<uint8_t> head;
  png_put32(head, uint32_t(data.size()));
  std::fwrite(head.data(), 1, 4, f);
  std::vector<uint8_t> body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  std::fwrite(body.data(), 1, body.size(), f);
  std::vector<uint8_t> crc;
  png_put32(crc, png_crc32(body.data(), body.size()));
  std::fwrite(crc.data(), 1, 4, f);
}

inline bool write_png_rgba(const char* path, int w, int h, const uint8_t* rgba) {
  std::FILE* f = std::fopen(path, "wb");
  if (f == nullptr) return false;
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::fwrite(sig, 1, 8, f);
  std::vector<uint8_t> ihdr;
  png_put32(ihdr, uint32_t(w));
  png_put32(ihdr, uint32_t(h));
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA, no interlace
  png_chunk(f, "IHDR", ihdr);

  // raw scanlines with filter byte 0
  std::vector<uint8_t> raw;
  raw.reserve(size_t(h) * (size_t(w) * 4 + 1));
  for (int y = 0; y < h; ++y) {
    raw.push_back(0);
    raw.insert(raw.end(), rgba + size_t(y) * w * 4, rgba + size_t(y + 1) * w * 4);
  }
  // zlib stream of stored blocks
  std::vector<uint8_t> z = {0x78, 0x01};
  size_t pos = 0;
  while (pos < raw.size()) {
    const size_t n = std::min<size_t>(65535, raw.size() - pos);
    const bool last = pos + n == raw.size();
    z.push_back(last ? 1 : 0);
    z.push_back(uint8_t(n & 0xFF));
    z.push_back(uint8_t(n >> 8));
    z.push_back(uint8_t(~n & 0xFF));
    z.push_back(uint8_t((~n >> 8) & 0xFF));
    z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
    pos += n;
  }
  uint32_t a = 1, b = 0;
  for (uint8_t c : raw) {
    a = (a + c) % 65521u;
    b = (b + a) % 65521u;
  }
  png_put32(z, (b << 16) | a);
  png_chunk(f, "IDAT", z);
  png_chunk(f, "IEND", {});
  std::fclose(f);
  return true;
}

}  // namespace blt2::tools
