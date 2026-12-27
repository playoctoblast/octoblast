// [3.7 Z-ANAHTAR] the player's own Claude key (docs/v37/Z-ANAHTAR.md): the prompt, the request and the reading of an answer against the golden files the
// server's program uses too, what an error of Claude means, the page's steps, and that a match costs one request. A fake system (store, HTTPS), invented
// keys and names; nothing here opens a connection.
#include <filesystem>
#include <thread>

#include "app/app_api.h"
#include "app/json.h"
#include "app/own_key.h"
#include "app/replay/spiker_own.h"
#include "own_key_fake.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace sp = blt2::replay::spiker;
using namespace blt2::test::own_key;

namespace {

sp::Istem istem() {
  sp::Istem is;
  CHECK(sp::read_istem(istem_text(), &is));
  return is;
}
std::vector<std::string> lines_of(const std::string& s) {
  std::vector<std::string> v;
  for (size_t i = 0; i < s.size();) {
    size_t j = s.find('\n', i);
    if (j == std::string::npos) j = s.size();
    v.push_back(s.substr(i, j - i));
    i = j + 1;
  }
  return v;
}
sp::Names names_of(const json::Value& v) {
  sp::Names n;
  for (const auto& m : v.members()) n[std::atoi(m.first.c_str())] = m.second.as_string();
  return sp::clean_names(n);
}
std::vector<sp::Moment> list_of(const json::Value& v) {
  std::vector<sp::Moment> out;
  const auto pairs = [](const json::Value& p) {
    std::vector<std::pair<int, int>> o;
    for (const json::Value& x : p.items()) o.emplace_back(int(x.items()[0].as_int()), int(x.items()[1].as_int()));
    return o;
  };
  for (const json::Value& x : v.items()) {
    sp::Moment m;
    m.g = int(x["g"].as_int()), m.r = int(x["r"].as_int()), m.n = uint32_t(x["n"].as_int()), m.s = int(x["s"].as_int());
    for (const json::Value& k : x["k"].items()) m.k.push_back(int(k.as_int()));
    m.h = pairs(x["h"]), m.f = pairs(x["f"]);
    m.x = int(x["x"].as_int(-1)), m.o = int(x["o"].as_int(0)), m.c = uint8_t(x["c"].as_int(0));
    out.push_back(m);
  }
  return out;
}

std::string error(const char* type, const char* msg, const char* code = nullptr) {
  return std::string("{\"type\":\"error\",\"error\":{\"type\":\"") + type + "\",\"message\":\"" + msg + "\"" + (code ? std::string(",\"details\":{\"error_code\":\"") + code + "\"}" : "") + "}}";
}

// the app around the desk: workers run where they are asked to (now, or on a thread), results wait for the main thread
struct Bench {
  std::shared_ptr<FakeSystem> sys = std::make_shared<FakeSystem>();
  std::vector<std::function<void()>> main;
  std::mutex mu;
  std::vector<std::thread> threads;
  bool threaded = false;
  std::string events;
  OwnKeyDesk desk{sys, "Test", OwnKeyDesk::Wire{[this](std::function<void()> f) {
                                                   if (threaded) threads.emplace_back(std::move(f));
                                                   else f();
                                                 },
                                                 [this](std::function<void()> f) {
                                                   std::lock_guard<std::mutex> g(mu);
                                                   main.push_back(std::move(f));
                                                 },
                                                 [this](const char* s, const std::string& m) { events += std::string(s) + m + "\n"; }}};
  Bench() { desk.wait_scale = 0.001; }
  ~Bench() { finish(); }
  void finish() {
    for (auto& t : threads) t.join();
    threads.clear();
    pump();
  }
  void pump() {
    std::vector<std::function<void()>> v;
    {
      std::lock_guard<std::mutex> g(mu);
      v.swap(main);
    }
    for (auto& f : v) f();
  }
  UiOwnKey ui() {
    UiOwnKey u;
    desk.fill(&u);
    return u;
  }
};

OwnKeyDesk::Job job(const std::string& dir, char content = 'a') {
  sp::Moment m;
  m.g = 1, m.r = 2, m.n = 900, m.s = 12, m.k = {0}, m.h = {{0, 3}}, m.f = {{8, 5}};
  return OwnKeyDesk::Job{std::string(64, content), dir, {m}, {{0, "Ali"}, {3, "Dov"}}};
}
std::string temp(const char* name) {
  const fs::path p = fs::temp_directory_path() / (std::string("blt2_zanahtar_") + name);
  std::error_code ec;
  fs::remove_all(p, ec);
  return p.u8string();
}
OwnKeyDesk::Written film(Bench& b, const OwnKeyDesk::Job& j) {
  OwnKeyDesk::Written w;
  b.desk.write(j, [&](OwnKeyDesk::Written x) { w = std::move(x); });
  b.finish();
  return w;
}

}  // namespace

TEST(z_anahtar_prompt_is_the_servers_byte_for_byte) {
  const sp::Istem is = istem();
  const std::string g = test::read_file(repo() + "net/blt2-net/tests/golden/spiker_prompt.txt");
  size_t at = g.find('\n') + 1, n = 0;
  while (at < g.size()) {   // {"style","names","m"}, then the text, an empty line between two examples
    const size_t e = g.find('\n', at);
    json::Value q;
    CHECK(json::parse(g.substr(at, e - at), q, nullptr));
    size_t end = g.find("\n\n{\"style\"", e);
    const std::string want = g.substr(e + 1, end == std::string::npos ? std::string::npos : end - e - 1);
    std::string got = sp::user_text(is, q["style"].as_string(), names_of(q["names"]), list_of(q["m"]));
    if (end == std::string::npos) got += want.substr(std::min(want.size(), want.find_last_not_of('\n') + 1));   // the file's own end
    CHECK_EQ(got, want);
    ++n;
    at = end == std::string::npos ? g.size() : end + 2;
  }
  CHECK(n >= 3);
}

TEST(z_anahtar_request_body) {
  const sp::Istem is = istem();
  json::Value b, f;
  CHECK(json::parse(sp::request_body(is, "yazı \"x\"\nikinci"), b, nullptr));
  CHECK(json::parse(istem_text(), f, nullptr));
  std::string keys;
  for (const auto& m : b.members()) keys += m.first + " ";
  CHECK_EQ(keys, std::string("model max_tokens system messages output_config "));   // no sampling parameter, no thinking, no tools: a 400 on this model
  CHECK_EQ(b["model"].as_string(), std::string("claude-opus-5-6"));
  CHECK_EQ(b["max_tokens"].as_int(), int64_t(16000));
  CHECK_EQ(b["system"].as_string(), f["system"].as_string());
  CHECK_EQ(json::dump(b["output_config"]["format"]["schema"]), json::dump(f["schema"]));
  CHECK_EQ(b["output_config"]["effort"].as_string(), std::string("medium"));
  CHECK_EQ(b["messages"].items()[0]["content"].as_string(), std::string("yazı \"x\"\nikinci"));
}

TEST(z_anahtar_answers_are_read_as_the_server_reads_them) {
  const sp::Istem is = istem();
  json::Value match, ask;
  size_t n = 0;
  for (const std::string& l : lines_of(test::read_file(repo() + "net/blt2-net/tests/golden/spiker_answer.txt"))) {
    if (l.rfind("MATCH ", 0) == 0) CHECK(json::parse(l.substr(6), match, nullptr));
    if (l.rfind("ASK ", 0) == 0) CHECK(json::parse(l.substr(4), ask, nullptr));
    if (l.rfind("WANT ", 0) != 0) continue;
    const size_t e = l.rfind(']');
    json::Value want;
    CHECK(json::parse(l.substr(5, e - 4), want, nullptr));
    const sp::Reading r = sp::read_message(is, ask["style"].as_string(), names_of(match["names"]), list_of(match["m"]), json::dump(ask["body"]));
    CHECK_EQ(r.lines.size(), want.size());
    for (size_t i = 0; i < std::min(r.lines.size(), want.size()); ++i) {
      const json::Value& w = want.items()[i];
      CHECK_EQ(r.lines[i].k, w["k"].as_string());
      CHECK_EQ(r.lines[i].tr, w["tr"].as_string());
      CHECK_EQ(r.lines[i].en, w["en"].as_string());
      CHECK_EQ(r.lines[i].s, int(w["s"].as_int(-1)));
    }
    CHECK_EQ(std::string(r.why), e + 2 < l.size() ? l.substr(e + 2) : std::string());
    ++n;
  }
  CHECK_EQ(n, size_t(18));
  for (const char* bad : {"", "null", "[]", "{", "\"x\"", "{\"stop_reason\":3}"}) CHECK(sp::read_message(is, "kuru", {}, {}, bad).lines.empty());
}

TEST(z_anahtar_istem_of_another_format_is_refused) {
  sp::Istem is;
  std::string t = istem_text();
  CHECK(!sp::read_istem("", &is) && !sp::read_istem("{}", &is));
  t.replace(t.find("istem 2"), 7, "istem 3");
  CHECK(!sp::read_istem(t, &is));
}

TEST(z_anahtar_names_are_data) {
  const sp::Names n = sp::clean_names({{0, "a\nb\u202e"}, {1, "\u200b"}, {2, std::string("x\xff\xc3")}, {9, "no"}});
  CHECK_EQ(n.size(), size_t(2));
  CHECK_EQ(n.at(0), std::string("ab"));
  CHECK_EQ(n.at(2), std::string("x"));
}

TEST(z_anahtar_what_an_error_means) {
  using W = OwnKeyWhy;
  using K = OwnKeyReply::Kind;
  CHECK(own_key_why(http(200)) == W::Ok);
  CHECK(own_key_why(http(401, error("authentication_error", "invalid"))) == W::BadKey);
  CHECK(own_key_why(http(402, error("billing_error", "x"))) == W::NoCredit);
  CHECK(own_key_why(http(400, error("invalid_request_error", "Your credit balance is too low"))) == W::NoCredit);
  CHECK(own_key_why(http(429, error("rate_limit_error", "x", "enforced_spend_limit_reached"))) == W::NoCredit);
  CHECK(own_key_why(http(429, error("rate_limit_error", "slow down"))) == W::Busy);
  CHECK(own_key_why(http(400, error("invalid_request_error", "This API key is not scoped to a workspace"))) == W::NotAllowed);
  CHECK(own_key_why(http(403)) == W::NotAllowed && own_key_why(http(404)) == W::NotAllowed);
  CHECK(own_key_why(http(307)) == W::Busy && own_key_why(http(529)) == W::Busy && own_key_why(http(500, "<html>")) == W::Busy);
  CHECK(own_key_why(kind(K::Unsent)) == W::NoNet && own_key_why(kind(K::Cert)) == W::Cert && own_key_why(kind(K::Lost)) == W::Lost);
  for (W w : {W::Locked, W::BadKey, W::NoCredit, W::NotAllowed, W::NoNet, W::Cert, W::Busy, W::Unusable, W::Lost}) CHECK(!own_key_says(w).tr.empty() && !own_key_says(w).en.empty());
}

TEST(z_anahtar_scope_keeps_tests_and_the_player_apart) {
  CHECK_EQ(own_key_scope("Octoblast", ""), std::string("Octoblast"));
  CHECK(own_key_scope("Octoblast", "/a") != own_key_scope("Octoblast", "/b"));
  CHECK(own_key_scope("Octoblast", "/a").find("/a") == std::string::npos);
}

TEST(z_anahtar_the_page) {
  Bench b;
  b.desk.look(), b.pump();
  CHECK(b.ui().available && b.ui().kept == OwnKeyKept::None && b.ui().note.empty());
  b.desk.paste(), b.pump();
  CHECK(!b.ui().note.empty() && !b.ui().note_good);          // an empty clipboard
  for (const char* bad : {"my mail password", "sk-ant-", "sk-ant-with a space in it 000000000", "sk-ant-\xc4\x9f" "aaaaaaaaaaaaaaaaaaaa"}) {
    b.sys->clip = bad;
    b.desk.paste(), b.pump();
    CHECK(b.sys->kept.empty() && !b.ui().note_good);         // what is no Claude key is neither stored nor sent
  }
  b.sys->clip = "  " + kKey + "\n";
  b.desk.paste();
  CHECK(b.ui().busy);
  b.pump();
  CHECK_EQ(b.sys->kept, kKey);
  CHECK(!b.ui().busy && b.ui().kept == OwnKeyKept::Here && b.ui().note_good);
  CHECK_EQ(b.ui().tail, std::string("Zq7W"));
  CHECK(b.sys->asks.empty());                                // storing asks nobody

  b.sys->answers = {http(200)};
  b.desk.check(true), b.pump();
  CHECK(b.sys->asks.empty() && !b.ui().note_good);           // not while a match runs
  b.desk.check(false), b.pump();
  CHECK_EQ(b.sys->asks.size(), size_t(1));
  CHECK_EQ(b.sys->asks[0].method + " " + b.sys->asks[0].path + b.sys->asks[0].body, std::string("GET /v1/models/claude-opus-5-6"));
  CHECK_EQ(b.sys->keys[0], kKey);
  CHECK(b.ui().note_good && !b.ui().checking);
  b.sys->answers = {http(401)};
  b.desk.check(false), b.pump();
  CHECK(!b.ui().note_good && b.ui().note.tr == own_key_says(OwnKeyWhy::BadKey).tr);
  CHECK(b.ui().kept == OwnKeyKept::Here);                    // a refused key stays until the player removes it

  b.sys->locked = true;                                      // an updated Mac app
  b.desk.check(false), b.pump();
  CHECK(b.ui().kept == OwnKeyKept::Locked && !b.ui().note_good && b.ui().tail.empty());
  b.desk.save(kKey), b.pump();
  CHECK(b.ui().kept == OwnKeyKept::Here);

  b.desk.erase(), b.pump();
  CHECK(b.sys->kept.empty() && b.ui().kept == OwnKeyKept::None && b.ui().tail.empty() && b.ui().note_good);
  b.sys->no_store = true;
  b.desk.save(kKey), b.pump();
  CHECK(b.ui().kept == OwnKeyKept::None && !b.ui().note_good);
  CHECK(b.events.find("INVENTED") == std::string::npos && b.events.find("Zq7W") == std::string::npos);
}

TEST(z_anahtar_a_match_costs_one_request) {
  const std::string dir = temp("one");
  Bench b;
  b.sys->kept = kKey;
  b.sys->answers = {http(200, good_answer(job(dir).list))};
  OwnKeyDesk::Written w = film(b, job(dir));
  CHECK(w.why == OwnKeyWhy::Ok && w.lines.lines.size() == 1 && !w.lines.style.empty());
  CHECK_EQ(b.sys->asks[0].method + " " + b.sys->asks[0].path, std::string("POST /v1/messages"));
  CHECK(film(b, job(dir)).why == OwnKeyWhy::Asked);          // the lines were lost, say: still no second one
  CHECK_EQ(b.sys->posts(), size_t(1));
  CHECK(film(b, job(dir, 'b')).why == OwnKeyWhy::Ok);        // another match
  CHECK_EQ(b.sys->posts(), size_t(2));
  const std::string book = test::read_file(dir + "/own_sent.json");
  CHECK(book.find(std::string(64, 'a')) != std::string::npos && book.find("INVENTED") == std::string::npos && book.find("Ali") == std::string::npos);
  // no key, no list, an unreadable book: nobody is asked
  Bench c;
  CHECK(film(c, job(dir, 'c')).why == OwnKeyWhy::None && c.sys->asks.empty());
  c.sys->kept = kKey;
  test::write_file(dir + "/own_sent.json", "{broken");
  CHECK(film(c, job(dir, 'c')).why == OwnKeyWhy::Asked && c.sys->asks.empty());
  OwnKeyDesk::Job none = job(dir, 'd');
  none.list.clear();
  CHECK(film(c, none).why == OwnKeyWhy::None && c.sys->asks.empty());
}

TEST(z_anahtar_when_a_match_may_be_asked_again) {
  using K = OwnKeyReply::Kind;
  struct Case {
    OwnKeyReply r;
    size_t posts;      // of one film
    bool again;        // the next film of this match may ask
  };
  int i = 0;
  for (const Case& c : {Case{http(401), 1, true}, Case{http(400), 1, true}, Case{http(402), 1, true}, Case{http(429, "{}", "7"), 1, true}, Case{kind(K::Unsent), 3, true}, Case{kind(K::Cert), 1, true},
                        Case{http(529), 3, true}, Case{http(500, "{}", "", "false"), 1, true}, Case{http(503, "{}", "120"), 1, true},
                        Case{kind(K::Lost), 1, false}, Case{http(504), 1, false}, Case{http(500, error("timeout_error", "x")), 1, false}, Case{http(200, "garbage"), 1, false},
                        Case{http(200, "{\"stop_reason\":\"refusal\"}"), 1, false}}) {
    const std::string dir = temp(("again" + std::to_string(i++)).c_str());
    Bench b;
    b.sys->kept = kKey;
    b.sys->answers = {c.r};
    CHECK(film(b, job(dir)).why != OwnKeyWhy::Ok);
    CHECK_EQ(b.sys->posts(), c.posts);
    b.sys->answers = {http(200, good_answer(job(dir).list))};
    CHECK((film(b, job(dir)).why == OwnKeyWhy::Ok) == c.again);
    CHECK_EQ(b.sys->posts(), c.posts + (c.again ? 1u : 0u));
  }
}

TEST(z_anahtar_cancel_goes_with_the_film) {
  const std::string dir = temp("cancel");
  Bench b;
  b.threaded = true;
  b.sys->kept = kKey;
  b.sys->answers = {http(200, good_answer(job(dir).list))};
  for (int turn = 1; turn <= 3; ++turn) {
    b.sys->hang = true;
    b.sys->in_call = 0;
    OwnKeyDesk::Written w;
    b.desk.write(job(dir), [&](OwnKeyDesk::Written x) { w = std::move(x); });
    CHECK(b.desk.writing());
    if (turn <= 2) {
      for (int i = 0; i < 2000 && b.sys->in_call == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      CHECK_EQ(int(b.sys->in_call), 1);
      b.desk.cancel();
    }
    b.finish();
    CHECK(!b.desk.writing());
    CHECK(w.why == (turn <= 2 ? OwnKeyWhy::Cancelled : OwnKeyWhy::Asked));   // cut off by the player twice: enough for this match
  }
  CHECK_EQ(b.sys->posts(), size_t(2));
}
