// app20/app/json.cpp -- see json.h.
#include "app/json.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace blt2::app::json {

namespace {

const Value kNull;
const std::string kEmpty;

constexpr size_t kMaxText = 1u << 20;
constexpr int kMaxDepth = 64;
// [SEC-4 SEC1-16] Value::set looks a key up linearly, so one object of n members costs n^2: a 1 MiB lobby reply of
// tiny members was a CPU burn. Members of one object and items of one array are capped, and so is the document.
constexpr size_t kMaxMembers = 4096;
constexpr size_t kMaxValues = 1u << 18;

struct Reader {
  const std::string& s;
  size_t i = 0;
  std::string err;

  explicit Reader(const std::string& text) : s(text) {}

  bool fail(const char* what) {
    if (err.empty()) err = std::string(what) + " at offset " + std::to_string(i);
    return false;
  }
  void ws() {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
  }
  bool lit(const char* word) {
    const size_t n = std::strlen(word);
    if (s.compare(i, n, word) != 0) return false;
    i += n;
    return true;
  }

  static void put_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  bool hex4(uint32_t& v) {
    if (i + 4 > s.size()) return fail("short \\u escape");
    v = 0;
    for (int k = 0; k < 4; ++k) {
      const char c = s[i++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
      else return fail("bad \\u escape");
    }
    return true;
  }

  bool string(std::string& out) {
    if (i >= s.size() || s[i] != '"') return fail("expected string");
    ++i;
    out.clear();
    while (i < s.size()) {
      const char c = s[i++];
      if (c == '"') return true;
      if (static_cast<unsigned char>(c) < 0x20) return fail("control character in string");
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (i >= s.size()) break;
      const char e = s[i++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          uint32_t cp = 0;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00) {   // surrogate pair
            uint32_t lo = 0;
            if (!(i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u')) return fail("lone surrogate");
            i += 2;
            if (!hex4(lo)) return false;
            if (lo < 0xDC00 || lo > 0xDFFF) return fail("bad surrogate pair");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            return fail("lone surrogate");
          }
          put_utf8(out, cp);
          break;
        }
        default: return fail("bad escape");
      }
    }
    return fail("unterminated string");
  }

  bool number(Value& out) {
    const size_t start = i;
    bool frac = false;
    if (i < s.size() && s[i] == '-') ++i;
    if (i >= s.size() || !(s[i] >= '0' && s[i] <= '9')) return fail("bad number");
    if (s[i] == '0') {
      ++i;
    } else {
      while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    }
    if (i < s.size() && s[i] == '.') {
      frac = true;
      ++i;
      if (i >= s.size() || !(s[i] >= '0' && s[i] <= '9')) return fail("bad fraction");
      while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
      frac = true;
      ++i;
      if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
      if (i >= s.size() || !(s[i] >= '0' && s[i] <= '9')) return fail("bad exponent");
      while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    }
    const std::string text = s.substr(start, i - start);
    if (!frac) {
      errno = 0;
      char* end = nullptr;
      const long long v = std::strtoll(text.c_str(), &end, 10);
      if (errno == 0 && end != nullptr && *end == '\0') {
        out = Value(static_cast<int64_t>(v));
        return true;
      }
    }
    out = Value(std::strtod(text.c_str(), nullptr));
    return true;
  }

  size_t values = 0;

  bool value(Value& out, int depth) {
    if (depth > kMaxDepth) return fail("nesting too deep");
    if (++values > kMaxValues) return fail("too many values");
    ws();
    if (i >= s.size()) return fail("unexpected end");
    const char c = s[i];
    if (c == '{') {
      ++i;
      out = Value::object();
      ws();
      if (i < s.size() && s[i] == '}') {
        ++i;
        return true;
      }
      for (size_t members = 0;; ++members) {
        if (members >= kMaxMembers) return fail("too many members");
        ws();
        std::string key;
        if (!string(key)) return false;
        ws();
        if (i >= s.size() || s[i] != ':') return fail("expected ':'");
        ++i;
        Value v;
        if (!value(v, depth + 1)) return false;
        out.set(key, std::move(v));
        ws();
        if (i < s.size() && s[i] == ',') {
          ++i;
          continue;
        }
        if (i < s.size() && s[i] == '}') {
          ++i;
          return true;
        }
        return fail("expected ',' or '}'");
      }
    }
    if (c == '[') {
      ++i;
      out = Value::array();
      ws();
      if (i < s.size() && s[i] == ']') {
        ++i;
        return true;
      }
      for (size_t items = 0;; ++items) {
        if (items >= kMaxMembers) return fail("too many items");
        Value v;
        if (!value(v, depth + 1)) return false;
        out.push(std::move(v));
        ws();
        if (i < s.size() && s[i] == ',') {
          ++i;
          continue;
        }
        if (i < s.size() && s[i] == ']') {
          ++i;
          return true;
        }
        return fail("expected ',' or ']'");
      }
    }
    if (c == '"') {
      std::string str;
      if (!string(str)) return false;
      out = Value(std::move(str));
      return true;
    }
    if (lit("true")) {
      out = Value(true);
      return true;
    }
    if (lit("false")) {
      out = Value(false);
      return true;
    }
    if (lit("null")) {
      out = Value();
      return true;
    }
    return number(out);
  }
};

void dump_number(std::string& out, double d) {
  if (!std::isfinite(d)) {
    out += "null";   // serde_json writes non-finite floats as null
    return;
  }
  char buf[40];
  for (int prec = 1; prec <= 17; ++prec) {   // shortest text that reads back to the same double
    std::snprintf(buf, sizeof buf, "%.*g", prec, d);
    if (std::strtod(buf, nullptr) == d) break;
  }
  std::string t = buf;
  if (t.find_first_of(".eEn") == std::string::npos) t += ".0";
  out += t;
}

void dump_to(std::string& out, const Value& v, bool pretty, int indent) {
  auto nl = [&](int level) {
    if (!pretty) return;
    out.push_back('\n');
    out.append(static_cast<size_t>(level) * 2, ' ');
  };
  switch (v.type()) {
    case Value::Type::Null: out += "null"; break;
    case Value::Type::Bool: out += v.as_bool() ? "true" : "false"; break;
    case Value::Type::Int: out += std::to_string(v.as_int()); break;
    case Value::Type::Double: dump_number(out, v.as_double()); break;
    case Value::Type::String: out += quote(v.as_string()); break;
    case Value::Type::Array: {
      if (v.items().empty()) {
        out += "[]";
        break;
      }
      out.push_back('[');
      bool first = true;
      for (const auto& x : v.items()) {
        if (!first) out.push_back(',');
        first = false;
        nl(indent + 1);
        dump_to(out, x, pretty, indent + 1);
      }
      nl(indent);
      out.push_back(']');
      break;
    }
    case Value::Type::Object: {
      if (v.members().empty()) {
        out += "{}";
        break;
      }
      out.push_back('{');
      bool first = true;
      for (const auto& kv : v.members()) {
        if (!first) out.push_back(',');
        first = false;
        nl(indent + 1);
        out += quote(kv.first);
        out += pretty ? ": " : ":";
        dump_to(out, kv.second, pretty, indent + 1);
      }
      nl(indent);
      out.push_back('}');
      break;
    }
  }
}

}  // namespace

int64_t Value::as_int(int64_t def) const {
  if (type_ == Type::Int) return i_;
  // [SEC-4 lead 8] a double outside int64 (or NaN) is undefined behaviour to convert: it gives the default instead
  if (type_ == Type::Double) return (d_ >= -9.2e18 && d_ <= 9.2e18) ? static_cast<int64_t>(d_) : def;
  return def;
}

double Value::as_double(double def) const {
  if (type_ == Type::Double) return d_;
  if (type_ == Type::Int) return static_cast<double>(i_);
  return def;
}

const std::string& Value::as_string() const { return type_ == Type::String ? s_ : kEmpty; }

void Value::push(Value v) {
  if (type_ != Type::Array) {
    *this = array();
  }
  a_.push_back(std::move(v));
}

const Value* Value::find(const std::string& key) const {
  if (type_ != Type::Object) return nullptr;
  for (const auto& kv : o_) {
    if (kv.first == key) return &kv.second;
  }
  return nullptr;
}

Value* Value::find(const std::string& key) {
  if (type_ != Type::Object) return nullptr;
  for (auto& kv : o_) {
    if (kv.first == key) return &kv.second;
  }
  return nullptr;
}

const Value& Value::operator[](const std::string& key) const {
  const Value* v = find(key);
  return v ? *v : kNull;
}

Value& Value::set(const std::string& key, Value v) {
  if (type_ != Type::Object) *this = object();
  if (Value* existing = find(key)) {
    *existing = std::move(v);
    return *existing;
  }
  o_.emplace_back(key, std::move(v));
  return o_.back().second;
}

bool Value::erase(const std::string& key) {
  for (auto it = o_.begin(); it != o_.end(); ++it) {
    if (it->first == key) {
      o_.erase(it);
      return true;
    }
  }
  return false;
}

bool parse(const std::string& text, Value& out, std::string* err) {
  if (text.size() > kMaxText) {
    if (err) *err = "document too large";
    return false;
  }
  Reader r(text);
  Value v;
  if (!r.value(v, 0)) {
    if (err) *err = r.err;
    return false;
  }
  r.ws();
  if (r.i != text.size()) {
    if (err) *err = "trailing characters at offset " + std::to_string(r.i);
    return false;
  }
  out = std::move(v);
  return true;
}

std::string dump(const Value& v) {
  std::string out;
  dump_to(out, v, false, 0);
  return out;
}

std::string dump_pretty(const Value& v) {
  std::string out;
  dump_to(out, v, true, 0);
  return out;
}

std::string quote(const std::string& s) {
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (char ch : s) {
    const unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          out += "\\u00";
          out.push_back(hex[c >> 4]);
          out.push_back(hex[c & 15]);
        } else {
          out.push_back(ch);
        }
    }
  }
  out.push_back('"');
  return out;
}

}  // namespace blt2::app::json
