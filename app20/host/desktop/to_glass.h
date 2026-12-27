// app20/host/desktop/to_glass.h -- [3.7 X-60HZ2] how long after its present a picture is on the glass, from the times macOS reports for each
// picture (MTLDrawable.presentedTime). For the full screen on the Mac (display_clock_macos.mm); no system headers, app_tests x_60hz2.
//
// A full screen picture goes one of two ways (measured, docs/v37/X-60HZ2.md):
//   directly       on the glass some 3 ms later, wherever the display is in its picture;
//   composited     as long as another program draws over the screen (a bar at the notch, a clock): macOS's window server takes the newest
//                  picture 1.5 ms after a refresh and shows it whole at a refresh.
// The aim (the middle of the display's pause) suits both: far from a torn picture on the first way, far from the window server's moment on the
// second. So the way does not matter, only the direct time does; while no picture went directly yet, kUsualS stands in for it.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace blt2::host {

class ToGlass {
 public:
  static constexpr double kDirectS = 0.008, kUsualS = 0.003, kStaleS = 3.0;
  static constexpr size_t kKeep = 31, kFirst = 60;

  uint64_t take() {   // a drawable was taken: its number
    std::lock_guard<std::mutex> l(m_);
    return ++n_;
  }
  void presented(double now) {   // the present of the newest one returned (main thread)
    std::lock_guard<std::mutex> l(m_);
    Ready& r = ready_[n_ % ready_.size()];
    if (n_ != 0 && r.n != n_) r = {n_, now};
  }
  void shown(uint64_t n, double at) {   // on the glass at `at` (a thread of Metal's)
    std::lock_guard<std::mutex> l(m_);
    const Ready& r = ready_[n % ready_.size()];
    if (r.n != n || !(at > r.t)) return;
    seen_ = at;
    ++count_;
    if (at - r.t < kDirectS) direct_[directs_++ % kKeep] = at - r.t;
  }
  void clear() {
    std::lock_guard<std::mutex> l(m_);
    count_ = directs_ = 0;
  }
  // -1: too few pictures yet, or none lately
  double get(double now) const {
    std::lock_guard<std::mutex> l(m_);
    if (count_ < kFirst || now - seen_ > kStaleS) return -1;
    if (directs_ < kKeep) return kUsualS;
    std::array<double, kKeep> s = direct_;   // the quicker quarter: some of those under 8 ms were composited all the same
    std::nth_element(s.begin(), s.begin() + kKeep / 4, s.end());
    return s[kKeep / 4];
  }

 private:
  struct Ready { uint64_t n = 0; double t = 0; };
  mutable std::mutex m_;
  uint64_t n_ = 0;
  std::array<Ready, 16> ready_{};
  std::array<double, kKeep> direct_{};
  size_t count_ = 0, directs_ = 0;
  double seen_ = 0;
};

}  // namespace blt2::host
