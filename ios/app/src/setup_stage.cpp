// ios/app/src/setup_stage.cpp -- see setup_stage.h.
#include "setup_stage.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace octo_setup {
namespace {

bool read_text(const std::string& path, std::string* out) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) return false;
  char b[65536];
  size_t n;
  out->clear();
  while ((n = std::fread(b, 1, sizeof b, f)) > 0 && out->size() < (size_t(4) << 20)) out->append(b, n);
  const bool ok = std::ferror(f) == 0;
  std::fclose(f);
  return ok;
}

bool is_file(const std::string& p) {
  struct stat st {};
  return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

int make_dirs(const std::string& path) {   // mkdir -p; 0 or errno
  for (size_t i = 1; i < path.size(); ++i)
    if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
  const int e = mkdir(path.c_str(), 0755) == 0 ? 0 : errno;
  struct stat st {};
  if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return 0;
  return e != 0 && e != EEXIST ? e : ENOTDIR;
}

int write_all(int fd, const char* b, size_t n) {
  while (n > 0) {
    const ssize_t w = write(fd, b, n);
    if (w < 0) {
      if (errno == EINTR) continue;
      return errno != 0 ? errno : EIO;
    }
    b += w;
    n -= size_t(w);
  }
  return 0;
}

}  // namespace

std::string safe_name(const std::string& n) {
  std::string s;
  for (const char c : n) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    s += ok ? c : '_';
  }
  if (s.size() > 64) s = s.substr(s.size() - 64);
  while (!s.empty() && s[0] == '.') s.erase(0, 1);
  return s.empty() ? "file" : s;
}

bool json_string(const std::string& t, const std::string& key, std::string* value, size_t* begin, size_t* end) {
  const std::string k = "\"" + key + "\"";
  size_t at = t.find(k);
  while (at != std::string::npos) {
    size_t i = at + k.size();
    while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i;
    if (i < t.size() && t[i] == ':') {
      ++i;
      while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i;
      if (i >= t.size() || t[i] != '"') return false;
      const size_t b = ++i;
      std::string v;
      for (; i < t.size() && t[i] != '"'; ++i) {
        if (t[i] != '\\') {
          v += t[i];
          continue;
        }
        if (++i >= t.size()) return false;
        switch (t[i]) {
          case '"': case '\\': case '/': v += t[i]; break;
          case 'n': v += '\n'; break;
          case 't': v += '\t'; break;
          case 'r': v += '\r'; break;
          case 'b': v += '\b'; break;
          case 'f': v += '\f'; break;
          default: return false;   // \u: none of our own paths has one (safe_name); unknown = not readable
        }
      }
      if (i >= t.size()) return false;
      *value = v;
      if (begin) *begin = b;
      if (end) *end = i;
      return true;
    }
    at = t.find(k, at + 1);
  }
  return false;
}

namespace {

const std::string kSetupTail = "/Library/Application Support/setup";

bool uuid_shape(const std::string& s) {   // 8-4-4-4-12 hex digits
  if (s.size() != 36) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? s[i] != '-' : std::isxdigit(static_cast<unsigned char>(s[i])) == 0) return false;
  }
  return true;
}

}  // namespace

std::string container_tail(const std::string& path) {
  static const std::string kRoot = "/Containers/Data/Application/";
  const size_t at = path.find(kRoot);
  if (path.empty() || path[0] != '/' || at == std::string::npos) return std::string();
  const size_t id = at + kRoot.size(), end = path.find('/', id);
  if (end == std::string::npos || !uuid_shape(path.substr(id, end - id))) return std::string();
  const std::string tail = path.substr(end + 1);
  if (tail.rfind("Documents/", 0) != 0 && tail.rfind("Library/", 0) != 0) return std::string();
  for (size_t i = 0; i <= tail.size();) {   // plain names only: never "", "." or ".."
    const size_t e = std::min(tail.find('/', i), tail.size());
    const std::string part = tail.substr(i, e - i);
    if (part.empty() || part == "." || part == "..") return std::string();
    i = e + 1;
  }
  return tail;
}

std::string relocate_setup_path(const std::string& text, const std::string& setup_dir) {
  std::string v;
  size_t b = 0, e = 0;
  if (!json_string(text, "rom_path", &v, &b, &e) || v.empty()) return std::string();
  const size_t slash = v.rfind('/');
  if (slash == std::string::npos) return std::string();
  const std::string name = v.substr(slash + 1), dir = v.substr(0, slash);
  if (dir == setup_dir) return std::string();
  std::string now;
  if (dir.size() >= kSetupTail.size() && dir.compare(dir.size() - kSetupTail.size(), kSetupTail.size(), kSetupTail) == 0) {
    if (name.empty() || safe_name(name) != name) return std::string();   // only a copy this file made
    now = setup_dir + "/" + name;
  } else {
    // [3.7 Q-CILA2 H-464] a file put into the app's own folders by hand (Documents, seen in the Files app): the same place in this container
    const std::string tail = container_tail(v);
    if (tail.empty() || is_file(v) || setup_dir.size() <= kSetupTail.size() ||
        setup_dir.compare(setup_dir.size() - kSetupTail.size(), kSetupTail.size(), kSetupTail) != 0) return std::string();
    now = setup_dir.substr(0, setup_dir.size() - kSetupTail.size()) + "/" + tail;
  }
  if (now == v || !is_file(now)) return std::string();
  std::string esc;
  for (const char c : now) {
    if (c == '"' || c == '\\') esc += '\\';
    esc += c;
  }
  return text.substr(0, b) + esc + text.substr(e);
}

std::set<std::string> Stage::referenced(bool* unreadable) const {
  std::set<std::string> r;
  *unreadable = false;
  std::string t, v;
  struct stat st {};
  if (stat(settings_.c_str(), &st) != 0) return r;   // no settings yet
  if (!read_text(settings_, &t)) {
    *unreadable = true;
    return r;
  }
  if (t.find("\"rom_path\"") == std::string::npos) return r;
  if (!json_string(t, "rom_path", &v)) *unreadable = true;
  else if (!v.empty()) r.insert(v);
  return r;
}

void Stage::prune(const std::set<std::string>& keep) {
  DIR* d = opendir(dir_.c_str());
  if (d == nullptr) return;
  std::vector<std::string> gone;
  while (const dirent* e = readdir(d)) {
    const std::string p = dir_ + "/" + e->d_name;
    if (is_file(p) && keep.count(p) == 0 && last_.count(p) == 0) gone.push_back(p);
  }
  closedir(d);
  for (const std::string& p : gone) unlink(p.c_str());
}

void Stage::at_start() {
  std::string t;
  if (read_text(settings_, &t)) {
    const std::string moved = relocate_setup_path(t, dir_);
    if (!moved.empty()) {
      const std::string tmp = settings_ + ".setup.tmp";
      const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (fd >= 0) {
        const bool ok = write_all(fd, moved.data(), moved.size()) == 0 && fsync(fd) == 0;
        close(fd);
        if (ok && std::rename(tmp.c_str(), settings_.c_str()) == 0) std::fprintf(stderr, "[ios] setup: the game file's path follows the app's new container\n");
        else unlink(tmp.c_str());
      }
    }
  }
  bool unreadable = false;
  const std::set<std::string> keep = referenced(&unreadable);
  if (!unreadable) prune(keep);   // unknown: delete nothing
}

std::string Stage::target(const std::string& name, const std::set<std::string>& keep, const std::set<std::string>& now) const {
  std::string base = name, ext;
  const size_t dot = name.rfind('.');
  if (dot != std::string::npos && dot > 0) {
    base = name.substr(0, dot);
    ext = name.substr(dot);
  }
  for (int k = 1; k < 1000; ++k) {
    const std::string p = dir_ + "/" + (k == 1 ? name : base + "-" + std::to_string(k) + ext);
    if (keep.count(p) == 0 && now.count(p) == 0 && last_.count(p) == 0) return p;
  }
  return std::string();
}

int Stage::copy_one(const Source& s, const std::set<std::string>& keep, const std::set<std::string>& now, std::string* out) {
  std::string name = s.name;
  if (name.empty()) name = s.path.substr(s.path.rfind('/') == std::string::npos ? 0 : s.path.rfind('/') + 1);
  const std::string dst = target(safe_name(name), keep, now);
  if (dst.empty()) return EEXIST;
  // [3.7 Q-CILA2, QIOS6-3] O_NONBLOCK: a named pipe opens at once (without it open() waits for a writer that may never come and the copy
  // queue stands still) and is refused below; reading a regular file is not changed by the flag, it is taken off again all the same
  const int in = open(s.path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (in < 0) return errno;
  struct stat st {};
  if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {   // a folder that looks like a file (a package) has no bytes to copy
    close(in);
    return EINVAL;
  }
  if (const int fl = fcntl(in, F_GETFL); fl >= 0) (void)fcntl(in, F_SETFL, fl & ~O_NONBLOCK);
  const std::string tmp = dir_ + "/.tmp-" + std::to_string(getpid()) + "-" + std::to_string(++tmp_seq_);
  const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    const int e = errno;
    close(in);
    return e;
  }
  int err = 0;
  const bool too_big = int64_t(st.st_size) > kCopyMax;
  std::vector<char> b(size_t(1) << 20);
  int64_t total = 0;
  while (err == 0) {
    const ssize_t n = read(in, b.data(), b.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) err = errno;
    if (n <= 0) break;
    total += n;
    if (test_fail_after_ >= 0 && total > test_fail_after_) err = ENOSPC;
    else if (total > kCopyMax) err = EFBIG;   // grew while it was read
    else err = write_all(fd, b.data(), size_t(n));
    if (too_big && total >= kHead) break;
  }
  if (err == 0 && too_big && ftruncate(fd, st.st_size) != 0) err = errno;
  if (err == 0 && !too_big && fsync(fd) != 0) err = errno;
  if (close(fd) != 0 && err == 0) err = errno;
  close(in);
  if (err == 0 && std::rename(tmp.c_str(), dst.c_str()) != 0) err = errno;
  if (err != 0) unlink(tmp.c_str());
  else *out = dst;
  return err;
}

Result Stage::stage(const std::vector<Source>& files) {
  Result r;
  if (const int e = make_dirs(dir_); e != 0) {
    r.failed = int(files.size());
    r.no_space = e == ENOSPC || e == EDQUOT;
    std::fprintf(stderr, "[ios] setup: cannot create the folder of the game file: %s\n", std::strerror(e));
    return r;
  }
  bool unreadable = false;
  const std::set<std::string> keep = referenced(&unreadable);
  if (!unreadable) prune(keep);
  std::set<std::string> now;
  for (const Source& s : files) {
    std::string p;
    const int e = copy_one(s, keep, now, &p);
    if (e == 0) {
      r.paths.push_back(p);
      now.insert(p);
    } else {
      ++r.failed;
      r.no_space = r.no_space || e == ENOSPC || e == EDQUOT;
      std::fprintf(stderr, "[ios] setup: a picked file was not copied: %s\n", std::strerror(e));
    }
  }
  if (!now.empty()) last_ = now;   // nothing copied: what is on show stays
  return r;
}

}  // namespace octo_setup
