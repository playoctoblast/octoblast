// app20/spect/lobby_spect.cpp -- see lobby_spect.h (SEY-7).
#include "spect/lobby_spect.h"

#include <algorithm>
#include <limits>

namespace blt2::spect::lobby {

namespace {

using blt2::app::json::Value;
namespace json = blt2::app::json;

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

// b2t1.<32 hex>.<64 hex>
bool ticket_valid(const std::string& t) {
  if (t.size() != 5 + 32 + 1 + 64 || t.compare(0, 5, "b2t1.") != 0 || t[5 + 32] != '.') return false;
  for (size_t i = 5; i < t.size(); ++i) {
    if (i == 5 + 32) continue;
    if (!is_hex(t[i])) return false;
  }
  return true;
}

bool fail(std::string* err, const char* m) {
  if (err) *err = m;
  return false;
}

// the only member of a serde externally tagged enum object: {"Name":{...}}
const Value* variant(const Value& line, std::string* name) {
  if (!line.is_object() || line.members().size() != 1) return nullptr;
  if (name) *name = line.members()[0].first;
  return &line.members()[0].second;
}

bool get_str(const Value& o, const char* k, std::string& out) {
  const Value* v = o.find(k);
  if (!v || !v->is_string()) return false;
  out = v->as_string();
  return true;
}

bool get_uint(const Value& o, const char* k, int64_t max, int64_t& out) {
  const Value* v = o.find(k);
  if (!v || !v->is_int()) return false;
  const int64_t x = v->as_int();
  if (x < 0 || x > max) return false;
  out = x;
  return true;
}

// an optional unsigned field: absent / null / malformed -> nullopt
std::optional<int64_t> opt_uint(const Value& o, const char* k, int64_t max) {
  const Value* v = o.find(k);
  if (!v || !v->is_int()) return std::nullopt;
  const int64_t x = v->as_int();
  if (x < 0 || x > max) return std::nullopt;
  return x;
}

constexpr int64_t kU32 = 0xFFFFFFFFLL;

}  // namespace

bool watch_valid(const std::string& w) {
  if (w.size() != 64) return false;
  return std::all_of(w.begin(), w.end(), is_hex);
}

bool engine_valid(const std::string& e) { return e == "jit-a64" || e == "interp" || e == "jit-x64"; }

// ---------------------------------------------------------------------------------------------- requests

bool parse_spect_request(const std::string& line, SpectRequest& out, std::string* err) {
  Value v;
  if (!json::parse(line, v, err)) return false;
  std::string name;
  const Value* o = variant(v, &name);
  if (!o || !o->is_object()) return fail(err, "not a request");
  SpectRequest r;
  if (name == "SpectateRoom") {
    r.kind = SpectRequest::Kind::Spectate;
    if (!get_str(*o, "room_id", r.room_id) || !get_str(*o, "player_name", r.player_name) || !get_str(*o, "watch", r.watch) ||
        !get_str(*o, "mode", r.mode)) {
      return fail(err, "SpectateRoom: missing field");
    }
    if (!watch_valid(r.watch)) return fail(err, "SpectateRoom: bad watch");
    if (r.mode != "now" && r.mode != "next") return fail(err, "SpectateRoom: bad mode");
    std::string b;
    if (get_str(*o, "client_build", b)) r.client_build = b;
    if (auto n = opt_uint(*o, "net_proto", kU32)) r.net_proto = static_cast<uint32_t>(*n);
  } else if (name == "PollSpectate" || name == "LeaveSpectate") {
    r.kind = name == "PollSpectate" ? SpectRequest::Kind::Poll : SpectRequest::Kind::Leave;
    int64_t s = 0;
    if (!get_str(*o, "room_id", r.room_id) || !get_uint(*o, "spect", kSpectPerRoom - 1, s) ||
        !get_str(*o, "spect_token", r.spect_token)) {
      return fail(err, "spectator request: missing or bad field");
    }
    r.spect = static_cast<int>(s);
  } else {
    return fail(err, "not a spectator request");
  }
  out = std::move(r);
  return true;
}

std::string to_json_line(const SpectRequest& r) {
  Value o = Value::object();
  o.set("room_id", r.room_id);
  const char* name = "PollSpectate";
  switch (r.kind) {
    case SpectRequest::Kind::Spectate:
      name = "SpectateRoom";
      o.set("player_name", r.player_name);
      if (r.client_build) o.set("client_build", *r.client_build);
      if (r.net_proto) o.set("net_proto", Value(*r.net_proto));
      o.set("watch", r.watch);
      o.set("mode", r.mode);
      break;
    case SpectRequest::Kind::Leave:
      name = "LeaveSpectate";
      [[fallthrough]];
    case SpectRequest::Kind::Poll:
      o.set("spect", Value(r.spect));
      o.set("spect_token", r.spect_token);
      break;
  }
  Value top = Value::object();
  top.set(name, std::move(o));
  return json::dump(top);
}

// ---------------------------------------------------------------------------------------------- the answer

bool parse_spectating(const std::string& line, Spectating& out, std::string* err) {
  Value v;
  if (!json::parse(line, v, err)) return false;
  std::string name;
  const Value* o = variant(v, &name);
  if (!o || name != "Spectating" || !o->is_object()) return fail(err, "not a Spectating answer");
  Spectating s;
  int64_t n = 0;
  if (!get_str(*o, "room_id", s.room_id) || !get_uint(*o, "spect", kSpectPerRoom - 1, n) || !get_str(*o, "spect_token", s.spect_token)) {
    return fail(err, "Spectating: missing or bad field");
  }
  s.spect = static_cast<int>(n);
  const Value* vw = o->find("view");
  if (!vw || !vw->is_object()) return fail(err, "Spectating: no view");
  if (!get_str(*vw, "room_name", s.view.room_name) || !get_str(*vw, "state", s.view.state)) return fail(err, "Spectating: bad view");
  const Value* ig = vw->find("in_game");
  if (!ig || !ig->is_bool()) return fail(err, "Spectating: bad view");
  s.view.in_game = ig->as_bool();
  int64_t a = 0, b = 0;
  if (!get_uint(*vw, "spectators", 255, a) || !get_uint(*vw, "spectators_max", 255, b)) return fail(err, "Spectating: bad counts");
  s.view.spectators = static_cast<int>(a);
  s.view.spectators_max = static_cast<int>(b);
  const Value* pl = vw->find("players");
  if (!pl || !pl->is_array()) return fail(err, "Spectating: bad players");
  for (const Value& p : pl->items()) {
    SpectPlayer sp;
    if (!p.is_object() || !get_str(p, "name", sp.name)) return fail(err, "Spectating: bad player");
    if (auto x = opt_uint(p, "aid", 7)) sp.aid = static_cast<int>(*x);
    s.view.players.push_back(std::move(sp));
  }
  if (auto x = opt_uint(*vw, "match_age_s", kU32)) s.view.match_age_s = static_cast<uint32_t>(*x);
  if (const Value* pt = vw->find("points"); pt && pt->is_bool()) s.view.points = pt->as_bool();   // [G-SUNUCU-NOKTA]
  if (auto t = opt_uint(*vw, "turbo", kU32)) s.view.turbo = static_cast<uint32_t>(*t);   // [3.7 M-PARTI2]
  if (auto c = opt_uint(*vw, "cush", kU32)) s.view.cush = static_cast<uint32_t>(*c);   // [3.7 X-GIRIS]
  const Value* ln = o->find("launch");
  if (ln && !ln->is_null()) {
    if (!ln->is_object()) return fail(err, "Spectating: bad launch");
    SpectLaunch l;
    int64_t rr = 0;
    if (!get_str(*ln, "ticket", l.ticket) || !ticket_valid(l.ticket) || !get_uint(*ln, "relay_room", kU32, rr)) {
      return fail(err, "Spectating: bad launch");
    }
    l.relay_room = static_cast<uint32_t>(rr);
    std::string addr;
    if (get_str(*ln, "relay_addr", addr)) l.relay_addr = addr;
    s.launch = std::move(l);
  } else if (!ln) {
    return fail(err, "Spectating: no launch");
  }
  out = std::move(s);
  return true;
}

std::string to_json_line(const Spectating& s) {
  Value view = Value::object();
  view.set("room_name", s.view.room_name);
  view.set("in_game", Value(s.view.in_game));
  Value players = Value::array();
  for (const SpectPlayer& p : s.view.players) {
    Value po = Value::object();
    po.set("name", p.name);
    if (p.aid) po.set("aid", Value(*p.aid));
    players.push(std::move(po));
  }
  view.set("players", std::move(players));
  view.set("spectators", Value(s.view.spectators));
  view.set("spectators_max", Value(s.view.spectators_max));
  view.set("state", s.view.state);
  if (s.view.match_age_s) view.set("match_age_s", Value(*s.view.match_age_s));
  if (s.view.points) view.set("points", Value(true));   // [G-SUNUCU-NOKTA]
  if (s.view.turbo) view.set("turbo", Value(*s.view.turbo));   // [3.7 M-PARTI2]
  if (s.view.cush) view.set("cush", Value(*s.view.cush));   // [3.7 X-GIRIS]
  Value o = Value::object();
  o.set("room_id", s.room_id);
  o.set("spect", Value(s.spect));
  o.set("spect_token", s.spect_token);
  o.set("view", std::move(view));
  if (s.launch) {
    Value l = Value::object();
    if (s.launch->relay_addr) l.set("relay_addr", *s.launch->relay_addr);
    l.set("ticket", s.launch->ticket);
    l.set("relay_room", Value(s.launch->relay_room));
    o.set("launch", std::move(l));
  } else {
    o.set("launch", Value(nullptr));
  }
  Value top = Value::object();
  top.set("Spectating", std::move(o));
  return json::dump(top);
}

// ---------------------------------------------------------------------------------------------- Error.code

bool parse_error(const std::string& line, std::string* message, std::string* code) {
  Value v;
  if (!json::parse(line, v, nullptr)) return false;
  std::string name;
  const Value* o = variant(v, &name);
  if (!o || name != "Error" || !o->is_object()) return false;
  std::string m, c;
  get_str(*o, "message", m);
  get_str(*o, "code", c);
  if (message) *message = m;
  if (code) *code = c;
  return true;
}

// ---------------------------------------------------------------------------------------------- room list

ListExt read_list_ext(const Value& room) {
  ListExt x;
  if (const Value* f = room.find("features"); f && f->is_array()) {
    for (const Value& e : f->items()) {
      if (e.is_string() && e.as_string() == kFeatureSpectate) x.spectate = true;
    }
  }
  if (const Value* w = room.find("watch"); w && w->is_string() && w->as_string().size() == 16 &&
                                          std::all_of(w->as_string().begin(), w->as_string().end(), is_hex)) {
    x.watch = w->as_string();
  }
  if (auto n = opt_uint(room, "spectators", 255)) x.spectators = static_cast<int>(*n);
  if (auto n = opt_uint(room, "spectators_max", 255)) x.spectators_max = static_cast<int>(*n);
  if (auto n = opt_uint(room, "match_age_s", kU32)) x.match_age_s = static_cast<uint32_t>(*n);
  return x;
}

void write_list_ext(Value& room, const ListExt& x) {
  if (x.spectate) {
    Value* f = room.find("features");
    if (!f) {
      room.set("features", Value::array());
      f = room.find("features");
    }
    if (f->is_array()) {
      bool has = false;
      for (const Value& e : f->items()) has = has || (e.is_string() && e.as_string() == kFeatureSpectate);
      if (!has) f->push(Value(kFeatureSpectate));
    }
  }
  if (x.watch) room.set("watch", *x.watch);
  if (x.spectators) room.set("spectators", Value(*x.spectators));
  if (x.spectators_max) room.set("spectators_max", Value(*x.spectators_max));
  if (x.match_age_s) room.set("match_age_s", Value(*x.match_age_s));
}

void strip_list_ext(Value& room) {
  for (const char* k : {"watch", "spectators", "spectators_max", "match_age_s"}) room.erase(k);
  if (Value* f = room.find("features"); f && f->is_array()) {
    auto& v = f->items();
    v.erase(std::remove_if(v.begin(), v.end(), [](const Value& e) { return e.is_string() && e.as_string() == kFeatureSpectate; }), v.end());
  }
}

bool parse_list_ext(const std::string& line, std::vector<ListExt>& out) {
  Value v;
  if (!json::parse(line, v, nullptr)) return false;
  std::string name;
  const Value* o = variant(v, &name);
  if (!o || name != "RoomList" || !o->is_object()) return false;
  const Value* rooms = o->find("rooms");
  if (!rooms || !rooms->is_array()) return false;
  out.clear();
  for (const Value& r : rooms->items()) out.push_back(r.is_object() ? read_list_ext(r) : ListExt{});
  return true;
}

// ---------------------------------------------------------------------------------------------- room detail

DetailExt read_detail_ext(const Value& room) {
  DetailExt x;
  if (const Value* s = room.find("spectators"); s && s->is_array()) {
    std::vector<std::string> names;
    bool ok = true;
    for (const Value& e : s->items()) {
      if (e.is_string()) {
        names.push_back(e.as_string());
      } else {
        ok = false;
      }
    }
    if (ok) x.spectators = std::move(names);  // a malformed entry: the whole field reads as absent
  }
  if (auto n = opt_uint(room, "spectator_count", 255)) x.spectator_count = static_cast<int>(*n);
  return x;
}

void write_detail_ext(Value& room, const DetailExt& x) {
  if (x.spectators) {
    Value a = Value::array();
    for (const std::string& n : *x.spectators) a.push(Value(n));
    room.set("spectators", std::move(a));
  }
  if (x.spectator_count) room.set("spectator_count", Value(*x.spectator_count));
}

void strip_detail_ext(Value& room) {
  room.erase("spectators");
  room.erase("spectator_count");
}

const Value* detail_room(const Value& line) {
  std::string name;
  const Value* o = variant(line, &name);
  if (!o || !o->is_object() || (name != "JoinedRoom" && name != "RoomState")) return nullptr;
  const Value* r = o->find("room");
  return r && r->is_object() ? r : nullptr;
}

Value* detail_room(Value& line) { return const_cast<Value*>(detail_room(static_cast<const Value&>(line))); }

// ---------------------------------------------------------------------------------------------- request extensions

namespace {

const Value* request_object(const Value& line, const char* a, const char* b) {
  std::string name;
  const Value* o = variant(line, &name);
  if (!o || !o->is_object() || (name != a && (!b || name != b))) return nullptr;
  return o;
}

std::string append_field(const std::string& line, const char* a, const char* b, const char* key, const std::string& val, bool ok) {
  if (!ok) return line;
  Value v;
  if (!json::parse(line, v, nullptr) || !request_object(v, a, b)) return line;
  std::string name;
  variant(v, &name);
  Value* inner = v.find(name);
  if (!inner) return line;
  inner->set(key, val);
  return json::dump(v);
}

}  // namespace

std::optional<std::string> request_watch(const std::string& line) {
  Value v;
  if (!json::parse(line, v, nullptr)) return std::nullopt;
  const Value* o = request_object(v, "CreateRoom", "JoinRoom");
  if (!o) return std::nullopt;
  const Value* w = o->find("watch");
  if (w && w->is_string() && watch_valid(w->as_string())) return w->as_string();
  return std::nullopt;
}

std::optional<std::string> request_engine(const std::string& line) {
  Value v;
  if (!json::parse(line, v, nullptr)) return std::nullopt;
  const Value* o = request_object(v, "StartGame", nullptr);
  if (!o) return std::nullopt;
  const Value* e = o->find("engine");
  if (e && e->is_string() && engine_valid(e->as_string())) return e->as_string();
  return std::nullopt;
}

std::string with_watch(const std::string& line, const std::string& watch) {
  return append_field(line, "CreateRoom", "JoinRoom", "watch", watch, watch_valid(watch));
}

std::string with_engine(const std::string& line, const std::string& engine) {
  return append_field(line, "StartGame", nullptr, "engine", engine, engine_valid(engine));
}

}  // namespace blt2::spect::lobby
