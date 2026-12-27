// app20/tests/app_tests/test_save_file.cpp -- [R3-CR-2] the game's save writer (session/save_file.cpp) as two app
// instances on one user folder meet it. Before the fix every write used the fixed temporary "<save>.tmp": two instances
// saving the same seat at the same moment shared it, one truncated it while the other wrote or renamed it, and the rename
// could put a zero-filled, mixed or empty save in place (the reviewer's writerrace harnesses, real processes). Now each
// write has its own "<save>.tmp.<pid>", created new; a session start removes only those whose process has ended. The save
// file itself (name, place, format, content) and the moments it is written do not change.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "session/save_file.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
using blt2::test::read_file;
using blt2::test::S;
using blt2::test::Scratch;
using blt2::test::write_file;
namespace fs = std::filesystem;

namespace {

// a process that runs for the whole test and is not this one
unsigned long running_other_pid() {
#if defined(_WIN32)
  return 4;   // System
#else
  return 1;   // launchd / init
#endif
}
constexpr unsigned long kEndedPid = 2147483632UL;   // no process has this id (above every system's range)

fs::path tmp_of(const fs::path& save, unsigned long pid) { return fs::u8path(S(save) + ".tmp." + std::to_string(pid)); }
fs::path old_tmp_of(const fs::path& save) { return fs::u8path(S(save) + ".tmp"); }

bool write_save(const fs::path& save, const std::string& image, std::string* err = nullptr) {
  std::string e;
  const bool ok = blt2_save_write_atomic(S(save), reinterpret_cast<const uint8_t*>(image.data()), image.size(), &e);
  if (err) *err = e;
  return ok;
}

// every name in `dir` that starts with `save`'s file name followed by ".tmp"
std::vector<std::string> temporaries_of(const fs::path& save) {
  std::vector<std::string> v;
  const std::string prefix = S(save.filename()) + ".tmp";
  for (const std::string& n : test::entries(save.parent_path())) {
    if (n.compare(0, prefix.size(), prefix) == 0) v.push_back(n);
  }
  return v;
}

}  // namespace

TEST(save_writer_never_touches_a_temporary_file_another_writer_may_be_using) {
  // the other writers' temporary files are already there, as in the middle of their writes: the fixed old name (an older
  // build's instance) and the name of a running process (another instance of this build). The write leaves both alone and
  // puts its own complete image in place
  Scratch s("savewriter_other");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  fs::create_directories(save.parent_path());
  write_file(save, "OLD SAVE");
  write_file(old_tmp_of(save), "OTHER WRITER (old name)");
  write_file(tmp_of(save, running_other_pid()), "OTHER WRITER (running)");
  const std::string image(512 * 1024, 'A');
  std::string err;
  CHECK(write_save(save, image, &err));
  CHECK_EQ(err, std::string());
  CHECK(read_file(save) == image);
  CHECK_EQ(read_file(old_tmp_of(save)), std::string("OTHER WRITER (old name)"));
  CHECK_EQ(read_file(tmp_of(save, running_other_pid())), std::string("OTHER WRITER (running)"));
  // its own temporary file is gone once the save is in place
  CHECK(!fs::exists(tmp_of(save, test::test_pid())));
  CHECK_EQ(temporaries_of(save).size(), size_t(2));
}

TEST(save_writer_replaces_its_own_leftover_and_a_failed_write_keeps_nothing) {
  Scratch s("savewriter_own");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  fs::create_directories(save.parent_path());
  // a leftover with this process's id (a write of this process that stopped, or an ended process whose id this one has)
  write_file(tmp_of(save, test::test_pid()), "STALE, CUT SHORT");
  CHECK(write_save(save, std::string("NEW-1\0\xFF", 7)));
  CHECK_EQ(read_file(save), std::string("NEW-1\0\xFF", 7));
  CHECK(temporaries_of(save).empty());
  // a write whose rename fails (a folder in the save's place) keeps no temporary file of its own
  const fs::path save2 = s.dir / "saves" / "blt2_slot1.sav";
  fs::create_directories(save2 / "in-the-way");
  std::string err;
  CHECK(!write_save(save2, "NEW-2", &err));
  CHECK(err.find("cannot replace save file") != std::string::npos);
  CHECK(fs::is_directory(save2));
  CHECK(temporaries_of(save2).empty());
}

TEST(save_session_start_removes_only_the_temporaries_of_ended_processes) {
  // a write killed between its create and its rename leaves "<save>.tmp.<pid>"; they must not pile up, and a running
  // instance's must never go
  Scratch s("savewriter_sweep");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  const fs::path other_seat = s.dir / "saves" / "blt2_slot1.sav";
  fs::create_directories(save.parent_path());
  write_file(save, "SAVE");
  write_file(tmp_of(save, kEndedPid), "ENDED");
  write_file(tmp_of(save, running_other_pid()), "RUNNING");
  write_file(old_tmp_of(save), "OLD NAME");
  write_file(fs::u8path(S(save) + ".tmp.12x"), "NOT OURS");
  write_file(fs::u8path(S(save) + ".tmp.0"), "NOT OURS");
  write_file(tmp_of(other_seat, kEndedPid), "OTHER SEAT");
  blt2_save_configure(S(save), true);   // read-only (a replay): nothing is touched
  CHECK(fs::exists(tmp_of(save, kEndedPid)));
  blt2_save_configure(S(save), false);   // a session that writes this save
  CHECK(!fs::exists(tmp_of(save, kEndedPid)));
  CHECK_EQ(read_file(tmp_of(save, running_other_pid())), std::string("RUNNING"));
  CHECK_EQ(read_file(old_tmp_of(save)), std::string("OLD NAME"));
  CHECK_EQ(read_file(fs::u8path(S(save) + ".tmp.12x")), std::string("NOT OURS"));
  CHECK_EQ(read_file(fs::u8path(S(save) + ".tmp.0")), std::string("NOT OURS"));
  CHECK_EQ(read_file(tmp_of(other_seat, kEndedPid)), std::string("OTHER SEAT"));   // that seat's own session removes it
  CHECK_EQ(read_file(save), std::string("SAVE"));
  blt2_save_reset();
}

TEST(v3_a_stale_game_temporary_is_never_a_save) {
  // what a killed write leaves ("<save>.tmp.<pid>") is never taken for a save: has_saves() does not count it (so it never
  // sets off an import or ends one), and the v3 import never puts it in a save's place
  Scratch s("savewriter_import");
  const fs::path user = s.dir / "user";
  {   // (a) an app folder holding only such a file: no saves, nothing copied
    const fs::path base = s.dir / "a" / "Octoblast";
    fs::create_directories(base / "saves");
    write_file(base / "saves" / ("blt2_slot0.sav.tmp." + std::to_string(kEndedPid)), "CUT SHORT");
    CHECK(!has_saves(S(base / "saves")));
    const DataDirs d = resolve_data_dirs(S(base), S(user), BundleRule::Never);
    CHECK(d.reason == Reason::BundleHasNoSaves);
    CHECK(!fs::exists(user / "saves" / "blt2_slot0.sav"));
  }
  {   // (b) next to a real save: the seat's save is the real one; the temporary keeps its own name
    const fs::path base = s.dir / "b" / "Octoblast";
    const fs::path user2 = s.dir / "user2";
    fs::create_directories(base / "saves");
    write_file(base / "saves" / "blt2_slot0.sav", "REAL SAVE");
    write_file(base / "saves" / ("blt2_slot0.sav.tmp." + std::to_string(kEndedPid)), "CUT SHORT");
    const DataDirs d = resolve_data_dirs(S(base), S(user2), BundleRule::Never);
    CHECK(d.reason == Reason::BundleSavesCopied);
    CHECK_EQ(read_file(user2 / "saves" / "blt2_slot0.sav"), std::string("REAL SAVE"));
    CHECK(!fs::exists(user2 / "saves" / "blt2_slot1.sav"));
  }
  {   // (c) a user folder holding only such a file has no saves
    fs::create_directories(s.dir / "c" / "saves");
    write_file(s.dir / "c" / "saves" / ("blt2_slot0.sav.tmp." + std::to_string(kEndedPid)), "CUT SHORT");
    CHECK(!has_saves(S(s.dir / "c" / "saves")));
  }
}

// ===================================================================================================================
// [v3.1 SAVEWRITE, PLAN 8.1 ruling 128] when the save is written: the debounce, the writer thread, the barrier.
// Times are the frame loop's clock handed in (no sleeping, no flakiness); the bytes and the file are the old ones.
// ===================================================================================================================
namespace {

std::string image_of(char c, size_t n = 8192) { return std::string(n, c); }
void note(const std::string& image) { blt2_save_note_write(reinterpret_cast<const uint8_t*>(image.data()), uint32_t(image.size())); }

// every test starts from a clean module and ends with one (the writer thread joined)
struct SaveSession {
  fs::path save;
  explicit SaveSession(const fs::path& path, bool async) : save(path) {
    blt2_save_reset();
    fs::create_directories(save.parent_path());
    blt2_save_configure(S(save), false);
    blt2_save_set_write_through(false);
    blt2_save_set_async(async);
  }
  ~SaveSession() { blt2_save_reset(); }
};

}  // namespace

TEST(savewrite_a_burst_is_one_write_after_the_quiet_period) {
  Scratch s("savewrite_debounce");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  SaveSession ss(save, false);
  // 40 pieces of one burst (3 a frame): nothing is written while they come
  for (int i = 0; i < 40; ++i) {
    note(image_of(char('a' + i % 20)));
    CHECK(!blt2_save_tick(1000 + uint64_t(i) / 3 * 17));   // frames 17 ms apart
  }
  CHECK_EQ(blt2_save_writes(), uint64_t(0));
  CHECK(!fs::exists(save));
  CHECK(blt2_save_pending());
  const uint64_t last = 1000 + 39 / 3 * 17;
  CHECK(!blt2_save_tick(last + kBlt2SaveQuietMs - 1));   // not yet quiet for 500 ms
  CHECK(blt2_save_tick(last + kBlt2SaveQuietMs));        // quiet: the one write
  CHECK_EQ(blt2_save_writes(), uint64_t(1));
  CHECK_EQ(read_file(save), image_of(char('a' + 39 % 20)));   // the NEWEST image, all of it
  CHECK(!blt2_save_pending());
  CHECK(!blt2_save_tick(last + 5000));                   // nothing new: nothing more
  CHECK_EQ(blt2_save_writes(), uint64_t(1));
  CHECK(temporaries_of(save).empty());
}

TEST(savewrite_a_piece_after_a_pause_starts_a_new_burst) {
  Scratch s("savewrite_two_bursts");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  SaveSession ss(save, false);
  note(image_of('A'));
  CHECK(!blt2_save_tick(0));
  note(image_of('B'));
  CHECK(!blt2_save_tick(100));
  CHECK(blt2_save_tick(100 + kBlt2SaveQuietMs));
  CHECK_EQ(read_file(save), image_of('B'));
  note(image_of('C'));
  CHECK(!blt2_save_tick(2000));
  CHECK(blt2_save_tick(2000 + kBlt2SaveQuietMs));
  CHECK_EQ(read_file(save), image_of('C'));
  CHECK_EQ(blt2_save_writes(), uint64_t(2));
}

TEST(savewrite_a_game_that_never_pauses_still_reaches_the_file_by_the_max_age) {
  Scratch s("savewrite_maxage");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  SaveSession ss(save, false);
  uint64_t t = 0;
  bool written_at_age = false;
  for (int i = 0; i < 400 && !written_at_age; ++i) {   // a piece every 100 ms: never 500 ms quiet
    note(image_of(char('a' + i % 26)));
    t = uint64_t(i) * 100;
    written_at_age = blt2_save_tick(t);
  }
  CHECK(written_at_age);
  CHECK(t >= kBlt2SaveMaxAgeMs && t <= kBlt2SaveMaxAgeMs + 100);   // at the age bound, not before
  CHECK_EQ(blt2_save_writes(), uint64_t(1));
  CHECK(fs::exists(save));
}

TEST(savewrite_flush_sync_is_the_barrier_for_exit_pause_and_readers) {
  Scratch s("savewrite_barrier");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  for (const bool async : {false, true}) {
    fs::remove(save);
    SaveSession ss(save, async);
    CHECK(blt2_save_flush_sync());   // nothing pending: true, no file
    CHECK(!fs::exists(save));
    note(image_of('x'));
    CHECK(!blt2_save_tick(10));      // inside a burst: no write yet
    CHECK(!fs::exists(save));
    CHECK(blt2_save_flush_sync());   // the exit: the pending image is in the file when it returns
    CHECK_EQ(read_file(save), image_of('x'));
    CHECK(!blt2_save_pending());
    CHECK_EQ(blt2_save_writes(), uint64_t(1));
    CHECK(blt2_save_flush_sync());   // idempotent
    CHECK_EQ(blt2_save_writes(), uint64_t(1));
    // an image already handed to the writer counts too: the barrier waits for it
    note(image_of('y'));
    CHECK(!blt2_save_tick(1000));
    CHECK(blt2_save_tick(1000 + kBlt2SaveQuietMs));   // handed over (async) or written (sync)
    CHECK(blt2_save_flush_sync());
    CHECK_EQ(read_file(save), image_of('y'));
    CHECK_EQ(blt2_save_writes(), uint64_t(2));
  }
}

TEST(savewrite_the_writer_thread_coalesces_images_that_wait_behind_a_write) {
  Scratch s("savewrite_coalesce");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  SaveSession ss(save, true);
  blt2_save_test_hold_writer(true);   // the writer is "busy": whatever is handed over waits in its one slot
  note(image_of('A'));
  CHECK(blt2_save_flush(0, 0));       // handed over (a copy of the bytes)
  note(image_of('B'));
  CHECK(blt2_save_flush(0, 0));       // replaces A in the slot
  note(image_of('C'));
  CHECK(blt2_save_flush(0, 0));       // replaces B
  CHECK(blt2_save_pending());         // in the slot, not on disk
  CHECK(!fs::exists(save));
  CHECK_EQ(blt2_save_writes(), uint64_t(0));
  blt2_save_test_hold_writer(false);
  CHECK(blt2_save_flush_sync());
  CHECK_EQ(blt2_save_writes(), uint64_t(1));   // one write for three hand-overs
  CHECK_EQ(read_file(save), image_of('C'));
  CHECK(temporaries_of(save).empty());
}

TEST(savewrite_the_hand_over_is_a_copy_the_next_piece_cannot_change) {
  Scratch s("savewrite_copy");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  SaveSession ss(save, true);
  blt2_save_test_hold_writer(true);
  std::string image = image_of('1');
  note(image);
  CHECK(blt2_save_flush(0, 0));
  image.assign(image.size(), '2');   // the caller's buffer is reused for the next piece
  note(image);                       // noted again, not handed over
  blt2_save_test_hold_writer(false);
  // the slot still held the first image; the second one is pending until the barrier
  CHECK(blt2_save_flush_sync());
  CHECK_EQ(read_file(save), image_of('2'));
  CHECK_EQ(blt2_save_writes(), uint64_t(2));
}

TEST(savewrite_a_failed_write_is_kept_and_retried) {
  Scratch s("savewrite_retry");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  for (const bool async : {false, true}) {
    fs::remove_all(save);
    SaveSession ss(save, async);
    fs::create_directories(save / "in-the-way");   // a folder in the save's place: the rename fails, as a full SD card would
    note(image_of('R'));
    CHECK(!blt2_save_tick(0));
    CHECK(blt2_save_tick(kBlt2SaveQuietMs) == async);   // async: handed over fine; sync: the write failed
    if (async) {   // the writer reports its failure
      for (int i = 0; i < 400 && blt2_save_errors() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK_EQ(blt2_save_errors(), uint64_t(1));
    CHECK_EQ(blt2_save_writes(), uint64_t(0));
    CHECK(blt2_save_pending());          // still owed
    CHECK(temporaries_of(save).empty());   // a failed write keeps no temporary file
    // the barrier retries (3 tries) and says it failed
    CHECK(!blt2_save_flush_sync());
    CHECK(blt2_save_errors() >= 3);
    CHECK(blt2_save_pending());
    // the disk is back: the frame loop's retry (after another quiet period) puts the image in place
    fs::remove_all(save);
    const uint64_t t0 = 1000;   // (the age bound counts from the first unwritten piece, at 0: stay inside it)
    CHECK(!blt2_save_tick(t0));
    CHECK(!blt2_save_tick(t0 + kBlt2SaveQuietMs - 1));
    CHECK(blt2_save_tick(t0 + kBlt2SaveQuietMs));
    CHECK(blt2_save_flush_sync());
    CHECK_EQ(read_file(save), image_of('R'));
    CHECK(!blt2_save_pending());
    CHECK_EQ(blt2_save_writes(), uint64_t(1));
  }
}

TEST(savewrite_the_barrier_alone_recovers_a_failed_write) {
  // the exit path: the writer failed, no tick came again; flush_sync retries the failed image itself
  Scratch s("savewrite_exit_retry");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  SaveSession ss(save, true);
  fs::create_directories(save / "in-the-way");
  note(image_of('E'));
  CHECK(!blt2_save_tick(0));
  CHECK(blt2_save_tick(kBlt2SaveQuietMs));   // handed to the writer, which fails
  for (int i = 0; i < 400 && blt2_save_errors() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK_EQ(blt2_save_errors(), uint64_t(1));
  fs::remove_all(save);
  CHECK(blt2_save_flush_sync());
  CHECK_EQ(read_file(save), image_of('E'));
  CHECK_EQ(blt2_save_writes(), uint64_t(1));
}

TEST(savewrite_detach_read_only_and_reset_write_nothing) {
  Scratch s("savewrite_none");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  {   // a savestate load detaches: the pending image is dropped and no later one is noted
    SaveSession ss(save, true);
    note(image_of('d'));
    blt2_save_detach();
    note(image_of('e'));
    CHECK(!blt2_save_pending());
    CHECK(blt2_save_flush_sync());
    CHECK(!fs::exists(save));
  }
  {   // read-only (a replay): nothing is noted
    blt2_save_reset();
    blt2_save_configure(S(save), true);
    blt2_save_set_write_through(false);
    blt2_save_set_async(true);
    note(image_of('r'));
    CHECK(!blt2_save_pending());
    CHECK(blt2_save_flush_sync());
    CHECK(!fs::exists(save));
    blt2_save_reset();
  }
  {   // reset joins the writer, drops what was only noted, and goes back to write-through defaults
    SaveSession ss(save, true);
    note(image_of('n'));
    blt2_save_reset();
    CHECK(!fs::exists(save));
    CHECK_EQ(blt2_save_writes(), uint64_t(0));
    CHECK(!blt2_save_pending());
  }
}

TEST(savewrite_write_through_stays_the_default_and_the_cli_mode) {
  Scratch s("savewrite_through");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  blt2_save_reset();
  fs::create_directories(save.parent_path());
  blt2_save_configure(S(save), false);   // defaults: write-through, synchronous
  note(image_of('1'));
  CHECK_EQ(read_file(save), image_of('1'));   // written inside the transaction's end
  note(image_of('2'));
  CHECK_EQ(blt2_save_writes(), uint64_t(2));
  CHECK(!blt2_save_tick(0));   // nothing pending: nothing
  blt2_save_reset();
}

TEST(savewrite_a_kill_during_a_burst_leaves_the_last_complete_image) {
  // RA-1: the process dies (SIGKILL: nothing flushes) in the middle of a burst of pieces. Before: the file held the chip as
  // it was after the last piece that had been written (a half-written profile). Now: the file is the image from before the
  // burst, or the one a quiet period / the age bound wrote, never one cut between two pieces of a burst in progress.
  Scratch s("savewrite_kill");
  const fs::path save = s.dir / "saves" / "blt2_slot0.sav";
  SaveSession ss(save, false);
  note(image_of('G'));                // a complete profile
  CHECK(!blt2_save_tick(0));
  CHECK(blt2_save_tick(kBlt2SaveQuietMs));
  CHECK_EQ(read_file(save), image_of('G'));
  for (int i = 0; i < 35 * 3; ++i) {  // the next burst: pieces of a new profile ('H'..) -- the process is killed in it
    note(image_of(char('H' + i % 8)));
    blt2_save_tick(1000 + uint64_t(i) / 3 * 17);
  }
  // (no flush: the kill) the file is still the complete image from before the burst
  CHECK_EQ(read_file(save), image_of('G'));
  CHECK_EQ(blt2_save_writes(), uint64_t(1));
}
