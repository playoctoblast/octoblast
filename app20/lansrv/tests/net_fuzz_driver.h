// app20/lansrv/tests/net_fuzz_driver.h -- [SEC-4 r3] the LAN host's relay and lobby under fuzzing (SEC-1 harness j,
// lead 4): the in-app server of a desktop or console that hosts a LAN room takes UDP datagrams and TCP lobby lines
// from anyone on the network. One driver per half, both with the configuration the app itself uses
// (inproc_config: party, K1, host migration, seat map, slow mark, rejoin / spectate / takeover, automatic L up to 9),
// so the paths behind the HELLO and behind a valid request run, not only the first refusal.
//
// RelayFuzz: one Relay (deterministic seed) with a room of 8 members whose tickets the driver knows. Ops (op % 8):
//   0 raw datagram from source i | 1 a genuine HELLO of seat s (session k, fuzzed time and MAC) | 2 a sealed DATA
//   datagram of seat s whose record area is fuzzed bytes | 3 a sealed DATA datagram of well-formed records decoded
//   from fuzzed bodies (any type, R records with fuzzed rseq) | 4 time | 5 poll, flush, background (automatic L)
//   | 6 open / close a room, virtual stations | 7 an outputs check now.
// Invariants: every datagram out is at most MAX_DATAGRAM bytes with a header that decodes; sessions <= 8 per room
// plus the spectators' bound; nothing out goes to an address that never sent a datagram.
//
// LobbyFuzz: one Lobby over a Relay (the RelayPort), lines from the transcripts (vectors/lobby*.txt) with their $T
// token placeholders filled from the answers, mutated; ticks, heartbeats and pauses between. Invariants: the answer
// line the client gets parses with the app's own parse_response (app/lobby_proto.cpp), rooms <= max_rooms.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/app_api.h"
#include "inproc.h"
#include "lobby.h"
#include "lobby_wire.h"
#include "relay_core.h"
#include "relay_link.h"
#include "wm_net_codec.h"

namespace lansrv::fuzz {

inline InProcConfig live_inproc() {
  InProcSpec spec;
  spec.party = true;
  spec.hostmig = "on";
  spec.rejoin = true;
  spec.takeover = true;
  spec.advertise_ip = "10.9.0.1";   // never detect_local_ip
  return inproc_config(spec);
}

struct Cur {
  const uint8_t* d;
  size_t n, p = 0;
  bool more() const { return p < n; }
  uint8_t u8() { return p < n ? d[p++] : 0; }
  uint16_t u16() { return uint16_t(u8() | (u8() << 8)); }
  uint32_t u32() { return uint32_t(u16()) | (uint32_t(u16()) << 16); }
  std::vector<uint8_t> take(size_t k) {
    k = std::min(k, n - p);
    std::vector<uint8_t> v(d + p, d + p + k);
    p += k;
    return v;
  }
};

class RelayFuzz {
 public:
  using Fail = std::function<void(const std::string&)>;
  static constexpr int SEATS = 8, KS = 2, SOURCES = 16;

  explicit RelayFuzz(Fail fail) : fail_(std::move(fail)) {
    RelayConfig rc = live_inproc().rc;
    rc.autol.async_l = false;   // the background worker's job runs inline (background() below)
    relay_ = std::make_unique<Relay>(rc, 0x5EC4);
    open(0);
  }

  static Addr src(int i) { return Addr{(10u << 24) | (9u << 16) | uint32_t(1 + (i % SOURCES) % 8), uint16_t(40000 + (i % SOURCES))}; }
  static std::string room_name(int r) { return r == 0 ? "F" : "G"; }
  static wmnet::Ticket ticket(int r, int s) { return wmnet::Ticket::dev("fz", room_name(r), uint8_t(s)); }
  uint64_t now = 1000;
  uint64_t inputs = 0, outputs = 0, max_sessions = 0;

  void open(int r) {
    std::vector<RelayMember> ms;
    for (int s = 0; s < SEATS; ++s)
      ms.push_back({ticket(r, s), uint8_t(s), uint8_t(s == 0 ? wmnet::role::PARENT : wmnet::role::CHILD)});
    const uint32_t id = relay_->open_room_hostmig(now, room_name(r), ms, 600000000, true, true);
    rooms_[r] = id;
  }
  void close(int r) {
    auto it = rooms_.find(r);
    if (it == rooms_.end()) return;
    relay_->close_room_at(now, it->second);
    rooms_.erase(it);
  }

  void raw(int i, const std::vector<uint8_t>& d) {
    const Addr a = src(i);
    senders_.insert({a.ip, a.port});
    relay_->on_datagram(now, a.ip, a.port, d.data(), d.size());
    ++inputs;
  }

  Link& station(int r, int s, int k) {
    auto key = std::make_tuple(r % 2, s % SEATS, k % KS);
    auto it = st_.find(key);
    if (it == st_.end()) {
      const uint64_t sid = 0x7000 + uint64_t(((r % 2) * SEATS + s % SEATS) * KS + k % KS);
      const wmnet::SessionKeys keys = ticket(r % 2, s % SEATS).session_keys(sid);
      it = st_.emplace(key, std::make_unique<Link>(LinkConfig{}, sid, keys.c2s, keys.s2c)).first;
    }
    return *it->second;
  }

  void hello(int r, int s, int k, int i, uint64_t client_ms, uint8_t mac5) {
    Link& l = station(r, s, k);
    wmnet::Hello h;
    h.ticket_id = ticket(r % 2, s % SEATS).id;
    h.mac = {0, 9, 0xBF, 0, 0, mac5};
    h.client_time_ms = client_ms;
    raw(i, wmnet::build_hello(l.make_header(now, wmnet::KIND_HELLO), h, l.tx_key()));
  }

  void data(int r, int s, int k, int i, const std::vector<uint8_t>& payload) {
    raw(i, station(r, s, k).build_raw(now, payload));
  }

  void poll() {
    relay_->poll(now);
    relay_->flush(now);
    relay_->background(now);
    for (const LJob& j : relay_->take_l_jobs(now)) relay_->set_l_result(j.room, j.min, now, 1.0, "fuzz");
    check();
  }

  void check() {
    for (const Outgoing& o : relay_->take_out()) {
      ++outputs;
      if (o.bytes.size() > wmnet::MAX_DATAGRAM) fail_("an output over MAX_DATAGRAM: " + std::to_string(o.bytes.size()));
      wmnet::Header h;
      if (wmnet::Header::decode(o.bytes.data(), o.bytes.size(), &h) != wmnet::WireError::None) fail_("an output whose header does not decode");
      if (!senders_.count({o.dst_ip, o.dst_port})) fail_("an output to an address that never sent a datagram");
    }
    (void)relay_->take_events();
    max_sessions = std::max<uint64_t>(max_sessions, relay_->sessions());
    if (relay_->sessions() > size_t(2 * SEATS * KS) + 16) fail_("sessions beyond the members: " + std::to_string(relay_->sessions()));
  }

  Relay& relay() { return *relay_; }

 private:
  Fail fail_;
  std::unique_ptr<Relay> relay_;
  std::map<int, uint32_t> rooms_;
  std::map<std::tuple<int, int, int>, std::unique_ptr<Link>> st_;
  std::set<std::pair<Ip4, uint16_t>> senders_;
};

inline void run_relay_ops(RelayFuzz& f, const uint8_t* data, size_t size) {
  Cur c{data, size};
  int guard = 0;
  while (c.more() && ++guard < 2048) {
    const uint8_t op = c.u8();
    switch (op % 8) {
      case 0: {
        const int i = c.u8();
        f.raw(i, c.take(c.u16() % 1300));
        break;
      }
      case 1: {
        const int r = c.u8() & 1, s = c.u8(), k = c.u8(), i = c.u8();
        const uint64_t t = (c.u8() & 1) ? c.u32() : 10;
        f.hello(r, s, k, (i & 0x80) ? i : s % 8, t, c.u8());
        break;
      }
      case 2: {
        const int r = c.u8() & 1, s = c.u8(), k = c.u8(), i = c.u8();
        f.data(r, s, k, (i & 0x80) ? i : s % 8, c.take(c.u16() % 1150));
        break;
      }
      case 3: {
        const int r = c.u8() & 1, s = c.u8(), k = c.u8(), i = c.u8();
        std::vector<uint8_t> payload;
        const int nrec = 1 + c.u8() % 6;
        for (int q = 0; q < nrec; ++q) {
          const uint8_t t = c.u8();
          const std::vector<uint8_t> body = c.take(c.u16() % 600);
          wmnet::Record rec;
          if (wmnet::decode_body(t, body.data(), body.size(), &rec) != wmnet::WireError::None) continue;
          const bool rl = wmnet::record_lane(rec) == wmnet::Lane::R;
          const uint32_t rseq = (c.u8() & 3) ? 1 + c.u8() : c.u32();
          wmnet::encode_framed_into(payload, rl ? std::optional<uint32_t>(rseq) : std::nullopt, rec);
          if (payload.size() > wmnet::MAX_RECORD) payload.resize(wmnet::MAX_RECORD);
        }
        f.data(r, s, k, (i & 0x80) ? i : s % 8, payload);
        break;
      }
      case 4:
        f.now += uint64_t(c.u16()) * ((c.u8() & 1) ? 1000 : 10);
        break;
      case 5:
        f.poll();
        break;
      case 6: {
        const uint8_t b = c.u8();
        if (b & 1) f.close(b >> 1 & 1);
        else f.open(b >> 1 & 1);
        break;
      }
      default:
        f.check();
        break;
    }
  }
  f.poll();
}

class LobbyFuzz {
 public:
  using Fail = std::function<void(const std::string&)>;
  explicit LobbyFuzz(Fail fail) : fail_(std::move(fail)) {
    InProcConfig ic = live_inproc();
    ic.rc.autol.async_l = false;
    relay_ = std::make_unique<Relay>(ic.rc, 0x10BB);
    cfg_ = ic.so.lobby_cfg;
    lobby_ = std::make_unique<Lobby>(cfg_, relay_.get());
  }
  uint64_t now = 1000000;
  uint64_t wall = 1795000000ull * 1000000ull;
  uint64_t requests = 0, parsed = 0;

  // $T<k> -> the k-th player token an answer carried; $R / $S likewise for the rejoin keys and spectator tokens
  std::string fill(std::string s) const {
    for (const auto& [ph, tab] : {std::make_pair(std::string("$T"), &tokens_), std::make_pair(std::string("$R"), &keys_),
                                  std::make_pair(std::string("$S"), &stoks_)}) {
      for (size_t k = tab->size(); k-- > 0;) {
        const std::string p = ph + std::to_string(k);
        for (size_t q = s.find(p); q != std::string::npos; q = s.find(p, q + (*tab)[k].size())) s.replace(q, p.size(), (*tab)[k]);
      }
    }
    return s;
  }

  void line(const std::string& raw, Ip4 peer) {
    ++requests;
    now += 1000;
    const std::string l = fill(raw);
    LobbyRequest req;
    std::string out;
    if (!parse_lobby_request(l, &req)) {
      out = lobby_response_line(lobby_error("Gecersiz istek."));
    } else {
      ++parsed;
      out = lobby_response_line(lobby_->handle(now, req, peer));
    }
    learn(out, "\"player_token\":\"", &tokens_);
    learn(out, "\"rejoin\":\"", &keys_);
    learn(out, "\"key\":\"", &keys_);
    learn(out, "\"spect_token\":\"", &stoks_);
    blt2::app::ServerResponse r;
    std::string err;
    std::string body = out;
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) body.pop_back();
    if (body.size() > cfg_.resp_cap + 64) fail_("an answer over resp_cap: " + std::to_string(body.size()));
    if (!blt2::app::parse_response(body, r, &err))
      fail_("the client refuses the LAN host's answer (" + err + "): " + body.substr(0, 300));
    if (lobby_->room_count() > cfg_.max_rooms) fail_("rooms over max_rooms");
  }
  void tick() {
    now += 250000;
    wall += 250000;
    lobby_->tick(now);
    relay_->poll(now);
    for (const RelayEvent& e : relay_->take_events()) lobby_->on_relay_event(now, e);
    (void)relay_->take_out();
  }
  void heartbeat(uint64_t jump_us) {
    now += 1000;
    wall += 1000 + jump_us;
    (void)lobby_->heartbeat(now, wall);
  }
  void pause(uint64_t gap) { (void)lobby_->on_pause(gap, now); }

 private:
  static void learn(const std::string& s, const std::string& key, std::vector<std::string>* tab) {
    for (size_t p = s.find(key); p != std::string::npos; p = s.find(key, p + 1)) {
      const size_t a = p + key.size(), e = s.find('"', a);
      if (e == std::string::npos) return;
      const std::string v = s.substr(a, e - a);
      if (std::find(tab->begin(), tab->end(), v) == tab->end() && tab->size() < 64) tab->push_back(v);
    }
  }
  Fail fail_;
  std::unique_ptr<Relay> relay_;
  LobbyConfig cfg_;
  std::unique_ptr<Lobby> lobby_;
  std::vector<std::string> tokens_, keys_, stoks_;
};

// op % 4: 0 a line of n bytes | 1 tick | 2 heartbeat with a clock jump | 3 pause
inline void run_lobby_ops(LobbyFuzz& f, const uint8_t* data, size_t size) {
  Cur c{data, size};
  int guard = 0;
  while (c.more() && ++guard < 256) {
    const uint8_t op = c.u8();
    switch (op % 4) {
      case 0: {
        const uint8_t who = c.u8();
        const std::vector<uint8_t> v = c.take(c.u16() % 5000);
        const Ip4 peer = (who & 0x80) ? 0x7F000001u : ((192u << 24) | (168u << 16) | (1u << 8) | uint32_t(20 + (who & 15)));
        f.line(std::string(v.begin(), v.end()), peer);
        break;
      }
      case 1: f.tick(); break;
      case 2: f.heartbeat(uint64_t(c.u16()) * 100000); break;
      default: f.pause(uint64_t(c.u16()) * 10000); break;
    }
  }
}

}  // namespace lansrv::fuzz
