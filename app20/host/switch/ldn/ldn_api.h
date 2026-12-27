// app20/host/switch/ldn/ldn_api.h -- [v3.1 LDN-5] the Switch's Nintendo local wireless (LDN, ldn:u) as the LDN layer sees it
// (bomberman-lt2/docs/release/V31_LDN_PLAN.md §3, §5; PLAN 8.1 rulings 90, 130-132; docs/v31/w1_LDN5.md).
//
// Portable: the libnx backend (ldn_nx.cpp, __SWITCH__ only) and the desk tests' fake implement Api; Link (ldn_link.h) is
// the only caller and calls it from its own worker thread only (ldnScan blocks ~380 ms per call on the console, S0).
// Addresses are IPv4 in host order, as libnx's LdnIpv4Address (169.254.X.1 = 0xA9FEXX01). Results are Horizon Result
// values (0 = success); rc_text() prints them as the spike did ("2203-0097" = module + 2000, description).
// Nothing here is part of the room identity (host/switch/** is outside it, cmake/blt2_app.cmake).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace blt2::switch_host::ldn {

enum class State : int { None = 0, Initialized = 1, AccessPoint = 2, AccessPointCreated = 3, Station = 4,
                         StationConnected = 5, Error = 6 };
enum class Reason : int { None = 0, DisconnectedByUser = 1, DisconnectedBySystem = 2, DestroyedByUser = 3,
                          DestroyedBySystem = 4, Rejected = 5, SignalLost = 6 };
const char* state_name(State s);
const char* reason_name(Reason r);

using Rc = uint32_t;   // a Horizon Result
constexpr Rc rc_make(uint32_t module, uint32_t desc) { return (module & 0x1FF) | ((desc & 0x1FFF) << 9); }
constexpr Rc kRcForeignLcid = rc_make(203, 97);    // 2203-0097: the LCID is not one of the title's (S0 identity matrix)
constexpr Rc kRcPrivateRefused = rc_make(203, 99); // 2203-0099: ldnCreateNetworkPrivate on 5 GHz via ldn:u (S0)
// [3.5 LDN-KART] 2203-0144: CreateNetwork / Connect refused while this console holds more than 2 wireless controllers
// (console session 31f B, ACIK_ISLER KONSOL-31F-B: host with 3 Pro Controllers refused, with 2 it worked; a joiner with a
// Joy-Con pair plus a single Joy-Con refused, with the pair alone it worked). The "2" is the record's inference from those runs.
constexpr Rc kRcControllers = rc_make(203, 144);
// [3.5 LDN-KART] 2203-0017 from Initialize / OpenStation: seen (31f B, console .199) only right after a joined network went away
// (DisconnectedBySystem), twice in a row, and Initialize answered ok on the retry 6.6 s later. A transient refusal, not the
// program-identity refusal the identity card is for; Link counts it only when it lasts (kTransientInitMs).
constexpr Rc kRcInitTransient = rc_make(203, 17);
std::string rc_text(Rc rc);                        // "ok" or "2xxx-yyyy"

std::string ip_str(uint32_t ip);                   // host order -> "a.b.c.d"
bool parse_ip(const std::string& s, uint32_t* ip); // "a.b.c.d" -> host order
inline bool is_link_local(uint32_t ip) { return (ip >> 16) == 0xA9FEu; }   // 169.254/16: every LDN address

// IntentId: LocalCommunicationId (-1 = the title's first, plan §4) and SceneId (16 bits of the room-class static)
struct Intent {
  int64_t lcid = -1;
  uint16_t scene_id = 0;
};

struct Node {
  uint32_t ip = 0;
  bool connected = false;
  std::string name;
};

// One network as a scan or GetNetworkInfo returns it
struct Network {
  Intent intent;
  std::array<uint8_t, 6> bssid{};
  int channel = 0;
  int link_level = 0;
  int node_count = 0;
  int node_count_max = 0;
  std::vector<Node> nodes;          // node 0 is the access point (the host, 169.254.X.1)
  std::vector<uint8_t> advert;      // the host's advertise data (<= 384 bytes)
  std::vector<uint8_t> raw;         // the backend's own record (libnx LdnNetworkInfo): ldnConnect takes it back
  uint32_t host_ip() const { return nodes.empty() ? 0 : nodes[0].ip; }
};

// What CreateNetwork / Connect need besides the intent (plan §4 LCID policy: passphrase per channel, version = net proto)
struct Security {
  std::string passphrase;           // 16..64 bytes; a mismatch fails Connect
  std::string user_name = "Octoblast";
  int lcv = 0;                      // local_communication_version (>= 0)
  int node_count_max = 8;           // host included (plan §2: 8 consoles)
};

class Api {
 public:
  virtual ~Api() = default;
  virtual Rc initialize() = 0;                      // ldnInitialize(User) + the state-change event
  virtual void exit() = 0;                          // the event closed, ldnExit (closes an AP / a station itself)
  virtual Rc state(State* out) = 0;
  virtual Rc open_access_point() = 0;
  virtual Rc close_access_point() = 0;
  virtual Rc set_advertise_data(const std::vector<uint8_t>& data) = 0;
  virtual Rc create_network(const Intent& intent, const Security& sec) = 0;   // channel 0: automatic, 2.4 GHz (plan §3)
  virtual Rc destroy_network() = 0;
  virtual Rc open_station() = 0;
  virtual Rc close_station() = 0;
  virtual Rc scan(const Intent& filter, std::vector<Network>* out) = 0;      // LCID + SceneId filter; blocks (~380 ms)
  virtual Rc connect(const Network& net, const Security& sec) = 0;
  virtual Rc disconnect() = 0;
  virtual Rc ipv4(uint32_t* ip, uint32_t* mask) = 0;
  virtual Rc network_info(Network* out) = 0;
  virtual Rc disconnect_reason(Reason* out) = 0;
  virtual bool take_state_event() = 0;              // the state-change event fired since the last call (and clears it)
};

// The platform around the link: the clock, the log, the applet's auto-sleep, nifm, the controllers, the worker's thread
struct Sys {
  std::function<uint64_t()> now_us;                 // monotonic microseconds
  std::function<void(const std::string&)> log;      // one line, no newline
  std::function<void(bool disabled)> auto_sleep;    // S0 round 2: the host auto-slept. The console: the LDN hold on the one
                                                    // auto-sleep owner ([v3.1 SWSLEEP] auto_sleep_owner.h, with the room's)
  std::function<int()> internet;                    // nifm: 1 connected, 0 not (yet), -1 unknown
  std::function<int()> npads;                       // connected controllers (-1 unknown)
  std::function<void()> worker_start;               // the worker thread's first call (the Switch pins it off core 0)
};

}  // namespace blt2::switch_host::ldn
