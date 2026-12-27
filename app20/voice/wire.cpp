// app20/voice/wire.cpp -- see wire.h.
#include "voice/wire.h"

#include <cstring>

namespace blt2::voice {
namespace {

void put16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back(uint8_t(v));
  b.push_back(uint8_t(v >> 8));
}
void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}
void put64(std::vector<uint8_t>& b, uint64_t v) {
  for (int i = 0; i < 8; ++i) b.push_back(uint8_t(v >> (8 * i)));
}
uint16_t get16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint64_t get64(const uint8_t* p) { return uint64_t(get32(p)) | uint64_t(get32(p + 4)) << 32; }

}  // namespace

void derive_raw(const std::string& token, const std::string& room_id, uint8_t slot, uint64_t session_id, uint8_t c2s[32],
                uint8_t s2c[32]) {
  static const char salt[] = "B2V/2 voice";
  uint8_t prk[32];
  hkdf_extract(salt, sizeof salt - 1, token.data(), token.size(), prk);
  for (int dir = 0; dir < 2; ++dir) {
    std::vector<uint8_t> info;
    const char* label = dir == 0 ? "B2V/2 c2s" : "B2V/2 s2c";
    info.insert(info.end(), label, label + 9);
    info.push_back(uint8_t(room_id.size() > 255 ? 255 : room_id.size()));
    info.insert(info.end(), room_id.begin(), room_id.end());
    info.push_back(slot);
    put64(info, session_id);
    hkdf_expand(prk, info.data(), info.size(), dir == 0 ? c2s : s2c, 32);
  }
}

Keys derive_keys(const std::string& token, const std::string& room_id, uint8_t slot, uint64_t session_id) {
  uint8_t c[32], s[32];
  derive_raw(token, room_id, slot, session_id, c, s);
  return Keys{LaneKey(c, kDirC2S), LaneKey(s, kDirS2C)};
}

std::optional<Header> parse_header(const uint8_t* d, size_t n) {
  if (n < kMinDgram || n > kMaxDgram || !is_voice(d, n) || d[2] != kVersion) return std::nullopt;
  if (d[3] < kind::Hello || d[3] > kind::Bye) return std::nullopt;
  Header h;
  h.kind = d[3];
  h.session_id = get64(d + 4);
  h.seq = get32(d + 12);
  if (h.session_id == 0 || h.seq == 0) return std::nullopt;
  return h;
}

size_t clear_len(uint8_t k, size_t len) { return k == kind::Hello ? len : (len < kHdrLen ? len : kHdrLen); }

bool open(uint8_t* d, size_t n, const LaneKey& key) {
  const std::optional<Header> h = parse_header(d, n);
  if (!h) return false;
  return key.open(h->session_id, h->seq, d, n, clear_len(h->kind, n - kTagLen));
}

bool verify(const uint8_t* d, size_t n, const LaneKey& key) {
  std::vector<uint8_t> c(d, d + n);
  return open(c.data(), n, key);
}

std::vector<uint8_t> seal(uint8_t k, uint64_t session_id, uint32_t seq, const std::vector<uint8_t>& body, const LaneKey& key) {
  std::vector<uint8_t> d;
  d.reserve(kHdrLen + body.size() + kTagLen);
  d.push_back(kMagic0);
  d.push_back(kMagic1);
  d.push_back(kVersion);
  d.push_back(k);
  put64(d, session_id);
  put32(d, seq);
  d.insert(d.end(), body.begin(), body.end());
  uint8_t t[kTagLen];
  key.seal(session_id, seq, d.data(), d.size(), clear_len(k, d.size()), t);
  d.insert(d.end(), t, t + kTagLen);
  return d;
}

std::vector<uint8_t> Hello::encode() const {
  std::vector<uint8_t> b;
  b.push_back(uint8_t(room_id.size()));
  b.insert(b.end(), room_id.begin(), room_id.end());
  b.push_back(slot);
  b.push_back(0);
  put64(b, client_time_ms);
  put16(b, proto);
  put16(b, 0);
  return b;
}

std::optional<Welcome> Welcome::decode(const uint8_t* b, size_t n) {
  if (n != 12 || b[7] != 0) return std::nullopt;
  Welcome w;
  w.proto = get16(b);
  w.frame_ms = b[2];
  w.max_speakers = b[3];
  w.member_kbps = get16(b + 4);
  w.members = b[6];
  w.room_kbps = get32(b + 8);
  return w;
}

std::vector<uint8_t> Frame::encode() const {
  std::vector<uint8_t> b;
  b.reserve(12 + opus.size());
  put32(b, frame_seq);
  b.push_back(flags);
  b.push_back(level);
  put16(b, uint16_t(opus.size()));
  put32(b, t_send_us);
  b.insert(b.end(), opus.begin(), opus.end());
  return b;
}

std::optional<Frame> Frame::decode(const uint8_t* b, size_t n) {
  if (n < 12) return std::nullopt;
  const uint8_t flags = b[4];
  const size_t len = get16(b + 6);
  if ((flags & ~frame_flag::All) != 0 || len > kMaxOpus || n != 12 + len) return std::nullopt;
  if ((flags & frame_flag::End) != 0 && len != 0) return std::nullopt;
  if ((flags & frame_flag::End) == 0 && len == 0) return std::nullopt;
  Frame f;
  f.frame_seq = get32(b);
  f.flags = flags;
  f.level = b[5];
  f.t_send_us = get32(b + 8);
  f.opus.assign(b + 12, b + n);
  return f;
}

std::optional<std::pair<uint8_t, Frame>> decode_fwd(const uint8_t* b, size_t n) {
  if (n < 2 || b[0] > 7 || b[1] != 0) return std::nullopt;
  auto f = Frame::decode(b + 2, n - 2);
  if (!f) return std::nullopt;
  return std::make_pair(b[0], std::move(*f));
}

std::vector<uint8_t> ping_body(uint32_t nonce, bool talking) {
  std::vector<uint8_t> b;
  put32(b, nonce);
  b.push_back(talking ? 1 : 0);
  b.push_back(0);
  b.push_back(0);
  b.push_back(0);
  return b;
}

std::optional<Pong> decode_pong(const uint8_t* b, size_t n) {
  if (n != 8 || b[6] != 0 || b[7] != 0) return std::nullopt;
  Pong p;
  p.nonce = get32(b);
  p.members = b[4];
  p.talking = b[5];
  return p;
}

std::vector<uint8_t> code_body(uint8_t code) { return {code, 0, 0, 0}; }

std::optional<uint8_t> decode_code(const uint8_t* b, size_t n) {
  if (n != 4 || b[1] != 0 || b[2] != 0 || b[3] != 0) return std::nullopt;
  return b[0];
}

bool ReplayWindow::check(uint32_t seq) const {
  if (seq > top_) return true;
  const uint32_t back = top_ - seq;
  return back < 64 && (bits_ & (uint64_t(1) << back)) == 0;
}

bool ReplayWindow::commit(uint32_t seq) {
  if (seq > top_) {
    const uint32_t shift = seq - top_;
    bits_ = shift >= 64 ? 0 : bits_ << shift;
    bits_ |= 1;
    top_ = seq;
    return true;
  }
  const uint32_t back = top_ - seq;
  if (back < 64) bits_ |= uint64_t(1) << back;
  return false;
}

std::string to_hex(const uint8_t* p, size_t n) {
  static const char* x = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    s.push_back(x[p[i] >> 4]);
    s.push_back(x[p[i] & 15]);
  }
  return s;
}

bool from_hex(const std::string& s, std::vector<uint8_t>* out) {
  if (s.size() % 2) return false;
  out->clear();
  auto v = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < s.size(); i += 2) {
    const int a = v(s[i]), b = v(s[i + 1]);
    if (a < 0 || b < 0) return false;
    out->push_back(uint8_t(a << 4 | b));
  }
  return true;
}

}  // namespace blt2::voice
