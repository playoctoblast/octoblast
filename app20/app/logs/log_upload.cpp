// app20/app/logs/log_upload.cpp -- see log_upload.h ([3.6 H-GUNLUK-YUKLE], docs/v36/H-GUNLUK-YUKLE.md).
#include "app/logs/log_upload.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "app/events/event_wire.h"
#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/utf8.h"
#include "zstd.h"

#include <sys/stat.h>
#include <sys/types.h>
#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
#include <unistd.h>
#define BLT2_LOGUP_HAS_GETHOSTNAME 1
#endif

namespace blt2::app::logup {

using json::Value;
namespace fs = std::filesystem;

namespace {

// ───────────────────────────────────────────────────── the scrubber ─────────────────────────────────────────────────────

inline bool is_digit(char c) { return c >= '0' && c <= '9'; }
inline bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
inline bool is_alnum(char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline char lower_c(char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

std::string lower(const std::string& s) {
  std::string o = s;
  for (char& c : o) c = lower_c(c);
  return o;
}

void count(Strip* st, const char* kind, uint32_t n = 1) {
  if (st) {
    uint32_t& v = (*st)[kind];
    v = (v > 0xFFFFFFFFu - n) ? 0xFFFFFFFFu : v + n;
  }
}

// Names that are common words: replaced only inside paths (never everywhere), so "user" or "system" in the log stay readable.
bool common_word(const std::string& low) {
  static const char* const w[] = {"root", "user", "users", "admin", "localhost", "guest", "android", "mobile", "system", "nobody", "default",
                                  "windows", "linux", "local", "home", "game", "shared", "public", "unknown", "shell", "none", "null"};
  for (const char* x : w)
    if (low == x) return true;
  return false;
}

// Path names that are not a person.
bool path_name_skip(const std::string& name) {
  const std::string l = lower(name);
  return name.empty() || name == kMarkUser || l == "shared" || l == "public" || l == "guest" || l == "default" || l == "all users" ||
         l == "default user" || l == "deleted users" || l == "root" || l == "nobody";
}

// Pass 1: "/Users/<name>/", "C:\Users\<name>\", "/home/<name>/" -> the name becomes <user>; the names found are returned.
std::string pass_paths(const std::string& in, Strip* strip, std::vector<std::string>* found) {
  if (in.find("sers") == std::string::npos && in.find("home") == std::string::npos && in.find("SERS") == std::string::npos &&
      in.find("HOME") == std::string::npos) {
    return in;
  }
  std::string out;
  out.reserve(in.size());
  const size_t n = in.size();
  size_t i = 0;
  while (i < n) {
    const char c = in[i];
    if ((c == '/' || c == '\\') && i + 6 < n) {
      // a marker word after the separator: users | home (case-insensitive), then the same kind of separator
      size_t w = 0;
      if (i + 6 < n && lower_c(in[i + 1]) == 'u' && lower_c(in[i + 2]) == 's' && lower_c(in[i + 3]) == 'e' && lower_c(in[i + 4]) == 'r' &&
          lower_c(in[i + 5]) == 's')
        w = 5;
      else if (lower_c(in[i + 1]) == 'h' && lower_c(in[i + 2]) == 'o' && lower_c(in[i + 3]) == 'm' && lower_c(in[i + 4]) == 'e')
        w = 4;
      const bool prev_ok = i == 0 || (!is_alnum(in[i - 1]) && std::strchr("_-./\\", in[i - 1]) == nullptr) || in[i - 1] == ':';
      if (w != 0 && prev_ok && (in[i + 1 + w] == '/' || in[i + 1 + w] == '\\')) {
        const size_t name_at = i + 2 + w;
        // the account name: up to the next separator; spaces count only when a separator follows within 40 characters
        size_t e = name_at;
        while (e < n && e - name_at < 64 && in[e] != '/' && in[e] != '\\' && in[e] != '"' && in[e] != '\'' && in[e] != '\n' && in[e] != '\r' &&
               in[e] != ',' && in[e] != ';' && in[e] != ')' && in[e] != ']' && in[e] != '}' && in[e] != '<')
          ++e;
        size_t name_end = e;
        const bool sep_ends = e < n && (in[e] == '/' || in[e] == '\\');
        if (!sep_ends) {   // free text: the name is the first word
          name_end = name_at;
          while (name_end < e && in[name_end] != ' ' && in[name_end] != '\t') ++name_end;
          while (name_end > name_at && std::strchr(".:!?", in[name_end - 1]) != nullptr) --name_end;   // "/Users/ali." at the end of a sentence
        }
        const std::string name = in.substr(name_at, name_end - name_at);
        out.append(in, i, name_at - i);
        if (path_name_skip(name)) {
          out += name;
        } else {
          out += kMarkUser;
          count(strip, "home");
          if (name.size() >= 3 && found) found->push_back(name);
        }
        i = name_end;
        continue;
      }
    }
    out += c;
    ++i;
  }
  return out;
}

// Pass 2: a name as a whole token (not inside a longer word), case-insensitive.
std::string replace_name(const std::string& in, const std::string& name, const char* marker, Strip* strip, const char* kind) {
  if (name.size() < 3) return in;
  const std::string ln = lower(name);
  if (common_word(ln)) return in;
  const std::string lin = lower(in);
  if (lin.find(ln) == std::string::npos) return in;
  std::string out;
  out.reserve(in.size());
  size_t pos = 0;
  while (true) {
    const size_t p = lin.find(ln, pos);
    if (p == std::string::npos) break;
    const size_t e = p + ln.size();
    const bool left = p == 0 || !is_alnum(in[p - 1]);
    const bool right = e >= in.size() || !is_alnum(in[e]);
    if (left && right) {
      out.append(in, pos, p - pos);
      out += marker;
      count(strip, kind);
      pos = e;
    } else {
      out.append(in, pos, p + 1 - pos);
      pos = p + 1;
    }
  }
  out.append(in, pos, std::string::npos);
  return out;
}

// MAC: xx:xx:xx:xx:xx:xx or xx-xx-xx-xx-xx-xx, on token boundaries.
std::string pass_mac(const std::string& in, Strip* strip) {
  if (in.find(':') == std::string::npos && in.find('-') == std::string::npos) return in;
  std::string out;
  out.reserve(in.size());
  const size_t n = in.size();
  size_t i = 0;
  while (i < n) {
    if (is_hex(in[i]) && i + 17 <= n && (i == 0 || (!is_hex(in[i - 1]) && in[i - 1] != ':' && in[i - 1] != '-')) && is_hex(in[i + 1]) &&
        (in[i + 2] == ':' || in[i + 2] == '-')) {
      const char sep = in[i + 2];
      bool ok = true;
      for (int g = 0; g < 6 && ok; ++g) {
        const size_t o = i + size_t(g) * 3;
        ok = is_hex(in[o]) && is_hex(in[o + 1]) && (g == 5 || in[o + 2] == sep);
      }
      const size_t e = i + 17;
      if (ok && (e >= n || (!is_hex(in[e]) && in[e] != ':' && in[e] != '-' && !(in[e] == '.' && e + 1 < n && is_hex(in[e + 1]))))) {
        out += kMarkMac;
        count(strip, "mac");
        i = e;
        continue;
      }
    }
    out += in[i++];
  }
  return out;
}

// One dotted quad at `i` (digits only; each part 0..255); returns its end, 0 when none.
size_t quad_at(const std::string& s, size_t i, int parts[4]) {
  const size_t n = s.size();
  size_t j = i;
  for (int g = 0; g < 4; ++g) {
    size_t d = j;
    int v = 0;
    while (j < n && is_digit(s[j]) && j - d < 3) v = v * 10 + (s[j++] - '0');
    if (j == d || v > 255) return 0;
    if (j < n && is_digit(s[j])) return 0;   // four digits
    parts[g] = v;
    if (g < 3) {
      if (j >= n || s[j] != '.') return 0;
      ++j;
    }
  }
  return j;
}

bool private_v4(const int p[4]) {
  return p[0] == 10 || (p[0] == 172 && p[1] >= 16 && p[1] <= 31) || (p[0] == 192 && p[1] == 168) || (p[0] == 169 && p[1] == 254) ||
         (p[0] == 100 && p[1] >= 64 && p[1] <= 127);
}

std::string pass_ipv4(const std::string& in, const ScrubCtx& ctx, Strip* strip) {
  if (in.find('.') == std::string::npos) return in;
  std::string out;
  out.reserve(in.size());
  const size_t n = in.size();
  size_t i = 0;
  while (i < n) {
    if (is_digit(in[i]) && (i == 0 || (!is_alnum(in[i - 1]) && in[i - 1] != '.' && in[i - 1] != '-' && in[i - 1] != '_'))) {
      int p[4];
      const size_t e = quad_at(in, i, p);
      // the quad must end on a boundary: not another digit, not ".digit" (a longer dotted number), not a letter
      if (e != 0 && (e >= n || (!is_alnum(in[e]) && !(in[e] == '.' && e + 1 < n && is_digit(in[e + 1])) && in[e] != '_'))) {
        const std::string text = in.substr(i, e - i);
        bool keep = p[0] == 127 || p[0] == 0 || p[0] == 255 || p[0] >= 224;   // loopback, this-host, masks, multicast / broadcast
        for (const std::string& k : ctx.keep_ips)
          if (k == text) keep = true;
        if (keep) {
          out += text;
        } else if (private_v4(p)) {
          out += kMarkLanIp;
          count(strip, "lan_ip");
        } else {
          out += kMarkIp;
          count(strip, "ip");
        }
        i = e;
        continue;
      }
    }
    out += in[i++];
  }
  return out;
}

// IPv6: a token of hex digits and colons with "::" or exactly seven colons (not a MAC, not a clock time, not ::1).
std::string pass_ipv6(const std::string& in, Strip* strip) {
  if (in.find("::") == std::string::npos && in.find(':') == std::string::npos) return in;
  std::string out;
  out.reserve(in.size());
  const size_t n = in.size();
  size_t i = 0;
  while (i < n) {
    if ((is_hex(in[i]) || in[i] == ':') && (i == 0 || (!is_alnum(in[i - 1]) && in[i - 1] != ':' && in[i - 1] != '_'))) {
      size_t e = i;
      int colons = 0;
      bool dbl = false, groups_ok = true, has_digit = false;
      size_t g = 0;
      while (e < n && (is_hex(in[e]) || in[e] == ':')) {
        has_digit = has_digit || is_digit(in[e]);
        if (in[e] == ':') {
          ++colons;
          if (e > i && in[e - 1] == ':') dbl = true;
          g = 0;
        } else if (++g > 4) {
          groups_ok = false;
        }
        ++e;
      }
      // an embedded v4 tail and a zone ("%en0") belong to the address
      size_t end = e;
      if (end < n && in[end] == '%') {
        while (end < n && (is_alnum(in[end]) || in[end] == '%' || in[end] == '.')) ++end;
      }
      const bool ends_ok = end >= n || (!is_alnum(in[end]) && in[end] != '_' && in[end] != ':');
      const std::string tok = in.substr(i, e - i);
      const bool loop = tok == "::1" || tok == "::" || tok == "0:0:0:0:0:0:0:1";
      if (colons >= 2 && groups_ok && ends_ok && has_digit && (dbl || colons == 7) && !loop && e - i >= 3) {
        out += kMarkIp6;
        count(strip, "ipv6");
        i = end;
        continue;
      }
    }
    out += in[i++];
  }
  return out;
}

// A run of exactly 32 hex digits (a player token, a rejoin key, an installation key, a ticket).
std::string pass_keys(const std::string& in, Strip* strip) {
  std::string out;
  out.reserve(in.size());
  const size_t n = in.size();
  size_t i = 0;
  while (i < n) {
    if (is_hex(in[i]) && (i == 0 || !is_alnum(in[i - 1]))) {
      size_t e = i;
      while (e < n && is_hex(in[e])) ++e;
      if (e - i == 32 && (e >= n || !is_alnum(in[e]))) {
        out += kMarkKey;
        count(strip, "key");
        i = e;
        continue;
      }
      out.append(in, i, e - i);
      i = e;
      continue;
    }
    out += in[i++];
  }
  return out;
}

// token=..., "player_token":"...", password: ..., authorization ..., secret=... : the value (>= 16 characters, or >= 8 hex digits)
std::string pass_secrets(const std::string& in, Strip* strip) {
  static const char* const words[] = {"token", "secret", "password", "passwd", "authorization", "rejoin_key", "join_code", "joincode"};
  const std::string low = lower(in);
  std::vector<std::pair<size_t, size_t>> ranges;
  for (const char* w : words) {
    const size_t wl = std::strlen(w);
    size_t pos = 0;
    while (true) {
      const size_t p = low.find(w, pos);
      if (p == std::string::npos) break;
      size_t q = p + wl;
      pos = q;
      while (q < low.size() && (is_alnum(low[q]) || low[q] == '_')) ++q;   // "tokens", "token_x"
      if (q < low.size() && (low[q] == '"' || low[q] == '\'')) ++q;
      while (q < low.size() && low[q] == ' ') ++q;
      if (q >= low.size() || (low[q] != '=' && low[q] != ':')) continue;
      ++q;
      while (q < low.size() && low[q] == ' ') ++q;
      if (q < low.size() && (low[q] == '"' || low[q] == '\'')) ++q;
      size_t e = q;
      bool all_hex = true;
      while (e < in.size() && e - q < 160 && std::strchr(" \t\r\n\"',;}])&<", in[e]) == nullptr) {
        all_hex = all_hex && is_hex(in[e]);
        ++e;
      }
      const size_t len = e - q;
      if (len >= 16 || (len >= 8 && all_hex)) {
        if (in.compare(q, len, kMarkSecret) != 0 && in.compare(q, len, kMarkKey) != 0) ranges.emplace_back(q, e);
      }
      pos = std::max(pos, e);
    }
  }
  if (ranges.empty()) return in;
  std::sort(ranges.begin(), ranges.end());
  std::string out;
  out.reserve(in.size());
  size_t at = 0;
  for (const auto& r : ranges) {
    if (r.first < at) continue;   // overlapped by an earlier range
    out.append(in, at, r.first - at);
    out += kMarkSecret;
    count(strip, "secret");
    at = r.second;
  }
  out.append(in, at, std::string::npos);
  return out;
}

// ───────────────────────────────────────────────────── packaging helpers ─────────────────────────────────────────────────────

std::string name_clean(const std::string& n) {
  std::string o;
  for (char c : n)
    if (is_alnum(c) || c == '.' || c == '-' || c == '_') o += c;
  while (!o.empty() && o[0] == '.') o.erase(0, 1);
  if (o.size() > 32) o.resize(32);
  return o;
}

std::string hex_of(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string o;
  o.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    o += d[p[i] >> 4];
    o += d[p[i] & 15];
  }
  return o;
}

bool compress(const std::string& in, std::string* out, std::string* why) {
  const size_t bound = ZSTD_compressBound(in.size());
  out->assign(bound, '\0');
  const size_t r = ZSTD_compress(&(*out)[0], bound, in.data(), in.size(), kZstdLevel);
  if (ZSTD_isError(r)) {
    if (why) *why = std::string("zstd: ") + ZSTD_getErrorName(r);
    return false;
  }
  out->resize(r);
  return true;
}

bool body_of(const Value& v, const char* variant, const Value** out) {
  if (!v.is_object() || v.members().size() != 1) return false;
  const Value* b = v.find(variant);
  if (!b || !b->is_object()) return false;
  *out = b;
  return true;
}

bool hex_ok(const std::string& s, size_t n) {
  if (s.size() != n) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

}  // namespace

std::string scrub(const std::string& text, const ScrubCtx& ctx, Strip* strip) {
  std::vector<std::string> found;
  std::string s = pass_paths(text, strip, &found);
  std::vector<std::string> users = ctx.users;
  for (const std::string& f : found)
    if (std::find(users.begin(), users.end(), f) == users.end()) users.push_back(f);
  // the longest names first: "Deniz Ali" before "Deniz"
  std::sort(users.begin(), users.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
  for (const std::string& u : users) s = replace_name(s, u, kMarkUser, strip, "user");
  std::vector<std::string> devs = ctx.devices;
  std::sort(devs.begin(), devs.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
  for (const std::string& d : devs) s = replace_name(s, d, kMarkDevice, strip, "device");
  s = pass_mac(s, strip);
  s = pass_ipv4(s, ctx, strip);
  s = pass_ipv6(s, strip);
  s = pass_keys(s, strip);
  s = pass_secrets(s, strip);
  return s;
}

std::string host_name() {
#if defined(BLT2_LOGUP_HAS_GETHOSTNAME)
  char b[256] = {0};
  if (::gethostname(b, sizeof b - 1) == 0) return std::string(b);
#endif
  return std::string();
}

bool read_tail(const std::string& path, size_t max, std::string* text, int64_t* mtime) {
  std::error_code ec;
  const fs::path p = fs::u8path(path);
  if (!fs::is_regular_file(p, ec)) return false;
  const uintmax_t size = fs::file_size(p, ec);
  if (ec || size == 0) return false;
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  size_t take = size > max ? max : size_t(size);
  if (size > take) f.seekg(std::streamoff(size - take), std::ios::beg);
  std::string buf(take, '\0');
  f.read(&buf[0], std::streamsize(take));
  buf.resize(size_t(f.gcount()));
  if (buf.empty()) return false;
  if (size > take) {   // cut mid-line: start at the next line
    const size_t nl = buf.find('\n');
    if (nl != std::string::npos) buf.erase(0, nl + 1);
  }
  *text = std::move(buf);
  if (mtime) {
    *mtime = 0;
    struct stat st;
    if (::stat(path.c_str(), &st) == 0) *mtime = int64_t(st.st_mtime);
  }
  return !text->empty();
}

bool package(const std::vector<Input>& files, const ScrubCtx& ctx, int64_t now, Packed* out, std::string* why, uint64_t max_zst) {
  Packed p;
  std::string all;
  int64_t oldest = 0;
  for (const Input& in : files) {
    if (in.text.empty() || p.files.size() >= kFilesMax) continue;
    const std::string name = name_clean(in.name);
    if (name.empty()) continue;
    all += "# ---- " + name + " ----\n";
    all += scrub(in.text, ctx, &p.strip);
    if (!all.empty() && all.back() != '\n') all += '\n';
    p.files.push_back(name);
    if (oldest == 0 && in.mtime > 0) oldest = in.mtime;
  }
  if (p.files.empty() || all.empty()) {
    if (why) *why = "empty";
    return false;
  }
  p.t1 = now;
  // the log has no clock of its own: the oldest file's modification time stands for the end of that run; a margin of three hours covers
  // the run itself, never more than a week back
  p.t0 = oldest > 0 ? oldest - 3 * 3600 : now - 24 * 3600;
  if (p.t0 > now) p.t0 = now - 3600;
  if (p.t0 < now - 7 * 86400) p.t0 = now - 7 * 86400;
  // older lines go first when the text is too long or does not compress into the cap
  auto drop_front = [&](size_t bytes) {
    size_t cut = std::min(bytes, all.size());
    const size_t nl = all.find('\n', cut);
    cut = nl == std::string::npos ? all.size() : nl + 1;
    all.erase(0, cut);
    p.shrunk = true;
  };
  if (all.size() > kRawMax) drop_front(all.size() - kRawMax);
  for (int round = 0; round < 12; ++round) {
    if (all.empty()) break;
    std::string z;
    std::string zwhy;
    const std::string body = p.shrunk ? "# older lines were left out (the log was longer than the upload limit)\n" + all : all;
    if (!compress(body, &z, &zwhy)) {
      if (why) *why = zwhy;
      return false;
    }
    if (z.size() <= max_zst) {
      p.raw = body.size();
      p.zst = std::move(z);
      const lchan::Key32 h = lchan::sha256(p.zst);
      p.sha256 = hex_of(h.data(), h.size());
      *out = std::move(p);
      return true;
    }
    // too big: keep what the cap allows at the ratio seen (with a margin), at least an eighth less than now
    const double ratio = double(z.size()) / double(body.size());
    const size_t keep = size_t(double(max_zst) / (ratio > 0.001 ? ratio : 0.001) * 0.9);
    size_t drop = all.size() > keep ? all.size() - keep : 0;
    drop = std::max(drop, all.size() / 8);
    drop_front(drop);
  }
  if (why) *why = "too_big";
  return false;
}

// ───────────────────────────────────────────────────── the wire ─────────────────────────────────────────────────────

std::string dev_id(const std::string& installation_key) {
  const lchan::Key32 h = lchan::sha256("blt2-log-dev/1:" + installation_key);
  return hex_of(h.data(), 16);
}

bool up_valid(const std::string& up) { return hex_ok(up, 32); }

std::string begin_line(const Packed& p, const Meta& m) {
  Value b = Value::object();
  b.set("total", int64_t(p.zst.size()));
  b.set("sha256", p.sha256);
  b.set("raw", int64_t(p.raw));
  std::string player = evt::clean_name(m.player);
  player = utf8::take_chars(player, kPlayerMax);
  b.set("player", player);
  std::string room;
  for (char c : m.room)
    if ((is_alnum(c) || c == '-' || c == '_') && room.size() < 32) room += c;
  b.set("room", room);
  b.set("dev", hex_ok(m.dev, 32) ? m.dev : std::string(32, '0'));
  b.set("os", m.os);
  std::string build;
  for (char c : m.build)
    if (c >= ' ' && c <= '~' && build.size() < 40) build += c;
  b.set("build", build);
  b.set("net", hex_ok(m.net, 16) ? m.net : std::string());
  b.set("t0", p.t0 < 0 ? int64_t(0) : p.t0);
  b.set("t1", p.t1 < 0 ? int64_t(0) : p.t1);
  Value strip = Value::object();
  for (const auto& kv : p.strip) strip.set(kv.first, int64_t(kv.second));   // std::map: sorted, like the server's BTreeMap
  b.set("strip", std::move(strip));
  Value files = Value::array();
  for (const std::string& f : p.files) files.push(f);
  b.set("files", std::move(files));
  Value v = Value::object();
  v.set("LogBegin", std::move(b));
  return json::dump(v);
}

std::string part_line(const std::string& up, uint64_t offset, const uint8_t* data, size_t n) {
  Value b = Value::object();
  b.set("up", up);
  b.set("offset", int64_t(offset));
  b.set("data", hex_of(data, n));
  Value v = Value::object();
  v.set("LogPart", std::move(b));
  return json::dump(v);
}

Err error_class(const std::optional<std::string>& code) {
  if (!code) return Err::Old;
  if (*code == "LOG_OFF") return Err::Off;
  if (*code == "LOG_BAD") return Err::Bad;
  if (*code == "LOG_TOO_BIG") return Err::TooBig;
  if (*code == "LOG_LIMIT") return Err::Limit;
  if (*code == "LOG_FULL") return Err::Full;
  if (*code == "LOG_BUSY") return Err::Busy;
  return Err::Other;
}

const char* err_note(Err e) {
  switch (e) {
    case Err::Off: return "off";
    case Err::Bad: return "bad";
    case Err::TooBig: return "too_big";
    case Err::Limit: return "limit";
    case Err::Full: return "full";
    case Err::Busy: return "busy";
    case Err::Old: return "old";
    case Err::Other: return "other";
    default: return "";
  }
}

bool parse_ready(const std::string& raw, Ready* out, std::string* why) {
  Value v;
  const Value* b = nullptr;
  std::string err;
  if (!json::parse(raw, v, &err) || !body_of(v, "LogReady", &b)) {
    if (why) *why = "not LogReady";
    return false;
  }
  const Value* up = b->find("up");
  const Value* pm = b->find("part_max");
  const Value* mb = b->find("max_bytes");
  if (!up || !up->is_string() || !up_valid(up->as_string()) || !pm || !pm->is_int() || pm->as_int() < 1 || pm->as_int() > int64_t(kPartMax) || !mb ||
      !mb->is_int() || mb->as_int() < 1 || mb->as_int() > int64_t(64) * 1024 * 1024) {
    if (why) *why = "LogReady fields";
    return false;
  }
  out->up = up->as_string();
  out->part_max = uint32_t(pm->as_int());
  out->max_bytes = uint64_t(mb->as_int());
  return true;
}

bool parse_ack(const std::string& raw, const std::string& up, uint64_t* next, std::string* why) {
  Value v;
  const Value* b = nullptr;
  if (!json::parse(raw, v, nullptr) || !body_of(v, "LogAck", &b)) {
    if (why) *why = "not LogAck";
    return false;
  }
  const Value* u = b->find("up");
  const Value* nx = b->find("next");
  if (!u || !u->is_string() || u->as_string() != up || !nx || !nx->is_int() || nx->as_int() < 0 || nx->as_int() > int64_t(kMaxUpload)) {
    if (why) *why = "LogAck fields";
    return false;
  }
  *next = uint64_t(nx->as_int());
  return true;
}

bool parse_done(const std::string& raw, const std::string& up, Done* out, std::string* why) {
  Value v;
  const Value* b = nullptr;
  if (!json::parse(raw, v, nullptr) || !body_of(v, "LogDone", &b)) {
    if (why) *why = "not LogDone";
    return false;
  }
  const Value* u = b->find("up");
  const Value* id = b->find("id");
  const Value* by = b->find("bytes");
  if (!u || !u->is_string() || u->as_string() != up || !id || !id->is_string() || !hex_ok(id->as_string(), 8) || !by || !by->is_int() ||
      by->as_int() < 0 || by->as_int() > int64_t(kMaxUpload)) {
    if (why) *why = "LogDone fields";
    return false;
  }
  out->id = id->as_string();
  out->bytes = uint64_t(by->as_int());
  return true;
}

}  // namespace blt2::app::logup
