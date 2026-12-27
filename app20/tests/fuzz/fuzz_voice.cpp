// app20/tests/fuzz/fuzz_voice.cpp -- [SEC-4 r3] target voice (SEC-1 harness f): the client side of the B2V/2 voice
// lane as voice/engine.cpp's receive and playout run it, without the socket and the thread:
//   parse_header -> session id -> ReplayWindow -> open (s2c key) -> Welcome / Reject / Pong / Bye / FrameFwd decoders
//   -> the eight per-slot JitterBuffers -> the Opus Decoder (each popped frame, the skipped frame of a shrink, PLC).
// A malicious room server (a stranger's LAN host) can seal anything, so most datagrams are sealed after the fuzzed
// edit; the Opus packets inside are attacker bytes (libopus 1.6.1 is vendored: its decoder is in scope).
// The input is a program: op % 6 = 0 raw datagram | 1 sealed datagram of any kind and body | 2 sealed FRAME_FWD with a
// fuzzed frame and Opus bytes | 3 advance the clock | 4 playout ticks | 5 a fresh session (new keys, window reset).
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "fz.h"
#include "voice/codec.h"
#include "voice/jitter.h"
#include "voice/wire.h"

namespace bv = blt2::voice;

namespace {

struct Rx {
  uint64_t sid = 0x5100;
  bv::Keys keys;
  bv::ReplayWindow rx;
  uint32_t seq = 0;
  std::array<bv::JitterBuffer, 8> jb;
  std::array<std::unique_ptr<bv::Decoder>, 8> dec;
  uint64_t now = 1000000;
  int my_slot = 3;
  std::vector<float> pcm = std::vector<float>(bv::kFrameSamples);

  Rx() {
    keys = bv::derive_keys("0123456789abcdef0123456789abcdef", "ODA-7", uint8_t(my_slot), sid);
    for (auto& d : dec) d = bv::Decoder::create();
  }
  void fresh(uint8_t k) {
    sid = 0x5100 + k;
    keys = bv::derive_keys("0123456789abcdef0123456789abcdef", "ODA-7", uint8_t(my_slot), sid);
    rx = bv::ReplayWindow();
    seq = 0;
  }

  // engine.cpp's receive loop body, on one datagram
  void datagram(std::vector<uint8_t> v) {
    uint8_t* d = v.data();
    const size_t n = v.size();
    const auto h = bv::parse_header(d, n);
    if (!h || h->session_id != sid || !rx.check(h->seq) || !bv::open(d, n, keys.s2c)) return;
    FZ_CHECK("voice", n >= bv::kMinDgram && n <= bv::kMaxDgram);
    rx.commit(h->seq);
    blt2::fz::note(true);
    const uint8_t* b = d + bv::kHdrLen;
    const size_t bl = n - bv::kHdrLen - bv::kTagLen;
    switch (h->kind) {
      case bv::kind::Welcome: (void)bv::Welcome::decode(b, bl); break;
      case bv::kind::Reject:
      case bv::kind::Bye: (void)bv::decode_code(b, bl); break;
      case bv::kind::Pong: (void)bv::decode_pong(b, bl); break;
      case bv::kind::FrameFwd:
        if (auto fw = bv::decode_fwd(b, bl)) {
          const uint8_t from = fw->first;
          FZ_CHECK("voice", from < 8);
          const bv::Frame& f = fw->second;
          FZ_CHECK("voice", f.opus.size() <= bv::kMaxOpus);
          if (int(from) == my_slot) break;
          if (f.opus.empty()) jb[from].push(now, f.frame_seq, f.flags, 0, nullptr, 0);
          else jb[from].push(now, f.frame_seq, f.flags, f.level, f.opus.data(), f.opus.size());
        }
        break;
      default: break;
    }
  }

  // engine.cpp's playout tick: pop every buffer, decode (frame, the skipped frame of a shrink, or PLC)
  void tick() {
    for (int s = 0; s < 8; ++s) {
      bv::JitterBuffer& j = jb[size_t(s)];
      if (!j.active()) continue;
      const bv::JitterBuffer::Pop p = j.pop(now);
      FZ_CHECK("voice", j.depth() <= bv::JitterBuffer::kSlots);
      if (p.out == bv::JitterBuffer::Out::None) continue;
      bv::Decoder* dc = dec[size_t(s)].get();
      if (!dc) continue;
      if (p.reset_decoder) dc->reset();
      if (p.skipped) (void)dc->decode(p.skipped->data(), int(p.skipped->size()), pcm.data());
      const int k = p.out == bv::JitterBuffer::Out::Frame ? dc->decode(p.opus->data(), int(p.opus->size()), pcm.data())
                                                         : dc->decode(nullptr, 0, pcm.data());
      FZ_CHECK("voice", k <= bv::kFrameSamples);
    }
  }
};

const char* const kDict[] = {"\xB2\x56\x02", "\x05", "\x78", "\xF8\xFF\xFE", "\xFC\xFF", "\x03\x83", nullptr};

}  // namespace

FZ_TARGET(voice, 16 * 1024, kDict) {
  Rx r;
  blt2::fz::Cursor c(data, size);
  int guard = 0;
  while (c.more() && ++guard < 512) {
    const uint8_t op = c.u8();
    switch (op % 6) {
      case 0: {
        r.datagram(c.take(c.u16() % 700));
        break;
      }
      case 1: {
        const uint8_t kind = c.u8() % 10;
        const uint32_t seq = (c.u8() & 1) ? c.u32() : ++r.seq;
        const std::vector<uint8_t> body = c.take(c.u16() % 640);
        const uint64_t sid = (c.u8() & 7) ? r.sid : r.sid + 1;
        std::vector<uint8_t> d = bv::seal(kind, sid, seq, body, r.keys.s2c);
        if (d.size() > 0 && (c.u8() & 15) == 0) d[c.u8() % d.size()] ^= uint8_t(1u << (c.u8() & 7));   // broken tag/body
        r.datagram(std::move(d));
        break;
      }
      case 2: {
        bv::Frame f;
        f.frame_seq = (c.u8() & 1) ? c.u32() : uint32_t(guard);
        f.flags = c.u8() & 7;
        f.level = c.u8();
        f.t_send_us = c.u32();
        f.opus = c.take(c.u16() % 420);
        std::vector<uint8_t> body{uint8_t(c.u8() % 9), 0};
        std::vector<uint8_t> fb = f.encode();
        if ((c.u8() & 7) == 0 && fb.size() > 7) fb[6] = c.u8();   // the length field off
        body.insert(body.end(), fb.begin(), fb.end());
        r.datagram(bv::seal(bv::kind::FrameFwd, r.sid, ++r.seq, body, r.keys.s2c));
        break;
      }
      case 3:
        r.now += uint64_t(c.u16()) * ((c.u8() & 1) ? 1000 : 10);
        break;
      case 4: {
        const int k = 1 + c.u8() % 8;
        for (int i = 0; i < k; ++i) {
          r.now += 20000;
          r.tick();
        }
        break;
      }
      default:
        r.fresh(c.u8());
        break;
    }
  }
  for (int i = 0; i < 12; ++i) {
    r.now += 20000;
    r.tick();
  }
}

FZ_SEEDS(voice) {
  std::vector<blt2::fz::Bytes> out;
  // a talk spurt from slot 1: START, 10 frames, END, with ticks between (the Opus bytes are an encoded tone)
  auto enc = bv::Encoder::create(24000, 5);
  std::vector<int16_t> tone(bv::kFrameSamples);
  for (size_t i = 0; i < tone.size(); ++i) tone[i] = int16_t((i % 48) < 24 ? 3000 : -3000);
  blt2::fz::Bytes p;
  for (int k = 0; k < 12; ++k) {
    uint8_t pkt[bv::kMaxOpus];
    const int n = enc ? enc->encode(tone.data(), pkt, int(sizeof pkt)) : 0;
    const bool end = k == 11;
    p.push_back(2);                                     // op 2: FRAME_FWD
    blt2::fz::put8(p, 0);                               // frame_seq from the guard
    blt2::fz::put8(p, end ? 2 : (k == 0 ? 1 : 0));      // flags
    blt2::fz::put8(p, 120);                             // level
    blt2::fz::put32(p, uint32_t(k * 20000));
    const size_t len = end || n <= 0 ? 0 : size_t(n);
    blt2::fz::put16(p, uint32_t(len));
    p.insert(p.end(), pkt, pkt + len);
    blt2::fz::put8(p, 1);                               // from slot 1
    blt2::fz::put8(p, 1);                               // keep the length field
    p.push_back(4);                                     // op 4: one tick
    blt2::fz::put8(p, 0);
  }
  out.push_back(p);
  // the server kinds, sealed: WELCOME, PONG, REJECT, BYE
  blt2::fz::Bytes q;
  for (uint8_t kind : {bv::kind::Welcome, bv::kind::Pong, bv::kind::Reject, bv::kind::Bye}) {
    q.push_back(1);
    q.push_back(kind);
    q.push_back(0);
    const blt2::fz::Bytes body = kind == bv::kind::Welcome ? blt2::fz::Bytes{2, 0, 20, 7, 24, 0, 3, 0, 0, 0, 0, 0}
                                                           : kind == bv::kind::Pong ? blt2::fz::Bytes{1, 0, 0, 0, 3, 1, 0, 0}
                                                                                    : blt2::fz::Bytes{1, 0, 0, 0};
    blt2::fz::put16(q, uint32_t(body.size()));
    q.insert(q.end(), body.begin(), body.end());
    q.push_back(1);   // the right session
    q.push_back(1);   // not broken
  }
  out.push_back(q);
  for (const std::string& l : blt2::fz::golden_lines("b2v1_vectors.txt")) {
    const size_t eq = l.find(" = ");
    if (eq == std::string::npos) continue;
    const blt2::fz::Bytes b = blt2::fz::unhex(l.substr(eq + 3));
    if (b.size() < bv::kMinDgram || b[0] != bv::kMagic0) continue;
    blt2::fz::Bytes s{0};
    blt2::fz::put16(s, uint32_t(b.size()));
    s.insert(s.end(), b.begin(), b.end());
    out.push_back(s);
  }
  return out;
}
