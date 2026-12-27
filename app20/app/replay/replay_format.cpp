// app20/app/replay/replay_format.cpp -- .blt2rep v1 encoders and decoders (task H). Owner: task H.
#include "app/replay/replay_format.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "app/json.h"
#include "zstd.h"

namespace blt2::replay::fmt {

namespace json = blt2::app::json;

namespace {

int popcount8(uint32_t v) {
  int c = 0;
  for (v &= 0xFFu; v != 0; v &= v - 1) ++c;
  return c;
}

bool tag_ok(const std::string& t) {
  if (t.empty() || t.size() > kMaxTagLen) return false;
  for (char ch : t) {
    if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
  }
  return true;
}

bool is_hexdigit(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// [REPLAY-FMT] strict UTF-8 (no overlong forms, no surrogates, <= U+10FFFF)
bool utf8_valid(const uint8_t* p, size_t n) {
  size_t i = 0;
  while (i < n) {
    const uint8_t c = p[i];
    size_t len = 0;
    uint32_t cp = 0;
    if (c < 0x80) {
      ++i;
      continue;
    } else if ((c & 0xE0) == 0xC0) {
      len = 2, cp = c & 0x1Fu;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3, cp = c & 0x0Fu;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4, cp = c & 0x07u;
    } else {
      return false;
    }
    if (n - i < len) return false;
    for (size_t k = 1; k < len; ++k) {
      if ((p[i + k] & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (p[i + k] & 0x3Fu);
    }
    if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
        (cp >= 0xD800 && cp <= 0xDFFF))
      return false;
    i += len;
  }
  return true;
}

}  // namespace

uint32_t crc32(const void* data, size_t n, uint32_t crc) {
  static uint32_t table[256];
  static const bool init = [] {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    return true;
  }();
  (void)init;
  const uint8_t* d = static_cast<const uint8_t*>(data);
  crc = ~crc;
  for (size_t i = 0; i < n; ++i) crc = table[(crc ^ d[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

void put_u16(Bytes& o, uint16_t v) {
  o.push_back(uint8_t(v));
  o.push_back(uint8_t(v >> 8));
}
void put_u32(Bytes& o, uint32_t v) {
  for (int i = 0; i < 4; ++i) o.push_back(uint8_t(v >> (8 * i)));
}
void put_u64(Bytes& o, uint64_t v) {
  for (int i = 0; i < 8; ++i) o.push_back(uint8_t(v >> (8 * i)));
}
void put_varint(Bytes& o, uint64_t v) {
  while (v >= 0x80) {
    o.push_back(uint8_t(v | 0x80));
    v >>= 7;
  }
  o.push_back(uint8_t(v));
}
uint16_t get_u16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t get_u32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
uint64_t get_u64(const uint8_t* p) { return uint64_t(get_u32(p)) | (uint64_t(get_u32(p + 4)) << 32); }

const uint8_t* Cursor::take(size_t n) {
  if (!ok || size_t(end - p) < n) {
    ok = false;
    return nullptr;
  }
  const uint8_t* r = p;
  p += n;
  return r;
}
uint8_t Cursor::u8() {
  const uint8_t* q = take(1);
  return q ? q[0] : 0;
}
uint16_t Cursor::u16() {
  const uint8_t* q = take(2);
  return q ? get_u16(q) : 0;
}
uint32_t Cursor::u32() {
  const uint8_t* q = take(4);
  return q ? get_u32(q) : 0;
}
uint64_t Cursor::u64() {
  const uint8_t* q = take(8);
  return q ? get_u64(q) : 0;
}
uint32_t Cursor::varint32() {
  uint64_t v = 0;
  for (int i = 0; i < 5; ++i) {
    const uint8_t* q = take(1);
    if (q == nullptr) return 0;
    v |= uint64_t(q[0] & 0x7F) << (7 * i);
    if ((q[0] & 0x80) == 0) {
      // shortest form only (a trailing zero group is an overlong encoding), and it must fit 32 bits
      if ((i > 0 && q[0] == 0) || v > 0xFFFFFFFFull) break;
      return uint32_t(v);
    }
  }
  ok = false;
  return 0;
}

// ── header ──

std::string header_json(const ReplayHeader& h) {
  using json::Value;
  Value o = Value::object();
  o.set("format", Value(h.format));
  if (h.format_rev > 1) o.set("format_rev", Value(h.format_rev));   // [REPLAY-FMT] absent = rev 1 (3.1 and older files)
  o.set("app_version", Value(h.app_version));
  o.set("static_id", Value(h.static_id));
  o.set("class_id", Value(h.class_id));
  o.set("engine", Value(h.engine));
  o.set("channel", Value(h.channel));
  o.set("created_unix", Value(int64_t(h.created_unix)));
  o.set("room_name", Value(h.room_name));
  o.set("room_kind", Value(h.room_kind));
  Value ls = Value::array();
  for (int s : h.local_slots) ls.push(Value(s));
  o.set("local_slots", std::move(ls));
  Value pl = Value::array();
  for (const ReplayPlayer& p : h.players) {
    Value e = Value::object();
    e.set("slot", Value(p.slot));
    e.set("name", Value(p.name));
    if (p.aid >= 0 && p.aid < 8) e.set("aid", Value(p.aid));   // [REPLAY-FMT, optional] B5's portable header names it too
    pl.push(std::move(e));
  }
  o.set("players", std::move(pl));
  o.set("input_delay_L", Value(h.input_delay_L));
  if (!h.sim_static.empty() && !h.sim_class.empty()) {   // [REPLAY-SIMID, rev 3] both or neither
    o.set("sim_static", Value(h.sim_static));
    o.set("sim_class", Value(h.sim_class));
  }
  return json::dump(o);
}

bool parse_header_json(const std::string& text, ReplayHeader* h, bool* future, std::string* detail) {
  *future = false;
  json::Value v;
  std::string err;
  if (!json::parse(text, v, &err) || !v.is_object()) {
    if (detail) *detail = "header JSON: " + (err.empty() ? std::string("not an object") : err);
    return false;
  }
  const json::Value& f = v["format"];
  if (!f.is_int() || f.as_int() < 1) {
    if (detail) *detail = "header: no format";
    return false;
  }
  if (f.as_int() > kFormatVersion) {
    *future = true;
    if (detail) *detail = "header: format " + std::to_string(f.as_int());
    return false;
  }
  ReplayHeader r;
  r.format = int(f.as_int());
  {   // [REPLAY-FMT] a revision is informative (additive); a missing or odd value reads as rev 1
    const json::Value& fr = v["format_rev"];
    r.format_rev = fr.is_int() && fr.as_int() >= 1 && fr.as_int() <= 1000 ? int(fr.as_int()) : 1;
  }
  r.app_version = v["app_version"].as_string();
  r.static_id = v["static_id"].as_string();
  r.class_id = v["class_id"].as_string();
  r.engine = v["engine"].as_string();
  r.channel = v["channel"].as_string();
  r.created_unix = v["created_unix"].as_int(0);
  r.room_name = v["room_name"].as_string();
  r.room_kind = v["room_kind"].as_string();
  for (const json::Value& s : v["local_slots"].items()) {
    if (s.is_int() && s.as_int() >= 0 && s.as_int() < 8) r.local_slots.push_back(int(s.as_int()));
  }
  for (const json::Value& p : v["players"].items()) {
    if (!p.is_object() || !p["slot"].is_int() || p["slot"].as_int() < 0 || p["slot"].as_int() >= 8) continue;
    ReplayPlayer pl{int(p["slot"].as_int()), p["name"].as_string()};
    const json::Value& aid = p["aid"];   // [REPLAY-FMT, optional] 0..7, anything else ignored
    if (aid.is_int() && aid.as_int() >= 0 && aid.as_int() < 8) pl.aid = int(aid.as_int());
    r.players.push_back(std::move(pl));
  }
  r.input_delay_L = int(v["input_delay_L"].as_int(-1));
  r.sim_static = v["sim_static"].as_string();   // [REPLAY-SIMID, rev 3]
  r.sim_class = v["sim_class"].as_string();
  // identities are 64 hex characters when present; anything else is treated as "unknown" (never equal to a real one)
  for (std::string* id : {&r.static_id, &r.class_id, &r.sim_static, &r.sim_class}) {
    bool hex = id->size() == 64;
    for (char c : *id) hex = hex && is_hexdigit(c);
    if (!hex) id->clear();
  }
  if (r.sim_static.empty() || r.sim_class.empty()) r.sim_static.clear(), r.sim_class.clear();   // both or neither
  *h = std::move(r);
  return true;
}

Bytes encode_prefix(const ReplayHeader& h) {
  const std::string js = header_json(h);
  Bytes o(kMagic, kMagic + 8);
  put_u32(o, uint32_t(js.size()));
  put_u32(o, crc32(js.data(), js.size()));
  o.insert(o.end(), js.begin(), js.end());
  return o;
}

HeaderResult peek_prefix(const uint8_t* p, size_t n, uint32_t* header_len) {
  if (n < 8) return n == 0 || std::memcmp(p, kMagic, n < 7 ? n : 7) != 0 ? HeaderResult::NotReplay : HeaderResult::Truncated;
  if (std::memcmp(p, kMagic, 7) != 0) return HeaderResult::NotReplay;
  if (p[7] >= '2' && p[7] <= '9') return HeaderResult::FutureFormat;
  if (p[7] != kMagic[7]) return HeaderResult::NotReplay;
  if (n < kPrefixFixed) return HeaderResult::Truncated;
  const uint32_t len = get_u32(p + 8);
  if (len == 0 || len > kMaxHeaderBytes) return HeaderResult::BadHeader;
  *header_len = len;
  return HeaderResult::Ok;
}

HeaderResult decode_prefix(const uint8_t* p, size_t n, ReplayHeader* h, size_t* prefix_len, std::string* detail) {
  uint32_t len = 0;
  const HeaderResult r = peek_prefix(p, n, &len);
  if (r != HeaderResult::Ok) return r;
  if (n < kPrefixFixed + len) return HeaderResult::Truncated;
  const uint8_t* js = p + kPrefixFixed;
  if (crc32(js, len) != get_u32(p + 12)) {
    if (detail) *detail = "header crc";
    return HeaderResult::BadHeader;
  }
  bool future = false;
  if (!parse_header_json(std::string(reinterpret_cast<const char*>(js), len), h, &future, detail)) {
    return future ? HeaderResult::FutureFormat : HeaderResult::BadHeader;
  }
  *prefix_len = kPrefixFixed + len;
  return HeaderResult::Ok;
}

// ── chunks ──

ChunkHead decode_chunk_head(const uint8_t* p) {
  ChunkHead h;
  h.fourcc = get_u32(p);
  h.raw_len = get_u32(p + 4);
  h.comp_len = get_u32(p + 8);
  h.crc = get_u32(p + 12);
  return h;
}

bool chunk_head_sane(const ChunkHead& h) {
  return h.raw_len <= kMaxChunkBytes && h.comp_len > 0 && h.comp_len <= ZSTD_compressBound(size_t(kMaxChunkBytes));
}

uint32_t chunk_crc(uint32_t fourcc_v, const uint8_t* raw, size_t n) {
  Bytes t;
  put_u32(t, fourcc_v);
  return crc32(raw, n, crc32(t.data(), t.size()));
}

bool encode_chunk(uint32_t fourcc_v, const uint8_t* raw, size_t n, int level, Bytes& out, void* cctx) {
  if (n > kMaxChunkBytes) return false;
  const size_t bound = ZSTD_compressBound(n);
  const size_t at = out.size();
  out.resize(at + kChunkHead + bound);
  uint8_t* dst = out.data() + at + kChunkHead;
  const size_t c = cctx != nullptr ? ZSTD_compressCCtx(static_cast<ZSTD_CCtx*>(cctx), dst, bound, raw, n, level)
                                   : ZSTD_compress(dst, bound, raw, n, level);
  if (ZSTD_isError(c)) {
    out.resize(at);
    return false;
  }
  out.resize(at + kChunkHead + c);
  Bytes head;
  put_u32(head, fourcc_v);
  put_u32(head, uint32_t(n));
  put_u32(head, uint32_t(c));
  put_u32(head, chunk_crc(fourcc_v, raw, n));
  std::memcpy(out.data() + at, head.data(), kChunkHead);
  return true;
}

bool decode_chunk_payload(const ChunkHead& h, const uint8_t* comp, Bytes* raw, void* dctx) {
  if (!chunk_head_sane(h)) return false;
  // one whole frame, exactly comp_len long, announcing exactly raw_len bytes: checked before allocating anything
  if (ZSTD_findFrameCompressedSize(comp, h.comp_len) != h.comp_len) return false;
  const unsigned long long cs = ZSTD_getFrameContentSize(comp, h.comp_len);
  if (cs == ZSTD_CONTENTSIZE_UNKNOWN || cs == ZSTD_CONTENTSIZE_ERROR || cs != h.raw_len) return false;
  raw->resize(h.raw_len);
  // ZSTD_decompress* refuse a NULL destination for an empty frame on some versions: give it one byte of room
  uint8_t dummy = 0;
  uint8_t* dst = h.raw_len != 0 ? raw->data() : &dummy;
  const size_t cap = h.raw_len != 0 ? h.raw_len : 1;
  const size_t d = dctx != nullptr ? ZSTD_decompressDCtx(static_cast<ZSTD_DCtx*>(dctx), dst, cap, comp, h.comp_len)
                                   : ZSTD_decompress(dst, cap, comp, h.comp_len);
  if (ZSTD_isError(d) || d != h.raw_len) return false;
  return chunk_crc(h.fourcc, raw->data(), raw->size()) == h.crc;
}

// ── SEED ──

Bytes encode_seed(const SeedPoint& at, const std::vector<SeedBlob>& blobs) {
  size_t total = 13;
  for (const SeedBlob& b : blobs) total += 1 + b.tag.size() + 4 + b.bytes.size();
  Bytes o;
  o.reserve(total);
  put_u32(o, at.ds_epoch);
  put_u32(o, at.next_n);
  put_u32(o, at.frame);
  o.push_back(uint8_t(blobs.size()));
  for (const SeedBlob& b : blobs) {
    o.push_back(uint8_t(b.tag.size()));
    o.insert(o.end(), b.tag.begin(), b.tag.end());
    put_u32(o, uint32_t(b.bytes.size()));
    o.insert(o.end(), b.bytes.begin(), b.bytes.end());
  }
  return o;
}

bool decode_seed(const uint8_t* p, size_t n, SeedPoint* at, std::vector<SeedBlob>* blobs, std::vector<std::string>* tags) {
  Cursor c{p, p + n};
  SeedPoint s;
  s.ds_epoch = c.u32();
  s.next_n = c.u32();
  s.frame = c.u32();
  const int count = c.u8();
  if (!c.ok || count < 1 || count > kMaxSeedBlobs) return false;
  if (blobs) blobs->clear();
  std::vector<std::string> seen;
  bool in_place = false;
  uint32_t in_place_from = 0;
  for (int i = 0; i < count; ++i) {
    const uint8_t tl = c.u8();
    const uint8_t* tp = c.take(tl);
    if (!c.ok) return false;
    const std::string tag(reinterpret_cast<const char*>(tp), tl);
    if (!tag_ok(tag)) return false;
    const uint32_t len = c.u32();
    const uint8_t* bp = c.take(len);
    if (!c.ok) return false;
    if (blobs) blobs->push_back(SeedBlob{tag, Bytes(bp, bp + len)});
    seen.push_back(tag);
    if (tag == kInPlaceTag && len == 4) {   // [DURUM-TEKRAR] DC-4 (any other length: not a load point, ignored)
      in_place = true;
      in_place_from = uint32_t(bp[0]) | uint32_t(bp[1]) << 8 | uint32_t(bp[2]) << 16 | uint32_t(bp[3]) << 24;
    }
  }
  if (c.left() != 0) return false;
  if (at) {
    *at = s;
    at->in_place = in_place && s.next_n > 0 && in_place_from >= s.next_n - 1u;   // [DURUM-TEKRAR] loaded at or after its set
    at->in_place_from = at->in_place ? in_place_from : 0;
  }
  if (tags) *tags = std::move(seen);
  return true;
}

// ── [DURUM-TEKRAR] RPNT ──

bool encode_point(const PointInfo& info, const Bytes& lc, const Bytes& meta, const Bytes& patch, std::vector<Bytes>* pieces) {
  pieces->clear();
  if (lc.size() > kPointTextMax || meta.size() > kPointTextMax || patch.empty() || patch.size() > kMaxPointDelta ||
      patch.size() != info.delta_len || info.state_len == 0 || info.state_len > kMaxStateBytes ||
      (info.base != PointBase::Seed && info.base != PointBase::Previous))
    return false;
  const size_t count = (patch.size() + kPointPieceBytes - 1) / kPointPieceBytes;
  if (count < 1 || count > kMaxPointPieces) return false;
  for (size_t k = 0; k < count; ++k) {
    const size_t off = k * kPointPieceBytes;
    const size_t len = std::min(kPointPieceBytes, patch.size() - off);
    Bytes o;
    o.reserve(kPointHead + 4 + (k == 0 ? lc.size() + meta.size() : 0) + len);
    o.push_back(kPointVersion);
    o.push_back(uint8_t(k));
    o.push_back(uint8_t(count));
    o.push_back(uint8_t(info.base));
    put_u32(o, info.ds_epoch);
    put_u32(o, info.mark_n);
    put_u32(o, info.frame);
    put_u32(o, info.ordinal);
    put_u32(o, info.base_epoch);
    put_u32(o, info.base_n);
    put_u32(o, info.state_len);
    put_u32(o, info.delta_len);
    put_u32(o, uint32_t(off));
    const Bytes empty;
    const Bytes& l = k == 0 ? lc : empty;
    const Bytes& m = k == 0 ? meta : empty;
    put_u16(o, uint16_t(l.size()));
    o.insert(o.end(), l.begin(), l.end());
    put_u16(o, uint16_t(m.size()));
    o.insert(o.end(), m.begin(), m.end());
    o.insert(o.end(), patch.begin() + std::ptrdiff_t(off), patch.begin() + std::ptrdiff_t(off + len));
    if (o.size() > kPointRawMax) return false;
    pieces->push_back(std::move(o));
  }
  return true;
}

bool decode_point_piece(const uint8_t* p, size_t n, PointPiece* out) {
  if (n > kPointRawMax) return false;
  Cursor c{p, p + n};
  PointPiece r;
  if (c.u8() != kPointVersion) return false;
  r.piece = c.u8();
  r.pieces = c.u8();
  const uint8_t base = c.u8();
  r.info.ds_epoch = c.u32();
  r.info.mark_n = c.u32();
  r.info.frame = c.u32();
  r.info.ordinal = c.u32();
  r.info.base_epoch = c.u32();
  r.info.base_n = c.u32();
  r.info.state_len = c.u32();
  r.info.delta_len = c.u32();
  r.offset = c.u32();
  const uint16_t ll = c.u16();
  const uint8_t* lp = c.take(ll);
  const uint16_t ml = c.u16();
  const uint8_t* mp = c.take(ml);
  if (!c.ok) return false;
  if (base != uint8_t(PointBase::Seed) && base != uint8_t(PointBase::Previous)) return false;
  r.info.base = PointBase(base);
  if (r.pieces < 1 || r.pieces > kMaxPointPieces || r.piece >= r.pieces) return false;
  if (r.info.state_len == 0 || r.info.state_len > kMaxStateBytes || r.info.delta_len == 0 || r.info.delta_len > kMaxPointDelta)
    return false;
  if (ll > kPointTextMax || ml > kPointTextMax || (r.piece != 0 && (ll != 0 || ml != 0))) return false;
  if (r.info.ordinal >= kPointSeedEvery * 65536u) return false;
  // the pieces cover the patch in order, kPointPieceBytes each but the last
  const uint64_t want_off = uint64_t(r.piece) * kPointPieceBytes;
  const size_t len = c.left();
  if (r.offset != want_off || want_off >= r.info.delta_len || len == 0 ||
      len != std::min<uint64_t>(kPointPieceBytes, r.info.delta_len - want_off))
    return false;
  if ((uint64_t(r.info.delta_len) + kPointPieceBytes - 1) / kPointPieceBytes != r.pieces) return false;
  r.lc.assign(lp, lp + ll);
  r.meta.assign(mp, mp + ml);
  const uint8_t* dp = c.take(len);
  r.data.assign(dp, dp + len);
  *out = std::move(r);
  return true;
}

bool patch_encode(const Bytes& base, const Bytes& target, int level, Bytes* out) {
  out->clear();
  if (base.empty() || target.empty() || base.size() > kMaxStateBytes || target.size() > kMaxStateBytes) return false;
  ZSTD_CCtx* c = ZSTD_createCCtx();
  if (c == nullptr) return false;
  size_t r = ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, level);
  if (!ZSTD_isError(r)) r = ZSTD_CCtx_setParameter(c, ZSTD_c_windowLog, kPointWindowLog);
  if (!ZSTD_isError(r)) r = ZSTD_CCtx_setParameter(c, ZSTD_c_enableLongDistanceMatching, 1);
  if (!ZSTD_isError(r)) r = ZSTD_CCtx_setParameter(c, ZSTD_c_contentSizeFlag, 1);
  if (!ZSTD_isError(r)) r = ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1);
  if (!ZSTD_isError(r)) r = ZSTD_CCtx_refPrefix(c, base.data(), base.size());
  if (!ZSTD_isError(r)) {
    out->resize(ZSTD_compressBound(target.size()));
    r = ZSTD_compress2(c, out->data(), out->size(), target.data(), target.size());
  }
  ZSTD_freeCCtx(c);
  if (ZSTD_isError(r)) {
    out->clear();
    return false;
  }
  out->resize(r);
  return true;
}

bool patch_decode(const Bytes& base, const uint8_t* patch, size_t n, uint32_t raw_len, Bytes* out) {
  out->clear();
  if (base.empty() || n == 0 || raw_len == 0 || raw_len > kMaxStateBytes) return false;
  const unsigned long long fcs = ZSTD_getFrameContentSize(patch, n);
  if (fcs == ZSTD_CONTENTSIZE_ERROR || fcs == ZSTD_CONTENTSIZE_UNKNOWN || fcs != raw_len) return false;
  if (ZSTD_findFrameCompressedSize(patch, n) != n) return false;   // exactly one frame
  ZSTD_DCtx* d = ZSTD_createDCtx();
  if (d == nullptr) return false;
  size_t r = ZSTD_DCtx_setParameter(d, ZSTD_d_windowLogMax, kPointWindowLog);
  if (!ZSTD_isError(r)) r = ZSTD_DCtx_refPrefix(d, base.data(), base.size());
  if (!ZSTD_isError(r)) {
    out->resize(raw_len);
    r = ZSTD_decompressDCtx(d, out->data(), out->size(), patch, n);   // the frame's checksum is verified here
  }
  ZSTD_freeDCtx(d);
  if (ZSTD_isError(r) || r != raw_len) {
    out->clear();
    return false;
  }
  return true;
}

// ── TICK ──

bool tick_valid(const ReplayTick& t) {
  if (t.recv_bitmap > 0xFF || t.data_len > kMaxSetBytes) return false;
  const size_t want = size_t(popcount8(t.recv_bitmap)) * t.data_len;
  return want <= kMaxSetBytes && t.data.size() == want;
}

bool tick_after(const ReplayTick& prev, const ReplayTick& t) {
  if (t.frame < prev.frame) return false;
  if (t.ds_epoch != prev.ds_epoch) return t.ds_epoch > prev.ds_epoch;
  return t.n > prev.n;
}

void TickEncoder::reset() { *this = TickEncoder(); }

void TickEncoder::add(const ReplayTick& t, Bytes& body) {
  const bool e = first_ || t.ds_epoch != epoch_;
  const bool b = first_ || uint8_t(t.recv_bitmap) != bitmap_;
  const bool l = first_ || t.data_len != len_;
  put_varint(body, e ? t.n : t.n - n_);
  put_varint(body, t.frame - (first_ ? 0u : frame_));
  body.push_back(uint8_t((e ? 1 : 0) | (b ? 2 : 0) | (l ? 4 : 0)));
  if (e) put_varint(body, t.ds_epoch);
  if (b) body.push_back(uint8_t(t.recv_bitmap));
  if (l) put_varint(body, t.data_len);
  body.insert(body.end(), t.data.begin(), t.data.end());
  first_ = false;
  epoch_ = t.ds_epoch, n_ = t.n, frame_ = t.frame;
  bitmap_ = uint8_t(t.recv_bitmap), len_ = t.data_len;
  ++count_;
}

Bytes tick_payload(uint32_t count, const Bytes& body) {
  Bytes o;
  o.reserve(body.size() + 5);
  put_varint(o, count);
  o.insert(o.end(), body.begin(), body.end());
  return o;
}

bool decode_ticks(const uint8_t* p, size_t n, ReplayTick* prev, bool* have_prev, std::vector<ReplayTick>* out, uint32_t* count_out) {
  Cursor c{p, p + n};
  const uint32_t count = c.varint32();
  if (!c.ok || count < 1 || count > kMaxTicksPerChunk) return false;
  ReplayTick cur;
  uint8_t bitmap = 0;
  uint16_t len = 0;
  bool have = *have_prev;
  ReplayTick last = *prev;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t a = c.varint32();
    const uint32_t dframe = c.varint32();
    const uint8_t flags = c.u8();
    if (!c.ok || (flags & ~7u) != 0) return false;
    const bool e = (flags & 1) != 0, b = (flags & 2) != 0, l = (flags & 4) != 0;
    if (i == 0 && !(e && b && l)) return false;   // every chunk stands on its own
    if (e) {
      const uint32_t ep = c.varint32();
      if (i > 0 && ep <= cur.ds_epoch) return false;
      cur.ds_epoch = ep;
      cur.n = a;
    } else {
      if (a == 0 || uint64_t(cur.n) + a > 0xFFFFFFFFull) return false;
      cur.n += a;
    }
    const uint64_t fr = (i == 0 ? 0 : uint64_t(cur.frame)) + dframe;
    if (fr > 0xFFFFFFFFull) return false;
    cur.frame = uint32_t(fr);
    if (b) bitmap = c.u8();
    if (l) {
      const uint32_t dl = c.varint32();
      if (dl > kMaxSetBytes) return false;
      len = uint16_t(dl);
    }
    if (!c.ok) return false;
    const size_t sz = size_t(popcount8(bitmap)) * len;
    if (sz > kMaxSetBytes) return false;
    const uint8_t* d = c.take(sz);
    if (d == nullptr) return false;
    cur.recv_bitmap = bitmap;
    cur.data_len = len;
    if (have && !tick_after(last, cur)) return false;
    if (out) {
      cur.data.assign(d, d + sz);
      out->push_back(cur);
    }
    last.ds_epoch = cur.ds_epoch, last.n = cur.n, last.frame = cur.frame;
    have = true;
  }
  if (c.left() != 0) return false;
  prev->ds_epoch = last.ds_epoch, prev->n = last.n, prev->frame = last.frame;
  *have_prev = have;
  if (count_out) *count_out = count;
  return true;
}

// ── MARK / END ──

Bytes encode_marks(const std::vector<ReplayMark>& m) {
  Bytes o;
  put_varint(o, m.size());
  for (const ReplayMark& k : m) {
    put_u32(o, k.ds_epoch);
    put_u32(o, k.n);
    o.push_back(uint8_t(k.kind));
    o.push_back(k.slot);
  }
  return o;
}

bool decode_marks(const uint8_t* p, size_t n, std::vector<ReplayMark>* out) {
  Cursor c{p, p + n};
  const uint32_t count = c.varint32();
  if (!c.ok || count < 1 || count > kMaxMarksPerChunk) return false;
  std::vector<ReplayMark> v;
  for (uint32_t i = 0; i < count; ++i) {
    ReplayMark m;
    m.ds_epoch = c.u32();
    m.n = c.u32();
    m.kind = MarkKind(c.u8());
    m.slot = c.u8();
    if (!c.ok) return false;
    v.push_back(m);
  }
  if (c.left() != 0) return false;
  if (out) out->insert(out->end(), v.begin(), v.end());
  return true;
}

// ── SEAT [REPLAY-FMT] ──

std::vector<SeatEntry> clean_seats(std::vector<SeatEntry> in) {
  std::vector<SeatEntry> out;
  bool seen[8] = {false, false, false, false, false, false, false, false};
  for (SeatEntry& e : in) {
    if (e.aid >= 8 || e.slot >= 8 || seen[e.aid] || out.size() >= 8) continue;
    seen[e.aid] = true;
    std::string& nm = e.name;
    if (nm.size() > kMaxSeatName) {
      size_t cut = kMaxSeatName;
      while (cut > 0 && (uint8_t(nm[cut]) & 0xC0) == 0x80) --cut;   // never inside a character
      nm.resize(cut);
    }
    if (!utf8_valid(reinterpret_cast<const uint8_t*>(nm.data()), nm.size())) nm.clear();
    out.push_back(std::move(e));
  }
  std::sort(out.begin(), out.end(), [](const SeatEntry& a, const SeatEntry& b) { return a.aid < b.aid; });
  return out;
}

Bytes encode_seats(const SeatMap& m) {
  Bytes o;
  o.push_back(kSeatVersion);
  put_u32(o, m.ds_epoch);
  put_u32(o, m.n);
  o.push_back(uint8_t(m.seats.size()));
  for (const SeatEntry& e : m.seats) {
    o.push_back(e.aid);
    o.push_back(e.slot);
    o.push_back(uint8_t(e.name.size()));
    o.insert(o.end(), e.name.begin(), e.name.end());
  }
  return o;
}

bool decode_seats(const uint8_t* p, size_t n, SeatMap* out) {
  Cursor c{p, p + n};
  if (c.u8() != kSeatVersion || !c.ok) return false;
  SeatMap m;
  m.ds_epoch = c.u32();
  m.n = c.u32();
  const uint8_t count = c.u8();
  if (!c.ok || count < 1 || count > 8) return false;
  bool seen[8] = {false, false, false, false, false, false, false, false};
  for (uint8_t i = 0; i < count; ++i) {
    SeatEntry e;
    e.aid = c.u8();
    e.slot = c.u8();
    const uint8_t len = c.u8();
    if (!c.ok || e.aid >= 8 || e.slot >= 8 || seen[e.aid] || len > kMaxSeatName) return false;
    seen[e.aid] = true;
    const uint8_t* np = c.take(len);
    if (np == nullptr || !utf8_valid(np, len)) return false;
    e.name.assign(reinterpret_cast<const char*>(np), len);
    m.seats.push_back(std::move(e));
  }
  if (c.left() != 0) return false;
  if (out) *out = std::move(m);
  return true;
}

// [G-ONE-CIKAN] TALK
Bytes encode_talk(const std::vector<TalkMark>& v) {
  Bytes o;
  o.reserve(3 + 9 * v.size());
  o.push_back(kTalkVersion);
  put_u16(o, uint16_t(v.size()));
  for (const TalkMark& t : v) {
    put_u32(o, t.ds_epoch);
    put_u32(o, t.n);
    o.push_back(t.mask);
  }
  return o;
}

bool decode_talk(const uint8_t* p, size_t n, std::vector<TalkMark>* out) {
  Cursor c{p, p + n};
  if (c.u8() != kTalkVersion || !c.ok) return false;
  const uint16_t count = c.u16();
  if (!c.ok || count < 1 || count > kMaxTalkPerChunk || c.left() != size_t(count) * 9u) return false;
  std::vector<TalkMark> v;
  v.reserve(count);
  for (uint16_t i = 0; i < count; ++i) {
    TalkMark t;
    t.ds_epoch = c.u32();
    t.n = c.u32();
    t.mask = c.u8();
    if (!c.ok) return false;
    if (!v.empty() && (t.ds_epoch < v.back().ds_epoch || (t.ds_epoch == v.back().ds_epoch && t.n < v.back().n))) return false;
    v.push_back(t);
  }
  if (c.left() != 0) return false;
  if (out) out->insert(out->end(), v.begin(), v.end());
  return true;
}

// [G-ONE-CIKAN-2] HLEV
Bytes encode_hlev(const std::vector<HlPrim>& v) {
  Bytes o;
  o.reserve(3 + 11 * v.size());
  // [3.7 P-ANLAR] version 2 only for a chunk that holds a bomb's history (what 6, 7): a 3.6 reader leaves such a chunk out (and then
  // builds the list while the file plays); every other chunk stays readable for it
  // [3.7 P-VIDEO2] version 3, the same way, for one that says who got the key (what 8)
  uint8_t top = 0;
  for (const HlPrim& e : v) top = std::max(top, e.what);
  o.push_back(top > 7 ? kHlevVersionKeys : top > 5 ? kHlevVersionBombs : kHlevVersion);
  put_u16(o, uint16_t(v.size()));
  for (const HlPrim& e : v) {
    o.push_back(e.what);
    put_u32(o, e.ds_epoch);
    put_u32(o, e.n);
    o.push_back(uint8_t(e.seat));
    o.push_back(uint8_t(e.other));
  }
  return o;
}

bool decode_hlev(const uint8_t* p, size_t n, std::vector<HlPrim>* out) {
  Cursor c{p, p + n};
  const uint8_t ver = c.u8();
  if (ver < kHlevVersion || ver > kHlevVersionKeys || !c.ok) return false;
  const uint8_t last = ver == kHlevVersionKeys ? kHlWhatLast : ver == kHlevVersionBombs ? 7 : 5;   // [3.7 P-ANLAR, P-VIDEO2]
  const uint16_t count = c.u16();
  if (!c.ok || count < 1 || count > kMaxHlPerChunk || c.left() != size_t(count) * 11u) return false;
  std::vector<HlPrim> v;
  v.reserve(count);
  for (uint16_t i = 0; i < count; ++i) {
    HlPrim e;
    e.what = c.u8();
    e.ds_epoch = c.u32();
    e.n = c.u32();
    e.seat = int8_t(c.u8());
    e.other = int8_t(c.u8());
    if (!c.ok || e.what > last || e.seat < -1 || e.seat > 7 || e.other < -1 || e.other > 7) return false;
    if (!v.empty() && (e.ds_epoch < v.back().ds_epoch || (e.ds_epoch == v.back().ds_epoch && e.n < v.back().n))) return false;
    v.push_back(e);
  }
  if (c.left() != 0) return false;
  if (out) out->insert(out->end(), v.begin(), v.end());
  return true;
}

Bytes encode_end(const ReplayEnd& e) {
  Bytes o;
  put_u64(o, e.ticks);
  put_u64(o, e.frames);
  put_u32(o, e.duration_ms);
  put_u16(o, e.rounds);
  o.push_back(e.clean ? 1 : 0);
  return o;
}

bool decode_end(const uint8_t* p, size_t n, ReplayEnd* e) {
  if (n < kEndBytes) return false;
  Cursor c{p, p + n};
  ReplayEnd r;
  r.ticks = c.u64();
  r.frames = c.u64();
  r.duration_ms = c.u32();
  r.rounds = c.u16();
  const uint8_t clean = c.u8();
  if (!c.ok || clean > 1) return false;
  r.clean = clean == 1;
  if (e) *e = r;
  return true;
}

uint32_t duration_ms_for_frames(uint64_t frames) {
  const double ms = double(frames) * 1000.0 / 59.8261;
  return ms >= 4294967295.0 ? 0xFFFFFFFFu : uint32_t(std::llround(ms));
}

}  // namespace blt2::replay::fmt
