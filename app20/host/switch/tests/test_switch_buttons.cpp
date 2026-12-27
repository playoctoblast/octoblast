// app20/host/switch/tests/test_switch_buttons.cpp -- v3 Switch polish: the Switch's button roles and its voice
// push-to-talk default (switch_buttons.h). Owner instruction: the push-to-talk key must not be ZR (the docked touch key).
#include "switch_buttons.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using namespace blt2::switch_host::buttons;

// the app's PadBindings shape (app/app_api.h), defaults included, so game_map_of is tested on the same member names
struct FakePadBindings {
  std::string a = "b", b = "a", x = "y", y = "x", l = "leftshoulder", r = "rightshoulder", start = "start", select = "back";
  std::string movement = "both";
};

void default_roles() {
  const GameMap g = game_map_of(FakePadBindings{});
  CHECK(role_of("righttrigger", g) == Role::Stylus);   // ZR: the docked touch key
  CHECK(role_of("back", g) == Role::TabMenu);          // −: the Tab menu chord (also DS Select)
  CHECK(role_of("b", g) == Role::Game);                // A (east) = DS A
  CHECK(role_of("a", g) == Role::Game);                // B (south) = DS B
  CHECK(role_of("x", g) == Role::Game && role_of("y", g) == Role::Game);
  CHECK(role_of("leftshoulder", g) == Role::Game && role_of("rightshoulder", g) == Role::Game);
  CHECK(role_of("start", g) == Role::Game);
  CHECK(role_of("dpup", g) == Role::Game && role_of("dpright", g) == Role::Game);
  CHECK(role_of("lefttrigger", g) == Role::Free);      // ZL: free in the default map
  CHECK(role_of("leftstick", g) == Role::Free && role_of("rightstick", g) == Role::Free);
  CHECK(role_of("guide", g) == Role::System);
}

void dpad_free_with_stick_movement() {
  FakePadBindings p;
  p.movement = "lstick";
  const GameMap g = game_map_of(p);
  CHECK(role_of("dpleft", g) == Role::Free);           // sdl_io_switch.cpp move_mode 2: the D-pad does not move
  p.movement = "dpad";
  CHECK(role_of("dpleft", game_map_of(p)) == Role::Game);
}

void voice_default_is_zl_never_zr() {
  const GameMap g = game_map_of(FakePadBindings{});
  CHECK(std::string(kVoicePttDefault) == "lefttrigger");
  CHECK(std::string(kVoicePttDefault) != kStylusTouchButton);
  CHECK(role_of(kVoicePttDefault, g) == Role::Free);
  CHECK(std::strcmp(switch_label(kVoicePttDefault), "ZL") == 0);
  CHECK(std::strcmp(switch_label(kStylusTouchButton), "ZR") == 0);
  // the shared (desktop) default "righttrigger" is ZR on the Switch: the Switch uses ZL instead
  CHECK(voice_ptt_for_switch("righttrigger", g) == "lefttrigger");
  // a free button the player chose stays
  CHECK(voice_ptt_for_switch("leftstick", g) == "leftstick");
  CHECK(voice_ptt_for_switch("lefttrigger", g) == "lefttrigger");
  // a game key, the Tab chord, the system button, junk or nothing: the default
  CHECK(voice_ptt_for_switch("b", g) == "lefttrigger");
  CHECK(voice_ptt_for_switch("back", g) == "lefttrigger");
  CHECK(voice_ptt_for_switch("guide", g) == "lefttrigger");
  CHECK(voice_ptt_for_switch("misc1", g) == "lefttrigger");
  CHECK(voice_ptt_for_switch("", g) == "lefttrigger");
}

void voice_none_when_zl_is_taken() {
  FakePadBindings p;
  p.l = "lefttrigger";                                 // a map that puts DS L on ZL (hand-edited settings)
  const GameMap g = game_map_of(p);
  CHECK(role_of("lefttrigger", g) == Role::Game);
  CHECK(voice_ptt_for_switch("righttrigger", g).empty());   // never ZR, never a game key: none
  CHECK(voice_ptt_for_switch("rightstick", g) == "rightstick");
}

void labels() {
  CHECK(std::strcmp(switch_label("b"), "A") == 0);    // SDL's positional "b" is the Switch's A
  CHECK(std::strcmp(switch_label("a"), "B") == 0);
  CHECK(std::strcmp(switch_label("x"), "Y") == 0 && std::strcmp(switch_label("y"), "X") == 0);
  CHECK(std::strcmp(switch_label("leftshoulder"), "L") == 0 && std::strcmp(switch_label("rightshoulder"), "R") == 0);
  CHECK(std::strcmp(switch_label("nonsense"), "?") == 0);
  CHECK(std::strcmp(role_name(Role::Stylus), "stylus") == 0);
}

}  // namespace

int main() {
  default_roles();
  dpad_free_with_stick_movement();
  voice_default_is_zl_never_zr();
  voice_none_when_zl_is_taken();
  labels();
  if (g_fail) {
    std::fprintf(stderr, "switch_buttons: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("switch_buttons: OK\n");
  return 0;
}
