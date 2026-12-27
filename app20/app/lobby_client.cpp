// app20/app/lobby_client.cpp -- lobby requests, the lobby session service, the internet poller (owner: track C).
//
// Ported from launcher/src/net.rs (lobby_request, classify_io, resolve_v4) and the session part of main.rs
// Ctl (host_room_at, join_room, install_session, session_worker, handle_room_state, start_game,
// send_slot_request, leave, spawn_inet_poller). Timeouts and retry rules are unchanged: 3 s connect / write /
// read, retries only while the request was never sent (250 ms * attempt apart), PollRoom every 1.2 s or on a
// poke, a session given up after 8 failed polls.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <map>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/lobby_chan_client.h"
#include "app/net_sock.h"
#include "app/stats/stats_wire.h"   // [3.7 W-LIDER]

namespace blt2::app {

// ═══════════════════════════════════════ error classification ═══════════════════════════════════════

NetHint classify_io(int e, bool timed_out) {
  switch (e) {
    // EPERM (all unixes), EHOSTUNREACH (macOS 65, Linux 113, WSA 10065), ENETUNREACH (macOS 51, Linux 101, WSA 10051)
    case 1: case 65: case 113: case 10065: case 51: case 101: case 10051: return NetHint::LocalNetwork;
    // ECONNREFUSED (macOS 61, Linux 111, WSA 10061)
    case 61: case 111: case 10061: return NetHint::Refused;
    default: break;
  }
  // io::ErrorKind fallbacks: PermissionDenied, ConnectionRefused, TimedOut | WouldBlock
  if (e == EACCES || e == 10013 /* WSAEACCES */) return NetHint::LocalNetwork;
  if (e == ECONNREFUSED) return NetHint::Refused;
  if (timed_out || e == ETIMEDOUT || e == EAGAIN || e == EWOULDBLOCK || e == 10060 /* WSAETIMEDOUT */ ||
      e == 10035 /* WSAEWOULDBLOCK */) {
    return NetHint::Timeout;
  }
  return NetHint::None;
}

bool transient_recv_error(int e, bool timed_out) {
  // WouldBlock | TimedOut | ConnectionReset | ConnectionRefused
  return timed_out || e == EAGAIN || e == EWOULDBLOCK || e == ETIMEDOUT || e == ECONNRESET || e == ECONNREFUSED ||
         e == 10035 || e == 10060 || e == 10054 /* WSAECONNRESET */ || e == 10061;
}

// ═══════════════════════════════════════ addresses ═══════════════════════════════════════

namespace {

bool split_host_port(const std::string& with_port, std::string& host, int& port) {
  const auto c = with_port.rfind(':');
  if (c == std::string::npos) return false;
  host = with_port.substr(0, c);
  const std::string p = with_port.substr(c + 1);
  if (p.empty() || p.size() > 5) return false;
  long v = 0;
  for (char ch : p) {
    if (ch < '0' || ch > '9') return false;
    v = v * 10 + (ch - '0');
  }
  if (v > 65535) return false;
  port = static_cast<int>(v);
  return true;
}

std::string trim_ws(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r')) --b;
  return s.substr(a, b - a);
}

}  // namespace

bool resolve_v4(const std::string& addr, int default_port, std::string* host_port, std::string* err) {
  const std::string raw = trim_ws(addr);
  const std::string with_port = raw.find(':') != std::string::npos ? raw : raw + ":" + std::to_string(default_port);
  std::string host;
  int port = 0;
  if (!split_host_port(with_port, host, port) || host.empty()) {
    if (err) *err = "Adres cozumlenemedi / cannot resolve '" + with_port + "': invalid socket address";
    return false;
  }
  uint32_t ip = 0;
  std::string why;
  if (!net::resolve_host_v4(host, ip, &why)) {
    if (err) {
      *err = why == "no IPv4 address" ? "IPv4 adresi yok / no IPv4 address for '" + with_port + "'"
                                      : "Adres cozumlenemedi / cannot resolve '" + with_port + "': " + why;
    }
    return false;
  }
  net::V4 v;
  v.ip = ip;
  v.port = static_cast<uint16_t>(port);
  if (host_port) *host_port = v.str();
  return true;
}

std::string relay_from_lobby(const std::string& lobby_addr, const std::string& local_ip, int port) {
  const std::string raw = trim_ws(lobby_addr);
  std::string host = raw;
  int p = port;
  const auto c = raw.rfind(':');
  if (c != std::string::npos) {
    host = raw.substr(0, c);
    int parsed = 0;
    std::string h2;
    p = split_host_port(raw, h2, parsed) ? parsed : port;
  }
  if (host == local_ip || host == "localhost" || host.compare(0, 4, "127.") == 0) host = "127.0.0.1";
  return host + ":" + std::to_string(p);
}

// [SEC-4 SEC1-11] true when two "host[:port]" addresses name the same host (this machine's names count as one)
static bool same_host(const std::string& a, const std::string& b, const std::string& local_ip) {
  auto host_of = [&](const std::string& addr) {
    const std::string raw = trim_ws(addr);
    std::string host = raw;
    int port = 0;
    std::string h2;
    if (raw.rfind(':') != std::string::npos && split_host_port(raw, h2, port)) host = h2;
    if (host == local_ip || host == "localhost" || host.compare(0, 4, "127.") == 0) host = "127.0.0.1";
    return host;
  };
  const std::string ha = host_of(a);
  return !ha.empty() && ha == host_of(b);
}

// ═══════════════════════════════ [v3 T2] the LAN re-home order (ruling 69 F2 S6) ═══════════════════════════════

namespace {

// an address of this machine counts as its LAN address, so every app of the room names one server the same way
std::string canon_host(const std::string& host, const std::string& local_ip) {
  if (host.empty() || host == "localhost" || host.compare(0, 4, "127.") == 0) return local_ip;
  return host;
}

std::string canon_endpoint(const std::string& addr, const std::string& local_ip, int default_port) {
  std::string host;
  int port = default_port;
  if (!split_host_port(trim_ws(addr), host, port)) {
    host = trim_ws(addr);
    port = default_port;
  }
  return canon_host(host, local_ip) + ":" + std::to_string(port);
}

}  // namespace

std::vector<RehomeCandidate> rehome_candidates(const RoomDetail& room, const std::string& lost_server, const std::string& local_ip,
                                               int default_port) {
  const std::string lost = canon_endpoint(lost_server, local_ip, default_port);
  std::vector<RehomeCandidate> out;
  for (const LobbyPlayer& p : room.players) {
    if (p.owner_slot || !p.caps || !p.caps->lan_server || !p.caps->hostmig) continue;
    const int port = p.caps->lan_port.value_or(default_port);
    const std::string host = canon_host(p.ip, local_ip);
    RehomeCandidate c;
    c.slot = p.slot;
    c.name = p.name;
    c.endpoint = host + ":" + std::to_string(port);
    if (c.endpoint == lost) continue;
    c.addr = (host == local_ip ? std::string("127.0.0.1") : host) + ":" + std::to_string(port);
    out.push_back(std::move(c));
  }
  std::sort(out.begin(), out.end(), [](const RehomeCandidate& a, const RehomeCandidate& b) { return a.slot < b.slot; });
  return out;
}

std::string rehome_tag(const std::string& room_id, const std::string& lost_server, const std::string& local_ip) {
  return room_id + "@" + canon_endpoint(lost_server, local_ip, kDefaultLobbyPort);
}

// ═══════════════════════════════════════ one request ═══════════════════════════════════════

namespace {

class TcpLobbyClient final : public LobbyClient {
 public:
  LobbyResult request(const std::string& addr, int default_port, const ClientRequest& req, int retries) override {
    return request_timeout(addr, default_port, req, retries, kRequestTimeoutMs);
  }
  LobbyResult request_timeout(const std::string& addr, int default_port, const ClientRequest& req, int retries,
                              int timeout_ms) override {
    if (timeout_ms <= 0) timeout_ms = kRequestTimeoutMs;
    LobbyResult out;
    std::string resolved, why;
    if (!resolve_v4(addr, default_port, &resolved, &why)) {
      out.error.message = why;
      out.error.hint = NetHint::None;
      out.error.not_sent = true;
      return out;
    }
    net::V4 to;
    std::string host;
    int port = 0;
    split_host_port(resolved, host, port);
    net::parse_ipv4(host, to.ip);
    to.port = static_cast<uint16_t>(port);
    for (int attempt = 0;; ) {
      out = once(to, req, timeout_ms);
      if (out.ok || !out.error.not_sent || attempt >= retries) return out;
      ++attempt;
      std::this_thread::sleep_for(std::chrono::milliseconds(250 * attempt));
    }
  }

 private:
  // [SEC-2] one request through the B2L/3 channel (app/lobby_chan_client.h): the same JSON texts, sealed; no plaintext
  // fallback. A channel refusal the player must read becomes an Error answer whose text problem_from_lobby_message maps
  // to its card (kChanMsg*); a 3.1 server's room list becomes one "Farklı sürüm" row.
  static LobbyResult once(const net::V4& to, const ClientRequest& req, int timeout_ms) {
    LobbyResult out;
    const ChanReply c = lobby_channel().request(to, to_json_line(req), timeout_ms);
    if (c.ok) {
      std::string why;
      if (!parse_response(trim_ws(c.json), out.response, &why)) {
        out.error.message = "Yanit okunamadi / bad answer: " + why;
        out.error.hint = NetHint::None;
        out.error.not_sent = false;
        return out;
      }
      out.ok = true;
      return out;
    }
    auto refusal = [&](const char* msg) {
      out.ok = true;
      out.response = ServerResponse{};
      out.response.kind = ServerResponse::Kind::Error;
      out.response.message = msg;
      return out;
    };
    switch (c.fail) {
      case ChanFail::OldServer:
        if (req.kind == ClientRequest::Kind::ListRooms) {   // the list shows the server as one row of another version
          out.ok = true;
          out.response = ServerResponse{};
          out.response.kind = ServerResponse::Kind::RoomList;
          RoomSummary row;
          row.room_id = kChanOldServerRoomId;
          row.room_name = kChanOldServerRoom;
          row.host_name = "Sunucu";
          row.net_proto = 1;
          out.response.rooms.push_back(row);
          return out;
        }
        return refusal(kChanMsgOldServer);
      case ChanFail::KeyChanged: return refusal(kChanMsgKeyChanged);
      case ChanFail::Unverified: return refusal(kChanMsgUnverified);
      case ChanFail::Busy: return refusal("Sunucu dolu.");
      case ChanFail::Io:
        if (c.not_sent && c.io.os_error != 0 && c.detail.compare(0, 12, "cannot reach") == 0) {
          out.error.message = "Lobi sunucusuna baglanilamadi / cannot reach lobby " + to.str() + ": " + net::error_text(c.io.os_error);
        } else {
          out.error.message = "Sunucu yanit vermedi / no answer: " + c.detail;
        }
        out.error.hint = classify_io(c.io.os_error, c.io.timed_out);
        out.error.not_sent = c.not_sent;
        return out;
      default:
        out.error.message = "Lobi kanali / lobby channel: " + c.detail;
        out.error.hint = NetHint::None;
        out.error.not_sent = c.not_sent;
        return out;
    }
  }
};

}  // namespace

std::unique_ptr<LobbyClient> make_tcp_lobby_client() {
  net::init();
  return std::make_unique<TcpLobbyClient>();
}

// ═══════════════════════════════════════ the lobby session service ═══════════════════════════════════════

namespace {

// [v3 r-host] the app version (AppConfig::version); the relay and the lobby ignore it (CreateRoom/JoinRoom `..`)
std::string client_build() { return kV3Setup ? "u3-app-3.7" : "u3-app-2.2.0"; }

bool host_is_loopback(const std::string& addr) {
  const auto c = addr.rfind(':');
  const std::string host = c == std::string::npos ? addr : addr.substr(0, c);
  return host == "localhost" || host.compare(0, 4, "127.") == 0;
}

class LobbyServiceImpl final : public LobbyService {
 public:
  LobbyServiceImpl(LobbyClient& client, const PlatformServices& platform) : client_(client), platform_(platform) {}

  ~LobbyServiceImpl() override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      stopping_ = true;
      ++gen_;
    }
    cv_.notify_all();
    jobs_.join_all();
    join_workers();
  }

  void create_room(const std::string& server_addr, const std::string& room_name, const std::string& player_name) override {
    if (in_session()) return;
    const std::string local_ip = platform_.local_ip();
    const std::optional<SeatCaps> caps = caps_copy();
    const std::optional<int> l_max = l_max_copy();   // [v3.1 LCAP]
    const std::optional<std::string> watch = watch_copy();   // [SEY-8]
    const bool want_private = private_.load();   // [SEC-8]
    jobs_.run("host", [this, server_addr, room_name, player_name, local_ip, caps, l_max, watch, want_private]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::CreateRoom;
      req.room_name = room_name;
      req.player_name = player_name;
      // LAN: the room lives on this machine's own server; the lobby learns our LAN address from the override.
      // Internet: no override (the server sees the public source address).
      if (host_is_loopback(server_addr) && !local_ip.empty()) req.client_ip_override = local_ip;
      req.client_build = client_build();
      req.net_proto = kNetProto;
      req.caps = caps;   // [v3 T2] absent unless set_caps gave some (the T1 line)
      req.l_max = l_max;   // [v3.1 LCAP] absent unless set_l_max gave one
      req.watch = watch;   // [SEY-8] absent unless set_spect gave one
      req.take = take_.load();   // [BOT-1] absent unless set_take(true)
      req.sim = sim_copy();   // [REPLAY-SIMID] absent unless set_sim gave one
      req.private_room = want_private;   // [SEC-8] absent unless the host asked for a private room
      req.speed = speed_copy();   // [HIZ-KAPI] absent unless set_speed gave one
      req.cush = cush_copy();   // [3.6 C-PAY-ODA] absent unless set_cush gave one
      req.turbo = turbo_copy();   // [3.6 TURBO-BOMBA] absent unless set_turbo gave one
      stats_fill(req);   // [3.7 W-LIDER] absent unless set_stats gave a key
      const LobbyResult r = client_.request(server_addr, kDefaultLobbyPort, req, 2);
      finish_join("host", server_addr, r, "CreateRoom", want_private);
    });
  }

  // [v3 T2] the LAN re-home successor's CreateRoom, tagged with the lost room (job "host", as create_room)
  void create_room_rehome(const std::string& server_addr, const std::string& room_name, const std::string& player_name,
                          const std::string& rehome_of) override {
    if (in_session()) return;
    const std::string local_ip = platform_.local_ip();
    const std::optional<SeatCaps> caps = caps_copy();
    const std::optional<int> l_max = l_max_copy();   // [v3.1 LCAP]
    const std::optional<std::string> watch = watch_copy();   // [SEY-8]
    jobs_.run("host", [this, server_addr, room_name, player_name, local_ip, caps, rehome_of, l_max, watch]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::CreateRoom;
      req.room_name = room_name;
      req.player_name = player_name;
      if (host_is_loopback(server_addr) && !local_ip.empty()) req.client_ip_override = local_ip;
      req.client_build = client_build();
      req.net_proto = kNetProto;
      req.caps = caps;
      if (!rehome_of.empty()) req.rehome_of = rehome_of;
      req.l_max = l_max;   // [v3.1 LCAP]
      req.watch = watch;   // [SEY-8]
      req.take = take_.load();   // [BOT-1]
      req.sim = sim_copy();   // [REPLAY-SIMID] absent unless set_sim gave one
      req.cush = cush_copy();   // [3.6 C-PAY-ODA] the lost room's choice (the app sets it before the re-home)
      req.turbo = turbo_copy();   // [3.6 TURBO-BOMBA] the lost room's turbo (the app sets it before the re-home)
      const LobbyResult r = client_.request(server_addr, kDefaultLobbyPort, req, 2);
      finish_join("host", server_addr, r, "CreateRoom");
    });
  }

  void join_room(const std::string& server_addr, const std::string& room_id, const std::string& player_name) override {
    if (in_session()) return;
    const std::string local_ip = platform_.local_ip();
    const std::optional<SeatCaps> caps = caps_copy();
    const std::optional<std::string> watch = watch_copy();   // [SEY-8]
    const std::optional<std::string> code = take_join_code();   // [SEC-8] consumed by this join
    jobs_.run("join", [this, server_addr, room_id, player_name, local_ip, caps, watch, code]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::JoinRoom;
      req.room_id = room_id;
      req.player_name = player_name;
      if (!local_ip.empty()) req.client_ip_override = local_ip;
      req.client_build = client_build();
      req.net_proto = kNetProto;
      req.caps = caps;   // [v3 T2]
      req.watch = watch;   // [SEY-8]
      req.take = take_.load();   // [BOT-1]
      req.sim = sim_copy();   // [REPLAY-SIMID] absent unless set_sim gave one
      req.join_code = code;   // [SEC-8] absent unless the player typed one
      req.speed = speed_copy();   // [HIZ-KAPI] absent unless set_speed gave one
      stats_fill(req);   // [3.7 W-LIDER] absent unless set_stats gave a key
      const LobbyResult r = client_.request(server_addr, kDefaultLobbyPort, req, 2);
      finish_join("join", server_addr, r, "JoinRoom");
    });
  }

  void leave(bool sync) override {
    std::optional<Session> s;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!session_) return;
      s = std::move(session_);
      session_.reset();
      ++gen_;
    }
    cv_.notify_all();
    ClientRequest req;
    req.kind = ClientRequest::Kind::LeaveRoom;
    req.room_id = s->room_id;
    req.slot = s->slot;
    req.player_token = s->token;
    const std::string addr = s->server_addr;
    if (sync) {
      (void)client_.request(addr, kDefaultLobbyPort, req, 0);
    } else {
      jobs_.run("", [this, addr, req]() { (void)client_.request(addr, kDefaultLobbyPort, req, 1); });
    }
  }

  void set_ready(bool ready) override {
    slot_request("ready", [ready](ClientRequest& r) {
      r.kind = ClientRequest::Kind::SetReady;
      r.ready = ready;
    });
  }

  void send_chat(const std::string& message) override {
    slot_request("chat", [message](ClientRequest& r) {
      r.kind = ClientRequest::Kind::SendChat;
      r.message = message;
    });
  }

  void start_game() override {
    std::optional<Session> s = session_copy();
    if (!s) return;
    const uint64_t gen = current_gen();
    const std::optional<std::string> engine = engine_copy();   // [SEY-8]
    jobs_.run("start", [this, s, gen, engine]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::StartGame;
      req.room_id = s->room_id;
      req.slot = s->slot;
      req.player_token = s->token;
      req.engine = engine;   // [SEY-8] absent unless set_spect gave one
      const LobbyResult r = client_.request(s->server_addr, kDefaultLobbyPort, req, 1);
      std::lock_guard<std::mutex> lock(mu_);
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomState) {
        if (gen == gen_ && session_) handle_room_state_locked(r.response.room, r.response.launch);
      } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
        push_failed_locked("start", problem_from_lobby_message(r.response.message), r.response.message, s->server_addr);
      } else if (!r.ok) {
        LobbyEvent ev = failed_event("start", r.error.hint == NetHint::LocalNetwork ? ProblemCode::LocalNetwork : ProblemCode::Other,
                                     r.error.message, s->server_addr);
        ev.net_error = true;
        ev.hint = r.error.hint;
        events_.push_back(std::move(ev));
      }
    });
  }

  // [task G] V22: the device's local players (job "party"); the answer is the room state or the server's refusal.
  void set_local_players(const std::vector<LocalPlayerSpec>& players) override {
    std::optional<Session> s = session_copy();
    if (!s) return;
    const uint64_t gen = current_gen();
    std::vector<LocalPlayerSpec> list = players;
    for (size_t i = 0; i < list.size(); ++i) {
      // [3.7 M-PARTI2 S2-2] an unnamed guest (name "") keeps its game name "" too: the server names both after the seat
      if (list[i].game_name.empty() && !list[i].name.empty()) list[i].game_name = runner_name(list[i].name, s->slot + 1 + static_cast<int>(i));
    }
    jobs_.run("party", [this, s, gen, list]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::SetLocalPlayers;
      req.room_id = s->room_id;
      req.slot = s->slot;
      req.player_token = s->token;
      req.players = list;
      const LobbyResult r = client_.request(s->server_addr, kDefaultLobbyPort, req, 1);
      std::lock_guard<std::mutex> lock(mu_);
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomState) {
        if (gen == gen_ && session_) handle_room_state_locked(r.response.room, r.response.launch);
      } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
        push_failed_locked("party", problem_from_lobby_message(r.response.message), r.response.message, s->server_addr);
      } else if (!r.ok) {
        LobbyEvent ev = failed_event("party", ProblemCode::Other, "[lobby] party failed: " + r.error.message, s->server_addr);
        ev.net_error = true;
        ev.hint = r.error.hint;
        events_.push_back(std::move(ev));
      } else {
        push_failed_locked("party", ProblemCode::Other, "unexpected answer to SetLocalPlayers", s->server_addr);
      }
    });
  }

  void set_caps(const std::optional<SeatCaps>& caps) override {   // [v3 T2]
    std::lock_guard<std::mutex> lock(mu_);
    caps_ = caps;
  }

  void set_spect(const std::optional<std::string>& watch, const std::optional<std::string>& engine) override {   // [SEY-8]
    std::lock_guard<std::mutex> lock(mu_);
    watch_ = watch;
    engine_ = engine;
  }

  void set_take(bool take) override { take_.store(take); }   // [BOT-1]
  // [3.5 SEC-8] private rooms and the host kick
  void set_room_private(bool on) override { private_.store(on); }
  void set_join_code(const std::optional<std::string>& code) override {
    std::lock_guard<std::mutex> lock(mu_);
    join_code_ = code;
  }
  std::optional<std::string> take_join_code() {
    std::lock_guard<std::mutex> lock(mu_);
    std::optional<std::string> c = std::move(join_code_);
    join_code_.reset();
    return c;
  }
  void kick_seat(int slot) override {
    if (slot < 0 || slot > 7) return;
    slot_request("kick", [slot](ClientRequest& r) {
      r.kind = ClientRequest::Kind::KickPlayer;
      r.kick_target = slot;
    });
  }
  // [3.5 ODA-YETKI] the owner closes the room: the session ends here at once (as leave(false)); CloseRoom goes out, and when the server
  // refuses it (not the owner any more, a race with host migration) a LeaveRoom with the same token follows, so this seat never stays
  void close_room() override {
    std::optional<Session> s;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!session_ || !session_->room.owner_ops) return;
      s = std::move(session_);
      session_.reset();
      ++gen_;
    }
    cv_.notify_all();
    ClientRequest req;
    req.kind = ClientRequest::Kind::CloseRoom;
    req.room_id = s->room_id;
    req.slot = s->slot;
    req.player_token = s->token;
    const std::string addr = s->server_addr;
    jobs_.run("close", [this, addr, req]() {
      const LobbyResult r = client_.request(addr, kDefaultLobbyPort, req, 1);
      if (r.ok && r.response.kind == ServerResponse::Kind::LeftRoom) return;
      ClientRequest lv = req;
      lv.kind = ClientRequest::Kind::LeaveRoom;
      (void)client_.request(addr, kDefaultLobbyPort, lv, 1);
    });
  }
  // [3.5 ODA-YETKI] the owner hands the room to `slot` (only to a room whose state carries owner_ops)
  void transfer_host(int slot) override {
    std::optional<Session> s = session_copy();
    if (!s || !s->room.owner_ops || slot < 0 || slot > 7) return;
    const uint64_t gen = current_gen();
    jobs_.run("transfer", [this, s, gen, slot]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::TransferHost;
      req.room_id = s->room_id;
      req.slot = s->slot;
      req.player_token = s->token;
      req.kick_target = slot;
      const LobbyResult r = client_.request(s->server_addr, kDefaultLobbyPort, req, 1);
      std::lock_guard<std::mutex> lock(mu_);
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomState) {
        if (gen == gen_ && session_) handle_room_state_locked(r.response.room, r.response.launch);
      } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
        push_failed_locked("transfer", ProblemCode::Other, r.response.message, s->server_addr);
      } else if (!r.ok) {
        LobbyEvent ev = failed_event("transfer", ProblemCode::Other, "[lobby] transfer failed: " + r.error.message, s->server_addr);
        ev.net_error = true;
        ev.hint = r.error.hint;
        events_.push_back(std::move(ev));
      }
      poke_ = true;
      cv_.notify_all();
    });
  }
  void set_sim(const std::optional<std::string>& sim) override {   // [REPLAY-SIMID]
    std::lock_guard<std::mutex> lock(mu_);
    sim_ = sim;
  }
  void set_speed(const std::optional<bool>& speed) override {   // [HIZ-KAPI]
    std::lock_guard<std::mutex> lock(mu_);
    speed_ = speed;
  }
  std::optional<bool> speed_copy() const {   // [HIZ-KAPI]
    std::lock_guard<std::mutex> lock(mu_);
    return speed_;
  }
  // [3.7 W-LIDER] the statistics fields of CreateRoom / JoinRoom (nothing without a key: an older line, a LAN server)
  void set_stats(const std::optional<std::string>& dev, const std::string& label, bool on) override {
    std::lock_guard<std::mutex> lock(mu_);
    stats_dev_ = dev && lider::key_valid(*dev) ? dev : std::nullopt;
    stats_label_ = label;
    stats_on_ = on;
  }
  void stats_fill(ClientRequest& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!stats_dev_) return;
    req.stats_dev = stats_dev_;
    if (!stats_label_.empty()) req.stats_label = stats_label_;
    req.stats_on = stats_on_;
  }
  // [3.7 W-LIDER] StatsReport for this device's own seat; only to a room whose state carries `stats`. The answer is the room state; a
  // refusal is not the player's problem (the game is just not counted), so it shows nothing.
  void send_stats(const std::string& result_text, bool on) override {
    std::optional<Session> s = session_copy();
    if (!s || !s->room.stats) return;
    lider::Card res;
    if (!lider::parse_card(result_text, &res)) return;
    const std::string line = lider::report_request(s->room_id, s->slot, s->token, on, res);
    if (line.empty()) return;
    const uint64_t gen = current_gen();
    jobs_.run("stats#" + std::to_string(++stats_seq_), [this, s, gen, line]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::Stats;
      req.log_line = line;
      const LobbyResult r = client_.request(s->server_addr, kDefaultLobbyPort, req, 1);
      std::lock_guard<std::mutex> lock(mu_);
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomState && gen == gen_ && session_)
        handle_room_state_locked(r.response.room, r.response.launch);
      poke_ = true;
      cv_.notify_all();
    });
  }
  void set_com(const std::optional<int>& com) override {   // [BOT-1]
    std::lock_guard<std::mutex> lock(mu_);
    com_ = com;
  }
  std::optional<int> com_copy() const {   // [BOT-1]
    std::lock_guard<std::mutex> lock(mu_);
    return com_;
  }
  void set_free(const std::optional<int>& free) override {   // [GEC-1]
    std::lock_guard<std::mutex> lock(mu_);
    free_ = free;
  }
  std::optional<int> free_copy() const {   // [GEC-1]
    std::lock_guard<std::mutex> lock(mu_);
    return free_;
  }

  void set_l_max(const std::optional<int>& l) override {   // [v3.1 LCAP]
    std::lock_guard<std::mutex> lock(mu_);
    l_max_ = l;
  }

  // [v3.1 LCAP] SetRoomOptions (job "options"): only to a room whose state carries lcap (a server with the feature); the
  // answer is the room state or the server's refusal (said as a Failed event)
  void set_room_l_max(int l) override { room_options("options", l, std::nullopt, std::nullopt); }
  // [3.6 C-PAY-ODA] the room's "Yetişme payı" (SetRoomOptions `cush` alone; job "cush", so a quick change of the ceiling and of
  // the choice never drop each other): 0 | 1 | 2 | 4, anything else = "Oyuncu" (kCushPlayerWire)
  void set_room_cush(int c) override {
    room_options("cush", std::nullopt, room_cush_choice(c) == kRoomCushPlayer ? kCushPlayerWire : room_cush_choice(c), std::nullopt);
  }
  // [3.6 TURBO-BOMBA] the room's turbo bomb key (SetRoomOptions `turbo` alone; its own job "turbo", like "cush"): 1..4 = on, else off (0)
  void set_room_turbo(int t) override { room_options("turbo", std::nullopt, std::nullopt, turbo_choice(t)); }
  void set_turbo(const std::optional<int>& t) override {   // [3.6 TURBO-BOMBA]
    std::lock_guard<std::mutex> lock(mu_);
    turbo_ = t;
  }
  void set_cush(const std::optional<int>& c) override {   // [3.6 C-PAY-ODA]
    std::lock_guard<std::mutex> lock(mu_);
    cush_ = c;
  }
  void room_options(const char* tag, std::optional<int> l, std::optional<int> cush, std::optional<int> turbo) {
    std::optional<Session> s = session_copy();
    if (!s || !s->room.lcap) return;
    const uint64_t gen = current_gen();
    jobs_.run(tag, [this, s, gen, l, cush, turbo]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::SetRoomOptions;
      req.room_id = s->room_id;
      req.slot = s->slot;
      req.player_token = s->token;
      req.l_max = l;
      req.cush = cush;   // [3.6 C-PAY-ODA] absent: the 3.1 line
      req.turbo = turbo;   // [3.6 TURBO-BOMBA] absent: the line before
      const LobbyResult r = client_.request(s->server_addr, kDefaultLobbyPort, req, 1);
      std::lock_guard<std::mutex> lock(mu_);
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomState) {
        if (gen == gen_ && session_) handle_room_state_locked(r.response.room, r.response.launch);
      } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
        push_failed_locked("options", ProblemCode::Other, r.response.message, s->server_addr);
      } else if (!r.ok) {
        LobbyEvent ev = failed_event("options", ProblemCode::Other, "[lobby] options failed: " + r.error.message, s->server_addr);
        ev.net_error = true;
        ev.hint = r.error.hint;
        events_.push_back(std::move(ev));
      }
      poke_ = true;
      cv_.notify_all();
    });
  }

  // [v3.1 B13] SetBet: only to a room whose state carries bets (a server that takes them). Picks are coalesced: the newest
  // one waits in `pending_bet_` while a request is on its way and goes next (a quick change of mind is never dropped, unlike
  // a same-tag job); the answer is the room state (the new list of picks) or the server's refusal (a Failed event, "bet").
  // [v3.1 BAHIS2] one waiting pick per bettor (the owner and each party guest of the device): a guest's pick never replaces
  // the owner's, and each bettor's newest still wins.
  void set_bet(const std::optional<int>& pick, int pts, uint32_t rnd, int bettor_slot = -1, int alive_mask = -1, uint32_t at = 0) override {
    std::optional<Session> s = session_copy();
    if (!s || !s->room.bets) return;
    const uint64_t gen = current_gen();
    {
      std::lock_guard<std::mutex> lock(mu_);
      pending_bets_[bettor_slot] = PendingBet{pick, pts, rnd, alive_mask, at};
      if (bet_loop_) return;   // the running loop sends it next
      bet_loop_ = true;
    }
    jobs_.run("bet#" + std::to_string(++bet_seq_), [this, s, gen]() {
      for (;;) {
        PendingBet b;
        int bettor = -1;
        {
          std::lock_guard<std::mutex> lock(mu_);
          if (pending_bets_.empty()) {
            bet_loop_ = false;
            return;
          }
          const auto first = pending_bets_.begin();
          bettor = first->first;
          b = first->second;
          pending_bets_.erase(first);
        }
        ClientRequest req;
        req.kind = ClientRequest::Kind::SetBet;
        req.room_id = s->room_id;
        req.slot = bettor >= 0 ? bettor : s->slot;   // a guest's own seat (the owner's token is the credential)
        req.player_token = s->token;
        req.bet_pick = b.pick;
        req.bet_pts = b.pts;
        req.bet_rnd = b.rnd;
        if (b.alive >= 0) req.bet_alive = b.alive;   // [BAHIS2]
        if (b.at != 0) req.bet_at = b.at;           // [3.6 D-KAHIN]
        const LobbyResult r = client_.request(s->server_addr, kDefaultLobbyPort, req, 1);
        std::lock_guard<std::mutex> lock(mu_);
        if (r.ok && r.response.kind == ServerResponse::Kind::RoomState) {
          if (gen == gen_ && session_) handle_room_state_locked(r.response.room, r.response.launch);
        } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
          push_failed_locked("bet", ProblemCode::Other, r.response.message, s->server_addr);
        } else if (!r.ok) {
          LobbyEvent ev = failed_event("bet", ProblemCode::Other, "[lobby] bet failed: " + r.error.message, s->server_addr);
          ev.net_error = true;
          ev.hint = r.error.hint;
          events_.push_back(std::move(ev));
        }
        poke_ = true;
        cv_.notify_all();
        if (gen != gen_ || !session_) {   // the room is gone: drop what is left
          pending_bets_.clear();
          bet_loop_ = false;
          return;
        }
      }
    });
  }

  void set_server_lost_rule(int failed_polls, int poll_timeout_ms) override {   // [v3 T2]
    std::lock_guard<std::mutex> lock(mu_);
    lost_after_ = std::max(0, failed_polls);
    poll_timeout_ms_ = std::max(0, poll_timeout_ms);
  }

  void poke() override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      poke_ = true;
    }
    cv_.notify_all();
  }

  bool busy(const std::string& job) const override { return jobs_.busy(job); }

  std::optional<LobbySnapshot> snapshot() const override {
    std::lock_guard<std::mutex> lock(mu_);
    if (!session_) return std::nullopt;
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = session_->server_addr;
    s.room_id = session_->room_id;
    s.slot = session_->slot;
    s.token = session_->token;
    s.room = session_->room;
    s.voice_key = session_->voice_key;
    s.poll_failures = session_->poll_failures;
    s.launched = session_->has_auto_launched;
    return s;
  }

  std::vector<LobbyEvent> take_events() override {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<LobbyEvent> out;
    out.swap(events_);
    return out;
  }

 private:
  struct Session {
    std::string server_addr, room_id;
    int slot = 0;
    std::optional<std::string> token;
    RoomDetail room;
    std::optional<std::string> voice_key;   // [SEC-3] LobbySnapshot::voice_key
    bool has_auto_launched = false;
    std::optional<std::string> launched_ticket;
    int poll_failures = 0;
    int launches = 0;
    double last_launch_s = -1e9;   // [SEC-4 SEC1-11] when the last auto-launch happened (mono_s)
    std::vector<float> ping_ms;   // [v3.1 B10] the last few polls' round trips (half a request's duration, as InternetPoller)
  };

  bool in_session() const {
    std::lock_guard<std::mutex> lock(mu_);
    return session_.has_value();
  }
  std::optional<SeatCaps> caps_copy() const {
    std::lock_guard<std::mutex> lock(mu_);
    return caps_;
  }
  std::optional<std::string> sim_copy() const {   // [REPLAY-SIMID]
    std::lock_guard<std::mutex> lock(mu_);
    return sim_;
  }
  std::optional<std::string> watch_copy() const {   // [SEY-8]
    std::lock_guard<std::mutex> lock(mu_);
    return watch_;
  }
  std::optional<std::string> engine_copy() const {   // [SEY-8]
    std::lock_guard<std::mutex> lock(mu_);
    return engine_;
  }
  std::optional<int> l_max_copy() const {   // [v3.1 LCAP]
    std::lock_guard<std::mutex> lock(mu_);
    return l_max_;
  }
  std::optional<int> cush_copy() const {   // [3.6 C-PAY-ODA]
    std::lock_guard<std::mutex> lock(mu_);
    return cush_;
  }
  std::optional<int> turbo_copy() const {   // [3.6 TURBO-BOMBA]
    std::lock_guard<std::mutex> lock(mu_);
    return turbo_;
  }
  std::optional<Session> session_copy() const {
    std::lock_guard<std::mutex> lock(mu_);
    return session_;
  }
  uint64_t current_gen() const {
    std::lock_guard<std::mutex> lock(mu_);
    return gen_;
  }

  static LobbyEvent failed_event(const std::string& job, ProblemCode p, const std::string& detail, const std::string& addr) {
    LobbyEvent ev;
    ev.kind = LobbyEvent::Kind::Failed;
    ev.problem = p;
    ev.detail = detail;
    ev.server_addr = addr;
    ev.job = job;
    return ev;
  }
  void push_failed_locked(const std::string& job, ProblemCode p, const std::string& detail, const std::string& addr) {
    events_.push_back(failed_event(job, p, detail, addr));
  }

  void finish_join(const std::string& job, const std::string& server_addr, const LobbyResult& r, const char* what, bool made_private = false) {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopping_) return;
    if (r.ok && r.response.kind == ServerResponse::Kind::JoinedRoom) {
      if (session_) return;   // a second session never replaces the first (the UI blocks this anyway)
      install_session_locked(server_addr, r.response.assigned_slot, r.response.room, r.response.player_token);
      // [SEC-8] a private room asked for must come back with its code: a server that does not know private rooms would have made
      // a PUBLIC one; that room is left again at once and the host is told (job "host" fails with RoomCodeWrong's own card)
      if (made_private && !r.response.room.join_code) {
        ClientRequest lv;
        lv.kind = ClientRequest::Kind::LeaveRoom;
        lv.room_id = session_->room_id;
        lv.slot = session_->slot;
        lv.player_token = session_->token;
        const std::string addr = session_->server_addr;
        session_.reset();
        ++gen_;
        jobs_.run("", [this, addr, lv]() { (void)client_.request(addr, kDefaultLobbyPort, lv, 1); });
        push_failed_locked(job, ProblemCode::Other, "the server did not make a private room", server_addr);
        return;
      }
      LobbyEvent ev;
      ev.kind = LobbyEvent::Kind::Joined;
      ev.server_addr = server_addr;
      ev.job = job;
      ev.detail = r.response.room.room_id;
      events_.push_back(std::move(ev));
    } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
      push_failed_locked(job, problem_from_lobby_error(r.response.message, r.response.code), r.response.message, server_addr);
    } else if (r.ok) {
      push_failed_locked(job, ProblemCode::Other, std::string("unexpected answer to ") + what, server_addr);
    } else {
      NetError e = r.error;
      LobbyEvent ev = failed_event(job, net_problem(e, false), e.message, server_addr);
      ev.net_error = true;
      ev.hint = e.hint;
      events_.push_back(std::move(ev));
    }
  }

  void install_session_locked(const std::string& addr, int slot, const RoomDetail& room, const std::optional<std::string>& token) {
    Session s;
    s.server_addr = addr;
    s.room_id = room.room_id;
    s.slot = slot;
    s.token = token;
    s.room = room;
    s.voice_key = room.voice_key;   // [SEC-3]
    session_ = std::move(s);
    const uint64_t gen = ++gen_;
    poke_ = true;
    reap_workers_locked();
    workers_.push_back(std::thread([this, gen]() { session_worker(gen); }));
  }

  // Lobby keepalive + room state + launch trigger (main.rs session_worker).
  void session_worker(uint64_t gen) {
    auto last = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    for (;;) {
      std::string addr, room_id;
      int slot = 0;
      int timeout_ms = 0;   // [v3 T2] the re-home rule's poll timeout (0 = the usual 3 s)
      std::optional<std::string> token;
      std::optional<int> ping;   // [v3.1 B10] the median of the last polls, sent to a room that carries lcap
      {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait_for(lock, std::chrono::milliseconds(50), [&] { return stopping_ || gen_ != gen || poke_; });
        if (stopping_ || gen_ != gen || !session_) return;
        const auto now = std::chrono::steady_clock::now();
        if (!poke_ && now - last < std::chrono::milliseconds(1200)) continue;
        poke_ = false;
        last = now;
        addr = session_->server_addr;
        room_id = session_->room_id;
        slot = session_->slot;
        token = session_->token;
        timeout_ms = poll_timeout_ms_;
        if (session_->room.lcap && !session_->ping_ms.empty()) {
          std::vector<float> v = session_->ping_ms;
          std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
          ping = static_cast<int>(v[v.size() / 2] + 0.5f);
        }
      }
      ClientRequest req;
      req.kind = ClientRequest::Kind::PollRoom;
      req.room_id = room_id;
      req.slot = slot;
      req.player_token = token;
      req.ping_ms = ping;
      req.com = com_copy();   // [BOT-1] absent unless set_com gave one
      req.free = free_copy();   // [GEC-1] absent unless set_free gave one
      const auto t0 = std::chrono::steady_clock::now();
      const LobbyResult r = timeout_ms > 0 ? client_.request_timeout(addr, kDefaultLobbyPort, req, 1, timeout_ms)
                                           : client_.request(addr, kDefaultLobbyPort, req, 1);
      const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count() / 2.0f;
      std::lock_guard<std::mutex> lock(mu_);
      if (stopping_ || gen_ != gen || !session_) return;
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomState) {
        session_->poll_failures = 0;
        session_->ping_ms.push_back(ms);   // [v3.1 B10] the last 8 polls
        if (session_->ping_ms.size() > 8) session_->ping_ms.erase(session_->ping_ms.begin());
        handle_room_state_locked(r.response.room, r.response.launch);
      } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
        if (lost_after_ > 0 && r.response.code && *r.response.code == kErrorRoomMoved) {   // [v3 T2] plan finding 8
          server_lost_locked(true, "Oda tasindi / room moved: " + r.response.message);
          return;
        }
        ProblemCode p = problem_from_lobby_error(r.response.message, r.response.code);   // [SEC-8] KICKED stays Kicked
        if (p == ProblemCode::Other || p == ProblemCode::RoomFull || p == ProblemCode::RoomInGame) p = ProblemCode::RoomClosed;
        end_session_locked(p, "Oda kapandi / room closed: " + r.response.message, false, NetHint::None);
        return;
      } else if (!r.ok) {
        session_->poll_failures += 1;
        if (lost_after_ > 0 && session_->poll_failures >= lost_after_) {   // [v3 T2] the LAN re-home rule
          server_lost_locked(false, "Sunucu kayboldu / server lost after " + std::to_string(session_->poll_failures) +
                                        " failed polls: " + r.error.message);
          return;
        }
        if (session_->poll_failures >= 8) {
          end_session_locked(net_problem(r.error, true),
                             "Lobi sunucusuna ulasilamiyor, oda birakildi / lobby unreachable, left the room: " + r.error.message,
                             true, r.error.hint);
          return;
        }
      }
    }
  }

  // [v3 T2] ruling 69 F2: the session ends because its LAN server is gone; the room as last seen goes with the event
  void server_lost_locked(bool room_moved, const std::string& detail) {
    LobbyEvent ev;
    ev.kind = LobbyEvent::Kind::ServerLost;
    ev.problem = ProblemCode::ConnectionLost;
    ev.detail = detail;
    ev.server_addr = session_->server_addr;
    ev.job = "session";
    ev.room = session_->room;
    ev.slot = session_->slot;
    ev.room_moved = room_moved;
    events_.push_back(std::move(ev));
    session_.reset();
    ++gen_;
  }

  void end_session_locked(ProblemCode p, const std::string& detail, bool net_error, NetHint hint) {
    LobbyEvent ev;
    ev.kind = LobbyEvent::Kind::Ended;
    ev.problem = p;
    ev.detail = detail;
    ev.server_addr = session_ ? session_->server_addr : std::string();
    ev.job = "session";
    ev.net_error = net_error;
    ev.hint = hint;
    events_.push_back(std::move(ev));
    session_.reset();
    ++gen_;
  }

  // New room state from a poll or a StartGame answer: reset the launch latch when the room is back in the lobby
  // and launch once per start (a new ticket = a new start, even when the lobby state in between was missed).
  void handle_room_state_locked(const RoomDetail& room, const std::optional<LaunchInstruction>& launch) {
    Session& s = *session_;
    const bool was_in_game = s.room.in_game;
    const bool changed = !same_room(s.room, room);
    // new chat lines (the server keeps the last 60): everything after the last line we had
    std::vector<std::string> fresh;
    if (s.room.chat.empty()) {
      fresh = room.chat;
    } else {
      const std::string& tail = s.room.chat.back();
      auto it = std::find(room.chat.rbegin(), room.chat.rend(), tail);
      if (it == room.chat.rend()) {
        fresh = room.chat;
      } else {
        fresh.assign(it.base(), room.chat.end());
      }
    }
    std::optional<LaunchInstruction> to_launch;
    if (!room.in_game) s.has_auto_launched = false;
    (void)was_in_game;
    if (launch) {
      bool is_fresh = false;
      if (launch->ticket && s.launched_ticket) is_fresh = *launch->ticket != *s.launched_ticket || !s.has_auto_launched;
      else if (launch->ticket) is_fresh = true;
      else is_fresh = !s.has_auto_launched;
      // [SEC-4 SEC1-11] a server that keeps handing out new tickets cannot restart the match many times a second: one
      // auto-launch per kMinLaunchGapS (a fresh ticket inside the gap waits for a later poll, it is not dropped)
      constexpr double kMinLaunchGapS = 3.0;
      const double now = mono_s();
      if (room.in_game && is_fresh && now - s.last_launch_s < kMinLaunchGapS) is_fresh = false;
      if (room.in_game && is_fresh) {
        s.last_launch_s = now;
        s.has_auto_launched = true;
        s.launched_ticket = launch->ticket;
        s.launches += 1;
        to_launch = launch;
      }
    }
    s.room = room;
    if (room.voice_key) s.voice_key = room.voice_key;   // [SEC-3] sticky: the newest key of the seat's own answers
    for (const auto& line : fresh) {
      LobbyEvent ev;
      ev.kind = LobbyEvent::Kind::ChatLine;
      ev.detail = line;
      ev.server_addr = s.server_addr;
      events_.push_back(std::move(ev));
    }
    if (changed) {
      LobbyEvent ev;
      ev.kind = LobbyEvent::Kind::RoomChanged;
      ev.server_addr = s.server_addr;
      ev.detail = room.room_id;
      events_.push_back(std::move(ev));
    }
    if (to_launch) {
      // [SEC-4 SEC1-11] the relay is the lobby's host: a reply naming another host (a fake or hijacked lobby steering
      // the match and its HELLO elsewhere) is ignored. The real servers never send relay_addr (lobby.rs launch_for).
      if (to_launch->relay_addr && !same_host(*to_launch->relay_addr, s.server_addr, platform_.local_ip())) {
        to_launch->relay_addr.reset();
      }
      if (!to_launch->relay_addr) {
        to_launch->relay_addr = relay_from_lobby(s.server_addr, platform_.local_ip(), kDefaultLobbyPort);
      }
      LobbyEvent ev;
      ev.kind = LobbyEvent::Kind::Launch;
      ev.server_addr = s.server_addr;
      ev.launch = to_launch;
      ev.detail = room.room_id;
      events_.push_back(std::move(ev));
    }
  }

  static bool same_room(const RoomDetail& a, const RoomDetail& b) {
    if (a.room_id != b.room_id || a.room_name != b.room_name || a.in_game != b.in_game || a.max_players != b.max_players ||
        a.chat != b.chat || a.players.size() != b.players.size() || a.match != b.match /* [v3 T2] */ ||
        a.lcap != b.lcap /* [v3.1 LCAP + B10] */ || a.departed != b.departed /* [3.5 VI-1] */) {
      return false;
    }
    for (size_t i = 0; i < a.players.size(); ++i) {
      const LobbyPlayer& x = a.players[i];
      const LobbyPlayer& y = b.players[i];
      if (x.slot != y.slot || x.name != y.name || x.ready != y.ready || x.is_host != y.is_host || x.net_state != y.net_state ||
          x.rtt_ms != y.rtt_ms || x.ip != y.ip || x.owner_slot != y.owner_slot || x.caps != y.caps /* [v3 T2] */ ||
          x.gone_why != y.gone_why /* [3.5 VI-1] */) {
        return false;
      }
    }
    return true;
  }

  // send_slot_request: a lost chat line or ready toggle is not a lost session (the worker decides that).
  void slot_request(const std::string& tag, std::function<void(ClientRequest&)> make) {
    std::optional<Session> s = session_copy();
    if (!s) return;
    jobs_.run(tag, [this, tag, s, make]() {
      ClientRequest req;
      req.room_id = s->room_id;
      req.slot = s->slot;
      req.player_token = s->token;
      make(req);
      const LobbyResult r = client_.request(s->server_addr, kDefaultLobbyPort, req, 1);
      {
        std::lock_guard<std::mutex> lock(mu_);
        if (!r.ok) {
          LobbyEvent ev = failed_event(tag, ProblemCode::Other, "[lobby] " + tag + " failed: " + r.error.message, s->server_addr);
          ev.net_error = true;
          ev.hint = r.error.hint;
          events_.push_back(std::move(ev));
        } else if (r.response.kind == ServerResponse::Kind::Error &&
                   problem_from_lobby_message(r.response.message) == ProblemCode::RateLimited) {
          // [v3 app polish, V3P-8] the v3 server's chat rate refusal: said (a toast), not dropped. Other refusals of a chat
          // line or ready toggle stay silent, as before (the room poll tells what changed)
          events_.push_back(failed_event(tag, ProblemCode::RateLimited, r.response.message, s->server_addr));
        }
        poke_ = true;
      }
      cv_.notify_all();
    });
  }

  // One worker per session; a replaced session's worker sees the new gen and returns within one poll. They are
  // joined here and in the destructor (a match session is minutes long, so the list stays a handful).
  void reap_workers_locked() {
    for (auto it = workers_.begin(); it != workers_.end();) {
      if (!it->joinable()) {
        it = workers_.erase(it);
      } else {
        ++it;
      }
    }
  }
  void join_workers() {
    std::vector<std::thread> ws;
    {
      std::lock_guard<std::mutex> lock(mu_);
      ws.swap(workers_);
    }
    for (auto& w : ws) {
      if (w.joinable()) w.join();
    }
  }

  LobbyClient& client_;
  const PlatformServices& platform_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::optional<Session> session_;
  uint64_t gen_ = 0;
  bool poke_ = false;
  bool stopping_ = false;
  std::vector<std::thread> workers_;
  std::vector<LobbyEvent> events_;
  std::optional<SeatCaps> caps_;   // [v3 T2] sent with CreateRoom / JoinRoom
  std::optional<int> l_max_;       // [v3.1 LCAP] sent with CreateRoom
  std::optional<int> cush_;        // [3.6 C-PAY-ODA] sent with CreateRoom
  std::optional<int> turbo_;       // [3.6 TURBO-BOMBA] sent with CreateRoom
  std::optional<std::string> watch_, engine_;   // [SEY-8] sent with CreateRoom / JoinRoom, StartGame
  std::optional<std::string> sim_;   // [REPLAY-SIMID] sent with CreateRoom / JoinRoom
  std::optional<bool> speed_;        // [HIZ-KAPI] the device speed verdict sent with CreateRoom / JoinRoom
  std::optional<std::string> stats_dev_;   // [3.7 W-LIDER] sent with CreateRoom / JoinRoom (never logged)
  std::string stats_label_;
  bool stats_on_ = false;
  uint32_t stats_seq_ = 0;
  std::atomic<bool> take_{false};   // [BOT-1] `take` on CreateRoom / JoinRoom
  std::atomic<bool> private_{false};   // [SEC-8] `private` on CreateRoom
  std::optional<std::string> join_code_;   // [SEC-8] the next JoinRoom's code (guarded by mu_)
  std::optional<int> com_;          // [BOT-1] `com` on PollRoom
  std::optional<int> free_;         // [GEC-1] `free` on PollRoom
  int lost_after_ = 0;             // [v3 T2] set_server_lost_rule
  int poll_timeout_ms_ = 0;
  struct PendingBet {
    std::optional<int> pick;
    int pts = 1;
    uint32_t rnd = 0;
    int alive = -1;
    uint32_t at = 0;   // [3.6 D-KAHIN] the pick's game tick of the round, 0 = none
  };
  std::map<int, PendingBet> pending_bets_;  // [v3.1 B13] the newest pick of each bettor not sent yet (key -1 = this device's own seat)
  bool bet_loop_ = false;                   // a "bet" job is sending picks
  unsigned bet_seq_ = 0;
  JobRunner jobs_;
};

}  // namespace

std::unique_ptr<LobbyService> make_lobby_service(LobbyClient& client, const PlatformServices& platform) {
  return std::make_unique<LobbyServiceImpl>(client, platform);
}

// ═══════════════════════════════════════ internet poller ═══════════════════════════════════════

InternetPoller::InternetPoller(LobbyClient& client) : client_(client) { thread_ = std::thread([this] { loop(); }); }

InternetPoller::~InternetPoller() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void InternetPoller::set_address(const std::string& addr) {
  std::lock_guard<std::mutex> lock(mu_);
  want_addr_ = addr;
}

void InternetPoller::set_enabled(bool on) {
  std::lock_guard<std::mutex> lock(mu_);
  enabled_ = on;
}

void InternetPoller::wake() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    wake_ = true;
  }
  cv_.notify_all();
}

InternetPoller::State InternetPoller::state() const {
  std::lock_guard<std::mutex> lock(mu_);
  State s = st_;
  s.latest = latest_;   // [3.5 SURUM-BILDIRIM]
  return s;
}

void InternetPoller::loop() {
  auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
  for (;;) {
    std::string addr;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait_for(lock, std::chrono::milliseconds(100), [&] { return stop_ || wake_; });
      if (stop_) return;
      const bool woke = wake_;
      wake_ = false;
      if (!enabled_ || (!woke && std::chrono::steady_clock::now() - last < std::chrono::milliseconds(kInternetPollMs))) continue;
      last = std::chrono::steady_clock::now();
      addr = want_addr_;
      if (addr.empty()) {
        st_ = State{};
        continue;
      }
    }
    ClientRequest req;
    req.kind = ClientRequest::Kind::ListRooms;
    const auto t0 = std::chrono::steady_clock::now();
    const LobbyResult r = client_.request(addr, kDefaultLobbyPort, req, 0);
    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count() / 2.0f;
    std::lock_guard<std::mutex> lock(mu_);
    if (st_.addr != addr) {
      st_ = State{};
      st_.addr = addr;
    }
    st_.polls += 1;
    st_.code = r.ok && r.response.kind == ServerResponse::Kind::Error ? r.response.code.value_or(std::string()) : std::string();   // [3.7 X-MASTER]
    if (r.ok && r.response.kind == ServerResponse::Kind::RoomList) {
      st_.rtt_ms = smooth_rtt(st_.rtt_ms, ms);
      st_.rooms = r.response.rooms;
      st_.reachable = true;
      st_.detail.clear();
      // [3.5 SURUM-BILDIRIM] the server's announcement (already checked by parse_response); the highest build of this run wins
      if (r.response.latest && (!latest_ || r.response.latest->build > latest_->build)) latest_ = r.response.latest;
      st_.cast_rooms = r.response.cast_rooms;   // [3.7 P-LANCAST]
    } else if (r.ok) {
      st_.reachable = false;
      st_.rooms.clear();
      // [SEC-2] a channel refusal (kChanMsg*) is the reason the screen shows under its card
      st_.detail = r.response.kind == ServerResponse::Kind::Error && !r.response.message.empty()
                       ? server_reply_text(r.response.message).tr
                       : addr + ": unexpected answer to ListRooms";
    } else {
      st_.reachable = false;
      st_.rooms.clear();
      st_.rtt_ms.reset();
      st_.detail = r.error.message;
    }
  }
}

// ═══════════════════════════════════════ basic platform ═══════════════════════════════════════

namespace {

class BasicPlatform final : public PlatformServices {
 public:
  explicit BasicPlatform(Os os) : os_(os) {}
  Os os() const override { return os_; }
  double now_s() const override { return mono_s(); }
  std::string local_ip() const override {
    std::call_once(once_, [this] { ip_ = detect_local_ip(); });
    return ip_.empty() ? "127.0.0.1" : ip_;
  }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& path) const override {
    return display_path_for(path, [](const std::string& k) -> std::optional<std::string> {
      const char* v = std::getenv(k.c_str());
      if (!v) return std::nullopt;
      return std::string(v);
    }, os_ == Os::Windows);
  }

 private:
  Os os_;
  mutable std::once_flag once_;
  mutable std::string ip_;
};

}  // namespace

std::unique_ptr<PlatformServices> make_basic_platform(Os os) { return std::make_unique<BasicPlatform>(os); }

}  // namespace blt2::app
