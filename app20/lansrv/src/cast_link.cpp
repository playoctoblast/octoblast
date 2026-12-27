// app20/lansrv/src/cast_link.cpp -- [3.7 P-LANCAST] see cast_link.h. The session handling follows session/spect_link.cpp (the
// spectator's HELLO, WELCOME role 2, the R lane's reorder through wmnet::Link, the seed upload's windowed R records), which stays
// untouched (it is in the simulation identity).
#include "cast_link.h"

#include "cast_fwd.h"
#include "wm_net_codec.h"
#include "wm_net_crypto.h"
#include "wm_net_link.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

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

namespace lansrv::cast {
namespace {

using blt2::app::cast::LinkConfig;
using blt2::app::cast::LinkStatus;

// SEY_PROTOCOL §14 (spect_link.cpp's constants)
constexpr uint8_t kSpecReq = 0x0A;
constexpr uint16_t kHelloFlagSpectator = 0x0001;
constexpr uint8_t kRoleSpectator = 2;
constexpr uint32_t kServerFlagSpectate = 0x00000002;
constexpr uint8_t kReqFromStart = 0x01;
constexpr uint64_t kHelloEveryUs = 250000, kEchoQuietUs = 150000, kReqRetxUs = 200000;
constexpr uint64_t kDropUs = 5000000;   // T_drop: the relay forgets a silent session; this side binds again
constexpr uint64_t kResolveRetryUs = 5000000;   // [3.7 P-CILA H-413 DNS] a relay name that does not resolve is tried again this often

uint64_t mono_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
uint64_t wall_ms() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
void put16(std::vector<uint8_t>& v, uint16_t x) {
  v.push_back(uint8_t(x));
  v.push_back(uint8_t(x >> 8));
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
void put64(std::vector<uint8_t>& v, uint64_t x) {
  for (int i = 0; i < 8; ++i) v.push_back(uint8_t(x >> (8 * i)));
}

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
bool split_host_port(const std::string& host_port, std::string* host, long* port, std::string* err) {
  const size_t c = host_port.rfind(':');
  if (c == std::string::npos || c == 0 || c + 1 >= host_port.size()) {
    *err = "the relay address is not host:port";
    return false;
  }
  *host = host_port.substr(0, c);
  *port = std::strtol(host_port.c_str() + c + 1, nullptr, 10);
  if (*port <= 0 || *port > 65535) {
    *err = "the relay port is not valid";
    return false;
  }
  return true;
}
bool resolve(const std::string& host_port, sockaddr_in* out, std::string* err) {
  std::string host;
  long port = 0;
  if (!split_host_port(host_port, &host, &port, err)) return false;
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
bool watch8_of(const std::string& w, std::array<uint8_t, 8>* out) {
  if (w.size() != 64) return false;
  auto hv = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (char c : w)
    if (hv(c) < 0) return false;
  for (size_t i = 0; i < 8; ++i) (*out)[i] = uint8_t(hv(w[2 * i]) * 16 + hv(w[2 * i + 1]));
  return true;
}
// the spectator HELLO payload (spect_link.cpp hello_payload: version, flags, ticket id, zero MAC, watch8, ROM SHA-1, client time)
std::vector<uint8_t> hello_payload(const std::array<uint8_t, 16>& tid, const std::array<uint8_t, 8>& watch8,
                                   const std::array<uint8_t, 20>& rom_sha1, uint64_t client_time_ms) {
  std::vector<uint8_t> b;
  put16(b, wmnet::PROTO_VERSION);
  put16(b, kHelloFlagSpectator);
  b.insert(b.end(), tid.begin(), tid.end());
  b.insert(b.end(), 6, 0);
  put16(b, 0);
  b.insert(b.end(), watch8.begin(), watch8.end());
  b.insert(b.end(), rom_sha1.begin(), rom_sha1.end());
  put64(b, client_time_ms);
  b.resize(wmnet::HELLO_LEN - wmnet::HEADER_LEN - wmnet::TAG_LEN, 0);
  return b;
}
std::vector<uint8_t> frame_r(uint8_t type, uint32_t rseq, const std::vector<uint8_t>& body) {
  std::vector<uint8_t> fr;
  fr.reserve(7 + body.size());
  fr.push_back(type);
  put16(fr, uint16_t(body.size()));
  put32(fr, rseq);
  fr.insert(fr.end(), body.begin(), body.end());
  return fr;
}

// one spectator-lane session (the LAN one receives, the uplink one sends)
struct Sess {
  const char* name = "";
  bool up = false;
  wmnet::Ticket ticket;
  sockaddr_in to{};
  sock_t s = kBad;
  std::unique_ptr<wmnet::Link> link;
  uint64_t session_id = 0;
  bool bound = false;
  std::string state = "hello";   // hello | bound | rejected | closed | failed
  uint64_t last_hello = 0, last_echo = 0, last_rx = 0, rebinds = 0;
  bool ever_bound = false;
  struct Up {
    uint32_t rseq;
    std::vector<uint8_t> framed;
    uint64_t last_tx = 0;
    bool sacked = false;
  };
  uint32_t up_next = 1;
  std::deque<Up> upq;          // our R records not acknowledged yet (the LAN session: SPEC_REQ; the uplink: the cast)
  std::vector<wmnet::OutItem> items;
  std::map<uint32_t, std::pair<uint8_t, std::vector<uint8_t>>> side;   // received R records waiting for their turn
  bool dead() const { return state == "rejected" || state == "closed" || state == "failed"; }
};

class LinkImpl final : public blt2::app::cast::Link {
 public:
  explicit LinkImpl(const LinkConfig& c) : cfg_(c) {
    lan_.name = "lan";
    up_.name = "up";
    up_.up = true;
  }
  ~LinkImpl() override { stop(); }

  bool start(std::string* err) {
    if (!wmnet::Ticket::parse(cfg_.lan_ticket, &lan_.ticket) || !wmnet::Ticket::parse(cfg_.up_ticket, &up_.ticket)) {
      *err = "a cast ticket is not a b2t1 ticket";
      return false;
    }
    if (!watch8_of(cfg_.watch, &watch8_)) {
      *err = "the watch identity is not 64 hex digits";
      return false;
    }
    if (!sock_init()) {
      *err = "no socket layer";
      return false;
    }
    // [3.7 P-CILA H-413 DNS] the two relay names are resolved by run(), on this link's own thread: start() is called from the app's UI
    // tick, where a slow or dead DNS server held the frame for the resolver's whole timeout (and again every 5 s). The form is checked here.
    {
      std::string host;
      long port = 0;
      if (!split_host_port(cfg_.lan_relay, &host, &port, err) || !split_host_port(cfg_.up_relay, &host, &port, err)) return false;
    }
    for (Sess* s : {&lan_, &up_}) {
      s->s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
      if (s->s == kBad) {
        *err = "cannot open a UDP socket";
        close_socks();
        return false;
      }
    }
    th_ = std::thread([this] { run(); });
    return true;
  }

  LinkStatus status() const override {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
  }

  void stop() override {
    if (th_.joinable()) {
      stop_ = true;
      th_.join();
    }
    close_socks();
  }

 private:
  void close_socks() {
    for (Sess* s : {&lan_, &up_})
      if (s->s != kBad) {
        sock_close(s->s);
        s->s = kBad;
      }
  }
  void send(Sess& s, const std::vector<uint8_t>& d) {
    sendto(s.s, reinterpret_cast<const char*>(d.data()), int(d.size()), 0, reinterpret_cast<const sockaddr*>(&s.to), sizeof s.to);
  }
  void bind_new(Sess& s, uint64_t now) {
    s.session_id = rng_() | 1u;
    const wmnet::SessionKeys k = s.ticket.session_keys(s.session_id);
    wmnet::LinkConfig lc;
    s.link = std::make_unique<wmnet::Link>(lc, s.session_id, k.c2s, k.s2c);
    s.bound = false;
    s.state = "hello";
    s.upq.clear();
    s.up_next = 1;
    s.side.clear();
    s.items.clear();
    s.last_hello = 0;
    s.last_rx = now;
    if (!s.up) {   // the LAN session asks for the room's records from the start of the stored session (FROM_START)
      std::vector<uint8_t> body;
      body.push_back(kReqFromStart);
      body.push_back(0x01);   // codecs: SPLR v1
      put16(body, 0);
      put32(body, 0);
      put32(body, 0);
      s.upq.push_back(Sess::Up{s.up_next, frame_r(kSpecReq, s.up_next, body), 0, false});
      ++s.up_next;
    }
  }
  void fail(Sess& s, const std::string& why) {
    s.state = "failed";
    std::lock_guard<std::mutex> lk(mu_);
    if (st_.error.empty()) st_.error = std::string(s.name) + ": " + why;
    std::fprintf(stderr, "[cast] %s session failed: %s\n", s.name, why.c_str());
  }

  // one session's sending side for this pass
  void tick(Sess& s, uint64_t now) {
    if (s.dead()) return;
    if (!s.bound) {
      if (s.last_hello == 0 || now >= s.last_hello + kHelloEveryUs) {
        s.last_hello = now;
        wmnet::Header h = s.link->make_header(now, wmnet::KIND_HELLO);
        std::vector<uint8_t> d;
        wmnet::Writer w(d);
        h.encode(w);
        const std::vector<uint8_t> pl = hello_payload(s.ticket.id, watch8_, cfg_.rom_sha1, wall_ms());
        d.insert(d.end(), pl.begin(), pl.end());
        wmnet::seal_datagram(s.link->tx_key(), &d);
        s.link->note_sent(now, d.size());
        send(s, d);
      }
      return;
    }
    if (s.up) {   // the forwarder's records join the uplink's R lane while its window has room
      fwd_.pump([&](uint8_t t, const std::vector<uint8_t>& body) {
        if (s.upq.size() >= kUpWindow) return false;
        s.upq.push_back(Sess::Up{s.up_next, frame_r(t, s.up_next, body), 0, false});
        ++s.up_next;
        return true;
      });
    }
    uint64_t retx = kReqRetxUs;
    if (s.link->rtt.has_samples())
      retx = std::clamp<uint64_t>(2 * s.link->rtt.srtt_us() + 4 * s.link->rtt.rttvar_us(), 120000, 1000000);
    for (auto& u : s.upq) {
      if (u.sacked) continue;
      if (u.last_tx == 0 || now >= u.last_tx + retx) {
        u.last_tx = now;
        s.items.push_back(wmnet::OutItem{u.framed, wmnet::prio::CONTROL, u.rseq});
      }
    }
    if (now >= s.link->last_rx_us + kEchoQuietUs && now >= s.last_echo + kEchoQuietUs) {
      s.last_echo = now;
      wmnet::Echo e;
      e.nonce = uint32_t(now);
      e.reply = false;
      s.items.push_back(wmnet::OutItem{wmnet::encode_framed(std::nullopt, wmnet::Record{e}), wmnet::prio::U, 0});
    }
    if (s.link->next_deadline(now).value_or(UINT64_MAX) <= now) s.link->on_timers(now);
    if (!s.items.empty() || s.link->wants_flush(now)) {
      wmnet::BuildResult br = s.link->build(now, s.items, false);
      for (const auto& d : br.datagrams) send(s, d);
      s.items.clear();
      for (uint64_t k : br.unsent_keys)   // kept back by the frame budget: first in line next time
        for (auto& u : s.upq)
          if (k && u.rseq == uint32_t(k)) u.last_tx = 0;
    }
    if (now > s.last_rx + kDropUs) {   // the relay has forgotten us: bind again
      std::fprintf(stderr, "[cast] %s: no datagram for %.1f s, binding again\n", s.name, double(now - s.last_rx) / 1e6);
      ++s.rebinds;
      if (s.up) fwd_.link_lost();   // what was in flight is lost: the rest of that DataSharing session goes (cast_fwd.h)
      bind_new(s, now);
    }
  }

  void on_datagram(Sess& s, uint64_t now, uint8_t* d, size_t n) {
    wmnet::Header h;
    if (wmnet::Header::decode(d, n, &h) != wmnet::WireError::None) return;
    if (h.kind != wmnet::KIND_DATA || h.session_id != s.session_id || !s.link->precheck(h.seq)) return;
    wmnet::RecvInfo info;
    if (s.link->receive(now, h, d, n, &info) != wmnet::RecvError::None) return;
    s.last_rx = now;
    while (!s.upq.empty() && s.upq.front().rseq < h.r_ack) s.upq.pop_front();
    for (auto& u : s.upq)   // the 32-bit SACK: rseq r_ack+1+i held by the relay
      if (u.rseq > h.r_ack && u.rseq - h.r_ack - 1u < 32u && (h.r_sack & (1u << (u.rseq - h.r_ack - 1u)))) u.sacked = true;
    const uint8_t* p = d + wmnet::HEADER_LEN;
    size_t left = n - wmnet::HEADER_LEN - wmnet::TAG_LEN;
    while (left > 0) {
      if (left < 3) return fail(s, "a truncated record");
      const uint8_t t = p[0];
      const size_t len = le16(p + 1);
      const wmnet::Lane lane = wmnet::lane_of(t);
      if (lane == wmnet::Lane::Invalid) return fail(s, "an unknown record type");
      const size_t hdr = lane == wmnet::Lane::R ? 7 : 3;
      if (left < hdr + len || hdr + len > wmnet::MAX_RECORD) return fail(s, "a truncated record");
      const uint8_t* body = p + hdr;
      if (lane == wmnet::Lane::R) {
        const uint32_t rseq = le32(p + 3);
        const uint32_t before = s.link->r_in_next();
        // the five spectator records (and NOP) only: anything else is not a spectator's (spect_link.cpp's rule)
        if (t != wmnet::rt::NOP && t != kOpen && t != kSetup && t != kSets && t != kEvent && t != kAssoc)
          return fail(s, "a record a spectator never receives (type " + std::to_string(t) + ")");
        if (rseq >= before && !s.side.count(rseq)) s.side.emplace(rseq, std::make_pair(t, std::vector<uint8_t>(body, body + len)));
        std::vector<wmnet::Record> out;
        s.link->recv_r(now, rseq, wmnet::Record{wmnet::Nop{}}, &out);
        const uint32_t after = s.link->r_in_next();
        for (uint32_t q = before; q != after; ++q) {
          auto it = s.side.find(q);
          if (it == s.side.end()) continue;
          std::pair<uint8_t, std::vector<uint8_t>> rec = std::move(it->second);
          s.side.erase(it);
          if (rec.first != wmnet::rt::NOP && !s.up) fwd_.push(rec.first, std::move(rec.second));   // the uplink never gets records
        }
        for (auto it = s.side.begin(); it != s.side.end() && it->first < after;) it = s.side.erase(it);
      } else if (t == wmnet::rt::WELCOME) {
        // the members' layout with role 2; the relay names the dedicated lane on a LAN relay too, and index 0 to a cast source
        const uint32_t wfl = len == 16 ? le32(body + 12) : 0;
        if (len != 16 || le16(body) != wmnet::PROTO_VERSION || body[2] != kRoleSpectator || body[3] > 7 ||
            body[4] != wmnet::mode::DEDICATED || body[5] != 8 || le16(body + 6) || !(wfl & kServerFlagSpectate))
          return fail(s, "a WELCOME that is not a spectator's");
        if (!s.bound) {
          s.bound = true;
          s.state = "bound";
          s.ever_bound = true;
          std::fprintf(stderr, "[cast] %s session bound\n", s.name);
        }
      } else if (t == wmnet::rt::REJECT) {
        if (len != 4 || body[1] || body[2] || body[3]) return fail(s, "a malformed REJECT");
        std::fprintf(stderr, "[cast] %s: REJECT %u\n", s.name, body[0]);
        s.state = "rejected";
        std::lock_guard<std::mutex> lk(mu_);
        if (st_.error.empty()) st_.error = std::string(s.name) + ": REJECT " + std::to_string(body[0]);
        return;
      } else if (t == wmnet::rt::BYE) {
        if (len != 4 || body[1] || body[2] || body[3]) return fail(s, "a malformed BYE");
        std::fprintf(stderr, "[cast] %s: BYE %u\n", s.name, body[0]);
        s.state = "closed";
        return;
      } else if (t == wmnet::rt::PATH_CHALLENGE) {
        if (len != 8) return fail(s, "a malformed PATH_CHALLENGE");
        wmnet::PathResponse r;
        std::memcpy(r.data.data(), body, 8);
        s.items.push_back(wmnet::OutItem{wmnet::encode_framed(std::nullopt, wmnet::Record{r}), wmnet::prio::CONTROL, 0});
      } else if (t == wmnet::rt::SACK_EXT) {
        // the relay's whole-window SACK (base u32, n u8, 0 u8, bits): records it already holds wait
        if (len >= 7 && body[5] == 0 && size_t(body[4]) + 6 == len) {
          const uint32_t base = le32(body);
          for (auto& u : s.upq) {
            if (u.rseq <= base) continue;
            const uint32_t i = u.rseq - base - 1u;
            if (i / 8 < body[4] && (body[6 + i / 8] & (1u << (i % 8)))) u.sacked = true;
          }
        }
      } else if (t == wmnet::rt::ECHO) {
        // nothing we need
      } else {
        return fail(s, "a record a spectator never receives (type " + std::to_string(t) + ")");
      }
      p += hdr + len;
      left -= hdr + len;
    }
  }

  void publish() {
    std::lock_guard<std::mutex> lk(mu_);
    st_.lan = lan_.state;
    st_.up = up_.state;
    st_.records_in = fwd_.counters.records_in;
    st_.records_up = fwd_.counters.records_up;
    st_.bytes_up = fwd_.counters.bytes_up;
    st_.dropped = fwd_.counters.dropped;
    st_.overflows = fwd_.counters.overflows;
    st_.skipped = fwd_.counters.skipped;
    st_.pending_bytes = fwd_.pending_bytes();
    st_.up_rebinds = up_.rebinds;
    st_.lan_rebinds = lan_.rebinds;
  }

  // [3.7 P-CILA H-413 DNS] both relay addresses, tried again every kResolveRetryUs until they resolve; false = stopped first. The
  // sessions show "resolve" meanwhile (LinkStatus). stop() joins this thread: it waits for at most one getaddrinfo call then.
  bool resolve_relays() {
    for (Sess* s : {&lan_, &up_}) s->state = "resolve";
    publish();
    uint64_t next = 0;
    bool said = false;
    while (!stop_) {
      const uint64_t now = mono_us();
      if (now >= next) {
        std::string e;
        if (resolve(cfg_.lan_relay, &lan_.to, &e) && resolve(cfg_.up_relay, &up_.to, &e)) return true;
        if (!said) std::fprintf(stderr, "[cast] %s (trying again every %u s)\n", e.c_str(), unsigned(kResolveRetryUs / 1000000));
        said = true;
        next = now + kResolveRetryUs;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
  }

  void run() {
    if (!resolve_relays()) {
      std::lock_guard<std::mutex> lk(mu_);
      st_.lan = st_.up = "stopped";
      return;
    }
    const uint64_t t0 = mono_us();
    bind_new(lan_, t0);
    bind_new(up_, t0);
    std::vector<uint8_t> buf(2048);
    uint64_t last_pub = 0;
    while (!stop_) {
      const uint64_t now = mono_us();
      tick(lan_, now);
      tick(up_, now);
      // a dead uplink (refused, closed by the relay) takes nothing: the records go, the next session would start cleanly
      if (up_.dead()) fwd_.link_lost();
      if (now >= last_pub + 100000) {
        last_pub = now;
        publish();
      }
      // wait up to 5 ms for either socket
      fd_set rf;
      FD_ZERO(&rf);
      int mx = 0;
      for (Sess* s : {&lan_, &up_}) {
        FD_SET(s->s, &rf);
        mx = std::max(mx, int(s->s));
      }
      timeval tv{0, 5000};
      if (select(mx + 1, &rf, nullptr, nullptr, &tv) <= 0) continue;
      for (Sess* s : {&lan_, &up_}) {
        if (!FD_ISSET(s->s, &rf)) continue;
        for (int k = 0; k < 64; ++k) {   // drain what is there (bounded per pass)
          sockaddr_in from{};
#if defined(_WIN32)
          int fl = int(sizeof from);
#else
          socklen_t fl = sizeof from;
#endif
          const int got = int(recvfrom(s->s, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&from), &fl));
          if (got > 0) on_datagram(*s, mono_us(), buf.data(), size_t(got));
          // one datagram per readiness check (blocking sockets): look again only when select says so
          fd_set again;
          FD_ZERO(&again);
          FD_SET(s->s, &again);
          timeval z{0, 0};
          if (select(int(s->s) + 1, &again, nullptr, nullptr, &z) <= 0) break;
        }
      }
    }
    // leaving: BYE QUIT on both sessions
    for (Sess* s : {&lan_, &up_}) {
      if (!s->bound || s->dead()) continue;
      wmnet::Bye b;
      b.reason = wmnet::bye_reason::QUIT;
      std::vector<wmnet::OutItem> it{wmnet::OutItem{wmnet::encode_framed(std::nullopt, wmnet::Record{b}), wmnet::prio::CONTROL, 0}};
      wmnet::BuildResult br = s->link->build(mono_us(), it, true);
      for (const auto& d : br.datagrams) send(*s, d);
    }
    publish();
    std::lock_guard<std::mutex> lk(mu_);
    if (st_.lan == "bound" || st_.lan == "hello") st_.lan = "stopped";
    if (st_.up == "bound" || st_.up == "hello") st_.up = "stopped";
  }

  LinkConfig cfg_;
  std::array<uint8_t, 8> watch8_{};
  Sess lan_, up_;
  Fwd fwd_;   // network thread only
  std::mt19937_64 rng_{std::random_device{}()};
  std::thread th_;
  std::atomic<bool> stop_{false};
  mutable std::mutex mu_;
  LinkStatus st_;
};

}  // namespace

std::shared_ptr<blt2::app::cast::Link> start_link(const blt2::app::cast::LinkConfig& c, std::string* err) {
  auto l = std::make_shared<LinkImpl>(c);
  std::string e;
  if (!l->start(&e)) {
    if (err) *err = e;
    return nullptr;
  }
  return l;
}

}  // namespace lansrv::cast
