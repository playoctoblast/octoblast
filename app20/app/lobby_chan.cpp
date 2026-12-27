// app20/app/lobby_chan.cpp -- SEC-2 (3.5): B2L/3, the lobby channel (see lobby_chan.h, docs/v35/SEC-2_PROTOCOL.md).
#include "app/lobby_chan.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "third_party/monocypher/monocypher.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__SWITCH__)
// libnx (no <switch.h> in app/: tools/check_layers.sh): Result csrngGetRandomBytes(void*, size_t), void randomGet(void*, size_t)
extern "C" {
uint32_t csrngGetRandomBytes(void* out, size_t out_size);
void randomGet(void* buf, size_t len);
}
#elif defined(__APPLE__)
#include <stdlib.h>
#elif defined(__ANDROID__) || defined(__ORBIS__)
#include <fcntl.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace blt2::app::lchan {

namespace {

constexpr char kProtocolName[] = "Noise_NK_25519_ChaChaPoly_SHA256";   // exactly 32 bytes: the initial h
constexpr char kPrologue[] = "B2L/3 lobby";
constexpr char kKidLabel[] = "B2L3 kid";
constexpr char kExportLabel[] = "B2L3 export ";

std::string bytes(const uint8_t* p, size_t n) { return std::string(reinterpret_cast<const char*>(p), n); }
template <size_t N>
std::string bytes(const std::array<uint8_t, N>& a) {
  return bytes(a.data(), N);
}
template <size_t N>
void take(std::array<uint8_t, N>* out, const std::string& s, size_t off) {
  std::memcpy(out->data(), s.data() + off, N);
}
void put_u64(std::string* s, uint64_t v) {
  for (int i = 0; i < 8; ++i) s->push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
uint64_t get_u64(const std::string& s, size_t off) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | static_cast<uint8_t>(s[off + i]);
  return v;
}

// ---------------------------------------------------------------- SHA-256 (FIPS 180-4)
struct Sha256 {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  uint8_t buf[64];
  size_t used = 0;
  uint64_t total = 0;

  static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
  void block(const uint8_t* p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (uint32_t(p[4 * i]) << 24) | (uint32_t(p[4 * i + 1]) << 16) | (uint32_t(p[4 * i + 2]) << 8) | uint32_t(p[4 * i + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
      const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = S0 + mj;
      hh = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }
  void update(const uint8_t* p, size_t n) {
    total += n;
    while (n > 0) {
      const size_t k = std::min(n, size_t(64) - used);
      std::memcpy(buf + used, p, k);
      used += k;
      p += k;
      n -= k;
      if (used == 64) {
        block(buf);
        used = 0;
      }
    }
  }
  Key32 final() {
    const uint64_t bits = total * 8;
    const uint8_t one = 0x80;
    update(&one, 1);
    const uint8_t zero = 0;
    while (used != 56) update(&zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    update(len, 8);
    Key32 out;
    for (int i = 0; i < 8; ++i) {
      out[4 * i] = static_cast<uint8_t>(h[i] >> 24);
      out[4 * i + 1] = static_cast<uint8_t>(h[i] >> 16);
      out[4 * i + 2] = static_cast<uint8_t>(h[i] >> 8);
      out[4 * i + 3] = static_cast<uint8_t>(h[i]);
    }
    crypto_wipe(this, sizeof *this);
    return out;
  }
};

Key32 hmac(const Key32& key, const std::string& msg) { return hmac_sha256(key.data(), key.size(), msg); }

// Noise HKDF with three outputs (the third is split()'s exporter).
void hkdf3(const Key32& ck, const std::string& ikm, Key32* o1, Key32* o2, Key32* o3) {
  const Key32 t = hmac(ck, ikm);
  *o1 = hmac(t, std::string(1, '\x01'));
  *o2 = hmac(t, bytes(*o1) + std::string(1, '\x02'));
  if (o3) *o3 = hmac(t, bytes(*o2) + std::string(1, '\x03'));
}

void sym_init(SymState* s, const Key32& rs) {
  std::memcpy(s->ck.data(), kProtocolName, 32);
  s->h = s->ck;
  s->has_k = false;
  s->n = 0;
  s->h = sha256(bytes(s->h) + kPrologue);
  s->h = sha256(bytes(s->h) + bytes(rs));   // NK pre-message: <- s
}
void mix_hash(SymState* s, const std::string& d) { s->h = sha256(bytes(s->h) + d); }
void mix_key(SymState* s, const Key32& ikm) {
  Key32 ck, k;
  hkdf3(s->ck, bytes(ikm), &ck, &k, nullptr);
  s->ck = ck;
  s->k = k;
  s->has_k = true;
  s->n = 0;
}
std::string encrypt_and_hash(SymState* s, const std::string& plain) {
  const std::string ct = aead_seal(s->k, s->n, bytes(s->h), plain);
  s->n += 1;
  mix_hash(s, ct);
  return ct;
}
bool decrypt_and_hash(SymState* s, const std::string& ct, std::string* plain) {
  if (!s->has_k || !aead_open(s->k, s->n, bytes(s->h), ct, plain)) return false;
  s->n += 1;
  mix_hash(s, ct);
  return true;
}
void split(const SymState& s, SessionKeys* k) {
  hkdf3(s.ck, std::string(), &k->c2s, &k->s2c, &k->exporter);
  k->h = s.h;
}

std::string record_ad(uint8_t kind, size_t body_len, const Sid& sid, uint64_t ctr) {
  std::string ad = header(kind, body_len);
  ad += bytes(sid);
  put_u64(&ad, ctr);
  return ad;
}

}  // namespace

// ---------------------------------------------------------------- primitives

Key32 sha256(const std::string& data) {
  Sha256 s;
  s.update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  return s.final();
}

Key32 hmac_sha256(const uint8_t* key, size_t key_len, const std::string& msg) {
  uint8_t k[64] = {0};
  if (key_len > 64) {
    const Key32 d = sha256(bytes(key, key_len));
    std::memcpy(k, d.data(), 32);
  } else {
    std::memcpy(k, key, key_len);
  }
  uint8_t ipad[64], opad[64];
  for (int i = 0; i < 64; ++i) {
    ipad[i] = k[i] ^ 0x36;
    opad[i] = k[i] ^ 0x5c;
  }
  Sha256 in;
  in.update(ipad, 64);
  in.update(reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
  const Key32 ih = in.final();
  Sha256 out;
  out.update(opad, 64);
  out.update(ih.data(), ih.size());
  crypto_wipe(k, sizeof k);
  crypto_wipe(ipad, sizeof ipad);
  crypto_wipe(opad, sizeof opad);
  return out.final();
}

namespace {
void nonce12(uint64_t n, uint8_t out[12]) {
  std::memset(out, 0, 4);
  for (int i = 0; i < 8; ++i) out[4 + i] = static_cast<uint8_t>(n >> (8 * i));
}
}  // namespace

std::string aead_seal(const Key32& key, uint64_t n, const std::string& ad, const std::string& plain) {
  uint8_t nonce[12];
  nonce12(n, nonce);
  crypto_aead_ctx ctx;
  crypto_aead_init_ietf(&ctx, key.data(), nonce);
  std::string out(plain.size() + kTag, '\0');
  uint8_t* o = reinterpret_cast<uint8_t*>(&out[0]);
  crypto_aead_write(&ctx, o, o + plain.size(), reinterpret_cast<const uint8_t*>(ad.data()), ad.size(),
                    reinterpret_cast<const uint8_t*>(plain.data()), plain.size());
  crypto_wipe(&ctx, sizeof ctx);
  return out;
}

bool aead_open(const Key32& key, uint64_t n, const std::string& ad, const std::string& sealed, std::string* plain) {
  if (sealed.size() < kTag) return false;
  const size_t len = sealed.size() - kTag;
  uint8_t nonce[12];
  nonce12(n, nonce);
  crypto_aead_ctx ctx;
  crypto_aead_init_ietf(&ctx, key.data(), nonce);
  std::string out(len, '\0');
  const uint8_t* c = reinterpret_cast<const uint8_t*>(sealed.data());
  const int bad = crypto_aead_read(&ctx, reinterpret_cast<uint8_t*>(&out[0]), c + len, reinterpret_cast<const uint8_t*>(ad.data()),
                                   ad.size(), c, len);
  crypto_wipe(&ctx, sizeof ctx);
  if (bad != 0) return false;
  *plain = std::move(out);
  return true;
}

bool x25519(const Key32& secret, const Key32& pub, Key32* out) {
  crypto_x25519(out->data(), secret.data(), pub.data());
  uint8_t acc = 0;
  for (uint8_t b : *out) acc |= b;
  return acc != 0;   // a low-order point gives all zeroes (x25519-dalek's was_contributory)
}

Key32 public_of(const Key32& secret) {
  Key32 p;
  crypto_x25519_public_key(p.data(), secret.data());
  return p;
}

Kid kid_of(const Key32& pub) {
  const Key32 h = sha256(std::string(kKidLabel) + bytes(pub));
  Kid k;
  std::memcpy(k.data(), h.data(), 8);
  return k;
}

std::string hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(2 * n);
  for (size_t i = 0; i < n; ++i) {
    s.push_back(d[p[i] >> 4]);
    s.push_back(d[p[i] & 15]);
  }
  return s;
}

bool unhex(const std::string& in, std::string* out) {
  std::string s;
  for (char c : in) {
    if (c != ' ' && c != '\t' && c != '\n' && c != '\r') s.push_back(c);
  }
  if (s.size() % 2 != 0) return false;
  auto v = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  out->clear();
  for (size_t i = 0; i < s.size(); i += 2) {
    const int a = v(s[i]), b = v(s[i + 1]);
    if (a < 0 || b < 0) return false;
    out->push_back(static_cast<char>(a * 16 + b));
  }
  return true;
}

bool key_from_hex(const std::string& s, Key32* out) {
  std::string b;
  if (!unhex(s, &b) || b.size() != 32) return false;
  take(out, b, 0);
  return true;
}

std::string fingerprint(const Key32& pub) {
  const Kid k = kid_of(pub);
  const std::string h = hex(k.data(), k.size());
  return h.substr(0, 4) + "-" + h.substr(4, 4) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4);
}

bool random_bytes(uint8_t* out, size_t n) {
#if defined(_WIN32)
  return BCryptGenRandom(nullptr, out, static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__SWITCH__)
  // the spl:csrng service when the process opened it (the in-process LAN server does), else libnx's randomGet
  // (ChaCha20 seeded from the kernel's RandomEntropy; no service needed)
  if (csrngGetRandomBytes(out, n) == 0) return true;   // R_SUCCEEDED
  randomGet(out, n);
  return true;
#elif defined(__APPLE__)
  arc4random_buf(out, n);
  return true;
#elif defined(__ANDROID__) || defined(__ORBIS__)
  // Android 8 (API 26) has no getentropy in bionic; the PS4's libc may map getentropy to a Linux syscall number
  // (ps4/probes/sys): /dev/urandom on both
  const int fd = open("/dev/urandom", O_RDONLY);
  if (fd < 0) return false;
  size_t done = 0;
  while (done < n) {
    const ssize_t r = read(fd, out + done, n - done);
    if (r <= 0) break;
    done += static_cast<size_t>(r);
  }
  close(fd);
  if (done != n) std::memset(out, 0, n);
  return done == n;
#else
  size_t done = 0;
  while (done < n) {
    const size_t k = std::min(n - done, size_t(256));
    if (getentropy(out + done, k) != 0) {
      std::memset(out, 0, n);
      return false;
    }
    done += k;
  }
  return true;
#endif
}

Key32 export_key(const Key32& exporter, const std::string& label, const std::string& context) {
  return hmac(exporter, std::string(kExportLabel) + label + std::string(1, '\0') + context + std::string(1, '\x01'));
}

void wipe(void* p, size_t n) { crypto_wipe(p, n); }

// ---------------------------------------------------------------- frames

std::string header(uint8_t kind, size_t body_len) {
  std::string h(kMagic, kMagicLen);
  h.push_back(static_cast<char>(kind));
  h.push_back(static_cast<char>(body_len & 0xff));
  h.push_back(static_cast<char>((body_len >> 8) & 0xff));
  return h;
}

std::string frame(uint8_t kind, const std::string& body) { return header(kind, body.size()) + body; }

bool parse_header(const uint8_t* h, size_t n, uint8_t* kind, size_t* len) {
  if (n < kHdr || std::memcmp(h, kMagic, kMagicLen) != 0) return false;
  *kind = h[5];
  *len = size_t(h[6]) | (size_t(h[7]) << 8);
  return true;
}

std::string err_frame(uint8_t code) { return frame(kErr, std::string(1, static_cast<char>(code))); }

std::string seal_record(uint8_t kind, const Key32& key, const Sid& sid, uint64_t ctr, const std::string& plain) {
  const size_t body_len = kReqPrefix + plain.size() + kTag;
  if (body_len > kMaxBody) return std::string();
  std::string body = bytes(sid);
  put_u64(&body, ctr);
  body += aead_seal(key, ctr, record_ad(kind, body_len, sid, ctr), plain);
  return frame(kind, body);
}

bool open_record(uint8_t kind, const Key32& key, const std::string& body, Sid* sid, uint64_t* ctr, std::string* plain) {
  if (body.size() < kReqPrefix + kTag) return false;
  Sid s;
  take(&s, body, 0);
  const uint64_t c = get_u64(body, 16);
  if (!aead_open(key, c, record_ad(kind, body.size(), s, c), body.substr(kReqPrefix), plain)) return false;
  *sid = s;
  *ctr = c;
  return true;
}

// ---------------------------------------------------------------- Noise NK

bool client_hs1(const Key32& rs, const Key32& e, std::string* body, ClientHs* hs) {
  ClientHs st;
  sym_init(&st.sym, rs);
  const Key32 e_pub = public_of(e);
  mix_hash(&st.sym, bytes(e_pub));
  Key32 d;
  if (!x25519(e, rs, &d)) return false;
  mix_key(&st.sym, d);
  wipe(d.data(), d.size());
  const std::string tag = encrypt_and_hash(&st.sym, std::string());
  const Kid kid = kid_of(rs);
  *body = bytes(kid) + bytes(e_pub) + tag;
  st.e = e;
  st.server_pub = rs;
  *hs = st;
  return true;
}

bool client_hs2(const ClientHs& hs, const std::string& body, ClientSession* out) {
  if (body.size() != kHs2Len) return false;
  SymState sym = hs.sym;
  Key32 re;
  take(&re, body, 0);
  mix_hash(&sym, bytes(re));
  Key32 d;
  if (!x25519(hs.e, re, &d)) return false;
  mix_key(&sym, d);
  wipe(d.data(), d.size());
  std::string p;
  if (!decrypt_and_hash(&sym, body.substr(32), &p) || p.size() != kHs2PayloadLen) return false;
  ClientSession s;
  split(sym, &s.keys);
  take(&s.sid, p, 0);
  s.idle_ttl_s = uint32_t(uint8_t(p[16])) | (uint32_t(uint8_t(p[17])) << 8) | (uint32_t(uint8_t(p[18])) << 16) |
                 (uint32_t(uint8_t(p[19])) << 24);
  s.server_pub = hs.server_pub;
  s.next_ctr = 1;
  *out = s;
  wipe(&sym, sizeof sym);
  return true;
}

bool seal_request(ClientSession& s, const std::string& plain, std::string* frame_out, uint64_t* ctr) {
  if (s.next_ctr >= kClientCtrLimit) return false;
  const std::string f = seal_record(kReq, s.keys.c2s, s.sid, s.next_ctr, plain);
  if (f.empty()) return false;
  *ctr = s.next_ctr++;
  *frame_out = f;
  return true;
}

bool open_response(const ClientSession& s, uint64_t ctr, const std::string& body, std::string* plain) {
  Sid sid;
  uint64_t c = 0;
  if (!open_record(kResp, s.keys.s2c, body, &sid, &c, plain)) return false;
  return sid == s.sid && c == ctr;
}

int server_hs(const Key32& s, const Key32& s_pub, const std::string& hs1, const Key32& e, const Sid& sid, uint32_t idle_ttl_s,
              std::string* hs2, SessionKeys* keys) {
  if (hs1.size() != kHs1Len) return kBadFrame;
  const Kid kid = kid_of(s_pub);
  if (std::memcmp(hs1.data(), kid.data(), 8) != 0) return kUnknownKey;
  SymState sym;
  sym_init(&sym, s_pub);
  Key32 re;
  take(&re, hs1, 8);
  mix_hash(&sym, bytes(re));
  Key32 d;
  if (!x25519(s, re, &d)) return kAuth;
  mix_key(&sym, d);
  std::string empty;
  if (!decrypt_and_hash(&sym, hs1.substr(40), &empty)) return kAuth;
  const Key32 e_pub = public_of(e);
  mix_hash(&sym, bytes(e_pub));
  if (!x25519(e, re, &d)) return kAuth;
  mix_key(&sym, d);
  wipe(d.data(), d.size());
  std::string payload = bytes(sid);
  for (int i = 0; i < 4; ++i) payload.push_back(static_cast<char>((idle_ttl_s >> (8 * i)) & 0xff));
  payload.append(4, '\0');
  const std::string ct = encrypt_and_hash(&sym, payload);
  split(sym, keys);
  *hs2 = bytes(e_pub) + ct;
  wipe(&sym, sizeof sym);
  return 0;
}

std::string seal_response(const Sid& sid, uint64_t ctr, const Key32& s2c, const std::string& plain) {
  return seal_record(kResp, s2c, sid, ctr, plain);
}

// ---------------------------------------------------------------- the 3.1 refusal

const char* const kLegacyRoomId = "surum-3.5";
const char* const kLegacyRoomName = "Yeni sürüm gerekli (3.5)";
const char* const kLegacyError = "Bu sunucu oyunun 3.5 surumunu istiyor. Oyunu guncelleyin.";

std::string legacy_refusal(const std::string& line, bool dedicated) {
  // the request's JSON value (trimmed) is the string "ListRooms" exactly: the room list; else an error. serde_json
  // writes object keys sorted (BTreeMap), so the Rust server's bytes are these.
  size_t a = 0, b = line.size();
  while (a < b && (line[a] == ' ' || line[a] == '\t' || line[a] == '\r' || line[a] == '\n')) ++a;
  while (b > a && (line[b - 1] == ' ' || line[b - 1] == '\t' || line[b - 1] == '\r' || line[b - 1] == '\n')) --b;
  if (line.compare(a, b - a, "\"ListRooms\"") == 0) {
    return std::string("{\"RoomList\":{\"rooms\":[{\"host_name\":\"Sunucu\",\"in_game\":false,\"max_players\":8,\"mode\":\"") +
           (dedicated ? "dedicated" : "lan") + "\",\"net_proto\":3,\"player_count\":0,\"room_id\":\"" + kLegacyRoomId +
           "\",\"room_name\":\"" + kLegacyRoomName + "\"}]}}";
  }
  return std::string("{\"Error\":{\"message\":\"") + kLegacyError + "\"}}";
}

// ---------------------------------------------------------------- server side

bool ReplayWindow::check(uint32_t seq) const {
  if (seq == 0) return false;
  if (seq > highest_) return true;
  const uint32_t off = highest_ - seq;
  if (off >= 128) return false;
  return off < 64 ? ((lo_ >> off) & 1) == 0 : ((hi_ >> (off - 64)) & 1) == 0;
}

void ReplayWindow::accept(uint32_t seq) {
  if (seq > highest_) {
    const uint32_t shift = seq - highest_;
    if (shift >= 128) {
      lo_ = hi_ = 0;
    } else if (shift >= 64) {
      hi_ = shift == 64 ? lo_ : lo_ << (shift - 64);
      lo_ = 0;
    } else {
      hi_ = (hi_ << shift) | (lo_ >> (64 - shift));
      lo_ <<= shift;
    }
    lo_ |= 1;
    highest_ = seq;
  } else {
    const uint32_t off = highest_ - seq;
    if (off < 64) {
      lo_ |= 1ull << off;
    } else {
      hi_ |= 1ull << (off - 64);
    }
  }
}

size_t ServerChan::SidHash::operator()(const Sid& s) const {
  size_t h = 0;
  std::memcpy(&h, s.data(), sizeof h < 16 ? sizeof h : 16);
  return h;
}

ServerChan::ServerChan(std::vector<Key32> secrets, ChanLimits limits) : limits_(limits) {
  if (secrets.empty()) {
    Key32 k;
    if (random_bytes(k.data(), k.size())) secrets.push_back(k);
  }
  for (size_t i = 0; i < secrets.size() && i < kMaxServerKeys; ++i) keys_.emplace_back(secrets[i], public_of(secrets[i]));
}

std::vector<Key32> ServerChan::publics() const {
  std::vector<Key32> v;
  for (const auto& k : keys_) v.push_back(k.second);
  return v;
}

void ServerChan::note_legacy() {
  std::lock_guard<std::mutex> l(mu_);
  stats_.legacy += 1;
}

ChanStats ServerChan::stats() const {
  std::lock_guard<std::mutex> l(mu_);
  return stats_;
}

size_t ServerChan::session_count() const {
  std::lock_guard<std::mutex> l(mu_);
  return sessions_.size();
}

void ServerChan::set_test_entropy(const Key32& e, const Sid& sid) {
  test_entropy_ = true;
  test_e_ = e;
  test_sid_ = sid;
}

FrameOut ServerChan::refuse(uint8_t code, bool strike) {
  {
    std::lock_guard<std::mutex> l(mu_);
    stats_.refused += 1;
  }
  FrameOut o;
  o.kind = FrameOut::Kind::Refuse;
  o.code = code;
  o.strike = strike;
  return o;
}

FrameOut ServerChan::on_frame(ConnState& st, uint8_t kind, const std::string& body, uint32_t ip, uint64_t now_us) {
  st.frames += 1;
  if (st.frames > kMaxFramesPerConn) return refuse(kBadFrame, true);
  if (kind == kKeyq && st.frames == 1 && body.empty()) {
    std::string b(1, static_cast<char>(keys_.size()));
    for (const auto& k : keys_) b += bytes(k.second);
    {
      std::lock_guard<std::mutex> l(mu_);
      stats_.keyq += 1;
    }
    FrameOut o;
    o.kind = FrameOut::Kind::Reply;
    o.bytes = frame(kKeys, b);
    return o;
  }
  if (kind == kHs1 && !st.hs_done) {
    st.hs_done = true;
    if (body.size() != kHs1Len) return refuse(kBadFrame, true);
    const std::pair<Key32, Key32>* key = nullptr;
    for (const auto& k : keys_) {
      const Kid kid = kid_of(k.second);
      if (std::memcmp(body.data(), kid.data(), 8) == 0) key = &k;
    }
    if (!key) return refuse(kUnknownKey, false);
    Key32 e;
    Sid sid;
    if (test_entropy_) {
      e = test_e_;
      sid = test_sid_;
    } else if (!random_bytes(e.data(), e.size()) || !random_bytes(sid.data(), sid.size())) {
      return refuse(kBusy, false);   // no OS random source: refuse (never a guessable key or id)
    }
    std::string hs2;
    SessionKeys keys;
    const int r = server_hs(key->first, key->second, body, e, sid, limits_.idle_ttl_s, &hs2, &keys);
    wipe(e.data(), e.size());
    if (r != 0) return refuse(static_cast<uint8_t>(r), r != kUnknownKey);
    insert(sid, keys, ip, now_us);
    FrameOut o;
    o.kind = FrameOut::Kind::Reply;
    o.bytes = frame(kHs2, hs2);
    return o;
  }
  if (kind == kReq) return on_request(body, now_us);
  return refuse(kBadFrame, true);
}

FrameOut ServerChan::on_request(const std::string& body, uint64_t now_us) {
  if (body.size() < kReqPrefix + kTag) return refuse(kBadFrame, true);
  Sid sid;
  take(&sid, body, 0);
  const uint64_t ctr = get_u64(body, 16);
  if (ctr == 0 || ctr > kCtrMax) return refuse(kAuth, true);
  std::lock_guard<std::mutex> l(mu_);
  const uint64_t idle_us = uint64_t(limits_.idle_ttl_s) * 1000000ull;
  FrameOut o;
  o.kind = FrameOut::Kind::Refuse;
  auto it = sessions_.find(sid);
  if (it == sessions_.end() || now_us - std::min(now_us, it->second.last_us) > idle_us) {
    if (it != sessions_.end()) sessions_.erase(it);   // an idle-expired session goes for good
    o.code = kUnknownSession;
    stats_.refused += 1;
    return o;
  }
  Session& s = it->second;
  if (!s.window.check(static_cast<uint32_t>(ctr))) {
    o.code = kAuth;
    stats_.refused += 1;
    return o;
  }
  Sid got;
  uint64_t c = 0;
  std::string plain;
  if (!open_record(kReq, s.keys.c2s, body, &got, &c, &plain)) {
    o.code = kAuth;
    o.strike = true;
    stats_.refused += 1;
    return o;
  }
  s.window.accept(static_cast<uint32_t>(ctr));
  s.last_us = now_us;
  stats_.requests += 1;
  o.kind = FrameOut::Kind::Request;
  o.sid = sid;
  o.ctr = ctr;
  o.s2c = s.keys.s2c;
  o.plain = std::move(plain);
  return o;
}

void ServerChan::insert(const Sid& sid, const SessionKeys& keys, uint32_t ip, uint64_t now_us) {
  std::lock_guard<std::mutex> l(mu_);
  const uint64_t idle_us = uint64_t(limits_.idle_ttl_s) * 1000000ull;
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    if (now_us - std::min(now_us, it->second.last_us) > idle_us) {
      it = sessions_.erase(it);
      stats_.evicted += 1;
    } else {
      ++it;
    }
  }
  for (;;) {
    size_t same_ip = 0;
    for (const auto& kv : sessions_) same_ip += kv.second.ip == ip ? 1 : 0;
    const bool ip_full = same_ip >= limits_.per_ip_sessions;
    if (!ip_full && sessions_.size() < limits_.max_sessions) break;
    auto victim = sessions_.end();
    for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
      if (ip_full && it->second.ip != ip) continue;
      if (victim == sessions_.end() || it->second.last_us < victim->second.last_us) victim = it;
    }
    if (victim == sessions_.end()) break;
    sessions_.erase(victim);
    stats_.evicted += 1;
  }
  Session s;
  s.keys = keys;
  s.ip = ip;
  s.last_us = now_us;
  sessions_[sid] = s;
  stats_.handshakes += 1;
}

}  // namespace blt2::app::lchan
