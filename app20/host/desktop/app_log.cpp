// app20/host/desktop/app_log.cpp -- see app_log.h ([3.6 A-019 MAC-OPEN-GUNLUK]).
#include "host/desktop/app_log.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace blt2::host {
namespace fs = std::filesystem;

namespace {

#if defined(_WIN32)
// [3.7 X-ODA H-210] neither end is inherited: the LAN relay child (app/relay_child.cpp, CreateProcessW with inherited handles) held the
// log pipe's write end, so quitting with a room open waited ~2 s for a copier that could not see the end
int sys_pipe(int fds[2]) { return _pipe(fds, 1 << 16, _O_BINARY | _O_NOINHERIT); }
void sys_no_inherit(int fd) {   // _dup2 makes an inheritable copy whatever the source was
  const intptr_t h = _get_osfhandle(fd);
  if (h != -1 && h != -2) SetHandleInformation(reinterpret_cast<HANDLE>(h), HANDLE_FLAG_INHERIT, 0);
}
int sys_dup(int fd) { return _dup(fd); }
int sys_dup2(int a, int b) { return _dup2(a, b); }
int sys_close(int fd) { return _close(fd); }
int sys_read(int fd, void* b, unsigned n) { return _read(fd, b, n); }
int sys_write(int fd, const void* b, unsigned n) { return _write(fd, b, n); }
int sys_open_null() { return _open("NUL", _O_WRONLY); }
int sys_high(int fd) { return fd; }
#else
void sys_no_inherit(int) {}   // (posix_spawn file actions give the relay child its own stderr)
int sys_pipe(int fds[2]) { return ::pipe(fds); }
int sys_dup(int fd) { return ::dup(fd); }
int sys_dup2(int a, int b) { return ::dup2(a, b); }
int sys_close(int fd) { return ::close(fd); }
int sys_read(int fd, void* b, unsigned n) { return int(::read(fd, b, n)); }
int sys_write(int fd, const void* b, unsigned n) { return int(::write(fd, b, n)); }
int sys_open_null() { return ::open("/dev/null", O_WRONLY); }
// a descriptor above 2 (a process started with stdio closed gets pipe ends numbered 0..2, and fd 2 must stay ours to replace)
int sys_high(int fd) {
  if (fd > 2) return fd;
  const int h = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
  if (h >= 0) ::close(fd);
  return h;
}
#endif

struct State {
  std::mutex m;
  bool on = false;
  int pipe_r = -1, pipe_w = -1;   // pipe_w is fd 2 while on
  int orig = -1;                  // the stderr the process had (-1: none, or not kept)
  FILE* file = nullptr;
  fs::path path, prev;
  uint64_t max_bytes = kAppLogDefaultMaxBytes;
  uint64_t written = 0;
  std::thread th;
  std::atomic<bool> finished{false};   // the copier has seen the end of the pipe
};
State& st() {
  static State* s = new State;   // never destroyed: the thread may outlive static destruction in a hard exit
  return *s;
}

void write_all(int fd, const char* p, size_t n) {
  while (n > 0) {
    const int w = sys_write(fd, p, unsigned(n > (1u << 20) ? (1u << 20) : n));
    if (w <= 0) {
      if (w < 0 && errno == EINTR) continue;
      return;   // a closed terminal or full pipe must never stop the log
    }
    p += w;
    n -= size_t(w);
  }
}

// the copier: pipe -> file (+ the original stderr)
void pump(State* s) {
  char buf[4096];
  for (;;) {
    const int n = sys_read(s->pipe_r, buf, sizeof buf);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;   // every writer closed: stop() restored fd 2
    if (s->orig >= 0) write_all(s->orig, buf, size_t(n));
    if (s->file != nullptr) {
      if (s->written + uint64_t(n) > s->max_bytes && s->written > 0) {   // rotate: this generation is full
        std::fclose(s->file);
        std::error_code ec;
        fs::remove(s->prev, ec);
        fs::rename(s->path, s->prev, ec);
        s->file = std::fopen(s->path.string().c_str(), "wb");
        s->written = 0;
      }
      if (s->file != nullptr) {
        std::fwrite(buf, 1, size_t(n), s->file);
        std::fflush(s->file);   // a crash right after the line must not lose it
        s->written += uint64_t(n);
      }
    }
  }
  s->finished.store(true);
}

}  // namespace

std::string AppLog::dir_for(const std::string& logs, const std::string& root) { return logs.empty() ? root : logs; }

bool AppLog::running() { return st().on; }

std::string AppLog::path() {
  State& s = st();
  std::lock_guard<std::mutex> g(s.m);
  return s.on ? s.path.string() : std::string();
}

bool AppLog::start(const std::string& dir, uint64_t max_bytes, bool keep_original) {
  if (dir.empty()) return false;
  if (const char* o = std::getenv("BLT2_APP_LOG"); o != nullptr && (!std::strcmp(o, "off") || !std::strcmp(o, "0"))) return false;
  State& s = st();
  std::lock_guard<std::mutex> g(s.m);
  if (s.on) return false;
  if (const char* k = std::getenv("BLT2_APP_LOG_MAX_KB"); k != nullptr && *k != '\0') {
    char* e = nullptr;
    const unsigned long v = std::strtoul(k, &e, 10);
    if (e != nullptr && *e == '\0' && v >= 1) max_bytes = uint64_t(v) * 1024u;
  }
  std::error_code ec;
  const fs::path d = fs::u8path(dir);
  fs::create_directories(d, ec);
  if (ec) return false;
  s.path = d / "app20.log";
  s.prev = d / "app20.prev.log";
  if (fs::exists(s.path, ec)) {   // one generation of the previous run
    fs::remove(s.prev, ec);
    fs::rename(s.path, s.prev, ec);
  }
  s.file = std::fopen(s.path.string().c_str(), "wb");
  if (s.file == nullptr) return false;
  s.written = 0;
  s.max_bytes = max_bytes < 4096 ? 4096 : max_bytes;
  int p[2];
  if (sys_pipe(p) != 0) {
    std::fclose(s.file);
    s.file = nullptr;
    return false;
  }
  p[0] = sys_high(p[0]);
  p[1] = sys_high(p[1]);
  if (p[0] < 0 || p[1] < 0) {
    if (p[0] >= 0) sys_close(p[0]);
    if (p[1] >= 0) sys_close(p[1]);
    std::fclose(s.file);
    s.file = nullptr;
    return false;
  }
  std::fflush(stderr);
  s.orig = keep_original ? sys_dup(2) : -1;
  if (sys_dup2(p[1], 2) < 0) {
    if (s.orig >= 0) sys_close(s.orig);
    s.orig = -1;
    sys_close(p[0]);
    sys_close(p[1]);
    std::fclose(s.file);
    s.file = nullptr;
    return false;
  }
  sys_no_inherit(2);
  s.pipe_r = p[0];
  s.pipe_w = p[1];   // fd 2 is its twin; this copy is closed at once so stop() only has fd 2 left to restore
  sys_close(s.pipe_w);
  s.pipe_w = -1;
  s.finished.store(false);
  s.on = true;
  s.th = std::thread(pump, &s);
  return true;
}

void AppLog::stop() {
  State& s = st();
  std::thread th;
  {
    std::lock_guard<std::mutex> g(s.m);
    if (!s.on) return;
    s.on = false;
    std::fflush(stderr);
    if (s.orig >= 0) {
      sys_dup2(s.orig, 2);   // fd 2 was the pipe's last writer: the copier sees the end after it drains
    } else {
      const int nul = sys_open_null();
      if (nul >= 0) {
        sys_dup2(nul, 2);
        sys_close(nul);
      }
    }
    th = std::move(s.th);
  }
  // fd 2 was the pipe's last writer, so the copier drains and ends at once; a child process that inherited fd 2 and still runs would
  // keep the pipe open: wait a moment, then leave the copier running (it ends with the process) rather than hang the app's exit
  for (int i = 0; i < 100 && !s.finished.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  if (!s.finished.load()) {
    if (th.joinable()) th.detach();
    return;
  }
  if (th.joinable()) th.join();
  std::lock_guard<std::mutex> g(s.m);
  sys_close(s.pipe_r);
  s.pipe_r = -1;
  if (s.orig >= 0) sys_close(s.orig);
  s.orig = -1;
  if (s.file != nullptr) std::fclose(s.file);
  s.file = nullptr;
}

}  // namespace blt2::host
