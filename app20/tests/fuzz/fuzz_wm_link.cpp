// app20/tests/fuzz/fuzz_wm_link.cpp -- [SEC-4 r3] target wm_link (SEC-1 harness d, the record stream part): the
// station's receive path of the game lane as wp2/net_src/wm_net.cpp handle_datagram runs it (Header::decode, the
// session id, Link::receive with the replay window and the acks, parse_records, Link::recv_r's reorder buffer), on
// datagrams a malicious relay seals with the session's key. wm_net_link.* is read in place, unchanged.
// The input is a program (op % 5): 0 a sealed datagram with fuzzed header fields (seq, r_ack, r_sack, times) and a
// fuzzed record area | 1 well-formed R records (decoded from fuzzed bodies) with fuzzed rseqs | 2 raw bytes |
// 3 the relay's own Link queues fuzzed R records and builds its datagrams (acks, retransmits) | 4 time and timers.
// Invariants: R records come out in rseq order without gaps; the reorder buffer and the unacked window stay inside
// R_WINDOW; a datagram that fails the tag changes nothing.
#include <memory>
#include <optional>
#include <vector>

#include "fz.h"
#include "wm_net_codec.h"
#include "wm_net_link.h"

using namespace wmnet;

namespace {
constexpr uint64_t kSid = 0x1122334455667788ull;

const SessionKeys& keys() {
  static const SessionKeys k = [] {
    Ticket t;
    for (size_t i = 0; i < t.id.size(); ++i) t.id[i] = uint8_t(i);
    for (size_t i = 0; i < t.secret.size(); ++i) t.secret[i] = uint8_t(0xA0 + i);
    return t.session_keys(kSid);
  }();
  return k;
}

struct Station {
  Link st{LinkConfig{}, kSid, keys().c2s, keys().s2c};     // the station: sends c2s, receives s2c
  Link relay{LinkConfig{}, kSid, keys().s2c, keys().c2s};  // the relay's end
  uint64_t now = 1000000;
  uint32_t next_rseq = 1;   // the next rseq the station must deliver
  uint64_t delivered = 0;

  void receive(std::vector<uint8_t> d) {
    Header h;
    if (Header::decode(d.data(), d.size(), &h) != WireError::None || h.kind != KIND_DATA || h.session_id != kSid) return;
    const std::vector<uint8_t> before = d;
    RecvInfo info;
    if (st.receive(now, h, d.data(), d.size(), &info) != RecvError::None) {
      FZ_CHECK("wm_link", d == before);   // a refused datagram is left as it came
      return;
    }
    blt2::fz::note(true);
    std::vector<Framed> frames;
    if (parse_records(d.data() + HEADER_LEN, d.size() - HEADER_LEN - TAG_LEN, &frames) != WireError::None) return;
    std::vector<Record> out;
    for (Framed& f : frames) {
      if (!f.rseq) continue;
      out.clear();
      st.recv_r(now, *f.rseq, std::move(f.rec), &out);
      next_rseq += uint32_t(out.size());
      delivered += out.size();
      FZ_CHECK("wm_link", st.r_in_next() == next_rseq);
    }
  }
};

std::optional<Record> record_from(blt2::fz::Cursor& c) {
  const uint8_t t = c.u8();
  const std::vector<uint8_t> body = c.take(c.u16() % 600);
  Record rec;
  if (decode_body(t, body.data(), body.size(), &rec) != WireError::None) return std::nullopt;
  return rec;
}
}  // namespace

FZ_TARGET(wm_link, 16 * 1024, nullptr) {
  Station s;
  blt2::fz::Cursor c(data, size);
  int guard = 0;
  while (c.more() && ++guard < 512) {
    switch (c.u8() % 5) {
      case 0: {
        Header h;
        h.kind = KIND_DATA;
        h.session_id = kSid;
        h.seq = (c.u8() & 1) ? c.u32() : c.u16();
        h.r_ack = c.u32();
        h.r_sack = c.u32();
        h.t_tx = c.u32();
        h.t_echo = c.u32();
        h.echo = c.u8() & 1;
        DatagramBuilder b(h);
        const std::vector<uint8_t> area = c.take(c.u16() % 1150);
        (void)b.push(area.data(), area.size());
        s.receive(b.finish(keys().s2c));
        break;
      }
      case 1: {
        Header h = s.relay.make_header(s.now, KIND_DATA);
        DatagramBuilder b(h);
        const int n = 1 + c.u8() % 6;
        for (int k = 0; k < n; ++k) {
          const std::optional<Record> rec = record_from(c);
          if (!rec) continue;
          const bool rl = record_lane(*rec) == Lane::R;
          const uint32_t pick = c.u8();
          const uint32_t rseq = (pick & 3) == 0 ? c.u32() : s.next_rseq + (pick >> 2) % 40;   // mostly in the window
          const std::vector<uint8_t> f = encode_framed(rl ? std::optional<uint32_t>(rseq) : std::nullopt, *rec);
          if (!f.empty()) (void)b.push(f);
        }
        s.receive(b.finish(keys().s2c));
        break;
      }
      case 2:
        s.receive(c.take(c.u16() % 1300));
        break;
      case 3: {
        const int n = c.u8() % 8;
        for (int k = 0; k < n; ++k) {
          const std::optional<Record> rec = record_from(c);
          if (rec && record_lane(*rec) == Lane::R) (void)s.relay.queue_r(*rec, record_is_sparse(*rec));
        }
        std::vector<OutItem> items;
        BuildResult br = s.relay.build(s.now, items, true);
        for (auto& d : br.datagrams)
          if ((c.u8() & 7) != 0) s.receive(std::move(d));   // some are lost
        FZ_CHECK("wm_link", s.relay.r_unacked() <= R_WINDOW);
        break;
      }
      default:
        s.now += uint64_t(c.u16()) * ((c.u8() & 1) ? 1000 : 10);
        s.st.on_timers(s.now);
        s.relay.on_timers(s.now);
        break;
    }
  }
}

FZ_SEEDS(wm_link) {
  using blt2::fz::Bytes;
  std::vector<Bytes> out;
  // the relay queues a few R records (NOP, DS_CLOSE-like bodies of the golden datagrams) and sends them, with time
  Bytes p;
  for (int k = 0; k < 6; ++k) {
    p.insert(p.end(), {3, 2, 0, 0, 0, 0, 0, 0});   // op 3: two records of type 0 (NOP), empty bodies
    p.insert(p.end(), {1, 1, 1});                   // the datagrams arrive
    p.insert(p.end(), {4, 20, 0, 1});               // 20 ms
  }
  out.push_back(p);
  // op 1 records from the golden plain datagrams' first record bodies (type, len, body), in-window rseqs
  for (const std::string& l : blt2::fz::golden_lines("b2w2_vectors.txt")) {
    if (l.rfind("plain = ", 0) != 0) continue;
    const Bytes b = blt2::fz::unhex(l.substr(8));
    if (b.size() <= HEADER_LEN + TAG_LEN + 3 || (b[3] & FLAG_KIND_MASK) != KIND_DATA) continue;
    const uint8_t t = b[HEADER_LEN];
    const size_t len = size_t(b[HEADER_LEN + 1]) | size_t(b[HEADER_LEN + 2]) << 8;
    const size_t off = HEADER_LEN + 3 + (lane_of(t) == Lane::R ? 4 : 0);
    if (off + len > b.size() - TAG_LEN) continue;
    Bytes s{1, 1, t};
    blt2::fz::put16(s, uint32_t(len));
    s.insert(s.end(), b.begin() + long(off), b.begin() + long(off + len));
    s.push_back(4);   // rseq = next + 1
    out.push_back(s);
  }
  return out;
}
