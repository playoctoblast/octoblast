// app20/host/switch/tests/test_save_file_switch.cpp -- G06 fix F5: the Switch save replace and its recovery, on the
// host with fsdev's rename rule emulated (BLT2_SAVE_TEST_NO_RENAME_OVER: rename() onto an existing file = EEXIST).
#include "session/save_file.h"
#include "session/switch/save_file_switch.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace {

std::string g_dir;

std::string slurp(const std::string& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void put_file(const std::string& p, const std::string& data) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out << data;
}

bool exists(const std::string& p) { return fs::exists(p); }

std::string fresh(const char* name) {
  const std::string d = g_dir + "/" + name;
  fs::remove_all(d);
  fs::create_directories(d);
  return d + "/blt2_slot0.sav";
}

bool write(const std::string& path, const std::string& data, std::string* err) {
  return blt2_save_write_atomic(path, reinterpret_cast<const uint8_t*>(data.data()), data.size(), err);
}

}  // namespace

int main(int argc, char** argv) {
  g_dir = argc > 1 ? argv[1] : "save_test_dir";
  fs::create_directories(g_dir);
  std::string err, note;

  {  // the emulation itself: rename onto an existing file fails like fsdev
    const std::string p = fresh("emulation");
    put_file(p, "A");
    put_file(p + ".x", "B");
    CHECK(std::rename((p + ".x").c_str(), p.c_str()) == 0, "POSIX rename replaces (the reason for the emulation)");
  }
  {  // 1. first save: no old file
    const std::string p = fresh("first");
    CHECK(write(p, "AAAA", &err), err.c_str());
    CHECK(slurp(p) == "AAAA", "first save written");
    CHECK(!exists(p + ".tmp") && !exists(p + ".bak"), "no .tmp / .bak after the first save");
  }
  {  // 2. replace under fsdev rules (Gemini's remove-then-rename is not needed and not used)
    const std::string p = fresh("replace");
    CHECK(write(p, "AAAA", &err), err.c_str());
    CHECK(write(p, "BBBB", &err), err.c_str());
    CHECK(slurp(p) == "BBBB", "replaced");
    CHECK(!exists(p + ".tmp") && !exists(p + ".bak"), "no .tmp / .bak after a replace");
    CHECK(blt2_save_recover(p, &note) == false && note.empty(), "nothing to recover after a clean replace");
  }
  {  // 3. a stale .bak (a write that stopped after its second rename) is removed by the next write
    const std::string p = fresh("stale_bak");
    put_file(p, "NEW1");
    put_file(p + ".bak", "OLD0");
    CHECK(write(p, "NEW2", &err), err.c_str());
    CHECK(slurp(p) == "NEW2" && !exists(p + ".bak"), "stale .bak handled");
  }
  {  // 4. killed between the two renames: <save> missing, .bak = old, .tmp = new
    const std::string p = fresh("killed_between");
    put_file(p + ".bak", "OLD0");
    put_file(p + ".tmp", "NEW1");
    CHECK(blt2_save_recover(p, &note), "recovered from .bak");
    CHECK(slurp(p) == "OLD0" && !exists(p + ".bak"), "the old save is back");
    CHECK(note.find("restored") != std::string::npos, "the note says so");
    CHECK(write(p, "NEW2", &err), err.c_str());   // the leftover .tmp is truncated by the next write
    CHECK(slurp(p) == "NEW2" && !exists(p + ".tmp") && !exists(p + ".bak"), "next write after recovery");
  }
  {  // 5. an empty save with a good .bak
    const std::string p = fresh("empty_final");
    put_file(p, "");
    put_file(p + ".bak", "OLD0");
    CHECK(blt2_save_recover(p, &note), "recovered over an empty save");
    CHECK(slurp(p) == "OLD0", "empty save replaced by .bak");
  }
  {  // 6. a good save is never replaced by a .bak
    const std::string p = fresh("good_final");
    put_file(p, "GOOD");
    put_file(p + ".bak", "OLD0");
    CHECK(!blt2_save_recover(p, &note), "no recovery over a good save");
    CHECK(slurp(p) == "GOOD", "good save untouched");
  }
  {  // 7. nothing at all / an empty .bak: nothing to do
    const std::string p = fresh("nothing");
    CHECK(!blt2_save_recover(p, &note), "nothing to recover");
    put_file(p + ".bak", "");
    CHECK(!blt2_save_recover(p, &note) && !exists(p), "an empty .bak is not used");
    CHECK(!blt2_save_recover("", &note), "empty path");
  }
  {  // 8. the old save survives a failed temporary write (directory in the way of .tmp)
    const std::string p = fresh("tmp_fails");
    put_file(p, "KEEP");
    fs::create_directories(p + ".tmp");
    CHECK(!write(p, "NEW1", &err), "a .tmp that cannot be written fails the write");
    CHECK(slurp(p) == "KEEP" && !exists(p + ".bak"), "old save untouched when .tmp fails");
    fs::remove_all(p + ".tmp");
  }
  {  // 9. the pending-save path (Platform::WriteNDSSave -> write-through) uses the same replace
    const std::string p = fresh("pending");
    blt2_save_reset();
    blt2_save_configure(p, false);
    const std::vector<uint8_t> a(512, 0xA5), b(512, 0x5A);
    blt2_save_note_write(a.data(), uint32_t(a.size()));
    blt2_save_note_write(b.data(), uint32_t(b.size()));
    CHECK(blt2_save_writes() == 2 && blt2_save_errors() == 0, "two write-throughs");
    CHECK(slurp(p) == std::string(b.begin(), b.end()) && !exists(p + ".bak"), "latest image on disk");
    blt2_save_reset();
  }
  {  // 10. [v3.1 SAVEWRITE] the debounce, the writer thread and the barrier on the Switch fork (fsdev's replace dance on the
     // writer thread; the logic is session/save_pending.h, shared with the desktop and tested there in detail)
    const std::string p = fresh("savewrite");
    blt2_save_reset();
    blt2_save_configure(p, false);
    blt2_save_set_write_through(false);
    blt2_save_set_async(true);
    const std::string img1(8192, 'a'), img2(8192, 'b'), img3(8192, 'c');
    auto note = [](const std::string& i) { blt2_save_note_write(reinterpret_cast<const uint8_t*>(i.data()), uint32_t(i.size())); };
    // a burst of three pieces: nothing on disk until it is quiet for kBlt2SaveQuietMs, then one write
    note(img1); CHECK(!blt2_save_tick(1000), "burst piece 1 is not written");
    note(img2); CHECK(!blt2_save_tick(1010), "burst piece 2 is not written");
    CHECK(!exists(p) && blt2_save_pending(), "nothing on disk during the burst");
    CHECK(!blt2_save_tick(1010 + kBlt2SaveQuietMs - 1), "not yet quiet");
    CHECK(blt2_save_tick(1010 + kBlt2SaveQuietMs), "quiet: handed to the writer");
    CHECK(blt2_save_flush_sync(), "the barrier waits for the writer");
    CHECK(blt2_save_writes() == 1 && slurp(p) == img2 && !exists(p + ".bak") && !exists(p + ".tmp"), "one write, the newest image");
    // a second save: the replace has an old file to move aside (fsdev: no rename over an existing file)
    note(img3);
    CHECK(!blt2_save_tick(5000), "a new burst");
    CHECK(blt2_save_flush_sync(), "exit: the pending image goes at once");
    CHECK(blt2_save_writes() == 2 && slurp(p) == img3 && !exists(p + ".bak") && !exists(p + ".tmp"), "second write replaced the first");
    // coalescing behind a busy writer
    blt2_save_test_hold_writer(true);
    note(img1); CHECK(blt2_save_flush(0, 0), "handed over");
    note(img2); CHECK(blt2_save_flush(0, 0), "handed over, replaces the one waiting");
    blt2_save_test_hold_writer(false);
    CHECK(blt2_save_flush_sync(), "barrier");
    CHECK(blt2_save_writes() == 3 && slurp(p) == img2, "two hand-overs behind a busy writer: one write");
    // a failure is kept and retried by the barrier
    fs::remove(p);
    fs::create_directories(p + ".tmp");   // the temporary cannot be created: the write fails
    note(img3);
    CHECK(!blt2_save_tick(9000), "stamp");
    CHECK(blt2_save_tick(9000 + kBlt2SaveQuietMs), "handed over");
    CHECK(!blt2_save_flush_sync(), "the barrier retries and reports the failure");
    CHECK(blt2_save_pending() && blt2_save_errors() >= 1, "still owed");
    fs::remove_all(p + ".tmp");
    CHECK(blt2_save_flush_sync(), "the disk is back");
    CHECK(slurp(p) == img3 && !blt2_save_pending(), "the owed image is in place");
    blt2_save_reset();
  }
  fs::remove_all(g_dir);
  std::printf("test_save_file_switch: all checks passed.\n");
  return 0;
}
