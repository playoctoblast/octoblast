// app20/voice/ring.h -- a single-producer single-consumer ring of samples (lock-free; the audio callback side never
// blocks). Capacity is a power of two.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace blt2::voice {

template <typename T>
class SpscRing {
 public:
  explicit SpscRing(size_t pow2_capacity) : buf_(pow2_capacity), mask_(pow2_capacity - 1) {}
  size_t capacity() const { return buf_.size(); }
  size_t size() const { return w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire); }
  // producer: writes what fits, returns how many
  size_t push(const T* p, size_t n) {
    const size_t w = w_.load(std::memory_order_relaxed);
    const size_t r = r_.load(std::memory_order_acquire);
    const size_t room = buf_.size() - (w - r);
    if (n > room) n = room;
    for (size_t i = 0; i < n; ++i) buf_[(w + i) & mask_] = p[i];
    w_.store(w + n, std::memory_order_release);
    return n;
  }
  // consumer: reads up to n, returns how many
  size_t pop(T* p, size_t n) {
    const size_t r = r_.load(std::memory_order_relaxed);
    const size_t w = w_.load(std::memory_order_acquire);
    const size_t have = w - r;
    if (n > have) n = have;
    for (size_t i = 0; i < n; ++i) p[i] = buf_[(r + i) & mask_];
    r_.store(r + n, std::memory_order_release);
    return n;
  }
  // consumer: drop everything queued; returns how many ([v3/voice-fix] the playout clock counts ring positions)
  size_t drain() {
    const size_t w = w_.load(std::memory_order_acquire);
    const size_t r = r_.load(std::memory_order_relaxed);
    r_.store(w, std::memory_order_release);
    return w - r;
  }

 private:
  std::vector<T> buf_;
  size_t mask_;
  std::atomic<size_t> w_{0};
  std::atomic<size_t> r_{0};
};

}  // namespace blt2::voice
