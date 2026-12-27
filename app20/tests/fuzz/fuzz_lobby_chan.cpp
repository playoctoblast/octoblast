// app20/tests/fuzz/fuzz_lobby_chan.cpp -- [SEC-4 r3] target lobby_chan: the B2L/3 lobby channel (SEC-2,
// app/lobby_chan.*) on both of the app's ends: the client reading a server's frames (header, HS2, RESP) and the LAN
// host's in-app server (ServerChan::on_frame, lansrv) reading a stranger's frames.
//   byte 0 % 4: 0 parse_header | 1 client_hs2 on the HS2 body | 2 open_response on a RESP body of a real session, and
//   seal_response with a fuzzed plaintext (round trip) | 3 a connection's frame sequence into ServerChan ([kind][u16
//   len][body] repeated), with a genuine HS1 / REQ now and then so the paths behind the handshake run.
// Fixed keys and entropy (the vectors' style), no OS randomness in the inputs' paths.
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "app/lobby_chan.h"
#include "fz.h"

namespace lc = blt2::app::lchan;

namespace {
lc::Key32 key_of(uint8_t base) {
  lc::Key32 k;
  for (size_t i = 0; i < k.size(); ++i) k[i] = uint8_t(base + i);
  return k;
}

struct Fixed {
  lc::Key32 s = key_of(1), s_pub = lc::public_of(key_of(1)), e = key_of(0x40), se = key_of(0x80);
  lc::Sid sid{};
  lc::ClientHs hs;
  std::string hs1, hs2;
  lc::SessionKeys skeys;
  lc::ClientSession cs;
  bool ok = false;
  Fixed() {
    for (size_t i = 0; i < sid.size(); ++i) sid[i] = uint8_t(0xC0 + i);
    ok = lc::client_hs1(s_pub, e, &hs1, &hs) && lc::server_hs(s, s_pub, hs1, se, sid, 600, &hs2, &skeys) == 0 &&
         lc::client_hs2(hs, hs2, &cs);
  }
};
const Fixed& fixed() {
  static const Fixed f;
  return f;
}
}  // namespace

FZ_TARGET(lobby_chan, 16 * 1024, nullptr) {
  if (size == 0) return;
  const Fixed& F = fixed();
  FZ_CHECK("lobby_chan", F.ok);
  const std::string body = blt2::fz::str(data + 1, size - 1);
  switch (data[0] % 4) {
    case 0: {
      uint8_t kind = 0;
      size_t len = 0;
      if (lc::parse_header(data + 1, size - 1, &kind, &len)) blt2::fz::note(true);
      if (lc::parse_header(data + 1, size - 1, &kind, &len)) FZ_CHECK("lobby_chan", len <= lc::kMaxBody);
      break;
    }
    case 1: {
      lc::ClientSession out;
      if (lc::client_hs2(F.hs, body, &out)) FZ_CHECK("lobby_chan", body == F.hs2);   // only the genuine HS2 opens
      break;
    }
    case 2: {
      std::string plain;
      const uint64_t ctr = size > 1 ? data[1] : 1;
      blt2::fz::note(lc::open_response(F.cs, ctr, body, &plain));
      const std::string sealed = lc::seal_response(F.sid, ctr, F.skeys.s2c, body);
      std::string back;
      const std::string resp_body = sealed.size() >= lc::kHdr ? sealed.substr(lc::kHdr) : sealed;
      if (lc::open_response(F.cs, ctr, resp_body, &back)) FZ_CHECK("lobby_chan", back == body);
      break;
    }
    default: {
      lc::ServerChan srv(std::vector<lc::Key32>{F.s}, lc::ChanLimits{8, 4, 600});
      srv.set_test_entropy(F.se, F.sid);
      lc::ConnState st;
      blt2::fz::Cursor c(data + 1, size - 1);
      uint64_t now = 1000000;
      lc::ClientSession cs;
      bool have = false;
      int guard = 0;
      while (c.more() && ++guard < 64) {
        const uint8_t op = c.u8();
        uint8_t kind = op & 0x0F;
        std::string b;
        if (op & 0x80) {   // a genuine frame body
          if (!have || (op & 0x40)) {
            kind = lc::kHs1;
            b = F.hs1;
          } else {
            kind = lc::kReq;
            uint64_t ctr = 0;
            std::string fr;
            const blt2::fz::Bytes extra = c.take(c.u8() % 64);
            if (!lc::seal_request(cs, "\"ListRooms\"" + blt2::fz::str(extra.data(), extra.size()), &fr, &ctr)) break;
            b = fr.substr(lc::kHdr);
          }
        } else {
          const blt2::fz::Bytes v = c.take(c.u16() % 600);
          b = blt2::fz::str(v.data(), v.size());
        }
        const lc::FrameOut o = srv.on_frame(st, kind, b, 0x0A000001u + (op & 3), now);
        now += 1000;
        if (o.kind == lc::FrameOut::Kind::Reply && kind == lc::kHs1 && o.bytes.size() > lc::kHdr)
          have = lc::client_hs2(F.hs, o.bytes.substr(lc::kHdr), &cs) || have;
        blt2::fz::note(o.kind == lc::FrameOut::Kind::Request);
        if (o.kind == lc::FrameOut::Kind::Request) FZ_CHECK("lobby_chan", kind == lc::kReq);
        if (o.kind == lc::FrameOut::Kind::Refuse) st = lc::ConnState();   // the connection closes; a new one
      }
      FZ_CHECK("lobby_chan", srv.session_count() <= 8);
      break;
    }
  }
}

FZ_SEEDS(lobby_chan) {
  const Fixed& F = fixed();
  std::vector<blt2::fz::Bytes> out;
  auto with = [](uint8_t mode, const std::string& s) {
    blt2::fz::Bytes b{mode};
    b.insert(b.end(), s.begin(), s.end());
    return b;
  };
  out.push_back(with(0, lc::header(lc::kResp, 40)));
  out.push_back(with(1, F.hs2));
  {
    const std::string sealed = lc::seal_response(F.sid, 1, F.skeys.s2c, "{\"RoomList\":{\"rooms\":[]}}");
    blt2::fz::Bytes b{2, 1};
    b.insert(b.end(), sealed.begin() + long(lc::kHdr), sealed.end());
    out.push_back(b);
  }
  out.push_back(blt2::fz::Bytes{3, 0x01, 0, 0, 0x80, 0x80 | 0x00, 0});   // KEYQ, a genuine HS1, a genuine REQ
  for (const std::string& l : blt2::fz::golden_lines("lobby_chan_v1.txt")) {
    const size_t eq = l.find(' ');
    if (eq == std::string::npos) continue;
    const blt2::fz::Bytes h = blt2::fz::unhex(l.substr(eq + 1));
    if (h.size() >= lc::kHdr && std::memcmp(h.data(), lc::kMagic, lc::kMagicLen) == 0) {
      blt2::fz::Bytes b{0};
      b.insert(b.end(), h.begin(), h.end());
      out.push_back(b);
    }
  }
  return out;
}
