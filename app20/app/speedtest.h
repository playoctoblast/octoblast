// app20/app/speedtest.h -- [3.5 HIZ-KAPI] the device speed test and the server gate (rulings 200, 201; docs/v35/HIZ-KAPI.md).
//
// std only, no emulator: the pure parts of the speed test (the threshold, the statistics, the verdict, the stored record, the
// gate decision, the scripted input of the workload) so that app_tests cover them without a console.
//
// What the test is: a headless run of the heaviest scene, an 8-player battle (Party Mode with eight players: one emulated DS, the
// same engine, soft 2D, layers A and C and the in-process virtual children as a real room station), driven by two generated
// input scripts (the existing test inputs BLT2_KEY_SCRIPT for P1 and BLT2_PARTY_SCRIPT for P2..P8). Nothing is presented, no
// audio device is opened, the player's save, replays, settings and network are never touched (host/desktop/speedtest_job.cpp).
//
// The threshold is in ONE place: kPassMinFps / kPassMaxP99Ms below. "Pass" = the average speed of the measured window is at least
// kPassMinFps frames per second AND 99 % of its frames take less than kPassMaxP99Ms.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace blt2::app::speedtest {

// ---- the threshold (ruling 201: a starting value; ruling 208, 27 Nov 2026: set from the PC measurements, 80 -> 120 = 2x real time; change it only here) ----
inline constexpr double kPassMinFps = 120.0;    // average frames per second of the measured window (DS frames emulated per wall second)
inline constexpr double kPassMaxP99Ms = 16.7;   // 99 % of the frames must take less than this many milliseconds
inline constexpr int kWindowFrames = 720;       // the measured window: 720 battle frames = 12.0 s of game time
inline constexpr int kSkipFrames = 200;         // battle frames skipped first (the round's Ready / Go countdown and its load hitch)
inline constexpr int kMinValidFrames = 600;     // fewer measured frames than this = INVALID (the workload did not run), never FAIL
inline constexpr int kMaxAttempts = 2;          // best of N: a run that passes ends the test; else the best run counts (section 5 of the report)

// ---- how long the test may take ----
inline constexpr double kBootBudgetS = 150.0;      // wall seconds to reach the battle (menus included); over it = FAIL "too slow" (not INVALID)
inline constexpr uint64_t kFrameCeiling = 12000;   // emulated frames in one run without a battle window: INVALID "the workload did not run"

enum class Verdict : uint8_t { None, Pass, Fail, Invalid };
const char* to_string(Verdict v);   // "none" "pass" "fail" "invalid"

struct Stats {
  int frames = 0;
  double avg_ms = 0;      // mean frame time
  double fps = 0;         // frames / total time (= 1000 / avg_ms)
  double p50_ms = 0;
  double p99_ms = 0;      // the 99th percentile (1 % worst)
  double p999_ms = 0;     // 99.9th percentile (0.1 % worst)
  double max_ms = 0;
  int over_167 = 0;       // frames at or over kPassMaxP99Ms
};
// frame times in ms; nearest-rank percentiles
Stats compute_stats(const std::vector<float>& frame_ms);

struct Result {
  Verdict verdict = Verdict::None;
  Stats st;
  int attempts = 0;            // runs made (best of kMaxAttempts)
  std::string why;             // Fail / Invalid: a short English reason ("too slow", "no battle", ...)
  double wall_s = 0;           // total wall seconds of the test (all attempts)
  uint64_t boot_frames = 0;    // emulated frames until the battle window started (last attempt)
  std::string engine;          // "jit" | "interp" (what the session ran)
  int alive_start = -1;        // bombers alive when the window started / ended (information: how heavy the scene was)
  int alive_end = -1;
};
// PASS / FAIL by the threshold; INVALID when the window is shorter than kMinValidFrames
Verdict judge(const Stats& s);
// the better of two attempts: a pass beats a fail, else the higher fps
bool better(const Result& a, const Result& b);

// ---- the record the app keeps (settings key "speed_result", written only once a test finished) ----
struct Record {
  bool present = false;
  std::string key;             // app version + build: "<version>/<8 hex of the room identity>"; a new build asks again
  std::string device;          // device_key() of the machine that measured it
  Verdict verdict = Verdict::None;
  double fps = 0, p99_ms = 0, p999_ms = 0;
  int64_t at_unix = 0;
};
Record record_of(const Result& r, const std::string& key, const std::string& device, int64_t now_unix);
// [ruling 208] a stored PASS counts only while its own numbers still meet the CURRENT threshold (a result stored under an older, lower
// threshold must never open a room): fps >= kPassMinFps and p99 < kPassMaxP99Ms, with the store's rounding (fps 1 decimal, p99 2 decimals)
// allowed for. A stored FAIL is never turned into a pass here (a retest is the only way).
bool record_passes(const Record& r);
std::string record_to_json(const Record& r);                       // compact object
bool record_from_json(const std::string& text, Record* out);      // false = not a record (absent / malformed)
// a stable, non-identifying device fingerprint: "<platform>/<cpus>c/<ram_gb>g/<engine>" (host fills the facts)
std::string device_key(const std::string& platform, int cpus, int ram_mb, const std::string& engine);

// ---- the gate ----
enum class Room : uint8_t { Lan, Server };          // the room kind the player is about to make or join
enum class Gate : uint8_t { Allow, Warn, Refuse };  // Warn = LAN only; Refuse = server rooms only (the RELAY refuses; the app just sends its flag and opens the card on the answer)
enum class Why : uint8_t { Ok, Exempt, Failed, Missing, Stale, Invalid };
struct GateAnswer {
  Gate gate = Gate::Allow;
  Why why = Why::Ok;
};
// `supported`: this platform runs the test (Mac, Windows, Android, iOS). The Switch and the PS4 are exempt: always Allow.
// The stored record counts only for the same key and device (an update or another machine = Stale = asked again).
GateAnswer gate_for(Room room, bool supported, const Record& rec, const std::string& key, const std::string& device);
// the flag the lobby request carries: true only for a current PASS ("speed": true); exempt platforms send true too (a console is fixed hardware)
bool send_flag(bool supported, const Record& rec, const std::string& key, const std::string& device);

// ---- the workload's input ----
// One P1 key script (BLT2_KEY_SCRIPT format, "<frame> key A+START <frames>") and one party script (BLT2_PARTY_SCRIPT format:
// "<tick> <player> <keys>" with a loop) for the 8-player battle. Pure functions of `battle_frame` (the DS frame the battle
// starts at in the fixed macro) so every device gets the same input.
std::string p1_script();
std::string party_script();
// the frames of the fixed menu macro (documentation and tests): the DS frame of the last menu press
uint64_t macro_end_frame();

}  // namespace blt2::app::speedtest
