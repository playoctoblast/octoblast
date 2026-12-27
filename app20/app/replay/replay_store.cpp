// app20/app/replay/replay_store.cpp -- the replay folder (task H). Owner: task H.
#include "app/replay/replay_store.h"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "app/replay/replay_format.h"
#include "app/utf8.h"

namespace blt2::replay {

namespace fs = std::filesystem;

namespace {

constexpr const char* kExt = ".blt2rep";
constexpr const char* kPart = ".blt2rep.part";

bool ends_with(const std::string& s, const std::string& suf) {
  return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

// days since 1970-01-01 <-> civil date (H. Hinnant's algorithms; no timegm on Windows)
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = unsigned(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + int64_t(doe) - 719468;
}
struct Civil {
  int64_t y;
  unsigned m, d, hh, mm, ss;
};
// [SEC-4, SEC-1 lead 8] the time comes from a file's header: INT64_MIN negated (or + the zone offset) overflowed.
// +-2^40 s is ~35000 years either way, far past any real date.
int64_t clamp_unix(int64_t t) {
  constexpr int64_t kLim = int64_t(1) << 40;
  return t < -kLim ? -kLim : (t > kLim ? kLim : t);
}
Civil civil_from_unix(int64_t t) {
  t = clamp_unix(t);
  int64_t days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
  int64_t secs = t - days * 86400;
  Civil c{};
  c.hh = unsigned(secs / 3600), c.mm = unsigned((secs % 3600) / 60), c.ss = unsigned(secs % 60);
  days += 719468;
  const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const unsigned doe = unsigned(days - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  c.d = doy - (153 * mp + 2) / 5 + 1;
  c.m = mp < 10 ? mp + 3 : mp - 9;
  c.y = int64_t(yoe) + era * 400 + (c.m <= 2);
  return c;
}

uint64_t file_size_or0(const fs::path& p) {
  std::error_code ec;
  const uintmax_t s = fs::file_size(p, ec);
  return ec ? 0 : uint64_t(s);
}

std::string unique_in(const fs::path& dir, const std::string& name) {
  std::error_code ec;
  std::string stem = name.substr(0, name.size() - std::string(kExt).size());
  for (int k = 1; k < 1000; ++k) {
    const std::string cand = k == 1 ? name : stem + "-" + std::to_string(k) + kExt;
    if (!fs::exists(dir / cand, ec) && !fs::exists(dir / (cand + ".part"), ec)) return (dir / cand).u8string();
  }
  return (dir / (stem + "-x" + kExt)).u8string();
}

// The cheap scan: header, chunk heads (payloads skipped), END decoded. Damage inside a payload is found by the Reader.
struct Scan {
  bool header_ok = false;
  bool future = false;
  ReplayHeader header;
  bool has_end = false;
  ReplayEnd end;
  bool cut = false;
  int seeds = 0;
  bool foreign = false;   // bytes that are not a replay prefix at all (wrong magic)
};
Scan scan_file(const fs::path& p, uint64_t size) {
  Scan s;
  std::ifstream f(p, std::ios::binary);
  if (!f) return s;
  uint8_t fixed[fmt::kPrefixFixed] = {};
  f.read(reinterpret_cast<char*>(fixed), fmt::kPrefixFixed);
  const size_t got = size_t(f.gcount());
  uint32_t hlen = 0;
  const fmt::HeaderResult r = fmt::peek_prefix(fixed, got, &hlen);
  if (r == fmt::HeaderResult::FutureFormat) s.future = true;
  // an empty file is a crash leftover of ours (the .part is created first); other bytes without the magic are not ours
  if (r == fmt::HeaderResult::NotReplay && got > 0) s.foreign = true;
  if (r != fmt::HeaderResult::Ok) return s;
  fmt::Bytes pre(fmt::kPrefixFixed + hlen);
  f.clear();
  f.seekg(0);
  f.read(reinterpret_cast<char*>(pre.data()), std::streamsize(pre.size()));
  if (size_t(f.gcount()) != pre.size()) return s;
  size_t plen = 0;
  const fmt::HeaderResult hr = fmt::decode_prefix(pre.data(), pre.size(), &s.header, &plen);
  if (hr == fmt::HeaderResult::FutureFormat) s.future = true;
  if (hr != fmt::HeaderResult::Ok) return s;
  s.header_ok = true;
  uint64_t off = plen;
  fmt::Bytes comp, raw;
  while (off < size) {
    uint8_t hb[fmt::kChunkHead];
    if (size - off < fmt::kChunkHead) {
      s.cut = true;
      break;
    }
    f.clear();
    f.seekg(std::streamoff(off));
    f.read(reinterpret_cast<char*>(hb), fmt::kChunkHead);
    if (size_t(f.gcount()) != fmt::kChunkHead) {
      s.cut = true;
      break;
    }
    const fmt::ChunkHead h = fmt::decode_chunk_head(hb);
    if (!fmt::chunk_head_sane(h) || size - off - fmt::kChunkHead < h.comp_len) {
      s.cut = true;
      break;
    }
    if (h.fourcc == fmt::kSeed) ++s.seeds;
    if (h.fourcc == fmt::kEnd && h.raw_len < 4096) {
      comp.resize(h.comp_len);
      f.read(reinterpret_cast<char*>(comp.data()), std::streamsize(comp.size()));
      if (size_t(f.gcount()) == comp.size() && fmt::decode_chunk_payload(h, comp.data(), &raw) &&
          fmt::decode_end(raw.data(), raw.size(), &s.end)) {
        s.has_end = true;
      }
    }
    off += fmt::kChunkHead + h.comp_len;
  }
  return s;
}

std::string two(unsigned v) {
  char b[8];
  std::snprintf(b, sizeof b, "%02u", v % 100);
  return b;
}

}  // namespace

const char* to_string(ReplayCompat c) {
  switch (c) {
    case ReplayCompat::Ok: return "ok";
    case ReplayCompat::OtherVersion: return "other_version";
    case ReplayCompat::OtherBios: return "other_bios";
    case ReplayCompat::Damaged: return "damaged";
  }
  return "damaged";
}

// ── names and times ──

std::string slug(const std::string& room_name) {
  std::string out;
  bool dash = false;
  for (char32_t c : app::utf8::decode(room_name)) {
    char a = 0;
    switch (c) {
      case U'ç': case U'Ç': a = 'c'; break;
      case U'ğ': case U'Ğ': a = 'g'; break;
      case U'ı': case U'İ': case U'î': case U'Î': a = 'i'; break;
      case U'ö': case U'Ö': a = 'o'; break;
      case U'ş': case U'Ş': a = 's'; break;
      case U'ü': case U'Ü': case U'û': case U'Û': a = 'u'; break;
      case U'â': case U'Â': a = 'a'; break;
      default:
        if (c >= U'A' && c <= U'Z') a = char(c - U'A' + 'a');
        else if ((c >= U'a' && c <= U'z') || (c >= U'0' && c <= U'9')) a = char(c);
        break;
    }
    if (a == 0) {
      dash = !out.empty();
      continue;
    }
    if (dash) out.push_back('-');
    dash = false;
    out.push_back(a);
    if (out.size() >= 40) break;
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out.empty() ? std::string("mac") : out;
}

int local_tz_offset(int64_t unix) {
  unix = clamp_unix(unix);   // [SEC-4] as_utc - unix below
  const std::time_t t = std::time_t(unix);
  std::tm lt{};
#if defined(_WIN32)
  if (localtime_s(&lt, &t) != 0) return 0;
#else
  if (localtime_r(&t, &lt) == nullptr) return 0;
#endif
  const int64_t as_utc = days_from_civil(int64_t(lt.tm_year) + 1900, unsigned(lt.tm_mon + 1), unsigned(lt.tm_mday)) * 86400 +
                         lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
  return int(as_utc - unix);
}

std::string file_name_for(int64_t unix, const std::string& room_name, int tz_offset_s) {
  const Civil c = civil_from_unix(clamp_unix(unix) + tz_offset_s);   // [SEC-4] no signed overflow in the sum
  char b[32];
  std::snprintf(b, sizeof b, "%04lld%02u%02u-%02u%02u%02u_", static_cast<long long>(c.y), c.m, c.d, c.hh, c.mm, c.ss);
  return std::string(b) + slug(room_name) + kExt;
}

std::string when_text(int64_t unix, Lang lang, int tz_offset_s) {
  static const char* const kTr[12] = {"Oca", "Şub", "Mar", "Nis", "May", "Haz", "Tem", "Ağu", "Eyl", "Eki", "Kas", "Ara"};
  static const char* const kEn[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const Civil c = civil_from_unix(clamp_unix(unix) + tz_offset_s);   // [SEC-4] no signed overflow in the sum
  const char* mon = (lang == Lang::En ? kEn : kTr)[(c.m + 11) % 12];
  return std::to_string(c.d) + " " + mon + " " + two(c.hh) + ":" + two(c.mm);
}

std::string when_text(int64_t unix, Lang lang) { return when_text(unix, lang, local_tz_offset(unix)); }

std::string duration_text(uint32_t duration_ms) {
  const uint32_t s = (duration_ms + 500) / 1000;
  const uint32_t h = s / 3600, m = (s / 60) % 60, sec = s % 60;
  if (h > 0) return std::to_string(h) + ":" + two(m) + ":" + two(sec);
  return std::to_string(m) + ":" + two(sec);
}

// ── store ──

ReplayStore::ReplayStore(std::string data_root, std::string static_id, std::string class_id)
    : root_(std::move(data_root)), static_id_(std::move(static_id)), class_id_(std::move(class_id)) {}

void ReplayStore::set_identity(std::string static_id, std::string class_id) {
  static_id_ = std::move(static_id);
  class_id_ = std::move(class_id);
}

void ReplayStore::set_sim_identity(std::string sim_static, std::string sim_class) {
  sim_static_ = std::move(sim_static);
  sim_class_ = std::move(sim_class);
}

std::string ReplayStore::dir() const { return (fs::u8path(root_) / "replays").u8string(); }
std::string ReplayStore::kept_dir() const { return (fs::u8path(root_) / "replays" / "kept").u8string(); }

bool ReplayStore::ensure_dirs(std::string* error) const {
  std::error_code ec;
  fs::create_directories(fs::u8path(kept_dir()), ec);
  if (ec && error) *error = ec.message();
  return !ec;
}

std::string ReplayStore::new_path(int64_t created_unix, const std::string& room_name) const {
  return unique_in(fs::u8path(dir()), file_name_for(created_unix, room_name, local_tz_offset(created_unix)));
}

void ReplayStore::set_active(const std::string& path) { active_.insert(path); }

void ReplayStore::release(const std::string& path) {
  active_.erase(path);
  if (pending_pin_.erase(path) != 0) pin(path);
}

// [E-FREEBIOS] ruling 283: every build runs the built-in FreeBIOS, so a class that differs under the same static is another
// build (engine class, renderer, pins), never another BIOS: "Uyumsuz sürüm" (OtherBios is no longer produced). A 3.5
// recording (3.5's sim static, the owner's BIOS) is another version too.
ReplayCompat ReplayStore::compat_for(const ReplayHeader& h) const {
  if (h.format > kFormatVersion) return ReplayCompat::OtherVersion;
  if (!h.sim_static.empty() && !sim_static_.empty()) {   // [REPLAY-SIMID] the simulation identity decides
    if (h.sim_static != sim_static_) {
      if (h.room_kind != "single" && !h.sim_class.empty())   // [3.7 P-ANALIZ] a released build's room recording that plays here too
        for (const auto& o : sim_older_)
          if (h.sim_static == o.first && h.sim_class == o.second) return ReplayCompat::Ok;
      return ReplayCompat::OtherVersion;
    }
    if (h.sim_class.empty() || h.sim_class != sim_class_) return ReplayCompat::OtherVersion;
    return ReplayCompat::Ok;
  }
  if (h.static_id.empty() || h.static_id != static_id_) return ReplayCompat::OtherVersion;
  if (h.class_id.empty() || h.class_id != class_id_) return ReplayCompat::OtherVersion;
  return ReplayCompat::Ok;
}

ReplayInfo ReplayStore::info(const std::string& path) const {
  ReplayInfo r;
  const fs::path p = fs::u8path(path);
  r.path = path;
  r.file_name = p.filename().u8string();
  r.size_bytes = file_size_or0(p);
  r.pinned = p.parent_path().filename() == "kept" || pending_pin_.count(path) != 0;
  const Scan s = scan_file(p, r.size_bytes);
  r.foreign = s.foreign;
  r.partial = !s.has_end || s.cut;
  r.seeds = s.seeds;
  if (s.future) {
    r.compat = ReplayCompat::OtherVersion;
    return r;
  }
  if (!s.header_ok) {
    r.compat = ReplayCompat::Damaged;
    return r;
  }
  const ReplayHeader& h = s.header;
  r.created_unix = h.created_unix;
  r.room_name = h.room_name;
  r.room_kind = h.room_kind;
  r.players = h.players;
  r.local_slots = h.local_slots;
  r.app_version = h.app_version;
  r.input_delay_L = h.input_delay_L;
  if (s.has_end) {
    r.duration_ms = s.end.duration_ms;
    r.ticks = s.end.ticks;
    r.rounds = s.end.rounds;
    r.clean = s.end.clean;
  }
  r.compat = s.seeds == 0 ? ReplayCompat::Damaged : compat_for(h);
  return r;
}

std::vector<ReplayInfo> ReplayStore::list() {
  std::vector<ReplayInfo> out;
  std::error_code ec;
  for (const fs::path& d : {fs::u8path(dir()), fs::u8path(kept_dir())}) {
    if (!fs::is_directory(d, ec)) continue;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(d, ec), e; !ec && it != e; it.increment(ec)) {
      if (it->is_regular_file(ec)) files.push_back(it->path());
    }
    for (fs::path f : files) {
      // [v3 win] F3-3 (docs/V3_T2.md section 17): a name that is not valid UTF-16 (an unpaired surrogate; NTFS allows it)
      // has no UTF-8 form, and MinGW's u8string() throws: the whole Tekrarlar list (and the app with it) ended. Such a
      // file is never a replay this app wrote; it is skipped like any other foreign file.
      std::string s;
      try {
        s = f.u8string();
      } catch (const fs::filesystem_error&) {
        continue;
      }
      if (ends_with(s, kPart)) {
        const std::string final_path = s.substr(0, s.size() - 5);
        if (active_.count(final_path) != 0) continue;   // being recorded
        // a crash left it: keep what it has under its final name (partial)
        const std::string to = fs::exists(fs::u8path(final_path), ec) ? unique_in(d, fs::u8path(final_path).filename().u8string())
                                                                      : final_path;
        fs::rename(f, fs::u8path(to), ec);
        if (ec) continue;
        s = to;
      } else if (!ends_with(s, kExt)) {
        continue;
      }
      out.push_back(info(s));
    }
  }
  std::sort(out.begin(), out.end(), [](const ReplayInfo& a, const ReplayInfo& b) {
    return a.created_unix != b.created_unix ? a.created_unix > b.created_unix : a.file_name > b.file_name;
  });
  return out;
}

bool ReplayStore::pin(const std::string& path, std::string* error) {
  if (active_.count(path) != 0) {
    pending_pin_.insert(path);
    return true;
  }
  const fs::path p = fs::u8path(path);
  std::error_code ec;
  if (!fs::exists(p, ec)) {
    if (error) *error = "not found";
    return false;
  }
  if (p.parent_path().filename() == "kept") return true;
  fs::create_directories(fs::u8path(kept_dir()), ec);
  const std::string to = unique_in(fs::u8path(kept_dir()), p.filename().u8string());
  fs::rename(p, fs::u8path(to), ec);
  if (ec && error) *error = ec.message();
  return !ec;
}

bool ReplayStore::unpin(const std::string& path, std::string* error) {
  if (pending_pin_.erase(path) != 0) return true;
  const fs::path p = fs::u8path(path);
  std::error_code ec;
  if (p.parent_path().filename() != "kept") return true;
  if (active_.count(path) != 0) {
    if (error) *error = "in use";
    return false;
  }
  const std::string to = unique_in(fs::u8path(dir()), p.filename().u8string());
  fs::rename(p, fs::u8path(to), ec);
  if (ec && error) *error = ec.message();
  return !ec;
}

bool ReplayStore::remove(const std::string& path, std::string* error) {
  if (active_.count(path) != 0) {
    if (error) *error = "in use";
    return false;
  }
  pending_pin_.erase(path);
  std::error_code ec;
  const bool ok = fs::remove(fs::u8path(path), ec);
  if (!ok && error) *error = ec ? ec.message() : "not found";
  return ok;
}

Retention resolve_retention(bool is_switch, int keep_override, int cap_mb_override) {
  Retention r = is_switch ? kSwitchRetention : kDesktopRetention;
  if (keep_override >= 1 && keep_override <= kMaxKeepMatches) r.keep_matches = keep_override;
  if (cap_mb_override >= 50 && uint64_t(cap_mb_override) <= kMaxCapMb) r.cap_mb = uint64_t(cap_mb_override);
  return r;
}

int ReplayStore::prune(int keep_auto, uint64_t cap_mb, std::vector<std::string>* deleted_paths) {
  std::vector<ReplayInfo> autos;
  uint64_t in_use = 0;   // files being recorded or played: they take disk, so they count toward the cap, but stay
  for (ReplayInfo& r : list()) {
    if (active_.count(r.path) != 0) {
      in_use += r.size_bytes;
    } else if (!r.pinned && !r.foreign) {
      autos.push_back(std::move(r));
    }
  }
  // [REPLAY-IDX] (22 Nov 2026: never delete a damaged one by itself, ask first) REPLAY-FMT's RK-3
  // deletion of a Damaged automatic replay is gone: a damaged one stays in the list (the board asks "Silinsin mi?" when it
  // is chosen) and is an ordinary automatic one for the count and size rules below, as before 3.5.
  int deleted = 0;
  {
    std::error_code ec;
    for (const std::string& a : active_) {   // a recording is a .part that list() hides
      const fs::path part = fs::u8path(a + ".part");
      if (fs::is_regular_file(part, ec)) in_use += file_size_or0(part);
    }
  }
  // list() is newest first
  uint64_t total = in_use;
  std::vector<ReplayInfo> kept;
  for (size_t i = 0; i < autos.size(); ++i) {
    if (int(i) >= std::max(0, keep_auto)) {
      if (remove(autos[i].path)) {
        ++deleted;
        if (deleted_paths) deleted_paths->push_back(autos[i].path);
        continue;
      }
    }
    total += autos[i].size_bytes;
    kept.push_back(autos[i]);
  }
  const uint64_t cap = cap_mb * 1000 * 1000;
  while (total > cap && kept.size() > 1) {
    const ReplayInfo& oldest = kept.back();
    if (remove(oldest.path)) {
      ++deleted;
      if (deleted_paths) deleted_paths->push_back(oldest.path);
    }
    total -= std::min(total, oldest.size_bytes);
    kept.pop_back();
  }
  return deleted;
}

bool ReplayStore::can_record(uint64_t free_bytes, UiText* reason) {
  if (free_bytes >= kMinFreeBytes) return true;
  if (reason) {
    *reason = UiText("Diskte yer az: oyunu kaydetmek için en az 50 MB boş yer gerekli.",
                     "Low disk space: recording a game needs at least 50 MB free.");
  }
  return false;
}

uint64_t ReplayStore::free_bytes() const {
  std::error_code ec;
  fs::path p = fs::u8path(dir());
  if (!fs::exists(p, ec)) p = fs::u8path(root_);
  const fs::space_info si = fs::space(p, ec);
  return ec ? 0 : uint64_t(si.available);
}

}  // namespace blt2::replay
