// app20/tests/app_tests/test_lobby_chan.cpp -- SEC-2 (3.5): the B2L/3 lobby channel, C++ side.
//
// * the shared golden file net/blt2-net/tests/golden/lobby_chan_v1.txt (written by the Rust side): every key, frame and
//   reply computed here from the same fixed inputs must be byte-identical; the inline RFC 7748 / RFC 8439 vectors check
//   the Monocypher wrapper on its own;
// * tampering, replay, truncation, wrong keys, low-order points, the frame order and the session table, as the Rust
//   tests do;
// * the app's client (LobbyChannelClient) against a small in-test server on loopback and on a "public" address
//   (127.0.0.1 is a LAN address, so the public policy is driven through a mapped address): per-run LAN keys, pinned keys
//   with rotation, trust on first use, a changed key, an old (3.1) server, a forgotten session.
#include <atomic>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

#include "app/app_api.h"
#include "app/lobby_chan.h"
#include "app/lobby_chan_client.h"
#include "app/lobby_pins.h"
#include "test_main.h"
#include "test_util.h"
#include "third_party/monocypher/monocypher.h"

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace blt2;
using namespace blt2::app;
namespace lc = blt2::app::lchan;

namespace {

std::string from_hex(const std::string& h) {
  std::string b;
  if (!lc::unhex(h, &b)) return std::string();
  return b;
}
std::string hexs(const std::string& b) { return lc::hex(reinterpret_cast<const uint8_t*>(b.data()), b.size()); }
template <size_t N>
std::string hexs(const std::array<uint8_t, N>& a) {
  return lc::hex(a.data(), N);
}
lc::Key32 k32(uint8_t start) {
  lc::Key32 k;
  for (size_t i = 0; i < 32; ++i) k[i] = static_cast<uint8_t>(start + i);
  return k;
}
lc::Key32 rnd32() {
  lc::Key32 k;
  CHECK(lc::random_bytes(k.data(), k.size()));
  return k;
}

std::map<std::string, std::string> golden() {
  std::map<std::string, std::string> m;
  const std::string path = (test::repo_root() / "net" / "blt2-net" / "tests" / "golden" / "lobby_chan_v1.txt").string();
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto sp = line.find(' ');
    if (sp != std::string::npos) m[line.substr(0, sp)] = line.substr(sp + 1);
  }
  return m;
}

const char* kReq1 = "\"ListRooms\"";
const char* kResp1 = "{\"RoomList\":{\"rooms\":[]}}";
const char* kReq2 = "{\"PollRoom\":{\"room_id\":\"r1\",\"slot\":0,\"player_token\":\"0123456789abcdef\"}}";
const char* kResp2 = "{\"Error\":{\"message\":\"Oda bulunamadi.\"}}";

}  // namespace

TEST(lobby_chan_rfc_vectors) {
  // RFC 7748 §5.2 (first vector)
  lc::Key32 k, u, out;
  CHECK(lc::key_from_hex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", &k));
  CHECK(lc::key_from_hex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", &u));
  CHECK(lc::x25519(k, u, &out));
  CHECK_EQ(hexs(out), std::string("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552"));
  // RFC 8439 §2.8.2, through Monocypher's IETF AEAD as lobby_chan.cpp calls it (one message per context)
  {
    lc::Key32 key;
    CHECK(lc::key_from_hex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", &key));
    const std::string nonce = from_hex("070000004041424344454647");
    const std::string ad = from_hex("50515253c0c1c2c3c4c5c6c7");
    const std::string pt =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key.data(), reinterpret_cast<const uint8_t*>(nonce.data()));
    std::string ct(pt.size(), '\0');
    uint8_t mac[16];
    crypto_aead_write(&ctx, reinterpret_cast<uint8_t*>(&ct[0]), mac, reinterpret_cast<const uint8_t*>(ad.data()), ad.size(),
                      reinterpret_cast<const uint8_t*>(pt.data()), pt.size());
    CHECK_EQ(lc::hex(mac, 16), std::string("1ae10b594f09e26a7e902ecbd0600691"));
    CHECK_EQ(hexs(ct).substr(0, 32), std::string("d31a8d34648e60db7b86afbc53ef7ec2"));
  }
  CHECK_EQ(hexs(lc::sha256("abc")), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  CHECK_EQ(hexs(lc::sha256(std::string())), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  std::string big(1000000, 'a');
  CHECK_EQ(hexs(lc::sha256(big)), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
  // RFC 4231 test case 2 (HMAC-SHA-256)
  const std::string key = "Jefe";
  CHECK_EQ(hexs(lc::hmac_sha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(), "what do ya want for nothing?")),
           std::string("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
  // RFC 4231 test case 6 (a key longer than the block)
  const std::string long_key(131, '\xaa');
  CHECK_EQ(hexs(lc::hmac_sha256(reinterpret_cast<const uint8_t*>(long_key.data()), long_key.size(),
                                "Test Using Larger Than Block-Size Key - Hash Key First")),
           std::string("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
}

TEST(lobby_chan_golden_vectors_match_the_rust_side) {
  const auto g = golden();
  CHECK(!g.empty());
  if (g.empty()) return;
  const lc::Key32 s = k32(0x01), ce = k32(0x21), se = k32(0x41);
  lc::Sid sid;
  for (size_t i = 0; i < 16; ++i) sid[i] = static_cast<uint8_t>(0x61 + i);
  const lc::Key32 s_pub = lc::public_of(s);
  CHECK_EQ(hexs(s), g.at("server_secret"));
  CHECK_EQ(hexs(s_pub), g.at("server_pub"));
  CHECK_EQ(hexs(lc::kid_of(s_pub)), g.at("kid"));
  CHECK_EQ(hexs(lc::public_of(ce)), g.at("client_eph_pub"));
  CHECK_EQ(hexs(lc::public_of(se)), g.at("server_eph_pub"));
  std::string hs1;
  lc::ClientHs hs;
  CHECK(lc::client_hs1(s_pub, ce, &hs1, &hs));
  CHECK_EQ(hexs(lc::frame(lc::kHs1, hs1)), g.at("hs1_frame"));
  std::string hs2;
  lc::SessionKeys keys;
  CHECK_EQ(lc::server_hs(s, s_pub, hs1, se, sid, 600, &hs2, &keys), 0);
  CHECK_EQ(hexs(lc::frame(lc::kHs2, hs2)), g.at("hs2_frame"));
  lc::ClientSession cs;
  CHECK(lc::client_hs2(hs, hs2, &cs));
  CHECK(cs.keys == keys);
  CHECK_EQ(hexs(keys.h), g.at("handshake_hash"));
  CHECK_EQ(hexs(keys.c2s), g.at("k_c2s"));
  CHECK_EQ(hexs(keys.s2c), g.at("k_s2c"));
  CHECK_EQ(hexs(keys.exporter), g.at("exporter"));
  CHECK_EQ(hexs(lc::export_key(keys.exporter, "voice", "m1")), g.at("export_voice_m1"));
  std::string r1, r2;
  uint64_t c1 = 0, c2 = 0;
  CHECK(lc::seal_request(cs, kReq1, &r1, &c1));
  CHECK_EQ(c1, uint64_t(1));
  CHECK_EQ(hexs(r1), g.at("req1_frame"));
  CHECK_EQ(hexs(lc::seal_response(sid, 1, keys.s2c, kResp1)), g.at("resp1_frame"));
  CHECK(lc::seal_request(cs, kReq2, &r2, &c2));
  CHECK_EQ(c2, uint64_t(2));
  CHECK_EQ(hexs(r2), g.at("req2_frame"));
  CHECK_EQ(hexs(lc::seal_response(sid, 2, keys.s2c, kResp2)), g.at("resp2_frame"));
  // the Rust responses open here
  std::string plain;
  CHECK(lc::open_response(cs, 1, from_hex(g.at("resp1_frame")).substr(lc::kHdr), &plain));
  CHECK_EQ(plain, std::string(kResp1));
  CHECK_EQ(hexs(lc::frame(lc::kKeyq, std::string())), g.at("keyq_frame"));
  CHECK_EQ(hexs(lc::frame(lc::kKeys, std::string(1, '\x01') + std::string(reinterpret_cast<const char*>(s_pub.data()), 32))),
           g.at("keys_frame"));
  CHECK_EQ(hexs(lc::err_frame(lc::kUnknownSession)), g.at("err_unknown_session_frame"));
  CHECK_EQ(hexs(lc::legacy_refusal("\"ListRooms\"", true)), g.at("legacy_list_reply"));
  CHECK_EQ(hexs(lc::legacy_refusal("{\"CreateRoom\":{}}", true)), g.at("legacy_error_reply"));
  // the server object with the vector entropy answers HS1 byte-identically
  lc::ServerChan sc({s});
  sc.set_test_entropy(se, sid);
  lc::ConnState st;
  const lc::FrameOut o = sc.on_frame(st, lc::kHs1, hs1, 0x0a000001, 1);
  CHECK(o.kind == lc::FrameOut::Kind::Reply);
  CHECK_EQ(hexs(o.bytes), g.at("hs2_frame"));
  lc::ConnState st2;
  const lc::FrameOut q = sc.on_frame(st2, lc::kReq, from_hex(g.at("req1_frame")).substr(lc::kHdr), 0x0a000001, 2);
  CHECK(q.kind == lc::FrameOut::Kind::Request);
  CHECK_EQ(q.plain, std::string(kReq1));
}

namespace {

struct Pair {
  lc::ServerChan sc;
  lc::Key32 pub;
  lc::ClientSession cs;
  explicit Pair(lc::ChanLimits lim = {}) : sc({rnd32()}, lim) {
    pub = sc.publics()[0];
    cs = handshake(0x0a000001, 1);
  }
  lc::ClientSession handshake(uint32_t ip, uint64_t now) {
    std::string hs1;
    lc::ClientHs hs;
    CHECK(lc::client_hs1(pub, rnd32(), &hs1, &hs));
    lc::ConnState st;
    const lc::FrameOut o = sc.on_frame(st, lc::kHs1, hs1, ip, now);
    CHECK(o.kind == lc::FrameOut::Kind::Reply);
    lc::ClientSession out;
    CHECK(lc::client_hs2(hs, o.bytes.substr(lc::kHdr), &out));
    return out;
  }
  lc::FrameOut req(const std::string& frame_bytes, uint64_t now = 2) {
    lc::ConnState st;
    return sc.on_frame(st, lc::kReq, frame_bytes.substr(lc::kHdr), 0x0a000001, now);
  }
};

}  // namespace

TEST(lobby_chan_replay_tamper_truncation_refused) {
  Pair p;
  std::string f;
  uint64_t ctr = 0;
  CHECK(lc::seal_request(p.cs, kReq1, &f, &ctr));
  // every flipped byte past the header is refused (nothing is committed)
  for (size_t i = lc::kHdr; i < f.size(); ++i) {
    std::string t = f;
    t[i] = static_cast<char>(t[i] ^ 0x20);
    CHECK(p.req(t).kind == lc::FrameOut::Kind::Refuse);
  }
  for (size_t n = lc::kHdr; n < f.size(); ++n) CHECK(p.req(f.substr(0, n)).kind == lc::FrameOut::Kind::Refuse);
  // the original passes once, then is a replay
  const lc::FrameOut ok = p.req(f);
  CHECK(ok.kind == lc::FrameOut::Kind::Request);
  CHECK_EQ(ok.plain, std::string(kReq1));
  const lc::FrameOut again = p.req(f);
  CHECK(again.kind == lc::FrameOut::Kind::Refuse);
  CHECK_EQ(int(again.code), int(lc::kAuth));
  // out of order inside the window
  std::string a, b;
  uint64_t ca = 0, cb = 0;
  CHECK(lc::seal_request(p.cs, "a", &a, &ca));
  CHECK(lc::seal_request(p.cs, "b", &b, &cb));
  CHECK(p.req(b).kind == lc::FrameOut::Kind::Request);
  CHECK(p.req(a).kind == lc::FrameOut::Kind::Request);
  // a response opens only for its own counter, and never as a request
  const std::string resp = lc::seal_response(p.cs.sid, ca, ok.s2c, "x");
  std::string plain;
  CHECK(lc::open_response(p.cs, ca, resp.substr(lc::kHdr), &plain));
  CHECK(!lc::open_response(p.cs, cb, resp.substr(lc::kHdr), &plain));
  lc::Sid sid;
  uint64_t c = 0;
  CHECK(!lc::open_record(lc::kReq, p.cs.keys.c2s, resp.substr(lc::kHdr), &sid, &c, &plain));
  // an unknown session
  lc::ClientSession bogus = p.cs;
  bogus.sid[0] ^= 1;
  std::string bf;
  CHECK(lc::seal_request(bogus, kReq1, &bf, &c));
  const lc::FrameOut u = p.req(bf);
  CHECK(u.kind == lc::FrameOut::Kind::Refuse && u.code == lc::kUnknownSession);
}

TEST(lobby_chan_handshake_refusals) {
  const lc::Key32 s = rnd32();
  const lc::Key32 sp = lc::public_of(s);
  std::string hs1, hs2;
  lc::ClientHs hs;
  lc::SessionKeys keys;
  lc::Sid sid{};
  // wrong key id
  CHECK(lc::client_hs1(lc::public_of(rnd32()), rnd32(), &hs1, &hs));
  CHECK_EQ(lc::server_hs(s, sp, hs1, rnd32(), sid, 600, &hs2, &keys), int(lc::kUnknownKey));
  // a flipped tag / ephemeral
  CHECK(lc::client_hs1(sp, rnd32(), &hs1, &hs));
  for (size_t i = 8; i < hs1.size(); ++i) {
    std::string t = hs1;
    t[i] = static_cast<char>(t[i] ^ 1);
    CHECK(lc::server_hs(s, sp, t, rnd32(), sid, 600, &hs2, &keys) != 0);
  }
  // a low-order ephemeral (all zero) and a low-order server key
  std::string zero = hs1;
  std::memset(&zero[8], 0, 32);
  CHECK_EQ(lc::server_hs(s, sp, zero, rnd32(), sid, 600, &hs2, &keys), int(lc::kAuth));
  CHECK(!lc::client_hs1(lc::Key32{}, rnd32(), &hs1, &hs));
  // a forged HS2 (an impostor without the server secret)
  CHECK(lc::client_hs1(sp, rnd32(), &hs1, &hs));
  CHECK_EQ(lc::server_hs(s, sp, hs1, rnd32(), sid, 600, &hs2, &keys), 0);
  lc::ClientSession cs;
  for (size_t i = 0; i < hs2.size(); ++i) {
    std::string t = hs2;
    t[i] = static_cast<char>(t[i] ^ 4);
    CHECK(!lc::client_hs2(hs, t, &cs));
  }
  CHECK(!lc::client_hs2(hs, hs2.substr(0, hs2.size() - 1), &cs));
  CHECK(lc::client_hs2(hs, hs2, &cs));
}

TEST(lobby_chan_frame_order_and_session_table) {
  lc::ChanLimits lim;
  lim.max_sessions = 6;
  lim.per_ip_sessions = 3;
  Pair p(lim);
  lc::ConnState st;
  CHECK(p.sc.on_frame(st, lc::kKeyq, "", 1, 1).kind == lc::FrameOut::Kind::Reply);
  std::string hs1;
  lc::ClientHs hs;
  CHECK(lc::client_hs1(p.pub, rnd32(), &hs1, &hs));
  CHECK(p.sc.on_frame(st, lc::kHs1, hs1, 1, 1).kind == lc::FrameOut::Kind::Reply);
  CHECK(p.sc.on_frame(st, lc::kHs1, hs1, 1, 1).kind == lc::FrameOut::Kind::Refuse);   // a second HS1
  lc::ConnState st2;
  CHECK(p.sc.on_frame(st2, lc::kHs1, hs1, 1, 1).kind == lc::FrameOut::Kind::Reply);
  CHECK(p.sc.on_frame(st2, lc::kKeyq, "", 1, 1).kind == lc::FrameOut::Kind::Refuse);  // KEYQ only first
  for (uint8_t k : {uint8_t(lc::kKeys), uint8_t(lc::kHs2), uint8_t(lc::kResp), uint8_t(lc::kErr), uint8_t(0), uint8_t(0x7f)}) {
    lc::ConnState s3;
    CHECK(p.sc.on_frame(s3, k, std::string(40, '\0'), 1, 1).kind == lc::FrameOut::Kind::Refuse);
  }
  // bounded per source and overall
  for (int i = 0; i < 10; ++i) p.handshake(0x0a000009, 10 + i);
  CHECK(p.sc.session_count() <= 6);
  for (uint32_t ip = 20; ip < 40; ++ip) p.handshake(ip, 100 + ip);
  CHECK(p.sc.session_count() <= 6);
  // idle expiry
  Pair q;
  std::string f;
  uint64_t c = 0;
  CHECK(lc::seal_request(q.cs, kReq1, &f, &c));
  const lc::FrameOut late = q.req(f, 1 + 601ull * 1000000ull);
  CHECK(late.kind == lc::FrameOut::Kind::Refuse && late.code == lc::kUnknownSession);
  CHECK_EQ(q.sc.session_count(), size_t(0));
  // the replay window
  lc::ReplayWindow w;
  CHECK(!w.check(0));
  CHECK(w.check(1));
  w.accept(1);
  CHECK(!w.check(1));
  w.accept(70);
  CHECK(w.check(5));
  CHECK(!w.check(70));
  w.accept(200);
  CHECK(!w.check(72));   // 128 behind
  CHECK(w.check(73));
  w.accept(73);
  CHECK(!w.check(73));
  CHECK(!w.check(200));
}

#if !defined(_WIN32)
namespace {

// A blocking one-thread test server: ServerChan + a canned lobby (ListRooms -> RoomList; anything else -> echo).
struct TestServer {
  int fd = -1;
  uint16_t port = 0;
  std::thread th;
  std::atomic<bool> stop{false};
  lc::ServerChan* chan = nullptr;
  bool old31 = false;   // behave as a 3.1 server (one JSON line in, "Gecersiz istek." out)
  std::atomic<int> served{0};

  explicit TestServer(lc::ServerChan* c, bool as_old = false) : chan(c), old31(as_old) {
    fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    CHECK(bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t len = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    port = ntohs(a.sin_port);
    listen(fd, 16);
    th = std::thread([this] { run(); });
  }
  ~TestServer() {
    stop = true;
    shutdown(fd, SHUT_RDWR);
    close(fd);
    if (th.joinable()) th.join();
  }
  static bool read_n(int c, std::string* out, size_t n) {
    while (out->size() < n) {
      char b[4096];
      const ssize_t r = recv(c, b, std::min(sizeof b, n - out->size()), 0);
      if (r <= 0) return false;
      out->append(b, static_cast<size_t>(r));
    }
    return true;
  }
  void run() {
    while (!stop) {
      const int c = accept(fd, nullptr, nullptr);
      if (c < 0) return;
      timeval tv{2, 0};
      setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      serve(c);
      close(c);
    }
  }
  void serve(int c) {
    if (old31) {
      std::string line;
      char ch;
      while (recv(c, &ch, 1, 0) == 1 && ch != '\n') line.push_back(ch);
      const std::string a = "{\"Error\":{\"message\":\"Gecersiz istek.\"}}\n";
      send(c, a.data(), a.size(), 0);
      return;
    }
    lc::ConnState st;
    for (;;) {
      std::string h;
      if (!read_n(c, &h, lc::kHdr)) return;
      uint8_t kind = 0;
      size_t len = 0;
      if (!lc::parse_header(reinterpret_cast<const uint8_t*>(h.data()), h.size(), &kind, &len)) return;
      std::string body;
      if (!read_n(c, &body, len)) return;
      const lc::FrameOut o = chan->on_frame(st, kind, body, 0x7f000001, 1);
      if (o.kind == lc::FrameOut::Kind::Reply) {
        send(c, o.bytes.data(), o.bytes.size(), 0);
        continue;
      }
      if (o.kind == lc::FrameOut::Kind::Refuse) {
        const std::string e = lc::err_frame(o.code);
        send(c, e.data(), e.size(), 0);
        return;
      }
      served += 1;
      const std::string resp = o.plain == "\"ListRooms\"" ? std::string(kResp1) : std::string("{\"Error\":{\"message\":\"echo\"}}");
      const std::string f = lc::seal_response(o.sid, o.ctr, o.s2c, resp);
      send(c, f.data(), f.size(), 0);
      return;
    }
  }
};

net::V4 at(uint16_t port) {
  net::V4 v;
  net::parse_ipv4("127.0.0.1", v.ip);
  v.port = port;
  return v;
}

}  // namespace

TEST(lobby_chan_client_lan_policy_and_old_server) {
  net::init();
  lc::ServerChan sc;
  TestServer srv(&sc);
  LobbyChannelClient cl;
  ChanReply r = cl.request(at(srv.port), "\"ListRooms\"", 2000);
  CHECK(r.ok);
  CHECK_EQ(r.json, std::string(kResp1));
  // the second request reuses the session (one connection, no KEYQ, no HS1)
  const auto before = sc.stats();
  r = cl.request(at(srv.port), "\"ListRooms\"", 2000);
  CHECK(r.ok);
  const auto after = sc.stats();
  CHECK_EQ(after.handshakes, before.handshakes);
  CHECK_EQ(after.keyq, before.keyq);
  CHECK(!cl.trusted(at(srv.port).str()).has_value());   // LAN keys are never remembered
  // the LAN host restarts with a new key on the same port: the client asks again, silently
  {
    lc::ServerChan sc2;
    TestServer* p = &srv;
    p->chan = &sc2;
    r = cl.request(at(srv.port), "\"ListRooms\"", 2000);
    CHECK(r.ok);
    p->chan = &sc;
  }
  // a 3.1 server
  TestServer old(nullptr, true);
  r = cl.request(at(old.port), "\"ListRooms\"", 2000);
  CHECK(!r.ok);
  CHECK(r.fail == ChanFail::OldServer);
  // through the app's TCP lobby client: the room list shows one other-version row, the rest the ServerOld card
  auto client = make_tcp_lobby_client();
  ClientRequest list;
  list.kind = ClientRequest::Kind::ListRooms;
  LobbyResult lr = client->request("127.0.0.1:" + std::to_string(old.port), old.port, list, 0);
  CHECK(lr.ok && lr.response.kind == ServerResponse::Kind::RoomList && lr.response.rooms.size() == 1);
  CHECK(lr.response.rooms[0].net_proto != std::optional<int>(kNetProto));
  ClientRequest create;
  create.kind = ClientRequest::Kind::CreateRoom;
  create.room_name = "Oda";
  create.player_name = "Ali";
  lr = client->request("127.0.0.1:" + std::to_string(old.port), old.port, create, 0);
  CHECK(lr.ok && lr.response.kind == ServerResponse::Kind::Error);
  CHECK(problem_from_lobby_message(lr.response.message) == ProblemCode::ServerOld);
  const UiProblem card = make_problem(ProblemCode::ServerOld, Os::MacOs, lr.response.message, "", "");
  CHECK(!card.title.tr.empty() && !card.action.en.empty());
}
#endif

// The internet-address policy (pins with rotation, trust on first use, a changed key, no fallback after a pin) against
// the loopback test server, with every address treated as an internet one; and the trust file.
#if !defined(_WIN32)
TEST(lobby_chan_client_pins_first_use_and_changed_keys) {
  net::init();
  test::Scratch dir("lobby_chan");
  const std::string path = test::S(dir.dir / "lobby_servers.txt");
  const lc::Key32 live = rnd32(), next = rnd32();
  // 1. a pinned server (rotation: the server already moved to the second pin)
  lc::ServerChan pinned({next});
  TestServer ps(&pinned);
  LobbyChannelClient cl;
  cl.set_all_public_for_tests(true);
  cl.set_trust_file(path);
  cl.set_pins({lc::public_of(live), lc::public_of(next)});
  ChanReply r = cl.request(at(ps.port), "\"ListRooms\"", 2000);
  CHECK(r.ok);
  auto t = cl.trusted(at(ps.port).str());
  CHECK(t && t->first == LobbyChannelClient::Trust::Pinned && t->second == lc::public_of(next));
  CHECK_EQ(pinned.stats().keyq, uint64_t(0));   // never asked for its key
  // the same address now serves another key: never trust on first use after a pin
  lc::ServerChan impostor;
  ps.chan = &impostor;
  r = cl.request(at(ps.port), "\"ListRooms\"", 2000);
  CHECK(!r.ok && r.fail == ChanFail::Unverified);
  CHECK_EQ(impostor.stats().keyq, uint64_t(0));
  ps.chan = &pinned;
  // 2. a friend's server (no pin matches): trust on first use, remembered in the file
  lc::ServerChan friendly;
  TestServer fs_(&friendly);
  r = cl.request(at(fs_.port), "\"ListRooms\"", 2000);
  CHECK(r.ok);
  t = cl.trusted(at(fs_.port).str());
  CHECK(t && t->first == LobbyChannelClient::Trust::FirstUse && t->second == friendly.publics()[0]);
  // it restarts with a new key: the KeyChanged card, until the address is saved again
  lc::ServerChan rebuilt;
  fs_.chan = &rebuilt;
  r = cl.request(at(fs_.port), "\"ListRooms\"", 2000);
  CHECK(!r.ok && r.fail == ChanFail::KeyChanged);
  cl.forget("");
  r = cl.request(at(fs_.port), "\"ListRooms\"", 2000);
  CHECK(r.ok);
  CHECK(cl.trusted(at(fs_.port).str())->second == rebuilt.publics()[0]);
  // the file keeps both, and a fresh client reads them
  LobbyChannelClient again;
  again.set_all_public_for_tests(true);
  again.set_pins({lc::public_of(live), lc::public_of(next)});
  again.set_trust_file(path);
  CHECK(again.trusted(at(ps.port).str())->first == LobbyChannelClient::Trust::Pinned);
  CHECK(again.trusted(at(fs_.port).str())->first == LobbyChannelClient::Trust::FirstUse);
  // a forgotten session (the server's table was cleared): handshaken again, the request still answered once
  lc::ServerChan fresh({next});
  ps.chan = &fresh;
  const int before = ps.served.load();
  r = again.request(at(ps.port), "\"ListRooms\"", 2000);
  CHECK(r.ok);
  r = cl.request(at(ps.port), "\"ListRooms\"", 2000);   // cl holds a session the fresh table does not know
  CHECK(r.ok);
  CHECK_EQ(ps.served.load() - before, 2);
  ps.chan = &pinned;
}

TEST(lobby_chan_client_trust_file_round_trip) {
  test::Scratch dir("lobby_chan_file");
  const std::string path = test::S(dir.dir / "lobby_servers.txt");
  test::write_file(dir.dir / "lobby_servers.txt", "# comment\n203.0.113.5:26700 tofu " + std::string(64, 'a') +
                                                      "\n198.51.100.7:26700 pin " + std::string(64, 'b') + "\nbroken line\n");
  LobbyChannelClient cl;
  cl.set_trust_file(path);
  auto a = cl.trusted("203.0.113.5:26700");
  CHECK(a && a->first == LobbyChannelClient::Trust::FirstUse);
  auto b = cl.trusted("198.51.100.7:26700");
  CHECK(b && b->first == LobbyChannelClient::Trust::Pinned);
  cl.forget("");   // an address saved again: first-use keys go, pinned stay
  CHECK(!cl.trusted("203.0.113.5:26700"));
  CHECK(cl.trusted("198.51.100.7:26700").has_value());
  LobbyChannelClient again;
  again.set_trust_file(path);
  CHECK(!again.trusted("203.0.113.5:26700"));
  CHECK(again.trusted("198.51.100.7:26700").has_value());
  CHECK(LobbyChannelClient::is_lan_address(0x7f000001));
  CHECK(LobbyChannelClient::is_lan_address(0x0a00000a));   // 10.0.0.10
  CHECK(LobbyChannelClient::is_lan_address(0x64400001));   // 100.64.0.1
  CHECK(!LobbyChannelClient::is_lan_address(0xcb007105));  // 203.0.113.5
  CHECK(!LobbyChannelClient::is_lan_address(0xac200001));  // 172.32.0.1
}

// TEST-PIN (3.5): the key compiled into lobby_pins.h (no set_pins: what the shipped app uses). The TEST channel carries
// exactly the TEST server's public key; since LIVE-PIN (2 Dec 2026) the live channel carries exactly the live server's key
// (PKG-35-YALIN round 2: the test runs the same scenarios on both channels with the channel's own pin). Against loopback
// servers that do NOT hold the pinned key (the policy driven as for an internet address): a new address tries the pin first
// and then trusts on first use; an address remembered as pinned refuses with "Sunucu doğrulanamadı"; an address remembered
// as first use whose server changed its key refuses with "Sunucunun kimliği değişti"; through the app's TCP lobby client
// the two refusals are the two cards and no request reaches the server.
TEST(lobby_chan_compiled_pins) {
  constexpr const char* kTestPub = "2b3ce82ae95a612b6604fbf9e5be408ed7c99a39a5dd429deb20d278f95cda17";
  constexpr const char* kLivePub = "f19d952b83ec4a7c8a805e9b2b2ec352ddb8e67a15a41783849cb7bf8ae07a29";
  CHECK_EQ(sizeof(kLobbyPins) / sizeof(kLobbyPins[0]), size_t(1));
  CHECK(std::string(kTestPub) != std::string(kLivePub));
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  const char* const kPub = kLivePub;   // never the TEST key in a live app
  const std::string kFp = "e778-cdd3-f1c1-6958";
#else
  const char* const kPub = kTestPub;
  const std::string kFp = "70e3-7241-3d5d-6cef";
#endif
  {
  CHECK_EQ(std::string(kLobbyPins[0]), std::string(kPub));
  lc::Key32 pin;
  CHECK(lc::key_from_hex(kPub, &pin));
  CHECK_EQ(lc::fingerprint(pin), kFp);
  net::init();
  test::Scratch dir("lobby_chan_pin");
  const std::string path = test::S(dir.dir / "lobby_servers.txt");
  // 1. a new address, a server without the TEST key (a friend's server): the pin first (no KEYQ for it), then first use
  lc::ServerChan friendly;
  TestServer fsrv(&friendly);
  {
    LobbyChannelClient cl;   // the compiled pins
    cl.set_all_public_for_tests(true);
    cl.set_trust_file(path);
    const ChanReply r = cl.request(at(fsrv.port), "\"ListRooms\"", 2000);
    CHECK(r.ok);
    const auto t = cl.trusted(at(fsrv.port).str());
    CHECK(t && t->first == LobbyChannelClient::Trust::FirstUse && t->second == friendly.publics()[0]);
    CHECK_EQ(friendly.stats().keyq, uint64_t(1));
    CHECK(friendly.stats().refused >= uint64_t(1));   // the HS1 made with the TEST pin: unknown key
  }
  // 2. an address that proved the TEST key before (the T4 run leaves "<addr> pin <TEST pub>"), now another key: refused,
  //    never trust on first use, no KEYQ, no request served
  lc::ServerChan impostor;
  TestServer isrv(&impostor);
  lc::ServerChan rebuilt;   // 3. the friend's server set up again with a new key
  fsrv.chan = &rebuilt;
  test::write_file(dir.dir / "lobby_servers.txt", at(isrv.port).str() + " pin " + std::string(kPub) + "\n" +
                                                      at(fsrv.port).str() + " tofu " +
                                                      lc::hex(friendly.publics()[0].data(), 32) + "\n");
  {
    LobbyChannelClient cl;
    cl.set_all_public_for_tests(true);
    cl.set_trust_file(path);
    ChanReply r = cl.request(at(isrv.port), "\"ListRooms\"", 2000);
    CHECK(!r.ok && r.fail == ChanFail::Unverified);
    r = cl.request(at(fsrv.port), "\"ListRooms\"", 2000);
    CHECK(!r.ok && r.fail == ChanFail::KeyChanged);
  }
  // the app's path: the global channel client behind make_tcp_lobby_client(), the cards the screens show
  lobby_channel().set_all_public_for_tests(true);
  lobby_trust_set_file(path);
  auto client = make_tcp_lobby_client();
  ClientRequest list;
  list.kind = ClientRequest::Kind::ListRooms;
  LobbyResult lr = client->request(at(isrv.port).str(), isrv.port, list, 0);
  CHECK(lr.ok && lr.response.kind == ServerResponse::Kind::Error && lr.response.rooms.empty());
  CHECK(problem_from_lobby_message(lr.response.message) == ProblemCode::ServerUnverified);
  CHECK_EQ(make_problem(ProblemCode::ServerUnverified, Os::MacOs, lr.response.message, "", "").title.tr,
           std::string("Sunucu doğrulanamadı"));
  lr = client->request(at(fsrv.port).str(), fsrv.port, list, 0);
  CHECK(lr.ok && lr.response.kind == ServerResponse::Kind::Error && lr.response.rooms.empty());
  CHECK(problem_from_lobby_message(lr.response.message) == ProblemCode::ServerKeyChanged);
  CHECK_EQ(make_problem(ProblemCode::ServerKeyChanged, Os::MacOs, lr.response.message, "", "").title.tr,
           std::string("Sunucunun kimliği değişti"));
  CHECK_EQ(impostor.stats().keyq, uint64_t(0));
  CHECK_EQ(rebuilt.stats().keyq, uint64_t(0));
  CHECK_EQ(impostor.stats().requests, uint64_t(0));
  CHECK_EQ(rebuilt.stats().requests, uint64_t(0));
  lobby_channel().set_all_public_for_tests(false);
  lobby_trust_set_file("");
  fsrv.chan = &friendly;
  }
}

// PKG-35-YALIN round 2, pin check against the REAL relay program: runs only when BLT2_PIN_PROBE_PORT names a local
// `blt2-server` on 127.0.0.1 (started by the packaging round with the live unit's flag line and a throw-away key) and
// BLT2_PIN_PROBE_PUB is that throw-away public key; otherwise it does nothing. The compiled pins of this build are used.
//  0. the real app's loopback rule: 127.0.0.1 is a LAN address, so the pins are not consulted (KEYQ, per run, not remembered)
//  1. a new internet address whose server holds none of the pins: the pin is tried first, then trust on first use (§6)
//  2. the same address remembered as pinned: refused, card "Sunucu doğrulanamadı", nothing remembered as first use
//  3. control: the throw-away key given as the pin makes the address pinned
TEST(lobby_chan_compiled_pins_against_the_real_relay) {
  const char* port_s = std::getenv("BLT2_PIN_PROBE_PORT");
  const char* pub_s = std::getenv("BLT2_PIN_PROBE_PUB");
  if (!port_s || !*port_s || !pub_s || !*pub_s) return;
  const uint16_t port = static_cast<uint16_t>(std::atoi(port_s));
  lc::Key32 srv_pub, pin;
  CHECK(lc::key_from_hex(pub_s, &srv_pub));
  CHECK(lc::key_from_hex(kLobbyPins[0], &pin));
  CHECK(!(srv_pub == pin));
  net::init();
  test::Scratch dir("lobby_chan_probe");
  const std::string path = test::S(dir.dir / "lobby_servers.txt");
  {
    LobbyChannelClient cl;   // 0
    cl.set_trust_file(path);
    const ChanReply r = cl.request(at(port), "\"ListRooms\"", 3000);
    CHECK(r.ok);
    CHECK(!cl.trusted(at(port).str()).has_value());
  }
  {
    LobbyChannelClient cl;   // 1
    cl.set_all_public_for_tests(true);
    cl.set_trust_file(path);
    const ChanReply r = cl.request(at(port), "\"ListRooms\"", 3000);
    CHECK(r.ok);
    const auto t = cl.trusted(at(port).str());
    CHECK(t && t->first == LobbyChannelClient::Trust::FirstUse && t->second == srv_pub);
    std::fprintf(stderr, "[pin-probe] new address: ok=%d trust=%s\n", int(r.ok),
                 t ? (t->first == LobbyChannelClient::Trust::FirstUse ? "first-use" : "pinned") : "none");
  }
  test::write_file(dir.dir / "lobby_servers.txt", at(port).str() + " pin " + std::string(kLobbyPins[0]) + "\n");
  {
    LobbyChannelClient cl;   // 2
    cl.set_all_public_for_tests(true);
    cl.set_trust_file(path);
    const ChanReply r = cl.request(at(port), "\"ListRooms\"", 3000);
    CHECK(!r.ok && r.fail == ChanFail::Unverified);
    CHECK(cl.trusted(at(port).str())->first == LobbyChannelClient::Trust::Pinned);
    std::fprintf(stderr, "[pin-probe] remembered as pinned: ok=%d unverified=%d detail=%s\n", int(r.ok),
                 int(r.fail == ChanFail::Unverified), r.detail.c_str());
  }
  lobby_channel().set_all_public_for_tests(true);   // the app's own path and card
  lobby_trust_set_file(path);
  {
    auto client = make_tcp_lobby_client();
    ClientRequest list;
    list.kind = ClientRequest::Kind::ListRooms;
    const LobbyResult lr = client->request(at(port).str(), port, list, 0);
    CHECK(lr.ok && lr.response.kind == ServerResponse::Kind::Error && lr.response.rooms.empty());
    CHECK(problem_from_lobby_message(lr.response.message) == ProblemCode::ServerUnverified);
    const UiProblem card = make_problem(ProblemCode::ServerUnverified, Os::MacOs, lr.response.message, "", "");
    CHECK_EQ(card.title.tr, std::string("Sunucu doğrulanamadı"));
    std::fprintf(stderr, "[pin-probe] card tr: %s | %s\n", card.title.tr.c_str(), card.action.tr.c_str());
  }
  lobby_channel().set_all_public_for_tests(false);
  lobby_trust_set_file("");
  {
    test::write_file(dir.dir / "lobby_servers.txt", "");
    LobbyChannelClient cl;   // 3
    cl.set_all_public_for_tests(true);
    cl.set_trust_file(path);
    cl.set_pins({srv_pub});
    const ChanReply r = cl.request(at(port), "\"ListRooms\"", 3000);
    CHECK(r.ok);
    const auto t = cl.trusted(at(port).str());
    CHECK(t && t->first == LobbyChannelClient::Trust::Pinned);
  }
}
#endif

TEST(lobby_chan_problem_texts) {
  CHECK(problem_from_lobby_message(kChanMsgOldServer) == ProblemCode::ServerOld);
  CHECK(problem_from_lobby_message(kChanMsgKeyChanged) == ProblemCode::ServerKeyChanged);
  CHECK(problem_from_lobby_message(kChanMsgUnverified) == ProblemCode::ServerUnverified);
  for (ProblemCode p : {ProblemCode::ServerOld, ProblemCode::ServerKeyChanged, ProblemCode::ServerUnverified}) {
    const UiProblem c = make_problem(p, Os::Windows, "", "", "");
    CHECK(!c.title.tr.empty() && !c.title.en.empty() && !c.action.tr.empty() && !c.action.en.empty());
    CHECK(problem_from_code(problem_code(p)) == std::optional<ProblemCode>(p));
  }
  CHECK_EQ(server_reply_text(kChanMsgKeyChanged).tr, std::string("Sunucunun kimliği değişti."));
}

// Seeded random frames (any kind, any body, a valid session's sid with random rest, a valid request with random flips):
// none becomes a request, except the untouched valid request exactly once.
TEST(lobby_chan_random_frames_never_become_requests) {
  Pair p;
  uint64_t x = 0x9e3779b97f4a7c15ull;
  auto rnd = [&]() {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
  };
  std::string good;
  uint64_t ctr = 0;
  CHECK(lc::seal_request(p.cs, kReq1, &good, &ctr));
  int requests = 0;
  for (int i = 0; i < 60000; ++i) {
    const uint8_t kind = static_cast<uint8_t>(rnd() % 3 == 0 ? static_cast<uint8_t>(lc::kReq) : static_cast<uint8_t>(rnd()));
    std::string body;
    switch (rnd() % 3) {
      case 0: {
        body.resize(rnd() % 120);
        for (char& c : body) c = static_cast<char>(rnd());
        break;
      }
      case 1: {   // the live sid, random counter and ciphertext
        body = good.substr(lc::kHdr, 16);
        for (size_t k = 0; k < 8 + 16 + rnd() % 40; ++k) body.push_back(static_cast<char>(rnd()));
        break;
      }
      default: {   // the valid request with 1-3 random flips
        body = good.substr(lc::kHdr);
        const int flips = 1 + static_cast<int>(rnd() % 3);
        for (int k = 0; k < flips; ++k) body[rnd() % body.size()] ^= static_cast<char>(1 + rnd() % 255);
        break;
      }
    }
    if (body == good.substr(lc::kHdr)) continue;   // two flips that cancelled out: that is the valid request itself
    lc::ConnState st;
    if (p.sc.on_frame(st, kind, body, 0x0a000001, 2).kind == lc::FrameOut::Kind::Request) ++requests;
  }
  CHECK_EQ(requests, 0);
  CHECK(p.req(good).kind == lc::FrameOut::Kind::Request);
  CHECK(p.req(good).kind == lc::FrameOut::Kind::Refuse);
}
