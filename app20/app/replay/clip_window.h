// app20/app/replay/clip_window.h -- [3.7 P-KLIP] the short clip of a replay (Açık İşler TEKRAR-KLIP-PAYLAS, O-037; docs/v37/P-KLIP.md).
//
// The replay player's «Paylaş» button makes a short MP4 of the moment being watched: 10 s before it to 5 s after it (the owner's
// default, 5 Dec 2026). The replay is played again headless (host/desktop/video_export.cpp, the "Videoya çevir" job in clip mode):
// for a room / Party file the job asks the session for the «Öne çıkan anlar» jump (ReplayControls::jump: the latest round start /
// point at or before the window's start, then unpaced to it), so no frame before the window is encoded; a single-player file has
// no jump and plays from its start with every frame before the window dropped. Nothing here touches the simulation: the window is
// a pair of set keys, the gate below only decides which of the frames the session hands out go to the encoder (ruling 133).
//
// Pure logic, no I/O: the window, the file name, and the capture gate the job runs once per step (desk-tested: app_tests p_klip_*).
#pragma once

#include <cstdint>
#include <string>

#include "session/session_api.h"

namespace blt2::replay::clip {

constexpr double kBeforeS = 10.0;   // owner, 5 Dec 2026: 10 s before the moment ...
constexpr double kAfterS = 5.0;     // ... to 5 s after it
// [3.7 P-CILA3, H-442 7] never more video than this (an odd file that shows pictures and takes no sets). The window is counted in sets and in a
// busy fight a set lasts two pictures, so the limit stays well above that (it was 20 s, which cut the end off when the game slowed by a third)
constexpr double kCapS = 3 * (kBeforeS + kAfterS) + 3;
constexpr double kSetsPerSecond = 59.8261;   // one DataSharing set per DS frame (app/replay/highlights.h sets_of)
constexpr uint32_t sets_of(double s) { return uint32_t(s * kSetsPerSecond + 0.5); }
constexpr int kScale = 2;           // 512 x 768 without a filter, a frame or captions. [3.7 P-VIDEO2] the bit rates: ui_input.h video_picture
constexpr int kAudioBitrate = 96000;     // AAC stereo

struct Key {
  uint32_t e = 0, n = 0;
};
inline bool key_less(const Key& a, const Key& b) { return a.e != b.e ? a.e < b.e : a.n < b.n; }

// The window around the moment `at` (the set the player consumed last): from = 10 s of sets before it (clamped at the start of
// its DataSharing session: the jump then plays from the nearest seed), to = 5 s after it. max_frames caps the encoded frames.
struct Window {
  Key at, from, to;
  uint32_t max_frames = 0;
  uint32_t frames() const { return to.e == from.e && to.n > from.n ? to.n - from.n : sets_of(kBeforeS + kAfterS); }
};
Window window_at(const Key& at);

// The .mp4's name: the replay's stem (letters, digits, '-', '_' only; others become '-') + "-klip-<m>m<ss>s" (the moment in the
// replay) + ".mp4". The iPhone's share sheet is given only such names (ios/app/src/clip_share.h).
std::string file_name(const std::string& replay_stem, uint32_t at_ms);
bool file_name_ok(const std::string& name);   // what the providers accept: [A-Za-z0-9_-]{1,120}\.mp4

// The capture gate of one clip job (host/desktop/video_export.cpp). The session asks the job's ReplaySource for its controls before
// every step; the gate answers them and, after every step, reads the progress and says whether the NEXT step's frames are encoded.
//   Pre        nothing is encoded. Room / Party (jump): the first controls() answer has no jump (the session takes it as its start
//              value), every later one asks for the jump to `from`; single-player: no jump, the file plays from its start.
//   Capturing  from the first step after which the jump was delivered (room / Party), nothing is seeking, a set was consumed and the
//              last consumed set is at or after `from`.
//   Done       the last consumed set is at or after `to`, the file ended, or max_frames frames were encoded.
class Gate {
 public:
  enum class Phase : uint8_t { Pre, Capturing, Done };
  Gate(const Window& w, bool jump) : w_(w), jump_(jump) {}
  session::ReplayControls controls();   // the session's ReplaySource::controls()
  // after a step: `encoded` = the frames encoded so far
  void after_step(const session::ReplayProgress& p, uint64_t encoded);
  bool capturing() const { return ph_ == Phase::Capturing; }
  bool done() const { return ph_ == Phase::Done; }
  Phase phase() const { return ph_; }
  bool jump_delivered() const { return delivered_; }
  bool ended_early() const { return ended_; }   // Done because the file ended (the clip may be shorter)
  const Window& window() const { return w_; }

 private:
  Window w_;
  bool jump_ = false;
  bool asked_ = false;
  bool delivered_ = false;
  bool ended_ = false;
  Phase ph_ = Phase::Pre;
};

const char* to_string(Gate::Phase p);

}  // namespace blt2::replay::clip
