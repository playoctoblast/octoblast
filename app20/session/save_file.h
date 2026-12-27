// app20/session copy of wp2/src/save_file.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// save_file.h -- WP2: battery save write-back for the 2.0 TEST runner.
// melonDS calls Platform::WriteNDSSave when a cartridge save transaction ends
// (CartRetail::SPIRelease); the frontend writes the whole image atomically
// (temporary file + rename, the 1.0 runner's battery_save.cpp) right there,
// in the emulation thread -- the 1.0 behaviour (io.cpp cart_sram_spi_write:
// write-through at the end of every SPI write). A failed write stays pending
// and the frame loop retries it. [v3.1 SAVEWRITE] The app sessions no longer write through: see the section at the end of
// this file (a burst of SPI pieces is one write, on a writer thread; the CLI runner keeps the 1.0 behaviour). A savestate load detaches persistence for the rest of the
// session, as 1.0 does: the loaded state's SRAM (melonDS rewrites it through
// WriteNDSSave on load) never replaces the canonical save. Host-side only.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// 1.0 battery_save.cpp nds_battery_save_write_atomic (copied: a temporary
// file, then MoveFileExW / rename onto the save). [R3-CR-2] The temporary file
// is the writer's own, "<path>.tmp.<pid>", created new, so two app instances
// saving the same seat at once never share it (it was "<path>.tmp"); the save
// file itself is unchanged.
bool blt2_save_write_atomic(const std::string& path, const uint8_t* data, size_t size,
                            std::string* error);

// The pending-save state. [v3.1 SAVEWRITE] The state is behind a mutex now: the emulation thread notes and ticks, any
// thread may flush_sync() (the Switch's applet hook, the host at a pause), and the writer thread (below) reports back.
// [R3-CR-2] configure (not read-only) also removes the "<path>.tmp.<pid>" files
// whose process has ended (a write killed before its rename); never another's.
void blt2_save_configure(const std::string& path, bool read_only);
void blt2_save_note_write(const uint8_t* data, uint32_t size);   // Platform::WriteNDSSave
void blt2_save_detach();   // before a savestate load: no further writes this session
void blt2_save_set_write_through(bool on);   // default on; off: only flush() / tick() write (the app sessions turn it off)
// Writes the pending image when it has been unchanged for `quiet_ms` (or
// at once with quiet_ms == 0). Returns true when a write happened (async mode: was handed to the writer thread).
bool blt2_save_flush(uint64_t now_ms, uint64_t quiet_ms);
uint64_t blt2_save_writes();       // successful writes (counted when the file is in place, also by the writer thread)
uint64_t blt2_save_errors();
// U3 A1 (R1): back to the initial state (no path, read-only, nothing pending, counters 0). Joins the writer thread: an
// image already handed to it is written first; an image only noted (never handed over) is dropped, as before.
void blt2_save_reset();

// ---- v3.1 SAVEWRITE (PLAN 8.1 ruling 128: the owner approved changing the save WRITE TIMING only; the bytes, the file,
// its name and the atomic replace are unchanged) -------------------------------------------------------------------------
// The game writes its 8 KB chip in many small SPI pieces (3-4 per frame for ~35 frames when a room opens, ~300 writes on
// the console's room-open log), and write-through rewrote the whole file after EVERY piece, on the emulation thread: on
// the Switch each rewrite is 50-130 ms of SD-card wait (17 FPS and crackle for 1-2 s). Now, in the app sessions:
//   * write-through is off: the frame loop calls blt2_save_tick(), which writes the pending image once it has been
//     unchanged for kBlt2SaveQuietMs (one burst, one write), or at the latest kBlt2SaveMaxAgeMs after the first unwritten
//     piece (a game that writes without a pause still persists);
//   * with blt2_save_set_async(true) that write is handed (a copy of the bytes) to a small writer thread, which does
//     blt2_save_write_atomic exactly as before; a newer image replaces one still waiting (coalescing) and the emulation
//     thread never waits for the disk;
//   * blt2_save_flush_sync() is the barrier: when it returns true every noted image is in the file. Session end, a pause,
//     the Switch's focus loss / exit request and every reader of the file call it. It retries a failed write (3 tries).
constexpr uint64_t kBlt2SaveQuietMs = 500;     // no new piece for this long: the burst is over
constexpr uint64_t kBlt2SaveMaxAgeMs = 5000;   // an unwritten image is never older than this (RA-1 exposure bound)
void blt2_save_set_async(bool on);   // default off (unit tests, the CLI); the app sessions turn it on
bool blt2_save_tick(uint64_t now_ms);   // the frame loop's call; write-through mode: the old per-frame retry
bool blt2_save_flush_sync();            // everything noted is on disk (true), or an error remains pending (false)
bool blt2_save_pending();               // an image is noted but not yet in the file (also: waiting for, or inside, the writer)
void blt2_save_test_hold_writer(bool hold);   // UNIT TESTS ONLY: the writer leaves a handed-over image in its slot while held
