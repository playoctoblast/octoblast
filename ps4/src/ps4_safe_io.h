/* ps4/src/ps4_safe_io.h -- [3.5 PS4-9] safe replacement of the app's own files on the PS4: flush the new file BEFORE it takes the old
 * one's name, and time the write.
 *
 * The shared writers already replace a file the safe way round: the new content goes to "<name>.tmp" (settings: launcher_settings.json.tmp)
 * or "<save>.tmp.<pid>" (the save: app20/session/save_file.cpp), is closed, and rename() puts it over the old file. What they do not
 * do (no flush to the disk: "as before", R2-CR-5) is make the new bytes permanent before the rename. A power cut or a crash of the
 * console between the rename and the disk's own write-back can leave the NEW name on an empty file. The PS4 link therefore wraps
 * rename() (ps4/src/path_map.c, the same --wrap family as the Kurulum path map): when the source is such a temporary file, it is
 * flushed with fsync() first; then the real rename runs. Nothing in the shared sources changes, and the file content, name and
 * place stay exactly as they were.
 *
 * Failure rules (ps4/tests/safe_io_test.cpp runs them with injected failures):
 *   * a save's temporary file (".sav.tmp.<pid>") whose fsync fails with a HARD error (EIO, ENOSPC, EDQUOT: the bytes did not
 *     reach the disk) is NOT renamed over the old save: rename returns -1 and the old save stays. The writer already treats a
 *     failed rename as a failed write (it removes its temporary file and tries again after the next quiet period);
 *   * any other temporary file (settings) is renamed whatever the flush said: its writer deletes the old file when a rename fails
 *     (app/settings_store.cpp save_settings), so refusing would turn a flush error into a lost settings file. The flush result is logged;
 *   * a flush that fails softly (EINVAL, ENOSYS, ... a file system without it) or a temporary file that cannot be opened for the
 *     flush: the rename goes on as it did before this change (logged once per kind);
 *   * a file that is not a temporary one: rename() is the real rename, untouched.
 * The time from creating the temporary file (open with O_CREAT, noted by the open wrap) to the end of the rename is measured, and one
 * log line per write names the file, its size, that time, and the flush and rename shares of it: the number the console run needs for
 * "save time at the start of a game" (docs/v35/PS4-9.md).
 *
 * errno values: this toolchain's <errno.h> is musl's, the console's libkernel is FreeBSD's. EIO (5) and ENOSPC (28) are the same in
 * both; EDQUOT is 69 in FreeBSD and 122 in musl: both count. */
#ifndef PS4_SAFE_IO_H
#define PS4_SAFE_IO_H

#include <stddef.h>

#ifdef __cplusplus
#include <cstdint>
#include <string>

namespace blt2::ps4io {

// The calls the rules make; the console gives the real ones, the test fakes. Return 0 on success, or the error number (> 0).
// open_ro returns the descriptor (>= 0) or -errno.
struct Ops {
    int (*open_ro)(const char* path);
    int (*fsync_fd)(int fd);
    int (*close_fd)(int fd);
    int (*rename_fn)(const char* from, const char* to);
    double (*now_s)();
};

enum class Sync : int { NotTemp = 0, Synced, OpenFailed, SoftFail, HardFail };

struct Result {
    Sync sync = Sync::NotTemp;
    int sync_errno = 0;
    int rename_errno = 0;
    bool renamed = false;
    bool refused = false;      // a save's flush failed hard: the old file was left alone
    double sync_ms = 0.0;
    double rename_ms = 0.0;
};

// "<x>.tmp" or "<x>.tmp.<digits>": the temporary names of the shared writers (settings, save, the new writers of this job)
bool is_temp_name(const char* path);
// "<x>.sav.tmp" or "<x>.sav.tmp.<digits>": a game save's temporary file (the one a hard flush error may refuse to rename)
bool is_save_temp_name(const char* path);
bool hard_sync_errno(int e);

// The rule: flush a temporary source, then rename. Returns 0 (renamed) or -1 (not renamed: *err holds why; the rename's own error,
// or the flush's for a refusal).
int safe_rename(const Ops& ops, const char* from, const char* to, Result* out, int* err);

// the log line of one finished write (no newline); `bytes` < 0: unknown; `total_ms` < 0: the create was not seen
std::string format_line(const char* to, long long bytes, const Result& r, double total_ms);

}  // namespace blt2::ps4io

extern "C" {
#endif

/* the body of the console's rename wrap (path_map.c __wrap_rename): the paths are already mapped */
int ps4io_rename(const char* from, const char* to);
/* the open wrap tells the module that `path` (mapped) was created: the start of a write's clock. Cheap for every other name. */
void ps4io_note_create(const char* path);
/* one line per finished write goes here (the host log); nullptr: silent. May be called on the writer thread. */
void ps4io_set_log(void (*fn)(const char* line));
/* a summary of the writes so far: "disk writes: n (m flushed ...), total ... ms, slowest ... ms (<file>), ..." */
void ps4io_summary(char* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
