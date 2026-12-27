// app20/session/durum_box.cpp -- see durum_box.h ([DURUM-CEKIRDEK], docs/v36/DURUM-CEKIRDEK.md §3).
#include "session/durum_box.h"

#define ZSTD_STATIC_LINKING_ONLY   // ZSTD_c_enableLongDistanceMatching is stable; the prefix calls are stable API
#include "zstd.h"

#include <cstring>
#include <sstream>

namespace blt2::session::durum {

// ── SHA-256 ─────────────────────────────────────────────────────────────────────────────────────────────────────────
namespace {
constexpr uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
inline uint32_t ror(uint32_t x, int r) { return (x >> r) | (x << (32 - r)); }
void block(uint32_t st[8], const uint8_t* b) {
  uint32_t w[64];
  for (int i = 0; i < 16; ++i)
    w[i] = uint32_t(b[4 * i]) << 24 | uint32_t(b[4 * i + 1]) << 16 | uint32_t(b[4 * i + 2]) << 8 | uint32_t(b[4 * i + 3]);
  for (int i = 16; i < 64; ++i) {
    const uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = st[0], bb = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
  for (int i = 0; i < 64; ++i) {
    const uint32_t S1 = ror(e, 6) ^ ror(e, 11) ^ ror(e, 25);
    const uint32_t ch = (e & f) ^ (~e & g);
    const uint32_t t1 = h + S1 + ch + kK[i] + w[i];
    const uint32_t S0 = ror(a, 2) ^ ror(a, 13) ^ ror(a, 22);
    const uint32_t mj = (a & bb) ^ (a & c) ^ (bb & c);
    const uint32_t t2 = S0 + mj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = bb;
    bb = a;
    a = t1 + t2;
  }
  st[0] += a;
  st[1] += bb;
  st[2] += c;
  st[3] += d;
  st[4] += e;
  st[5] += f;
  st[6] += g;
  st[7] += h;
}

void put16(std::vector<uint8_t>* o, size_t at, uint16_t v) {
  (*o)[at] = uint8_t(v);
  (*o)[at + 1] = uint8_t(v >> 8);
}
void put32(std::vector<uint8_t>* o, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) (*o)[at + size_t(i)] = uint8_t(v >> (8 * i));
}
uint16_t get16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

bool fail(std::string* err, const std::string& why) {
  if (err) *err = "state container: " + why;
  return false;
}
const char* tag_name(Tag t) {
  switch (t) {
    case Tag::State: return "state";
    case Tag::LayerC: return "layer C session";
    case Tag::Meta: return "meta";
    case Tag::App: return "app blob";
  }
  return "?";
}
}  // namespace

Sha256 sha256(const uint8_t* p, size_t n) {
  uint32_t st[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  size_t i = 0;
  for (; i + 64 <= n; i += 64) block(st, p + i);
  uint8_t tail[128] = {};
  const size_t rest = n - i;
  if (rest) std::memcpy(tail, p + i, rest);
  tail[rest] = 0x80;
  const size_t tl = rest + 9 <= 64 ? 64 : 128;
  const uint64_t bits = uint64_t(n) * 8u;
  for (int k = 0; k < 8; ++k) tail[tl - 1 - size_t(k)] = uint8_t(bits >> (8 * k));
  block(st, tail);
  if (tl == 128) block(st, tail + 64);
  Sha256 out{};
  for (int k = 0; k < 8; ++k)
    for (int b = 0; b < 4; ++b) out[size_t(4 * k + b)] = uint8_t(st[k] >> (24 - 8 * b));
  return out;
}

std::string hex(const Sha256& h) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(64);
  for (uint8_t b : h) {
    s += d[b >> 4];
    s += d[b & 15];
  }
  return s;
}

// ── zstd ────────────────────────────────────────────────────────────────────────────────────────────────────────────
bool zcompress(const uint8_t* src, size_t n, const std::vector<uint8_t>* prefix, std::vector<uint8_t>* out, std::string* err) {
  ZSTD_CCtx* c = ZSTD_createCCtx();
  if (!c) return fail(err, "zstd: no compression context");
  size_t r = ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, kZstdLevel);
  if (!ZSTD_isError(r) && prefix) {
    // patch-from (the CLI's --patch-from): the base as the prefix, a window that holds it, long-distance matching
    r = ZSTD_CCtx_setParameter(c, ZSTD_c_windowLog, kZstdWindowLog);
    if (!ZSTD_isError(r)) r = ZSTD_CCtx_setParameter(c, ZSTD_c_enableLongDistanceMatching, 1);
    if (!ZSTD_isError(r)) r = ZSTD_CCtx_refPrefix(c, prefix->data(), prefix->size());
  }
  if (!ZSTD_isError(r)) r = ZSTD_CCtx_setParameter(c, ZSTD_c_contentSizeFlag, 1);
  if (ZSTD_isError(r)) {
    ZSTD_freeCCtx(c);
    return fail(err, std::string("zstd: ") + ZSTD_getErrorName(r));
  }
  out->resize(ZSTD_compressBound(n));
  r = ZSTD_compress2(c, out->data(), out->size(), src, n);
  ZSTD_freeCCtx(c);
  if (ZSTD_isError(r)) {
    out->clear();
    return fail(err, std::string("zstd: ") + ZSTD_getErrorName(r));
  }
  out->resize(r);
  return true;
}

bool zdecompress(const uint8_t* src, size_t n, size_t raw_len, const std::vector<uint8_t>* prefix, std::vector<uint8_t>* out,
                 std::string* err) {
  // the frame must announce exactly the length the header promised (checked before the output is allocated)
  const unsigned long long fcs = ZSTD_getFrameContentSize(src, n);
  if (fcs == ZSTD_CONTENTSIZE_ERROR || fcs == ZSTD_CONTENTSIZE_UNKNOWN || fcs != raw_len)
    return fail(err, "zstd: the frame does not announce the expected length");
  if (ZSTD_findFrameCompressedSize(src, n) != n) return fail(err, "zstd: not exactly one frame");
  ZSTD_DCtx* d = ZSTD_createDCtx();
  if (!d) return fail(err, "zstd: no decompression context");
  size_t r = ZSTD_DCtx_setParameter(d, ZSTD_d_windowLogMax, kZstdWindowLogMax);
  if (!ZSTD_isError(r) && prefix) r = ZSTD_DCtx_refPrefix(d, prefix->data(), prefix->size());
  if (ZSTD_isError(r)) {
    ZSTD_freeDCtx(d);
    return fail(err, std::string("zstd: ") + ZSTD_getErrorName(r));
  }
  out->resize(raw_len);
  r = ZSTD_decompressDCtx(d, out->data(), out->size(), src, n);
  ZSTD_freeDCtx(d);
  if (ZSTD_isError(r) || r != raw_len) {
    out->clear();
    return fail(err, std::string("zstd: ") + (ZSTD_isError(r) ? ZSTD_getErrorName(r) : "short output"));
  }
  return true;
}

// ── the header's digest ([3.7 X-GUVENLIK], durum_box.h) ────────────────────────────────────────────────────────────
std::string head_digest(const Header& h) {
  std::vector<uint8_t> b;
  auto u32 = [&b](uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
  };
  auto raw = [&b](const void* p, size_t n) { b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
  raw("B2DZ head 1", 11);
  for (uint32_t v : {uint32_t(kVersion), uint32_t(h.kind), uint32_t(h.point), uint32_t(h.flags), h.ds_epoch, h.n, h.state_len,
                     h.base_epoch, h.base_n, uint32_t(h.ss_major), uint32_t(h.ss_minor), h.engine_flags})
    u32(v);
  raw(h.state_sha.data(), 32);
  raw(h.base_sha.data(), 32);
  u32(uint32_t(h.game_sha1.size()));
  raw(h.game_sha1.data(), h.game_sha1.size());
  u32(uint32_t(h.blobs.size()));
  for (const BlobInfo& i : h.blobs) {
    for (uint32_t v : {uint32_t(i.tag), uint32_t(i.codec), uint32_t(i.version)}) u32(v);
    if (i.tag == Tag::Meta) continue;   // the digest is in it
    u32(i.raw_len);
    raw(i.sha.data(), 32);
  }
  return hex(sha256(b.data(), b.size()));
}

std::string head_digest(const Header& h, const std::vector<BlobIn>& blobs) {
  Header t = h;
  t.blobs.clear();
  for (const BlobIn& b : blobs) {
    BlobInfo i;
    i.tag = b.tag;
    i.codec = b.codec;
    i.version = b.version;
    if (b.tag == Tag::State) {   // the header describes it (build() checks that)
      i.raw_len = h.state_len;
      i.sha = h.state_sha;
    } else if (b.raw && b.tag != Tag::Meta) {
      i.raw_len = uint32_t(b.raw->size());
      i.sha = sha256(b.raw->data(), b.raw->size());
    }
    t.blobs.push_back(i);
  }
  return head_digest(t);
}

namespace {
// The header against what the meta blob says: the digest, and the moment both describe. The scene is the console's own word
// when the state was taken (session/replay.cpp digest_fields): 0x13 = the Results screen (J), 0x18 = a round start (R).
bool head_fits(const Header& h, const std::vector<uint8_t>& meta, bool need_digest, std::string* err) {
  const std::string d = meta_get(meta, kHeadKey);
  if (d.empty() && need_digest) return fail(err, "the header has no digest");
  if (!d.empty() && d != head_digest(h)) return fail(err, "the header does not match its digest");
  const std::string e = meta_get(meta, "epoch"), n = meta_get(meta, "mark_n");
  if (!e.empty() && e != std::to_string(h.ds_epoch)) return fail(err, "the header names another session than its meta");
  if (!n.empty() && n != std::to_string(h.n)) return fail(err, "the header names another set than its meta");
  const std::string text(meta.begin(), meta.end());
  const size_t at = text.find(" scene=");
  if (at != std::string::npos) {
    const std::string sc = text.substr(at + 7, text.find_first_of(" \n", at + 7) - (at + 7));
    if (sc != (h.point == Point::R ? "18" : "13")) return fail(err, "the header names another point than its meta");
  }
  return true;
}
}  // namespace

// ── build ───────────────────────────────────────────────────────────────────────────────────────────────────────────
bool build(const Header& h, const std::vector<BlobIn>& blobs, const std::vector<uint8_t>* base, std::vector<uint8_t>* out,
           std::string* err) {
  out->clear();
  if (h.static_id.size() > kCapIdentity || h.class_id.size() > kCapIdentity || h.game_sha1.size() > kCapIdentity)
    return fail(err, "an identity string is too long");
  if (blobs.empty() || blobs.size() > kMaxBlobs) return fail(err, "blob count");
  std::vector<std::vector<uint8_t>> enc(blobs.size());
  std::vector<BlobInfo> info(blobs.size());
  bool have_state = false;
  for (size_t i = 0; i < blobs.size(); ++i) {
    const BlobIn& b = blobs[i];
    if (!b.raw) return fail(err, "a blob has no bytes");
    BlobInfo& bi = info[i];
    bi.tag = b.tag;
    bi.codec = b.codec;
    bi.version = b.version;
    if (b.raw->size() > 0xFFFFFFFFull) return fail(err, "a blob is too long");
    bi.raw_len = uint32_t(b.raw->size());
    bi.sha = sha256(b.raw->data(), b.raw->size());
    if (b.codec == Codec::Raw) {
      enc[i] = *b.raw;
    } else {
      if (b.codec == Codec::ZstdPatch && (!base || base->empty())) return fail(err, "a patch blob needs the base");
      if (!zcompress(b.raw->data(), b.raw->size(), b.codec == Codec::ZstdPatch ? base : nullptr, &enc[i], err)) return false;
    }
    bi.enc_len = uint32_t(enc[i].size());
    if (b.tag == Tag::State) {
      have_state = true;
      if (bi.raw_len != h.state_len || bi.sha != h.state_sha) return fail(err, "the header does not describe the state blob");
    }
  }
  if (!have_state) return fail(err, "no state blob");
  const size_t head = kFixedHeader + h.static_id.size() + h.class_id.size() + h.game_sha1.size() + kBlobEntry * blobs.size();
  size_t total = head;
  for (const auto& e : enc) total += e.size();
  if (total > 0xFFFFFFFFull || head > 0xFFFF) return fail(err, "too long");
  out->assign(head, 0);
  std::memcpy(out->data(), kMagic, 4);
  put16(out, 4, kVersion);
  put16(out, 6, uint16_t(head));
  (*out)[8] = uint8_t(h.kind);
  (*out)[9] = uint8_t(h.point);
  put16(out, 10, h.flags);
  put32(out, 12, h.ds_epoch);
  put32(out, 16, h.n);
  put32(out, 20, h.state_len);
  std::memcpy(out->data() + 24, h.state_sha.data(), 32);
  put32(out, 56, h.base_epoch);
  put32(out, 60, h.base_n);
  std::memcpy(out->data() + 64, h.base_sha.data(), 32);
  put16(out, 96, h.ss_major);
  put16(out, 98, h.ss_minor);
  put32(out, 100, h.engine_flags);
  (*out)[104] = uint8_t(h.static_id.size());
  (*out)[105] = uint8_t(h.class_id.size());
  (*out)[106] = uint8_t(h.game_sha1.size());
  (*out)[107] = uint8_t(blobs.size());
  put32(out, 108, uint32_t(total));
  size_t at = kFixedHeader;
  for (const std::string* s : {&h.static_id, &h.class_id, &h.game_sha1}) {
    std::memcpy(out->data() + at, s->data(), s->size());
    at += s->size();
  }
  for (const BlobInfo& bi : info) {
    (*out)[at] = uint8_t(bi.tag);
    (*out)[at + 1] = uint8_t(bi.codec);
    put16(out, at + 2, bi.version);
    put32(out, at + 4, bi.raw_len);
    put32(out, at + 8, bi.enc_len);
    put32(out, at + 12, 0);
    std::memcpy(out->data() + at + 16, bi.sha.data(), 32);
    at += kBlobEntry;
  }
  out->reserve(total);
  for (const auto& e : enc) out->insert(out->end(), e.begin(), e.end());
  // the encoder obeys the receiver's rules too: what it builds must pass check_header
  Header back;
  if (!check_header(out->data(), out->size(), Expect{}, &back, err)) {
    out->clear();
    return false;
  }
  return true;
}

// ── check ───────────────────────────────────────────────────────────────────────────────────────────────────────────
bool check_header(const uint8_t* p, size_t n, const Expect& want, Header* out, std::string* err) {
  if (!p || n < kFixedHeader) return fail(err, "too short");
  if (std::memcmp(p, kMagic, 4) != 0) return fail(err, "not a state container");
  if (get16(p + 4) != kVersion) return fail(err, "not of this version");
  Header h;
  const size_t head = get16(p + 6);
  if (p[8] != uint8_t(Kind::Full) && p[8] != uint8_t(Kind::Delta)) return fail(err, "unknown kind");
  h.kind = Kind(p[8]);
  if (p[9] != uint8_t(Point::J) && p[9] != uint8_t(Point::R)) return fail(err, "unknown point");
  h.point = Point(p[9]);
  h.flags = get16(p + 10);
  if (h.flags & ~kFlagCartSaveBlank) return fail(err, "unknown flags");
  h.ds_epoch = get32(p + 12);
  h.n = get32(p + 16);
  h.state_len = get32(p + 20);
  std::memcpy(h.state_sha.data(), p + 24, 32);
  h.base_epoch = get32(p + 56);
  h.base_n = get32(p + 60);
  std::memcpy(h.base_sha.data(), p + 64, 32);
  h.ss_major = get16(p + 96);
  h.ss_minor = get16(p + 98);
  h.engine_flags = get32(p + 100);
  const size_t ls = p[104], lc = p[105], lg = p[106], nb = p[107];
  const uint32_t total = get32(p + 108);
  // the size caps first (design §3.6 item 2): before anything else is read or allocated
  const size_t cap = h.kind == Kind::Full ? kCapFullBytes : kCapDeltaBytes;
  if (total != n) return fail(err, "the length field does not match the bytes received");
  if (n > cap) return fail(err, "larger than the cap of its kind");
  if (nb == 0 || nb > kMaxBlobs) return fail(err, "blob count");
  if (head != kFixedHeader + ls + lc + lg + kBlobEntry * nb || head > n) return fail(err, "the header length is not valid");
  if (h.ds_epoch == 0) return fail(err, "the set key has no session");
  if (h.state_len == 0 || h.state_len > kCapStateRaw) return fail(err, "the raw state length is out of range");
  const Sha256 zero{};
  if (h.kind == Kind::Full && (h.base_sha != zero || h.base_epoch != 0 || h.base_n != 0))
    return fail(err, "a full state names a base");
  if (h.kind == Kind::Delta && (h.base_sha == zero || h.base_epoch == 0)) return fail(err, "a delta names no base");
  size_t at = kFixedHeader;
  h.static_id.assign(reinterpret_cast<const char*>(p + at), ls);
  at += ls;
  h.class_id.assign(reinterpret_cast<const char*>(p + at), lc);
  at += lc;
  h.game_sha1.assign(reinterpret_cast<const char*>(p + at), lg);
  at += lg;
  // the identity (design §3.6 item 1): this room's build, savestate version and game file, else nothing is read further
  if (!want.static_id.empty() && h.static_id != want.static_id) return fail(err, "another build (static identity)");
  if (!want.class_id.empty() && h.class_id != want.class_id) return fail(err, "another room class");
  if (!want.game_sha1.empty() && h.game_sha1 != want.game_sha1) return fail(err, "another game file");
  if (want.ss_major && (h.ss_major != want.ss_major || h.ss_minor != want.ss_minor)) return fail(err, "another savestate version");
  if (want.state_len && h.state_len != want.state_len) return fail(err, "the raw state length is not this build's");
  size_t data = head;
  int seen[5] = {0, 0, 0, 0, 0};
  for (size_t i = 0; i < nb; ++i, at += kBlobEntry) {
    BlobInfo b;
    const uint8_t t = p[at], c = p[at + 1];
    if (t < 1 || t > 4) return fail(err, "unknown blob tag");
    if (c > uint8_t(Codec::ZstdPatch)) return fail(err, "unknown codec");
    b.tag = Tag(t);
    b.codec = Codec(c);
    b.version = get16(p + at + 2);
    b.raw_len = get32(p + at + 4);
    b.enc_len = get32(p + at + 8);
    if (get32(p + at + 12) != 0) return fail(err, "a reserved field is set");
    std::memcpy(b.sha.data(), p + at + 16, 32);
    if (++seen[t] > 1) return fail(err, std::string("a second ") + tag_name(b.tag));
    if (b.enc_len > n - data) return fail(err, "a blob runs past the end");
    b.offset = data;
    data += b.enc_len;
    switch (b.tag) {
      case Tag::State:
        if (b.raw_len != h.state_len || b.sha != h.state_sha) return fail(err, "the state blob does not match the header");
        if (h.kind == Kind::Full && b.codec == Codec::ZstdPatch) return fail(err, "a full state is a patch");
        if (h.kind == Kind::Delta && b.codec != Codec::ZstdPatch) return fail(err, "a delta state is not a patch");
        break;
      case Tag::LayerC:
      case Tag::Meta:
        if (b.raw_len == 0 || b.raw_len > kCapText || b.codec != Codec::Raw) return fail(err, std::string("the ") + tag_name(b.tag) + " is not valid");
        break;
      case Tag::App:
        if (b.raw_len > kCapAppBlob || b.codec == Codec::ZstdPatch) return fail(err, "the app blob is not valid");
        break;
    }
    if (b.codec == Codec::Raw && b.enc_len != b.raw_len) return fail(err, "a raw blob's lengths differ");
    h.blobs.push_back(b);
  }
  if (data != n) return fail(err, "bytes after the last blob");
  if (!seen[1] || !seen[2] || !seen[3]) return fail(err, "a required blob is missing");
  if (out) *out = std::move(h);
  return true;
}

bool open(const uint8_t* p, size_t n, const Expect& want, const std::vector<uint8_t>* base_raw, Opened* out, std::string* err) {
  Opened o;
  if (!check_header(p, n, want, &o.h, err)) return false;
  if (o.h.kind == Kind::Delta) {
    if (!base_raw || base_raw->empty()) return fail(err, "the delta's base is not here");
    if (sha256(base_raw->data(), base_raw->size()) != o.h.base_sha) return fail(err, "the base held here is not the delta's base");
  }
  for (const BlobInfo& b : o.h.blobs) {
    std::vector<uint8_t>* dst = b.tag == Tag::State ? &o.state : b.tag == Tag::LayerC ? &o.layerc : b.tag == Tag::Meta ? &o.meta : &o.app;
    const uint8_t* src = p + b.offset;
    if (b.codec == Codec::Raw) {
      dst->assign(src, src + b.enc_len);
    } else if (!zdecompress(src, b.enc_len, b.raw_len, b.codec == Codec::ZstdPatch ? base_raw : nullptr, dst, err)) {
      return false;
    }
    if (sha256(dst->data(), dst->size()) != b.sha) return fail(err, std::string("the ") + tag_name(b.tag) + "'s sha256 differs");
  }
  if (!head_fits(o.h, o.meta, want.need_head, err)) return false;
  *out = std::move(o);
  return true;
}

std::string meta_get(const std::vector<uint8_t>& text, const char* key) {
  std::istringstream in(std::string(text.begin(), text.end()));
  std::string line;
  const std::string k = key;
  while (std::getline(in, line))
    if (line.size() > k.size() && line.compare(0, k.size(), k) == 0 && line[k.size()] == ' ') return line.substr(k.size() + 1);
  return std::string();
}

}  // namespace blt2::session::durum
