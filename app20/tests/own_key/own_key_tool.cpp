// app20/tests/own_key/own_key_tool.cpp -- [3.7 Z-ANAHTAR] the player's own Claude key with the REAL system half (host/desktop/own_key_host.h) and no app
// around it: tools/own_key_gate.py drives it against the fake Claude on 127.0.0.1. A key comes on the standard input only and is never printed.
//
//   own_key_tool api | istem
//   own_key_tool save SCOPE < KEY | load SCOPE | erase SCOPE        "here ....AB12 41" | "none" | "locked" | "error"
//   own_key_tool check SCOPE [--cancel-after S]
//   own_key_tool write SCOPE DIR CONTENT LIST.json [--cancel-after S]     LIST = {"names":{"0":"Ali"},"m":[...]}; prints the lines as JSON
// SCOPE must begin with "blt2-test-": the tool never touches a player's item.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <thread>

#include <SDL.h>   // Windows links SDL2main, which wants our main under the name SDL_main

#include "app/json.h"
#include "host/desktop/own_key_host.h"

using namespace blt2;
using Kept = app::OwnKeyHost::Kept;

namespace {

std::vector<std::pair<int, int>> pairs(const app::json::Value& p) {
  std::vector<std::pair<int, int>> o;
  for (const auto& x : p.items()) o.emplace_back(int(x.items()[0].as_int()), int(x.items()[1].as_int()));
  return o;
}

struct Main {   // the main thread of an app
  std::mutex mu;
  std::vector<std::function<void()>> q;
  std::vector<std::thread> t;
  void post(std::function<void()> f) {
    std::lock_guard<std::mutex> g(mu);
    q.push_back(std::move(f));
  }
  void pump() {
    std::vector<std::function<void()>> v;
    {
      std::lock_guard<std::mutex> g(mu);
      v.swap(q);
    }
    for (auto& f : v) f();
  }
};

}  // namespace

int main(int argc, char** argv) {
  const std::string verb = argc > 1 ? argv[1] : "";
  if (verb == "api") return std::puts(host::own_key_api().c_str()), 0;
  if (verb == "istem") return std::fputs(host::own_key_istem(), stdout), 0;
  const std::string scope = argc > 2 ? argv[2] : "";
  if (scope.rfind("blt2-test-", 0) != 0) return std::fputs("a scope of the tests: blt2-test-...\n", stderr), 2;
  double cancel_after = -1;
  for (int i = 3; i + 1 < argc; ++i)
    if (std::strcmp(argv[i], "--cancel-after") == 0) cancel_after = std::atof(argv[i + 1]);
  auto h = host::own_key_host();
  if (!h) return std::puts("no own key on this system"), 3;
  if (verb == "save") {
    std::string k;
    std::getline(std::cin, k);
    return std::puts(h->save(scope, k) ? "ok" : "error"), 0;
  }
  if (verb == "load") {
    std::string k;
    const Kept r = h->load(scope, &k);
    if (r == Kept::Here) std::printf("here ....%s %zu\n", k.size() > 4 ? k.substr(k.size() - 4).c_str() : "", k.size());
    else std::puts(r == Kept::None ? "none" : r == Kept::Locked ? "locked" : "error");
    return 0;
  }
  if (verb == "erase") return std::puts(h->erase(scope) ? "ok" : "error"), 0;

  Main m;
  app::OwnKeyDesk desk(h, scope, {[&](std::function<void()> f) { m.t.emplace_back(std::move(f)); }, [&](std::function<void()> f) { m.post(std::move(f)); },
                                  [](const char* s, const std::string& more) { std::printf("event %s%s\n", s, more.c_str()); }});
  bool done = false;
  if (verb == "check") {
    desk.check(false);
  } else if (verb == "write" && argc > 5) {
    std::ifstream f(argv[5], std::ios::binary);
    app::json::Value v;
    if (!app::json::parse(std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()), v, nullptr)) return 2;
    app::OwnKeyDesk::Job j;
    j.dir = argv[3];
    j.content = argv[4];
    for (const auto& n : v["names"].members()) j.names[std::atoi(n.first.c_str())] = n.second.as_string();
    for (const auto& x : v["m"].items()) {
      replay::spiker::Moment o;
      o.g = int(x["g"].as_int()), o.r = int(x["r"].as_int()), o.n = uint32_t(x["n"].as_int()), o.s = int(x["s"].as_int());
      for (const auto& k : x["k"].items()) o.k.push_back(int(k.as_int()));
      o.h = pairs(x["h"]), o.f = pairs(x["f"]), o.x = int(x["x"].as_int(-1)), o.o = int(x["o"].as_int(0)), o.c = uint8_t(x["c"].as_int(0));
      j.list.push_back(o);
    }
    desk.write(std::move(j), [&](app::OwnKeyDesk::Written w) {
      done = true;
      std::printf("why %s\n", app::to_string(w.why));
      for (const auto& l : w.lines.lines) std::printf("line %s %d %s | %s\n", l.k.c_str(), l.s, l.tr.c_str(), l.en.c_str());
    });
  } else {
    return 2;
  }
  const auto t0 = std::chrono::steady_clock::now();
  const auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
  bool cut = false;
  for (UiOwnKey u;;) {
    m.pump();
    desk.fill(&u);
    if (verb == "check" ? !u.busy : done) {
      if (verb == "check") std::printf("note %s %s\n", u.note_good ? "good" : "bad", u.note.en.c_str());
      break;
    }
    if (cancel_after >= 0 && !cut && since() > cancel_after) cut = true, desk.cancel();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  for (auto& t : m.t) t.join();
  std::printf("took %.2f\n", since());
  return 0;
}
