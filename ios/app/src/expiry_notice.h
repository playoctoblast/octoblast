// ios/app/src/expiry_notice.h -- [3.7 Q-IOS4] the expiry card of a free-account copy (docs/v35/IOS-PLAN.md A.2, text 11). Header only, std only.
//
// A copy signed with a free Apple account stops opening when its profile expires (7 days). The app reads its own embedded.mobileprovision
// (a signed CMS blob whose content is a plain XML property list), takes <key>ExpirationDate</key><date>YYYY-MM-DDTHH:MM:SSZ</date> and,
// once a day at most, says how many days are left when that is 2 or fewer: a quiet notice, never a blocker. No profile (the simulator, an
// unsigned build), a profile without that key, a broken date, or a copy already expired (it would not have started): no notice.
// ios_main.mm decides at the start and hands the number to the app (BLT2_EXPIRY_DAYS); the live and the TEST channel alike.
#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

namespace blt2::host {

constexpr int kExpiryNoticeDays = 2;   // the card shows from two days before the end

// days since 1970-01-01 of a proleptic Gregorian date (Howard Hinnant's days_from_civil)
inline int64_t expiry_days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

// "2026-12-28T10:11:12Z" -> Unix seconds; anything else (another zone, missing parts, out of range) -> nullopt
inline std::optional<int64_t> expiry_parse_date(const std::string& s) {
  if (s.size() != 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':' || s[19] != 'Z') return std::nullopt;
  auto num = [&](size_t at, size_t n, int* out) {
    int v = 0;
    for (size_t i = at; i < at + n; ++i) {
      if (s[i] < '0' || s[i] > '9') return false;
      v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
  };
  int y, mo, d, h, mi, se;
  if (!num(0, 4, &y) || !num(5, 2, &mo) || !num(8, 2, &d) || !num(11, 2, &h) || !num(14, 2, &mi) || !num(17, 2, &se)) return std::nullopt;
  if (y < 2000 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60) return std::nullopt;
  return expiry_days_from_civil(y, unsigned(mo), unsigned(d)) * 86400 + h * 3600 + mi * 60 + se;
}

// the ExpirationDate of a profile's bytes (the whole embedded.mobileprovision file); nullopt when there is none or it is not readable
inline std::optional<int64_t> expiry_of_profile(const std::string& bytes) {
  const size_t xml = bytes.find("<plist");
  if (xml == std::string::npos) return std::nullopt;
  const size_t end = bytes.find("</plist>", xml);
  if (end == std::string::npos) return std::nullopt;
  const std::string key = "<key>ExpirationDate</key>";
  const size_t k = bytes.find(key, xml);
  if (k == std::string::npos || k > end) return std::nullopt;
  size_t p = k + key.size();
  while (p < end && (bytes[p] == ' ' || bytes[p] == '\t' || bytes[p] == '\n' || bytes[p] == '\r')) ++p;
  const std::string open = "<date>", close = "</date>";
  if (bytes.compare(p, open.size(), open) != 0) return std::nullopt;
  p += open.size();
  const size_t q = bytes.find(close, p);
  if (q == std::string::npos || q > end) return std::nullopt;
  return expiry_parse_date(bytes.substr(p, q - p));
}

// whole days left, rounded up (1 = less than a day); 0 = already expired
inline int expiry_days_left(int64_t expires, int64_t now) {
  if (expires <= now) return 0;
  const int64_t left = expires - now;
  const int64_t days = (left + 86399) / 86400;
  return days > 9999 ? 9999 : int(days);
}

// the number the card shows today, or 0 for no card: 1..kExpiryNoticeDays days left and not shown yet on `today` (the local date,
// "YYYY-MM-DD"; `last_shown` is the date written when it was shown last, "" = never)
inline int expiry_notice_today(const std::string& profile_bytes, int64_t now, const std::string& today, const std::string& last_shown) {
  const std::optional<int64_t> e = expiry_of_profile(profile_bytes);
  if (!e) return 0;
  const int d = expiry_days_left(*e, now);
  if (d < 1 || d > kExpiryNoticeDays) return 0;
  if (!today.empty() && today == last_shown) return 0;
  return d;
}

// [3.7 Q-IOS6] the date of the last card, from <data>/expiry_notice_day.txt ("YYYY-MM-DD\n"). On iOS that file is in the Documents folder
// the Files app shows, so anyone can put a file of any size there: at most kExpiryStampMax bytes are read (a planted multi-GB file used to
// be read whole at every start). Trailing CR/LF dropped; a missing file gives "".
constexpr size_t kExpiryStampMax = 32;
inline std::string expiry_read_stamp(const std::string& path) {
  std::string out;
  FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) return out;
  char b[kExpiryStampMax];
  const size_t n = std::fread(b, 1, sizeof b, f);
  std::fclose(f);
  out.assign(b, n);
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
  return out;
}

}  // namespace blt2::host
