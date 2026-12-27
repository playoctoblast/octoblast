// app20/host/switch/spect_switch.cpp -- [3.5 SEY-10] see spect_switch.h.
#include "spect_switch.h"

namespace blt2::switch_host::spect {

bool over_cap(uint64_t buffered, uint64_t cap) { return buffered > cap; }

std::shared_ptr<session::SpectatorLink> BufferGuard::start(const session::SpectatorConfig& cfg, std::string* error) {
  std::shared_ptr<session::SpectatorLink> l = session::spectator_link_start(cfg, error);
  link_ = l;
  last_ = peak_ = 0;
  tripped_ = false;
  return l;
}

bool BufferGuard::poll(uint64_t cap) {
  std::shared_ptr<session::SpectatorLink> l = link_.lock();
  if (!l) {
    last_ = 0;
    return false;
  }
  last_ = l->status().buffered;
  if (last_ > peak_) peak_ = last_;
  if (tripped_ || !over_cap(last_, cap)) return false;
  tripped_ = true;
  return true;
}

}  // namespace blt2::switch_host::spect
