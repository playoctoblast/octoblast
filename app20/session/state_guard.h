// app20/session/state_guard.h -- [SEC-4] the savestate validator (docs/v35/SEC-4.md; SEC-1 finding SEC1-01).
//
// A replay seed carries a melonDS savestate (NDS::DoSavestate). Replay files are shared between installs and are not
// authenticated, so the bytes are attacker-controlled. melonDS restores every index, count, pointer index and scheduler
// entry of the state unchecked, and some of them are used during the load itself (the GPU3D polygon loop dereferences
// the restored vertex indices; FindSection loops forever on a zero section length; a cart save of another size is
// reallocated to the size in the file). This validator walks the state's bytes field by field, in the exact order of
// the pinned core's DoSavestate (906e9eb + wp2/patches), BEFORE DoSavestate runs, and refuses a state whose internal
// emulator fields (the ones a guest program cannot set through a register write) are outside the values the core can
// produce. A refused state never reaches DoSavestate, so nothing of it is loaded.
//
// Scope and limits: the state's RAM is the guest program, so whoever makes a state decides what the emulated CPUs run.
// What that program can reach through registers is bounded in the core itself since 3.7 (wp2/patches/0007-guest-bounds.patch,
// docs/v37/X-GUVENLIK.md: the audit, what is left open). This validator covers the other half, the fields a program cannot
// set. It does not touch lockstep play: it runs only where a state is loaded (replay seeds, state transfer, the debug
// state_load).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace melonDS {
class NDS;
}

namespace blt2::state_guard {

// What the validator needs from the running console (filled from the NDS by env_from, or by a test).
struct Env {
  // the console's own sizes (NDS::MainRAMMaxSize ...)
  uint32_t main_ram = 0, shared_wram = 0, arm7_wram = 0;
  uint32_t arm9_shift = 1;   // NDS::ARM9ClockShift
  // registered event functions: func_ok[event][func_id] (NDS::SchedList[i].Funcs[f] != nullptr)
  static constexpr int kMaxEvents = 64;
  int num_events = 0;   // melonDS::Event_MAX of this build
  bool func_ok[kMaxEvents][3] = {};
  int event_lcd = -1, event_display_fifo = -1, event_spu = -1;
  // the inserted cartridge (the state must be of the same cart: the core silently skips a mismatching one)
  bool cart = false;
  uint32_t cart_type = 0, cart_checksum = 0, sram_length = 0;
  bool gba_cart = false;
  int console_type = 0;
};

Env env_from(const melonDS::NDS& nds);

// true = the state may be handed to NDS::DoSavestate. On false, *why names the first refused field (English, for the
// log; the UI shows the existing "replay cannot be played" card).
bool check(const uint8_t* data, size_t size, const Env& env, std::string* why);

// [3.7 X-GUVENLIK] The game's own code inside a state. Every state this port keeps or sends is taken while the title runs (a
// room's first set or later, a single-player round's start, a round start or Results), and then the game's program is where the
// game file put it; the title never writes these ranges (docs/v37/X-GUVENLIK.md: measured on real recordings and containers of
// 3.6 and 3.7). A state whose copy of them differs was not made by this game. Digests only, no game content. It makes a
// tampered state harder to use, it is not the bound: data can still lead the program astray, and overlays are not covered.
// check() applies it by itself when the inserted cartridge is the game (CodeMap::cart).
enum class Mem { Main, Itcm, SharedWram, Arm7Wram };
struct CodeRange {
  Mem mem;
  uint32_t at, len;
  const char* sha256;
};
struct CodeWord {   // a main-RAM word this port patches (session/adapter.cpp H1): hashed as `game`; must be `game` or `ours`
  uint32_t at, game, ours;
};
struct CodeMap {
  uint32_t cart;   // the cartridge it is for (melonDS CartCommon::Checksum, as in Env)
  const CodeRange* ranges;
  size_t num_ranges;
  const CodeWord* words;
  size_t num_words;
};
const CodeMap& game_code();   // the European game file, the only one the app accepts
bool check_code(const uint8_t* data, size_t size, const Env& env, const CodeMap& map, std::string* why);

}  // namespace blt2::state_guard
