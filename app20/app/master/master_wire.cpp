// app20/app/master/master_wire.cpp -- [3.7 X-MASTER] see master_wire.h.
#include "app/master/master_wire.h"

#include <algorithm>
#include <numeric>

#include "app/events/event_wire.h"
#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/net_sock.h"
#include "app/utf8.h"

namespace blt2::app::master {

using json::Value;

namespace {

const Value* body_of(const Value& v, const char* variant) {
  if (!v.is_object()) return nullptr;
  const Value* b = v.find(variant);
  return b && b->is_object() ? b : nullptr;
}
bool int_in(const Value* v, int64_t lo, int64_t hi, int64_t* out) {
  if (!v || !v->is_int()) return false;
  const int64_t x = v->as_int();
  if (x < lo || x > hi) return false;
  *out = x;
  return true;
}
bool hex_of_len(const std::string& s, size_t n) {
  if (s.size() != n) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}
bool parse_line(const std::string& line, Value* v) { return line.size() <= 64 * 1024 && json::parse(line, *v); }
// the server's clean_version: digits and dots, 1..16 characters, else "?"
std::string clean_version(const std::string& v) {
  if (v.empty() || v.size() > kVersionMax) return "?";
  for (char c : v)
    if (!((c >= '0' && c <= '9') || c == '.')) return "?";
  return v;
}

}  // namespace

std::string list_request(uint32_t page) {
  Value b = Value::object();
  b.set("page", int64_t(page));
  Value o = Value::object();
  o.set("ServerList", std::move(b));
  return json::dump(o);
}
std::string challenge_request() { return "{\"PwChallenge\":{}}"; }
std::string prove_request(const std::array<uint8_t, 32>& proof) {
  return "{\"PwProve\":{\"proof\":\"" + lchan::hex(proof.data(), proof.size()) + "\"}}";
}

bool parse_servers(const std::string& line, Page* out, std::string* why) {
  Value v;
  if (!parse_line(line, &v)) {
    *why = "not JSON";
    return false;
  }
  const Value* b = body_of(v, "Servers");
  if (!b) {
    *why = error_code(line).empty() ? "not a Servers answer" : "error " + error_code(line);
    return false;
  }
  const Value* list = b->find("servers");
  int64_t total = 0, page = 0, pages = 0;
  if (!list || !list->is_array() || list->items().size() > kPageMax || !int_in(b->find("total"), 0, 1000000, &total) ||
      !int_in(b->find("page"), 0, 1000000, &page) || !int_in(b->find("pages"), 1, 1000000, &pages)) {
    *why = "list fields";
    return false;
  }
  Page p;
  p.total = uint32_t(total);
  p.page = uint32_t(page);
  p.pages = uint32_t(pages);
  for (const Value& o : list->items()) {
    if (!o.is_object()) {
      ++p.skipped;
      continue;
    }
    const Value* h = o.find("host");
    const Value* k = o.find("key");
    const Value* n = o.find("name");
    const Value* ver = o.find("version");
    const Value* pw = o.find("password");
    int64_t port = 0, proto = 0, players = 0, rooms = 0;
    uint32_t ip = 0;
    if (!h || !h->is_string() || !net::parse_ipv4(h->as_string(), ip) || !int_in(o.find("port"), 1, 65535, &port) || !k || !k->is_string() ||
        !hex_of_len(k->as_string(), 64) || !n || !n->is_string() || !ver || !ver->is_string() || !int_in(o.find("proto"), 0, 255, &proto) ||
        !int_in(o.find("players"), 0, kPlayersMax, &players) || !int_in(o.find("rooms"), 0, kRoomsMax, &rooms) || !pw || !pw->is_bool()) {
      ++p.skipped;   // an IPv6 host, a broken bound: this entry only
      continue;
    }
    Entry e;
    net::V4 a;
    a.ip = ip;
    e.host = a.ip_str();
    e.port = int(port);
    e.key = k->as_string();
    e.name = evt::clean_text(n->as_string(), kNameMax);
    if (e.name.empty()) e.name = "?";
    e.version = clean_version(ver->as_string());
    e.proto = int(proto);
    e.players = uint32_t(players);
    e.rooms = uint32_t(rooms);
    e.password = pw->as_bool();
    const bool dup = std::any_of(p.servers.begin(), p.servers.end(), [&](const Entry& x) { return x.addr() == e.addr(); });
    if (dup) {
      ++p.skipped;
      continue;
    }
    p.servers.push_back(std::move(e));
  }
  *out = std::move(p);
  return true;
}

bool parse_nonce(const std::string& line, std::array<uint8_t, 16>* out) {
  Value v;
  if (!parse_line(line, &v)) return false;
  const Value* b = body_of(v, "PwNonce");
  const Value* n = b ? b->find("nonce") : nullptr;
  if (!n || !n->is_string() || !hex_of_len(n->as_string(), 32)) return false;
  std::string raw;
  if (!lchan::unhex(n->as_string(), &raw) || raw.size() != 16) return false;
  std::copy(raw.begin(), raw.end(), out->begin());
  return true;
}

bool is_pw_ok(const std::string& line) {
  Value v;
  return parse_line(line, &v) && body_of(v, "PwOk") != nullptr;
}

std::string error_code(const std::string& line) {
  Value v;
  if (!parse_line(line, &v)) return std::string();
  const Value* b = body_of(v, "Error");
  const Value* c = b ? b->find("code") : nullptr;
  return c && c->is_string() && c->as_string().size() <= 64 ? c->as_string() : std::string();
}

bool password_ok(const std::string& pw) {
  if (pw.empty() || pw.size() > kPasswordMax) return false;
  const std::u32string cps = utf8::decode(pw);
  if (utf8::encode(cps) != pw) return false;   // not UTF-8
  for (char32_t c : cps)
    if (c == 0xFFFD || utf8::is_control(c)) return false;
  return true;
}

std::array<uint8_t, 32> derive_key(const std::string& pw) {
  static const char kLabel[] = "blt2-srvpw/1";   // + its NUL
  return lchan::sha256(std::string(kLabel, sizeof kLabel) + pw);
}

std::array<uint8_t, 32> proof_of(const std::array<uint8_t, 32>& key, const std::array<uint8_t, 16>& sid, const std::array<uint8_t, 16>& nonce) {
  std::string msg = "blt2-srvpw/1 prove";
  msg.append(reinterpret_cast<const char*>(sid.data()), sid.size());
  msg.append(reinterpret_cast<const char*>(nonce.data()), nonce.size());
  return lchan::hmac_sha256(key.data(), key.size(), msg);
}

std::string master_addr(const std::string& internet_addr, const std::string& override_addr, int master_port) {
  if (!override_addr.empty()) return override_addr;
  if (internet_addr.empty()) return std::string();
  const auto c = internet_addr.rfind(':');
  const std::string host = c == std::string::npos ? internet_addr : internet_addr.substr(0, c);
  if (host.empty()) return std::string();
  return host + ":" + std::to_string(master_port);
}

std::string master_pin_on_pick(const std::string& list_from, const std::string& typed, const std::string& picked_addr, int master_port) {
  if (!typed.empty() || list_from.empty()) return std::string();
  if (master_addr(picked_addr, std::string(), master_port) == list_from) return std::string();
  return list_from;
}

void sort_by_ping(std::vector<Entry>& v, std::vector<float>& ping_ms) {
  ping_ms.resize(v.size(), -1.0f);
  std::vector<size_t> idx(v.size());
  std::iota(idx.begin(), idx.end(), size_t(0));
  std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
    const bool ra = ping_ms[a] >= 0, rb = ping_ms[b] >= 0;
    if (ra != rb) return ra;
    if (ra && ping_ms[a] != ping_ms[b]) return ping_ms[a] < ping_ms[b];
    if (v[a].players != v[b].players) return v[a].players > v[b].players;
    return v[a].name < v[b].name;
  });
  std::vector<Entry> v2;
  std::vector<float> p2;
  for (size_t i : idx) {
    v2.push_back(std::move(v[i]));
    p2.push_back(ping_ms[i]);
  }
  v = std::move(v2);
  ping_ms = std::move(p2);
}

}  // namespace blt2::app::master
