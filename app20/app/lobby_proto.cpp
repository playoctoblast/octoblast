// app20/app/lobby_proto.cpp -- the lobby wire (owner: track C).
//
// One JSON object per line, serde's externally tagged enums exactly as blt2-net proto/lobby.rs and the
// Rust launcher's protocol.rs write them:
//   unit variants   "ListRooms"  "LeftRoom"
//   struct variants {"JoinRoom":{"room_id":"..","player_name":"..","client_ip_override":null}}
// Field order is the Rust declaration order; Option fields marked skip_serializing_if are omitted when
// absent, `client_ip_override` and `launch` (no skip attribute) are written as null. Reading follows serde:
// unknown fields are ignored, a missing Option field is None, a missing required field is an error.
// [task G] V22 online party: SetLocalPlayers, LobbyPlayer.owner_slot, RoomSummary.features, LaunchInstruction.party
// (the server's flattened *Ext types put them last, after the pre-V22 fields).
// [v3 T2] ruling 69 F2 (stage 3 commit 1): LobbyPlayer.caps (after owner_slot), RoomSummary.rehome_of (after features),
// RoomDetail.match (after chat), Error.code (after message), and the CreateRoom / JoinRoom `caps` and CreateRoom
// `rehome_of` request extensions (after net_proto; proto/lobby.rs request_line / request_ext). Every one is absent unless
// set, so a line without them is byte-identical to the T1 line. The byte-for-byte vectors are shared with blt2-net:
// net/blt2-net/tests/golden/lobby_hostmig.txt (lobby_compat.rs hostmig_golden_lines_for_the_cpp_app writes and checks
// them with serde; tests/app_tests/test_lobby_compat.cpp re-emits them here).
// [v3.1 NAME-SEAT] LobbyPlayer.aid (after caps): net/blt2-net/tests/golden/lobby_seats.txt, re-emitted by
// tests/app_tests/test_seat_map.cpp.
// [v3.1 LCAP + B10] the CreateRoom `l_max` (after rehome_of) and PollRoom `ping_ms` (after player_token) request extensions,
// the SetRoomOptions request, RoomSummary.l_max (after rehome_of) and RoomDetail.lcap (after match): net/blt2-net
// tests/golden/lobby_lcap.txt, re-emitted by tests/app_tests/test_lcap.cpp. Read leniently: a malformed value reads as
// absent, never fails the whole response.
#include <algorithm>
#include <limits>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/json.h"
#include "app/latest_text.h"   // [3.5 SURUM-BILDIRIM]
#include "app/utf8.h"

namespace blt2::app {

namespace {

using json::Value;

// ---- writing ----

void put_opt_str(Value& o, const char* key, const std::optional<std::string>& v) {
  if (v) o.set(key, *v);
}
void put_opt_int(Value& o, const char* key, const std::optional<int>& v) {
  if (v) o.set(key, *v);
}

// SeatCaps: parent, lan_server, lan_port (skipped when absent), hostmig
Value caps_json(const SeatCaps& c) {
  Value o = Value::object();
  o.set("parent", c.parent);
  o.set("lan_server", c.lan_server);
  put_opt_int(o, "lan_port", c.lan_port);
  o.set("hostmig", c.hostmig);
  return o;
}

// MatchInfo: parent_slot, host_statue / parent_lost only when true (skip_serializing_if Not::not)
Value match_json(const MatchInfo& m) {
  Value o = Value::object();
  o.set("parent_slot", m.parent_slot);
  if (m.host_statue) o.set("host_statue", true);
  if (m.parent_lost) o.set("parent_lost", true);
  return o;
}

// [v3.1 LCAP + B10] proto/lobby.rs MatchLcap / RoomLcap in serde order (skip_serializing_if as there)
Value match_lcap_json(const MatchLcap& m) {
  Value o = Value::object();
  o.set("secs", m.secs);
  o.set("slow_pct", m.slow_pct);
  o.set("l_used", m.l_used);
  o.set("l_max", m.l_max);
  o.set("wanted_l", m.wanted_l);
  o.set("cause", m.cause);
  if (!m.slots.empty()) {
    Value a = Value::array();
    for (int x : m.slots) a.push(x);
    o.set("slots", std::move(a));
  }
  if (!m.names.empty()) {
    Value a = Value::array();
    for (const auto& x : m.names) a.push(x);
    o.set("names", std::move(a));
  }
  o.set("rec_l", m.rec_l);
  if (m.late_fill) o.set("late_fill", true);
  return o;
}

Value room_lcap_json(const RoomLcap& r) {
  Value o = Value::object();
  o.set("l_max", r.l_max);
  o.set("bound", r.bound);
  put_opt_int(o, "live_l", r.live_l);
  put_opt_int(o, "live_slot", r.live_slot);
  if (r.last) o.set("last", match_lcap_json(*r.last));
  put_opt_int(o, "cush", r.cush);   // [3.6 C-PAY-ODA] after last (absent = "Oyuncu")
  put_opt_int(o, "turbo", r.turbo);   // [3.6 TURBO-BOMBA] after cush (absent = off)
  return o;
}

// [v3.1 B13] RoomDetailExt.bets: [{slot, pick, pts, rnd}, ...]
Value bets_json(const std::vector<BetWire>& bets) {
  Value a = Value::array();
  for (const BetWire& b : bets) {
    Value o = Value::object();
    o.set("slot", b.slot);
    o.set("pick", b.pick);
    o.set("pts", b.pts);
    o.set("rnd", b.rnd);
    if (b.at) o.set("at", *b.at);   // [3.6 D-KAHIN] after rnd, only when present
    a.push(std::move(o));
  }
  return a;
}

Value departed_json(const std::vector<Departed>& list) {   // [3.5 VI-1]
  Value a = Value::array();
  for (const Departed& d : list) {
    Value o = Value::object();
    o.set("n", d.n);
    o.set("name", d.name);
    o.set("why", d.why);
    a.push(std::move(o));
  }
  return a;
}

Value player_json(const LobbyPlayer& p) {
  Value o = Value::object();
  o.set("slot", p.slot);
  o.set("name", p.name);
  o.set("ip", p.ip);
  o.set("game_udp_port", p.game_udp_port);
  o.set("ready", p.ready);
  o.set("is_host", p.is_host);
  put_opt_str(o, "net_state", p.net_state);
  put_opt_int(o, "rtt_ms", p.rtt_ms);
  put_opt_int(o, "owner_slot", p.owner_slot);
  if (p.caps) o.set("caps", caps_json(*p.caps));
  put_opt_int(o, "aid", p.aid);   // [v3.1 NAME-SEAT] after caps (LobbyPlayerExt)
  put_opt_int(o, "slow", p.slow);   // [v3.1 B9] after aid
  put_opt_str(o, "gone_why", p.gone_why);   // [3.5 VI-1] after slow
  return o;
}

// [3.5 SURUM-BILDIRIM] RoomList.latest, untrusted: kept only with a version and a build app/latest_text.h accepts; a download line it
// does not accept is dropped (the notice stays); a wrong type anywhere reads as absent, never as an error
std::optional<LatestVersion> read_latest(const Value* v) {
  if (!v || !v->is_object()) return std::nullopt;
  const Value* ver = v->find("version");
  const Value* bld = v->find("build");
  if (!ver || !ver->is_string() || !bld || !bld->is_int()) return std::nullopt;
  const int64_t b = bld->as_int();
  if (b < 1 || b > int64_t(kLatestBuildMax)) return std::nullopt;
  if (!update_version_ok(ver->as_string())) return std::nullopt;
  LatestVersion l;
  l.version = ver->as_string();
  l.build = uint32_t(b);
  const Value* dl = v->find("download");
  std::string clean;
  if (dl && dl->is_string() && update_download_clean(dl->as_string(), &clean) && !clean.empty()) l.download = clean;
  return l;
}

Value summary_json(const RoomSummary& r) {
  Value o = Value::object();
  o.set("room_id", r.room_id);
  o.set("room_name", r.room_name);
  o.set("host_name", r.host_name);
  o.set("player_count", r.player_count);
  o.set("max_players", r.max_players);
  o.set("in_game", r.in_game);
  put_opt_int(o, "net_proto", r.net_proto);
  put_opt_str(o, "mode", r.mode);
  if (r.features) {
    Value f = Value::array();
    for (const auto& x : *r.features) f.push(x);
    o.set("features", std::move(f));
  }
  put_opt_str(o, "rehome_of", r.rehome_of);
  put_opt_int(o, "l_max", r.l_max);   // [v3.1 LCAP] after rehome_of (RoomSummaryExt)
  put_opt_str(o, "watch", r.watch);   // [SEY-9] after l_max (lobby_spect.txt)
  put_opt_int(o, "spectators", r.spectators);
  put_opt_int(o, "spectators_max", r.spectators_max);
  put_opt_int(o, "match_age_s", r.match_age_s);
  put_opt_int(o, "com_seats", r.com_seats);   // [BOT-1] after match_age_s
  put_opt_int(o, "free_seats", r.free_seats);   // [GEC-1] after com_seats
  if (r.is_private()) o.set("private", true);   // [SEC-8] after free_seats
  return o;
}

Value detail_json(const RoomDetail& r) {
  Value o = Value::object();
  o.set("room_id", r.room_id);
  o.set("room_name", r.room_name);
  o.set("max_players", r.max_players);
  o.set("in_game", r.in_game);
  Value players = Value::array();
  for (const auto& p : r.players) players.push(player_json(p));
  o.set("players", std::move(players));
  Value chat = Value::array();
  for (const auto& c : r.chat) chat.push(c);
  o.set("chat", std::move(chat));
  if (r.match) o.set("match", match_json(*r.match));
  if (r.lcap) o.set("lcap", room_lcap_json(*r.lcap));   // [v3.1 LCAP + B10] after match (RoomDetailExt)
  if (r.bets) o.set("bets", bets_json(*r.bets));   // [v3.1 B13] after lcap
  if (r.spectators) {   // [SEY-9] RoomDetailExt: spectators, spectator_count
    Value sp = Value::array();
    for (const auto& n : *r.spectators) sp.push(n);
    o.set("spectators", std::move(sp));
  }
  put_opt_int(o, "spectator_count", r.spectator_count);
  if (r.departed) o.set("departed", departed_json(*r.departed));   // [3.5 VI-1] after spectator_count
  if (r.takers) {   // [BOT-1] after departed
    Value tl = Value::array();
    for (const auto& t : *r.takers) {
      Value e = Value::object();
      e.set("name", t.name);
      put_opt_int(e, "aid", t.aid);
      if (t.done) e.set("done", true);
      put_opt_int(e, "rtt_ms", t.rtt_ms);   // [3.6 A-YERINE-GEC H-120] after done
      put_opt_int(e, "voice", t.voice);   // [3.7 X-GIRIS H-106] after rtt_ms
      tl.push(std::move(e));
    }
    o.set("takers", std::move(tl));
  }
  if (r.voice_key) o.set("voice_key", *r.voice_key);   // [SEC-3] after takers
  if (r.join_code) o.set("join_code", *r.join_code);   // [SEC-8] after voice_key
  if (r.owner_ops) o.set("owner_ops", true);   // [3.5 ODA-YETKI] after join_code
  if (r.stats) o.set("stats", true);   // [3.7 W-LIDER] after owner_ops
  if (r.cast_ok) o.set("cast_ok", true);   // [3.7 P-LANCAST] after stats
  if (r.cast) o.set("cast", true);
  if (r.left_out) o.set("left_out", left_out_value(*r.left_out));   // [3.7 X-GIRIS] after cast
  return o;
}

Value launch_json(const LaunchInstruction& l) {
  Value o = Value::object();
  o.set("room_id", l.room_id);
  o.set("assigned_slot", l.assigned_slot);
  o.set("player_name", l.player_name);
  o.set("host_ip", l.host_ip);
  o.set("host_udp_port", l.host_udp_port);
  o.set("peers_csv", l.peers_csv);
  put_opt_str(o, "net_mode", l.net_mode);
  put_opt_str(o, "relay_addr", l.relay_addr);
  put_opt_str(o, "ticket", l.ticket);
  put_opt_str(o, "role", l.role);
  put_opt_int(o, "host_slot", l.host_slot);
  if (l.party) {
    Value a = Value::array();
    for (const auto& x : *l.party) {
      Value e = Value::object();
      e.set("slot", x.slot);
      e.set("name", x.name);
      a.push(std::move(e));
    }
    o.set("party", std::move(a));
  }
  put_opt_str(o, "rejoin", l.rejoin);   // [REJOIN-1] after party (LaunchInstructionExt)
  return o;
}

Value local_player_json(const LocalPlayerSpec& p) {
  Value o = Value::object();
  o.set("name", p.name);
  o.set("game_name", p.game_name);
  put_opt_int(o, "color", p.color);
  return o;
}

Value tagged(const char* variant, Value body) {
  Value o = Value::object();
  o.set(variant, std::move(body));
  return o;
}

Value opt_or_null(const std::optional<std::string>& v) { return v ? Value(*v) : Value(); }

// ---- reading ----

struct In {
  const Value& o;
  std::string* err;
  bool ok = true;

  bool fail(const std::string& m) {
    if (ok && err) *err = m;
    ok = false;
    return false;
  }
  std::string str(const char* key) {
    const Value* v = o.find(key);
    if (!v || !v->is_string()) {
      fail(std::string("missing or non-string field `") + key + "`");
      return {};
    }
    return v->as_string();
  }
  int integer(const char* key, int64_t lo, int64_t hi) {
    const Value* v = o.find(key);
    if (!v || !v->is_int() || v->as_int() < lo || v->as_int() > hi) {
      fail(std::string("missing or invalid integer `") + key + "`");
      return 0;
    }
    return static_cast<int>(v->as_int());
  }
  bool boolean(const char* key) {
    const Value* v = o.find(key);
    if (!v || !v->is_bool()) {
      fail(std::string("missing or non-bool field `") + key + "`");
      return false;
    }
    return v->as_bool();
  }
  std::optional<std::string> opt_str(const char* key) {
    const Value* v = o.find(key);
    if (!v || v->is_null()) return std::nullopt;
    if (!v->is_string()) {
      fail(std::string("non-string field `") + key + "`");
      return std::nullopt;
    }
    return v->as_string();
  }
  std::optional<int> opt_int(const char* key, int64_t lo, int64_t hi) {
    const Value* v = o.find(key);
    if (!v || v->is_null()) return std::nullopt;
    if (!v->is_int() || v->as_int() < lo || v->as_int() > hi) {
      fail(std::string("invalid integer `") + key + "`");
      return std::nullopt;
    }
    return static_cast<int>(v->as_int());
  }
};

constexpr int64_t kU8 = 255, kU16 = 65535, kU32 = 4294967295LL;
constexpr int64_t kUsize = std::numeric_limits<int>::max();

// [v3 T2] serde's SeatCaps: every field #[serde(default)] (missing = false / None), unknown fields ignored; a field of the
// wrong type (null included for the bools) or a lan_port outside u16 fails. A response with such caps fails as a whole
// (serde); a request reads them as absent (request_ext).
bool read_caps(const Value& v, SeatCaps& c, std::string* err) {
  if (!v.is_object()) {
    if (err) *err = "caps is not an object";
    return false;
  }
  c = SeatCaps{};
  struct B {
    const char* key;
    bool* dst;
  };
  for (const B& b : {B{"parent", &c.parent}, B{"lan_server", &c.lan_server}, B{"hostmig", &c.hostmig}}) {
    const Value* x = v.find(b.key);
    if (!x) continue;
    if (!x->is_bool()) {
      if (err) *err = std::string("caps `") + b.key + "` is not a bool";
      return false;
    }
    *b.dst = x->as_bool();
  }
  In in{v, err};
  c.lan_port = in.opt_int("lan_port", 0, kU16);
  return in.ok;
}

// [v3 T2] serde's MatchInfo: parent_slot (u8) required, host_statue / parent_lost default false
bool read_match(const Value& v, MatchInfo& m, std::string* err) {
  if (!v.is_object()) {
    if (err) *err = "match is not an object";
    return false;
  }
  In in{v, err};
  m = MatchInfo{};
  m.parent_slot = in.integer("parent_slot", 0, kU8);
  if (!in.ok) return false;
  for (const char* k : {"host_statue", "parent_lost"}) {
    const Value* x = v.find(k);
    if (!x) continue;
    if (!x->is_bool()) {
      if (err) *err = std::string("match `") + k + "` is not a bool";
      return false;
    }
    (k[0] == 'h' ? m.host_statue : m.parent_lost) = x->as_bool();
  }
  return true;
}

bool read_player(const Value& v, LobbyPlayer& p, std::string* err) {
  if (!v.is_object()) {
    if (err) *err = "player is not an object";
    return false;
  }
  In in{v, err};
  p.slot = in.integer("slot", 0, kU8);
  p.name = in.str("name");
  p.ip = in.str("ip");
  p.game_udp_port = in.integer("game_udp_port", 0, kU16);
  p.ready = in.boolean("ready");
  p.is_host = in.boolean("is_host");
  p.net_state = in.opt_str("net_state");
  p.rtt_ms = in.opt_int("rtt_ms", 0, std::numeric_limits<int>::max());
  p.owner_slot = in.opt_int("owner_slot", 0, kU8);
  if (!in.ok) return false;
  p.caps.reset();
  if (const Value* c = v.find("caps"); c && !c->is_null()) {   // [v3 T2]
    SeatCaps sc;
    if (!read_caps(*c, sc, err)) return false;
    p.caps = sc;
  }
  // [v3.1 NAME-SEAT] lenient: only an integer 0..255 counts (serde's u8); anything else reads as absent, so a strange
  // value can never fail the whole response (the seat map ignores aids above 7)
  p.aid.reset();
  if (const Value* a = v.find("aid"); a && a->is_int() && a->as_int() >= 0 && a->as_int() <= 255) p.aid = static_cast<int>(a->as_int());
  // [v3.1 B9] the same for the slow mark (serde's u8; the UI clamps to 0..2)
  p.slow.reset();
  if (const Value* a = v.find("slow"); a && a->is_int() && a->as_int() >= 0 && a->as_int() <= 255) p.slow = static_cast<int>(a->as_int());
  // [3.5 VI-1] gone_why: a string, else absent (never an error)
  p.gone_why.reset();
  if (const Value* a = v.find("gone_why"); a && a->is_string()) p.gone_why = a->as_string();
  return true;
}

// [v3.1 LCAP + B10] lenient readers: a value that is not an integer in range reads as absent
std::optional<int> lenient_int(const Value& o, const char* key, int64_t hi) {
  const Value* v = o.find(key);
  if (!v || !v->is_int() || v->as_int() < 0 || v->as_int() > hi) return std::nullopt;
  return static_cast<int>(v->as_int());
}

// request_ext's u32 (as_u64, at most u32::MAX), saturated to int: every user clamps it far below
std::optional<int> lenient_u32(const Value& o, const char* key) {
  const Value* v = o.find(key);
  if (!v || !v->is_int() || v->as_int() < 0 || v->as_int() > kU32) return std::nullopt;
  return static_cast<int>(std::min<int64_t>(v->as_int(), std::numeric_limits<int>::max()));
}
// [3.6 C-PAY-ODA] proto/lobby.rs cush_choice: a requested cush is 0 | 1 | 2 | 4 | CUSH_PLAYER (255), else absent
std::optional<int> cush_wire(const std::optional<int>& c) {
  if (c && (room_cush_choice(*c) != kRoomCushPlayer || *c == kCushPlayerWire)) return c;
  return std::nullopt;
}

// [3.6 TURBO-BOMBA] proto/lobby.rs turbo_choice: a requested turbo is 0 (off) or 1..4 (on), else absent
std::optional<int> turbo_wire(const std::optional<int>& t) {
  if (t && *t >= 0 && *t <= kTurboHalfMax) return t;
  return std::nullopt;
}

// serde's MatchLcap (every field but slots / names / late_fill required); false = malformed (the caller drops it)
bool read_match_lcap(const Value& v, MatchLcap& m) {
  if (!v.is_object()) return false;
  In in{v, nullptr};
  m = MatchLcap{};
  m.secs = in.integer("secs", 0, std::numeric_limits<int>::max());
  m.slow_pct = in.integer("slow_pct", 0, std::numeric_limits<int>::max());
  m.l_used = in.integer("l_used", 0, std::numeric_limits<int>::max());
  m.l_max = in.integer("l_max", 0, std::numeric_limits<int>::max());
  m.wanted_l = in.integer("wanted_l", 0, std::numeric_limits<int>::max());
  m.cause = in.str("cause");
  m.rec_l = in.integer("rec_l", 0, std::numeric_limits<int>::max());
  if (!in.ok) return false;
  if (const Value* a = v.find("slots"); a && a->is_array()) {
    for (const auto& x : a->items()) {
      if (!x.is_int() || x.as_int() < 0 || x.as_int() > kU8) return false;
      m.slots.push_back(static_cast<int>(x.as_int()));
    }
  }
  if (const Value* a = v.find("names"); a && a->is_array()) {
    for (const auto& x : a->items()) {
      if (!x.is_string()) return false;
      m.names.push_back(x.as_string());
    }
  }
  if (const Value* b = v.find("late_fill"); b && b->is_bool()) m.late_fill = b->as_bool();
  return true;
}

bool read_room_lcap(const Value& v, RoomLcap& r) {
  if (!v.is_object()) return false;
  In in{v, nullptr};
  r = RoomLcap{};
  r.l_max = in.integer("l_max", 0, std::numeric_limits<int>::max());
  r.bound = in.integer("bound", 0, std::numeric_limits<int>::max());
  if (!in.ok) return false;
  r.live_l = lenient_int(v, "live_l", std::numeric_limits<int>::max());
  r.live_slot = lenient_int(v, "live_slot", kU8);
  if (const Value* l = v.find("last"); l && !l->is_null()) {
    MatchLcap m;
    if (read_match_lcap(*l, m)) r.last = std::move(m);
  }
  // [3.6 C-PAY-ODA] lenient: only 0, 1, 2, 4 are a room number; anything else (or absent) reads as "Oyuncu"
  if (const std::optional<int> c = lenient_int(v, "cush", kU8); c && room_cush_choice(*c) != kRoomCushPlayer) r.cush = *c;
  // [3.6 TURBO-BOMBA] lenient: only 1..4 is a room with turbo on; anything else (or absent) reads as off
  if (const std::optional<int> t = lenient_int(v, "turbo", kU8); t && turbo_choice(*t) != 0) r.turbo = *t;
  return true;
}

// [task G] an optional array (absent or null = nullopt) of strings. [v3.1 CILA2 G-V5] `skip_other`: an item that is not a
// string is skipped instead of failing the whole object (RoomSummary.features, forward compatible with a later server's
// structured feature entries); the array itself must still be an array
bool read_opt_strings(const Value& o, const char* key, std::optional<std::vector<std::string>>& out, std::string* err,
                      bool skip_other = false) {
  out.reset();
  const Value* v = o.find(key);
  if (!v || v->is_null()) return true;
  if (!v->is_array()) {
    if (err) *err = std::string("`") + key + "` is not an array";
    return false;
  }
  std::vector<std::string> xs;
  for (const auto& x : v->items()) {
    if (!x.is_string()) {
      if (skip_other) continue;
      if (err) *err = std::string("`") + key + "` holds a non-string";
      return false;
    }
    xs.push_back(x.as_string());
  }
  out = std::move(xs);
  return true;
}

bool read_summary(const Value& v, RoomSummary& r, std::string* err) {
  if (!v.is_object()) {
    if (err) *err = "room summary is not an object";
    return false;
  }
  In in{v, err};
  r.room_id = in.str("room_id");
  r.room_name = in.str("room_name");
  r.host_name = in.str("host_name");
  r.player_count = in.integer("player_count", 0, kUsize);
  r.max_players = in.integer("max_players", 0, kUsize);
  r.in_game = in.boolean("in_game");
  r.net_proto = in.opt_int("net_proto", 0, std::numeric_limits<int>::max());
  r.mode = in.opt_str("mode");
  r.rehome_of = in.opt_str("rehome_of");   // [v3 T2]
  r.l_max = lenient_int(v, "l_max", kU32 > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : kU32);   // [v3.1 LCAP]
  // [SEY-9] lenient (a malformed field reads as absent): watch 16 hex, the counts 0..255
  r.watch.reset();
  if (const Value* w = v.find("watch"); w && w->is_string() && w->as_string().size() == 16) r.watch = w->as_string();
  auto small = [&](const char* k, std::optional<int>& out) {
    out.reset();
    if (const Value* x = v.find(k); x && x->is_int() && x->as_int() >= 0 && x->as_int() <= 100000) out = int(x->as_int());
  };
  small("spectators", r.spectators);
  small("spectators_max", r.spectators_max);
  small("match_age_s", r.match_age_s);
  small("com_seats", r.com_seats);   // [BOT-1]
  if (r.com_seats && *r.com_seats > 7) r.com_seats.reset();
  small("free_seats", r.free_seats);   // [GEC-1]
  if (r.free_seats && *r.free_seats > 7) r.free_seats.reset();
  r.private_room.reset();   // [SEC-8] lenient: only `true` counts
  if (const Value* pv = v.find("private"); pv && pv->is_bool() && pv->as_bool()) r.private_room = true;
  if (!in.ok) return false;
  return read_opt_strings(v, "features", r.features, err, true);   // [v3.1 CILA2 G-V5]
}

bool read_detail(const Value& v, RoomDetail& r, std::string* err) {
  if (!v.is_object()) {
    if (err) *err = "room is not an object";
    return false;
  }
  In in{v, err};
  r.room_id = in.str("room_id");
  r.room_name = in.str("room_name");
  r.max_players = in.integer("max_players", 0, kUsize);
  r.in_game = in.boolean("in_game");
  if (!in.ok) return false;
  const Value* players = v.find("players");
  const Value* chat = v.find("chat");
  if (!players || !players->is_array() || !chat || !chat->is_array()) {
    if (err) *err = "room needs `players` and `chat` arrays";
    return false;
  }
  r.players.clear();
  for (const auto& p : players->items()) {
    LobbyPlayer lp;
    if (!read_player(p, lp, err)) return false;
    r.players.push_back(std::move(lp));
  }
  r.chat.clear();
  for (const auto& c : chat->items()) {
    if (!c.is_string()) {
      if (err) *err = "chat line is not a string";
      return false;
    }
    r.chat.push_back(c.as_string());
  }
  r.match.reset();
  if (const Value* m = v.find("match"); m && !m->is_null()) {   // [v3 T2]
    MatchInfo mi;
    if (!read_match(*m, mi, err)) return false;
    r.match = mi;
  }
  r.lcap.reset();
  if (const Value* lc = v.find("lcap"); lc && !lc->is_null()) {   // [v3.1 LCAP + B10] lenient
    RoomLcap rl;
    if (read_room_lcap(*lc, rl)) r.lcap = std::move(rl);
  }
  r.spectators.reset();   // [SEY-9] lenient: names that are strings (at most 8), the count 0..255
  r.spectator_count.reset();
  if (const Value* sp = v.find("spectators"); sp && sp->is_array()) {
    std::vector<std::string> names;
    for (const Value& e : sp->items())
      if (e.is_string() && names.size() < 8) names.push_back(e.as_string());
    r.spectators = std::move(names);
  }
  if (const Value* sc = v.find("spectator_count"); sc && sc->is_int() && sc->as_int() >= 0 && sc->as_int() <= 255)
    r.spectator_count = int(sc->as_int());
  r.departed.reset();   // [3.5 VI-1] lenient: entries {n, name, why} that fit; a malformed entry is skipped, never an error
  if (const Value* dp = v.find("departed"); dp && dp->is_array()) {
    std::vector<Departed> list;
    for (const Value& e : dp->items()) {
      const Value* n = e.is_object() ? e.find("n") : nullptr;
      const Value* nm = e.is_object() ? e.find("name") : nullptr;
      const Value* wy = e.is_object() ? e.find("why") : nullptr;
      if (!n || !nm || !wy || !n->is_int() || !nm->is_string() || !wy->is_string() || n->as_int() < 0 || n->as_int() > 2147483647) continue;
      if (list.size() >= 4) break;
      list.push_back(Departed{int(n->as_int()), nm->as_string(), wy->as_string()});
    }
    r.departed = std::move(list);
  }
  r.owner_ops = false;   // [3.5 ODA-YETKI] lenient: only a boolean true counts
  if (const Value* oo = v.find("owner_ops"); oo && oo->is_bool()) r.owner_ops = oo->as_bool();
  r.stats = false;   // [3.7 W-LIDER] lenient: only a boolean true counts
  if (const Value* sv = v.find("stats"); sv && sv->is_bool()) r.stats = sv->as_bool();
  r.cast_ok = r.cast = false;   // [3.7 P-LANCAST] lenient: only a boolean true counts
  if (const Value* cv = v.find("cast_ok"); cv && cv->is_bool()) r.cast_ok = cv->as_bool();
  if (const Value* cv = v.find("cast"); cv && cv->is_bool()) r.cast = cv->as_bool();
  r.left_out.reset();   // [3.7 X-GIRIS] lenient: slots 0..7 (at most 8), seats 1..7; without a slot it reads as absent
  if (const Value* lo = v.find("left_out"); lo && lo->is_object()) {
    LeftOut l;
    if (const Value* ss = lo->find("slots"); ss && ss->is_array())
      for (const Value& e : ss->items())
        if (e.is_int() && e.as_int() >= 0 && e.as_int() < kMaxPlayers && l.slots.size() < size_t(kMaxPlayers)) l.slots.push_back(int(e.as_int()));
    if (const Value* n = lo->find("seats"); n && n->is_int() && n->as_int() >= 1 && n->as_int() < kMaxPlayers) l.seats = int(n->as_int());
    if (!l.slots.empty()) r.left_out = std::move(l);
  }
  r.join_code.reset();   // [SEC-8] lenient: 4..16 characters A-Z / 0-9, else absent
  if (const Value* jc = v.find("join_code"); jc && jc->is_string() && jc->as_string().size() >= 4 && jc->as_string().size() <= 16) {
    bool ok = true;
    for (char c : jc->as_string()) ok = ok && ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'));
    if (ok) r.join_code = jc->as_string();
  }
  r.voice_key.reset();   // [SEC-3] lenient: 32 lower-case hex digits, else absent
  if (const Value* vk = v.find("voice_key"); vk && vk->is_string() && vk->as_string().size() == 32 &&
      vk->as_string().find_first_not_of("0123456789abcdef") == std::string::npos)
    r.voice_key = vk->as_string();
  r.takers.reset();   // [BOT-1] lenient: entries {name, aid?, done?} that fit (at most 8); a malformed entry is skipped
  if (const Value* tk = v.find("takers"); tk && tk->is_array()) {
    std::vector<Taker> list;
    for (const Value& e : tk->items()) {
      const Value* nm = e.is_object() ? e.find("name") : nullptr;
      if (!nm || !nm->is_string() || list.size() >= 8) continue;
      Taker t;
      t.name = nm->as_string();
      if (const Value* a = e.find("aid"); a && a->is_int() && a->as_int() >= 1 && a->as_int() <= 7) t.aid = int(a->as_int());
      if (const Value* d = e.find("done"); d && d->is_bool()) t.done = d->as_bool();
      // [3.6 A-YERINE-GEC H-120] lenient: a positive round trip of at most 60 s, else absent
      if (const Value* rt = e.find("rtt_ms"); rt && rt->is_int() && rt->as_int() > 0 && rt->as_int() <= 60000) t.rtt_ms = int(rt->as_int());
      if (const Value* vs = e.find("voice"); vs && vs->is_int() && vs->as_int() >= 0 && vs->as_int() < kMaxPlayers) t.voice = int(vs->as_int());   // [3.7 X-GIRIS]
      list.push_back(std::move(t));
    }
    r.takers = std::move(list);
  }
  r.bets.reset();
  if (const Value* bs = v.find("bets"); bs && bs->is_array()) {   // [v3.1 B13] lenient: a malformed list reads as absent
    std::vector<BetWire> list;
    bool good = true;
    for (const Value& e : bs->items()) {
      const Value* sl = e.is_object() ? e.find("slot") : nullptr;
      const Value* pk = e.is_object() ? e.find("pick") : nullptr;
      const Value* pt = e.is_object() ? e.find("pts") : nullptr;
      const Value* rn = e.is_object() ? e.find("rnd") : nullptr;
      if (!sl || !pk || !pt || !rn || !sl->is_int() || !pk->is_int() || !pt->is_int() || !rn->is_int() || sl->as_int() < 0 ||
          sl->as_int() > kU8 || pk->as_int() < 0 || pk->as_int() > kU8 || pt->as_int() < 0 || pt->as_int() > kU8 || rn->as_int() < 0 ||
          rn->as_int() > kU32) {
        good = false;
        break;
      }
      BetWire w{int(sl->as_int()), int(pk->as_int()), int(pt->as_int()), uint32_t(rn->as_int()), std::nullopt};
      // [3.6 D-KAHIN] lenient: a tick outside u32 (or not a number) reads as absent, the pick stays
      if (const Value* at = e.find("at"); at && at->is_int() && at->as_int() >= 0 && at->as_int() <= kU32) w.at = uint32_t(at->as_int());
      list.push_back(w);
    }
    if (good) r.bets = std::move(list);
  }
  return true;
}

bool read_launch(const Value& v, LaunchInstruction& l, std::string* err) {
  if (!v.is_object()) {
    if (err) *err = "launch is not an object";
    return false;
  }
  In in{v, err};
  l.room_id = in.str("room_id");
  l.assigned_slot = in.integer("assigned_slot", 0, kU8);
  l.player_name = in.str("player_name");
  l.host_ip = in.str("host_ip");
  l.host_udp_port = in.integer("host_udp_port", 0, kU16);
  l.peers_csv = in.str("peers_csv");
  l.net_mode = in.opt_str("net_mode");
  l.relay_addr = in.opt_str("relay_addr");
  l.ticket = in.opt_str("ticket");
  l.role = in.opt_str("role");
  l.host_slot = in.opt_int("host_slot", 0, kU8);
  if (!in.ok) return false;
  const Value* party = v.find("party");
  l.party.reset();
  if (party && !party->is_null()) {
    if (!party->is_array()) {
      if (err) *err = "launch `party` is not an array";
      return false;
    }
    std::vector<LaunchInstruction::PartySlot> xs;
    for (const auto& x : party->items()) {
      if (!x.is_object()) {
        if (err) *err = "launch party entry is not an object";
        return false;
      }
      In e{x, err};
      LaunchInstruction::PartySlot ps;
      ps.slot = e.integer("slot", 0, kU8);
      ps.name = e.str("name");
      if (!e.ok) return false;
      xs.push_back(std::move(ps));
    }
    l.party = std::move(xs);
  }
  {   // [REJOIN-1] this player's return key (32 hex); a malformed one reads as absent
    l.rejoin.reset();
    const Value* rj = v.find("rejoin");
    if (rj && rj->is_string()) {
      const std::string& k = rj->as_string();
      bool hex = k.size() == 32;
      for (char c : k) hex = hex && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
      if (hex) l.rejoin = k;
    }
  }
  return true;
}

bool read_local_player(const Value& v, LocalPlayerSpec& p, std::string* err) {
  if (!v.is_object()) {
    if (err) *err = "local player is not an object";
    return false;
  }
  In in{v, err};
  p.name = in.str("name");
  p.game_name = in.str("game_name");
  p.color = in.opt_int("color", 0, kU8);
  return in.ok;
}

// Splits an externally tagged enum value into (variant, body). A unit variant is a bare string (serde also
// accepts {"Variant":null}).
bool split_tag(const Value& v, std::string& variant, const Value*& body, std::string* err) {
  if (v.is_string()) {
    variant = v.as_string();
    body = nullptr;
    return true;
  }
  if (v.is_object() && v.members().size() == 1) {
    variant = v.members()[0].first;
    body = &v.members()[0].second;
    if (body->is_null()) body = nullptr;
    return true;
  }
  if (err) *err = "expected an externally tagged enum (a string or a one-key object)";
  return false;
}

}  // namespace

json::Value match_lcap_value(const MatchLcap& m) { return match_lcap_json(m); }
json::Value room_lcap_value(const RoomLcap& r) { return room_lcap_json(r); }
json::Value bets_value(const std::vector<BetWire>& b) { return bets_json(b); }   // [v3.1 B13]
json::Value left_out_value(const LeftOut& l) {   // [3.7 X-GIRIS]
  Value o = Value::object(), a = Value::array();
  for (int s : l.slots) a.push(Value(s));
  o.set("slots", std::move(a));
  put_opt_int(o, "seats", l.seats);
  return o;
}
json::Value departed_value(const std::vector<Departed>& d) { return departed_json(d); }   // [3.5 VI-1]
bool match_lcap_read(const json::Value& v, MatchLcap& m) { return read_match_lcap(v, m); }

bool RoomSummary::supports_party() const {
  return features && std::find(features->begin(), features->end(), std::string("party")) != features->end();
}

bool RoomSummary::supports_spectate() const {
  return features && std::find(features->begin(), features->end(), std::string("spectate")) != features->end();
}

bool RoomSummary::supports_takeover() const {   // [BOT-1]
  return features && std::find(features->begin(), features->end(), std::string("takeover")) != features->end();
}

bool RoomSummary::supports_hostmig() const {
  return features && std::find(features->begin(), features->end(), std::string(kFeatureHostmig)) != features->end();
}

std::string to_json_line(const ClientRequest& r) {
  using K = ClientRequest::Kind;
  if (r.kind == K::ListRooms) return json::dump(Value("ListRooms"));
  if (r.kind == K::Event) return r.evt_line;   // [EVT-SRV] built and checked by app/events/event_wire.h
  if (r.kind == K::Log) return r.log_line;     // [3.6 H-GUNLUK-YUKLE] built by app/logs/log_upload.h
  if (r.kind == K::ReplayUp) return r.log_line;   // [3.7 P-YEREL] built by app/replay/replay_share.h
  if (r.kind == K::Stats) return r.log_line;      // [3.7 W-LIDER] built by app/stats/stats_wire.h
  if (r.kind == K::Master) return r.log_line;     // [3.7 X-MASTER] built by app/master/master_wire.h (sent to a master only)
  if (r.kind == K::Cast) return r.log_line;       // [3.7 P-LANCAST] built by app/cast/cast_wire.h
  if (r.kind == K::Spiker) return r.log_line;     // [3.7 Z-FILM] built by app/replay/spiker.h
  Value b = Value::object();
  const char* variant = "ListRooms";
  switch (r.kind) {
    case K::ListRooms:
    case K::Event:
    case K::Log:
    case K::ReplayUp:
    case K::Stats:
    case K::Master: break;
    case K::Cast:
    case K::Spiker: break;
    case K::CreateRoom:
      variant = "CreateRoom";
      b.set("room_name", r.room_name);
      b.set("player_name", r.player_name);
      b.set("client_ip_override", opt_or_null(r.client_ip_override));
      put_opt_str(b, "client_build", r.client_build);
      put_opt_int(b, "net_proto", r.net_proto);
      if (r.caps) b.set("caps", caps_json(*r.caps));   // [v3 T2] request_line: caps, then rehome_of
      put_opt_str(b, "rehome_of", r.rehome_of);
      put_opt_int(b, "l_max", r.l_max);   // [v3.1 LCAP] after the V3-HOSTMIG fields
      put_opt_str(b, "watch", r.watch);   // [SEY-8] after l_max (lobby_spect.txt)
      if (r.take) b.set("take", true);   // [BOT-1] after watch
      put_opt_str(b, "sim", r.sim);   // [REPLAY-SIMID] after take
      if (r.private_room) b.set("private", true);   // [SEC-8] after sim
      if (r.speed) b.set("speed", *r.speed);   // [HIZ-KAPI] after private
      put_opt_int(b, "cush", r.cush);   // [3.6 C-PAY-ODA] after speed
      put_opt_int(b, "turbo", r.turbo);   // [3.6 TURBO-BOMBA] after cush
      put_opt_str(b, "dev", r.stats_dev);   // [3.7 W-LIDER] after turbo: dev, dlabel, stats
      put_opt_str(b, "dlabel", r.stats_label);
      if (r.stats_on) b.set("stats", *r.stats_on);
      break;
    case K::JoinRoom:
      variant = "JoinRoom";
      b.set("room_id", r.room_id);
      b.set("player_name", r.player_name);
      b.set("client_ip_override", opt_or_null(r.client_ip_override));
      put_opt_str(b, "client_build", r.client_build);
      put_opt_int(b, "net_proto", r.net_proto);
      if (r.caps) b.set("caps", caps_json(*r.caps));   // [v3 T2] (request_line writes rehome_of for CreateRoom only)
      put_opt_str(b, "watch", r.watch);   // [SEY-8] after caps
      if (r.take) b.set("take", true);   // [BOT-1] after watch
      put_opt_str(b, "sim", r.sim);   // [REPLAY-SIMID] after take
      put_opt_str(b, "code", r.join_code);   // [SEC-8] after sim
      if (r.speed) b.set("speed", *r.speed);   // [HIZ-KAPI] after code
      put_opt_str(b, "dev", r.stats_dev);   // [3.7 W-LIDER] after speed: dev, dlabel, stats
      put_opt_str(b, "dlabel", r.stats_label);
      if (r.stats_on) b.set("stats", *r.stats_on);
      break;
    case K::KickPlayer:   // [SEC-8]
      variant = "KickPlayer";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      b.set("target", r.kick_target);
      break;
    case K::CloseRoom:   // [3.5 ODA-YETKI]
      variant = "CloseRoom";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      break;
    case K::TransferHost:   // [3.5 ODA-YETKI]
      variant = "TransferHost";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      b.set("target", r.kick_target);
      break;
    case K::PollRoom:
      variant = "PollRoom";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      put_opt_int(b, "ping_ms", r.ping_ms);   // [v3.1 B10]
      put_opt_int(b, "com", r.com);   // [BOT-1] after ping_ms
      put_opt_int(b, "free", r.free);   // [GEC-1] after com
      break;
    case K::SetRoomOptions:   // [v3.1 LCAP]
      variant = "SetRoomOptions";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      put_opt_int(b, "l_max", r.l_max);
      put_opt_int(b, "cush", r.cush);   // [3.6 C-PAY-ODA] after l_max
      put_opt_int(b, "turbo", r.turbo);   // [3.6 TURBO-BOMBA] after cush
      break;
    case K::SetBet:   // [v3.1 B13]
      variant = "SetBet";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      put_opt_int(b, "pick", r.bet_pick);
      put_opt_int(b, "pts", r.bet_pts);
      if (r.bet_rnd) b.set("rnd", *r.bet_rnd);
      put_opt_int(b, "alive", r.bet_alive);   // [BAHIS2]
      if (r.bet_at) b.set("at", *r.bet_at);   // [3.6 D-KAHIN] after alive
      break;
    case K::SetReady:
      variant = "SetReady";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      b.set("ready", r.ready);
      put_opt_str(b, "player_token", r.player_token);
      break;
    case K::SendChat:
      variant = "SendChat";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      b.set("message", r.message);
      put_opt_str(b, "player_token", r.player_token);
      break;
    case K::StartGame:
      variant = "StartGame";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      put_opt_str(b, "engine", r.engine);   // [SEY-8] the parent's engine for spectators
      break;
    case K::SpectateRoom:   // [SEY-8]
      variant = "SpectateRoom";
      b.set("room_id", r.room_id);
      b.set("player_name", r.player_name);
      put_opt_str(b, "client_build", r.client_build);
      put_opt_int(b, "net_proto", r.net_proto);
      b.set("watch", r.watch.value_or(std::string()));
      b.set("mode", r.spect_mode);
      put_opt_str(b, "code", r.join_code);   // [SEC-8] after mode
      if (r.seed) b.set("seed", true);   // [3.6 DURUM-UYGULAMA] last
      break;
    case K::RejoinRoom:   // [REJOIN-1]
      variant = "RejoinRoom";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      b.set("rejoin_key", r.rejoin_key);
      b.set("watch", r.watch.value_or(std::string()));
      put_opt_str(b, "client_build", r.client_build);
      put_opt_int(b, "net_proto", r.net_proto);
      if (r.seed) b.set("seed", true);   // [3.6 DURUM-UYGULAMA] last
      break;
    case K::SeedHost:   // [3.6 DURUM-UYGULAMA]
      variant = "SeedHost";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      b.set("watch", r.watch.value_or(std::string()));
      break;
    case K::SeedPoll:   // [3.6 DURUM-UYGULAMA]
      variant = "SeedPoll";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      break;
    case K::JoinAnswer:   // [3.6 DURUM-UYGULAMA]
      variant = "JoinAnswer";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      b.set("spect", r.spect);
      b.set("accept", r.accept);
      break;
    case K::ListReplays:   // [B5-2]
      variant = "ListReplays";
      b.set("page", int64_t(r.replay_page));
      break;
    case K::GetReplay:   // [B5-2]
      variant = "GetReplay";
      b.set("id", r.replay_id);
      b.set("offset", int64_t(r.replay_offset));
      if (r.replay_points) b.set("points", Value(true));   // [G-SUNUCU-NOKTA]
      else if (r.replay_talk) b.set("talk", Value(true));   // [G-ONE-CIKAN-2]
      break;
    case K::PollSpectate:
    case K::LeaveSpectate:   // [SEY-8]
      variant = r.kind == K::PollSpectate ? "PollSpectate" : "LeaveSpectate";
      b.set("room_id", r.room_id);
      b.set("spect", r.spect);
      b.set("spect_token", r.spect_token);
      if (r.kind == K::LeaveSpectate && r.spect_end) b.set("end", *r.spect_end);   // [3.7 N-DONUS]
      break;
    case K::LeaveRoom:
      variant = "LeaveRoom";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      break;
    case K::SetLocalPlayers: {
      variant = "SetLocalPlayers";
      b.set("room_id", r.room_id);
      b.set("slot", r.slot);
      put_opt_str(b, "player_token", r.player_token);
      Value ps = Value::array();
      for (const auto& p : r.players) ps.push(local_player_json(p));
      b.set("players", std::move(ps));
      break;
    }
  }
  return json::dump(tagged(variant, std::move(b)));
}

std::string to_json_line(const ServerResponse& r) {
  using K = ServerResponse::Kind;
  switch (r.kind) {
    case K::RoomList: {
      Value rooms = Value::array();
      for (const auto& s : r.rooms) rooms.push(summary_json(s));
      Value b = Value::object();
      b.set("rooms", std::move(rooms));
      if (r.latest) {   // [3.5 SURUM-BILDIRIM] after rooms (ServerResponseExt::RoomList)
        Value l = Value::object();
        l.set("version", r.latest->version);
        l.set("build", static_cast<int64_t>(r.latest->build));
        put_opt_str(l, "download", r.latest->download);
        b.set("latest", std::move(l));
      }
      if (r.cast_rooms) b.set("cast_rooms", int64_t(*r.cast_rooms));   // [3.7 P-LANCAST] after latest
      return json::dump(tagged("RoomList", std::move(b)));
    }
    case K::JoinedRoom: {
      Value b = Value::object();
      b.set("assigned_slot", r.assigned_slot);
      b.set("room", detail_json(r.room));
      put_opt_str(b, "player_token", r.player_token);
      return json::dump(tagged("JoinedRoom", std::move(b)));
    }
    case K::RoomState: {
      Value b = Value::object();
      b.set("room", detail_json(r.room));
      b.set("launch", r.launch ? launch_json(*r.launch) : Value());
      return json::dump(tagged("RoomState", std::move(b)));
    }
    case K::LeftRoom: return json::dump(Value("LeftRoom"));
    case K::Spectating: return r.raw;   // [SEY-8]
    case K::ReplayList:
    case K::ReplayPart: return r.raw;   // [B5-2]
    case K::EventList:
    case K::EventSaved:
    case K::EventDeleted: return r.raw;   // [EVT-SRV]
    case K::LogReady:
    case K::LogAck:
    case K::LogDone: return r.raw;        // [3.6 H-GUNLUK-YUKLE]
    case K::ReplayUpReady:
    case K::ReplayUpAck:
    case K::ReplayUpDone: return r.raw;   // [3.7 P-YEREL]
    case K::StatsTable:
    case K::StatsDone: return r.raw;      // [3.7 W-LIDER]
    case K::Servers: return r.raw;        // [3.7 X-MASTER]
    case K::CastState:
    case K::CastList: return r.raw;       // [3.7 P-LANCAST]
    case K::Spiker: return r.raw;         // [3.7 Z-FILM]
    case K::SeedState: {   // [3.6 DURUM-UYGULAMA] lobby_seed.txt (serde: ret only when true)
      Value js = Value::array();
      for (const SeedJoin& j : r.seed_joins) {
        Value o = Value::object();
        o.set("spect", j.spect);
        o.set("name", j.name);
        o.set("state", j.state);
        if (j.ret) o.set("ret", true);
        js.push(std::move(o));
      }
      Value b = Value::object();
      b.set("room_id", r.seed_room);
      b.set("joins", std::move(js));
      return json::dump(tagged("SeedState", std::move(b)));
    }
    case K::Error: {
      Value b = Value::object();
      b.set("message", r.message);
      put_opt_str(b, "code", r.code);   // [v3 T2]
      return json::dump(tagged("Error", std::move(b)));
    }
  }
  return {};
}

bool parse_response(const std::string& line, ServerResponse& out, std::string* err) {
  Value v;
  if (!json::parse(line, v, err)) return false;
  std::string variant;
  const Value* body = nullptr;
  if (!split_tag(v, variant, body, err)) return false;
  ServerResponse r;
  auto need_body = [&]() {
    if (body && body->is_object()) return true;
    if (err) *err = variant + " needs an object body";
    return false;
  };
  if (variant == "LeftRoom") {
    r.kind = ServerResponse::Kind::LeftRoom;
  } else if (variant == "RoomList") {
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::RoomList;
    const Value* rooms = body->find("rooms");
    if (!rooms || !rooms->is_array()) {
      if (err) *err = "RoomList needs `rooms`";
      return false;
    }
    for (const auto& x : rooms->items()) {
      RoomSummary s;
      if (!read_summary(x, s, err)) return false;
      r.rooms.push_back(std::move(s));
    }
    r.latest = read_latest(body->find("latest"));   // [3.5 SURUM-BILDIRIM] lenient: a bad value reads as absent
    // [3.7 P-LANCAST] lenient: a u32, else absent
    if (const Value* cr = body->find("cast_rooms"); cr && cr->is_int() && cr->as_int() >= 0 && cr->as_int() <= 0xFFFFFFFFll)
      r.cast_rooms = uint32_t(cr->as_int());
  } else if (variant == "JoinedRoom") {
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::JoinedRoom;
    In in{*body, err};
    r.assigned_slot = in.integer("assigned_slot", 0, kU8);
    r.player_token = in.opt_str("player_token");
    if (!in.ok) return false;
    const Value* room = body->find("room");
    if (!room || !read_detail(*room, r.room, err)) {
      if (!room && err) *err = "JoinedRoom needs `room`";
      return false;
    }
  } else if (variant == "RoomState") {
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::RoomState;
    const Value* room = body->find("room");
    if (!room || !read_detail(*room, r.room, err)) {
      if (!room && err) *err = "RoomState needs `room`";
      return false;
    }
    const Value* launch = body->find("launch");
    if (launch && !launch->is_null()) {
      LaunchInstruction l;
      if (!read_launch(*launch, l, err)) return false;
      r.launch = std::move(l);
    }
  } else if (variant == "Spectating") {   // [SEY-8] read by spect/lobby_spect.h
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::Spectating;
    r.raw = line;
  } else if (variant == "ReplayList" || variant == "ReplayPart") {   // [B5-2] read by app/replay/server_replays.h
    if (!need_body()) return false;
    r.kind = variant == "ReplayList" ? ServerResponse::Kind::ReplayList : ServerResponse::Kind::ReplayPart;
    r.raw = line;
  } else if (variant == "EventList" || variant == "EventSaved" || variant == "EventDeleted") {   // [EVT-SRV] read by app/events/event_wire.h
    if (!need_body()) return false;
    r.kind = variant == "EventList" ? ServerResponse::Kind::EventList
             : variant == "EventSaved" ? ServerResponse::Kind::EventSaved
                                       : ServerResponse::Kind::EventDeleted;
    r.raw = line;
  } else if (variant == "LogReady" || variant == "LogAck" || variant == "LogDone") {   // [3.6 H-GUNLUK-YUKLE] read by app/logs/log_upload.h
    if (!need_body()) return false;
    r.kind = variant == "LogReady" ? ServerResponse::Kind::LogReady
             : variant == "LogAck" ? ServerResponse::Kind::LogAck
                                   : ServerResponse::Kind::LogDone;
    r.raw = line;
  } else if (variant == "ReplayUpReady" || variant == "ReplayUpAck" || variant == "ReplayUpDone") {   // [3.7 P-YEREL] read by app/replay/replay_share.h
    if (!need_body()) return false;
    r.kind = variant == "ReplayUpReady" ? ServerResponse::Kind::ReplayUpReady
             : variant == "ReplayUpAck" ? ServerResponse::Kind::ReplayUpAck
                                        : ServerResponse::Kind::ReplayUpDone;
    r.raw = line;
  } else if (variant == "CastState" || variant == "CastList") {   // [3.7 P-LANCAST] read by app/cast/cast_wire.h
    if (!need_body()) return false;
    r.kind = variant == "CastState" ? ServerResponse::Kind::CastState : ServerResponse::Kind::CastList;
    r.raw = line;
  } else if (variant == "SpikerLines" || variant == "SpikerState") {   // [3.7 Z-FILM] read by app/replay/spiker.h
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::Spiker;
    r.raw = line;
  } else if (variant == "StatsTable" || variant == "StatsDone") {   // [3.7 W-LIDER] read by app/stats/stats_wire.h
    if (!need_body()) return false;
    r.kind = variant == "StatsTable" ? ServerResponse::Kind::StatsTable : ServerResponse::Kind::StatsDone;
    r.raw = line;
  } else if (variant == "Servers") {   // [3.7 X-MASTER] read by app/master/master_wire.h
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::Servers;
    r.raw = line;
  } else if (variant == "SeedState") {   // [3.6 DURUM-UYGULAMA] lobby_seed.txt
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::SeedState;
    In in{*body, err};
    r.seed_room = in.str("room_id");
    if (!in.ok) return false;
    const Value* js = body->find("joins");
    if (!js || !js->is_array()) {
      if (err) *err = "SeedState needs `joins`";
      return false;
    }
    for (const Value& x : js->items()) {
      if (!x.is_object() || r.seed_joins.size() >= 64) {
        if (err) *err = "SeedState: a join that is not an object";
        return false;
      }
      In j{x, err};
      SeedJoin sj;
      sj.spect = int(j.integer("spect", 0, kU8));
      sj.name = j.str("name");
      sj.state = j.str("state");
      if (!j.ok) return false;
      const Value* rt = x.find("ret");
      sj.ret = rt && rt->is_bool() && rt->as_bool();
      r.seed_joins.push_back(std::move(sj));
    }
  } else if (variant == "Error") {
    if (!need_body()) return false;
    r.kind = ServerResponse::Kind::Error;
    In in{*body, err};
    r.message = in.str("message");
    r.code = in.opt_str("code");   // [v3 T2]
    if (!in.ok) return false;
  } else {
    if (err) *err = "unknown variant `" + variant + "`";
    return false;
  }
  out = std::move(r);
  return true;
}

bool parse_request(const std::string& line, ClientRequest& out, std::string* err) {
  Value v;
  if (!json::parse(line, v, err)) return false;
  std::string variant;
  const Value* body = nullptr;
  if (!split_tag(v, variant, body, err)) return false;
  using K = ClientRequest::Kind;
  ClientRequest r;
  if (variant == "ListRooms") {
    r.kind = K::ListRooms;
    out = std::move(r);
    return true;
  }
  if (!body || !body->is_object()) {
    if (err) *err = variant + " needs an object body";
    return false;
  }
  In in{*body, err};
  if (variant == "CreateRoom" || variant == "JoinRoom") {
    r.kind = variant == "CreateRoom" ? K::CreateRoom : K::JoinRoom;
    if (r.kind == K::CreateRoom) r.room_name = in.str("room_name");
    else r.room_id = in.str("room_id");
    r.player_name = in.str("player_name");
    r.client_ip_override = in.opt_str("client_ip_override");
    r.client_build = in.opt_str("client_build");
    r.net_proto = in.opt_int("net_proto", 0, kU32 > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : kU32);
    // [v3 T2] request_ext: a malformed caps or a non-string rehome_of reads as absent (never an error)
    if (const Value* c = body->find("caps"); c) {
      SeatCaps sc;
      if (read_caps(*c, sc, nullptr)) r.caps = sc;
    }
    if (const Value* ro = body->find("rehome_of"); ro && ro->is_string()) r.rehome_of = ro->as_string();
    if (const Value* w = body->find("watch"); w && w->is_string()) {   // [SEY-8] request_ext: a malformed watch reads as absent
      const std::string& x = w->as_string();
      bool hex = x.size() == 64;
      for (char c : x) hex = hex && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
      if (hex) r.watch = x;
    }
    // [v3.1 LCAP] request_ext: CreateRoom only; a non-integer reads as absent
    if (r.kind == K::CreateRoom) r.l_max = lenient_u32(*body, "l_max");
    if (const Value* t = body->find("take"); t && t->is_bool()) r.take = t->as_bool();   // [BOT-1]
    // [SEC-8] request_ext: CreateRoom "private" (true only); JoinRoom "code" (a string of at most 32 characters)
    if (r.kind == K::CreateRoom)
      if (const Value* pv = body->find("private"); pv && pv->is_bool() && pv->as_bool()) r.private_room = true;
    if (r.kind == K::JoinRoom)
      if (const Value* cv = body->find("code"); cv && cv->is_string() && utf8::decode(cv->as_string()).size() <= 32) r.join_code = cv->as_string();
    // [HIZ-KAPI] request_ext: CreateRoom / JoinRoom "speed" (a boolean; anything else reads as absent)
    if (const Value* sv = body->find("speed"); sv && sv->is_bool()) r.speed = sv->as_bool();
    // [3.6 C-PAY-ODA] request_ext: CreateRoom "cush" (0 | 1 | 2 | 4 | 255; anything else reads as absent)
    if (r.kind == K::CreateRoom) r.cush = cush_wire(lenient_u32(*body, "cush"));
    // [3.6 TURBO-BOMBA] request_ext: CreateRoom "turbo" (0..4; anything else reads as absent)
    if (r.kind == K::CreateRoom) r.turbo = turbo_wire(lenient_u32(*body, "turbo"));
    // [3.7 W-LIDER] request_ext: "dev" (32 lower-case hex), "dlabel" (<= 64 characters), "stats" (a boolean); anything else reads as absent
    if (const Value* dv = body->find("dev"); dv && dv->is_string()) {
      const std::string& x = dv->as_string();
      bool hex = x.size() == 32;
      for (char c : x) hex = hex && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
      if (hex) r.stats_dev = x;
    }
    if (const Value* lv = body->find("dlabel"); lv && lv->is_string() && utf8::decode(lv->as_string()).size() <= 64) r.stats_label = lv->as_string();
    if (const Value* sv = body->find("stats"); sv && sv->is_bool()) r.stats_on = sv->as_bool();
  } else if (variant == "KickPlayer") {   // [SEC-8] serde: room_id, slot u8, player_token Option, target u8
    r.kind = K::KickPlayer;
    r.room_id = in.str("room_id");
    r.slot = in.integer("slot", 0, kU8);
    r.player_token = in.opt_str("player_token");
    r.kick_target = in.integer("target", 0, kU8);
  } else if (variant == "CloseRoom" || variant == "TransferHost") {   // [3.5 ODA-YETKI] serde: room_id, slot u8, player_token Option(, target u8)
    r.kind = variant == "CloseRoom" ? K::CloseRoom : K::TransferHost;
    r.room_id = in.str("room_id");
    r.slot = in.integer("slot", 0, kU8);
    r.player_token = in.opt_str("player_token");
    if (r.kind == K::TransferHost) r.kick_target = in.integer("target", 0, kU8);
  } else if (variant == "PollRoom" || variant == "StartGame" || variant == "LeaveRoom" || variant == "SetReady" ||
             variant == "SendChat") {
    r.kind = variant == "PollRoom"    ? K::PollRoom
             : variant == "StartGame" ? K::StartGame
             : variant == "LeaveRoom" ? K::LeaveRoom
             : variant == "SetReady"  ? K::SetReady
                                      : K::SendChat;
    r.room_id = in.str("room_id");
    r.slot = in.integer("slot", 0, kU8);
    if (r.kind == K::SetReady) r.ready = in.boolean("ready");
    if (r.kind == K::SendChat) r.message = in.str("message");
    r.player_token = in.opt_str("player_token");
    if (r.kind == K::PollRoom) r.ping_ms = lenient_u32(*body, "ping_ms");   // [v3.1 B10]
    if (r.kind == K::PollRoom) r.com = lenient_u32(*body, "com");   // [BOT-1]
    if (r.kind == K::PollRoom) r.free = lenient_u32(*body, "free");   // [GEC-1]
    if (r.kind == K::StartGame)   // [SEY-8] request_ext: an unknown engine reads as absent
      if (const Value* e = body->find("engine"); e && e->is_string() &&
          (e->as_string() == "jit-a64" || e->as_string() == "jit-x64" || e->as_string() == "interp"))
        r.engine = e->as_string();
  } else if (variant == "SetRoomOptions") {   // [v3.1 LCAP] serde: l_max Option<u32>
    r.kind = K::SetRoomOptions;
    r.room_id = in.str("room_id");
    r.slot = in.integer("slot", 0, kU8);
    r.player_token = in.opt_str("player_token");
    r.l_max = in.opt_int("l_max", 0, kU32 > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : kU32);
    // [3.6 C-PAY-ODA] serde cush: Option<u32>; a valid u32 outside the choices reads as absent (the lobby leaves the room as it is)
    r.cush = cush_wire(in.opt_int("cush", 0, kU32 > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : kU32));
    // [3.6 TURBO-BOMBA] serde turbo: Option<u32>; a valid u32 outside 0..4 reads as absent (the lobby leaves the room as it is)
    r.turbo = turbo_wire(in.opt_int("turbo", 0, kU32 > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : kU32));
  } else if (variant == "SetBet") {   // [v3.1 B13] serde: pick, pts Option<u8>, rnd Option<u32>
    r.kind = K::SetBet;
    r.room_id = in.str("room_id");
    r.slot = in.integer("slot", 0, kU8);
    r.player_token = in.opt_str("player_token");
    r.bet_pick = in.opt_int("pick", 0, kU8);
    r.bet_pts = in.opt_int("pts", 0, kU8);
    r.bet_alive = in.opt_int("alive", 0, kU8);   // [BAHIS2]
    if (const Value* rn = body->find("rnd"); rn && !rn->is_null()) {
      if (!rn->is_int() || rn->as_int() < 0 || rn->as_int() > kU32) in.fail("invalid integer `rnd`");
      else r.bet_rnd = uint32_t(rn->as_int());
    }
    if (const Value* at = body->find("at"); at && !at->is_null()) {   // [3.6 D-KAHIN] serde: at Option<u32>
      if (!at->is_int() || at->as_int() < 0 || at->as_int() > kU32) in.fail("invalid integer `at`");
      else r.bet_at = uint32_t(at->as_int());
    }
  } else if (variant == "SetLocalPlayers") {
    r.kind = K::SetLocalPlayers;
    r.room_id = in.str("room_id");
    r.slot = in.integer("slot", 0, kU8);
    r.player_token = in.opt_str("player_token");
    const Value* ps = body->find("players");
    if (!ps || !ps->is_array()) {
      if (err) *err = "SetLocalPlayers needs `players`";
      return false;
    }
    for (const auto& x : ps->items()) {
      LocalPlayerSpec p;
      if (!read_local_player(x, p, err)) return false;
      r.players.push_back(std::move(p));
    }
  } else {
    if (err) *err = "unknown variant `" + variant + "`";
    return false;
  }
  if (!in.ok) return false;
  out = std::move(r);
  return true;
}

}  // namespace blt2::app
