/* ps4/src/libc_sys.c -- PS4-6: entropy and CPU-count/page-size wraps for the OpenOrbis toolchain (console evidence:
 * docs/evidence/ps4_s8_20261109/probe_sys.log, FW 9.00).
 *
 *  getentropy / getrandom   the toolchain's musl issues a Linux syscall number: both returned -1 errno 78 (ENOSYS) on the
 *                           console. lansrv/src/rng.cpp calls getentropy() (room keys), so it MUST work. Source: the
 *                           kern.arandom sysctl (worked on the console: 16 bytes, different in every launch), then
 *                           /dev/urandom (worked too), else EIO. std::random_device (libc++, /dev/urandom flavour) and the
 *                           shared guest-MAC code (app/settings_store.cpp) already worked and are not touched.
 *  sysconf                  the toolchain's <unistd.h> numbers are Linux's (_SC_NPROCESSORS_ONLN 84, _SC_PAGESIZE 30) but the
 *                           function is libkernel's FreeBSD one: std::thread::hardware_concurrency() printed 200112 and
 *                           sysconf(_SC_PAGESIZE) -1 on the console (K6). The three queries the program can make are mapped to
 *                           FreeBSD's numbers (NPROCESSORS_CONF 57, NPROCESSORS_ONLN 58, PAGESIZE 47: 8, 8, 16384 on the console).
 *
 * Link with --wrap=getentropy --wrap=getrandom --wrap=sysconf (ps4_use_libc_shims()). Host unit test:
 * ps4/tests/libc_wraps_test.cpp renames the wraps with -D__wrap_<name>=<name>_t and supplies fake sysctlbyname/__real_sysconf. */
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>

/* libkernel's FreeBSD sysctl (the toolchain ships no <sys/sysctl.h>) */
extern int sysctlbyname(const char* name, void* oldp, size_t* oldlenp, const void* newp, size_t newlen);
extern long __real_sysconf(int name);

#define PS4_FBSD_SC_NPROCESSORS_CONF 57
#define PS4_FBSD_SC_NPROCESSORS_ONLN 58
#define PS4_FBSD_SC_PAGESIZE 47
/* Linux/musl numbers of the toolchain header, spelled out so the file also builds against a host <unistd.h> in the test */
#define PS4_LINUX_SC_PAGESIZE 30
#define PS4_LINUX_SC_NPROCESSORS_CONF 83
#define PS4_LINUX_SC_NPROCESSORS_ONLN 84

long __wrap_sysconf(int name) {
    switch (name) {
        case PS4_LINUX_SC_NPROCESSORS_CONF: return __real_sysconf(PS4_FBSD_SC_NPROCESSORS_CONF);
        case PS4_LINUX_SC_NPROCESSORS_ONLN: return __real_sysconf(PS4_FBSD_SC_NPROCESSORS_ONLN);
        case PS4_LINUX_SC_PAGESIZE: return __real_sysconf(PS4_FBSD_SC_PAGESIZE);
        default: return __real_sysconf(name);
    }
}

/* fill out[0..n) from the kernel; 0 = ok, -1 = every source failed */
static int ps4_fill_random(uint8_t* out, size_t n) {
    size_t done = 0;
    while (done < n) {
        size_t l = n - done;
        if (l > 256) l = 256;   /* kern.arandom hands out at most 256 bytes per call */
        size_t got = l;
        if (sysctlbyname("kern.arandom", out + done, &got, NULL, 0) != 0 || got == 0 || got > l) break;
        done += got;
    }
    if (done == n) return 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    while (done < n) {
        ssize_t r = read(fd, out + done, n - done);
        if (r <= 0) { close(fd); return -1; }
        done += (size_t)r;
    }
    close(fd);
    return 0;
}

int __wrap_getentropy(void* buf, size_t len) {
    if (len > 256) { errno = EIO; return -1; }   /* getentropy's limit (lansrv/src/rng.cpp asks for at most 256) */
    if (len == 0) return 0;
    if (buf == NULL) { errno = EFAULT; return -1; }
    if (ps4_fill_random((uint8_t*)buf, len) != 0) { errno = EIO; return -1; }
    return 0;
}

ssize_t __wrap_getrandom(void* buf, size_t len, unsigned flags) {
    (void)flags;
    if (len == 0) return 0;
    if (buf == NULL) { errno = EFAULT; return -1; }
    if (ps4_fill_random((uint8_t*)buf, len) != 0) { errno = EIO; return -1; }
    return (ssize_t)len;
}
