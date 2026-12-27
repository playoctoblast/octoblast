// wm_net_spsc.h -- bounded lock-free single-producer/single-consumer ring for
// the "wmnet" client: emulation thread <-> network thread (bomberman-lt2
// PLAN §2.2). push() is called by exactly one thread, pop() by exactly one
// other thread. Elements are moved in and out. Capacity is a power of two.
#pragma once

#include <atomic>
#include <cstddef>
#include <utility>
#include <vector>

namespace wmnet {

template <class T>
class SpscRing {
public:
    explicit SpscRing(size_t capacity_pow2 = 1024) {
        size_t c = 2;
        while (c < capacity_pow2) c <<= 1;
        buf_.resize(c);
        mask_ = c - 1;
    }
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    // Producer. False when full (the element is left untouched).
    bool push(T& v) {
        size_t t = tail_.load(std::memory_order_relaxed);
        size_t h = head_.load(std::memory_order_acquire);
        if (t - h > mask_) return false;
        buf_[t & mask_] = std::move(v);
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
    bool push(T&& v) { return push(v); }

    // Consumer. False when empty.
    bool pop(T& out) {
        size_t h = head_.load(std::memory_order_relaxed);
        size_t t = tail_.load(std::memory_order_acquire);
        if (h == t) return false;
        out = std::move(buf_[h & mask_]);
        buf_[h & mask_] = T();
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

    // Consumer: peek at the head without removing it (nullptr when empty).
    T* front() {
        size_t h = head_.load(std::memory_order_relaxed);
        size_t t = tail_.load(std::memory_order_acquire);
        return h == t ? nullptr : &buf_[h & mask_];
    }

    // Either side (approximate while the other side runs).
    size_t size() const {
        return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire);
    }
    bool empty() const { return size() == 0; }
    size_t capacity() const { return mask_ + 1; }

private:
    std::vector<T> buf_;
    size_t mask_ = 0;
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

}  // namespace wmnet
