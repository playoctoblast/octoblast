// app20/tests/session_party/main.cpp -- [v3-r-app] V3-SWPARTY C1 (bomberman-lt2 docs/release/V3_SWPARTY_PLAN.md §5.1, SP-1;
// docs/V3_R_APP.md): the real session's assign_pads (session/party.cpp) against the Switch's pads, before the identity
// freeze. Eight SDL virtual game controllers stand in for the Switch's eight Npad slots: one name ("Switch Controller"),
// so one GUID, and no path (devkitPro SDL 2.28.5 reports exactly that for every slot). The real input document comes from
// the app's own writer (input_config_json, match_by_index = the Switch's).
//   1. C1: P2 joined with slot 2, P3 with slot 1 -> P1 = pad 0, P2 = pad 2, P3 = pad 1, no fallback;
//   2. the gap (controllers on lights 1 and 3 only, P2 pressed on light 3): P2 = pad 2, not the idle slot 1;
//   3. for contrast, the document a Switch wrote before C1 (each pad's name and GUID): every pad matches every player,
//      so P2 / P3 take the free pads in slot order (1, 2) whoever pressed (the bug C1 fixes).
// No ROM, no BIOS, no network: party_room_option + party_install read the document, party_open_controllers opens the
// virtual pads. Physical pads are kept out (SDL's IOKit / HIDAPI / MFI backends off at override priority, so the owner's
// gamepad on this Mac never becomes a slot).
#include <SDL.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/json.h"
#include "session/party.h"

namespace {

int g_fail = 0, g_checks = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_fail;                                                              \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
    }                                                                        \
  } while (0)

using namespace blt2::app;

std::string write_doc(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  f << text;
  return path;
}

// The session's view after opening the pads: pad_of_player and pad_fallback (party_stats_json)
struct Seen {
  std::vector<int64_t> pad_of;
  std::vector<bool> fallback;
  size_t pads = 0;
};

// One room session with `nv` virtual players reading `doc`, eight identical virtual pads attached; the pads present when
// the controllers open are `present` (slot indices; the rest are detached again before opening, so a gap stays empty)
Seen run(const std::string& doc_path, int nv, const std::vector<int>& present) {
  Seen s;
  std::string err;
  party_reset();
  CHECK(party_room_option(nv, doc_path, &err));
  CHECK(party_finish_options(&err));
  if (!party_install(&err)) {
    std::fprintf(stderr, "party_install: %s\n", err.c_str());
    CHECK(false);
    return s;
  }
  party_sdl_hints();
  if (SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) != 0) {
    std::fprintf(stderr, "SDL_InitSubSystem: %s\n", SDL_GetError());
    CHECK(false);
    return s;
  }
  std::string reply;
  for (int i = 0; i < 8; ++i) {
    CHECK(party_debug_command("party_vpad", "{\"op\":\"attach\",\"name\":\"Switch Controller\"}", &reply));
    CHECK(reply.find("\"ok\":true") != std::string::npos);
  }
  // detach the slots that are not present (from the highest device index down, so the others keep theirs)
  for (int i = 7; i >= 0; --i) {
    bool keep = false;
    for (int p : present) keep = keep || p == i;
    if (!keep) CHECK(SDL_JoystickDetachVirtual(i) == 0);
  }
  party_open_controllers();
  const std::string st = party_stats_json();
  json::Value v;
  CHECK(json::parse(st, v));
  for (const json::Value& x : v["pad_of_player"].items()) s.pad_of.push_back(x.as_int(-9));
  for (const json::Value& x : v["pad_fallback"].items()) s.fallback.push_back(x.as_bool(true));
  s.pads = v["pads"].size();
  std::fprintf(stderr, "[session_party] %s\n", st.c_str());
  party_close_controllers();
  party_reset();
  while (SDL_NumJoysticks() > 0) SDL_JoystickDetachVirtual(0);
  SDL_QuitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
  return s;
}

PartyMember member(int slot) {
  PartyMember m;
  m.pad_id = 200 + slot;
  m.pad_name = "Switch Controller";
  m.pad_index = slot;
  return m;
}

// [3.7 Q-TABLETKOL] ruling 450: a tablet's match in which P1's pad leaves and comes back. The document is the app's own; the touch controller's pad
// comes and goes as the desktop host attaches it (host_loop.cpp touch_pad_sync). `twins`: two pads of one make.
void tablet(const std::filesystem::path& dir, bool twins, bool idle_third) {
#if SDL_VERSION_ATLEAST(2, 24, 0)
  const char* const A = "Kishi";
  const char* const B = twins ? "Kishi" : "DualSense";
  CHECK(SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) == 0);
  auto attach = [](const char* name) {
    SDL_VirtualJoystickDesc d;
    SDL_zero(d);
    d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    d.naxes = SDL_CONTROLLER_AXIS_MAX;
    d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
    d.axis_mask = (1u << SDL_CONTROLLER_AXIS_MAX) - 1u;
    d.button_mask = (1u << SDL_CONTROLLER_BUTTON_MAX) - 1u;
    d.name = name;
    return SDL_JoystickGetDeviceInstanceID(SDL_JoystickAttachVirtualEx(&d));
  };
  auto detach = [](SDL_JoystickID id) {
    for (int i = 0; i < SDL_NumJoysticks(); ++i)
      if (SDL_JoystickGetDeviceInstanceID(i) == id) {
        SDL_JoystickDetachVirtual(i);
        return;
      }
  };
  auto info = [](int i) {
    PadInfo p;
    char g[64];
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i), g, sizeof g);
    p.id = SDL_JoystickGetDeviceInstanceID(i);
    p.index = i;
    p.name = SDL_GameControllerNameForIndex(i);
    p.guid = g;
    return p;
  };
  auto pump = [] {
    SDL_Event e;
    while (SDL_PollEvent(&e)) party_handle_event(e);
  };
  std::string last;
  auto player = [&](size_t p) -> std::string {   // the pad's name and its slot, "" = none
    json::Value v;
    last = party_stats_json();
    CHECK(json::parse(last, v));
    const int64_t s = v["pad_of_player"].items().at(p - 1).as_int(-9);
    return s < 0 ? std::string() : v["pads"].items().at(size_t(s)).as_string();
  };
  const SDL_JoystickID a = attach(A), b = attach(B);
  if (idle_third) attach("Idle");
  PadInfo first = info(0), second = info(1);
  CHECK(twins == (first.guid == second.guid));
  first.name = blt2::kTouchPadDeviceName;   // as app_state.cpp write_party_input_config
  PartyMember guest;
  guest.pad_id = second.id;
  guest.pad_name = second.name;
  guest.pad_guid = second.guid;
  guest.pad_index = 1;
  const std::string doc = input_config_json(KeyBindings{}.to_env_string(), PlayerPads{}, {PartyMember{}, guest}, &first, {"Ayse", "Oyuncu 2"}, false);
  std::string err;
  party_reset();
  CHECK(party_room_option(1, write_doc((dir / "tablet.json").string(), doc), &err));
  CHECK(party_finish_options(&err) && party_install(&err));
  party_open_controllers();
  pump();
  json::Value v;
  CHECK(json::parse(party_stats_json(), v) && v["pad_of_player"].items().at(0).as_int(-9) == 0 && v["pad_of_player"].items().at(1).as_int(-9) == 1);
  const std::string touch = blt2::kTouchPadDeviceName;
  detach(a);
  pump();
  SDL_JoystickID t = attach(touch.c_str());
  pump();
  CHECK(player(1) == touch && player(2) == B);   // an idle third pad does not keep P1 either
  const SDL_JoystickID a2 = attach(A);
  pump();
  CHECK(player(1) == touch && player(2) == B);
  detach(t);
  pump();
  CHECK(player(1) == A && player(2) == B);
  // the host's own words for "let go of P1's pad" (Hep açık chosen in the match), and the pad offered again
  t = attach(touch.c_str());
  pump();
  SDL_Event gone{};
  gone.type = SDL_CONTROLLERDEVICEREMOVED;
  gone.cdevice.which = a2;
  party_handle_event(gone);
  CHECK(player(1) == touch && player(2) == B);
  detach(t);
  pump();
  for (int i = 0; i < SDL_NumJoysticks(); ++i) {
    SDL_Event add{};
    add.type = SDL_CONTROLLERDEVICEADDED;
    add.cdevice.which = i;
    party_handle_event(add);
  }
  CHECK(player(1) == A && player(2) == B);
  // both away; the guest's comes back first
  if (!twins && !idle_third) {
    detach(a2);
    detach(b);
    pump();
    t = attach(touch.c_str());
    pump();
    attach(A);   // P1's comes first: the session seats the guest with it, P1 stays on touch (seats_follow waits for the second one)
    pump();
    CHECK(player(1) == touch && player(2) == A);
    attach(B);
    pump();
    CHECK(player(1) == touch && player(2) == B);
    detach(t);
    pump();
    CHECK(player(1) == A && player(2) == B);
  }
  if (g_fail) std::fprintf(stderr, "[session_party] tablet twins %d third %d: %s\n", int(twins), int(idle_third), last.c_str());
  party_close_controllers();
  party_reset();
  while (SDL_NumJoysticks() > 0) SDL_JoystickDetachVirtual(0);
  SDL_QuitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
#endif
}

}  // namespace

int main() {
  // physical pads stay out at override priority (party_sdl_hints sets IOKIT / HIDAPI at normal priority after this)
  SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI, "0", SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority("SDL_JOYSTICK_IOKIT", "0", SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority("SDL_JOYSTICK_MFI", "0", SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority("SDL_JOYSTICK_RAWINPUT", "0", SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority("SDL_JOYSTICK_WGI", "0", SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority("SDL_XINPUT_ENABLED", "0", SDL_HINT_OVERRIDE);
  if (SDL_Init(SDL_INIT_EVENTS) != 0) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
#if !SDL_VERSION_ATLEAST(2, 24, 0)
  std::printf("session_party: SDL < 2.24 has no virtual joysticks: skipped\n");
  SDL_Quit();
  return 77;
#endif
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("blt2_session_party_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  PadInfo first;
  first.id = 200;
  first.index = 0;
  first.name = "Switch Controller";
  const std::string kb = KeyBindings{}.to_env_string();

  // 1. C1's document: P2 = slot 2, P3 = slot 1
  {
    const std::vector<PartyMember> members = {PartyMember{}, member(2), member(1)};
    const std::string doc = input_config_json(kb, PlayerPads{}, members, &first, {"Ayse", "Oyuncu 2", "Oyuncu 3"}, true);
    const Seen s = run(write_doc((dir / "c1.json").string(), doc), 2, {0, 1, 2, 3, 4, 5, 6, 7});
    CHECK(s.pads == 8);
    CHECK(s.pad_of == (std::vector<int64_t>{0, 2, 1}));
    CHECK(s.fallback == (std::vector<bool>{false, false, false}));
  }
  // 2. the gap (ACIK SP-1's ≥12 case): a controller on light 1 and light 3 only; P2 pressed on light 3 (slot 2). SDL on
  //    the Switch reports all eight slots whether a controller is there or not (it never removes one), so the session
  //    opens eight pads and slot 1 is an idle one: P2 must get slot 2, not the idle slot 1
  {
    const std::vector<PartyMember> members = {PartyMember{}, member(2)};
    const std::string c1 = input_config_json(kb, PlayerPads{}, members, &first, {"Ayse", "Oyuncu 2"}, true);
    const Seen s = run(write_doc((dir / "gap.json").string(), c1), 1, {0, 1, 2, 3, 4, 5, 6, 7});
    CHECK(s.pad_of == (std::vector<int64_t>{0, 2}));
    CHECK(s.fallback == (std::vector<bool>{false, false}));
    const std::string pre = input_config_json(kb, PlayerPads{}, members, &first, {"Ayse", "Oyuncu 2"}, false);
    const Seen q = run(write_doc((dir / "gap_pre_c1.json").string(), pre), 1, {0, 1, 2, 3, 4, 5, 6, 7});
    CHECK(q.pad_of == (std::vector<int64_t>{0, 1}));   // before C1: the idle slot 1, P2 cannot play (SP-1)
  }
  // 3. before C1 (the contrast): each player's match was the pad's name / GUID, identical for all eight
  {
    const std::vector<PartyMember> members = {PartyMember{}, member(2), member(1)};
    const std::string doc = input_config_json(kb, PlayerPads{}, members, &first, {"Ayse", "Oyuncu 2", "Oyuncu 3"}, false);
    const Seen s = run(write_doc((dir / "pre_c1.json").string(), doc), 2, {0, 1, 2, 3, 4, 5, 6, 7});
    CHECK(s.pad_of == (std::vector<int64_t>{0, 1, 2}));   // slot order, not who pressed: SP-1
  }
  tablet(dir, false, false);   // [3.7 Q-TABLETKOL]
  tablet(dir, false, true);
  tablet(dir, true, false);
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  SDL_Quit();
  std::printf("session_party: %d checks, %d failed\n", g_checks, g_fail);
  return g_fail == 0 ? 0 : 1;
}
