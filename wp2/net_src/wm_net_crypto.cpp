// wm_net_crypto.cpp -- see wm_net_crypto.h.
#include "wm_net_crypto.h"

#include <cstring>

// SEC-3: Monocypher 4.0.2 (SEC-2's vendored copy, unmodified; CC-0), compiled here inside a private C++ namespace, so
// this file needs no build change anywhere and never clashes with app/lobby_chan_mono.cpp's extern "C" copy.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wunknown-warning-option"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wcast-align"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#define MONOCYPHER_CPP_NAMESPACE wmnet_mono
#include "../../app20/third_party/monocypher/monocypher.c"
#undef MONOCYPHER_CPP_NAMESPACE
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace wmnet {

namespace {

constexpr uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
    0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
    0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
    0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
    0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
    0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void compress(uint32_t h[8], const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (uint32_t(p[4 * i]) << 24) | (uint32_t(p[4 * i + 1]) << 16) |
               (uint32_t(p[4 * i + 2]) << 8) | uint32_t(p[4 * i + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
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

}  // namespace

void Sha256::reset() {
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::memcpy(h, iv, sizeof(h));
    total = 0;
    buflen = 0;
}

void Sha256::update(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    total += len;
    if (buflen) {
        size_t take = 64 - buflen;
        if (take > len) take = len;
        std::memcpy(buf + buflen, p, take);
        buflen += take;
        p += take;
        len -= take;
        if (buflen == 64) {
            compress(h, buf);
            buflen = 0;
        }
    }
    while (len >= 64) {
        compress(h, p);
        p += 64;
        len -= 64;
    }
    if (len) {
        std::memcpy(buf, p, len);
        buflen = len;
    }
}

void Sha256::final(uint8_t out[32]) {
    uint64_t bits = total * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (buflen != 56) update(&zero, 1);
    uint8_t lb[8];
    for (int i = 0; i < 8; ++i) lb[i] = uint8_t(bits >> (56 - 8 * i));
    update(lb, 8);
    for (int i = 0; i < 8; ++i) {
        out[4 * i] = uint8_t(h[i] >> 24);
        out[4 * i + 1] = uint8_t(h[i] >> 16);
        out[4 * i + 2] = uint8_t(h[i] >> 8);
        out[4 * i + 3] = uint8_t(h[i]);
    }
}

void sha256(const void* data, size_t len, uint8_t out[32]) {
    Sha256 s;
    s.update(data, len);
    s.final(out);
}

void hmac_sha256(const void* key, size_t key_len, const void* msg, size_t msg_len,
                 uint8_t out[32]) {
    uint8_t k[64] = {0};
    if (key_len > 64) {
        sha256(key, key_len, k);
    } else if (key_len) {
        std::memcpy(k, key, key_len);
    }
    uint8_t ip[64], op[64];
    for (int i = 0; i < 64; ++i) {
        ip[i] = k[i] ^ 0x36;
        op[i] = k[i] ^ 0x5c;
    }
    uint8_t inner[32];
    Sha256 s;
    s.update(ip, 64);
    s.update(msg, msg_len);
    s.final(inner);
    s.reset();
    s.update(op, 64);
    s.update(inner, 32);
    s.final(out);
}

void hkdf_extract(const void* salt, size_t salt_len, const void* ikm, size_t ikm_len,
                  uint8_t prk[32]) {
    uint8_t zero[32] = {0};
    if (!salt || salt_len == 0) {
        hmac_sha256(zero, 32, ikm, ikm_len, prk);
    } else {
        hmac_sha256(salt, salt_len, ikm, ikm_len, prk);
    }
}

bool hkdf_expand(const uint8_t prk[32], const void* info, size_t info_len, uint8_t* okm,
                 size_t okm_len) {
    if (okm_len > 255 * 32) return false;
    std::vector<uint8_t> blk;
    uint8_t t[32];
    size_t tlen = 0, done = 0;
    for (uint8_t ctr = 1; done < okm_len; ++ctr) {
        blk.assign(t, t + tlen);
        blk.insert(blk.end(), static_cast<const uint8_t*>(info),
                   static_cast<const uint8_t*>(info) + info_len);
        blk.push_back(ctr);
        hmac_sha256(prk, 32, blk.data(), blk.size(), t);
        tlen = 32;
        size_t n = okm_len - done < 32 ? okm_len - done : 32;
        std::memcpy(okm + done, t, n);
        done += n;
    }
    return true;
}

bool ct_equal(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i) d |= uint8_t(a[i] ^ b[i]);
    return d == 0;
}

// ------------------------------------------------------------------ LaneKey

void lane_nonce(uint8_t dir, uint64_t session_id, uint32_t seq, uint8_t out[12]) {
    for (int i = 0; i < 4; ++i) out[i] = uint8_t(seq >> (8 * i));
    for (int i = 0; i < 7; ++i) out[4 + i] = uint8_t(session_id >> (8 * i));
    out[11] = dir;
}

LaneKey::LaneKey() : dir_(0) { std::memset(key_, 0, sizeof key_); }

LaneKey::LaneKey(const uint8_t key[32], uint8_t dir) : dir_(dir) { std::memcpy(key_, key, 32); }

void LaneKey::seal(uint64_t session_id, uint32_t seq, uint8_t* buf, size_t len, size_t clear,
                   uint8_t tag_out[16]) const {
    if (clear > len) clear = len;
    uint8_t nonce[12];
    lane_nonce(dir_, session_id, seq, nonce);
    wmnet_mono::crypto_aead_ctx ctx;
    wmnet_mono::crypto_aead_init_ietf(&ctx, key_, nonce);
    wmnet_mono::crypto_aead_write(&ctx, buf + clear, tag_out, buf, clear, buf + clear, len - clear);
    wmnet_mono::crypto_wipe(&ctx, sizeof ctx);
}

bool LaneKey::open(uint64_t session_id, uint32_t seq, uint8_t* d, size_t n, size_t clear) const {
    if (n < clear + AEAD_TAG_LEN) return false;
    const size_t text = n - AEAD_TAG_LEN - clear;
    uint8_t nonce[12];
    lane_nonce(dir_, session_id, seq, nonce);
    wmnet_mono::crypto_aead_ctx ctx;
    wmnet_mono::crypto_aead_init_ietf(&ctx, key_, nonce);
    const int bad = wmnet_mono::crypto_aead_read(&ctx, d + clear, d + n - AEAD_TAG_LEN, d, clear, d + clear, text);
    wmnet_mono::crypto_wipe(&ctx, sizeof ctx);
    return bad == 0;
}

const char* LaneKey::backend() { return "monocypher"; }

// ------------------------------------------------------------------ Ticket

namespace {
const char kSalt[] = "B2W/3 ticket";
const char kInfoC2S[] = "B2W/3 c2s";
const char kInfoS2C[] = "B2W/3 s2c";
}  // namespace

Ticket Ticket::dev(const std::string& dev_secret, const std::string& room, uint8_t slot) {
    Ticket t;
    std::vector<uint8_t> m;
    const char a[] = "B2W/2 dev id";
    m.insert(m.end(), a, a + sizeof(a) - 1);
    m.insert(m.end(), room.begin(), room.end());
    m.push_back(0);
    m.push_back(slot);
    uint8_t full[32];
    hmac_sha256(dev_secret.data(), dev_secret.size(), m.data(), m.size(), full);
    std::memcpy(t.id.data(), full, 16);
    m.clear();
    const char b[] = "B2W/2 dev secret";
    m.insert(m.end(), b, b + sizeof(b) - 1);
    m.insert(m.end(), t.id.begin(), t.id.end());
    hmac_sha256(dev_secret.data(), dev_secret.size(), m.data(), m.size(), full);
    std::memcpy(t.secret.data(), full, 32);
    return t;
}

std::string to_hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s.push_back(d[p[i] >> 4]);
        s.push_back(d[p[i] & 15]);
    }
    return s;
}

bool from_hex(const std::string& s, std::vector<uint8_t>* out) {
    if (s.size() % 2) return false;
    out->clear();
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); i += 2) {
        int hi = nib(s[i]), lo = nib(s[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out->push_back(uint8_t(hi * 16 + lo));
    }
    return true;
}

bool Ticket::parse(const std::string& text, Ticket* out) {
    std::string s = text;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    size_t b = 0;
    while (b < s.size() && s[b] == ' ') ++b;
    s = s.substr(b);
    size_t p1 = s.find('.');
    if (p1 == std::string::npos || s.substr(0, p1) != "b2t1") return false;
    size_t p2 = s.find('.', p1 + 1);
    if (p2 == std::string::npos || s.find('.', p2 + 1) != std::string::npos) return false;
    std::vector<uint8_t> id, sec;
    if (!from_hex(s.substr(p1 + 1, p2 - p1 - 1), &id) || !from_hex(s.substr(p2 + 1), &sec))
        return false;
    if (id.size() != 16 || sec.size() != 32) return false;
    std::memcpy(out->id.data(), id.data(), 16);
    std::memcpy(out->secret.data(), sec.data(), 32);
    return true;
}

std::string Ticket::encode() const {
    return "b2t1." + to_hex(id.data(), 16) + "." + to_hex(secret.data(), 32);
}

void Ticket::derive_raw(uint64_t session_id, uint8_t c2s[32], uint8_t s2c[32]) const {
    uint8_t prk[32];
    hkdf_extract(kSalt, sizeof(kSalt) - 1, secret.data(), 32, prk);
    uint8_t sid[8];
    for (int i = 0; i < 8; ++i) sid[i] = uint8_t(session_id >> (8 * i));
    std::vector<uint8_t> info;
    info.insert(info.end(), kInfoC2S, kInfoC2S + sizeof(kInfoC2S) - 1);
    info.insert(info.end(), id.begin(), id.end());
    info.insert(info.end(), sid, sid + 8);
    hkdf_expand(prk, info.data(), info.size(), c2s, 32);
    info.clear();
    info.insert(info.end(), kInfoS2C, kInfoS2C + sizeof(kInfoS2C) - 1);
    info.insert(info.end(), id.begin(), id.end());
    info.insert(info.end(), sid, sid + 8);
    hkdf_expand(prk, info.data(), info.size(), s2c, 32);
}

SessionKeys Ticket::session_keys(uint64_t session_id) const {
    uint8_t c[32], s[32];
    derive_raw(session_id, c, s);
    return SessionKeys{LaneKey(c, DIR_C2S), LaneKey(s, DIR_S2C)};
}

}  // namespace wmnet
