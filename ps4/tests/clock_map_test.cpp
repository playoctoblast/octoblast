// Host unit test of ps4/src/clock_map.h: every Linux id of the toolchain's <time.h> maps to the FreeBSD id the console's
// libkernel expects; unknown ids pass through; REALTIME is unchanged.
#include <cstdio>
#include "../src/clock_map.h"
int main() {
    struct { int in, out; } t[] = {{0, 0}, {1, 4}, {2, 15}, {3, 14}, {4, 4}, {5, 10}, {6, 12}, {7, 5}, {11, 11}, {12, 12}, {-1, -1}};
    int bad = 0;
    for (auto& c : t)
        if (ps4_map_clock_id(c.in) != c.out) { std::printf("id %d -> %d, expected %d\n", c.in, ps4_map_clock_id(c.in), c.out); ++bad; }
    std::printf("clock_map: %s\n", bad ? "FAIL" : "OK");
    return bad ? 1 : 0;
}
