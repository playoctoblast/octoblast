// app20/app/automation.cpp -- the automation hook: environment, event lines, command file (owner: track C).
//
// main.rs AutoConfig::from_env / active, Ctl::event (BLT2_AUTO_STATUS JSON lines) and the BLT2_AUTO_CMD file of
// spawn_auto_thread. The verbs themselves are executed by AppMachine (app_state.cpp run_command), on the main
// thread; the debug port of the single binary posts them with AppMachine::post_command.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/json.h"
#include "app/utf8.h"

namespace blt2::app {

namespace fs = std::filesystem;

namespace {

std::optional<int> parse_int(const std::string& s) {
  const std::string t = utf8::trim(s);
  if (t.empty()) return std::nullopt;
  char* end = nullptr;
  const long v = std::strtol(t.c_str(), &end, 10);
  if (end == nullptr || *end != '\0') return std::nullopt;
  return static_cast<int>(v);
}

std::optional<double> parse_double(const std::string& s) {
  const std::string t = utf8::trim(s);
  if (t.empty()) return std::nullopt;
  char* end = nullptr;
  const double v = std::strtod(t.c_str(), &end);
  if (end == nullptr || *end != '\0') return std::nullopt;
  return v;
}

}  // namespace

AutoConfig AutoConfig::from_env(const EnvFn& env) {
  auto get = [&](const char* k) -> std::optional<std::string> {
    if (!env) return std::nullopt;
    auto v = env(k);
    if (!v || utf8::trim(*v).empty()) return std::nullopt;
    return v;
  };
  AutoConfig c;
  if (auto m = get("BLT2_AUTO")) {
    std::string lower = *m;
    for (char& ch : lower) {
      if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    c.mode = lower;
  }
  c.server = get("BLT2_AUTO_SERVER");
  c.room_name = get("BLT2_AUTO_ROOM_NAME");
  if (auto v = get("BLT2_AUTO_START")) {
    if (auto n = parse_int(*v); n && *n >= 0) c.start_players = *n;
  }
  if (auto v = get("BLT2_AUTO_STARTS")) {
    if (auto n = parse_int(*v); n && *n >= 0) c.starts_max = *n;
  }
  if (auto v = get("BLT2_AUTO_QUIT_AFTER_LAUNCH")) c.quit_after_launch = parse_double(*v);
  c.status_path = get("BLT2_AUTO_STATUS");
  c.cmd_path = get("BLT2_AUTO_CMD");
  if (auto v = get("BLT2_RUNNER_DEBUG_PORT")) {
    if (auto n = parse_int(*v); n && *n > 0 && *n <= 65535) c.debug_port = *n;
  }
  if (auto v = get("BLT2_RUNNER_ENV")) {
    std::istringstream in(*v);
    std::string kv;
    while (std::getline(in, kv, ',')) {
      const auto eq = kv.find('=');
      if (eq == std::string::npos) continue;
      const std::string k = utf8::trim(kv.substr(0, eq));
      if (k.empty()) continue;
      c.runner_env.emplace_back(k, kv.substr(eq + 1));
    }
  }
  return c;
}

bool AutoConfig::active() const { return mode.has_value() || cmd_path.has_value() || start_players.has_value(); }

std::string auto_event_line(const AutoEvent& e) {
  json::Value detail;
  if (!json::parse(e.detail_json, detail) || !detail.is_object()) detail = json::Value::object();
  json::Value o = json::Value::object();
  o.set("t", e.t);
  o.set("event", e.event);
  o.set("detail", std::move(detail));
  return json::dump(o);
}

bool append_line(const std::string& path, const std::string& line) {
  std::ofstream f(fs::u8path(path), std::ios::binary | std::ios::app);
  if (!f) return false;
  f << line << '\n';
  return f.good();
}

std::vector<std::string> take_command_file(const std::string& path) {
  std::vector<std::string> out;
  const fs::path p = fs::u8path(path);
  std::ifstream f(p, std::ios::binary);
  if (!f) return out;
  std::ostringstream ss;
  ss << f.rdbuf();
  f.close();
  std::error_code ec;
  fs::remove(p, ec);
  std::istringstream lines(ss.str());
  std::string line;
  while (std::getline(lines, line)) {
    const std::string t = utf8::trim(line);
    if (!t.empty()) out.push_back(t);
  }
  return out;
}

}  // namespace blt2::app
