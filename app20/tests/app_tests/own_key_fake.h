// [3.7 Z-ANAHTAR] a fake system for the player's own Claude key (test_z_anahtar.cpp, test_z_film.cpp): the store is a string, the HTTPS a list of answers.
#pragma once

#include <atomic>
#include <chrono>
#include <deque>
#include <string>
#include <thread>
#include <vector>

#include "app/json.h"
#include "app/own_key.h"
#include "test_util.h"

namespace blt2::test::own_key {

using namespace blt2::app;
namespace sp = blt2::replay::spiker;

inline std::string repo() {
  const std::string here = __FILE__;
  return here.substr(0, here.rfind("app20/tests/"));
}
inline std::string istem_text() { return test::read_file(repo() + "net/spiker/istem.json"); }
inline const std::string kKey = "sk-ant-" "test-INVENTED-0123456789-Zq7W";

struct FakeSystem final : OwnKeyHost {
  std::string kept, clip, asked_scope;
  bool locked = false, no_store = false;
  std::deque<OwnKeyReply> answers;      // the last one stays
  std::vector<OwnKeyAsk> asks;
  std::vector<std::string> keys;
  std::atomic<int> in_call{0};
  bool hang = false;
  Kept load(const std::string& scope, std::string* key) override {
    asked_scope = scope;
    if (locked) return Kept::Locked;
    if (kept.empty()) return Kept::None;
    *key = kept;
    return Kept::Here;
  }
  bool save(const std::string&, const std::string& key) override {
    if (no_store) return false;
    kept = key, locked = false;
    return true;
  }
  bool erase(const std::string&) override { return kept.clear(), locked = false, true; }
  std::string clipboard() override { return clip; }
  std::string istem() override { return istem_text(); }
  OwnKeyReply call(const OwnKeyAsk& a, const std::string& key, const std::atomic<bool>& cancel) override {
    asks.push_back(a), keys.push_back(key);
    ++in_call;
    while (hang && !cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (cancel.load()) return {OwnKeyReply::Kind::Cancelled, 0, {}, {}, {}};
    OwnKeyReply r = answers.front();
    if (answers.size() > 1) answers.pop_front();
    return r;
  }
  size_t posts() const {
    size_t n = 0;
    for (const auto& a : asks) n += a.method == "POST";
    return n;
  }
};
inline OwnKeyReply http(int status, const std::string& body = "{}", const std::string& after = "", const std::string& retry = "") { return {OwnKeyReply::Kind::Http, status, body, after, retry}; }
inline OwnKeyReply kind(OwnKeyReply::Kind k) { return {k, 0, {}, {}, {}}; }
inline std::string good_answer(const std::vector<sp::Moment>& m) {
  json::Value ls = json::Value::array(), in = json::Value::object(), c = json::Value::object(), cs = json::Value::array(), v = json::Value::object();
  for (const sp::Moment& x : m) {
    json::Value l = json::Value::object();
    l.set("k", x.key()), l.set("s", ""), l.set("tr", "Olmadı bu."), l.set("en", "Not this time.");
    ls.push(l);
  }
  in.set("lines", ls);
  c.set("type", "text"), c.set("text", json::dump(in));
  cs.push(c);
  v.set("stop_reason", "end_turn"), v.set("content", cs);
  return json::dump(v);
}

}  // namespace blt2::test::own_key
