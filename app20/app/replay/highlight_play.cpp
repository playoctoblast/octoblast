// app20/app/replay/highlight_play.cpp -- see highlight_play.h ([3.6 G-ONE-CIKAN-2]).
#include "app/replay/highlight_play.h"

#include <chrono>
#include <cstdio>

#include "app/replay/replay_io.h"

namespace blt2::replay::hl {

namespace {
double ms_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
}  // namespace

// [3.7 P-ANALIZ] the whole file's primitives (the analysis played it from its first set to its end); the rounds it saw when the file
// gave none (a server replay without its .b5p)
void Playback::set_analysed(const AnalysisResult& a) {
  // [3.7 P-CILA4] (H-441 REV-3) and when the file misses some: a round without its point must not number the later ones one lower
  if (list_.round_starts() < a.round_starts.size()) list_.set_round_starts(a.round_starts);
  std::vector<PrimEv> v;
  v.reserve(a.prims.size());
  for (const HlPrim& s : a.prims) v.push_back(from_stored(s));
  list_.set_stored(std::move(v));
  analysed_ = true;
  end_ = a.end;
}

void Playback::open_device(const ReaderSource& src, const AnalysisResult* analysed) {
  close();
  if (src.header().room_kind == "single") return;   // a single-player file has no card to read (no list)
  const auto t0 = std::chrono::steady_clock::now();
  on_ = true;
  std::vector<Key> rs;
  for (const session::ReplayMark& m : src.marks())
    if (m.kind == session::ReplayMarkKind::RoundStart) rs.push_back(Key{m.ds_epoch, m.n});
  list_.set_round_starts(std::move(rs));
  list_.set_talk(src.talk());
  if (analysed) {
    set_analysed(*analysed);
  } else if (src.highlights_complete()) {
    std::vector<PrimEv> v;
    v.reserve(src.highlights().size());
    for (const HlPrim& s : src.highlights()) v.push_back(from_stored(s));
    list_.set_stored(std::move(v));
  }
  refresh(0);
  build_ms_ = ms_since(t0);
}

int Playback::round_at(uint32_t n, uint32_t slack) const {
  int r = 0;
  for (const Key& k : list_.round_keys()) {
    if (k.n > n + slack) break;
    ++r;
  }
  return r;
}

void Playback::know_rounds(const app::srep::Points& pts) {
  if (!on_ || analysed_) return;
  const std::vector<Key> old = list_.round_keys();
  std::vector<Key> rs;
  for (const app::srep::PointEntry& e : pts.entries) rs.push_back(Key{pts.ds_epoch, e.n});
  for (size_t i = rs.size(); i < old.size(); ++i) rs.push_back(old[i]);
  list_.set_round_starts(std::move(rs), true);
}

bool Playback::round_start(int round, Key* k) const {
  const std::vector<Key>& v = list_.round_keys();
  if (round < 1 || size_t(round) > v.size()) return false;
  *k = v[size_t(round) - 1];
  return true;
}

void Playback::open_server(const app::srep::Points* pts, const app::srep::Talk* talk, const AnalysisResult* analysed, bool more) {
  close();
  const auto t0 = std::chrono::steady_clock::now();
  on_ = true;
  server_ = true;
  if (pts && !pts->entries.empty()) {   // point i = the start of round i + 1 (G-SUNUCU-NOKTA)
    std::vector<Key> rs;
    for (const app::srep::PointEntry& e : pts->entries) rs.push_back(Key{pts->ds_epoch, e.n});
    list_.set_round_starts(std::move(rs), more);
  }
  if (talk && !talk->entries.empty()) {
    std::vector<TalkMark> v;
    v.reserve(talk->entries.size());
    for (const auto& e : talk->entries) v.push_back(TalkMark{talk->ds_epoch, e.first, e.second});
    list_.set_talk(std::move(v));
  }
  if (analysed) set_analysed(*analysed);
  refresh(0);
  build_ms_ = ms_since(t0);
}

void Playback::close() {
  *this = Playback{};
}

void Playback::feed(const UiKarne& k, const session::ReplayProgress& p, uint32_t loads_extra, double now_s) {
  if (!on_) return;
  if (p.key_valid) {
    cur_valid_ = true;
    cur_ = Key{p.key_e, p.key_n};
    // a card of no game (game 0: nothing tracked yet, or a host that did not read it this frame) is never fed: the detector
    // would take the next real card's counts as new
    if (!list_.complete() && p.started && k.game != 0) list_.feed(k, cur_, p.loads + loads_extra, p.round);
  }
  refresh(now_s);
}

void Playback::refresh(double now_s) {
  const std::vector<Row>& r = list_.rows(now_s);
  if (list_.version() == version_ && refreshes_ > 0) return;
  version_ = list_.version();
  ++refreshes_;
  rows_ = r;
  ui_.clear();
  ui_.reserve(rows_.size());
  for (const Row& x : rows_) {
    UiHighlight h;
    h.round = x.round;
    h.at_s = x.at_s;
    for (Kind kd : x.kinds) h.kinds.push_back(uint8_t(kd));
    for (int n : x.counts) h.counts.push_back(uint16_t(n < 0 ? 0 : n > 0xFFFF ? 0xFFFF : n));   // [3.7 P-ANLAR]
    h.seats = x.seats;
    h.talk = x.talk;
    h.star = x.star;         // [3.7 P-ANALIZ]
    h.talkers = x.talkers;
    ui_.push_back(std::move(h));
  }
}

void Playback::fill(UiReplayPlayer& pl) const {
  if (!on_) return;
  pl.highlights = ui_;
  pl.hl_state = list_.complete() ? 2 : 1;
  pl.hl_current = -1;
  if (cur_valid_) {
    for (size_t i = 0; i < rows_.size(); ++i)
      if (!key_less(cur_, rows_[i].start) && !key_less(rows_[i].end, cur_)) {
        pl.hl_current = int(i);
        break;
      }
  }
}

bool Playback::row_start(int i, Key* start, int* round) const {
  if (!on_ || i < 0 || size_t(i) >= rows_.size()) return false;
  if (start) *start = rows_[size_t(i)].start;
  if (round) *round = rows_[size_t(i)].round;
  return true;
}

std::string Playback::facts_json() const {
  size_t stars = 0;   // [3.7 P-ANALIZ]
  for (const Row& r : rows_) stars += r.star ? 1u : 0u;
  char b[384];
  std::snprintf(b, sizeof b,
                "{\"source\":\"%s\",\"analysed\":%s,\"stars\":%zu,\"complete\":%s,\"rows\":%zu,\"prims\":%zu,\"talk\":%zu,\"rounds\":%zu,\"fed\":%llu,\"segments\":%llu,"
                "\"skipped\":%llu,\"build_ms\":%.3f}",
                server_ ? "server" : "device", analysed_ ? "true" : "false", stars, list_.complete() ? "true" : "false", rows_.size(), list_.prims(), list_.talk_marks(),
                list_.round_starts(), (unsigned long long)list_.fed(), (unsigned long long)list_.segments(),
                (unsigned long long)list_.skipped(), build_ms_);
  return b;
}

std::string Playback::rows_json() const {
  std::string o = "{\"list\":" + facts_json() + ",\"current\":";
  o += cur_valid_ ? "[" + std::to_string(cur_.epoch) + "," + std::to_string(cur_.n) + "]" : std::string("null");
  o += ",\"rows\":[";
  for (size_t i = 0; i < rows_.size(); ++i) {
    const Row& r = rows_[i];
    char b[240];
    std::snprintf(b, sizeof b,
                  "%s{\"start\":[%u,%u],\"end\":[%u,%u],\"round\":%d,\"at_s\":%u,\"seats\":%u,\"talk\":%s,\"star\":%s,\"talkers\":%u,"
                  "\"score\":%.3f,\"kinds\":[",
                  i ? "," : "", r.start.epoch, r.start.n, r.end.epoch, r.end.n, r.round, r.at_s, unsigned(r.seats), r.talk ? "true" : "false",
                  r.star ? "true" : "false", unsigned(r.talkers), r.score);
    o += b;
    for (size_t k = 0; k < r.kinds.size(); ++k) o += std::string(k ? "," : "") + "\"" + kind_name(r.kinds[k]) + "\"";
    o += "],\"counts\":[";   // [3.7 P-ANLAR]
    for (size_t k = 0; k < r.counts.size(); ++k) o += (k ? "," : "") + std::to_string(r.counts[k]);
    o += "]}";
  }
  return o + "]}";
}

}  // namespace blt2::replay::hl
