// app20/app/replay/replay_reader.cpp -- replay_seam.h Reader: validate once, index, decompress on demand (task H).
// Owner: task H.
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

#include "app/replay/replay_format.h"
#include "app/replay/replay_seam.h"
#include "zstd.h"

namespace blt2::replay {

namespace fs = std::filesystem;

namespace {

// The bytes of a replay: a file (read with seeks, never whole) or a buffer (tests, tools).
struct Source {
  std::ifstream f;
  std::vector<uint8_t> mem;
  bool in_memory = false;
  uint64_t size = 0;

  bool read(uint64_t off, size_t n, uint8_t* dst) {
    if (off > size || n > size - off) return false;
    if (n == 0) return true;
    if (in_memory) {
      std::copy(mem.begin() + std::ptrdiff_t(off), mem.begin() + std::ptrdiff_t(off + n), dst);
      return true;
    }
    f.clear();
    f.seekg(std::streamoff(off));
    f.read(reinterpret_cast<char*>(dst), std::streamsize(n));
    return bool(f) && f.gcount() == std::streamsize(n);
  }
};

struct ChunkRef {
  uint64_t off = 0;          // of the payload
  fmt::ChunkHead head;
};

struct TickChunk {
  ChunkRef ref;
  ReplayTick first, last;    // keys only (data empty)
  uint64_t index0 = 0;       // tick index of `first` in the file
  uint32_t count = 0;
};

// [SEC-4 SEC1-17] What opening a file may decompress. open() validates every chunk once (CRC over the raw bytes), so
// a small crafted file of highly compressible chunks made the app decompress gigabytes (a freeze). Per chunk type: a
// raw-size limit and a ratio limit (raw <= ratio x compressed, checked from the head before any decompression); per
// file: a total budget. A real seed (melonDS state ~19 MB) compresses ~13:1, ticks up to ~120:1 (but they are small);
// 64 seeds (session/replay.cpp kMaxSeeds) fit the budget. A chunk type of a later version is still CRC-checked (a
// flipped fourcc must not silently drop a TICK chunk: "never silently wrong", test replay_corruption_2000_single_bytes),
// but only up to 64 KiB raw; a larger unknown chunk ends the readable part like damage, without being decompressed.
struct ChunkLimit {
  uint64_t raw;
  uint64_t ratio;
};
constexpr ChunkLimit kSeedLimit{32ull << 20, 64};
constexpr ChunkLimit kTickLimit{8ull << 20, 4096};
constexpr ChunkLimit kMarkLimit{1ull << 20, 4096};
constexpr ChunkLimit kEndLimit{4096, 4096};
constexpr ChunkLimit kSeatLimit{4096, 4096};   // [REPLAY-FMT] 8 x (3 + 64) + 10 bytes at most
constexpr ChunkLimit kPointLimit{fmt::kPointRawMax, 4096};   // [DURUM-TEKRAR] as an unknown chunk for a 3.5 reader
constexpr ChunkLimit kTalkLimit{3 + 9 * fmt::kMaxTalkPerChunk, 4096};   // [G-ONE-CIKAN] below the 64 KiB unknown-chunk cap
constexpr ChunkLimit kHlevLimit{3 + 11 * fmt::kMaxHlPerChunk, 4096};   // [G-ONE-CIKAN-2] below the 64 KiB unknown-chunk cap
constexpr ChunkLimit kOtherLimit{64u << 10, 4096};
constexpr uint64_t kOpenBudget = 1536ull << 20;   // raw bytes decompressed by one open()
constexpr size_t kMaxSeedsPerFile = 256;
constexpr uint64_t kRatioFloor = 1u << 20;         // the ratio applies to chunks above 1 MiB raw (small ones are cheap)

const ChunkLimit* limit_for(uint32_t fourcc) {
  if (fourcc == fmt::kSeed) return &kSeedLimit;
  if (fourcc == fmt::kTick) return &kTickLimit;
  if (fourcc == fmt::kMark) return &kMarkLimit;
  if (fourcc == fmt::kEnd) return &kEndLimit;
  if (fourcc == fmt::kSeat) return &kSeatLimit;
  if (fourcc == fmt::kPoint) return &kPointLimit;
  if (fourcc == fmt::kTalk) return &kTalkLimit;
  if (fourcc == fmt::kHlev) return &kHlevLimit;
  return &kOtherLimit;
}

bool key_less(const ReplayTick& a, uint32_t epoch, uint32_t n) {
  return a.ds_epoch != epoch ? a.ds_epoch < epoch : a.n < n;
}

// [DURUM-TEKRAR] a round point as the reader keeps it: its head, its texts, where its pieces are
struct PointRef {
  PointInfo info;
  fmt::Bytes lc, meta;
  std::vector<ChunkRef> pieces;
};
bool point_less(const PointInfo& a, const PointInfo& b) {
  return a.ds_epoch != b.ds_epoch ? a.ds_epoch < b.ds_epoch : a.mark_n < b.mark_n;
}
bool same_point(const PointInfo& a, const PointInfo& b) {
  return a.ds_epoch == b.ds_epoch && a.mark_n == b.mark_n && a.frame == b.frame && a.ordinal == b.ordinal && a.base == b.base &&
         a.base_epoch == b.base_epoch && a.base_n == b.base_n && a.state_len == b.state_len && a.delta_len == b.delta_len;
}

}  // namespace

struct Reader::Impl {
  Source src;
  ZSTD_DCtx* dctx = nullptr;
  ReplayHeader header;
  bool partial = false;
  bool has_end = false;
  ReplayEnd end;
  uint64_t valid = 0;
  std::vector<SeedPoint> seeds;
  std::vector<ChunkRef> seed_refs;
  std::vector<ReplayMark> marks;
  std::vector<TickChunk> chunks;
  uint64_t tick_count = 0;
  std::vector<SeatMap> seat_maps;   // [REPLAY-FMT]
  std::vector<TalkMark> talk;       // [G-ONE-CIKAN]
  uint32_t talk_bad = 0;
  std::vector<HlPrim> hl;           // [G-ONE-CIKAN-2]
  uint32_t hl_bad = 0;
  uint32_t open_seeds = 0;          // [REPLAY-FMT] SEED chunks decompressed by open()
  uint64_t open_raw = 0;            // [REPLAY-FMT] raw bytes decompressed by open()
  // [DURUM-TEKRAR] round points
  std::vector<PointRef> point_refs;  // sorted by key, = points
  std::vector<PointInfo> points;
  uint32_t points_bad = 0;
  bool pt_open = false;              // a point whose pieces are being read
  PointRef pt_cur;
  uint32_t pt_next = 0;              // its next piece
  size_t cache_k = SIZE_MAX;         // the last decoded point and its raw state
  fmt::Bytes cache_state;
  Reader::PointLoad last_load;

  void point_piece(const ChunkRef& ref, const fmt::Bytes& raw) {
    fmt::PointPiece pc;
    if (!fmt::decode_point_piece(raw.data(), raw.size(), &pc)) {   // a bad piece drops its point, never the file
      pt_open = false;
      ++points_bad;
      return;
    }
    if (pc.piece == 0) {
      if (pt_open) ++points_bad;   // the previous point never completed
      pt_open = true;
      pt_cur = PointRef{};
      pt_cur.info = pc.info;
      pt_cur.lc = std::move(pc.lc);
      pt_cur.meta = std::move(pc.meta);
      pt_next = 0;
    } else if (!pt_open || pc.piece != pt_next || !same_point(pc.info, pt_cur.info)) {
      if (pt_open) ++points_bad;
      pt_open = false;
      return;
    }
    pt_cur.pieces.push_back(ref);
    ++pt_next;
    if (pt_next == pc.pieces) {
      pt_open = false;
      if (point_refs.size() < fmt::kMaxPointsPerFile) point_refs.push_back(std::move(pt_cur));
      else ++points_bad;
    }
  }

  // after the chunks: sorted, one per key, none past the last tick (a cut file)
  void points_finish() {
    if (pt_open) ++points_bad;
    pt_open = false;
    std::stable_sort(point_refs.begin(), point_refs.end(), [](const PointRef& a, const PointRef& b) { return point_less(a.info, b.info); });
    std::vector<PointRef> keep;
    for (PointRef& r : point_refs) {
      const bool dup = !keep.empty() && !point_less(keep.back().info, r.info);
      const bool past = chunks.empty() || key_less(chunks.back().last, r.info.ds_epoch, r.info.mark_n);
      if (dup || past) {
        ++points_bad;
        continue;
      }
      keep.push_back(std::move(r));
    }
    point_refs = std::move(keep);
    points.clear();
    for (const PointRef& r : point_refs) points.push_back(r.info);
  }

  bool point_patch(const PointRef& r, fmt::Bytes* patch) {
    patch->clear();
    fmt::Bytes raw;
    for (const ChunkRef& c : r.pieces) {
      fmt::PointPiece pc;
      if (!read_payload(c, &raw) || !fmt::decode_point_piece(raw.data(), raw.size(), &pc)) return false;
      patch->insert(patch->end(), pc.data.begin(), pc.data.end());
    }
    return patch->size() == r.info.delta_len;
  }

  // playback cursor
  size_t cur_chunk = 0;
  std::vector<ReplayTick> cur;
  bool cur_loaded = false;
  size_t pos = 0;

  ~Impl() {
    if (dctx != nullptr) ZSTD_freeDCtx(dctx);
  }

  bool read_payload(const ChunkRef& r, fmt::Bytes* raw) {
    fmt::Bytes comp(r.head.comp_len);
    if (!src.read(r.off, comp.size(), comp.data())) return false;
    return fmt::decode_chunk_payload(r.head, comp.data(), raw, dctx);
  }

  bool load_chunk(size_t k) {
    cur.clear();
    pos = 0;
    cur_chunk = k;
    cur_loaded = false;
    if (k >= chunks.size()) return false;
    fmt::Bytes raw;
    if (!read_payload(chunks[k].ref, &raw)) return false;
    ReplayTick prev;
    bool have = false;
    if (!fmt::decode_ticks(raw.data(), raw.size(), &prev, &have, &cur, nullptr)) {
      cur.clear();
      return false;
    }
    cur_loaded = true;
    return true;
  }

  bool open(OpenError* err, std::string* detail) {
    auto fail = [&](OpenError e, const std::string& why) {
      if (err) *err = e;
      if (detail) *detail = why;
      return false;
    };
    if (dctx == nullptr) dctx = ZSTD_createDCtx();
    if (dctx == nullptr) return fail(OpenError::NotFound, "out of memory");
    uint8_t fixed[fmt::kPrefixFixed] = {};
    const size_t nfix = size_t(std::min<uint64_t>(src.size, fmt::kPrefixFixed));
    if (!src.read(0, nfix, fixed)) return fail(OpenError::NotReplay, "unreadable");
    uint32_t hlen = 0;
    switch (fmt::peek_prefix(fixed, nfix, &hlen)) {
      case fmt::HeaderResult::Ok: break;
      case fmt::HeaderResult::FutureFormat: return fail(OpenError::FutureFormat, "newer replay format");
      case fmt::HeaderResult::NotReplay: return fail(OpenError::NotReplay, "not a replay file");
      default: return fail(OpenError::BadHeader, "header cut or too long");
    }
    fmt::Bytes pre(fmt::kPrefixFixed + hlen);
    if (!src.read(0, pre.size(), pre.data())) return fail(OpenError::BadHeader, "header cut");
    size_t plen = 0;
    std::string why;
    switch (fmt::decode_prefix(pre.data(), pre.size(), &header, &plen, &why)) {
      case fmt::HeaderResult::Ok: break;
      case fmt::HeaderResult::FutureFormat: return fail(OpenError::FutureFormat, why);
      default: return fail(OpenError::BadHeader, why);
    }
    uint64_t off = plen;
    uint64_t budget_used = 0;
    valid = off;
    ReplayTick prev;
    bool have_prev = false;
    fmt::Bytes raw;
    std::vector<ReplayTick> ticks;
    std::vector<ReplayMark> new_marks;
    for (;;) {
      if (off == src.size) break;
      uint8_t hb[fmt::kChunkHead];
      if (src.size - off < fmt::kChunkHead || !src.read(off, fmt::kChunkHead, hb)) {
        partial = true;
        break;
      }
      const fmt::ChunkHead h = fmt::decode_chunk_head(hb);
      const ChunkRef ref{off + fmt::kChunkHead, h};
      if (!fmt::chunk_head_sane(h) || src.size - ref.off < h.comp_len) {
        partial = true;
        break;
      }
      const ChunkLimit* lim = limit_for(h.fourcc);
      const bool ratio_bad = h.raw_len > kRatioFloor && h.raw_len > uint64_t(h.comp_len) * lim->ratio;
      if (h.raw_len > lim->raw || ratio_bad || h.raw_len > kOpenBudget - budget_used ||
          (h.fourcc == fmt::kSeed && seeds.size() >= kMaxSeedsPerFile)) {
        partial = true;   // [SEC-4 SEC1-17] past a limit: the rest is treated as damaged (cut), as a bad CRC is
        break;
      }
      budget_used += h.raw_len;
      open_raw += h.raw_len;
      if (h.fourcc == fmt::kSeed) ++open_seeds;
      if (!read_payload(ref, &raw)) {
        partial = true;
        break;
      }
      bool ok = true;
      if (h.fourcc == fmt::kSeed) {
        SeedPoint at;
        ok = fmt::decode_seed(raw.data(), raw.size(), &at, nullptr);
        if (ok) {
          seeds.push_back(at);
          seed_refs.push_back(ref);
        }
      } else if (h.fourcc == fmt::kTick) {
        ticks.clear();
        uint32_t count = 0;
        ok = fmt::decode_ticks(raw.data(), raw.size(), &prev, &have_prev, &ticks, &count);
        if (ok) {
          TickChunk tc;
          tc.ref = ref;
          tc.first = ticks.front();
          tc.first.data.clear();
          tc.last = ticks.back();
          tc.last.data.clear();
          tc.index0 = tick_count;
          tc.count = count;
          chunks.push_back(tc);
          tick_count += count;
        }
      } else if (h.fourcc == fmt::kMark) {
        new_marks.clear();
        ok = fmt::decode_marks(raw.data(), raw.size(), &new_marks);
        // a MARK chunk of 4096 identical marks is ~46 bytes on disk: without a total cap a crafted file of a few
        // MB grows memory by ~1 KB per file byte (verify-h F1, 1x5). Past the cap the rest is treated as damaged.
        constexpr size_t kMaxMarksPerFile = 65536;
        if (ok && marks.size() + new_marks.size() > kMaxMarksPerFile) ok = false;
        if (ok) marks.insert(marks.end(), new_marks.begin(), new_marks.end());
      } else if (h.fourcc == fmt::kEnd) {
        ok = fmt::decode_end(raw.data(), raw.size(), &end);
        if (ok) has_end = true;
      } else if (h.fourcc == fmt::kSeat) {   // [REPLAY-FMT] a bad one ends the good part, as any known chunk does
        SeatMap m;
        ok = seat_maps.size() < fmt::kMaxSeatChunksPerFile && fmt::decode_seats(raw.data(), raw.size(), &m);
        if (ok) seat_maps.push_back(std::move(m));
      } else if (h.fourcc == fmt::kPoint) {   // [DURUM-TEKRAR] a bad piece drops its point (points are optional)
        point_piece(ref, raw);
      } else if (h.fourcc == fmt::kTalk) {   // [G-ONE-CIKAN] optional: a chunk that does not decode (or goes back in time) is left out
        std::vector<TalkMark> tv;
        const bool good = fmt::decode_talk(raw.data(), raw.size(), &tv) && talk.size() + tv.size() <= fmt::kMaxTalkPerFile &&
                          (talk.empty() || tv.front().ds_epoch > talk.back().ds_epoch ||
                           (tv.front().ds_epoch == talk.back().ds_epoch && tv.front().n >= talk.back().n));
        if (good) talk.insert(talk.end(), tv.begin(), tv.end());
        else ++talk_bad;
      } else if (h.fourcc == fmt::kHlev) {   // [G-ONE-CIKAN-2] optional, as TALK
        std::vector<HlPrim> hv;
        const bool good = fmt::decode_hlev(raw.data(), raw.size(), &hv) && hl.size() + hv.size() <= fmt::kMaxHlPerFile &&
                          (hl.empty() || hv.front().ds_epoch > hl.back().ds_epoch ||
                           (hv.front().ds_epoch == hl.back().ds_epoch && hv.front().n >= hl.back().n));
        if (good) hl.insert(hl.end(), hv.begin(), hv.end());
        else ++hl_bad;
      }  // else: a chunk type of a later version, whole, small and CRC-checked: skipped
      if (!ok) {
        partial = true;
        break;
      }
      off = ref.off + h.comp_len;
      valid = off;
    }
    if (!has_end) partial = true;
    points_finish();   // [DURUM-TEKRAR]
    std::stable_sort(marks.begin(), marks.end(), [](const ReplayMark& a, const ReplayMark& b) {
      return a.ds_epoch != b.ds_epoch ? a.ds_epoch < b.ds_epoch : a.n < b.n;
    });
    if (seeds.empty()) return fail(OpenError::NoChunks, partial ? "no seed before the damaged/cut part" : "no seed");
    if (err) *err = OpenError::None;
    return true;
  }
};

Reader::Reader() : d_(new Impl) {}
Reader::~Reader() = default;

bool Reader::open(const std::string& path, OpenError* err, std::string* detail) {
  d_.reset(new Impl);
  std::error_code ec;
  const fs::path p = fs::u8path(path);
  const uintmax_t sz = fs::file_size(p, ec);
  if (ec) {
    if (err) *err = OpenError::NotFound;
    if (detail) *detail = ec.message();
    return false;
  }
  d_->src.f.open(p, std::ios::binary);
  if (!d_->src.f) {
    if (err) *err = OpenError::NotFound;
    if (detail) *detail = "cannot open";
    return false;
  }
  d_->src.size = uint64_t(sz);
  return d_->open(err, detail);
}

bool Reader::open_bytes(std::vector<uint8_t> bytes, OpenError* err, std::string* detail) {
  d_.reset(new Impl);
  d_->src.in_memory = true;
  d_->src.size = bytes.size();
  d_->src.mem = std::move(bytes);
  return d_->open(err, detail);
}

const ReplayHeader& Reader::header() const { return d_->header; }
bool Reader::partial() const { return d_->partial; }
const ReplayEnd* Reader::end() const { return d_->has_end ? &d_->end : nullptr; }
uint64_t Reader::valid_bytes() const { return d_->valid; }
const std::vector<SeedPoint>& Reader::seeds() const { return d_->seeds; }
const std::vector<ReplayMark>& Reader::marks() const { return d_->marks; }
uint64_t Reader::tick_count() const { return d_->tick_count; }
const std::vector<SeatMap>& Reader::seat_maps() const { return d_->seat_maps; }
const std::vector<TalkMark>& Reader::talk() const { return d_->talk; }   // [G-ONE-CIKAN]
uint32_t Reader::talk_refused() const { return d_->talk_bad; }
const std::vector<HlPrim>& Reader::highlights() const { return d_->hl; }   // [G-ONE-CIKAN-2]
uint32_t Reader::highlights_refused() const { return d_->hl_bad; }
uint32_t Reader::open_seed_chunks() const { return d_->open_seeds; }
uint64_t Reader::open_raw_bytes() const { return d_->open_raw; }

std::vector<SeatEntry> Reader::seats() const {
  SeatEntry by_aid[8];
  bool have[8] = {false, false, false, false, false, false, false, false};
  // the header's aids first (a writer that knew them at the start, e.g. B5's portable file), then the chunks in file order
  for (const ReplayPlayer& p : d_->header.players) {
    if (p.aid < 0 || p.aid >= 8 || p.slot < 0 || p.slot >= 8) continue;
    by_aid[p.aid] = SeatEntry{uint8_t(p.aid), uint8_t(p.slot), p.name};
    have[p.aid] = true;
  }
  for (const SeatMap& m : d_->seat_maps)
    for (const SeatEntry& e : m.seats) {
      by_aid[e.aid] = e;
      have[e.aid] = true;
    }
  std::vector<SeatEntry> out;
  for (int a = 0; a < 8; ++a)
    if (have[a]) out.push_back(by_aid[a]);
  return out;
}

bool Reader::load_seed(size_t k, std::vector<SeedBlob>* out) const {
  if (k >= d_->seed_refs.size()) return false;
  fmt::Bytes raw;
  if (!d_->read_payload(d_->seed_refs[k], &raw)) return false;
  return fmt::decode_seed(raw.data(), raw.size(), nullptr, out);
}

bool Reader::next(ReplayTick* out) {
  Impl& d = *d_;
  for (;;) {
    if (d.cur_loaded && d.pos < d.cur.size()) {
      *out = d.cur[d.pos++];
      return true;
    }
    const size_t k = d.cur_loaded ? d.cur_chunk + 1 : d.cur_chunk;
    if (k >= d.chunks.size()) return false;
    if (!d.load_chunk(k)) {
      // the file changed under us (validated at open): stop here, as at a damaged chunk
      d.cur_chunk = d.chunks.size();
      return false;
    }
  }
}

void Reader::rewind() {
  d_->cur_chunk = 0;
  d_->cur_loaded = false;
  d_->cur.clear();
  d_->pos = 0;
}

bool Reader::seek(uint32_t ds_epoch, uint32_t n) {
  Impl& d = *d_;
  // the first chunk whose last tick is >= the target
  const auto it = std::partition_point(d.chunks.begin(), d.chunks.end(),
                                       [&](const TickChunk& c) { return key_less(c.last, ds_epoch, n); });
  if (it == d.chunks.end()) {
    d.cur_chunk = d.chunks.size();
    d.cur_loaded = false;
    return false;
  }
  if (!d.load_chunk(size_t(it - d.chunks.begin()))) {
    d.cur_chunk = d.chunks.size();
    return false;
  }
  d.pos = size_t(std::partition_point(d.cur.begin(), d.cur.end(), [&](const ReplayTick& t) { return key_less(t, ds_epoch, n); }) -
                 d.cur.begin());
  return d.pos < d.cur.size();
}

// ── [DURUM-TEKRAR] round points ──
const std::vector<PointInfo>& Reader::points() const { return d_->points; }
uint32_t Reader::points_refused() const { return d_->points_bad; }
Reader::PointLoad Reader::last_point_load() const { return d_->last_load; }

bool Reader::load_point(size_t k, std::vector<SeedBlob>* out, std::string* why) const {
  Impl& d = *d_;
  const auto t0 = std::chrono::steady_clock::now();
  auto fail = [&](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  out->clear();
  if (k >= d.point_refs.size()) return fail("no point " + std::to_string(k));
  // the chain back to its seed-based point: idx[0] = k, idx.back() = the point patched against the seed
  std::vector<size_t> idx{k};
  for (;;) {
    const PointInfo& pi = d.point_refs[idx.back()].info;
    if (pi.base == PointBase::Seed) break;
    if (idx.size() >= kPointSeedEvery || pi.ordinal == 0) return fail("the point's chain is too long");
    size_t j = d.point_refs.size();
    for (size_t i = 0; i < d.point_refs.size(); ++i) {
      const PointInfo& c = d.point_refs[i].info;
      if (c.ds_epoch == pi.base_epoch && c.mark_n == pi.base_n && c.ordinal + 1u == pi.ordinal) j = i;
    }
    if (j == d.point_refs.size() || j == idx.back()) return fail("the point's base is not in the file");
    idx.push_back(j);
  }
  fmt::Bytes state;
  size_t from = idx.size();   // patches idx[from - 1] .. idx[0] are applied to `state`
  PointLoad pl;
  for (size_t p = 0; p < idx.size(); ++p)
    if (idx[p] == d.cache_k && !d.cache_state.empty()) {
      state = d.cache_state;
      from = p;
      pl.from_cache = true;
      break;
    }
  if (!pl.from_cache) {
    const PointInfo& root = d.point_refs[idx.back()].info;
    size_t s = d.seeds.size();
    for (size_t i = 0; i < d.seeds.size(); ++i)
      if (d.seeds[i].ds_epoch == root.base_epoch && d.seeds[i].next_n == root.base_n + 1u) s = i;
    if (s == d.seeds.size()) return fail("the point's seed is not in the file");
    std::vector<SeedBlob> sb;
    if (!load_seed(s, &sb)) return fail("the point's seed does not read");
    for (SeedBlob& b : sb)
      if (b.tag == "melonds_state") state = std::move(b.bytes);
    if (state.empty()) return fail("the point's seed has no state");
  }
  fmt::Bytes patch, next;
  for (size_t p = from; p-- > 0;) {
    const PointRef& r = d.point_refs[idx[p]];
    if (!d.point_patch(r, &patch)) return fail("a point's pieces do not read");
    if (!fmt::patch_decode(state, patch.data(), patch.size(), r.info.state_len, &next))
      return fail("a point's patch does not decode against its base");
    state.swap(next);
    ++pl.patches;
  }
  const PointRef& r = d.point_refs[k];
  d.cache_k = k;
  d.cache_state = state;
  out->push_back(SeedBlob{"melonds_state", std::move(state)});
  out->push_back(SeedBlob{"layerc_session", r.lc});
  out->push_back(SeedBlob{"meta", r.meta});
  pl.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  d.last_load = pl;
  return true;
}

bool Reader::seek_to_seed(size_t k) {
  if (k >= d_->seeds.size()) return false;
  return seek(d_->seeds[k].ds_epoch, d_->seeds[k].next_n);
}

}  // namespace blt2::replay
