// app20/app/lobby_chan_client.cpp -- SEC-2 (3.5): the app's side of the B2L/3 lobby channel (lobby_chan_client.h).
#include "app/lobby_chan_client.h"
#include "app/master/master_wire.h"   // [3.7 X-MASTER]

#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

#include "app/lobby_pins.h"

namespace blt2::app {

namespace {

using Clock = std::chrono::steady_clock;

int ms_left(Clock::time_point end) {
  const auto d = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
  return d <= 0 ? 0 : static_cast<int>(d);
}

// One connection's reader: exact byte counts before an absolute deadline.
struct Reader {
  net::sock_t s;
  Clock::time_point end;
  std::string buf;
  net::IoErr io;
  bool eof = false;

  bool fill(size_t want) {
    while (buf.size() < want) {
      const int left = ms_left(end);
      if (left <= 0) {
        io.timed_out = true;
        io.os_error = net::err_timed_out();
        return false;
      }
      char tmp[4096];
      const int n = net::recv_some(s, tmp, static_cast<int>(sizeof tmp), left, &io);
      if (n < 0) return false;
      if (n == 0) {
        eof = true;
        return false;
      }
      buf.append(tmp, static_cast<size_t>(n));
    }
    return true;
  }
  std::string take(size_t n) {
    std::string out = buf.substr(0, n);
    buf.erase(0, n);
    return out;
  }
};

enum class Got : uint8_t { Frame, Err, Old, Io, Bad };

Got read_frame(Reader& r, uint8_t* kind, std::string* body, uint8_t* code, std::string* old_line) {
  if (!r.fill(1)) return Got::Io;
  if (r.buf[0] == '{') {   // a 3.1 server's JSON line ("Gecersiz istek."): read it for the detail
    while (r.buf.find('\n') == std::string::npos && r.buf.size() < 4096 && r.fill(r.buf.size() + 1)) {
    }
    const size_t nl = r.buf.find('\n');
    *old_line = r.buf.substr(0, nl == std::string::npos ? r.buf.size() : nl);
    return Got::Old;
  }
  if (!r.fill(lchan::kHdr)) return Got::Io;
  size_t len = 0;
  if (!lchan::parse_header(reinterpret_cast<const uint8_t*>(r.buf.data()), r.buf.size(), kind, &len)) return Got::Bad;
  if (!r.fill(lchan::kHdr + len)) return Got::Io;
  r.take(lchan::kHdr);
  *body = r.take(len);
  if (*kind == lchan::kErr) {
    *code = body->empty() ? 0 : static_cast<uint8_t>((*body)[0]);
    return Got::Err;
  }
  return Got::Frame;
}

std::string err_name(uint8_t code) {
  switch (code) {
    case lchan::kUnknownKey: return "unknown key";
    case lchan::kUnknownSession: return "unknown session";
    case lchan::kBadFrame: return "bad frame";
    case lchan::kAuth: return "authentication failed";
    case lchan::kBusy: return "server busy";
    case lchan::kTooLarge: return "too large";
    default: return "error " + std::to_string(code);
  }
}

}  // namespace

LobbyChannelClient::LobbyChannelClient() {
  for (const char* h : kLobbyPins) {
    lchan::Key32 k;
    if (h && *h && lchan::key_from_hex(h, &k)) pins_.push_back(k);
  }
}

bool LobbyChannelClient::is_lan_address(uint32_t ip) {
  const uint32_t a = ip >> 24, b = (ip >> 16) & 0xff;
  return a == 127 || a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254) ||
         (a == 100 && b >= 64 && b <= 127);
}

void LobbyChannelClient::set_trust_file(const std::string& path) {
  std::lock_guard<std::mutex> l(mu_);
  trust_file_ = path;
  remembered_.clear();
  load_locked();
}

void LobbyChannelClient::set_pins(std::vector<lchan::Key32> pins) {
  std::lock_guard<std::mutex> l(mu_);
  pins_ = std::move(pins);
  for (auto& kv : servers_) kv.second.pin_try = 0;
}

void LobbyChannelClient::set_all_public_for_tests(bool on) {
  std::lock_guard<std::mutex> l(mu_);
  all_public_ = on;
}

void LobbyChannelClient::forget(const std::string& addr) {
  std::lock_guard<std::mutex> l(mu_);
  if (addr.empty()) {   // every first-use key (an address saved again; the app does not resolve names there)
    for (auto it = remembered_.begin(); it != remembered_.end();) {
      if (it->second.trust == Trust::FirstUse) {
        servers_.erase(it->first);
        it = remembered_.erase(it);
      } else {
        ++it;
      }
    }
  } else {
    remembered_.erase(addr);
    servers_.erase(addr);
  }
  save_locked();
}

std::optional<std::pair<LobbyChannelClient::Trust, lchan::Key32>> LobbyChannelClient::trusted(const std::string& addr) const {
  std::lock_guard<std::mutex> l(mu_);
  const auto it = remembered_.find(addr);
  if (it == remembered_.end()) return std::nullopt;
  return std::make_pair(it->second.trust, it->second.key);
}

// "ip:port pin|tofu <64 hex>" per line; anything else is skipped.
void LobbyChannelClient::load_locked() {
  if (trust_file_.empty()) return;
  std::ifstream f(trust_file_, std::ios::binary);
  std::string line;
  while (std::getline(f, line)) {
    std::istringstream ss(line);
    std::string addr, kind, h;
    if (!(ss >> addr >> kind >> h) || addr.empty() || addr[0] == '#') continue;
    Remembered r;
    if (kind == "pin") r.trust = Trust::Pinned;
    else if (kind == "tofu") r.trust = Trust::FirstUse;
    else continue;
    if (!lchan::key_from_hex(h, &r.key)) continue;
    remembered_[addr] = r;
  }
}

void LobbyChannelClient::save_locked() const {
  if (trust_file_.empty()) return;
  std::string out = "# Octoblast: lobby server keys (SEC-2). A line is forgotten when its address is saved again.\n";
  for (const auto& kv : remembered_) {
    out += kv.first + (kv.second.trust == Trust::Pinned ? " pin " : " tofu ") + lchan::hex(kv.second.key.data(), 32) + "\n";
  }
  std::ofstream f(trust_file_, std::ios::binary | std::ios::trunc);
  f << out;
}

LobbyChannelClient::Step LobbyChannelClient::attempt(const net::V4& to, const std::string& json, int timeout_ms, ChanReply* out,
                                                     bool /*last_try*/) {
  const std::string addr = to.str();
  bool lan = is_lan_address(to.ip);
  std::optional<lchan::Key32> key;
  Trust kind = Trust::None;
  bool from_pin = false, need_keyq = false;
  std::optional<lchan::ClientSession> sess;
  {
    std::lock_guard<std::mutex> l(mu_);
    if (all_public_) lan = false;
    PerServer& ps = servers_[addr];
    if (lan) {
      if (ps.run_key) key = ps.run_key;
      else need_keyq = true;
    } else {
      const auto it = remembered_.find(addr);
      const bool was_pinned = it != remembered_.end() && it->second.trust == Trust::Pinned;
      if (it != remembered_.end() && it->second.trust == Trust::FirstUse) {
        key = it->second.key;
        kind = Trust::FirstUse;
      } else if (ps.pin_try < pins_.size()) {
        key = pins_[ps.pin_try];   // a pinned key (the next one after a refusal: rotation)
        from_pin = true;
        kind = was_pinned ? Trust::Pinned : Trust::None;
      } else if (was_pinned) {
        // this address proved a pinned key before: never trust on first use now (the next request tries the pins again)
        ps.pin_try = 0;
        out->fail = ChanFail::Unverified;
        out->detail = "the server at " + addr + " proves none of the pinned keys";
        return Step::Fail;
      } else {
        need_keyq = true;   // trust on first use
      }
    }
    if (key && ps.session && ps.session->server_pub == *key) sess = ps.session;
  }

  out->not_sent = true;
  const auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
  net::IoErr e;
  const net::sock_t s = net::tcp_connect(to, timeout_ms, &e);
  if (s == net::kBadSock) {
    out->fail = ChanFail::Io;
    out->io = e;
    out->detail = "cannot reach lobby " + addr + ": " + net::error_text(e.os_error);
    return Step::Fail;
  }
  struct Closer {
    net::sock_t s;
    ~Closer() { net::close_sock(s); }
  } closer{s};
  Reader rd{s, end, {}, {}, false};
  uint8_t fk = 0, code = 0;
  std::string body, old_line;
  auto io_fail = [&](const char* what) {
    out->fail = ChanFail::Io;
    out->io = rd.io.os_error || rd.io.timed_out ? rd.io : e;
    out->detail = std::string(what) + (rd.eof ? ": closed by the server" : ": " + net::error_text(out->io.os_error));
    return Step::Fail;
  };
  auto old_server = [&]() {
    out->fail = ChanFail::OldServer;
    out->detail = "the server speaks the 3.1 lobby (plaintext): " + old_line;
    return Step::Fail;
  };
  auto send = [&](const std::string& f) { return net::send_all(s, f, std::max(1, ms_left(end)), &e); };

  if (need_keyq) {
    if (!send(lchan::frame(lchan::kKeyq, std::string()))) return io_fail("send failed");
    switch (read_frame(rd, &fk, &body, &code, &old_line)) {
      case Got::Old: return old_server();
      case Got::Io: return io_fail("no answer to KEYQ");
      case Got::Err:
        out->fail = ChanFail::Refused;
        out->detail = "KEYQ refused: " + err_name(code);
        return Step::Fail;
      case Got::Bad: out->fail = ChanFail::BadAnswer; out->detail = "bad frame"; return Step::Fail;
      case Got::Frame: break;
    }
    if (fk != lchan::kKeys || body.size() < 33 || body.size() != size_t(1) + size_t(32) * static_cast<uint8_t>(body[0])) {
      out->fail = ChanFail::BadAnswer;
      out->detail = "bad KEYS frame";
      return Step::Fail;
    }
    lchan::Key32 k;
    std::memcpy(k.data(), body.data() + 1, 32);
    key = k;
  }

  if (!sess) {
    lchan::Key32 eph;
    if (!lchan::random_bytes(eph.data(), eph.size())) {
      out->fail = ChanFail::Refused;
      out->detail = "no OS random source";
      return Step::Fail;
    }
    std::string hs1;
    lchan::ClientHs hs;
    const bool made = lchan::client_hs1(*key, eph, &hs1, &hs);
    lchan::wipe(eph.data(), eph.size());
    bool verified = false;
    if (made) {
      if (!send(lchan::frame(lchan::kHs1, hs1))) return io_fail("send failed");
      const Got g = read_frame(rd, &fk, &body, &code, &old_line);
      if (g == Got::Old) return old_server();
      if (g == Got::Io) return io_fail("no answer to the handshake");
      if (g == Got::Bad) {
        out->fail = ChanFail::BadAnswer;
        out->detail = "bad frame";
        return Step::Fail;
      }
      if (g == Got::Err && code != lchan::kUnknownKey && code != lchan::kAuth) {
        out->fail = code == lchan::kBusy ? ChanFail::Busy : ChanFail::Refused;
        out->detail = "handshake refused: " + err_name(code);
        return Step::Fail;
      }
      lchan::ClientSession cs;
      if (g == Got::Frame && fk == lchan::kHs2 && lchan::client_hs2(hs, body, &cs)) {
        verified = true;
        std::lock_guard<std::mutex> l(mu_);
        PerServer& ps = servers_[addr];
        ps.session = cs;
        if (lan) ps.run_key = *key;
        if (!lan && (from_pin || need_keyq)) {
          remembered_[addr] = Remembered{from_pin ? Trust::Pinned : Trust::FirstUse, *key};
          save_locked();
        }
        sess = cs;
      }
    }
    if (!verified) {
      // the server does not hold this key (ERR unknown key), or could not prove it (a bad HS2)
      std::lock_guard<std::mutex> l(mu_);
      PerServer& ps = servers_[addr];
      ps.session.reset();
      if (lan && !need_keyq) {
        ps.run_key.reset();   // the LAN host made a new key (it restarted): ask for it again
        return Step::Retry;
      }
      if (from_pin) {
        ps.pin_try += 1;   // the next pinned key, then trust on first use (not our server)
        return Step::Retry;
      }
      out->fail = kind == Trust::FirstUse ? ChanFail::KeyChanged : ChanFail::Unverified;
      out->detail = kind == Trust::FirstUse ? "the server at " + addr + " no longer proves the key it showed first (" +
                                                  lchan::fingerprint(*key) + ")"
                                            : "the server at " + addr + " did not prove the key " + lchan::fingerprint(*key);
      return Step::Fail;
    }
  }

  // the request, sealed with the canonical session's next counter (a counter is never used twice: ChaCha20-Poly1305)
  std::string req;
  uint64_t ctr = 0;
  lchan::ClientSession used;
  {
    std::lock_guard<std::mutex> l(mu_);
    PerServer& ps = servers_[addr];
    if (!ps.session || ps.session->sid != sess->sid) return Step::Retry;   // replaced meanwhile: use the current one
    if (!lchan::seal_request(*ps.session, json, &req, &ctr)) {
      if (lchan::kReqPrefix + json.size() + lchan::kTag > lchan::kMaxBody) {
        out->fail = ChanFail::Refused;
        out->detail = "request too large";
        return Step::Fail;
      }
      ps.session.reset();   // the counter limit: a new handshake
      return Step::Retry;
    }
    used = *ps.session;
  }
  out->not_sent = false;
  if (!send(req)) return io_fail("send failed");
  const Got g = read_frame(rd, &fk, &body, &code, &old_line);
  if (g == Got::Old) return old_server();
  if (g == Got::Io) return io_fail("no answer");
  if (g == Got::Bad) {
    out->fail = ChanFail::BadAnswer;
    out->detail = "bad frame";
    return Step::Fail;
  }
  if (g == Got::Err) {
    if (code == lchan::kUnknownSession || code == lchan::kAuth) {   // a restarted server / an expired session: again
      std::lock_guard<std::mutex> l(mu_);
      PerServer& ps = servers_[addr];
      if (ps.session && ps.session->sid == used.sid) ps.session.reset();
      out->not_sent = true;   // the server did not run it
      return Step::Retry;
    }
    out->fail = code == lchan::kBusy ? ChanFail::Busy : ChanFail::Refused;
    out->detail = "request refused: " + err_name(code);
    return Step::Fail;
  }
  std::string plain;
  if (fk != lchan::kResp || !lchan::open_response(used, ctr, body, &plain)) {
    out->fail = ChanFail::Unverified;
    out->detail = "the answer did not verify";
    return Step::Fail;
  }
  out->ok = true;
  out->fail = ChanFail::None;
  out->json = std::move(plain);
  out->sid = used.sid;
  return Step::Done;
}

void LobbyChannelClient::set_password_key(const std::string& addr, std::optional<lchan::Key32> key) {
  std::lock_guard<std::mutex> l(mu_);
  if (key) pw_keys_[addr] = *key;
  else pw_keys_.erase(addr);
}

bool LobbyChannelClient::has_password_key(const std::string& addr) const {
  std::lock_guard<std::mutex> l(mu_);
  return pw_keys_.count(addr) != 0;
}

bool LobbyChannelClient::learn(const std::string& addr, const lchan::Key32& key) {
  net::V4 a;
  const auto c = addr.rfind(':');
  if (c == std::string::npos || !net::parse_ipv4(addr.substr(0, c), a.ip)) return false;
  std::lock_guard<std::mutex> l(mu_);
  if (is_lan_address(a.ip) && !all_public_) return false;
  if (remembered_.count(addr)) return false;
  remembered_[addr] = Remembered{Trust::FirstUse, key};
  save_locked();
  return true;
}

// [3.7 X-MASTER] the request, and on Error SERVER_LOCKED with a known password key the proof on the same session, then the request again
ChanReply LobbyChannelClient::request(const net::V4& to, const std::string& json, int timeout_ms) {
  ChanReply out = request_once(to, json, timeout_ms);
  if (!out.ok || master::error_code(out.json) != master::kCodeLocked) return out;
  std::optional<lchan::Key32> key;
  {
    std::lock_guard<std::mutex> l(mu_);
    const auto it = pw_keys_.find(to.str());
    if (it != pw_keys_.end()) key = it->second;
  }
  if (!key) return out;
  for (int round = 0; round < 2; ++round) {   // a session replaced between the two steps: once more
    const ChanReply n = request_once(to, master::challenge_request(), timeout_ms);
    std::array<uint8_t, 16> nonce{};
    if (!n.ok) return n;
    if (!master::parse_nonce(n.json, &nonce)) return n;   // an older server, a refusal: as it came
    const ChanReply p = request_once(to, master::prove_request(master::proof_of(*key, n.sid, nonce)), timeout_ms);
    if (!p.ok) return p;
    if (!master::is_pw_ok(p.json)) {
      if (p.sid != n.sid && round == 0) continue;
      if (master::error_code(p.json) == master::kCodeWrong) {   // a wrong password is forgotten (no strike on every poll); RATE keeps it
        std::lock_guard<std::mutex> l(mu_);
        pw_keys_.erase(to.str());
      }
      return p;   // SERVER_PASSWORD / SERVER_PASSWORD_RATE: the player reads it
    }
    ChanReply again = request_once(to, json, timeout_ms);
    if (again.ok && master::error_code(again.json) == master::kCodeLocked && round == 0) continue;
    return again;
  }
  return out;
}

ChanReply LobbyChannelClient::request_once(const net::V4& to, const std::string& json, int timeout_ms) {
  ChanReply out;
  for (int i = 0; i < 4; ++i) {
    out = ChanReply{};
    const Step st = attempt(to, json, timeout_ms, &out, i == 3);
    if (st != Step::Retry) return out;
  }
  out.ok = false;
  out.fail = ChanFail::Unverified;
  out.detail = "the server's key could not be agreed on";
  return out;
}

LobbyChannelClient& lobby_channel() {
  static LobbyChannelClient c;
  return c;
}

void lobby_trust_set_file(const std::string& path) { lobby_channel().set_trust_file(path); }
void lobby_trust_forget(const std::string& addr) { lobby_channel().forget(addr); }

}  // namespace blt2::app
