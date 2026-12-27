// app20/app/settings_store.cpp -- storage F10, launcher_settings.json, address forms, names (owner: track C).
//
// Ported from launcher/src/storage.rs (folders), main.rs (LauncherConfig, normalize_server_addr,
// internet_addr, base_dir_from_exe, server_bin_candidates), net.rs (random_mac, valid_mac) and ui.rs
// (tr_genitive, auto_room_name, runner_name). Behaviour and thresholds are kept one-to-one; the Rust unit
// tests are ported in tests/app_tests/test_storage.cpp and test_launcher.cpp.
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__SWITCH__)
// the layer rules keep libnx out of app/: host/switch/entropy_switch.cpp wraps randomGet
extern "C" void blt2_switch_random_bytes(void* out, size_t n);
#endif
#include "app/app_api.h"
#include "app/events/event_wire.h"   // [3.5 EVT-UI] id_valid / secret_valid for the two event secrets
#include "app/internal.h"
#include "app/json.h"
#include "app/lobby_chan.h"   // [3.7 X-MASTER] hex / unhex of the remembered password keys
#include "app/net_sock.h"
#include "app/utf8.h"

// [RV2-1] the v3 import's lock between processes. The Switch and the PS4 run one app process at a time: no lock there
#if defined(__SWITCH__) || defined(__ORBIS__) || defined(__PROSPERO__)
#define BLT2_IMPORT_LOCK 0
#else
#define BLT2_IMPORT_LOCK 1
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/file.h>
#endif
#endif

namespace blt2::app {

namespace fs = std::filesystem;

ImportRenameFn g_import_rename_for_tests = nullptr;   // [RV-PL1-1] internal.h: app_tests only
int g_import_lock_wait_ms = 10000;                    // [RV2-1] internal.h
ImportStatusFn g_import_status_fails_for_tests = nullptr;   // [R2-CR-2] internal.h: app_tests only
ImportStatusFn g_path_text_fails_for_tests = nullptr;       // [R2P-4] internal.h: app_tests only

namespace {

fs::path P(const std::string& s) { return fs::u8path(s); }

// [R2P-4] the last path the storage code turned into text. Turning a name into UTF-8 can throw filesystem_error (MinGW's
// libstdc++: a Windows name that is not valid UTF-16, such as an unpaired surrogate, which NTFS allows); the guard in
// resolve_data_dirs then names this path
thread_local fs::path t_text_at;

std::string to_text(const fs::path& p) {
  if (g_path_text_fails_for_tests) {   // app_tests: this name cannot be turned into text, as such a name on Windows
    std::string s = p.u8string();
    if (g_path_text_fails_for_tests(s)) {
      throw fs::filesystem_error("Cannot convert character sequence", std::make_error_code(std::errc::illegal_byte_sequence));
    }
    return s;
  }
  return p.u8string();
}

std::string S(const fs::path& p) {
  t_text_at = p;
  return to_text(p);
}

// the file name of `p` as text (on a failure the guard names all of `p`)
std::string name_of(const fs::path& p) {
  t_text_at = p;
  return to_text(p.filename());
}

// [R2P-4] a path for the log that never throws: POSIX names are bytes already; on Windows the native UTF-16 by hand, an
// unpaired surrogate written as a backslash-u escape (four hex digits)
std::string printable(const fs::path& p) {
#if defined(_WIN32)
  const std::wstring& w = p.native();
  std::string out;
  auto put = [&out](uint32_t c) {
    if (c < 0x80) {
      out += static_cast<char>(c);
    } else if (c < 0x800) {
      out += static_cast<char>(0xC0 | (c >> 6));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      out += static_cast<char>(0xE0 | (c >> 12));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (c >> 18));
      out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    }
  };
  for (size_t i = 0; i < w.size(); ++i) {
    const uint32_t c = static_cast<uint16_t>(w[i]);
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < w.size() && static_cast<uint16_t>(w[i + 1]) >= 0xDC00 &&
        static_cast<uint16_t>(w[i + 1]) <= 0xDFFF) {
      put(0x10000 + ((c - 0xD800) << 10) + (static_cast<uint16_t>(w[i + 1]) - 0xDC00));
      ++i;
    } else if (c >= 0xD800 && c <= 0xDFFF) {
      char b[8];
      std::snprintf(b, sizeof b, "\\u%04X", static_cast<unsigned>(c));
      out += b;
    } else {
      put(c);
    }
  }
  return out;
#else
  return p.native();
#endif
}

unsigned long process_id() {
#if defined(_WIN32)
  return static_cast<unsigned long>(_getpid());
#elif defined(__SWITCH__)
  return static_cast<unsigned long>(std::time(nullptr) & 0xFFFF);   // newlib has no real pid
#else
  return static_cast<unsigned long>(getpid());
#endif
}

// create_new + write + sync, like OpenOptions::new().write(true).create_new(true) + write_all + sync_all
bool create_new_and_write(const fs::path& p, const char* data) {
#if defined(_WIN32)
  const int fd = _wopen(p.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
  if (fd < 0) return false;
  const int len = static_cast<int>(std::strlen(data));
  bool ok = _write(fd, data, static_cast<unsigned>(len)) == len;
  ok = (_commit(fd) == 0) && ok;
  _close(fd);
  return ok;
#else
  const int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) return false;
  const size_t len = std::strlen(data);
  bool ok = write(fd, data, len) == static_cast<ssize_t>(len);
#if !defined(__SWITCH__)
  ok = (fsync(fd) == 0) && ok;
#endif
  close(fd);
  return ok;
#endif
}

std::string ascii_lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

std::string trim(const std::string& s) { return utf8::trim(s); }

DataDirs bundle_dirs(const fs::path& base, Reason reason) {
  DataDirs d;
  d.location = Location::Bundle;
  d.reason = reason;
  d.root = S(base);
  d.saves = S(base / "saves");
  d.settings = S(base / "launcher_settings.json");
  d.logs.clear();
  return d;
}

DataDirs user_dirs(const fs::path& dir, Reason reason) {
  DataDirs d;
  d.location = Location::UserData;
  d.reason = reason;
  d.root = S(dir);
  d.saves = S(dir / "saves");
  d.settings = S(dir / "launcher_settings.json");
  d.logs = S(dir / "logs");
  return d;
}

// [PKG-10] `data` into the new file `p` (never over an existing one), on the disk before it returns
bool write_new_synced(const fs::path& p, const std::string& data) {
#if defined(_WIN32)
  const int fd = _wopen(p.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
  if (fd < 0) return false;
  size_t done = 0;
  bool ok = true;
  while (ok && done < data.size()) {
    const unsigned chunk = static_cast<unsigned>(std::min<size_t>(data.size() - done, 1u << 20));
    const int w = _write(fd, data.data() + done, chunk);
    ok = w > 0;
    if (ok) done += static_cast<size_t>(w);
  }
  ok = (_commit(fd) == 0) && ok;
  _close(fd);
  return ok;
#else
  const int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) return false;
  size_t done = 0;
  bool ok = true;
  while (ok && done < data.size()) {
    const ssize_t w = write(fd, data.data() + done, data.size() - done);
    ok = w > 0;
    if (ok) done += static_cast<size_t>(w);
  }
#if !defined(__SWITCH__)
  ok = (fsync(fd) == 0) && ok;
#endif
  close(fd);
  return ok;
#endif
}

bool ends_with_sav(const fs::path& p) {
  const std::string name = ascii_lower(name_of(p));
  return name.size() >= 4 && name.compare(name.size() - 4, 4, ".sav") == 0;
}

// the v3 import's temporary copy "<name>.blt2-import": [R1-CR-3] complete by construction, since a copy is written as
// "<name>.blt2-import-part", flushed to the disk and only then renamed to it. A "-part" file may be cut short
constexpr char kTmpSuffix[] = ".blt2-import";
constexpr size_t kTmpSuffixLen = sizeof(kTmpSuffix) - 1;
constexpr char kPartSuffix[] = ".blt2-import-part";
constexpr const char* kSettingsFiles[] = {"launcher_settings.json", "input_config.json"};

bool has_suffix(const fs::path& p, const char* suffix) {
  const std::string n = name_of(p);
  const size_t len = std::strlen(suffix);
  return n.size() > len && n.compare(n.size() - len, len, suffix) == 0;
}

// [R2-CR-2] what is at `p` (a link is not followed): file_type::not_found only when the file system says nothing is
// there; file_type::none when its state cannot be read (an I/O error, no permission). The import never reads `none` as
// "nothing there": a copy would then be renamed over the player's file
fs::file_type type_at(const fs::path& p) {
  if (g_import_status_fails_for_tests && g_import_status_fails_for_tests(S(p))) return fs::file_type::none;
  std::error_code ec;
  return fs::symlink_status(p, ec).type();
}

// [RV-PL1-1] every file of the import named "<name><suffix>" in the user folder `user`: in saves/ at any depth (links
// are not followed) and the settings files' next to saves/. Regular files only. [R2-CR-1] `why` (optional) says what
// could not be read: a folder that cannot be listed, or an entry whose state cannot be read. The files it hides are
// missing from the list, so a caller that must see every one of them fails on it
std::vector<fs::path> import_files(const fs::path& user, const char* suffix, std::string* why = nullptr) {
  std::vector<fs::path> v;
  auto unread = [why](const std::string& what) {
    if (why && why->empty()) *why = what;
  };
  std::error_code ec;
  const fs::path us = user / "saves";
  const fs::file_status st = fs::status(us, ec);
  if (fs::is_directory(st)) {
    fs::recursive_directory_iterator it(us, fs::directory_options::none, ec);
    fs::path at = us;
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      at = it->path();
      std::error_code e2;
      const fs::file_status es = it->symlink_status(e2);
      if (!fs::status_known(es)) {
        unread("cannot read the state of " + S(at) + ": " + e2.message());
      } else if (fs::is_regular_file(es) && has_suffix(at, suffix)) {
        v.push_back(at);
      }
    }
    if (ec) unread("cannot list " + S(us) + ": " + ec.message() + " (at " + S(at) + ")");
  } else if (!fs::status_known(st)) {
    unread("cannot read the state of " + S(us) + ": " + ec.message());
  }
  for (const char* name : kSettingsFiles) {
    const fs::path t = user / (std::string(name) + suffix);
    const fs::file_type ty = type_at(t);
    if (ty == fs::file_type::regular) v.push_back(t);
    if (ty == fs::file_type::none) unread("cannot read the state of " + S(t));
  }
  return v;
}

// a rename of the import: a copy's "-part" to its temporary name, or a temporary file into place (app_tests may refuse
// it or cut the import off there)
void put_in_place(const fs::path& from, const fs::path& to, std::error_code& ec) {
  ec.clear();
  if (g_import_rename_for_tests) {
    g_import_rename_for_tests(S(from), S(to), ec);
    if (ec) return;
  }
  fs::rename(from, to, ec);
}

// [RV2-1] One v3 import at a time per user folder: an OS lock on <user>/saves/.blt2-import-lock (flock on POSIX,
// LockFileEx on Windows), held for the whole import_bundle_data. The OS drops it when the process ends, so a crash never
// leaves it held; the file itself stays (removing a lock file while another start waits on it would break the lock).
// Without it two starts of the same first import (a double launch, which Windows allows) finished each other's renames.
// A file system that cannot lock fails the import (the start runs without a save path, the app's saves stay where they
// are, RV-PL1-2): running it unlocked would let a double launch place a temporary file the other start is still writing.
enum class LockResult { Held, Busy, Failed };

class ImportLock {
 public:
  ImportLock() = default;
  ImportLock(const ImportLock&) = delete;
  ImportLock& operator=(const ImportLock&) = delete;
  ~ImportLock() {
#if BLT2_IMPORT_LOCK && defined(_WIN32)
    if (h_ != INVALID_HANDLE_VALUE) {
      if (locked_) {
        OVERLAPPED ov{};
        UnlockFileEx(h_, 0, 1, 0, &ov);
      }
      CloseHandle(h_);
    }
#elif BLT2_IMPORT_LOCK
    if (fd_ >= 0) close(fd_);   // closing the descriptor drops the flock
#endif
  }

  // Held, or Busy: another start held it for all of `wait_ms`; Failed: the lock file cannot be opened or locked (`why`)
  LockResult acquire(const fs::path& file, int wait_ms, std::string* why) {
#if !BLT2_IMPORT_LOCK
    (void)file;
    (void)wait_ms;
    (void)why;
    return LockResult::Held;
#else
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(wait_ms, 0));
    for (;;) {
      const LockResult r = try_once(file, why);
      if (r != LockResult::Busy || std::chrono::steady_clock::now() >= deadline) return r;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
#endif
  }

 private:
#if BLT2_IMPORT_LOCK && defined(_WIN32)
  LockResult try_once(const fs::path& file, std::string* why) {
    if (h_ == INVALID_HANDLE_VALUE) {
      h_ = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
      if (h_ == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION) return LockResult::Busy;   // a scanner has it open
        *why = "cannot open " + S(file) + ": " + std::system_category().message(static_cast<int>(e));
        return LockResult::Failed;
      }
    }
    OVERLAPPED ov{};
    if (LockFileEx(h_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
      locked_ = true;
      return LockResult::Held;
    }
    const DWORD e = GetLastError();
    if (e == ERROR_LOCK_VIOLATION || e == ERROR_IO_PENDING) return LockResult::Busy;
    *why = "cannot lock " + S(file) + ": " + std::system_category().message(static_cast<int>(e));
    return LockResult::Failed;
  }
  HANDLE h_ = INVALID_HANDLE_VALUE;
  bool locked_ = false;
#elif BLT2_IMPORT_LOCK
  LockResult try_once(const fs::path& file, std::string* why) {
    if (fd_ < 0) {
      fd_ = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
      if (fd_ < 0) {
        *why = "cannot open " + S(file) + ": " + std::generic_category().message(errno);
        return LockResult::Failed;
      }
    }
    if (flock(fd_, LOCK_EX | LOCK_NB) == 0) return LockResult::Held;
    // a lock held through another descriptor (another start, or another import in this process) is EWOULDBLOCK
    const int e = errno;
    if (e == EWOULDBLOCK || e == EINTR) return LockResult::Busy;
    // ENOTSUP, EOPNOTSUPP, ENOLCK: a file system without locks
    *why = "cannot lock " + S(file) + ": " + std::generic_category().message(e);
    return LockResult::Failed;
  }
  int fd_ = -1;
#endif
};

// [PKG-10] A v3 build found saves in its own folder (`base`) and the user folder (`user`) holds none: copy base/saves
// (the whole tree: blt2_slot*.sav, backup/) and the settings files next to it (launcher_settings.json, input_config.json)
// into `user`, once. Never deletes or changes a source file, never overwrites a file of `user` (an existing one is
// skipped), follows no link. Every file is written to "<name>.blt2-import-part", flushed to the disk and renamed to
// "<name>.blt2-import"; only when all of them are complete are they renamed into place (the top-level .sav files last).
// [RV-PL1-1, RV2-1..3, R1-CR-3] The import is one unit from the first file to the last, in three rules:
// - one import at a time per user folder (ImportLock above; another start waits up to g_import_lock_wait_ms);
// - saves/.blt2-import-unfinished is written first and removed last, only when every file is in place, so an import
//   that stops anywhere (a crash, a refused rename, a failed read or write) stays unfinished for import_unfinished() at
//   every later start, whatever is already in place;
// - a "<name>.blt2-import" is always complete (above); a "-part" may be cut short and is never used. Nothing complete is
//   thrown away and nothing placed is taken back: a crash, a refused rename or a failed read or write keeps the complete
//   temporary files (only the "-part" being written goes), and the next start puts them in place where nothing is, even
//   when the app's folder has been replaced meanwhile.
// So the next start first puts the complete temporary files in place where nothing is, then copies whatever is still
// missing from the app's folder as above (never over a file). `copied` counts both; `resumed`: an earlier import was
// unfinished.
bool import_bundle_data(const fs::path& base, const fs::path& user, size_t* copied, bool* resumed, std::string* err) {
  *copied = 0;
  *resumed = false;
  const fs::path bs = base / "saves", us = user / "saves", pending = us / kImportPendingName,
                 unfinished = us / kImportUnfinishedName;
  std::error_code ec;
  fs::create_directories(us, ec);
  // 0. [RV2-1] the lock, then [RV2-3] the unfinished marker
  ImportLock lock;
  std::string why;
  switch (lock.acquire(us / kImportLockName, g_import_lock_wait_ms, &why)) {
    case LockResult::Held: break;
    case LockResult::Busy:
      *err = "another start of the app is importing them right now";
      return false;
    case LockResult::Failed:
      *err = why;
      return false;
  }
  if (fs::exists(fs::symlink_status(unfinished, ec))) {
    *resumed = true;
  } else if (!write_new_synced(unfinished, S(base) + "\n")) {
    *err = "cannot write " + S(unfinished);
    return false;
  }
  // 1. what an earlier import left: its "-part" files may be cut short and go (one that cannot go is never used: step 2
  // cannot write over it, so that copy fails); its temporary files are complete and go in place where nothing is.
  // `pending`: the marker of an earlier build (ba5c8d6), not written any more; it goes in step 4
  if (fs::exists(fs::symlink_status(pending, ec))) *resumed = true;
  for (const fs::path& part : import_files(user, kPartSuffix)) {
    *resumed = true;
    std::error_code e2;
    fs::remove(part, e2);
  }
  // [R2-CR-1] every complete copy must be seen: one that a listing error hides may be the only copy left (the app's
  // folder may be gone), and a start with a save path would let the game write a new save in its place
  std::string unread;
  const std::vector<fs::path> tmps = import_files(user, kTmpSuffix, &unread);
  if (!unread.empty()) {
    *err = unread + " (finishing an earlier import; the next start goes on)";
    return false;
  }
  for (const fs::path& tmp : tmps) {
    *resumed = true;
    const std::string name = name_of(tmp);
    const fs::path dst = tmp.parent_path() / P(name.substr(0, name.size() - kTmpSuffixLen));
    std::error_code e2;
    const fs::file_type there = type_at(dst);
    if (there == fs::file_type::none) {   // [R2-CR-2] not known: neither over it nor dropped
      *err = "cannot read the state of " + S(dst) + " (finishing an earlier import; the next start goes on)";
      return false;
    }
    if (there != fs::file_type::not_found) {   // a file is there: never over it
      fs::remove(tmp, e2);
      continue;
    }
    put_in_place(tmp, dst, e2);
    if (e2) {   // both markers and the other temporary files stay: the next start goes on from here
      *err = "cannot rename " + S(tmp) + ": " + e2.message() + " (finishing an earlier import; the next start goes on)";
      return false;
    }
    ++*copied;
  }
  // 2. what is still missing
  struct Item {
    fs::path src, dst, tmp;
    bool marks_done;
  };
  std::vector<Item> items;
  // [RV-PL1-1] an import finished in step 1 may find no saves in the app's folder any more (the folder was replaced).
  // [R1-CR-2] One whose state cannot be read is not "nothing to copy": the import fails and the start gets no save path
  std::error_code e0;
  const bool bs_there = fs::exists(bs, e0);
  if (e0) {
    *err = "cannot list " + S(bs) + ": " + e0.message();
    return false;
  }
  if (bs_there) {
    fs::recursive_directory_iterator it(bs, fs::directory_options::none, ec);
    if (ec) {
      *err = "cannot list " + S(bs) + ": " + ec.message();
      return false;
    }
    for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) break;
      std::error_code e2;
      const fs::file_status st = it->symlink_status(e2);
      // [R2-CR-2] an entry whose state cannot be read may be a save: not "nothing to copy"
      if (!fs::status_known(st)) {
        *err = "cannot read the state of " + S(it->path()) + ": " + e2.message();
        return false;
      }
      // folders are walked (links are not followed); links and others skipped
      if (!fs::is_regular_file(st)) continue;
      const fs::path rel = it->path().lexically_relative(bs);
      if (rel.empty() || *rel.begin() == "..") continue;
      const fs::path dst = us / rel;
      const fs::file_type there = type_at(dst);
      if (there == fs::file_type::none) {   // [R2-CR-2] not known: never "nothing there"
        *err = "cannot read the state of " + S(dst);
        return false;
      }
      if (there != fs::file_type::not_found) continue;   // never over a file of the user folder
      items.push_back({it->path(), dst, {}, !rel.has_parent_path() && ends_with_sav(rel)});
    }
    if (ec) {
      *err = "cannot list " + S(bs) + ": " + ec.message();
      return false;
    }
  }
  for (const char* name : kSettingsFiles) {
    std::error_code e2;
    const fs::path src = base / name, dst = user / name;
    if (!fs::is_regular_file(fs::symlink_status(src, e2))) continue;
    const fs::file_type there = type_at(dst);
    if (there == fs::file_type::none) {   // [R2-CR-2]
      *err = "cannot read the state of " + S(dst);
      return false;
    }
    if (there == fs::file_type::not_found) items.push_back({src, dst, {}, false});
  }
  // a failure here keeps the copies already complete (the next start puts them in place) and drops only the one being
  // written
  for (Item& x : items) {
    std::error_code e2;
    fs::create_directories(x.dst.parent_path(), e2);
    // the source's name (the same as the destination's): [R2P-4] a name that cannot be read is then reported where it is
    const std::string name = name_of(x.src);
    x.tmp = x.dst.parent_path() / (name + kTmpSuffix);
    const fs::path part = x.dst.parent_path() / (name + kPartSuffix);
    fs::remove(part, e2);   // left by an earlier try that was cut off (step 1 drops those already)
    std::ifstream in(x.src, std::ios::binary);
    std::string data;
    if (in) data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    const auto want = fs::file_size(x.src, e2);
    if (!in || in.bad() || e2 || data.size() != want) {   // a short read is a failure too
      *err = "cannot read " + S(x.src);
      return false;
    }
    if (!write_new_synced(part, data)) {
      fs::remove(part, e2);
      *err = "cannot write " + S(part);
      return false;
    }
    // [R1-CR-3] complete and on the disk: only now does it get the name that a later start puts in place
    put_in_place(part, x.tmp, e2);
    if (e2) {
      *err = "cannot rename " + S(part) + ": " + e2.message();
      fs::remove(part, e2);
      return false;
    }
  }
  // 3. [RV-PL1-1] every temporary file is complete: the renames, the top-level .sav files last
  std::stable_partition(items.begin(), items.end(), [](const Item& x) { return !x.marks_done; });
  size_t renamed = 0;
  for (Item& x : items) {
    std::error_code e2;
    put_in_place(x.tmp, x.dst, e2);
    if (e2) {
      // [RV2-2] nothing is taken back and nothing dropped: the unfinished marker and the complete temporary files stay,
      // and the next start puts them in place (step 1), even when the app's folder has been replaced meanwhile
      *err = "cannot rename " + S(x.tmp) + ": " + e2.message() + " (" + std::to_string(renamed) + " of " +
             std::to_string(items.size()) + " files were in place; the next start puts the rest in place)";
      return false;
    }
    ++renamed;
  }
  // 4. every file is in place: [RV2-3] the unfinished marker goes last (one left behind only makes the next start run an
  // import with nothing to do, which removes it); an earlier build's pending marker goes before it
  fs::remove(pending, ec);
  fs::remove(unfinished, ec);
  *copied += items.size();
  return true;
}

}  // namespace

// ═══════════════════════════════════════ storage (F10) ═══════════════════════════════════════

const char* reason_code(Reason r) {
  switch (r) {
    case Reason::BundleHasSaves: return "bundle_has_saves";
    case Reason::BundleHasNoSaves: return "bundle_has_no_saves";
    case Reason::Translocated: return "translocated";
    case Reason::UserDataHasSaves: return "user_data_has_saves";
    case Reason::NotWritable: return "bundle_not_writable";
    case Reason::NoUserFolder: return "no_user_folder";
    case Reason::Override: return "BLT2_CONFIG_DIR";
    case Reason::BundleSavesCopied: return "bundle_saves_copied";
    case Reason::BundleSavesNotCopied: return "bundle_saves_not_copied";
  }
  return "?";
}

std::pair<Location, Reason> decide(const Facts& f, BundleRule rule) {
  if (rule == BundleRule::Never) {   // [PKG-10] v3: never the app's own folder; its saves are copied out once
    // [RV-PL1-1] an import that was cut off is finished, whatever else holds (resolve_data_dirs, import_bundle_data)
    if ((f.bundle_has_saves && !f.user_has_saves) || f.import_unfinished) {
      return {Location::UserData, Reason::BundleSavesCopied};
    }
    if (f.translocated) return {Location::UserData, Reason::Translocated};
    if (f.user_has_saves) return {Location::UserData, Reason::UserDataHasSaves};
    return {Location::UserData, Reason::BundleHasNoSaves};
  }
  if (f.translocated) return {Location::UserData, Reason::Translocated};
  if (f.bundle_has_saves && f.bundle_writable) return {Location::Bundle, Reason::BundleHasSaves};
  if (f.user_has_saves) return {Location::UserData, Reason::UserDataHasSaves};
  // saves in an app that cannot be written: the game must be able to save, so the user folder (nothing is copied)
  if (f.bundle_has_saves) return {Location::UserData, Reason::NotWritable};
  return {Location::UserData, Reason::BundleHasNoSaves};
}

DataDirs DataDirs::config_dir(const std::string& dir) {
  const fs::path d = P(dir);
  DataDirs out;
  out.location = Location::ConfigDir;
  out.reason = Reason::Override;
  out.root = S(d);
  out.saves = S(d / "saves");
  out.settings = S(d / "launcher_settings.json");
  out.logs = S(d / "logs");
  return out;
}

std::optional<std::string> user_data_dir_for(Os os, const EnvFn& env) {
  auto nonempty = [&](const char* k) -> std::optional<std::string> {
    if (!env) return std::nullopt;
    auto v = env(k);
    if (!v || v->empty()) return std::nullopt;
    return v;
  };
  switch (os) {
    case Os::Windows: {   // %APPDATA%\<name>; no APPDATA: no user folder, never HOME
      auto a = nonempty("APPDATA");
      if (!a) return std::nullopt;
      return S(P(*a) / kAppDirName);
    }
    case Os::MacOs: {
      auto h = nonempty("HOME");
      if (!h) return std::nullopt;
      return S(P(*h) / "Library" / "Application Support" / kAppDirName);
    }
    case Os::Linux: {
      if (auto x = nonempty("XDG_DATA_HOME")) return S(P(*x) / kAppDirName);
      auto h = nonempty("HOME");
      if (!h) return std::nullopt;
      return S(P(*h) / ".local" / "share" / kAppDirName);
    }
    case Os::Switch: return std::string("sdmc:/switch/blt2");
    case Os::Ps4: return std::string("/data/blt2");
    case Os::IOS:   // [IOS-OS] the same: the host passes the app's Documents / Application Support folder
    case Os::Android: return std::nullopt;   // [AND-OS] the host passes the app's own files folder (AppConfig::base_dir or BLT2_CONFIG_DIR)
  }
  return std::nullopt;
}

bool is_translocated(const std::string& path) {
  for (const auto& c : P(path)) {
    if (S(c) == "AppTranslocation") return true;
  }
  return false;
}

bool has_saves(const std::string& dir, bool* cannot_list) {
  if (cannot_list) *cannot_list = false;
  std::error_code ec;
  bool unknown = false;   // [R2-CR-2] a "*.sav" whose state cannot be read
  fs::directory_iterator it(P(dir), ec);
  if (!ec) {
    for (; it != fs::directory_iterator(); it.increment(ec)) {
      if (ec) break;
      const std::string name = ascii_lower(name_of(it->path()));
      if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".sav") == 0) {
        std::error_code ec2;
        const fs::file_status st = fs::status(it->path(), ec2);
        if (fs::is_regular_file(st)) return true;
        unknown = unknown || !fs::status_known(st);
      }
    }
    if (!ec) {
      if (cannot_list) *cannot_list = unknown;   // "no saves" is not known either
      return false;
    }
  }
  // [R1-CR-2] a folder that is there (or whose state cannot be read) but cannot be listed: "no saves" is not known
  if (cannot_list) {
    std::error_code e2;
    const fs::file_status st = fs::status(P(dir), e2);
    *cannot_list = fs::is_directory(st) || (e2 && st.type() != fs::file_type::not_found);
  }
  return false;
}

bool import_unfinished(const std::string& user_dir) {
  const fs::path u = P(user_dir);
  // [R2-CR-2] a marker whose state cannot be read counts as there: the import then decides (it fails while it cannot
  // read what it needs: no save path), never a save path next to the copies an unfinished import left
  return type_at(u / "saves" / kImportUnfinishedName) != fs::file_type::not_found ||
         type_at(u / "saves" / kImportPendingName) != fs::file_type::not_found || !import_files(u, kTmpSuffix).empty();
}

bool probe_writable(const std::string& dir) {
  std::error_code ec;
  const fs::path d = P(dir);
  if (!fs::is_directory(d, ec)) return false;
  const fs::path probe = d / (".blt2-write-probe-" + std::to_string(process_id()));
  const bool ok = create_new_and_write(probe, "ok");
  // remove it even when the write failed after the create
  const bool removed = fs::remove(probe, ec) && !ec;
  return ok && removed;
}

static DataDirs resolve_unguarded(const std::string& base_s, const std::optional<std::string>& user_dir, BundleRule rule) {
  const fs::path base = P(base_s);
  const fs::path bundle_saves = base / "saves";
  std::error_code ec;
  // the saves folder when it exists (that is where the game writes), else the base dir. [PKG-10] A v3 build never
  // writes into its own folder, not even this probe (its rule does not depend on it)
  const bool bundle_writable = rule == BundleRule::Never ? false
                               : fs::is_directory(bundle_saves, ec) ? probe_writable(S(bundle_saves))
                                                                    : probe_writable(S(base));
  Facts f;
  f.translocated = is_translocated(base_s);
  bool bundle_unlisted = false;
  f.bundle_has_saves = has_saves(S(bundle_saves), &bundle_unlisted);
  // [R1-CR-2] v3: an app saves folder that is there but cannot be listed may hold saves. It counts as holding them, so the
  // import decides (while the folder cannot be listed it fails: no save path), never "no saves" with a save path, whose
  // first save would end the import for good (user_data_has_saves)
  if (rule == BundleRule::Never && bundle_unlisted) f.bundle_has_saves = true;
  f.bundle_writable = bundle_writable;
  f.user_has_saves = user_dir ? has_saves(S(P(*user_dir) / "saves")) : false;
  f.import_unfinished = rule == BundleRule::Never && user_dir && import_unfinished(*user_dir);
  const auto [loc, reason] = decide(f, rule);
  if (loc == Location::Bundle) return bundle_dirs(base, reason);
  if (user_dir) {
    const fs::path d = P(*user_dir);
    std::error_code ec2;
    fs::create_directories(d / "saves", ec2);
    if (fs::is_directory(d / "saves", ec2) && probe_writable(S(d / "saves"))) {
      if (reason != Reason::BundleSavesCopied) return user_dirs(d, reason);
      // [PKG-10] the saves in the app's folder, copied once into the user folder (the originals stay where they are)
      size_t copied = 0;
      bool resumed = false;
      std::string err;
      if (import_bundle_data(base, d, &copied, &resumed, &err)) {
        DataDirs out = user_dirs(d, reason);
        out.note = "v3: " + std::to_string(copied) + " file(s) copied from " + S(base) +
                   " into the user folder (the originals are kept there, unchanged)" +
                   (resumed ? "; an import that was cut off earlier is finished" : "");
        return out;
      }
      // nothing may be saved in the user folder until the copy works: a new save there would end the retries (the next
      // start sees user saves) and leave the old ones in the app's folder, which an update deletes. No save path = the
      // game runs without a save file; settings and logs still go to the user folder
      DataDirs out = user_dirs(d, Reason::BundleSavesNotCopied);
      out.saves.clear();
      out.note = "v3: the saves in " + S(base) + " could not be copied (" + err +
                 "); the originals are kept there, unchanged; no save is written until the copy works (tried at every start)";
      return out;
    }
  }
  if (rule == BundleRule::Never) {
    // [PKG-10] nowhere to write but the app's own folder: a v3 build does not write there either. The known user folder
    // is used anyway (its writes may fail), or with no user folder at all nothing is kept (empty paths: no storage)
    if (user_dir && reason == Reason::BundleSavesCopied) {
      // [R1-CR-1] an import is due (saves in the app's folder, or one left unfinished) and the user folder failed its
      // probe (a full disk, a probe file that cannot be made or removed): as after a failed copy, no save path. A save
      // written there now would end the retries (user_data_has_saves) or take the place of a temporary copy
      DataDirs out = user_dirs(P(*user_dir), Reason::BundleSavesNotCopied);
      out.saves.clear();
      out.note = "v3: the user folder " + *user_dir + " cannot be written now; the saves in " + S(base) +
                 " are kept there, unchanged; no save is written until they are copied (tried at every start)";
      return out;
    }
    if (user_dir) {
      DataDirs out = user_dirs(P(*user_dir), Reason::NoUserFolder);
      out.note = "v3: the user folder " + *user_dir + " cannot be written; saves and settings may not be kept";
      return out;
    }
    DataDirs out;
    out.location = Location::UserData;
    out.reason = Reason::NoUserFolder;
    out.note = "v3: no user folder (HOME / APPDATA unset): saves and settings are not kept, never the app's folder";
    return out;
  }
  // nowhere better to go: keep the old behaviour (the app)
  return bundle_dirs(base, Reason::NoUserFolder);
}

DataDirs resolve_data_dirs(const std::string& base_s, const std::optional<std::string>& user_dir, BundleRule rule) {
  if (rule != BundleRule::Never) return resolve_unguarded(base_s, user_dir, rule);   // 2.x: unchanged, no guard
  // [R2P-4] v3: a file system error that escapes the walks (a name that cannot be turned into text: MinGW's
  // path::u8string() on a Windows name that is not valid UTF-16) never ends the start. It runs as after a failed copy:
  // no save path (nothing is written next to saves or copies that could not be read), settings and logs in the user
  // folder; the note names the path, and every start tries again until that file is renamed or removed
  try {
    return resolve_unguarded(base_s, user_dir, rule);
  } catch (const fs::filesystem_error& e) {
    const std::string at = printable(e.path1().empty() ? t_text_at : e.path1());
    DataDirs out;
    if (user_dir) {
      try {
        out = user_dirs(P(*user_dir), Reason::BundleSavesNotCopied);
      } catch (const fs::filesystem_error&) {
        out = DataDirs{};
      }
    }
    out.location = Location::UserData;
    out.reason = Reason::BundleSavesNotCopied;
    out.saves.clear();
    out.note = "v3: a file name in the save folders cannot be read (" + std::string(e.what()) + "; at " + at +
               "); the saves in " + base_s + " are kept there, unchanged; no save is written until that file is renamed " +
               "or removed (tried at every start)";
    return out;
  }
}

std::string display_path_for(const std::string& path, const EnvFn& env, bool windows) {
  if (!windows && env) {
    auto home = env("HOME");
    if (home && !home->empty()) {
      const fs::path p = P(path), h = P(*home);
      auto pi = p.begin();
      auto hi = h.begin();
      bool prefix = true;
      for (; hi != h.end(); ++hi, ++pi) {
        if (S(*hi).empty()) continue;   // a trailing separator in HOME
        if (pi == p.end() || *pi != *hi) {
          prefix = false;
          break;
        }
      }
      if (prefix) {
        fs::path rest;
        for (; pi != p.end(); ++pi) rest /= *pi;
        return "~/" + rest.generic_u8string();
      }
    }
  }
  return path;
}

std::optional<std::string> base_dir_from_exe(const std::string& exe_s, bool windows,
                                             const std::function<bool(const std::string&)>& has_rom) {
  const fs::path exe = P(exe_s);
  if (!exe.has_parent_path()) return std::nullopt;
  const fs::path exe_dir = exe.parent_path();
  if (windows && has_rom(S(exe_dir))) return S(exe_dir);
  if (exe_dir.has_parent_path() && exe_dir.parent_path() != exe_dir) {
    const fs::path contents = exe_dir.parent_path();
    const fs::path resources = contents / "Resources";
    if (has_rom(S(resources))) return S(resources);
    if (contents.has_parent_path() && contents.parent_path() != contents) {
      const fs::path app_bundle = contents.parent_path();
      if (app_bundle.has_parent_path() && app_bundle.parent_path() != app_bundle) {
        const fs::path parent = app_bundle.parent_path();
        if (has_rom(S(parent))) return S(parent);
      }
    }
  }
  // the first ancestor (the exe's folder included) that holds rom/
  fs::path a = exe_dir;
  for (;;) {
    if (has_rom(S(a))) return S(a);
    if (!a.has_parent_path() || a.parent_path() == a) break;
    a = a.parent_path();
  }
  return std::nullopt;
}

std::vector<std::string> server_bin_candidates(const std::string& base_dir, const std::optional<std::string>& exe_dir,
                                               bool windows) {
  const char* name = windows ? "blt2-server.exe" : "blt2-server";
  std::vector<std::string> v;
  if (exe_dir) v.push_back(S(P(*exe_dir) / name));
  v.push_back(S(P(base_dir) / "net" / "blt2-net" / "target" / "release" / name));
  v.push_back(S(P(base_dir) / name));
  return v;
}

std::optional<std::string> assets_dir_from_exe(const std::string& exe_s, const std::string& base_dir, bool windows,
                                               const std::function<bool(const std::string&)>& has_fonts) {
  std::vector<std::string> v;
  const fs::path exe = P(exe_s);
  if (exe.has_parent_path()) {
    const fs::path exe_dir = exe.parent_path();
    const bool bundle = !windows && exe_dir.filename() == "MacOS" && exe_dir.parent_path().filename() == "Contents";
    v.push_back(S(bundle ? exe_dir.parent_path() / "Resources" / "assets" : exe_dir / "assets"));
  }
  if (!base_dir.empty()) v.push_back(S(P(base_dir) / "assets"));
  for (const std::string& c : v) {
    if (has_fonts(c)) return c;
  }
  return std::nullopt;
}

std::string rom_file_in(const std::string& rom_dir) {
  std::error_code ec;
  const fs::path dir = P(rom_dir);
  std::string rom;
  if (rom_dir.empty() || !fs::is_directory(dir, ec)) return rom;
  for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    // [RV3W-1] a name that is not valid UTF-16 (an unpaired surrogate; NTFS allows it) has no UTF-8 form, and MinGW's
    // u8string() throws: inline in main_desktop.cpp this ended every start of a real build (rc 3) when such a .nds name
    // sat in rom/ (a v3 zip unpacked over an old 2.x folder keeps rom/). Such a file is never the ROM: it is skipped
    std::string ext, s;
    try {
      ext = to_text(it->path().extension());
      s = to_text(it->path());
    } catch (const fs::filesystem_error&) {
      continue;
    }
    for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    std::error_code fe;
    if (!it->is_regular_file(fe) || ext != ".nds") continue;
    if (rom.empty() || s < rom) rom = s;
  }
  return rom;
}

std::string detect_local_ip() { return net::local_ipv4(); }

// ═══════════════════════════════════════ launcher_settings.json ═══════════════════════════════════════

namespace {

using json::Value;

// Strict per-type reads: a present key with the wrong type makes the whole file invalid, as serde does
// (the Rust launcher then fell back to the defaults: `.and_then(|s| serde_json::from_str(s).ok()).unwrap_or_default()`).
struct Reader {
  const Value& o;
  std::string* err;
  bool ok = true;
  bool fail(const std::string& k, const char* what) {
    if (ok && err) *err = "`" + k + "`: " + what;
    ok = false;
    return false;
  }
  void str(const char* k, std::string& out) {
    const Value* v = o.find(k);
    if (!v) return;
    if (!v->is_string()) {
      fail(k, "expected a string");
      return;
    }
    out = v->as_string();
  }
  void boolean(const char* k, bool& out) {
    const Value* v = o.find(k);
    if (!v) return;
    if (!v->is_bool()) {
      fail(k, "expected a bool");
      return;
    }
    out = v->as_bool();
  }
  void integer(const char* k, int& out, int64_t lo, int64_t hi) {
    const Value* v = o.find(k);
    if (!v) return;
    if (!v->is_int() || v->as_int() < lo || v->as_int() > hi) {
      fail(k, "expected an integer in range");
      return;
    }
    out = static_cast<int>(v->as_int());
  }
};

Value keybindings_json(const KeyBindings& k) {
  Value o = Value::object();
  o.set("up", k.up);
  o.set("down", k.down);
  o.set("left", k.left);
  o.set("right", k.right);
  o.set("a", k.a);
  o.set("b", k.b);
  o.set("x", k.x);
  o.set("y", k.y);
  o.set("l", k.l);
  o.set("r", k.r);
  o.set("start", k.start);
  o.set("select", k.select);
  return o;
}

Value pad_json(const PadBindings& p) {
  Value o = Value::object();
  o.set("a", p.a);
  o.set("b", p.b);
  o.set("x", p.x);
  o.set("y", p.y);
  o.set("l", p.l);
  o.set("r", p.r);
  o.set("start", p.start);
  o.set("select", p.select);
  o.set("movement", p.movement);
  return o;
}

}  // namespace

bool settings_from_json(const std::string& text, Settings& out, std::string* err) {
  Value v;
  if (!json::parse(text, v, err)) return false;
  if (!v.is_object()) {
    if (err) *err = "settings: not an object";
    return false;
  }
  Settings s;   // #[serde(default)]: a missing key keeps its default
  Reader r{v, err};
  r.str("player_name", s.player_name);
  if (const Value* m = v.find("mode")) {   // LaunchMode: one of three unit variants; kept only for validation
    const std::string& t = m->as_string();
    if (!m->is_string() || (t != "LobbyServer" && t != "DirectIp" && t != "LocalTest")) r.fail("mode", "unknown LaunchMode");
  }
  r.str("lobby_server_addr", s.lobby_server_addr);
  r.str("new_room_name", s.new_room_name);
  r.str("host_address", s.host_address);
  r.integer("join_slot", s.join_slot, 0, 255);
  r.integer("local_test_count", s.local_test_count, 0, 255);
  r.integer("timeout_ms", s.timeout_ms, 0, 4294967295LL > INT32_MAX ? INT32_MAX : 4294967295LL);
  r.str("screen_layout", s.screen_layout);
  r.str("fullscreen", s.fullscreen);
  r.integer("internal_resolution", s.internal_resolution, 0, 255);
  r.integer("texture_upscale", s.texture_upscale, 0, 255);
  r.integer("antialiasing", s.antialiasing, 0, 255);
  r.boolean("frame_interpolation", s.frame_interpolation);
  r.boolean("auto_enter_battle_lobby", s.auto_enter_battle_lobby);
  if (const Value* k = v.find("keybindings")) {   // KeyBindings has no #[serde(default)]: every key is required
    if (!k->is_object()) {
      r.fail("keybindings", "expected an object");
    } else {
      static const char* keys[12] = {"up", "down", "left", "right", "a", "b", "x", "y", "l", "r", "start", "select"};
      std::string* dst[12] = {&s.keybindings.up, &s.keybindings.down, &s.keybindings.left, &s.keybindings.right,
                              &s.keybindings.a,  &s.keybindings.b,    &s.keybindings.x,    &s.keybindings.y,
                              &s.keybindings.l,  &s.keybindings.r,    &s.keybindings.start, &s.keybindings.select};
      for (int i = 0; i < 12; ++i) {
        const Value* x = k->find(keys[i]);
        if (!x || !x->is_string()) {
          r.fail(std::string("keybindings.") + keys[i], "missing or not a string");
          break;
        }
        *dst[i] = x->as_string();
      }
    }
  }
  r.str("net_mac", s.net_mac);
  r.str("net_backend", s.net_backend);
  r.str("language", s.language);
  r.integer("lobby_port", s.lobby_port, 0, 65535);
  r.str("last_ip", s.last_ip);
  r.str("internet_server", s.internet_server);
  if (const Value* p = v.find("pads")) {   // PlayerPads / PadBindings: #[serde(default)]
    if (!p->is_object()) {
      r.fail("pads", "expected an object");
    } else if (const Value* arr = p->find("pads")) {
      if (!arr->is_array()) {
        r.fail("pads.pads", "expected an array");
      } else {
        s.pads.pads.clear();
        for (const auto& e : arr->items()) {
          if (!e.is_object()) {
            r.fail("pads.pads[]", "expected an object");
            break;
          }
          PadBindings b;
          Reader pr{e, err};
          pr.str("a", b.a);
          pr.str("b", b.b);
          pr.str("x", b.x);
          pr.str("y", b.y);
          pr.str("l", b.l);
          pr.str("r", b.r);
          pr.str("start", b.start);
          pr.str("select", b.select);
          pr.str("movement", b.movement);
          if (!pr.ok) {
            r.ok = false;
            break;
          }
          s.pads.pads.push_back(b);
        }
      }
    }
  }
  r.boolean("show_name_tags", s.show_name_tags);
  r.boolean("show_fps", s.show_fps);
  r.boolean("sound", s.sound);
  // task E: "volume" is lenient (clamped, a non-number keeps 100): a bad volume must not throw the whole file away
  if (const Value* vol = v.find("volume"); vol != nullptr && vol->is_number()) {
    const double d = vol->is_int() ? double(vol->as_int()) : vol->as_double();
    s.volume = d <= 0 ? 0 : (d >= 100 ? 100 : int(d + 0.5));
  }
  // [SES-AYRI-1] "music_volume" / "effects_volume": lenient as "volume" (clamped, a non-number keeps 100)
  for (auto [key, dst] : {std::pair<const char*, int*>{"music_volume", &s.music_volume}, {"effects_volume", &s.effects_volume}}) {
    if (const Value* mv = v.find(key); mv != nullptr && mv->is_number()) {
      const double d = mv->is_int() ? double(mv->as_int()) : mv->as_double();
      *dst = d <= 0 ? 0 : (d >= 100 ? 100 : int(d + 0.5));
    }
  }
  // [KUCUK-2] "late_cushion_max": [KUCUK-3] 0, 1 and 4 read as themselves; a missing key or any other value is the default 2
  if (const Value* lc = v.find("late_cushion_max"); lc != nullptr && lc->is_int()) {
    const int64_t x = lc->as_int();   // range first: a huge value must not wrap into a choice
    s.late_cushion_max = (x >= 0 && x <= 4) ? late_cushion_max_choice(int(x)) : 2;
  }
  // [B1] menu sounds: lenient as "volume" (a bad value keeps the default; the set is clamped to 1..3)
  if (const Value* ms = v.find("menu_sounds"); ms != nullptr && ms->is_bool()) s.menu_sounds = ms->as_bool();
  if (const Value* sa = v.find("son_an"); sa != nullptr && sa->is_bool()) s.son_an = sa->as_bool();   // [3.5 SONAN-35] lenient, default on
  // [MUI-2] lenient as the menu sounds: a bad value keeps the default (mode: 0..2 only)
  if (const Value* tm = v.find("touch_mode"); tm != nullptr && tm->is_int() && tm->as_int() >= 0 && tm->as_int() <= 2) s.touch_mode = int(tm->as_int());
  if (const Value* th = v.find("touch_haptic"); th != nullptr && th->is_bool()) s.touch_haptic = th->as_bool();
  // [3.7 T-DPAD] lenient: 0 Sabit, 1 Serbest; anything else keeps the default (Sabit)
  if (const Value* td = v.find("touch_dpad"); td != nullptr && td->is_int() && td->as_int() >= 0 && td->as_int() <= 1) s.touch_dpad = int(td->as_int());
  {   // [3.5 HIZ-KAPI] lenient: a malformed record reads as "no test done" (the app asks again), the rest of the file stays
    if (const Value* sr = v.find("speed_result"); sr != nullptr && sr->is_object()) {
      speedtest::Record rec;
      if (speedtest::record_from_json(json::dump(*sr), &rec)) s.speed = rec;
    }
    if (const Value* so = v.find("speed_offered"); so != nullptr && so->is_bool()) s.speed_offered = so->as_bool();
  }
  {   // [3.5 EVT-UI] lenient: anything that is not 32 / 16 lower-case hex is dropped (never trusted), the rest of the file stays
    if (const Value* ek = v.find("evt_key"); ek != nullptr && ek->is_string() && evt::secret_valid(ek->as_string())) s.evt_key = ek->as_string();
    if (const Value* eo = v.find("evt_off_server"); eo != nullptr && eo->is_string() && eo->as_string().size() <= 260) s.evt_off_server = eo->as_string();
    if (const Value* et = v.find("evt_tokens"); et != nullptr && et->is_array()) {
      for (const Value& e : et->items()) {
        if (s.evt_tokens.size() >= 16 || !e.is_object()) continue;
        const Value* i = e.find("id");
        const Value* t = e.find("token");
        if (i != nullptr && t != nullptr && i->is_string() && t->is_string() && evt::id_valid(i->as_string()) && evt::secret_valid(t->as_string()))
          s.evt_tokens.emplace_back(i->as_string(), t->as_string());
      }
    }
  }
  if (const Value* gn = v.find("guest_names"); gn != nullptr && gn->is_array()) {   // [3.5 YEREL-AD] lenient: <= 7 strings, each cut like player_name
    for (const Value& e : gn->items()) {
      if (s.guest_names.size() >= 7) break;
      s.guest_names.push_back(e.is_string() ? utf8::take_chars(e.as_string(), 10) : std::string());
    }
  }
  if (const Value* mset = v.find("menu_sound_set"); mset != nullptr && mset->is_number()) {
    const double d = mset->is_int() ? double(mset->as_int()) : mset->as_double();
    s.menu_sound_set = d < 1 ? 1 : (d > 3 ? 3 : int(d + 0.5));
  }
  // [v22-replay] lenient as "volume": a bad value keeps the default instead of throwing the file away
  if (const Value* rr = v.find("replay_record"); rr != nullptr && rr->is_bool()) s.replay_record = rr->as_bool();
  // [v3-upscale] lenient as "volume": an unknown filter name reads as "standard", never throws the file away
  for (const auto& [key, dst] : {std::pair<const char*, std::string*>{"display_filter", &s.display_filter},
                                 std::pair<const char*, std::string*>{"display_filter_docked", &s.display_filter_docked}}) {
    if (const Value* df = v.find(key); df != nullptr && df->is_string()) {
      DisplayFilter f = DisplayFilter::Standard;
      *dst = display_filter_from_string(df->as_string(), &f) ? to_string(f) : "standard";
    }
  }
  // [3.5 VIDEO-CERCEVE] lenient: an unknown filter name or a wrong type keeps the default
  if (const Value* vf = v.find("video_filter"); vf != nullptr && vf->is_string()) {
    DisplayFilter f = DisplayFilter::Standard;
    if (display_filter_from_string(vf->as_string(), &f)) s.video_filter = to_string(f);
  }
  if (const Value* vr = v.find("video_framed"); vr != nullptr && vr->is_bool()) s.video_framed = vr->as_bool();
  if (const Value* vc = v.find("video_captions"); vc != nullptr && vc->is_bool()) s.video_captions = vc->as_bool();   // [3.7 P-VIDEO1]
  if (const Value* vs = v.find("video_spiker"); vs != nullptr && vs->is_bool()) s.video_spiker = vs->as_bool();   // [3.7 Z-FILM]
  if (const Value* vh = v.find("video_high"); vh != nullptr && vh->is_bool()) s.video_high = vh->as_bool();   // [3.7 P-VIDEO2]
  if (const Value* vc = v.find("video_cost"); vc != nullptr && vc->is_array() && vc->items().size() == s.video_cost.size())   // [3.7 P-TELEFON]
    for (size_t i = 0; i < s.video_cost.size(); ++i)
      if (const Value& x = vc->items()[i]; x.is_int()) s.video_cost[i] = int(std::clamp<int64_t>(x.as_int(), 0, 60000));
  if (const Value* vw = v.find("videos_waiting"); vw != nullptr && vw->is_array())   // [3.7 P-GALERI2]
    for (const Value& x : vw->items())
      if (x.is_string() && s.videos_waiting.size() < 64) s.videos_waiting.push_back(x.as_string());
  if (const Value* vt = v.find("videos_told"); vt != nullptr && vt->is_array())   // [3.7 P-CILA4]
    for (const Value& x : vt->items())
      if (x.is_string() && s.videos_told.size() < 64) s.videos_told.push_back(x.as_string());
  if (const Value* rk = v.find("replay_keep"); rk != nullptr && rk->is_int()) {
    const long long k = rk->as_int();
    s.replay_keep = (k == 3 || k == 5 || k == 10) ? int(k) : 5;
  }
  // [v31 replaykeep] retention overrides: lenient, out of range or a non-integer = 0 (the platform default)
  if (const Value* rm = v.find("replay_keep_matches"); rm != nullptr && rm->is_int()) {
    const long long k = rm->as_int();
    s.replay_keep_matches = (k >= 1 && k <= 1000) ? int(k) : 0;
  }
  if (const Value* rc = v.find("replay_cap_mb"); rc != nullptr && rc->is_int()) {
    const long long k = rc->as_int();
    s.replay_cap_mb = (k >= 50 && k <= 100000) ? int(k) : 0;
  }
  // [v3-pub] the Kurulum's files: lenient (a non-string is ignored, never a reason to drop the whole file). [E-FREEBIOS]
  // "bios7_path" / "bios9_path" of a 3.5 file are ignored like any unknown key (FreeBIOS only) and dropped at the next save.
  static const char* const kV3Keys[2] = {"rom_path", "rom_stamp"};
  std::string* const v3_dst[2] = {&s.rom_path, &s.rom_stamp};
  for (int i = 0; i < 2; ++i) {
    if (const Value* x = v.find(kV3Keys[i]); x != nullptr && x->is_string()) *v3_dst[i] = x->as_string();
  }
  // [v3-voice] lenient as "volume": a bad value keeps its default
  if (const Value* ve = v.find("voice_enabled"); ve != nullptr && ve->is_bool()) s.voice_enabled = ve->as_bool();
  if (const Value* vv = v.find("voice_volume"); vv != nullptr && vv->is_number()) {
    const double d = vv->is_int() ? double(vv->as_int()) : vv->as_double();
    s.voice_volume = d <= 0 ? 0 : (d >= 200 ? 200 : int(d + 0.5));   // [v3-voice2] up to 200 %
  }
  if (const Value* va = v.find("voice_always_on"); va != nullptr && va->is_bool()) s.voice_always_on = va->as_bool();
  if (const Value* vm = v.find("voice_mic"); vm != nullptr && vm->is_string() && vm->as_string().size() <= 256) s.voice_mic = vm->as_string();
  if (const Value* vk = v.find("voice_ptt_key"); vk != nullptr && vk->is_string() && !vk->as_string().empty() && vk->as_string().size() <= 64)
    s.voice_ptt_key = vk->as_string();
  if (const Value* vp = v.find("voice_ptt_pad"); vp != nullptr && vp->is_string() && !vp->as_string().empty() && vp->as_string().size() <= 64) {
    s.voice_ptt_pad = vp->as_string();
    // [v3-r-app] PLAN 8.1 ruling 82: the stored button equal to the default the file was written under is that default,
    // not a choice (every v3 build wrote the key, the default included), so it follows today's default. A file without
    // "voice_ptt_pad_default" predates the ruling: its default was the right trigger. Any other stored button is kept.
    std::string written_default = kVoicePttPadDefaultBefore82;
    if (const Value* wd = v.find("voice_ptt_pad_default"); wd != nullptr && wd->is_string()) written_default = wd->as_string();
    if (s.voice_ptt_pad == written_default) s.voice_ptt_pad = kVoicePttPadDefault;
  }
  // [v3-voice2] the same lenience
  if (const Value* vg = v.find("voice_mic_gain"); vg != nullptr && vg->is_number()) {
    const double d = vg->is_int() ? double(vg->as_int()) : vg->as_double();
    s.voice_mic_gain = d <= 0 ? 0 : (d >= 200 ? 200 : int(d + 0.5));
  }
  if (const Value* x = v.find("voice_echo_cancel"); x != nullptr && x->is_bool()) s.voice_echo_cancel = x->as_bool();
  if (const Value* x = v.find("voice_noise_suppress"); x != nullptr && x->is_bool()) s.voice_noise_suppress = x->as_bool();
  if (const Value* x = v.find("voice_agc"); x != nullptr && x->is_bool()) s.voice_agc = x->as_bool();
  if (const Value* x = v.find("voice_toggle_key"); x != nullptr && x->is_string() && !x->as_string().empty() && x->as_string().size() <= 64)
    s.voice_toggle_key = x->as_string();
  // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's hide / show key and pad button: lenient (a missing key, a bad value or a name that is not a game-controller
  // button keeps the default)
  if (const Value* x = v.find("sonan_hide_key"); x != nullptr && x->is_string() && !x->as_string().empty() && x->as_string().size() <= 64)
    s.sonan_hide_key = x->as_string();
  if (const Value* x = v.find("sonan_hide_pad"); x != nullptr && x->is_string()) {
    for (const char* b : kSdlButtons)
      if (x->as_string() == b) s.sonan_hide_pad = x->as_string();
  }
  // [3.6 TURBO-AYAR] Ayarlar "Turbo bomba": lenient, default off (a TURBO-BOMBA build's "turbo_key" / "turbo_pad" are ignored like any unknown key)
  if (const Value* x = v.find("bomb_turbo"); x != nullptr && x->is_bool()) s.bomb_turbo = x->as_bool();
  // [3.7 W-LIDER] lenient: a key that is not 32 lower-case hex is dropped (a new one is made when needed); "stats_on" only as a boolean
  if (const Value* x = v.find("stats_key"); x != nullptr && x->is_string() && evt::secret_valid(x->as_string())) s.stats_key = x->as_string();
  if (const Value* x = v.find("stats_on"); x != nullptr && x->is_bool()) s.stats_on = x->as_bool();
  // [3.7 X-MASTER] lenient: an address that does not normalise, a key that is not 64 lower-case hex, an entry that breaks a bound is dropped
  if (const Value* x = v.find("master_server"); x != nullptr && x->is_string())
    s.master_server = normalize_server_addr(x->as_string(), kDefaultLobbyPort + 1).value_or("");
  if (const Value* x = v.find("server_pw"); x != nullptr && x->is_array()) {
    for (const Value& e : x->items()) {
      if (s.server_pw.size() >= 32 || !e.is_object()) continue;
      const Value* a = e.find("addr");
      const Value* k = e.find("key");
      if (a == nullptr || k == nullptr || !a->is_string() || !k->is_string()) continue;
      const auto addr = normalize_server_addr(a->as_string(), kDefaultLobbyPort);
      std::string raw;
      if (!addr || k->as_string().size() != 64 || !lchan::unhex(k->as_string(), &raw) || lchan::hex(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()) != k->as_string()) continue;
      s.server_pw.emplace_back(*addr, k->as_string());
    }
  }
  if (const Value* x = v.find("master_cache"); x != nullptr && x->is_array()) {
    Value wrap = Value::object();
    Value body = Value::object();
    Value list = Value::array();
    for (const Value& e : x->items()) {
      if (list.size() >= master::kPageMax) break;
      list.push(e);
    }
    body.set("servers", std::move(list));
    body.set("total", int64_t(0));
    body.set("page", int64_t(0));
    body.set("pages", int64_t(1));
    wrap.set("Servers", std::move(body));
    master::Page pg;
    std::string why;
    if (master::parse_servers(json::dump(wrap), &pg, &why)) s.master_cache = std::move(pg.servers);   // the same checks as a master's answer
  }
  if (const Value* x = v.find("master_cache_from"); x != nullptr && x->is_string())
    s.master_cache_from = normalize_server_addr(x->as_string(), kDefaultLobbyPort + 1).value_or("");
  // [v3.1 LCAP + B10] lenient: a ceiling outside 2..9 reads as the default (0), a malformed summary as none
  if (const Value* x = v.find("room_lcap"); x != nullptr && x->is_int()) {
    const long long k = x->as_int();
    s.room_lcap = (k >= kLcapMin && k <= kLcapMax) ? int(k) : 0;
  }
  // [3.6 B-ONAY-278] "room_cush" (3.6 pre-release files) is read and ignored: the "Oda kur" panel opens at "Oyuncu" every time
  // (ruling 278), so a number left in an older file never reaches a room. s.room_cush stays "Oyuncu".
  if (const Value* x = v.find("lcap_last"); x != nullptr) {
    MatchLcap m;
    if (match_lcap_read(*x, m)) s.lcap_last = std::move(m);
  }
  if (!r.ok) return false;
  out = std::move(s);
  return true;
}

std::string settings_to_json(const Settings& s) {
  Value o = Value::object();
  o.set("player_name", s.player_name);
  o.set("mode", "LobbyServer");   // LaunchMode (1.x tabs); U3 has one flow, the key stays so old launchers parse the file
  o.set("lobby_server_addr", s.lobby_server_addr);
  o.set("new_room_name", s.new_room_name);
  o.set("host_address", s.host_address);
  o.set("join_slot", s.join_slot);
  o.set("local_test_count", s.local_test_count);
  o.set("timeout_ms", s.timeout_ms);
  o.set("screen_layout", s.screen_layout);
  o.set("fullscreen", s.fullscreen);
  o.set("internal_resolution", s.internal_resolution);
  o.set("texture_upscale", s.texture_upscale);
  o.set("antialiasing", s.antialiasing);
  o.set("frame_interpolation", s.frame_interpolation);
  o.set("auto_enter_battle_lobby", s.auto_enter_battle_lobby);
  o.set("keybindings", keybindings_json(s.keybindings));
  o.set("net_mac", s.net_mac);
  o.set("net_backend", s.net_backend);
  o.set("language", s.language);
  o.set("lobby_port", s.lobby_port);
  o.set("last_ip", s.last_ip);
  o.set("internet_server", s.internet_server);
  Value pads = Value::array();
  for (const auto& p : s.pads.pads) pads.push(pad_json(p));
  Value po = Value::object();
  po.set("pads", std::move(pads));
  o.set("pads", std::move(po));
  o.set("show_name_tags", s.show_name_tags);
  o.set("show_fps", s.show_fps);
  o.set("sound", s.sound);
  o.set("volume", std::clamp(s.volume, 0, 100));
  // [SES-AYRI-1] only when not the default: a default settings file stays byte-identical
  if (std::clamp(s.music_volume, 0, 100) != 100) o.set("music_volume", std::clamp(s.music_volume, 0, 100));
  if (std::clamp(s.effects_volume, 0, 100) != 100) o.set("effects_volume", std::clamp(s.effects_volume, 0, 100));
  // [KUCUK-2] [KUCUK-3] only when not the default: a default file stays byte-identical
  if (const int lc = late_cushion_max_choice(s.late_cushion_max); lc != 2) o.set("late_cushion_max", lc);
  // [B1] only when not the default: a default settings file stays byte-identical
  if (!s.menu_sounds) o.set("menu_sounds", false);
  if (!s.son_an) o.set("son_an", false);   // [3.5 SONAN-35] only when not the default: a default settings file stays byte-identical
  if (s.menu_sound_set >= 2 && s.menu_sound_set <= 3) o.set("menu_sound_set", s.menu_sound_set);
  if (s.touch_mode >= 1 && s.touch_mode <= 2) o.set("touch_mode", s.touch_mode);   // [MUI-2] only when not the default
  if (!s.touch_haptic) o.set("touch_haptic", false);
  if (s.touch_dpad == 1) o.set("touch_dpad", 1);   // [3.7 T-DPAD] only when not the default: a default settings file stays byte-identical
  if (s.speed.present) {   // [3.5 HIZ-KAPI] only once a test finished: a 3.1 file stays byte-identical
    json::Value sr;
    if (json::parse(speedtest::record_to_json(s.speed), sr)) o.set("speed_result", std::move(sr));
  }
  if (s.speed_offered) o.set("speed_offered", true);
  if (evt::secret_valid(s.evt_key)) o.set("evt_key", s.evt_key);   // [3.5 EVT-UI] only when set
  if (!s.evt_off_server.empty()) o.set("evt_off_server", s.evt_off_server);   // [3.7 X-ODA H-129] only when set
  if (!s.evt_tokens.empty()) {
    Value arr = Value::array();
    for (size_t i = 0; i < s.evt_tokens.size() && i < 16; ++i) {
      if (!evt::id_valid(s.evt_tokens[i].first) || !evt::secret_valid(s.evt_tokens[i].second)) continue;
      Value e = Value::object();
      e.set("id", s.evt_tokens[i].first);
      e.set("token", s.evt_tokens[i].second);
      arr.push(std::move(e));
    }
    if (arr.size() > 0) o.set("evt_tokens", std::move(arr));
  }
  o.set("replay_record", s.replay_record);   // [v22-replay]
  o.set("replay_keep", (s.replay_keep == 3 || s.replay_keep == 10) ? s.replay_keep : 5);
  // [v31 replaykeep] only when set: a default settings file stays byte-identical
  if (s.replay_keep_matches >= 1 && s.replay_keep_matches <= 1000) o.set("replay_keep_matches", s.replay_keep_matches);
  if (s.replay_cap_mb >= 50 && s.replay_cap_mb <= 100000) o.set("replay_cap_mb", s.replay_cap_mb);
  // [v3-pub] only when set: a 2.x settings file stays byte-identical
  if (!s.rom_path.empty()) o.set("rom_path", s.rom_path);
  if (!s.rom_stamp.empty()) o.set("rom_stamp", s.rom_stamp);
  o.set("display_filter", s.display_filter);   // [v3-upscale]
  o.set("display_filter_docked", s.display_filter_docked);
  if (s.video_filter != "xbrz") o.set("video_filter", s.video_filter);   // [3.5 VIDEO-CERCEVE] only when not the default
  if (!s.video_framed) o.set("video_framed", false);
  if (!s.video_captions) o.set("video_captions", false);   // [3.7 P-VIDEO1]
  if (!s.video_spiker) o.set("video_spiker", false);   // [3.7 Z-FILM]
  if (s.video_high) o.set("video_high", true);   // [3.7 P-VIDEO2]
  if (s.video_cost != std::array<int, 4>{}) {   // [3.7 P-TELEFON]
    Value a = Value::array();
    for (int v : s.video_cost) a.push(static_cast<int64_t>(v));
    o.set("video_cost", std::move(a));
  }
  if (!s.videos_waiting.empty()) {   // [3.7 P-GALERI2]
    Value a = Value::array();
    for (const std::string& n : s.videos_waiting) a.push(n);
    o.set("videos_waiting", std::move(a));
  }
  if (!s.videos_told.empty()) {   // [3.7 P-CILA4]
    Value a = Value::array();
    for (const std::string& n : s.videos_told) a.push(n);
    o.set("videos_told", std::move(a));
  }
  o.set("voice_enabled", s.voice_enabled);   // [v3-voice]
  o.set("voice_volume", std::clamp(s.voice_volume, 0, 200));
  o.set("voice_always_on", s.voice_always_on);
  o.set("voice_mic", s.voice_mic);
  o.set("voice_ptt_key", s.voice_ptt_key);
  o.set("voice_ptt_pad", s.voice_ptt_pad);
  o.set("voice_ptt_pad_default", kVoicePttPadDefault);   // [v3-r-app] ruling 82: the default this file was written under
  o.set("voice_mic_gain", std::clamp(s.voice_mic_gain, 0, 200));   // [v3-voice2]
  o.set("voice_echo_cancel", s.voice_echo_cancel);
  o.set("voice_noise_suppress", s.voice_noise_suppress);
  o.set("voice_agc", s.voice_agc);
  o.set("voice_toggle_key", s.voice_toggle_key);
  // [3.6 D-SAHIP-CEVAP DAR-2] only when not the default: a default settings file stays byte-identical
  if (s.sonan_hide_key != kSonanHideKeyDefault) o.set("sonan_hide_key", s.sonan_hide_key);
  if (s.sonan_hide_pad != kSonanHidePadDefault) o.set("sonan_hide_pad", s.sonan_hide_pad);
  if (s.bomb_turbo) o.set("bomb_turbo", true);   // [3.6 TURBO-AYAR] only when on: a default settings file stays byte-identical
  if (evt::secret_valid(s.stats_key)) o.set("stats_key", s.stats_key);   // [3.7 W-LIDER] only when set
  if (s.stats_on) o.set("stats_on", true);   // [3.7 W-LIDER] only when on
  if (!s.master_server.empty()) o.set("master_server", s.master_server);   // [3.7 X-MASTER] each only when set
  if (!s.server_pw.empty()) {
    Value arr = Value::array();
    for (size_t i = 0; i < s.server_pw.size() && i < 32; ++i) {
      Value e = Value::object();
      e.set("addr", s.server_pw[i].first);
      e.set("key", s.server_pw[i].second);
      arr.push(std::move(e));
    }
    o.set("server_pw", std::move(arr));
  }
  if (!s.master_cache.empty()) {
    Value arr = Value::array();
    for (size_t i = 0; i < s.master_cache.size() && i < master::kPageMax; ++i) {
      const master::Entry& m = s.master_cache[i];
      Value e = Value::object();
      e.set("host", m.host);
      e.set("port", m.port);
      e.set("key", m.key);
      e.set("name", m.name);
      e.set("version", m.version);
      e.set("proto", m.proto);
      e.set("players", m.players);
      e.set("rooms", m.rooms);
      e.set("password", Value(m.password));
      arr.push(std::move(e));
    }
    o.set("master_cache", std::move(arr));
    if (!s.master_cache_from.empty()) o.set("master_cache_from", s.master_cache_from);
  }
  // [v3.1 LCAP + B10] only when set: a 3.0 settings file stays byte-identical
  if (s.room_lcap >= kLcapMin && s.room_lcap <= kLcapMax && s.room_lcap != kLcapDefault) o.set("room_lcap", s.room_lcap);
  if (s.lcap_last) o.set("lcap_last", match_lcap_value(*s.lcap_last));
  // [3.6 B-ONAY-278] room_cush is never written (the pick lives for one room only)
  {   // [3.5 YEREL-AD] only when a guest name is set: a default settings file stays byte-identical (the empty tail is not written)
    size_t n = std::min<size_t>(s.guest_names.size(), 7);
    while (n > 0 && utf8::trim(s.guest_names[n - 1]).empty()) --n;
    if (n > 0) {
      Value arr = Value::array();
      for (size_t i = 0; i < n; ++i) arr.push(utf8::take_chars(utf8::trim(s.guest_names[i]), 10));
      o.set("guest_names", std::move(arr));
    }
  }
  return json::dump_pretty(o);
}

int read_settings_text(const std::string& path, std::string* text, std::string* err) {
  text->clear();
  std::ifstream f(P(path), std::ios::binary);
  if (!f) return 0;
  char b[65536];
  while (f) {
    f.read(b, sizeof b);
    const std::streamsize n = f.gcount();
    if (n <= 0) break;
    if (text->size() + size_t(n) > kSettingsFileMax) {
      text->clear();
      if (err) *err = "file bigger than " + std::to_string(kSettingsFileMax) + " bytes";
      return -1;
    }
    text->append(b, size_t(n));
  }
  if (f.bad()) {
    text->clear();
    if (err) *err = "read error";
    return -1;
  }
  return 1;
}

bool load_settings(const std::string& path, Settings& out, std::string* err) {
  std::string text;
  const int r = read_settings_text(path, &text, err);
  if (r == 0) {
    out = Settings{};   // missing file = defaults
    return true;
  }
  if (r < 0) {
    out = Settings{};
    return false;
  }
  return settings_from_json(text, out, err);
}

bool save_settings(const std::string& path, const Settings& s, std::string* err) {
  const fs::path p = P(path);
  std::error_code ec;
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  const fs::path tmp = p.parent_path() / (S(p.filename()) + ".tmp");
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) {
      if (err) *err = "cannot write " + S(tmp);
      return false;
    }
    f << settings_to_json(s);
    if (!f.good()) {
      if (err) *err = "write failed: " + S(tmp);
      return false;
    }
  }
  fs::rename(tmp, p, ec);
  if (ec) {   // Windows: rename onto an existing file can fail; replace it
    std::error_code ec2;
    fs::remove(p, ec2);
    fs::rename(tmp, p, ec);
  }
  if (ec) {
    if (err) *err = "rename failed: " + ec.message();
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

// ═══════════════════════════════════════ server address forms ═══════════════════════════════════════

std::optional<std::string> normalize_server_addr(const std::string& raw, int default_port) {
  const std::string s = trim(raw);
  if (s.empty()) return std::nullopt;
  for (char32_t c : utf8::decode(s)) {
    if (utf8::is_whitespace(c) || utf8::is_control(c) || c == U'/' || c == U'@') return std::nullopt;
  }
  std::string host;
  int port = default_port;
  const auto colon = s.rfind(':');
  if (colon != std::string::npos) {
    host = s.substr(0, colon);
    std::string p = s.substr(colon + 1);
    if (!p.empty() && p[0] == '+') p.erase(0, 1);   // Rust's u16::from_str accepts a leading '+'
    if (p.empty() || p.size() > 5) return std::nullopt;
    long v = 0;
    for (char c : p) {
      if (c < '0' || c > '9') return std::nullopt;
      v = v * 10 + (c - '0');
    }
    if (v <= 0 || v > 65535) return std::nullopt;
    port = static_cast<int>(v);
  } else {
    host = s;
  }
  if (host.empty() || host.size() > 253 || host.find(':') != std::string::npos || host[0] == '.' || host[0] == '-') {
    return std::nullopt;
  }
  for (char c : host) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
    if (!ok) return std::nullopt;
  }
  return host + ":" + std::to_string(port);
}

std::string internet_addr(const Settings& s, const EnvFn& env, int default_port) {
  std::string raw = s.internet_server;
  if (env) {
    if (auto e = env("BLT2_INTERNET_SERVER"); e && !trim(*e).empty()) raw = *e;
  }
  return normalize_server_addr(raw, default_port).value_or("");
}

std::string short_identity(const std::string& room_identity) {
  return room_identity.size() >= 8 ? room_identity.substr(0, 8) : std::string("?");
}

std::string room_name_for(const Settings& s) {
  const std::string n = trim(s.new_room_name);
  if (n.empty() || n == "Bomberman Battle Oda #1") {
    return auto_room_name(s.language == "en" ? Lang::En : Lang::Tr, s.player_name);
  }
  return n;
}

// ═══════════════════════════════════════ names ═══════════════════════════════════════

std::string tr_genitive(const std::string& name) {
  const std::string n = trim(name);
  const std::u32string cs = utf8::decode(n);
  if (cs.empty()) return {};
  const char32_t last = cs.back();
  // digits: the vowel and ending of the spoken number (0 sıfır, 1 bir, 2 iki, 3 üç, 4 dört, 5 beş, 6 altı, 7 yedi,
  // 8 sekiz, 9 dokuz)
  struct Spoken {
    char32_t vowel;
    bool ends_with_vowel;
  };
  std::optional<Spoken> spoken;
  switch (last) {
    case U'0': spoken = Spoken{U'ı', false}; break;
    case U'1': spoken = Spoken{U'i', false}; break;
    case U'2': spoken = Spoken{U'i', true}; break;
    case U'3': spoken = Spoken{U'ü', false}; break;
    case U'4': spoken = Spoken{U'ö', false}; break;
    case U'5': spoken = Spoken{U'e', false}; break;
    case U'6': spoken = Spoken{U'ı', true}; break;
    case U'7': spoken = Spoken{U'i', true}; break;
    case U'8': spoken = Spoken{U'i', false}; break;
    case U'9': spoken = Spoken{U'u', false}; break;
    default: break;
  }
  const std::u32string vowels = U"aeıioöuüAEIİOÖUÜ";
  auto is_vowel = [&](char32_t c) { return vowels.find(c) != std::u32string::npos; };
  char32_t vowel = 0;
  bool ends_with_vowel = false;
  if (spoken) {
    vowel = spoken->vowel;
    ends_with_vowel = spoken->ends_with_vowel;
  } else {
    for (auto it = cs.rbegin(); it != cs.rend(); ++it) {
      if (is_vowel(*it)) {
        vowel = *it;
        break;
      }
    }
    if (vowel == 0) return n + " -";   // no vowel at all: leave it
    ends_with_vowel = is_vowel(last);
  }
  // Rust's char::to_lowercase (not Turkish-aware: 'I' -> 'i', 'İ' -> "i̇" whose first char is 'i')
  char32_t lower = vowel;
  switch (vowel) {
    case U'A': lower = U'a'; break;
    case U'E': lower = U'e'; break;
    case U'I': lower = U'i'; break;
    case U'İ': lower = U'i'; break;
    case U'O': lower = U'o'; break;
    case U'Ö': lower = U'ö'; break;
    case U'U': lower = U'u'; break;
    case U'Ü': lower = U'ü'; break;
    default: break;
  }
  const char* suffix = "i";
  switch (lower) {
    case U'a':
    case U'ı': suffix = "ı"; break;
    case U'e':
    case U'i': suffix = "i"; break;
    case U'o':
    case U'u': suffix = "u"; break;
    case U'ö':
    case U'ü': suffix = "ü"; break;
    default: suffix = "i"; break;
  }
  return ends_with_vowel ? n + "'n" + suffix + "n" : n + "'" + suffix + "n";
}

std::string auto_room_name(Lang lang, const std::string& player) {
  std::string p = trim(player);
  if (p.empty()) p = "Bomber";
  if (lang == Lang::En) return p + "'s room";
  const std::string g = tr_genitive(p);
  if (g.size() >= 2 && g.compare(g.size() - 2, 2, " -") == 0) return "Oda: " + p;
  return g + " odası";
}

std::string runner_name(const std::string& name, int slot) {
  static const std::string kExtra = " -_.,!?'()[]{}+=@#&*:;/";
  std::string out;
  for (char32_t c : utf8::decode(name)) {
    char32_t m = c;
    switch (c) {
      case U'ç': m = U'c'; break;
      case U'Ç': m = U'C'; break;
      case U'ğ': m = U'g'; break;
      case U'Ğ': m = U'G'; break;
      case U'ı': m = U'i'; break;
      case U'İ': m = U'I'; break;
      case U'ö': m = U'o'; break;
      case U'Ö': m = U'O'; break;
      case U'ş': m = U's'; break;
      case U'Ş': m = U'S'; break;
      case U'ü': m = U'u'; break;
      case U'Ü': m = U'U'; break;
      case U'â': case U'à': case U'á': case U'ä': m = U'a'; break;
      case U'Â': case U'À': case U'Á': case U'Ä': m = U'A'; break;
      case U'é': case U'è': case U'ê': case U'ë': m = U'e'; break;
      case U'É': case U'È': case U'Ê': case U'Ë': m = U'E'; break;
      case U'î': case U'ì': case U'í': case U'ï': m = U'i'; break;
      case U'Î': case U'Ì': case U'Í': case U'Ï': m = U'I'; break;
      case U'ô': case U'ò': case U'ó': m = U'o'; break;
      case U'Ô': case U'Ò': case U'Ó': m = U'O'; break;
      case U'û': case U'ù': case U'ú': m = U'u'; break;
      case U'Û': case U'Ù': case U'Ú': m = U'U'; break;
      case U'ñ': m = U'n'; break;
      case U'Ñ': m = U'N'; break;
      default: break;
    }
    if (m < 0x80) {
      const char a = static_cast<char>(m);
      const bool alnum = (a >= 'a' && a <= 'z') || (a >= 'A' && a <= 'Z') || (a >= '0' && a <= '9');
      if (alnum || kExtra.find(a) != std::string::npos) out.push_back(a);
    }
  }
  // no leading/trailing or double spaces, at most 10 bytes (all ASCII now)
  std::string joined;
  std::istringstream words(out);
  std::string w;
  while (std::getline(words, w, ' ')) {
    if (w.empty()) continue;
    if (!joined.empty()) joined.push_back(' ');
    joined += w;
  }
  if (joined.size() > 10) joined.resize(10);
  while (!joined.empty() && joined.back() == ' ') joined.pop_back();
  if (joined.empty()) return "Bomber" + std::to_string(slot + 1);
  return joined;
}

// ═══════════════════════════════════════ guest MAC ═══════════════════════════════════════

// The OS entropy source for the guest MAC. SW-MAC (open issue, risk 5x4): on devkitA64/libnx std::random_device is a
// deterministic mt19937 with a fixed seed, so every Switch install drew 00:09:BF:5C:BB:91. The Switch therefore reads the
// kernel's entropy (libnx randomGet = svcGetInfo RandomEntropy, via blt2_switch_random_bytes); every other platform keeps std::random_device.
static bool os_entropy(unsigned char* out, size_t n) {
#if defined(__SWITCH__)
  blt2_switch_random_bytes(out, n);
  return true;
#else
  try {
    std::random_device rd;
    for (size_t i = 0; i < n; i += 4) {
      const unsigned v = rd();
      for (size_t k = 0; k < 4 && i + k < n; ++k) out[i + k] = static_cast<unsigned char>(v >> (8 * k));
    }
    return true;
  } catch (...) {
    return false;
  }
#endif
}

// MIGRATION RULE (SW-MAC): 00:09:BF:5C:BB:91 is the one value every Switch install generated before the fix, so a settings
// file that holds exactly that MAC (any letter case) is a known collision, not an identity: ensure_net_mac regenerates it
// once at start (the new value is saved with the settings, so it happens a single time). Any other valid MAC is kept.
static const char* const kSwitchCollisionMac = "00:09:BF:5C:BB:91";

static bool is_collision_mac(const std::string& s) {
  if (s.size() != 17) return false;
  for (size_t i = 0; i < 17; ++i) {
    if (std::toupper(static_cast<unsigned char>(s[i])) != kSwitchCollisionMac[i]) return false;
  }
  return true;
}

std::string random_mac_with(EntropyFn entropy) {
  if (!entropy) entropy = os_entropy;
  unsigned char b[3] = {0, 0, 0};
  for (int attempt = 0; attempt < 8; ++attempt) {
    bool ok = false;
    ok = entropy(b, sizeof b) && (b[0] | b[1] | b[2]) != 0;
    if (ok) {
      char buf[24];
      std::snprintf(buf, sizeof buf, "00:09:BF:%02X:%02X:%02X", b[0], b[1], b[2]);
      if (!is_collision_mac(buf)) return buf;   // never draw the known collision value again
    }
  }
  const uint64_t t = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  const uint64_t x = t ^ (static_cast<uint64_t>(process_id()) << 20);
  b[0] = static_cast<unsigned char>(x >> 8);
  b[1] = static_cast<unsigned char>(x >> 24);
  b[2] = static_cast<unsigned char>(x >> 40);
  char buf[24];
  std::snprintf(buf, sizeof buf, "00:09:BF:%02X:%02X:%02X", b[0], b[1], b[2]);
  if (is_collision_mac(buf)) b[2] ^= 0x01;
  std::snprintf(buf, sizeof buf, "00:09:BF:%02X:%02X:%02X", b[0], b[1], b[2]);
  return buf;
}

std::string random_mac() { return random_mac_with(os_entropy); }

bool os_random_bytes(unsigned char* out, size_t n) { return os_entropy(out, n); }   // [3.5 EVT-UI]

std::string ensure_net_mac(const std::string& current, EntropyFn entropy, bool* regenerated) {
  const bool regen = !valid_mac(current) || is_collision_mac(current);
  if (regenerated) *regenerated = regen;
  return regen ? random_mac_with(entropy) : current;
}

bool valid_mac(const std::string& s) {
  if (s.size() != 17) return false;
  int first = -1;
  for (int i = 0; i < 6; ++i) {
    const size_t at = static_cast<size_t>(i) * 3;
    if (i > 0 && s[at - 1] != ':') return false;
    int v = 0;
    for (int k = 0; k < 2; ++k) {
      const char c = s[at + static_cast<size_t>(k)];
      int d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else return false;
      v = v * 16 + d;
    }
    if (i == 0) first = v;
  }
  return (first & 1) == 0;   // not a multicast address
}

}  // namespace blt2::app
