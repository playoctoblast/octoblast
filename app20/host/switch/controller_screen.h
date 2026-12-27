// app20/host/switch/controller_screen.h -- [3.7 X-KONSOL H-118] the system's controller screen beside a running room game.
//
// devkitPro's SDL 2.28 opens the system's controller screen (hidLaShowControllerSupportForSystem) from inside SDL_PollEvent when a
// controller's kind changes outside handheld mode, e.g. a Joy-Con taken off. The call returns when the player closes the screen: 5, 13 and
// 20 s in the console logs of 2 Dec. The process is not suspended meanwhile (libnx's default focus mode suspends for HOME and sleep only;
// the wm_net thread kept running), only the thread that called: the loop that emulates, so after 5 s the room dropped this station.
// The call is link-wrapped (CMakeLists.txt). While a game runs that cannot pause (a room's, a watched or returned one) the screen is shown
// from a thread of its own and SDL gets its answer at once: the game, its network and the picture go on behind it, as in any online game.
// SDL ignores the result and reads the controllers again on every pump, so the choice made there reaches it as a later change; a change
// while the screen is up, or right after it closed (the choice itself), does not open a second one. Everywhere else the call is as before
// (a game that can pause stands still behind the screen, which is right). NRO name token "ctrlblock": as before everywhere (the way back).
// Portable but for the thread and the wrap (host test: test_controller_screen).
#pragma once

#include <functional>

namespace blt2::switch_host::controller_screen {

constexpr double kQuietAfterS = 2.0;   // changes this long after the screen closed are its own result

// the host, once per frame: does a game run that cannot pause?
void set_beside(bool on);
// the screen is up on its thread now (the voice treats it as the system keyboard: no open microphone behind it)
bool open();
// the app ends: waits until the screen is gone (its thread must not outlive main())
void shutdown();

// the wrap's body: `show` blocks until the screen is closed and returns its result
int request(std::function<int()> show);

}  // namespace blt2::switch_host::controller_screen
