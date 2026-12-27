// app20/host/desktop/highlight_scan.h -- [3.6 G-ONE-CIKAN] the highlight scan of a playback (tools only; docs/v36/G-ONE-CIKAN-1.md).
//
// BLT2_HIGHLIGHTS_DUMP=FILE (unset in every real session: nothing happens, nothing is read): while a session plays a recording
// (a device replay, or a stored server replay through the spectator path), the host feeds app/replay/highlights.h after every
// step with the card (EngineSession::read_karne, a copy) and the recording's last consumed set (the `replay` / `spect` debug
// JSON: epoch + n). When the session ends it writes FILE (the events, the talk peaks, the ranked clips as JSON) and FILE.txt
// (the readable list). Voice activity markers come from the device replay itself (TALK chunks) or, for a server replay, from
// BLT2_HIGHLIGHTS_TALK=FILE (lines "epoch n mask", written by tools/b5r_highlights.py from the `.b5t`). Read-only: it never
// changes the session, the tally or the recording. Desktop host only (tools/b5r_highlights.py runs it headless on the Mac;
// set BLT2_EMU_THREAD=0 so that a spectator session steps on the main thread, one step per frame).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "app/replay/highlights.h"
#include "session/session_api.h"

namespace blt2::host {

class HighlightScan {
 public:
  // nullptr unless BLT2_HIGHLIGHTS_DUMP names a file
  static std::unique_ptr<HighlightScan> from_env(const session::SessionConfig& cfg);
  // after every session step
  void step(session::EngineSession& s);
  // the session is about to go: write the files (once)
  void finish();
  ~HighlightScan() { finish(); }

 private:
  std::string path_, talk_path_, source_;
  std::shared_ptr<session::ReplaySource> src_;
  replay::hl::Detector det_;
  replay::hl::Key last_;
  bool have_ = false, done_ = false;
  uint64_t steps_ = 0, fed_ = 0;
};

}  // namespace blt2::host
