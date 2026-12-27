// app20/session/durum.cpp -- see durum.h ([DURUM-CEKIRDEK], docs/v36/DURUM-CEKIRDEK.md).
#include "session/durum.h"

#include "NDS.h"
#include "Savestate.h"

#include "adapter.h"
#include "wm_layer.h"   // layer C: old or clean (BLT2_WM_LAYER)
#include "wm_net.h"
#include "session/durum_app.h"
#include "session/durum_box.h"
#include "app/perf_line.h"   // [3.6 DURUM-CIHAZ] the [perf] lines (device trials)
#include "session/state_guard.h"
#include "session/v22_ram.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

namespace blt2::session::durum_rt {

namespace {

using clk = std::chrono::steady_clock;
namespace dz = blt2::session::durum;

constexpr uint32_t kSceneBattle = 0x18u, kSceneResults = 0x13u;   // R and J (E-DURUM-TASARIM §1.1)
constexpr uint32_t kSlotTable = 0x02137584u;   // tests (spoil): 8 x u32 -> bomber object (ram_view.cpp)
// [DURUM-YOLLAR H-282] sets kept for handing again after a load: the relay's 1-minute cap (ruling 287; SYNC_CAP_SETS 3590,
// seed_wire.rs) plus a margin, 70 s of sets. A newcomer may load its J up to that cap after J; a shorter ring refused the
// late loads ("the sets since J are not all here any more"). About 4,200 x (8 records x 32 B + ~70 B) = 1.4 MB per station.
constexpr size_t kRingMax = 4200;
constexpr uint32_t kExtraPerPresent = 8;   // catch-up frames per present after a load (the handed-again sets)
constexpr uint32_t kPollFrames = 6;        // test entry: the folder is looked at every 6 frames
constexpr size_t kMaxQueued = 8;           // containers waiting for the worker (a sender cannot pile up memory)

double ms_since(clk::time_point a) { return std::chrono::duration<double, std::milli>(clk::now() - a).count(); }

bool read_file(const std::string& path, std::vector<uint8_t>* out, size_t cap) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  out->clear();
  uint8_t b[65536];
  size_t k;
  bool ok = true;
  while ((k = std::fread(b, 1, sizeof b, f)) > 0) {
    if (out->size() + k > cap) {
      ok = false;
      break;
    }
    out->insert(out->end(), b, b + k);
  }
  std::fclose(f);
  return ok;
}
bool write_file(const std::string& path, const std::vector<uint8_t>& b) {
  const std::string tmp = path + ".tmp";
  FILE* f = std::fopen(tmp.c_str(), "wb");
  if (!f) return false;
  const bool ok = std::fwrite(b.data(), 1, b.size(), f) == b.size();
  std::fclose(f);
  return ok && std::rename(tmp.c_str(), path.c_str()) == 0;
}

// The cart's save memory inside a state (the NDCS section: CartCommon + CartRetail, state_guard.cpp sec_ndcs). false =
// not found / not of this layout (the caller then leaves the state as it is).
bool cart_save_span(const std::vector<uint8_t>& st, size_t* off, size_t* len) {
  const size_t n = st.size();
  auto rd32 = [&](size_t o) { return uint32_t(st[o]) | uint32_t(st[o + 1]) << 8 | uint32_t(st[o + 2]) << 16 | uint32_t(st[o + 3]) << 24; };
  if (n < 16 || std::memcmp(st.data(), "MELN", 4) != 0) return false;
  size_t o = 0x10;
  while (o + 16 <= n) {
    const uint32_t l = rd32(o + 4);
    if (l < 16 || l > n - o) return false;
    if (std::memcmp(st.data() + o, "NDCS", 4) == 0) {
      const size_t d = o + 16 + 1 + 4 + 4 + 1 + 8 + 4 + 1;   // ResetState, CmdEncMode, DataEncMode, DSiMode, ROMCmd, ROMAddr, SPISelected
      if (d + 4 > o + l) return false;
      const uint32_t sram = rd32(d);
      if (sram > o + l - (d + 4)) return false;
      *off = d + 4;
      *len = sram;
      return true;
    }
    o += l;
  }
  return false;
}

struct Key {
  uint32_t e = 0, n = 0;
};
bool key_less(const Key& a, const Key& b) { return a.e != b.e ? a.e < b.e : a.n < b.n; }

// ── the worker (both sides; one thread) ──
struct CaptureJob {
  dz::Point point = dz::Point::J;
  Key key;
  std::vector<uint8_t> raw;
  std::string layerc, meta;
  std::vector<uint8_t> app;   // [3.6 DURUM-UYGULAMA] the app blob (J only; empty = none)
  double emu_ms = 0;   // what the capture cost the emulation thread
};
struct Ready {   // an opened J (joiner side)
  Key key;
  dz::Opened o;
  std::string file;
  double open_ms = 0;
  size_t bytes = 0;
};
struct Stats {
  // host
  uint64_t caps_r = 0, caps_j = 0, caps_skipped = 0, built = 0, build_fail = 0;
  double emu_ms_max = 0, emu_ms_sum = 0, work_ms_max = 0;
  size_t full_bytes_last = 0, delta_bytes_last = 0, full_bytes_max = 0, delta_bytes_max = 0;
  // joiner
  uint64_t offered = 0, refused = 0, bases = 0, opened = 0, loads = 0, load_fail = 0, restored = 0, too_late = 0, refed = 0;
  double open_ms_max = 0, load_ms_max = 0, load_ms_last = 0;
  std::string last_refusal, last_load;
  uint32_t load_e = 0, load_n = 0;   // [3.6 DURUM-UYGULAMA] the newest load's key
  uint64_t app_blobs = 0, app_restored = 0, app_refused = 0;   // [3.6 DURUM-UYGULAMA] built into Js / put back / refused
  // [G-SUNUCU-NOKTA] host: replay points built / failed, the newest one's size and build time; player: point chains opened
  uint64_t points_built = 0, points_fail = 0, chains = 0;
  size_t point_bytes_last = 0, point_bytes_max = 0;
  double point_ms_max = 0;
};
std::atomic<bool> points_wanted{false};   // [G-SUNUCU-NOKTA] set_points_wanted

class Worker {
 public:
  void start() {
    if (th_.joinable()) return;
    stop_ = false;
    th_ = std::thread([this] { run(); });
  }
  void stop() {
    {
      std::lock_guard<std::mutex> l(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
  }
  bool capture(CaptureJob j) {
    std::lock_guard<std::mutex> l(mu_);
    if (caps_.size() >= kMaxQueued) return false;
    caps_.push_back(std::move(j));
    cv_.notify_all();
    return true;
  }
  bool offer(std::vector<uint8_t> b, std::string name) {
    std::lock_guard<std::mutex> l(mu_);
    ++st_.offered;
    if (offers_.size() >= kMaxQueued || b.size() > dz::kCapFullBytes) {
      ++st_.refused;
      st_.last_refusal = b.size() > dz::kCapFullBytes ? "larger than any container may be" : "too many waiting";
      return false;
    }
    offers_.emplace_back(std::move(b), std::move(name));
    cv_.notify_all();
    return true;
  }
  // [G-SUNUCU-NOKTA] a server replay's point chain (the full one first): opened in turn, the last becomes a Ready
  bool offer_chain(std::vector<std::vector<uint8_t>> c) {
    std::lock_guard<std::mutex> l(mu_);
    size_t bytes = 0;
    for (const auto& b : c) bytes += b.size();
    if (c.empty() || c.size() > 64 || bytes > 64u * dz::kCapFullBytes || !chains_.empty()) {
      ++st_.refused;
      st_.last_refusal = "a point chain that cannot be taken";
      return false;
    }
    chains_.push_back(std::move(c));
    cv_.notify_all();
    return true;
  }
  void set_expect(const dz::Expect& e, bool blank_cart, uint32_t engine_flags) {
    std::lock_guard<std::mutex> l(mu_);
    want_ = e;
    blank_cart_ = blank_cart;
    engine_flags_ = engine_flags;
  }
  void set_out_dir(const std::string& d) {
    std::lock_guard<std::mutex> l(mu_);
    out_dir_ = d;
  }
  bool take_ready(Ready* r) {
    std::lock_guard<std::mutex> l(mu_);
    if (ready_.empty()) return false;
    *r = std::move(ready_.front());
    ready_.pop_front();
    return true;
  }
  bool latest(Latest* out) {
    std::lock_guard<std::mutex> l(mu_);
    if (lat_.base.empty() && lat_.delta.empty()) return false;
    *out = lat_;
    return true;
  }
  uint64_t latest_serial() {
    std::lock_guard<std::mutex> l(mu_);
    return lat_serial_;
  }
  Stats stats() {
    std::lock_guard<std::mutex> l(mu_);
    return st_;
  }
  template <typename F>
  void with_stats(F f) {
    std::lock_guard<std::mutex> l(mu_);
    f(st_);
  }

 private:
  void run() {
    for (;;) {
      CaptureJob cj;
      std::pair<std::vector<uint8_t>, std::string> of;
      std::vector<std::vector<uint8_t>> ch;
      bool have_c = false, have_o = false, have_ch = false;
      {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [this] { return stop_ || !caps_.empty() || !offers_.empty() || !chains_.empty(); });
        if (stop_) return;
        if (!caps_.empty()) {
          cj = std::move(caps_.front());
          caps_.pop_front();
          have_c = true;
        } else if (!offers_.empty()) {
          of = std::move(offers_.front());
          offers_.pop_front();
          have_o = true;
        } else {
          ch = std::move(chains_.front());
          chains_.pop_front();
          have_ch = true;
        }
      }
      if (have_c) build(std::move(cj));
      if (have_o) open(std::move(of.first), of.second);
      if (have_ch) open_chain(std::move(ch));
    }
  }

  // host: R = a new base (a full container); J = a delta against the base (a full one when there is none yet)
  void build(CaptureJob j) {
    const clk::time_point t0 = clk::now();
    dz::Expect w;
    bool blank;
    uint32_t ef;
    std::string dir;
    {
      std::lock_guard<std::mutex> l(mu_);
      w = want_;
      blank = blank_cart_;
      ef = engine_flags_;
      dir = out_dir_;
    }
    dz::Header h;
    h.point = j.point;
    h.ds_epoch = j.key.e;
    h.n = j.key.n;
    if (blank) {   // H-265: the host's own save memory does not travel
      size_t off = 0, len = 0;
      if (cart_save_span(j.raw, &off, &len)) {
        std::memset(j.raw.data() + off, 0, len);
        h.flags |= dz::kFlagCartSaveBlank;
      }
    }
    h.state_len = uint32_t(j.raw.size());
    h.state_sha = dz::sha256(j.raw.data(), j.raw.size());
    h.ss_major = SAVESTATE_MAJOR;
    h.ss_minor = SAVESTATE_MINOR;
    h.engine_flags = ef;
    h.static_id = w.static_id;
    h.class_id = w.class_id;
    h.game_sha1 = w.game_sha1;
    const std::vector<uint8_t> lc(j.layerc.begin(), j.layerc.end());
    std::vector<uint8_t> meta(j.meta.begin(), j.meta.end());
    const bool delta = j.point == dz::Point::J && !base_raw_.empty() && base_key_.e == j.key.e;
    h.kind = delta ? dz::Kind::Delta : dz::Kind::Full;
    if (delta) {
      h.base_epoch = base_key_.e;
      h.base_n = base_key_.n;
      h.base_sha = base_sha_;
    }
    std::vector<dz::BlobIn> blobs = {{dz::Tag::State, delta ? dz::Codec::ZstdPatch : dz::Codec::Zstd, 1, &j.raw},
                                     {dz::Tag::LayerC, dz::Codec::Raw, 1, &lc},
                                     {dz::Tag::Meta, dz::Codec::Raw, 1, &meta}};
    if (!j.app.empty() && j.app.size() <= dz::kCapAppBlob)   // [3.6 DURUM-UYGULAMA] H-146: the card and the bets
      blobs.push_back({dz::Tag::App, dz::Codec::Zstd, durum_app::kVersion, &j.app});
    const auto with_head = [&j](const dz::Header& hh, const std::vector<dz::BlobIn>& bb) {   // [3.7 X-GUVENLIK] the header's digest
      const std::string t = j.meta + dz::kHeadKey + " " + dz::head_digest(hh, bb) + "\n";
      return std::vector<uint8_t>(t.begin(), t.end());
    };
    meta = with_head(h, blobs);
    std::vector<uint8_t> out;
    std::string err;
    const bool ok = dz::build(h, blobs, delta ? &base_raw_ : nullptr, &out, &err);
    const double ms = ms_since(t0);
    // [G-SUNUCU-NOKTA] the replay point: the same round start as a delta against the previous one (the server replay's
    // round points keep it instead of a second full state; docs/v36/G-SUNUCU-NOKTA.md). Only while the uploader's server
    // keeps points, and only against an earlier round start of the same session.
    std::vector<uint8_t> pout;
    double pms = 0;
    bool pfail = false;
    if (ok && j.point == dz::Point::R && points_wanted.load() && !base_raw_.empty() && base_key_.e == j.key.e && base_key_.n < j.key.n) {
      const clk::time_point tp = clk::now();
      dz::Header hp = h;
      hp.kind = dz::Kind::Delta;
      hp.base_epoch = base_key_.e;
      hp.base_n = base_key_.n;
      hp.base_sha = base_sha_;
      std::vector<dz::BlobIn> pb = {{dz::Tag::State, dz::Codec::ZstdPatch, 1, &j.raw},
                                    {dz::Tag::LayerC, dz::Codec::Raw, 1, &lc},
                                    {dz::Tag::Meta, dz::Codec::Raw, 1, &meta}};
      meta = with_head(hp, pb);
      std::string perr;
      if (!dz::build(hp, pb, &base_raw_, &pout, &perr)) {
        pout.clear();
        pfail = true;
        std::fprintf(stderr, "[durum] host: replay point %u/%u FAILED: %s\n", j.key.e, j.key.n, perr.c_str());
      }
      pms = ms_since(tp);
      if (!pout.empty())
        std::fprintf(stderr, "[durum] host: replay point %u/%u: %zu bytes against %u/%u, %.1f ms on the worker\n", j.key.e, j.key.n,
                     pout.size(), base_key_.e, base_key_.n, pms);
    }
    char name[96];
    std::snprintf(name, sizeof name, "%s_e%u_n%u.b2dz", j.point == dz::Point::R ? "R" : "J", j.key.e, j.key.n);
    {
      std::lock_guard<std::mutex> l(mu_);
      st_.work_ms_max = std::max(st_.work_ms_max, ms);
      if (!ok) {
        ++st_.build_fail;
      } else {
        ++st_.built;
        ++lat_serial_;
        if (!j.app.empty()) ++st_.app_blobs;
        if (h.kind == dz::Kind::Full) {
          st_.full_bytes_last = out.size();
          st_.full_bytes_max = std::max(st_.full_bytes_max, out.size());
        } else {
          st_.delta_bytes_last = out.size();
          st_.delta_bytes_max = std::max(st_.delta_bytes_max, out.size());
        }
        if (j.point == dz::Point::R) {
          lat_.base = out;
          lat_.base_epoch = j.key.e;
          lat_.base_n = j.key.n;
          lat_.delta.clear();
          lat_.point = std::move(pout);   // [G-SUNUCU-NOKTA] empty when not built
          lat_.point_epoch = j.key.e;
          lat_.point_n = j.key.n;
          if (!lat_.point.empty()) {
            ++st_.points_built;
            st_.point_bytes_last = lat_.point.size();
            st_.point_bytes_max = std::max(st_.point_bytes_max, lat_.point.size());
            st_.point_ms_max = std::max(st_.point_ms_max, pms);
          }
          if (pfail) ++st_.points_fail;
        } else {
          lat_.delta = out;
          lat_.delta_epoch = j.key.e;
          lat_.delta_n = j.key.n;
        }
      }
    }
    std::fprintf(stderr, "[durum] host: %s container %s %s: %zu bytes (state %zu raw%s), %.1f ms on the worker, %.2f ms on the "
                         "emulation thread%s%s\n",
                 h.kind == dz::Kind::Full ? "full" : "delta", j.point == dz::Point::R ? "R" : "J", name + 2, out.size(),
                 j.raw.size(), (h.flags & dz::kFlagCartSaveBlank) ? ", cart save blanked" : "", ms, j.emu_ms,
                 ok ? "" : ": FAILED ", ok ? "" : err.c_str());
    if (ok)   // [3.6 DURUM-CIHAZ] H-284 (the capture frame) and H-295 (memory) on a device: one line per container, on the worker
      perf::line("durum_capture", "point=%s key=%u/%u emu_ms=%.2f work_ms=%.1f bytes=%zu kind=%s", j.point == dz::Point::R ? "R" : "J",
                 j.key.e, j.key.n, j.emu_ms, ms, out.size(), h.kind == dz::Kind::Full ? "full" : "delta");
    if (ok && !dir.empty()) {   // the test entry: a folder another station reads (BLT2_DURUM_TEST_IN)
      const std::string base_name = delta ? std::string("R_e") + std::to_string(base_key_.e) + "_n" + std::to_string(base_key_.n) + ".b2dz" : "-";
      if (write_file(dir + "/" + name, out)) {
        FILE* f = std::fopen((dir + "/index.txt").c_str(), "a");
        if (f) {
          std::fprintf(f, "%s %u %u %s %s\n", j.point == dz::Point::R ? "R" : "J", j.key.e, j.key.n, name, base_name.c_str());
          std::fclose(f);
        }
      }
    }
    if (j.point == dz::Point::R && ok) {   // the base for the next deltas (the raw state as sent: blanked if blanked)
      base_raw_ = std::move(j.raw);
      base_sha_ = h.state_sha;
      base_key_ = j.key;
    }
  }

  // joiner: a full container becomes the held base; a J (full or delta) is opened against it and queued for the load
  void open(std::vector<uint8_t> b, const std::string& name) {
    const clk::time_point t0 = clk::now();
    dz::Expect w;
    {
      std::lock_guard<std::mutex> l(mu_);
      w = want_;
    }
    dz::Header h;
    std::string err;
    w.need_head = true;   // [3.7 X-GUVENLIK] a room's containers are made by this same build
    bool ok = dz::check_header(b.data(), b.size(), w, &h, &err);
    dz::Opened o;
    if (ok) ok = dz::open(b.data(), b.size(), w, h.kind == dz::Kind::Delta ? &jbase_raw_ : nullptr, &o, &err);
    const double ms = ms_since(t0);
    std::lock_guard<std::mutex> l(mu_);
    st_.open_ms_max = std::max(st_.open_ms_max, ms);
    if (!ok) {
      ++st_.refused;
      st_.last_refusal = err;
      std::fprintf(stderr, "[durum] joiner: container %s refused: %s\n", name.c_str(), err.c_str());
      return;
    }
    if (o.h.point == dz::Point::R) {   // a base (R is always sent full)
      if (o.h.kind != dz::Kind::Full) {
        ++st_.refused;
        st_.last_refusal = "a round start that is not a full state";
        return;
      }
      jbase_raw_ = std::move(o.state);
      ++st_.bases;
      std::fprintf(stderr, "[durum] joiner: base %s held (set %u/%u, %zu bytes, opened in %.1f ms)\n", name.c_str(), o.h.ds_epoch,
                   o.h.n, b.size(), ms);
      perf::line("durum_open", "point=R key=%u/%u open_ms=%.1f bytes=%zu", o.h.ds_epoch, o.h.n, ms, b.size());   // [DURUM-CIHAZ]
      return;
    }
    ++st_.opened;
    Ready r;
    r.key = Key{o.h.ds_epoch, o.h.n};
    r.file = name;
    r.open_ms = ms;
    r.bytes = b.size();
    r.o = std::move(o);
    std::fprintf(stderr, "[durum] joiner: J %s ready (set %u/%u, %zu bytes, opened in %.1f ms)\n", name.c_str(), r.key.e, r.key.n,
                 b.size(), ms);
    perf::line("durum_open", "point=J key=%u/%u open_ms=%.1f bytes=%zu", r.key.e, r.key.n, ms, b.size());   // [DURUM-CIHAZ]
    while (ready_.size() >= 2) ready_.pop_front();   // only the newest J matters
    ready_.push_back(std::move(r));
  }

  // [G-SUNUCU-NOKTA] a server replay's point: the full container, then each delta against the state before it; every
  // container checked as a newcomer's (identity, caps, the blobs' and the state's SHA-256). The last becomes the Ready the
  // rebuild loads (a round start: its layer C text and meta are at that set, as a J's are at its).
  void open_chain(std::vector<std::vector<uint8_t>> ch) {
    const clk::time_point t0 = clk::now();
    dz::Expect w;
    {
      std::lock_guard<std::mutex> l(mu_);
      w = want_;
    }
    std::vector<uint8_t> raw;
    dz::Opened o;
    std::string err;
    bool ok = true;
    size_t bytes = 0;
    for (size_t i = 0; ok && i < ch.size(); ++i) {
      dz::Header h;
      ok = dz::check_header(ch[i].data(), ch[i].size(), w, &h, &err);
      if (ok && (h.point != dz::Point::R || (i == 0) != (h.kind == dz::Kind::Full))) {
        ok = false;
        err = i == 0 ? "the chain does not start with a full round start" : "a chain link that is not a round-start delta";
      }
      if (ok && i > 0 && (h.base_epoch != o.h.ds_epoch || h.base_n != o.h.n)) {
        ok = false;
        err = "a chain link names another base";
      }
      dz::Opened oi;
      if (ok) ok = dz::open(ch[i].data(), ch[i].size(), w, i > 0 ? &raw : nullptr, &oi, &err);
      if (ok) {
        raw = oi.state;
        o = std::move(oi);
        bytes += ch[i].size();
      }
    }
    const double ms = ms_since(t0);
    std::lock_guard<std::mutex> l(mu_);
    st_.open_ms_max = std::max(st_.open_ms_max, ms);
    if (!ok) {
      ++st_.refused;
      st_.last_refusal = "replay point: " + err;
      std::fprintf(stderr, "[durum] replay point chain refused: %s\n", err.c_str());
      return;
    }
    ++st_.chains;
    ++st_.opened;
    Ready r;
    r.key = Key{o.h.ds_epoch, o.h.n};
    r.file = "point";
    r.open_ms = ms;
    r.bytes = bytes;
    r.o = std::move(o);
    std::fprintf(stderr, "[durum] replay point %u/%u ready: %zu containers, %zu bytes, opened in %.1f ms\n", r.key.e, r.key.n, ch.size(),
                 bytes, ms);
    perf::line("durum_open", "point=P key=%u/%u open_ms=%.1f bytes=%zu chain=%zu", r.key.e, r.key.n, ms, bytes, ch.size());
    ready_.clear();
    ready_.push_back(std::move(r));
  }

  std::mutex mu_;
  std::condition_variable cv_;
  std::thread th_;
  bool stop_ = false;
  std::deque<std::vector<std::vector<uint8_t>>> chains_;   // [G-SUNUCU-NOKTA]
  std::deque<CaptureJob> caps_;
  std::deque<std::pair<std::vector<uint8_t>, std::string>> offers_;
  std::deque<Ready> ready_;
  dz::Expect want_;
  bool blank_cart_ = false;
  uint32_t engine_flags_ = 0;
  std::string out_dir_;
  Latest lat_;
  uint64_t lat_serial_ = 0;   // [3.6 DURUM-UYGULAMA] one per container built
  Stats st_;
  // host (worker only)
  std::vector<uint8_t> base_raw_;
  dz::Sha256 base_sha_{};
  Key base_key_;
  // joiner (worker only)
  std::vector<uint8_t> jbase_raw_;
};

struct RingSet {
  uint32_t e = 0, n = 0;
  uint16_t bitmap = 0, dl = 0;
  std::vector<uint8_t> data;
};

struct Rt {
  bool forced = false, forced_on = false;   // set_enabled
  bool on = false;
  Begin b;
  replay_rt::Env env;
  // The emulation thread's own reference (begin/frame_end/reset use it without a lock: only that thread sets it).
  std::shared_ptr<Worker> worker;
  uint32_t scene = 0xFFFFFFFFu;
  std::deque<RingSet> ring;
  // host
  uint64_t j_count = 0;
  // joiner (test entry and offer())
  std::string test_in, test_out;
  std::set<std::string> seen_files;
  std::set<uint64_t> join_ordinals;   // empty = every J
  bool join_all = true;
  uint64_t j_seen = 0;
  uint32_t poll_frame = 0;
  bool have_ready = false;
  Ready ready;
  bool spoil = false, spoil_pending = false;
  uint64_t spoils = 0;
  std::string fault;          // tests: guard | ram | layerc | none, for this load attempt
  std::vector<std::string> faults;   // BLT2_DURUM_TEST_FAULT: a comma list, one per load attempt in turn
  uint64_t attempts = 0;
  // H-265 joiner rule: own (default: the measured result, report §7) | host | blank | file. The host's rule:
  // BLT2_DURUM_CART_SEND, default blank (the host's save, with its profile names, never leaves the host); "asis" sends it.
  std::string cart = "own";
  std::vector<uint8_t> cart_file;   // tests ("file:PATH"): another station's save, as a newcomer's own save would be
  std::string engine_rule;    // keep | round | session | flip (tests: every load runs the other engine)
  bool capture = false;       // the host; tests: a member too (BLT2_DURUM_TEST_CAPTURE=1, a self-load of its own seat)
  bool interp_now = false;    // the fallback runs
  bool interp_until_round = false;
  uint32_t extra = 0;
  uint64_t frames_after_load = 0;
};
Rt g;

// [3.6 DURUM-UYGULAMA] the app's side (any thread): the app part for the host's Js, the one that came with a load, the OK hold
std::mutex app_mu;
std::string app_part;              // the bets' board text the app set last
bool loaded_part_new = false;      // a load brought one that the app has not taken
std::string loaded_part;
uint32_t loaded_tracker = 0;      // the karne tracker serial right after the restore (0 = the card was refused)
std::atomic<bool> ok_hold_on{false};
std::atomic<uint64_t> ready_ok_key{0};   // [DURUM-YOLLAR] allow_ready

// The seams offer() and latest() may run on any thread (DURUM-ROLE: a relay or network thread), also while the emulation
// thread runs begin() or reset(). They never read g.worker (the emulation thread replaces and destroys it): they read this
// copy under seam_mu and keep the Worker alive for the call. begin() publishes it after the worker started; reset() takes
// it away before it stops the worker. A call that comes after reset() or before begin() finished gets false.
std::mutex seam_mu;
std::shared_ptr<Worker> seam_worker;

std::shared_ptr<Worker> seam() {
  std::lock_guard<std::mutex> l(seam_mu);
  return seam_worker;
}

// tests (BLT2_DURUM_TEST_SEAM=1): another thread calls the seams from begin() until the end of the next reset(), so the
// session's start and end meet seam calls in flight: latest() every 1 ms (every 20 ms once it hands containers: a copy is
// ~1.5 MB), offer() with a junk container the worker refuses every 50 ms. Heap thread, never destroyed: a process that
// exits without reset() must not abort on a joinable std::thread.
std::atomic<bool> hammer_stop{false};
std::thread* hammer = nullptr;
std::atomic<uint64_t> hammer_calls{0}, hammer_true{0};

void hammer_start() {
  const char* s = std::getenv("BLT2_DURUM_TEST_SEAM");
  if (hammer || !s || *s != '1') return;
  hammer_stop = false;
  hammer = new std::thread([] {
    const std::vector<uint8_t> junk(64, 0xA5);
    bool had = false;
    for (uint64_t i = 0; !hammer_stop.load(); ++i) {
      if (!had || i % 20 == 0) {
        Latest l;
        had = durum_rt::latest(&l);
        ++hammer_calls;
        hammer_true += had ? 1 : 0;
      }
      if (i % 50 == 0) {
        ++hammer_calls;
        hammer_true += durum_rt::offer(junk) ? 1 : 0;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
}

void hammer_join() {
  if (!hammer) return;
  hammer_stop = true;
  hammer->join();
  delete hammer;
  hammer = nullptr;
  std::fprintf(stderr, "[durum] test: seam calls from another thread %llu (%llu answered true), joined after reset\n",
               (unsigned long long)hammer_calls.load(), (unsigned long long)hammer_true.load());
}

uint32_t rd32(uint32_t a) {
  const melonDS::NDS* n = g.env.nds;
  if (!n) return 0;
  uint32_t v;
  std::memcpy(&v, n->MainRAM + (a & n->MainRAMMask & ~3u), 4);
  return v;
}

void on_set(const wmnet::DsSet& s) {
  RingSet r;
  r.e = s.ds_epoch;
  r.n = s.n;
  r.bitmap = s.recv_bitmap;
  r.dl = s.data_len;
  r.data = s.data;
  g.ring.push_back(std::move(r));
  while (g.ring.size() > kRingMax) g.ring.pop_front();
}

// [DURUM-CIHAZ H-264, H-286] "keep" on every architecture: the x86-64 JIT and interpreter were measured on the Windows VM
// after loads of arm64 states (round points, the in-place seeds of a newcomer's loads) and the Mac after loads of x86-64
// states (the VM's round index): 0 differences on every set (docs/v36/DURUM-CIHAZ.md §3). "session" stays selectable.
std::string default_engine_rule() { return "keep"; }

// ── host: a capture at J or R ──
void capture(dz::Point point, const Key& k) {
#if BLT2_LAYERC_REPLAY
  const clk::time_point t0 = clk::now();
  const std::string lc = WM_C(session_save)();
  std::vector<uint8_t> lb(lc.begin(), lc.end());
  // layer C exactly at the mark (REPLAY-IDX's rule): else this boundary gives no state (a frame that consumed two sets)
  if (lc.empty() || dz::meta_get(lb, "next_n") != std::to_string(uint64_t(k.n) + 1u) || dz::meta_get(lb, "bind_epoch") != std::to_string(k.e)) {
    g.worker->with_stats([](Stats& s) { ++s.caps_skipped; });
    std::fprintf(stderr, "[durum] host: no state at %s %u/%u (layer C is not at the mark)\n", point == dz::Point::R ? "R" : "J", k.e, k.n);
    return;
  }
  CaptureJob j;
  j.point = point;
  j.key = k;
  j.layerc = lc;
  std::string err;
  if (!wp2_state_save_mem(&j.raw, &err)) {
    std::fprintf(stderr, "[durum] host: state save failed: %s\n", err.c_str());
    return;
  }
  char meta[512];
  std::snprintf(meta, sizeof meta, "blt2-durum-meta 1\nepoch %u\nmark_n %u\nnext_n %u\nram_fnv 0x%016llx\nframe %u\nengine %s\n%s\n",
                k.e, k.n, k.n + 1u, (unsigned long long)replay_rt::ram_hash(g.env.nds), g.env.nds->NumFrames,
                g.env.nds->IsJITEnabled() ? "jit" : "interp", replay_rt::digest_fields().c_str());
  j.meta = meta;
  if (point == dz::Point::J && g.b.karne_save) {   // [3.6 DURUM-UYGULAMA] H-146: the card's tally and the app's part
    durum_app::Parts parts;
    parts.karne = g.b.karne_save();
    {
      std::lock_guard<std::mutex> l(app_mu);
      parts.app = app_part;
    }
    if (!durum_app::encode(parts, &j.app)) {
      j.app.clear();
      std::fprintf(stderr, "[durum] host: the app blob does not fit (%zu + %zu bytes): J %u/%u without it\n", parts.karne.size(),
                   parts.app.size(), k.e, k.n);
    } else {
      std::fprintf(stderr, "[durum] host: app blob J %u/%u karne %zu bytes fnv 0x%016llx, app part %zu bytes fnv 0x%016llx\n", k.e, k.n,
                   parts.karne.size(), (unsigned long long)durum_app::fnv(parts.karne.data(), parts.karne.size()), parts.app.size(),
                   (unsigned long long)durum_app::fnv(parts.app.data(), parts.app.size()));
    }
  }
  j.emu_ms = ms_since(t0);
  const double ms = j.emu_ms;
  if (!g.worker->capture(std::move(j))) {
    std::fprintf(stderr, "[durum] host: the worker is behind; no state at %u/%u\n", k.e, k.n);
    return;
  }
  g.worker->with_stats([&](Stats& s) {
    (point == dz::Point::R ? s.caps_r : s.caps_j) += 1;
    s.emu_ms_max = std::max(s.emu_ms_max, ms);
    s.emu_ms_sum += ms;
  });
#else
  (void)point;
  (void)k;
#endif
}

// ── joiner: the test entry's folder (BLT2_DURUM_TEST_IN): index.txt lines "R|J epoch n file base" ──
void poll_folder() {
  if (g.test_in.empty() || ++g.poll_frame < kPollFrames) return;
  g.poll_frame = 0;
  std::vector<uint8_t> idx;
  if (!read_file(g.test_in + "/index.txt", &idx, 1 << 20)) return;
  std::istringstream in(std::string(idx.begin(), idx.end()));
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream ls(line);
    std::string kind, file, base;
    uint32_t e = 0, n = 0;
    if (!(ls >> kind >> e >> n >> file >> base)) continue;
    if (g.seen_files.count(file)) continue;
    g.seen_files.insert(file);
    if (kind == "J") {
      ++g.j_seen;
      if (!g.join_all && !g.join_ordinals.count(g.j_seen)) continue;
      if (base != "-" && !g.seen_files.count(base)) {   // the delta's base first (an R line precedes it; a restart reads both)
        std::vector<uint8_t> bb;
        if (read_file(g.test_in + "/" + base, &bb, dz::kCapFullBytes + 1)) g.worker->offer(std::move(bb), base);
        g.seen_files.insert(base);
      }
    } else if (kind != "R") {
      continue;
    }
    std::vector<uint8_t> b;
    if (read_file(g.test_in + "/" + file, &b, dz::kCapFullBytes + 1)) g.worker->offer(std::move(b), file);
  }
}

// ── joiner: the load ──
void engine(bool jit) {
  if (g.b.set_engine) g.b.set_engine(jit);
}

bool load(Ready& r, const Key& cur) {
  const clk::time_point t0 = clk::now();
  melonDS::NDS* nds = g.env.nds;
  const Key k = r.key;
  g.fault = g.faults.empty() ? std::string() : g.faults[g.attempts % g.faults.size()];
  ++g.attempts;
  auto refuse = [&](const std::string& why) {
    g.worker->with_stats([&](Stats& s) {
      ++s.load_fail;
      s.last_refusal = why;
    });
    std::fprintf(stderr, "[durum] joiner: J %s not loaded: %s\n", r.file.c_str(), why.c_str());
    replay_rt::digest_note("durum refused " + std::to_string(k.e) + " " + std::to_string(k.n) + " " + why);
    return false;
  };
  // the sets this station consumed since J, to be handed again (layer C keeps the ones it took and did not consume)
  std::vector<wmnet::DsSet> refeed;
  std::vector<std::pair<uint32_t, uint16_t>> refed;
  for (const RingSet& s : g.ring) {
    if (s.e != k.e || s.n <= k.n || s.n > cur.n) continue;
    if (!refeed.empty() && s.n != refeed.back().n + 1u) continue;   // a set taken twice (never seen): the first one
    if (refeed.empty() && s.n != k.n + 1u) continue;
    wmnet::DsSet d;
    d.ds_epoch = s.e;
    d.n = s.n;
    d.recv_bitmap = s.bitmap;
    d.data_len = s.dl;
    d.data = s.data;
    refeed.push_back(std::move(d));
    refed.emplace_back(s.n, s.bitmap);
  }
  if (refeed.size() != size_t(cur.n - k.n)) {
    g.worker->with_stats([](Stats& s) { ++s.too_late; });
    return refuse("the sets since J are not all here any more (" + std::to_string(refeed.size()) + " of " +
                  std::to_string(cur.n - k.n) + ")");
  }
  // the checks before the console changes: layer C's session text at the key (SEC-4 ranges), the meta's RAM hash,
  // state_guard (design §3.6 item 4; wp2_state_load_mem runs it again right before DoSavestate)
  std::string why;
  if (g.fault == "layerc" && !r.o.layerc.empty()) r.o.layerc[0] ^= 0x20;   // tests: a session text of another version
  if (!replay_rt::layerc_session_ok(r.o.layerc, &why)) return refuse(why);
  if (dz::meta_get(r.o.layerc, "next_n") != std::to_string(uint64_t(k.n) + 1u) || dz::meta_get(r.o.layerc, "bind_epoch") != std::to_string(k.e))
    return refuse("the layer C session is not at the state's set");
  const std::string ram_s = dz::meta_get(r.o.meta, "ram_fnv");
  if (ram_s.empty()) return refuse("the meta has no main-RAM hash");
  const uint64_t want_ram = std::strtoull(ram_s.c_str(), nullptr, 0);
  if (g.fault == "guard" && r.o.state.size() > 12) r.o.state[8] ^= 0x01;   // tests: a savestate length that is not valid
  if (!blt2::state_guard::check(r.o.state.data(), r.o.state.size(), blt2::state_guard::env_from(*nds), &why))
    return refuse("the console state is not valid (" + why + ")");
#if !(defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN)
  // the frozen old layer has no live attach: refused before the console changes; the join falls back to the rebuild
  return refuse("the old layer C cannot take a state into a live session");
#endif
  // this console's own state, so that a load that fails after the console changed is undone
  std::vector<uint8_t> own, own_cart;
  if (!wp2_state_save_mem(&own, &why)) return refuse("this console's state cannot be kept: " + why);
  if (nds->GetNDSSave() && nds->GetNDSSaveLength()) own_cart.assign(nds->GetNDSSave(), nds->GetNDSSave() + nds->GetNDSSaveLength());
  // from here the console changes. The save is detached first (melonDS writes the state's save memory through
  // WriteNDSSave on load: the host's bytes must never reach this station's file) and the profile-name rule goes off.
  if (g.b.before_load) g.b.before_load();
  const bool was_jit = nds->IsJITEnabled();
  const bool want_interp = g.engine_rule == "round" || g.engine_rule == "session" || (g.engine_rule == "flip" && was_jit);
  const bool want_jit = g.engine_rule == "flip" && !was_jit;   // tests: an interpreter's state into the JIT
  if (want_interp && was_jit) engine(false);
  if (want_jit) engine(true);
  const clk::time_point tl = clk::now();
  bool ok = wp2_state_load_mem(r.o.state.data(), r.o.state.size(), &why);
  const double load_ms = ms_since(tl);
  if (ok && !replay_rt::scheduler_ok(nds, &why)) ok = false;
  if (ok) {
    uint64_t got = replay_rt::ram_hash(nds);
    if (g.fault == "ram") got = ~want_ram;   // tests: a state whose RAM is not the meta's
    if (got != want_ram) {
      ok = false;
      why = "the main RAM hash differs";
    }
  }
#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
  if (ok && !WM_C(live_attach)(std::string(r.o.layerc.begin(), r.o.layerc.end()), refeed, &why)) ok = false;
#endif
  if (!ok) {
    std::string re;
    const bool back = wp2_state_load_mem(own.data(), own.size(), &re);
    if (want_interp && was_jit) engine(true);
    if (want_jit) engine(false);
    g.worker->with_stats([&](Stats& s) {
      ++s.load_fail;
      if (back) ++s.restored;
      s.last_refusal = why;
    });
    std::fprintf(stderr, "[durum] joiner: J %s failed after the load (%s); this console's own state %s\n", r.file.c_str(),
                 why.c_str(), back ? "is back" : ("could NOT be restored: " + re).c_str());
    replay_rt::digest_note("durum failed " + std::to_string(k.e) + " " + std::to_string(k.n) + " " + why);
    return false;
  }
  // H-265: the save memory the console runs with from here (the file is detached either way)
  if (g.cart == "own" && own_cart.size() == size_t(nds->GetNDSSaveLength()) && nds->GetNDSSave())
    std::memcpy(nds->GetNDSSave(), own_cart.data(), own_cart.size());
  else if (g.cart == "blank" && nds->GetNDSSave())
    std::memset(nds->GetNDSSave(), 0, nds->GetNDSSaveLength());
  else if (g.cart == "file" && g.cart_file.size() == size_t(nds->GetNDSSaveLength()) && nds->GetNDSSave())
    std::memcpy(nds->GetNDSSave(), g.cart_file.data(), g.cart_file.size());
  replay_rt::mirror_rewind(k.e, k.n, refed, &refeed);   // [DURUM-TEKRAR] DC-4: the bytes, for a recording
  // [3.6 DURUM-UYGULAMA] H-146: the host's card and bets at J (a J without the app blob: this station's own, as before)
  std::string app_note = "none";
  if (!r.o.app.empty()) {
    durum_app::Parts parts;
    const bool dec = durum_app::decode(r.o.app.data(), r.o.app.size(), &parts);
    const bool kok = dec && g.b.karne_restore && g.b.karne_restore(parts.karne.data(), parts.karne.size());
    g.worker->with_stats([&](Stats& s) { (kok ? s.app_restored : s.app_refused) += 1; });
    if (dec) {
      std::lock_guard<std::mutex> l(app_mu);
      loaded_part = parts.app;
      loaded_tracker = (kok && g.b.karne_serial) ? g.b.karne_serial() : 0;
      loaded_part_new = true;
    }
    char an[260];
    std::snprintf(an, sizeof an, "%s karne fnv 0x%016llx app part %zu bytes fnv 0x%016llx card fnv 0x%016llx", kok ? "restored" : "REFUSED",
                  (unsigned long long)durum_app::fnv(parts.karne.data(), parts.karne.size()), parts.app.size(),
                  (unsigned long long)durum_app::fnv(parts.app.data(), parts.app.size()),
                  (unsigned long long)(kok && g.b.karne_fnv ? g.b.karne_fnv() : 0));
    app_note = an;
  }
  g.extra = uint32_t(refeed.size());
  g.interp_now = want_interp && was_jit && g.engine_rule != "flip";
  g.interp_until_round = g.interp_now && g.engine_rule == "round";
  g.frames_after_load = 0;
  g.scene = rd32(v22::kSceneCur);   // the loaded console's scene: no boundary is seen twice
  const double ms = ms_since(t0);
  char lt[240];
  std::snprintf(lt, sizeof lt, "durum loaded %u %u refed %zu load_ms %.1f total_ms %.1f engine %s cart %s", k.e, k.n, refeed.size(), load_ms,
                ms, nds->IsJITEnabled() ? "jit" : "interp", g.cart.c_str());
  g.worker->with_stats([&](Stats& s) {
    ++s.loads;
    s.refed += refeed.size();
    s.load_ms_max = std::max(s.load_ms_max, ms);
    s.load_ms_last = ms;
    s.last_load = lt;
    s.load_e = k.e;
    s.load_n = k.n;
  });
  replay_rt::digest_note(lt);
  std::fprintf(stderr, "[durum] joiner: J %s LOADED at set %u/%u (this station was at %u; %zu sets handed again), state load %.1f ms, "
                       "all %.1f ms, engine %s, cart save %s\n",
               r.file.c_str(), k.e, k.n, cur.n, refeed.size(), load_ms, ms, nds->IsJITEnabled() ? "jit" : "interp", g.cart.c_str());
  std::fprintf(stderr, "[durum] joiner: app blob of J %u/%u: %s\n", k.e, k.n, app_note.c_str());
  // [3.6 DURUM-CIHAZ] H-295 / R5 (the newcomer's memory right after the load) and the load time on a device
  perf::line("durum_load", "key=%u/%u load_ms=%.1f total_ms=%.1f refed=%zu engine=%s", k.e, k.n, load_ms, ms, refeed.size(),
             nds->IsJITEnabled() ? "jit" : "interp");
  return true;
}

}  // namespace

bool enabled() {
  if (g.forced) return g.forced_on;
  const char* e = std::getenv("BLT2_DURUM");
  return e && *e == '1';
}
void set_enabled(bool on) {
  g.forced = true;
  g.forced_on = on;
}
void set_engine_rule(const std::string& rule) {
  if (rule == "keep" || rule == "round" || rule == "session" || rule == "flip") g.engine_rule = rule;
}

void begin(const replay_rt::Env& env, const Begin& b) {
  const bool forced = g.forced, forced_on = g.forced_on;
  const std::string rule = g.engine_rule;
  reset();
  g.forced = forced;
  g.forced_on = forced_on;
  g.engine_rule = rule;
  if (!enabled() || !b.live || !env.nds || !env.rom_known) return;
  hammer_start();   // tests only (BLT2_DURUM_TEST_SEAM=1)
  g.on = true;
  g.b = b;
  g.env = env;
  replay_rt::mirror_on(env);
  replay_rt::set_set_observer(on_set);
  if (g.engine_rule.empty()) {
    const char* r = std::getenv("BLT2_DURUM_ENGINE");
    g.engine_rule = (r && (!std::strcmp(r, "keep") || !std::strcmp(r, "round") || !std::strcmp(r, "session") || !std::strcmp(r, "flip")))
                        ? r
                        : default_engine_rule();
  }
  if (const char* c = std::getenv("BLT2_DURUM_CART"); c && (!std::strcmp(c, "own") || !std::strcmp(c, "blank") || !std::strcmp(c, "host")))
    g.cart = c;
  if (const char* c = std::getenv("BLT2_DURUM_CART"); c && !std::strncmp(c, "file:", 5) && read_file(c + 5, &g.cart_file, 1 << 20))
    g.cart = "file";
  bool blank_send = true;
  if (const char* c = std::getenv("BLT2_DURUM_CART_SEND"); c && !std::strcmp(c, "asis")) blank_send = false;
  if (const char* d = std::getenv("BLT2_DURUM_TEST_OUT"); d && *d) g.test_out = d;
  if (const char* d = std::getenv("BLT2_DURUM_TEST_IN"); d && *d) g.test_in = d;
  if (const char* j = std::getenv("BLT2_DURUM_TEST_JOINS"); j && *j && std::strcmp(j, "all") != 0) {
    g.join_all = false;
    std::istringstream in(j);
    std::string t;
    while (std::getline(in, t, ',')) g.join_ordinals.insert(std::strtoull(t.c_str(), nullptr, 10));
  }
  if (const char* s = std::getenv("BLT2_DURUM_TEST_SPOIL"); s && *s == '1') g.spoil = true;
  if (const char* f = std::getenv("BLT2_DURUM_TEST_FAULT"); f && *f) {
    std::istringstream in(f);
    std::string t;
    while (std::getline(in, t, ',')) g.faults.push_back(t);
  }
  g.worker = std::make_shared<Worker>();
  dz::Expect w;
  w.static_id = b.static_id;
  w.class_id = b.class_id;
  w.game_sha1 = b.game_sha1;
  w.ss_major = SAVESTATE_MAJOR;
  w.ss_minor = SAVESTATE_MINOR;
  {   // the receiver wants exactly its own state's length (one save of this console, ~3 ms at create)
    std::vector<uint8_t> st;
    std::string e;
    if (wp2_state_save_mem(&st, &e)) w.state_len = uint32_t(st.size());
  }
  g.worker->set_expect(w, blank_send, env.nds->IsJITEnabled() ? 1u : 0u);
  g.capture = b.host;
  if (const char* c = std::getenv("BLT2_DURUM_TEST_CAPTURE"); c && *c == '1') g.capture = true;
  if (g.capture && !g.test_out.empty()) g.worker->set_out_dir(g.test_out);
  g.worker->start();
  {
    std::lock_guard<std::mutex> l(seam_mu);
    seam_worker = g.worker;
  }
  std::fprintf(stderr, "[durum] on: %s, engine rule after a load %s, cart save %s (send %s)%s%s%s%s\n", b.host ? "host" : "member",
               g.engine_rule.c_str(), g.cart.c_str(), blank_send ? "blank" : "as is", g.test_out.empty() ? "" : ", test out ",
               g.test_out.c_str(), g.test_in.empty() ? "" : ", test in ", g.test_in.c_str());
}

void frame_end(const replay_rt::Env& env) {
  if (!g.on) return;
  g.env = env;
  melonDS::NDS* nds = env.nds;
  if (!nds) return;
  ++g.frames_after_load;
  Key cur;
  const bool have = replay_rt::last_key(&cur.e, &cur.n);
  const uint32_t sc = rd32(v22::kSceneCur);
  const uint32_t prev = g.scene;
  g.scene = sc;
  const bool flip = prev != 0xFFFFFFFFu && sc != prev;
  // the engine fallback "round": the session's engine again at the next round start
  if (g.interp_until_round && flip && sc == kSceneBattle) {
    engine(true);
    g.interp_until_round = g.interp_now = false;
    std::fprintf(stderr, "[durum] joiner: the round started: engine back to the JIT\n");
  }
  // [3.6 DURUM-UYGULAMA] the card's digest at every round boundary, on every station (the gates compare them)
  if (have && flip && (sc == kSceneBattle || sc == kSceneResults) && g.b.karne_fnv)
    std::fprintf(stderr, "[durum] karne %s %u/%u fnv 0x%016llx\n", sc == kSceneBattle ? "R" : "J", cur.e, cur.n,
                 (unsigned long long)g.b.karne_fnv());
  if (g.capture && have && flip) {
    if (sc == kSceneBattle) capture(dz::Point::R, cur);
    else if (sc == kSceneResults) {
      ++g.j_count;
      capture(dz::Point::J, cur);
    }
  }
  // tests: this station drops out of the room's game (its console's RNG word changes) right after the Results entry (after
  // the capture of that J, so that the J it loads next is the game it left)
  // tests (BLT2_DURUM_TEST_SPOIL=1): this station drops out of the room's game for a round: at each round start one bomber
  // of its console moves 16 px (objs differs from the room's; the bomber's x is in no DataSharing record, so nothing leaves
  // the console through its records). An RNG change instead left through the records (they carry the RNG word) and ended
  // the match for everyone (runs X1, X2). The station comes back by loading a J container.
  if (g.spoil && flip && sc == kSceneBattle) g.spoil_pending = true;
  if (g.spoil_pending && sc == kSceneBattle) {
    const uint32_t obj = rd32(kSlotTable);
    if (obj >= 0x02200000u && obj + 8u < 0x02400000u) {
      const uint32_t w = rd32(obj + 4u);
      nds->ARM9Write32(obj + 4u, (w & 0xFFFF0000u) | ((w + 16u) & 0xFFFFu));
      g.spoil_pending = false;
      ++g.spoils;
      std::fprintf(stderr, "[durum] test: this console leaves the room's game (a bomber moved) at set %u\n", cur.n);
      replay_rt::digest_note("durum spoiled " + std::to_string(cur.e) + " " + std::to_string(cur.n));
    }
  } else {
    g.spoil_pending = false;
  }
  poll_folder();
  if (!g.have_ready) g.have_ready = g.worker->take_ready(&g.ready);
  if (g.have_ready && have) {
    const Key k = g.ready.key;
    if (cur.e != k.e || key_less(cur, k)) {
      if (cur.e > k.e) {   // another session: this J is of no use any more
        g.have_ready = false;
        g.worker->with_stats([](Stats& s) { ++s.too_late; });
      }
      return;   // not there yet (the state's set is ahead of this station)
    }
    load(g.ready, cur);
    g.have_ready = false;
    g.ready = Ready{};
  }
}

uint32_t extra_frames() {
  if (!g.on || g.extra == 0) return 0;
  const uint32_t k = std::min(g.extra, kExtraPerPresent);
  g.extra -= k;
  return k;
}

bool offer(std::vector<uint8_t> container) {
  const std::shared_ptr<Worker> w = seam();
  return w && w->offer(std::move(container), "offered");
}

bool offer_chain(std::vector<std::vector<uint8_t>> chain) {   // [G-SUNUCU-NOKTA]
  const std::shared_ptr<Worker> w = seam();
  return w && w->offer_chain(std::move(chain));
}

void set_points_wanted(bool on) { points_wanted = on; }   // [G-SUNUCU-NOKTA]

bool latest(Latest* out) {
  const std::shared_ptr<Worker> w = seam();
  return w && w->latest(out);
}

uint64_t latest_serial() {
  const std::shared_ptr<Worker> w = seam();
  return w ? w->latest_serial() : 0;
}

bool progress(Progress* out) {
  const std::shared_ptr<Worker> w = seam();
  if (!w || !out) return false;
  const Stats s = w->stats();
  Progress p;
  p.on = true;
  p.offered = s.offered;
  p.bases = s.bases;
  p.opened = s.opened;
  p.loads = s.loads;
  p.load_fail = s.load_fail;
  p.refused = s.refused;
  p.load_e = s.load_e;
  p.load_n = s.load_n;
  p.last_refusal = s.last_refusal;
  *out = std::move(p);
  return true;
}

void set_app_part(const std::string& text) {
  std::lock_guard<std::mutex> l(app_mu);
  app_part = text.size() <= durum_app::kAppPartMax ? text : std::string();
}

bool take_loaded_app_part(std::string* out, uint32_t* tracker) {
  std::lock_guard<std::mutex> l(app_mu);
  if (!loaded_part_new) return false;
  loaded_part_new = false;
  if (out) *out = loaded_part;
  if (tracker) *tracker = loaded_tracker;
  return true;
}

bool rebuild_pending() {
  if (!g.on || !g.worker) return false;
  if (!g.have_ready) g.have_ready = g.worker->take_ready(&g.ready);
  return g.have_ready;
}

bool rebuild_load(uint32_t* e, uint32_t* n) {
  if (!g.on || !g.worker || !g.env.nds || !rebuild_pending()) return false;
  const Key k = g.ready.key;
  const bool ok = load(g.ready, k);   // cur = the key: nothing to hand again
  g.have_ready = false;
  g.ready = Ready{};
  if (ok) {
    *e = k.e;
    *n = k.n;
  }
  return ok;
}

void allow_ready(uint32_t e, uint32_t n) { ready_ok_key = (uint64_t(e) << 32) | n; }
uint64_t ready_allowed() { return ready_ok_key.load(); }

void set_ok_hold(bool on) { ok_hold_on = on; }
bool ok_hold() { return ok_hold_on.load(); }

std::string debug_json() {
  if (!g.on || !g.worker) return "{\"on\":false}";
  const Stats s = g.worker->stats();
  char b[2200];
  std::snprintf(b, sizeof b,
                "{\"on\":true,\"host\":%s,\"engine_rule\":\"%s\",\"cart\":\"%s\",\"caps_r\":%llu,\"caps_j\":%llu,\"caps_skipped\":%llu,"
                "\"built\":%llu,\"build_fail\":%llu,\"emu_ms_max\":%.2f,\"emu_ms_avg\":%.2f,\"work_ms_max\":%.1f,"
                "\"full_bytes_last\":%zu,\"full_bytes_max\":%zu,\"delta_bytes_last\":%zu,\"delta_bytes_max\":%zu,"
                "\"offered\":%llu,\"refused\":%llu,\"bases\":%llu,\"opened\":%llu,\"loads\":%llu,\"load_fail\":%llu,"
                "\"restored\":%llu,\"too_late\":%llu,\"refed\":%llu,\"open_ms_max\":%.1f,\"load_ms_max\":%.1f,\"spoils\":%llu,"
                "\"interp_now\":%s,\"ring\":%zu,\"app_blobs\":%llu,\"app_restored\":%llu,\"app_refused\":%llu,\"ok_hold\":%s,"
                "\"points_built\":%llu,\"points_fail\":%llu,\"point_bytes_last\":%zu,\"point_bytes_max\":%zu,\"point_ms_max\":%.1f,"
                "\"chains\":%llu}",
                g.b.host ? "true" : "false", g.engine_rule.c_str(), g.cart.c_str(), (unsigned long long)s.caps_r,
                (unsigned long long)s.caps_j, (unsigned long long)s.caps_skipped, (unsigned long long)s.built,
                (unsigned long long)s.build_fail, s.emu_ms_max, (s.caps_r + s.caps_j) ? s.emu_ms_sum / double(s.caps_r + s.caps_j) : 0.0,
                s.work_ms_max, s.full_bytes_last, s.full_bytes_max, s.delta_bytes_last, s.delta_bytes_max,
                (unsigned long long)s.offered, (unsigned long long)s.refused, (unsigned long long)s.bases,
                (unsigned long long)s.opened, (unsigned long long)s.loads, (unsigned long long)s.load_fail,
                (unsigned long long)s.restored, (unsigned long long)s.too_late, (unsigned long long)s.refed, s.open_ms_max,
                s.load_ms_max, (unsigned long long)g.spoils, g.interp_now ? "true" : "false", g.ring.size(),
                (unsigned long long)s.app_blobs, (unsigned long long)s.app_restored, (unsigned long long)s.app_refused,
                ok_hold_on.load() ? "true" : "false", (unsigned long long)s.points_built, (unsigned long long)s.points_fail,
                s.point_bytes_last, s.point_bytes_max, s.point_ms_max, (unsigned long long)s.chains);
  return b;
}

void reset() {
  {   // the seams see no worker from here on; a call already inside keeps its own reference until it returns
    std::lock_guard<std::mutex> l(seam_mu);
    seam_worker.reset();
  }
  if (g.worker) g.worker->stop();
  if (g.on) {
    replay_rt::set_set_observer(nullptr);
    std::fprintf(stderr, "[durum] end: %s\n", debug_json().c_str());
  }
  const bool forced = g.forced, forced_on = g.forced_on;
  const std::string rule = g.engine_rule;
  ok_hold_on = false;   // [3.6 DURUM-UYGULAMA] a hold never outlives its session
  points_wanted = false;   // [G-SUNUCU-NOKTA]
  ready_ok_key = 0;     // [DURUM-YOLLAR]
  g = Rt{};
  g.forced = forced;
  g.forced_on = forced_on;
  g.engine_rule = rule;
  hammer_join();   // tests only: it ran through this whole reset
}

}  // namespace blt2::session::durum_rt
