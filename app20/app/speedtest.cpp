// app20/app/speedtest.cpp -- [3.5 HIZ-KAPI] see speedtest.h.
#include "app/speedtest.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app/json.h"

namespace blt2::app::speedtest {

const char* to_string(Verdict v) {
  switch (v) {
    case Verdict::Pass: return "pass";
    case Verdict::Fail: return "fail";
    case Verdict::Invalid: return "invalid";
    case Verdict::None: break;
  }
  return "none";
}

namespace {

// nearest-rank percentile of a sorted vector, `permille` in 1/1000 (990 = the 99th): the smallest value with at least that share of the
// frames at or below it; integer arithmetic, so 99 % of 1000 frames is rank 990, never 991 (floating ceil)
double percentile(const std::vector<float>& sorted, int permille) {
  if (sorted.empty()) return 0;
  size_t rank = (static_cast<size_t>(permille) * sorted.size() + 999) / 1000;
  if (rank < 1) rank = 1;
  if (rank > sorted.size()) rank = sorted.size();
  return double(sorted[rank - 1]);
}

}  // namespace

Stats compute_stats(const std::vector<float>& frame_ms) {
  Stats s;
  s.frames = static_cast<int>(frame_ms.size());
  if (frame_ms.empty()) return s;
  std::vector<float> v = frame_ms;
  std::sort(v.begin(), v.end());
  double sum = 0;
  for (float x : v) {
    sum += double(x);
    if (double(x) >= kPassMaxP99Ms) ++s.over_167;
  }
  s.avg_ms = sum / double(v.size());
  s.fps = s.avg_ms > 0 ? 1000.0 / s.avg_ms : 0;
  s.p50_ms = percentile(v, 500);
  s.p99_ms = percentile(v, 990);
  s.p999_ms = percentile(v, 999);
  s.max_ms = double(v.back());
  return s;
}

Verdict judge(const Stats& s) {
  if (s.frames < kMinValidFrames) return Verdict::Invalid;
  return s.fps >= kPassMinFps && s.p99_ms < kPassMaxP99Ms ? Verdict::Pass : Verdict::Fail;
}

bool better(const Result& a, const Result& b) {
  // is `a` better than `b`?
  const bool ap = a.verdict == Verdict::Pass, bp = b.verdict == Verdict::Pass;
  if (ap != bp) return ap;
  const bool av = a.verdict == Verdict::Pass || a.verdict == Verdict::Fail;
  const bool bv = b.verdict == Verdict::Pass || b.verdict == Verdict::Fail;
  if (av != bv) return av;
  return a.st.fps > b.st.fps;
}

Record record_of(const Result& r, const std::string& key, const std::string& device, int64_t now_unix) {
  Record c;
  // an INVALID run is no verdict at all: nothing is stored (the player may simply try again)
  if (r.verdict != Verdict::Pass && r.verdict != Verdict::Fail) return c;
  c.present = true;
  c.key = key;
  c.device = device;
  c.verdict = r.verdict;
  c.fps = r.st.fps;
  c.p99_ms = r.st.p99_ms;
  c.p999_ms = r.st.p999_ms;
  c.at_unix = now_unix;
  return c;
}

bool record_passes(const Record& r) {
  return r.present && r.verdict == Verdict::Pass && r.fps >= kPassMinFps - 0.05 && r.p99_ms < kPassMaxP99Ms + 0.005;
}

std::string record_to_json(const Record& r) {
  json::Value o = json::Value::object();
  o.set("key", r.key);
  o.set("device", r.device);
  o.set("verdict", std::string(to_string(r.verdict)));
  char b[32];
  std::snprintf(b, sizeof b, "%.1f", r.fps);
  o.set("fps", std::atof(b));
  std::snprintf(b, sizeof b, "%.2f", r.p99_ms);
  o.set("p99_ms", std::atof(b));
  std::snprintf(b, sizeof b, "%.2f", r.p999_ms);
  o.set("p999_ms", std::atof(b));
  o.set("at", r.at_unix);
  return json::dump(o);
}

bool record_from_json(const std::string& text, Record* out) {
  json::Value v;
  if (!json::parse(text, v) || !v.is_object()) return false;
  Record r;
  r.key = v["key"].str_or("");
  r.device = v["device"].str_or("");
  const std::string vd = v["verdict"].str_or("");
  r.verdict = vd == "pass" ? Verdict::Pass : vd == "fail" ? Verdict::Fail : Verdict::None;
  if (r.key.empty() || r.device.empty() || r.verdict == Verdict::None) return false;
  r.fps = v["fps"].as_double(0);
  r.p99_ms = v["p99_ms"].as_double(0);
  r.p999_ms = v["p999_ms"].as_double(0);
  r.at_unix = v["at"].as_int(0);
  r.present = true;
  *out = r;
  return true;
}

std::string device_key(const std::string& platform, int cpus, int ram_mb, const std::string& engine) {
  const int gb = std::max(1, (ram_mb + 512) / 1024);
  return platform + "/" + std::to_string(std::max(1, cpus)) + "c/" + std::to_string(gb) + "g/" + engine;
}

GateAnswer gate_for(Room room, bool supported, const Record& rec, const std::string& key, const std::string& device) {
  if (!supported) return {Gate::Allow, Why::Exempt};   // a console: fixed hardware, no test, always allowed
  if (rec.present && rec.key == key && rec.device == device) {
    if (record_passes(rec)) return {Gate::Allow, Why::Ok};   // a PASS stored under an older threshold falls through to Failed
    return {room == Room::Server ? Gate::Refuse : Gate::Warn, Why::Failed};
  }
  const Why why = rec.present ? Why::Stale : Why::Missing;
  // LAN rooms only warn (and offer the test); server rooms need a verdict first
  return {room == Room::Server ? Gate::Refuse : Gate::Warn, why};
}

bool send_flag(bool supported, const Record& rec, const std::string& key, const std::string& device) {
  if (!supported) return true;
  return rec.present && rec.key == key && rec.device == device && record_passes(rec);
}

// ---------------------------------------------------------------------------------------------------------------------
// The workload's input
// ---------------------------------------------------------------------------------------------------------------------
//
// The fixed menu macro (DS frames, P1's keys; BLT2_KEY_SCRIPT is keyed on the DS frame count). The session's own auto walk
// (Party sessions) takes the game from the logos to the Recruiting screen by itself; the rest is pressed here, by the frames a
// reactive run (docs/v35/HIZ-KAPI.md section 2) measured: Recruiting A -> Set Players OK -> stage -> rules (8 DOWN) -> OK -> Confirm.
namespace {

struct Press {
  uint64_t frame;
  const char* keys;
  int hold;
};

constexpr Press kMenuMacro[] = {
    {2085, "A", 16},     // Recruiting: start the match (the virtual children are in)
    {2466, "A", 16},     // Set Players: OK
    {2650, "DOWN", 16},  // stage
    {2714, "A", 16},
    {2995, "DOWN", 16},  // rules: eight DOWN
    {3059, "DOWN", 16},
    {3122, "DOWN", 16},
    {3186, "DOWN", 16},
    {3249, "DOWN", 16},
    {3313, "DOWN", 16},
    {3376, "DOWN", 16},
    {3440, "DOWN", 16},
    {3505, "A", 16},     // rules: OK
    {3683, "A", 16},     // Confirm Rules: start
};

constexpr uint64_t kBattleScriptFrom = 4000;   // P1's battle pattern starts here (after the menu macro, before the round's first bomb)
constexpr uint64_t kBattleScriptTo = 16000;

// One bomber's cycle (period 480 ticks): drop a bomb, walk an L away from it, wait for it to go off, drop another, walk the L back.
// The eight seats use four direction pairs and different phases so they spread over the stage and most stay alive for the window.
struct Dir {
  const char* a;
  const char* b;
  const char* c;
  const char* d;
};
constexpr Dir kDirs[4] = {{"DOWN", "RIGHT", "UP", "LEFT"}, {"RIGHT", "DOWN", "LEFT", "UP"}, {"UP", "LEFT", "DOWN", "RIGHT"},
                          {"LEFT", "UP", "RIGHT", "DOWN"}};
constexpr int kPeriod = 480;

struct Seg {
  int at;
  const char* keys;
};
void cycle(const Dir& d, int phase, std::vector<std::pair<int, std::string>>* out) {
  const Seg segs[] = {{0, "A"},     {4, d.a},    {52, d.b},   {100, "-"},      {240, "A"},
                      {244, d.c}, {292, d.d},  {340, "-"}};
  for (const Seg& s : segs) out->emplace_back((s.at + phase) % kPeriod, s.keys);
  std::sort(out->begin(), out->end(), [](const auto& x, const auto& y) { return x.first < y.first; });
}

}  // namespace

uint64_t macro_end_frame() { return kMenuMacro[sizeof kMenuMacro / sizeof kMenuMacro[0] - 1].frame; }

std::string p1_script() {
  std::string t = "# HIZ-KAPI speed test: P1's menu macro, then the battle pattern (BLT2_KEY_SCRIPT format)\n";
  char b[96];
  for (const Press& p : kMenuMacro) {
    std::snprintf(b, sizeof b, "%llu key %s %d\n", static_cast<unsigned long long>(p.frame), p.keys, p.hold);
    t += b;
  }
  std::vector<std::pair<int, std::string>> ev;
  cycle(kDirs[0], 0, &ev);
  for (uint64_t base = kBattleScriptFrom; base < kBattleScriptTo; base += kPeriod) {
    for (size_t i = 0; i < ev.size(); ++i) {
      if (ev[i].second == "-") continue;
      const int next = i + 1 < ev.size() ? ev[i + 1].first : kPeriod;
      std::snprintf(b, sizeof b, "%llu key %s %d\n", static_cast<unsigned long long>(base + uint64_t(ev[i].first)),
                    ev[i].second.c_str(), std::max(1, std::min(next - ev[i].first, 48)));
      t += b;
    }
  }
  return t;
}

std::string party_script() {
  std::string t = "# HIZ-KAPI speed test: P2..P8 (BLT2_PARTY_SCRIPT format, one loop of 480 ticks)\nloop 480\n";
  char b[96];
  for (int player = 2; player <= 8; ++player) {
    std::vector<std::pair<int, std::string>> ev;
    cycle(kDirs[(player - 1) % 4], ((player - 1) * 61) % kPeriod, &ev);
    for (const auto& e : ev) {
      std::snprintf(b, sizeof b, "%d %d %s\n", e.first, player, e.second.c_str());
      t += b;
    }
  }
  return t;
}

}  // namespace blt2::app::speedtest
