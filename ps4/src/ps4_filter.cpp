// ps4/src/ps4_filter.cpp -- see ps4_filter.h ([3.7 Y-PS4FILTRE2]).
#include "ps4_filter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "present/hqx.h"
#include "present/xbrz.h"

namespace ps4filter {

const char* to_string(Kind k) {
    switch (k) {
        case Kind::None: return "none";
        case Kind::Xbrz: return "xbrz";
        case Kind::Hqx: return "hqx";
    }
    return "?";
}

int choose_scale(int rect_w, int rect_h) {
    const double k = std::max(double(rect_w) / kW, double(rect_h) / kH);
    return std::clamp(int(std::floor(k + 0.5)), 2, 3);
}

int halo_of(Kind k) { return k == Kind::Xbrz ? 2 : k == Kind::Hqx ? 1 : 0; }

void make_bands(std::vector<Band>& out, Kind k, int scale, int per_screen) {
    out.clear();
    if (k == Kind::None || scale < 2) return;
    per_screen = std::clamp(per_screen, 1, kH);
    const int h = halo_of(k);
    const size_t ow = size_t(kW) * size_t(scale);
    for (int sc = 0; sc < 2; ++sc)
        for (int b = 0; b < per_screen; ++b) {
            Band B;
            B.screen = sc;
            B.y0 = kH * b / per_screen;
            B.y1 = kH * (b + 1) / per_screen;
            const int ya = std::max(0, B.y0 - h), yb = std::min(kH, B.y1 + h);
            B.buf.assign(size_t(yb - ya) * size_t(scale) * ow, 0u);
            B.inner_off = size_t(B.y0 - ya) * size_t(scale) * ow;
            out.push_back(std::move(B));
        }
}

void run_band(Kind k, int scale, const uint32_t* screen, Band& b) {
    const int h = halo_of(k);
    const int ya = std::max(0, b.y0 - h), yb = std::min(kH, b.y1 + h);
    const uint32_t* src = screen + size_t(ya) * kW;
    if (k == Kind::Xbrz) blt2::present::xbrz_cpu(src, kW, yb - ya, scale, b.buf.data());
    else if (k == Kind::Hqx) blt2::present::hqx_cpu(src, kW, yb - ya, scale, b.buf.data());
}

uint64_t hash_pixels(const uint32_t* px, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) {
        h ^= px[i];
        h *= 1099511628211ull;
    }
    return h;
}

uint64_t hash_screen(const std::vector<Band>& bands, int screen, int scale) {
    uint64_t h = 1469598103934665603ull;
    const size_t ow = size_t(kW) * size_t(scale);
    for (const Band& B : bands) {
        if (B.screen != screen) continue;
        const uint32_t* p = B.inner();
        const size_t n = size_t(B.y1 - B.y0) * size_t(scale) * ow;
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    }
    return h;
}

void crt_overlay(int w, int h, std::vector<uint32_t>& out) {
    out.assign(size_t(std::max(w, 0)) * size_t(std::max(h, 0)), 0xFFFFFFFFu);
    if (w <= 0 || h <= 0) return;
    // TV pixels per DS pixel; the grille needs about three TV columns per DS column to be seen as one
    const double per_px = double(h) / double(kH);
    const bool grille = per_px >= 2.5;
    constexpr double kFloor = 0.60, kBeam = 0.40, kWidth = 0.30, kMaskOff = 0.80;
    for (int y = 0; y < h; ++y) {
        const double sy = (double(y) + 0.5) * double(kH) / double(h);   // position in DS rows
        const double p = (sy - std::floor(sy)) - 0.5;                    // distance to the DS row's centre, in rows
        const double s = std::min(1.0, kFloor + kBeam * std::exp(-0.5 * (p * p) / (kWidth * kWidth)));
        uint32_t* o = out.data() + size_t(y) * size_t(w);
        uint32_t trip[3];
        for (int c = 0; c < 3; ++c) {
            uint32_t v = 0xFF000000u;
            for (int ch = 0; ch < 3; ++ch) {
                const double m = !grille ? 1.0 : (c == ch ? 1.0 : kMaskOff);
                v |= uint32_t(std::lround(255.0 * s * m)) << (16 - 8 * ch);
            }
            trip[c] = v;
        }
        for (int x = 0; x < w; ++x) o[x] = trip[x % 3];
    }
}

// ── the pipeline ──────────────────────────────────────────────────────────────────────────────────────────────────────

double Pipe::now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

Pipe::Pipe(int workers) {
    workers = std::clamp(workers, 1, 4);
    for (int i = 0; i < workers; ++i) th_.emplace_back([this, i] { loop(i); });
}

Pipe::~Pipe() {
    wait();
    {
        std::lock_guard<std::mutex> lk(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    for (std::thread& t : th_) t.join();
}

void Pipe::drain(Slot& s) {
    for (;;) {
        const int k = next_.fetch_add(1);
        if (k >= ntask_) return;
        Band& b = s.bands[size_t(k)];
        run_band(s.kind, s.scale, s.src[b.screen].data(), b);
    }
}

void Pipe::loop(int id) {
    (void)id;
    uint64_t seen = 0;
    for (;;) {
        Slot* s = nullptr;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return quit_ || gen_ != seen; });
            if (quit_) return;
            seen = gen_;
            s = &slot_[flight_];
        }
        drain(*s);
        std::lock_guard<std::mutex> lk(mu_);
        if (--running_ == 0) {
            s->work_ms = now_ms() - s->t_submit;
            s->done = true;
            done_cv_.notify_all();
        }
    }
}

void Pipe::submit(Kind k, int scale, const uint32_t* top, const uint32_t* bottom, uint64_t seq) {
    wait();
    const int w = ready_ == 0 ? 1 : 0;   // never the slot the caller may still be uploading from
    Slot& s = slot_[w];
    const int per_screen = workers() <= 2 ? 1 : workers();
    if (s.kind != k || s.scale != scale || s.bands.size() != size_t(2 * per_screen)) make_bands(s.bands, k, scale, per_screen);
    s.kind = k;
    s.scale = scale;
    s.seq = seq;
    s.done = false;
    s.work_ms = 0;
    s.src[0].assign(top, top + kScreenPx);
    s.src[1].assign(bottom, bottom + kScreenPx);
    {
        std::lock_guard<std::mutex> lk(mu_);
        flight_ = w;
        ntask_ = int(s.bands.size());
        next_.store(0);
        running_ = int(th_.size());
        s.t_submit = now_ms();
        ++gen_;
    }
    cv_.notify_all();
}

void Pipe::wait() {
    if (flight_ < 0) {
        last_wait_ms_ = 0;
        return;
    }
    const double t0 = now_ms();
    std::unique_lock<std::mutex> lk(mu_);
    done_cv_.wait(lk, [&] { return running_ == 0; });
    ready_ = flight_;
    flight_ = -1;
    last_wait_ms_ = now_ms() - t0;
}

Pipe::Out Pipe::ready() const {
    Out o;
    if (ready_ < 0) return o;
    const Slot& s = slot_[ready_];
    o.valid = s.done;
    o.kind = s.kind;
    o.scale = s.scale;
    o.seq = s.seq;
    o.bands = &s.bands;
    o.work_ms = s.work_ms;
    return o;
}

}  // namespace ps4filter
