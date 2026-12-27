// ps4/tests/pad_test.cpp -- [3.5 PS4-9] host unit test of ps4/src/ps4_pad.h: the DualShock 4 mapping table and string, run through the
// host's SDL with TWO virtual joysticks that look like the console's driver (17 buttons, 6 axes, 1 hat), every button and axis one at a
// time; the trigger's rest value; the stylus path (right stick + R2) of the Switch's docked_stylus.h fed from the mapped pad; and the
// "only P1 drives the menus" rule of swparty.h for two pads. The console's own automatic mapping cannot run on the Mac: the test adds a
// stand-in for it first (OPTIONS = back, touch-pad = start, as the driver says) and checks that the Octoblast mapping replaces it.
// Build (from the repo root):
//   c++ -std=c++20 -O1 -Wall -Wextra -Iapp20 -Ips4/src ps4/tests/pad_test.cpp app20/host/switch/docked_stylus.cpp $(sdl2-config --cflags --libs) -o pad_test
#include "ps4_pad.h"

#include <SDL.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "host/switch/docked_stylus.h"
#include "host/switch/swparty.h"

using namespace blt2::ps4pad;
namespace stylus = blt2::switch_host::stylus;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);                      \
            ++g_fail;                                                             \
        }                                                                         \
    } while (0)

bool contains(const std::string& s, const std::string& t) { return s.find(t) != std::string::npos; }

void test_table() {
    CHECK(kRowCount == 20);
    std::set<std::string> names;
    std::set<std::string> sources;
    for (const Row& r : kRows) {
        CHECK(names.insert(r.sdl_name).second);   // one row per SDL control
        CHECK(sources.insert(std::string(1, r.kind) + std::to_string(r.index)).second);   // one source per row
        CHECK(r.kind == 'b' ? (r.index >= 0 && r.index < kButtonCount) : (r.index >= 0 && r.index < kAxisCount));
    }
    // the five facts of this job's table: OPTIONS is start, the touch-pad click is back, cross is a, circle is b, R2 is an axis
    CHECK(std::string(kRows[4].sdl_name) == "start" && kRows[4].index == kOptions && kRows[4].kind == 'b');
    CHECK(std::string(kRows[5].sdl_name) == "back" && kRows[5].index == kTouchpadClick && kRows[5].kind == 'b');
    CHECK(std::string(kRows[0].sdl_name) == "a" && kRows[0].index == kCross && std::string(kRows[1].sdl_name) == "b" && kRows[1].index == kCircle);
    CHECK(std::string(kRows[19].sdl_name) == "righttrigger" && kRows[19].kind == 'a' && kRows[19].index == kR2Axis);
    // the digital L2 / R2 and the dummy guide button are not mapped
    for (const Row& r : kRows) CHECK(!(r.kind == 'b' && (r.index == kL2 || r.index == kR2 || r.index == kGuideDummy)));
    CHECK(mapping_string("0123") ==
          "0123,PS4 DualShock 4 (Octoblast),a:b0,b:b1,x:b2,y:b3,start:b4,back:b6,leftstick:b7,rightstick:b8,leftshoulder:b9,"
          "rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,righty:a3,lefttrigger:a4,"
          "righttrigger:a5,");
    CHECK(mapping_string(nullptr).rfind(",PS4 DualShock 4", 0) == 0);
    // the stylus touch key
    CHECK(touch_key_value(0, false) == 0 && touch_key_value(0, true) == 32767 && touch_key_value(20000, false) == 20000);
    CHECK(!touch_key_held(0, false) && !touch_key_held(kTouchPress, false) && touch_key_held(kTouchPress + 1, false) && touch_key_held(0, true));
    CHECK(kTouchPress == stylus::kTriggerPress);   // the same level as docked_stylus
}

struct VPad {
    int device_index = -1;
    SDL_Joystick* joy = nullptr;
    SDL_GameController* gc = nullptr;
    SDL_JoystickID id = -1;
};

VPad attach() {
    VPad p;
    p.device_index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, kAxisCount, kButtonCount, kHatCount);
    return p;
}

void drain() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
    }
}

SDL_GameControllerButton button_of(const char* name) { return SDL_GameControllerGetButtonFromString(name); }
SDL_GameControllerAxis axis_of(const char* name) { return SDL_GameControllerGetAxisFromString(name); }

int pressed_count(SDL_GameController* gc) {
    int n = 0;
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b) n += SDL_GameControllerGetButton(gc, SDL_GameControllerButton(b)) ? 1 : 0;
    return n;
}

void test_sdl() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
    if (SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        std::printf("pad_test: SDL_Init failed: %s\n", SDL_GetError());
        ++g_fail;
        return;
    }
    VPad a = attach(), b = attach();
    CHECK(a.device_index >= 0 && b.device_index >= 0 && a.device_index != b.device_index);
    if (a.device_index < 0 || b.device_index < 0) return;
    a.joy = SDL_JoystickOpen(a.device_index);
    b.joy = SDL_JoystickOpen(b.device_index);
    CHECK(a.joy && b.joy && SDL_JoystickNumButtons(a.joy) == kButtonCount && SDL_JoystickNumAxes(a.joy) == kAxisCount && SDL_JoystickNumHats(a.joy) == kHatCount);
    char guid[64] = {};
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(a.device_index), guid, sizeof guid);
    // a stand-in for the console driver's own mapping (back = OPTIONS b4, start = touch-pad b6): what Octoblast replaces
    const std::string driver = std::string(guid) + ",Sony DualShock 4 V2 (driver),a:b0,b:b1,x:b2,y:b3,back:b4,start:b6,leftstick:b7,rightstick:b8,"
                               "leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,righty:a3,"
                               "lefttrigger:a4,righttrigger:a5,";
    CHECK(SDL_GameControllerAddMapping(driver.c_str()) >= 0);
    CHECK(SDL_GameControllerAddMapping(mapping_string(guid).c_str()) >= 0);
    a.gc = SDL_GameControllerOpen(a.device_index);
    b.gc = SDL_GameControllerOpen(b.device_index);
    CHECK(a.gc && b.gc);
    if (!a.gc || !b.gc) return;
    a.id = SDL_JoystickInstanceID(a.joy);
    b.id = SDL_JoystickInstanceID(b.joy);
    CHECK(a.id != b.id);
    char* m = SDL_GameControllerMapping(a.gc);
    const std::string mapping = m ? m : "";
    SDL_free(m);
    CHECK(contains(mapping, "start:b4") && contains(mapping, "back:b6") && !contains(mapping, "back:b4"));   // ours won over the stand-in
    CHECK(contains(mapping, "PS4 DualShock 4 (Octoblast)"));
    SDL_JoystickUpdate();
    drain();

    // every button, one at a time, on pad A: exactly its SDL button (state and events), nothing on pad B
    for (const Row& r : kRows) {
        if (r.kind != 'b') continue;
        const SDL_GameControllerButton want = button_of(r.sdl_name);
        CHECK(want != SDL_CONTROLLER_BUTTON_INVALID);
        SDL_JoystickSetVirtualButton(a.joy, r.index, 1);
        SDL_JoystickUpdate();
        int downs = 0, wrong = 0;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                if (ev.cbutton.which == a.id && ev.cbutton.button == want) ++downs;
                else ++wrong;
            }
        }
        if (downs != 1 || wrong != 0) std::printf("  button row %s (%s): downs %d wrong %d\n", r.sdl_name, r.label, downs, wrong);
        CHECK(downs == 1 && wrong == 0);
        CHECK(SDL_GameControllerGetButton(a.gc, want) == 1 && pressed_count(a.gc) == 1 && pressed_count(b.gc) == 0);
        SDL_JoystickSetVirtualButton(a.joy, r.index, 0);
        SDL_JoystickUpdate();
        int ups = 0;
        while (SDL_PollEvent(&ev)) ups += ev.type == SDL_CONTROLLERBUTTONUP && ev.cbutton.which == a.id && ev.cbutton.button == want ? 1 : 0;
        CHECK(ups == 1 && pressed_count(a.gc) == 0);
    }
    // the same on pad B (a second controller is its own instance)
    SDL_JoystickSetVirtualButton(b.joy, kCross, 1);
    SDL_JoystickUpdate();
    SDL_Event ev;
    int b_downs = 0;
    while (SDL_PollEvent(&ev)) b_downs += ev.type == SDL_CONTROLLERBUTTONDOWN && ev.cbutton.which == b.id && ev.cbutton.button == SDL_CONTROLLER_BUTTON_A ? 1 : 0;
    CHECK(b_downs == 1 && SDL_GameControllerGetButton(b.gc, SDL_CONTROLLER_BUTTON_A) == 1 && pressed_count(a.gc) == 0);
    SDL_JoystickSetVirtualButton(b.joy, kCross, 0);
    SDL_JoystickUpdate();
    drain();
    // the digital L2 / R2 (b15, b16) and the hat are no game-controller buttons: nothing happens
    SDL_JoystickSetVirtualButton(a.joy, kL2, 1);
    SDL_JoystickSetVirtualButton(a.joy, kR2, 1);
    SDL_JoystickSetVirtualHat(a.joy, 0, SDL_HAT_UP);
    SDL_JoystickUpdate();
    CHECK(pressed_count(a.gc) == 0);
    CHECK(SDL_JoystickGetButton(a.joy, kR2) == 1);   // the raw button is there for the stylus fallback
    SDL_JoystickSetVirtualButton(a.joy, kL2, 0);
    SDL_JoystickSetVirtualButton(a.joy, kR2, 0);
    SDL_JoystickSetVirtualHat(a.joy, 0, SDL_HAT_CENTERED);
    SDL_JoystickUpdate();

    // the sticks: full deflection both ways on every stick axis, centre = 0
    for (const Row& r : kRows) {
        if (r.kind != 'a' || r.index > kRY) continue;
        const SDL_GameControllerAxis ax = axis_of(r.sdl_name);
        CHECK(ax != SDL_CONTROLLER_AXIS_INVALID);
        SDL_JoystickSetVirtualAxis(a.joy, r.index, 32767);
        SDL_JoystickUpdate();
        CHECK(SDL_GameControllerGetAxis(a.gc, ax) >= 32700);
        SDL_JoystickSetVirtualAxis(a.joy, r.index, -32767);
        SDL_JoystickUpdate();
        CHECK(SDL_GameControllerGetAxis(a.gc, ax) <= -32700);
        SDL_JoystickSetVirtualAxis(a.joy, r.index, 0);
        SDL_JoystickUpdate();
        CHECK(std::abs(SDL_GameControllerGetAxis(a.gc, ax)) <= 1);
        CHECK(SDL_GameControllerGetAxis(b.gc, ax) == 0);
    }
    // the triggers: the driver's rest value is -32767 (an unpressed trigger must read 0), pressed 32767; half way is half
    for (int t : {kL2Axis, kR2Axis}) {
        const SDL_GameControllerAxis ax = axis_of(t == kL2Axis ? "lefttrigger" : "righttrigger");
        SDL_JoystickSetVirtualAxis(a.joy, t, -32767);
        SDL_JoystickUpdate();
        CHECK(SDL_GameControllerGetAxis(a.gc, ax) <= 1);
        CHECK(!touch_key_held(SDL_GameControllerGetAxis(a.gc, ax), SDL_JoystickGetButton(a.joy, kR2)));
        SDL_JoystickSetVirtualAxis(a.joy, t, 32767);
        SDL_JoystickUpdate();
        CHECK(SDL_GameControllerGetAxis(a.gc, ax) >= 32700);
        SDL_JoystickSetVirtualAxis(a.joy, t, 0);
        SDL_JoystickUpdate();
        const int half = SDL_GameControllerGetAxis(a.gc, ax);
        CHECK(half > 15000 && half < 17500);
        SDL_JoystickSetVirtualAxis(a.joy, t, -32767);
        SDL_JoystickUpdate();
    }
    // a pressed R2 reads as held; the raw button alone is enough too
    SDL_JoystickSetVirtualAxis(a.joy, kR2Axis, 32767);
    SDL_JoystickUpdate();
    CHECK(touch_key_held(SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), false));
    SDL_JoystickSetVirtualAxis(a.joy, kR2Axis, -32767);
    SDL_JoystickSetVirtualButton(a.joy, kR2, 1);
    SDL_JoystickUpdate();
    CHECK(touch_key_held(SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), SDL_JoystickGetButton(a.joy, kR2) != 0));
    SDL_JoystickSetVirtualButton(a.joy, kR2, 0);
    SDL_JoystickUpdate();

    // the stylus: the right stick walks the point, R2 touches. 1 s of full right + down at 60 Hz, then R2 down for 3 frames, up
    stylus::State st;
    int downs = 0, moves = 0, ups = 0;
    SDL_JoystickSetVirtualAxis(a.joy, kRX, 32767);
    SDL_JoystickSetVirtualAxis(a.joy, kRY, 32767);
    SDL_JoystickUpdate();
    for (int f = 0; f < 60; ++f) {
        const stylus::Step s = stylus::step(st, SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_RIGHTX), SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_RIGHTY),
                                            touch_key_value(SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), SDL_JoystickGetButton(a.joy, kR2) != 0), 1.0f / 60.0f);
        CHECK(s.ev == stylus::TouchEvent::None);   // no R2: a moving point does not touch
    }
    CHECK(stylus::ds_x(st) == 255 && stylus::ds_y(st) == 191);   // 180 px/s: past the corner in 1 s, clamped
    SDL_JoystickSetVirtualAxis(a.joy, kRX, -32767);
    SDL_JoystickSetVirtualAxis(a.joy, kRY, 0);
    SDL_JoystickSetVirtualAxis(a.joy, kR2Axis, 32767);
    SDL_JoystickUpdate();
    for (int f = 0; f < 3; ++f) {
        const stylus::Step s = stylus::step(st, SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_RIGHTX), SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_RIGHTY),
                                            touch_key_value(SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), false), 1.0f / 60.0f);
        downs += s.ev == stylus::TouchEvent::Down;
        moves += s.ev == stylus::TouchEvent::Move;
    }
    CHECK(downs == 1 && moves == 2 && st.touching && stylus::ds_x(st) < 255 && stylus::ds_x(st) > 240);   // a Down on the press, then Moves
    SDL_JoystickSetVirtualAxis(a.joy, kR2Axis, -32767);
    SDL_JoystickSetVirtualAxis(a.joy, kRX, 0);
    SDL_JoystickUpdate();
    const stylus::Step up = stylus::step(st, 0, 0, touch_key_value(SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), false), 1.0f / 60.0f);
    ups += up.ev == stylus::TouchEvent::Up;
    CHECK(ups == 1 && !st.touching);
    // a touch that is held when the match stops owning the input is released by release()
    SDL_JoystickSetVirtualAxis(a.joy, kR2Axis, 32767);
    SDL_JoystickUpdate();
    CHECK(stylus::step(st, 0, 0, touch_key_value(SDL_GameControllerGetAxis(a.gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), false), 0.016f).ev == stylus::TouchEvent::Down);
    CHECK(stylus::release(st).ev == stylus::TouchEvent::Up && !st.touching && stylus::release(st).ev == stylus::TouchEvent::None);
    SDL_JoystickSetVirtualAxis(a.joy, kR2Axis, -32767);
    SDL_JoystickSetVirtualAxis(a.joy, kRY, 0);
    SDL_JoystickUpdate();

    SDL_GameControllerClose(a.gc);
    SDL_GameControllerClose(b.gc);
    SDL_JoystickClose(a.joy);
    SDL_JoystickClose(b.joy);
    SDL_JoystickDetachVirtual(a.device_index);
    SDL_JoystickDetachVirtual(b.device_index);
    SDL_Quit();
}

// "only P1 drives the menus" with two pads: the Parti board, a room with local players and a Parti Modu match use pad 0 only
void test_p1_only() {
    using namespace blt2::switch_host::swparty;
    MenuPads m;
    CHECK(nav_pads(m, 2) == 2 && pad_drives_menus(m, false));   // ordinary menus: every pad navigates
    m.party_board = true;
    CHECK(nav_pads(m, 2) == 1 && nav_pads(m, 0) == 0 && pad_drives_menus(m, true) && !pad_drives_menus(m, false));
    m = MenuPads{};
    m.party_room = true;
    CHECK(nav_pads(m, 4) == 1 && !pad_drives_menus(m, false));
    m = MenuPads{};
    m.party_match = true;
    CHECK(nav_pads(m, 2) == 1 && !pad_drives_menus(m, false) && pad_drives_menus(m, true));
}

}  // namespace

int main() {
    test_table();
    test_p1_only();
    test_sdl();
    if (g_fail) {
        std::printf("pad_test: %d FAILURES\n", g_fail);
        return 1;
    }
    std::printf("pad_test: OK (0 failures)\n");
    return 0;
}
