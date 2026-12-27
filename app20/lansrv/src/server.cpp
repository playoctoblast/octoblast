// app20/lansrv/src/server.cpp -- see server.h.
#include "server.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>

#if defined(_WIN32)
#include <process.h>
#define LANSRV_GETPID _getpid
#else
#include <unistd.h>
#define LANSRV_GETPID getpid
#endif

#include "lobby_wire.h"
#include "wm_net_codec.h"   // SEC-2: wmnet::mode (the 3.1 refusal names the mode)

namespace lansrv {

namespace {
constexpr uint64_t SILENCE_US = 5000000;   // lobby::read_request_line: a read waits at most 5 s
constexpr uint64_t WRITE_US = 5000000;     // handle_conn: 5 s write timeout
constexpr size_t UDP_DRAIN_MAX = 257;
constexpr uint32_t UDP_ERR_RUN_MAX = 512;  // LS-6: this many receive errors in a row, nothing received: the socket is dead

}  // namespace

SuspendClock::SuspendClock(uint64_t gap_us) : gap_us_(gap_us), last_raw_(net::raw_clock_us()) {}

uint64_t SuspendClock::now() {
  const uint64_t raw = net::raw_clock_us();
  const uint64_t d = raw > last_raw_ ? raw - last_raw_ : 0;
  last_raw_ = raw;
  if (d > gap_us_) {
    gap_ = std::max(gap_, d);  // suspended: skipped (neither relay nor lobby sees it)
  } else {
    active_ += d;
  }
  return active_;
}

uint64_t SuspendClock::take_gap() {
  const uint64_t g = gap_;
  gap_ = 0;
  return g;
}

Server::Server(ServerOptions opt, std::unique_ptr<RelayCore> relay)
    : opt_(std::move(opt)),
      relay_(std::move(relay)),
      lobby_(opt_.lobby_cfg, relay_.get()),
      chan_(opt_.lobby_keys),
      disc_(opt_.advertise_ip.empty() ? "127.0.0.1" : opt_.advertise_ip, opt_.port),
      clock_(opt_.suspend_gap_us),
      req_rate_(ABUSE_TABLE_SLOTS, opt_.lobby_cfg.req_burst, opt_.lobby_cfg.req_per_s),
      strikes_(ABUSE_TABLE_SLOTS, opt_.lobby_cfg.strike_limit, opt_.lobby_cfg.strike_window_secs * 1000000,
               opt_.lobby_cfg.ban_secs * 1000000),
      buf_(2048) {
  if (opt_.voice) {
    voice_ = std::make_unique<VoiceShell>(*opt_.voice);
    VoiceShell* v = voice_.get();
    lobby_.set_voice([v](VoiceCmd c) { v->command(std::move(c)); });  // lobby.rs set_voice (syncs at once)
  }
}

Server::~Server() {
  if (voice_) voice_->stop();  // before the sockets close: the voice thread sends on the UDP socket
  close_sockets();
  if (opt_.pidfile) {
    // remove only our own pidfile (a newer server may have replaced it)
    std::ifstream f(*opt_.pidfile);
    std::string t;
    if (f >> t && t == std::to_string(LANSRV_GETPID())) {
      f.close();
      std::remove(opt_.pidfile->c_str());
    }
  }
}

void Server::log_msg(const std::string& line) {
  if (opt_.log_fn) {
    opt_.log_fn(line);
  } else {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
  }
}

void Server::note_suspension(uint64_t gap_us) {
  uint64_t cur = external_gap_.load(std::memory_order_relaxed);
  while (gap_us > cur && !external_gap_.compare_exchange_weak(cur, gap_us, std::memory_order_relaxed)) {
  }
}

bool Server::reopen_sockets(const char* why) {
  close_sockets();
  if (!opt_.advertise_given) {
    if (auto ip = net::detect_local_ip()) disc_.advertise_ip = *ip;
  }
  std::string err;
  if (open_sockets(&err)) {
    ++stats_.socket_recreations;
    if (voice_) voice_->set_socket(udp_);
    socket_retry_at_ = 0;
    udp_err_run_ = 0;
    return true;
  }
  ++stats_.socket_failures;
  socket_retry_at_ = clock_.now() + std::max<uint64_t>(opt_.socket_retry_us, 1000);
  if (stats_.socket_failures <= 3 || stats_.socket_failures % 60 == 0) {
    char b[96];
    std::snprintf(b, sizeof b, "[blt2-lansrv] sockets down (%s, failure %llu): ", why,
                  static_cast<unsigned long long>(stats_.socket_failures));
    log_msg(b + err + "; retrying");
  }
  return false;
}

bool Server::open_sockets(std::string* err) {
  if (fail_opens_ > 0) {
    --fail_opens_;
    if (err) *err = "test: injected open failure";
    return false;
  }
  auto ip = ip4_parse(opt_.bind_ip);
  if (!ip) {
    if (err) *err = "bind address must be IPv4: " + opt_.bind_ip;
    return false;
  }
  std::string e;
  udp_ = net::udp_bind(*ip, opt_.port, &e);
  if (udp_ == net::BAD_SOCK) {
    if (err) *err = "UDP " + opt_.bind_ip + ":" + std::to_string(opt_.port) + " acilamadi: " + e;
    return false;
  }
  if (opt_.lobby) {
    listen_ = net::tcp_listen(*ip, opt_.port, &e);
    if (listen_ == net::BAD_SOCK) {
      if (err) *err = "TCP " + opt_.bind_ip + ":" + std::to_string(opt_.port) + " acilamadi: " + e;
      net::close_sock(udp_);
      udp_ = net::BAD_SOCK;
      return false;
    }
  }
  return true;
}

void Server::close_sockets() {
  if (voice_) voice_->set_socket(net::BAD_SOCK);  // waits for an in-flight voice send batch
  for (auto& c : conns_) net::close_sock(c.fd);
  conns_.clear();
  net::close_sock(listen_);
  net::close_sock(udp_);
  listen_ = udp_ = net::BAD_SOCK;
}

bool Server::open(std::string* err) {
  if (!net::init()) {
    if (err) *err = "socket layer init failed";
    return false;
  }
  if (!open_sockets(err)) return false;
  if (voice_) {
    voice_->set_socket(udp_);
    voice_->start();
  }
  start_ = clock_.now();
  idle_since_ = last_idle_check_ = start_;
  if (opt_.pidfile) {
    std::ofstream f(*opt_.pidfile, std::ios::trunc);
    if (f) {
      f << LANSRV_GETPID() << "\n";
    } else {
      std::fprintf(stderr, "[blt2-lansrv] pidfile %s yazilamadi\n", opt_.pidfile->c_str());
    }
  }
  return true;
}

void Server::strike(uint64_t now, Ip4 ip) {
  ++stats_.strikes;
  strikes_.strike(now, ip);
}

void Server::on_suspension(uint64_t gap) {
  // plan §3 F4 "Suspension" with stage 2's lobby rule (lobby.rs close_moved): the LAN rooms with host migration
  // close with ROOM_MOVED (only with --hostmig; every other room stays, as blt2-server keeps it) and the sockets are
  // recreated (Wi-Fi may have gone down, the address may have changed)
  const size_t n = lobby_.on_pause(gap, net::raw_clock_us()).size();
  stats_.rooms_moved += n;
  // LS-6 (commit 7): a failed recreation is retried every socket_retry_us from step(), no longer left closed
  reopen_sockets("after a pause");
  char b[200];
  std::snprintf(b, sizeof b, "[blt2-lansrv] loop paused %.1f s (>= t_drop %.1f s): %zu room(s) closed with ROOM_MOVED, sockets %s",
                double(gap) / 1e6, double(opt_.t_drop_us) / 1e6, n, udp_ != net::BAD_SOCK ? "recreated" : "down (retrying)");
  log_msg(b);
}

void Server::send_out() {
  for (auto& o : relay_->take_out()) {
    // added latency = receive of the causing datagram -> hand-off of this datagram to the OS (server.rs send_out)
    if (o.origin_us != 0) {
      const uint64_t t = clock_.now();
      relay_->record_latency(t > o.origin_us ? t - o.origin_us : 0);
    }
    if (udp_ != net::BAD_SOCK && net::udp_send(udp_, o.bytes.data(), o.bytes.size(), o.dst_ip, o.dst_port)) ++stats_.udp_tx;
  }
}

void Server::drain_udp(uint64_t now) {
  for (size_t k = 0; k < UDP_DRAIN_MAX && udp_ != net::BAD_SOCK; ++k) {
    Ip4 ip = 0;
    uint16_t port = 0;
    const int n = net::udp_recv(udp_, buf_.data(), buf_.size(), &ip, &port);
    if (n == 0) break;
    // LS-9 (commit 7): every datagram is stamped with its own reading, as server.rs on_dgram (was: the batch start)
    if (k > 0) now = clock_.now();
    if (n < 0) {
      ++stats_.udp_errors;  // e.g. WSAECONNRESET after an ICMP port unreachable: counted, the drain goes on
      if (++udp_err_run_ >= UDP_ERR_RUN_MAX) break;  // LS-6: a dead socket (step() reopens it)
      continue;
    }
    udp_err_run_ = 0;
    ++stats_.udp_rx;
    const uint8_t* d = buf_.data();
    const size_t len = static_cast<size_t>(n);
    if (blt2::voice::is_voice(d, len)) {  // V3-VOICE: one compare; voice never reaches the relay or the discovery
      if (voice_) {
        voice_->push(ip, port, d, len);  // a full queue drops it (counted by the voice shell), never waits
      } else {
        ++stats_.voice_dropped;  // voice off: dropped unread
      }
      continue;
    }
    if (is_discovery(d, len)) {
      if (opt_.discovery) {
        if (auto r = disc_.handle(now, ip, d, len, relay_->rooms())) {
          net::udp_send(udp_, reinterpret_cast<const uint8_t*>(r->data()), r->size(), ip, port);
          ++stats_.discovery_replies;
        }
      }
      continue;
    }
    relay_->on_datagram(now, ip, port, d, len);
    relay_->flush(now);
    {
      const uint64_t t = clock_.now();
      relay_->record_processing(t > now ? t - now : 0);
    }
    send_out();
  }
}

void Server::accept_conns(uint64_t now) {
  const LobbyConfig& c = lobby_.cfg;
  for (int k = 0; k < 64 && listen_ != net::BAD_SOCK; ++k) {
    Ip4 ip = 0;
    net::sock_t fd = net::tcp_accept(listen_, &ip);
    if (fd == net::BAD_SOCK) break;
    bool refuse = strikes_.banned(now, ip) ||                      // banned: closed without an answer
                  (!c.rate_exempt(ip) && !req_rate_.allow(now, ip)) ||  // over the request rate
                  conns_.size() >= c.max_conns;
    if (!refuse) {
      size_t per_ip = 0;
      for (const auto& x : conns_) per_ip += x.ip == ip ? 1 : 0;
      refuse = per_ip >= c.max_conns_per_ip;
    }
    if (refuse) {
      ++stats_.tcp_refused;
      net::close_sock(fd);
      continue;
    }
    ++stats_.tcp_accepted;
    Conn cn;
    cn.fd = fd;
    cn.ip = ip;
    cn.opened = cn.last_rx = now;
    conns_.push_back(std::move(cn));
  }
}

// The lobby's answer to one request (the JSON text inside the channel). Unchanged semantics since lobby.rs M8/v3.
std::string Server::answer_json(uint64_t now, Conn& c, const std::string& bytes, bool complete) {
  const LobbyConfig& cfg = lobby_.cfg;
  ++stats_.requests;
  bool strike_it = false;
  std::string line;
  if (!complete && bytes.size() >= cfg.line_cap) {
    strike_it = true;
    line = lobby_response_line(lobby_error("Istek cok uzun."));
  } else {
    LobbyRequest req;
    if (parse_lobby_request(bytes, &req)) {
      line = lobby_response_line(lobby_.handle(now, req, c.ip));
    } else {
      strike_it = true;
      line = lobby_response_line(lobby_error("Gecersiz istek."));
    }
  }
  if (strike_it && !cfg.rate_exempt(c.ip)) strike(now, c.ip);
  if (line.size() > cfg.resp_cap) line = lobby_response_line(lobby_error("Yanit cok buyuk."));
  return line;
}

// Kept for the plaintext path's shape (unused since SEC-2: a 3.1 line gets answer_legacy).
void Server::answer(uint64_t now, Conn& c, const std::string& bytes, bool complete) {
  std::string line = answer_json(now, c, bytes, complete);
  line.push_back('\n');
  c.out = std::move(line);
  c.out_off = 0;
  c.replied = true;
  c.last_rx = now;  // the write timeout counts from here
}

// SEC-2 (ruling 166 s47): a 3.1 app gets the refusal it can show (one "Farkli surum" room, or an Error), nothing else.
void Server::answer_legacy(Conn& c, const std::string& line) {
  ++stats_.legacy_refused;
  chan_.note_legacy();
  std::string r = blt2::app::lchan::legacy_refusal(line, lobby_.cfg.mode == wmnet::mode::DEDICATED);
  r.push_back('\n');
  c.out += r;
  c.replied = true;
}

// SEC-2: every complete frame in c.in (B2L/3, docs/v35/SEC-2_PROTOCOL.md): KEYS / HS2 are written and the connection
// keeps reading; the request's sealed answer, or an ERR, ends it. false: closed without an answer (garbage).
bool Server::take_frames(uint64_t now, Conn& c) {
  namespace lc = blt2::app::lchan;
  const LobbyConfig& cfg = lobby_.cfg;
  const size_t max_body = std::min(cfg.line_cap + lc::kReqPrefix + lc::kTag, lc::kMaxBody);
  while (!c.replied && c.in.size() >= lc::kHdr) {
    uint8_t kind = 0;
    size_t len = 0;
    if (!lc::parse_header(reinterpret_cast<const uint8_t*>(c.in.data()), c.in.size(), &kind, &len)) {
      if (!cfg.rate_exempt(c.ip)) strike(now, c.ip);   // neither B2L/3 nor a 3.1 line
      net::close_sock(c.fd);
      c.fd = net::BAD_SOCK;
      return false;
    }
    if (len > max_body) {
      if (!cfg.rate_exempt(c.ip)) strike(now, c.ip);
      c.out += lc::err_frame(lc::kTooLarge);
      c.replied = true;
      break;
    }
    if (c.in.size() < lc::kHdr + len) break;   // the rest of the frame later
    const std::string body = c.in.substr(lc::kHdr, len);
    c.in.erase(0, lc::kHdr + len);
    const lc::FrameOut o = chan_.on_frame(c.chan, kind, body, c.ip, now);
    if (o.kind == lc::FrameOut::Kind::Reply) {
      c.out += o.bytes;
      continue;
    }
    if (o.kind == lc::FrameOut::Kind::Refuse) {
      if (o.strike && !cfg.rate_exempt(c.ip)) strike(now, c.ip);
      c.out += lc::err_frame(o.code);
      c.replied = true;
      break;
    }
    const std::string json = answer_json(now, c, o.plain, o.plain.size() < cfg.line_cap);
    const std::string f = lc::seal_response(o.sid, o.ctr, o.s2c, json);
    c.out += f.empty() ? lc::err_frame(lc::kTooLarge) : f;
    c.replied = true;
  }
  if (c.replied) c.last_rx = now;   // the write timeout counts from here
  return true;
}

void Server::service_conn(uint64_t now, Conn& c, bool readable, bool writable) {
  namespace lc = blt2::app::lchan;
  const LobbyConfig& cfg = lobby_.cfg;
  if (!c.replied && readable) {
    uint8_t tmp[1024];
    for (;;) {
      const bool legacy = !c.in.empty() && lc::is_legacy_first_byte(static_cast<uint8_t>(c.in[0]));
      const size_t cap = legacy || c.in.empty() ? cfg.line_cap : lc::kHdr + std::min(cfg.line_cap + lc::kReqPrefix + lc::kTag, lc::kMaxBody);
      const size_t want = std::min(sizeof tmp, cap - std::min(cap, c.in.size()));
      if (want == 0) {
        if (legacy) answer_legacy(c, c.in);   // an oversized 3.1 line: the refusal all the same
        break;
      }
      bool eof = false;
      const int n = net::tcp_read(c.fd, tmp, want, &eof);
      if (eof) {
        if (!c.in.empty() && lc::is_legacy_first_byte(static_cast<uint8_t>(c.in[0]))) {
          answer_legacy(c, c.in);   // a line without its newline, then EOF
        } else {
          net::close_sock(c.fd);
          c.fd = net::BAD_SOCK;
        }
        break;
      }
      if (n < 0) {
        net::close_sock(c.fd);
        c.fd = net::BAD_SOCK;
        break;
      }
      if (n == 0) break;
      c.last_rx = now;
      c.in.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
      if (lc::is_legacy_first_byte(static_cast<uint8_t>(c.in[0]))) {
        const size_t nl = c.in.find('\n');
        if (nl != std::string::npos) {
          answer_legacy(c, c.in.substr(0, nl + 1));
          break;
        }
        if (c.in.size() >= cfg.line_cap) {
          answer_legacy(c, c.in);
          break;
        }
        continue;
      }
      if (!take_frames(now, c)) break;
      if (c.replied || !c.out.empty()) break;   // something to write first
    }
  }
  if (c.fd != net::BAD_SOCK && c.out_off < c.out.size() && (writable || c.out_off == 0)) {
    while (c.out_off < c.out.size()) {
      const int w = net::tcp_write(c.fd, reinterpret_cast<const uint8_t*>(c.out.data()) + c.out_off, c.out.size() - c.out_off);
      if (w <= 0) {
        if (w < 0) c.out_off = c.out.size();  // peer gone: nothing more to send
        break;
      }
      c.out_off += static_cast<size_t>(w);
    }
  }
  if (c.fd != net::BAD_SOCK && c.out_off >= c.out.size()) {
    if (c.replied) {
      net::close_sock(c.fd);
      c.fd = net::BAD_SOCK;
    } else if (!c.out.empty()) {
      c.out.clear();   // KEYS / HS2 written: read the next frame
      c.out_off = 0;
      if (!c.in.empty()) take_frames(now, c);
    }
  }
}

bool Server::step(int max_wait_ms) {
  uint64_t now = clock_.now();
  uint64_t gap = clock_.take_gap();
  if (injected_gap_) {
    gap = std::max(gap, injected_gap_);
    injected_gap_ = 0;
  }
  if (const uint64_t ext = external_gap_.exchange(0, std::memory_order_relaxed)) {
    ++stats_.external_pauses;
    gap = std::max(gap, ext);
  }
  if (gap > 0) {
    ++stats_.suspensions;
    stats_.skipped_us += gap;
    if (gap >= opt_.t_drop_us) on_suspension(gap);
  }
  // LS-6 (commit 7): sockets down after a failed recreation or a socket error: try again every socket_retry_us
  if (udp_ == net::BAD_SOCK && socket_retry_at_ != 0 && now >= socket_retry_at_) {
    ++stats_.socket_retries;
    if (reopen_sockets("retry")) log_msg("[blt2-lansrv] sockets open again");
  }
  // F2 (lobby.rs heartbeat, called by blt2-server's main loop only with --hostmig): a monotonic or wall-clock gap of
  // suspend_us closes the LAN rooms with host migration, before any request of this step is served
  if (lobby_.cfg.hostmig) stats_.rooms_moved += lobby_.heartbeat(net::raw_clock_us(), net::wall_clock_us()).size();
  // wait: the relay's next wake-up (at least 100 us, at most 50 ms, as server.rs), connection deadlines
  uint64_t wait = relay_->next_wakeup(now) > now ? relay_->next_wakeup(now) - now : 0;
  wait = std::min<uint64_t>(std::max<uint64_t>(wait, 100), 50000);
  for (const auto& c : conns_) {
    const uint64_t dl = c.replied ? c.last_rx + WRITE_US
                                  : std::min(c.opened + lobby_.cfg.read_deadline_ms * 1000, c.last_rx + SILENCE_US);
    wait = std::min(wait, dl > now ? dl - now : 0);
  }
  int timeout_ms = static_cast<int>(std::min<uint64_t>((wait + 999) / 1000, static_cast<uint64_t>(std::max(max_wait_ms, 0))));
  std::vector<net::PollFd> fds;
  if (udp_ != net::BAD_SOCK) fds.push_back({udp_, true, false});
  if (listen_ != net::BAD_SOCK) fds.push_back({listen_, true, false});
  const size_t first_conn = fds.size();
  for (const auto& c : conns_) fds.push_back({c.fd, !c.replied, c.out_off < c.out.size()});
  bool poll_ok = true;
  if (fds.empty()) {
    // no socket at all (LS-6: down, retrying): wait without a poll() of nothing (the Switch's BSD poll returns at once)
    std::this_thread::sleep_for(std::chrono::milliseconds(std::max(timeout_ms, 1)));
  } else {
    poll_ok = net::poll_fds(fds, timeout_ms);
  }
  if (fail_polls_ > 0) {   // test hook
    --fail_polls_;
    poll_ok = false;
  }
  now = clock_.now();
  size_t i = 0;
  // LS-6 (commit 7): a hard poll error, a listening socket that is no longer valid (POLLNVAL) or a long run of receive
  // errors with nothing received (a Switch after sleep: the BSD service dropped them) closes the sockets; step()
  // reopens them every socket_retry_us. A plain POLLERR (e.g. an ICMP report) is not enough.
  bool sock_error = !poll_ok;
  if (udp_ != net::BAD_SOCK && i < fds.size() && fds[i].fd == udp_) {
    if (fds[i].readable || fds[i].error) {
      drain_udp(now);
      now = clock_.now();  // LS-9: the drain stamped each datagram on its own; the rest of the step is not earlier
    }
    sock_error = sock_error || fds[i].invalid || udp_err_run_ >= UDP_ERR_RUN_MAX;
    ++i;
  }
  if (listen_ != net::BAD_SOCK && i < fds.size() && fds[i].fd == listen_) {
    if (fds[i].readable) accept_conns(now);
    sock_error = sock_error || fds[i].invalid;
    ++i;
  }
  if (sock_error && udp_ != net::BAD_SOCK) {
    // [3.5 NR-1] a socket error right after the last error-driven reopen means the new sockets fail as the old ones did (the
    // socket layer itself is sick): no reopen at the speed of the loop (an open / close pair per step, no log line, a
    // Switch's BSD service flooded). The sockets stay closed for socket_retry_us, then step() retries as after a failed open.
    const uint64_t retry_us = std::max<uint64_t>(opt_.socket_retry_us, 1000);
    const bool too_soon = last_error_reopen_ != 0 && now - last_error_reopen_ < retry_us;
    last_error_reopen_ = now;
    if (too_soon) {
      ++stats_.socket_backoffs;
      close_sockets();
      socket_retry_at_ = now + retry_us;
      if (stats_.socket_backoffs <= 3 || stats_.socket_backoffs % 60 == 0) {
        char b[160];
        std::snprintf(b, sizeof b, "[blt2-lansrv] socket error again within %.1f s of the last reopen (%s, backoff %llu): "
                      "sockets closed, retrying in %.1f s", double(retry_us) / 1e6, poll_ok ? "socket error" : "poll error",
                      static_cast<unsigned long long>(stats_.socket_backoffs), double(retry_us) / 1e6);
        log_msg(b);
      }
      return true;
    }
    reopen_sockets(poll_ok ? "socket error" : "poll error");
    return true;  // the connections went with the sockets; the next step starts clean
  }
  const size_t nconn_polled = fds.size() - first_conn;
  for (size_t k = 0; k < conns_.size(); ++k) {
    Conn& c = conns_[k];
    const bool polled = k < nconn_polled;
    const bool rd = polled && (fds[first_conn + k].readable || fds[first_conn + k].error);
    const bool wr = polled && fds[first_conn + k].writable;
    if (c.fd != net::BAD_SOCK) service_conn(now, c, rd, wr);
    if (c.fd == net::BAD_SOCK) continue;
    if (!c.replied) {
      const bool deadline = now >= c.opened + lobby_.cfg.read_deadline_ms * 1000;
      const bool silent = now >= c.last_rx + SILENCE_US;
      if (deadline || silent) {
        // a slow sender held a capped connection: a strike for a non-exempt source
        if (!lobby_.cfg.rate_exempt(c.ip)) strike(now, c.ip);
        net::close_sock(c.fd);
        c.fd = net::BAD_SOCK;
      }
    } else if (now >= c.last_rx + WRITE_US) {
      net::close_sock(c.fd);
      c.fd = net::BAD_SOCK;
    }
  }
  conns_.erase(std::remove_if(conns_.begin(), conns_.end(), [](const Conn& c) { return c.fd == net::BAD_SOCK; }),
               conns_.end());
  relay_->poll(now);
  relay_->flush(now);
  send_out();
  relay_->background(now);  // automatic-L jobs to the worker every 1 s, its results back (server.rs relay loop)
  if (periodic_ && periodic_us_ && now >= last_periodic_ + periodic_us_) {
    last_periodic_ = now;
    periodic_(now);
  }
  for (const auto& ev : relay_->take_events()) lobby_.on_relay_event(now, ev);
  if (opt_.idle_exit_s && now >= last_idle_check_ + 1000000) {
    last_idle_check_ = now;
    lobby_.tick(now);
    if (lobby_.room_count() > 0 || relay_->sessions() > 0) {
      idle_since_ = now;
    } else if (double(now - idle_since_) / 1e6 >= *opt_.idle_exit_s) {
      char b[96];
      std::snprintf(b, sizeof b, "[blt2-lansrv] idle for %.0f s (no room, no session): exiting", *opt_.idle_exit_s);
      log_msg(b);
      return false;
    }
  }
  if (opt_.run_secs && double(now - start_) / 1e6 >= *opt_.run_secs) return false;
  return true;
}

std::optional<VoiceSnapshot> Server::voice_snapshot() const {
  if (!voice_) return std::nullopt;
  return voice_->snapshot();
}

void Server::run(const std::atomic<bool>& stop) {
  while (!stop.load(std::memory_order_relaxed)) {
    if (!step(50)) break;
  }
}

}  // namespace lansrv
