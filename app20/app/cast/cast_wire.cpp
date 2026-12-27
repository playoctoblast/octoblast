// app20/app/cast/cast_wire.cpp -- [3.7 P-LANCAST] see cast_wire.h.
#include "app/cast/cast_wire.h"

#include "app/events/event_wire.h"
#include "app/json.h"

namespace blt2::app::cast {

using json::Value;

namespace {

std::string tagged(const char* variant, Value body) {
  Value o = Value::object();
  o.set(variant, std::move(body));
  return json::dump(o);
}

Value names(const std::vector<std::string>& v) {
  Value a = Value::array();
  for (size_t i = 0; i < v.size() && i < kPlayersMax; ++i) a.push(Value(evt::clean_name(v[i])));
  return a;
}

const Value* body_of(const Value& v, const char* variant) {
  if (!v.is_object()) return nullptr;
  const Value* b = v.find(variant);
  return b && b->is_object() ? b : nullptr;
}

bool str_of(const Value& o, const char* k, size_t max, std::string* out) {
  const Value* x = o.find(k);
  if (!x || !x->is_string() || x->as_string().size() > max) return false;
  *out = x->as_string();
  return true;
}

bool int_of(const Value& o, const char* k, int64_t lo, int64_t hi, int64_t* out) {
  const Value* x = o.find(k);
  if (!x || !x->is_int() || x->as_int() < lo || x->as_int() > hi) return false;
  *out = x->as_int();
  return true;
}

bool bool_of(const Value& o, const char* k, bool* out) {
  const Value* x = o.find(k);
  if (!x || !x->is_bool()) return false;
  *out = x->as_bool();
  return true;
}

bool hex_of(const std::string& s, size_t n) {
  if (s.size() != n) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

}  // namespace

std::string cast_host_line(const std::string& room_id, int slot, const std::optional<std::string>& player_token,
                           const std::string& watch, bool on) {
  Value b = Value::object();
  b.set("room_id", room_id);
  b.set("slot", slot);
  if (player_token) b.set("player_token", *player_token);
  b.set("watch", watch);
  b.set("on", on);
  return tagged("CastHost", std::move(b));
}

std::string cast_open_line(const std::string& room_name, const std::string& host_name, const std::vector<std::string>& players,
                           const std::string& watch, const std::string& engine) {
  Value b = Value::object();
  b.set("room_name", room_name);
  b.set("host_name", host_name);
  b.set("players", names(players));
  b.set("watch", watch);
  b.set("engine", engine);
  return tagged("CastOpen", std::move(b));
}

std::string cast_poll_line(const std::string& room_id, const std::string& cast_token, const std::vector<std::string>& players,
                           bool in_game, uint32_t match_n, const std::optional<std::string>& watch,
                           const std::optional<std::string>& engine) {
  Value b = Value::object();
  b.set("room_id", room_id);
  b.set("cast_token", cast_token);
  b.set("players", names(players));
  b.set("in_game", in_game);
  b.set("match_n", match_n);
  if (watch) b.set("watch", *watch);
  if (engine) b.set("engine", *engine);
  return tagged("CastPoll", std::move(b));
}

std::string cast_close_line(const std::string& room_id, const std::string& cast_token) {
  Value b = Value::object();
  b.set("room_id", room_id);
  b.set("cast_token", cast_token);
  return tagged("CastClose", std::move(b));
}

std::string list_casts_line() { return json::dump(Value("ListCasts")); }

bool parse_state(const std::string& line, State* out) {
  Value v;
  if (!json::parse(line, v, nullptr)) return false;
  const Value* b = body_of(v, "CastState");
  if (!b) return false;
  State s;
  int64_t w = 0;
  if (!str_of(*b, "room_id", 32, &s.room_id) || !str_of(*b, "cast_token", 128, &s.cast_token) || !bool_of(*b, "in_game", &s.in_game) ||
      !int_of(*b, "watchers", 0, 255, &w))
    return false;
  s.watchers = int(w);
  const Value* l = b->find("launch");
  if (!l) return false;
  if (!l->is_null()) {
    if (!l->is_object()) return false;
    Launch la;
    int64_t rr = 0;
    if (!str_of(*l, "ticket", 256, &la.ticket) || !int_of(*l, "relay_room", 0, 0xFFFFFFFFll, &rr)) return false;
    la.relay_room = uint32_t(rr);
    if (const Value* ra = l->find("relay_addr"); ra && !ra->is_null()) {
      if (!ra->is_string() || ra->as_string().size() > 128) return false;
      la.relay_addr = ra->as_string();
    }
    s.launch = std::move(la);
  }
  *out = std::move(s);
  return true;
}

bool parse_list(const std::string& line, std::vector<Summary>* out) {
  Value v;
  if (!json::parse(line, v, nullptr)) return false;
  const Value* b = body_of(v, "CastList");
  if (!b) return false;
  const Value* rooms = b->find("rooms");
  if (!rooms || !rooms->is_array()) return false;
  // [3.7 P-CILA LIST-CAP] a server with --max-rooms above 64 may list more cast rooms: the first kRoomsMax are kept (the server sorts
  // them by id), the rest are not read. Rejecting the whole list made every cast room vanish from the internet list.
  std::vector<Summary> list;
  for (const Value& r : rooms->items()) {
    if (list.size() >= kRoomsMax) break;
    if (!r.is_object()) return false;
    Summary s;
    int64_t sp = 0, sm = 0;
    if (!str_of(r, "room_id", 32, &s.room_id) || !str_of(r, "room_name", 256, &s.room_name) || !str_of(r, "host_name", 128, &s.host_name) ||
        !bool_of(r, "in_game", &s.in_game) || !str_of(r, "watch", 16, &s.watch) || !hex_of(s.watch, 16) ||
        !int_of(r, "spectators", 0, 255, &sp) || !int_of(r, "spectators_max", 0, 255, &sm))
      return false;
    s.room_name = evt::clean_text(s.room_name, 64);   // hostile: cleaned again
    s.host_name = evt::clean_name(s.host_name);
    s.spectators = int(sp);
    s.spectators_max = int(sm);
    const Value* ps = r.find("players");
    if (!ps || !ps->is_array() || ps->items().size() > kPlayersMax) return false;
    for (const Value& p : ps->items()) {
      if (!p.is_string() || p.as_string().size() > 128) return false;
      s.players.push_back(evt::clean_name(p.as_string()));
    }
    if (const Value* ma = r.find("match_age_s"); ma && !ma->is_null()) {
      if (!ma->is_int() || ma->as_int() < 0 || ma->as_int() > 0xFFFFFFFFll) return false;
      s.match_age_s = uint32_t(ma->as_int());
    }
    list.push_back(std::move(s));
  }
  *out = std::move(list);
  return true;
}

}  // namespace blt2::app::cast
