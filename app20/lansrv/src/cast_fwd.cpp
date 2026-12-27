// app20/lansrv/src/cast_fwd.cpp -- [3.7 P-LANCAST] see cast_fwd.h (net/blt2-net/src/cast_fwd.rs, function for function).
#include "cast_fwd.h"

namespace lansrv::cast {

bool forwarded(uint8_t type, const std::vector<uint8_t>& body) {
  switch (type) {
    case kOpen:
    case kAssoc:
    case kSetup:
    case kSets:
      return true;
    case kEvent: {
      if (body.size() < 9) return false;   // ds_epoch u32 | n u32 | kind u8 ...
      const uint8_t k = body[8];
      return k == ev::CLOSE || k == ev::JOIN || k == ev::LEFT || k == ev::K1 || k == ev::HOST_STATUE || k == ev::PARENT_LOST;
    }
    default:
      return false;
  }
}

void Fwd::push(uint8_t type, std::vector<uint8_t> body) {
  ++counters.records_in;
  if (!forwarded(type, body)) return;
  if (skip_) {
    if (type != kOpen) {
      ++counters.skipped;
      return;
    }
    skip_ = false;
  }
  if (pending_bytes_ + body.size() > kQueueMax) return overflow();
  pending_bytes_ += body.size();
  pending_.emplace_back(type, std::move(body));
}

void Fwd::overflow() {
  ++counters.overflows;
  counters.dropped += pending_.size() + 1;
  pending_.clear();
  pending_bytes_ = 0;
  skip_ = true;
}

void Fwd::link_lost() {
  counters.dropped += pending_.size();
  pending_.clear();
  pending_bytes_ = 0;
  skip_ = true;
}

void Fwd::pump(const std::function<bool(uint8_t, const std::vector<uint8_t>&)>& send) {
  while (!pending_.empty()) {
    const auto& f = pending_.front();
    if (!send(f.first, f.second)) break;
    ++counters.records_up;
    counters.bytes_up += f.second.size();
    pending_bytes_ -= f.second.size();
    pending_.pop_front();
  }
}

}  // namespace lansrv::cast
