// app20/host/switch/ldn/ldn_discovery.cpp -- see ldn_discovery.h.
#include "ldn_discovery.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <set>

namespace blt2::switch_host::ldn {

AdvertRoom advert_room_of(const app::RoomSummary& r) {
  AdvertRoom a;
  a.room_id = r.room_id;
  a.room_name = r.room_name;
  a.host_name = r.host_name;
  a.players = r.player_count;
  a.max_players = r.max_players;
  a.in_game = r.in_game;
  a.party = r.supports_party();
  a.hostmig = r.supports_hostmig();
  a.l_max = r.l_max ? *r.l_max : 0;
  // [3.7 Y-LANESIT] LDN-KATIL-DURUM: the take and the seats the room row offers (empty seats first, as the row names them)
  a.take = r.supports_takeover();
  if (a.take) {
    const int fr = r.free_seats ? *r.free_seats : 0, com = r.com_seats ? *r.com_seats : 0;
    a.take_empty = fr > 0;
    a.take_seats = fr > 0 ? fr : com;
  }
  return a;
}

app::RoomSummary room_summary_of(const AdvertRoom& a, int proto) {
  app::RoomSummary r;
  r.room_id = a.room_id;
  r.room_name = a.room_name;
  r.host_name = a.host_name;
  r.player_count = a.players;
  r.max_players = a.max_players;
  r.in_game = a.in_game;
  r.net_proto = proto;
  r.mode = std::string("lan");
  std::vector<std::string> f;
  if (a.party) f.push_back("party");
  if (a.hostmig) f.push_back(app::kFeatureHostmig);
  if (a.take) f.push_back("takeover");   // [3.7 Y-LANESIT] RoomSummary::supports_takeover
  if (!f.empty()) r.features = f;
  if (a.l_max) r.l_max = a.l_max;
  if (a.take && a.take_seats > 0) {   // absent while none, as the lobby's RoomSummaryExt
    if (a.take_empty) r.free_seats = a.take_seats;
    else r.com_seats = a.take_seats;
  }
  return r;
}

bool ldn_host_of(const std::string& addr, uint32_t* ip) {
  std::string h = addr;
  if (const auto c = h.rfind(':'); c != std::string::npos) h = h.substr(0, c);
  uint32_t v = 0;
  if (!parse_ip(h, &v) || !is_link_local(v)) return false;
  if (ip) *ip = v;
  return true;
}

namespace {

class LdnDiscovery final : public app::LanDiscovery {
 public:
  LdnDiscovery(Link& link, const ClassPrefix& own, std::function<double()> now_s)
      : link_(link), own_(own), now_s_(std::move(now_s)) {}
  ~LdnDiscovery() override { stop(); }

  void start(const std::string& local_ip, int port) override {
    std::lock_guard<std::mutex> g(mu_);
    (void)local_ip;   // no address before a network exists: the scan needs none
    port_ = port;
    if (!started_) {
      link_.log("discovery: LDN scan (LCID + SceneId) instead of the UDP prober; no AP-isolation hint in LDN mode");
    }
    started_ = true;
  }
  void set_enabled(bool on) override {
    bool edge = false;
    {
      std::lock_guard<std::mutex> g(mu_);
      if (!started_ || on == enabled_) return;
      enabled_ = on;
      edge = true;
    }
    if (edge) link_.set_scanning(on);
  }
  void wake() override {
    std::lock_guard<std::mutex> g(mu_);
    if (enabled_) link_.scan_now();
  }
  app::ProbeSnapshot snapshot() const override {
    app::ProbeSnapshot s;
    const LinkStatus st = link_.status();
    s.probes = st.scans;
    const double now = now_s_ ? now_s_() : 0.0;
    std::lock_guard<std::mutex> g(mu_);
    for (const Found& f : link_.networks()) {
      Advert a;
      std::string why;
      const uint32_t host = f.net.host_ip();
      if (!decode_advert(f.net.advert, &a, &why)) {
        note_once(host, "a network of " + ip_str(host) + " has no Octoblast advert (" + why + "): not listed");
        continue;
      }
      if (a.class_prefix != own_) {
        note_once(host, "the network of " + ip_str(host) + " carries another room class (another build): not listed");
        continue;
      }
      app::FoundServer fs;
      fs.addr = ip_str(host) + ":" + std::to_string(a.lobby_port);
      fs.relay_port = a.lobby_port;
      fs.proto = a.proto;
      for (const AdvertRoom& r : a.rooms) fs.rooms.push_back(room_summary_of(r, a.proto));
      // seen_us is the link's clock; the list keeps the app's own (only the age matters)
      const uint64_t t = link_.clock_us();
      const uint64_t age_us = f.seen_us && t > f.seen_us ? t - f.seen_us : 0;
      fs.last_seen_s = now - double(age_us) / 1e6;
      s.servers.push_back(std::move(fs));
    }
    // this console's own server while it hosts (the Wi-Fi prober finds it on loopback too)
    const std::vector<uint8_t> own = link_.advert();
    Advert a;
    if (!own.empty() && decode_advert(own, &a)) {
      app::FoundServer fs;
      fs.addr = "127.0.0.1:" + std::to_string(a.lobby_port ? a.lobby_port : port_);
      fs.relay_port = a.lobby_port;
      fs.proto = a.proto;
      for (const AdvertRoom& r : a.rooms) fs.rooms.push_back(room_summary_of(r, a.proto));
      fs.last_seen_s = now;
      s.servers.push_back(std::move(fs));
    }
    std::sort(s.servers.begin(), s.servers.end(), [](const app::FoundServer& x, const app::FoundServer& y) { return x.addr < y.addr; });
    return s;
  }
  void stop() override {
    bool was = false;
    {
      std::lock_guard<std::mutex> g(mu_);
      was = enabled_;
      enabled_ = false;
    }
    if (was) link_.set_scanning(false);
  }

 private:
  void note_once(uint32_t host, const std::string& line) const {
    if (noted_.insert(host).second) link_.log("discovery: " + line);
  }
  Link& link_;
  ClassPrefix own_;
  std::function<double()> now_s_;
  mutable std::mutex mu_;
  mutable std::set<uint32_t> noted_;
  int port_ = app::kDefaultLobbyPort;
  bool started_ = false;
  bool enabled_ = false;
};

class LdnLobbyClient final : public app::LobbyClient {
 public:
  LdnLobbyClient(std::unique_ptr<app::LobbyClient> inner, Link& link, Route route, std::function<bool()> wireless)
      : inner_(std::move(inner)), link_(link), route_(std::move(route)), wireless_(std::move(wireless)) {}

  app::LobbyResult request(const std::string& addr, int default_port, const app::ClientRequest& req, int retries) override {
    return go(addr, default_port, req, retries, 0);
  }
  app::LobbyResult request_timeout(const std::string& addr, int default_port, const app::ClientRequest& req, int retries,
                                   int timeout_ms) override {
    return go(addr, default_port, req, retries, timeout_ms);
  }

 private:
  using K = app::ClientRequest::Kind;
  static app::LobbyResult fail(const std::string& why) {
    app::LobbyResult r;
    r.ok = false;
    r.error.message = why;
    r.error.hint = app::NetHint::None;
    r.error.not_sent = true;   // nothing reached a server: safe to retry, never applied twice
    return r;
  }
  // [v3.1 CILA2-SW] ruling 145 (L7T-1): the technical detail of a lost local-play network, in the local-play words of the
  // cards (TR / EN, each with the reason)
  static std::string closed_text(Reason why) {
    const std::string r = reason_name(why);
    return "Lokal oyun ağı kapandı (" + r + ") / The local play network closed (" + r + ")";
  }
  // [v3.1 LDN-7] L5-1: what a room poll gets once the room's network is gone (the lobby session ends at once)
  static app::LobbyResult closed(Reason why) {
    app::LobbyResult r;
    r.ok = true;
    r.response.kind = app::ServerResponse::Kind::Error;
    r.response.message = closed_text(why);
    return r;
  }
  app::LobbyResult go(const std::string& addr, int port, const app::ClientRequest& req, int retries, int timeout_ms) {
    uint32_t host = 0;
    if ((wireless_ && !wireless_()) || !ldn_host_of(addr, &host)) return inner(addr, port, req, retries, timeout_ms);
    // [3.7 Y-LANESIT] LDN-KATIL-DURUM: a newcomer's "Katıl / Yerine geç" (SpectateRoom mode "take"; an LDN room is never
    // watchable) and a returning player's RejoinRoom reach the room without a lobby seat, so they connect too
    const bool spect_contact = req.kind == K::SpectateRoom || req.kind == K::RejoinRoom;
    const bool first_contact = req.kind == K::JoinRoom || req.kind == K::ListRooms || spect_contact;
    bool opened = false;
    if (!link_.connected_to(host)) {
      Reason why = Reason::None;
      if (!first_contact) {
        if (link_.lost(host, &why)) {
          if (req.kind == K::PollRoom) return closed(why);   // [v3.1 LDN-7] L5-1
          return fail(closed_text(why));
        }
        return fail("LDN: bu odanin agina bagli degil / not connected to this room's network");
      }
      std::string err;
      if (!link_.connect(host, &err)) return fail(err);
      opened = true;
    }
    app::LobbyResult r = inner(addr, port, req, retries, timeout_ms);
    // leaving the room = Disconnect; a refused join or a bare room list leaves the network again too, so the LAN list
    // keeps scanning
    const bool joined = req.kind == K::JoinRoom && r.ok && r.response.kind == app::ServerResponse::Kind::JoinedRoom;
    // [3.7 Y-LANESIT] a SpectateRoom / RejoinRoom that connected owns the network until its LeaveSpectate (the newcomer's or
    // returning player's view ends: it holds no lobby seat); a refused one leaves at once. A station that was connected
    // already (a member whose own session dropped) keeps its network: its lobby seat's polls go on.
    const bool spect_ok = spect_contact && r.ok && r.response.kind == app::ServerResponse::Kind::Spectating;
    if (opened && spect_ok) spect_owned_ = true;
    if (joined) spect_owned_ = false;
    const bool spect_done = (spect_contact && opened && !spect_ok) || (req.kind == K::LeaveSpectate && spect_owned_.load());
    if (req.kind == K::LeaveRoom || req.kind == K::ListRooms || (req.kind == K::JoinRoom && !joined) || spect_done) {
      spect_owned_ = false;
      link_.disconnect();
    }
    return r;
  }
  app::LobbyResult inner(const std::string& addr, int port, const app::ClientRequest& req, int retries, int timeout_ms) {
    const std::string to = route_ ? route_(addr) : addr;
    return timeout_ms > 0 ? inner_->request_timeout(to, port, req, retries, timeout_ms) : inner_->request(to, port, req, retries);
  }
  std::unique_ptr<app::LobbyClient> inner_;
  Link& link_;
  Route route_;
  std::function<bool()> wireless_;
  std::atomic<bool> spect_owned_{false};   // [3.7 Y-LANESIT] the network was opened for a SpectateRoom / RejoinRoom
};

// [v3.1 LDN-7] see make_selectable_discovery (main thread: the app's tick and snapshot)
class SelectableDiscovery final : public app::LanDiscovery {
 public:
  SelectableDiscovery(Link& link, std::unique_ptr<app::LanDiscovery> ldn, std::unique_ptr<app::LanDiscovery> wifi,
                      std::function<bool()> wireless, std::function<double()> now_s)
      : link_(link), ldn_(std::move(ldn)), wifi_(std::move(wifi)), wireless_(std::move(wireless)), now_s_(std::move(now_s)) {}
  ~SelectableDiscovery() override { stop(); }

  void start(const std::string& local_ip, int port) override {
    wifi_->start(local_ip, port);
    ldn_->start(local_ip, port);
  }
  void set_enabled(bool on) override {
    want_ = on;
    apply();
  }
  void wake() override {
    apply();
    if (wireless_()) ldn_->wake();
    else if (!held_) wifi_->wake();   // as without the selector (the prober also probes once when woken while off)
  }
  // the app's tick calls set_enabled() every frame, which applies a change of the selector
  app::ProbeSnapshot snapshot() const override { return wireless_() ? ldn_->snapshot() : wifi_->snapshot(); }
  void stop() override {
    wifi_->stop();
    ldn_->stop();
    wifi_on_ = false;
  }

 private:
  void apply() {
    const bool w = wireless_();
    ldn_->set_enabled(want_ && w);
    bool hold = false, resumed = false;
    if (!w) {
      const LinkStatus st = link_.status();
      const double now = now_s_ ? now_s_() : 0.0;
      const bool radio_busy = st.active || st.wifi_wait;
      if (!radio_busy) hold_done_ = false;   // the radio is free: a later Kablosuz -> Wi-Fi waits again
      hold = radio_busy && !hold_done_;
      if (hold) {
        if (held_since_ < 0) {
          held_since_ = now;
          link_.log(st.active ? "discovery: Wi-Fi picked; the Wi-Fi prober waits until ldn:u is closed and the internet is back"
                              : "discovery: Wi-Fi picked; the Wi-Fi prober waits until the internet is back");
        }
        if (now - held_since_ >= kWifiHoldS) hold = false;
      }
      if (!hold && held_since_ >= 0) {
        char b[96];
        std::snprintf(b, sizeof b, "discovery: the Wi-Fi prober runs again (%.1f s after Wi-Fi was picked)", now - held_since_);
        link_.log(b);
        held_since_ = -1;
        resumed = true;
        hold_done_ = true;   // no second wait while the radio is still busy (the kWifiHoldS cap)
      }
    } else {
      held_since_ = -1;
      hold_done_ = false;
    }
    held_ = hold;
    const bool on = want_ && !w && !hold;
    if (on != wifi_on_) {
      wifi_on_ = on;
      wifi_->set_enabled(on);
    }
    if (on && resumed) wifi_->wake();   // back from Kablosuz: probe now, the list is empty
  }
  Link& link_;
  std::unique_ptr<app::LanDiscovery> ldn_, wifi_;
  std::function<bool()> wireless_;
  std::function<double()> now_s_;
  bool want_ = false;
  bool wifi_on_ = false;
  bool held_ = false;   // the prober waits for the radio (after Kablosuz)
  bool hold_done_ = false;
  double held_since_ = -1;
};

}  // namespace

std::unique_ptr<app::LanDiscovery> make_discovery(Link& link, const ClassPrefix& own_class, std::function<double()> now_s) {
  return std::make_unique<LdnDiscovery>(link, own_class, std::move(now_s));
}

std::unique_ptr<app::LobbyClient> make_lobby_client(std::unique_ptr<app::LobbyClient> inner, Link& link, Route route,
                                                    std::function<bool()> wireless) {
  return std::make_unique<LdnLobbyClient>(std::move(inner), link, std::move(route), std::move(wireless));
}

std::unique_ptr<app::LanDiscovery> make_selectable_discovery(Link& link, std::unique_ptr<app::LanDiscovery> ldn,
                                                             std::unique_ptr<app::LanDiscovery> wifi,
                                                             std::function<bool()> wireless, std::function<double()> now_s) {
  return std::make_unique<SelectableDiscovery>(link, std::move(ldn), std::move(wifi), std::move(wireless), std::move(now_s));
}

}  // namespace blt2::switch_host::ldn
