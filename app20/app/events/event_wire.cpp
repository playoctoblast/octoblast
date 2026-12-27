// app20/app/events/event_wire.cpp -- see event_wire.h ([EVT-SRV], docs/v35/EVT-SRV.md §3).
#include "app/events/event_wire.h"

#include "app/json.h"
#include "app/utf8.h"

namespace blt2::app::evt {

using json::Value;

namespace {

// The server's is_dropped / is_space (net/blt2-net/src/event_store.rs), code point for code point.
bool dropped(char32_t u) {
  return u < 0x20 || (u >= 0x7F && u <= 0x9F) || u == 0xAD || u == 0x061C || u == 0x180E || (u >= 0x200B && u <= 0x200F) ||
         (u >= 0x2028 && u <= 0x202E) || (u >= 0x2060 && u <= 0x206F) || u == 0xFEFF || (u >= 0xFFF9 && u <= 0xFFFB) ||
         (u >= 0xE0000 && u <= 0xE007F);
}
bool space(char32_t u) {
  return u == 0x20 || u == 0xA0 || u == 0x1680 || (u >= 0x2000 && u <= 0x200A) || u == 0x202F || u == 0x205F || u == 0x3000;
}

std::string clean_with(const std::string& raw, size_t max, bool name) {
  const std::u32string in = utf8::decode(raw);
  std::u32string out;
  bool started = false;
  for (char32_t c : in) {
    if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) c = 0xFFFD;   // never valid UTF-8 (a server string cannot hold it)
    if (dropped(c)) continue;
    if (!started) {
      if (space(c) || (name && c == U'[')) continue;
      started = true;
    }
    if (out.size() == max) break;
    out.push_back(c);
  }
  while (!out.empty() && space(out.back())) out.pop_back();
  return utf8::encode(out);
}

bool hex_ok(const std::string& s, size_t n) {
  if (s.size() != n) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

bool int_in(const Value* v, int64_t lo, int64_t hi, int64_t* out) {
  if (!v || !v->is_int()) return false;   // a fraction, an exponent, a string or a number beyond int64 is refused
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

std::string tagged(const char* variant, Value body) {
  Value v = Value::object();
  v.set(variant, std::move(body));
  return json::dump(v);
}

constexpr int64_t kTimeMax = int64_t(1) << 40;   // far beyond any calendar date, far below int64

// a string field, cleaned again; `max` 0 = a name (clean_name); `need` = must not be empty after cleaning
bool read_text(const Value& b, const char* key, size_t max, bool need, std::string* out) {
  const Value* v = b.find(key);
  if (!v || !v->is_string()) return false;
  *out = max == 0 ? clean_name(v->as_string()) : clean_text(v->as_string(), max);
  return !need || !out->empty();
}

bool read_event(const Value* e, Event* out, std::string* why) {
  int64_t start = 0, created = 0, rev = 0;
  if (!e || !e->is_object()) {
    *why = "event";
    return false;
  }
  const Value* id = e->find("id");
  if (!id || !id->is_string() || !id_valid(id->as_string())) {
    *why = "event id";
    return false;
  }
  Event x;
  x.id = id->as_string();
  if (!read_text(*e, "title", kTitleMax, true, &x.title) || !read_text(*e, "room", kRoomMax, false, &x.room) ||
      !read_text(*e, "text", kTextMax, false, &x.text) || !read_text(*e, "creator", 0, true, &x.creator)) {
    *why = "event text";
    return false;
  }
  if (!int_in(e->find("start_unix"), 0, kTimeMax, &start) || !int_in(e->find("created_unix"), 0, kTimeMax, &created) ||
      !int_in(e->find("rev"), 1, 0xFFFFFFFFll, &rev)) {
    *why = "event numbers";
    return false;
  }
  x.start_unix = start;
  x.created_unix = created;
  x.rev = uint32_t(rev);
  const Value* as = e->find("answers");
  if (!as || !as->is_array() || as->items().size() > kAnswersMax) {
    *why = "answers";
    return false;
  }
  for (const Value& a : as->items()) {
    AnswerEntry y;
    const Value* ans = a.is_object() ? a.find("answer") : nullptr;
    if (!a.is_object() || !read_text(a, "name", 0, true, &y.name) || !ans || !ans->is_string() ||
        (ans->as_string() != "yes" && ans->as_string() != "no" && ans->as_string() != "maybe")) {
      *why = "an answer";
      return false;
    }
    y.yes = ans->as_string() == "yes";
    y.maybe = ans->as_string() == "maybe";
    if (const Value* me = a.find("me")) {
      if (!me->is_bool()) {
        *why = "me";
        return false;
      }
      y.me = me->as_bool();
    }
    x.answers.push_back(std::move(y));
  }
  *out = std::move(x);
  return true;
}

Value draft_body(const Draft& d, const std::string* id, const std::string* token) {
  Value b = Value::object();
  if (id) b.set("id", *id);
  if (token) b.set("token", *token);
  b.set("title", clean_text(d.title, kTitleMax));
  b.set("start_unix", d.start_unix);
  b.set("room", clean_text(d.room, kRoomMax));
  b.set("text", clean_text(d.text, kTextMax));
  b.set("name", clean_name(d.name));
  return b;
}

bool draft_ok(const Draft& d) {
  return !clean_text(d.title, kTitleMax).empty() && !clean_name(d.name).empty() && d.start_unix >= 0 && d.start_unix <= kTimeMax;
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

std::string clean_text(const std::string& raw, size_t max) { return clean_with(raw, max, false); }
std::string clean_name(const std::string& raw) { return clean_with(raw, kNameMax, true); }
bool id_valid(const std::string& id) { return hex_ok(id, 16); }
bool secret_valid(const std::string& s) { return hex_ok(s, 32); }
std::string secret_from_bytes(const uint8_t bytes[16]) {
  static const char* hex = "0123456789abcdef";
  std::string s;
  for (int i = 0; i < 16; ++i) {
    s.push_back(hex[bytes[i] >> 4]);
    s.push_back(hex[bytes[i] & 15]);
  }
  return s;
}
bool start_ok(int64_t start_unix, int64_t server_now) {
  return start_unix + kPastSlackSecs >= server_now && start_unix <= server_now + kAheadSecs;
}

int Event::yes_count() const {
  int n = 0;
  for (const AnswerEntry& a : answers) n += a.yes ? 1 : 0;
  return n;
}
int Event::maybe_count() const {
  int n = 0;
  for (const AnswerEntry& a : answers) n += a.maybe ? 1 : 0;
  return n;
}
int Event::no_count() const { return int(answers.size()) - yes_count() - maybe_count(); }

std::string list_request(uint32_t page, const std::string& key, bool maybe) {
  if (!key.empty() && !secret_valid(key)) return "";
  Value b = Value::object();
  b.set("page", int64_t(page));
  if (!key.empty()) b.set("key", key);
  if (maybe) b.set("maybe", true);
  return tagged("ListEvents", std::move(b));
}

std::string create_request(const Draft& d) {
  if (!draft_ok(d)) return "";
  return tagged("CreateEvent", draft_body(d, nullptr, nullptr));
}

std::string edit_request(const std::string& id, const std::string& token, const Draft& d) {
  if (!id_valid(id) || !secret_valid(token) || !draft_ok(d)) return "";
  return tagged("EditEvent", draft_body(d, &id, &token));
}

std::string delete_request(const std::string& id, const std::string& token) {
  if (!id_valid(id) || !secret_valid(token)) return "";
  Value b = Value::object();
  b.set("id", id);
  b.set("token", token);
  return tagged("DeleteEvent", std::move(b));
}

std::string answer_request(const std::string& id, const std::string& key, const std::string& name, Answer a, bool maybe) {
  const std::string n = clean_name(name);
  if (!id_valid(id) || !secret_valid(key) || n.empty() || (a == Answer::Maybe && !maybe)) return "";
  Value b = Value::object();
  b.set("id", id);
  b.set("key", key);
  b.set("name", n);
  b.set("answer", a == Answer::Yes ? "yes" : a == Answer::No ? "no" : a == Answer::Maybe ? "maybe" : "none");
  if (maybe) b.set("maybe", true);
  return tagged("AnswerEvent", std::move(b));
}

const char* code_of(Err e) {
  switch (e) {
    case Err::Off: return "EVENT_OFF";
    case Err::Bad: return "EVENT_BAD";
    case Err::Time: return "EVENT_TIME";
    case Err::NotFound: return "EVENT_NOT_FOUND";
    case Err::Denied: return "EVENT_DENIED";
    case Err::Full: return "EVENT_FULL";
    case Err::AnswersFull: return "EVENT_ANSWERS_FULL";
    case Err::Limit: return "EVENT_LIMIT";
    case Err::Busy: return "EVENT_BUSY";
    case Err::None:
    case Err::Other: break;
  }
  return "";
}

Err class_of(const std::string& code) {
  for (Err e : {Err::Off, Err::Bad, Err::Time, Err::NotFound, Err::Denied, Err::Full, Err::AnswersFull, Err::Limit, Err::Busy})
    if (code == code_of(e)) return e;
  return Err::Other;
}

Err error_class(const std::string& line) {
  Value v;
  if (line.size() > 64 * 1024 || !json::parse(line, v)) return Err::Other;
  const Value* b = body_of(v, "Error");
  if (!b) return Err::None;
  const Value* c = b->find("code");
  if (!c || !c->is_string()) return Err::Other;   // "Gecersiz istek." (an older or LAN server) and other refusals
  return class_of(c->as_string());
}

Err parse_list(const std::string& line, uint32_t want_page, List* out, std::string* why) {
  Value v;
  const Err e = parse_line(line, &v, why);
  if (e != Err::None) return e;
  const Value* b = body_of(v, "EventList");
  if (!b) {
    *why = "not an EventList";
    return Err::Bad;
  }
  int64_t page = 0, total = 0, now = 0;
  const Value* items = b->find("items");
  const Value* more = b->find("more");
  if (!int_in(b->find("page"), 0, 0xFFFFFFFFll, &page) || uint32_t(page) != want_page || !int_in(b->find("total"), 0, kEventsBound, &total) ||
      !int_in(b->find("now_unix"), 0, kTimeMax, &now) || !more || !more->is_bool() || !items || !items->is_array() ||
      items->items().size() > kPageItems) {
    *why = "list fields";
    return Err::Bad;
  }
  List l;
  l.page = uint32_t(page);
  l.total = uint32_t(total);
  l.more = more->as_bool();
  l.now_unix = now;
  if (const Value* mv = b->find("maybe")) {   // EVT-BELKI: only ever `true` on the wire; anything else is a broken line
    if (!mv->is_bool()) {
      *why = "maybe";
      return Err::Bad;
    }
    l.maybe = mv->as_bool();
  }
  for (const Value& it : items->items()) {
    Event x;
    if (!read_event(&it, &x, why)) return Err::Bad;
    l.items.push_back(std::move(x));
  }
  *out = std::move(l);
  return Err::None;
}

Err parse_saved(const std::string& line, Event* out, std::string* token, std::string* why) {
  Value v;
  const Err e = parse_line(line, &v, why);
  if (e != Err::None) return e;
  const Value* b = body_of(v, "EventSaved");
  if (!b) {
    *why = "not an EventSaved";
    return Err::Bad;
  }
  Event x;
  if (!read_event(b->find("event"), &x, why)) return Err::Bad;
  std::string t;
  if (const Value* tv = b->find("token")) {
    if (!tv->is_string() || !secret_valid(tv->as_string())) {
      *why = "token";
      return Err::Bad;
    }
    t = tv->as_string();
  }
  *out = std::move(x);
  if (token) *token = t;
  return Err::None;
}

Err parse_deleted(const std::string& line, const std::string& want_id, std::string* why) {
  Value v;
  const Err e = parse_line(line, &v, why);
  if (e != Err::None) return e;
  const Value* b = body_of(v, "EventDeleted");
  const Value* id = b ? b->find("id") : nullptr;
  if (!id || !id->is_string() || id->as_string() != want_id) {
    *why = "not this EventDeleted";
    return Err::Bad;
  }
  return Err::None;
}

}  // namespace blt2::app::evt
