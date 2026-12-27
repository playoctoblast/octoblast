// ios/app/src/pick_wait.h -- [3.7 Q-CILA2 H-466] when the «Dosya alınıyor» sign of a picked file is up. Plain C++ (no UIKit), so that a test on
// the Mac runs every order of events (ios/tests/pick_wait_test.cpp); ios_files.mm gives it the alert. Main queue only.
//
// The fault it replaces: the sign was opened 0.8 s after the pick with a look at the pick's number only, so a copy that had already ended got
// a sign that nothing closed; and a sign whose batch ended during its opening animation was told to close at a moment UIKit does not take.
// The rule here: the sign is wanted while a picked batch that has reached its 0.8 s is still running, and one alert at a time is opened or
// closed towards that, each step only after the system has finished the step before.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

namespace octo_setup {

class PickWait {
 public:
  // open: start presenting the alert; false = not possible now (the picker is still closing): the caller asks again with retry().
  // close: start dismissing it. Each is followed by opened() / closed() with the number it was given.
  std::function<bool(uint64_t)> open;
  std::function<void(uint64_t)> close;

  void picked(int batch) { live_[batch] = false; }
  void due(int batch) {   // 0.8 s after the pick
    if (auto it = live_.find(batch); it != live_.end()) it->second = true;
    step();
  }
  void ended(int batch) {   // copied, failed or cancelled
    live_.erase(batch);
    step();
  }
  void retry() { step(); }

  void opened(uint64_t alert) {
    if (alert != alert_ || state_ != State::Opening) return;
    state_ = State::Open;
    step();
  }
  void closed(uint64_t alert) {   // our close is through, or the player's button closed it
    if (alert != alert_ || state_ == State::None) return;
    state_ = State::None;
    std::vector<std::function<void()>> f;
    f.swap(after_);
    for (auto& x : f) x();
    step();
  }
  // f runs when no sign is on the screen (at once, or after the one that is up has closed)
  void when_clear(std::function<void()> f) {
    if (state_ == State::None) f();
    else after_.push_back(std::move(f));
  }

  bool wanted() const {
    for (const auto& [batch, is_due] : live_)
      if (is_due) return true;
    return false;
  }
  bool up() const { return state_ != State::None; }

 private:
  enum class State { None, Opening, Open, Closing };

  void step() {
    if (state_ == State::None && wanted()) {
      state_ = State::Opening;
      if (!open(++alert_)) state_ = State::None;
    } else if (state_ == State::Open && !wanted()) {
      state_ = State::Closing;
      close(alert_);
    }   // Opening, Closing: opened() / closed() comes back here
  }

  std::map<int, bool> live_;   // the running batches; true = 0.8 s are over
  std::vector<std::function<void()>> after_;
  State state_ = State::None;
  uint64_t alert_ = 0;
};

}  // namespace octo_setup
