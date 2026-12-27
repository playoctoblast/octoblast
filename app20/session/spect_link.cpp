// app20/session/spect_link.cpp -- see spect_link.h ([SEY-8], docs/v35/SEY-8.md).
#include "session/spect_link.h"

#include "sha1.h"
#include "spect/splr.h"
#include "wm_net_codec.h"
#include "wm_net_crypto.h"
#include "wm_net_link.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace blt2::session {

namespace spect {
namespace {

using clk = std::chrono::steady_clock;

// SEY_PROTOCOL §14
constexpr uint8_t kSpecReq = 0x0A, kSpecOpen = 0x0B, kSpecSetup = 0x0C, kSpecSets = 0x0D, kSpecEvent = 0x0E, kSpecAssoc = 0x0F;
constexpr uint16_t kHelloFlagSpectator = 0x0001;
constexpr uint8_t kRoleSpectator = 2;
constexpr uint32_t kServerFlagSpectate = 0x00000002;
constexpr uint32_t kChunkSets = 600;
constexpr size_t kSetupBytes = 0x128, kTableBytes = 8 + 8 * 36, kSetsHead = 24, kSetsDataMax = 1052;
constexpr uint8_t kReqFromStart = 0x01, kReqNextSession = 0x02;
constexpr uint64_t kHelloEveryUs = 250000, kEchoQuietUs = 150000, kReqRetxUs = 200000;
constexpr uint64_t kDropUs = 5000000;   // T_drop: the relay forgets a silent spectator; this side binds again
constexpr size_t kSetsMax = 400000;     // decoded sets kept ahead of the rebuild (about 1.9 h of match)

uint64_t mono_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(clk::now().time_since_epoch()).count());
}
uint64_t wall_ms() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
uint64_t le64(const uint8_t* p) { return uint64_t(le32(p)) | (uint64_t(le32(p + 4)) << 32); }
void put16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); }
void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); }
void put64(std::vector<uint8_t>& v, uint64_t x) { for (int i = 0; i < 8; ++i) v.push_back(uint8_t(x >> (8 * i))); }
unsigned popcount16(uint16_t b) { unsigned c = 0; for (; b; b = uint16_t(b & (b - 1u))) ++c; return c; }

// ---- a UDP socket (IPv4, blocking with a select() timeout) ----
#if defined(_WIN32)
using sock_t = SOCKET;
const sock_t kBad = INVALID_SOCKET;
void sock_close(sock_t s) { closesocket(s); }
#else
using sock_t = int;
const sock_t kBad = -1;
void sock_close(sock_t s) { ::close(s); }
#endif
bool sock_init() {
#if defined(_WIN32)
  static bool ok = [] {
    WSADATA w;
    return WSAStartup(MAKEWORD(2, 2), &w) == 0;
  }();
  return ok;
#else
  return true;
#endif
}
bool resolve(const std::string& host_port, sockaddr_in* out, std::string* err) {
  const size_t c = host_port.rfind(':');
  if (c == std::string::npos || c == 0 || c + 1 >= host_port.size()) {
    *err = "the relay address is not host:port";
    return false;
  }
  const std::string host = host_port.substr(0, c);
  const long port = std::strtol(host_port.c_str() + c + 1, nullptr, 10);
  if (port <= 0 || port > 65535) {
    *err = "the relay port is not valid";
    return false;
  }
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) {
    *err = "cannot resolve the relay host";
    return false;
  }
  std::memcpy(out, res->ai_addr, sizeof(sockaddr_in));
  freeaddrinfo(res);
  out->sin_port = htons(uint16_t(port));
  return true;
}
// one datagram within timeout_ms: >= 0 bytes, -1 none
int recv_dgram(sock_t s, uint8_t* buf, int cap, int timeout_ms) {
  fd_set rf;
  FD_ZERO(&rf);
  FD_SET(s, &rf);
  timeval tv;
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  if (select(int(s) + 1, &rf, nullptr, nullptr, &tv) <= 0) return -1;
  sockaddr_in from{};
#if defined(_WIN32)
  int fl = int(sizeof from);
#else
  socklen_t fl = sizeof from;
#endif
  const int n = int(recvfrom(s, reinterpret_cast<char*>(buf), cap, 0, reinterpret_cast<sockaddr*>(&from), &fl));
  return n;
}

}  // namespace

// ───────────────────────────── pure decoders ─────────────────────────────

bool decode_open(const uint8_t* b, size_t n, Open* o) {
  if (n != 32) return false;
  Open x;
  x.ds_epoch = le32(b);
  x.bss_epoch = le32(b + 4);
  x.port = b[8];
  x.l = b[9];
  x.aid_bitmap = le16(b + 10);
  x.data_len = le16(b + 12);
  x.ds_flags = b[14];
  x.host_engine = b[15];
  x.spec_flags = b[16];
  x.codec = b[17];
  const uint16_t chunk = le16(b + 18), batch = le16(b + 20), res = le16(b + 22);
  x.first_n = le32(b + 24);
  x.live_n = le32(b + 28);
  if (x.port >= 16 || x.l < 1 || x.l > 16) return false;
  if (!(x.aid_bitmap & 1) || x.aid_bitmap > 0xFF || !wmnet::ds_slots_ok(x.aid_bitmap, x.data_len)) return false;
  if (x.ds_flags & ~wmnet::ds_open_flags::KNOWN) return false;
  if (x.host_engine > 2) return false;
  if (x.spec_flags & ~0x01u) return false;
  if (((x.spec_flags & 1) != 0) != (x.first_n > 0)) return false;
  if (x.codec != blt2::spect::kSplrCodecId) return false;   // the apps know SPLR v1 only (SEY-6)
  if (chunk != kChunkSets || batch != 100 || res != 0) return false;
  if (x.first_n % kChunkSets) return false;
  if (x.live_n + 1u < x.first_n) return false;
  *o = x;
  return true;
}

bool decode_assoc(const uint8_t* b, size_t n, uint32_t* ds_epoch, uint32_t* at_n, std::vector<AssocTable>* tabs) {
  if (n < 12) return false;
  const uint8_t ntab = b[8];
  if (ntab < 1 || ntab > 2 || b[9] || le16(b + 10)) return false;
  if (n != 12 + kTableBytes * ntab) return false;
  std::vector<AssocTable> out;
  for (uint8_t i = 0; i < ntab; ++i) {
    const uint8_t* t = b + 12 + kTableBytes * i;
    AssocTable a;
    a.bss_epoch = le32(t);
    a.aid_mask = t[4];
    a.kind = t[5];
    if (le16(t + 6) || !(a.aid_mask & 1)) return false;
    if (a.kind != (i == 0 ? 2 : 1)) return false;
    for (size_t aid = 0; aid < 8; ++aid) {
      const uint8_t* e = t + 8 + 36 * aid;
      std::memcpy(a.mac[aid].data(), e, 6);
      std::memcpy(a.info[aid].data(), e + 6, 30);
      if (!(a.aid_mask & (1u << aid)))
        for (size_t k = 0; k < 36; ++k)
          if (e[k]) return false;
    }
    out.push_back(a);
  }
  *ds_epoch = le32(b);
  *at_n = le32(b + 4);
  *tabs = std::move(out);
  return true;
}

bool decode_setup(const uint8_t* b, size_t n, uint32_t* ds_epoch, uint32_t* at_n, std::vector<uint8_t>* block) {
  if (n != 12 + kSetupBytes || le16(b + 8) != kSetupBytes || le16(b + 10)) return false;
  *ds_epoch = le32(b);
  *at_n = le32(b + 4);
  block->assign(b + 12, b + 12 + kSetupBytes);
  return true;
}

bool decode_sets(const uint8_t* b, size_t n, SetsHead* s) {
  if (n <= kSetsHead || n - kSetsHead > kSetsDataMax) return false;
  SetsHead x;
  x.ds_epoch = le32(b);
  x.first_n = le32(b + 4);
  x.count = le16(b + 8);
  x.flags = b[10];
  x.codec = b[11];
  x.t_us = le64(b + 12);
  x.live_n = le32(b + 20);
  x.data = b + kSetsHead;
  x.data_len = n - kSetsHead;
  const uint32_t off = x.first_n % kChunkSets;
  if (x.count < 1 || x.count > kChunkSets || off + x.count > kChunkSets) return false;
  if (x.flags & ~0x03u) return false;
  if ((x.flags & 1) && off) return false;
  if (((x.flags & 2) != 0) != ((off + x.count) % kChunkSets == 0)) return false;
  if (x.codec != blt2::spect::kSplrCodecId) return false;
  if (x.live_n + 1u < x.first_n + x.count) return false;
  *s = x;
  return true;
}

bool decode_event(const uint8_t* b, size_t n, Event* e) {
  if (n != 16 || b[11]) return false;
  Event x;
  x.ds_epoch = le32(b);
  x.n = le32(b + 4);
  x.kind = b[8];
  x.aid = b[9];
  x.reason = b[10];
  x.arg = le32(b + 12);
  const bool child = x.aid >= 1 && x.aid <= 7;
  bool ok = false;
  switch (x.kind) {
    case ev::CLOSE: ok = x.aid == 0xFF && x.reason <= 4 && x.arg == 0; break;
    case ev::JOIN: ok = x.aid <= 7 && x.reason == 0; break;
    case ev::LEFT: ok = child && x.reason <= 3 && x.arg == 0; break;
    case ev::K1: ok = child && x.reason == 0 && x.arg == 0; break;
    case ev::HOST_STATUE:
    case ev::PARENT_LOST: ok = x.aid == 0 && x.reason == 0 && x.arg == 0; break;
    case ev::ROOM_END: ok = x.aid == 0xFF && x.reason == 0 && x.arg == 0 && x.ds_epoch == 0; break;
    case ev::NO_HISTORY: ok = x.aid == 0xFF && x.reason == 0 && x.arg == 0; break;
    case ev::REJOIN_LIVE: ok = x.aid <= 7 && x.reason == 0 && x.arg == 0; break;   // [REJOIN-1]
    case ev::REJOIN_REFUSED: ok = (x.aid <= 7 || x.aid == 0xFF) && x.reason >= 1 && x.reason <= 6 && x.arg == 0; break;   // [BOT-1] 5, 6
    default: ok = false;   // an unknown kind is a protocol error in this release (§11.3)
  }
  if (!ok) return false;
  *e = x;
  return true;
}

// ---- [3.6 DURUM-UYGULAMA] SPEC_SEED bodies (seed_wire.rs encode_body / decode_body) ----
std::vector<uint8_t> encode_seed(const SeedRec& r) {
  std::vector<uint8_t> v;
  v.push_back(r.sub);
  switch (r.sub) {
    case seed::OPEN:
      v.push_back(r.box_kind);
      v.push_back(r.point);
      v.push_back(0);
      put32(v, r.xfer);
      put32(v, r.ds_epoch);
      put32(v, r.n);
      put32(v, r.size);
      v.insert(v.end(), r.sha256.begin(), r.sha256.end());
      put32(v, r.base_epoch);
      put32(v, r.base_n);
      v.insert(v.end(), r.watch8.begin(), r.watch8.end());
      put32(v, 0);
      break;
    case seed::DATA:
      v.push_back(0);
      put16(v, 0);
      put32(v, r.xfer);
      put32(v, r.offset);
      v.insert(v.end(), r.data.begin(), r.data.end());
      break;
    case seed::END:
      v.push_back(0);
      put16(v, 0);
      put32(v, r.xfer);
      put32(v, r.size);
      put32(v, 0);
      break;
    case seed::STATUS:
      v.push_back(r.code);
      put16(v, 0);
      put32(v, r.xfer);
      put32(v, r.ds_epoch);
      put32(v, r.n);
      break;
    case seed::READY:
      v.push_back(0);
      put16(v, 0);
      put32(v, r.ds_epoch);
      put32(v, r.n);
      put32(v, 0);
      break;
    default:
      break;
  }
  return v;
}

bool decode_seed(const uint8_t* b, size_t n, SeedRec* out) {
  if (!b || n < 4) return false;
  SeedRec r;
  r.sub = b[0];
  switch (r.sub) {
    case seed::OPEN: {
      if (n != seed::kOpenBytes || b[3] != 0 || le32(b + 68) != 0) return false;
      r.box_kind = b[1];
      r.point = b[2];
      r.xfer = le32(b + 4);
      r.ds_epoch = le32(b + 8);
      r.n = le32(b + 12);
      r.size = le32(b + 16);
      std::memcpy(r.sha256.data(), b + 20, 32);
      r.base_epoch = le32(b + 52);
      r.base_n = le32(b + 56);
      std::memcpy(r.watch8.data(), b + 60, 8);
      if (r.box_kind != seed::FULL && r.box_kind != seed::DELTA) return false;
      if (r.point != seed::PT_J && r.point != seed::PT_R && r.point != seed::PT_P) return false;
      if (r.point == seed::PT_R && r.box_kind != seed::FULL) return false;
      if (r.point == seed::PT_P && r.box_kind != seed::DELTA) return false;   // [G-SUNUCU-NOKTA]
      if (r.box_kind == seed::FULL && (r.base_epoch || r.base_n)) return false;
      if (r.size < seed::kBoxHead) return false;
      break;
    }
    case seed::DATA: {
      if (n < seed::kDataHead + 1 || n > seed::kDataHead + seed::kDataMax || b[1] || le16(b + 2)) return false;
      r.xfer = le32(b + 4);
      r.offset = le32(b + 8);
      if (uint64_t(r.offset) + (n - seed::kDataHead) > 0xFFFFFFFFull) return false;
      r.data.assign(b + seed::kDataHead, b + n);
      break;
    }
    case seed::END:
      if (n != 16 || b[1] || le16(b + 2) || le32(b + 12)) return false;
      r.xfer = le32(b + 4);
      r.size = le32(b + 8);
      break;
    case seed::STATUS:
      if (n != 16 || le16(b + 2) || b[1] > seed::st::MAX) return false;
      r.code = b[1];
      r.xfer = le32(b + 4);
      r.ds_epoch = le32(b + 8);
      r.n = le32(b + 12);
      break;
    case seed::READY:
      if (n != 16 || b[1] || le16(b + 2) || le32(b + 12)) return false;
      r.ds_epoch = le32(b + 4);
      r.n = le32(b + 8);
      break;
    default:
      return false;
  }
  *out = std::move(r);
  return true;
}

bool watch8_of(const std::string& w, std::array<uint8_t, 8>* out) {
  if (w.size() != 64) return false;
  auto hv = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (char c : w)
    if (hv(c) < 0) return false;
  for (size_t i = 0; i < 8; ++i) (*out)[i] = uint8_t(hv(w[2 * i]) * 16 + hv(w[2 * i + 1]));
  return true;
}

std::vector<uint8_t> spec_req_body(uint8_t flags, uint32_t resume_epoch, uint32_t resume_n) {
  std::vector<uint8_t> b;
  b.push_back(flags);
  b.push_back(0x01);   // codecs: SPLR v1
  put16(b, 0);
  put32(b, resume_epoch);
  put32(b, resume_epoch ? resume_n : 0);
  return b;
}

std::vector<uint8_t> rejoin_ready_body(uint32_t ds_epoch, uint32_t n) {   // [REJOIN-1]
  std::vector<uint8_t> b;
  put32(b, ds_epoch);
  put32(b, n);
  put32(b, 0);
  return b;
}

std::vector<uint8_t> take_ready_body(uint32_t ds_epoch, uint32_t n, uint8_t com_mask, uint8_t free_mask) {   // [BOT-1]
  std::vector<uint8_t> b;
  put32(b, ds_epoch);
  put32(b, n);
  b.push_back(uint8_t(com_mask & 0xFEu));
  b.push_back(uint8_t(free_mask & 0xFEu & ~com_mask));   // [GEC-1] the empty seats (never aid 0, never a computer seat)
  b.push_back(0);
  b.push_back(0);
  return b;
}

std::vector<uint8_t> rejoin_keys_body(uint32_t ds_epoch, uint32_t first_n, const std::vector<uint16_t>& keys) {   // [REJOIN-1]
  std::vector<uint8_t> b;
  put32(b, ds_epoch);
  put32(b, first_n);
  b.push_back(uint8_t(keys.size()));
  b.push_back(0);
  put16(b, 0);
  for (uint16_t k : keys) put16(b, k);
  return b;
}

std::vector<uint8_t> hello_payload(const std::array<uint8_t, 16>& ticket_id, const std::array<uint8_t, 8>& watch8,
                                   const std::array<uint8_t, 20>& rom_sha1, uint64_t client_time_ms) {
  std::vector<uint8_t> b;
  put16(b, wmnet::PROTO_VERSION);
  put16(b, kHelloFlagSpectator);
  b.insert(b.end(), ticket_id.begin(), ticket_id.end());
  b.insert(b.end(), 6, 0);   // mac: zero (no station)
  put16(b, 0);
  b.insert(b.end(), watch8.begin(), watch8.end());
  b.insert(b.end(), rom_sha1.begin(), rom_sha1.end());
  put64(b, client_time_ms);
  b.resize(wmnet::HELLO_LEN - wmnet::HEADER_LEN - wmnet::TAG_LEN, 0);
  return b;
}

std::vector<uint8_t> hello_datagram(const uint8_t header36[36], const std::vector<uint8_t>& payload, const void* mac_key) {
  std::vector<uint8_t> d(header36, header36 + wmnet::HEADER_LEN);
  d.insert(d.end(), payload.begin(), payload.end());
  wmnet::seal_datagram(*static_cast<const wmnet::LaneKey*>(mac_key), &d);
  return d;
}

// ───────────────────────────── the link ─────────────────────────────

struct Link::Impl {
  wmnet::Ticket ticket;
  std::array<uint8_t, 8> watch8{};
  std::array<uint8_t, 20> rom_sha1{};
  sockaddr_in to{};
  sock_t s = kBad;
  std::unique_ptr<wmnet::Link> link;
  uint64_t session_id = 0;
  std::mt19937_64 rng{std::random_device{}()};
  bool bound = false;
  uint64_t last_hello = 0, last_echo = 0, last_rx = 0, bind_t = 0;
  // our R lane (SPEC_REQ only): framed bytes until the relay's r_ack passes them
  uint32_t up_next = 1;
  struct Up {
    uint32_t rseq;
    std::vector<uint8_t> framed;
    uint64_t last_tx;
    bool seed = false;     // [3.6 DURUM-UYGULAMA] a SPEC_SEED record (windowed, SACK-aware retransmission)
    bool sacked = false;   // the relay holds it beyond r_ack (SACK / SACK_EXT)
  };
  std::deque<Up> up;
  std::vector<wmnet::OutItem> items;
  std::map<uint32_t, std::pair<uint8_t, std::vector<uint8_t>>> side;   // R records waiting for their turn
  blt2::spect::SplrDecoder dec;
  bool dec_ok = false;
  uint32_t dec_chunk = 0xFFFFFFFFu, dec_epoch = 0;
  std::vector<blt2::spect::SplrSet> tmp;
  uint64_t records = 0, sets = 0, dgrams = 0, rebinds = 0;
  uint32_t sessions = 0;
  bool seed_ok = false;   // [3.6 DURUM-UYGULAMA] this session's WELCOME carried SEED (network thread)
  bool welcomed_once = false;
};

Link::Link(const SpectatorConfig& c) : cfg_(c), im_(std::make_unique<Impl>()) { st_.link = "hello"; }
Link::~Link() { stop(); }

void Link::rejoin_ready(uint32_t ds_epoch, uint32_t n) {   // [REJOIN-1]
  std::lock_guard<std::mutex> lk(mu_);
  rejoin_ready_out_.push_back(rejoin_ready_body(ds_epoch, n));
}
void Link::take_ready(uint32_t ds_epoch, uint32_t n, uint8_t com_mask, uint8_t free_mask) {   // [BOT-1] [GEC-1]
  std::lock_guard<std::mutex> lk(mu_);
  take_ready_out_.push_back(take_ready_body(ds_epoch, n, com_mask, free_mask));
}
// ---- [3.6 DURUM-UYGULAMA] the seed session ----
void Link::seed_send(const std::vector<SeedRec>& recs) {
  if (!cfg_.seed) return;
  std::lock_guard<std::mutex> lk(mu_);
  for (const SeedRec& r : recs) seed_out_.push_back(encode_seed(r));
}
size_t Link::seed_out_pending() const {
  std::lock_guard<std::mutex> lk(mu_);
  return seed_out_.size() + seed_inflight_;
}
void Link::seed_drop_out() {
  std::lock_guard<std::mutex> lk(mu_);
  seed_out_.clear();
}
bool Link::seed_take(SeedIn* out) {
  std::lock_guard<std::mutex> lk(mu_);
  if (seed_in_.empty()) return false;
  *out = std::move(seed_in_.front());
  seed_in_.pop_front();
  return true;
}
uint64_t Link::seed_rebinds() const {
  std::lock_guard<std::mutex> lk(mu_);
  return seed_rebinds_;
}
void Link::seed_rx_progress(uint64_t* done, uint64_t* total) const {
  std::lock_guard<std::mutex> lk(mu_);
  *done = seed_asm_on_ ? seed_asm_.size() : 0;
  *total = seed_asm_on_ ? seed_asm_open_.size : 0;
}
void Link::request_from(uint32_t ds_epoch, uint32_t n) {
  std::lock_guard<std::mutex> lk(mu_);
  seed_req_sent_ = true;
  seed_req_e_ = ds_epoch;
  seed_req_n_ = n;
  pending_req_flags_ = kReqFromStart | 0x200;
}
// A container arrives as OPEN, DATA in order, END (the relay sends one at a time); a record that does not fit the open
// transfer drops it (the relay never sends that: a new OPEN replaces an open transfer, as seed_wire.rs says).
void Link::on_seed_locked(SeedRec&& r) {
  auto push = [&](SeedIn&& x) {
    size_t boxes = 0;
    for (const SeedIn& e : seed_in_) boxes += e.box ? 1 : 0;
    if (seed_in_.size() >= kSeedInMax && boxes > 0) {
      for (auto it = seed_in_.begin(); it != seed_in_.end(); ++it)
        if (it->box) {
          seed_in_.erase(it);
          break;
        }
    }
    if (seed_in_.size() < kSeedInMax) seed_in_.push_back(std::move(x));
  };
  switch (r.sub) {
    case seed::OPEN:
      seed_asm_on_ = r.size <= (r.box_kind == seed::FULL ? seed::kFullMax : seed::kDeltaMax);
      seed_asm_open_ = r;
      seed_asm_.clear();
      if (seed_asm_on_) seed_asm_.reserve(r.size);
      break;
    case seed::DATA:
      if (!seed_asm_on_ || r.xfer != seed_asm_open_.xfer || r.offset != seed_asm_.size() ||
          seed_asm_.size() + r.data.size() > seed_asm_open_.size) {
        seed_asm_on_ = false;
        seed_asm_.clear();
        break;
      }
      seed_asm_.insert(seed_asm_.end(), r.data.begin(), r.data.end());
      break;
    case seed::END: {
      if (!seed_asm_on_ || r.xfer != seed_asm_open_.xfer) break;
      SeedIn x;
      x.box = true;
      x.open = seed_asm_open_;
      x.ok = r.size == seed_asm_.size() && r.size == seed_asm_open_.size;
      x.bytes = std::move(seed_asm_);
      seed_asm_.clear();
      seed_asm_on_ = false;
      push(std::move(x));
      break;
    }
    case seed::STATUS: {
      SeedIn x;
      x.open = std::move(r);
      push(std::move(x));
      break;
    }
    default:   // READY: a newcomer's uplink record; the relay never sends it
      fail_locked("a SPEC_SEED READY from the relay");
      break;
  }
}
void Link::rejoin_keys(uint32_t ds_epoch, uint32_t first_n, const std::vector<uint16_t>& keys) {   // [REJOIN-1]
  if (keys.empty() || keys.size() > kRejoinKeysMax) return;
  std::lock_guard<std::mutex> lk(mu_);
  // the newest runs only ([3.7 M-DONUS RJ-TOUCH] 16: a touch run travels next to its key run)
  if (rejoin_keys_out_.size() >= 16) rejoin_keys_out_.erase(rejoin_keys_out_.begin());
  rejoin_keys_out_.push_back(rejoin_keys_body(ds_epoch, first_n, keys));
}

// [B5-2] the stored file (B5_PROTOCOL.md B.2): "BLT2SRP1 {json}\n", records (type u8, len u16le, body) and the trailer
// (00 20 00, SHA-256 of every byte before it). Strict: a wrong shape, an unknown record type, a second SPEC_OPEN or a bad
// hash refuses the whole file before anything is played. The records then go through on_record() like a relay's.
// [B5-FMT2] format 2 (B.8): "BLT2SRP2 {json}\n" with "format":2 and the compatibility key "watch8" (a key this build does not
// know: "of another build"); the same records, the MACs stable per device. The server's per-file cap is 8 MiB.
bool Link::start_file(std::string* err) {
  constexpr size_t kMaxFile = (8u << 20) + (64u << 10), kHeadMax = 4096, kTrailer = 35;
  std::ifstream f(cfg_.file_path, std::ios::binary);
  if (!f) {
    *err = "cannot read the replay file";
    return false;
  }
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < kTrailer + 16 || b.size() > kMaxFile) {
    *err = "the replay file has a wrong size";
    return false;
  }
  int format = 0;
  if (std::memcmp(b.data(), "BLT2SRP1 ", 9) == 0) format = 1;
  else if (std::memcmp(b.data(), "BLT2SRP2 ", 9) == 0) format = 2;
  if (!format) {
    *err = "not a replay file";
    return false;
  }
  size_t nl = 9;
  while (nl < b.size() && nl <= kHeadMax && b[nl] != 0x0A) ++nl;
  if (nl >= b.size() || nl > kHeadMax) {
    *err = "the replay file's header is wrong";
    return false;
  }
  const size_t body_end = b.size() - kTrailer;
  if (b[body_end] != 0x00 || b[body_end + 1] != 0x20 || b[body_end + 2] != 0x00) {
    *err = "the replay file has no trailer";
    return false;
  }
  uint8_t h[32];
  wmnet::sha256(b.data(), body_end, h);
  if (std::memcmp(h, b.data() + body_end + 3, 32) != 0) {
    *err = "the replay file's hash is wrong";
    return false;
  }
  // its watch identity must be this build's (an app plays only a file of its own watch8: B5_PROTOCOL.md B.4)
  {
    const std::string head(reinterpret_cast<const char*>(b.data()) + 9, nl - 9);
    const size_t k = head.find("\"watch\":\"");
    const bool watch_ok = k != std::string::npos && head.size() >= k + 9 + 16 && cfg_.watch.size() >= 16 &&
                          head.compare(k + 9, 16, cfg_.watch, 0, 16) == 0;
    // [REPLAY-SIMID] a file with the key "sim8" (rev >= 2) also plays on a build of the same simulation: its `sim` = this
    // build's sim8 (the first 16 of SpectatorConfig::sim_watch), whatever its watch8
    const bool key_sim = format == 2 && head.find("\"key\":\"sim8\"") != std::string::npos;
    const size_t ks = head.find("\"sim\":\"");
    const bool sim_ok = key_sim && ks != std::string::npos && head.size() >= ks + 7 + 16 && cfg_.sim_watch.size() >= 16 &&
                        head.compare(ks + 7, 16, cfg_.sim_watch, 0, 16) == 0;
    if (!watch_ok && !sim_ok) {
      *err = "the replay is of another build";
      return false;
    }
    file_open_ended_ = head.find("\"end\":\"room_closed\"") != std::string::npos;
    // [B5-FMT2] the header's own format, and in format 2 a compatibility key this build knows ("watch8", rev >= 1;
    // [REPLAY-SIMID] "sim8", rev >= 2)
    const bool fmt_ok = format == 1 ? head.find("\"format\":1,") != std::string::npos && head.find("\"key\":") == std::string::npos
                                    : head.find("\"format\":2,") != std::string::npos &&
                                          (head.find("\"key\":\"watch8\"") != std::string::npos ||
                                           (key_sim && head.find("\"rev\":1,") == std::string::npos)) &&
                                          head.find("\"rev\":0,") == std::string::npos && head.find("\"rev\":") != std::string::npos;
    if (!fmt_ok) {
      *err = "the replay is of another build";
      return false;
    }
  }
  size_t i = nl + 1, opens = 0;
  bool closed = false;
  frecs_.clear();
  while (i < body_end) {
    if (i + 3 > body_end) {
      *err = "a torn record in the replay file";
      return false;
    }
    const uint8_t t = b[i];
    const size_t len = le16(&b[i + 1]);
    if (i + 3 + len > body_end || len == 0) {
      *err = "a torn record in the replay file";
      return false;
    }
    if (t != kSpecOpen && t != kSpecAssoc && t != kSpecSetup && t != kSpecSets && t != kSpecEvent) {
      *err = "an unknown record type in the replay file";
      return false;
    }
    if (t == kSpecOpen) ++opens;
    if ((frecs_.empty() && t != kSpecOpen) || opens > 1) {
      *err = "the replay file's records are out of order";
      return false;
    }
    if (closed) {
      *err = "records after the CLOSE of the replay file";
      return false;
    }
    if (t == kSpecEvent && len == 16 && b[i + 3 + 8] == ev::CLOSE) closed = true;
    frecs_.emplace_back(t, std::vector<uint8_t>(b.begin() + long(i + 3), b.begin() + long(i + 3 + len)));
    i += 3 + len;
  }
  if (frecs_.empty()) {
    *err = "the replay file has no records";
    return false;
  }
  file_open_ended_ = file_open_ended_ && !closed;
  file_ = true;
  file_format_ = format;
  st_.link = "bound";
  th_ = std::thread([this] { run_file(); });
  return true;
}

// feeds the records as a relay's lane would deliver them, ahead of the rebuild by at most kFileAhead sets
void Link::run_file() {
  constexpr size_t kFileAhead = 30000;
  for (size_t k = 0; k < frecs_.size() && !stop_; ++k) {
    for (;;) {
      if (stop_) return;
      {
        std::lock_guard<std::mutex> lk(mu_);
        if (sessions_.empty() || sessions_.back().sets.size() < kFileAhead) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    on_record(frecs_[k].first, frecs_[k].second.data(), frecs_[k].second.size());
  }
  if (file_open_ended_) {
    std::lock_guard<std::mutex> lk(mu_);
    room_end_ = true;
  }
}

bool Link::start(std::string* err) {
  if (!cfg_.file_path.empty()) return start_file(err);   // [B5-2]
  if (!wmnet::Ticket::parse(cfg_.ticket, &im_->ticket)) {
    *err = "the spectator ticket is not a b2t1 ticket";
    return false;
  }
  if (!watch8_of(cfg_.watch, &im_->watch8)) {
    *err = "the watch identity is not 64 hex digits";
    return false;
  }
  {
    std::ifstream f(cfg_.rom_path, std::ios::binary);
    if (!f) {
      *err = "cannot read the ROM for its SHA-1";
      return false;
    }
    std::vector<char> rom((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const gba::Sha1Digest d = gba::sha1(rom.data(), rom.size());
    im_->rom_sha1 = d.bytes;
  }
  if (!sock_init()) {
    *err = "no socket layer";
    return false;
  }
  if (!resolve(cfg_.relay_addr, &im_->to, err)) return false;
  im_->s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (im_->s == kBad) {
    *err = "cannot open a UDP socket";
    return false;
  }
  pending_req_flags_ = cfg_.next_session ? kReqNextSession : kReqFromStart;
  // [3.6 DURUM-UYGULAMA] a seed session asks for sets only with request_from(); [DURUM-YOLLAR] a rebuild's (seed_rebuild)
  // from set 0, as a spectator
  if (cfg_.seed && !cfg_.seed_rebuild) pending_req_flags_ = 0;
  th_ = std::thread([this] { run(); });
  return true;
}

void Link::stop() {
  if (th_.joinable()) {
    stop_ = true;
    th_.join();
  }
  if (im_ && im_->s != kBad) {
    sock_close(im_->s);
    im_->s = kBad;
  }
  std::lock_guard<std::mutex> lk(mu_);
  if (st_.link == "hello" || st_.link == "bound") st_.link = "stopped";
}

void Link::fail(const std::string& why) {
  std::lock_guard<std::mutex> lk(mu_);
  fail_locked(why);
}
void Link::fail_locked(const std::string& why) {
  if (fail_.empty()) fail_ = why;
  st_.link = "failed";
  st_.error = why;
  std::fprintf(stderr, "[spect] link failed: %s\n", why.c_str());
}

void Link::run() {
  Impl& m = *im_;
  auto send = [&](const std::vector<uint8_t>& d) {
    sendto(m.s, reinterpret_cast<const char*>(d.data()), int(d.size()), 0, reinterpret_cast<const sockaddr*>(&m.to), sizeof m.to);
  };
  auto bind_new = [&](uint64_t now) {
    m.session_id = m.rng() | 1u;
    const wmnet::SessionKeys k = m.ticket.session_keys(m.session_id);
    wmnet::LinkConfig lc;
    m.link = std::make_unique<wmnet::Link>(lc, m.session_id, k.c2s, k.s2c);
    m.bound = false;
    m.up.clear();
    m.up_next = 1;
    m.side.clear();
    m.items.clear();
    m.seed_ok = false;
    if (cfg_.seed) {   // [3.6 DURUM-UYGULAMA] what was in flight is lost; a half-received container too
      std::lock_guard<std::mutex> lk(mu_);
      if (m.welcomed_once) ++seed_rebinds_;
      seed_inflight_ = 0;
      seed_asm_on_ = false;
      seed_asm_.clear();
      seed_welcomed_ = false;
    }
    m.last_hello = 0;
    m.last_rx = now;
    m.bind_t = now;
  };
  bind_new(mono_us());
  std::vector<uint8_t> buf(2048);
  bool quit_sent = false;
  while (!stop_) {
    const uint64_t now = mono_us();
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (!fail_.empty() || st_.link == "rejected" || st_.link == "closed") {
        // nothing more to do but wait for stop()
      }
    }
    bool dead = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      dead = !fail_.empty() || st_.link == "rejected" || st_.link == "closed";
    }
    if (dead) {
      recv_dgram(m.s, buf.data(), int(buf.size()), 50);
      continue;
    }
    if (!m.bound) {
      if (m.last_hello == 0 || now >= m.last_hello + kHelloEveryUs) {
        m.last_hello = now;
        wmnet::Header h = m.link->make_header(now, wmnet::KIND_HELLO);
        std::vector<uint8_t> hb;
        wmnet::Writer w(hb);
        h.encode(w);
        const std::vector<uint8_t> d =
            hello_datagram(hb.data(), hello_payload(m.ticket.id, m.watch8, m.rom_sha1, wall_ms()), &m.link->tx_key());
        m.link->note_sent(now, d.size());
        send(d);
      }
    } else {
      // a request to send?
      uint32_t rf = 0;
      {
        std::lock_guard<std::mutex> lk(mu_);
        rf = pending_req_flags_;
        pending_req_flags_ = 0;
      }
      if (rf) {
        uint32_t re = 0, rn = 0;
        if (rf & 0x200) {   // [3.6 DURUM-UYGULAMA] a newcomer's request from its J
          std::lock_guard<std::mutex> lk(mu_);
          re = seed_req_e_;
          rn = seed_req_n_;
        }
        if (rf & 0x100) {   // a resume after a rebind
          std::lock_guard<std::mutex> lk(mu_);
          if (Watched* w = cur_locked(); w && !w->closed) {
            re = w->open.ds_epoch;
            rn = w->next_in;
          }
        }
        const std::vector<uint8_t> body = spec_req_body(uint8_t(rf & 0xFF), re, rn);
        std::vector<uint8_t> fr;
        fr.push_back(kSpecReq);
        put16(fr, uint16_t(body.size()));
        put32(fr, m.up_next);
        fr.insert(fr.end(), body.begin(), body.end());
        m.up.push_back(Impl::Up{m.up_next++, fr, 0});
      }
      {   // [REJOIN-1] a returning station's records: REJOIN_READY on our R lane (in order after any SPEC_REQ), REJOIN_KEYS (U)
        std::vector<std::vector<uint8_t>> rd, ks, tk;
        {
          std::lock_guard<std::mutex> lk(mu_);
          rd.swap(rejoin_ready_out_);
          ks.swap(rejoin_keys_out_);
          tk.swap(take_ready_out_);   // [BOT-1]
        }
        for (const auto& body : tk) {   // [BOT-1] TAKE_READY on the R lane
          std::vector<uint8_t> fr;
          fr.push_back(kTakeReady);
          put16(fr, uint16_t(body.size()));
          put32(fr, m.up_next);
          fr.insert(fr.end(), body.begin(), body.end());
          m.up.push_back(Impl::Up{m.up_next++, fr, 0});
        }
        for (const auto& body : rd) {
          std::vector<uint8_t> fr;
          fr.push_back(kRejoinReady);
          put16(fr, uint16_t(body.size()));
          put32(fr, m.up_next);
          fr.insert(fr.end(), body.begin(), body.end());
          m.up.push_back(Impl::Up{m.up_next++, fr, 0});
        }
        for (const auto& body : ks) {
          std::vector<uint8_t> fr;
          fr.push_back(kRejoinKeys);
          put16(fr, uint16_t(body.size()));
          fr.insert(fr.end(), body.begin(), body.end());
          m.items.push_back(wmnet::OutItem{fr, wmnet::prio::U, 0});
        }
      }
      if (cfg_.seed && m.seed_ok) {   // [3.6 DURUM-UYGULAMA] SPEC_SEED records join our R lane, at most kSeedWindow unacked
        std::lock_guard<std::mutex> lk(mu_);
        while (!seed_out_.empty() && seed_inflight_ < kSeedWindow) {
          const std::vector<uint8_t>& body = seed_out_.front();
          std::vector<uint8_t> fr;
          fr.reserve(7 + body.size());
          fr.push_back(kSpecSeed);
          put16(fr, uint16_t(body.size()));
          put32(fr, m.up_next);
          fr.insert(fr.end(), body.begin(), body.end());
          Impl::Up u{m.up_next++, std::move(fr), 0};
          u.seed = true;
          m.up.push_back(std::move(u));
          seed_out_.pop_front();
          ++seed_inflight_;
        }
      }
      if (!cfg_.seed) {
        for (auto& u : m.up)
          if (u.last_tx == 0 || now >= u.last_tx + kReqRetxUs) {
            u.last_tx = now;
            m.items.push_back(wmnet::OutItem{u.framed, wmnet::prio::CONTROL, 0});
          }
      } else {   // [3.6 DURUM-UYGULAMA] a seed session: SACKed records wait; a record the frame budget kept back goes next time
        uint64_t retx = kReqRetxUs;
        if (m.link->rtt.has_samples())
          retx = std::clamp<uint64_t>(2 * m.link->rtt.srtt_us() + 4 * m.link->rtt.rttvar_us(), 120000, 1000000);
        for (auto& u : m.up) {
          if (u.sacked) continue;
          const uint64_t every = u.seed ? retx : kReqRetxUs;
          if (u.last_tx == 0 || now >= u.last_tx + every) {
            u.last_tx = now;
            m.items.push_back(wmnet::OutItem{u.framed, wmnet::prio::CONTROL, u.rseq});
          }
        }
      }
      if (now >= m.link->last_rx_us + kEchoQuietUs && now >= m.last_echo + kEchoQuietUs) {
        m.last_echo = now;
        wmnet::Echo e;
        e.nonce = uint32_t(now);
        e.reply = false;
        m.items.push_back(wmnet::OutItem{wmnet::encode_framed(std::nullopt, wmnet::Record{e}), wmnet::prio::U, 0});
      }
      if (m.link->next_deadline(now).value_or(UINT64_MAX) <= now) m.link->on_timers(now);
      if (!m.items.empty() || m.link->wants_flush(now)) {
        wmnet::BuildResult br = m.link->build(now, m.items, false);
        for (const auto& d : br.datagrams) send(d);
        m.items.clear();
        if (cfg_.seed)   // [3.6 DURUM-UYGULAMA] not sent this time (the frame budget): first in line next time
          for (uint64_t k : br.unsent_keys)
            for (auto& u : m.up)
              if (k && u.rseq == uint32_t(k)) u.last_tx = 0;
      }
      if (now > m.last_rx + kDropUs) {   // the relay has forgotten us: bind again and resume
        std::fprintf(stderr, "[spect] no datagram for %.1f s: binding again with a resume\n", double(now - m.last_rx) / 1e6);
        ++m.rebinds;
        bind_new(now);
        std::lock_guard<std::mutex> lk(mu_);
        pending_req_flags_ = kReqFromStart | 0x100;
        if (cfg_.seed && !cfg_.seed_rebuild && !seed_req_sent_) pending_req_flags_ = 0;   // [3.6 DURUM-UYGULAMA] no sets asked for yet
        st_.link = "hello";
        continue;
      }
    }
    const int n = recv_dgram(m.s, buf.data(), int(buf.size()), 10);
    if (n > 0) on_datagram(mono_us(), buf.data(), size_t(n));
  }
  // leaving: BYE QUIT
  if (m.bound && !quit_sent) {
    wmnet::Bye b;
    b.reason = wmnet::bye_reason::QUIT;
    std::vector<wmnet::OutItem> it{wmnet::OutItem{wmnet::encode_framed(std::nullopt, wmnet::Record{b}), wmnet::prio::CONTROL, 0}};
    wmnet::BuildResult br = m.link->build(mono_us(), it, true);
    for (const auto& d : br.datagrams) send(d);
  }
}

void Link::on_datagram(uint64_t now, uint8_t* d, size_t n) {
  Impl& m = *im_;
  wmnet::Header h;
  if (wmnet::Header::decode(d, n, &h) != wmnet::WireError::None) return;
  if (h.kind != wmnet::KIND_DATA || h.session_id != m.session_id || !m.link->precheck(h.seq)) return;
  wmnet::RecvInfo info;
  if (m.link->receive(now, h, d, n, &info) != wmnet::RecvError::None) return;
  ++m.dgrams;
  m.last_rx = now;
  if (m.link->rtt.has_samples()) {   // [REJOIN-1] the returning station sizes its key offset with it
    std::lock_guard<std::mutex> lk(mu_);
    st_.rtt_us = uint32_t(std::min<uint64_t>(m.link->rtt.srtt_us(), UINT32_MAX));
    st_.rttvar_us = uint32_t(std::min<uint64_t>(m.link->rtt.rttvar_us(), UINT32_MAX));
  }
  {
    size_t acked_seed = 0;
    while (!m.up.empty() && m.up.front().rseq < h.r_ack) {   // our SPEC_REQ arrived
      acked_seed += m.up.front().seed ? 1 : 0;
      m.up.pop_front();
    }
    if (cfg_.seed) {   // [3.6 DURUM-UYGULAMA] the 32-bit SACK: rseq r_ack+1+i held by the relay
      for (auto& u : m.up)
        if (u.rseq > h.r_ack && u.rseq - h.r_ack - 1u < 32u && (h.r_sack & (1u << (u.rseq - h.r_ack - 1u)))) u.sacked = true;
      if (acked_seed) {
        std::lock_guard<std::mutex> lk(mu_);
        seed_inflight_ = seed_inflight_ >= acked_seed ? seed_inflight_ - acked_seed : 0;
      }
    }
  }
  const uint8_t* p = d + wmnet::HEADER_LEN;
  size_t left = n - wmnet::HEADER_LEN - wmnet::TAG_LEN;
  while (left > 0) {
    if (left < 3) return fail("a truncated record");
    const uint8_t t = p[0];
    const size_t len = le16(p + 1);
    const wmnet::Lane lane = wmnet::lane_of(t);
    if (lane == wmnet::Lane::Invalid) return fail("an unknown record type");
    const size_t hdr = lane == wmnet::Lane::R ? 7 : 3;
    if (left < hdr + len || hdr + len > wmnet::MAX_RECORD) return fail("a truncated record");
    const uint8_t* body = p + hdr;
    if (lane == wmnet::Lane::R) {
      const uint32_t rseq = le32(p + 3);
      const uint32_t before = m.link->r_in_next();
      // [3.7 N-DONUS] a SPEC_SEED that overtook the WELCOME (a jittery link reorders datagrams: the session hung with "a
      // record a spectator never receives (type 16)" while returning): not taken and not acked, the relay sends it again
      // and the WELCOME decides then
      if (t == kSpecSeed && cfg_.seed && !m.bound) {
        p += hdr + len;
        left -= hdr + len;
        continue;
      }
      if (t != wmnet::rt::NOP && t != kSpecOpen && t != kSpecSetup && t != kSpecSets && t != kSpecEvent && t != kSpecAssoc &&
          !(t == kSpecSeed && m.seed_ok))   // [3.6 DURUM-UYGULAMA] SPEC_SEED on a seed session only
        return fail("a record a spectator never receives (type " + std::to_string(t) + ")");
      if (rseq >= before && !m.side.count(rseq)) m.side.emplace(rseq, std::make_pair(t, std::vector<uint8_t>(body, body + len)));
      std::vector<wmnet::Record> out;
      m.link->recv_r(now, rseq, wmnet::Record{wmnet::Nop{}}, &out);
      const uint32_t after = m.link->r_in_next();
      for (uint32_t q = before; q != after; ++q) {
        auto it = m.side.find(q);
        if (it == m.side.end()) continue;
        const std::pair<uint8_t, std::vector<uint8_t>> rec = std::move(it->second);
        m.side.erase(it);
        if (rec.first != wmnet::rt::NOP) on_record(rec.first, rec.second.data(), rec.second.size());
      }
      for (auto it = m.side.begin(); it != m.side.end() && it->first < after;) it = m.side.erase(it);
    } else if (t == wmnet::rt::WELCOME) {
      // the members' layout with role 2 (the frozen decoder accepts role <= 1 only)
      // [3.6 DURUM-UYGULAMA] a seed session also takes SPECTATE|SEED (a plain spectator: SPECTATE only, as before)
      const uint32_t wfl = len == 16 ? le32(body + 12) : 0;
      if (len != 16 || le16(body) != wmnet::PROTO_VERSION || body[2] != kRoleSpectator || body[3] > 7 ||
          body[4] != wmnet::mode::DEDICATED || body[5] != 8 || le16(body + 6) ||
          !(wfl == kServerFlagSpectate || (cfg_.seed && wfl == (kServerFlagSpectate | kServerFlagSeed))))
        return fail("a WELCOME that is not a spectator's");
      if (!m.bound) {
        m.bound = true;
        m.welcomed_once = true;
        m.seed_ok = cfg_.seed && (wfl & kServerFlagSeed);
        seed_welcomed_ = m.seed_ok;
        std::fprintf(stderr, "[spect] WELCOME: spectator %u of the room\n", body[3]);
        std::lock_guard<std::mutex> lk(mu_);
        st_.link = "bound";
      }
    } else if (t == wmnet::rt::REJECT) {
      if (len != 4 || body[1] || body[2] || body[3]) return fail("a malformed REJECT");
      std::fprintf(stderr, "[spect] REJECT %u\n", body[0]);
      std::lock_guard<std::mutex> lk(mu_);
      st_.reject = body[0];
      st_.link = "rejected";
      st_.error = "the relay refused this spectator (REJECT " + std::to_string(body[0]) + ")";
      return;
    } else if (t == wmnet::rt::BYE) {
      if (len != 4 || body[1] || body[2] || body[3]) return fail("a malformed BYE");
      std::fprintf(stderr, "[spect] BYE %u\n", body[0]);
      std::lock_guard<std::mutex> lk(mu_);
      st_.bye = body[0];
      st_.link = "closed";
      return;
    } else if (t == wmnet::rt::PATH_CHALLENGE) {
      if (len != 8) return fail("a malformed PATH_CHALLENGE");
      wmnet::PathResponse r;
      std::memcpy(r.data.data(), body, 8);
      m.items.push_back(wmnet::OutItem{wmnet::encode_framed(std::nullopt, wmnet::Record{r}), wmnet::prio::CONTROL, 0});
    } else if (t == wmnet::rt::SACK_EXT && cfg_.seed) {
      // [3.6 DURUM-UYGULAMA] the relay's whole-window SACK (base u32, n u8, 0 u8, bits): records it already holds wait
      if (len >= 7 && body[5] == 0 && size_t(body[4]) + 6 == len) {
        const uint32_t base = le32(body);
        for (auto& u : m.up) {
          if (u.rseq <= base) continue;
          const uint32_t i = u.rseq - base - 1u;
          if (i / 8 < body[4] && (body[6 + i / 8] & (1u << (i % 8)))) u.sacked = true;
        }
      }
    } else if (t == wmnet::rt::SACK_EXT || t == wmnet::rt::ECHO) {
      // acks of our tiny R lane ride in the header; echo answers carry nothing we need
    } else {
      return fail("a record a spectator never receives (type " + std::to_string(t) + ")");
    }
    p += hdr + len;
    left -= hdr + len;
  }
}

Watched* Link::cur_locked() {
  for (auto& w : sessions_)
    if (!w.closed || !w.sets.empty()) return &w;
  return sessions_.empty() ? nullptr : &sessions_.back();
}
Watched* Link::by_epoch_locked(uint32_t e) {
  for (auto it = sessions_.rbegin(); it != sessions_.rend(); ++it)
    if (it->open.ds_epoch == e) return &*it;
  return nullptr;
}

void Link::on_record(uint8_t t, const uint8_t* b, size_t n) {
  Impl& m = *im_;
  ++m.records;
  std::lock_guard<std::mutex> lk(mu_);
  st_.records = m.records;
  if (t == kSpecSeed) {   // [3.6 DURUM-UYGULAMA] (on_datagram let it through on a seed session only)
    SeedRec r;
    if (!decode_seed(b, n, &r)) return fail_locked("a malformed SPEC_SEED");
    return on_seed_locked(std::move(r));
  }
  // every record but ROOM_END starts with its ds_epoch: a session whose rebuild is over takes nothing more
  if (n >= 4 && std::find(done_.begin(), done_.end(), le32(b)) != done_.end()) return;
  switch (t) {
    case kSpecOpen: {
      Open o;
      if (!decode_open(b, n, &o)) {
                fail_locked("a malformed SPEC_OPEN");
        return;
      }
      ++m.sessions;
      Watched* w = by_epoch_locked(o.ds_epoch);
      if (w && (o.spec_flags & 1)) {   // a resume of a session already held: sets from the chunk start again
        w->open.live_n = o.live_n;
        w->next_in = std::min(w->next_in, o.first_n);   // duplicates below next_out are skipped on arrival
      } else if (!w) {
        Watched x;
        x.open = o;
        x.next_out = x.next_in = o.first_n;
        x.live_n = o.live_n;
        sessions_.push_back(std::move(x));
        std::fprintf(stderr, "[spect] SPEC_OPEN session %u (bss %u, L %u, members 0x%02X, %u B, engine %u, live_n %u)\n",
                     o.ds_epoch, o.bss_epoch, o.l, o.aid_bitmap, o.data_len, o.host_engine, o.live_n);
      }
      m.dec_chunk = 0xFFFFFFFFu;
      break;
    }
    case kSpecAssoc: {
      uint32_t e = 0, at = 0;
      std::vector<AssocTable> tabs;
      Watched* w = nullptr;
      if (!decode_assoc(b, n, &e, &at, &tabs) || !(w = by_epoch_locked(e))) {
                fail_locked("a malformed or orphan SPEC_ASSOC");
        return;
      }
      w->tables = std::move(tabs);
      w->have_assoc = true;
      break;
    }
    case kSpecSetup: {
      uint32_t e = 0, at = 0;
      std::vector<uint8_t> blk;
      Watched* w = nullptr;
      if (!decode_setup(b, n, &e, &at, &blk) || !(w = by_epoch_locked(e))) {
                fail_locked("a malformed or orphan SPEC_SETUP");
        return;
      }
      if (w->setups.empty() || w->setups.back() != blk) w->setups.push_back(std::move(blk));
      break;
    }
    case kSpecSets: {
      SetsHead s;
      Watched* w = nullptr;
      if (!decode_sets(b, n, &s) || !(w = by_epoch_locked(s.ds_epoch)) || w->closed) {
                fail_locked("a malformed or orphan SPEC_SETS");
        return;
      }
      const uint32_t chunk = s.first_n / kChunkSets;
      if ((s.flags & 1) || m.dec_chunk != chunk || m.dec_epoch != s.ds_epoch) m.dec.reset();
      m.dec_chunk = chunk;
      m.dec_epoch = s.ds_epoch;
      m.tmp.clear();
      const blt2::spect::SplrError er = m.dec.decode(s.data, s.data_len, s.count, m.tmp);
      if (er != blt2::spect::SplrError::Ok) {
        m.dec_chunk = 0xFFFFFFFFu;
                fail_locked(std::string("SPLR decode: ") + blt2::spect::splr_error_name(er));
        return;
      }
      if (s.first_n != w->next_in && s.first_n > w->next_in) {
                fail_locked("a gap in the sets (got " + std::to_string(s.first_n) + ", want " + std::to_string(w->next_in) + ")");
        return;
      }
      for (size_t i = 0; i < m.tmp.size(); ++i) {
        const blt2::spect::SplrSet& x = m.tmp[i];
        if (x.n != s.first_n + i || x.epoch != s.ds_epoch || x.data_len != w->open.data_len ||
            (x.bitmap != 0 && !wmnet::ds_slots_ok(x.bitmap, x.data_len)) || x.size != popcount16(x.bitmap) * x.data_len) {
                    fail_locked("a decoded set breaks the codec rules (n " + std::to_string(x.n) + ")");
          return;
        }
        if (x.n < w->next_in) continue;   // a resume's repeat
        ReplaySet r;
        r.ds_epoch = x.epoch;
        r.n = x.n;
        r.recv_bitmap = x.bitmap;
        r.data_len = x.data_len;
        r.data.assign(x.data.begin(), x.data.begin() + x.size);
        if (w->sets.size() < kSetsMax) w->sets.push_back(std::move(r));
        w->next_in = x.n + 1;
        ++m.sets;
      }
      w->t_us_last = s.t_us;
      w->live_n = std::max(w->live_n, s.live_n);
      st_.sets = m.sets;
      break;
    }
    case kSpecEvent: {
      Event e;
      if (!decode_event(b, n, &e)) {
                fail_locked("a malformed SPEC_EVENT");
        return;
      }
      std::fprintf(stderr, "[spect] SPEC_EVENT kind %u aid %u reason %u at set %u (session %u)\n", e.kind, e.aid, e.reason, e.n,
                   e.ds_epoch);
      if (e.kind == ev::ROOM_END) {
        room_end_ = true;
        break;
      }
      if (e.kind == ev::NO_HISTORY) break;
      if (e.kind == ev::REJOIN_LIVE) {   // [REJOIN-1] (to this station only, outside the set order)
        st_.rejoin_live_aid = e.aid;
        st_.rejoin_from = e.n;
        break;
      }
      if (e.kind == ev::REJOIN_REFUSED) {
        st_.rejoin_refused = e.reason;
        break;
      }
      Watched* w = by_epoch_locked(e.ds_epoch);
      if (!w) break;
      if (e.kind == ev::CLOSE) {
        w->closed = true;
        w->final_n = e.n;
      }
      if (e.kind == ev::HOST_STATUE) w->host_statue_n = std::min(w->host_statue_n, e.n);   // [3.7 N-CILA]
      w->events.push_back(e);
      break;
    }
    default:
      break;
  }
}

// [B5-FMT2] the stored file's player controls (the app's side) and the rebuild's progress (the emulation thread's side)
void Link::set_replay_controls(const ReplayControls& c) {
  std::lock_guard<std::mutex> lk(mu_);
  rctl_ = c;
}
ReplayControls Link::replay_controls() const {
  std::lock_guard<std::mutex> lk(mu_);
  return rctl_;
}
void Link::report_replay(const ReplayProgress& p) {
  std::lock_guard<std::mutex> lk(mu_);
  rprog_ = p;
}
ReplayProgress Link::replay_progress() const {
  std::lock_guard<std::mutex> lk(mu_);
  return rprog_;
}

SpectatorStatus Link::status() const {
  std::lock_guard<std::mutex> lk(mu_);
  SpectatorStatus s = st_;
  s.room_end = room_end_;
  s.dgrams_rx = im_->dgrams;
  s.rebinds = im_->rebinds;
  s.sessions = im_->sessions;
  for (const auto& w : sessions_) {
    if (w.closed && w.sets.empty() && &w != &sessions_.back()) continue;
    s.ds_epoch = w.open.ds_epoch;
    s.ready = w.have_assoc && !w.setups.empty();
    s.host_engine = w.open.host_engine;
    s.live_n = w.live_n;
    s.buffered = w.sets.size();
    if (!w.setups.empty()) s.players = int(popcount16(w.setups.front()[0x120]));
    break;
  }
  return s;
}

bool Link::current(Open* o, std::vector<AssocTable>* tabs, std::vector<uint8_t>* setup) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (sessions_.empty()) return false;
  const Watched& w = sessions_.front();
  if (!w.have_assoc || w.setups.empty()) return false;
  *o = w.open;
  *tabs = w.tables;
  *setup = w.setups.front();
  return true;
}
bool Link::next_set(ReplaySet* s) {
  std::lock_guard<std::mutex> lk(mu_);
  if (sessions_.empty() || sessions_.front().sets.empty()) return false;
  Watched& w = sessions_.front();
  *s = std::move(w.sets.front());
  w.sets.pop_front();
  w.next_out = s->n + 1;
  return true;
}
std::vector<Event> Link::take_events(uint32_t up_to_n) {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<Event> out;
  if (sessions_.empty()) return out;
  auto& q = sessions_.front().events;
  while (!q.empty() && q.front().n <= up_to_n) {
    out.push_back(q.front());
    q.pop_front();
  }
  return out;
}
bool Link::current_closed(uint32_t* final_n) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (sessions_.empty() || !sessions_.front().closed) return false;
  *final_n = sessions_.front().final_n;
  return sessions_.front().sets.empty();
}
bool Link::closed_received(uint32_t* final_n) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (sessions_.empty() || !sessions_.front().closed) return false;
  *final_n = sessions_.front().final_n;
  return true;
}
uint64_t Link::buffered() const {
  std::lock_guard<std::mutex> lk(mu_);
  return sessions_.empty() ? 0 : sessions_.front().sets.size();
}
uint32_t Link::current_epoch() const {
  std::lock_guard<std::mutex> lk(mu_);
  return sessions_.empty() ? 0 : sessions_.front().open.ds_epoch;
}
uint32_t Link::live_n() const {
  std::lock_guard<std::mutex> lk(mu_);
  return sessions_.empty() ? 0 : sessions_.front().live_n;
}
uint32_t Link::host_statue_n() const {
  std::lock_guard<std::mutex> lk(mu_);
  return sessions_.empty() ? UINT32_MAX : sessions_.front().host_statue_n;
}
bool Link::newer_session() const {
  std::lock_guard<std::mutex> lk(mu_);
  return sessions_.size() > 1;
}
void Link::finish_current() {
  std::lock_guard<std::mutex> lk(mu_);
  if (sessions_.empty()) return;
  done_.push_back(sessions_.front().open.ds_epoch);
  if (done_.size() > 64) done_.erase(done_.begin());
  sessions_.pop_front();
}
void Link::request_next_session() {
  std::lock_guard<std::mutex> lk(mu_);
  pending_req_flags_ = kReqNextSession;
}
bool Link::failed(std::string* why) const {
  std::lock_guard<std::mutex> lk(mu_);
  if (!fail_.empty()) {
    *why = fail_;
    return true;
  }
  if (st_.link == "rejected" || (st_.link == "closed" && !room_end_)) {
    *why = st_.error.empty() ? "the relay closed the spectator link (BYE " + std::to_string(st_.bye) + ")" : st_.error;
    return true;
  }
  return false;
}
bool Link::room_end() const {
  std::lock_guard<std::mutex> lk(mu_);
  return room_end_;
}

}  // namespace spect

std::shared_ptr<SpectatorLink> spectator_link_start(const SpectatorConfig& cfg, std::string* error) {
  auto l = std::make_shared<spect::Link>(cfg);
  std::string e;
  if (!l->start(&e)) {
    if (error) *error = e;
    return nullptr;
  }
  return l;
}

std::string watch_identity_of(const std::string& canonical) {
  std::string kept;
  size_t i = 0;
  while (i < canonical.size()) {
    size_t j = canonical.find('\n', i);
    const size_t end = j == std::string::npos ? canonical.size() : j + 1;
    const std::string line = canonical.substr(i, end - i);
    if (line.rfind("bios9=", 0) != 0 && line.rfind("bios7=", 0) != 0) kept += line;
    i = end;
  }
  const std::string text = "blt2 watch identity v1\n" + kept;
  uint8_t d[32];
  wmnet::sha256(text.data(), text.size(), d);
  return wmnet::to_hex(d, 32);
}

}  // namespace blt2::session
