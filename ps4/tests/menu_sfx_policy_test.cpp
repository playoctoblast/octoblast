// ps4/tests/menu_sfx_policy_test.cpp -- [3.7 Y-PS4IZLE] the PS4's menu sound device (ps4/src/ps4_menu_sfx.h), on this Mac.
//
//   policy   when the host opens its own device: the console (on), the unattended measurement (off), the TEST word portreopen (off),
//            the desk twin under an automation port (off unless BLT2_MENU_SFX=1);
//   grain    the menu device's grain equals the game device's (session/sdl_io.cpp want.samples, read from the source file);
//   ports    one program life on the console model of 3.5 PS4-SES-PORT (the REAL port keeping of the patched SDL driver,
//            ps4/src/sdl_ps4_portkeep.c, on a fake port table whose 9th MAIN open is refused): 12 lobbies with menu sounds and 12
//            games, the menu device closed before each game (start_session) and opened again after it: ONE console open in all,
//            no refusal; a menu device that asked another grain (the old 512) would close the kept port and open new ones until
//            the console refuses (the reason the grain must match).
// Run from the repository root: menu_sfx_policy_test
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ps4_menu_sfx.h"

namespace sdlfake {
int opens = 0, closes = 0, refusals = 0;
int32_t next_index = 7;
constexpr int kMainPorts = 8 - 1;   // one MAIN port is the voice room output's (kept for the process, ps4_voice_dev.h)
int32_t open_port(unsigned, unsigned) {
  if (opens >= kMainPorts) {
    ++refusals;
    return int32_t(0x80260005);
  }
  ++opens;
  return int32_t(0x20000000 + next_index--);
}
int32_t close_port(int32_t) {
  ++closes;   // returns 0 and gives nothing back (the console's behaviour, 2 Dec 2026)
  return 0;
}
void logf(const char*, ...) {}
}  // namespace sdlfake
#define PS4PK_OPEN(len, param) sdlfake::open_port((len), (param))
#define PS4PK_CLOSE(h) sdlfake::close_port(h)
#define PS4PK_LOG(...) sdlfake::logf(__VA_ARGS__)
#define PS4PK_KEEP() 1
#define PS4PK_SILENCE(h) (void)(h)
#include "sdl_ps4_portkeep.c"

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_fail;
}

using blt2::ps4sfx::device_policy;
using blt2::ps4sfx::Off;

void t_policy() {
  std::printf("== policy\n");
  check(device_policy(true, false, nullptr, nullptr, nullptr) == Off::None, "the console: own device");
  check(device_policy(true, false, "1", "12345", nullptr) == Off::None, "the console ignores a debug port variable (no desk port there)");
  check(device_policy(true, true, nullptr, nullptr, nullptr) == Off::Measurement, "the unattended measurement: no own device");
  check(device_policy(true, false, "0", nullptr, nullptr) == Off::PortReopen, "TEST word portreopen: no own device");
  check(device_policy(false, false, nullptr, "11040", nullptr) == Off::DeskTwin, "the desk twin under a gate: no own device");
  check(device_policy(false, false, nullptr, "11040", "1") == Off::None, "the desk twin with BLT2_MENU_SFX=1: own device");
  check(device_policy(false, false, nullptr, "", nullptr) == Off::None, "the desk twin without a gate: own device");
  check(std::string(blt2::ps4sfx::policy_word(Off::None)) == "device", "policy word");
}

void t_grain() {
  std::printf("== grain\n");
  std::ifstream f("app20/session/sdl_io.cpp");
  std::stringstream ss;
  ss << f.rdbuf();
  const std::string src = ss.str();
  const std::string want = "want.samples = " + std::to_string(blt2::ps4sfx::kDeviceSamples) + ";";
  check(!src.empty(), "app20/session/sdl_io.cpp read (run from the repository root)");
  check(src.find(want) != std::string::npos, "the game device asks the menu device's grain (" + want + ")");
  check(src.find("want.format = AUDIO_S16SYS;") != std::string::npos && src.find("want.channels = 2;") != std::string::npos,
        "the game device is S16 stereo, as the menu device (menu_sfx_sdl.h)");
}

struct Life {
  int menu_ok = 0, game_ok = 0;
  std::vector<int32_t> ports;
};

// lobbies with menu sounds, then a game each; `menu_grain` = the menu device's grain, 1 = the S16 stereo parameter of both
Life life(unsigned menu_grain, int games) {
  sdlfake::opens = sdlfake::closes = sdlfake::refusals = 0;
  sdlfake::next_index = 7;
  ps4pk_port = -1;
  ps4pk_opens = ps4pk_open_fails = ps4pk_closes = ps4pk_reuses = ps4pk_keeps = 0;
  Life r;
  for (int g = 0; g < games; ++g) {
    const int32_t m = ps4pk_acquire(menu_grain, 1);   // the first menu sound of the lobby (sfx_play)
    if (m > 0) ++r.menu_ok;
    ps4pk_release(m);                                  // start_session closes it
    const int32_t h = ps4pk_acquire(1024, 1);         // the session's game device (session/sdl_io.cpp)
    if (h > 0) ++r.game_ok;
    r.ports.push_back(h);
    ps4pk_release(h);                                  // the session ends
  }
  return r;
}

void t_ports() {
  std::printf("== ports: 12 lobbies with menu sounds + 12 games (the kept port)\n");
  const Life r = life(unsigned(blt2::ps4sfx::kDeviceSamples), 12);
  check(sdlfake::opens == 1 && sdlfake::refusals == 0 && sdlfake::closes == 0,
        "ONE console open in the whole life, nothing refused, nothing closed (" + std::to_string(sdlfake::opens) + " opens)");
  check(ps4pk_reuses == 23, "the other 23 devices re-used the kept port (" + std::to_string(ps4pk_reuses) + ")");
  check(r.menu_ok == 12 && r.game_ok == 12, "every lobby had its menu device, every game its sound (12/12, 12/12)");
  bool same = !r.ports.empty();
  for (int32_t p : r.ports) same = same && p == r.ports.front();
  check(same, "the game device's port is the same in all 12 games");
  std::printf("== ports: the same life with a 512-frame menu device (what the grain rule prevents)\n");
  const Life w = life(512u, 12);
  check(sdlfake::refusals > 0 && w.game_ok < 12, "another grain closes the kept port each time and the console soon refuses (" +
                                                    std::to_string(sdlfake::opens) + " opens, " + std::to_string(sdlfake::refusals) + " refused)");
}

}  // namespace

int main() {
  t_policy();
  t_grain();
  t_ports();
  std::printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
