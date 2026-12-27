// app20/lansrv/src/voice_hub.cpp -- see voice_hub.h (port of net/blt2-net/src/voice/hub.rs and the hub-side decoders
// of voice/mod.rs).
#include "voice_hub.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace lansrv {

namespace bv = blt2::voice;

namespace {
// hub.rs SEC1-14 / SEC1-12 constants
constexpr uint64_t PATH_SILENCE_US = 4000000;
constexpr uint64_t PATH_BUDGET_X = 3;
constexpr uint32_t PATH_VALIDATE_DGRAMS = 8;
constexpr uint64_t PATH_VALIDATE_US = 5000000;

uint64_t wall_ms_now() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}
uint64_t get64(const uint8_t* p) { return static_cast<uint64_t>(get32(p)) | static_cast<uint64_t>(get32(p + 4)) << 32; }
void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

// hub.rs take_bytes: a byte token bucket (tokens, last_us) starting full; take n if there are that many. f64::min
// is std::fmin (a NaN operand yields the other one), so the arithmetic is Rust's bit for bit.
bool take_bytes(std::pair<double, uint64_t>* b, uint64_t now, double burst, double per_s, size_t n) {
  if (b->second == 0) {
    b->first = burst;
  } else {
    const double dt = static_cast<double>(now > b->second ? now - b->second : 0) / 1e6;
    b->first = std::fmin(b->first + dt * per_s, burst);
  }
  b->second = std::max<uint64_t>(now, 1);
  if (b->first >= static_cast<double>(n)) {
    b->first -= static_cast<double>(n);
    return true;
  }
  return false;
}

// The body between the header and the tag of a datagram parse_header accepted (n >= 24).
inline const uint8_t* body_of(const uint8_t* d) { return d + bv::kHdrLen; }
inline size_t body_len(size_t n) { return n - bv::kHdrLen - bv::kTagLen; }

int popcount8(uint8_t v) {
  int c = 0;
  for (; v; v &= static_cast<uint8_t>(v - 1)) ++c;
  return c;
}

}  // namespace

std::vector<std::pair<const char*, uint64_t>> VoiceCounters::fields() const {
  return {{"rx_dgrams", rx_dgrams},
          {"rx_bytes", rx_bytes},
          {"tx_dgrams", tx_dgrams},
          {"tx_bytes", tx_bytes},
          {"frames_in", frames_in},
          {"frames_fwd", frames_fwd},
          {"drop_bad", drop_bad},
          {"drop_unknown", drop_unknown},
          {"drop_bad_tag", drop_bad_tag},
          {"drop_replayed", drop_replayed},
          {"drop_hello_rate", drop_hello_rate},
          {"drop_path", drop_path},
          {"drop_member_cap", drop_member_cap},
          {"drop_speaker_cap", drop_speaker_cap},
          {"drop_room_cap", drop_room_cap},
          {"drop_global_cap", drop_global_cap},
          {"drop_queue_full", drop_queue_full},
          {"sessions_created", sessions_created},
          {"sessions_replaced", sessions_replaced},
          {"sessions_timed_out", sessions_timed_out},
          {"sessions_removed", sessions_removed},
          {"rejects", rejects}};
}

std::string VoiceSnapshot::json() const {
  std::string s = "{\n  \"counters\": {\n";
  const auto f = counters.fields();
  for (size_t i = 0; i < f.size(); ++i) {
    char b[96];
    std::snprintf(b, sizeof b, "    \"%s\": %llu%s\n", f[i].first, static_cast<unsigned long long>(f[i].second),
                  i + 1 < f.size() ? "," : "");
    s += b;
  }
  char b[320];
  std::snprintf(b, sizeof b,
                "  },\n  \"sessions\": %zu,\n  \"rooms\": %zu,\n  \"proc_ns_total\": %llu,\n  \"proc_dgrams\": %llu", sessions,
                rooms, static_cast<unsigned long long>(proc_ns_total), static_cast<unsigned long long>(proc_dgrams));
  s += b;
  // the IO shell's own drops (not in blt2-server's shape; only when they happened)
  if (drop_send_budget || send_errors) {
    std::snprintf(b, sizeof b, ",\n  \"drop_send_budget\": %llu,\n  \"send_errors\": %llu",
                  static_cast<unsigned long long>(drop_send_budget), static_cast<unsigned long long>(send_errors));
    s += b;
  }
  s += "\n}";
  return s;
}

// mod.rs Hello::decode: room_id_len u8 (1..32), room_id (0x21..0x7E), slot u8 (<= 7), flags u8 (0), client_time_ms
// u64, proto u16, rsv u16 (0). The length is checked before any byte past b[0] is read.
std::optional<HelloBody> decode_hello(const uint8_t* b, size_t n) {
  if (n < 1) return std::nullopt;
  const size_t len = b[0];
  if (len == 0 || len > bv::kMaxRoomId || n != 1 + len + 14) return std::nullopt;
  for (size_t i = 0; i < len; ++i)
    if (b[1 + i] < 0x21 || b[1 + i] > 0x7E) return std::nullopt;
  const uint8_t* r = b + 1 + len;
  if (r[1] != 0 || r[12] != 0 || r[13] != 0 || r[0] > 7) return std::nullopt;
  HelloBody h;
  h.room_id.assign(reinterpret_cast<const char*>(b + 1), len);
  h.slot = r[0];
  h.client_time_ms = get64(r + 2);
  h.proto = get16(r + 10);
  return h;
}

// mod.rs decode_ping: nonce u32, flags u8 (0 or 1), rsv[3] (0).
std::optional<std::pair<uint32_t, bool>> decode_ping(const uint8_t* b, size_t n) {
  if (n != 8 || b[4] > 1 || b[5] != 0 || b[6] != 0 || b[7] != 0) return std::nullopt;
  return std::make_pair(get32(b), b[4] == 1);
}

uint32_t room_kbps_for_speakers(uint8_t speakers) {
  return std::max<uint32_t>(512u * speakers, HubConfig().room_kbps);
}

VoiceHub::VoiceHub(HubConfig cfg)
    : cfg_(cfg),
      hello_rate_(VOICE_HELLO_RATE_SLOTS, std::fmax(cfg.hello_burst, 1.0), std::fmax(cfg.hello_per_s, 0.0)) {}

VoiceHub::VoiceHub(HubConfig cfg, uint64_t key)
    : cfg_(cfg),
      hello_rate_(VOICE_HELLO_RATE_SLOTS, std::fmax(cfg.hello_burst, 1.0), std::fmax(cfg.hello_per_s, 0.0), key) {}

std::vector<VoiceOut> VoiceHub::take_out() {
  std::vector<VoiceOut> o;
  o.swap(out_);
  return o;
}

VoiceSnapshot VoiceHub::snapshot() const {
  VoiceSnapshot s;
  s.counters = counters;
  s.sessions = sessions_.size();
  s.rooms = rooms_.size();
  return s;
}

uint8_t VoiceHub::members_bitmap(const Room& r) {
  uint8_t m = 0;
  for (int s = 0; s < 8; ++s)
    if (r.sessions[s]) m = static_cast<uint8_t>(m | (1u << s));
  return m;
}

uint8_t VoiceHub::talking_bitmap(const Room& r, uint64_t now) const {
  uint8_t m = 0;
  for (int s = 0; s < 8; ++s) {
    const uint64_t t = r.talk_us[s];
    if (t != 0 && (now > t ? now - t : 0) < cfg_.speaker_hold_us) m = static_cast<uint8_t>(m | (1u << s));
  }
  return m;
}

void VoiceHub::send(uint64_t id, uint8_t kind, const std::vector<uint8_t>& body) {
  auto it = sessions_.find(id);
  if (it == sessions_.end()) return;
  Session& s = it->second;
  // SEC1-14: forwarded audio to an unvalidated path (the session moved to another IP): at most 3x what that path sent;
  // WELCOME / PONG / BYE answer one datagram each and stay
  if (!s.path_validated && kind == bv::kind::FrameFwd) {
    const uint64_t n = bv::kHdrLen + body.size() + bv::kTagLen;
    if (s.path_out + n > PATH_BUDGET_X * s.path_in) {
      ++counters.drop_path;
      return;
    }
    s.path_out += n;
  }
  if (s.tx_seq >= 0x7FFFFFFFu) return;  // SEC-3 (hub.rs): no wrap, never into the REJECT half (a repeated nonce)
  s.tx_seq = s.tx_seq + 1u;
  VoiceOut o;
  o.ip = s.ip;
  o.port = s.port;
  o.bytes = bv::seal(kind, id, s.tx_seq, body, s.keys.s2c);
  ++counters.tx_dgrams;
  counters.tx_bytes += o.bytes.size();
  out_.push_back(std::move(o));
}

void VoiceHub::drop_session(uint64_t id, std::optional<uint8_t> bye) {
  if (bye) send(id, bv::kind::Bye, bv::code_body(*bye));
  auto it = sessions_.find(id);
  if (it == sessions_.end()) return;
  const std::string room_id = it->second.room_id;
  const uint8_t slot = it->second.slot;
  sessions_.erase(it);
  auto r = rooms_.find(room_id);
  if (r != rooms_.end() && r->second.sessions[slot] == std::optional<uint64_t>(id)) {
    r->second.sessions[slot].reset();
    r->second.talk_us[slot] = 0;
  }
}

void VoiceHub::on_cmd(uint64_t /*now*/, const VoiceCmd& cmd) {
  if (cmd.kind == VoiceCmd::Kind::Room) {
    std::array<std::optional<std::string>, 8> want;
    for (const auto& m : cmd.members)
      if (m.first < 8 && !m.second.empty()) want[m.first] = m.second;
    Room& room = rooms_[cmd.room_id];
    std::vector<uint64_t> gone;
    for (int s = 0; s < 8; ++s) {
      if (room.tokens[s] != want[s]) {
        if (room.sessions[s]) gone.push_back(*room.sessions[s]);
        room.last_client_ms[s] = 0;
      }
    }
    room.tokens = want;
    for (uint64_t id : gone) {
      ++counters.sessions_removed;
      drop_session(id, bv::bye::Removed);
    }
    return;
  }
  auto it = rooms_.find(cmd.room_id);
  if (it != rooms_.end()) {
    std::vector<uint64_t> ids;
    for (const auto& s : it->second.sessions)
      if (s) ids.push_back(*s);
    for (uint64_t id : ids) {
      ++counters.sessions_removed;
      drop_session(id, bv::bye::Removed);
    }
  }
  rooms_.erase(cmd.room_id);
}

void VoiceHub::poll(uint64_t now) {
  std::vector<uint64_t> dead;
  for (const auto& kv : sessions_)
    if ((now > kv.second.last_rx_us ? now - kv.second.last_rx_us : 0) > cfg_.session_timeout_us) dead.push_back(kv.first);
  for (uint64_t id : dead) {
    ++counters.sessions_timed_out;
    drop_session(id, std::nullopt);
  }
}

void VoiceHub::on_datagram(uint64_t now, Ip4 ip, uint16_t port, const uint8_t* d_in, size_t n) {
  ++counters.rx_dgrams;
  counters.rx_bytes += n;
  // SEC-3 (B2V/2): a receive copy, opened in place once the session's key is known (parse_header refuses n > 640)
  uint8_t buf[bv::kMaxDgram];
  if (n <= bv::kMaxDgram) std::memcpy(buf, d_in, n);
  uint8_t* d = n <= bv::kMaxDgram ? buf : const_cast<uint8_t*>(d_in);
  // parse_header reads nothing before its length check (24 <= n <= 640), so d may be anything of length n
  const auto h = bv::parse_header(d, n);
  if (!h) {
    ++counters.drop_bad;
    return;
  }
  if (h->kind == bv::kind::Hello) {
    on_hello(now, ip, port, d, n, *h);
    return;
  }
  // every other kind belongs to a live session
  auto it = sessions_.find(h->session_id);
  if (it == sessions_.end()) {
    ++counters.drop_unknown;
    return;
  }
  Session& s = it->second;
  if (!s.rx.check(h->seq)) {
    ++counters.drop_replayed;
    return;
  }
  if (!bv::open(d, n, s.keys.c2s)) {
    ++counters.drop_bad_tag;
    return;
  }
  const bool newest = s.rx.commit(h->seq);
  if (!note_path(s, now, ip, port, newest, n)) return;
  s.last_rx_us = now;
  switch (h->kind) {
    case bv::kind::Frame:
      on_frame(now, h->session_id, d, n);
      break;
    case bv::kind::Ping: {
      const auto p = decode_ping(body_of(d), body_len(n));
      if (!p) {
        ++counters.drop_bad;
        return;
      }
      uint8_t members = 0, talking = 0;
      auto r = rooms_.find(s.room_id);
      if (r != rooms_.end()) {
        members = members_bitmap(r->second);
        talking = talking_bitmap(r->second, now);
      }
      std::vector<uint8_t> b;
      put32(b, p->first);
      b.push_back(members);
      b.push_back(talking);
      b.push_back(0);
      b.push_back(0);
      send(h->session_id, bv::kind::Pong, b);
      break;
    }
    case bv::kind::Bye:
      drop_session(h->session_id, std::nullopt);
      break;
    default:
      ++counters.drop_bad;  // s2c kinds from a client
      break;
  }
}

// hub.rs VoiceHub::note_path (SEC1-14): an authenticated datagram of the session came from (ip, port).
bool VoiceHub::note_path(Session& s, uint64_t now, Ip4 ip, uint16_t port, bool newest, size_t len) {
  if (s.ip == ip && s.port == port) {
    s.addr_rx_us = now;
    if (!s.path_validated) {
      s.path_in += len;
      ++s.path_dgrams;
      if (s.path_dgrams >= PATH_VALIDATE_DGRAMS && (now > s.path_since_us ? now - s.path_since_us : 0) >= PATH_VALIDATE_US)
        s.path_validated = true;
    }
    return true;
  }
  if (!newest) return true;
  if (s.ip == ip) {  // another port of the same IP: a NAT mapping moved
    s.port = port;
    s.addr_rx_us = now;
    return true;
  }
  if ((now > s.addr_rx_us ? now - s.addr_rx_us : 0) < PATH_SILENCE_US) {
    ++counters.drop_path;
    return false;
  }
  s.ip = ip;
  s.port = port;
  s.addr_rx_us = now;
  s.path_validated = false;
  s.path_in = len;
  s.path_out = 0;
  s.path_dgrams = 1;
  s.path_since_us = now;
  return true;
}

void VoiceHub::on_hello(uint64_t now, Ip4 ip, uint16_t port, const uint8_t* d, size_t n, const bv::Header& h) {
  const auto hello = decode_hello(body_of(d), body_len(n));
  if (!hello) {
    ++counters.drop_bad;
    return;
  }
  const uint8_t slot = hello->slot;  // <= 7 (decode_hello)
  auto room = rooms_.find(hello->room_id);
  if (room == rooms_.end() || !room->second.tokens[slot]) {
    ++counters.drop_unknown;
    return;
  }
  const std::string token = *room->second.tokens[slot];
  // a re-sent HELLO of the live session (its WELCOME was lost)
  auto live = sessions_.find(h.session_id);
  if (live != sessions_.end()) {
    Session& s = live->second;
    if (s.room_id != hello->room_id || s.slot != slot) {
      ++counters.drop_bad;
      return;
    }
    if (!s.rx.check(h.seq)) {
      ++counters.drop_replayed;
      return;
    }
    std::vector<uint8_t> chk(d, d + n);  // a HELLO is all AAD: nothing to decrypt, only the tag to check
    if (!bv::open(chk.data(), n, s.keys.c2s)) {
      ++counters.drop_bad_tag;
      return;
    }
    const bool newest = s.rx.commit(h.seq);
    if (!note_path(s, now, ip, port, newest, n)) return;
    s.last_rx_us = now;
    send(h.session_id, bv::kind::Welcome, welcome(hello->room_id));
    return;
  }
  // per source (the IPv4 address; Rust's limit_key) before any key derivation
  if (!hello_rate_.allow(now, ip)) {
    ++counters.drop_hello_rate;
    return;
  }
  bv::Keys k = bv::derive_keys(token, hello->room_id, slot, h.session_id);
  {
    std::vector<uint8_t> chk(d, d + n);  // a HELLO is all AAD: nothing to decrypt, only the tag to check
    if (!bv::open(chk.data(), n, k.c2s)) {
      ++counters.drop_bad_tag;
      return;
    }
  }
  // authenticated from here on: refusals get an answer
  auto refuse = [&](uint8_t code) {
    VoiceOut o;
    o.ip = ip;
    o.port = port;
    // SEC-3 (hub.rs): REJECTs count from 2^31 (never a session's seq, never another REJECT's)
    const uint32_t rseq = 0x80000000u | (static_cast<uint32_t>(counters.rejects + 1) & 0x7FFFFFFFu);
    o.bytes = bv::seal(bv::kind::Reject, h.session_id, rseq, bv::code_body(code), k.s2c);
    ++counters.rejects;
    ++counters.tx_dgrams;
    counters.tx_bytes += o.bytes.size();
    out_.push_back(std::move(o));
  };
  if (hello->proto != bv::kProto) {
    refuse(bv::reject::Proto);
    return;
  }
  if (hello->client_time_ms < room->second.last_client_ms[slot]) {
    refuse(bv::reject::Stale);
    return;
  }
  // SEC1-12: a time far ahead of the server's clock would lock the seat's real player out (cfg_.hello_future_ms 0 =
  // off, SEC5-REV-1: a LAN host's own clock is often wrong)
  if (cfg_.hello_future_ms > 0 && hello->client_time_ms > wall_ms_now() + cfg_.hello_future_ms) {
    refuse(bv::reject::Stale);
    return;
  }
  const std::optional<uint64_t> old = room->second.sessions[slot];
  if (!old && sessions_.size() >= cfg_.max_sessions) {
    refuse(bv::reject::Full);
    return;
  }
  if (old) {
    ++counters.sessions_replaced;
    drop_session(*old, bv::bye::Replaced);
  }
  Room& r = rooms_[hello->room_id];  // still there: drop_session never removes a room
  r.sessions[slot] = h.session_id;
  r.last_client_ms[slot] = hello->client_time_ms;
  r.talk_us[slot] = 0;
  Session s;
  s.room_id = hello->room_id;
  s.slot = slot;
  s.ip = ip;
  s.port = port;
  s.keys = k;
  s.tx_seq = next_seq_base_;  // SEC-3 (hub.rs next_seq_base)
  next_seq_base_ = (next_seq_base_ + (1u << 20)) & 0x3FFFFFFFu;
  s.rx.commit(h.seq);
  s.last_rx_us = now;
  s.addr_rx_us = now;
  sessions_.emplace(h.session_id, std::move(s));
  ++counters.sessions_created;
  send(h.session_id, bv::kind::Welcome, welcome(hello->room_id));
}

std::vector<uint8_t> VoiceHub::welcome(const std::string& room_id) const {
  auto r = rooms_.find(room_id);
  const uint8_t members = r != rooms_.end() ? members_bitmap(r->second) : 0;
  const uint16_t mk = static_cast<uint16_t>(std::min<uint32_t>(cfg_.member_kbps, 0xFFFF));
  std::vector<uint8_t> b;
  b.push_back(static_cast<uint8_t>(bv::kProto & 0xFF));
  b.push_back(static_cast<uint8_t>(bv::kProto >> 8));
  b.push_back(static_cast<uint8_t>(bv::kFrameMs));
  b.push_back(cfg_.max_speakers);
  b.push_back(static_cast<uint8_t>(mk & 0xFF));
  b.push_back(static_cast<uint8_t>(mk >> 8));
  b.push_back(members);
  b.push_back(0);
  put32(b, cfg_.room_kbps);
  return b;
}

void VoiceHub::on_frame(uint64_t now, uint64_t id, const uint8_t* d, size_t n) {
  const uint8_t* b = body_of(d);
  const size_t bn = body_len(n);
  const auto f = bv::Frame::decode(b, bn);
  if (!f) {
    ++counters.drop_bad;
    return;
  }
  ++counters.frames_in;
  auto sit = sessions_.find(id);
  if (sit == sessions_.end()) return;  // unreachable: on_datagram found it
  Session& s = sit->second;
  // per member: packets and bytes per second (the byte bucket is not touched when the packet bucket refuses)
  if (!bucket_take(&s.pkts, now, std::fmax(cfg_.member_pps / 2.0, 5.0), cfg_.member_pps) ||
      !take_bytes(&s.bytes, now, static_cast<double>(cfg_.member_kbps) * 250.0, static_cast<double>(cfg_.member_kbps) * 125.0,
                  n)) {
    ++counters.drop_member_cap;
    return;
  }
  const std::string room_id = s.room_id;
  const uint8_t slot = s.slot;
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end()) {
    ++counters.drop_unknown;
    return;
  }
  Room& room = rit->second;
  const uint8_t talking_now = talking_bitmap(room, now);
  if ((f->flags & bv::frame_flag::End) != 0) {
    if (room.talk_us[slot] == 0) return;  // nothing was forwarded from this spurt: no END either
    room.talk_us[slot] = 0;
  } else {
    const uint8_t me = static_cast<uint8_t>(1u << slot);
    const int others = popcount8(static_cast<uint8_t>(talking_now & ~me));
    if ((talking_now & me) == 0 && others >= cfg_.max_speakers) {
      ++counters.drop_speaker_cap;
      return;
    }
    room.talk_us[slot] = now;
  }
  std::vector<uint64_t> targets;
  for (int t = 0; t < 8; ++t)
    if (t != slot && room.sessions[t]) targets.push_back(*room.sessions[t]);
  std::vector<uint8_t> fwd;
  fwd.reserve(2 + bn);
  fwd.push_back(slot);
  fwd.push_back(0);
  fwd.insert(fwd.end(), b, b + bn);
  const size_t out_len = bv::kHdrLen + fwd.size() + bv::kTagLen;
  const double rb = static_cast<double>(cfg_.room_kbps) * 250.0, rr = static_cast<double>(cfg_.room_kbps) * 125.0;
  const double gb = static_cast<double>(cfg_.global_kbps) * 250.0, gr = static_cast<double>(cfg_.global_kbps) * 125.0;
  for (uint64_t t : targets) {
    if (!take_bytes(&room.egress, now, rb, rr, out_len)) {
      ++counters.drop_room_cap;
      continue;
    }
    if (!take_bytes(&global_, now, gb, gr, out_len)) {
      ++counters.drop_global_cap;
      continue;
    }
    send(t, bv::kind::FrameFwd, fwd);
    ++counters.frames_fwd;
  }
}

}  // namespace lansrv
