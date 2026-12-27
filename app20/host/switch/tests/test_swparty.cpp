// app20/host/switch/tests/test_swparty.cpp -- [v3.1 SWPARTY] ruling 73 (V3_SWPARTY_PLAN §2.2 (d), C2, C3b, SP-6;
// docs/v31/w1_SWPARTY.md): the Switch host's online-party part (swparty.h): the knob from the build default and the NRO
// tokens swparty / noswparty, the [swparty][npad] lines and change watch, the C3b merge predicate, the [swparty][pump]
// threshold and line, and the "only P1 drives menus" rule ([v3.1 SWFREEZE] also in a Parti Modu match without a room).
#include "swparty.h"

#include <cstdio>
#include <string>

#ifndef BLT2_TEST_ONLINE_PARTY_DEFAULT
#error "tests/CMakeLists.txt passes the shipped BLT2_SWITCH_ONLINE_PARTY default"
#endif

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

namespace sp = blt2::switch_host::swparty;

bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// libnx values (hid.h): HidNpadStyleTag_NpadFullKey BIT(0), _NpadHandheld BIT(1), _NpadJoyDual BIT(2), _NpadJoyLeft BIT(3)
constexpr uint32_t kFullKey = 1u << 0, kHandheld = 1u << 1, kJoyDual = 1u << 2, kJoyLeft = 1u << 3;

void test_knob() {
  // the shipped default: ON since PLAN 8.1 ruling 153 (plan C5; console sessions of 10 Nov 2026)
  CHECK(BLT2_TEST_ONLINE_PARTY_DEFAULT == 1);
  const bool d = BLT2_TEST_ONLINE_PARTY_DEFAULT != 0;
  // the shipped names take the default: on
  CHECK(sp::online_party_knob(d, "sdmc:/switch/octoblast_test/octoblast_test.nro") == d);
  CHECK(sp::online_party_knob(d, "sdmc:/switch/octoblast/octoblast.nro") == d);
  CHECK(sp::online_party_knob(d, nullptr) == d);
  CHECK(sp::online_party_knob(d, "sdmc:/switch/octoblast/octoblast.nro"));
  CHECK(sp::online_party_knob(d, "octoblast.nro"));
  // ruling 153's way back: "noswparty" turns the ON default off (also next to other tokens, '-' and '.' separators)
  CHECK(!sp::online_party_knob(d, "sdmc:/switch/octoblast/octoblast_noswparty.nro"));
  CHECK(!sp::online_party_knob(d, "sdmc:/switch/octoblast_test/octoblast_test-noswparty.nro"));
  CHECK(!sp::online_party_knob(d, "sdmc:/switch/octoblast_test/octoblast_test_clk1224.noswparty.nro"));
  // "swparty" is still accepted (the 31f TEST NROs carry it): a no-op with the ON default
  CHECK(sp::online_party_knob(d, "sdmc:/switch/octoblast_test/octoblast_test_31f_swparty.nro"));
  CHECK(sp::online_party_knob(d, "sdmc:/switch/octoblast_test/octoblast_test_31f_swparty_perf.nro"));
  // the TEST NRO for console session G (its own folder, ruling 85): the token turns it on
  CHECK(sp::online_party_knob(false, "sdmc:/switch/octoblast_swparty/octoblast_test_swparty.nro"));
  CHECK(sp::online_party_knob(false, "sdmc:/switch/octoblast_test/octoblast_test-swparty.nro"));
  CHECK(sp::online_party_knob(false, "sdmc:/switch/octoblast_test/octoblast_test_clk1224_swparty.nro"));
  // the way back: "noswparty" wins over the token and an ON default
  CHECK(!sp::online_party_knob(true, "sdmc:/switch/octoblast/octoblast_noswparty.nro"));
  CHECK(!sp::online_party_knob(false, "sdmc:/switch/octoblast/octoblast_swparty_noswparty.nro"));
  CHECK(sp::online_party_knob(true, "sdmc:/switch/octoblast/octoblast.nro"));
  // whole words of the file name only (folders and parts of words are no tokens)
  CHECK(!sp::online_party_knob(false, "sdmc:/switch/swparty/octoblast.nro"));
  CHECK(!sp::online_party_knob(false, "sdmc:/switch/octoblast/octoblast_swpartyx.nro"));
  CHECK(sp::online_party_knob(true, "sdmc:/switch/octoblast/octoblast_xnoswparty.nro"));
  // the hosting tokens never move it, and it never moves them
  CHECK(!sp::online_party_knob(false, "sdmc:/switch/octoblast/octoblast_inethost_lanhost.nro"));
  CHECK(blt2::switch_host::hosting_knob(true, "sdmc:/switch/octoblast/octoblast_noswparty.nro", "inethost", "noinethost"));
}

void test_npad() {
  sp::NpadSnapshot s;
  CHECK(!sp::handheld_merge(s));
  CHECK(sp::connected_count(s) == 0);
  // docked, one Pro Controller on No1
  s.e[0] = {kFullKey, 1u, true};
  CHECK(!sp::handheld_merge(s));
  std::string l = sp::npad_line(s, "start");
  CHECK(has(l, "[swparty][npad] start connected=1 merge=0"));
  CHECK(has(l, " No1 style=0x1 dev=0x1 conn=1"));
  CHECK(has(l, " Handheld style=0x0 dev=0x0 conn=0"));
  CHECK(!has(l, "No2"));   // nothing assigned there
  CHECK(!l.empty() && l.back() == '\n');
  // handheld: the Joy-Cons on the console, plus a wireless controller that became No1 (K0-4: both drive P1)
  s.e[sp::kNpadHandheld] = {kHandheld, 0x6u, true};
  CHECK(sp::handheld_merge(s));
  l = sp::npad_line(s, "change");
  CHECK(has(l, "connected=2 merge=1"));
  CHECK(has(l, " Handheld style=0x2 dev=0x6 conn=1"));
  // a single sideways Joy-Con on No3 is listed
  s.e[2] = {kJoyLeft, 0x2u, true};
  l = sp::npad_line(s, "change");
  CHECK(has(l, " No3 style=0x8 dev=0x2 conn=1"));
  CHECK(has(l, "connected=3"));
  // an assigned but disconnected slot is listed too (conn=0), it never counts as connected
  s.e[1] = {kJoyDual, 0x0u, false};
  l = sp::npad_line(s, "change");
  CHECK(has(l, " No2 style=0x4 dev=0x0 conn=0"));
  CHECK(has(l, "connected=3"));
  // the merge needs both connected: Handheld only (No1 off) is the normal handheld play
  sp::NpadSnapshot h;
  h.e[sp::kNpadHandheld] = {kHandheld, 0x6u, true};
  CHECK(!sp::handheld_merge(h));
  h.e[0] = {kFullKey, 1u, false};
  CHECK(!sp::handheld_merge(h));
  CHECK(std::string(sp::npad_name(0)) == "No1");
  CHECK(std::string(sp::npad_name(7)) == "No8");
  CHECK(std::string(sp::npad_name(8)) == "Handheld");
  CHECK(std::string(sp::npad_name(9)) == "?");
}

void test_watch() {
  sp::NpadWatch w;
  CHECK(!w.seen());
  CHECK(!w.merge());
  sp::NpadSnapshot s;
  std::string line;
  // the first poll is always logged, even with nothing connected
  CHECK(w.update(s, &line));
  CHECK(has(line, "[swparty][npad] start "));
  CHECK(w.seen());
  CHECK(w.changes() == 0);
  // the same state: no line (polled twice a second, the log stays quiet)
  line.clear();
  CHECK(!w.update(s, &line));
  CHECK(line.empty());
  // a change: one line, then quiet again
  s.e[0] = {kFullKey, 1u, true};
  CHECK(w.update(s, &line));
  CHECK(has(line, "[swparty][npad] change connected=1 merge=0"));
  CHECK(w.changes() == 1);
  CHECK(!w.update(s, &line));
  // the merge appears and goes away
  s.e[sp::kNpadHandheld] = {kHandheld, 0x6u, true};
  CHECK(w.update(s, &line));
  CHECK(w.merge());
  s.e[0].connected = false;
  CHECK(w.update(s, &line));
  CHECK(!w.merge());
  CHECK(w.changes() == 3);
  // a device type change alone is a change (SDL's controller screen trigger: a connected pad's type or style changed)
  s.e[sp::kNpadHandheld].device = 0x4u;
  CHECK(w.update(s, nullptr));
}

void test_pump() {
  CHECK(!sp::pump_blocked(0.0));
  CHECK(!sp::pump_blocked(20.0));
  CHECK(sp::pump_blocked(20.5));
  CHECK(sp::pump_blocked(4500.0));
  const std::string l = sp::pump_line(4512.4, "Match", true, "in_focus", 3);
  CHECK(l == "[swparty][pump] blocked 4512 ms (screen=Match session=1 focus=in_focus total=3)\n");
  CHECK(has(sp::pump_line(21, nullptr, false, nullptr, 1), "screen=? session=0 focus=? total=1"));
}

void test_menu_pads() {
  sp::MenuPads none;   // no local players: every pad navigates, any '−' opens the Tab menu (unchanged)
  CHECK(!sp::p1_only(none));
  CHECK(sp::nav_pads(none, 8) == 8);
  CHECK(sp::pad_drives_menus(none, false));
  CHECK(sp::pad_drives_menus(none, true));
  sp::MenuPads board;   // the Parti board: P2..P8 presses join, only P1 navigates (the 2.x rule, unchanged)
  board.party_board = true;
  CHECK(sp::p1_only(board));
  CHECK(sp::nav_pads(board, 8) == 1);
  CHECK(sp::nav_pads(board, 0) == 0);
  sp::MenuPads room;    // local players in a room (lists, the room, the match, its Tab menu): only P1
  room.party_room = true;
  CHECK(sp::p1_only(room));
  CHECK(sp::nav_pads(room, 8) == 1);
  CHECK(sp::nav_pads(room, 1) == 1);
  CHECK(!sp::pad_drives_menus(room, false));
  CHECK(sp::pad_drives_menus(room, true));
  // [v3.1 SWFREEZE] a Parti Modu match without a room and its Tab menu (10 Nov: P2 held '−', opened the Tab menu and chose
  // the quit for all eight players): only P1 holds '−', closes the menu and navigates it; P2..P8 still play
  sp::MenuPads local;
  local.party_match = true;
  CHECK(sp::p1_only(local));
  CHECK(sp::nav_pads(local, 8) == 1);
  CHECK(sp::nav_pads(local, 0) == 0);
  CHECK(!sp::pad_drives_menus(local, false));
  CHECK(sp::pad_drives_menus(local, true));
  // single player, a room without local players and a replay keep every pad (party_match stays false there)
  CHECK(sp::pad_drives_menus(none, false));
}

}  // namespace

int main() {
  test_knob();
  test_npad();
  test_watch();
  test_pump();
  test_menu_pads();
  if (g_fail != 0) {
    std::fprintf(stderr, "swparty_test: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("swparty_test: OK (online party default %d)\n", BLT2_TEST_ONLINE_PARTY_DEFAULT);
  return 0;
}
