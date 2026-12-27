// app20/ui/sonan/ring.cpp -- see ring.h (Son An prototype, B12).
#include "ui/sonan/ring.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace blt2::ui::sonan {

namespace {

constexpr int kW = 256, kH = 192, kStackH = 384;

inline uint16_t to565(uint32_t p) { return uint16_t(((p >> 8) & 0xF800u) | ((p >> 5) & 0x07E0u) | ((p >> 3) & 0x001Fu)); }

// RGB565 -> ImGui RGBA32 (bytes R, G, B, A: the little-endian word 0xAABBGGRR), channels bit-replicated
inline uint32_t rgba_of565(uint16_t c) {
  const uint32_t r5 = c >> 11, g6 = (c >> 5) & 63u, b5 = c & 31u;
  const uint32_t r = (r5 << 3) | (r5 >> 2), g = (g6 << 2) | (g6 >> 4), b = (b5 << 3) | (b5 >> 2);
  return 0xFF000000u | (b << 16) | (g << 8) | r;
}

// 0xAARRGGBB (melonDS) -> RGBA32 bytes, opaque
inline uint32_t rgba_ofds(uint32_t p) { return 0xFF000000u | ((p & 0xFFu) << 16) | (p & 0xFF00u) | ((p >> 16) & 0xFFu); }

// The colour key of Pal8 at each coarseness level (RGB565 with the lowest 0..3 bits of every channel dropped); level 3
// has at most 4 x 8 x 4 = 128 keys, so a crop always fits by then.
constexpr uint16_t kPalMask[4] = {0xFFFFu, 0xF7DEu, 0xE79Cu, 0xC718u};
constexpr size_t kPalHeader = 4 + 256 * 2;   // u16 count, u16 level, 256 x u16 RGB565 palette, then tile*tile indices

// a tiny open-addressing set for the palette (1024 cells, cleared by generation)
struct PalHash {
  std::array<uint32_t, 1024> key{};   // (generation << 16) | colour key
  std::array<uint8_t, 1024> val{};
  uint32_t gen = 0;
  void clear() {
    if (++gen >= 0xFFFFu) {
      key.fill(0);
      gen = 1;
    }
  }
  // index of `k` or -1 if absent; `cell` gets the probe position
  int find(uint16_t k, size_t* cell) const {
    size_t h = (uint32_t(k) * 0x9E3779B1u) >> 22;
    const uint32_t want = (gen << 16) | k;
    while (true) {
      const uint32_t v = key[h];
      if (v == want) {
        *cell = h;
        return val[h];
      }
      if ((v >> 16) != gen) {
        *cell = h;
        return -1;
      }
      h = (h + 1) & 1023u;
    }
  }
};
PalHash g_pal;

bool env_on(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0 && std::strcmp(v, "off") != 0;
}
bool g_study = false;   // BLT2_SONAN_STUDY: colour count + 8x8 block reuse (codec study; costs CPU)

}  // namespace

const char* to_string(Fmt f) {
  switch (f) {
    case Fmt::Rgba: return "rgba";
    case Fmt::Rgb565: return "rgb565";
    case Fmt::Pal8: return "pal8";
  }
  return "?";
}

int Knobs::frames(int ms) const { return std::max(0, int(double(ms) / 1000.0 * fps() + 0.5)); }
int Knobs::cap() const { return std::max(1, std::max(pre() + post(), frames(alive_ms))); }
size_t Knobs::slot_bytes() const {
  const size_t px = size_t(tile) * size_t(tile);
  switch (fmt) {
    case Fmt::Rgba: return px * 4;
    case Fmt::Rgb565: return px * 2;
    case Fmt::Pal8: return kPalHeader + px;
  }
  return px * 4;
}

Knobs knobs_from_env() {
  Knobs k;
  if (const char* t = std::getenv("BLT2_SONAN_TILE"); t != nullptr && *t != '\0') {
    const int v = std::atoi(t);
    if (v >= 32 && v <= 192 && v % 8 == 0) k.tile = v;
  }
  if (const char* f = std::getenv("BLT2_SONAN_FPS"); f != nullptr && *f != '\0') {
    const int v = std::atoi(f);
    if (v == 60) k.step = 1;
    else if (v == 30) k.step = 2;
    else if (v == 20) k.step = 3;
    else if (v == 15) k.step = 4;
  }
  if (const char* m = std::getenv("BLT2_SONAN_FMT"); m != nullptr && *m != '\0') {
    if (!std::strcmp(m, "rgba")) k.fmt = Fmt::Rgba;
    else if (!std::strcmp(m, "rgb565")) k.fmt = Fmt::Rgb565;
    else if (!std::strcmp(m, "pal8")) k.fmt = Fmt::Pal8;
  }
  g_study = env_on("BLT2_SONAN_STUDY");
  return k;
}

void Recorder::configure(const Knobs& k) {
  reset();
  k_ = k;
  cap_ = k_.cap();
  slot_ = k_.slot_bytes();
  scratch_.reset(new uint16_t[size_t(k_.tile) * size_t(k_.tile)]);
}

void Recorder::reset() {
  for (Track& t : tr_) t = Track();
  n_clips_ = 0;
  recording_ = false;
  saw_round_end_ = false;
  saw_undecided_ = false;
  decided_ = false;
  round_end_gone_at_ = -1;
  invalid_frames_ = 0;
  have_rec_ = false;
  own_slot_ = 0;
  st_.bytes = 0;
}

void Recorder::begin_round() {
  const size_t peak = st_.bytes_peak;
  const int rounds = st_.rounds + 1;
  reset();
  st_ = Stats();
  st_.bytes_peak = peak;
  st_.rounds = rounds;
  recording_ = true;
}

void Recorder::observe(const uint32_t* top, const uint32_t* bottom, uint64_t ds_frame, const UiRamSnapshot& ram,
                       bool round_end, bool in_match, double now_s) {
  if (!in_match) {   // the match ended (or a menu outside it): nothing is kept
    if (st_.bytes != 0 || n_clips_ != 0 || recording_ || saw_round_end_) reset();
    have_frame_ = false;
    return;
  }
  if (round_end) {
    // the round-end screen: the clips are cut once and kept; nothing is recorded here (the RAM may still look like a
    // battle under the Results screen, so this also keeps a new round from starting before the screen goes)
    if (recording_) {
      finish_clips();
      recording_ = false;
    }
    saw_round_end_ = true;
    round_end_gone_at_ = -1;
    return;
  }
  if (saw_round_end_ && round_end_gone_at_ < 0) round_end_gone_at_ = now_s;
  if (round_end_gone_at_ >= 0 && now_s - round_end_gone_at_ > 10.0 && (st_.bytes != 0 || n_clips_ != 0)) {
    reset();   // the round-end screen went 10 s ago and no round started (The Result, menus): free the memory now
  }
  if (top == nullptr || bottom == nullptr || cap_ == 0) return;
  if (have_frame_ && ds_frame == last_frame_) return;   // no new DS frame (paused, stalled)
  if (have_frame_ && ds_frame < last_frame_) reset();   // a new session in the same match state
  have_frame_ = true;
  last_frame_ = ds_frame;
  if (!ram.valid) {
    ++invalid_frames_;
    // [SONAN-35] "recording must not stop early": a decided round's last second (the survivors' tail, a late death's +1 s)
    // is recorded even when the RAM view reads invalid for a frame (positions stay at their last crop centre)
    if (decided_ && recording_ && (!have_rec_ || ds_frame >= last_rec_ + uint64_t(std::max(1, k_.step)))) {
      record(top, bottom);
      last_rec_ = ds_frame;
      have_rec_ = true;
    }
    return;
  }
  // the battle view: the first one, the one after a round-end screen (the next round starts: the last round's clips
  // are freed here), or one after a long gap without a valid snapshot
  if (!recording_ || invalid_frames_ > 180) begin_round();
  invalid_frames_ = 0;
  own_slot_ = std::clamp(ram.own_slot, 0, kMaxPlayers - 1);
  // [SONAN2] the round is decided: a survivor's clip ends here (the owner's "last 8 s of the round"), not at the
  // Results screen 6 s later. Only a rise after a frame seen undecided counts (a stale word is ignored); dying tracks
  // go on to their +1 s (the later of the two), tracks never seen alive start no more. The cut itself is applied AFTER
  // the per-slot loop below: the deciding kill and the rise of the word often land in the same snapshot, and the victim
  // must still get its death edge (review R1). A kill read up to kDecideGrace DS frames after the rise (the word
  // read one frame early) also still counts as a death.
  if (!ram.decided) saw_undecided_ = true;
  const bool rise = ram.decided && saw_undecided_ && !decided_;
  const int n = std::clamp(ram.n_players, 0, kMaxPlayers);
  for (int s = 0; s < n; ++s) {
    const UiRamSlot& rs = ram.slot[size_t(s)];
    if (!rs.valid) continue;
    Track& t = tr_[size_t(s)];
    if (t.st == St::Off) {
      if (!rs.alive || decided_) continue;   // (decided_ = a rise on an EARLIER frame) never seen alive this round (a stale screen), or the round is decided: no track
      t.buf.reset(new (std::nothrow) uint8_t[size_t(cap_) * slot_]);
      if (!t.buf) continue;   // out of memory: this player gets no clip (summary: bytes)
      t.st = St::Alive;
      st_.bytes += size_t(cap_) * slot_;
      st_.bytes_peak = std::max(st_.bytes_peak, st_.bytes);
    }
    t.cpu = rs.kind == RamKind::Cpu;
    if (rs.visible) {
      t.cx = rs.x;
      t.cy = rs.y - 8;   // the cell centre is the bomber's feet; its sprite is ~24 px tall
    }
    if (t.st == St::Alive && !rs.alive) {
      t.st = St::Dying;
      t.death_count = int64_t(t.count);
      t.post_left = std::max(1, k_.post());
    } else if (t.st == St::Tail && !rs.alive && ds_frame - decided_frame_ <= kDecideGrace) {
      t.st = St::Dying;   // killed within a few frames after the decision was read: still a death, +1 s
      t.end_count = -1;
      t.death_count = int64_t(t.count);
      t.post_left = std::max(1, k_.post());
    } else if ((t.st == St::Dying || t.st == St::Frozen) && rs.alive && !decided_) {   // (after the decision the death clip stands)
      t.st = St::Alive;   // a respawn: the clip becomes the last death again
      t.death_count = -1;
    }
  }
  if (rise) {
    decided_ = true;
    decided_frame_ = ds_frame;
    st_.decided_at = st_.rec_frames;
    // [SONAN-35] every survivor goes on for the round-ending frame (the crop written by this very step) and post_ms after
    // it, then stops: post() + 1 crops in all, so all survivors end on the same recorded frame
    for (Track& t : tr_) {
      if (t.st != St::Alive) continue;
      t.st = St::Tail;
      t.end_count = int64_t(t.count);
      t.post_left = k_.post() + 1;
    }
  }
  if (!have_rec_ || ds_frame >= last_rec_ + uint64_t(std::max(1, k_.step))) {
    record(top, bottom);
    last_rec_ = ds_frame;
    have_rec_ = true;
  }
}

void Recorder::record(const uint32_t* top, const uint32_t* bottom) {
  const auto t0 = std::chrono::steady_clock::now();
  int any = 0;
  for (int s = 0; s < kMaxPlayers; ++s) {
    Track& t = tr_[size_t(s)];
    if (t.st != St::Alive && t.st != St::Dying && t.st != St::Tail) continue;
    encode(t, s, top, bottom);
    ++t.count;
    ++any;
    if (t.st == St::Dying && --t.post_left <= 0) t.st = St::Frozen;
    else if (t.st == St::Tail && --t.post_left <= 0) t.st = St::Cut;   // [SONAN-35] the survivors' last second is in
  }
  if (any == 0) return;
  if (decided_) ++st_.tail_frames;   // the round-ending frame's step and every one after it
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  ++st_.rec_frames;
  st_.tile_frames += uint64_t(any);
  st_.enc_us_sum += us;
  if (us > st_.enc_us_max) {
    st_.enc_us_max = us;
    st_.enc_max_at = st_.rec_frames;
  }
  st_.enc_over_1ms += us > 1000.0 ? 1u : 0u;
  st_.enc_over_4ms += us > 4000.0 ? 1u : 0u;
}

void Recorder::encode(Track& t, int /*s*/, const uint32_t* top, const uint32_t* bottom) {
  const int T = k_.tile;
  const int ox = std::clamp(t.cx - T / 2, 0, kW - T);
  const int oy = std::clamp(t.cy - T / 2, 0, kStackH - T);
  uint8_t* dst = t.buf.get() + size_t(t.count % uint64_t(cap_)) * slot_;
  auto row = [&](int y) { const int sy = oy + y; return sy < kH ? top + size_t(sy) * kW + ox : bottom + size_t(sy - kH) * kW + ox; };
  if (k_.fmt == Fmt::Rgba) {
    uint32_t* o = reinterpret_cast<uint32_t*>(dst);
    for (int y = 0; y < T; ++y) {
      const uint32_t* r = row(y);
      for (int x = 0; x < T; ++x) o[size_t(y) * T + x] = rgba_ofds(r[x]);
    }
  }
  uint16_t* c565 = k_.fmt == Fmt::Rgb565 ? reinterpret_cast<uint16_t*>(dst) : scratch_.get();
  if (k_.fmt != Fmt::Rgba || g_study) {
    for (int y = 0; y < T; ++y) {
      const uint32_t* r = row(y);
      uint16_t* o = c565 + size_t(y) * T;
      for (int x = 0; x < T; ++x) o[x] = to565(r[x]);
    }
  }
  const size_t px = size_t(T) * size_t(T);
  if (k_.fmt == Fmt::Pal8 || g_study) {
    uint16_t* pal = reinterpret_cast<uint16_t*>(dst + 4);
    uint8_t* idx = dst + kPalHeader;
    const bool store = k_.fmt == Fmt::Pal8;
    int level = 0, n = 0;
    for (; level < 4; ++level) {
      g_pal.clear();
      n = 0;
      bool ok = true;
      const uint16_t mask = kPalMask[level];
      for (size_t i = 0; i < px; ++i) {
        const uint16_t key = uint16_t(c565[i] & mask);
        size_t cell = 0;
        int v = g_pal.find(key, &cell);
        if (v < 0) {
          if (n == 256) {
            ok = false;
            break;
          }
          g_pal.key[cell] = (g_pal.gen << 16) | key;
          g_pal.val[cell] = uint8_t(n);
          if (store) pal[n] = c565[i];
          v = n++;
        }
        if (store) idx[i] = uint8_t(v);
      }
      if (level == 0) st_.pal_max_colours = std::max(st_.pal_max_colours, ok ? n : 257);
      if (ok || !store) break;
    }
    if (store) {
      if (level > 0) ++st_.pal_coarse;
      const uint16_t hdr[2] = {uint16_t(n), uint16_t(level)};
      std::memcpy(dst, hdr, sizeof hdr);
    }
  }
  if (g_study) {
    const bool same_origin = t.prev && t.ox == ox && t.oy == oy;
    if (t.prev && !same_origin) ++st_.origin_moves;
    if (!t.prev) t.prev.reset(new (std::nothrow) uint16_t[px]);
    if (t.prev) {
      if (same_origin) {
        for (int by = 0; by < T; by += 8) {
          for (int bx = 0; bx < T; bx += 8) {
            bool same = true;
            for (int y = 0; y < 8 && same; ++y) {
              same = std::memcmp(c565 + size_t(by + y) * T + bx, t.prev.get() + size_t(by + y) * T + bx, 16) == 0;
            }
            st_.blocks_same += same ? 1u : 0u;
            ++st_.blocks_total;
          }
        }
      }
      std::memcpy(t.prev.get(), c565, px * 2);
    }
  }
  t.ox = ox;
  t.oy = oy;
}

void Recorder::finish_clips() {
  n_clips_ = 0;
  // [SONAN-35] the survivors' clips share one span: they all end on the same recorded frame (the Tail's last one, or the
  // last frame of the battle view when no decision was seen), so cutting them to the shortest one gives every survivor
  // the same first and the same last crop. A death clip keeps its own window (7 s before + 1 s after the death).
  int common = 0;
  for (int s = 0; s < kMaxPlayers; ++s) {
    const Track& t = tr_[size_t(s)];
    if (t.st == St::Off || t.count == 0) continue;
    if ((t.st == St::Dying || t.st == St::Frozen) && t.death_count >= 0) continue;
    const int f = int(std::min<uint64_t>(t.count, uint64_t(cap_)));
    common = common == 0 ? f : std::min(common, f);
  }
  for (int s = 0; s < kMaxPlayers; ++s) {
    const Track& t = tr_[size_t(s)];
    if (t.st == St::Off || t.count == 0) continue;
    ClipInfo ci;
    ci.slot = s;
    ci.died = (t.st == St::Dying || t.st == St::Frozen) && t.death_count >= 0;
    ci.frames = ci.died ? int(std::min<uint64_t>(t.count, uint64_t(cap_))) : common;
    const int64_t start = int64_t(t.count) - ci.frames;
    if (ci.died) ci.death_at = int(std::clamp<int64_t>(t.death_count - start, 0, ci.frames - 1));
    else if (t.end_count >= 0) ci.end_at = int(std::clamp<int64_t>(t.end_count - start, 0, ci.frames - 1));
    ci.cpu = t.cpu;
    clip_[size_t(n_clips_++)] = ci;
  }
}

void Recorder::decode(int c, int i, uint32_t* rgba) const {
  if (c < 0 || c >= n_clips_) return;
  const ClipInfo& ci = clip_[size_t(c)];
  const Track& t = tr_[size_t(ci.slot)];
  if (!t.buf || ci.frames <= 0) return;
  i = std::clamp(i, 0, ci.frames - 1);
  const uint64_t abs = t.count - uint64_t(ci.frames) + uint64_t(i);
  const uint8_t* src = t.buf.get() + size_t(abs % uint64_t(cap_)) * slot_;
  const size_t px = size_t(k_.tile) * size_t(k_.tile);
  switch (k_.fmt) {
    case Fmt::Rgba:
      std::memcpy(rgba, src, px * 4);
      break;
    case Fmt::Rgb565: {
      const uint16_t* s = reinterpret_cast<const uint16_t*>(src);
      for (size_t p = 0; p < px; ++p) rgba[p] = rgba_of565(s[p]);
      break;
    }
    case Fmt::Pal8: {
      uint16_t hdr[2];
      std::memcpy(hdr, src, sizeof hdr);
      std::array<uint32_t, 256> lut{};
      const uint16_t* pal = reinterpret_cast<const uint16_t*>(src + 4);
      for (int k = 0; k < std::min<int>(hdr[0], 256); ++k) lut[size_t(k)] = rgba_of565(pal[k]);
      const uint8_t* idx = src + kPalHeader;
      for (size_t p = 0; p < px; ++p) rgba[p] = lut[idx[p]];
      break;
    }
  }
}

std::string Recorder::summary() const {
  char b[768];
  std::string clips;
  for (int i = 0; i < n_clips_; ++i) {
    char c[48];
    std::snprintf(c, sizeof c, "%s%d:%s%d", i ? " " : "", clip_[size_t(i)].slot, clip_[size_t(i)].died ? "d" : "a",
                  clip_[size_t(i)].frames);
    clips += c;
  }
  const double mib = 1.0 / (1024.0 * 1024.0);
  std::snprintf(b, sizeof b,
                "round %d: tile %d fmt %s fps %.1f cap %d slot %zu B; clips %d [%s]; ring %.1f MiB (peak %.1f); "
                "%llu rec frames (decided at %llu, %llu since), %llu crops, enc avg %.0f us max %.0f us (frame %llu; %llu > 1 ms, %llu > 4 ms) per recorded "
                "frame; colours max %d%s, coarse %llu; "
                "study %s (same 8x8 blocks %.1f%% of %llu, origin moved %llu)",
                st_.rounds, k_.tile, to_string(k_.fmt), k_.fps(), cap_, slot_, n_clips_, clips.c_str(), double(st_.bytes) * mib,
                double(st_.bytes_peak) * mib, (unsigned long long)st_.rec_frames, (unsigned long long)st_.decided_at, (unsigned long long)st_.tail_frames, (unsigned long long)st_.tile_frames,
                st_.rec_frames ? st_.enc_us_sum / double(st_.rec_frames) : 0.0, st_.enc_us_max,
                (unsigned long long)st_.enc_max_at, (unsigned long long)st_.enc_over_1ms, (unsigned long long)st_.enc_over_4ms,
                st_.pal_max_colours,
                st_.pal_max_colours > 256 ? " (>256)" : "", (unsigned long long)st_.pal_coarse, g_study ? "on" : "off",
                st_.blocks_total ? 100.0 * double(st_.blocks_same) / double(st_.blocks_total) : 0.0,
                (unsigned long long)st_.blocks_total, (unsigned long long)st_.origin_moves);
  return b;
}

}  // namespace blt2::ui::sonan
