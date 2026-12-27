// app20/app/replay/replay_io.cpp -- see replay_io.h ([v22-replay], docs/V22_REPLAY_WIRE.md).
#include "app/replay/replay_io.h"

#include "app/replay/replay_format.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace blt2::replay {

namespace fs = std::filesystem;

// ─────────────────────────────────────────── recording ───────────────────────────────────────────

RecorderSink::RecorderSink(std::string final_path, ReplayHeader header) : path_(std::move(final_path)), header_(std::move(header)) {}

RecorderSink::~RecorderSink() {
  if (started_ && !finished_) finish(false);
}

void RecorderSink::identity(const std::string& static_id, const std::string& class_id, const std::string& engine) {
  if (started_ || start_failed_) return;
  header_.static_id = static_id;
  header_.class_id = class_id;
  header_.engine = engine;
  std::string e;
  if (!rec_.start(path_, header_, &e)) {
    start_failed_ = true;
    error_ = e;
    return;
  }
  started_ = true;
}

// [REPLAY-SIMID] before identity(): the header (written at identity()) carries it (format_rev 3)
void RecorderSink::sim_identity(const std::string& sim_static, const std::string& sim_class) {
  if (started_ || start_failed_) return;
  header_.sim_static = sim_static;
  header_.sim_class = sim_class;
}

void RecorderSink::seed(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) {
  if (!started_) return;
  SeedPoint p;
  p.ds_epoch = at.ds_epoch;
  p.next_n = at.next_n;
  p.frame = at.frame;
  std::vector<SeedBlob> v;
  v.reserve(blobs.size() + 1);
  for (session::ReplayBlob& b : blobs) {
    SeedBlob s;
    s.tag = std::move(b.tag);
    s.bytes = std::move(b.bytes);   // moved: a 19 MiB state is never copied here
    v.push_back(std::move(s));
  }
  if (at.in_place)
    v.push_back(SeedBlob{fmt::kInPlaceTag, {uint8_t(at.in_place_from), uint8_t(at.in_place_from >> 8), uint8_t(at.in_place_from >> 16),
                                            uint8_t(at.in_place_from >> 24)}});   // [DURUM-TEKRAR] DC-4: playback loads it in place
  rec_.put_seed(p, std::move(v));
  ++seeds_;
}

// [DURUM-TEKRAR] a round point: moved to the recorder, which patches and writes it on its worker
void RecorderSink::point(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) {
  if (!started_ || seeds_ == 0) return;
  SeedPoint p;
  p.ds_epoch = at.ds_epoch;
  p.next_n = at.next_n;
  p.frame = at.frame;
  std::vector<SeedBlob> v;
  v.reserve(blobs.size());
  for (session::ReplayBlob& b : blobs) {
    SeedBlob s;
    s.tag = std::move(b.tag);
    s.bytes = std::move(b.bytes);
    v.push_back(std::move(s));
  }
  rec_.put_point(p, std::move(v));
}

void RecorderSink::seats(std::vector<SeatEntry> v) {
  std::lock_guard<std::mutex> l(seats_mu_);
  seats_pending_ = std::move(v);
  seats_dirty_.store(true);
}

void RecorderSink::flush_seats() {
  if (!seats_dirty_.load()) return;
  std::vector<SeatEntry> v;
  {
    std::lock_guard<std::mutex> l(seats_mu_);
    v = seats_pending_;
    seats_dirty_.store(false);
  }
  v = fmt::clean_seats(std::move(v));
  if (v.empty() || v == seats_written_) return;
  seats_written_ = v;
  rec_.put_seats(std::move(v));
}

void RecorderSink::set(const session::ReplaySet& s) {
  if (!started_) return;
  flush_seats();   // [REPLAY-FMT] before the set: the map was reported while the sets so far were consumed
  ReplayTick t;
  t.ds_epoch = s.ds_epoch;
  t.n = s.n;
  t.frame = s.frame;
  t.recv_bitmap = s.recv_bitmap;
  t.data_len = s.data_len;
  t.data = s.data;
  rec_.put_tick(t);
  last_key_.store((uint64_t(s.ds_epoch) << 32) | uint64_t(s.n), std::memory_order_relaxed);   // [G-ONE-CIKAN-2]
  have_tick_.store(true, std::memory_order_relaxed);
  flush_talk();   // [G-ONE-CIKAN] after the tick: the marker is keyed by the set it was heard before
  flush_hl();     // [G-ONE-CIKAN-2]
}

// [G-ONE-CIKAN-2] the live highlight detector (one caller thread: the app's, after every session step): the card's changes since
// the last read, keyed by the last set put; a restored scorecard (a new tracker serial) only sets the counts
void RecorderSink::karne(const UiKarne& k) {
  if (!started_ || finished_ || k.game == 0) return;   // no game tracked yet (or not read this frame): nothing to compare
  if (!have_tick_.load(std::memory_order_relaxed)) {
    live_.rebase(k);
    live_on_ = true;
    live_tracker_ = k.tracker;
    return;
  }
  const uint64_t lk = last_key_.load(std::memory_order_relaxed);
  const hl::Key at{uint32_t(lk >> 32), uint32_t(lk)};
  if (!live_on_ || (k.tracker != 0 && k.tracker != live_tracker_)) {
    live_.rebase(k);
    live_on_ = true;
    live_tracker_ = k.tracker;
    return;
  }
  const size_t before = live_.prims().size();
  live_.update(k, at);
  const std::vector<hl::PrimEv>& p = live_.prims();
  if (p.size() == before) return;
  std::lock_guard<std::mutex> l(hl_mu_);
  for (size_t i = before; i < p.size(); ++i) hl_pending_.push_back(hl::to_stored(p[i]));
  hl_dirty_.store(true, std::memory_order_relaxed);
}

void RecorderSink::flush_hl() {
  if (!hl_dirty_.load(std::memory_order_relaxed)) return;
  std::vector<HlPrim> v;
  {
    std::lock_guard<std::mutex> l(hl_mu_);
    v.swap(hl_pending_);
    hl_dirty_.store(false, std::memory_order_relaxed);
  }
  rec_.put_hl(v);
}

// [G-ONE-CIKAN] voice activity (any thread): lobby slots now; mapped to DS aids and written by the session's thread
void RecorderSink::talk(uint8_t slot_mask) { talk_slots_.store(slot_mask, std::memory_order_relaxed); }

void RecorderSink::flush_talk() {
  const uint8_t slots = talk_slots_.load(std::memory_order_relaxed);
  uint8_t aids = 0;
  for (const SeatEntry& e : seats_written_)   // a seat whose aid is not known yet (before the association) shows nothing
    if (e.slot < 8 && e.aid < 8 && (slots >> e.slot) & 1u) aids = uint8_t(aids | (1u << e.aid));
  rec_.put_talk(aids);
}

void RecorderSink::mark(const session::ReplayMark& m) {
  if (!started_) return;
  ReplayMark k;
  k.ds_epoch = m.ds_epoch;
  k.n = m.n;
  k.kind = MarkKind(uint8_t(m.kind));
  k.slot = m.slot;
  rec_.put_mark(k);
}

bool RecorderSink::finish(bool clean, std::string* error) {
  if (!started_ || finished_) {
    if (error) *error = started_ ? "finished" : (error_.empty() ? "not started" : error_);
    return false;
  }
  finished_ = true;
  flush_seats();   // [REPLAY-FMT] the session is gone: no other thread writes now
  flush_hl();      // [G-ONE-CIKAN-2] the last changes the app saw
  rec_.put_talk(0);   // [G-ONE-CIKAN] (Recorder::finish closes a talk still going on anyway)
  std::string e;
  const bool ok = rec_.finish(clean, &e);
  if (ok && seeds_ == 0) {
    // a session that never reached a match (left in the lobby, refused): nothing to play, nothing kept
    std::error_code ec;
    fs::remove(fs::u8path(path_), ec);
    if (error) *error = "no match was recorded";
    return false;
  }
  if (!ok) {
    error_ = e;
    if (error) *error = e;
  }
  return ok;
}

// ─────────────────────────────────────────── playback ───────────────────────────────────────────

bool ReaderSource::open(const std::string& path, std::string* error) {
  OpenError oe = OpenError::None;
  std::string detail;
  if (!reader_.open(path, &oe, &detail)) {
    if (error) *error = detail.empty() ? "cannot open " + path : detail;
    return false;
  }
  path_ = path;
  seeds_.clear();
  for (const SeedPoint& s : reader_.seeds()) {
    session::ReplaySeedPoint p;
    p.ds_epoch = s.ds_epoch;
    p.next_n = s.next_n;
    p.frame = s.frame;
    p.in_place = s.in_place;   // [DURUM-TEKRAR]
    p.in_place_from = s.in_place_from;
    seeds_.push_back(p);
  }
  point_refused_.assign(reader_.points().size(), false);   // [DURUM-TEKRAR]
  points_on_ = false;
  marks_.clear();
  for (const ReplayMark& m : reader_.marks()) {
    session::ReplayMark k;
    k.ds_epoch = m.ds_epoch;
    k.n = m.n;
    k.kind = session::ReplayMarkKind(uint8_t(m.kind));
    k.slot = m.slot;
    marks_.push_back(k);
  }
  if (seeds_.empty()) {
    if (error) *error = "no seed";
    return false;
  }
  ctl_ = session::ReplayControls{};
  prog_ = session::ReplayProgress{};
  error_.clear();
  return true;
}

// The tag of the per-install HMAC blob that V1 builds (dev and test only) added to every seed; ignored since ruling 59
constexpr const char* kLegacySealTag = "seal";

bool ReaderSource::load_seed(size_t k, std::vector<session::ReplayBlob>* blobs) {
  blobs->clear();
  std::vector<SeedBlob> v;
  if (k >= seeds_.size()) {
    error_ = "no seed " + std::to_string(k);
    return false;
  }
  if (!reader_.load_seed(k, &v)) {   // decompressed and CRC-checked
    error_ = "seed " + std::to_string(k) + " does not read";
    return false;
  }
  error_.clear();
  for (SeedBlob& b : v) {
    if (b.tag == kLegacySealTag) continue;
    session::ReplayBlob o;
    o.tag = std::move(b.tag);
    o.bytes = std::move(b.bytes);
    blobs->push_back(std::move(o));
  }
  reader_.seek_to_seed(k);   // false only when no tick follows the seed: it still loads, next() then ends the replay
  return true;
}

bool ReaderSource::next(session::ReplaySet* s) {
  ReplayTick t;
  if (!reader_.next(&t)) return false;
  s->ds_epoch = t.ds_epoch;
  s->n = t.n;
  s->frame = t.frame;
  s->recv_bitmap = t.recv_bitmap;
  s->data_len = t.data_len;
  s->data = std::move(t.data);
  last_frame_ = t.frame;
  return true;
}

int ReaderSource::rounds() const {
  if (const ReplayEnd* e = reader_.end()) return e->rounds;
  int r = 0;
  for (const session::ReplayMark& m : marks_) r += m.kind == session::ReplayMarkKind::RoundStart ? 1 : 0;
  return r;
}

// ─────────────────────────────────────────── [REPLAY-IDX] the round index ───────────────────────────────────────────

void ReaderSource::enable_index(std::shared_ptr<RoundIndex> idx, std::string content, IndexIdent ident, uint64_t replay_size) {
  if (content.size() != 64 || !idx) return;
  idx_ = std::move(idx);
  idx_content_ = std::move(content);
  idx_ident_ = std::move(ident);
  idx_replay_size_ = replay_size;
}

// [DURUM-TEKRAR] The file's round points ride on the index seam: the session asks index_load at a round_start mark and
// runs the same checks and load on a point as on an index entry. A file with points needs no device index for its marks
// (index_wants says no there); the index still serves marks without a point.
bool ReaderSource::index_begin(const std::string& engine) {
  points_on_ = !reader_.points().empty() && !input_stream();
  if (!idx_ || (engine != "interp" && engine != "jit")) {
    idx_.reset();
    return points_on_;
  }
  idx_ident_.engine = engine;
  return true;
}

bool ReaderSource::point_index(const session::ReplayMark& at, size_t* k) const {
  if (!points_on_ || at.kind != session::ReplayMarkKind::RoundStart) return false;
  const auto& pts = reader_.points();
  for (size_t i = 0; i < pts.size(); ++i)
    if (pts[i].ds_epoch == at.ds_epoch && pts[i].mark_n == at.n) {
      if (i < point_refused_.size() && point_refused_[i]) return false;
      *k = i;
      return true;
    }
  return false;
}

namespace {
IndexKey key_of(const std::string& content, const session::ReplayMark& m) {
  IndexKey k;
  k.content = content;
  k.ds_epoch = m.ds_epoch;
  k.n = m.n;
  return k;
}
}  // namespace

bool ReaderSource::index_wants(const session::ReplayMark& at) const {
  size_t k = 0;
  if (point_index(at, &k)) return false;   // [DURUM-TEKRAR] the file has this round's point
  return idx_ && at.kind == session::ReplayMarkKind::RoundStart && !idx_->has(key_of(idx_content_, at), idx_ident_);
}

void ReaderSource::index_store(const session::ReplayMark& at, int round, std::vector<session::ReplayBlob> blobs) {
  if (!idx_) return;
  std::vector<SeedBlob> v;
  v.reserve(blobs.size());
  for (session::ReplayBlob& b : blobs) {
    SeedBlob s;
    s.tag = std::move(b.tag);
    s.bytes = std::move(b.bytes);
    v.push_back(std::move(s));
  }
  IndexInfo info;
  info.round = round;
  info.replay_size = idx_replay_size_;
  const bool q = idx_->store(key_of(idx_content_, at), idx_ident_, info, std::move(v));
  std::lock_guard<std::mutex> l(idx_mu_);
  if (q) ++idx_cnt_.stores;
}

bool ReaderSource::index_load(const session::ReplayMark& at, std::vector<session::ReplayBlob>* blobs) {
  blobs->clear();
  size_t pk = 0;
  if (point_index(at, &pk)) {   // [DURUM-TEKRAR] the file's point first
    std::vector<SeedBlob> v;
    std::string why;
    const bool ok = reader_.load_point(pk, &v, &why);
    const Reader::PointLoad pl = reader_.last_point_load();
    std::lock_guard<std::mutex> l(idx_mu_);
    if (ok) {
      ++idx_cnt_.point_hits;
      idx_cnt_.point_patches_max = std::max(idx_cnt_.point_patches_max, pl.patches);
      idx_cnt_.point_ms_max = std::max(idx_cnt_.point_ms_max, pl.ms);
      idx_cnt_.point_ms_last = pl.ms;
      for (SeedBlob& b : v) {
        session::ReplayBlob o;
        o.tag = std::move(b.tag);
        o.bytes = std::move(b.bytes);
        blobs->push_back(std::move(o));
      }
      return true;
    }
    ++idx_cnt_.point_bad;
    idx_cnt_.point_last_bad = why;
    point_refused_[pk] = true;   // not offered again; the device index or the fast-forward takes over
  }
  if (!idx_) return false;
  std::vector<SeedBlob> v;
  std::string why;
  const bool ok = idx_->load(key_of(idx_content_, at), idx_ident_, &v, &why);
  std::lock_guard<std::mutex> l(idx_mu_);
  if (!ok) {
    if (why == "missing") ++idx_cnt_.misses;
    else {
      ++idx_cnt_.bad;
      idx_cnt_.last_bad = why;
    }
    return false;
  }
  ++idx_cnt_.hits;
  for (SeedBlob& b : v) {
    session::ReplayBlob o;
    o.tag = std::move(b.tag);
    o.bytes = std::move(b.bytes);
    blobs->push_back(std::move(o));
  }
  return true;
}

void ReaderSource::index_seek(const session::ReplayMark& at) {
  // the first tick after the mark; false only when none follows (next() then ends the replay)
  reader_.seek(at.ds_epoch, at.n + 1u);
}

void ReaderSource::index_drop(const session::ReplayMark& at) {
  size_t pk = 0;
  if (point_index(at, &pk)) {   // [DURUM-TEKRAR] the session refused the file's point: never offered again (the file stays)
    point_refused_[pk] = true;
    std::lock_guard<std::mutex> l(idx_mu_);
    ++idx_cnt_.point_bad;
    idx_cnt_.point_last_bad = "refused by the session";
    return;
  }
  if (!idx_) return;
  idx_->drop(key_of(idx_content_, at), idx_ident_.engine);
  std::lock_guard<std::mutex> l(idx_mu_);
  ++idx_cnt_.drops;
}

ReaderSource::IndexCounters ReaderSource::index_counters() const {
  std::lock_guard<std::mutex> l(idx_mu_);
  return idx_cnt_;
}

uint32_t ReaderSource::total_ms() const {
  if (const ReplayEnd* e = reader_.end()) return e->duration_ms;
  return 0;
}

}  // namespace blt2::replay
