// app20/app/replay/clip_window.cpp -- see clip_window.h ([3.7 P-KLIP]).
#include "app/replay/clip_window.h"

#include <cstdio>

namespace blt2::replay::clip {

Window window_at(const Key& at) {
  Window w;
  w.at = at;
  const uint32_t before = sets_of(kBeforeS), after = sets_of(kAfterS);
  w.from = Key{at.e, at.n > before ? at.n - before : 0u};
  w.to = Key{at.e, at.n + after};
  w.max_frames = sets_of(kCapS);
  return w;
}

std::string file_name(const std::string& replay_stem, uint32_t at_ms) {
  std::string s;
  for (char ch : replay_stem) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    s += ok ? ch : '-';
    if (s.size() >= 80) break;
  }
  if (s.empty()) s = "tekrar";
  const uint32_t t = at_ms / 1000;
  char b[40];
  std::snprintf(b, sizeof b, "-klip-%um%02us.mp4", t / 60, t % 60);
  return s + b;
}

bool file_name_ok(const std::string& name) {
  if (name.size() < 5 || name.size() > 124 || name.compare(name.size() - 4, 4, ".mp4") != 0) return false;
  for (size_t i = 0; i + 4 < name.size(); ++i) {
    const char ch = name[i];
    if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) return false;
  }
  return true;
}

session::ReplayControls Gate::controls() {
  session::ReplayControls c;   // 1x, never paused (the job is unpaced anyway: it steps as fast as the machine runs)
  if (!jump_) return c;
  if (!asked_) {   // the session's first look: its start value (a jump is a CHANGE of the counter)
    asked_ = true;
    return c;
  }
  delivered_ = true;
  c.jump = 1;
  c.jump_e = w_.from.e;
  c.jump_n = w_.from.n;
  return c;
}

void Gate::after_step(const session::ReplayProgress& p, uint64_t encoded) {
  if (ph_ == Phase::Done) return;
  const Key k{p.key_e, p.key_n};
  if (ph_ == Phase::Pre) {
    if (p.ended) {   // the window starts after the end of the file (never from the player: its moment was played)
      ended_ = true;
      ph_ = Phase::Done;
      return;
    }
    if ((!jump_ || delivered_) && p.started && !p.seeking && p.key_valid && !key_less(k, w_.from)) ph_ = Phase::Capturing;
    return;
  }
  if (p.ended) ended_ = true;
  if (p.ended || (p.key_valid && !key_less(k, w_.to)) || encoded >= w_.max_frames) ph_ = Phase::Done;
}

const char* to_string(Gate::Phase p) {
  switch (p) {
    case Gate::Phase::Pre: return "pre";
    case Gate::Phase::Capturing: return "capturing";
    case Gate::Phase::Done: return "done";
  }
  return "?";
}

}  // namespace blt2::replay::clip
