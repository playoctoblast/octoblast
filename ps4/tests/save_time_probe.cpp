// ps4/tests/save_time_probe.cpp -- [3.5 PS4-9] the desktop twin of the console's save-time lines. Drives the SHARED save writer
// (app20/session/save_file.cpp + save_pending.h, unchanged) the way the game does when a room opens (about 300 small pieces of the 8 KB
// image over ~35 frames, then quiet), with the app's settings (write-through off, async writer, tick once per frame), and prints
//   * the "first piece to the file in place" time of each burst (the host's watch_save line: what the console log prints),
//   * the cost of one atomic write (open, write, close, rename) and of the flush that ps4_safe_io adds before the rename (fsync).
// Build (repo root):  c++ -std=c++20 -O1 -Iapp20 -Ips4/src ps4/tests/save_time_probe.cpp app20/session/save_file.cpp -o save_time_probe
// Run: ./save_time_probe <folder>   (a writable folder; the file system under it is what is measured)
#include "session/save_file.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

using clk = std::chrono::steady_clock;
static double ms_since(clk::time_point t) { return std::chrono::duration<double, std::milli>(clk::now() - t).count(); }
static uint64_t now_ms() { return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(clk::now().time_since_epoch()).count()); }

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : ".";
    const std::string path = dir + "/probe.sav";
    std::vector<uint8_t> img(8192, 0x5a);

    // 1. one atomic write, and the flush of ps4_safe_io on top
    double w_sum = 0, w_max = 0, f_sum = 0, f_max = 0;
    const int N = 200;
    for (int i = 0; i < N; ++i) {
        img[0] = uint8_t(i);
        std::string err;
        const auto t = clk::now();
        if (!blt2_save_write_atomic(path, img.data(), img.size(), &err)) {
            std::printf("write failed: %s\n", err.c_str());
            return 1;
        }
        const double w = ms_since(t);
        w_sum += w;
        w_max = w > w_max ? w : w_max;
        const auto t2 = clk::now();
        const int fd = ::open(path.c_str(), O_RDONLY);
        ::fsync(fd);
        ::close(fd);
        const double f = ms_since(t2);
        f_sum += f;
        f_max = f > f_max ? f : f_max;
    }
    std::printf("atomic write of 8192 B x%d: mean %.3f ms, max %.3f ms; fsync of the same file: mean %.3f ms, max %.3f ms\n", N, w_sum / N, w_max,
                f_sum / N, f_max);

    // 2. a room-open burst through the real pending/async machinery, 3 bursts
    blt2_save_reset();
    blt2_save_configure(path, false);
    blt2_save_set_write_through(false);
    blt2_save_set_async(true);
    for (int burst = 1; burst <= 3; ++burst) {
        const auto t0 = clk::now();
        bool seen_pending = false;
        double t_pending = 0;
        int piece = 0;
        const uint64_t w0 = blt2_save_writes();
        for (int frame = 0; frame < 120; ++frame) {   // 120 frames: 35 with pieces, then quiet until the write
            if (frame < 35) {
                for (int k = 0; k < 9 && piece < 306; ++k, ++piece) {   // ~9 pieces per frame to reach ~306
                    img[1] = uint8_t(piece);
                    blt2_save_note_write(img.data(), uint32_t(img.size()));
                }
            }
            blt2_save_tick(now_ms());
            if (!seen_pending && blt2_save_pending()) {
                seen_pending = true;
                t_pending = ms_since(t0);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(16667));
            if (seen_pending && !blt2_save_pending()) {
                std::printf("burst %d: %d pieces; image not yet on disk for %.0f ms (first piece to the file in place; quiet wait %llu ms); writes +%llu\n",
                            burst, piece, ms_since(t0) - t_pending, (unsigned long long)kBlt2SaveQuietMs, (unsigned long long)(blt2_save_writes() - w0));
                break;
            }
        }
    }
    blt2_save_flush_sync();
    blt2_save_reset();
    std::remove(path.c_str());
    return 0;
}
