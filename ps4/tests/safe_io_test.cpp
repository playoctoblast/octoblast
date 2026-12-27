// ps4/tests/safe_io_test.cpp -- [3.5 PS4-9] host unit test of ps4/src/ps4_safe_io.{h,cpp}: which names count as temporary files, the
// flush-then-rename order, every injected failure (open, flush hard and soft, rename), and the console entry points on real files in a
// temporary folder (the log line, the counters). Build (from the repo root):
//   c++ -std=c++20 -O1 -Wall -Wextra -DPS4IO_NO_REAL -Ips4/src ps4/tests/safe_io_test.cpp ps4/src/ps4_safe_io.cpp -o safe_io_test && ./safe_io_test
#include "ps4_safe_io.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

using namespace blt2::ps4io;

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

// ---- the fake calls ------------------------------------------------------------------------------------------------------------
struct Fake {
    std::vector<std::string> calls;
    int open_result = 7;     // fd, or -errno
    int fsync_result = 0;    // 0 or errno
    int rename_result = 0;   // 0 or errno
    double t = 0.0;
};
Fake g_f;

int f_open(const char* p) {
    g_f.calls.push_back(std::string("open ") + p);
    return g_f.open_result;
}
int f_fsync(int fd) {
    g_f.calls.push_back("fsync " + std::to_string(fd));
    return g_f.fsync_result;
}
int f_close(int fd) {
    g_f.calls.push_back("close " + std::to_string(fd));
    return 0;
}
int f_rename(const char* a, const char* b) {
    g_f.calls.push_back(std::string("rename ") + a + " " + b);
    return g_f.rename_result;
}
double f_now() {
    g_f.t += 0.002;   // each reading is 2 ms later
    return g_f.t;
}
const Ops kFake{f_open, f_fsync, f_close, f_rename, f_now};

std::string joined() {
    std::string s;
    for (const auto& c : g_f.calls) s += c + ";";
    return s;
}
void reset() { g_f = Fake{}; }

void test_names() {
    CHECK(is_temp_name("/data/octoblast_test/launcher_settings.json.tmp"));
    CHECK(is_temp_name("/data/x/saves/slot1.sav.tmp.1234"));
    CHECK(is_temp_name("a.tmp") && is_temp_name("a.tmp.7") && is_temp_name("rel/a.b.tmp"));
    CHECK(!is_temp_name(".tmp"));                        // no stem
    CHECK(!is_temp_name("/data/x/saves/slot1.sav"));
    CHECK(!is_temp_name("a.tmp.") && !is_temp_name("a.tmp.x1") && !is_temp_name("a.tmp.12x") && !is_temp_name("a.tmpx"));
    CHECK(!is_temp_name("/data/x.tmp/file"));            // only the file name counts, not a folder
    CHECK(!is_temp_name("x.blt2-import-part") && !is_temp_name("") && !is_temp_name(nullptr));
    CHECK(is_save_temp_name("/d/slot1.sav.tmp.99") && is_save_temp_name("/d/save.sav.tmp"));
    CHECK(!is_save_temp_name("/d/launcher_settings.json.tmp") && !is_save_temp_name("/d/x.sav") && !is_save_temp_name(".sav.tmp"));
    CHECK(!is_save_temp_name("/d.sav.tmp/file"));
    CHECK(hard_sync_errno(5) && hard_sync_errno(28) && hard_sync_errno(69) && hard_sync_errno(122));
    CHECK(!hard_sync_errno(0) && !hard_sync_errno(22) && !hard_sync_errno(78) && !hard_sync_errno(45));
}

void test_order_and_soft_paths() {
    Result r;
    int err = -1;
    reset();
    CHECK(safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err) == 0 && err == 0);
    CHECK(joined() == "open /d/s.sav.tmp.5;fsync 7;close 7;rename /d/s.sav.tmp.5 /d/s.sav;");   // the flush comes before the rename
    CHECK(r.sync == Sync::Synced && r.renamed && !r.refused && r.sync_ms > 0 && r.rename_ms > 0);
    // settings: the same
    reset();
    CHECK(safe_rename(kFake, "/d/launcher_settings.json.tmp", "/d/launcher_settings.json", &r, &err) == 0);
    CHECK(joined() == "open /d/launcher_settings.json.tmp;fsync 7;close 7;rename /d/launcher_settings.json.tmp /d/launcher_settings.json;");
    // not a temporary file: no flush at all
    reset();
    CHECK(safe_rename(kFake, "/d/ps4_host.log", "/d/ps4_host.prev.log", &r, &err) == 0);
    CHECK(joined() == "rename /d/ps4_host.log /d/ps4_host.prev.log;" && r.sync == Sync::NotTemp);
    // the temporary file cannot be opened for the flush: the rename goes on as before
    reset();
    g_f.open_result = -13;
    CHECK(safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err) == 0);
    CHECK(joined() == "open /d/s.sav.tmp.5;rename /d/s.sav.tmp.5 /d/s.sav;" && r.sync == Sync::OpenFailed && r.sync_errno == 13);
    // a flush that is not supported (EINVAL, ENOSYS): the rename goes on; the descriptor is closed
    for (int e : {22, 78, 45}) {
        reset();
        g_f.fsync_result = e;
        CHECK(safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err) == 0 && r.sync == Sync::SoftFail && r.sync_errno == e);
        CHECK(contains(joined(), "close 7;rename"));
    }
    // a hard flush error on a settings file: renamed anyway (its writer deletes the old file when a rename fails)
    reset();
    g_f.fsync_result = 5;
    CHECK(safe_rename(kFake, "/d/launcher_settings.json.tmp", "/d/launcher_settings.json", &r, &err) == 0);
    CHECK(r.sync == Sync::HardFail && r.renamed && !r.refused && contains(joined(), "rename "));
}

void test_hard_failures() {
    Result r;
    int err = 0;
    for (int e : {5, 28, 69, 122}) {   // EIO, ENOSPC, EDQUOT (FreeBSD and musl numbers)
        reset();
        g_f.fsync_result = e;
        CHECK(safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err) == -1);
        CHECK(err == e && r.refused && !r.renamed && r.sync == Sync::HardFail);
        CHECK(joined() == "open /d/s.sav.tmp.5;fsync 7;close 7;");   // closed, and the old save is not touched (no rename)
    }
    // the rename itself fails (the folder is gone, a read-only mount)
    reset();
    g_f.rename_result = 2;
    CHECK(safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err) == -1 && err == 2 && r.rename_errno == 2 && !r.renamed && !r.refused);
    reset();
    g_f.rename_result = 30;
    CHECK(safe_rename(kFake, "/d/log", "/d/log.prev", &r, &err) == -1 && err == 30);
    // null arguments, no result pointer, no error pointer
    reset();
    CHECK(safe_rename(kFake, nullptr, "/d/x", &r, &err) == -1 && err == 22);
    CHECK(safe_rename(kFake, "/d/x.tmp", nullptr, nullptr, nullptr) == -1);
    reset();
    CHECK(safe_rename(kFake, "/d/x.sav.tmp", "/d/x.sav", nullptr, nullptr) == 0);
}

void test_line() {
    Result r;
    int err = 0;
    reset();
    safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err);
    std::string l = format_line("/d/s.sav", 8192, r, 12.34);
    CHECK(l == "disk write: s.sav 8192 B: 12.3 ms from create to done (flush 2.0 ms, rename 2.0 ms)");
    l = format_line("/d/s.sav", -1, r, -1.0);
    CHECK(contains(l, "s.sav ? B: from create not seen (flush"));
    reset();
    g_f.fsync_result = 5;
    safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err);
    CHECK(contains(format_line("/d/s.sav", 1, r, 1.0), "disk write FAILED: s.sav 1 B: 1.0 ms from create to done (flush FAILED errno 5: the old file stays, rename errno 0)"));
    reset();
    g_f.fsync_result = 22;
    safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err);
    CHECK(contains(format_line("/d/s.sav", 1, r, 1.0), "flush unsupported: errno 22, renamed anyway"));
    reset();
    g_f.open_result = -2;
    safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err);
    CHECK(contains(format_line("/d/s.sav", 1, r, 1.0), "flush skipped: open errno 2"));
    reset();
    g_f.rename_result = 2;
    safe_rename(kFake, "/d/s.sav.tmp.5", "/d/s.sav", &r, &err);
    CHECK(contains(format_line("/d/s.sav", 1, r, 1.0), "disk write FAILED: s.sav 1 B") && contains(format_line("/d/s.sav", 1, r, 1.0), "rename errno 2)"));
}

// ---- the console entry points, on real files --------------------------------------------------------------------------------------
std::vector<std::string> g_lines;
void collect(const char* l) { g_lines.push_back(l); }

bool write_file(const std::string& p, const std::string& d) {
    std::FILE* f = std::fopen(p.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(d.data(), 1, d.size(), f) == d.size();
    std::fclose(f);
    return ok;
}
std::string read_file(const std::string& p) {
    std::string s;
    if (std::FILE* f = std::fopen(p.c_str(), "rb")) {
        char c[256];
        size_t k;
        while ((k = std::fread(c, 1, sizeof c, f)) > 0) s.append(c, k);
        std::fclose(f);
    }
    return s;
}

void test_real(const std::string& dir) {
    ps4io_set_log(collect);
    const std::string save = dir + "/slot1.sav", tmp = dir + "/slot1.sav.tmp.4242";
    CHECK(write_file(save, "OLD SAVE"));
    ps4io_note_create(tmp.c_str());
    CHECK(write_file(tmp, std::string(8192, 'n')));
    CHECK(ps4io_rename(tmp.c_str(), save.c_str()) == 0);
    CHECK(read_file(save) == std::string(8192, 'n'));
    struct stat st {};
    CHECK(::stat(tmp.c_str(), &st) != 0);   // the temporary name is gone
    CHECK(g_lines.size() == 1 && contains(g_lines[0], "disk write: slot1.sav 8192 B: ") && contains(g_lines[0], " ms from create to done (flush "));
    CHECK(!contains(g_lines[0], "from create not seen"));
    // a write whose create was not seen (the clock part says so)
    const std::string tmp2 = dir + "/launcher_settings.json.tmp";
    CHECK(write_file(tmp2, "{}"));
    CHECK(ps4io_rename(tmp2.c_str(), (dir + "/launcher_settings.json").c_str()) == 0);
    CHECK(g_lines.size() == 2 && contains(g_lines[1], "disk write: launcher_settings.json 2 B: from create not seen"));
    CHECK(read_file(dir + "/launcher_settings.json") == "{}");
    // a plain rename (a log): no line, the file moves
    CHECK(write_file(dir + "/a.log", "log"));
    CHECK(ps4io_rename((dir + "/a.log").c_str(), (dir + "/a.prev.log").c_str()) == 0 && read_file(dir + "/a.prev.log") == "log");
    CHECK(g_lines.size() == 2);
    // a failed replace: the folder does not exist; the error comes back, the line says FAILED, the temp file stays for its writer
    const std::string tmp3 = dir + "/b.sav.tmp.9";
    CHECK(write_file(tmp3, "x"));
    errno = 0;
    CHECK(ps4io_rename(tmp3.c_str(), (dir + "/nope/b.sav").c_str()) == -1 && errno != 0);
    CHECK(g_lines.size() == 3 && contains(g_lines[2], "disk write FAILED: b.sav 1 B"));
    CHECK(::stat(tmp3.c_str(), &st) == 0);
    // a rename of a missing source
    CHECK(ps4io_rename((dir + "/ghost.tmp").c_str(), (dir + "/ghost").c_str()) == -1);
    // the summary
    char s[400];
    ps4io_summary(s, sizeof s);
    CHECK(contains(s, "disk writes so far: 4 (3 flushed, 1 without a flush, 0 hard flush errors, 0 refused, 2 failed)"));
    CHECK(contains(s, "slowest "));
    char tiny[8];
    ps4io_summary(tiny, sizeof tiny);
    CHECK(std::strlen(tiny) < sizeof tiny);
    ps4io_summary(nullptr, 5);
    ps4io_set_log(nullptr);
    // more than 64 quiet writes: only the first 64 are logged (the file would otherwise fill with equal lines)
    g_lines.clear();
    for (int i = 0; i < 70; ++i) {
        const std::string t = dir + "/m" + std::to_string(i) + ".sav.tmp.1";
        write_file(t, "m");
        ps4io_set_log(collect);
        ps4io_rename(t.c_str(), (dir + "/m" + std::to_string(i) + ".sav").c_str());
    }
    CHECK(g_lines.size() < 70);
}

}  // namespace

int main() {
    char tmpl[] = "/tmp/ps4_safe_io_test.XXXXXX";
    const char* d = mkdtemp(tmpl);
    if (!d) {
        std::printf("safe_io_test: mkdtemp failed\n");
        return 2;
    }
    test_names();
    test_order_and_soft_paths();
    test_hard_failures();
    test_line();
    test_real(d);
    const std::string rm = std::string("rm -rf '") + d + "'";
    if (std::strncmp(d, "/tmp/ps4_safe_io_test.", 22) == 0) (void)!std::system(rm.c_str());
    if (g_fail) {
        std::printf("safe_io_test: %d FAILURES\n", g_fail);
        return 1;
    }
    std::printf("safe_io_test: OK (0 failures)\n");
    return 0;
}
