// app20/app/stats/stats_wire.cpp -- [3.7 W-LIDER] see stats_wire.h.
#include "app/stats/stats_wire.h"

#include "app/events/event_wire.h"
#include "app/json.h"

#include <cstdlib>
#include <sstream>

namespace blt2::app::lider {

using json::Value;

namespace {

std::string tagged(const char* variant, Value body) {
  Value o = Value::object();
  o.set(variant, std::move(body));
  return json::dump(o);
}

const Value* body_of(const Value& v, const char* variant) {
  if (!v.is_object()) return nullptr;
  const Value* b = v.find(variant);
  return b && b->is_object() ? b : nullptr;
}

bool sort_known(const std::string& s) {
  for (int i = 0; i < kStatsSortCount; ++i)
    if (s == kStatsSorts[i]) return true;
  return false;
}

bool int_in(const Value* v, int64_t lo, int64_t hi, int64_t* out) {
  if (!v || !v->is_int()) return false;
  const int64_t x = v->as_int();
  if (x < lo || x > hi) return false;
  *out = x;
  return true;
}

// one StatsRowWire; `idx[c]` = the index of kStatsColNames[c] in the answer's cols (-1 = absent)
bool parse_row(const Value& o, const std::array<int, kStatsCols>& idx, size_t ncols, Row* r) {
  if (!o.is_object()) return false;
  int64_t rank = 0;
  const Value* n = o.find("n");
  const Value* d = o.find("d");
  const Value* s = o.find("s");
  if (!int_in(o.find("r"), 0, 1000000000ll, &rank) || !n || !n->is_string() || !d || !d->is_string() || !s || !s->is_array() ||
      s->items().size() != ncols)
    return false;
  r->rank = uint32_t(rank);
  r->name = evt::clean_name(n->as_string());
  if (r->name.empty()) return false;
  r->device = evt::clean_text(d->as_string(), kLabelMax);
  const Value* g = o.find("g");
  const Value* m = o.find("m");
  if ((g && !g->is_bool()) || (m && !m->is_bool())) return false;
  r->guest = g && g->as_bool();
  r->mine = m && m->as_bool();
  std::vector<uint64_t> vals;
  for (const Value& x : s->items()) {
    int64_t v = 0;
    if (!int_in(&x, 0, int64_t(kValueMax), &v)) return false;
    vals.push_back(uint64_t(v));
  }
  for (int c = 0; c < kStatsCols; ++c) r->v[size_t(c)] = idx[size_t(c)] >= 0 ? vals[size_t(idx[size_t(c)])] : 0;
  return true;
}

Err parse_line(const std::string& line, Value* v, std::string* why) {
  if (line.size() > 64 * 1024 || !json::parse(line, *v)) {
    *why = "not JSON";
    return Err::Other;
  }
  const Err e = error_class(line);
  if (e != Err::None) {
    *why = "error line";
    return e;
  }
  return Err::None;
}

}  // namespace

bool key_valid(const std::string& k) { return evt::secret_valid(k); }

bool parse_card(const std::string& t, Card* out) {
  if (t.size() > 2048) return false;
  std::istringstream is(t);
  std::string tag;
  if (!(is >> tag) || tag != "W1") return false;
  auto num = [&](uint64_t* v) {
    std::string w;
    if (!(is >> w) || w.empty() || w.size() > 10 || w.find_first_not_of("0123456789") != std::string::npos) return false;
    *v = std::strtoull(w.c_str(), nullptr, 10);
    return true;
  };
  uint64_t game = 0, n = 0, rounds = 0;
  if (!num(&game) || !num(&n) || !num(&rounds)) return false;
  if (game == 0 || game > 0xFFFFFFFFull || n < 2 || n > uint64_t(kMaxPlayers) || rounds < 1 || rounds > kStatsRoundsMax) return false;
  Card r;
  r.game = uint32_t(game);
  r.n = int(n);
  r.rounds = uint32_t(rounds);
  for (int s = 0; s < r.n; ++s) {
    std::array<uint32_t, kStatsSeatCols> row{};
    for (int c = 0; c < kStatsSeatCols; ++c) {
      uint64_t v = 0;
      if (!num(&v) || v > kStatsSeatValueMax) return false;
      row[size_t(c)] = uint32_t(v);
    }
    if (row[0] > r.rounds) return false;
    r.seats.push_back(row);
  }
  std::string extra;
  if (is >> extra) return false;
  *out = r;
  return true;
}

std::string device_label(const std::string& platform, const std::string& model) {
  std::string m = evt::clean_text(model, kLabelMax);
  std::string l = m.empty() ? platform : platform + " " + m;
  return evt::clean_text(l, kLabelMax);
}

std::string report_request(const std::string& room_id, int slot, const std::optional<std::string>& token, const std::optional<bool>& on,
                           const Card& r) {
  if (room_id.empty() || room_id.size() > 64 || slot < 0 || slot > 7 || r.n < 2 || r.n > kMaxPlayers || int(r.seats.size()) != r.n) return "";
  Value b = Value::object();
  b.set("room_id", room_id);
  b.set("slot", slot);
  if (token) b.set("player_token", *token);
  if (on) b.set("on", *on);
  Value res = Value::object();
  res.set("game", int64_t(r.game));
  res.set("n", r.n);
  res.set("rounds", int64_t(r.rounds));
  Value seats = Value::array();
  for (const auto& s : r.seats) {
    Value row = Value::array();
    for (uint32_t v : s) row.push(Value(int64_t(v)));
    seats.push(std::move(row));
  }
  res.set("seats", std::move(seats));
  b.set("res", std::move(res));
  return tagged("StatsReport", std::move(b));
}

std::string list_request(const std::string& sort, const std::string& key) {
  if (!sort_known(sort) || (!key.empty() && !key_valid(key))) return "";
  Value b = Value::object();
  b.set("sort", sort);
  if (!key.empty()) b.set("key", key);
  return tagged("StatsList", std::move(b));
}

std::string mine_request(const std::string& key, bool on, bool reset) {
  if (!key_valid(key)) return "";
  Value b = Value::object();
  b.set("key", key);
  b.set("on", on);
  if (reset) b.set("reset", true);
  return tagged("StatsMine", std::move(b));
}

const char* code_of(Err e) {
  switch (e) {
    case Err::Off: return "STATS_OFF";
    case Err::Bad: return "STATS_BAD";
    case Err::Limit: return "STATS_LIMIT";
    case Err::Busy: return "STATS_BUSY";
    default: return "";
  }
}

Err class_of(const std::string& code) {
  for (Err e : {Err::Off, Err::Bad, Err::Limit, Err::Busy})
    if (code == code_of(e)) return e;
  return Err::Other;
}

Err error_class(const std::string& line) {
  Value v;
  if (line.size() > 64 * 1024 || !json::parse(line, v)) return Err::Other;
  const Value* b = body_of(v, "Error");
  if (!b) return Err::None;
  const Value* c = b->find("code");
  if (!c || !c->is_string()) return Err::Off;   // "Gecersiz istek." (an older server: it does not know the request)
  return class_of(c->as_string());
}

Err parse_table(const std::string& line, Table* out, std::string* why) {
  Value v;
  const Err e = parse_line(line, &v, why);
  if (e != Err::None) return e;
  const Value* b = body_of(v, "StatsTable");
  if (!b) {
    *why = "not a StatsTable";
    return Err::Bad;
  }
  const Value* cols = b->find("cols");
  const Value* sort = b->find("sort");
  const Value* rows = b->find("rows");
  const Value* mine = b->find("mine");
  int64_t total = 0;
  if (!cols || !cols->is_array() || cols->items().size() > 64 || !sort || !sort->is_string() || !rows || !rows->is_array() ||
      rows->items().size() > kTopRows || !mine || !mine->is_array() || mine->items().size() > kMineRows ||
      !int_in(b->find("total"), 0, 1000000000ll, &total)) {
    *why = "table fields";
    return Err::Bad;
  }
  std::array<int, kStatsCols> idx;
  idx.fill(-1);
  for (size_t i = 0; i < cols->items().size(); ++i) {
    const Value& c = cols->items()[i];
    if (!c.is_string()) {
      *why = "cols";
      return Err::Bad;
    }
    for (int k = 0; k < kStatsCols; ++k)
      if (c.as_string() == kStatsColNames[k] && idx[size_t(k)] < 0) idx[size_t(k)] = int(i);
  }
  Table t;
  t.sort = sort_known(sort->as_string()) ? sort->as_string() : std::string();
  t.total = uint32_t(total);
  for (const Value& o : rows->items()) {
    Row r;
    if (!parse_row(o, idx, cols->items().size(), &r)) {
      *why = "row";
      return Err::Bad;
    }
    t.rows.push_back(std::move(r));
  }
  for (const Value& o : mine->items()) {
    Row r;
    if (!parse_row(o, idx, cols->items().size(), &r)) {
      *why = "mine";
      return Err::Bad;
    }
    r.mine = true;
    t.mine.push_back(std::move(r));
  }
  *out = std::move(t);
  return Err::None;
}

Err parse_done(const std::string& line, bool* on, uint32_t* removed, std::string* why) {
  Value v;
  const Err e = parse_line(line, &v, why);
  if (e != Err::None) return e;
  const Value* b = body_of(v, "StatsDone");
  const Value* o = b ? b->find("on") : nullptr;
  int64_t n = 0;
  if (!b || !o || !o->is_bool() || !int_in(b->find("removed"), 0, int64_t(kMineRows) * 4, &n)) {
    *why = "done fields";
    return Err::Bad;
  }
  *on = o->as_bool();
  *removed = uint32_t(n);
  return Err::None;
}

}  // namespace blt2::app::lider
