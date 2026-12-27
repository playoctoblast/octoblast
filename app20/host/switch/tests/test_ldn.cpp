// app20/host/switch/tests/test_ldn.cpp -- [v3.1 LDN-5] the Switch LDN layer (host/switch/ldn/, docs/v31/w1_LDN5.md) on the
// desk with a fake ldn:u ("the air": several fake consoles that host, scan, join, leave, sleep):
//   1. the advert: round trip, caps at UTF-8 boundaries, oversize, every malformed form refused, class prefix / SceneId;
//   2. the LCID policy, the passphrases, the link configuration;
//   3. the link: create, scan (on the worker only), connect, disconnect, host loss (DestroyedByUser), host sleep
//      (DestroyedBySystem; the host comes back in Error and creates the network again), connect timeout / not found,
//      the LCID fallback, idle ldnExit and the Wi-Fi return, the stop order, auto-sleep;
//   4. discovery (FoundServer{169.254.X.1:port, rooms}, another build left out, the own server on loopback, no hint) and
//      the lobby client wrapper (connect on the first join, fail fast, LeaveRoom = Disconnect, other addresses untouched);
//   5. the relay child in LDN mode (network before the server, LDN address advertised, hostmig off, the stop order);
//   6. two real AppMachines as Switches with "ldnlan": one hosts, the other finds the room by scan, joins, chats, both get
//      the match, the room has no host migration; leave = Disconnect; "LAN sunucusunu kapat" closes the network.
//   7. [v3.1 LDN-7] the LAN screen's Wi-Fi | Kablosuz selector (ldn/ldn_ui.h) on AppMachines wired as main_switch.cpp:
//      Wi-Fi by default with no ldn:u call, the switch both ways (release_now, the Wi-Fi prober's wait), leaving the
//      screen, the Kablosuz rows (badge, link level), a lost host ends the room at once (L5-1) with its card, and the
//      cards: full, identity (ldn:u refused / LCID -1), ldn_mitm, a failed join and creation; an idle LDN server stops.
//   8. [v3.1 LDN-7T] ruling 139: the cards carry the owner's final texts byte for byte, and the shipped default
//      (BLT2_SWITCH_LDN ON, read from ../CMakeLists.txt) shows the selector on every NRO name and opens it on Wi-Fi.
//   9. [v3.1 SWSLEEP] the link's auto-sleep hold on the one owner with the room's (auto_sleep_owner.h), both orders.
// The fake's TCP side: the station's requests to 169.254.X.1:port go to 127.0.0.1:port (the route of the wrapper).
// Ports: LDN_TEST_PORT (default 29740) and the next ones. `test_ldn [filter]`.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"   // mono_s
#include "auto_sleep_owner.h"   // [v3.1 SWSLEEP] case 9: the LDN hold on the one auto-sleep owner
#include "hosting_knobs.h"   // [v3.1 LDN-7T] main_switch.cpp's selector knob (ruling 139)
#include "lan_host_switch.h"
#include "ldn/ldn_mode.h"
#include "ldn/ldn_ui.h"   // [v3.1 LDN-7]
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
using namespace blt2::switch_host::ldn;
namespace fs = std::filesystem;
namespace lan_host = blt2::switch_host::lan_host;
// app has its own LReason (storage) and LState names: the LDN ones by alias
using LReason = blt2::switch_host::ldn::Reason;
using LState = blt2::switch_host::ldn::State;

namespace {

int port_base() {
  if (const char* e = std::getenv("LDN_TEST_PORT")) {
    const int p = std::atoi(e);
    if (p > 0 && p < 65500) return p;
  }
  return 29740;
}

template <class Pred>
bool wait_for(Pred pred, int timeout_ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

uint64_t now_us() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

const std::string kStatic = "8d6f8214296cd2a0cb797ee7aec2bdc9e951fcc1da60e47ad7d8e3d3a60d0c91";
const std::string kOtherStatic = "1e13d4a300000000000000000000000000000000000000000000000000000000";
constexpr int64_t kTestTitle = 0x056EC342EFC20000ll;   // the TEST forwarder (S0)
constexpr Rc kRcBadState = rc_make(203, 32);
constexpr Rc kRcGone = rc_make(203, 64);

// ------------------------------------------------------------------------------------------------ the fake air

struct Console;
struct FakeNet {
  uint32_t id = 0;
  uint8_t x = 0;
  Intent intent;
  std::string pass;
  std::vector<uint8_t> advert;
  Console* host = nullptr;
  std::vector<Console*> stations;
  bool alive = true;
  uint32_t host_ip() const { return 0xA9FE0001u | (uint32_t(x) << 8); }
};

struct Console {
  std::string name;
  int64_t nacp_lcid = kTestTitle;
  LState state = LState::None;
  LReason reason = LReason::None;
  bool event = false;
  std::shared_ptr<FakeNet> net;
  uint32_t ip = 0;
  std::vector<uint8_t> advert;
  bool connect_never = false;      // Connect "succeeds" but StationConnected never comes
  Rc create_rc = 0;                // [v3.1 LDN-7] CreateNetwork answers this (0 = as usual)
  Rc connect_rc = 0;               // [3.5 LDN-KART] Connect answers this (0 = as usual)
  Rc init_rc = 0;                  // [3.5 LDN-KART] Initialize answers this (0 = as usual)
  uint64_t exit_at = 0;
  std::set<std::thread::id> scan_threads;
  int scans = 0;
  int auto_sleep_off = 0, auto_sleep_on = 0;
  bool auto_sleep = false;
};

struct Air {
  std::mutex mu;
  std::vector<std::shared_ptr<FakeNet>> nets;
  std::vector<std::string> calls;
  std::vector<std::string> logs;
  uint32_t next_id = 1;
  uint8_t next_x = 10;
  int scan_ms = 20;
  bool report_full = false;        // [v3.1 LDN-7] every network reports 8/8 nodes (the full card)

  void note(Console& c, const std::string& call) { calls.push_back(c.name + ":" + call); }
  void destroy(FakeNet& n, LReason why) {
    n.alive = false;
    for (Console* s : n.stations) {
      s->state = LState::Station;
      s->reason = why;
      s->event = true;
      s->net.reset();
      s->ip = 0;
    }
    n.stations.clear();
  }
  // the host console sleeps: its stations see DestroyedBySystem, the host comes back in state Error (S0 round 2)
  void sleep_host(Console& h) {
    std::lock_guard<std::mutex> g(mu);
    if (h.net) destroy(*h.net, LReason::DestroyedBySystem);
    h.net.reset();
    h.ip = 0;
    h.state = LState::Error;
    h.event = true;
    calls.push_back(h.name + ":(sleep)");
  }
  std::vector<std::string> calls_of(const std::string& who) {
    std::lock_guard<std::mutex> g(mu);
    std::vector<std::string> v;
    for (const auto& c : calls) {
      if (c.compare(0, who.size() + 1, who + ":") == 0) v.push_back(c.substr(who.size() + 1));
    }
    return v;
  }
  bool logged(const std::string& part) {
    std::lock_guard<std::mutex> g(mu);
    return std::any_of(logs.begin(), logs.end(), [&](const std::string& l) { return l.find(part) != std::string::npos; });
  }
};

class FakeApi final : public Api {
 public:
  FakeApi(Air& air, Console& c) : air_(air), c_(c) {}
  Rc initialize() override {
    G g(air_.mu);
    air_.note(c_, "Initialize");
    if (c_.init_rc) return c_.init_rc;
    if (c_.state != LState::None) return kRcBadState;
    c_.state = LState::Initialized;
    c_.reason = LReason::None;
    return 0;
  }
  void exit() override {
    G g(air_.mu);
    air_.note(c_, "Exit");
    leave_locked();
    c_.state = LState::None;
    c_.exit_at = now_us();
  }
  Rc state(LState* out) override {
    G g(air_.mu);
    *out = c_.state;
    return 0;
  }
  Rc open_access_point() override {
    G g(air_.mu);
    air_.note(c_, "OpenAccessPoint");
    if (c_.state != LState::Initialized) return kRcBadState;
    c_.state = LState::AccessPoint;
    return 0;
  }
  Rc close_access_point() override {
    G g(air_.mu);
    air_.note(c_, "CloseAccessPoint");
    if (c_.state != LState::AccessPoint && c_.state != LState::AccessPointCreated) return kRcBadState;
    if (c_.net) air_.destroy(*c_.net, LReason::DestroyedByUser);
    c_.net.reset();
    c_.ip = 0;
    c_.state = LState::Initialized;
    return 0;
  }
  Rc set_advertise_data(const std::vector<uint8_t>& d) override {
    G g(air_.mu);
    air_.note(c_, "SetAdvertiseData");
    if (c_.state != LState::AccessPoint && c_.state != LState::AccessPointCreated) return kRcBadState;
    if (d.size() > kAdvertMax) return rc_make(203, 22);
    c_.advert = d;
    if (c_.net) c_.net->advert = d;
    return 0;
  }
  Rc create_network(const Intent& in, const Security& sec) override {
    G g(air_.mu);
    air_.note(c_, "CreateNetwork");
    if (c_.state != LState::AccessPoint) return kRcBadState;
    if (c_.create_rc) return c_.create_rc;
    Intent r = in;
    if (r.lcid == -1) r.lcid = c_.nacp_lcid;   // ldn: -1 = the title's first LCID
    else if (r.lcid != c_.nacp_lcid) return kRcForeignLcid;
    auto n = std::make_shared<FakeNet>();
    n->id = air_.next_id++;
    n->x = air_.next_x++;
    n->intent = r;
    n->pass = sec.passphrase;
    n->advert = c_.advert;
    n->host = &c_;
    air_.nets.push_back(n);
    c_.net = n;
    c_.ip = n->host_ip();
    c_.state = LState::AccessPointCreated;
    return 0;
  }
  Rc destroy_network() override {
    G g(air_.mu);
    air_.note(c_, "DestroyNetwork");
    if (c_.state != LState::AccessPointCreated) return kRcBadState;
    if (c_.net) air_.destroy(*c_.net, LReason::DestroyedByUser);
    c_.net.reset();
    c_.ip = 0;
    c_.state = LState::AccessPoint;
    return 0;
  }
  Rc open_station() override {
    G g(air_.mu);
    air_.note(c_, "OpenStation");
    if (c_.state != LState::Initialized) return kRcBadState;
    c_.state = LState::Station;
    return 0;
  }
  Rc close_station() override {
    G g(air_.mu);
    air_.note(c_, "CloseStation");
    if (c_.state != LState::Station && c_.state != LState::StationConnected) return kRcBadState;
    leave_locked();
    c_.state = LState::Initialized;
    return 0;
  }
  Rc scan(const Intent& f, std::vector<Network>* out) override {
    {
      G g(air_.mu);
      c_.scan_threads.insert(std::this_thread::get_id());
      if (c_.state != LState::Station && c_.state != LState::StationConnected && c_.state != LState::AccessPointCreated) {
        return kRcBadState;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(air_.scan_ms));   // ldnScan blocks (~380 ms on the console)
    G g(air_.mu);
    ++c_.scans;
    const int64_t want = f.lcid == -1 ? c_.nacp_lcid : f.lcid;
    if (want != c_.nacp_lcid) return kRcForeignLcid;
    out->clear();
    for (const auto& n : air_.nets) {
      if (!n->alive || n->host == &c_ || n->intent.lcid != want || n->intent.scene_id != f.scene_id) continue;
      out->push_back(info_locked(*n));
    }
    return 0;
  }
  Rc connect(const Network& net, const Security& sec) override {
    G g(air_.mu);
    air_.note(c_, "Connect");
    if (c_.state != LState::Station) return kRcBadState;
    if (c_.connect_rc) return c_.connect_rc;
    if (net.raw.size() != 4) return kRcGone;
    uint32_t id = 0;
    std::memcpy(&id, net.raw.data(), 4);
    for (const auto& n : air_.nets) {
      if (n->id != id) continue;
      if (!n->alive) return kRcGone;
      if (n->pass != sec.passphrase) return rc_make(203, 65);
      if (c_.connect_never) return 0;
      n->stations.push_back(&c_);
      c_.net = n;
      c_.ip = (n->host_ip() & 0xFFFFFF00u) | uint32_t(1 + n->stations.size());
      c_.state = LState::StationConnected;
      n->host->event = true;
      return 0;
    }
    return kRcGone;
  }
  Rc disconnect() override {
    G g(air_.mu);
    air_.note(c_, "Disconnect");
    if (c_.state != LState::StationConnected) return kRcBadState;
    leave_locked();
    c_.state = LState::Station;
    c_.reason = LReason::DisconnectedByUser;
    return 0;
  }
  Rc ipv4(uint32_t* ip, uint32_t* mask) override {
    G g(air_.mu);
    *ip = c_.ip;
    *mask = c_.ip ? 0xFFFFFF00u : 0;
    return c_.ip ? 0 : kRcBadState;
  }
  Rc network_info(Network* out) override {
    G g(air_.mu);
    if (!c_.net) return kRcBadState;
    *out = info_locked(*c_.net);
    return 0;
  }
  Rc disconnect_reason(LReason* out) override {
    G g(air_.mu);
    *out = c_.reason;
    return 0;
  }
  bool take_state_event() override {
    G g(air_.mu);
    const bool e = c_.event;
    c_.event = false;
    return e;
  }

 private:
  using G = std::lock_guard<std::mutex>;
  void leave_locked() {
    if (c_.net && c_.net->host == &c_) {
      air_.destroy(*c_.net, LReason::DestroyedByUser);
    } else if (c_.net) {
      auto& v = c_.net->stations;
      v.erase(std::remove(v.begin(), v.end(), &c_), v.end());
      if (c_.net->host) c_.net->host->event = true;
    }
    c_.net.reset();
    c_.ip = 0;
  }
  Network info_locked(const FakeNet& n) const {
    Network r;
    r.intent = n.intent;
    r.bssid = {0x02, 0, 0, 0, 0, n.x};
    r.channel = 11;
    r.link_level = 3;
    r.node_count = air_.report_full ? 8 : 1 + static_cast<int>(n.stations.size());
    r.node_count_max = 8;
    r.nodes.resize(8);
    r.nodes[0] = Node{n.host_ip(), true, "Octoblast"};
    for (size_t i = 0; i < n.stations.size() && i < 7; ++i) r.nodes[i + 1] = Node{n.stations[i]->ip, true, "Octoblast"};
    r.advert = n.advert;
    r.raw.resize(4);
    std::memcpy(r.raw.data(), &n.id, 4);
    return r;
  }
  Air& air_;
  Console& c_;
};

Sys fake_sys(Air& air, Console& c) {
  Sys s;
  s.log = [&air](const std::string& l) {
    std::lock_guard<std::mutex> g(air.mu);
    air.logs.push_back(l);
    if (std::getenv("LDN_TEST_VERBOSE")) std::fprintf(stderr, "  %s\n", l.c_str());
  };
  s.auto_sleep = [&air, &c](bool off) {
    std::lock_guard<std::mutex> g(air.mu);
    c.auto_sleep = off;
    (off ? c.auto_sleep_off : c.auto_sleep_on) += 1;
  };
  s.internet = [&air, &c]() -> int {   // Wi-Fi is back 100 ms after ldnExit
    std::lock_guard<std::mutex> g(air.mu);
    return c.state == LState::None && c.exit_at && now_us() - c.exit_at >= 100000 ? 1 : 0;
  };
  s.npads = [] { return 2; };
  return s;
}

LinkConfig fast_cfg(int64_t lcid = kTestTitle) {
  ModeConfig m;
  m.static_hex = kStatic;
  m.lcid = lcid;
  LinkConfig c = link_config(m);
  c.scan_interval_ms = 100;
  c.connect_timeout_ms = 1000;
  c.create_timeout_ms = 500;
  c.idle_exit_ms = 200;
  c.wifi_wait_ms = 2000;
  c.link_log_ms = 300;
  c.keep_ms = 1000;
  c.recreate_ms = 200;
  c.tick_ms = 10;
  return c;
}

struct Box {   // one fake console with its link
  Console c;
  std::unique_ptr<Link> link;
  Box(Air& air, const std::string& name, LinkConfig cfg = fast_cfg()) {
    c.name = name;
    link = std::make_unique<Link>(std::make_unique<FakeApi>(air, c), fake_sys(air, c), cfg);
  }
};

ClassPrefix prefix_of(const std::string& hex) {
  ClassPrefix p{};
  class_prefix_of(hex, &p);
  return p;
}

std::vector<uint8_t> one_room_advert(uint16_t port, const std::string& cls = kStatic, int players = 1) {
  Advert a;
  a.proto = kNetProto;
  a.class_prefix = prefix_of(cls);
  a.lobby_port = port;
  AdvertRoom r;
  r.room_id = "ODA-001";
  r.room_name = "Konsol Arenası";
  r.host_name = "Konsol";
  r.players = players;
  r.max_players = 8;
  r.party = true;
  r.l_max = 5;
  a.rooms.push_back(r);
  return encode_advert(a);
}

size_t index_of(const std::vector<std::string>& v, const std::string& x, size_t from = 0) {
  for (size_t i = from; i < v.size(); ++i) {
    if (v[i] == x) return i;
  }
  return std::string::npos;
}

}  // namespace

// ------------------------------------------------------------------------------------------------ 1. the advert

TEST(ldn_advert_round_trip_and_caps) {
  Advert a;
  a.proto = 2;
  CHECK(class_prefix_of(kStatic, &a.class_prefix));
  CHECK(a.class_prefix[0] == 0x8d && a.class_prefix[7] == 0xa0);
  CHECK_EQ(scene_id_of(kStatic), uint16_t(0x8D6F));
  CHECK_EQ(scene_id_of("zz"), uint16_t(0));
  ClassPrefix untouched{};
  CHECK(!class_prefix_of("8d6f82", &untouched) && !class_prefix_of("8d6f8214296cd2ag", &untouched));
  a.lobby_port = 26790;
  AdvertRoom r;
  r.room_id = "ODA-003";
  r.room_name = "Çağrı'nın Arenası";   // Turkish UTF-8 (2-byte sequences)
  r.host_name = "Çağrı";
  r.players = 7;
  r.max_players = 8;
  r.in_game = true;
  r.party = true;
  r.l_max = 9;
  a.rooms.push_back(r);
  std::vector<uint8_t> b = encode_advert(a);
  CHECK(b.size() <= kAdvertMax);
  Advert d;
  std::string why;
  CHECK(decode_advert(b, &d, &why));
  CHECK(d == a);
  // two rooms, the second without a ceiling
  AdvertRoom r2;
  r2.room_id = "ODA-004";
  r2.room_name = "İkinci";
  r2.host_name = "Ömer";
  a.rooms.push_back(r2);
  b = encode_advert(a);
  CHECK(decode_advert(b, &d) && d == a && d.rooms[1].l_max == 0 && !d.rooms[1].in_game);
  // caps: names cut at a UTF-8 boundary ("ş" = 2 bytes, an odd cap never splits one)
  std::string longname;
  for (int i = 0; i < 80; ++i) longname += "ş";   // 160 bytes
  CHECK_EQ(utf8_cut(longname, 95).size(), size_t(94));
  CHECK_EQ(utf8_cut("abc", 10), std::string("abc"));
  Advert big;
  big.class_prefix = a.class_prefix;
  big.lobby_port = 1;
  for (int i = 0; i < 8; ++i) {
    AdvertRoom x;
    x.room_id = "ODA-" + std::to_string(100 + i) + "-xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";   // over the 24-byte cap
    x.room_name = longname;
    x.host_name = longname;
    big.rooms.push_back(x);
  }
  int dropped = 0;
  b = encode_advert(big, &dropped);
  CHECK(b.size() <= kAdvertMax);
  CHECK(dropped > 0);
  CHECK(decode_advert(b, &d, &why));
  CHECK(!d.rooms.empty() && d.rooms.size() + size_t(dropped) == big.rooms.size());
  if (!d.rooms.empty()) {
    CHECK(d.rooms[0].room_id.size() <= kRoomIdCap && d.rooms[0].room_name.size() <= kRoomNameCap &&
          d.rooms[0].host_name.size() <= kHostNameCap);
    CHECK_EQ(d.rooms[0].room_name.size() % 2, size_t(0));   // whole "ş"s only
  }
  std::printf("  8 long rooms: %zu bytes, %zu kept, %d left out\n", b.size(), d.rooms.size(), dropped);
  // clamped numbers
  Advert c;
  c.rooms.push_back(AdvertRoom{"ODA-9", "n", "h", 99, 0, false, false, false, 12});
  CHECK(decode_advert(encode_advert(c), &d) && d.rooms[0].players == 8 && d.rooms[0].max_players == 1 && d.rooms[0].l_max == 0);
}

// [3.7 Y-LANESIT] LDN-KATIL-DURUM: the take and its seats ride in the room flags (bits 3-7), the room layout is unchanged
TEST(ldn_advert_take_seats) {
  Advert a;
  a.proto = kNetProto;
  CHECK(class_prefix_of(kStatic, &a.class_prefix));
  a.lobby_port = 26790;
  AdvertRoom r;
  r.room_id = "ODA-005";
  r.room_name = "Lokal";
  r.host_name = "Konsol";
  r.players = 5;
  r.in_game = true;
  r.party = true;
  r.take = true;
  r.take_seats = 3;   // computer seats
  a.rooms.push_back(r);
  AdvertRoom e = r;
  e.room_id = "ODA-006";
  e.take_seats = 2;
  e.take_empty = true;   // empty seats
  a.rooms.push_back(e);
  AdvertRoom n = r;
  n.room_id = "ODA-007";
  n.take = false;
  n.take_seats = 0;
  a.rooms.push_back(n);
  std::vector<uint8_t> b = encode_advert(a);
  Advert d;
  CHECK(decode_advert(b, &d));
  CHECK(d == a);
  // the same bytes as before for a room without the take: the flags byte of room 3 is in_game | party only
  AdvertRoom plain = n;
  Advert one;
  one.class_prefix = a.class_prefix;
  one.rooms.push_back(plain);
  const std::vector<uint8_t> ob = encode_advert(one);
  CHECK(ob.size() > kAdvertHeader && ob[kAdvertHeader] == 0x03);
  // seats are clamped to 0..7; a room without the take never sends seats; a decoder reads seats only with the take bit
  AdvertRoom big = r;
  big.take_seats = 12;
  Advert c;
  c.rooms.push_back(big);
  CHECK(decode_advert(encode_advert(c), &d) && d.rooms[0].take && d.rooms[0].take_seats == 7);
  AdvertRoom stray = n;
  stray.take_seats = 5;
  stray.take_empty = true;
  c.rooms[0] = stray;
  CHECK(decode_advert(encode_advert(c), &d) && !d.rooms[0].take && d.rooms[0].take_seats == 0 && !d.rooms[0].take_empty);
  std::vector<uint8_t> forged = encode_advert(c);
  forged[kAdvertHeader] |= 0xF0;   // seat bits without the take bit: ignored
  CHECK(decode_advert(forged, &d) && !d.rooms[0].take && d.rooms[0].take_seats == 0 && !d.rooms[0].take_empty);
  // RoomSummary <-> advert: features "takeover", empty seats first, absent while none
  RoomSummary s;
  s.room_id = "ODA-008";
  s.in_game = true;
  s.features = std::vector<std::string>{"party", "takeover"};
  s.com_seats = 4;
  s.free_seats = 1;
  AdvertRoom ar = advert_room_of(s);
  CHECK(ar.take && ar.take_seats == 1 && ar.take_empty);
  RoomSummary back = room_summary_of(ar, kNetProto);
  CHECK(back.supports_takeover() && back.supports_party() && back.free_seats && *back.free_seats == 1 && !back.com_seats);
  s.free_seats.reset();
  ar = advert_room_of(s);
  CHECK(ar.take && ar.take_seats == 4 && !ar.take_empty);
  back = room_summary_of(ar, kNetProto);
  CHECK(back.supports_takeover() && back.com_seats && *back.com_seats == 4 && !back.free_seats);
  s.com_seats.reset();
  back = room_summary_of(advert_room_of(s), kNetProto);
  CHECK(back.supports_takeover() && !back.com_seats && !back.free_seats);
  s.features = std::vector<std::string>{"party"};
  s.com_seats = 4;   // seats without the feature are not carried
  ar = advert_room_of(s);
  CHECK(!ar.take && ar.take_seats == 0);
  back = room_summary_of(ar, kNetProto);
  CHECK(!back.supports_takeover() && !back.com_seats);
}

TEST(ldn_advert_refuses_malformed) {
  Advert d;
  std::string why;
  std::vector<uint8_t> good = one_room_advert(26790);
  CHECK(decode_advert(good, &d));
  std::vector<uint8_t> v = good;
  v.resize(kAdvertMax + 1, 0);   // oversize: never from ldn, refused anyway
  CHECK(!decode_advert(v, &d, &why) && why.find("384") != std::string::npos);
  v = good;
  v[0] = 'X';
  CHECK(!decode_advert(v, &d, &why));
  v = good;
  v[4] = 2;   // another version
  CHECK(!decode_advert(v, &d, &why));
  for (size_t n = 0; n < good.size(); ++n) {   // every truncation but the full one fails
    if (n == good.size()) continue;
    std::vector<uint8_t> t(good.begin(), good.begin() + static_cast<long>(n));
    if (decode_advert(t, &d)) {
      std::fprintf(stderr, "truncated advert of %zu bytes decoded\n", n);
      CHECK(false);
    }
  }
  v = good;
  v[16] = 9;   // more than 8 rooms
  CHECK(!decode_advert(v, &d, &why));
  v = good;
  v[18] = 9;   // 9 players
  CHECK(!decode_advert(v, &d, &why));
  v = good;
  v[22] = 0xFF;   // the room id's first byte: not UTF-8
  CHECK(!decode_advert(v, &d, &why));
  v = good;
  v[21] = 30;   // the room id's length over its cap
  CHECK(!decode_advert(v, &d, &why));
  v = good;
  v.push_back(0xAB);   // trailing bytes (later fields) are ignored
  CHECK(decode_advert(v, &d));
  CHECK(!decode_advert(nullptr, 0, &d, &why));
}

// ------------------------------------------------------------------------------------------------ 2. policy

TEST(ldn_lcid_policy_and_config) {
  std::string why;
  CHECK_EQ(lcid_policy(0x056EC342EFC20000ull, &why), int64_t(0x056EC342EFC20000ll));   // the TEST forwarder
  CHECK(why.find("explicit") != std::string::npos);
  CHECK_EQ(lcid_policy(0x050C7B1A57660000ull, &why), int64_t(0x050C7B1A57660000ll));   // the live forwarder
  CHECK_EQ(lcid_policy(0x0100000000010000ull, &why), int64_t(-1));                      // title takeover
  CHECK(why.find("-1") == 0);
  CHECK_EQ(lcid_policy(0, &why), int64_t(-1));
  const std::string t = passphrase_for(false), l = passphrase_for(true);
  CHECK(t != l && t.size() >= 16 && t.size() <= 64 && l.size() >= 16 && l.size() <= 64);
  ModeConfig m;
  m.static_hex = kStatic;
  m.lcid = kTestTitle;
  m.net_proto = kNetProto;
  const LinkConfig c = link_config(m);
  CHECK_EQ(c.intent.lcid, kTestTitle);
  CHECK_EQ(c.intent.scene_id, uint16_t(0x8D6F));
  CHECK_EQ(c.sec.lcv, kNetProto);
  CHECK_EQ(c.sec.node_count_max, 8);
  CHECK_EQ(c.sec.passphrase, t);
  CHECK_EQ(c.scan_interval_ms, 1500);
  CHECK_EQ(c.connect_timeout_ms, 5000);
  lan_host::Options o;
  CHECK(o.ldn == nullptr);   // without the token the relay child is exactly as before
}

// ------------------------------------------------------------------------------------------------ 3. the link

TEST(ldn_link_create_scan_connect_disconnect) {
  Air air;
  Box h(air, "host"), s(air, "sta");
  uint32_t hip = 0;
  std::string err;
  const std::vector<uint8_t> adv = one_room_advert(29999);
  CHECK(h.link->host_open(adv, &hip, &err));
  CHECK(is_link_local(hip) && (hip & 0xFF) == 1);
  CHECK(h.link->hosting());
  CHECK_EQ(h.link->local_ip(), ip_str(hip));
  CHECK(wait_for([&] { return h.link->status().auto_sleep_off; }, 1000));
  CHECK(h.c.auto_sleep && h.c.auto_sleep_off == 1);
  CHECK(h.link->advert() == adv);
  // the station: OpenStation + a filtered scan every ~100 ms (this test), the advert byte-identical
  CHECK(!s.link->active());
  s.link->set_scanning(true);
  CHECK(wait_for([&] { return !s.link->networks().empty(); }, 2000));
  const auto nets = s.link->networks();
  CHECK(nets.size() == 1);
  if (nets.size() != 1) return;
  CHECK_EQ(nets[0].net.host_ip(), hip);
  CHECK(nets[0].net.advert == adv);
  CHECK(s.link->active() && s.link->local_ip().empty());   // LDN in use, no address yet: "" (never the 8.8.8.8 trick)
  {
    std::lock_guard<std::mutex> g(air.mu);
    CHECK(!s.c.scan_threads.empty() && s.c.scan_threads.count(std::this_thread::get_id()) == 0);   // the worker only
  }
  CHECK(s.link->connect(hip, &err));
  CHECK(s.link->connected_to(hip));
  const LinkStatus st = s.link->status();
  CHECK(st.mode == Mode::Connected && (st.ip & 0xFFFFFF00u) == (hip & 0xFFFFFF00u) && st.ip != hip);
  CHECK_EQ(s.link->local_ip(), ip_str(st.ip));
  CHECK(wait_for([&] { return s.link->status().auto_sleep_off; }, 1000));
  CHECK(wait_for([&] { return air.logged("station joined: " + ip_str(st.ip)); }, 1000));
  CHECK(wait_for([&] { return air.logged("link: connected, channel 11, link_level 3"); }, 1500));   // item (12)
  CHECK(air.logged("controllers 2"));
  // a second connect to the same host is a no-op
  CHECK(s.link->connect(hip, &err));
  s.link->disconnect();
  CHECK(wait_for([&] { return s.link->status().mode == Mode::Station; }, 1000));
  CHECK(wait_for([&] { return !s.link->status().auto_sleep_off; }, 1000));
  CHECK(s.c.auto_sleep_on == 1 && !s.c.auto_sleep);
  CHECK(wait_for([&] { return air.logged("station left: " + ip_str(st.ip)); }, 1000));
  LReason r = LReason::None;
  CHECK(!s.link->lost(hip, &r));   // we left: not a loss
  // the advert changes when the room does; the station sees the new bytes
  const std::vector<uint8_t> adv2 = one_room_advert(29999, kStatic, 2);
  h.link->host_advert(adv2);
  CHECK(wait_for([&] {
    const auto n = s.link->networks();
    return !n.empty() && n[0].net.advert == adv2;
  }, 2000));
  CHECK(h.link->advert() == adv2);
}

// [3.5 CILA-SWNET L7-1] the "full" read from a scan up to ~1.5 s old is checked again with one fresh scan before the card
TEST(ldn_link_full_precheck_looks_again) {
  Air air;
  LinkConfig cfg = fast_cfg();
  cfg.scan_interval_ms = 1500;   // the list keeps its first scan for the whole test
  Box h(air, "host", cfg), s(air, "sta", cfg);
  uint32_t hip = 0;
  std::string err;
  CHECK(h.link->host_open(one_room_advert(29999), &hip, &err));
  {
    std::lock_guard<std::mutex> g(air.mu);
    air.report_full = true;
  }
  s.link->set_scanning(true);
  CHECK(wait_for([&] {
    const auto n = s.link->networks();
    return !n.empty() && n[0].net.node_count == 8;
  }, 2000));
  {
    std::lock_guard<std::mutex> g(air.mu);
    air.report_full = false;   // one console left since that scan
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(150));   // the list's 8/8 is now older than 0.1 s, younger than the 3 s refresh
  CHECK(s.link->connect(hip, &err));
  CHECK(air.logged("full pre-check again after a fresh scan: nodes 1/8"));
  CHECK(s.link->connected_to(hip));
  s.link->disconnect();
  // a network that is still full after the look is still refused, with no Connect call
  {
    std::lock_guard<std::mutex> g(air.mu);
    air.report_full = true;
  }
  CHECK(wait_for([&] { return s.link->status().mode == Mode::Station; }, 1000));
  s.link->scan_now();
  CHECK(wait_for([&] {
    const auto n = s.link->networks();
    return !n.empty() && n[0].net.node_count == 8;
  }, 2000));
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  auto connects = [&] {
    int n = 0;
    for (const auto& c : air.calls_of("sta")) n += c == "Connect" ? 1 : 0;
    return n;
  };
  const int connects_before = connects();
  CHECK(!s.link->connect(hip, &err));
  CHECK(err.find("dolu") != std::string::npos);
  CHECK_EQ(connects(), connects_before);
}

TEST(ldn_link_host_loss_and_stop_order) {
  Air air;
  Box h(air, "host"), s(air, "sta");
  uint32_t hip = 0;
  std::string err;
  CHECK(h.link->host_open(one_room_advert(29999), &hip, &err));
  s.link->set_scanning(true);
  CHECK(wait_for([&] { return !s.link->networks().empty(); }, 2000));
  CHECK(s.link->connect(hip, &err));
  // the host closes its room: stations see DestroyedByUser at once
  h.link->host_close();
  CHECK(wait_for([&] { LReason r; return s.link->lost(hip, &r); }, 2000));
  LReason r = LReason::None;
  CHECK(s.link->lost(hip, &r) && r == LReason::DestroyedByUser);
  CHECK(!s.link->connected_to(hip));
  CHECK(wait_for([&] { return !s.link->status().auto_sleep_off; }, 1000));
  CHECK(air.logged("DestroyedByUser (the host closed its network)"));
  // the plan's stop order on the host: DestroyNetwork -> CloseAccessPoint -> ldnExit (nothing else wants LDN)
  CHECK(wait_for([&] { return !h.link->active(); }, 2000));
  const auto calls = air.calls_of("host");
  const size_t d = index_of(calls, "DestroyNetwork"), c = index_of(calls, "CloseAccessPoint", d == std::string::npos ? 0 : d);
  const size_t e = index_of(calls, "Exit", c == std::string::npos ? 0 : c);
  CHECK(d != std::string::npos && c != std::string::npos && e != std::string::npos && d < c && c < e);
  CHECK(wait_for([&] { return air.logged("the internet is back"); }, 2000));   // item (9)
  CHECK(!h.link->status().auto_sleep_off && h.c.auto_sleep_on == 1);
  // the station keeps scanning; a join to the lost host fails at once (not found)
  CHECK(!s.link->connect(hip, &err));
  CHECK(err.find("bulunamadi") != std::string::npos);
}

TEST(ldn_link_host_sleep_destroyed_by_system) {
  Air air;
  Box h(air, "host"), s(air, "sta");
  uint32_t hip = 0;
  std::string err;
  CHECK(h.link->host_open(one_room_advert(29999), &hip, &err));
  s.link->set_scanning(true);
  CHECK(wait_for([&] { return !s.link->networks().empty(); }, 2000));
  CHECK(s.link->connect(hip, &err));
  air.sleep_host(h.c);
  CHECK(wait_for([&] { LReason r; return s.link->lost(hip, &r); }, 2000));
  LReason r = LReason::None;
  CHECK(s.link->lost(hip, &r) && r == LReason::DestroyedBySystem);
  CHECK(air.logged("DestroyedBySystem (the host slept or quit)"));
  // the host came back in Error: ldnExit, then the network is created again (a new 169.254.X) for the rest of the room
  CHECK(wait_for([&] { return air.logged("the hosted network was lost: state Error"); }, 2000));
  CHECK(wait_for([&] { return h.link->hosting() && h.link->status().ip != hip; }, 3000));
  CHECK(air.logged("network created again"));
  CHECK(h.link->status().losses == 1 && h.link->status().creates == 2);
  CHECK(h.link->status().auto_sleep_off);
  // the station finds the new network (the old one is gone from the list)
  const uint32_t nip = h.link->status().ip;
  CHECK(wait_for([&] {
    const auto n = s.link->networks();
    return n.size() == 1 && n[0].net.host_ip() == nip;
  }, 3000));
}

TEST(ldn_link_connect_timeout_not_found_and_hosting) {
  Air air;
  Box h(air, "host"), s(air, "sta");
  std::string err;
  // not found: no such network (one scan inside connect)
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(!s.link->connect(0xA9FE6301u, &err));
  CHECK(err.find("bulunamadi") != std::string::npos);
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(900));
  uint32_t hip = 0;
  CHECK(h.link->host_open(one_room_advert(29999), &hip, &err));
  // a network that never says StationConnected: false after the timeout (1 s here, 5 s on the console)
  {
    std::lock_guard<std::mutex> g(air.mu);
    s.c.connect_never = true;
  }
  s.link->set_scanning(true);
  CHECK(wait_for([&] { return !s.link->networks().empty(); }, 2000));
  const auto t1 = std::chrono::steady_clock::now();
  CHECK(!s.link->connect(hip, &err));
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
  CHECK(ms >= 900 && ms < 3000);
  CHECK(err.find("baglanilamadi") != std::string::npos);
  CHECK(s.link->status().connect_fail == 2);   // the not-found one above and this one
  std::printf("  connect timeout after %lld ms: %s\n", static_cast<long long>(ms), err.c_str());
  // a console that hosts does not join elsewhere (its room wins)
  Box o(air, "other");
  uint32_t oip = 0;
  CHECK(o.link->host_open(one_room_advert(29998), &oip, &err));
  CHECK(!h.link->connect(oip, &err));
  CHECK(err.find("oda kuruyor") != std::string::npos);
  CHECK(h.link->hosting());
}

TEST(ldn_link_lcid_fallback_idle_exit_wifi) {
  Air air;
  // the title's NACP lists another LCID: the explicit one is refused (2203-0097) and -1 is used (plan §4)
  Box h(air, "host");
  {
    std::lock_guard<std::mutex> g(air.mu);
    h.c.nacp_lcid = 0x0100AAAA00000000ll;
  }
  uint32_t hip = 0;
  std::string err;
  CHECK(h.link->host_open(one_room_advert(29999), &hip, &err));
  CHECK_EQ(h.link->lcid(), int64_t(-1));
  CHECK(air.logged("falling back to -1"));
  // a station: scanning on, then off -> CloseStation, ldnExit after the idle grace, the internet comes back
  Box s(air, "sta");
  s.link->set_scanning(true);
  CHECK(wait_for([&] { return s.link->status().scans > 0; }, 1000));
  CHECK(s.link->networks().empty());   // other LCID: filtered out at scan time
  s.link->set_scanning(false);
  CHECK(wait_for([&] { return !s.link->active(); }, 2000));
  const auto calls = air.calls_of("sta");
  const size_t cs = index_of(calls, "CloseStation");
  CHECK(cs != std::string::npos && index_of(calls, "Exit", cs) != std::string::npos);
  CHECK(wait_for([&] { return air.logged("[blt2][switch][ldn] Wi-Fi: the internet is back"); }, 2000));
  CHECK(s.link->local_ip().empty() && !s.link->active());
}

TEST(ldn_link_teardown_on_destruction) {
  Air air;
  auto h = std::make_unique<Box>(air, "host");
  uint32_t hip = 0;
  std::string err;
  CHECK(h->link->host_open(one_room_advert(29999), &hip, &err));
  h->link.reset();   // the app exits while hosting
  const auto calls = air.calls_of("host");
  const size_t d = index_of(calls, "DestroyNetwork");
  CHECK(d != std::string::npos && index_of(calls, "CloseAccessPoint", d) != std::string::npos);
  CHECK(!calls.empty() && calls.back() == "Exit");
  CHECK(h->c.auto_sleep_on == 1 && !h->c.auto_sleep);   // auto-sleep restored on exit
}

// ------------------------------------------------------------------------------------------------ 4. discovery, lobby client

namespace {

class RecordingClient final : public LobbyClient {
 public:
  LobbyResult request(const std::string& addr, int, const ClientRequest& req, int) override {
    std::lock_guard<std::mutex> g(mu);
    seen.emplace_back(addr, req.kind);
    LobbyResult r;
    r.ok = true;
    if (req.kind == ClientRequest::Kind::JoinRoom) {
      r.response.kind = refuse_join ? ServerResponse::Kind::Error : ServerResponse::Kind::JoinedRoom;
    } else if (req.kind == ClientRequest::Kind::SpectateRoom || req.kind == ClientRequest::Kind::RejoinRoom) {   // [3.7 Y-LANESIT]
      r.response.kind = refuse_spect ? ServerResponse::Kind::Error : ServerResponse::Kind::Spectating;
    } else if (req.kind == ClientRequest::Kind::ListRooms) {
      r.response.kind = ServerResponse::Kind::RoomList;
    } else {
      r.response.kind = ServerResponse::Kind::RoomState;
    }
    return r;
  }
  std::mutex mu;
  std::vector<std::pair<std::string, ClientRequest::Kind>> seen;
  bool refuse_join = false;
  bool refuse_spect = false;
};

}  // namespace

TEST(ldn_discovery_found_server_and_filters) {
  Air air;
  Box h(air, "host"), x(air, "other-build"), s(air, "sta");
  uint32_t hip = 0, xip = 0;
  std::string err;
  CHECK(h.link->host_open(one_room_advert(26790), &hip, &err));
  CHECK(x.link->host_open(one_room_advert(26790, kOtherStatic), &xip, &err));   // same SceneId here, another class prefix
  auto disc = make_discovery(*s.link, prefix_of(kStatic), [] { return mono_s(); });
  disc->start("127.0.0.1", 26790);
  disc->set_enabled(false);
  CHECK(!s.link->active());
  disc->set_enabled(true);
  disc->wake();
  CHECK(wait_for([&] { return s.link->networks().size() == 2; }, 2000));
  const ProbeSnapshot p = disc->snapshot();
  CHECK(!p.hint.has_value());   // no "AP isolation" tip in LDN mode
  CHECK(p.servers.size() == 1);
  if (p.servers.size() != 1) return;
  const FoundServer& f = p.servers[0];
  CHECK_EQ(f.addr, ip_str(hip) + ":26790");
  CHECK_EQ(f.relay_port, 26790);
  CHECK_EQ(f.proto, kNetProto);
  CHECK(f.rooms.size() == 1);
  if (f.rooms.size() == 1) {
    const RoomSummary& r = f.rooms[0];
    CHECK_EQ(r.room_id, std::string("ODA-001"));
    CHECK_EQ(r.room_name, std::string("Konsol Arenası"));
    CHECK(r.net_proto && *r.net_proto == kNetProto && r.supports_party() && !r.supports_hostmig());
    CHECK(r.l_max && *r.l_max == 5 && r.player_count == 1 && r.max_players == 8);
  }
  CHECK(mono_s() - f.last_seen_s < 2.0);
  CHECK(air.logged("carries another room class"));
  // the host's own discovery lists its own server on loopback (as the Wi-Fi prober finds it)
  auto hd = make_discovery(*h.link, prefix_of(kStatic), [] { return mono_s(); });
  hd->start("127.0.0.1", 26790);
  const ProbeSnapshot hp = hd->snapshot();
  CHECK(hp.servers.size() == 1 && hp.servers[0].addr == "127.0.0.1:26790" && hp.servers[0].rooms.size() == 1);
  disc->set_enabled(false);
  CHECK(wait_for([&] { return !s.link->active(); }, 2000));
}

TEST(ldn_lobby_client_wrapper) {
  Air air;
  Box h(air, "host"), s(air, "sta");
  uint32_t hip = 0;
  std::string err;
  CHECK(h.link->host_open(one_room_advert(26790), &hip, &err));
  auto inner = std::make_unique<RecordingClient>();
  RecordingClient* rec = inner.get();
  auto client = make_lobby_client(std::move(inner), *s.link, [](const std::string& a) { return "routed:" + a; });
  const std::string addr = ip_str(hip) + ":26790";
  uint32_t parsed = 0;
  CHECK(ldn_host_of(addr, &parsed) && parsed == hip);
  CHECK(!ldn_host_of("127.0.0.1:26790", &parsed) && !ldn_host_of("192.168.1.111:26790", &parsed) && !ldn_host_of("x", &parsed));
  ClientRequest poll;
  poll.kind = ClientRequest::Kind::PollRoom;
  // not connected, not a first-contact request: fails at once, nothing sent
  LobbyResult r = client->request(addr, 26790, poll, 1);
  CHECK(!r.ok && r.error.not_sent);
  CHECK(rec->seen.empty());
  // the first JoinRoom connects (<= 5 s), then goes to the server
  ClientRequest join;
  join.kind = ClientRequest::Kind::JoinRoom;
  r = client->request(addr, 26790, join, 2);
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::JoinedRoom);
  CHECK(s.link->connected_to(hip));
  CHECK(rec->seen.size() == 1 && rec->seen[0].first == "routed:" + addr);
  r = client->request_timeout(addr, 26790, poll, 1, 1500);
  CHECK(r.ok && rec->seen.size() == 2);
  // other addresses never touch the link
  client->request("127.0.0.1:26790", 26790, poll, 0);
  client->request("203.0.113.5:26790", 26790, poll, 0);
  CHECK(rec->seen.size() == 4 && rec->seen[2].first == "routed:127.0.0.1:26790");
  // LeaveRoom = Disconnect
  ClientRequest leave;
  leave.kind = ClientRequest::Kind::LeaveRoom;
  r = client->request(addr, 26790, leave, 0);
  CHECK(r.ok);
  CHECK(wait_for([&] { return !s.link->connected_to(hip); }, 1000));
  // a refused join leaves the network again
  rec->refuse_join = true;
  r = client->request(addr, 26790, join, 0);
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::Error);
  CHECK(wait_for([&] { return !s.link->connected_to(hip); }, 1000));
  rec->refuse_join = false;
  // the host's network goes away while joined: [v3.1 LDN-7] L5-1: the next poll is answered "the room closed" at once (the
  // lobby session ends now, not after 8 failed polls) and says why; any other request fails at once; nothing is sent
  CHECK(client->request(addr, 26790, join, 0).ok && s.link->connected_to(hip));
  h.link->host_close();
  CHECK(wait_for([&] { LReason why; return s.link->lost(hip, &why); }, 2000));
  const size_t before = rec->seen.size();
  r = client->request(addr, 26790, poll, 1);
  // [v3.1 CILA2-SW] ruling 145: the detail in the local-play words (TR / EN, each with the reason)
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::Error &&
        r.response.message == "Lokal oyun ağı kapandı (DestroyedByUser) / The local play network closed (DestroyedByUser)");
  CHECK(r.response.message.find("kablosuz") == std::string::npos && r.response.message.find("wireless") == std::string::npos);
  CHECK(problem_from_lobby_message(r.response.message) == ProblemCode::Other);   // the session ends as RoomClosed
  ClientRequest chat;
  chat.kind = ClientRequest::Kind::SendChat;
  r = client->request(addr, 26790, chat, 1);
  CHECK(!r.ok && r.error.not_sent &&
        r.error.message == "Lokal oyun ağı kapandı (DestroyedByUser) / The local play network closed (DestroyedByUser)");
  CHECK_EQ(rec->seen.size(), before);
}

// [3.7 Y-LANESIT] LDN-KATIL-DURUM: "Katıl / Yerine geç" (SpectateRoom take) and "Oyuna dön" (RejoinRoom) connect to the room's
// network; one that connected leaves at its refusal or its LeaveSpectate; a member already connected keeps the network
TEST(ldn_lobby_client_take_and_rejoin_connect) {
  Air air;
  Box h(air, "host"), s(air, "sta");
  uint32_t hip = 0;
  std::string err;
  CHECK(h.link->host_open(one_room_advert(26790), &hip, &err));
  auto inner = std::make_unique<RecordingClient>();
  RecordingClient* rec = inner.get();
  auto client = make_lobby_client(std::move(inner), *s.link, [](const std::string& a) { return "routed:" + a; });
  const std::string addr = ip_str(hip) + ":26790";
  ClientRequest take;
  take.kind = ClientRequest::Kind::SpectateRoom;
  take.spect_mode = "take";
  ClientRequest poll;
  poll.kind = ClientRequest::Kind::PollSpectate;
  ClientRequest leave;
  leave.kind = ClientRequest::Kind::LeaveSpectate;
  // a refused take leaves the network again
  rec->refuse_spect = true;
  LobbyResult r = client->request(addr, 26790, take, 1);
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::Error && rec->seen.size() == 1);
  CHECK(wait_for([&] { return !s.link->connected_to(hip); }, 1000));
  rec->refuse_spect = false;
  // a taken one keeps it: the polls go through until the LeaveSpectate, which leaves
  r = client->request(addr, 26790, take, 1);
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::Spectating && s.link->connected_to(hip));
  r = client->request(addr, 26790, poll, 1);
  CHECK(r.ok && s.link->connected_to(hip));
  r = client->request(addr, 26790, leave, 0);
  CHECK(r.ok);
  CHECK(wait_for([&] { return !s.link->connected_to(hip); }, 1000));
  // a poll after that fails at once, nothing sent
  size_t before = rec->seen.size();
  r = client->request(addr, 26790, poll, 1);
  CHECK(!r.ok && r.error.not_sent && rec->seen.size() == before);
  // RejoinRoom connects the same way (an app restarted after a drop holds no seat and no network)
  ClientRequest rejoin;
  rejoin.kind = ClientRequest::Kind::RejoinRoom;
  r = client->request(addr, 26790, rejoin, 1);
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::Spectating && s.link->connected_to(hip));
  r = client->request(addr, 26790, leave, 0);
  CHECK(wait_for([&] { return !s.link->connected_to(hip); }, 1000));
  // a member (joined, connected) whose own session dropped: its RejoinRoom and LeaveSpectate keep the network (the lobby
  // seat's polls go on) until its LeaveRoom
  ClientRequest join;
  join.kind = ClientRequest::Kind::JoinRoom;
  CHECK(client->request(addr, 26790, join, 1).ok && s.link->connected_to(hip));
  r = client->request(addr, 26790, rejoin, 1);
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::Spectating);
  r = client->request(addr, 26790, leave, 0);
  CHECK(r.ok && s.link->connected_to(hip));
  rec->refuse_spect = true;   // a refused return of a member keeps it too
  r = client->request(addr, 26790, rejoin, 1);
  CHECK(r.ok && r.response.kind == ServerResponse::Kind::Error && s.link->connected_to(hip));
  rec->refuse_spect = false;
  ClientRequest room_poll;
  room_poll.kind = ClientRequest::Kind::PollRoom;
  before = rec->seen.size();
  CHECK(client->request(addr, 26790, room_poll, 1).ok && rec->seen.size() == before + 1);
  ClientRequest leave_room;
  leave_room.kind = ClientRequest::Kind::LeaveRoom;
  CHECK(client->request(addr, 26790, leave_room, 0).ok);
  CHECK(wait_for([&] { return !s.link->connected_to(hip); }, 1000));
}

// ------------------------------------------------------------------------------------------------ 5. the relay child

namespace {

bool server_answers(int port) {
  auto c = make_tcp_lobby_client();
  ClientRequest req;
  req.kind = ClientRequest::Kind::ListRooms;
  return c->request("127.0.0.1:" + std::to_string(port), port, req, 0).ok;
}

struct DeskMode {   // an LdnMode on the fake air, its TCP on 127.0.0.1
  Console c;
  std::unique_ptr<LdnMode> mode;
  DeskMode(Air& air, const std::string& name) {
    c.name = name;
    ModeConfig m;
    m.static_hex = kStatic;
    m.lcid = kTestTitle;
    mode = std::make_unique<LdnMode>(std::make_unique<FakeApi>(air, c), fake_sys(air, c), m, fast_cfg());
  }
};

}  // namespace

TEST(ldn_relay_child_ldn_mode) {
  Air air;
  const int port = port_base();
  CHECK(!server_answers(port));
  DeskMode dm(air, "host");
  lan_host::Options o;
  o.bind_ip = "127.0.0.1";
  o.build_note = "desk test";
  o.ldn = dm.mode->host_hooks();
  auto relay = lan_host::make_relay_child(o);
  RelayChildOptions ro;
  ro.port = port;
  ro.advertise_ip = "127.0.0.1";   // the app's start-time value; LDN mode advertises the LDN address instead
  ro.idle_exit_secs = 60;
  ro.hostmig = "on";               // the app's value; LDN mode forces it off
  ro.rejoin = true;                // [3.7 Y-LANESIT] the app's match return, take and state transfer: kept in LDN mode
  ro.takeover = true;
  ro.seed = true;
  std::vector<std::string> lines;
  std::string err;
  CHECK(relay->ensure_local_server(ro, [&](const std::string& l) { lines.push_back(l); }, &err));
  CHECK(server_answers(port));
  CHECK(dm.mode->link().hosting());
  const std::string lip = dm.mode->link().local_ip();
  CHECK(lip.rfind("169.254.", 0) == 0);
  CHECK(!lines.empty());
  if (!lines.empty()) {
    const std::string& l = lines.back();
    std::printf("  %s\n", l.c_str());
    CHECK(l.find("advertise " + lip) != std::string::npos);
    CHECK(l.find("hostmig off") != std::string::npos && l.find("k1 on") != std::string::npos);
    CHECK(l.find("idle exit 15 s") != std::string::npos);
    // [3.7 Y-LANESIT] the app's take and state transfer reach the LDN room (LDN-KATIL-DURUM), and ruling 296's values
    // (LAN-KARAR296): the return, the take, the seed on as the app asked
    CHECK(l.find("rejoin on, take on, seed on") != std::string::npos);
    CHECK(l.find("late fill on (stale 60), mark subst 60/300") != std::string::npos);
    CHECK(l.find("LDN (ldnlan)") != std::string::npos);
  }
  // the network came before the server's sockets: CreateNetwork is logged before the server answered (the fake has no
  // sockets; the relay child calls open() before srv_.start(), the line order shows it)
  const auto calls = air.calls_of("host");
  CHECK(index_of(calls, "CreateNetwork") != std::string::npos);
  // the pump puts the room list into the advert (no room yet: 0 rooms) and keeps it
  CHECK(wait_for([&] { return air.logged("host: advertise 0 room(s)"); }, 2000));
  // the local_ip override: the LDN address while hosting, the fallback once LDN is off
  CHECK_EQ(dm.mode->local_ip([] { return std::string("192.168.1.111"); }), lip);
  relay->stop();
  CHECK(!server_answers(port));
  CHECK(wait_for([&] { return !dm.mode->link().active(); }, 2000));
  const auto calls2 = air.calls_of("host");
  const size_t d = index_of(calls2, "DestroyNetwork");
  CHECK(d != std::string::npos && index_of(calls2, "CloseAccessPoint", d) != std::string::npos &&
        index_of(calls2, "Exit", d) != std::string::npos);
  CHECK_EQ(dm.mode->local_ip([] { return std::string("192.168.1.111"); }), std::string("192.168.1.111"));
  // the network does not come up (ldn:u refuses to open): no server is started, the app gets the reason
  DeskMode bad(air, "bad");
  {
    std::lock_guard<std::mutex> g(air.mu);
    bad.c.state = LState::Error;   // Initialize refuses (bad state)
  }
  lan_host::Options ob = o;
  ob.ldn = bad.mode->host_hooks();
  auto relay2 = lan_host::make_relay_child(ob);
  std::string err2;
  CHECK(!relay2->ensure_local_server(ro, {}, &err2));
  CHECK(err2.find("LDN") != std::string::npos);
  CHECK(!relay2->running() && !server_answers(port));
  std::printf("  refused: %s\n", err2.c_str());
}

// ------------------------------------------------------------------------------------------------ 6. two AppMachines

namespace {

class LdnPlatform final : public PlatformServices {
 public:
  explicit LdnPlatform(LdnMode* m) : m_(m) {}
  Os os() const override { return Os::Switch; }
  double now_s() const override { return mono_s(); }
  std::string local_ip() const override { return m_->local_ip([] { return std::string("127.0.0.2"); }); }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }

 private:
  LdnMode* m_;
};

// "169.254.X.1:port" -> "127.0.0.1:port": the desk has no LDN interface
std::string desk_route(const std::string& a) {
  const auto c = a.rfind(':');
  return "127.0.0.1" + (c == std::string::npos ? std::string() : a.substr(c));
}

struct SwitchMachine {   // main_switch.cpp's wiring with "ldnlan" (+ "lanhost" for the host)
  DeskMode dm;
  LdnPlatform plat;
  std::unique_ptr<LobbyClient> client;
  std::unique_ptr<LobbyService> lobby;
  std::unique_ptr<LanDiscovery> lan;
  std::unique_ptr<RelayChild> relay;
  std::unique_ptr<AppMachine> m;
  std::vector<AppRequests> reqs;
  SwitchMachine(Air& air, const std::string& name, const fs::path& dir, int port, bool host)
      : dm(air, name), plat(dm.mode.get()) {
    client = dm.mode->wrap(make_tcp_lobby_client(), desk_route);
    lobby = make_lobby_service(*client, plat);
    lan = dm.mode->make_discovery([] { return mono_s(); });
    if (host) {
      lan_host::Options o;
      o.bind_ip = "127.0.0.1";
      o.build_note = "desk test";
      o.ldn = dm.mode->host_hooks();
      relay = lan_host::make_relay_child(o);
    }
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::Switch;
    cfg.rom_path = "/rom/not/here.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of({{"BLT2_CONFIG_DIR", dir.u8string()}, {"BLT2_LOBBY_PORT", std::to_string(port)}});
    AppServices svc;
    svc.platform = &plat;
    svc.lobby_client = client.get();
    svc.lobby = lobby.get();
    svc.lan = lan.get();
    svc.relay = relay.get();
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  ~SwitchMachine() {   // main_switch.cpp's shutdown order: app, discovery, lobby, client, relay, then the LDN mode
    m.reset();
    lan.reset();
    lobby.reset();
    client.reset();
    relay.reset();
  }
  template <class Pred>
  bool until(Pred pred, int timeout_ms) {
    return wait_for([&] {
      m->tick(mono_s());
      reqs.push_back(m->take_requests());
      return pred();
    }, timeout_ms);
  }
  std::optional<session::SessionConfig> started() const {
    for (const auto& r : reqs) {
      if (r.start_session) return r.start_session;
    }
    return std::nullopt;
  }
};

}  // namespace

TEST(ldn_app_machine_switch_hosts_switch_joins) {
  Air air;
  const int port = port_base() + 1;
  test::Scratch sc("ldn-app");
  SwitchMachine a(air, "host", sc.dir / "a", port, true);
  SwitchMachine b(air, "sta", sc.dir / "b", port, false);
  a.m->apply(make_action(UiActionKind::SetPlayerName, "Konsol"));
  b.m->apply(make_action(UiActionKind::SetPlayerName, "Ikinci"));
  a.m->apply(nav_action(AppState::Lan));
  CHECK(a.until([&] { return a.m->snapshot().platform.can_host_lan; }, 2000));
  a.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  CHECK(a.dm.mode->link().hosting());
  const std::string hip = a.dm.mode->link().local_ip();
  CHECK(hip.rfind("169.254.", 0) == 0);
  // the station scans and lists the room from the advert
  b.m->apply(nav_action(AppState::Lan));
  CHECK(b.until([&] { return !b.m->snapshot().lan.rooms.empty(); }, 8000));
  if (b.m->snapshot().lan.rooms.empty()) return;
  const UiRoomRow row = b.m->snapshot().lan.rooms[0];
  std::printf("  station lists \"%s\" by %s at %s (%d/%d)\n", row.name.c_str(), row.host_name.c_str(), row.server_addr.c_str(),
              row.players, row.max_players);
  CHECK(row.compatible && row.players == 1 && row.server_addr == hip + ":" + std::to_string(port));
  CHECK_EQ(row.host_name, std::string("Konsol"));
  CHECK(!b.m->snapshot().problem.has_value());   // no AP-isolation card
  b.m->apply(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 8000));
  CHECK(b.dm.mode->link().status().mode == Mode::Connected);
  CHECK(b.plat.local_ip().rfind("169.254.", 0) == 0);
  CHECK(a.until([&] { return a.m->snapshot().room.start_enabled; }, 6000));
  // the room has no host migration (forced off in LDN rooms): no caps listed
  if (auto snap = a.lobby->snapshot()) {
    for (const auto& p : snap->room.players) CHECK(!p.caps.has_value());
  }
  // the advert follows the room (2 players; a connected station does not scan, the host's own advert shows it)
  CHECK(a.until([&] {
    Advert ad;
    return decode_advert(a.dm.mode->link().advert(), &ad) && !ad.rooms.empty() && ad.rooms[0].players == 2;
  }, 4000));
  b.m->apply(make_action(UiActionKind::SendChat, "merhaba ldn"));
  CHECK(a.until([&] {
    const auto& chat = a.m->snapshot().room.chat;
    return !chat.empty() && chat.back().author == "Ikinci" && chat.back().text.get(Lang::Tr) == "merhaba ldn";
  }, 6000));
  a.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(a.until([&] { return a.started().has_value(); }, 6000));
  CHECK(b.until([&] { return b.started().has_value(); }, 6000));
  const auto ca = a.started();
  const auto cb = b.started();
  if (ca && cb) {
    CHECK(ca->kind == session::SessionKind::RoomHost && cb->kind == session::SessionKind::RoomClient);
    CHECK_EQ(ca->role, std::string("parent"));
    CHECK_EQ(cb->role, std::string("child"));
    CHECK(!ca->hostmig && !cb->hostmig);
    CHECK_EQ(cb->relay_addr, hip + ":" + std::to_string(port));   // the station's relay = the LDN host
    std::printf("  host relay %s, station relay %s\n", ca->relay_addr.c_str(), cb->relay_addr.c_str());
  }
  // the station leaves: LeaveRoom, then Disconnect; back on the LAN list it scans again
  b.m->post_command("leave");
  CHECK(b.until([&] { return b.m->state() == AppState::Lan; }, 4000));
  CHECK(b.until([&] { return b.dm.mode->link().status().mode == Mode::Station; }, 4000));
  // the host leaves and closes its server: the network goes (DestroyNetwork -> CloseAccessPoint)
  a.m->post_command("leave");
  CHECK(a.until([&] { return a.m->state() == AppState::Lan; }, 4000));
  a.m->apply(make_action(UiActionKind::StopLanServer));
  CHECK(wait_for([&] { return !server_answers(port); }, 3000));
  CHECK(wait_for([&] { return !a.dm.mode->link().hosting(); }, 3000));
  const auto calls = air.calls_of("host");
  const size_t d = index_of(calls, "DestroyNetwork");
  CHECK(d != std::string::npos && index_of(calls, "CloseAccessPoint", d) != std::string::npos);
  // the station's list empties (the network is gone)
  CHECK(b.until([&] { return b.m->snapshot().lan.rooms.empty(); }, 4000));
}

// ------------------------------------------------------------------------------------------------ 7. [v3.1 LDN-7] the UI

namespace {

// the Wi-Fi LAN's UDP prober as the selectable discovery sees it (main thread only, as in the app)
struct WifiState {
  int starts = 0, enables = 0, wakes = 0;
  bool on = false;
};
class FakeWifi final : public LanDiscovery {
 public:
  explicit FakeWifi(std::shared_ptr<WifiState> s) : s_(std::move(s)) {}
  void start(const std::string&, int) override { ++s_->starts; }
  void set_enabled(bool on) override {
    if (on && !s_->on) ++s_->enables;
    s_->on = on;
  }
  void wake() override { ++s_->wakes; }
  ProbeSnapshot snapshot() const override {
    ProbeSnapshot p;
    FoundServer fs;   // a desktop's room on the Wi-Fi LAN
    fs.addr = "192.168.1.20:26790";
    fs.relay_port = 26790;
    fs.proto = kNetProto;
    RoomSummary r;
    r.room_id = "WIFI-1";
    r.room_name = "Mac'in odası";
    r.host_name = "Mac";
    r.player_count = 1;
    r.max_players = 8;
    r.net_proto = kNetProto;
    r.mode = std::string("lan");
    fs.rooms.push_back(r);
    fs.last_seen_s = mono_s();
    p.servers.push_back(fs);
    return p;
  }
  void stop() override { s_->on = false; }

 private:
  std::shared_ptr<WifiState> s_;
};

struct UiOpts {
  bool host = false;
  bool start_wireless = false;
  bool mitm = false;
  int64_t lcid = kTestTitle;
  int idle_exit_ms = 200;
  int transient_init_ms = kTransientInitMs;   // [3.5 LDN-KART]
};

struct UiMachine {   // main_switch.cpp's LDN-7 wiring: the selector, the selectable discovery, the gated client and hooks
  Console c;
  std::unique_ptr<LdnMode> mode;
  std::unique_ptr<LdnPlatform> plat;
  std::shared_ptr<WifiState> wifi = std::make_shared<WifiState>();
  std::unique_ptr<LobbyClient> client;
  std::unique_ptr<LobbyService> lobby;
  std::unique_ptr<LanDiscovery> lan;
  std::unique_ptr<RelayChild> relay;
  std::unique_ptr<LdnUi> ui;
  std::unique_ptr<AppMachine> m;
  UiFrameInput last;
  std::vector<std::string> blocked_seen;   // create_blocked_reason texts seen on the LAN screen
  std::vector<AppRequests> reqs;
  UiMachine(Air& air, const std::string& name, const fs::path& dir, int port, UiOpts o) {
    c.name = name;
    ModeConfig mc;
    mc.static_hex = kStatic;
    mc.lcid = o.lcid;
    mc.mitm_suspected = o.mitm;
    LinkConfig lc = fast_cfg(o.lcid);
    lc.idle_exit_ms = o.idle_exit_ms;
    lc.transient_init_ms = o.transient_init_ms;
    mode = std::make_unique<LdnMode>(std::make_unique<FakeApi>(air, c), fake_sys(air, c), mc, lc);
    plat = std::make_unique<LdnPlatform>(mode.get());
    client = mode->wrap(make_tcp_lobby_client(), desk_route);
    lobby = make_lobby_service(*client, *plat);
    lan = mode->make_selectable_discovery([] { return mono_s(); }, std::make_unique<FakeWifi>(wifi));
    if (o.host) {
      lan_host::Options lo;
      lo.bind_ip = "127.0.0.1";
      lo.build_note = "desk test";
      lo.ldn = mode->host_hooks();
      relay = lan_host::make_relay_child(lo);
    }
    UiConfig uc;
    uc.start_wireless = o.start_wireless;
    uc.now_s = [] { return mono_s(); };
    uc.server_running = [this] { return relay && relay->running(); };
    uc.stop_server = [this] { if (relay) relay->stop(); };
    ui = std::make_unique<LdnUi>(*mode, uc);
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::Switch;
    cfg.rom_path = "/rom/not/here.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of({{"BLT2_CONFIG_DIR", dir.u8string()}, {"BLT2_LOBBY_PORT", std::to_string(port)}});
    AppServices svc;
    svc.platform = plat.get();
    svc.lobby_client = client.get();
    svc.lobby = lobby.get();
    svc.lan = lan.get();
    svc.relay = relay.get();
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  ~UiMachine() {   // main_switch.cpp's order: app, the selector, discovery, lobby, client, relay, then the LDN mode
    m.reset();
    ui.reset();
    lan.reset();
    lobby.reset();
    client.reset();
    relay.reset();
    mode.reset();
  }
  const UiFrameInput& frame() {
    m->tick(mono_s());
    reqs.push_back(m->take_requests());
    last = m->snapshot();
    ui->fill(last);
    if (last.state == AppState::Lan && !last.lan.create_blocked_reason.empty()) {
      const std::string b = last.lan.create_blocked_reason.get(Lang::Tr);
      if (blocked_seen.empty() || blocked_seen.back() != b) blocked_seen.push_back(b);
    }
    return last;
  }
  void act(const UiAction& a) {
    if (!ui->on_action(a, m->state())) m->apply(a);
  }
  void pick(bool wireless) { act(make_action(UiActionKind::Navigate, {}, static_cast<int>(AppState::Lan), wireless ? 1 : 0)); }
  template <class Pred>
  bool until(Pred pred, int timeout_ms) {
    return wait_for([&] {
      frame();
      return pred();
    }, timeout_ms);
  }
  std::string card_title() const { return last.problem ? last.problem->title.get(Lang::Tr) : std::string(); }
  std::string card_action() const { return last.problem ? last.problem->action.get(Lang::Tr) : std::string(); }
};

bool has_call(Air& air, const std::string& who, const std::string& call) {
  const auto v = air.calls_of(who);
  return std::find(v.begin(), v.end(), call) != v.end();
}

}  // namespace

TEST(ldn_ui_selector_wifi_default_and_switch) {
  Air air;
  test::Scratch sc("ldn-ui-sel");
  UiOpts o;
  o.idle_exit_ms = 5000;   // the release on Wi-Fi must not wait for it
  UiMachine a(air, "a", sc.dir / "a", port_base() + 2, o);
  a.act(nav_action(AppState::Lan));
  CHECK(a.until([&] { return a.wifi->on && !a.last.lan.rooms.empty(); }, 2000));
  // Wi-Fi by default: the selector is drawn, the Wi-Fi prober runs, ldn:u is never opened
  CHECK(a.last.platform.can_wireless && !a.last.lan.wireless && !a.ui->wireless() && !a.mode->wireless());
  CHECK(!a.last.lan.rooms[0].wireless && a.last.lan.rooms[0].server_addr == "192.168.1.20:26790");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  a.frame();
  CHECK(air.calls_of("a").empty() && !a.mode->link().active());
  CHECK(!a.last.problem.has_value());
  // a 169.254 address on the Wi-Fi LAN (a host without DHCP) goes to the TCP client unchanged on Wi-Fi: no LDN Connect
  {
    auto inner = std::make_unique<RecordingClient>();
    RecordingClient* rec = inner.get();
    auto gated = make_lobby_client(std::move(inner), a.mode->link(), {}, [] { return false; });
    ClientRequest join;
    join.kind = ClientRequest::Kind::JoinRoom;
    CHECK(gated->request("169.254.3.7:26790", 26790, join, 0).ok);
    CHECK(rec->seen.size() == 1u && air.calls_of("a").empty());
  }
  // Kablosuz: the prober stops, the link scans; the Wi-Fi room is not listed (it cannot be reached on LDN)
  a.pick(true);
  CHECK(a.ui->wireless() && a.mode->wireless());
  CHECK(a.until([&] { return !a.wifi->on && a.last.lan.wireless && has_call(air, "a", "OpenStation"); }, 2000));
  CHECK(a.last.lan.rooms.empty());
  CHECK(air.logged("ui: selector -> Kablosuz"));
  // back to Wi-Fi: ldnExit at once (not after the 5 s idle), the prober waits for the internet, Oda Kur says why
  a.pick(false);
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(a.until([&] { return has_call(air, "a", "Exit"); }, 1500));
  const double exit_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  CHECK(a.until([&] { return a.wifi->on && !a.last.lan.rooms.empty(); }, 4000));
  std::printf("  Wi-Fi picked: ldnExit after %.0f ms (idle exit 5000 ms), the prober back; Oda Kur lines seen: %zu\n", exit_ms,
              a.blocked_seen.size());
  CHECK(exit_ms < 1000);
  CHECK(std::find(a.blocked_seen.begin(), a.blocked_seen.end(), std::string("Wi-Fi'a dönülüyor…")) != a.blocked_seen.end());
  CHECK(a.last.lan.create_blocked_reason.empty());
  CHECK(air.logged("discovery: the Wi-Fi prober runs again"));
  // leaving the screen puts the selector back on Wi-Fi; the press is ignored off the LAN screen
  a.pick(true);
  CHECK(a.ui->wireless());
  a.act(nav_action(AppState::Home));
  a.frame();
  CHECK(!a.ui->wireless() && !a.mode->wireless() && !a.last.lan.wireless);
  a.pick(true);
  a.frame();
  CHECK(!a.ui->wireless() && a.m->state() == AppState::Home);
}

// [3.7 P-CILA H-412] a local-play room has no internet (CreateNetwork drops the Wi-Fi): with the selector on Kablosuz the Switch host
// clears the room's internet-cast flags after the app's snapshot and takes the owner's SetRoomCast itself; on Wi-Fi both pass unchanged
TEST(ldn_ui_no_internet_cast_in_local_play) {
  Air air;
  test::Scratch sc("ldn-ui-cast");
  UiMachine a(air, "a", sc.dir / "a", port_base() + 2, UiOpts{});   // no host: nothing binds
  a.act(nav_action(AppState::Lan));
  a.frame();
  const UiAction cast_on = make_action(UiActionKind::SetRoomCast, {}, 1);
  auto filled = [&]() {
    UiFrameInput f = a.m->snapshot();
    f.room.cast_can = f.room.cast_on = f.room.cast_live = f.room.cast_badge = true;
    f.room.cast_watchers = 2;
    a.ui->fill(f);
    return f;
  };
  UiFrameInput wifi = filled();   // Wi-Fi: the flags stay, the app gets the switch
  CHECK(!wifi.lan.wireless && wifi.room.cast_can && wifi.room.cast_badge && wifi.room.cast_watchers == 2);
  CHECK(!a.ui->on_action(cast_on, AppState::Room));
  a.pick(true);
  CHECK(a.ui->wireless());
  UiFrameInput ldn = filled();
  CHECK(ldn.lan.wireless && !ldn.room.cast_can && !ldn.room.cast_on && !ldn.room.cast_live && !ldn.room.cast_badge);
  CHECK(ldn.room.cast_watchers == 0);
  CHECK(a.ui->on_action(cast_on, AppState::Room));
  CHECK(air.logged("internet cast switch is not offered in a local-play room"));
}

TEST(ldn_ui_wireless_room_host_lost_ends_at_once) {
  Air air;
  test::Scratch sc("ldn-ui-room");
  const int port = port_base() + 3;
  UiOpts ho;
  ho.host = true;
  UiMachine a(air, "host", sc.dir / "a", port, ho);
  UiMachine b(air, "sta", sc.dir / "b", port, UiOpts{});
  a.act(make_action(UiActionKind::SetPlayerName, "Konsol"));
  b.act(make_action(UiActionKind::SetPlayerName, "Ikinci"));
  a.act(nav_action(AppState::Lan));
  b.act(nav_action(AppState::Lan));
  a.frame();
  b.frame();
  a.pick(true);
  b.pick(true);
  CHECK(a.until([&] { return a.last.platform.can_host_lan; }, 2000));
  a.act(make_action(UiActionKind::HostLanRoom));   // "Lokal Oyun Odası Kur"
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  CHECK(a.mode->link().hosting());
  // the station's list: the Kablosuz badge and the scan's link level
  CHECK(b.until([&] { return !b.last.lan.rooms.empty(); }, 8000));
  if (b.last.lan.rooms.empty()) return;
  const UiRoomRow row = b.last.lan.rooms[0];
  CHECK(row.wireless && row.link_level == 3 && row.server_addr.rfind("169.254.", 0) == 0);
  b.act(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 8000));
  CHECK(b.mode->link().status().mode == Mode::Connected);
  // the host console sleeps: its network is destroyed; the station's room ends at once (no 8 failed polls) with the card
  const auto t0 = std::chrono::steady_clock::now();
  air.sleep_host(a.c);
  CHECK(b.until([&] { return b.m->state() == AppState::Lan; }, 6000));
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  b.frame();
  std::printf("  station back on the LAN screen %.0f ms after the host slept; card \"%s\": %s\n", ms, b.card_title().c_str(),
              b.card_action().c_str());
  CHECK(ms < 3500);   // the old rule: 8 polls x 1.2 s
  CHECK(b.ui->card_kind() == Card::Lost);
  CHECK_EQ(b.card_title(), std::string("Odayı kuran konsol ayrıldı"));   // [3.5 LDN-KART] LK-1
  CHECK(b.card_action().find("uyumuş") != std::string::npos);
  CHECK(b.last.problem && b.last.problem->detail.find("DestroyedBySystem") != std::string::npos);
  b.act(make_action(UiActionKind::ProblemDismiss));
  b.frame();
  CHECK(!b.ui->card_kind() && !b.last.problem.has_value());
  // the host closes its room for good: a station in it sees "the host closed its room" (DestroyedByUser)
  CHECK(a.until([&] { return a.mode->link().hosting(); }, 3000));   // the network came back after the sleep
  CHECK(b.until([&] { return !b.last.lan.rooms.empty(); }, 8000));
  if (b.last.lan.rooms.empty()) return;
  const UiRoomRow row2 = b.last.lan.rooms[0];
  b.act(make_action(UiActionKind::JoinRoom, row2.room_id, 0, -1, row2.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 8000));
  a.mode->link().host_close();   // as "LAN sunucusunu kapat" does after the server
  CHECK(b.until([&] { return b.m->state() == AppState::Lan; }, 6000));
  b.frame();
  CHECK(b.ui->card_kind() == Card::Lost && b.card_title() == "Odayı kuran konsol ayrıldı" &&
        b.card_action().find("Oda kapandı.") != std::string::npos);
}

TEST(ldn_ui_cards_full_join_create_identity_mitm) {
  Air air;
  test::Scratch sc("ldn-ui-cards");
  const int port = port_base() + 4;
  UiOpts ho;
  ho.host = true;
  UiMachine a(air, "host", sc.dir / "a", port, ho);
  UiMachine b(air, "sta", sc.dir / "b", port, UiOpts{});
  for (UiMachine* x : {&a, &b}) {
    x->act(nav_action(AppState::Lan));
    x->frame();
    x->pick(true);
  }
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  CHECK(b.until([&] { return !b.last.lan.rooms.empty(); }, 8000));
  if (b.last.lan.rooms.empty()) return;
  const UiRoomRow row = b.last.lan.rooms[0];
  // 1. the network is full (8 consoles): no Connect, the full card over the app's join card
  {
    std::lock_guard<std::mutex> g(air.mu);
    air.report_full = true;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(250));   // a scan with 8/8
  b.act(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.ui->card_kind().has_value() && !b.last.lan.join_busy; }, 8000));
  CHECK(b.ui->card_kind() == Card::Full && b.card_title() == "Lokal oyun odası dolu (8/8)");
  CHECK(!has_call(air, "sta", "Connect") && b.m->state() == AppState::Lan);
  b.act(make_action(UiActionKind::ProblemDismiss));
  {
    std::lock_guard<std::mutex> g(air.mu);
    air.report_full = false;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(250));   // a scan with 1/8 again
  // 2. a join that never connects (no StationConnected): the join card
  {
    std::lock_guard<std::mutex> g(air.mu);
    b.c.connect_never = true;
  }
  b.act(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.ui->card_kind().has_value() && !b.last.lan.join_busy; }, 9000));
  CHECK(b.ui->card_kind() == Card::JoinFailed && b.card_title() == "Lokal oyun odasına bağlanılamadı");
  std::printf("  join card detail: %s\n", b.last.problem ? b.last.problem->detail.c_str() : "-");
  b.act(make_action(UiActionKind::ProblemDismiss));
  {
    std::lock_guard<std::mutex> g(air.mu);
    b.c.connect_never = false;
  }
  // 3. this console's network does not come up: the creation card
  a.act(make_action(UiActionKind::LeaveRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Lan; }, 4000));
  a.act(make_action(UiActionKind::StopLanServer));
  CHECK(a.until([&] { return !a.mode->link().hosting(); }, 3000));
  {
    std::lock_guard<std::mutex> g(air.mu);
    a.c.create_rc = rc_make(203, 33);
  }
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.ui->card_kind().has_value() && !a.last.lan.create_busy; }, 8000));
  CHECK(a.ui->card_kind() == Card::CreateFailed && a.card_title() == "Lokal oyun odası kurulamadı" && a.m->state() == AppState::Lan);
  std::printf("  create card detail: %s\n", a.last.problem ? a.last.problem->detail.c_str() : "-");
  a.act(make_action(UiActionKind::ProblemDismiss));
  a.frame();
  CHECK(!a.last.problem.has_value());
  // 4. ldn:u refused (Initialize fails): the identity card, once per pick
  UiMachine d(air, "denied", sc.dir / "d", port, UiOpts{});
  {
    std::lock_guard<std::mutex> g(air.mu);
    d.c.state = LState::Error;   // Initialize answers "bad state"
  }
  d.act(nav_action(AppState::Lan));
  d.frame();
  d.pick(true);
  CHECK(d.until([&] { return d.ui->card_kind().has_value(); }, 3000));
  CHECK(d.ui->card_kind() == Card::Identity && d.card_title() == "Lokal oyun kullanılamıyor!" &&
        d.card_action() == "Lokal oyun için Octoblast'ı ana menü simgesinden aç.");
  d.act(make_action(UiActionKind::ProblemDismiss));
  std::this_thread::sleep_for(std::chrono::milliseconds(2300));   // Initialize is tried again after 2 s: no second card
  d.frame();
  CHECK(!d.ui->card_kind() && d.mode->link().status().init_fail >= 2u);
  // 5. not started from the forwarder (LCID -1): the identity card at once, the scans still run (only alike consoles)
  UiOpts lo;
  lo.lcid = -1;
  UiMachine t(air, "takeover", sc.dir / "t", port, lo);
  t.act(nav_action(AppState::Lan));
  t.frame();
  t.pick(true);
  t.frame();
  CHECK(t.ui->card_kind() == Card::Identity && t.last.problem && t.last.problem->detail.find("LCID -1") != std::string::npos);
  CHECK(t.until([&] { return has_call(air, "takeover", "OpenStation"); }, 2000));
  // 6. ldn_mitm looks installed: its card when Kablosuz is picked; Wi-Fi clears it
  UiOpts mo;
  mo.mitm = true;
  UiMachine x(air, "mitm", sc.dir / "x", port, mo);
  x.act(nav_action(AppState::Lan));
  x.frame();
  x.pick(true);
  x.frame();
  CHECK(x.ui->card_kind() == Card::Mitm && x.card_title() == "ldn_mitm açık görünüyor");
  x.pick(false);
  x.frame();
  CHECK(!x.ui->card_kind() && !x.last.problem.has_value());
}

TEST(ldn_ui_switch_stops_idle_ldn_server) {
  Air air;
  test::Scratch sc("ldn-ui-stop");
  const int port = port_base() + 5;
  UiOpts ho;
  ho.host = true;
  UiMachine a(air, "host", sc.dir / "a", port, ho);
  a.act(nav_action(AppState::Lan));
  a.frame();
  a.pick(true);
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  a.act(make_action(UiActionKind::LeaveRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Lan; }, 4000));
  // the server waits for its idle exit (15 s) and keeps the network
  CHECK(a.relay->running() && a.mode->link().hosting());
  {   // the Kablosuz rows while this console hosts: its own server (loopback) with the badge and no bars, an LDN room
      // with the scan's level (none scanned here: -1), a Wi-Fi / typed-in room left out
    UiFrameInput in = a.m->snapshot();
    UiRoomRow own, ldn, wifi;
    own.server_addr = "127.0.0.1:" + std::to_string(port);
    ldn.server_addr = "169.254.77.1:26790";
    wifi.server_addr = "192.168.1.20:26790";
    in.lan.rooms = {own, wifi, ldn};
    a.ui->fill(in);
    CHECK(in.lan.rooms.size() == 2u);
    if (in.lan.rooms.size() == 2u) {
      CHECK(in.lan.rooms[0].wireless && in.lan.rooms[0].link_level == -1 && in.lan.rooms[0].server_addr == own.server_addr);
      CHECK(in.lan.rooms[1].wireless && in.lan.rooms[1].link_level == -1 && in.lan.rooms[1].server_addr == ldn.server_addr);
    }
  }
  // Wi-Fi: the idle LDN server stops at once, DestroyNetwork, ldnExit; a Wi-Fi room afterwards has no LDN network
  a.pick(false);
  CHECK(!a.relay->running());
  CHECK(a.until([&] { return !a.mode->link().active(); }, 2000));
  const auto calls = air.calls_of("host");
  const size_t dn = index_of(calls, "DestroyNetwork");
  CHECK(dn != std::string::npos && index_of(calls, "Exit", dn) != std::string::npos);
  CHECK(air.logged("the idle LAN server of the other kind was stopped"));
  CHECK(a.until([&] { return a.wifi->on; }, 7000));
  const size_t creates = std::count(calls.begin(), calls.end(), std::string("CreateNetwork"));
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  const auto calls2 = air.calls_of("host");
  CHECK(static_cast<size_t>(std::count(calls2.begin(), calls2.end(), std::string("CreateNetwork"))) == creates);
  CHECK(!a.mode->link().active());
}

// [v3.1 LDN-7T] ruling 139 (PLAN 8.1; the owner approved the 29 strings of docs/release/ldn_metin_onay/final_metinler.json,
// "Kablosuz / Wireless" became "Lokal oyun / Local play"). The cards (t14..t29) here, byte for byte in both languages; the
// screen texts (t01..t13) are drawn by ui/ and checked in the ui_host binary by tests/ui_host/check_ldn_ui.sh. The default:
// BLT2_SWITCH_LDN is ON, so every shipped and TEST NRO name shows the Wi-Fi | Lokal oyun selector and opens it on Wi-Fi
// (main_switch.cpp: ldn_ui = hosting_knob(BLT2_SWITCH_LDN, nro, "ldnlan", "noldn"), ldn_lan = ldn_ui && "ldnlan").
#ifndef BLT2_TEST_LDN_DEFAULT
#error "tests/CMakeLists.txt passes the shipped BLT2_SWITCH_LDN default as BLT2_TEST_LDN_DEFAULT"
#endif
TEST(ldn_ui_ruling139_texts_and_default) {
  CHECK(BLT2_TEST_LDN_DEFAULT == 1);
  const bool dflt = BLT2_TEST_LDN_DEFAULT != 0;
  struct Nro {
    const char* path;
    bool selector, lokal_first;
  };
  const Nro nros[] = {
      {"sdmc:/switch/octoblast/octoblast.nro", true, false},                          // the live NRO
      {"sdmc:/switch/octoblast_test/octoblast_test.nro", true, false},                // package_v3.sh's TEST zip
      {"sdmc:/switch/octoblast_test/octoblast_test_31e.nro", true, false},            // the LDN-7T TEST set
      {"sdmc:/switch/octoblast_test/octoblast_test_31e_perf.nro", true, false},
      {"sdmc:/switch/octoblast_test/octoblast_test_31e_hqxsync_perf.nro", true, false},
      {"sdmc:/switch/octoblast_test/octoblast_test_31e_ldnlan.nro", true, true},      // LDN-5's test override
      {"sdmc:/switch/octoblast_test/octoblast_test_31e_noldn.nro", false, false},     // the way back
      {"sdmc:/switch/octoblast_test/octoblast_test_31e_ldnlan_noldn.nro", false, false},
  };
  for (const Nro& n : nros) {
    const bool selector = blt2::switch_host::hosting_knob(dflt, n.path, "ldnlan", "noldn");
    const bool lokal_first = selector && blt2::switch_host::perf::name_has_token(n.path, "ldnlan");
    CHECK(selector == n.selector);
    CHECK(lokal_first == n.lokal_first);
  }
  CHECK(!UiConfig{}.start_wireless);   // the selector's start: Wi-Fi unless "ldnlan"
  struct Want {
    Card card;
    LostWhy why;
    const char *title_tr, *title_en, *action_tr, *action_en;
  };
  const Want want[] = {
      {Card::Identity, LostWhy::Other, "Lokal oyun kullanılamıyor!", "Local play is not available!",                // t14 t15
       "Lokal oyun için Octoblast'ı ana menü simgesinden aç.",
       "To use local play rooms, start Octoblast from its HOME menu icon."},
      {Card::Lost, LostWhy::HostClosed, "Odayı kuran konsol ayrıldı", "The console that created the room left",         // [3.5 LDN-KART] LK-1 LK-2
       "Oda kapandı. Listeden başka bir oda seç ya da kendi odanı kur.",
       "The room is closed. Pick another room from the list or create your own."},
      {Card::Lost, LostWhy::HostSlept, "Odayı kuran konsol ayrıldı", "The console that created the room left",          // [3.5 LDN-KART] LK-1 LK-3
       "Konsol uyumuş ya da oyunu kapatmış olabilir. Geri gelince odası listede yeniden görünür.",
       "It may have gone to sleep or closed the game. Its room shows up in the list again once it is back."},
      {Card::Lost, LostWhy::SignalLost, "Lokal oyun bağlantısı koptu!", "The local play connection was lost!",      // t16 t19
       "Sinyal kesildi. Konsolları birbirine yaklaştırıp listeden yeniden katıl.",
       "The signal was lost. Move the consoles closer together and join again from the list."},
      {Card::Lost, LostWhy::ThisConsole, "Bu konsol oyundan düştü", "This console dropped from the game",                 // [3.5 LDN-KART] LK-4 LK-5
       "Bu konsol uykuya geçmiş ya da HOME'a basılmış olabilir. Listeden yeniden katıl.",
       "This console may have gone to sleep or HOME may have been pressed. Join again from the list."},
      {Card::Lost, LostWhy::Other, "Lokal oyun bağlantısı koptu!", "The local play connection was lost!",           // t16 t21
       "Lokal oyun ağı kapandı. Listeden yeniden katıl.", "The local play network closed. Join again from the list."},
      {Card::Full, LostWhy::Other, "Lokal oyun odası dolu (8/8)", "The local play room is full (8/8)",              // t22 t23
       "Bir lokal oyun odasına en çok 8 konsol katılabilir. Başka bir oda seç ya da kendi odanı kur.",
       "At most 8 consoles can join one local play room. Pick another room or create your own."},
      {Card::JoinFailed, LostWhy::Other, "Lokal oyun odasına bağlanılamadı", "Could not join the local play room",   // t24 t25
       "Odayı kuran konsol açık ve yakında olmalı. Listeden tekrar dene.",
       "The host console must be on and nearby. Try again from the list."},
      {Card::CreateFailed, LostWhy::Other, "Lokal oyun odası kurulamadı", "Could not create the local play room",   // t26 t27
       "Tekrar dene. Olmazsa oyunu kapatıp ana menü simgesinden yeniden aç.",
       "Try again. If it still fails, close the game and start it again from its HOME menu icon."},
      {Card::Controllers, LostWhy::Other, "Lokal oyun için çok fazla kablosuz kumanda var",                          // [3.5 LDN-KART] LK-6 LK-7
       "Too many wireless controllers for local play",
       "Lokal oyunda her konsola en çok 2 kablosuz kumanda bağlanabilir. Bağlı kumanda sayısını 2'ye indirip tekrar dene. Kumandaları lokal oyuna girmeden önce eşleştir.",
       "Local play allows at most 2 wireless controllers per console. Bring the number of connected controllers down to 2 and try again. Pair controllers before you enter local play."},
      {Card::Mitm, LostWhy::Other, "ldn_mitm açık görünüyor", "ldn_mitm looks active",                              // t28 t29
       "Lokal oyun odaları ldn_mitm ile çalışmaz. ldn_mitm'i kapatıp konsolu yeniden başlat.",
       "Local play rooms do not work with ldn_mitm. Turn ldn_mitm off and restart the console."},
  };
  for (const Want& w : want) {
    const UiProblem p = make_card(w.card, w.why, "detail");
    CHECK(p.title.get(Lang::Tr) == w.title_tr);
    CHECK(p.title.get(Lang::En) == w.title_en);
    CHECK(p.action.get(Lang::Tr) == w.action_tr);
    CHECK(p.action.get(Lang::En) == w.action_en);
    CHECK(p.detail == "detail");
    // no card says "Kablosuz" / "wireless" any more (the mode's code name stays in comments and logs only)
    for (const std::string& s : {p.title.tr, p.title.en, p.action.tr, p.action.en}) {
      std::string low = s;
      std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
      if (w.card == Card::Controllers) continue;   // [3.5 LDN-KART] "kablosuz kumanda" / "wireless controllers" are the controllers, not the mode
      CHECK(low.find("kablosuz") == std::string::npos && low.find("wireless") == std::string::npos);
    }
  }
}


// ------------------------------------------------------------------------------------------------ [3.5 LDN-KART]

// 2203-0144 (too many wireless controllers on this console) in a creation and in a join gets its own card with the cause,
// not "could not create" / "could not join"; the technical line carries the Result and how many controllers were connected.
TEST(ldn_kart_controller_limit_card_create_and_join) {
  Air air;
  test::Scratch sc("ldn-kart-ctrl");
  const int port = port_base() + 8;
  UiOpts ho;
  ho.host = true;
  UiMachine a(air, "host", sc.dir / "a", port, ho);
  UiMachine b(air, "sta", sc.dir / "b", port, UiOpts{});
  for (UiMachine* x : {&a, &b}) {
    x->act(nav_action(AppState::Lan));
    x->frame();
    x->pick(true);
  }
  // 1. the host creates with 3 controllers: refused with 2203-0144
  {
    std::lock_guard<std::mutex> g(air.mu);
    a.c.create_rc = rc_make(203, 144);
  }
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.ui->card_kind().has_value() && !a.last.lan.create_busy; }, 8000));
  CHECK(a.ui->card_kind() == Card::Controllers && a.m->state() == AppState::Lan);
  CHECK_EQ(a.card_title(), std::string("Lokal oyun için çok fazla kablosuz kumanda var"));
  CHECK(a.card_action().find("en çok 2 kablosuz kumanda") != std::string::npos);
  CHECK(a.last.problem && a.last.problem->detail.find("2203-0144") != std::string::npos &&
        a.last.problem->detail.find("controllers") != std::string::npos);
  CHECK(a.mode->link().status().last_create_fail == Fail::Controllers);
  a.act(make_action(UiActionKind::ProblemDismiss));
  a.frame();
  CHECK(!a.last.problem.has_value());
  // 2. the same host with a refusal that is NOT the controller limit still gets the old card
  {
    std::lock_guard<std::mutex> g(air.mu);
    a.c.create_rc = rc_make(203, 33);
  }
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.ui->card_kind().has_value() && !a.last.lan.create_busy; }, 8000));
  CHECK(a.ui->card_kind() == Card::CreateFailed);
  a.act(make_action(UiActionKind::ProblemDismiss));
  // 3. a console with a Joy-Con pair and a single Joy-Con joins: Connect answers 2203-0144
  {
    std::lock_guard<std::mutex> g(air.mu);
    a.c.create_rc = 0;
  }
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  CHECK(b.until([&] { return !b.last.lan.rooms.empty(); }, 8000));
  if (b.last.lan.rooms.empty()) return;
  const UiRoomRow row = b.last.lan.rooms[0];
  {
    std::lock_guard<std::mutex> g(air.mu);
    b.c.connect_rc = rc_make(203, 144);
  }
  b.act(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.ui->card_kind().has_value() && !b.last.lan.join_busy; }, 8000));
  CHECK(b.ui->card_kind() == Card::Controllers && b.m->state() == AppState::Lan);
  CHECK(b.last.problem && b.last.problem->detail.find("Connect") != std::string::npos &&
        b.last.problem->detail.find("2203-0144") != std::string::npos);
  CHECK(b.mode->link().status().last_connect_fail == Fail::Controllers);
  b.act(make_action(UiActionKind::ProblemDismiss));
  // 4. fewer controllers: the same join goes through, no card
  {
    std::lock_guard<std::mutex> g(air.mu);
    b.c.connect_rc = 0;
  }
  b.act(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 8000));
  CHECK(!b.ui->card_kind().has_value());
}

// LDN-0017: Initialize answering 2203-0017 (seen right after a joined network went away, gone on the next try) is retried
// without the identity card; the same refusal lasting longer than the config's limit, or any other refusal, still gets it.
TEST(ldn_kart_0017_is_not_the_identity_card) {
  Air air;
  test::Scratch sc("ldn-kart-0017");
  const int port = port_base() + 9;
  UiOpts o;
  o.transient_init_ms = 1500;
  UiMachine d(air, "after-drop", sc.dir / "d", port, o);
  {
    std::lock_guard<std::mutex> g(air.mu);
    d.c.init_rc = rc_make(203, 17);
  }
  d.act(nav_action(AppState::Lan));
  d.frame();
  d.pick(true);
  CHECK(d.until([&] { return has_call(air, "after-drop", "Initialize"); }, 2000));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  d.frame();
  CHECK(!d.ui->card_kind().has_value() && !d.last.problem.has_value());   // the first refusal: quiet
  CHECK(d.mode->link().status().init_fail == 0u && d.mode->link().status().init_transient >= 1u);
  CHECK(d.mode->link().status().last_init_rc == rc_make(203, 17));
  // the console recovers on the retry: LDN opens, still no card
  {
    std::lock_guard<std::mutex> g(air.mu);
    d.c.init_rc = 0;
  }
  CHECK(d.until([&] { return d.mode->link().status().active; }, 5000));
  CHECK(!d.ui->card_kind().has_value());
  // a refusal that never clears: counted after the limit (retries every 2 s): the identity card, once
  UiMachine e(air, "stuck", sc.dir / "e", port, o);
  {
    std::lock_guard<std::mutex> g(air.mu);
    e.c.init_rc = rc_make(203, 17);
  }
  e.act(nav_action(AppState::Lan));
  e.frame();
  e.pick(true);
  CHECK(e.until([&] { return e.ui->card_kind().has_value(); }, 6000));
  CHECK(e.ui->card_kind() == Card::Identity && e.mode->link().status().init_fail >= 1u);
  // any other refusal counts at once (the 3.1 behaviour): see ldn_ui_cards_full_join_create_identity_mitm step 4
  UiMachine f(air, "other", sc.dir / "f", port, o);
  {
    std::lock_guard<std::mutex> g(air.mu);
    f.c.init_rc = rc_make(203, 98);
  }
  f.act(nav_action(AppState::Lan));
  f.frame();
  f.pick(true);
  CHECK(f.until([&] { return f.ui->card_kind().has_value(); }, 3000));
  CHECK(f.ui->card_kind() == Card::Identity);
}

// the card that says why a room ended: it follows the player to the room list and Ana ekran, survives the app passing through
// the Room screen with the link down, is closed only by the player (or a new room action), is not raised twice for one ending,
// and the app's own "room closed" answer in a room this console was in is the same card as the network's DestroyedByUser.
TEST(ldn_kart_return_card_stays_and_names_the_cause) {
  Air air;
  test::Scratch sc("ldn-kart-return");
  const int port = port_base() + 10;
  UiOpts ho;
  ho.host = true;
  UiMachine a(air, "host", sc.dir / "a", port, ho);
  UiMachine b(air, "sta", sc.dir / "b", port, UiOpts{});
  for (UiMachine* x : {&a, &b}) {
    x->act(nav_action(AppState::Lan));
    x->frame();
    x->pick(true);
  }
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  CHECK(b.until([&] { return !b.last.lan.rooms.empty(); }, 8000));
  if (b.last.lan.rooms.empty()) return;
  const UiRoomRow row = b.last.lan.rooms[0];
  b.act(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 8000));
  // 1. the host console leaves: the card on the room list names the cause (the host console), not this console
  a.mode->link().host_close();
  CHECK(b.until([&] { return b.m->state() == AppState::Lan && b.ui->card_kind() == Card::Lost; }, 6000));
  CHECK_EQ(b.card_title(), std::string("Odayı kuran konsol ayrıldı"));
  // 2. the screen changes underneath it (Ana ekran, the selector goes back to Wi-Fi by itself, then the room list again)
  b.act(nav_action(AppState::Home));
  b.frame();
  b.frame();
  CHECK(!b.ui->wireless());
  CHECK(b.ui->card_kind() == Card::Lost && b.card_title() == "Odayı kuran konsol ayrıldı");   // still there, on Ana ekran
  b.act(nav_action(AppState::Lan));
  b.frame();
  CHECK(b.ui->card_kind() == Card::Lost && b.card_title() == "Odayı kuran konsol ayrıldı");   // and on the room list
  // 3. the app passing through the Room screen while the link is down does not wipe it
  {
    UiFrameInput f = b.last;
    f.state = AppState::Room;
    b.ui->fill(f);
    f.state = AppState::Lan;
    b.ui->fill(f);
    CHECK(b.ui->card_kind() == Card::Lost && f.problem && f.problem->title.get(Lang::Tr) == "Odayı kuran konsol ayrıldı");
  }
  // 4. the player closes it
  b.act(make_action(UiActionKind::ProblemDismiss));
  b.frame();
  CHECK(!b.ui->card_kind() && !b.last.problem.has_value());
}

// L7T-2: the host console leaves its room first (the lobby answers "room closed", the network is still up), the player closes
// the card, and later the network goes too: one ending, one card, and it names the host console, not this console.
TEST(ldn_kart_one_ending_one_card) {
  Air air;
  test::Scratch sc("ldn-kart-one");
  const int port = port_base() + 12;
  UiOpts ho;
  ho.host = true;
  UiMachine a(air, "host", sc.dir / "a", port, ho);
  UiMachine b(air, "sta", sc.dir / "b", port, UiOpts{});
  for (UiMachine* x : {&a, &b}) {
    x->act(nav_action(AppState::Lan));
    x->frame();
    x->pick(true);
  }
  a.act(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  CHECK(b.until([&] { return !b.last.lan.rooms.empty(); }, 8000));
  if (b.last.lan.rooms.empty()) return;
  const UiRoomRow row = b.last.lan.rooms[0];
  b.act(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 8000));
  a.act(make_action(UiActionKind::LeaveRoom));   // the host console leaves its room: the room closes (ruling 148)
  CHECK(b.until([&] { return b.m->state() == AppState::Lan; }, 8000));
  b.frame();
  const bool network_still_up = b.mode->link().status().mode == Mode::Connected;
  CHECK(b.ui->card_kind() == Card::Lost);
  CHECK_EQ(b.card_title(), std::string("Odayı kuran konsol ayrıldı"));   // the app's "room closed", as the host card
  std::printf("  card from the lobby's answer (network %s): %s\n", network_still_up ? "still up" : "already gone",
              b.last.problem ? b.last.problem->detail.c_str() : "-");
  b.act(make_action(UiActionKind::ProblemDismiss));
  b.frame();
  CHECK(!b.last.problem.has_value());
  a.act(make_action(UiActionKind::StopLanServer));   // the network goes now
  CHECK(a.until([&] { return !a.mode->link().hosting(); }, 5000));
  CHECK(b.until([&] { return b.mode->link().status().mode != Mode::Connected; }, 5000));
  for (int i = 0; i < 20; ++i) b.frame();
  CHECK(!b.ui->card_kind().has_value() && !b.last.problem.has_value());   // no second card for the same ending
}

TEST(ldn_kart_room_closed_answer_becomes_the_host_card) {
  Air air;
  test::Scratch sc("ldn-kart-closed");
  const int port = port_base() + 11;
  UiMachine b(air, "sta", sc.dir / "b", port, UiOpts{});
  b.act(nav_action(AppState::Lan));
  b.frame();
  b.pick(true);
  b.frame();
  auto closed = [] { return app::make_problem(ProblemCode::RoomClosed, Os::Switch, "Oda bulunamadi."); };
  // a join that found nothing (the room list never was left for a room): the app's own card, no host card
  {
    UiFrameInput f = b.last;
    f.state = AppState::Lan;
    f.problem = closed();
    b.ui->fill(f);
    CHECK(!b.ui->card_kind().has_value() && f.problem && f.problem->code == ProblemCode::RoomClosed);
  }
  // back from a room: the host card, at once, with the lobby's answer behind "Ayrıntı"
  {
    UiFrameInput f = b.last;
    f.state = AppState::Room;
    b.ui->fill(f);
    f.state = AppState::Lan;
    f.problem = closed();
    b.ui->fill(f);
    CHECK(b.ui->card_kind() == Card::Lost);
    CHECK(f.problem && f.problem->title.get(Lang::Tr) == "Odayı kuran konsol ayrıldı" &&
          f.problem->detail.find("room closed") != std::string::npos);
  }
  // Wi-Fi picked (no local-play room): the app's card is left alone
  b.pick(false);
  {
    UiFrameInput f = b.last;
    f.state = AppState::Room;
    b.ui->fill(f);
    f.state = AppState::Lan;
    f.problem = closed();
    b.ui->fill(f);
    CHECK(!b.ui->card_kind().has_value() && f.problem && f.problem->code == ProblemCode::RoomClosed);
  }
}

// ------------------------------------------------------------------------------------------------ 9. [v3.1 SWSLEEP] one owner

// The console's wiring (ldn_nx.cpp): the link's Sys::auto_sleep is the LDN hold on the one auto-sleep owner
// (auto_sleep_owner.h); the room's hold comes from the main loop. A closed network never turns auto-sleep on under a
// room, a room leaving never under an open network, and the value before comes back once both let go -- also when the
// link ends with the app (the teardown's release).
TEST(ldn_auto_sleep_one_owner_with_the_room) {
  namespace sleep = blt2::switch_host::auto_sleep;
  Air air;
  std::mutex fm;
  bool flag = false;   // the fake applet's AutoSleepDisabled
  int sets = 0;
  sleep::Ops ops;
  ops.query = [&](bool* d) {
    std::lock_guard<std::mutex> g(fm);
    *d = flag;
    return true;
  };
  ops.set = [&](bool d) -> uint32_t {
    std::lock_guard<std::mutex> g(fm);
    flag = d;
    ++sets;
    return 0;
  };
  ops.log = [&air](const std::string& l) {
    std::lock_guard<std::mutex> g(air.mu);
    air.logs.push_back(l);
  };
  auto applet = [&] {
    std::lock_guard<std::mutex> g(fm);
    return std::make_pair(flag, sets);
  };
  sleep::Owner owner(ops);
  Console hc;
  hc.name = "host";
  Sys sys = fake_sys(air, hc);
  sys.auto_sleep = [&owner](bool off) {   // as ldn_nx.cpp
    owner.hold(sleep::Holder::Ldn, off,
               off ? "a local play (LDN) network is open, ruling 130" : "the local play (LDN) network closed");
  };
  auto link = std::make_unique<Link>(std::make_unique<FakeApi>(air, hc), sys, fast_cfg());
  uint32_t hip = 0;
  std::string err;
  // (a) the app hosts a local play room: the network first (LDN holds), then the room shows (the room holds too)
  CHECK(link->host_open(one_room_advert(29999), &hip, &err));
  CHECK(wait_for([&] { return owner.held(sleep::Holder::Ldn); }, 1000));
  CHECK(applet() == std::make_pair(true, 1));
  owner.hold(sleep::Holder::Room, true, "in a local play (Kablosuz) room as host (screen room)");
  CHECK(applet() == std::make_pair(true, 1));   // no second call
  CHECK(air.logged("[blt2][switch][sleep] auto-sleep stays off: room holds it too"));
  // the network closes under the room: auto-sleep stays off
  link->host_close();
  CHECK(wait_for([&] { return !owner.held(sleep::Holder::Ldn); }, 2000));
  CHECK(applet() == std::make_pair(true, 1));
  CHECK(air.logged("auto-sleep: the network no longer holds it off"));
  CHECK(air.logged("[blt2][switch][sleep] auto-sleep stays off: ldn let go (the local play (LDN) network closed); "
                   "still held by room"));
  // the room is left: the value before (on) comes back
  owner.hold(sleep::Holder::Room, false, "left the room (screen lan)");
  CHECK(applet() == std::make_pair(false, 2));
  CHECK(air.logged("[blt2][switch][sleep] auto-sleep RESTORED to the value before (auto-sleep on): room let go"));
  // (b) the other order: the room first, the network joins, the room is left first, then the app exits while hosting
  owner.hold(sleep::Holder::Room, true, "in a local play (Kablosuz) room as host (screen room)");
  CHECK(applet() == std::make_pair(true, 3));
  CHECK(link->host_open(one_room_advert(29999), &hip, &err));
  CHECK(wait_for([&] { return owner.held(sleep::Holder::Ldn); }, 1000));
  CHECK(applet() == std::make_pair(true, 3));
  owner.hold(sleep::Holder::Room, false, "app exit");
  CHECK(applet() == std::make_pair(true, 3));   // the network still holds
  link.reset();   // SwitchHostApp::shutdown: ldn_.reset() -> the link's teardown lets go
  CHECK(!owner.status().off);
  CHECK(applet() == std::make_pair(false, 4));
  owner.release_all("app exit");   // shutdown's net: nothing left, no call
  CHECK(applet() == std::make_pair(false, 4));
}
