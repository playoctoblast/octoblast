// app20/session/durum_link.cpp -- see durum_link.h ([3.6 DURUM-UYGULAMA], docs/v36/DURUM-UYGULAMA.md).
#include "session/durum_link.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include "session/durum.h"
#include "session/durum_app.h"
#include "session/durum_box.h"
#include "app/durum_rules.h"     // [3.7 R-DURUM] std only (like app/perf_line.h in durum.cpp)

namespace blt2::session {

namespace seedlink {

namespace {
namespace dz = blt2::session::durum;
namespace ss = spect::seed;
uint64_t mono_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
const char* status_name(uint8_t c) {
  static const char* const n[] = {"STORED",   "TOO_LARGE", "BAD_SHA",  "IDENTITY",  "NO_SESSION", "NO_BASE",
                                  "FULL",     "BAD_DATA",  "TIMEOUT",  "HEADER",    "MISSED",     "HOST_GONE",
                                  "MATCH_END", "REFUSED",  "GRANTED",  "FAILED",    "READY_OK",   "READY_BAD"};
  return c <= ss::st::MAX ? n[c] : "?";
}
}  // namespace

Agent::Agent(const SpectatorConfig& c) : cfg_(c), link_(std::make_shared<spect::Link>(c)) {
  st_.role = c.seed;
  st_.phase = c.seed == 1 ? "wait" : "asked";
  static std::atomic<bool> slow_used{false};
  const char* sl = std::getenv("BLT2_DURUM_TEST_NC_DELAY_S");
  if (c.seed == 2 && sl && *sl && !slow_used.exchange(true)) slow_us_ = uint64_t(std::max(0L, std::strtol(sl, nullptr, 10))) * 1000000ull;
}
Agent::~Agent() { stop(); }

bool Agent::start(std::string* err) {
  if (cfg_.seed != 1 && cfg_.seed != 2) {
    *err = "not a seed session";
    return false;
  }
  if (!spect::watch8_of(cfg_.watch, &watch8_)) {
    *err = "the watch identity is not 64 hex digits";
    return false;
  }
  if (!link_->start(err)) return false;
  // [G-SUNUCU-NOKTA] the server keeps round points: the core builds the replay point with every round start from now on
  if (cfg_.seed == 1 && cfg_.seed_points) durum_rt::set_points_wanted(true);
  th_ = std::thread([this] { run(); });
  return true;
}

void Agent::stop() {
  if (th_.joinable()) {
    stop_ = true;
    th_.join();
  }
  if (cfg_.seed == 1 && cfg_.seed_points) durum_rt::set_points_wanted(false);   // [G-SUNUCU-NOKTA]
  link_->stop();
}

SeedStatus Agent::seed_status() const {
  std::lock_guard<std::mutex> l(mu_);
  SeedStatus s = st_;
  s.welcomed_seed = link_->seed_welcomed();
  return s;
}

void Agent::set_phase(const char* p) {
  std::lock_guard<std::mutex> l(mu_);
  if (st_.phase != p) std::fprintf(stderr, "[durum] seed %s: %s -> %s\n", cfg_.seed == 1 ? "uploader" : "newcomer", st_.phase.c_str(), p);
  st_.phase = p;
}

void Agent::run() {
  while (!stop_) {
    const uint64_t now = mono_us();
    const SpectatorStatus ls = link_->status();
    if (ls.link == "failed" || ls.link == "rejected" || ls.link == "closed") {
      // the relay ended the session (BYE at the match's end, a refusal) or the link failed
      std::string p;
      {
        std::lock_guard<std::mutex> l(mu_);
        p = st_.phase;
      }
      if (cfg_.seed == 1) set_phase("off");
      else if (p != "refused" && p != "failed" && p != "match_end" && p != "host_gone" && p != "done" && p != "late") set_phase("link");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }
    if (cfg_.seed == 1) up_step(now);
    else nc_step(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
  }
}

// ── the uploader ──
void Agent::up_step(uint64_t now) {
  // new containers from the core (R: a new base; J: its delta)
  const uint64_t ser = durum_rt::latest_serial();
  if (ser != serial_) {
    serial_ = ser;
    durum_rt::Latest lt;
    if (durum_rt::latest(&lt)) {
      auto make = [&](std::vector<uint8_t>& b, uint32_t e, uint32_t n, bool replay_point = false) {
        Box x;
        dz::Header h;
        std::string err;
        if (!dz::check_header(b.data(), b.size(), dz::Expect{}, &h, &err)) {
          std::fprintf(stderr, "[durum] seed uploader: the core's container %u/%u has no header (%s)\n", e, n, err.c_str());
          return false;
        }
        x.kind = h.kind == dz::Kind::Full ? ss::FULL : ss::DELTA;
        x.point = replay_point ? ss::PT_P : h.point == dz::Point::R ? ss::PT_R : ss::PT_J;   // [G-SUNUCU-NOKTA] P
        x.e = e;
        x.n = n;
        if (h.kind == dz::Kind::Delta) {
          x.base_e = h.base_epoch;
          x.base_n = h.base_n;
        }
        x.bytes = std::move(b);
        {
          std::lock_guard<std::mutex> l(mu_);
          if (x.point == ss::PT_J) {
            ++st_.j_seen;
            st_.j_key = uint64_t(e) << 32 | n;   // [3.7 N-CILA]
          }
          st_.last_point = x.point == ss::PT_J ? 1 : 2;
        }
        queue_.push_back(std::move(x));
        return true;
      };
      const uint64_t bf = lt.base.empty() ? 0 : durum_app::fnv(lt.base.data(), lt.base.size());
      const uint64_t df = lt.delta.empty() ? 0 : durum_app::fnv(lt.delta.data(), lt.delta.size());
      if (bf && bf != base_fnv_) {   // a new round start: whatever still waits belongs to the round before
        base_fnv_ = bf;
        queue_.clear();
        make(lt.base, lt.base_epoch, lt.base_n);
      }
      // [G-SUNUCU-NOKTA] the replay point of the same round start, after its R (only a server that keeps points gets it)
      const uint64_t pf = (cfg_.seed_points && !lt.point.empty()) ? durum_app::fnv(lt.point.data(), lt.point.size()) : 0;
      if (pf && pf != point_fnv_) {
        point_fnv_ = pf;
        make(lt.point, lt.point_epoch, lt.point_n, true);
      }
      if (df && df != delta_fnv_) {
        delta_fnv_ = df;
        make(lt.delta, lt.delta_epoch, lt.delta_n);
      }
    }
  }
  if (!link_->seed_welcomed()) return;
  // a rebind lost the records in flight: the container goes up again (a new transfer)
  const uint64_t rb = link_->seed_rebinds();
  if (rb != rebinds_) {
    rebinds_ = rb;
    if (cur_on_) {
      link_->seed_drop_out();
      queue_.push_front(std::move(cur_));
      cur_on_ = false;
    }
  }
  // STATUS of the transfer in flight
  spect::SeedIn in;
  while (link_->seed_take(&in)) {
    if (in.box || in.open.sub != ss::STATUS) continue;
    std::lock_guard<std::mutex> l(mu_);
    st_.last_status = in.open.code;
    if (cur_on_ && in.open.xfer == xfer_) {
      std::fprintf(stderr, "[durum] seed uploader: %s %u/%u (%zu bytes) %s after %.2f s\n", cur_.point == ss::PT_R ? "R" : cur_.point == ss::PT_P ? "P" : "J", cur_.e,
                   cur_.n, cur_.bytes.size(), status_name(in.open.code), double(now - cur_t_) / 1e6);
      if (cur_.point == ss::PT_P) (in.open.code == ss::st::STORED ? st_.points_stored : st_.points_refused) += 1;   // [G-SUNUCU-NOKTA]
      else if (in.open.code == ss::st::STORED) ++st_.stored;
      else ++st_.refused;
      cur_on_ = false;
      st_.bytes_done = st_.bytes_total = 0;
    }
  }
  if (cur_on_ && now > cur_t_ + kStatusWaitUs) {
    std::fprintf(stderr, "[durum] seed uploader: no STATUS for %u/%u within %.0f s: given up\n", cur_.e, cur_.n, kStatusWaitUs / 1e6);
    link_->seed_drop_out();
    cur_on_ = false;
    std::lock_guard<std::mutex> l(mu_);
    ++st_.refused;
    st_.bytes_done = st_.bytes_total = 0;
  }
  if (!cur_on_ && !queue_.empty()) {
    cur_ = std::move(queue_.front());
    queue_.pop_front();
    cur_on_ = true;
    cur_t_ = now;
    ++xfer_;
    std::vector<spect::SeedRec> recs;
    spect::SeedRec o;
    o.sub = ss::OPEN;
    o.box_kind = cur_.kind;
    o.point = cur_.point;
    o.xfer = xfer_;
    o.ds_epoch = cur_.e;
    o.n = cur_.n;
    o.size = uint32_t(cur_.bytes.size());
    o.sha256 = dz::sha256(cur_.bytes.data(), cur_.bytes.size());
    o.base_epoch = cur_.base_e;
    o.base_n = cur_.base_n;
    o.watch8 = watch8_;
    recs.push_back(o);
    for (size_t off = 0; off < cur_.bytes.size(); off += kRecordData) {
      spect::SeedRec d;
      d.sub = ss::DATA;
      d.xfer = xfer_;
      d.offset = uint32_t(off);
      d.data.assign(cur_.bytes.begin() + off, cur_.bytes.begin() + std::min(cur_.bytes.size(), off + kRecordData));
      recs.push_back(std::move(d));
    }
    spect::SeedRec e;
    e.sub = ss::END;
    e.xfer = xfer_;
    e.size = uint32_t(cur_.bytes.size());
    recs.push_back(e);
    cur_records_ = recs.size();
    link_->seed_send(recs);
    std::lock_guard<std::mutex> l(mu_);
    if (cur_.point != ss::PT_P) ++st_.uploads;   // [G-SUNUCU-NOKTA] the replay points are counted apart
    st_.bytes_total = cur_.bytes.size();
    st_.bytes_done = 0;
  }
  std::lock_guard<std::mutex> l(mu_);
  if (cur_on_) {
    const size_t pend = link_->seed_out_pending();
    const uint64_t sent = cur_records_ > pend ? cur_records_ - pend : 0;
    st_.bytes_done = cur_records_ ? uint64_t(cur_.bytes.size()) * sent / cur_records_ : 0;
    st_.phase = "up";
  } else {
    st_.phase = (st_.uploads || !queue_.empty()) ? "idle" : "wait";
  }
}

// ── the newcomer ──
void Agent::nc_step(uint64_t now) {
  std::string phase;
  {
    std::lock_guard<std::mutex> l(mu_);
    phase = st_.phase;
  }
  if (phase == "refused" || phase == "failed" || phase == "match_end" || phase == "host_gone" || phase == "link" || phase == "late")
    return;
  // the set stream after the J: counted and dropped (the gates' newcomer); a rebuild's is the rebuild's own
  if (!cfg_.seed_rebuild) {
    ReplaySet s;
    while (link_->next_set(&s)) ++sets_seen_;
    uint32_t fin = 0;
    if (link_->current_closed(&fin)) link_->finish_current();
  }
  spect::SeedIn in;
  while (link_->seed_take(&in)) {
    if (!in.box) {
      const uint8_t c = in.open.code;
      {
        std::lock_guard<std::mutex> l(mu_);
        st_.last_status = c;
      }
      std::fprintf(stderr, "[durum] seed newcomer: STATUS %s (%u/%u)\n", status_name(c), in.open.ds_epoch, in.open.n);
      switch (c) {
        case ss::st::GRANTED:
          if (phase == "asked") {
            set_phase("granted");
            phase = "granted";
          }
          break;
        case ss::st::REFUSED: set_phase("refused"); return;
        case ss::st::FAILED: set_phase("failed"); return;
        case ss::st::READY_BAD:
          // [3.7 R-DURUM H-377] a READY_BAD behind a MISSED answers the READY the MISSED gave up (app/durum_rules.h): this
          // newcomer waits for the next round's pair like after a plain MISSED; only one for the READY it has out ends it
          if (!durum_rules::ready_bad_ends(offered_ && ready_sent_, off_e_, off_n_, in.open.ds_epoch, in.open.n)) {
            std::fprintf(stderr, "[durum] seed newcomer: READY_BAD %u/%u is stale (no READY out for it): waiting for the next round\n",
                         in.open.ds_epoch, in.open.n);
            break;
          }
          set_phase("failed");
          return;
        case ss::st::MATCH_END: set_phase("match_end"); return;
        case ss::st::HOST_GONE: set_phase("host_gone"); return;
        case ss::st::READY_OK: set_phase("done"); phase = "done"; break;
        case ss::st::MISSED: {   // the round started first: what it holds is not the next round's
          // [DURUM-YOLLAR] a rebuild that already loaded its J is live from there (it follows the sets like any copy): the
          // relay's late word changes nothing on the station, no second J is loaded and no READY goes for it (A-079)
          durum_rt::Progress lp;
          if (cfg_.seed_rebuild && offered_ && durum_rt::progress(&lp) && lp.loads > loads_at_offer_) {
            set_phase("late");
            return;
          }
          r_ = Held{};
          j_ = Held{};
          offered_ = ready_sent_ = false;
          slow_us_ = slow_until_ = 0;   // the test's slow newcomer is on time from here
          {
            std::lock_guard<std::mutex> l(mu_);
            ++st_.misses;
          }
          set_phase("granted");
          phase = "granted";
          break;
        }
        default: break;
      }
      continue;
    }
    // a container: size (the link checked END against OPEN) and sha256, as durum_bridge.rs received()
    const bool ok = in.ok && dz::sha256(in.bytes.data(), in.bytes.size()) == in.open.sha256;
    std::fprintf(stderr, "[durum] seed newcomer: %s %u/%u %zu bytes %s\n", in.open.point == ss::PT_R ? "R" : "J", in.open.ds_epoch,
                 in.open.n, in.bytes.size(), ok ? "checked" : "BAD (size or sha256)");
    if (!ok) continue;
    if (in.open.point == ss::PT_R) {
      r_ = Held{true, in.open, std::move(in.bytes)};
      j_ = Held{};
    } else {
      j_ = Held{true, in.open, std::move(in.bytes)};
    }
    if (phase == "granted" || phase == "asked") {
      set_phase("receiving");
      phase = "receiving";
    }
  }
  // [3.7 N-CILA] no state can come any more: the stream says the host became a statue (a 3.6 relay grants a newcomer that comes just
  // after it and stays silent, REV-A; a 3.7 relay says HOST_GONE itself), or the app learnt that nobody sends (seed_give_up, KI-2).
  // The stream's R lane is in order, so a J sent before the host left has been taken above
  if (!offered_ && cfg_.seed_rebuild && (give_up_ || link_->host_statue_n() != UINT32_MAX)) {
    std::fprintf(stderr, "[durum] seed newcomer: %s: no state will come\n", give_up_ ? "nobody sends the state" : "the host is gone");
    set_phase("host_gone");
    return;
  }
  // the pair is here: base first, then the J; the set stream from J on
  if (!offered_ && j_.have && (phase == "receiving" || phase == "granted")) {
    const bool delta = j_.open.box_kind == ss::DELTA;
    bool pair = !delta || (r_.have && r_.open.ds_epoch == j_.open.base_epoch && r_.open.n == j_.open.base_n);
    if (pair && slow_us_ && !slow_until_) {
      slow_until_ = now + slow_us_;
      std::fprintf(stderr, "[durum] seed newcomer: test delay %llu s before the hand-over\n", (unsigned long long)(slow_us_ / 1000000));
    }
    if (pair && slow_until_ && now < slow_until_) pair = false;
    if (pair) {
      durum_rt::Progress p;
      durum_rt::progress(&p);
      loads_at_offer_ = p.loads;
      bool ok = true;
      if (delta) ok = durum_rt::offer(r_.bytes);
      ok = ok && durum_rt::offer(j_.bytes);
      offered_ = true;
      off_e_ = j_.open.ds_epoch;
      off_n_ = j_.open.n;
      std::fprintf(stderr, "[durum] seed newcomer: base %u/%u and J %u/%u handed to the core%s\n", r_.open.ds_epoch, r_.open.n, off_e_,
                   off_n_, ok ? "" : " (the core REFUSED them)");
      if (!cfg_.seed_rebuild) link_->request_from(off_e_, off_n_);   // [DURUM-YOLLAR] a rebuild streams from set 0
      set_phase("loading");
      phase = "loading";
    }
  }
  if (offered_ && !ready_sent_) {
    durum_rt::Progress p;
    // [DURUM-YOLLAR, A-079] a rebuild's READY waits for its word (the seat is live / given) for exactly this key: one READY
    // per loaded J, none for a key the relay called MISSED (offered_ is cleared there)
    const bool word = !cfg_.seed_rebuild || durum_rt::ready_allowed() == ((uint64_t(off_e_) << 32) | off_n_);
    if (word && durum_rt::progress(&p) && p.loads > loads_at_offer_ && p.load_e == off_e_ && p.load_n == off_n_) {
      spect::SeedRec rd;
      rd.sub = ss::READY;
      rd.ds_epoch = off_e_;
      rd.n = off_n_;
      link_->seed_send({rd});
      ready_sent_ = true;
      std::fprintf(stderr, "[durum] seed newcomer: J %u/%u LOADED by the core: READY sent\n", off_e_, off_n_);
      std::lock_guard<std::mutex> l(mu_);
      ++st_.loads;
      st_.load_e = off_e_;
      st_.load_n = off_n_;
      st_.phase = "ready";
      phase = "ready";
    }
  }
  // the progress line: what is held plus the container coming in
  uint64_t d = 0, t = 0;
  link_->seed_rx_progress(&d, &t);
  std::lock_guard<std::mutex> l(mu_);
  const uint64_t held = (r_.have ? r_.bytes.size() : 0) + (j_.have ? j_.bytes.size() : 0);
  st_.bytes_done = held + d;
  st_.bytes_total = held + t;
}

}  // namespace seedlink

std::shared_ptr<SpectatorLink> seed_link_start(const SpectatorConfig& cfg, std::string* error) {
  auto a = std::make_shared<seedlink::Agent>(cfg);
  std::string e;
  if (!a->start(&e)) {
    if (error) *error = e;
    return nullptr;
  }
  return a;
}

void durum_set_app_part(const std::string& text) { durum_rt::set_app_part(text); }

bool RoundPointTake::next(RoundPoint* out) {   // [3.7 P-ANLAR]
  durum_rt::set_points_wanted(true);   // the core's begin turns it off: asked every time
  const uint64_t s = durum_rt::latest_serial();
  if (!out || s == serial_) return false;
  serial_ = s;
  durum_rt::Latest l;
  if (!durum_rt::latest(&l) || l.base.empty() || (have_ && l.base_epoch == last_e_ && l.base_n <= last_n_)) return false;
  // the delta only when it stands on the state handed out last (durum_box.h: the base's key is at bytes 56 and 60 of the head)
  auto u32 = [&l](size_t o) { return uint32_t(l.point[o]) | uint32_t(l.point[o + 1]) << 8 | uint32_t(l.point[o + 2]) << 16 | uint32_t(l.point[o + 3]) << 24; };
  const bool delta = have_ && since_full_ < 7 && l.point.size() > 64 && l.point_epoch == l.base_epoch && l.point_n == l.base_n && u32(56) == last_e_ && u32(60) == last_n_;
  out->epoch = last_e_ = l.base_epoch;
  out->n = last_n_ = l.base_n;
  out->full = !delta;
  since_full_ = delta ? since_full_ + 1 : 0;
  out->box = std::move(delta ? l.point : l.base);
  have_ = true;
  return true;
}

void durum_set_ok_hold(bool on) { durum_rt::set_ok_hold(on); }
bool durum_take_loaded(std::string* app_part, uint32_t* tracker) { return durum_rt::take_loaded_app_part(app_part, tracker); }

}  // namespace blt2::session
