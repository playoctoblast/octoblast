// app20/host/switch/ldn/ldn_link.cpp -- see ldn_link.h.
#include "ldn_link.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>

namespace blt2::switch_host::ldn {

namespace {

uint64_t steady_us() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
  char b[512];
  va_list ap;
  va_start(ap, f);
  std::vsnprintf(b, sizeof b, f, ap);
  va_end(ap);
  return b;
}

std::string lcid_text(int64_t lcid) {
  return lcid == -1 ? std::string("-1 (the title's first)") : fmt("0x%016llX", static_cast<unsigned long long>(lcid));
}

bool same_bssid(const Network& a, const Network& b) {
  static const std::array<uint8_t, 6> zero{};
  if (a.bssid == zero || b.bssid == zero) return a.host_ip() == b.host_ip();
  return a.bssid == b.bssid;
}

}  // namespace

const char* fail_name(Fail f) {
  switch (f) {
    case Fail::None: return "none";
    case Fail::NotFound: return "not-found";
    case Fail::Full: return "full";
    case Fail::Timeout: return "timeout";
    case Fail::Refused: return "refused";
    case Fail::Identity: return "identity";
    case Fail::Controllers: return "controllers";
  }
  return "?";
}

const char* mode_name(Mode m) {
  switch (m) {
    case Mode::Off: return "off";
    case Mode::Idle: return "idle";
    case Mode::Station: return "station";
    case Mode::Hosting: return "hosting";
    case Mode::Connected: return "connected";
  }
  return "?";
}

Link::Link(std::unique_ptr<Api> api, Sys sys, LinkConfig cfg) : api_(std::move(api)), sys_(std::move(sys)), cfg_(std::move(cfg)) {
  if (!sys_.now_us) sys_.now_us = steady_us;
  lcid_ = cfg_.intent.lcid;
  log(fmt("link ready: LCID %s, scene 0x%04X, local_communication_version %d, node_count_max %d, passphrase %zu bytes; "
          "scan every %d ms, connect timeout %d ms, create timeout %d ms, ldnExit after %d ms idle",
          lcid_text(lcid_).c_str(), cfg_.intent.scene_id, cfg_.sec.lcv, cfg_.sec.node_count_max, cfg_.sec.passphrase.size(),
          cfg_.scan_interval_ms, cfg_.connect_timeout_ms, cfg_.create_timeout_ms, cfg_.idle_exit_ms));
  th_ = std::thread([this] { run(); });
}

Link::~Link() {
  {
    std::lock_guard<std::mutex> g(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  done_cv_.notify_all();
  if (th_.joinable()) th_.join();
}

uint64_t Link::now() const { return sys_.now_us(); }

void Link::log(const std::string& line) const {
  if (sys_.log) sys_.log("[blt2][switch][ldn] " + line);
}

Rc Link::logrc(const char* what, Rc rc, uint64_t t0) {
  log(fmt("%s: %s (%.1f ms)", what, rc_text(rc).c_str(), double(now() - t0) / 1000.0));
  return rc;
}

// ---------------------------------------------------------------------------------------------------- the callers' side

void Link::set_scanning(bool on) {
  std::lock_guard<std::mutex> g(mu_);
  if (on) release_ = false;   // [v3.1 LDN-7] the LAN screen wants LDN again
  if (on && !want_scan_) {
    scan_kick_ = true;
    // the LAN screen opened again: a network nobody is joining any more is left (the app is in no room then)
    if (conn_done_ >= conn_req_) want_peer_ = 0;
  }
  want_scan_ = on;
  kick_ = true;
  cv_.notify_all();
}

void Link::scan_now() {
  std::lock_guard<std::mutex> g(mu_);
  scan_kick_ = true;
  kick_ = true;
  cv_.notify_all();
}

void Link::release_now() {
  std::lock_guard<std::mutex> g(mu_);
  release_ = true;
  kick_ = true;
  cv_.notify_all();
}

std::vector<Found> Link::networks() const {
  std::lock_guard<std::mutex> g(mu_);
  return found_;
}

bool Link::connect(uint32_t host_ip, std::string* err) {
  std::unique_lock<std::mutex> lk(mu_);
  const uint64_t req = ++conn_req_;
  want_peer_ = host_ip;
  kick_ = true;
  cv_.notify_all();
  // the worker may be inside a scan (~0.4 s) and connect does one more when the host is not on its list
  const auto limit = std::chrono::milliseconds(cfg_.connect_timeout_ms + 3000);
  const bool done = done_cv_.wait_for(lk, limit, [&] { return stop_ || conn_done_ >= req; });
  if (!done || stop_ || conn_done_ != req) {
    if (conn_req_ == req) want_peer_ = 0;
    if (err) *err = stop_ ? "LDN kapaniyor / the LDN link is closing" : "LDN: baglanti zaman asimi / connect timed out";
    return false;
  }
  if (!conn_ok_) {
    if (err) *err = conn_err_;
    return false;
  }
  return true;
}

void Link::disconnect() {
  std::lock_guard<std::mutex> g(mu_);
  want_peer_ = 0;
  kick_ = true;
  cv_.notify_all();
}

bool Link::connected_to(uint32_t host_ip) const {
  std::lock_guard<std::mutex> g(mu_);
  return st_.mode == Mode::Connected && st_.host_ip == host_ip;
}

bool Link::lost(uint32_t host_ip, Reason* why) const {
  std::lock_guard<std::mutex> g(mu_);
  if (host_ip == 0 || lost_host_ != host_ip || (st_.mode == Mode::Connected && st_.host_ip == host_ip)) return false;
  if (why) *why = lost_reason_;
  return true;
}

bool Link::host_open(const std::vector<uint8_t>& advert, uint32_t* ip, std::string* err) {
  std::unique_lock<std::mutex> lk(mu_);
  const uint64_t req = ++host_req_;
  want_host_ = true;
  want_advert_ = advert;
  kick_ = true;
  cv_.notify_all();
  const auto limit = std::chrono::milliseconds(cfg_.create_timeout_ms + 3000);
  const bool done = done_cv_.wait_for(lk, limit, [&] { return stop_ || host_done_ >= req; });
  if (!done || stop_ || host_done_ != req) {
    if (host_req_ == req) want_host_ = false;
    if (err) *err = stop_ ? "LDN kapaniyor / the LDN link is closing" : "LDN: ag kurulamadi (zaman asimi) / the network did not come up";
    return false;
  }
  if (!host_ok_) {
    if (err) *err = host_err_;
    return false;
  }
  if (ip) *ip = host_ip_res_;
  return true;
}

void Link::host_advert(const std::vector<uint8_t>& advert) {
  std::lock_guard<std::mutex> g(mu_);
  if (!want_host_ || want_advert_ == advert) return;
  want_advert_ = advert;
  kick_ = true;
  cv_.notify_all();
}

void Link::host_close() {
  std::lock_guard<std::mutex> g(mu_);
  want_host_ = false;
  kick_ = true;
  cv_.notify_all();
}

bool Link::hosting() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_.mode == Mode::Hosting;
}

std::vector<uint8_t> Link::advert() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_.mode == Mode::Hosting ? pub_advert_ : std::vector<uint8_t>();
}

LinkStatus Link::status() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_;
}

std::string Link::local_ip() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_.active && st_.ip ? ip_str(st_.ip) : std::string();
}

bool Link::active() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_.active;
}

int64_t Link::lcid() const {
  std::lock_guard<std::mutex> g(mu_);
  return lcid_;
}

// ---------------------------------------------------------------------------------------------------- the worker

void Link::run() {
  if (sys_.worker_start) sys_.worker_start();
  std::unique_lock<std::mutex> lk(mu_);
  for (;;) {
    cv_.wait_for(lk, std::chrono::milliseconds(cfg_.tick_ms), [&] { return stop_ || kick_; });
    if (stop_) break;
    kick_ = false;
    Want w;
    w.host = want_host_;
    w.advert = want_advert_;
    w.host_req = host_req_;
    w.peer = want_peer_;
    w.conn_req = conn_req_;
    w.scan = want_scan_;
    w.scan_kick = scan_kick_;
    scan_kick_ = false;
    w.release = release_;
    lk.unlock();
    step(w);
    lk.lock();
  }
  lk.unlock();
  teardown("the link ends (app exit)");
}

void Link::step(const Want& w) {
  if (init_ && api_->take_state_event()) on_state_event();
  if (w.host) {
    do_host(w);
  } else {
    host_lost_ = false;   // nobody hosts any more: no network to create again
    if (w.host_req > host_answered_) answer_host(w.host_req, false, 0, "LDN: oda kapatildi / hosting was cancelled");
    if (w.peer) {
      do_connect(w);
    } else {
      if (w.conn_req > conn_answered_) answer_conn(w.conn_req, false, "LDN: baglanti iptal / connect cancelled");
      if (w.scan) {
        do_scan(w);
      } else {
        do_idle(w.release);
        if (w.release && !init_) {   // [v3.1 LDN-7] done: the next idle period waits as before
          std::lock_guard<std::mutex> g(mu_);
          release_ = false;
        }
      }
    }
  }
  update_auto_sleep();
  link_log(false);
  wifi_watch();
  publish();
}

void Link::do_host(const Want& w) {
  if (w.conn_req > conn_answered_) {   // a join while this console hosts: the host's room wins
    answer_conn(w.conn_req, false, "LDN: bu konsol oda kuruyor / this console is hosting a room");
    std::lock_guard<std::mutex> g(mu_);
    if (conn_req_ == w.conn_req) want_peer_ = 0;
  }
  idle_since_ = 0;
  if (mode_ == Mode::Hosting) {
    if (w.advert != cur_advert_) {
      const uint64_t t = now();
      const Rc rc = api_->set_advertise_data(w.advert);
      if (rc == 0) cur_advert_ = w.advert;
      logrc(fmt("SetAdvertiseData (the room changed, %zu bytes)", w.advert.size()).c_str(), rc, t);
    }
    if (w.host_req > host_answered_) answer_host(w.host_req, true, ip_, "");
    return;
  }
  if (host_lost_ && now() < recreate_at_) return;   // the pause before a lost network is created again
  if (mode_ == Mode::Connected) leave_station_network("this console hosts a room");
  if (mode_ == Mode::Station) close_station();
  std::string err;
  bool ok = false;
  Fail fail = Fail::Refused;   // [v3.1 LDN-7] the card's kind (ldn_ui.h)
  Rc fail_rc = 0;
  for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
    if (!ensure_init()) {
      err = "LDN acilamadi / ldn:u could not be opened";
      fail = init_refusal_fail();   // [3.5 LDN-KART] 2203-0017 right after a drop is "try again", not the identity card
      fail_rc = ws_.last_init_rc;
      break;
    }
    uint64_t t = now();
    Rc rc = logrc("OpenAccessPoint", api_->open_access_point(), t);
    if (rc) {
      err = "LDN: erisim noktasi acilamadi / OpenAccessPoint failed (" + rc_text(rc) + ")";
      fail_rc = rc;
      break;
    }
    t = now();
    logrc("SetAdvertiseData (before CreateNetwork)", api_->set_advertise_data(w.advert), t);
    Intent in = cfg_.intent;
    in.lcid = lcid();
    const uint64_t tc = now();
    rc = logrc(fmt("CreateNetwork (LCID %s)", lcid_text(in.lcid).c_str()).c_str(), api_->create_network(in, cfg_.sec), tc);
    if (rc == kRcForeignLcid && in.lcid != -1) {   // plan §4: -1 only as the fallback
      log("the explicit LCID was refused (2203-0097): falling back to -1, the first LCID of the title's NACP");
      {
        std::lock_guard<std::mutex> g(mu_);
        lcid_ = -1;
      }
      t = now();
      logrc("CloseAccessPoint", api_->close_access_point(), t);
      continue;
    }
    if (rc) {
      err = "LDN: ag kurulamadi / CreateNetwork failed (" + rc_text(rc) + ")";
      fail = rc == kRcForeignLcid ? Fail::Identity : rc == kRcControllers ? Fail::Controllers : Fail::Refused;   // [3.5 LDN-KART]
      fail_rc = rc;
      t = now();
      logrc("CloseAccessPoint", api_->close_access_point(), t);
      break;
    }
    State got = State::None;
    if (!wait_state(State::AccessPointCreated, cfg_.create_timeout_ms, &got)) {
      err = std::string("LDN: ag kurulamadi / the network did not come up (state ") + state_name(got) + ")";
      fail = Fail::Timeout;
      t = now();
      if (got == State::AccessPointCreated) logrc("DestroyNetwork", api_->destroy_network(), t);
      t = now();
      logrc("CloseAccessPoint", api_->close_access_point(), t);
      break;
    }
    t = now();
    logrc("SetAdvertiseData (after CreateNetwork)", api_->set_advertise_data(w.advert), t);
    cur_advert_ = w.advert;
    uint32_t ip = 0, mask = 0;
    t = now();
    logrc("GetIpv4Address", api_->ipv4(&ip, &mask), t);
    Network ni;
    if (api_->network_info(&ni) == 0) {
      channel_ = ni.channel;
      link_level_ = ni.link_level;
      node_count_ = ni.node_count;
    }
    const bool recreated = host_lost_;
    const uint32_t old_ip = ip_;
    ip_ = ip;
    mask_ = mask;
    peer_ = ip;
    mode_ = Mode::Hosting;
    host_lost_ = false;
    nodes_.clear();
    ++ws_.creates;
    log(fmt("hosting: network %s in %.0f ms: ip %s mask %s, channel %d, link_level %d, nodes %d/%d, controllers %d, "
            "advert %zu bytes%s",
            recreated ? "created again" : "up", double(now() - tc) / 1000.0, ip_str(ip).c_str(), ip_str(mask).c_str(),
            channel_, link_level_, node_count_, cfg_.sec.node_count_max, sys_.npads ? sys_.npads() : -1, w.advert.size(),
            recreated && old_ip ? (", was " + ip_str(old_ip)).c_str() : ""));
    ok = true;
  }
  if (ok) {
    next_link_log_ = now() + uint64_t(cfg_.link_log_ms) * 1000u;
    if (w.host_req > host_answered_) answer_host(w.host_req, true, ip_, "");
    return;
  }
  ++ws_.create_fail;
  ws_.last_create_fail = fail;
  ws_.last_create_rc = fail_rc;
  ws_.last_fail_npads = sys_.npads ? sys_.npads() : -1;   // [3.5 LDN-KART]
  log("hosting failed: " + err + " [" + fail_name(fail) + "]");
  if (w.host_req > host_answered_) {   // the relay child does not start its server
    answer_host(w.host_req, false, 0, err);
    std::lock_guard<std::mutex> g(mu_);
    if (host_req_ == w.host_req) want_host_ = false;
    host_lost_ = false;
  } else if (host_lost_) {
    recreate_at_ = now() + uint64_t(cfg_.recreate_ms) * 1000u;
    log(fmt("the hosted network is tried again in %d ms", cfg_.recreate_ms));
  } else {
    std::lock_guard<std::mutex> g(mu_);
    want_host_ = false;
  }
}

void Link::do_connect(const Want& w) {
  idle_since_ = 0;
  if (mode_ == Mode::Hosting) leave_ap("this console joins another console's room");
  if (mode_ == Mode::Connected && peer_ == w.peer) {
    if (w.conn_req > conn_answered_) answer_conn(w.conn_req, true, "");
    return;
  }
  if (w.conn_req <= conn_answered_) {
    // nobody waits for this network any more (it was lost or its join failed): a station never joins again by itself
    std::lock_guard<std::mutex> g(mu_);
    if (want_peer_ == w.peer && conn_req_ == w.conn_req) want_peer_ = 0;
    return;
  }
  if (mode_ == Mode::Connected) leave_station_network("joining another network");
  const uint64_t t0 = now();
  std::string err;
  bool ok = false;
  Fail fail = Fail::Refused;   // [v3.1 LDN-7] the card's kind (ldn_ui.h)
  Rc fail_rc = 0;
  do {
    if (!ensure_station()) {
      err = "LDN acilamadi / ldn:u station could not be opened";
      fail = init_refusal_fail();   // [3.5 LDN-KART]
      fail_rc = ws_.last_init_rc;
      break;
    }
    const Found* f = find_host(w.peer);
    // not on the list, or only from an older scan (the network may be gone): one fresh scan first
    if (f == nullptr || now() - f->seen_us > 2u * uint64_t(cfg_.scan_interval_ms) * 1000u) {
      scan_once("join");
      f = find_host(w.peer);
    }
    if (f == nullptr) {
      err = "LDN: odanin agi bulunamadi / the room's network was not found (" + ip_str(w.peer) + ")";
      fail = Fail::NotFound;
      break;
    }
    Network net = f->net;
    log(fmt("connect to %s: channel %d, link_level %d (scan), nodes %d/%d", ip_str(w.peer).c_str(), net.channel,
            net.link_level, net.node_count, net.node_count_max));
    if (net.node_count_max > 0 && net.node_count >= net.node_count_max && now() - f->seen_us > 100u * 1000u) {
      // [3.5 CILA-SWNET L7-1] "full" read from a scan up to ~1.5 s old: one console may have left since. One fresh look before the
      // card (about 0.4 s, only in this case); a scan younger than 0.1 s is as fresh as that look would be
      scan_once("join: full pre-check");
      f = find_host(w.peer);
      if (f == nullptr) {
        err = "LDN: odanin agi bulunamadi / the room's network was not found (" + ip_str(w.peer) + ")";
        fail = Fail::NotFound;
        break;
      }
      net = f->net;
      log(fmt("connect to %s: full pre-check again after a fresh scan: nodes %d/%d", ip_str(w.peer).c_str(), net.node_count,
              net.node_count_max));
    }
    if (net.node_count_max > 0 && net.node_count >= net.node_count_max) {   // [v3.1 LDN-7] 8 consoles: no Connect
      err = fmt("LDN: ag dolu / the network is full (%d/%d consoles)", net.node_count, net.node_count_max);
      fail = Fail::Full;
      break;
    }
    const uint64_t tc = now();
    const Rc rc = logrc("Connect", api_->connect(net, cfg_.sec), tc);
    if (rc) {
      err = "LDN: baglanilamadi / Connect failed (" + rc_text(rc) + ")";
      fail = rc == kRcForeignLcid ? Fail::Identity : rc == kRcControllers ? Fail::Controllers : Fail::Refused;   // [3.5 LDN-KART]
      fail_rc = rc;
      break;
    }
    const int used = static_cast<int>((now() - t0) / 1000u);
    State got = State::None;
    if (!wait_state(State::StationConnected, std::max(0, cfg_.connect_timeout_ms - used), &got)) {
      err = fmt("LDN: %d sn icinde baglanilamadi / not connected within %d s (state %s)", cfg_.connect_timeout_ms / 1000,
                cfg_.connect_timeout_ms / 1000, state_name(got));
      fail = Fail::Timeout;
      break;
    }
    uint32_t ip = 0, mask = 0;
    const uint64_t t = now();
    logrc("GetIpv4Address", api_->ipv4(&ip, &mask), t);
    Network ni;
    uint32_t node0 = 0;
    if (api_->network_info(&ni) == 0) {
      channel_ = ni.channel;
      link_level_ = ni.link_level;
      node_count_ = ni.node_count;
      node0 = ni.host_ip();
    }
    ip_ = ip;
    mask_ = mask;
    peer_ = w.peer;
    mode_ = Mode::Connected;
    ++ws_.connects;
    log(fmt("connected in %.0f ms: ip %s mask %s, host %s, channel %d, link_level %d, nodes %d, controllers %d%s",
            double(now() - tc) / 1000.0, ip_str(ip).c_str(), ip_str(mask).c_str(), ip_str(w.peer).c_str(), channel_,
            link_level_, node_count_, sys_.npads ? sys_.npads() : -1,
            node0 && node0 != w.peer ? (" (node 0 after Connect is " + ip_str(node0) + ")").c_str() : ""));
    ok = true;
  } while (false);
  if (ok) {
    std::lock_guard<std::mutex> g(mu_);
    if (lost_host_ == w.peer) lost_host_ = 0;
  } else {
    ++ws_.connect_fail;
    ws_.last_connect_fail = fail;
    ws_.last_connect_rc = fail_rc;
    ws_.last_fail_npads = sys_.npads ? sys_.npads() : -1;   // [3.5 LDN-KART]
    log("connect failed: " + err + " [" + fail_name(fail) + "]");
    if (mode_ == Mode::Station && init_) {
      State s = State::None;
      if (api_->state(&s) == 0 && s == State::StationConnected) {   // connected after the deadline: leave again
        const uint64_t t = now();
        logrc("Disconnect", api_->disconnect(), t);
      }
    }
    std::lock_guard<std::mutex> g(mu_);
    if (want_peer_ == w.peer && conn_req_ == w.conn_req) want_peer_ = 0;
  }
  next_link_log_ = now() + uint64_t(cfg_.link_log_ms) * 1000u;
  answer_conn(w.conn_req, ok, err);
}

void Link::do_scan(const Want& w) {
  idle_since_ = 0;
  if (mode_ == Mode::Hosting) leave_ap("back to the room list");
  if (mode_ == Mode::Connected) leave_station_network("back to the room list");
  if (!ensure_station()) return;
  const uint64_t t = now();
  if (w.scan_kick || last_scan_ == 0 || t - last_scan_ >= uint64_t(cfg_.scan_interval_ms) * 1000u) scan_once("list");
}

void Link::do_idle(bool release) {
  if (mode_ == Mode::Hosting) leave_ap("nobody hosts any more");
  if (mode_ == Mode::Connected) leave_station_network("nobody is in that room any more");
  if (mode_ == Mode::Station) close_station();
  if (!init_) return;
  if (release) {   // [v3.1 LDN-7] Wi-Fi was picked: no idle wait
    exit_ldn("Wi-Fi was picked on the LAN screen");
    return;
  }
  const uint64_t t = now();
  if (idle_since_ == 0) {
    idle_since_ = t;
    return;
  }
  if (t - idle_since_ >= uint64_t(cfg_.idle_exit_ms) * 1000u) exit_ldn("nothing uses LDN any more");
}

void Link::on_state_event() {
  State s = State::None;
  api_->state(&s);
  Network ni;
  const Rc ri = api_->network_info(&ni);
  if (mode_ == Mode::Hosting) {
    if (s != State::AccessPointCreated) {
      Reason r = Reason::None;
      api_->disconnect_reason(&r);
      ++ws_.losses;
      ws_.last_reason = r;
      log(fmt("the hosted network was lost: state %s, reason %s; its stations lose the room (K1: the host leaving ends "
              "their match); the network is created again in %d ms",
              state_name(s), reason_name(r), cfg_.recreate_ms));
      mode_ = Mode::Idle;   // the access point is gone; ldnExit clears the Error state (S0: the spike only called ldnExit)
      ip_ = 0;
      cur_advert_.clear();
      nodes_.clear();
      exit_ldn("the hosted network was lost");
      host_lost_ = true;
      recreate_at_ = now() + uint64_t(cfg_.recreate_ms) * 1000u;
      return;
    }
    if (ri == 0) {
      std::vector<uint32_t> now_nodes;
      for (size_t i = 1; i < ni.nodes.size(); ++i) {
        if (ni.nodes[i].connected) now_nodes.push_back(ni.nodes[i].ip);
      }
      for (size_t i = 1; i < ni.nodes.size(); ++i) {
        const Node& n = ni.nodes[i];
        if (n.connected && std::find(nodes_.begin(), nodes_.end(), n.ip) == nodes_.end()) {
          log(fmt("station joined: %s \"%s\" (nodes %d/%d)", ip_str(n.ip).c_str(), n.name.c_str(), ni.node_count,
                  cfg_.sec.node_count_max));
        }
      }
      for (uint32_t old : nodes_) {
        if (std::find(now_nodes.begin(), now_nodes.end(), old) == now_nodes.end()) {
          log(fmt("station left: %s (nodes %d/%d; in a match its bomber stands, K1)", ip_str(old).c_str(), ni.node_count,
                  cfg_.sec.node_count_max));
        }
      }
      nodes_ = std::move(now_nodes);
      node_count_ = ni.node_count;
      link_level_ = ni.link_level;
    }
    return;
  }
  if (mode_ == Mode::Connected) {
    if (s != State::StationConnected) {
      Reason r = Reason::None;
      api_->disconnect_reason(&r);
      ++ws_.losses;
      ++ws_.joined_losses;   // [v3.1 LDN-7] the station's card (ldn_ui.h)
      ws_.last_reason = r;
      const char* what = r == Reason::DestroyedByUser     ? "the host closed its network"
                         : r == Reason::DestroyedBySystem ? "the host slept or quit"
                         : r == Reason::SignalLost        ? "the signal was lost"
                                                          : "the network went away";
      log(fmt("the network of %s was lost: state %s, reason %s (%s); the room ends for this console (K1: the host "
              "leaving ends the match)",
              ip_str(peer_).c_str(), state_name(s), reason_name(r), what));
      {
        std::lock_guard<std::mutex> g(mu_);
        lost_host_ = peer_;
        lost_reason_ = r;
        if (want_peer_ == peer_) want_peer_ = 0;
      }
      const uint32_t gone = peer_;   // off the room list at once (a later scan lists it again if it is still there)
      found_w_.erase(std::remove_if(found_w_.begin(), found_w_.end(), [&](const Found& x) { return x.net.host_ip() == gone; }),
                     found_w_.end());
      last_scan_line_.clear();
      ip_ = 0;
      peer_ = 0;
      if (s == State::Station) {
        mode_ = Mode::Station;
      } else if (s == State::Initialized) {
        mode_ = Mode::Idle;
      } else {
        mode_ = Mode::Idle;
        exit_ldn("the joined network was lost");
      }
      return;
    }
    if (ri == 0) {
      node_count_ = ni.node_count;
      link_level_ = ni.link_level;
    }
    return;
  }
  log(fmt("state event: %s in mode %s", state_name(s), mode_name(mode_)));
}

// [3.5 LDN-KART] (LDN-0017) a refusal of Initialize / OpenStation. 2203-0017 is the one seen right after a joined network went
// away and gone on the next try (31f B): it is retried quietly and counts for the identity card only when the run lasts
// kTransientInitMs. Every other refusal counts at once, as before. The Rc is kept either way (the log, the card's detail).
void Link::count_init_refusal(Rc rc) {
  ws_.last_init_rc = rc;
  if (rc == kRcInitTransient) {
    if (init_transient_since_ == 0) init_transient_since_ = now();
    if (now() - init_transient_since_ < uint64_t(cfg_.transient_init_ms) * 1000u) {
      ++ws_.init_transient;
      return;
    }
  }
  ++ws_.init_fail;
}

// the card kind for a join or creation that could not even open ldn:u: a passing 2203-0017 is "try again" (the join / create
// failed card), anything else the identity / permission card as in 3.1
Fail Link::init_refusal_fail() const {
  const bool passing = ws_.last_init_rc == kRcInitTransient && init_transient_since_ != 0 &&
                       now() - init_transient_since_ < uint64_t(cfg_.transient_init_ms) * 1000u;
  return passing ? Fail::Refused : Fail::Identity;
}

bool Link::ensure_init() {
  if (init_) return true;
  if (now() < retry_at_) return false;
  const uint64_t t = now();
  const Rc rc = logrc("Initialize(User)", api_->initialize(), t);
  if (rc) {
    retry_at_ = now() + 2000000u;
    count_init_refusal(rc);   // [v3.1 LDN-7] the identity / permission card (ldn_ui.h); [3.5 LDN-KART] not for a passing 2203-0017
    return false;
  }
  init_transient_since_ = 0;
  init_ = true;
  mode_ = Mode::Idle;
  idle_since_ = 0;
  if (wifi_from_) {
    log("LDN opened again before the internet was back");
    wifi_from_ = 0;
  }
  log(fmt("ldn:u open: LCID %s, scene 0x%04X, controllers %d", lcid_text(lcid()).c_str(), cfg_.intent.scene_id,
          sys_.npads ? sys_.npads() : -1));
  return true;
}

bool Link::ensure_station() {
  if (!ensure_init()) return false;
  if (mode_ == Mode::Station || mode_ == Mode::Connected) return true;
  if (mode_ != Mode::Idle) return false;
  if (now() < retry_at_) return false;
  const uint64_t t = now();
  const Rc rc = logrc("OpenStation", api_->open_station(), t);
  if (rc) {
    retry_at_ = now() + 2000000u;
    count_init_refusal(rc);   // [v3.1 LDN-7] [3.5 LDN-KART]
    return false;
  }
  init_transient_since_ = 0;
  mode_ = Mode::Station;
  last_scan_ = 0;
  return true;
}

void Link::leave_ap(const char* why) {
  log(std::string("closing the hosted network: ") + why);
  // the plan's stop order: DestroyNetwork -> CloseAccessPoint -> (ldnExit when nothing else wants LDN)
  uint64_t t = now();
  logrc("DestroyNetwork", api_->destroy_network(), t);
  t = now();
  logrc("CloseAccessPoint", api_->close_access_point(), t);
  mode_ = Mode::Idle;
  ip_ = mask_ = peer_ = 0;
  cur_advert_.clear();
  nodes_.clear();
  idle_since_ = 0;
}

void Link::leave_station_network(const char* why) {
  log(std::string("leaving the network of ") + ip_str(peer_) + ": " + why);
  const uint64_t t = now();
  logrc("Disconnect", api_->disconnect(), t);
  mode_ = Mode::Station;
  ip_ = mask_ = peer_ = 0;
}

void Link::close_station() {
  const uint64_t t = now();
  logrc("CloseStation", api_->close_station(), t);
  mode_ = Mode::Idle;
  idle_since_ = 0;
}

void Link::exit_ldn(const char* why) {
  const uint64_t t = now();
  api_->exit();
  ++ws_.exits;
  init_ = false;
  mode_ = Mode::Off;
  ip_ = mask_ = peer_ = 0;
  cur_advert_.clear();
  found_w_.clear();
  last_scan_line_.clear();
  idle_since_ = 0;
  log(fmt("ldnExit (%s; %.1f ms); Wi-Fi comes back by itself (nifm)", why, double(now() - t) / 1000.0));
  if (sys_.internet) {
    wifi_from_ = now();
    wifi_next_ = wifi_from_;
  }
}

void Link::teardown(const char* why) {
  if (mode_ == Mode::Hosting) leave_ap(why);
  if (mode_ == Mode::Connected) leave_station_network(why);
  if (mode_ == Mode::Station) close_station();
  if (init_) {
    exit_ldn(why);
    if (sys_.internet) {
      const int i = sys_.internet();
      log(fmt("nifm right after ldnExit: internet %s (the system reconnects Wi-Fi itself, ~2 s in S0)",
              i == 1 ? "yes" : i == 0 ? "not yet" : "unknown"));
    }
  }
  wifi_from_ = 0;
  update_auto_sleep();
  publish();
  // a caller still waiting gets its answer
  std::lock_guard<std::mutex> g(mu_);
  host_done_ = std::max(host_done_, host_req_);
  host_ok_ = false;
  host_err_ = "LDN kapaniyor / the LDN link is closing";
  conn_done_ = std::max(conn_done_, conn_req_);
  conn_ok_ = false;
  conn_err_ = host_err_;
  done_cv_.notify_all();
}

bool Link::wait_state(State want, int timeout_ms, State* got) {
  const uint64_t t0 = now();
  State s = State::None;
  for (;;) {
    if (api_->state(&s) == 0 && s == want) break;
    if (now() - t0 >= uint64_t(timeout_ms) * 1000u) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (got) *got = s;
  log(fmt("state %s after %.1f ms (want %s)", state_name(s), double(now() - t0) / 1000.0, state_name(want)));
  return s == want;
}

bool Link::scan_once(const char* why) {
  Intent f = cfg_.intent;
  f.lcid = lcid();
  std::vector<Network> nets;
  const uint64_t t = now();
  const Rc rc = api_->scan(f, &nets);
  const double ms = double(now() - t) / 1000.0;
  last_scan_ = now();
  if (rc) {
    ++ws_.scan_fail;
    if (ws_.scan_fail == 1 || ws_.scan_fail % 20 == 0) {
      log(fmt("Scan (%s): %s (%.1f ms; failure %llu)", why, rc_text(rc).c_str(), ms,
              static_cast<unsigned long long>(ws_.scan_fail)));
    }
    if (rc == kRcForeignLcid && f.lcid != -1) {
      log("the explicit LCID was refused by Scan (2203-0097): falling back to -1 (plan §4)");
      std::lock_guard<std::mutex> g(mu_);
      lcid_ = -1;
    }
    return false;
  }
  ++ws_.scans;
  const uint64_t t2 = now();
  for (Network& n : nets) {
    if (n.host_ip() == 0) continue;
    auto it = std::find_if(found_w_.begin(), found_w_.end(), [&](const Found& x) { return same_bssid(x.net, n); });
    if (it != found_w_.end()) {
      it->net = std::move(n);
      it->seen_us = t2;
    } else {
      found_w_.push_back(Found{std::move(n), t2});
    }
  }
  found_w_.erase(std::remove_if(found_w_.begin(), found_w_.end(),
                                [&](const Found& x) { return t2 - x.seen_us > uint64_t(cfg_.keep_ms) * 1000u; }),
                 found_w_.end());
  std::sort(found_w_.begin(), found_w_.end(), [](const Found& a, const Found& b) { return a.net.host_ip() < b.net.host_ip(); });
  // logged when the list changes (hosts, node counts, advert sizes); link_level rides along
  std::string key, line;
  for (const Found& x : found_w_) {
    key += fmt("%s/%d/%zu ", ip_str(x.net.host_ip()).c_str(), x.net.node_count, x.net.advert.size());
    line += fmt("; %s ch %d link_level %d nodes %d/%d advert %zu B", ip_str(x.net.host_ip()).c_str(), x.net.channel,
                x.net.link_level, x.net.node_count, x.net.node_count_max, x.net.advert.size());
  }
  if (key != last_scan_line_) {
    last_scan_line_ = key;
    log(fmt("scan (%s, %.0f ms): %zu network(s)%s", why, ms, found_w_.size(), line.c_str()));
  }
  return true;
}

const Found* Link::find_host(uint32_t host_ip) const {
  const Found* best = nullptr;
  for (const Found& f : found_w_) {
    if (f.net.host_ip() == host_ip && (best == nullptr || f.seen_us > best->seen_us)) best = &f;
  }
  return best;
}

void Link::answer_host(uint64_t req, bool ok, uint32_t ip, const std::string& err) {
  publish();   // the caller reads local_ip() at once (the app's CreateRoom carries it)
  std::lock_guard<std::mutex> g(mu_);
  if (req > host_done_) {
    host_done_ = req;
    host_ok_ = ok;
    host_ip_res_ = ip;
    host_err_ = err;
  }
  host_answered_ = std::max(host_answered_, req);
  done_cv_.notify_all();
}

void Link::answer_conn(uint64_t req, bool ok, const std::string& err) {
  publish();
  std::lock_guard<std::mutex> g(mu_);
  if (req > conn_done_) {
    conn_done_ = req;
    conn_ok_ = ok;
    conn_err_ = err;
  }
  conn_answered_ = std::max(conn_answered_, req);
  done_cv_.notify_all();
}

void Link::update_auto_sleep() {
  const bool off = mode_ == Mode::Hosting || mode_ == Mode::Connected;
  if (off == auto_sleep_off_) return;
  auto_sleep_off_ = off;
  if (sys_.auto_sleep) sys_.auto_sleep(off);
  // [v3.1 SWSLEEP] on the console this is the LDN hold on the one auto-sleep owner (auto_sleep_owner.h): a room may still
  // hold auto-sleep off after the network closes, so the release line says only what the network did
  log(off ? "auto-sleep off while the network is open (ruling 130)"
          : "auto-sleep: the network no longer holds it off (the [sleep] line says whether it is back on)");
}

void Link::link_log(bool force) {
  if (mode_ != Mode::Hosting && mode_ != Mode::Connected) return;
  const uint64_t t = now();
  if (!force && t < next_link_log_) return;
  next_link_log_ = t + uint64_t(cfg_.link_log_ms) * 1000u;
  Network ni;
  if (api_->network_info(&ni) == 0) {
    channel_ = ni.channel;
    link_level_ = ni.link_level;
    node_count_ = ni.node_count;
  }
  log(fmt("link: %s, channel %d, link_level %d, nodes %d/%d, controllers %d", mode_name(mode_), channel_, link_level_,
          node_count_, cfg_.sec.node_count_max, sys_.npads ? sys_.npads() : -1));
}

void Link::wifi_watch() {
  if (wifi_from_ == 0 || init_) return;
  const uint64_t t = now();
  if (t < wifi_next_) return;
  wifi_next_ = t + 250000u;
  const int i = sys_.internet ? sys_.internet() : -1;
  const double ms = double(t - wifi_from_) / 1000.0;
  if (i == 1) {
    log(fmt("Wi-Fi: the internet is back %.0f ms after ldnExit (nifm)", ms));
    wifi_from_ = 0;
  } else if (ms > cfg_.wifi_wait_ms) {
    log(fmt("Wi-Fi: no internet %.0f s after ldnExit (nifm status %d)", ms / 1000.0, i));
    wifi_from_ = 0;
  }
}

void Link::publish() {
  std::lock_guard<std::mutex> g(mu_);
  LinkStatus s = ws_;
  s.mode = mode_;
  s.active = init_;
  s.ip = ip_;
  s.mask = mask_;
  s.host_ip = peer_;
  s.channel = channel_;
  s.link_level = link_level_;
  s.node_count = node_count_;
  s.auto_sleep_off = auto_sleep_off_;
  s.wifi_wait = wifi_from_ != 0 && !init_;   // [v3.1 LDN-7]
  st_ = s;
  found_ = found_w_;
  pub_advert_ = mode_ == Mode::Hosting ? cur_advert_ : std::vector<uint8_t>();
}

}  // namespace blt2::switch_host::ldn
