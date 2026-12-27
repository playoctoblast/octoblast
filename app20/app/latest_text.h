// app20/app/latest_text.h -- [3.5 SURUM-BILDIRIM] the server's "newest release" text, checked (docs/v35/SURUM-BILDIRIM.md, ruling 265): std only.
//
// A dedicated server may announce the newest released version in its room list (`RoomList.latest`: version text, build number, one
// download line; net/blt2-net proto/lobby.rs LatestVersion). That text comes from a server, so it is UNTRUSTED here (parse_response,
// app/lobby_proto.cpp, keeps only what passes):
//   * update_version_ok: the version is 1..16 of 0-9 A-Z a-z . - + (inner spaces only), else the whole notice is dropped;
//   * update_download_clean: the download line must be valid UTF-8 of at most 120 code points with no control character (C0, DEL,
//     C1), line / paragraph separator, bidirectional control, zero-width or other invisible format character; surrounding spaces are
//     trimmed; anything else drops the LINE (the notice stays, without it). It is only ever drawn as text: never opened as a link,
//     never used as a path or a command, never handed to the OS;
//   * the build is 1..2^31-1 (a larger or negative number drops the notice).
// The same character rule is net/blt2-net's notice_char_ok (the server refuses to start with such a value). The comparison with this
// app's own build and the once-per-start rule are the UI's (ui/update_notice.h).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace blt2::app {

constexpr size_t kUpdateVersionMax = 16;
constexpr size_t kUpdateDownloadMax = 120;
constexpr uint32_t kLatestBuildMax = 0x7fffffffu;

// a code point the notice may show (net/blt2-net proto/lobby.rs notice_char_ok)
inline bool update_char_ok(uint32_t u) {
  return !(u < 0x20 || (u >= 0x7f && u <= 0x9f) || (u >= 0x200b && u <= 0x200f) || (u >= 0x2028 && u <= 0x202e) ||
           (u >= 0x2060 && u <= 0x206f) || u == 0xfeff || (u >= 0xfff9 && u <= 0xfffb) || u > 0x10ffff ||
           (u >= 0xd800 && u <= 0xdfff));
}

inline bool update_version_ok(const std::string& v) {
  if (v.empty() || v.size() > kUpdateVersionMax || v.front() == ' ' || v.back() == ' ') return false;
  for (const char ch : v) {
    const unsigned char c = static_cast<unsigned char>(ch);
    const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '.' || c == '-' || c == '+' ||
                    c == ' ';
    if (!ok) return false;
  }
  return true;
}

// the download line as the card may draw it; false (and *out empty) when the line must be dropped
inline bool update_download_clean(const std::string& in, std::string* out) {
  out->clear();
  size_t a = 0, b = in.size();
  while (a < b && in[a] == ' ') ++a;
  while (b > a && in[b - 1] == ' ') --b;
  size_t count = 0;
  size_t i = a;
  while (i < b) {
    const unsigned char c0 = static_cast<unsigned char>(in[i]);
    uint32_t u = 0;
    size_t n = 0;
    if (c0 < 0x80) {
      u = c0;
      n = 1;
    } else if ((c0 & 0xe0) == 0xc0) {
      u = c0 & 0x1f;
      n = 2;
    } else if ((c0 & 0xf0) == 0xe0) {
      u = c0 & 0x0f;
      n = 3;
    } else if ((c0 & 0xf8) == 0xf0) {
      u = c0 & 0x07;
      n = 4;
    } else {
      return false;   // a stray continuation byte or 0xf8..0xff
    }
    if (i + n > b) return false;   // cut off
    for (size_t k = 1; k < n; ++k) {
      const unsigned char ck = static_cast<unsigned char>(in[i + k]);
      if ((ck & 0xc0) != 0x80) return false;
      u = (u << 6) | (ck & 0x3f);
    }
    // overlong forms
    if ((n == 2 && u < 0x80) || (n == 3 && u < 0x800) || (n == 4 && u < 0x10000)) return false;
    if (!update_char_ok(u)) return false;
    if (++count > kUpdateDownloadMax) return false;
    i += n;
  }
  out->assign(in, a, b - a);
  return true;
}

}  // namespace blt2::app
