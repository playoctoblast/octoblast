// session_spect_test -- [SEY-8] the spectator lane as the app speaks it (session/spect_link.*), against the frozen
// protocol's golden vectors (docs/v31/SEY_PROTOCOL.md appendix A.4 records, A.5 watch identity and spectator HELLO; the
// same vectors as net/blt2-net/src/spect_wire.rs's tests). Synthetic data only.
#include "session/spect_link.h"

#include "spect/splr.h"
#include "wm_net_codec.h"
#include "wm_net_crypto.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace sp = blt2::session::spect;

static int g_fail = 0, g_ok = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (c) {                                                             \
      ++g_ok;                                                            \
    } else {                                                             \
      ++g_fail;                                                          \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                    \
  } while (0)

static std::vector<uint8_t> hx(const std::string& s) {
  std::vector<uint8_t> v;
  int hi = -1;
  for (char c : s) {
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (d < 0) continue;
    if (hi < 0) hi = d;
    else {
      v.push_back(uint8_t(hi * 16 + d));
      hi = -1;
    }
  }
  return v;
}
static std::string tohex(const std::vector<uint8_t>& v) {
  static const char* x = "0123456789abcdef";
  std::string s;
  for (uint8_t b : v) {
    s += x[b >> 4];
    s += x[b & 15];
  }
  return s;
}

static const char* kAssoc =
    "070000000000000002000000030000000702000002b12f5a001000000000000000000000000000000000000000000000000000000000000002b12f5a00110102"
    "030405060708090a0b0c02000000000000000000000000000000000002b12f5a001215161718191a1b1c1d1e1f20020000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000020000000701000002b12f5a"
    "001000000000000000000000000000000000000000000000000000000000000002b12f5a00120007000013034200650061000000000000000000000000000000"
    "0100000002b12f5a0011000700001503430065006d00000000000000000000000000000001000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000";

static void test_records() {
  // SPEC_REQ bodies (A.4 vectors 1-3)
  CHECK(tohex(sp::spec_req_body(0x01, 0, 0)) == "010100000000000000000000");
  CHECK(tohex(sp::spec_req_body(0x02, 0, 0)) == "020100000000000000000000");
  CHECK(tohex(sp::spec_req_body(0x01, 7, 0x72a)) == "01010000070000002a070000");
  // SPEC_OPEN
  sp::Open o;
  std::vector<uint8_t> b = hx("07000000030000000f05070020000100000158026400000000000000eb170000");
  CHECK(sp::decode_open(b.data(), b.size(), &o));
  CHECK(o.ds_epoch == 7 && o.bss_epoch == 3 && o.port == 15 && o.l == 5 && o.aid_bitmap == 7 && o.data_len == 32);
  CHECK(o.ds_flags == 1 && o.host_engine == 0 && o.spec_flags == 0 && o.codec == 1 && o.first_n == 0 && o.live_n == 6123);
  std::vector<uint8_t> r = hx("07000000030000000f05070020000101010158026400000008070000eb170000");
  CHECK(sp::decode_open(r.data(), r.size(), &o));
  CHECK(o.host_engine == sp::host_engine::INTERP && o.spec_flags == 1 && o.first_n == 1800);
  {   // refusals: a reserved byte, the seed bit, the stand-in codec 0, RESUME without first_n, a wrong length
    std::vector<uint8_t> x = b;
    x[22] = 1;
    CHECK(!sp::decode_open(x.data(), x.size(), &o));
    x = b;
    x[16] |= 0x02;
    CHECK(!sp::decode_open(x.data(), x.size(), &o));
    x = b;
    x[17] = 0;
    CHECK(!sp::decode_open(x.data(), x.size(), &o));
    x = b;
    x[16] = 1;
    CHECK(!sp::decode_open(x.data(), x.size(), &o));
    x = b;
    x[15] = 3;
    CHECK(!sp::decode_open(x.data(), x.size(), &o));
    CHECK(!sp::decode_open(b.data(), b.size() - 1, &o));
  }
  // SPEC_SETUP
  std::vector<uint8_t> setup = hx("07000000150000002801 0000");
  for (size_t i = 0; i < 0x128; ++i) setup.push_back(uint8_t((7 * i + 3) % 256));
  uint32_t e = 0, at = 0;
  std::vector<uint8_t> blk;
  CHECK(sp::decode_setup(setup.data(), setup.size(), &e, &at, &blk));
  CHECK(e == 7 && at == 21 && blk.size() == 0x128 && blk[1] == 10);
  CHECK(!sp::decode_setup(setup.data(), setup.size() - 1, &e, &at, &blk));
  // SPEC_ASSOC: the R-a run 1 shape (match BSS 3, lobby BSS 2, aids 1 and 2 swapped between them)
  std::vector<uint8_t> as = hx(kAssoc);
  std::vector<sp::AssocTable> tabs;
  CHECK(sp::decode_assoc(as.data(), as.size(), &e, &at, &tabs));
  CHECK(tabs.size() == 2 && tabs[0].kind == 2 && tabs[0].bss_epoch == 3 && tabs[0].aid_mask == 7);
  CHECK(tabs[1].kind == 1 && tabs[1].bss_epoch == 2 && tabs[1].aid_mask == 7);
  CHECK(tabs[0].mac[1][5] == 0x11 && tabs[0].mac[2][5] == 0x12 && tabs[1].mac[1][5] == 0x12 && tabs[1].mac[2][5] == 0x11);
  CHECK(tabs[1].info[1][6] == 'B' && tabs[1].info[2][6] == 'C');   // the MB names (UTF-16) of the lobby table
  {
    std::vector<uint8_t> x = as;
    x[12 + 4] = 0x03;   // a non-zero entry whose bit is clear
    CHECK(!sp::decode_assoc(x.data(), x.size(), &e, &at, &tabs));
  }
  // SPEC_SETS + the SPLR decoder: 6 sets from n 0
  std::vector<uint8_t> ss = hx("0700000000000000060001012900000000000000eb1700001707000720fe11dba80007c0180309ffc0080309c00803092000020002800210200002");
  sp::SetsHead h;
  CHECK(sp::decode_sets(ss.data(), ss.size(), &h));
  CHECK(h.first_n == 0 && h.count == 6 && h.flags == 1 && h.t_us == 41 && h.live_n == 6123 && h.data_len == 35);
  blt2::spect::SplrDecoder dec;
  std::vector<blt2::spect::SplrSet> out;
  CHECK(dec.decode(h.data, h.data_len, h.count, out) == blt2::spect::SplrError::Ok && out.size() == 6);
  CHECK(!out.empty() && out[0].n == 0 && out[0].epoch == 7 && out.back().n == 5);
  {
    std::vector<uint8_t> x = ss;
    x[4] = 0x56;   // first_n 598 with count 6: across a chunk end
    x[5] = 0x02;
    x[10] = 0;
    CHECK(!sp::decode_sets(x.data(), x.size(), &h));
    x = ss;
    x[10] = 3;   // CHUNK_END without the chunk's last set
    CHECK(!sp::decode_sets(x.data(), x.size(), &h));
    CHECK(!sp::decode_sets(ss.data(), 24, &h));   // no data
  }
  // SPEC_EVENT: the eight kinds of A.4, then refusals
  const char* evs[] = {"07000000ea17000001ff000000000000", "07000000041000000202000009000000", "07000000041000000303010000000000",
                       "07000000041000000402000000000000", "07000000041000000500000000000000", "07000000041000000600000000000000",
                       "000000000410000007ff000000000000", "070000000410000008ff000000000000"};
  for (int k = 0; k < 8; ++k) {
    std::vector<uint8_t> x = hx(evs[k]);
    sp::Event ev;
    CHECK(sp::decode_event(x.data(), x.size(), &ev) && ev.kind == k + 1);
  }
  {
    std::vector<uint8_t> x = hx(evs[0]);
    sp::Event ev;
    x[11] = 1;
    CHECK(!sp::decode_event(x.data(), x.size(), &ev));
    x = hx(evs[0]);
    x[8] = 11;   // an unknown kind is a protocol error in this release
    CHECK(!sp::decode_event(x.data(), x.size(), &ev));
    x = hx(evs[0]);
    x[8] = 9;   // [REJOIN-1] REJOIN_LIVE needs a seat (aid 0..7): with NO_AID it is malformed
    CHECK(!sp::decode_event(x.data(), x.size(), &ev));
    x[9] = 2;
    CHECK(sp::decode_event(x.data(), x.size(), &ev) && ev.kind == 9 && ev.aid == 2);
    x[8] = 10;   // REJOIN_REFUSED needs a reason 1..4
    CHECK(!sp::decode_event(x.data(), x.size(), &ev));
    x[10] = 3;
    CHECK(sp::decode_event(x.data(), x.size(), &ev) && ev.kind == 10 && ev.reason == 3);
    x[10] = 5;   // [BOT-1] 5 (no free computer seat) and 6 (host gone) are reasons too; 7 is not
    CHECK(sp::decode_event(x.data(), x.size(), &ev) && ev.reason == 5);
    x[10] = 6;
    CHECK(sp::decode_event(x.data(), x.size(), &ev) && ev.reason == 6);
    x[10] = 7;
    CHECK(!sp::decode_event(x.data(), x.size(), &ev));
    x = hx(evs[3]);
    x[9] = 0;   // K1 of aid 0
    CHECK(!sp::decode_event(x.data(), x.size(), &ev));
  }
  {   // [REJOIN-1] the returning station's uplink bodies, byte for byte as net/blt2-net/src/spect_wire.rs encodes them
    CHECK(sp::rejoin_ready_body(7, 0x1234) == hx("0700000034120000" "00000000"));
    // [BOT-1] the newcomer's TAKE_READY (net/blt2-net spect_wire.rs take_ready_bytes_and_refusals); aid 0 never in the mask
    CHECK(sp::take_ready_body(7, 0x1234, 0xFC) == hx("0700000034120000" "fc000000"));
    CHECK(sp::take_ready_body(7, 0x1234, 0xFD) == hx("0700000034120000" "fc000000"));
    // [GEC-1] the empty seats in the byte after com_mask (spect_wire.rs): never aid 0, never a computer seat
    CHECK(sp::take_ready_body(7, 0x1234, 0x0C, 0xF0) == hx("0700000034120000" "0cf00000"));
    CHECK(sp::take_ready_body(7, 0x1234, 0x0C, 0xFD) == hx("0700000034120000" "0cf00000"));
    CHECK(sp::rejoin_keys_body(7, 0x10, {0x0001, 0x2010}) == hx("0700000010000000" "02000000" "0100" "1020"));
    // [3.7 M-DONUS RJ-TOUCH] the run's touch: the same record with ds_epoch | kRejoinTouchTag, released 0xFFFF, a point x | y << 8
    CHECK(sp::rejoin_keys_body(7 | sp::kRejoinTouchTag, 0x10, {sp::kRejoinTouchNone, uint16_t(64 | (48 << 8))}) ==
          hx("0700008010000000" "02000000" "ffff" "4030"));
  }
}

static void test_watch_and_hello() {
  std::string real = "blt2-2.0 network identity v3\nstatic=";
  for (int i = 0; i < 32; ++i) real += "ab";
  real += "\npolicy=lockstep\nengine=class:lockstep-1\njit=class\nrenderer=soft\naudio_interp=none\nconsole=ds\nboot=direct\n"
          "rtc=2026-01-01T12:00:00\nmp=null\nbios9=";
  std::string free_ = real;
  for (int i = 0; i < 32; ++i) real += "11";
  for (int i = 0; i < 32; ++i) free_ += "44";
  real += "\nbios7=";
  free_ += "\nbios7=";
  for (int i = 0; i < 32; ++i) real += "22";
  for (int i = 0; i < 32; ++i) free_ += "55";
  real += "\nfirmware=";
  free_ += "\nfirmware=";
  for (int i = 0; i < 32; ++i) real += "33", free_ += "33";
  real += "\n";
  free_ += "\n";
  const std::string w = blt2::session::watch_identity_of(real);
  CHECK(w == "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1");
  CHECK(blt2::session::watch_identity_of(free_) == w);   // FreeBIOS may watch a real-BIOS room (ruling 140 item 4)
  std::string other = real;
  other.replace(other.find("static=") + 7, 64, std::string(32 * 2, 'c'));
  CHECK(blt2::session::watch_identity_of(other) != w);
  // the spectator HELLO with the golden keys, as B2W/3 since SEC-3 (version 3, HELLO body sealed with ChaCha20-Poly1305): byte for byte
  // what net/blt2-net spect_wire.rs hello_datagram makes from the same inputs (golden_spectator_hello_a5 checks its clear part)
  std::array<uint8_t, 8> w8{};
  CHECK(sp::watch8_of(w, &w8));
  CHECK(!sp::watch8_of(w.substr(1), &w8) && !sp::watch8_of(std::string(64, 'G'), &w8));
  sp::watch8_of(w, &w8);
  wmnet::Ticket t;
  for (int i = 0; i < 16; ++i) t.id[size_t(i)] = uint8_t(i);
  for (int i = 0; i < 32; ++i) t.secret[size_t(i)] = uint8_t(0xA0 + i);
  const uint64_t sid = 0x1122334455667788ull;
  const wmnet::SessionKeys keys = t.session_keys(sid);
  wmnet::Header hd;
  hd.kind = wmnet::KIND_HELLO;
  hd.session_id = sid;
  hd.seq = 1;
  hd.t_tx = 0x01020304;
  std::vector<uint8_t> hb;
  wmnet::Writer wr(hb);
  hd.encode(wr);
  std::array<uint8_t, 20> rom{};
  rom.fill(0x5A);
  const std::vector<uint8_t> d = sp::hello_datagram(hb.data(), sp::hello_payload(t.id, w8, rom, 0x199C82CC000ull), &keys.c2s);
  CHECK(d.size() == 256);
  CHECK(tohex(d) ==
        "b2570301887766554433221101000000000000000000000004030201000000000000000003000100000102030405060708090a0b0c0d0e0fc0525645863020e9"
        "b42f91e0f93ffbae2b4c1c69e89ce4df7c815425cf2c3b7c30be79abf55e387410a90e81e728f22d0206c4a751c3aa4240bd9d376113123e55d3413f41989002"
        "a8090b628a0ba474988b215f4e3bfb23c20bd7619853968aebda2770e03e46d53245028498f37981a24e4b72ab0a627bb3efc77d53f17c5fe5ed810c2a29194f"
        "a9fe75ddd219732e1d2f4a731f2dfd360503554892358346f0d5b5f91236083de34591898134280684e6af6eb56f0d2c21ff9b01e9a1ae3b802135750b572236");
  wmnet::Hello mh;
  CHECK(wmnet::Hello::decode(d.data() + wmnet::HEADER_LEN, d.size() - wmnet::HEADER_LEN - wmnet::TAG_LEN, &mh) != wmnet::WireError::None);
}

// [B5-FMT2] a stored file: both formats open (BLT2SRP1 / BLT2SRP2 with the key watch8), a key this build does not know and a
// mixed magic are refused before anything plays; the player's controls and progress round-trip through the link
static std::string write_replay(const std::string& name, const std::string& magic, const std::string& json) {
  std::vector<uint8_t> f(magic.begin(), magic.end());
  f.push_back(' ');
  f.insert(f.end(), json.begin(), json.end());
  f.push_back('\n');
  auto rec = [&](uint8_t t, size_t len) {
    f.push_back(t);
    f.push_back(uint8_t(len));
    f.push_back(uint8_t(len >> 8));
    for (size_t i = 0; i < len; ++i) f.push_back(uint8_t(i + t));
  };
  rec(0x0B, 36);
  rec(0x0F, 12);
  rec(0x0D, 30);
  uint8_t h[32];
  wmnet::sha256(f.data(), f.size(), h);
  f.push_back(0x00);
  f.push_back(0x20);
  f.push_back(0x00);
  f.insert(f.end(), h, h + 32);
  const char* tmp = std::getenv("TMPDIR");
  const std::string path = std::string(tmp && *tmp ? tmp : "/tmp") + "/session_spect_b5fmt2_" + name + ".b5r";
  std::ofstream o(path, std::ios::binary);
  o.write(reinterpret_cast<const char*>(f.data()), std::streamsize(f.size()));
  return path;
}

static void test_file_formats() {
  const std::string watch = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";
  const std::string tail = std::string("\"match_id\":\"") + std::string(64, 'a') + "\",\"sets\":700,\"watch\":\"b12ecbfed8451c64\",\"end\":\"close\"}";
  struct Case {
    const char* name;
    const char* magic;
    std::string head;
    int want;   // 0 = refused, else the format
  };
  const Case cases[] = {
      {"f1", "BLT2SRP1", "{\"format\":1," + tail, 1},
      {"f2", "BLT2SRP2", "{\"format\":2,\"rev\":1,\"key\":\"watch8\"," + tail, 2},
      {"f2rev7", "BLT2SRP2", "{\"format\":2,\"rev\":7,\"key\":\"watch8\",\"sim\":\"x\"," + tail, 2},
      {"f2sim", "BLT2SRP2", "{\"format\":2,\"rev\":2,\"key\":\"sim1\"," + tail, 0},
      {"f2norev", "BLT2SRP2", "{\"format\":2,\"key\":\"watch8\"," + tail, 0},
      {"f2rev0", "BLT2SRP2", "{\"format\":2,\"rev\":0,\"key\":\"watch8\"," + tail, 0},
      {"mixed1", "BLT2SRP1", "{\"format\":2,\"rev\":1,\"key\":\"watch8\"," + tail, 0},
      {"mixed2", "BLT2SRP2", "{\"format\":1," + tail, 0},
      {"f1key", "BLT2SRP1", "{\"format\":1,\"key\":\"watch8\"," + tail, 0},
      {"f3", "BLT2SRP3", "{\"format\":3," + tail, 0},
  };
  for (const Case& k : cases) {
    blt2::session::SpectatorConfig c;
    c.watch = watch;
    c.file_path = write_replay(k.name, k.magic, k.head);
    sp::Link l(c);
    std::string err;
    const bool ok = l.start(&err);
    CHECK(ok == (k.want != 0));
    if (ok != (k.want != 0)) std::fprintf(stderr, "  case %s: %s\n", k.name, err.c_str());
    if (ok) {
      CHECK(l.file_mode() && l.file_format() == k.want);
      blt2::session::ReplayControls ctl;
      ctl.paused = true;
      ctl.speed = 4;
      ctl.next_round = 3;
      l.set_replay_controls(ctl);
      const blt2::session::ReplayControls back = l.replay_controls();
      CHECK(back.paused && back.speed == 4 && back.next_round == 3);
      blt2::session::ReplayProgress pr;
      pr.round = 2;
      pr.t_ms = 1234;
      pr.seeking = true;
      l.report_replay(pr);
      const blt2::session::ReplayProgress pb = l.replay_progress();
      CHECK(pb.round == 2 && pb.t_ms == 1234 && pb.seeking);
    }
    l.stop();
    std::remove(c.file_path.c_str());
  }
  // a live link (no file) keeps the defaults
  blt2::session::SpectatorConfig live;
  sp::Link ll(live);
  CHECK(ll.file_format() == 0 && !ll.replay_controls().paused);
}

// [3.6 DURUM-UYGULAMA] SPEC_SEED (0x10) against net/blt2-net/tests/golden/seed_records.txt (written by tests/seed_lobby.rs):
// every OK body decodes and encodes back byte for byte (and its framed R record is type 0x10, the body's length, the rseq,
// the body); every BAD body is refused by the strict decoder
static void test_seed_golden() {
  std::string here = __FILE__;
  const size_t cut = here.rfind("app20/tests/session_spect/");
  std::ifstream f(cut == std::string::npos ? std::string() : here.substr(0, cut) + "net/blt2-net/tests/golden/seed_records.txt");
  CHECK(bool(f));
  std::string line;
  int ok_n = 0, bad_n = 0;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    const size_t a = line.find(' '), b = a == std::string::npos ? a : line.find(' ', a + 1);
    if (a == std::string::npos || b == std::string::npos) continue;
    const std::string kind = line.substr(0, a), name = line.substr(a + 1, b - a - 1);
    const size_t c = line.find(' ', b + 1);
    const std::vector<uint8_t> body = hx(line.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1));
    sp::SeedRec r;
    const bool dec = sp::decode_seed(body.data(), body.size(), &r);
    if (kind == "OK") {
      ++ok_n;
      if (!dec) std::fprintf(stderr, "  seed %s: not decoded\n", name.c_str());
      CHECK(dec && sp::encode_seed(r) == body);
      if (c != std::string::npos) {
        std::vector<uint8_t> framed{sp::kSpecSeed, uint8_t(body.size()), uint8_t(body.size() >> 8), 0x04, 0x03, 0x02, 0x01};
        framed.insert(framed.end(), body.begin(), body.end());
        CHECK(tohex(framed) == line.substr(c + 1));
      }
    } else if (kind == "BAD") {
      ++bad_n;
      if (dec) std::fprintf(stderr, "  seed %s: decoded (want refused)\n", name.c_str());
      CHECK(!dec);
    }
  }
  CHECK(ok_n >= 10 && bad_n >= 5);
}

int main() {
  test_seed_golden();
  test_records();
  test_watch_and_hello();
  test_file_formats();
  std::printf("session_spect: %d checks, %d failed\n", g_ok + g_fail, g_fail);
  return g_fail ? 1 : 0;
}
