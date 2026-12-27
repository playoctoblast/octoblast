// app20/lansrv/src/seed_wire.cpp -- see seed_wire.h (net/blt2-net/src/seed_wire.rs, function for function).
#include "seed_wire.h"

#include <cstring>

namespace lansrv::seed {

using wmnet::Reader;
using wmnet::Writer;

SeedRec SeedRec::make_open(const SeedOpen& o) {
  SeedRec r;
  r.sub = sub::OPEN;
  r.open = o;
  return r;
}
SeedRec SeedRec::make_data(uint32_t xfer, uint32_t offset, std::vector<uint8_t> data) {
  SeedRec r;
  r.sub = sub::DATA;
  r.xfer = xfer;
  r.offset = offset;
  r.data = std::move(data);
  return r;
}
SeedRec SeedRec::make_end(uint32_t xfer, uint32_t size) {
  SeedRec r;
  r.sub = sub::END;
  r.xfer = xfer;
  r.size = size;
  return r;
}
SeedRec SeedRec::make_status(uint8_t code, uint32_t xfer, uint32_t ds_epoch, uint32_t n) {
  SeedRec r;
  r.sub = sub::STATUS;
  r.code = code;
  r.xfer = xfer;
  r.ds_epoch = ds_epoch;
  r.n = n;
  return r;
}
SeedRec SeedRec::make_ready(uint32_t ds_epoch, uint32_t n) {
  SeedRec r;
  r.sub = sub::READY;
  r.ds_epoch = ds_epoch;
  r.n = n;
  return r;
}

bool SeedRec::operator==(const SeedRec& o) const {
  if (sub != o.sub) return false;
  switch (sub) {
    case sub::OPEN: return open == o.open;
    case sub::DATA: return xfer == o.xfer && offset == o.offset && data == o.data;
    case sub::END: return xfer == o.xfer && size == o.size;
    case sub::STATUS: return code == o.code && xfer == o.xfer && ds_epoch == o.ds_epoch && n == o.n;
    case sub::READY: return ds_epoch == o.ds_epoch && n == o.n;
    default: return true;
  }
}

std::vector<uint8_t> SeedRec::encode_body() const {
  std::vector<uint8_t> b;
  Writer w(b);
  switch (sub) {
    case sub::OPEN:
      w.u8(sub::OPEN);
      w.u8(open.box_kind);
      w.u8(open.point);
      w.u8(0);
      w.u32(open.xfer);
      w.u32(open.ds_epoch);
      w.u32(open.n);
      w.u32(open.size);
      w.bytes(open.sha256.data(), 32);
      w.u32(open.base_epoch);
      w.u32(open.base_n);
      w.bytes(open.watch8.data(), 8);
      w.u32(0);
      break;
    case sub::DATA:
      w.u8(sub::DATA);
      w.u8(0);
      w.u16(0);
      w.u32(xfer);
      w.u32(offset);
      w.bytes(data);
      break;
    case sub::END:
      w.u8(sub::END);
      w.u8(0);
      w.u16(0);
      w.u32(xfer);
      w.u32(size);
      w.u32(0);
      break;
    case sub::STATUS:
      w.u8(sub::STATUS);
      w.u8(code);
      w.u16(0);
      w.u32(xfer);
      w.u32(ds_epoch);
      w.u32(n);
      break;
    case sub::READY:
      w.u8(sub::READY);
      w.u8(0);
      w.u16(0);
      w.u32(ds_epoch);
      w.u32(n);
      w.u32(0);
      break;
    default:
      break;
  }
  return b;
}

bool SeedRec::decode_body(const uint8_t* body, size_t len, SeedRec* out) {
  Reader r(body, len);
  SeedRec rec;
  rec.sub = r.u8();
  if (!r.ok) return false;
  const uint8_t* q = nullptr;
  switch (rec.sub) {
    case sub::OPEN: {
      SeedOpen& o = rec.open;
      o.box_kind = r.u8();
      o.point = r.u8();
      if (r.u8() != 0 || !r.ok) return false;   // open flags
      o.xfer = r.u32();
      o.ds_epoch = r.u32();
      o.n = r.u32();
      o.size = r.u32();
      if (!r.take(32, &q)) return false;
      std::memcpy(o.sha256.data(), q, 32);
      o.base_epoch = r.u32();
      o.base_n = r.u32();
      if (!r.take(8, &q)) return false;
      std::memcpy(o.watch8.data(), q, 8);
      if (r.u32() != 0 || !r.ok) return false;   // open reserved
      if (o.box_kind != box_kind::FULL && o.box_kind != box_kind::DELTA) return false;
      if (o.point != point::J && o.point != point::R && o.point != point::P) return false;
      // a round start is always the base (full); a replay point always a delta; a full container names no base
      if (o.point == point::R && o.box_kind != box_kind::FULL) return false;
      if (o.point == point::P && o.box_kind != box_kind::DELTA) return false;
      if (!(o.box_kind == box_kind::DELTA || (o.base_epoch == 0 && o.base_n == 0))) return false;
      if (size_t(o.size) < SEED_BOX_HEAD) return false;
      break;
    }
    case sub::DATA: {
      const uint8_t a = r.u8();
      const uint16_t b = r.u16();
      if (!r.ok || a != 0 || b != 0) return false;   // data reserved
      rec.xfer = r.u32();
      rec.offset = r.u32();
      if (!r.ok) return false;
      rec.data.assign(body + r.pos, body + len);
      if (rec.data.empty() || rec.data.size() > SEED_DATA_MAX) return false;
      if (uint64_t(rec.offset) + rec.data.size() > 0xFFFFFFFFull) return false;   // data offset
      *out = std::move(rec);
      return true;
    }
    case sub::END: {
      const uint8_t a = r.u8();
      const uint16_t b = r.u16();
      if (!r.ok || a != 0 || b != 0) return false;
      rec.xfer = r.u32();
      rec.size = r.u32();
      if (r.u32() != 0 || !r.ok) return false;
      break;
    }
    case sub::STATUS: {
      rec.code = r.u8();
      if (r.u16() != 0 || !r.ok) return false;
      if (rec.code > status::MAX) return false;
      rec.xfer = r.u32();
      rec.ds_epoch = r.u32();
      rec.n = r.u32();
      if (!r.ok) return false;
      break;
    }
    case sub::READY: {
      const uint8_t a = r.u8();
      const uint16_t b = r.u16();
      if (!r.ok || a != 0 || b != 0) return false;
      rec.ds_epoch = r.u32();
      rec.n = r.u32();
      if (r.u32() != 0 || !r.ok) return false;
      break;
    }
    default:
      return false;
  }
  if (r.remaining() != 0) return false;   // length
  *out = std::move(rec);
  return true;
}

namespace {

// Rust's String::from_utf8 (strict UTF-8: no overlong forms, no surrogates, at most U+10FFFF)
bool utf8_strict(const uint8_t* p, size_t n) {
  size_t i = 0;
  while (i < n) {
    const uint8_t c = p[i];
    if (c < 0x80) {
      ++i;
      continue;
    }
    size_t k = 0;
    uint32_t cp = 0, min = 0;
    if ((c & 0xE0) == 0xC0) {
      k = 1;
      cp = c & 0x1F;
      min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
      k = 2;
      cp = c & 0x0F;
      min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
      k = 3;
      cp = c & 0x07;
      min = 0x10000;
    } else {
      return false;
    }
    for (size_t j = 1; j <= k; ++j) {
      if (i + j >= n) return false;
      const uint8_t x = p[i + j];
      if ((x & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (x & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    i += k + 1;
  }
  return true;
}

uint16_t u16_at(const std::vector<uint8_t>& b, size_t o) { return uint16_t(b[o] | (b[o + 1] << 8)); }
uint32_t u32_at(const std::vector<uint8_t>& b, size_t o) {
  return uint32_t(b[o]) | (uint32_t(b[o + 1]) << 8) | (uint32_t(b[o + 2]) << 16) | (uint32_t(b[o + 3]) << 24);
}

}  // namespace

std::optional<BoxHead> box_head(const std::vector<uint8_t>& b) {
  if (b.size() < SEED_BOX_HEAD || std::memcmp(b.data(), "B2DZ", 4) != 0) return std::nullopt;
  BoxHead h;
  h.version = u16_at(b, 4);
  h.kind = b[8];
  h.point = b[9];
  h.epoch = u32_at(b, 12);
  h.n = u32_at(b, 16);
  h.base_epoch = u32_at(b, 56);
  h.base_n = u32_at(b, 60);
  h.total = u32_at(b, 108);
  h.ls = b[104];
  h.lc = b[105];
  h.lg = b[106];
  return h;
}

std::optional<std::string> box_game_sha1(const std::vector<uint8_t>& b, const BoxHead& h) {
  const size_t at = SEED_BOX_HEAD + size_t(h.ls) + size_t(h.lc);
  const size_t end = at + size_t(h.lg);
  if (b.size() < end) return std::nullopt;
  if (!utf8_strict(b.data() + at, end - at)) return std::nullopt;
  return std::string(reinterpret_cast<const char*>(b.data() + at), end - at);
}

std::optional<uint8_t> box_check(const BoxHead& h, const SeedOpen& o) {
  const uint8_t header_point = o.point == point::P ? point::R : o.point;   // 3.7 Y-NOKTA: a replay point names a round start
  const bool ok = h.version == 1 && h.kind == o.box_kind && h.point == header_point && h.epoch == o.ds_epoch && h.n == o.n &&
                  (h.kind != box_kind::DELTA || (h.base_epoch == o.base_epoch && h.base_n == o.base_n)) && h.total == o.size;
  if (ok) return std::nullopt;
  return status::HEADER;
}

std::string hex(const uint8_t* b, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    s.push_back(d[b[i] >> 4]);
    s.push_back(d[b[i] & 15]);
  }
  return s;
}

}  // namespace lansrv::seed
