// android/src/android_compat.h -- AND-2: force-included (-include) into app20's shared code when it is built for Android.
//
// minSdk is 26, but bionic has posix_spawn* only from API 28 (the NDK headers hide them below that). app/relay_child.cpp
// (the host's relay child process, a desktop feature) calls them. These wrappers look the functions up at run time and fail
// with ENOSYS where they do not exist, so libmain.so loads on API 26/27 and the shared file compiles unchanged.
// AND-9: Android hosts rooms in-process (android_lan_host.cpp; app/relay_child.cpp is no longer built for Android); the header
// is force-included into the in-process LAN server (octo_lansrv) too, for getentropy below.
#pragma once
#if defined(__ANDROID__) && __ANDROID_API__ < 28
#include <dlfcn.h>
#include <errno.h>
#include <spawn.h>
#include <sys/types.h>
#include <unistd.h>   // environ


#define OCTO_SPAWN_LOOKUP(NAME, RET, PARAMS, CALL)                                  \
  static inline RET NAME PARAMS {                                                   \
    using Fn = RET(*) PARAMS;                                                       \
    static Fn fn = reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, #NAME));                \
    return fn ? fn CALL : ENOSYS;                                                   \
  }

OCTO_SPAWN_LOOKUP(posix_spawn_file_actions_init, int, (posix_spawn_file_actions_t* a), (a))
OCTO_SPAWN_LOOKUP(posix_spawn_file_actions_destroy, int, (posix_spawn_file_actions_t* a), (a))
OCTO_SPAWN_LOOKUP(posix_spawn_file_actions_addopen, int, (posix_spawn_file_actions_t* a, int fd, const char* p, int fl, mode_t m), (a, fd, p, fl, m))
OCTO_SPAWN_LOOKUP(posix_spawn_file_actions_adddup2, int, (posix_spawn_file_actions_t* a, int fd, int nfd), (a, fd, nfd))
OCTO_SPAWN_LOOKUP(posix_spawnattr_init, int, (posix_spawnattr_t* a), (a))
OCTO_SPAWN_LOOKUP(posix_spawnattr_destroy, int, (posix_spawnattr_t* a), (a))
OCTO_SPAWN_LOOKUP(posix_spawnattr_setflags, int, (posix_spawnattr_t* a, short fl), (a, fl))
OCTO_SPAWN_LOOKUP(posix_spawnattr_setpgroup, int, (posix_spawnattr_t* a, pid_t g), (a, g))
OCTO_SPAWN_LOOKUP(posix_spawn, int,
                  (pid_t* pid, const char* path, const posix_spawn_file_actions_t* fa, const posix_spawnattr_t* at, char* const argv[], char* const envp[]),
                  (pid, path, fa, at, argv, envp))
#undef OCTO_SPAWN_LOOKUP

// [AND-9] getentropy is bionic's from API 28 as well; app20/lansrv/src/rng.cpp (the in-process LAN server's tokens and tickets)
// calls it. Below 28: the libc function when the running system has it, else the kernel's getrandom system call (Linux 3.17+),
// else /dev/urandom; -1 + errno on failure, as getentropy (at most 256 bytes per call).
#include <fcntl.h>
#include <sys/syscall.h>
static inline int getentropy(void* buf, size_t n) {
  using Fn = int (*)(void*, size_t);
  static Fn fn = reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, "getentropy"));
  if (n > 256) {
    errno = EIO;
    return -1;
  }
  if (fn) return fn(buf, n);
  size_t done = 0;
  unsigned char* p = static_cast<unsigned char*>(buf);
#if defined(__NR_getrandom)
  while (done < n) {
    const long r = syscall(__NR_getrandom, p + done, n - done, 0);
    if (r > 0) {
      done += static_cast<size_t>(r);
    } else if (r < 0 && errno == EINTR) {
      continue;
    } else {
      break;
    }
  }
  if (done == n) return 0;
#endif
  const int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  while (done < n) {
    const ssize_t r = read(fd, p + done, n - done);
    if (r > 0) {
      done += static_cast<size_t>(r);
    } else if (r < 0 && errno == EINTR) {
      continue;
    } else {
      close(fd);
      errno = EIO;
      return -1;
    }
  }
  close(fd);
  return 0;
}
#endif
