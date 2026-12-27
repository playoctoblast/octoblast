// app20/present/pass_prof.h -- [v3.1 XBRZPERF] per-pass GPU and CPU time of the GL present path (docs/v31/w1_XBRZPERF.md;
// PLAN 8.1 ruling 127). Test builds only: the Switch NRO token "xbrzprof" (main_switch.cpp) and present_tests --xbrzprof.
//
// Why: the 9 Nov 2026 console run showed the xBRZ check at 30.00 FPS handheld at both 768 and 921.6 MHz with the same
// "own cost mean 33.1 ms ... the rest 24.2 ms (filter, UI, upload, GPU waits)", and docked at 50 / 30 FPS, while HQx (the
// same two DS screens, the same k) holds 60. The frame-level numbers cannot say which pass, which GL call or which wait
// costs it. This profiler can: one console run, docked and handheld, says where the time goes.
//
// A frame is a sequence of marks; a mark ends the segment named by it. Three ways of timing, chosen at init():
//   Timer   a GL_TIMESTAMP query at every mark (glQueryCounter: desktop GL 3.3 core; ES: GL_EXT_disjoint_timer_query),
//           read back a few frames later, never waiting. The GPU time of a segment = its mark minus the previous one, so a
//           GPU wait inside the frame (a framebuffer-0 acquire, a dependency) shows in the segment that waited. When the
//           context has the GL time (glGetInteger64v(GL_TIMESTAMP) is not 0), the frame's first mark minus the GL time
//           read when the frame began is the queue: how far the GPU ran behind the CPU (only 0..1000 ms counts: a GL
//           time on another base, e.g. a CPU-clock estimate, would give nonsense, and the line then has no queue).
//   Elapsed no timestamp counter (GL_QUERY_COUNTER_BITS 0, e.g. macOS): one GL_TIME_ELAPSED query per segment, ended and
//           the next begun at every mark (the same segments, no queue); the part after the last mark is "tail".
//           Neither gives a usable result within kGiveUpFrames frames: the next way down (Timer -> Elapsed -> Finish).
//           [v3.1 XBRZDEF] XR-STEPDOWN: Timer -> Elapsed deletes the queries and makes new ones (a query keeps the target of
//           its first use, GL_TIMESTAMP; glBeginQuery(GL_TIME_ELAPSED) on it is GL_INVALID_OPERATION).
//           [v3.1 XBRZDEF] Timer marks are UNRELIABLE per pass on the Switch (the 9 Nov 2026 console run, ACIK_ISLER
//           KONSOL-XBRZ): the xBRZ scaler's 16.2 ms (glFinish brackets at 768 MHz) showed up as "present" 10.3 ms and
//           "scale" 0.55 ms, i.e. a pass's GPU time lands in a later segment (the queries do not wait for the earlier
//           draws). The span (first to last mark) held up; per pass, Finish ("proffin") is the reference. The timer line
//           says so in its title.
//   Finish  glFinish at the frame's start and at every mark (CPU-side brackets): a segment's wall time = its GPU time plus
//           its submission, the frame start's finish = the backlog (the GPU work still running when the frame began). This
//           stalls the pipeline on purpose: the FPS of a Finish run is not the filter's FPS.
// Every mark also records the CPU time (steady clock): a GL call that blocks the CPU shows in its segment's CPU column.
//
// The numbers are kept per label (e.g. "xbrz k2"): a label change closes the current window. Once a second take_line()
// gives one log line with, per segment, the mean and max GPU ms and the mean and max CPU ms. The stats and the line
// format are pure (PassStats, tested in present_tests without GL); the GL part needs a current context.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace blt2::present {

// One window of segment times (pure, no GL).
class PassStats {
 public:
  void reset();
  void add_gpu(const char* seg, double ms);   // seg: a string literal (kept by pointer, compared by text)
  void add_cpu(const char* seg, double ms);
  void add_frame() { ++frames_; }
  void add_gpu_frame(double span_ms, double queue_ms);   // one resolved frame: first to last mark, queue (< 0 = unknown)
  void add_dropped() { ++dropped_; }                     // a frame whose GPU marks could not be issued (ring full)
  void touch(const char* seg) { find(seg); }              // the segment's place in the line (first touched, first listed)
  int frames() const { return frames_; }
  int gpu_frames() const { return gpu_frames_; }
  int dropped() const { return dropped_; }
  // "gpu ms mean/max: a 0.10/0.20 b ... | gpu span m/x, queue m/x | cpu ms mean/max: a ... | 60 frames (57 timed, 0 not)"
  std::string line(const char* gpu_title) const;
  // the mean GPU ms of a segment (-1 = none), for tests
  double gpu_mean(const char* seg) const;
  double cpu_mean(const char* seg) const;

 private:
  struct Seg {
    const char* name = nullptr;
    double gpu_sum = 0, gpu_max = 0, cpu_sum = 0, cpu_max = 0;
    int gpu_n = 0, cpu_n = 0;
  };
  Seg* find(const char* seg);
  const Seg* find(const char* seg) const;
  std::vector<Seg> segs_;   // in first-seen order (the frame's order)
  int frames_ = 0, gpu_frames_ = 0, dropped_ = 0, queue_n_ = 0;
  double span_sum_ = 0, span_max_ = 0, queue_sum_ = 0, queue_max_ = 0;
};

class PassProfiler {
 public:
  enum class Mode : uint8_t { Off, Timer, Elapsed, Finish };
  static constexpr int kFrames = 8;          // frames in flight (Timer)
  static constexpr int kMarks = 24;          // marks per frame
  // [v3.1 XBRZDEF] XR-STALECMT: a query mode with no usable result in this many frames steps down one way
  // (Timer -> Elapsed -> Finish)
  static constexpr int kGiveUpFrames = 180;

  // The context must be current. want = Timer falls back to Elapsed when the context has no timestamp counter, then to
  // Finish. Returns false only for Off or when not even glFinish is there. why: one line for the log (what and why).
  bool init(Mode want, bool es, std::string* why);
  void shutdown();   // the context must still be current (deletes the queries)
  Mode mode() const { return mode_; }
  const char* mode_name() const;
  bool on() const { return mode_ != Mode::Off; }

  void begin_frame();               // before the frame's first GL work
  void mark(const char* seg);       // the end of segment `seg` (GPU + CPU); a string literal
  void cpu_mark(const char* seg);   // a CPU-only segment ending now (e.g. the swap)
  void cpu_add(const char* seg, double ms);   // a CPU duration measured elsewhere (e.g. the emulation step or the burn)
  // the frame ends; `label` (copied) = what it drew, e.g. "xbrz k2 lut fuse"; a new label closes the current window
  void end_frame(const std::string& label);
  // once a second: the window's line ("" when the second is not over or nothing was drawn), then a new window
  std::string take_line(double now_s);
  // a line produced earlier (a label change, a step down), "" when none is waiting
  std::string take_pending();
  // [v3.1 XBRZDEF] tests only: the step down now, as kGiveUpFrames frames without a result would do it (between frames)
  void test_step_down() { step_down("stepped down by a test"); }

 private:
  struct Slot {
    bool pending = false;
    int n = 0;
    unsigned q[kMarks] = {};
    const char* names[kMarks] = {};
    bool gpu[kMarks] = {};
    int64_t gl_now_ns = 0;   // glGetInteger64v(GL_TIMESTAMP) at begin_frame (0 = unknown)
    std::string label;
  };
  void resolve(bool wait_all);
  void close_window(const char* why);
  double now_ms() const;
  void step_down(const char* why);   // Timer -> Elapsed -> Finish (said once)
  void order(const char* seg);       // the frame's segment order (the line lists them in it)
  bool queries() const { return mode_ == Mode::Timer || mode_ == Mode::Elapsed; }

  struct Dur {
    const char* name = nullptr;
    double ms = 0;
  };

  Mode mode_ = Mode::Off;
  bool es_ = false;
  Slot slots_[kFrames];
  int cur_ = -1;            // the slot of the frame being recorded (-1 = none: dropped or Finish)
  int next_ = 0;
  bool in_frame_ = false;
  bool frame_dropped_ = false;   // Timer: the ring was full at begin_frame (the GPU runs > kFrames frames behind)
  // the frame's own numbers, added to the window at end_frame (after its label is known)
  Dur frame_cpu_[kMarks + 4];
  Dur frame_gpu_[kMarks + 4];   // Finish only
  int frame_cpu_n_ = 0, frame_gpu_n_ = 0;
  const char* frame_order_[2 * kMarks + 8] = {};
  int frame_order_n_ = 0;
  bool elapsed_open_ = false;   // Elapsed: a query of the current frame is open
  double frame_t0_ = 0, last_t_ = 0;
  long frames_since_result_ = 0;
  bool any_result_ = false;
  std::string label_;       // the window's label
  PassStats stats_;
  double window_t0_ = -1;
  std::vector<std::string> pending_lines_;
  // GL entry points (SDL_GL_GetProcAddress; nothing of session/gl_api is changed)
  void (*gen_)(int, unsigned*) = nullptr;
  void (*del_)(int, const unsigned*) = nullptr;
  void (*counter_)(unsigned, unsigned) = nullptr;
  void (*get_qiv_)(unsigned, unsigned, int*) = nullptr;
  void (*get_qui64v_)(unsigned, unsigned, uint64_t*) = nullptr;
  void (*get_i64v_)(unsigned, int64_t*) = nullptr;
  void (*get_iv_)(unsigned, int*) = nullptr;
  void (*finish_)() = nullptr;
  void (*begin_q_)(unsigned, unsigned) = nullptr;
  void (*end_q_)(unsigned) = nullptr;
};

}  // namespace blt2::present
