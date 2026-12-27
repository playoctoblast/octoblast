// ps4/tests/room_meter_test.cpp -- 3.5 PS4-10: ps4/src/ps4_room_meter.h on synthetic sessions (host_tests.sh).
#include "ps4_room_meter.h"

#include <cstdio>
#include <string>

using blt2::ps4meter::RoomMeter;

namespace {
int g_fail = 0;
void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_fail;
}
bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

// `seconds` of a 59.83 FPS room: each step emulates one DS frame in `ms`, every `slow_every`-th frame takes `slow_ms`
std::string run(double seconds, double ms, int slow_every, double slow_ms, double core_p99, int* windows, double fps = 59.8261) {
    RoomMeter m;
    m.begin(100.0, 1000, 3);
    const double dt = 1.0 / fps;
    uint64_t f = 1000;
    *windows = 0;
    double t = 100.0;
    for (int i = 1; t < 100.0 + seconds; ++i) {
        t = 100.0 + i * dt;
        ++f;
        const double one = (slow_every > 0 && i % slow_every == 0) ? slow_ms : ms;
        m.step(one, 1, ms, core_p99 + (i / 60) * 1e-6);   // the session's numbers change once a second
        if (m.due(t)) {
            m.window_line(t, f, 3, "L 2");
            ++*windows;
        }
    }
    return m.summary_line(t, f, 4, "L 2, reject -1");
}
}  // namespace

int main() {
    int w = 0;
    std::string s = run(60.0, 9.0, 0, 0, 11.0, &w);
    check(w == 5 || w == 6, "a 60 s room gives a window line every 10 s (" + std::to_string(w) + ")");
    check(has(s, "DUR-4 own numbers PASS"), "9 ms frames at 59.83 FPS: PASS: " + s);
    check(has(s, "59.8") && has(s, "underruns +1"), "FPS and the underrun count in the summary");

    s = run(60.0, 9.0, 5, 20.0, 25.0, &w);   // every 5th frame 20 ms: p90 of steps <= 14? 20 % of frames slow -> p90 = 20 ms; core worst 25 -> FAIL
    check(has(s, "DUR-4 own numbers FAIL"), "20 % of the frames at 20 ms, core p99 25 ms: FAIL: " + s);

    s = run(60.0, 9.0, 5, 20.0, 12.0, &w);   // the step bound fails, the core bound (worst p99 12 ms) holds -> PASS
    check(has(s, "DUR-4 own numbers PASS"), "step p90 20 ms but the core p99 12 ms: PASS by the core bound: " + s);

    s = run(60.0, 9.0, 20, 30.0, 30.0, &w);   // 5 % slow: p90 stays 9 ms -> PASS
    check(has(s, "DUR-4 own numbers PASS"), "5 % slow frames leave p90 at 9 ms: PASS: " + s);

    s = run(60.0, 9.0, 0, 0, 10.0, &w, 57.0);   // the room runs slow
    check(has(s, "DUR-4 own numbers FAIL") && has(s, "windows below 59.5"), "57 FPS: FAIL: " + s);

    RoomMeter idle;
    check(!idle.on() && !idle.due(1e9), "a meter that never began is off and never due");
    idle.step(5.0, 1);   // ignored
    check(!idle.on(), "a step before begin() is ignored");

    if (g_fail) {
        std::printf("room_meter_test: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("room_meter_test: OK (0 failures)\n");
    return 0;
}
