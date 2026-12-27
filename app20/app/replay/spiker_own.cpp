// app20/app/replay/spiker_own.cpp -- see spiker_own.h ([3.7 Z-ANAHTAR]).
#include "app/replay/spiker_own.h"

#include <algorithm>
#include <set>

namespace blt2::replay::spiker {

namespace json = app::json;

namespace {

constexpr int kFactSeatAndNumber = 19, kFactAlive = 8, kKnownKinds = 17;
constexpr int kFactsKnown[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19};

int fact_seat(int code, int value) {   // the seat a fact names, -1 = none
  switch (code) {
    case 3: case 4: case 7: case 10: case 13: case 14: case 18: return value;
    case kFactSeatAndNumber: return value / 100;
    default: return -1;
  }
}

void put(std::string* t, const char* what, const std::string& with) {   // every `what` of the text (what was put in is not looked at again)
  const std::string w = what;
  for (size_t i = 0; (i = t->find(w, i)) != std::string::npos; i += with.size()) t->replace(i, w.size(), with);
}

std::string join(const std::vector<std::string>& v, const char* by) {
  std::string s;
  for (const std::string& x : v) {
    if (x.empty()) continue;
    if (!s.empty()) s += by;
    s += x;
  }
  return s;
}

bool dropped(uint32_t u) {   // event_store::is_dropped
  return u < 0x20 || (u >= 0x7F && u <= 0x9F) || u == 0xAD || u == 0x061C || u == 0x180E || u == 0xFEFF || (u >= 0x200B && u <= 0x200F) ||
         (u >= 0x2028 && u <= 0x202E) || (u >= 0x2060 && u <= 0x206F) || (u >= 0xFFF9 && u <= 0xFFFB) || (u >= 0xE0000 && u <= 0xE007F);
}

std::string clean(const std::string& s) {   // bytes that are no UTF-8 go too: the request must be good JSON
  std::string o;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = (unsigned char)s[i];
    const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
    uint32_t u = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
    bool good = n > 0 && i + n <= s.size();
    for (size_t k = 1; good && k < n; ++k) {
      good = ((unsigned char)s[i + k] & 0xC0) == 0x80;
      u = (u << 6) | ((unsigned char)s[i + k] & 0x3F);
    }
    if (good && ((n == 3 && u < 0x800) || (n == 4 && (u < 0x10000 || u > 0x10FFFF)) || (u >= 0xD800 && u <= 0xDFFF))) good = false;
    if (!good) {
      ++i;
      continue;
    }
    if (!dropped(u)) o.append(s, i, n);
    i += n;
  }
  return o;
}

std::string code_of(int seat, const Moment& m, const Names& names) {   // as the prompt writes a seat in this moment
  const bool cpu = ((m.c >> seat) & 1u) != 0 || names.count(seat) == 0;
  return (cpu ? "B" : "P") + std::to_string(seat + 1);
}

std::map<std::string, int> speakers(const Moment& m, const Names& names) {   // every seat the scene's line shows
  std::set<int> s;
  for (const auto& h : m.h) {
    if (h.first >= 0 && h.first < kNobody) s.insert(h.first);
    s.insert(h.second);
  }
  if (m.x >= 0) s.insert(m.x);
  for (const auto& f : m.f)
    if (const int q = fact_seat(f.first, f.second); q >= 0) s.insert(q);
  std::map<std::string, int> o;
  for (int q : s) o[code_of(q, m, names)] = q;
  return o;
}

bool has_style(const json::Value& list, const std::string& style) {
  return std::any_of(list.items().begin(), list.items().end(), [&](const json::Value& x) { return x.str_or("") == style; });
}

}  // namespace

bool read_istem(const std::string& text, Istem* out) {
  Istem is;
  if (!json::parse(text, is.v, nullptr) || !is.v.is_object() || is.v["format"].str_or("") != "blt2-spiker-istem 2") return false;
  for (const char* k : {"model", "effort", "system", "players_head", "scenes_head", "hit_other", "hit_self", "hit_nobody", "exit"})
    if (is.v[k].str_or("").empty()) return false;
  if (!is.v["styles"].is_object() || !is.v["speaker_styles"].is_array() || !is.v["schema"].is_object() || !is.v["facts"].is_object() || !is.v["words"].is_object()) return false;
  for (const auto& s : is.v["styles"].members()) is.styles.push_back(s.first);
  if (is.styles.empty() || is.v["kinds"].size() != size_t(kKnownKinds) || is.v["facts"].size() != std::size(kFactsKnown)) return false;
  for (int c : kFactsKnown)
    if (!is.v["facts"][std::to_string(c)].is_string()) return false;
  if (is.v["max_tokens"][is.v["effort"].as_string()].as_int(0) < 1024) return false;
  *out = std::move(is);
  return true;
}

Names clean_names(const Names& names) {
  Names o;
  for (const auto& n : names)
    if (std::string c = clean(n.second); n.first >= 0 && n.first < kMaxPlayers && !c.empty()) o[n.first] = std::move(c);
  return o;
}

std::string user_text(const Istem& is, const std::string& style, const Names& names, const std::vector<Moment>& m) {
  std::set<int> comp;
  const auto who = [&](int seat, const Moment& x) {
    const std::string c = code_of(seat, x, names);
    if (c[0] == 'B') comp.insert(seat);
    return c;
  };
  const auto fact = [&](const std::pair<int, int>& f, const Moment& x) {
    const std::string code = std::to_string(f.first);
    std::string t = is.v["facts"][code].str_or("");
    if (const json::Value* w = is.v["words"].find(code)) put(&t, "{w}", f.second >= 0 && size_t(f.second) < w->size() ? w->items()[size_t(f.second)].str_or("") : "");
    const int seat = fact_seat(f.first, f.second);
    put(&t, "{d}", std::to_string(x.h.size()));
    put(&t, "{n}", std::to_string(f.first == kFactSeatAndNumber ? f.second % 100 : f.second));
    put(&t, "{p}", seat < 0 ? std::string() : who(seat, x));
    return t;
  };
  const bool games = std::any_of(m.begin(), m.end(), [](const Moment& x) { return x.g > 1; });
  std::vector<std::string> scenes;
  for (const Moment& x : m) {
    std::vector<std::string> did, count, facts, kinds;
    for (const auto& h : x.h) {
      std::string t = is.v[h.first == kNobody ? "hit_nobody" : h.first == h.second ? "hit_self" : "hit_other"].str_or("");
      put(&t, "{a}", h.first < kNobody ? who(h.first, x) : std::string());
      put(&t, "{b}", who(h.second, x));
      did.push_back(std::move(t));
    }
    if (x.x >= 0) {
      std::string t = is.v["exit"].str_or("");
      put(&t, "{b}", who(x.x, x));
      did.push_back(std::move(t));
    }
    for (const auto& f : x.f)
      if (f.first == kFactAlive) count.push_back(fact(f, x));
      else if (is.v["facts"].has(std::to_string(f.first))) facts.push_back(fact(f, x));
    for (int k : x.k)
      if (k >= 0 && size_t(k) < is.v["kinds"].size()) kinds.push_back(is.v["kinds"].items()[size_t(k)].str_or(""));
    const std::string when = (games ? "Oyun " + std::to_string(x.g) + ", " : std::string()) + "Tur " + std::to_string(x.r) + ", " + std::to_string(x.s) + ". saniye";
    scenes.push_back(join({x.key(), when, join(kinds, " + "), join(did, ", "), join(count, "; "), join(facts, "; ")}, " | "));
  }
  std::string t = "ÜSLUP: " + is.v["styles"][style].str_or("") + "\n\n" + is.v["players_head"].as_string();
  for (const auto& n : names) {
    std::string q;
    for (char c : n.second) {
      if (c == '\\' || c == '"') q += '\\';
      q += c;
    }
    t += "\nP" + std::to_string(n.first + 1) + " = \"" + q + "\"";
  }
  for (int s : comp) t += "\nB" + std::to_string(s + 1) + " = bilgisayar";
  t += "\n\n" + is.v["scenes_head"].as_string();
  for (const std::string& s : scenes) t += "\n" + s;
  return t;
}

std::string request_body(const Istem& is, const std::string& text) {
  json::Value msg = json::Value::object(), msgs = json::Value::array(), form = json::Value::object(), conf = json::Value::object(), b = json::Value::object();
  msg.set("role", "user");
  msg.set("content", text);
  msgs.push(std::move(msg));
  form.set("type", "json_schema");
  form.set("schema", is.v["schema"]);
  conf.set("effort", is.v["effort"]);
  conf.set("format", std::move(form));
  b.set("model", is.v["model"]);
  b.set("max_tokens", is.v["max_tokens"][is.v["effort"].as_string()]);
  b.set("system", is.v["system"]);
  b.set("messages", std::move(msgs));
  b.set("output_config", std::move(conf));
  return json::dump(b);
}

Reading read_message(const Istem& is, const std::string& style, const Names& names, const std::vector<Moment>& m, const std::string& body) {
  Reading r;
  json::Value v, in;
  if (!json::parse(body, v, nullptr) || !v.is_object()) return r.why = "no_json", r;
  const std::string stop = v["stop_reason"].str_or("");
  if (stop != "end_turn") return r.why = stop == "refusal" ? "refusal" : "half", r;
  std::string text;
  for (const json::Value& c : v["content"].items())
    if (c["type"].str_or("") == "text") text = c["text"].str_or("");
  if (!json::parse(text, in, nullptr)) return r.why = "no_json", r;
  std::map<std::string, const json::Value*> first;
  for (const json::Value& l : in["lines"].items())
    if (l.is_object() && l["k"].is_string()) first.emplace(l["k"].as_string(), &l);
  std::vector<std::string> said;
  for (const auto& n : names) said.push_back(n.second);
  const bool speaks = has_style(is.v["speaker_styles"], style);
  for (const Moment& x : m) {
    const auto it = first.find(x.key());
    if (it == first.end()) continue;
    const json::Value &l = *it->second, &tr = l["tr"], &en = l["en"];
    if (!tr.is_string() || !en.is_string() || !text_ok(tr.as_string(), said) || !text_ok(en.as_string(), said)) continue;
    Line o{it->first, tr.as_string(), en.as_string()};
    if (speaks && l["s"].is_string()) {
      const auto of = speakers(x, names);
      if (const auto s = of.find(l["s"].as_string()); s != of.end()) o.s = s->second;
    }
    r.lines.push_back(std::move(o));
  }
  if (r.lines.empty()) r.why = "no_lines";
  return r;
}

}  // namespace blt2::replay::spiker
