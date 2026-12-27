// app20/lansrv/tests/voice_fuzz_driver.h -- the voice hub under fuzzing (plan review R4; docs/V3_LANSRV.md §17.4):
// one VoiceHub with two lobby rooms of 8 seats whose tokens the driver knows, so it can make genuine datagrams
// (and genuine datagrams with fuzzed fields, sealed after the edit, which reach the decoders behind the tag) next to
// raw ones. Used by the seeded ctest harness (test_voice_fuzz.cpp) and the libFuzzer target (fuzz_voice.cpp).
//
// Invariants after every call (a violation is reported through the `fail` callback):
//   * sessions <= cfg.max_sessions, rooms <= 2 (rooms come only from the directory);
//   * every datagram out is a well-formed B2V/1 datagram of a server kind (WELCOME, REJECT, FRAME_FWD, PONG, BYE),
//     at most 640 bytes, sealed under the s2c key of a (room, seat token, session) the driver itself authenticated a
//     HELLO for, and sent to an address that sent a datagram with that session id: nothing goes to a source that
//     did not authenticate, beyond the protocol's own replies to it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "voice_hub.h"

namespace lansrv::fuzz {

namespace bv = blt2::voice;

class VoiceFuzz {
 public:
  using Fail = std::function<void(const std::string&)>;
  static constexpr int ROOMS = 2, SEATS = 8, GENS = 2, SOURCES = 16, SIDS = 64;

  explicit VoiceFuzz(Fail fail, uint64_t key = 0x5EED5EED5EED5EEDull) : hub_(config(), key), fail_(std::move(fail)) {
    for (int r = 0; r < ROOMS; ++r) {
      for (int s = 0; s < SEATS; ++s) {
        for (int g = 0; g < GENS; ++g) tokens_[r][s][g] = "tok" + std::to_string(r) + std::to_string(s) + std::to_string(g) + "5eed5eed5eed5eed5eed5eed5eed";
        gen_[r][s] = 0;
      }
      directory(r, 0xFF);
    }
  }

  static HubConfig config() {
    HubConfig c;
    c.max_sessions = 12;  // small enough to reach REJECT FULL
    c.max_speakers = 3;
    return c;
  }

  static std::string room_id(int r) { return r == 0 ? "ODA-001" : "ODA-002"; }
  static uint64_t sid_of(int i) { return 0x5100 + static_cast<uint64_t>(i % SIDS) + 1; }
  // the session id a genuine client of seat (r, s) with token generation g uses (two per seat: k = 0, 1), so genuine
  // HELLOs, FRAMEs and PINGs of one id are sealed with one key and sessions live long enough to forward
  static uint64_t seat_sid(int r, int s, int g, int k) {
    return sid_of((((r % ROOMS) * SEATS + (s % SEATS)) * GENS + (g % GENS)) * 2 + (k & 1));
  }
  static std::pair<Ip4, uint16_t> src(int i) {
    i %= SOURCES;
    return {0x0A000001u + static_cast<Ip4>(i % 8), static_cast<uint16_t>(40000 + i)};  // 8 IPs, 2 ports each
  }

  uint64_t now() const { return now_; }
  int gen(int r, int s) const { return gen_[r % ROOMS][s % SEATS]; }  // the seat's current token generation
  void advance(uint64_t us) { now_ += us; }
  const VoiceHub& hub() const { return hub_; }
  uint64_t inputs = 0, outputs = 0, decodes = 0;

  // seats present per bit of mask; the token generation of each seat from gen_mask
  void directory(int r, uint8_t mask, uint8_t gen_mask = 0) {
    r %= ROOMS;
    std::vector<std::pair<uint8_t, std::string>> m;
    for (int s = 0; s < SEATS; ++s) {
      gen_[r][s] = (gen_mask >> s) & 1;
      if ((mask >> s) & 1) m.emplace_back(static_cast<uint8_t>(s), tokens_[r][s][gen_[r][s]]);
    }
    hub_.on_cmd(now_, VoiceCmd::room(room_id(r), m));
    check();
  }
  void close(int r) {
    hub_.on_cmd(now_, VoiceCmd::close(room_id(r % ROOMS)));
    check();
  }
  void poll() {
    hub_.poll(now_);
    check();
  }

  // any bytes from source i
  void raw(int i, const uint8_t* d, size_t n) {
    note_sender(i, d, n);
    const auto a = src(i);
    hub_.on_datagram(now_, a.first, a.second, d, n);
    ++inputs;
    check();
  }

  // a datagram of any header fields and body, sealed with seat (r, s, gen g)'s c2s key for session sid; room_override
  // (when not empty) is the room id the key is derived for (a key for the wrong room)
  std::vector<uint8_t> sealed(int r, int s, int g, uint64_t sid, uint8_t kind, uint32_t seq, const std::vector<uint8_t>& body,
                              const std::string& room_override = std::string()) {
    r %= ROOMS;
    s %= SEATS;
    g %= GENS;
    const std::string room = room_override.empty() ? room_id(r) : room_override;
    const bv::Keys& k = keys(tokens_[r][s][g], room, static_cast<uint8_t>(s), sid);
    if (kind == bv::kind::Hello) {
      auto& v = authed_[sid];
      const auto t = std::make_tuple(tokens_[r][s][g], room, static_cast<uint8_t>(s));
      if (std::find(v.begin(), v.end(), t) == v.end()) v.push_back(t);
    }
    return bv::seal(kind, sid, seq, body, k.c2s);
  }

  // the next sequence number the driver uses for a session (mostly increasing; fuzzed seqs are passed explicitly)
  uint32_t next_seq(uint64_t sid) { return ++seq_[sid]; }

  static std::vector<uint8_t> hello_body(const std::string& room, uint8_t slot, uint64_t time, uint16_t proto) {
    bv::Hello h;
    h.room_id = room;
    h.slot = slot;
    h.client_time_ms = time;
    h.proto = proto;
    return h.encode();
  }

  // every decoder the hub uses or the client wire offers, on the same bytes (no state)
  void decoders(const uint8_t* d, size_t n) {
    ++decodes;
    (void)bv::parse_header(d, n);
    (void)decode_hello(d, n);
    (void)decode_ping(d, n);
    (void)bv::Frame::decode(d, n);
    (void)bv::decode_fwd(d, n);
    (void)bv::decode_code(d, n);
    (void)bv::decode_pong(d, n);
    (void)bv::Welcome::decode(d, n);
    if (n >= bv::kMinDgram && n <= bv::kMaxDgram) {
      (void)decode_hello(d + bv::kHdrLen, n - bv::kHdrLen - bv::kTagLen);
      (void)bv::Frame::decode(d + bv::kHdrLen, n - bv::kHdrLen - bv::kTagLen);
    }
  }

 private:
  const bv::Keys& keys(const std::string& token, const std::string& room, uint8_t slot, uint64_t sid) {
    auto key = std::make_tuple(token, room, slot, sid);
    auto it = cache_.find(key);
    if (it == cache_.end()) it = cache_.emplace(key, bv::derive_keys(token, room, slot, sid)).first;
    return it->second;
  }

  void note_sender(int i, const uint8_t* d, size_t n) {
    if (n >= 12) {
      uint64_t sid = 0;
      for (int b = 0; b < 8; ++b) sid |= static_cast<uint64_t>(d[4 + b]) << (8 * b);
      if (senders_[sid].size() < 64) senders_[sid].insert(src(i));
    }
  }

  void check() {
    if (hub_.session_count() > config().max_sessions) fail_("sessions over the cap: " + std::to_string(hub_.session_count()));
    if (hub_.room_count() > static_cast<size_t>(ROOMS)) fail_("rooms beyond the directory: " + std::to_string(hub_.room_count()));
    for (const VoiceOut& o : hub_.take_out()) {
      ++outputs;
      const auto h = bv::parse_header(o.bytes.data(), o.bytes.size());
      if (!h) {
        fail_("an output the parser refuses: " + bv::to_hex(o.bytes.data(), o.bytes.size()));
        continue;
      }
      if (h->kind != bv::kind::Welcome && h->kind != bv::kind::Reject && h->kind != bv::kind::FrameFwd && h->kind != bv::kind::Pong &&
          h->kind != bv::kind::Bye)
        fail_("an output of a client kind " + std::to_string(h->kind));
      const auto snd = senders_.find(h->session_id);
      if (snd == senders_.end() || !snd->second.count({o.ip, o.port})) {
        fail_("an output to an address that never sent this session id: " + ip4_str(o.ip) + ":" + std::to_string(o.port));
        continue;
      }
      bool ok = false;
      auto au = authed_.find(h->session_id);
      if (au != authed_.end()) {
        auto& v = au->second;
        for (size_t k = 0; k < v.size() && !ok; ++k) {
          const auto& t = v[k];
          ok = bv::verify(o.bytes.data(), o.bytes.size(), keys(std::get<0>(t), std::get<1>(t), std::get<2>(t), h->session_id).s2c);
          if (ok && k > 0) std::swap(v[0], v[k]);  // most recently matching first
        }
      }
      if (!ok) fail_("an output not sealed under a key of a HELLO the driver authenticated (session " + std::to_string(h->session_id) + ")");
    }
  }

  VoiceHub hub_;
  Fail fail_;
  uint64_t now_ = 1;
  std::string tokens_[ROOMS][SEATS][GENS];
  int gen_[ROOMS][SEATS];
  std::map<std::tuple<std::string, std::string, uint8_t, uint64_t>, bv::Keys> cache_;
  std::map<uint64_t, std::vector<std::tuple<std::string, std::string, uint8_t>>> authed_;  // HELLOs the driver sealed
  std::map<uint64_t, std::set<std::pair<Ip4, uint16_t>>> senders_;
  std::map<uint64_t, uint32_t> seq_;
};

// One libFuzzer input (or a seeded harness buffer) as a sequence of operations on a VoiceFuzz.
//   op % 8: 0 raw datagram | 1 sealed datagram with fuzzed header and body | 2 genuine HELLO | 3 genuine FRAME with
//   fuzzed flags/length | 4 time | 5 poll | 6 directory / close | 7 decoders only
inline void run_ops(VoiceFuzz& f, const uint8_t* data, size_t size) {
  size_t p = 0;
  auto byte = [&]() -> uint8_t { return p < size ? data[p++] : 0; };
  auto u16 = [&]() -> uint16_t { return static_cast<uint16_t>(byte() | (byte() << 8)); };
  auto u32 = [&]() -> uint32_t { return static_cast<uint32_t>(u16()) | static_cast<uint32_t>(u16()) << 16; };
  auto take = [&](size_t n) {
    n = std::min(n, size - std::min(size, p));
    std::vector<uint8_t> v(data + p, data + p + n);
    p += n;
    return v;
  };
  int guard = 0;
  while (p < size && ++guard < 4096) {
    const uint8_t op = byte();
    switch (op % 8) {
      case 0: {
        const int s = byte();
        const auto d = take(u16() % 1600);
        f.raw(s, d.data(), d.size());
        break;
      }
      case 1: {
        const int r = byte(), s = byte(), g = byte(), si = byte();
        const uint8_t kind = byte();
        const uint32_t seq = (byte() & 1) ? u32() : f.next_seq(VoiceFuzz::sid_of(si));
        const auto body = take(u16() % 700);
        const std::string wrong = (r & 0x80) ? std::string("ODA-00") + static_cast<char>('0' + (r & 7)) : std::string();
        const auto d = f.sealed(r, s, g, VoiceFuzz::sid_of(si), kind, seq, body, wrong);
        f.raw(byte(), d.data(), d.size());
        break;
      }
      case 2: {
        const int r = byte(), s = byte(), g = byte(), si = byte();
        const uint8_t tb = byte(), pb = byte();
        const uint64_t sid = (si & 0x80) ? VoiceFuzz::sid_of(si) : VoiceFuzz::seat_sid(r, s, g, si);
        const auto body = VoiceFuzz::hello_body(VoiceFuzz::room_id(r), static_cast<uint8_t>(s % 8), 1000 + tb, pb < 240 ? bv::kProto : pb);
        const auto d = f.sealed(r, s % 8, g, sid, bv::kind::Hello, f.next_seq(sid), body);
        f.raw(byte(), d.data(), d.size());
        break;
      }
      case 3: {
        const int r = byte(), s = byte(), g = byte(), si = byte();
        const uint64_t sid = (si & 0x80) ? VoiceFuzz::sid_of(si) : VoiceFuzz::seat_sid(r, s, g, si);
        bv::Frame fr;
        fr.frame_seq = u16();
        fr.flags = byte();
        fr.level = byte();
        fr.opus.assign(u16() % 460, byte());
        std::vector<uint8_t> body = fr.encode();
        if (byte() & 1) body[6] = byte();  // the length field off
        const auto d = f.sealed(r, s % 8, g, sid, bv::kind::Frame, f.next_seq(sid), body);
        f.raw(byte(), d.data(), d.size());
        break;
      }
      case 4:
        f.advance(static_cast<uint64_t>(u16()) * ((byte() & 1) ? 1000 : 1));
        break;
      case 5:
        f.poll();
        break;
      case 6: {
        const int r = byte();
        const uint8_t mask = byte(), gm = byte();
        if ((r & 0x40) && mask == 0) {
          f.close(r);
        } else {
          f.directory(r, mask, gm);
        }
        break;
      }
      default: {
        const auto d = take(u16() % 1600);
        f.decoders(d.data(), d.size());
        break;
      }
    }
  }
}

}  // namespace lansrv::fuzz
