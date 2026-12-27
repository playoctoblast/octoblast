// ps4/tests/filter_host_test.cpp -- [3.7 Y-OYUNFILTRE] ruling 379: the PS4's display filter chosen from the in-game menu (ps4_filter_host.h on the
// Mac, SDL's software renderer, the CPU route: the GPU programs are the console's). A check beside a game never adds the emulation load of a menu
// check, whatever state the game is in (played, paused, the relay waiting), measures only the played frames and keeps the filter that was on when it
// fails; a check with no game on screen keeps its load. Run by ps4/tools/host_tests.sh.
#include <SDL.h>

#include <cstdio>
#include <string>
#include <vector>

#include "ps4_filter_host.h"

using blt2::DisplayFilter;
using Rep = blt2::app::DisplayFilterReport::Kind;

static int fails = 0;
#define CHECK(c)                                                          \
    do {                                                                  \
        if (!(c)) {                                                       \
            ++fails;                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);      \
        }                                                                 \
    } while (0)

int main() {
    SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* win = SDL_CreateWindow("filter_host_test", 0, 0, 1920, 1080, SDL_WINDOW_HIDDEN);
    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        std::printf("renderer: %s\n", SDL_GetError());
        return 1;
    }
    std::vector<uint32_t> px(2 * 256 * 192);
    blt2::switch_host::fcheck::fill_busy_frame(px.data());
    int flushes_in_game = 0, lines = 0, passed = 0, failed = 0;
    bool game = false;
    ps4filter::FilterHost h;
    h.init(ren, DisplayFilter::Standard, 0.0,
           [&](Rep k, DisplayFilter, double, const std::string&) {
               passed += k == Rep::CheckPassed;
               failed += k == Rep::CheckFailed;
           },
           [&](bool flush, const std::string&) {
               ++lines;
               flushes_in_game += flush && game;
           });
    double now = 0;
    uint64_t ds = 0;
    double max_load = 0;
    const auto frames = [&](int n, double fps, bool shown, bool live, double local_ms) {
        for (int i = 0; i < n; ++i) {
            now += 1.0 / fps;
            if (live) ++ds;
            ps4filter::FilterHost::DrawIn in;
            in.rect = blt2::UiRect{600, 0, 256, 384};   // a small rect: the software renderer need not scale far
            in.ds_visible = shown;
            in.stepping = live;
            if (shown) {
                in.session = &px;
                in.top = px.data();
                in.bottom = px.data() + 256 * 192;
                in.frames = ds;
            }
            h.draw(in);
            game = shown;
            max_load = std::max(max_load, h.check_load());
            blt2::present::FrameSample s;
            s.now_s = now;
            s.session = shown;
            s.session_live = live;
            s.session_frames = ds;
            s.local_ms = local_ms;
            h.after_present(s);
        }
    };
    // a played game: every offered filter in turn, no load of ours, saved after 3.5 s of its frames
    frames(60, 59.83, true, true, 8.0);
    int want = 0;
    for (DisplayFilter f : {DisplayFilter::Crt, DisplayFilter::Xbrz}) {
        h.request(f, true, now);
        frames(60 * 4, 59.83, true, true, 9.0);
        CHECK(h.shown() == f && !h.checking() && passed == ++want);
    }
    CHECK(max_load == 0);
    // paused behind the menu, or the room waiting for a late player: nothing is added, nothing is decided
    h.request(DisplayFilter::Crt, true, now);
    frames(60 * 20, 60.0, true, false, 3.0);
    CHECK(h.checking() && h.guard().check_held() && max_load == 0);
    // the game goes on and this console is too slow with it: the filter of before again, with the failed message
    frames(60 * 4, 48.0, true, true, 20.8);
    CHECK(!h.checking() && h.shown() == DisplayFilter::Xbrz && failed == 1);
    // a room slowed by somebody else: not this console's fault
    h.request(DisplayFilter::Crt, true, now);
    frames(60 * 4, 48.0, true, true, 9.0);
    CHECK(h.shown() == DisplayFilter::Crt && passed == 3);
    CHECK(max_load == 0);
    CHECK(flushes_in_game == 0);
    // a menu (no game on screen): the check's own load, as before
    h.session_ended(nullptr, nullptr);
    h.request(DisplayFilter::Xbrz, true, now);
    frames(60 * 4, 60.0, false, false, 14.0);
    CHECK(max_load > 5.0 && h.shown() == DisplayFilter::Xbrz && passed == 4);
    h.shutdown();
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    std::printf("filter_host_test: %s (%d log lines)\n", fails ? "FAILED" : "OK", lines);
    return fails ? 1 : 0;
}
