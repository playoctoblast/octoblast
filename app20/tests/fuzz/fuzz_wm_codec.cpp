// app20/tests/fuzz/fuzz_wm_codec.cpp -- [SEC-4 r3] target wm_codec (SEC-1 harness d): the B2W/3 codec of the game
// lane (wp2/net_src/wm_net_codec.*, read in place and unchanged). Every datagram a station gets (from the relay, a LAN
// host, or anyone who can send it UDP) goes through Header::decode and open_datagram; after the tag verifies, the
// records go through parse_records / decode_body and land in layer A. A malicious relay or LAN host can seal anything,
// so the decoders behind the tag are fuzzed with plaintext too.
//   byte 0 = mode: 0 raw datagram (header, HELLO clear part, open with a fixed key: the tag must fail);
//                  1 plaintext header|payload: parse_records, the strict round trip encode(decode(b)) == b, record_valid
//                    on every record, then seal + open_datagram + parse again;
//                  2 one record body: decode_body(type = byte 1), record_valid, encode_framed / parse_records round trip;
//                  3 a HELLO payload: Hello::decode, then the whole HELLO datagram sealed and opened.
// Seeds: the hex / plain datagrams of net/blt2-net/tests/golden/b2w2_vectors.txt (synthetic, the Rust golden vectors).
#include <cstring>
#include <string>
#include <vector>

#include "fz.h"
#include "wm_net_codec.h"
#include "wm_net_crypto.h"

using namespace wmnet;

namespace {
const SessionKeys& keys() {
  static const SessionKeys k = [] {
    Ticket t;
    for (size_t i = 0; i < t.id.size(); ++i) t.id[i] = uint8_t(i);
    for (size_t i = 0; i < t.secret.size(); ++i) t.secret[i] = uint8_t(0xA0 + i);
    return t.session_keys(0x1122334455667788ull);
  }();
  return k;
}

void parse_and_roundtrip(const uint8_t* payload, size_t n) {
  std::vector<Framed> fr;
  if (parse_records(payload, n, &fr) != WireError::None) return;
  blt2::fz::note(!fr.empty());
  const std::vector<uint8_t> back = reencode_payload(fr);
  FZ_CHECK("wm_codec", back.size() == n && (n == 0 || std::memcmp(back.data(), payload, n) == 0));
  for (const Framed& f : fr) {
    FZ_CHECK("wm_codec", record_valid(f.rec));
    FZ_CHECK("wm_codec", f.rseq.has_value() == (record_lane(f.rec) == Lane::R));
    (void)record_name(f.rec);
    (void)record_is_sparse(f.rec);
  }
}
}  // namespace

FZ_TARGET(wm_codec, MAX_DATAGRAM + 64, nullptr) {
  if (size == 0) return;
  const uint8_t mode = data[0] & 3;
  const uint8_t* d = data + 1;
  const size_t n = size - 1;
  switch (mode) {
    case 0: {
      Header h;
      (void)Header::decode(d, n, &h);
      uint16_t flags = 0;
      std::array<uint8_t, 16> tid{};
      (void)hello_clear(d, n, &flags, &tid);
      FZ_CHECK("wm_codec", clear_len(d, n) <= n);
      std::vector<uint8_t> buf(d, d + n);
      // a random tag never verifies (2^-128); the buffer must stay untouched when it does not
      if (!open_datagram(keys().s2c, buf.data(), buf.size()))
        FZ_CHECK("wm_codec", n == 0 || std::memcmp(buf.data(), d, n) == 0);
      break;
    }
    case 1: {
      if (n < HEADER_LEN) return;
      std::vector<uint8_t> dg(d, d + n);
      dg.resize(dg.size() + TAG_LEN, 0);
      Header h;
      const bool hdr_ok = Header::decode(dg.data(), dg.size(), &h) == WireError::None;
      parse_and_roundtrip(d + HEADER_LEN, n - HEADER_LEN);
      if (!hdr_ok || h.kind != KIND_DATA || h.seq == 0) return;
      // as the relay would send it: sealed, then opened by the station
      std::vector<uint8_t> sealed(d, d + n);
      seal_datagram(keys().s2c, &sealed);
      if (sealed.empty()) return;
      FZ_CHECK("wm_codec", sealed.size() == n + TAG_LEN);
      FZ_CHECK("wm_codec", open_datagram(keys().s2c, sealed.data(), sealed.size()));
      FZ_CHECK("wm_codec", std::memcmp(sealed.data(), d, n) == 0);
      Header h2;
      FZ_CHECK("wm_codec", Header::decode(sealed.data(), sealed.size(), &h2) == WireError::None);
      parse_and_roundtrip(sealed.data() + HEADER_LEN, sealed.size() - HEADER_LEN - TAG_LEN);
      break;
    }
    case 2: {
      if (n < 1) return;
      const uint8_t t = d[0];
      Record rec;
      if (decode_body(t, d + 1, n - 1, &rec) != WireError::None) return;
      blt2::fz::note(true);
      FZ_CHECK("wm_codec", record_type(rec) == t);
      if (!record_valid(rec)) return;   // a body too large to frame
      const std::optional<uint32_t> rseq = record_lane(rec) == Lane::R ? std::optional<uint32_t>(7) : std::nullopt;
      const std::vector<uint8_t> framed = encode_framed(rseq, rec);
      FZ_CHECK("wm_codec", !framed.empty());
      std::vector<Framed> fr;
      FZ_CHECK("wm_codec", parse_records(framed.data(), framed.size(), &fr) == WireError::None && fr.size() == 1);
      FZ_CHECK("wm_codec", fr[0].rec == rec);
      break;
    }
    default: {
      Hello hello;
      if (Hello::decode(d, n, &hello) != WireError::None) return;
      blt2::fz::note(true);
      Header h;
      h.kind = KIND_HELLO;
      h.session_id = 0x1122334455667788ull;
      h.seq = 1;
      std::vector<uint8_t> dg = build_hello(h, hello, keys().c2s);
      FZ_CHECK("wm_codec", dg.size() == HELLO_LEN);
      FZ_CHECK("wm_codec", open_datagram(keys().c2s, dg.data(), dg.size()));
      Hello back;
      FZ_CHECK("wm_codec", Hello::decode(dg.data() + HEADER_LEN, dg.size() - HEADER_LEN - TAG_LEN, &back) == WireError::None);
      FZ_CHECK("wm_codec", back.proto == hello.proto && back.ticket_id == hello.ticket_id && back.mac == hello.mac);
      break;
    }
  }
}

FZ_SEEDS(wm_codec) {
  std::vector<blt2::fz::Bytes> out;
  for (const std::string& l : blt2::fz::golden_lines("b2w2_vectors.txt")) {
    const bool hex = l.rfind("hex = ", 0) == 0, plain = l.rfind("plain = ", 0) == 0;
    if (!hex && !plain) continue;
    const blt2::fz::Bytes b = blt2::fz::unhex(l.substr(l.find('=') + 1));
    blt2::fz::Bytes s;
    if (hex) {
      s.push_back(0);
      s.insert(s.end(), b.begin(), b.end());
      out.push_back(s);
      continue;
    }
    if (b.size() < HEADER_LEN + TAG_LEN) continue;
    const bool is_hello = (b[3] & FLAG_KIND_MASK) == KIND_HELLO;
    s.push_back(is_hello ? 3 : 1);
    if (is_hello) s.insert(s.end(), b.begin() + HEADER_LEN, b.end() - TAG_LEN);
    else s.insert(s.end(), b.begin(), b.end() - TAG_LEN);
    out.push_back(s);
    if (!is_hello && b.size() > HEADER_LEN + TAG_LEN + 3) {   // the first record's body alone
      const size_t at = HEADER_LEN;
      const uint8_t t = b[at];
      const size_t len = size_t(b[at + 1]) | size_t(b[at + 2]) << 8;
      const size_t off = at + 3 + (lane_of(t) == Lane::R ? 4 : 0);
      if (off + len <= b.size() - TAG_LEN) {
        blt2::fz::Bytes r{2, t};
        r.insert(r.end(), b.begin() + long(off), b.begin() + long(off + len));
        out.push_back(r);
      }
    }
  }
  return out;
}
