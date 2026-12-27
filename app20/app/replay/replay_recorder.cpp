// app20/app/replay/replay_recorder.cpp -- replay_seam.h Recorder: batches on the caller's (emulation) thread, a worker
// compresses and appends chunks to the .part file (task H). Owner: task H.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#include "app/replay/replay_format.h"
#include "app/replay/replay_seam.h"
#include "app/perf_line.h"   // [3.6 DURUM-CIHAZ] the replay_point line
#include "zstd.h"

namespace blt2::replay {

namespace fs = std::filesystem;

namespace {
constexpr uint64_t kMaxQueued = 256ull << 20;   // input waiting for the worker; above it recording stops (never blocks)
}

struct Recorder::Impl {
  // one unit of work for the worker; payloads are encoded there so the caller only moves vectors
  struct Job {
    uint32_t kind = 0;            // fmt::kTick / kSeed / kMark / kEnd / kPoint; 0 = stop
    uint32_t count = 0;           // TICK: records in `body`
    fmt::Bytes body;              // TICK records / END payload
    SeedPoint at;                 // SEED, RPNT (the mark = at.next_n - 1)
    std::vector<SeedBlob> blobs;  // SEED, RPNT
    ReplayMark mark;              // MARK
    SeatMap seats;                // SEAT [REPLAY-FMT]
    std::vector<TalkMark> talk;   // TALK [G-ONE-CIKAN]
    std::vector<HlPrim> hl;       // HLEV [G-ONE-CIKAN-2]
    uint64_t bytes = 0;           // what this job holds (queue accounting)
  };

  std::mutex mu;
  std::condition_variable cv;
  std::deque<Job> queue;
  std::thread worker;
  std::atomic<uint64_t> queued{0};
  std::atomic<uint64_t> written{0};
  std::atomic<bool> failed{false};
  std::string error;              // under mu

  std::ofstream out;
  std::string final_path, part_path;
  bool open = false;

  // [DURUM-TEKRAR] the round points' chain (worker thread only): the last seed's chunk (compressed, decoded again for every
  // kPointSeedEvery-th point), the previous point's raw state, the next point's ordinal in the seed's chain
  fmt::Bytes seed_chunk;          // head + payload of the last SEED chunk; empty = no seed yet
  uint32_t seed_e = 0, seed_n = 0;   // its key (ds_epoch, next_n - 1)
  fmt::Bytes prev_state;
  bool have_prev = false;
  uint32_t prev_e = 0, prev_n = 0;
  uint32_t chain_k = 0;
  mutable std::mutex pst_mu;
  PointStats pst;                 // under pst_mu

  // caller-thread state (no lock): the TICK batch and the END numbers
  fmt::TickEncoder enc;
  fmt::Bytes body;
  ReplayTick last;
  bool have_last = false;
  uint64_t ticks = 0;
  uint32_t first_frame = 0, last_frame = 0;
  uint16_t rounds = 0;
  // [G-ONE-CIKAN] the TALK entries not handed to the worker yet (they follow the TICK chunk they belong to) and the last mask
  std::vector<TalkMark> talk;
  uint8_t talk_mask = 0;
  uint64_t talk_count = 0;
  // [G-ONE-CIKAN-2] the HLEV entries not handed to the worker yet (they follow the TICK chunk they fall after)
  std::vector<HlPrim> hl;
  uint64_t hl_count = 0;
  bool have_hl_last = false;
  uint32_t hl_last_e = 0, hl_last_n = 0;

  void fail(const std::string& why) {
    {
      std::lock_guard<std::mutex> l(mu);
      if (error.empty()) error = why;
    }
    failed.store(true);
  }

  void push(Job j) {
    if (failed.load()) return;
    j.bytes = j.body.size();
    for (const SeedBlob& b : j.blobs) j.bytes += b.bytes.size();
    if (queued.load() + j.bytes > kMaxQueued) {
      fail("the disk is too slow: more than 256 MiB waiting");
      return;
    }
    queued.fetch_add(j.bytes);
    {
      std::lock_guard<std::mutex> l(mu);
      queue.push_back(std::move(j));
    }
    cv.notify_one();
  }

  void flush_ticks() {
    if (enc.count() != 0) {
      Job j;
      j.kind = fmt::kTick;
      j.count = enc.count();
      j.body.swap(body);
      enc.reset();
      body.reserve(j.body.capacity());
      push(std::move(j));
    }
    flush_talk();
    flush_hl();
  }

  // [G-ONE-CIKAN-2] the HLEV entries so far, after the ticks they fall after
  void flush_hl() {
    if (hl.empty()) return;
    Job j;
    j.kind = fmt::kHlev;
    j.hl.swap(hl);
    j.body.resize(j.hl.size() * 11u);   // queue accounting only
    push(std::move(j));
    hl.clear();
  }

  // [G-ONE-CIKAN] the TALK entries so far, after the ticks they are keyed by
  void flush_talk() {
    if (talk.empty()) return;
    Job j;
    j.kind = fmt::kTalk;
    j.talk.swap(talk);
    j.body.resize(j.talk.size() * 9u);   // queue accounting only (the payload is encoded on the worker)
    push(std::move(j));
    talk.clear();
  }

  void run() {
    ZSTD_CCtx* cctx = ZSTD_createCCtx();
    fmt::Bytes payload, chunk;
    for (;;) {
      Job j;
      {
        std::unique_lock<std::mutex> l(mu);
        cv.wait(l, [&] { return !queue.empty(); });
        j = std::move(queue.front());
        queue.pop_front();
      }
      queued.fetch_sub(j.bytes);
      if (j.kind == 0) break;
      if (failed.load()) continue;   // drain without writing
      if (j.kind == fmt::kPoint) {   // [DURUM-TEKRAR]
        write_point(j);
        continue;
      }
      int level = fmt::kLevelSmall;
      const fmt::Bytes* raw = &payload;
      switch (j.kind) {
        case fmt::kTick:
          payload = fmt::tick_payload(j.count, j.body);
          level = fmt::kLevelTick;
          break;
        case fmt::kSeed:
          payload = fmt::encode_seed(j.at, j.blobs);
          j.blobs.clear();
          level = fmt::kLevelSeed;
          break;
        case fmt::kMark:
          payload = fmt::encode_marks({j.mark});
          break;
        case fmt::kSeat:   // [REPLAY-FMT]
          payload = fmt::encode_seats(j.seats);
          break;
        case fmt::kTalk:   // [G-ONE-CIKAN]
          payload = fmt::encode_talk(j.talk);
          break;
        case fmt::kHlev:   // [G-ONE-CIKAN-2]
          payload = fmt::encode_hlev(j.hl);
          break;
        default:
          raw = &j.body;
          break;
      }
      chunk.clear();
      if (cctx == nullptr || raw->size() > kMaxChunkBytes || !fmt::encode_chunk(j.kind, raw->data(), raw->size(), level, chunk, cctx)) {
        fail("compression failed");
        continue;
      }
      out.write(reinterpret_cast<const char*>(chunk.data()), std::streamsize(chunk.size()));
      out.flush();   // a crash keeps every chunk written so far
      if (!out) {
        fail("write failed: " + part_path);
        continue;
      }
      written.fetch_add(chunk.size());
      payload.clear();
      if (j.kind == fmt::kSeed) {   // [DURUM-TEKRAR] a new seed starts a new chain of points
        seed_chunk = chunk;
        seed_e = j.at.ds_epoch;
        seed_n = j.at.next_n - 1u;
        prev_state.clear();
        prev_state.shrink_to_fit();
        have_prev = false;
        chain_k = 0;
      }
    }
    ZSTD_freeCCtx(cctx);
  }

  void drop_point(const char* why) {
    std::lock_guard<std::mutex> l(pst_mu);
    ++pst.dropped;
    (void)why;
  }

  // [DURUM-TEKRAR] the last seed's raw state (decoded from its chunk)
  bool seed_state(fmt::Bytes* st) {
    if (seed_chunk.size() < fmt::kChunkHead) return false;
    const fmt::ChunkHead h = fmt::decode_chunk_head(seed_chunk.data());
    fmt::Bytes raw;
    if (!fmt::decode_chunk_payload(h, seed_chunk.data() + fmt::kChunkHead, &raw)) return false;
    std::vector<SeedBlob> blobs;
    if (!fmt::decode_seed(raw.data(), raw.size(), nullptr, &blobs)) return false;
    for (SeedBlob& b : blobs)
      if (b.tag == "melonds_state") {
        *st = std::move(b.bytes);
        return !st->empty();
      }
    return false;
  }

  void write_point(Job& j) {
    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t e = j.at.ds_epoch, n = j.at.next_n - 1u;
    fmt::Bytes* state = nullptr;
    const fmt::Bytes *lc = nullptr, *meta = nullptr;
    for (SeedBlob& b : j.blobs) {
      if (b.tag == "melonds_state") state = &b.bytes;
      else if (b.tag == "layerc_session") lc = &b.bytes;
      else if (b.tag == "meta") meta = &b.bytes;
    }
    auto after = [](uint32_t ae, uint32_t an, uint32_t be, uint32_t bn) { return ae != be ? ae > be : an > bn; };
    if (seed_chunk.empty() || !state || state->empty() || !lc || !meta) return drop_point("no seed or a blob missing");
    if (after(seed_e, seed_n, e, n)) return drop_point("before its seed");
    if (have_prev && !after(e, n, prev_e, prev_n)) return drop_point("not after the last point");
    PointInfo info;
    info.ds_epoch = e;
    info.mark_n = n;
    info.frame = j.at.frame;
    info.ordinal = chain_k;
    info.state_len = uint32_t(state->size());
    fmt::Bytes base;
    const bool from_seed = chain_k % kPointSeedEvery == 0 || !have_prev;
    if (from_seed) {
      if (!seed_state(&base)) return drop_point("the seed does not decode");
      info.base = PointBase::Seed;
      info.base_epoch = seed_e;
      info.base_n = seed_n;
    } else {
      info.base = PointBase::Previous;
      info.base_epoch = prev_e;
      info.base_n = prev_n;
    }
    fmt::Bytes patch;
    if (!fmt::patch_encode(from_seed ? base : prev_state, *state, fmt::kPointLevel, &patch) || patch.size() > fmt::kMaxPointDelta)
      return drop_point("the patch is too large");
    info.delta_len = uint32_t(patch.size());
    std::vector<fmt::Bytes> pieces;
    if (!fmt::encode_point(info, *lc, *meta, patch, &pieces)) return drop_point("out of bounds");
    fmt::Bytes chunk;
    uint64_t bytes = 0;
    for (const fmt::Bytes& raw : pieces) {
      chunk.clear();
      if (!fmt::encode_chunk(fmt::kPoint, raw.data(), raw.size(), fmt::kLevelSmall, chunk)) {
        fail("compression failed");
        return;
      }
      out.write(reinterpret_cast<const char*>(chunk.data()), std::streamsize(chunk.size()));
      out.flush();
      if (!out) {
        fail("write failed: " + part_path);
        return;
      }
      written.fetch_add(chunk.size());
      bytes += chunk.size();
    }
    prev_state = std::move(*state);
    have_prev = true;
    prev_e = e;
    prev_n = n;
    ++chain_k;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::lock_guard<std::mutex> l(pst_mu);
    ++pst.written;
    pst.bytes += bytes;
    (from_seed ? pst.seed_based : pst.chain) += 1;
    pst.delta_max = std::max<uint64_t>(pst.delta_max, patch.size());
    pst.encode_ms_max = std::max(pst.encode_ms_max, ms);
    // [3.6 DURUM-CIHAZ] H-318 / H-319 on a device: one line per round point (the worker's encode; the emulation thread's
    // capture is replay.cpp's "[replay] round point" line). Log only: the file is unchanged.
    perf::line("replay_point", "n=%llu key=%u/%u encode_ms=%.1f delta_bytes=%llu base=%s", (unsigned long long)pst.written,
                        e, n, ms, (unsigned long long)patch.size(), from_seed ? "seed" : "prev");
  }
};

Recorder::Recorder() : d_(new Impl) {}

Recorder::~Recorder() {
  if (d_->open) finish(false);
}

bool Recorder::start(const std::string& final_path, const ReplayHeader& header, std::string* error) {
  Impl& d = *d_;
  if (d.open) {
    if (error) *error = "already recording";
    return false;
  }
  d.final_path = final_path;
  d.part_path = final_path + ".part";
  const fmt::Bytes prefix = fmt::encode_prefix(header);
  if (prefix.size() > fmt::kPrefixFixed + kMaxHeaderBytes) {
    if (error) *error = "header too large";
    return false;
  }
  d.out.open(fs::u8path(d.part_path), std::ios::binary | std::ios::trunc);
  if (!d.out) {
    if (error) *error = "cannot create " + d.part_path;
    return false;
  }
  d.out.write(reinterpret_cast<const char*>(prefix.data()), std::streamsize(prefix.size()));
  d.out.flush();
  if (!d.out) {
    if (error) *error = "write failed: " + d.part_path;
    d.out.close();
    return false;
  }
  d.written.store(prefix.size());
  d.failed.store(false);
  d.error.clear();
  d.enc.reset();
  d.body.clear();
  d.body.reserve(size_t(kTicksPerChunk) * 64);
  d.have_last = false;
  d.ticks = 0;
  d.rounds = 0;
  d.talk.clear();   // [G-ONE-CIKAN]
  d.talk_mask = 0;
  d.hl.clear();   // [G-ONE-CIKAN-2]
  d.hl_count = 0;
  d.have_hl_last = false;
  d.talk_count = 0;
  d.seed_chunk.clear();   // [DURUM-TEKRAR] a new file: no seed, no chain
  d.prev_state.clear();
  d.have_prev = false;
  d.chain_k = 0;
  {
    std::lock_guard<std::mutex> l(d.pst_mu);
    d.pst = Recorder::PointStats{};
  }
  d.open = true;
  d.worker = std::thread([&d] { d.run(); });
  return true;
}

void Recorder::put_seed(const SeedPoint& at, std::vector<SeedBlob> blobs) {
  Impl& d = *d_;
  if (!d.open || d.failed.load()) return;
  uint64_t total = 13;
  for (const SeedBlob& b : blobs) total += 5 + b.tag.size() + b.bytes.size();
  if (blobs.empty() || blobs.size() > size_t(fmt::kMaxSeedBlobs) || total > kMaxChunkBytes) {
    d.fail("seed too large or empty");
    return;
  }
  d.flush_ticks();   // file order = time order: the ticks before the seed come first
  Impl::Job j;
  j.kind = fmt::kSeed;
  j.at = at;
  j.blobs = std::move(blobs);
  d.push(std::move(j));
}

void Recorder::put_point(const SeedPoint& at, std::vector<SeedBlob> blobs) {
  Impl& d = *d_;
  if (!d.open || d.failed.load()) return;
  if (blobs.empty() || at.next_n == 0) {
    d.drop_point("empty");
    return;
  }
  d.flush_ticks();   // file order = time order, as for a seed
  Impl::Job j;
  j.kind = fmt::kPoint;
  j.at = at;
  j.blobs = std::move(blobs);
  d.push(std::move(j));
}

Recorder::PointStats Recorder::point_stats() const {
  std::lock_guard<std::mutex> l(d_->pst_mu);
  return d_->pst;
}

void Recorder::put_tick(const ReplayTick& t) {
  Impl& d = *d_;
  if (!d.open || d.failed.load()) return;
  if (!fmt::tick_valid(t) || (d.have_last && !fmt::tick_after(d.last, t))) {
    d.fail("invalid or out-of-order tick");
    return;
  }
  d.enc.add(t, d.body);
  if (!d.have_last) d.first_frame = t.frame;
  d.last.ds_epoch = t.ds_epoch, d.last.n = t.n, d.last.frame = t.frame;
  d.last_frame = t.frame;
  d.have_last = true;
  ++d.ticks;
  if (d.enc.count() >= uint32_t(kTicksPerChunk)) d.flush_ticks();
}

void Recorder::put_mark(const ReplayMark& m) {
  Impl& d = *d_;
  if (!d.open || d.failed.load()) return;
  if (m.kind == MarkKind::RoundStart && d.rounds < 0xFFFF) ++d.rounds;
  Impl::Job j;
  j.kind = fmt::kMark;
  j.mark = m;
  d.push(std::move(j));
}

void Recorder::put_seats(std::vector<SeatEntry> seats) {
  Impl& d = *d_;
  if (!d.open || d.failed.load()) return;
  std::vector<SeatEntry> v = fmt::clean_seats(std::move(seats));
  if (v.empty()) return;
  d.flush_ticks();   // file order = time order, as for a seed
  Impl::Job j;
  j.kind = fmt::kSeat;
  j.seats.ds_epoch = d.have_last ? d.last.ds_epoch : 0;
  j.seats.n = d.have_last ? d.last.n : 0;
  j.seats.seats = std::move(v);
  d.push(std::move(j));
}

// [G-ONE-CIKAN] voice activity: an entry at the last tick put when the mask changes
void Recorder::put_talk(uint8_t mask) {
  Impl& d = *d_;
  if (!d.open || d.failed.load() || !d.have_last || mask == d.talk_mask) return;
  if (d.talk_count >= fmt::kMaxTalkPerFile) return;   // a reader keeps no more (a pathological flicker): the rest is left out
  if (!d.talk.empty() && d.talk.back().ds_epoch == d.last.ds_epoch && d.talk.back().n == d.last.n) {
    d.talk.back().mask = mask;   // two changes between the same two ticks: the later one stands
  } else {
    d.talk.push_back(TalkMark{d.last.ds_epoch, d.last.n, mask});
    ++d.talk_count;
  }
  d.talk_mask = mask;
  if (d.talk.size() >= fmt::kMaxTalkPerChunk) d.flush_ticks();
}

uint64_t Recorder::talk_marks() const { return d_->talk_count; }

// [G-ONE-CIKAN-2] highlight primitives: validated, keys kept non-decreasing (a key before the last entry's takes that key: the
// caller keys by the last tick it saw, which may lag a frame behind the ticks put), batched behind the ticks
void Recorder::put_hl(const std::vector<HlPrim>& v) {
  Impl& d = *d_;
  if (!d.open || d.failed.load() || v.empty()) return;
  for (HlPrim e : v) {
    if (d.hl_count >= fmt::kMaxHlPerFile) return;
    if (e.what > fmt::kHlWhatLast || e.seat < -1 || e.seat > 7 || e.other < -1 || e.other > 7) continue;
    if (d.have_hl_last && (e.ds_epoch < d.hl_last_e || (e.ds_epoch == d.hl_last_e && e.n < d.hl_last_n))) {
      e.ds_epoch = d.hl_last_e;
      e.n = d.hl_last_n;
    }
    d.hl.push_back(e);
    d.have_hl_last = true;
    d.hl_last_e = e.ds_epoch;
    d.hl_last_n = e.n;
    ++d.hl_count;
    if (d.hl.size() >= fmt::kMaxHlPerChunk) d.flush_ticks();
  }
}

uint64_t Recorder::hl_prims() const { return d_->hl_count; }

bool Recorder::finish(bool clean, std::string* error) {
  Impl& d = *d_;
  if (!d.open) {
    if (error) *error = "not recording";
    return false;
  }
  if (d.talk_mask != 0) put_talk(0);   // [G-ONE-CIKAN] the talk still going on ends with the file
  d.flush_ticks();
  ReplayEnd e;
  e.ticks = d.ticks;
  e.frames = d.have_last ? uint64_t(d.last_frame - d.first_frame) : 0;
  e.duration_ms = fmt::duration_ms_for_frames(e.frames);
  e.rounds = d.rounds;
  e.clean = clean;
  Impl::Job end;
  end.kind = fmt::kEnd;
  end.body = fmt::encode_end(e);
  d.push(std::move(end));
  {
    std::lock_guard<std::mutex> l(d.mu);
    d.queue.push_back(Impl::Job{});   // stop, even after a failure (push() refuses then)
  }
  d.cv.notify_one();
  if (d.worker.joinable()) d.worker.join();
  d.out.close();
  d.open = false;
  if (d.failed.load()) {
    if (error) {
      std::lock_guard<std::mutex> l(d.mu);
      *error = d.error;
    }
    return false;
  }
  std::error_code ec;
  if (fs::exists(fs::u8path(d.final_path), ec)) {
    if (error) *error = "exists: " + d.final_path;
    return false;
  }
  fs::rename(fs::u8path(d.part_path), fs::u8path(d.final_path), ec);
  if (ec) {
    if (error) *error = "rename failed: " + ec.message();
    return false;
  }
  return true;
}

bool Recorder::recording() const { return d_->open; }
bool Recorder::failed() const { return d_->failed.load(); }
uint64_t Recorder::ticks() const { return d_->ticks; }
uint64_t Recorder::bytes_written() const { return d_->written.load(); }
std::string Recorder::part_path() const { return d_->part_path; }

}  // namespace blt2::replay
