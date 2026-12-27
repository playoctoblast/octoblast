// app20/app/replay/replay_share.cpp -- see replay_share.h ([3.7 P-YEREL], docs/v37/P-YEREL.md).
#include "app/replay/replay_share.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "app/json.h"
#include "app/replay/server_replays.h"

namespace blt2::app::rshare {

namespace fs = std::filesystem;
using json::Value;

static_assert(kUploadMax == srep::kFileMax + kPointsUpMax, "one upload: a stored file and its round points");

namespace {

bool int_in(const Value* v, int64_t lo, int64_t hi, int64_t* out) {
  if (!v || !v->is_int()) return false;
  const int64_t x = v->as_int();
  if (x < lo || x > hi) return false;
  *out = x;
  return true;
}

const Value* body_of(const Value& v, const char* variant) {
  if (!v.is_object() || v.members().size() != 1) return nullptr;
  const Value* b = v.find(variant);
  return b && b->is_object() ? b : nullptr;
}

const Value* parse_body(const std::string& raw, const char* variant, Value* holder, std::string* why) {
  if (raw.size() > 4096 || !json::parse(raw, *holder, why)) {
    *why = "unreadable";
    return nullptr;
  }
  const Value* b = body_of(*holder, variant);
  if (!b) *why = std::string("not a ") + variant;
  return b;
}

}  // namespace

bool up_valid(const std::string& up) { return srep::hex_valid(up, 32); }

bool read_head(const std::string& path, LanFile* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  std::error_code ec;
  const fs::path p = fs::u8path(path);
  const uint64_t size = fs::file_size(p, ec);
  if (ec || size < kMinFile || size > srep::kFileMax) {
    *why = "size";
    return false;
  }
  std::FILE* f = nullptr;
#if defined(_WIN32)
  f = _wfopen(p.wstring().c_str(), L"rb");
#else
  f = std::fopen(path.c_str(), "rb");
#endif
  if (!f) {
    *why = "open";
    return false;
  }
  char buf[kHeadMax + 1];
  const size_t n = std::fread(buf, 1, sizeof buf, f);
  std::fclose(f);
  if (n < 10 || (std::memcmp(buf, "BLT2SRP2 ", 9) != 0 && std::memcmp(buf, "BLT2SRP1 ", 9) != 0)) {
    *why = "magic";
    return false;
  }
  const char* nl = static_cast<const char*>(std::memchr(buf, '\n', n));
  if (!nl) {
    *why = "header";
    return false;
  }
  Value h;
  if (!json::parse(std::string(buf + 9, size_t(nl - (buf + 9))), h, nullptr) || !h.is_object()) {
    *why = "header json";
    return false;
  }
  const Value* id = h.find("match_id");
  const Value* ps = h.find("players");
  int64_t cu = 0, dur = 0;
  if (!id || !id->is_string() || !srep::id_valid(id->as_string()) || !int_in(h.find("created_unix"), 0, 4102444800ll, &cu) ||
      !int_in(h.find("duration_ms"), 0, 24ll * 3600 * 1000, &dur) || !ps || !ps->is_array() || ps->items().size() > 8) {
    *why = "header fields";
    return false;
  }
  LanFile x;
  x.path = path;
  x.id = id->as_string();
  x.created_unix = cu;
  x.duration_ms = uint64_t(dur);
  x.bytes = size;
  for (const Value& pl : ps->items()) {
    const Value* nm = pl.is_object() ? pl.find("name") : nullptr;
    if (nm && nm->is_string()) {
      const std::string c = srep::clean_name(nm->as_string());
      if (!c.empty()) x.names.push_back(c);
    }
  }
  *out = std::move(x);
  return true;
}

std::vector<LanFile> scan(const std::string& dir, int cap) {
  std::vector<LanFile> out;
  if (dir.empty()) return out;
  std::error_code ec;
  fs::directory_iterator it(fs::u8path(dir), ec), end;
  std::vector<std::pair<fs::file_time_type, std::string>> paths;
  for (; !ec && it != end; it.increment(ec)) {
    const fs::path& p = it->path();
    const std::string name = p.filename().u8string();
    if (name.size() != 68 || name.compare(64, 4, ".b5r") != 0 || !srep::id_valid(name.substr(0, 64))) continue;
    std::error_code e2;
    if (!it->is_regular_file(e2)) continue;
    paths.emplace_back(it->last_write_time(e2), p.u8string());
  }
  std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  for (const auto& pp : paths) {
    if (int(out.size()) >= cap) break;
    LanFile f;
    if (read_head(pp.second, &f, nullptr) && fs::u8path(pp.second).filename().u8string().compare(0, 64, f.id) == 0) out.push_back(std::move(f));
  }
  return out;
}

int match_local(const std::vector<LanFile>& files, int64_t created_unix, uint64_t duration_ms, const std::vector<std::string>& names,
                bool need_name) {
  if (created_unix <= 0) return -1;
  std::vector<std::string> mine;
  for (const std::string& n : names) mine.push_back(srep::clean_name(n));
  const auto common = [&](const LanFile& f) {
    for (const std::string& a : f.names)
      for (const std::string& b : mine)
        if (!a.empty() && a == b) return true;
    return false;
  };
  int best = -1;
  int64_t best_score = 0;
  const int64_t l0 = created_unix * 1000;
  for (size_t i = 0; i < files.size(); ++i) {
    const LanFile& f = files[i];
    if (need_name && !common(f)) continue;
    const int64_t f1 = f.created_unix * 1000, f0 = f1 - int64_t(f.duration_ms);
    int64_t score = 0;
    if (duration_ms > 0) {
      const int64_t l1 = l0 + int64_t(duration_ms);
      const int64_t ov = std::min(l1, f1) - std::max(l0, f0);
      const int64_t shorter = std::max<int64_t>(1, std::min<int64_t>(int64_t(duration_ms), int64_t(f.duration_ms)));
      if (ov * 2 < shorter) continue;
      score = ov;
    } else {   // a partial replay: the first file that ended after its start (within 2 hours)
      if (f1 < l0 || f1 - l0 > 2ll * 3600 * 1000) continue;
      score = 2ll * 3600 * 1000 - (f1 - l0);
    }
    if (best < 0 || score > best_score) {
      best = int(i);
      best_score = score;
    }
  }
  return best;
}

std::string begin_line(uint64_t total, const std::string& sha256, const std::string& src, const std::string& by, uint64_t points) {
  Value b = Value::object();
  b.set("total", int64_t(total));
  b.set("sha256", sha256);
  b.set("src", src);
  if (!by.empty()) b.set("by", srep::clean_name(by));
  if (points) b.set("points", int64_t(points));   // [3.7 Y-LANESIT] absent = the 3.7 P-YEREL line byte for byte
  Value v = Value::object();
  v.set("ReplayUpBegin", std::move(b));
  return json::dump(v);
}

std::string part_line(const std::string& up, uint64_t offset, const uint8_t* data, size_t n) {
  static const char* kHex = "0123456789abcdef";
  std::string hex;
  hex.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    hex.push_back(kHex[data[i] >> 4]);
    hex.push_back(kHex[data[i] & 15]);
  }
  Value b = Value::object();
  b.set("up", up);
  b.set("offset", int64_t(offset));
  b.set("data", std::move(hex));
  Value v = Value::object();
  v.set("ReplayUpPart", std::move(b));
  return json::dump(v);
}

std::vector<uint8_t> read_points_beside(const std::string& file_path, const std::string& id) {
  std::vector<uint8_t> b;
  if (!srep::id_valid(id)) return b;
  std::error_code ec;
  const fs::path p = fs::u8path(file_path).parent_path() / (id + ".b5p");   // named by the valid id only
  const uintmax_t n = fs::file_size(p, ec);
  if (ec || n < srep::kPointsHead + srep::kPointsTrailer || n > kPointsUpMax) return b;
  std::FILE* f = nullptr;
#ifdef _WIN32
  f = _wfopen(p.wstring().c_str(), L"rb");
#else
  f = std::fopen(p.string().c_str(), "rb");
#endif
  if (!f) return b;
  b.resize(size_t(n));
  const size_t got = std::fread(b.data(), 1, b.size(), f);
  std::fclose(f);
  srep::Points pts;
  std::string why;
  if (got != b.size() || !srep::parse_points(b, id, &pts, &why)) b.clear();
  return b;
}

Err error_class(const std::optional<std::string>& code) {
  if (!code) return Err::Off;   // a 3.6 server answers an unknown request without a code
  const std::string& c = *code;
  if (c == "REPLAY_UP_OFF") return Err::Off;
  if (c == "REPLAY_UP_BAD") return Err::Bad;
  if (c == "REPLAY_UP_TOO_BIG") return Err::TooBig;
  if (c == "REPLAY_UP_LIMIT") return Err::Limit;
  if (c == "REPLAY_UP_BUSY") return Err::Busy;
  if (c == "REPLAY_UP_INVALID") return Err::Invalid;
  return Err::Other;
}

const char* err_note(Err e) {
  switch (e) {
    case Err::None: return "none";
    case Err::Off: return "off";
    case Err::Bad: return "bad";
    case Err::TooBig: return "too_big";
    case Err::Limit: return "limit";
    case Err::Busy: return "busy";
    case Err::Invalid: return "invalid";
    case Err::Other: return "other";
  }
  return "other";
}

bool parse_ready(const std::string& raw, Ready* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  Value v;
  const Value* b = parse_body(raw, "ReplayUpReady", &v, why);
  if (!b) return false;
  const Value* up = b->find("up");
  int64_t pm = 0, mb = 0;
  if (!up || !up->is_string() || !up_valid(up->as_string()) || !int_in(b->find("part_max"), 1024, int64_t(kPartMax), &pm) ||
      !int_in(b->find("max_bytes"), int64_t(kMinFile), int64_t(kUploadMax), &mb)) {
    *why = "ReplayUpReady fields";
    return false;
  }
  out->up = up->as_string();
  out->part_max = uint32_t(pm);
  out->max_bytes = uint64_t(mb);
  return true;
}

bool parse_ack(const std::string& raw, const std::string& want_up, uint64_t* next, std::string* why) {
  std::string w;
  if (!why) why = &w;
  Value v;
  const Value* b = parse_body(raw, "ReplayUpAck", &v, why);
  if (!b) return false;
  const Value* up = b->find("up");
  int64_t n = 0;
  if (!up || !up->is_string() || up->as_string() != want_up || !int_in(b->find("next"), 0, int64_t(kUploadMax), &n)) {
    *why = "ReplayUpAck fields";
    return false;
  }
  *next = uint64_t(n);
  return true;
}

bool parse_done(const std::string& raw, const std::string& want_up, Done* out, std::string* why) {
  std::string w;
  if (!why) why = &w;
  Value v;
  const Value* b = parse_body(raw, "ReplayUpDone", &v, why);
  if (!b) return false;
  const Value* up = b->find("up");
  const Value* id = b->find("id");
  const Value* st = b->find("stored");
  if (!up || !up->is_string() || up->as_string() != want_up || !id || !id->is_string() || !srep::id_valid(id->as_string()) || !st || !st->is_bool()) {
    *why = "ReplayUpDone fields";
    return false;
  }
  out->id = id->as_string();
  out->stored = st->as_bool();
  const Value* pt = b->find("points");   // [3.7 Y-LANESIT] additive; anything but true = not kept
  out->points = pt && pt->is_bool() && pt->as_bool();
  return true;
}

}  // namespace blt2::app::rshare
