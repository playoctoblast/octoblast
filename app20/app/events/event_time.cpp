// app20/app/events/event_time.cpp -- [3.5 EVT-UI] see event_time.h.
#include "app/events/event_time.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <set>

namespace blt2::app::evt {

namespace {

int64_t floor_div(int64_t a, int64_t b) {
  int64_t q = a / b;
  if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
  return q;
}

std::string pad2(int v) {
  char b[16];
  std::snprintf(b, sizeof b, "%02d", v);
  return b;
}

bool is_ctl(unsigned char c) { return c < 0x20 || c == 0x7F; }

}  // namespace

// ---- calendar arithmetic (H. Hinnant's days_from_civil / civil_from_days) ----

int64_t days_from_civil(int y, int m, int d) {
  int64_t yy = y;
  yy -= m <= 2;
  const int64_t era = floor_div(yy, 400);
  const int64_t yoe = yy - era * 400;
  const int64_t doy = (153 * (int64_t(m) + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

Civil civil_from_unix(int64_t t) {
  const int64_t days = floor_div(t, 86400);
  const int64_t rem = t - days * 86400;
  const int64_t z = days + 719468;
  const int64_t era = floor_div(z, 146097);
  const int64_t doe = z - era * 146097;
  const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t y = yoe + era * 400;
  const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int64_t mp = (5 * doy + 2) / 153;
  const int64_t d = doy - (153 * mp + 2) / 5 + 1;
  const int64_t m = mp < 10 ? mp + 3 : mp - 9;
  Civil c;
  c.year = int(y + (m <= 2));
  c.month = int(m);
  c.day = int(d);
  c.hour = int(rem / 3600);
  c.minute = int(rem % 3600 / 60);
  c.second = int(rem % 60);
  const int64_t wd = (days + 4) % 7;   // 1970-01-01 was a Thursday
  c.weekday = int(wd < 0 ? wd + 7 : wd);
  return c;
}

int64_t unix_from_civil(const Civil& c) {
  return days_from_civil(c.year, c.month, c.day) * 86400 + int64_t(c.hour) * 3600 + int64_t(c.minute) * 60 + c.second;
}

// ---- the zone ----

// The libc breakdown of an instant in the process' zone. Windows has localtime_s with the arguments the other way round and an
// errno_t result; BLT2_EVT_FORCE_WIN_LOCALTIME lets a test on another OS compile (and run) the Windows branch against a shim.
#if defined(_WIN32) || defined(BLT2_EVT_FORCE_WIN_LOCALTIME)
#define BLT2_EVT_WIN_LOCALTIME 1
#endif
namespace {
bool local_breakdown(std::time_t t, std::tm* out) {
#if defined(BLT2_EVT_WIN_LOCALTIME)
  return localtime_s(out, &t) == 0;
#else
  return localtime_r(&t, out) != nullptr;
#endif
}
}  // namespace

int system_offset(int64_t unix_s, bool* known) {
  if (known) *known = false;
  if (unix_s < -86400 * 366 || unix_s > 4102444800LL * 2) return 0;   // outside 1969 .. 2200: the libc's own limits vary
  const std::time_t t = static_cast<std::time_t>(unix_s);
  std::tm tmv;
  std::memset(&tmv, 0, sizeof tmv);
  if (!local_breakdown(t, &tmv)) return 0;
  Civil c;
  c.year = tmv.tm_year + 1900;
  c.month = tmv.tm_mon + 1;
  c.day = tmv.tm_mday;
  c.hour = tmv.tm_hour;
  c.minute = tmv.tm_min;
  c.second = tmv.tm_sec;
  const int64_t off = unix_from_civil(c) - unix_s;
  if (off < -86400 || off > 86400) return 0;   // never a real zone: treat as unknown
  if (known) *known = off != 0;   // 0 east = UTC or a zone with no data: the screens then say "UTC" (true either way)
  return int(off);
}

OffsetFn fixed_offset(int seconds_east, bool known) {
  return [seconds_east, known](int64_t, bool* k) {
    if (k) *k = known;
    return seconds_east;
  };
}

namespace {
struct ZoneCache {
  struct Slot {
    int64_t bucket = INT64_MIN;
    int64_t at_ms = 0;
    int off = 0;
    bool ok = false;
  };
  RawOffsetFn raw;
  std::function<int64_t()> now_ms;
  std::mutex mu;
  Slot slots[64];
};
constexpr int64_t kZoneBucketSecs = 900;
constexpr int64_t kZoneTtlMs = 60 * 1000;
}  // namespace

OffsetFn cached_zone(RawOffsetFn raw, std::function<int64_t()> now_ms) {
  auto st = std::make_shared<ZoneCache>();
  st->raw = std::move(raw);
  if (!now_ms) {
    now_ms = [] {
      return int64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    };
  }
  st->now_ms = std::move(now_ms);
  return [st](int64_t t, bool* known) {
    if (known) *known = false;
    if (!st->raw) return 0;
    const int64_t b = t >= 0 ? t / kZoneBucketSecs : -((-t + kZoneBucketSecs - 1) / kZoneBucketSecs);
    const int64_t now = st->now_ms();
    std::lock_guard<std::mutex> lk(st->mu);
    ZoneCache::Slot& s = st->slots[size_t(uint64_t(b) % 64)];
    if (s.bucket != b || now - s.at_ms >= kZoneTtlMs || now < s.at_ms) {
      int off = 0;
      const bool ok = st->raw(t, &off) && off >= -86400 && off <= 86400;
      if (!ok) off = 0;
      s.bucket = b;
      s.at_ms = now;
      s.off = off;
      s.ok = ok;
    }
    if (known) *known = s.ok && s.off != 0;
    return s.off;
  };
}

bool minutes_zone_seconds(int base_minutes_east, bool summer_time, int* seconds_east) {
  if (base_minutes_east < -14 * 60 || base_minutes_east > 14 * 60) return false;
  if (seconds_east) *seconds_east = (base_minutes_east + (summer_time ? 60 : 0)) * 60;
  return true;
}

OffsetFn fixed_minutes_zone(int base_minutes_east, bool summer_time) {
  int s = 0;
  if (!minutes_zone_seconds(base_minutes_east, summer_time, &s)) return fixed_offset(0, false);
  return fixed_offset(s, s != 0);
}

namespace {
int off_at(const OffsetFn& z, int64_t t) {
  bool k = false;
  const int o = z ? z(t, &k) : 0;
  return (o < -86400 || o > 86400) ? 0 : o;
}
}  // namespace

int64_t unix_from_local(const OffsetFn& zone, int y, int mo, int d, int h, int mi) {
  Civil c;
  c.year = y;
  c.month = mo;
  c.day = d;
  c.hour = h;
  c.minute = mi;
  const int64_t g = unix_from_civil(c);   // the local fields read as UTC
  const int oa = off_at(zone, g - 86400), ob = off_at(zone, g + 86400);
  const int64_t ta = g - oa, tb = g - ob;
  if (oa == ob) return ta;
  const bool va = off_at(zone, ta) == oa, vb = off_at(zone, tb) == ob;
  if (va && vb) return std::min(ta, tb);   // the clocks went back: the time exists twice, the first one
  if (va) return ta;
  if (vb) return tb;
  return std::max(ta, tb);   // the clocks went forward: the time does not exist; the instant after the gap
}

int64_t local_midnight(const OffsetFn& zone, int64_t unix_s, int day_offset) {
  const Civil c = civil_from_unix(unix_s + off_at(zone, unix_s));
  const int64_t days = days_from_civil(c.year, c.month, c.day) + day_offset;
  const Civil d = civil_from_unix(days * 86400);
  return unix_from_local(zone, d.year, d.month, d.day, 0, 0);
}

// ---- text ----

const char* weekday_name(int wd, bool english, bool short_form) {
  static const char* tr_full[7] = {"Pazar", "Pazartesi", "Salı", "Çarşamba", "Perşembe", "Cuma", "Cumartesi"};
  static const char* tr_short[7] = {"Paz", "Pzt", "Sal", "Çar", "Per", "Cum", "Cmt"};
  static const char* en_full[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  static const char* en_short[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  wd = std::clamp(wd, 0, 6);
  return english ? (short_form ? en_short : en_full)[wd] : (short_form ? tr_short : tr_full)[wd];
}

const char* month_name(int m1, bool english) {
  static const char* tr[12] = {"Oca", "Şub", "Mar", "Nis", "May", "Haz", "Tem", "Ağu", "Eyl", "Eki", "Kas", "Ara"};
  static const char* en[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const int i = std::clamp(m1, 1, 12) - 1;
  return english ? en[i] : tr[i];
}

std::string clock_text(int minutes) {
  minutes = std::clamp(minutes, 0, 24 * 60 - 1);
  return pad2(minutes / 60) + ":" + pad2(minutes % 60);
}

std::string day_text(int64_t day_midnight_unix, const OffsetFn& zone, bool english) {
  const Civil c = civil_from_unix(day_midnight_unix + off_at(zone, day_midnight_unix) + 12 * 3600);   // noon: safe from the edge of the day
  return std::string(weekday_name(c.weekday, english, english)) + " " + std::to_string(c.day) + " " + month_name(c.month, english);
}

std::string when_text(int64_t start_unix, const OffsetFn& zone, bool english) {
  bool known = false;
  int off = zone ? zone(start_unix, &known) : 0;
  if (off < -86400 || off > 86400) {   // a broken libc's answer is not trusted: UTC, said so
    off = 0;
    known = false;
  }
  const Civil c = civil_from_unix(start_unix + off);
  std::string s = std::string(weekday_name(c.weekday, english, english)) + " " + std::to_string(c.day) + " " + month_name(c.month, english) + " " +
                  pad2(c.hour) + ":" + pad2(c.minute);
  if (!known || off == 0) s += " UTC";   // no zone data (or UTC itself): never let a UTC time pass for a local one
  return s;
}

std::string until_text(int64_t start_unix, int64_t now_unix, bool english) {
  const int64_t d = start_unix - now_unix;
  if (d <= 0) return english ? "Started" : "Başladı";
  if (d < 60) return english ? "in under a minute" : "az sonra";
  const int64_t mins = d / 60;
  char b[96];
  if (mins < 60) {
    std::snprintf(b, sizeof b, english ? "in %d min" : "%d dk sonra", int(mins));
    return b;
  }
  const int64_t hours = mins / 60;
  if (hours < 24) {
    const int rm = int(mins % 60);
    if (english) {
      if (rm) std::snprintf(b, sizeof b, "in %d h %d min", int(hours), rm);
      else std::snprintf(b, sizeof b, "in %d h", int(hours));
    } else {
      if (rm) std::snprintf(b, sizeof b, "%d saat %d dk sonra", int(hours), rm);
      else std::snprintf(b, sizeof b, "%d saat sonra", int(hours));
    }
    return b;
  }
  const int64_t days = hours / 24;
  const int rh = int(hours % 24);
  if (english) {
    const char* dn = days == 1 ? "day" : "days";
    if (rh) std::snprintf(b, sizeof b, "in %d %s %d %s", int(days), dn, rh, rh == 1 ? "hour" : "hours");
    else std::snprintf(b, sizeof b, "in %d %s", int(days), dn);
  } else {
    if (rh) std::snprintf(b, sizeof b, "%d gün %d saat sonra", int(days), rh);
    else std::snprintf(b, sizeof b, "%d gün sonra", int(days));
  }
  return b;
}

// ---- order and answers ----

void order_events(std::vector<Event>* v) {
  std::set<std::string> seen;   // the first of a repeated id (in the server's order) is the one kept
  std::vector<Event> out;
  out.reserve(v->size());
  for (Event& e : *v)
    if (seen.insert(e.id).second) out.push_back(std::move(e));
  std::stable_sort(out.begin(), out.end(), [](const Event& a, const Event& b) {
    if (a.start_unix != b.start_unix) return a.start_unix < b.start_unix;
    return a.id < b.id;
  });
  *v = std::move(out);
}

Mine my_answer(const Event& e) {
  for (const AnswerEntry& a : e.answers)
    if (a.me) return a.yes ? Mine::Yes : a.maybe ? Mine::Maybe : Mine::No;
  return Mine::None;
}

const Event* nearest_event(const std::vector<Event>& v, int64_t now_unix, int64_t on_secs) {
  const Event* best = nullptr;
  for (const Event& e : v) {
    if (e.start_unix + on_secs < now_unix) continue;   // over
    if (!best || e.start_unix < best->start_unix) best = &e;
  }
  return best;
}

bool reminder_due(int64_t start_unix, int64_t now_unix, Mine mine, bool already_shown, int64_t window_secs) {
  if (already_shown || mine == Mine::No) return false;
  return now_unix >= start_unix && now_unix - start_unix <= window_secs;
}

// ---- .ics and links ----

namespace {

std::string ics_escape(const std::string& s) {
  std::string o;
  for (unsigned char c : s) {
    if (c == '\\') o += "\\\\";
    else if (c == ';') o += "\\;";
    else if (c == ',') o += "\\,";
    else if (c == '\n') o += "\\n";
    else if (is_ctl(c)) o += ' ';
    else o += char(c);
  }
  return o;
}

std::string ics_stamp(int64_t t) {
  const Civil c = civil_from_unix(t);
  char b[32];
  std::snprintf(b, sizeof b, "%04d%02d%02dT%02d%02d%02dZ", c.year, c.month, c.day, c.hour, c.minute, c.second);
  return b;
}

// one content line, folded at 75 octets (a continuation starts with one space), never inside a UTF-8 sequence
void ics_line(std::string* out, const std::string& line) {
  size_t i = 0;
  bool first = true;
  while (i < line.size()) {
    const size_t room = first ? 75 : 74;
    size_t n = std::min(room, line.size() - i);
    if (i + n < line.size()) {
      while (n > 0 && (static_cast<unsigned char>(line[i + n]) & 0xC0) == 0x80) --n;   // do not cut a multi-byte character
      if (n == 0) n = std::min(room, line.size() - i);
    }
    if (!first) *out += ' ';
    out->append(line, i, n);
    *out += "\r\n";
    i += n;
    first = false;
  }
  if (line.empty()) *out += "\r\n";
}

std::string pct(const std::string& s) {
  static const char* hex = "0123456789ABCDEF";
  std::string o;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      o += char(c);
    } else {
      o += '%';
      o += hex[c >> 4];
      o += hex[c & 15];
    }
  }
  return o;
}

}  // namespace

std::string ics_text(const Event& e, int64_t now_unix) {
  std::string o;
  ics_line(&o, "BEGIN:VCALENDAR");
  ics_line(&o, "VERSION:2.0");
  ics_line(&o, "PRODID:-//Octoblast//Events//EN");
  ics_line(&o, "CALSCALE:GREGORIAN");
  ics_line(&o, "METHOD:PUBLISH");
  ics_line(&o, "BEGIN:VEVENT");
  ics_line(&o, "UID:" + e.id + "@octoblast");
  ics_line(&o, "DTSTAMP:" + ics_stamp(now_unix));
  ics_line(&o, "DTSTART:" + ics_stamp(e.start_unix));
  ics_line(&o, "DTEND:" + ics_stamp(e.start_unix + kIcsLengthSecs));
  ics_line(&o, "SUMMARY:" + ics_escape(e.title));
  std::string desc = e.text;
  if (!e.room.empty()) desc = desc.empty() ? e.room : e.room + ": " + desc;
  if (!desc.empty()) ics_line(&o, "DESCRIPTION:" + ics_escape(desc));
  ics_line(&o, "BEGIN:VALARM");
  ics_line(&o, "ACTION:DISPLAY");
  ics_line(&o, "DESCRIPTION:" + ics_escape(e.title));
  ics_line(&o, "TRIGGER:-PT10M");
  ics_line(&o, "END:VALARM");
  ics_line(&o, "END:VEVENT");
  ics_line(&o, "END:VCALENDAR");
  return o;
}

std::string ics_file_name(const std::string& id) {
  std::string h = id_valid(id) ? id.substr(0, 8) : std::string("event");
  return "octoblast-" + h + ".ics";
}

std::string calendar_link(const Event& e) {
  std::string details = e.text;
  if (!e.room.empty()) details = details.empty() ? e.room : e.room + ": " + details;
  std::string s = "https://calendar.google.com/calendar/render?action=TEMPLATE&text=" + pct(e.title) + "&dates=" + ics_stamp(e.start_unix) + "/" +
                  ics_stamp(e.start_unix + kIcsLengthSecs);
  if (!details.empty()) s += "&details=" + pct(details);
  return s;
}

}  // namespace blt2::app::evt
