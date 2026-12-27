// app20/host/switch/ldn/ldn_link.h -- [v3.1 LDN-5] item (1): the LDN link, a state machine on its own worker thread
// (V31_LDN_PLAN §5; docs/v31/w1_LDN5.md §2).
//
// Every ldn:u call of the process happens on this worker (ldnScan blocks ~380 ms per call, S0: never on the main or the
// game thread). Other threads only say what they want and read the published status:
//   * hosting (the relay child, lan_host_switch.cpp):  host_open() -> OpenAccessPoint, SetAdvertiseData, CreateNetwork
//     (automatic 2.4 GHz channel; 5 GHz is refused via ldn:u, 2203-0099), before any socket of the server exists;
//     host_advert() when the room changes; host_close() -> DestroyNetwork -> CloseAccessPoint -> (nothing else wants
//     LDN) ldnExit. A hosted network the system destroyed (sleep: state Error, S0) is created again after a pause.
//   * joining (the lobby client wrapper, ldn_lobby.h): connect(host) -> Connect to the scanned network of that host and
//     wait <= 5 s for StationConnected; disconnect() when the room is left.
//   * discovery (the LAN screen, ldn_discovery.h): set_scanning() -> OpenStation and a filtered Scan (LCID + SceneId)
//     every ~1.5 s; networks() is the latest list.
// Priority host > join > scan. Nothing wanted for idle_exit_ms: ldnExit, and the time until nifm reports the internet
// again is logged (item 9; S0: ~2.0 s). While a network is open (host or connected station) the applet's auto-sleep is
// off (item 10, ruling 130), restored when it closes and when the link ends. The state-change event and the disconnect
// reason are logged and published (lost()): the lobby wrapper then fails that host's requests at once, so the app's
// existing rules end the room (8 failed polls) and the match (the relay link's K1 timeout); K1 itself is the relay's.
// Every call's Result, the channel, link_level and the controller count are logged (items 7, 12) for LDN-6 / LDN-8.
// Portable (std::thread); the host tests drive it with a fake Api.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ldn_api.h"

namespace blt2::switch_host::ldn {

// [3.5 LDN-KART] a run of 2203-0017 refusals of Initialize / OpenStation (kRcInitTransient) counts for the identity card only
// once it has lasted this long; right after a lost network it clears by itself (31f B, console .199).
constexpr int kTransientInitMs = 10000;

struct LinkConfig {
  Intent intent;                   // plan §4: the program ID (or -1) and 16 bits of the room-class static
  Security sec;                    // passphrase per channel, local_communication_version = net proto
  int scan_interval_ms = 1500;     // item (3)
  int connect_timeout_ms = 5000;   // item (4)
  int create_timeout_ms = 3000;    // S0 G2: CreateNetwork took ~0.6 s
  int idle_exit_ms = 2000;         // nothing wants LDN for this long: ldnExit (Wi-Fi comes back ~2 s later)
  int wifi_wait_ms = 15000;        // how long the internet's return is watched after ldnExit
  int link_log_ms = 10000;         // while a network is open: channel, link_level, nodes, controllers
  int keep_ms = 8000;              // a network not seen for this long leaves the list (one missed scan is not "gone")
  int recreate_ms = 3000;          // a hosted network the system destroyed is created again after this pause
  int transient_init_ms = kTransientInitMs;   // [3.5 LDN-KART] how long a run of 2203-0017 refusals may last before it counts
  int tick_ms = 50;
};

enum class Mode : int { Off = 0, Idle = 1, Station = 2, Hosting = 3, Connected = 4 };
const char* mode_name(Mode m);

struct Found {
  Network net;
  uint64_t seen_us = 0;
};

// [v3.1 LDN-7] why the last join or room creation failed (the UI's cards, ldn_ui.h)
enum class Fail : int { None = 0, NotFound = 1, Full = 2, Timeout = 3, Refused = 4, Identity = 5,
                        Controllers = 6 };   // [3.5 LDN-KART] 2203-0144: too many wireless controllers on this console
const char* fail_name(Fail f);

struct LinkStatus {
  Mode mode = Mode::Off;
  bool active = false;             // ldn:u is open: LDN is in use (no 8.8.8.8 trick, item 6)
  uint32_t ip = 0, mask = 0;       // this console's LDN address (0 = none)
  uint32_t host_ip = 0;            // the network's host (own address while hosting)
  int channel = 0, link_level = -1, node_count = 0;
  Reason last_reason = Reason::None;
  bool auto_sleep_off = false;
  uint64_t scans = 0, scan_fail = 0, creates = 0, create_fail = 0, connects = 0, connect_fail = 0, losses = 0, exits = 0;
  // [v3.1 LDN-7] for the UI (ldn_ui.h): Initialize / OpenStation refusals (the identity / permission card), the kind of the
  // last failed join and creation, the losses of a joined network (a station's; `losses` counts the hosted ones too) and
  // the time between ldnExit and the internet's return (the Wi-Fi prober waits for it)
  uint64_t init_fail = 0;
  Rc last_init_rc = 0;
  uint64_t init_transient = 0;     // [3.5 LDN-KART] passing 2203-0017 refusals of Initialize / OpenStation (no card)
  Fail last_connect_fail = Fail::None, last_create_fail = Fail::None;
  Rc last_connect_rc = 0, last_create_rc = 0;
  uint64_t joined_losses = 0;
  int last_fail_npads = -1;        // [3.5 LDN-KART] connected controllers when the last join / creation failed (-1 unknown)
  bool wifi_wait = false;
};

class Link {
 public:
  Link(std::unique_ptr<Api> api, Sys sys, LinkConfig cfg);
  ~Link();   // the worker tears down (DestroyNetwork -> CloseAccessPoint / Disconnect -> CloseStation -> ldnExit)
  Link(const Link&) = delete;
  Link& operator=(const Link&) = delete;

  // ---- station
  void set_scanning(bool on);      // a rising edge also leaves a network nobody joins any more (no join waiting)
  void scan_now();
  // [v3.1 LDN-7] the player picked Wi-Fi: once nothing wants LDN, ldnExit at once instead of after idle_exit_ms
  void release_now();
  std::vector<Found> networks() const;
  // Blocking (a lobby worker thread): StationConnected to the scanned network whose host is `host_ip`.
  bool connect(uint32_t host_ip, std::string* err);
  void disconnect();
  bool connected_to(uint32_t host_ip) const;
  // The network of `host_ip` was lost (the host destroyed it, slept, the signal went) and not joined again.
  bool lost(uint32_t host_ip, Reason* why) const;
  // ---- host
  // Blocking (the relay child's caller): the network is up (AccessPointCreated) with `advert`; `ip` = its 169.254.X.1.
  bool host_open(const std::vector<uint8_t>& advert, uint32_t* ip, std::string* err);
  void host_advert(const std::vector<uint8_t>& advert);   // SetAdvertiseData when it differs
  void host_close();
  bool hosting() const;
  std::vector<uint8_t> advert() const;   // what the hosted network advertises now (empty when not hosting)
  // ---- both
  LinkStatus status() const;
  std::string local_ip() const;    // the LDN address while one exists, else "" (LDN in use or not: see active())
  bool active() const;
  int64_t lcid() const;            // the LCID in use (the explicit one, or -1 after a refusal, plan §4)
  uint64_t clock_us() const { return sys_.now_us(); }   // the link's clock (Found::seen_us)
  void log(const std::string& line) const;

 private:
  struct Want {
    bool host = false;
    std::vector<uint8_t> advert;
    uint64_t host_req = 0;
    uint32_t peer = 0;
    uint64_t conn_req = 0;
    bool scan = false;
    bool scan_kick = false;
    bool release = false;   // [v3.1 LDN-7]
  };
  void run();
  void step(const Want& w);
  void do_host(const Want& w);
  void do_connect(const Want& w);
  void do_scan(const Want& w);
  void do_idle(bool release = false);   // [v3.1 LDN-7] release: ldnExit without the idle wait
  void on_state_event();
  bool ensure_init();
  void count_init_refusal(Rc rc);          // [3.5 LDN-KART]
  Fail init_refusal_fail() const;          // [3.5 LDN-KART]
  bool ensure_station();
  void leave_ap(const char* why);
  void leave_station_network(const char* why);
  void close_station();
  void exit_ldn(const char* why);
  void teardown(const char* why);
  bool wait_state(State want, int timeout_ms, State* got);
  bool scan_once(const char* why);
  const Found* find_host(uint32_t host_ip) const;   // worker only (found_w_)
  void answer_host(uint64_t req, bool ok, uint32_t ip, const std::string& err);
  void answer_conn(uint64_t req, bool ok, const std::string& err);
  void update_auto_sleep();
  void link_log(bool force);
  void wifi_watch();
  void publish();
  Rc logrc(const char* what, Rc rc, uint64_t t0);
  uint64_t now() const;

  std::unique_ptr<Api> api_;
  Sys sys_;
  LinkConfig cfg_;

  // worker state (the worker thread only)
  bool init_ = false;
  Mode mode_ = Mode::Off;
  std::vector<uint8_t> cur_advert_;
  uint32_t ip_ = 0, mask_ = 0, peer_ = 0;
  int channel_ = 0, link_level_ = -1, node_count_ = 0;
  std::vector<uint32_t> nodes_;      // the hosted network's connected stations (joins / leaves are logged)
  uint64_t last_scan_ = 0, idle_since_ = 0, next_link_log_ = 0, recreate_at_ = 0, wifi_from_ = 0, wifi_next_ = 0;
  bool host_lost_ = false;
  bool auto_sleep_off_ = false;
  std::vector<Found> found_w_;
  std::string last_scan_line_;
  uint64_t host_answered_ = 0, conn_answered_ = 0;
  uint64_t retry_at_ = 0;            // a failed Initialize / OpenStation is tried again after 2 s
  uint64_t init_transient_since_ = 0; // [3.5 LDN-KART] the first of a run of 2203-0017 refusals (0 = none running)
  LinkStatus ws_;                    // the counters and the last reason (published by publish())

  // shared (mu_)
  mutable std::mutex mu_;
  std::condition_variable cv_, done_cv_;
  bool stop_ = false, kick_ = false;
  bool want_host_ = false;
  std::vector<uint8_t> want_advert_;
  uint64_t host_req_ = 0, host_done_ = 0;
  bool host_ok_ = false;
  uint32_t host_ip_res_ = 0;
  std::string host_err_;
  uint32_t want_peer_ = 0;
  uint64_t conn_req_ = 0, conn_done_ = 0;
  bool conn_ok_ = false;
  std::string conn_err_;
  bool want_scan_ = false, scan_kick_ = false;
  bool release_ = false;             // [v3.1 LDN-7] release_now()
  uint32_t lost_host_ = 0;
  Reason lost_reason_ = Reason::None;
  int64_t lcid_ = -1;
  LinkStatus st_;
  std::vector<Found> found_;
  std::vector<uint8_t> pub_advert_;
  std::thread th_;
};

}  // namespace blt2::switch_host::ldn
