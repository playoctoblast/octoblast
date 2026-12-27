// ps4/src/ps4_filter_host.h -- [3.7 Y-PS4FILTRE2] Ayarlar > Ekran "Görüntü filtresi" on the PS4: what main_ps4.cpp's draw path
// does with the player's filter (docs/v37/Y-PS4FILTRE2.md). Included by main_ps4.cpp only (the console eboot and its Mac desk twin).
//
//   offer    Standart, xBRZ, CRT (ps4_filter.h offered_bits; HQx after its console measurement); through present/filter_offer.h,
//            so the row, its greyed cells and the start-up rule are the other platforms' (a saved filter the PS4 cannot run
//            starts as Standart and the row shows Standart);
//   draw     xBRZ (and HQx when offered): the CPU pipeline of ps4_filter.h (2 workers, ONE frame of display latency), the image
//            uploaded into two (256k)x(192k) textures that the GPU draws into the DS rect with bilinear filtering (k = 2 or 3);
//            CRT: the DS picture as today plus the multiply texture over each screen (ps4_filter.h crt_overlay);
//            Standart: exactly today's two 256x192 textures (nothing of this file runs);
//   rule     the 59.5 FPS rule of present/filter_guard.h, as on the desktop and the Switch: turning a filter on runs the 3 s check
//            (presents per second with the filter drawn); in play the watchdog turns it off after 10 s under 59.5 FPS when this
//            console's own frame cost (local_ms: from the frame's start to the end of its present, without the pacing waits) is
//            over the 16.8 ms budget; the round end, the round-end screen, replays not at 1x and catch-ups are not judged;
//   check    an honest check (the Switch's FILTCHK idea, host/switch/filter_check.h): in a match the real frames and the real
//            emulation; with no stepping session (Ayarlar from Ana ekran) a busy DS picture (the last session's frame when busy
//            enough, else the generated one of filter_check.h) is filtered and uploaded every frame and drawn in the DS rect behind
//            the menu, and the emulation's share of a frame is burned on the loop's thread before every present: the typical 1x
//            play step of this run, capped at the PS4 model of 10.6 ms (the base-mode game load of the console trial T-55).
//   gpu      [3.7 Y-PS4GPU2] xBRZ (2x-4x), HQx (2x-4x, offered: ruling 372) and the real CRT pass on the GPU (ps4_gpu_filter.h): the
//            programs load at start; when all of them did, every non-Standart filter is drawn in the frame itself (no latency, no
//            worker threads) and the 256x192 Standart textures are not uploaded while it runs (REV-PS4FLT-7: they are uploaded only
//            when something draws them, DrawIn::upload_std). If one did not load, or a GPU draw fails later, the log says why and
//            the CPU route above stays (xBRZ 2x/3x pipelined, the CRT overlay; HQx then not offered). The check and the watchdog
//            judge whichever route draws.
// Nothing here touches the session, its timing, sets, replays or anything another station sees.
#pragma once

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "host/switch/filter_check.h"
#include "present/filter_guard.h"
#include "present/filter_offer.h"
#include "ps4_filter.h"
#include "ps4_gpu_filter.h"
#include "ui/ui_input.h"

namespace ps4filter {

// the PS4 model of the emulation's share of a frame for the check (base mode: the trial T-55's 10.6 ms game step)
inline constexpr double kCheckEmuMs = 10.6;

inline Kind cpu_kind(blt2::DisplayFilter f) {
    return f == blt2::DisplayFilter::Xbrz ? Kind::Xbrz : f == blt2::DisplayFilter::Hqx ? Kind::Hqx : Kind::None;
}

class FilterHost {
public:
    using ReportFn = std::function<void(blt2::app::DisplayFilterReport::Kind, blt2::DisplayFilter, double fps, const std::string& detail)>;
    using LogFn = std::function<void(bool flush, const std::string& line)>;

    struct DrawIn {
        blt2::UiRect rect{};               // the DS rect (top half = upper screen)
        bool ds_visible = false;           // the match screen shows the DS picture
        bool stepping = false;             // a session steps every frame (its picture is live)
        const void* session = nullptr;     // the session the frame belongs to (nullptr = none)
        const uint32_t* top = nullptr;     // its newest frame (CPU pixels), nullptr = none
        const uint32_t* bottom = nullptr;
        uint64_t frames = 0;               // its DS frame count (the frame's number)
        SDL_Texture* std_top = nullptr;    // main_ps4.cpp's 256x192 textures holding that frame (nearest)
        SDL_Texture* std_bot = nullptr;
        // [Y-PS4GPU2] REV-PS4FLT-7: brings std_top / std_bot up to the session's newest frame; called only when they are drawn
        std::function<void()> upload_std;
    };

    void init(SDL_Renderer* r, blt2::DisplayFilter saved, double now, ReportFn report, LogFn log) {
        ren_ = r;
        report_ = std::move(report);
        log_ = std::move(log);
        {   // [Y-PS4GPU2] the GPU programs (the renderer's context is current: main() made it on this thread)
            std::vector<std::string> lines;
            gpu_up_ = gpu_.init(GpuFilters::Options(), &lines);
            for (const std::string& l : lines) say(false, "%s", l.c_str());
            if (gpu_up_)
                say(true, "display filter GPU: UP (%s): xBRZ 2x-4x, HQx 2x-4x and CRT drawn on the GPU in the frame, no latency", gpu_.variants().c_str());
            else
                say(true, "display filter GPU: NOT used (%s): the CPU route (xBRZ on %d workers, one frame of latency; CRT overlay; no HQx)",
                    gpu_.why().c_str(), kWorkers);
        }
        blt2::present::FilterOfferInput oi;
        oi.build_offered = offered_bits(gpu_up_);
        oi.gl_possible = true;   // the PS4 draws them without a GL context of its own (CPU + the renderer's own texture shader)
        oi.gl_failed = false;
        offer_ = blt2::present::filter_offer(oi);
        active_ = blt2::present::startup_filter(saved, offer_);
        if (active_ != blt2::DisplayFilter::Standard) guard_.watch(now);
        say(true, "display filters: offered 0x%02x (Standart, xBRZ, CRT%s; %s), saved '%s' -> start with '%s'", unsigned(offer_.offered),
            (offer_.offered & kBitHqx) ? ", HQx" : "", gpu_up_ ? "GPU path" : "CPU route", to_string(saved), to_string(active_));
    }

    void shutdown() {
        gpu_.shutdown();
        gpu_up_ = false;
        pipe_.reset();
        for (SDL_Texture*& t : ftex_) destroy(t);
        for (SDL_Texture*& t : chk_tex_) destroy(t);
        destroy(crt_tex_);
    }

    // AppRequests::display_filter: Standard at once; another filter after the check
    void request(blt2::DisplayFilter f, bool check, double now) {
        last_now_s_ = now;
        if (f == blt2::DisplayFilter::Standard || !check) {
            if (guard_.checking()) say(true, "display filter: the check of '%s' stops (the player chose '%s')", to_string(check_), to_string(f));
            guard_.stop();
            active_ = blt2::present::filter_selectable(offer_, f) ? f : blt2::DisplayFilter::Standard;
            if (active_ != blt2::DisplayFilter::Standard) guard_.watch(now);
            return;
        }
        if (!blt2::present::filter_selectable(offer_, f)) {
            say(true, "display filter: '%s' is not offered on the PS4", to_string(f));
            if (report_) report_(blt2::app::DisplayFilterReport::Kind::Unavailable, f, 0.0, "not offered on the PS4");
            return;
        }
        if (!guard_.checking()) prev_ = active_;
        check_ = f;
        guard_.begin_check(now);
        cost_.reset();
        cost_.set_budget(1000.0 / guard_.config().min_fps);
        chk_ready_ = false;
        say(true, "display filter: check of '%s' starts (3 s, 59.5 FPS rule; the screen shows '%s' before it)", to_string(f), to_string(prev_));
    }

    // [3.7 Y-OYUNFILTRE] ruling 379: the in-game menu turns a filter on while the match runs, on the game's thread. The GPU programs are loaded at
    // the app's start; what is left of a first use (the k-times textures, the driver's first draw of each program) is done here, before the
    // match, behind the frame that is cleared next. Returns ms (-1: the CPU route, nothing to do).
    double warm(const blt2::UiRect& r) {
        if (!gpu_up_ || r.w <= 0 || r.h <= 0) return -1;
        const double t0 = clock_ms();
        std::vector<uint32_t> px(2 * kScreenPx);
        blt2::switch_host::fcheck::fill_busy_frame(px.data());
        const SDL_Rect td{r.x, r.y, r.w, r.h / 2}, bd{r.x, r.y + r.h / 2, r.w, r.h - r.h / 2};
        int fb_w = 0, fb_h = 0;
        SDL_GetRendererOutputSize(ren_, &fb_w, &fb_h);
        SDL_RenderFlush(ren_);
        const int s = gpu_scale(td.w, td.h);
        for (blt2::DisplayFilter f : {blt2::DisplayFilter::Xbrz, blt2::DisplayFilter::Hqx, blt2::DisplayFilter::Crt})
            if (!gpu_.draw(f, s, px.data(), px.data() + kScreenPx, true, td, bd, fb_w, fb_h)) say(true, "display filter: '%s' not drawn before the match (%s)", to_string(f), gpu_.why().c_str());
        g_valid_ = false;   // the source textures hold this picture now
        const double ms = clock_ms() - t0;
        say(false, "display filter: before the match, xBRZ / HQx %dx and CRT drawn once (%.1f ms)", s, ms);
        return ms;
    }

    blt2::DisplayFilter shown() const { return guard_.checking() ? check_ : active_; }
    bool checking() const { return guard_.checking(); }

    void fill(blt2::UiDisplayFilter& d, double now) const {
        d.offered = offer_.offered;
        d.available = offer_.available;
        d.unfit = offer_.unfit;
        d.checking = guard_.checking();
        d.checking_filter = check_;
        d.check_left_s = float(guard_.check_left_s(now));
        d.active = shown();
    }

    // the DS picture of this frame, in place of main_ps4.cpp's two SDL_RenderCopy calls (Standart: exactly those)
    void draw(const DrawIn& in) {
        const blt2::DisplayFilter f = shown();
        const bool checking = guard_.checking();
        in_game_ = in.ds_visible;
        cur_upload_ms_ = 0;
        cur_wait_ms_ = 0;
        cur_gpu_ms_ = 0;
        // the picture: the session's frame (shown, or behind another screen while a check runs), else the check's own picture
        const bool have_session_px = in.session && in.top && in.bottom;
        const bool use_check_pic = checking && !in.ds_visible && (!have_session_px || !in.stepping);
        load_ms_ = 0;
        if (!in.ds_visible && !checking) return;   // a menu without a check: nothing behind it (as today)
        if (use_check_pic) prepare_check_picture(have_session_px ? in.top : nullptr, have_session_px ? in.bottom : nullptr);
        // [3.7 Y-OYUNFILTRE] the emulation's share is added only where no game runs: with the match (or its menu) on screen the check measures
        // the game's own frames, also while the room waits for a late player (a load of ours there would make everybody else wait)
        if (checking && !in.ds_visible) load_ms_ = check_load_ms();
        const uint32_t* top = use_check_pic ? chk_px_.data() : in.top;
        const uint32_t* bot = use_check_pic ? chk_px_.data() + kScreenPx : in.bottom;
        SDL_Texture* st = use_check_pic ? chk_tex_[0] : in.std_top;
        SDL_Texture* sb = use_check_pic ? chk_tex_[1] : in.std_bot;
        const blt2::UiRect& r = in.rect;
        const SDL_Rect td{r.x, r.y, r.w, r.h / 2}, bd{r.x, r.y + r.h / 2, r.w, r.h - r.h / 2};
        const Kind k = cpu_kind(f);
        bool drawn = false;
        gpu_drawn_ = false;
        if (gpu_up_ && f != blt2::DisplayFilter::Standard && top && bot) {   // [Y-PS4GPU2] the GPU path: this frame, in this frame
            const void* src_id = use_check_pic ? static_cast<const void*>(this) : in.session;
            const uint64_t seq = use_check_pic ? chk_seq_ : in.frames;
            // a check's own picture is filtered anew every frame, as a session's frames would be (the honest check)
            const bool fresh = !g_valid_ || src_id != g_src_ || seq != g_seq_ || use_check_pic;
            const int s = gpu_scale(td.w, td.h);
            int fb_w = 0, fb_h = 0;
            SDL_GetRendererOutputSize(ren_, &fb_w, &fb_h);
            SDL_RenderFlush(ren_);   // SDL's queued draws (the clear) go first; then the passes; then SDL's own state again
            const double t0 = clock_ms();
            if (gpu_.draw(f, s, top, bot, fresh, td, bd, fb_w, fb_h)) {
                drawn = true;
                gpu_drawn_ = true;
                g_valid_ = true;
                g_src_ = src_id;
                g_seq_ = seq;
                cur_gpu_ms_ = clock_ms() - t0;
                if (f != blt2::DisplayFilter::Crt) last_scale_ = s;
            } else {
                gpu_failed(f);
            }
        }
        if (!drawn && k != Kind::None && top && bot && !(k == Kind::Hqx && !(offer_.offered & kBitHqx))) {
            const int s = choose_scale(td.w, td.h);
            if (!pipe_) {
                pipe_ = std::make_unique<Pipe>(kWorkers);
                say(true, "display filter: CPU pipeline up (%d worker threads)", pipe_->workers());
            }
            pipe_->wait();
            cur_wait_ms_ = pipe_->last_wait_ms();
            const Pipe::Out o = pipe_->ready();   // the previous frame's image (the workers filter the next one now)
            // hand the newest frame over: a new DS frame of the session, or the check picture every frame (as a session would)
            const void* src_id = use_check_pic ? static_cast<const void*>(this) : in.session;
            const uint64_t seq = use_check_pic ? ++chk_seq_ : in.frames;
            if (checking || src_id != sub_src_ || seq != sub_seq_ || k != sub_kind_ || s != sub_scale_) {
                pipe_->submit(k, s, top, bot, seq);
                sub_src_ = src_id;
                sub_seq_ = seq;
                sub_kind_ = k;
                sub_scale_ = s;
                ++submits_;
            }
            if (o.valid && o.kind == k && o.scale == s) {
                if (!(up_valid_ && up_seq_ == o.seq && up_kind_ == k && up_scale_ == s && up_src_ == src_id)) upload(*o.bands, s);
                up_valid_ = ftex_[0] && ftex_[1];
                up_seq_ = o.seq;
                up_kind_ = k;
                up_scale_ = s;
                up_src_ = src_id;
                work_ms_ = o.work_ms;
            }
            if (up_valid_ && up_kind_ == k && up_scale_ == s) {
                SDL_RenderCopy(ren_, ftex_[0], nullptr, &td);
                SDL_RenderCopy(ren_, ftex_[1], nullptr, &bd);
                drawn = true;
            }
            last_scale_ = s;
        }
        if (!drawn) {   // Standart, CRT, or the first frame of a CPU filter (its image comes one frame later)
            if (!use_check_pic && in.upload_std) in.upload_std();   // [Y-PS4GPU2] REV-PS4FLT-7: only when they are drawn
            if (st) SDL_RenderCopy(ren_, st, nullptr, &td);
            if (sb) SDL_RenderCopy(ren_, sb, nullptr, &bd);
        }
        if (f == blt2::DisplayFilter::Crt && !gpu_drawn_) {
            ensure_crt(td.w, td.h);
            if (crt_tex_) {
                SDL_RenderCopy(ren_, crt_tex_, nullptr, &td);
                SDL_RenderCopy(ren_, crt_tex_, nullptr, &bd);
            }
        }
    }

    // the check's added emulation share, on the loop's thread, just before the present (0 = none this frame)
    void burn_check_load(double (*now)()) {
        if (load_ms_ <= 0) return;
        if (!burner_) burner_ = std::make_unique<blt2::switch_host::fcheck::LoadBurner>();
        burner_->burn(load_ms_, now);
    }

    // one 1x play frame of a session (the check's load source; RAM only): its step time
    void play_step(double step_ms) { play_.add(step_ms, blt2::switch_host::fcheck::kRefEmuMhz * 1000000u); }   // (the PS4 has one clock: no normalising)
    // a session ended: its frame for later checks (when busy enough) and its typical step
    void session_ended(const uint32_t* top, const uint32_t* bottom) {
        if (top && bottom && blt2::switch_host::fcheck::frame_is_busy_enough(top, bottom)) {
            captured_.assign(top, top + kScreenPx);
            captured_.insert(captured_.end(), bottom, bottom + kScreenPx);
        }
        const bool taken = play_.end_session();
        if (play_.last_frames() > 0)
            say(false, "display filter: play load of this session %.2f ms over %ld 1x frames (%s)", play_.last_mean_ms(), play_.last_frames(),
                taken ? "the next checks use it, capped at 10.6 ms" : "too few frames: unchanged");
        sub_src_ = nullptr;   // the next session's frames are new pictures
        up_valid_ = false;
    }

    // once per presented frame: the check / the watchdog, their reports, the 10 s line while a CPU filter plays
    void after_present(const blt2::present::FrameSample& s) {
        if (s.now_s >= 0) last_now_s_ = s.now_s;
        if (guard_.checking() && s.now_s >= 0) {
            if (guard_.check_held()) {   // [Y-OYUNFILTRE] the check waited for the game: its cost starts with its window
                cost_.reset();
                cost_.set_budget(guard_.frame_budget_ms());
            }
            cost_.add(s.local_ms);
        }
        if (s.session_live && s.not_play == 0 && (cpu_kind(shown()) != Kind::None || gpu_drawn_)) stat_frame(s);
        const blt2::present::GuardEvent e = guard_.on_frame(s);
        blt2::present::FilterGuard::SkippedRun sk;
        if (guard_.take_skipped(&sk))
            say(false, "display filter: not judged for %.1f s (%s): %llu presents, %llu DS frames, cost mean %.2f max %.2f ms", sk.seconds(),
                blt2::present::not_play_text(sk.why).c_str(), (unsigned long long)sk.presents, (unsigned long long)sk.ds_frames,
                sk.cost_mean_ms, sk.cost_max_ms);
        switch (e) {
            case blt2::present::GuardEvent::None: break;
            case blt2::present::GuardEvent::CheckPassed:
                active_ = check_;
                check_line("passed");
                if (report_) report_(blt2::app::DisplayFilterReport::Kind::CheckPassed, active_, guard_.measured_fps(), detail());
                break;
            case blt2::present::GuardEvent::CheckFailed:
            case blt2::present::GuardEvent::CheckNotMeasured: {
                const bool nm = e == blt2::present::GuardEvent::CheckNotMeasured;
                check_line(nm ? "not measured" : "FAILED");
                const blt2::DisplayFilter tried = check_;
                active_ = prev_;
                if (active_ != blt2::DisplayFilter::Standard) guard_.watch(s.now_s);
                if (report_)
                    report_(nm ? blt2::app::DisplayFilterReport::Kind::NotMeasured : blt2::app::DisplayFilterReport::Kind::CheckFailed, tried,
                            guard_.measured_fps(), detail());
                break;
            }
            case blt2::present::GuardEvent::WatchdogFired: {
                const blt2::DisplayFilter was = active_;
                say(true, "display filter: WATCHDOG turned '%s' off: room %.2f FPS for 10 s, this console's frame cost %.2f ms (budget %.2f)",
                    to_string(was), guard_.measured_fps(), guard_.local_cost_ms(), guard_.frame_budget_ms());
                active_ = blt2::DisplayFilter::Standard;
                if (report_) report_(blt2::app::DisplayFilterReport::Kind::WatchdogOff, was, guard_.measured_fps(), detail());
                break;
            }
        }
    }

    double check_load() const { return load_ms_; }   // the load the last draw() asked for (tests)
    const blt2::present::FilterGuard& guard() const { return guard_; }
    bool cpu_shown() const { return cpu_kind(shown()) != Kind::None; }
    bool gpu_up() const { return gpu_up_; }   // [Y-PS4GPU2]
    double upload_ms() const { return cur_upload_ms_; }
    double wait_ms() const { return cur_wait_ms_; }

private:
    static constexpr int kWorkers = 2;   // the trial's passing configuration ("para", 2 threads)

    template <class... A>
    void say(bool flush, const char* fmt, A... a) {
        if (!log_) return;
        char b[600];
        std::snprintf(b, sizeof b, fmt, a...);
        log_(flush && !in_game_, b);   // [3.7 Y-OYUNFILTRE] no disk flush on the game's thread while a match is on screen
    }
    static const char* to_string(blt2::DisplayFilter f) { return blt2::to_string(f); }
    static void destroy(SDL_Texture*& t) {
        if (t) SDL_DestroyTexture(t);
        t = nullptr;
    }
    std::string detail() const {
        char b[160];
        if (gpu_up_) {   // [Y-PS4GPU2]
            const blt2::DisplayFilter f = guard_.checking() ? check_ : active_;
            if (f == blt2::DisplayFilter::Crt) std::snprintf(b, sizeof b, "PS4 GPU CRT pass");
            else std::snprintf(b, sizeof b, "PS4 GPU %dx", last_scale_ > 0 ? last_scale_ : 3);
            return b;
        }
        if (cpu_kind(guard_.checking() ? check_ : active_) != Kind::None || cpu_kind(check_) != Kind::None)
            std::snprintf(b, sizeof b, "PS4 CPU %dx, %d workers", last_scale_ > 0 ? last_scale_ : 3, kWorkers);
        else
            std::snprintf(b, sizeof b, "PS4 GPU multiply overlay");
        return b;
    }
    void check_line(const char* what) {
        say(true, "display filter: check of '%s' %s: %.2f FPS (rule 59.5); frame cost mean %.2f max %.2f ms, %d of %d frames over %.1f ms; "
                  "added emulation load %.1f ms; %s",
            to_string(check_), what, guard_.measured_fps(), cost_.mean_ms(), cost_.max_ms(), cost_.over(), cost_.frames(),
            1000.0 / guard_.config().min_fps, last_load_ms_, detail().c_str());
    }

    // [Y-PS4GPU2] a GPU draw failed: the CPU route from now on (HQx is not offered there: a shown HQx goes to Standart with the
    // app's existing "could not build" note)
    void gpu_failed(blt2::DisplayFilter f) {
        say(true, "display filter GPU: draw of '%s' FAILED (%s): the GPU path is off for this run, the CPU route draws", to_string(f),
            gpu_.why().c_str());
        gpu_up_ = false;
        g_valid_ = false;
        blt2::present::FilterOfferInput oi;
        oi.build_offered = offered_bits(false);
        oi.gl_possible = true;
        oi.gl_failed = false;
        offer_ = blt2::present::filter_offer(oi);
        if (shown() == blt2::DisplayFilter::Hqx) {
            const bool was_check = guard_.checking();
            guard_.stop();
            active_ = was_check && blt2::present::filter_selectable(offer_, prev_) ? prev_ : blt2::DisplayFilter::Standard;
            if (active_ != blt2::DisplayFilter::Standard) guard_.watch(last_now_s_);
            if (report_) report_(blt2::app::DisplayFilterReport::Kind::BuildFailed, blt2::DisplayFilter::Hqx, 0.0, "PS4 GPU draw failed: " + gpu_.why());
        }
    }

    double check_load_ms() {
        double ms = kCheckEmuMs;
        if (play_.known()) ms = std::min(play_.ms_at_ref(), kCheckEmuMs);
        last_load_ms_ = ms;
        return ms;
    }

    void prepare_check_picture(const uint32_t* top, const uint32_t* bottom) {
        if (chk_ready_) return;
        chk_px_.resize(2 * kScreenPx);
        const char* src = "generated busy picture";
        if (top && bottom && blt2::switch_host::fcheck::frame_is_busy_enough(top, bottom)) {
            std::copy(top, top + kScreenPx, chk_px_.begin());
            std::copy(bottom, bottom + kScreenPx, chk_px_.begin() + long(kScreenPx));
            src = "the session's frame";
        } else if (captured_.size() == 2 * kScreenPx) {
            chk_px_ = captured_;
            src = "the last session's frame";
        } else {
            blt2::switch_host::fcheck::fill_busy_frame(chk_px_.data());
        }
        for (int i = 0; i < 2; ++i) {
            if (!chk_tex_[i]) {
                SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
                chk_tex_[i] = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, kW, kH);
                if (chk_tex_[i]) SDL_SetTextureBlendMode(chk_tex_[i], SDL_BLENDMODE_NONE);
            }
            if (chk_tex_[i]) SDL_UpdateTexture(chk_tex_[i], nullptr, chk_px_.data() + size_t(i) * kScreenPx, kW * 4);
        }
        chk_ready_ = true;
        say(false, "display filter: the check shows %s (edge density %.2f)", src,
            blt2::switch_host::fcheck::edge_density(chk_px_.data(), chk_px_.data() + kScreenPx));
    }

    void upload(const std::vector<Band>& bands, int s) {
        const int tw = kW * s, th = kH * s;
        if (ftex_w_ != tw || ftex_h_ != th) {
            for (SDL_Texture*& t : ftex_) destroy(t);
            SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");   // the k-times image drawn into the rect bilinearly (as the desktop)
            for (SDL_Texture*& t : ftex_) {
                t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, tw, th);
                if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
            }
            SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
            ftex_w_ = tw;
            ftex_h_ = th;
            say(true, "display filter: textures %dx%d x2 (%s)", tw, th, ftex_[0] && ftex_[1] ? "ok" : SDL_GetError());
        }
        const double t0 = clock_ms();
        for (const Band& b : bands) {
            if (!ftex_[b.screen]) continue;
            const SDL_Rect rr{0, b.y0 * s, tw, (b.y1 - b.y0) * s};
            SDL_UpdateTexture(ftex_[b.screen], &rr, b.inner(), tw * 4);
        }
        cur_upload_ms_ = clock_ms() - t0;
    }

    void ensure_crt(int w, int h) {
        if (crt_tex_ && crt_w_ == w && crt_h_ == h) return;
        destroy(crt_tex_);
        std::vector<uint32_t> px;
        crt_overlay(w, h, px);
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");   // drawn 1:1: no resampling of the scanlines
        crt_tex_ = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
        if (crt_tex_) {
            SDL_UpdateTexture(crt_tex_, nullptr, px.data(), w * 4);
            SDL_SetTextureBlendMode(crt_tex_, SDL_BLENDMODE_MOD);
        }
        crt_w_ = w;
        crt_h_ = h;
        say(true, "display filter: CRT overlay %dx%d (%s)", w, h, crt_tex_ ? "ok" : SDL_GetError());
    }

    static double clock_ms() {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // the 10 s line while a CPU filter plays: how long the loop waited for the workers, their time, the upload, the frame cost
    void stat_frame(const blt2::present::FrameSample& s) {
        if (st_t0_ < 0) st_t0_ = s.now_s;
        ++st_n_;
        st_wait_ += cur_wait_ms_;
        st_wait_max_ = std::max(st_wait_max_, cur_wait_ms_);
        st_work_ += work_ms_;
        st_work_max_ = std::max(st_work_max_, work_ms_);
        st_up_ += cur_upload_ms_;
        st_up_max_ = std::max(st_up_max_, cur_upload_ms_);
        st_gpu_ += cur_gpu_ms_;
        st_gpu_max_ = std::max(st_gpu_max_, cur_gpu_ms_);
        st_cost_ += std::max(0.0, s.local_ms);
        st_cost_max_ = std::max(st_cost_max_, s.local_ms);
        if (s.local_ms > 1000.0 / 59.5) ++st_over_;
        if (s.now_s - st_t0_ < 10.0) return;
        const double n = double(st_n_);
        if (gpu_drawn_)   // [Y-PS4GPU2] the GPU path: the loop thread's time in the upload + passes + draw calls
            say(false, "display filter: %s %s in play on the GPU, %d frames / %.1f s: GPU path calls %.2f / %.2f ms; frame cost %.2f / %.2f ms, "
                       "%d over 16.8 ms; uploads %llu",
                to_string(shown()), shown() == blt2::DisplayFilter::Crt ? "pass" : (std::to_string(last_scale_) + "x").c_str(), st_n_,
                s.now_s - st_t0_, st_gpu_ / n, st_gpu_max_, st_cost_ / n, st_cost_max_, st_over_, (unsigned long long)gpu_.uploads());
        else
        say(false, "display filter: %s %dx in play, %d frames / %.1f s: loop waited for the workers mean %.2f max %.2f ms; workers %.2f / %.2f ms; "
                   "upload %.2f / %.2f ms; frame cost %.2f / %.2f ms, %d over 16.8 ms; submits %llu",
            to_string(shown()), last_scale_, st_n_, s.now_s - st_t0_, st_wait_ / n, st_wait_max_, st_work_ / n, st_work_max_, st_up_ / n,
            st_up_max_, st_cost_ / n, st_cost_max_, st_over_, (unsigned long long)submits_);
        st_t0_ = s.now_s;
        st_n_ = st_over_ = 0;
        st_wait_ = st_wait_max_ = st_work_ = st_work_max_ = st_up_ = st_up_max_ = st_cost_ = st_cost_max_ = 0;
        st_gpu_ = st_gpu_max_ = 0;
    }

    SDL_Renderer* ren_ = nullptr;
    ReportFn report_;
    LogFn log_;
    blt2::present::FilterOffer offer_;
    blt2::present::FilterGuard guard_;
    blt2::DisplayFilter active_ = blt2::DisplayFilter::Standard;   // on screen outside a check (watched)
    blt2::DisplayFilter check_ = blt2::DisplayFilter::Standard;    // being checked (on screen during the check)
    blt2::DisplayFilter prev_ = blt2::DisplayFilter::Standard;     // on screen before the check (back to it when it fails)
    std::unique_ptr<Pipe> pipe_;
    GpuFilters gpu_;                  // [Y-PS4GPU2] the GPU path
    bool gpu_up_ = false, gpu_drawn_ = false;
    bool g_valid_ = false;            // what the GPU source textures hold
    const void* g_src_ = nullptr;
    uint64_t g_seq_ = 0;
    double cur_gpu_ms_ = 0, st_gpu_ = 0, st_gpu_max_ = 0;
    double last_now_s_ = 0;
    bool in_game_ = false;            // [3.7 Y-OYUNFILTRE] the match (or its menu) is on screen
    SDL_Texture* ftex_[2] = {nullptr, nullptr};
    int ftex_w_ = 0, ftex_h_ = 0;
    SDL_Texture* crt_tex_ = nullptr;
    int crt_w_ = 0, crt_h_ = 0;
    SDL_Texture* chk_tex_[2] = {nullptr, nullptr};
    std::vector<uint32_t> chk_px_, captured_;
    bool chk_ready_ = false;
    uint64_t chk_seq_ = 0;
    const void* sub_src_ = nullptr;   // what was handed to the workers last
    uint64_t sub_seq_ = ~0ull;
    Kind sub_kind_ = Kind::None;
    int sub_scale_ = 0;
    bool up_valid_ = false;           // what the filtered textures hold
    uint64_t up_seq_ = 0;
    Kind up_kind_ = Kind::None;
    int up_scale_ = 0;
    const void* up_src_ = nullptr;
    int last_scale_ = 0;
    uint64_t submits_ = 0;
    double work_ms_ = 0, cur_wait_ms_ = 0, cur_upload_ms_ = 0;
    double load_ms_ = 0, last_load_ms_ = 0;
    std::unique_ptr<blt2::switch_host::fcheck::LoadBurner> burner_;
    blt2::switch_host::fcheck::PlayLoad play_;
    blt2::switch_host::fcheck::CostStats cost_;
    double st_t0_ = -1;
    int st_n_ = 0, st_over_ = 0;
    double st_wait_ = 0, st_wait_max_ = 0, st_work_ = 0, st_work_max_ = 0, st_up_ = 0, st_up_max_ = 0, st_cost_ = 0, st_cost_max_ = 0;
};

}  // namespace ps4filter
