// app20/app/replay/moments.cpp -- see moments.h ([3.7 P-VIDEO1]).
#include "app/replay/moments.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numeric>
#include <sstream>

namespace blt2::replay::moments {

namespace fs = std::filesystem;

// ── marks ──────────────────────────────────────────────────────────────────────────────────────────────────────────

bool same_moment(const Span& a, const Span& b, bool any_epoch) {
  if (!span_ok(a) || !span_ok(b) || (!any_epoch && a.start.epoch != b.start.epoch)) return false;
  const uint32_t lo = std::max(a.start.n, b.start.n), hi = std::min(a.end.n, b.end.n);
  if (hi <= lo) return false;
  return uint64_t(hi - lo) * 2 >= std::min(a.end.n - a.start.n, b.end.n - b.start.n);
}

std::vector<bool> resolve(const std::vector<Span>& marks, const std::vector<Span>& rows, bool any_epoch, std::vector<Span>* kept) {
  std::vector<bool> on(rows.size(), false);
  for (const Span& m : marks) {
    size_t best = rows.size();
    uint32_t most = 0;
    for (size_t i = 0; i < rows.size(); ++i) {   // the row it shares the most with
      if (!same_moment(m, rows[i], any_epoch)) continue;
      const uint32_t share = std::min(m.end.n, rows[i].end.n) - std::max(m.start.n, rows[i].start.n);
      if (share > most) most = share, best = i;
    }
    if (best < rows.size()) on[best] = true;
  }
  if (kept) {
    kept->clear();
    for (size_t i = 0; i < rows.size(); ++i)
      if (on[i]) kept->push_back(rows[i]);
  }
  return on;
}

std::string marks_encode(const Marks& m) {
  std::string s = "octoblast-marks " + std::to_string(kMarksVersion) + "\nsize " + std::to_string(m.replay_size) + "\n";
  for (const Span& x : m.spans)
    s += "mark " + std::to_string(x.start.epoch) + " " + std::to_string(x.start.n) + " " + std::to_string(x.end.n) + "\n";
  return s + "end " + std::to_string(m.spans.size()) + "\n";
}

namespace {
// exactly "<word> <n numbers>" (decimal, uint64), nothing after
bool numbers(const std::string& line, const char* word, size_t n, uint64_t* v) {
  std::istringstream is(line);
  std::string w;
  if (!(is >> w) || w != word) return false;
  for (size_t i = 0; i < n; ++i) {
    std::string t;
    if (!(is >> t) || t.size() > 19 || t.find_first_not_of("0123456789") != std::string::npos) return false;
    v[i] = std::stoull(t);
  }
  return !(is >> w);
}
bool hex64(const std::string& s) { return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos; }
bool read_marks(const fs::path& p, Marks* m) {
  std::error_code ec;
  const auto n = fs::file_size(p, ec);
  if (ec || n == 0 || n > 16384) return false;   // kMarksMax lines of at most 43 bytes
  std::ifstream f(p, std::ios::binary);
  const std::string b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return marks_decode(b, m);
}
}  // namespace

bool marks_decode(const std::string& text, Marks* m) {
  *m = Marks{};
  std::istringstream is(text);
  std::string line;
  uint64_t v[3];
  if (text.empty() || text.back() != '\n') return false;
  if (!std::getline(is, line) || !numbers(line, "octoblast-marks", 1, v) || v[0] != uint64_t(kMarksVersion)) return false;
  if (!std::getline(is, line) || !numbers(line, "size", 1, v)) return false;
  Marks r;
  r.replay_size = v[0];
  while (std::getline(is, line)) {
    if (numbers(line, "end", 1, v)) {
      if (v[0] != r.spans.size() || std::getline(is, line)) return false;
      *m = std::move(r);
      return true;
    }
    if (!numbers(line, "mark", 3, v) || v[0] > 0xFFFFFFFFu || v[1] > 0xFFFFFFFFu || v[2] > 0xFFFFFFFFu || v[1] >= v[2] || r.spans.size() >= kMarksMax)
      return false;
    r.spans.push_back(Span{Key{uint32_t(v[0]), uint32_t(v[1])}, Key{uint32_t(v[0]), uint32_t(v[2])}});
  }
  return false;   // cut before its "end"
}

std::string marks_path(const std::string& dir, const std::string& content) {
  if (dir.empty() || !hex64(content)) return {};
  return (fs::u8path(dir) / (content + ".txt")).u8string();
}

bool marks_save(const std::string& dir, const std::string& content, const Marks& m, std::string* why) {
  const std::string path = marks_path(dir, content);
  if (path.empty()) {
    if (why) *why = "bad content id";
    return false;
  }
  if (m.spans.empty()) {
    marks_drop(dir, content);
    return true;
  }
  Marks x = m;
  if (x.spans.size() > kMarksMax) x.spans.resize(kMarksMax);
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  const fs::path tmp = fs::u8path(path + ".tmp");
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << marks_encode(x);
    f.flush();
    if (!f) {
      if (why) *why = "cannot write";
      f.close();
      fs::remove(tmp, ec);
      return false;
    }
  }
  fs::rename(tmp, fs::u8path(path), ec);
  if (ec) {
    if (why) *why = "cannot rename: " + ec.message();
    std::error_code e2;
    fs::remove(tmp, e2);
    return false;
  }
  return true;
}

bool marks_load(const std::string& dir, const std::string& content, uint64_t replay_size, Marks* m) {
  *m = Marks{};
  const std::string path = marks_path(dir, content);
  std::error_code ec;
  if (path.empty() || !fs::exists(fs::u8path(path), ec)) return false;
  if (read_marks(fs::u8path(path), m) && m->replay_size == replay_size) return true;
  *m = Marks{};
  fs::remove(fs::u8path(path), ec);   // damaged, of another version or size: no marks
  return false;
}

bool marks_drop(const std::string& dir, const std::string& content) {
  const std::string path = marks_path(dir, content);
  std::error_code ec;
  return !path.empty() && fs::remove(fs::u8path(path), ec) && !ec;
}

int marks_prune(const std::string& dir, const std::vector<uint64_t>& replay_sizes) {
  std::error_code ec;
  if (dir.empty() || !fs::exists(fs::u8path(dir), ec)) return 0;
  std::vector<fs::path> gone;
  for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path p = it->path();
    const std::string name = p.filename().u8string();
    const bool tmp = name.size() == 72 && name.compare(64, 8, ".txt.tmp") == 0 && hex64(name.substr(0, 64));
    const bool ours = name.size() == 68 && name.compare(64, 4, ".txt") == 0 && hex64(name.substr(0, 64));
    if (!tmp && !ours) continue;   // never a file this store did not write
    Marks m;
    if (tmp || !read_marks(p, &m) || std::find(replay_sizes.begin(), replay_sizes.end(), m.replay_size) == replay_sizes.end()) gone.push_back(p);
  }
  int n = 0;
  for (const fs::path& p : gone) {
    std::error_code e2;
    if (fs::remove(p, e2) && !e2) ++n;
  }
  return n;
}

// ── segments ───────────────────────────────────────────────────────────────────────────────────────────────────────

std::vector<Segment> segments(const std::vector<Span>& moments, const Key& end) {
  std::vector<size_t> order;
  for (size_t i = 0; i < moments.size(); ++i)
    if (span_ok(moments[i])) order.push_back(i);
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return hl::key_less(moments[a].start, moments[b].start); });
  std::vector<Segment> out;
  for (size_t i : order) {
    Span m = moments[i];
    if (end.n != 0 && end.epoch == m.end.epoch && m.end.n > end.n) m.end.n = end.n;   // the match ends inside the window's tail
    if (!span_ok(m)) continue;
    Segment* last = out.empty() ? nullptr : &out.back();
    if (last && last->to.epoch == m.start.epoch && m.start.n < uint64_t(last->to.n) + kJoinGap) {
      last->to.n = std::max(last->to.n, m.end.n);
      last->moments.push_back(i);
    } else {
      out.push_back(Segment{m.start, m.end, {i}});
    }
  }
  return out;
}

uint64_t total_sets(const std::vector<Segment>& s) {
  return std::accumulate(s.begin(), s.end(), uint64_t(0), [](uint64_t a, const Segment& x) { return a + x.sets(); });
}

uint32_t total_ms(const std::vector<Segment>& s, const std::vector<hl::ClockMark>& clock, bool any_epoch) {
  double pictures = 0;
  for (const Segment& x : s) pictures += hl::pictures_between(clock, x.from, x.to, any_epoch);
  return uint32_t(pictures * 1000.0 / hl::kSetsPerSecond + 0.5);
}

// ── captions ───────────────────────────────────────────────────────────────────────────────────────────────────────

Who who_of(const hl::Event& e) {
  const uint8_t victims = e.victims;
  const uint8_t actor = e.seat >= 0 && e.seat < kMaxPlayers ? uint8_t(1u << e.seat) : uint8_t(0);
  if (victims == 0) return Who{uint8_t(e.seats != 0 ? e.seats : actor), 0};
  uint8_t actors = uint8_t(e.seats & ~victims);
  if (actors == 0) actors = actor;   // everybody in it was hit too: name who did it
  return actors != 0 ? Who{actors, uint8_t(victims & ~actors)} : Who{victims, 0};
}

std::string who_text(const std::vector<Who>& who, const std::array<std::string, kMaxPlayers>& names) {
  const auto list = [&](uint8_t seats) {
    std::string s;
    for (int a = 0; a < kMaxPlayers; ++a) {
      if (!((seats >> a) & 1u)) continue;
      const std::string& n = names[size_t(a)];
      s += (s.empty() ? "" : ", ") + (n.empty() ? "P" + std::to_string(a + 1) : n);
    }
    return s;
  };
  std::vector<Who> say;
  uint8_t hit = 0;   // everybody named by an event that says who hit whom
  for (const Who& w : who)
    if (w.victims != 0) hit = uint8_t(hit | w.actors | w.victims);
  for (const Who& w : who) {
    if (w.actors == 0) continue;
    bool told = false;
    uint8_t named = hit;
    for (Who& x : say) {
      named = uint8_t(named | x.actors | x.victims);
      if (x.actors != w.actors) continue;
      if ((w.victims & ~x.victims) == 0) told = true;                                  // the same, or less
      else if ((x.victims & ~w.victims) == 0) x.victims = w.victims, told = true;      // the same, and more
      if (told) break;
    }
    if (!told && w.victims == 0 && (w.actors & ~named) == 0) told = true;
    if (!told) say.push_back(w);
  }
  std::string s;
  for (const Who& w : say) s += (s.empty() ? "" : " \xC2\xB7 ") + list(w.actors) + (w.victims != 0 ? " \xE2\x86\x92 " + list(w.victims) : "");
  return s;
}

std::string title_text(Lang lang, int round, const std::string& label) {
  if (round <= 0) return label;
  return (lang == Lang::Tr ? "Tur " : "Round ") + std::to_string(round) + " \xC2\xB7 " + label;
}

std::vector<CaptionTime> caption_times(const Segment& s, const std::vector<uint32_t>& starts) {
  std::vector<CaptionTime> out;
  const uint32_t len = s.sets();
  for (uint32_t n : starts) {
    uint32_t from = n > s.from.n ? n - s.from.n : 0;
    if (!out.empty()) {
      from = std::max(from, out.back().from + kCaptionMin);
      out.back().to = std::min(out.back().to, from);
    }
    from = std::min(from, len);
    out.push_back(CaptionTime{from, std::min(from + kCaptionSets, len)});
  }
  return out;
}

float caption_alpha(const CaptionTime& t, uint32_t frame) {
  if (frame < t.from || frame >= t.to) return 0.0f;
  const uint32_t in = frame - t.from + 1, left = t.to - frame;
  return std::min(1.0f, float(std::min(in, left)) / float(kCaptionFade));
}

std::string file_name(const std::string& replay_stem) {
  std::string s;
  for (char ch : replay_stem) {   // as clip_window.cpp file_name
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    s += ok ? ch : '-';
    if (s.size() >= 80) break;
  }
  return (s.empty() ? std::string("tekrar") : s) + "-secmeler.mp4";
}

// ── the job's gate ─────────────────────────────────────────────────────────────────────────────────────────────────

session::ReplayControls Reel::controls() {
  session::ReplayControls c;   // 1x, never paused (the job steps as fast as the machine runs)
  if (done()) {
    c.jump = count_;
    return c;
  }
  if (!asked_) {   // a session's first look is its start value: a jump is a CHANGE of the counter
    asked_ = true;
    c.jump = count_;
    return c;
  }
  if (!delivered_) {
    delivered_ = true;
    ++count_;
  }
  c.jump = count_;
  c.jump_e = s_[i_].from.epoch;
  c.jump_n = s_[i_].from.n;
  return c;
}

void Reel::after_step(const session::ReplayProgress& p, uint64_t encoded) {
  finished_ = false;
  if (done()) return;
  const Key k{p.key_e, p.key_n};
  if (!on_) {
    if (p.ended) {   // the file ends before this segment: it and the later ones have no frames
      ended_ = finished_ = true;
      i_ = s_.size();
    } else if (delivered_ && p.started && !p.seeking && p.key_valid && !before(k, s_[i_].from)) {
      on_ = true;
    }
    return;
  }
  const bool full = encoded >= uint64_t(s_[i_].sets()) * kFramesPerSet + kFrameMargin;
  if (!p.ended && !full && !(p.key_valid && !before(k, s_[i_].to))) return;
  on_ = false;
  finished_ = true;
  delivered_ = false;
  ++i_;
  if (p.ended && i_ < s_.size()) {
    ended_ = true;
    i_ = s_.size();
  } else if (p.ended) {
    ended_ = before(k, s_.back().to);
  }
}

void Reel::restarted() {
  asked_ = delivered_ = on_ = false;
  count_ = 0;
}

}  // namespace blt2::replay::moments
