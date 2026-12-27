// app20/app/json.h -- a small JSON value, reader and writer for app/ (owner: track C).
//
// Enough for the lobby wire (serde_json shapes), launcher_settings.json, the discovery V2 reply,
// blt2-input/1 and the automation event lines. std only, no third-party code.
//  * Objects keep their key order (a vector of pairs), so a document read and written again keeps
//    its layout and the writer can emit serde's field order.
//  * Strings are escaped exactly like serde_json: '"', '\\', \b \f \n \r \t and other control
//    characters as \u00XX; everything else (non-ASCII UTF-8 included, and '/') is written raw.
//  * Numbers: integers are kept exactly (int64); anything with a fraction or exponent is a double.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace blt2::app::json {

class Value {
 public:
  enum class Type : uint8_t { Null, Bool, Int, Double, String, Array, Object };

  Value() = default;
  Value(std::nullptr_t) {}
  Value(bool b) : type_(Type::Bool), b_(b) {}
  Value(int i) : type_(Type::Int), i_(i) {}
  Value(int64_t i) : type_(Type::Int), i_(i) {}
  Value(uint32_t i) : type_(Type::Int), i_(i) {}
  Value(double d) : type_(Type::Double), d_(d) {}
  Value(const char* s) : type_(Type::String), s_(s) {}
  Value(std::string s) : type_(Type::String), s_(std::move(s)) {}

  static Value array() {
    Value v;
    v.type_ = Type::Array;
    return v;
  }
  static Value object() {
    Value v;
    v.type_ = Type::Object;
    return v;
  }

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }
  bool is_bool() const { return type_ == Type::Bool; }
  bool is_int() const { return type_ == Type::Int; }
  bool is_number() const { return type_ == Type::Int || type_ == Type::Double; }
  bool is_string() const { return type_ == Type::String; }
  bool is_array() const { return type_ == Type::Array; }
  bool is_object() const { return type_ == Type::Object; }

  bool as_bool(bool def = false) const { return type_ == Type::Bool ? b_ : def; }
  int64_t as_int(int64_t def = 0) const;
  double as_double(double def = 0) const;
  const std::string& as_string() const;   // "" unless a string
  std::string str_or(const std::string& def) const { return is_string() ? s_ : def; }

  // arrays
  const std::vector<Value>& items() const { return a_; }
  std::vector<Value>& items() { return a_; }
  void push(Value v);
  size_t size() const { return type_ == Type::Array ? a_.size() : (type_ == Type::Object ? o_.size() : 0); }

  // objects (order kept; set() replaces an existing key in place)
  const std::vector<std::pair<std::string, Value>>& members() const { return o_; }
  const Value* find(const std::string& key) const;
  Value* find(const std::string& key);
  bool has(const std::string& key) const { return find(key) != nullptr; }
  const Value& operator[](const std::string& key) const;   // null value when missing
  Value& set(const std::string& key, Value v);
  bool erase(const std::string& key);

 private:
  Type type_ = Type::Null;
  bool b_ = false;
  int64_t i_ = 0;
  double d_ = 0;
  std::string s_;
  std::vector<Value> a_;
  std::vector<std::pair<std::string, Value>> o_;
};

// Parses one JSON text (surrounding whitespace allowed). false + err on any syntax error, trailing
// garbage, nesting deeper than 64 or a document larger than 1 MiB.
bool parse(const std::string& text, Value& out, std::string* err = nullptr);

// Compact text (serde_json::to_string), or pretty with 2-space indent (to_string_pretty).
std::string dump(const Value& v);
std::string dump_pretty(const Value& v);

// The serde_json string escape of `s`, with the surrounding quotes.
std::string quote(const std::string& s);

}  // namespace blt2::app::json
