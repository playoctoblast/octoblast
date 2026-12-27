// app20/session copy of wp2/src/save_file.cpp (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1" and
// the temporary file's name, marked "R3-CR-2", and the Windows declarations marked "v3 win"; [v3.1 SAVEWRITE] the pending-save
// state, the debounce and the writer thread are in save_pending.h, shared with the Switch fork).
// save_file.cpp -- WP2 battery save write-back (see save_file.h).
#include "save_file.h"
#include "save_pending.h"   // [v3.1 SAVEWRITE] the pending-save state, the debounce and the writer thread

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <process.h>
#include <sys/stat.h>
#include <wchar.h>
// [v3 win] Not <io.h>: in the real session (blt2_session, cmake/blt2_app.cmake) layer A's shim folder wp2/shim comes first
// on the include path, and its io.h (the runner's io.h stand-in) hides the C runtime's, so _write / _close were undeclared
// (the first Windows build of R3-CR-2, docs/V3_T2.md section 17). The two calls as the C runtime (msvcrt) declares them;
// _wopen comes from <wchar.h>.
extern "C" {
_CRTIMP int __cdecl _write(int _FileHandle, const void* _Buf, unsigned int _MaxCharCount);
_CRTIMP int __cdecl _close(int _FileHandle);
}
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace {
void set_error(std::string* error, const std::string& message) {
    if (error) *error = message;
}

// [R3-CR-2] The temporary file of a write is the writer's own: "<save>.tmp.<pid>", created new. Two app instances on one
// user folder (Windows starts a second one on a double click) saving the same seat at the same moment shared the fixed
// "<save>.tmp": one truncated it while the other wrote or renamed it, so the rename could put a zero-filled, mixed or
// empty image in place, and a crash before the next write left it there. The save file itself (name, place, format,
// content) and the moments it is written are unchanged. One process writes its saves from one thread (the emulation
// thread), so the process id alone makes the name unique.
constexpr char kTmpMark[] = ".tmp.";

unsigned long writer_pid() {
#if defined(_WIN32)
    return static_cast<unsigned long>(_getpid());
#else
    return static_cast<unsigned long>(getpid());
#endif
}

std::filesystem::path temporary_for(const std::filesystem::path& save, unsigned long pid) {
    std::filesystem::path t = save;
    t += std::string(kTmpMark) + std::to_string(pid);
    return t;
}

// a new file, never an existing one, opened for writing (its permissions as std::ofstream made them: the umask's)
int create_new(const std::filesystem::path& p) {
#if defined(_WIN32)
    return _wopen(p.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    return ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
#endif
}

// every byte, then close (no flush to the disk: as before, R2-CR-5)
bool write_all_and_close(int fd, const uint8_t* data, size_t size) {
    bool ok = true;
    size_t done = 0;
    while (ok && done < size) {
#if defined(_WIN32)
        const unsigned chunk = static_cast<unsigned>(std::min<size_t>(size - done, size_t(1) << 20));
        const int w = _write(fd, data + done, chunk);
#else
        const ssize_t w = ::write(fd, data + done, size - done);
        if (w < 0 && errno == EINTR) continue;
#endif
        ok = w > 0;
        if (ok) done += static_cast<size_t>(w);
    }
#if defined(_WIN32)
    ok = (_close(fd) == 0) && ok;
#else
    ok = (::close(fd) == 0) && ok;
#endif
    return ok;
}

// a process with this id runs, or cannot be ruled out: its temporary file may be in use
bool process_may_run(unsigned long pid) {
#if defined(_WIN32)
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) return GetLastError() != ERROR_INVALID_PARAMETER;   // no such process; access denied: it runs
    const DWORD w = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return w != WAIT_OBJECT_0;   // signalled: it has ended
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno != ESRCH;   // EPERM: another user's process
#endif
}

// [R3-CR-2] A write killed between its create and its rename leaves its "<save>.tmp.<pid>". The ones whose process has
// ended are certainly stale, and certainly the game's (only this writer makes that name): a session that writes this save
// removes them when it starts, so they never pile up. A running process's file, our own process id's (the write replaces
// it), the old fixed name "<save>.tmp" (an older build's instance may be writing it) and every other name stay. Names
// are compared natively, so no file name is ever converted to text here.
void remove_stale_temporaries(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path save(path);
    const fs::path dir = save.has_parent_path() ? save.parent_path() : fs::path(".");
    const fs::path::string_type prefix = save.filename().native() + fs::path(kTmpMark).native();
    const unsigned long self = writer_pid();
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path::string_type name = it->path().filename().native();
        if (name.size() <= prefix.size() || name.size() > prefix.size() + 10 || name.compare(0, prefix.size(), prefix) != 0) {
            continue;
        }
        uint64_t pid = 0;
        bool digits = true;
        for (size_t i = prefix.size(); i < name.size() && digits; ++i) {
            const auto c = name[i];
            digits = c >= '0' && c <= '9';
            if (digits) pid = pid * 10 + static_cast<uint64_t>(c - '0');
        }
        if (!digits || pid == 0 || pid > 0x7fffffffu || pid == self) continue;
        std::error_code e2;
        if (!it->is_regular_file(e2) || e2 || process_may_run(static_cast<unsigned long>(pid))) continue;
        if (fs::remove(it->path(), e2)) {
            std::fprintf(stderr, "[save] removed a temporary save file that ended process %lu left\n",
                         static_cast<unsigned long>(pid));
        }
    }
}
}  // namespace

bool blt2_save_write_atomic(const std::string& path, const uint8_t* data, size_t size,
                            std::string* error) {
    if (error) error->clear();
    if (path.empty() || !data || size == 0u) {
        set_error(error, "invalid battery-save write request");
        return false;
    }
    const std::filesystem::path save_path(path);
    const std::filesystem::path parent = save_path.parent_path();
    std::error_code ec;
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            set_error(error, "cannot create save directory: " + ec.message());
            return false;
        }
    }
    // [R3-CR-2] this writer's own temporary file, made new: never one that another writer may be using
    const std::filesystem::path temporary = temporary_for(save_path, writer_pid());
    int fd = create_new(temporary);
    if (fd < 0 && errno == EEXIST) {
        // this process id's own leftover (a write of this process that stopped, or an ended process whose id this one
        // has now): no other writer can be using it
        std::filesystem::remove(temporary, ec);
        fd = create_new(temporary);
    }
    if (fd < 0) {
        set_error(error, "cannot open temporary save file");
        return false;
    }
    if (!write_all_and_close(fd, data, size)) {
        std::filesystem::remove(temporary, ec);   // a failed write keeps nothing of its own
        set_error(error, "cannot write temporary save file");
        return false;
    }
#if defined(_WIN32)
    if (!MoveFileExW(temporary.c_str(), save_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD e = GetLastError();
        std::filesystem::remove(temporary, ec);
        set_error(error, "cannot replace save file (Windows error " + std::to_string(e) + ")");
        return false;
    }
#else
    if (std::rename(temporary.c_str(), save_path.c_str()) != 0) {
        const int e = errno;
        std::filesystem::remove(temporary, ec);
        set_error(error, "cannot replace save file: " + std::string(std::strerror(e)));
        return false;
    }
#endif
    return true;
}

void blt2_save_configure(const std::string& path, bool read_only) {
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_path = path;
        g_read_only = read_only || path.empty();
    }
    if (!(read_only || path.empty())) remove_stale_temporaries(path);   // [R3-CR-2]
}
