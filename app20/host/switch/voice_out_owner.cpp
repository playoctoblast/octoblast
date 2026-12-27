// app20/host/switch/voice_out_owner.cpp -- see voice_out_owner.h.
#include "voice_out_owner.h"

#include <algorithm>
#include <cstring>

namespace blt2::switch_host::voice_out {

OutputOwner::OutputOwner(AudoutApi& api, std::function<void(int16_t*, uint32_t, int)> fill) : api_(api), fill_(std::move(fill)) {}

void OutputOwner::set_want_open(bool on) {
  if (want_open_.exchange(on) != on) api_.wake();
}

void OutputOwner::request_shutdown() {
  want_shutdown_.store(true);
  api_.wake();
}

OutState OutputOwner::state() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_;
}

void OutputOwner::run() {
  while (step()) {
  }
}

void OutputOwner::fill_and_append(int slot) {
  int16_t* mem = api_.slot_mem(slot);
  const uint32_t ch = std::clamp<uint32_t>(ch_, 1, 2);
  const size_t bytes = size_t(kFrames) * ch * sizeof(int16_t);
  std::memset(mem, 0, kSlotBytes);
  if (fill_) {
    if (ch == 2) {
      fill_(mem, kFrames, int(rate_));
    } else {   // a mono output (never seen): mix in stereo, keep the left channel
      static thread_local int16_t tmp[kFrames * 2];
      std::memset(tmp, 0, sizeof tmp);
      fill_(tmp, kFrames, int(rate_));
      for (uint32_t i = 0; i < kFrames; ++i) mem[i] = tmp[2 * i];
    }
  }
  const uint32_t rc = api_.append(slot, bytes);
  if (rc == 0) {
    with_service_[size_t(slot)] = true;
  } else {
    std::lock_guard<std::mutex> g(mu_);
    st_.last_rc = rc;
    st_.last_op = "append";
    ++st_.errors;
  }
}

bool OutputOwner::do_open() {
  const uint64_t t0 = api_.now_us();
  uint32_t rate = 0, ch = 0;
  uint32_t rc = api_.init(&rate, &ch);
  const char* op = "audoutInitialize";
  if (rc == 0) {
    rate_ = rate ? rate : 48000;
    ch_ = ch ? ch : 2;
    rc = api_.start();
    op = "start";
    if (rc != 0) api_.exit();
  }
  if (rc != 0) {
    have_failed_ = true;
    fail_us_ = api_.now_us();
    std::lock_guard<std::mutex> g(mu_);
    st_.last_rc = rc;
    st_.last_op = op;
    ++st_.errors;
    return false;
  }
  open_ = true;
  have_failed_ = false;
  for (int s = 0; s < kSlots; ++s) fill_and_append(s);
  std::lock_guard<std::mutex> g(mu_);
  st_.open = true;
  st_.rate = rate_;
  st_.channels = ch_;
  st_.last_rc = 0;
  st_.last_op = "open";
  st_.open_us = api_.now_us() - t0;
  ++st_.opens;
  return true;
}

void OutputOwner::do_close(const char* why) {
  if (!open_) return;
  api_.stop();
  api_.exit();   // the session is gone: audout holds no slot any more
  open_ = false;
  with_service_.fill(false);
  std::lock_guard<std::mutex> g(mu_);
  st_.open = false;
  st_.last_op = why;
  ++st_.closes;
}

bool OutputOwner::step() {
  if (done_.load()) return false;
  if (want_shutdown_.load()) {
    do_close("shutdown");
    done_.store(true);
    return false;
  }
  const bool want = want_open_.load();
  if (!want) {
    do_close("idle");
    have_failed_ = false;
    api_.wait_wish(kWaitIdleUs);
    return true;
  }
  if (!open_) {
    if (have_failed_ && api_.now_us() - fail_us_ < kRetryUs) {
      api_.wait_wish(kWaitIdleUs);
      return true;
    }
    if (!do_open()) return true;
  }
  int rel[kSlots];
  int n = 0;
  const uint32_t rc = api_.wait_released(rel, kSlots, &n, kWaitPlayUs);
  if (rc != 0) {
    {
      std::lock_guard<std::mutex> g(mu_);
      st_.last_rc = rc;
      st_.last_op = "wait";
      ++st_.errors;
    }
    do_close("wait failed");
    have_failed_ = true;
    fail_us_ = api_.now_us();
    return true;
  }
  for (int i = 0; i < n && i < kSlots; ++i) {
    const int s = rel[i];
    if (s < 0 || s >= kSlots || !with_service_[size_t(s)]) {
      std::lock_guard<std::mutex> g(mu_);
      ++st_.errors;
      continue;
    }
    with_service_[size_t(s)] = false;
    {
      std::lock_guard<std::mutex> g(mu_);
      ++st_.buffers;
    }
    if (want_open_.load() && !want_shutdown_.load()) fill_and_append(s);
  }
  return true;
}

}  // namespace blt2::switch_host::voice_out
