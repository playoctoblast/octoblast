/* ps4/src/path_map.c -- PS4-8: the console's fixed Kurulum place, by a link-time path map (no shared source edited).
 *
 * Why: the shared app code gives every console ONE fixed place for the player's own game file (app_api.h kSwitchRomPath,
 * "sdmc:/switch/octoblast/..."; E-FREEBIOS: no BIOS files any more), and setup.cpp uses that fixed path
 * for Os::Ps4 too (SetupModel::configure(fixed = ... || os == Ps4)). On the PS4 that string is a relative path that names
 * nothing. app20/app is an input of the desktop room identity, so the PS4 maps the prefix here instead:
 *
 *     sdmc:/switch/octoblast/<rest>   ->   <BLT2_PS4_DATA_DIR>/<rest>
 *
 * i.e. /data/octoblast_test/blt2.nds for the TEST channel and the same
 * under /data/octoblast for the live channel (the owner copies them there by FTP; nothing ROM-derived is ever packaged).
 * Every other path is passed through unchanged.
 *
 * How: the libc of the OpenOrbis toolchain is static and reaches the kernel through these imported calls (llvm-nm -D of the
 * PS4-6 eboot: open, stat, lstat, mkdir, rename, unlink, rmdir, truncate, chdir); fopen, std::ifstream, std::filesystem and
 * opendir all end in them. The link wraps them (--wrap=..., ps4_app.cmake ps4_use_path_map) so every caller in the program,
 * libc and libc++ included, goes through the map. A path that does not start with the prefix costs one strncmp. */
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "ps4_channel.h"
#include "ps4_safe_io.h"   /* [3.5 PS4-9] the rename wrap flushes a temporary file first, and times the write */

#define PM_PREFIX "sdmc:/switch/octoblast/"
#define PM_PREFIX_LEN (sizeof(PM_PREFIX) - 1)
#define PM_MAX 1024

int __real_open(const char* path, int flags, ...);
int __real_stat(const char* path, struct stat* st);
int __real_lstat(const char* path, struct stat* st);
int __real_mkdir(const char* path, mode_t mode);
int __real_rename(const char* from, const char* to);
int __real_unlink(const char* path);
int __real_rmdir(const char* path);
int __real_truncate(const char* path, off_t len);
int __real_chdir(const char* path);

/* the mapped path in `buf`, or `path` itself when it does not start with the prefix (or the result would not fit) */
static const char* pm_map(const char* path, char* buf) {
    if (path == NULL || strncmp(path, PM_PREFIX, PM_PREFIX_LEN) != 0) return path;
    const size_t d = sizeof(BLT2_PS4_DATA_DIR) - 1, r = strlen(path + PM_PREFIX_LEN);
    if (d + 1 + r + 1 > PM_MAX) return path;
    memcpy(buf, BLT2_PS4_DATA_DIR, d);
    buf[d] = '/';
    memcpy(buf + d + 1, path + PM_PREFIX_LEN, r + 1);
    return buf;
}

/* for the log and the host-side tests: what a path maps to (the same rule) */
const char* ps4pm_map(const char* path, char* buf, size_t cap) {
    if (cap < PM_MAX) return path;
    return pm_map(path, buf);
}

int __wrap_open(const char* path, int flags, ...) {
    char b[PM_MAX];
    va_list ap;
    va_start(ap, flags);
    const int mode = va_arg(ap, int);   /* always read: the real open takes the third argument either way */
    va_end(ap);
    const char* mapped = pm_map(path, b);
    if (flags & O_CREAT) ps4io_note_create(mapped);   /* [3.5 PS4-9] the start of a temporary file's write (a no-op for other names) */
    return __real_open(mapped, flags, mode);
}
int __wrap_stat(const char* path, struct stat* st) {
    char b[PM_MAX];
    return __real_stat(pm_map(path, b), st);
}
int __wrap_lstat(const char* path, struct stat* st) {
    char b[PM_MAX];
    return __real_lstat(pm_map(path, b), st);
}
int __wrap_mkdir(const char* path, mode_t mode) {
    char b[PM_MAX];
    return __real_mkdir(pm_map(path, b), mode);
}
int __wrap_rename(const char* from, const char* to) {
    char a[PM_MAX], b[PM_MAX];
    return ps4io_rename(pm_map(from, a), pm_map(to, b));   /* [3.5 PS4-9] ps4_safe_io.cpp: flush a temporary file, then __real_rename */
}
int __wrap_unlink(const char* path) {
    char b[PM_MAX];
    return __real_unlink(pm_map(path, b));
}
int __wrap_rmdir(const char* path) {
    char b[PM_MAX];
    return __real_rmdir(pm_map(path, b));
}
int __wrap_truncate(const char* path, off_t len) {
    char b[PM_MAX];
    return __real_truncate(pm_map(path, b), len);
}
int __wrap_chdir(const char* path) {
    char b[PM_MAX];
    return __real_chdir(pm_map(path, b));
}
