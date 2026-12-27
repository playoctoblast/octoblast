// app20/present/pass_prof.cpp -- see pass_prof.h ([v3.1 XBRZPERF]).
#include "present/pass_prof.h"

#include <SDL.h>   // SDL_GL_GetProcAddress, SDL_GL_ExtensionSupported

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace blt2::present {

namespace {
constexpr unsigned kGlTimestamp = 0x8E28, kGlTimeElapsed = 0x88BF, kGlQueryCounterBits = 0x8864, kGlQueryResult = 0x8866,
                   kGlQueryResultAvailable = 0x8867, kGlGpuDisjoint = 0x8FBB;

// [v3.1 XBRZDEF] the Timer mode's per-pass split is not trustworthy on the Switch (pass_prof.h): said in every Timer line
const char* const kTimerTitle = "gpu ms (timer marks: per pass unreliable on the Switch, proffin is the reference)";
const char* const kTimerNote =
    "per-pass numbers in this mode are unreliable on the Switch (a pass's GPU time lands in a later segment; 9 Nov "
    "2026), the span is usable; the glFinish mode (NRO token proffin) is the per-pass reference";

const char* gpu_title(PassProfiler::Mode m) {
  return m == PassProfiler::Mode::Timer ? kTimerTitle
                                        : (m == PassProfiler::Mode::Elapsed ? "gpu ms" : "gpu wait ms (glFinish)");
}

void appendf(std::string* s, const char* fmt, double a, double b) {
  char t[64];
  std::snprintf(t, sizeof t, fmt, a, b);
  *s += t;
}
}  // namespace

// ── PassStats ──────────────────────────────────────────────────────────────────────────────────────────────────────

void PassStats::reset() { *this = PassStats(); }

PassStats::Seg* PassStats::find(const char* seg) {
  for (Seg& s : segs_) {
    if (s.name == seg || std::strcmp(s.name, seg) == 0) return &s;
  }
  segs_.push_back(Seg{});
  segs_.back().name = seg;
  return &segs_.back();
}

const PassStats::Seg* PassStats::find(const char* seg) const {
  for (const Seg& s : segs_) {
    if (s.name == seg || std::strcmp(s.name, seg) == 0) return &s;
  }
  return nullptr;
}

void PassStats::add_gpu(const char* seg, double ms) {
  Seg* s = find(seg);
  s->gpu_sum += ms;
  s->gpu_max = s->gpu_n == 0 ? ms : std::max(s->gpu_max, ms);
  ++s->gpu_n;
}

void PassStats::add_cpu(const char* seg, double ms) {
  Seg* s = find(seg);
  s->cpu_sum += ms;
  s->cpu_max = s->cpu_n == 0 ? ms : std::max(s->cpu_max, ms);
  ++s->cpu_n;
}

void PassStats::add_gpu_frame(double span_ms, double queue_ms) {
  span_sum_ += span_ms;
  span_max_ = gpu_frames_ == 0 ? span_ms : std::max(span_max_, span_ms);
  ++gpu_frames_;
  if (queue_ms >= 0) {
    queue_sum_ += queue_ms;
    queue_max_ = queue_n_ == 0 ? queue_ms : std::max(queue_max_, queue_ms);
    ++queue_n_;
  }
}

double PassStats::gpu_mean(const char* seg) const {
  const Seg* s = find(seg);
  return s && s->gpu_n ? s->gpu_sum / s->gpu_n : -1;
}

double PassStats::cpu_mean(const char* seg) const {
  const Seg* s = find(seg);
  return s && s->cpu_n ? s->cpu_sum / s->cpu_n : -1;
}

std::string PassStats::line(const char* gpu_title) const {
  std::string l = gpu_title;
  l += " mean/max:";
  bool any = false;
  for (const Seg& s : segs_) {
    if (s.gpu_n == 0) continue;
    l += ' ';
    l += s.name;
    appendf(&l, " %.2f/%.2f", s.gpu_sum / s.gpu_n, s.gpu_max);
    any = true;
  }
  if (!any) l += " -";
  if (gpu_frames_ > 0) appendf(&l, " | span %.2f/%.2f", span_sum_ / gpu_frames_, span_max_);
  if (queue_n_ > 0) appendf(&l, " queue %.2f/%.2f", queue_sum_ / queue_n_, queue_max_);
  l += " | cpu ms mean/max:";
  any = false;
  for (const Seg& s : segs_) {
    if (s.cpu_n == 0) continue;
    l += ' ';
    l += s.name;
    appendf(&l, " %.2f/%.2f", s.cpu_sum / s.cpu_n, s.cpu_max);
    any = true;
  }
  if (!any) l += " -";
  char t[96];
  std::snprintf(t, sizeof t, " | %d frames (%d gpu-timed, %d not timed)", frames_, gpu_frames_, dropped_);
  l += t;
  return l;
}

// ── PassProfiler ───────────────────────────────────────────────────────────────────────────────────────────────────

const char* PassProfiler::mode_name() const {
  switch (mode_) {
    case Mode::Timer: return "timer";
    case Mode::Elapsed: return "elapsed";
    case Mode::Finish: return "finish";
    case Mode::Off: break;
  }
  return "off";
}

double PassProfiler::now_ms() const {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool PassProfiler::init(Mode want, bool es, std::string* why) {
  shutdown();
  es_ = es;
  finish_ = reinterpret_cast<void (*)()>(SDL_GL_GetProcAddress("glFinish"));
  get_iv_ = reinterpret_cast<void (*)(unsigned, int*)>(SDL_GL_GetProcAddress("glGetIntegerv"));
  if (want == Mode::Off || finish_ == nullptr) {
    if (why) *why = want == Mode::Off ? "off" : "off (no glFinish)";
    return false;
  }
  mode_ = Mode::Finish;
  std::string reason = "glFinish brackets (asked)";
  if (want == Mode::Timer || want == Mode::Elapsed) {
    const char* sfx = es ? "EXT" : "";
    const bool ext_ok = !es || SDL_GL_ExtensionSupported("GL_EXT_disjoint_timer_query");
    auto load = [sfx](const char* base) { return SDL_GL_GetProcAddress((std::string(base) + sfx).c_str()); };
    gen_ = reinterpret_cast<void (*)(int, unsigned*)>(load("glGenQueries"));
    del_ = reinterpret_cast<void (*)(int, const unsigned*)>(load("glDeleteQueries"));
    counter_ = reinterpret_cast<void (*)(unsigned, unsigned)>(load("glQueryCounter"));
    begin_q_ = reinterpret_cast<void (*)(unsigned, unsigned)>(load("glBeginQuery"));
    end_q_ = reinterpret_cast<void (*)(unsigned)>(load("glEndQuery"));
    get_qiv_ = reinterpret_cast<void (*)(unsigned, unsigned, int*)>(load("glGetQueryObjectiv"));
    get_qui64v_ = reinterpret_cast<void (*)(unsigned, unsigned, uint64_t*)>(load("glGetQueryObjectui64v"));
    auto get_query_iv = reinterpret_cast<void (*)(unsigned, unsigned, int*)>(load("glGetQueryiv"));
    get_i64v_ = reinterpret_cast<void (*)(unsigned, int64_t*)>(SDL_GL_GetProcAddress("glGetInteger64v"));
    auto get_error = reinterpret_cast<unsigned (*)()>(SDL_GL_GetProcAddress("glGetError"));
    if (!ext_ok || !gen_ || !del_ || !get_qiv_ || !get_qui64v_) {
      reason = es ? "glFinish brackets (no GL_EXT_disjoint_timer_query)" : "glFinish brackets (no timer query entry points)";
    } else {
      int ts_bits = 0, el_bits = 0;
      if (get_query_iv) {
        get_query_iv(kGlTimestamp, kGlQueryCounterBits, &ts_bits);
        get_query_iv(kGlTimeElapsed, kGlQueryCounterBits, &el_bits);
      }
      if (get_error) while (get_error() != 0) {}
      char b[480];
      if (want == Mode::Timer && counter_ != nullptr && ts_bits > 0) {
        int64_t gl_now = 0;
        if (get_i64v_) get_i64v_(kGlTimestamp, &gl_now);
        if (get_error) while (get_error() != 0) {}
        mode_ = Mode::Timer;
        std::snprintf(b, sizeof b, "GL_TIMESTAMP queries (%d bits; the GL time %s), never waiting; %s", ts_bits,
                      gl_now != 0 ? "readable: the queue is logged" : "reads 0: no queue", kTimerNote);
        reason = b;
      } else if (begin_q_ != nullptr && end_q_ != nullptr && el_bits > 0) {
        mode_ = Mode::Elapsed;
        std::snprintf(b, sizeof b, "GL_TIME_ELAPSED per segment (%d bits; %s), never waiting", el_bits,
                      want == Mode::Timer ? "no timestamp counter: GL_QUERY_COUNTER_BITS 0" : "asked");
        reason = b;
      } else {
        std::snprintf(b, sizeof b, "glFinish brackets (no timer: timestamp bits %d, elapsed bits %d)", ts_bits, el_bits);
        reason = b;
      }
      if (queries()) {
        for (Slot& s : slots_) gen_(kMarks, s.q);
      }
    }
  }
  if (why) *why = reason;
  window_t0_ = -1;
  return true;
}

void PassProfiler::shutdown() {
  if (queries() && del_ != nullptr) {
    if (elapsed_open_ && end_q_ != nullptr) end_q_(kGlTimeElapsed);
    for (Slot& s : slots_) del_(kMarks, s.q);
  }
  for (Slot& s : slots_) s = Slot();
  mode_ = Mode::Off;
  cur_ = -1;
  next_ = 0;
  in_frame_ = false;
  elapsed_open_ = false;
  frames_since_result_ = 0;
  any_result_ = false;
  label_.clear();
  stats_.reset();
  frame_cpu_n_ = frame_gpu_n_ = frame_order_n_ = 0;
  window_t0_ = -1;
  pending_lines_.clear();
}

void PassProfiler::step_down(const char* why) {
  for (Slot& s : slots_) s.pending = false;
  const Mode from = mode_;
  close_window("step down");   // [v3.1 XBRZDEF] the old mode's numbers in their own line, not mixed with the new mode's
  window_t0_ = -1;
  if (elapsed_open_ && end_q_ != nullptr) end_q_(kGlTimeElapsed);   // (begin_frame calls this with none open)
  elapsed_open_ = false;
  // [v3.1 XBRZDEF] XR-STEPDOWN: the old queries go in every case. A query keeps the target of its first use, so the Timer
  // queries (GL_TIMESTAMP) cannot become GL_TIME_ELAPSED ones: Elapsed gets new names.
  if (del_ != nullptr) for (Slot& s : slots_) del_(kMarks, s.q);
  for (Slot& s : slots_) std::fill(std::begin(s.q), std::end(s.q), 0u);
  if (from == Mode::Timer && begin_q_ != nullptr && end_q_ != nullptr && gen_ != nullptr) {
    mode_ = Mode::Elapsed;
    for (Slot& s : slots_) gen_(kMarks, s.q);
  } else {
    mode_ = Mode::Finish;
  }
  cur_ = -1;   // no slot of the old mode is recorded into
  frames_since_result_ = 0;
  pending_lines_.push_back(std::string("[xbrzprof] ") + (from == Mode::Timer ? "timer" : "elapsed") + " queries " + why +
                           ": " + mode_name() + " from now on");
}

void PassProfiler::resolve(bool wait_all) {
  if (!queries()) return;
  if (es_ && get_iv_ != nullptr) {
    int disjoint = 0;
    get_iv_(kGlGpuDisjoint, &disjoint);
    if (disjoint) {   // the GPU's time base jumped: every pending result is meaningless
      for (Slot& s : slots_) s.pending = false;
      return;
    }
  }
  for (int i = 0; i < kFrames; ++i) {
    Slot& s = slots_[(next_ + i) % kFrames];
    if (!s.pending) continue;
    int avail = 0;
    get_qiv_(s.q[s.n - 1], kGlQueryResultAvailable, &avail);
    if (!avail && !wait_all) break;   // the GPU finishes them in order: the newer ones are not ready either
    uint64_t t[kMarks] = {};
    for (int j = 0; j < s.n; ++j) get_qui64v_(s.q[j], kGlQueryResult, &t[j]);
    s.pending = false;
    if (mode_ == Mode::Timer) {
      bool sane = t[0] != 0;
      for (int j = 1; j < s.n && sane; ++j) sane = t[j] >= t[j - 1];
      if (!sane) continue;   // a counter that does not count: no result (kGiveUpFrames then steps down)
    } else {
      uint64_t sum = 0;
      for (int j = 0; j < s.n; ++j) sum += t[j];
      if (sum == 0) continue;
    }
    any_result_ = true;
    frames_since_result_ = 0;
    if (s.label != label_) continue;   // a frame of the previous label
    if (mode_ == Mode::Timer) {
      for (int j = 1; j < s.n; ++j) stats_.add_gpu(s.names[j], double(t[j] - t[j - 1]) / 1e6);
      double queue = s.gl_now_ns != 0 ? double(int64_t(t[0]) - s.gl_now_ns) / 1e6 : -1.0;
      if (queue > 1000.0) queue = -1.0;   // the GL time on another base than the queries (a driver's CPU-time estimate)
      stats_.add_gpu_frame(double(t[s.n - 1] - t[0]) / 1e6, queue);
    } else {
      double span = 0;
      for (int j = 0; j < s.n; ++j) {
        stats_.add_gpu(s.names[j], double(t[j]) / 1e6);
        span += double(t[j]) / 1e6;
      }
      stats_.add_gpu_frame(span, -1.0);
    }
  }
}

void PassProfiler::order(const char* seg) {
  for (int i = 0; i < frame_order_n_; ++i) {
    if (frame_order_[i] == seg || std::strcmp(frame_order_[i], seg) == 0) return;
  }
  if (frame_order_n_ < int(sizeof frame_order_ / sizeof frame_order_[0])) frame_order_[frame_order_n_++] = seg;
}

void PassProfiler::begin_frame() {
  if (mode_ == Mode::Off) return;
  if (in_frame_ && elapsed_open_) {   // a frame that never ended: its open query ends unnamed
    end_q_(kGlTimeElapsed);
    elapsed_open_ = false;
  }
  in_frame_ = true;
  frame_cpu_n_ = frame_gpu_n_ = frame_order_n_ = 0;
  frame_t0_ = last_t_ = now_ms();
  cur_ = -1;
  frame_dropped_ = false;
  if (queries()) {
    resolve(false);
    if (!any_result_ && ++frames_since_result_ > kGiveUpFrames) {
      step_down(("gave no usable result in " + std::to_string(kGiveUpFrames) + " frames").c_str());
    }
  }
  if (queries()) {
    Slot& s = slots_[next_];
    if (s.pending) {
      frame_dropped_ = true;
      return;
    }
    cur_ = next_;
    next_ = (next_ + 1) % kFrames;
    s.gl_now_ns = 0;
    s.label.clear();
    if (mode_ == Mode::Timer) {
      if (get_i64v_ != nullptr) get_i64v_(kGlTimestamp, &s.gl_now_ns);
      counter_(s.q[0], kGlTimestamp);
      s.names[0] = "start";
    } else {
      begin_q_(kGlTimeElapsed, s.q[0]);
      s.names[0] = "tail";
      elapsed_open_ = true;
    }
    s.n = 1;
    return;
  }
  // Finish: the GPU work still running when this frame begins
  finish_();
  const double t = now_ms();
  frame_gpu_[frame_gpu_n_++] = {"backlog", t - last_t_};
  order("backlog");
  last_t_ = t;
}

void PassProfiler::mark(const char* seg) {
  if (!in_frame_) return;
  const double t = now_ms();
  if (frame_cpu_n_ < kMarks + 4) frame_cpu_[frame_cpu_n_++] = {seg, t - last_t_};
  order(seg);
  last_t_ = t;
  if (mode_ == Mode::Timer) {
    if (cur_ >= 0) {
      Slot& s = slots_[cur_];
      if (s.n < kMarks) {
        counter_(s.q[s.n], kGlTimestamp);
        s.names[s.n] = seg;
        ++s.n;
      }
    }
  } else if (mode_ == Mode::Elapsed) {
    if (cur_ >= 0 && elapsed_open_) {
      Slot& s = slots_[cur_];
      end_q_(kGlTimeElapsed);
      s.names[s.n - 1] = seg;
      if (s.n < kMarks) {
        begin_q_(kGlTimeElapsed, s.q[s.n]);
        s.names[s.n] = "tail";
        ++s.n;
      } else {
        elapsed_open_ = false;
      }
    }
  } else if (mode_ == Mode::Finish) {
    finish_();   // the segment's GPU work that was still running after its submission
    const double t2 = now_ms();
    if (frame_gpu_n_ < kMarks + 4) frame_gpu_[frame_gpu_n_++] = {seg, t2 - t};
    last_t_ = t2;
  }
}

void PassProfiler::cpu_mark(const char* seg) {
  if (!in_frame_) return;
  const double t = now_ms();
  if (frame_cpu_n_ < kMarks + 4) frame_cpu_[frame_cpu_n_++] = {seg, t - last_t_};
  order(seg);
  last_t_ = t;
}

void PassProfiler::cpu_add(const char* seg, double ms) {
  if (mode_ == Mode::Off || ms < 0) return;
  if (frame_cpu_n_ < kMarks + 4) frame_cpu_[frame_cpu_n_++] = {seg, ms};
  order(seg);
}

void PassProfiler::close_window(const char* why) {
  if (stats_.frames() > 0) {
    pending_lines_.push_back("[xbrzprof] " + label_ + " (" + mode_name() + ", " + why + "): " +
                             stats_.line(gpu_title(mode_)));
  }
  stats_.reset();
}

void PassProfiler::end_frame(const std::string& label) {
  if (!in_frame_) return;
  in_frame_ = false;
  if (mode_ == Mode::Elapsed && cur_ >= 0 && elapsed_open_) {
    end_q_(kGlTimeElapsed);   // the part after the last mark keeps the name "tail"
    elapsed_open_ = false;
  }
  if (label != label_) {
    close_window("label change");
    label_ = label;
    window_t0_ = -1;
  }
  const double t = now_ms();
  for (int i = 0; i < frame_order_n_; ++i) stats_.touch(frame_order_[i]);
  stats_.add_frame();
  for (int i = 0; i < frame_cpu_n_; ++i) stats_.add_cpu(frame_cpu_[i].name, frame_cpu_[i].ms);
  stats_.add_cpu("frame", t - frame_t0_);
  if (mode_ == Mode::Finish) {
    double span = 0;
    for (int i = 0; i < frame_gpu_n_; ++i) {
      stats_.add_gpu(frame_gpu_[i].name, frame_gpu_[i].ms);
      span += frame_gpu_[i].ms;
    }
    stats_.add_gpu_frame(span, -1.0);
  } else if (queries()) {
    if (cur_ >= 0) {
      slots_[cur_].pending = slots_[cur_].n > (mode_ == Mode::Timer ? 1 : 0);
      slots_[cur_].label = label;
    } else if (frame_dropped_) {
      stats_.add_dropped();
    }
  }
  cur_ = -1;
}

std::string PassProfiler::take_line(double now_s) {
  if (mode_ == Mode::Off) return std::string();
  if (window_t0_ < 0) window_t0_ = now_s;
  if (now_s - window_t0_ < 1.0) return std::string();
  resolve(false);
  std::string l;
  if (stats_.frames() > 0) {
    char b[48];
    std::snprintf(b, sizeof b, " %.1f s): ", now_s - window_t0_);
    l = "[xbrzprof] " + label_ + " (" + mode_name() + "," + b + stats_.line(gpu_title(mode_));
  }
  stats_.reset();
  window_t0_ = now_s;
  return l;
}

std::string PassProfiler::take_pending() {
  if (pending_lines_.empty()) return std::string();
  std::string l = pending_lines_.front();
  pending_lines_.erase(pending_lines_.begin());
  return l;
}

}  // namespace blt2::present
