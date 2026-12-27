// app20/session/switch/save_file_switch.cpp — Switch replacement for app20/session/save_file.cpp.
// Identical to app20/session/save_file.cpp except the replace step of blt2_save_write_atomic: Horizon OS fsdev (FAT32)
// returns EEXIST when renaming over an existing file, so the old save cannot simply be overwritten by rename.
// [R3-CR-2] The desktop writer's temporary file is "<save>.tmp.<pid>" (two app instances on one user folder never share
// it); the Switch runs one app process at a time, so it keeps "<save>.tmp".
// G06 fix F5 (review 2026-10-21 finding 5, 1x5): never remove the old save before the new one is in place.
//   1. write <save>.tmp (complete, flushed, closed)
//   2. if <save> exists: remove a stale <save>.bak, rename <save> -> <save>.bak
//   3. rename <save>.tmp -> <save>   (on failure: <save>.bak -> <save> back)
//   4. remove <save>.bak
// A kill or power loss at any point leaves the old or the new save in place, or the old one as <save>.bak; the host
// calls blt2_save_recover() before every session, which puts <save>.bak back when <save> is missing or empty.
// SW-A1 adds blt2_file_copy_plain / blt2_backup_usable (save_file_switch.h): the profile-name backup's copy on Horizon.
// [v3.1 SAVEWRITE] The pending-save state, the debounce and the writer thread are save_pending.h (shared with the desktop).
// The one writer thread is the only writer of <save>.tmp / <save>.bak while a session runs; flush_sync drains it first.
#include "../save_file.h"
#include "../save_pending.h"   // [v3.1 SAVEWRITE] the pending-save state, the debounce and the writer thread (shared with the desktop)
#include "save_file_switch.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#ifdef BLT2_SAVE_TEST_NO_RENAME_OVER
#include <sys/stat.h>
#endif

namespace {
void set_error(std::string* error, const std::string& message) {
    if (error) *error = message;
}

// rename() as fsdev does it: never onto an existing file. The host unit test defines BLT2_SAVE_TEST_NO_RENAME_OVER to
// get the same EEXIST on POSIX, where rename() would replace the target.
int fs_rename(const std::string& from, const std::string& to) {
#ifdef BLT2_SAVE_TEST_NO_RENAME_OVER
    struct stat st {};
    if (::stat(to.c_str(), &st) == 0) {
        errno = EEXIST;
        return -1;
    }
#endif
    return std::rename(from.c_str(), to.c_str());
}

// a usable save image: a regular file with at least one byte (FAT32 loses a file's clusters, not a part of a rename)
bool image_present(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path p(path);
    if (!std::filesystem::is_regular_file(p, ec) || ec) return false;
    const auto size = std::filesystem::file_size(p, ec);
    return !ec && size > 0;
}

bool path_exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(path), ec) && !ec;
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
    const std::string temporary = path + ".tmp";
    const std::string backup = path + ".bak";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            set_error(error, "cannot open temporary save file");
            return false;
        }
        output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        output.flush();
        output.close();
        if (!output) {
            set_error(error, "cannot write temporary save file");
            return false;
        }
    }
    const bool had_old = path_exists(path);
    if (had_old) {
        // the old save is still in place: a stale .bak (a write that stopped after step 3) can go
        if (path_exists(backup) && std::remove(backup.c_str()) != 0) {
            set_error(error, "cannot remove the stale save backup: " + std::string(std::strerror(errno)));
            return false;
        }
        if (fs_rename(path, backup) != 0) {
            set_error(error, "cannot move the old save aside: " + std::string(std::strerror(errno)));
            return false;   // the old save is untouched
        }
    }
    if (fs_rename(temporary, path) != 0) {
        const std::string why = std::strerror(errno);
        if (had_old) fs_rename(backup, path);   // put the old save back
        set_error(error, "cannot replace save file: " + why);
        return false;
    }
    if (had_old) std::remove(backup.c_str());   // a leftover is harmless: the next write removes it first
    return true;
}

bool blt2_save_recover(const std::string& path, std::string* note) {
    if (note) note->clear();
    if (path.empty() || image_present(path)) return false;
    const std::string backup = path + ".bak";
    if (!image_present(backup)) return false;
    if (path_exists(path) && std::remove(path.c_str()) != 0) {   // an empty file in the way
        if (note) *note = "save " + path + " is empty and cannot be removed: " + std::strerror(errno);
        return false;
    }
    if (fs_rename(backup, path) != 0) {
        if (note) *note = "cannot restore " + backup + ": " + std::strerror(errno);
        return false;
    }
    if (note) *note = "save " + path + " was missing or empty; restored from " + backup;
    return true;
}

// [3.5 W9 V4] true when both files read back with the same bytes (a read failure counts as different)
static bool same_bytes(const std::string& a, const std::string& b) {
    std::FILE* fa = std::fopen(a.c_str(), "rb");
    std::FILE* fb = std::fopen(b.c_str(), "rb");
    bool same = fa != nullptr && fb != nullptr;
    std::vector<char> ba(64 * 1024), bb(64 * 1024);
    while (same) {
        const size_t na = std::fread(ba.data(), 1, ba.size(), fa);
        const size_t nb = std::fread(bb.data(), 1, bb.size(), fb);
        if (na != nb || std::memcmp(ba.data(), bb.data(), na) != 0) same = false;
        else if (na < ba.size()) same = !std::ferror(fa) && !std::ferror(fb);
        if (na < ba.size()) break;
    }
    if (fa) std::fclose(fa);
    if (fb) std::fclose(fb);
    return same;
}

bool blt2_file_copy_plain(const std::string& from, const std::string& to, std::string* error) {
    if (error) error->clear();
    std::error_code ec;
    const std::filesystem::path src(from), dst(to);
    if (!std::filesystem::is_regular_file(src, ec) || ec) {
        set_error(error, "no regular file at " + from);
        return false;
    }
    const auto src_size = std::filesystem::file_size(src, ec);
    if (ec) {
        set_error(error, "cannot read the size of " + from + ": " + ec.message());
        return false;
    }
    if (path_exists(to)) {   // copy_options::none, as the desktop's copy_file call
        set_error(error, to + " already exists");
        return false;
    }
    std::FILE* in = std::fopen(from.c_str(), "rb");
    if (!in) {
        set_error(error, "cannot open " + from + ": " + std::strerror(errno));
        return false;
    }
    std::FILE* out = std::fopen(to.c_str(), "wb");
    if (!out) {
        const std::string why = std::strerror(errno);
        std::fclose(in);
        set_error(error, "cannot create " + to + ": " + why);
        return false;
    }
    std::vector<char> buf(64 * 1024);
    std::string why;
    for (;;) {
        const size_t n = std::fread(buf.data(), 1, buf.size(), in);
        if (n > 0 && std::fwrite(buf.data(), 1, n, out) != n) {
            why = "write failed: " + std::string(std::strerror(errno));
            break;
        }
        if (n < buf.size()) {
            if (std::ferror(in)) why = "read failed: " + std::string(std::strerror(errno));
            break;
        }
    }
    std::fclose(in);
    if (std::fflush(out) != 0 && why.empty()) why = "flush failed: " + std::string(std::strerror(errno));
    if (std::fclose(out) != 0 && why.empty()) why = "close failed: " + std::string(std::strerror(errno));
    if (why.empty()) {
        const auto dst_size = std::filesystem::file_size(dst, ec);
        if (ec) why = "cannot read the size of the copy: " + ec.message();
        else if (dst_size != src_size)
            why = "size check failed: the copy has " + std::to_string(dst_size) + " bytes, the source " +
                  std::to_string(src_size);
    }
    // [3.5 CILA-SWNET W9 V4] FAT32 can hold a file of the right size whose clusters were never written (a size check alone calls
    // it a backup): read the copy back and compare it with the source, byte for byte
    if (why.empty() && !same_bytes(from, to)) why = "content check failed: the copy differs from the source";
    if (!why.empty()) {
        std::remove(to.c_str());   // never leave a partial copy that a later run could take for a backup
        set_error(error, why);
        return false;
    }
    return true;
}

// [3.5 W9 V4] true when the file reads back as zero bytes only (an unreadable file counts as not zero)
static bool all_zero(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<char> buf(64 * 1024);
    bool zero = true;
    for (;;) {
        const size_t n = std::fread(buf.data(), 1, buf.size(), f);
        for (size_t i = 0; zero && i < n; ++i) zero = buf[i] == 0;
        if (!zero || n < buf.size()) break;
    }
    const bool err = std::ferror(f) != 0;
    std::fclose(f);
    return zero && !err;
}

bool blt2_backup_usable(const std::string& backup, const std::string& save) {
    std::error_code ec;
    const std::filesystem::path b(backup), s(save);
    if (!std::filesystem::is_regular_file(b, ec) || ec) return false;
    const auto bs = std::filesystem::file_size(b, ec);
    if (ec) return false;
    const auto ss = std::filesystem::file_size(s, ec);
    if (ec || bs == 0 || bs != ss) return false;
    // [3.5 W9 V4] a file of the save's size that holds nothing but zero bytes is a FAT32 file that was never written (a real
    // save image, a DS flash chip's, is erased to 0xFF or holds the game's data): not a backup while the save itself has data
    return !all_zero(backup) || all_zero(save);
}

void blt2_save_configure(const std::string& path, bool read_only) {
    std::lock_guard<std::mutex> l(g_mu);
    g_path = path;
    g_read_only = read_only || path.empty();
}
