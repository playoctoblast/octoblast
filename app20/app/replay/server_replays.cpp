// app20/app/replay/server_replays.cpp -- see server_replays.h ([B5-2], docs/v35/B5-2.md).
#include "app/replay/server_replays.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/utf8.h"

namespace blt2::app::srep {

namespace fs = std::filesystem;
using json::Value;

namespace {

bool is_hex_char(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }
int hexv(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

bool int_in(const Value* v, int64_t lo, int64_t hi, int64_t* out) {
  if (!v || !v->is_int()) return false;   // a fraction, an exponent or any other type is refused
  const int64_t x = v->as_int();
  if (x < lo || x > hi) return false;
  *out = x;
  return true;
}

// the body of {"Variant":{...}} when the single key is `variant`
const Value* body_of(const Value& v, const char* variant) {
  if (!v.is_object() || v.members().size() != 1) return nullptr;
  const Value* b = v.find(variant);
  return b && b->is_object() ? b : nullptr;
}

Err code_class(const std::string& c) {
  if (c == "REPLAY_OFF") return Err::Off;
  if (c == "REPLAY_NOT_FOUND") return Err::NotFound;
  if (c == "REPLAY_BUSY") return Err::Busy;
  if (c == "REPLAY_BAD") return Err::Bad;
  return Err::Other;
}

bool read_players(const Value* ps, std::vector<Player>* out, std::string* why) {
  if (!ps || !ps->is_array() || ps->items().size() > 8) {
    *why = "players";
    return false;
  }
  for (const Value& p : ps->items()) {
    int64_t aid = 0;
    if (!p.is_object() || !int_in(p.find("aid"), 0, 7, &aid) || !p.find("name") || !p.find("name")->is_string()) {
      *why = "a player";
      return false;
    }
    Player x;
    x.aid = int(aid);
    x.name = clean_name(p.find("name")->as_string());
    out->push_back(std::move(x));
  }
  return true;
}

bool engine_ok(const std::string& e) { return e == "jit-a64" || e == "interp" || e == "jit-x64"; }

uint32_t le16(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8); }

}  // namespace

bool id_valid(const std::string& id) { return hex_valid(id, 64); }
bool playable(const std::string& item_watch, const std::string& item_sim, const std::string& own_watch8, const std::string& own_sim8) {
  if (!item_sim.empty() && hex_valid(own_sim8, 16)) return item_sim == own_sim8;   // [REPLAY-SIMID] the simulation decides
  return hex_valid(own_watch8, 16) && item_watch == own_watch8;
}
bool hex_valid(const std::string& h, size_t n) {
  if (h.size() != n) return false;
  for (char c : h)
    if (!is_hex_char(c)) return false;
  return true;
}

std::string clean_name(const std::string& raw) {
  const std::u32string d = utf8::decode(raw.size() > 256 ? raw.substr(0, 256) : raw);
  std::u32string out;
  for (char32_t c : d) {
    if (c == 0xFFFD || utf8::is_control(c) || c == 0x200B || c == 0x202E || c == 0x2066 || c == 0x2067 || c == 0x2068 || c == 0x2069) continue;
    out.push_back(c);
  }
  while (!out.empty() && out.front() == U'[') out.erase(out.begin());
  if (out.size() > 10) out.resize(10);
  return utf8::encode(out);
}

std::string list_request(uint32_t page) {
  Value b = Value::object();
  b.set("page", int64_t(page));
  Value v = Value::object();
  v.set("ListReplays", std::move(b));
  return json::dump(v);
}
std::string get_request(const std::string& id, uint64_t offset, bool points, bool talk) {
  Value b = Value::object();
  b.set("id", id);
  b.set("offset", int64_t(offset));
  if (points) b.set("points", Value(true));   // [G-SUNUCU-NOKTA] absent = the replay itself (the 3.5 line)
  else if (talk) b.set("talk", Value(true));   // [G-ONE-CIKAN-2] the .b5t (a server before 3.6 never sees it: it is asked only when listed)
  Value v = Value::object();
  v.set("GetReplay", std::move(b));
  return json::dump(v);
}

Err error_class(const std::string& line) {
  Value v;
  if (!json::parse(line, v, nullptr)) return Err::None;
  const Value* b = body_of(v, "Error");
  if (!b) return Err::None;
  const Value* c = b->find("code");
  return c && c->is_string() ? code_class(c->as_string()) : Err::Other;
}

Err parse_list(const std::string& line, uint32_t want_page, List* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  Value v;
  if (line.size() > (64u << 10) || !json::parse(line, v, why)) {
    *why = "unreadable";
    return Err::Other;
  }
  if (const Err e = error_class(line); e != Err::None) {
    *why = "an Error line";
    return e;
  }
  const Value* b = body_of(v, "ReplayList");
  if (!b) {
    *why = "not a ReplayList";
    return Err::Other;
  }
  const Value* items = b->find("items");
  int64_t page = 0, total = 0;
  const Value* more = b->find("more");
  if (!items || !items->is_array() || items->items().size() > size_t(kPageItems) || !int_in(b->find("page"), 0, 0xFFFFFFFFll, &page) ||
      !int_in(b->find("total"), 0, kTotalMax, &total) || !more || !more->is_bool()) {
    *why = "a field out of bounds";
    return Err::Bad;
  }
  if (uint32_t(page) != want_page) {
    *why = "another page";
    return Err::Bad;
  }
  List l;
  l.page = uint32_t(page);
  l.more = more->as_bool();
  l.total = uint32_t(total);
  if (const Value* up = b->find("upload")) l.upload = up->is_bool() && up->as_bool();   // [3.7 P-YEREL] additive; anything else = no
  if (const Value* up = b->find("upload_points")) l.upload_points = l.upload && up->is_bool() && up->as_bool();   // [3.7 Y-LANESIT]
  if (const Value* sp = b->find("spiker"); sp && sp->is_int() && sp->as_int() >= 1 && sp->as_int() <= 1000) l.spiker = int(sp->as_int());   // [3.7 Z-FILM] additive
  for (const Value& it : items->items()) {
    if (!it.is_object()) {
      *why = "an item";
      return Err::Bad;
    }
    Item x;
    int64_t created = 0, dur = 0, sets = 0, bytes = 0;
    const Value* id = it.find("id");
    const Value* watch = it.find("watch");
    const Value* engine = it.find("engine");
    const Value* sim = it.find("sim");   // [REPLAY-SIMID] optional: 16 hex when present
    if (sim && (!sim->is_string() || !hex_valid(sim->as_string(), 16))) {
      *why = "an item's sim";
      return Err::Bad;
    }
    int64_t pts = 0;   // [G-SUNUCU-NOKTA] optional: the round points' size
    if (it.find("points") && !int_in(it.find("points"), 1, int64_t(kPointsMax), &pts)) {
      *why = "an item's points";
      return Err::Bad;
    }
    x.points = uint64_t(pts);
    int64_t tlk = 0;   // [G-ONE-CIKAN-2] optional: the talk markers' size
    if (it.find("talk") && !int_in(it.find("talk"), int64_t(kTalkHead + kTalkEntry + kTalkTail), int64_t(kTalkMax), &tlk)) {
      *why = "an item's talk";
      return Err::Bad;
    }
    x.talk = uint64_t(tlk);
    if (!id || !id->is_string() || !id_valid(id->as_string()) || !int_in(it.find("created_unix"), 0, 4102444800ll, &created) ||
        !int_in(it.find("duration_ms"), 0, 24ll * 3600 * 1000, &dur) || !int_in(it.find("sets"), 0, 0x7FFFFFFFll, &sets) ||
        !int_in(it.find("bytes"), 1, int64_t(kFileMax) + 65536, &bytes) || !watch || !watch->is_string() || !hex_valid(watch->as_string(), 16) ||
        !engine || !engine->is_string() || !engine_ok(engine->as_string()) || !read_players(it.find("players"), &x.players, why)) {
      if (why->empty()) *why = "an item field out of bounds";
      return Err::Bad;
    }
    x.id = id->as_string();
    x.created_unix = created;
    x.duration_ms = uint64_t(dur);
    x.sets = uint32_t(sets);
    x.bytes = uint64_t(bytes);
    x.watch = watch->as_string();
    x.engine = engine->as_string();
    if (sim) x.sim = sim->as_string();
    // [3.7 P-YEREL] an uploaded match: where it was played (a value this build does not know shows as LAN) and who sent it
    if (const Value* src = it.find("src"); src && src->is_string() && !src->as_string().empty()) x.src = src->as_string() == "party" ? "party" : "lan";
    if (const Value* by = it.find("by"); by && by->is_string() && !x.src.empty()) x.by = clean_name(by->as_string());
    l.items.push_back(std::move(x));
  }
  *out = std::move(l);
  return Err::None;
}

Err parse_part(const std::string& line, const std::string& want_id, uint64_t want_offset, Part* out, std::string* why, uint64_t total_max) {
  std::string w;
  if (!why) why = &w;
  Value v;
  if (line.size() > (64u << 10) || !json::parse(line, v, why)) {
    *why = "unreadable";
    return Err::Other;
  }
  if (const Err e = error_class(line); e != Err::None) {
    *why = "an Error line";
    return e;
  }
  const Value* b = body_of(v, "ReplayPart");
  if (!b) {
    *why = "not a ReplayPart";
    return Err::Other;
  }
  const Value* id = b->find("id");
  const Value* sha = b->find("sha256");
  const Value* data = b->find("data");
  int64_t off = 0, total = 0;
  if (!id || !id->is_string() || id->as_string() != want_id || !sha || !sha->is_string() || !hex_valid(sha->as_string(), 64) || !data ||
      !data->is_string() || !int_in(b->find("offset"), 0, int64_t(total_max), &off) ||
      !int_in(b->find("total"), 1, int64_t(total_max), &total)) {
    *why = "a field out of bounds";
    return Err::Bad;
  }
  const std::string& h = data->as_string();
  if (uint64_t(off) != want_offset || uint64_t(total) <= uint64_t(off) || h.empty() || (h.size() & 1) || h.size() > 2 * kPartMax ||
      uint64_t(off) + h.size() / 2 > uint64_t(total)) {
    *why = "a part that does not fit the request";
    return Err::Bad;
  }
  Part p;
  p.id = want_id;
  p.offset = uint64_t(off);
  p.total = uint64_t(total);
  p.sha256 = sha->as_string();
  p.data.reserve(h.size() / 2);
  for (size_t i = 0; i < h.size(); i += 2) {
    if (!is_hex_char(h[i]) || !is_hex_char(h[i + 1])) {
      *why = "data is not hex";
      return Err::Bad;
    }
    p.data.push_back(uint8_t(hexv(h[i]) * 16 + hexv(h[i + 1])));
  }
  *out = std::move(p);
  return Err::None;
}

std::string sha256_hex(const uint8_t* p, size_t n) {
  const lchan::Key32 d = lchan::sha256(std::string(reinterpret_cast<const char*>(p), n));
  return lchan::hex(d.data(), d.size());
}

bool check_file(const std::vector<uint8_t>& b, const std::string& want_id, FileHead* head, std::string* why) {
  std::string w;
  if (!why) why = &w;
  if (b.size() < kTrailerBytes + 16 || b.size() > kFileMax + 65536) {
    *why = "size";
    return false;
  }
  int magic = 0;
  if (std::memcmp(b.data(), "BLT2SRP1 ", 9) == 0) magic = 1;
  else if (std::memcmp(b.data(), "BLT2SRP2 ", 9) == 0) magic = 2;   // [B5-FMT2]
  if (!magic) {
    *why = "magic";
    return false;
  }
  size_t nl = 9;
  while (nl < b.size() && nl <= 4096 && b[nl] != 0x0A) ++nl;
  if (nl >= b.size() || nl > 4096) {
    *why = "header";
    return false;
  }
  const size_t body_end = b.size() - kTrailerBytes;
  if (b[body_end] != 0x00 || b[body_end + 1] != 0x20 || b[body_end + 2] != 0x00) {
    *why = "trailer";
    return false;
  }
  if (sha256_hex(b.data(), body_end) != lchan::hex(b.data() + body_end + 3, 32)) {
    *why = "hash";
    return false;
  }
  Value hj;
  if (!json::parse(std::string(reinterpret_cast<const char*>(b.data()) + 9, nl - 9), hj, nullptr) || !hj.is_object()) {
    *why = "header json";
    return false;
  }
  FileHead h;
  int64_t fmt = 0, sets = 0, dur = 0, recs = 0;
  const Value* id = hj.find("match_id");
  const Value* watch = hj.find("watch");
  const Value* engine = hj.find("engine");
  const Value* end = hj.find("end");
  if (!int_in(hj.find("format"), magic, magic, &fmt) || !id || !id->is_string() || !id_valid(id->as_string()) || !int_in(hj.find("sets"), 664, 0x7FFFFFFFll, &sets) ||
      !int_in(hj.find("duration_ms"), 0, 24ll * 3600 * 1000, &dur) || !int_in(hj.find("records"), 2, 1000000, &recs) || !watch || !watch->is_string() ||
      !hex_valid(watch->as_string(), 16) || !engine || !engine->is_string() || !engine_ok(engine->as_string()) || !end || !end->is_string() ||
      (end->as_string() != "close" && end->as_string() != "room_closed") || !read_players(hj.find("players"), &h.players, why)) {
    *why = "header fields";
    return false;
  }
  // [B5-FMT2] the versioned header: format 1 has neither "rev" nor "key"; format 2 has rev >= 1 (additive revisions) and a
  // compatibility key this build knows: "watch8" (the `watch` field) or, [REPLAY-SIMID] from rev 2, "sim8" (the `sim` field,
  // 16 hex, the match parent's simulation watch identity; `watch` stays). No third format.
  std::string sim8;
  {
    const Value* rev = hj.find("rev");
    const Value* key = hj.find("key");
    const Value* sim = hj.find("sim");
    int64_t r = 0;
    bool ok = false;
    if (magic == 1) {
      ok = !rev && !key && !sim;
    } else if (int_in(rev, 1, 0x7FFFFFFFll, &r) && key && key->is_string()) {
      if (key->as_string() == "watch8") ok = true;   // additive keys of a later rev (a "sim" too) are ignored under this key
      else if (key->as_string() == "sim8") ok = r >= 2 && sim && sim->is_string() && hex_valid(sim->as_string(), 16);
    }
    if (!ok) {
      *why = "header key";
      return false;
    }
    if (sim && key && key->is_string() && key->as_string() == "sim8") sim8 = sim->as_string();
  }
  h.format = magic;
  h.id = id->as_string();
  if (!want_id.empty() && h.id != want_id) {
    *why = "another id";
    return false;
  }
  h.sets = uint32_t(sets);
  h.duration_ms = uint64_t(dur);
  h.watch = watch->as_string();
  h.sim = sim8;
  h.engine = engine->as_string();
  h.end = end->as_string();
  {   // [3.7 P-YEREL] optional for this build: when the file was written, the session, where an uploaded match was played
    int64_t cu = 0, ep = 0;
    if (int_in(hj.find("created_unix"), 0, 4102444800ll, &cu)) h.created_unix = cu;
    if (int_in(hj.find("ds_epoch"), 0, 0xFFFFFFFFll, &ep)) h.ds_epoch = uint32_t(ep);
    const Value* src = hj.find("src");
    if (src && src->is_string() && (src->as_string() == "lan" || src->as_string() == "party")) h.src = src->as_string();
  }
  // the records: only the spectator lane's five types, SPEC_OPEN first and once, no bytes left over
  size_t i = nl + 1, n = 0, opens = 0;
  while (i < body_end) {
    if (i + 3 > body_end) {
      *why = "torn record";
      return false;
    }
    const uint8_t t = b[i];
    const size_t len = le16(&b[i + 1]);
    if (len == 0 || i + 3 + len > body_end) {
      *why = "torn record";
      return false;
    }
    if (t != 0x0B && t != 0x0C && t != 0x0D && t != 0x0E && t != 0x0F) {
      *why = "record type";
      return false;
    }
    if (t == 0x0B) ++opens;
    if ((n == 0 && t != 0x0B) || opens > 1) {
      *why = "record order";
      return false;
    }
    ++n;
    i += 3 + len;
  }
  if (n != size_t(recs) || opens != 1) {
    *why = "record count";
    return false;
  }
  h.records = uint32_t(n);
  if (head) *head = std::move(h);
  return true;
}

// ───────────────────────────── [G-SUNUCU-NOKTA] the round points ─────────────────────────────

namespace {
uint32_t rd32le(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t rd16le(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
}  // namespace

int Points::at_or_before(uint32_t n) const {
  for (int i = int(entries.size()) - 1; i >= 0; --i)
    if (entries[size_t(i)].n <= n) return i;
  return -1;
}
int Points::after(uint32_t n) const {
  for (size_t i = 0; i < entries.size(); ++i)
    if (entries[i].n > n) return int(i);
  return -1;
}
std::vector<int> Points::chain(int i) const {
  std::vector<int> v;
  for (int k = i; k >= 0 && size_t(k) < entries.size() && v.size() <= entries.size(); k = entries[size_t(k)].base) {
    v.push_back(k);
    if (entries[size_t(k)].base < 0) {
      std::reverse(v.begin(), v.end());
      return v;
    }
  }
  return {};
}

// [G-ONE-CIKAN-2] the talk markers (net/blt2-net/src/replay_talk.rs parse, the same rules)
bool parse_talk(const std::vector<uint8_t>& b, const std::string& want_id, Talk* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  auto fail = [&](const char* r) {
    *why = r;
    return false;
  };
  if (b.size() < kTalkHead + kTalkEntry + kTalkTail || b.size() > kTalkMax) return fail("size");
  if (std::memcmp(b.data(), "BLT2STLK", 8) != 0 || rd16le(&b[8]) != 1 || rd16le(&b[10]) != 0) return fail("head");
  if (lchan::hex(&b[16], 32) != want_id) return fail("match id");
  const uint32_t count = rd32le(&b[48]);
  if (count == 0 || count > kTalkEntries || b.size() != kTalkHead + kTalkEntry * size_t(count) + kTalkTail) return fail("count");
  const size_t body = b.size() - kTalkTail;
  if (sha256_hex(b.data(), body) != lchan::hex(&b[body], 32)) return fail("hash");
  Talk t;
  t.ds_epoch = rd32le(&b[12]);
  t.entries.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = &b[kTalkHead + kTalkEntry * size_t(i)];
    const uint32_t n = rd32le(e);
    if (!t.entries.empty() && n < t.entries.back().first) return fail("order");
    t.entries.emplace_back(n, e[4]);
  }
  if (out) *out = std::move(t);
  return true;
}

bool parse_points(const std::vector<uint8_t>& b, const std::string& want_id, Points* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  auto fail = [&](const char* r) {
    *why = r;
    return false;
  };
  if (b.size() < kPointsHead + kPointsRecord + kBoxHead + kPointsTrailer || b.size() > kPointsMax) return fail("size");
  if (std::memcmp(b.data(), "BLT2SRPT", 8) != 0 || rd16le(&b[8]) != 2 || rd16le(&b[10]) != 0) return fail("head");
  const size_t body = b.size() - kPointsTrailer;
  const uint8_t* t = &b[body];
  if (std::memcmp(t, "BLT2SRPE", 8) != 0 || rd32le(t + 12) != 0) return fail("trailer");
  if (lchan::hex(t + 16, 32) != want_id) return fail("match id");
  if (sha256_hex(b.data(), b.size() - 32) != lchan::hex(t + 48, 32)) return fail("hash");
  Points p;
  p.ds_epoch = rd32le(&b[12]);
  size_t at = kPointsHead;
  while (at < body) {
    const size_t i = p.entries.size();
    if (i >= kPointsCount || at + kPointsRecord > body) return fail("record");
    const uint8_t* r = &b[at];
    if (std::memcmp(r, "PNT2", 4) != 0 || r[9] || rd16le(r + 10) || rd32le(r + 24) || rd32le(r + 60) || rd32le(r + 20) != i)
      return fail("record head");
    PointEntry e;
    e.n = rd32le(r + 4);
    e.kind = r[8];
    const uint32_t base = rd32le(r + 12);
    e.len = rd32le(r + 16);
    e.offset = at + kPointsRecord;
    if (e.len < kBoxHead || e.offset + e.len > body) return fail("record length");
    if (sha256_hex(&b[e.offset], e.len) != lchan::hex(r + 28, 32)) return fail("container hash");
    const uint8_t* c = &b[e.offset];
    // the container's own header: B2DZ v1, a round start, the record's key and kind, its length
    if (std::memcmp(c, "B2DZ", 4) != 0 || rd16le(c + 4) != 1 || c[8] != e.kind || c[9] != 2 || rd32le(c + 12) != p.ds_epoch ||
        rd32le(c + 16) != e.n || rd32le(c + 108) != e.len)
      return fail("container header");
    if (!p.entries.empty() && p.entries.back().n >= e.n) return fail("order");
    if (e.kind == 1) {
      if (base != 0xFFFFFFFFu) return fail("base");
    } else if (e.kind == 2) {
      if (base >= i || rd32le(c + 56) != p.ds_epoch || rd32le(c + 60) != p.entries[base].n ||
          std::memcmp(c + 64, &b[p.entries[base].offset + 24], 32) != 0)   // the delta's base state = that point's state
        return fail("base");
      e.base = int(base);
    } else {
      return fail("kind");
    }
    p.entries.push_back(e);
    at = e.offset + e.len;
  }
  if (at != body || p.entries.empty() || rd32le(t + 8) != p.entries.size()) return fail("count");
  *out = std::move(p);
  return true;
}

std::vector<uint8_t> build_points(const std::string& id, uint32_t ds_epoch, const std::vector<PointBox>& v) {
  std::vector<uint8_t> b;
  if (!id_valid(id) || v.empty() || v.size() > kPointsCount) return b;
  auto p16 = [&b](uint32_t x) { b.push_back(uint8_t(x)), b.push_back(uint8_t(x >> 8)); };
  auto p32 = [&p16](uint32_t x) { p16(x & 0xFFFFu), p16(x >> 16); };
  auto phex = [&b](const std::string& h) {
    auto nib = [](char c) { return uint8_t(c <= '9' ? c - '0' : c - 'a' + 10); };
    for (size_t i = 0; i + 1 < h.size(); i += 2) b.push_back(uint8_t(nib(h[i]) << 4 | nib(h[i + 1])));
  };
  for (char c : {'B', 'L', 'T', '2', 'S', 'R', 'P', 'T'}) b.push_back(uint8_t(c));
  p16(2), p16(0), p32(ds_epoch);
  for (size_t i = 0; i < v.size(); ++i) {
    const PointBox& p = v[i];
    if ((i == 0 && !p.full) || p.box.size() < kBoxHead || b.size() + kPointsRecord + p.box.size() + kPointsTrailer > kPointsMax) return {};
    for (char c : {'P', 'N', 'T', '2'}) b.push_back(uint8_t(c));
    p32(p.n);
    b.push_back(p.full ? 1 : 2);
    b.push_back(0);
    p16(0);
    p32(p.full ? 0xFFFFFFFFu : uint32_t(i - 1));
    p32(uint32_t(p.box.size()));
    p32(uint32_t(i));
    p32(0);
    phex(sha256_hex(p.box.data(), p.box.size()));
    p32(0);
    b.insert(b.end(), p.box.begin(), p.box.end());
  }
  for (char c : {'B', 'L', 'T', '2', 'S', 'R', 'P', 'E'}) b.push_back(uint8_t(c));
  p32(uint32_t(v.size()));
  p32(0);
  phex(id);
  phex(sha256_hex(b.data(), b.size()));
  Points back;
  std::string why;
  if (!parse_points(b, id, &back, &why)) return {};
  return b;
}

namespace {   // the container's head (session/durum_box.h): its own length at 6, the names' three lengths at 104, the whole length at 108, then the
            // three names
constexpr size_t kBoxStaticLen = 104, kBoxClassLen = 105, kBoxGameLen = 106, kBoxTotal = 108;
}  // namespace

std::string point_static(const uint8_t* b, size_t len) {
  if (!b || len < kBoxHead || std::memcmp(b, "B2DZ", 4) != 0 || kBoxHead + b[kBoxStaticLen] > len) return std::string();
  return std::string(reinterpret_cast<const char*>(b + kBoxHead), b[kBoxStaticLen]);
}

bool point_for_build(const std::vector<uint8_t>& b, const std::string& static_id, const std::string& class_id, std::vector<uint8_t>* out) {
  if (!out || static_id.empty() || static_id.size() > 128 || class_id.empty() || class_id.size() > 128) return false;
  if (b.size() < kBoxHead || std::memcmp(b.data(), "B2DZ", 4) != 0 || rd16le(&b[4]) != 1 || rd32le(&b[kBoxTotal]) != b.size()) return false;
  const size_t names = size_t(b[kBoxStaticLen]) + b[kBoxClassLen];
  if (kBoxHead + names + b[kBoxGameLen] > b.size()) return false;
  std::vector<uint8_t> o(b.begin(), b.begin() + std::ptrdiff_t(kBoxHead));
  o[kBoxStaticLen] = uint8_t(static_id.size());
  o[kBoxClassLen] = uint8_t(class_id.size());
  o.insert(o.end(), static_id.begin(), static_id.end());
  o.insert(o.end(), class_id.begin(), class_id.end());
  o.insert(o.end(), b.begin() + std::ptrdiff_t(kBoxHead + names), b.end());
  const size_t head = size_t(rd16le(&b[6])) - names + static_id.size() + class_id.size();   // the head's own length (names included)
  if (rd16le(&b[6]) < kBoxHead + names || head > 0xFFFF) return false;
  o[6] = uint8_t(head);
  o[7] = uint8_t(head >> 8);
  const uint32_t total = uint32_t(o.size());
  for (int i = 0; i < 4; ++i) o[kBoxTotal + size_t(i)] = uint8_t(total >> (8 * i));
  *out = std::move(o);
  return true;
}

// ───────────────────────────── the cache ─────────────────────────────

Cache::Cache(std::string dir, uint64_t cap_bytes, int cap_files) : dir_(std::move(dir)), cap_bytes_(cap_bytes), cap_files_(cap_files) {}

std::string Cache::path_of(const std::string& id) const {
  if (!id_valid(id)) return std::string();
  return (fs::u8path(dir_) / (id + ".b5r")).u8string();
}
std::string Cache::part_path_of(const std::string& id) const {
  if (!id_valid(id)) return std::string();
  return (fs::u8path(dir_) / (id + ".part")).u8string();
}
bool Cache::has(const std::string& id) const {
  const std::string p = path_of(id);
  std::error_code ec;
  return !p.empty() && fs::is_regular_file(fs::u8path(p), ec);
}
uint64_t Cache::partial_size(const std::string& id) const {
  const std::string p = part_path_of(id);
  std::error_code ec;
  if (p.empty()) return 0;
  const auto n = fs::file_size(fs::u8path(p), ec);
  return ec ? 0 : uint64_t(n);
}

namespace {
struct Entry {
  fs::path path;
  std::string id;
  bool part = false;
  bool points = false;   // [G-SUNUCU-NOKTA] <id>.b5p / <id>.b5q: counted in bytes, never as a file; it goes with its .b5r
  uint64_t size = 0;
  fs::file_time_type mtime;
};
// only <64 hex>.b5r and <64 hex>.part are ours, [G-SUNUCU-NOKTA] and <64 hex>.b5p / .b5q, [G-ONE-CIKAN-2] and <64 hex>.b5t
// (a side file like the points: bytes only, it goes with its .b5r)
std::vector<Entry> list_ours(const std::string& dir) {
  std::vector<Entry> v;
  std::error_code ec;
  for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    if (name.size() != 64 + 4 && name.size() != 64 + 5) continue;
    const std::string stem = name.substr(0, 64), ext = name.substr(64);
    if (!id_valid(stem) || (ext != ".b5r" && ext != ".part" && ext != ".b5p" && ext != ".b5q" && ext != ".b5t")) continue;
    std::error_code e2;
    if (!it->is_regular_file(e2)) continue;
    Entry e;
    e.path = it->path();
    e.id = stem;
    e.part = ext == ".part" || ext == ".b5q";
    e.points = ext == ".b5p" || ext == ".b5q" || ext == ".b5t";
    e.size = uint64_t(it->file_size(e2));
    e.mtime = it->last_write_time(e2);
    v.push_back(std::move(e));
  }
  return v;
}
}  // namespace

CacheStats Cache::stats() const {
  CacheStats s;
  for (const Entry& e : list_ours(dir_)) {
    s.bytes += e.size;
    if (e.points) continue;   // [G-SUNUCU-NOKTA] bytes only
    (e.part ? s.parts : s.files)++;
  }
  return s;
}

void Cache::evict(const std::string& keep) {
  std::vector<Entry> v = list_ours(dir_);
  uint64_t bytes = 0;
  int files = 0;
  std::vector<std::string> whole;   // [G-SUNUCU-NOKTA] ids with a .b5r: their points stay with them
  for (const Entry& e : v) {
    bytes += e.size;
    if (!e.part && !e.points) {
      ++files;
      whole.push_back(e.id);
    }
  }
  // [G-SUNUCU-NOKTA] points whose replay is gone go first (a .b5q in progress is the kept id's)
  for (const Entry& e : v) {
    if (!e.points || e.id == keep || std::find(whole.begin(), whole.end(), e.id) != whole.end()) continue;
    std::error_code ec;
    if (fs::remove(e.path, ec)) bytes -= std::min(bytes, e.size);
  }
  std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) { return a.mtime < b.mtime; });   // oldest first
  for (const Entry& e : v) {
    if (bytes <= cap_bytes_ && files <= cap_files_) break;
    if (e.id == keep || e.points) continue;
    std::error_code ec;
    if (fs::remove(e.path, ec)) {
      bytes -= std::min(bytes, e.size);
      if (!e.part) {
        --files;
        for (const Entry& q : v)   // [G-SUNUCU-NOKTA] its points go with it
          if (q.points && q.id == e.id && fs::remove(q.path, ec)) bytes -= std::min(bytes, q.size);
      }
    }
  }
}

bool Cache::append(const std::string& id, uint64_t offset, const std::vector<uint8_t>& data, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string pp = part_path_of(id);
  if (pp.empty()) {
    *why = "bad id";
    return false;
  }
  if (data.empty() || data.size() > kPartMax || offset + data.size() > kFileMax + 65536) {
    *why = "part size";
    return false;
  }
  std::error_code ec;
  fs::create_directories(fs::u8path(dir_), ec);
  if (ec) {
    *why = "no folder";
    return false;
  }
  if (offset == 0) fs::remove(fs::u8path(pp), ec);   // a new download starts the partial file anew
  if (offset != partial_size(id)) {
    *why = "offset";
    return false;
  }
  {
    std::ofstream f(fs::u8path(pp), std::ios::binary | std::ios::app);
    if (!f) {
      *why = "cannot write";
      return false;
    }
    f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    f.flush();
    if (!f) {
      *why = "disk error";
      return false;
    }
  }
  evict(id);   // the oldest whole files go until the caps hold again (the partial file counts, and is the one kept)
  return true;
}

void Cache::drop_partial(const std::string& id) {
  const std::string pp = part_path_of(id);
  std::error_code ec;
  if (!pp.empty()) fs::remove(fs::u8path(pp), ec);
}
void Cache::remove(const std::string& id) {
  std::error_code ec;
  if (const std::string p = path_of(id); !p.empty()) fs::remove(fs::u8path(p), ec);
  drop_partial(id);
  drop_points(id);   // [G-SUNUCU-NOKTA]
  drop_talk(id);     // [G-ONE-CIKAN-2]
}

// ── [G-ONE-CIKAN-2] the talk markers beside the file ──
std::string Cache::talk_path_of(const std::string& id) const {
  if (!id_valid(id)) return std::string();
  return (fs::u8path(dir_) / (id + ".b5t")).u8string();
}
bool Cache::has_talk(const std::string& id) const {
  const std::string p = talk_path_of(id);
  std::error_code ec;
  return !p.empty() && fs::is_regular_file(fs::u8path(p), ec);
}
bool Cache::store_talk(const std::string& id, const std::string& sha256, const std::vector<uint8_t>& bytes, Talk* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string fp = talk_path_of(id);
  if (fp.empty() || !has(id) || !hex_valid(sha256, 64)) {
    *why = "bad id or hash";
    return false;
  }
  Talk t;
  if (bytes.size() < 32 || lchan::hex(bytes.data() + bytes.size() - 32, 32) != sha256 || !parse_talk(bytes, id, &t, why)) {
    if (why->empty()) *why = "the markers do not match the announced hash";
    return false;
  }
  const std::string tmp = fp + ".tmp";   // not one of ours (the name does not match): a crash leaves nothing list_ours keeps
  {
    std::ofstream f(fs::u8path(tmp), std::ios::binary | std::ios::trunc);
    if (!f) {
      *why = "cannot write";
      return false;
    }
    f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    f.flush();
    if (!f) {
      *why = "disk error";
      std::error_code ec;
      f.close();
      fs::remove(fs::u8path(tmp), ec);
      return false;
    }
  }
  std::error_code ec;
  fs::rename(fs::u8path(tmp), fs::u8path(fp), ec);
  if (ec) {
    *why = "cannot rename";
    fs::remove(fs::u8path(tmp), ec);
    return false;
  }
  if (out) *out = std::move(t);
  evict(id);
  return true;
}
bool Cache::read_talk(const std::string& id, Talk* out) const {
  const std::string fp = talk_path_of(id);
  if (fp.empty() || !has(id)) return false;
  std::vector<uint8_t> b;
  {
    std::ifstream f(fs::u8path(fp), std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n <= 0 || uint64_t(n) > kTalkMax) {
      f.close();
      std::error_code ec;
      fs::remove(fs::u8path(fp), ec);
      return false;
    }
    f.seekg(0);
    b.resize(size_t(n));
    f.read(reinterpret_cast<char*>(b.data()), n);
    if (!f) return false;
  }
  Talk t;
  std::string why;
  if (!parse_talk(b, id, &t, &why)) {
    std::error_code ec;
    fs::remove(fs::u8path(fp), ec);
    return false;
  }
  if (out) *out = std::move(t);
  return true;
}
void Cache::drop_talk(const std::string& id) {
  std::error_code ec;
  if (const std::string p = talk_path_of(id); !p.empty()) fs::remove(fs::u8path(p), ec);
}

// ── [G-SUNUCU-NOKTA] the round points beside the file ──
std::string Cache::points_path_of(const std::string& id) const {
  if (!id_valid(id)) return std::string();
  return (fs::u8path(dir_) / (id + ".b5p")).u8string();
}
std::string Cache::points_part_path_of(const std::string& id) const {
  if (!id_valid(id)) return std::string();
  return (fs::u8path(dir_) / (id + ".b5q")).u8string();
}
bool Cache::has_points(const std::string& id) const {
  const std::string p = points_path_of(id);
  std::error_code ec;
  return !p.empty() && fs::is_regular_file(fs::u8path(p), ec);
}
uint64_t Cache::points_partial_size(const std::string& id) const {
  const std::string p = points_part_path_of(id);
  std::error_code ec;
  if (p.empty()) return 0;
  const auto n = fs::file_size(fs::u8path(p), ec);
  return ec ? 0 : uint64_t(n);
}
bool Cache::append_points(const std::string& id, uint64_t offset, const std::vector<uint8_t>& data, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string pp = points_part_path_of(id);
  if (pp.empty() || !has(id)) {
    *why = "bad id";
    return false;
  }
  if (data.empty() || data.size() > kPartMax || offset + data.size() > points_cap()) {
    *why = "part size";
    return false;
  }
  std::error_code ec;
  if (offset == 0) fs::remove(fs::u8path(pp), ec);
  if (offset != points_partial_size(id)) {
    *why = "offset";
    return false;
  }
  {
    std::ofstream f(fs::u8path(pp), std::ios::binary | std::ios::app);
    if (!f) {
      *why = "cannot write";
      return false;
    }
    f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    f.flush();
    if (!f) {
      *why = "disk error";
      return false;
    }
  }
  evict(id);
  return true;
}
void Cache::drop_points(const std::string& id) {
  std::error_code ec;
  if (const std::string p = points_path_of(id); !p.empty()) fs::remove(fs::u8path(p), ec);
  if (const std::string p = points_part_path_of(id); !p.empty()) fs::remove(fs::u8path(p), ec);
}
bool Cache::finish_points(const std::string& id, const std::string& sha256, Points* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string pp = points_part_path_of(id), fp = points_path_of(id);
  if (pp.empty() || !hex_valid(sha256, 64)) {
    *why = "bad id or hash";
    return false;
  }
  std::vector<uint8_t> b;
  {
    std::ifstream f(fs::u8path(pp), std::ios::binary);
    if (!f) {
      *why = "no partial file";
      return false;
    }
    b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  Points p;
  if (b.size() < 32 || lchan::hex(b.data() + b.size() - 32, 32) != sha256 || !parse_points(b, id, &p, why)) {
    if (why->empty()) *why = "the points do not match the announced hash";
    std::error_code ec;
    fs::remove(fs::u8path(pp), ec);
    return false;
  }
  std::error_code ec;
  fs::rename(fs::u8path(pp), fs::u8path(fp), ec);
  if (ec) {
    *why = "cannot rename";
    fs::remove(fs::u8path(pp), ec);
    return false;
  }
  if (out) *out = std::move(p);
  evict(id);
  return true;
}
bool Cache::read_points(const std::string& id, Points* out, std::vector<uint8_t>* bytes) const {
  const std::string fp = points_path_of(id);
  if (fp.empty() || !has(id)) return false;
  std::vector<uint8_t> b;
  {
    std::ifstream f(fs::u8path(fp), std::ios::binary);
    if (!f) return false;
    b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  Points p;
  std::string why;
  if (b.empty() || b.size() > points_cap() || !parse_points(b, id, &p, &why)) {
    std::error_code ec;
    fs::remove(fs::u8path(fp), ec);
    return false;
  }
  if (out) *out = std::move(p);
  if (bytes) *bytes = std::move(b);
  return true;
}

bool Cache::finish(const std::string& id, const std::string& sha256, FileHead* head, std::string* why) {
  std::string w;
  if (!why) why = &w;
  const std::string pp = part_path_of(id), fp = path_of(id);
  if (pp.empty() || !hex_valid(sha256, 64)) {
    *why = "bad id or hash";
    return false;
  }
  std::vector<uint8_t> b;
  {
    std::ifstream f(fs::u8path(pp), std::ios::binary);
    if (!f) {
      *why = "no partial file";
      return false;
    }
    b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  // the server's announced hash = the trailer's = SHA-256 of the rest (B.4); every check failing removes the partial file
  if (b.size() < kTrailerBytes || lchan::hex(b.data() + b.size() - 32, 32) != sha256 || !check_file(b, id, head, why)) {
    if (why->empty()) *why = "the file does not match the announced hash";
    drop_partial(id);
    return false;
  }
  std::error_code ec;
  fs::rename(fs::u8path(pp), fs::u8path(fp), ec);   // atomic on one volume
  if (ec) {
    *why = "cannot rename";
    drop_partial(id);
    return false;
  }
  evict(id);
  return true;
}

void Cache::touch(const std::string& id) const {
  const std::string p = path_of(id);
  std::error_code ec;
  if (!p.empty()) fs::last_write_time(fs::u8path(p), fs::file_time_type::clock::now(), ec);
}

void Cache::sweep(int64_t now_unix) {
  (void)now_unix;
  const auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24);
  for (const Entry& e : list_ours(dir_)) {
    if (e.part && e.mtime < cutoff) {
      std::error_code ec;
      fs::remove(e.path, ec);
    }
  }
  evict(std::string());
}

}  // namespace blt2::app::srep
