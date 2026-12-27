// ps4/src/ps4_filter.h -- [3.7 Y-PS4FILTRE2] the display filters of the PS4 (Açık İşler PS4-FILTRE; owner rulings 364, 367;
// docs/v37/Y-PS4FILTRE2.md). The PS4 present path only: no other platform compiles this file.
//
// Why the PS4 is different: the filters of the other platforms are GLSL passes (app20/present/filter_chain.*); the console's
// Piglet loads only precompiled shader binaries and there is no Orbis shader compiler here (docs/v37/Y-PS4FILTRE.md §1). So:
//   xBRZ   the port's own CPU form (app20/present/xbrz.cpp xbrz_cpu, unchanged, picture-equal to the GLSL by present_tests) on
//          the CPU, at 2x or 3x (the integer nearest to the DS rect's scale, clamped to 2..3; 1080p: 3x). The trial T-55 on the
//          owner's PS4 Pro (base mode, game load modelled at 10.6 ms + 2 x 4 ms) passed 2x (frame p95 12.18 ms) and 3x (13.43 ms)
//          ONLY when the filter runs on 2 worker threads in parallel with the next game step ("para"); serial failed at every
//          scale and 4x failed everywhere, so 4x is never used here;
//   HQx    the same pipeline with hqx_cpu (unchanged). NOT offered on this route until the console measures it "para" (kOfferHqxCpu;
//          the trial program ps4/probes/filter has the modes since this job);
//   CRT    no CPU work: a precomputed scanline + aperture-grille texture at the DS screen's size on the TV, drawn over the DS
//          picture with the multiply blend through PacBrew's existing precompiled texture shader (trial: 11.5 ms, passed).
//          It only darkens: no beam bloom, no gamma (ruling 367: "Olur").
//
// [3.7 Y-PS4GPU2] Since the GPU stage (ps4_gpu_filter.h) this file is the FALL-BACK route: ps4_filter_host.h draws xBRZ, HQx and the
// real CRT on the GPU in the frame itself (no latency) whenever every GPU program loaded at start, and uses what follows only when
// one did not (or a GPU draw failed).
//
// The pipeline (Pipe): the loop thread hands frame N (both screens, copied) to 2 worker threads and goes on (UI, present, the
// pacing wait, the next events and the next game step); at the next frame's draw it waits for that job, uploads its image and
// hands over frame N+1. So the screen shows frame N while the game steps N+1: exactly ONE frame of display latency on every
// frame of steady play (the filtered image of a frame belongs to that frame: Out::seq). The emulation never sees any of it: the
// workers read a copy of the finished DS pixels; nothing here touches the session, its timing, sets or replays.
//
// Each screen is cut into row bands (one band per screen for <= 2 workers); a band is filtered by the unchanged reference
// function with a halo (2 rows for xBRZ's 4x4 corner kernel, 1 row for HQx's 3x3), so any band split gives the same picture as
// one call over the whole screen (tests: ps4/tests/filter_pipe_test.cpp, the trial's frame-0 self-check).
// Threads: std::thread (the console's pthread_create wrap names them), untimed condition waits only (PS4-8: the ETIMEDOUT
// mismatch of timed waits), no stdio on the workers (musl's stdio is unlocked on the console; only the loop thread logs).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ps4filter {

inline constexpr int kW = 256, kH = 192;
inline constexpr size_t kScreenPx = size_t(kW) * size_t(kH);

enum class Kind : uint8_t { None, Xbrz, Hqx };   // the CPU filters (CRT has no CPU part)
const char* to_string(Kind k);

// the filters the PS4 offers in Ayarlar > Ekran, bits (1 << DisplayFilter): Standard | xBRZ | CRT, + HQx when offered on the route
// that draws: [3.7 Y-PS4GPU2] ruling 372: HQx is offered on the GPU path (ps4_gpu_filter.h; the console run T-59 drew it bit for bit
// at the unfiltered cost). The CPU route (the GPU programs did not load) keeps it off until HQx "para" is measured on a console.
inline constexpr bool kOfferHqx = true;       // the GPU path
inline constexpr bool kOfferHqxCpu = false;   // [Y-PS4FILTRE2] the CPU route (probe modes hqx-*-para)
inline constexpr uint8_t kBitStandard = 1u << 0, kBitXbrz = 1u << 1, kBitCrt = 1u << 2, kBitHqx = 1u << 3;   // = DisplayFilter order
inline constexpr uint8_t offered_bits(bool gpu = false) {
    return uint8_t(kBitStandard | kBitXbrz | kBitCrt | ((gpu ? kOfferHqx : kOfferHqxCpu) ? kBitHqx : 0));
}

// the CPU scale for one DS screen shown at rect_w x rect_h: the integer nearest to the rect's scale (as the desktop's
// auto_xbrz_scale / auto_hqx_scale), clamped to 2..3 (xBRZ 4x failed on the console; 1080p: 720x540 -> 3)
int choose_scale(int rect_w, int rect_h);

// halo rows a band needs above and below for an exact result
int halo_of(Kind k);

// One band: source rows [y0, y1) of one screen; buf holds the band's output with its halo rows, inner = its first delivered row.
struct Band {
    int screen = 0, y0 = 0, y1 = 0;
    std::vector<uint32_t> buf;
    size_t inner_off = 0;   // offset of the first delivered output row in buf
    const uint32_t* inner() const { return buf.data() + inner_off; }
};
// the bands of both screens for `per_screen` bands per screen (screen 0 first, rows in order)
void make_bands(std::vector<Band>& out, Kind k, int scale, int per_screen);
// filter one band from its screen's 256x192 source (pure; any thread)
void run_band(Kind k, int scale, const uint32_t* screen, Band& b);
// FNV-1a over the delivered rows of one screen's bands, in row order (the trial's self-check hash)
uint64_t hash_screen(const std::vector<Band>& bands, int screen, int scale);
// FNV-1a over a whole w x h picture (the single-call reference of the tests)
uint64_t hash_pixels(const uint32_t* px, size_t n);

// The CRT multiply texture for ONE DS screen shown at w x h TV pixels (0xAARRGGBB words, alpha 0xFF): per TV row the
// scanline weight of its position inside its DS row (a Gaussian around the row centre), and from 2.5 TV pixels per DS pixel an
// RGB aperture grille per TV column. Drawn 1:1 (no resampling) over the picture with SDL_BLENDMODE_MOD.
void crt_overlay(int w, int h, std::vector<uint32_t>& out);

// The pipeline of one display (see the file comment). Created when a CPU filter is first shown; its threads then wait idle.
class Pipe {
public:
    explicit Pipe(int workers = 2);
    ~Pipe();   // joins the workers (waits for a job in flight first)
    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;

    int workers() const { return int(th_.size()); }
    // copies both screens and hands them to the workers; waits first if a job is still in flight (never two jobs at once)
    void submit(Kind k, int scale, const uint32_t* top, const uint32_t* bottom, uint64_t seq);
    void wait();          // the job in flight (if any) is finished; its slot becomes the ready one
    bool in_flight() const { return flight_ >= 0; }

    struct Out {
        bool valid = false;
        Kind kind = Kind::None;
        int scale = 0;
        uint64_t seq = 0;                    // the caller's number of the frame this image belongs to
        const std::vector<Band>* bands = nullptr;
        double work_ms = 0;                  // the workers' time from the hand-over to the last band
    };
    // the last finished job (valid until the second submit after this call: double-buffered, the next job writes the other slot)
    Out ready() const;

    double last_wait_ms() const { return last_wait_ms_; }   // how long the last wait() blocked the caller

private:
    struct Slot {
        Kind kind = Kind::None;
        int scale = 0;
        uint64_t seq = 0;
        bool done = false;
        std::vector<uint32_t> src[2];
        std::vector<Band> bands;
        double t_submit = 0, work_ms = 0;
    };
    void loop(int id);
    void drain(Slot& s);
    static double now_ms();

    std::vector<std::thread> th_;
    std::mutex mu_;
    std::condition_variable cv_, done_cv_;
    uint64_t gen_ = 0;
    bool quit_ = false;
    int running_ = 0;
    std::atomic<int> next_{0};
    int ntask_ = 0;
    Slot slot_[2];
    int flight_ = -1;   // slot in flight, -1 = none
    int ready_ = -1;    // slot finished last, -1 = none
    double last_wait_ms_ = 0;
};

}  // namespace ps4filter
