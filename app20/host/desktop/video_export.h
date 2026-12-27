// app20/host/desktop/video_export.h -- [h265] the replay -> video export job (docs/v31/w1_H265.md).
//
// One job = one replay played headless through the normal replay player (a SessionKind::Replay session with an AvSink, see
// session_api.h) on a thread of its own, as fast as the machine runs, with every emulated DS frame and its audio going to a
// VideoWriter (video_writer.h). The app starts it from AppRequests::start_video_export and polls report() every frame;
// cancel() (also the destructor) stops the thread, destroys the session and removes the partial file.
//
// The thread owns the emulator while it runs: only one EngineSession exists per process, so the app refuses to start a match
// or a replay meanwhile (app_state.cpp cancels the job first when something needs the emulator).
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "app/app_api.h"
#include "host/desktop/video_writer.h"
#include "session/session_api.h"

namespace blt2::host {

// [3.7 P-VIDEO1] what the real build adds for a video of marked moments (main_desktop.cpp): the pictures of the steps nobody sees are not drawn
// (the emulated state is the same). Every function runs on the job's thread; empty = EngineSession::create, every picture drawn
struct ExportHooks {
  std::function<std::unique_ptr<session::EngineSession>(const session::SessionConfig&, std::string*)> create;   // pictures start skipped
  std::function<void(bool)> skip_pictures;   // from the next frame on
  std::function<void()> end;                 // after that session is gone
};

class VideoOut;   // [3.7 P-GALERI] video_out.h

class VideoExportJob {
 public:
  // `make_writer` is the writer factory (tests: a fake that counts); default = make_hevc_writer.
  using WriterFactory = std::function<std::unique_ptr<VideoWriter>(const VideoSpec&, std::string*)>;
  explicit VideoExportJob(app::VideoExportRequest req, WriterFactory make_writer = nullptr, ExportHooks hooks = ExportHooks{});
  ~VideoExportJob();   // cancel()

  void cancel();   // asks the thread to stop and waits for it; a finished job keeps its state
  app::VideoExportReport report() const;   // thread safe, any time
  bool finished() const;                   // Done, Failed or Cancelled

 private:
  void run();        // [3.7 P-VIDEO2] attempt(), and once more at Normal when the encoder failed at «Kalite: Yüksek»
  void attempt();
  void run_clip();   // [3.7 P-KLIP] req_.clip.on: the short clip of the replay player
  void run_moments();   // [3.7 P-VIDEO1] req_.clip.parts: the marked moments, one after another
  void finish_with(app::VideoExportReport::State s, const std::string& error);
  void finish_out(VideoOut* out);   // [3.7 P-GALERI]
  void encoder_failed(const std::string& error);   // Failed, by the writer: run() may try again at Normal

  app::VideoExportRequest req_;
  WriterFactory make_writer_;
  ExportHooks hooks_;
#if defined(_WIN32)
  std::thread thread_;
#else
  pthread_t thread_{};   // a pthread: the emulator wants a main-thread-sized stack, std::thread gets 512 KB on macOS
  bool joinable_ = false;
#endif
  std::atomic<bool> cancel_{false};
  std::atomic<uint64_t> frames_{0};
  mutable std::mutex mu_;
  app::VideoExportReport rep_;   // state / path / error (frames and times are filled by report())
  double elapsed_final_ = 0;
  bool encoder_ = false, again_ = false;   // [3.7 P-VIDEO2] the job's thread only
  std::chrono::steady_clock::time_point t0_;
};

// [3.7 P-VIDEO2] AppConfig::video_high: which pictures of «Kalite: Yüksek» this device's encoders take (app::kVideoHigh*). Asked once, on a
// thread of its own, at the first call; "all" until it is known (the job falls back to Normal by itself). BLT2_VIDEO_HIGH=off says none
int video_high_offer();

}  // namespace blt2::host
