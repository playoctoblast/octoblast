// app20/host/desktop/video_writer.h -- [h265] the encoder side of "Videoya çevir" (docs/v31/w1_H265.md).
//
// A VideoWriter takes the stacked DS picture (the top screen over the bottom one, 256x384, ARGB8888 words as the core
// writes them) once per emulated frame and the game's audio (signed 16-bit stereo, kExportAudioHz) as it comes, and writes an
// .mp4: HEVC video (the picture scaled by an integer, nearest neighbour) and AAC audio. The only implementation is
// host/macos/video_writer_macos.mm (AVFoundation + VideoToolbox, system frameworks, the hardware encoder required); every
// other build gets host/desktop/video_writer_none.cpp, whose video_export_supported() is false and whose factory refuses.
// No call blocks the UI: the export runs on its own thread (video_export.h); add_video / add_audio may wait for the encoder.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

namespace blt2::host {

constexpr int kExportW = 256;   // the stacked DS picture
constexpr int kExportH = 384;

// [3.5 VIDEO-CERCEVE] the picture of a frame built at encode time: the display filter and the A1 frame (present/video_frame.h).
// The writer keeps only the small stacked DS picture and `meta` (the panel of that frame, shared between frames that show the
// same) in its queue and calls compose() when the encoder takes the frame, on the thread that calls add_video / finish.
class FrameComposer {
 public:
  virtual ~FrameComposer() = default;
  virtual int width() const = 0;
  virtual int height() const = 0;
  // the whole picture into dst (BGRA bytes, `stride` bytes per row); `meta` as given to add_video (may be null)
  virtual void compose(const uint32_t* stacked, const void* meta, uint8_t* dst, size_t stride) = 0;
};

// [3.7 P-KLIP] the codec of a writer: HEVC for "Videoya çevir" (Apple Silicon only, rulings 94 / s52), H.264 for the replay player's
// short clip (every platform's hardware encoder has it: chats and phones play it everywhere)
enum class VideoCodec : uint8_t { Hevc, H264 };

struct VideoSpec {
  std::string path;        // the .mp4 (created; an existing file is replaced)
  int scale = 4;           // integer upscale of the 256x384 picture
  int audio_hz = 32728;    // the input sample rate (session::kExportAudioHz)
  // [3.5 VIDEO-CERCEVE] null = the 3.1 picture (scale_stacked: the stacked screens, nearest, `scale` x); set = the composer's
  // width() x height() picture. bitrate 0 = the 3.1 rule (0.12 bit per pixel at 60 fps).
  std::shared_ptr<FrameComposer> composer;
  int bitrate = 0;
  VideoCodec codec = VideoCodec::Hevc;   // [3.7 P-KLIP] H264 = make_clip_writer
  int audio_bitrate = 192000;            // [3.7 P-KLIP] AAC (the clip: 96000)
  int fd = -1;                           // [3.7 P-GALERI] Android: an open file to write instead of `path` (the writer takes a copy of the descriptor)
};

class VideoWriter {
 public:
  virtual ~VideoWriter() = default;
  // The next video frame (kExportW x kExportH words, tightly packed). Frame k is shown at k / 59.8261 s. [3.5 VIDEO-CERCEVE]
  // `meta` goes to the spec's composer with this frame (ignored without one).
  virtual bool add_video(const uint32_t* stacked, std::shared_ptr<const void> meta = nullptr) = 0;
  // The next `frames` stereo sample pairs of the game audio (gapless: sample n is played at n / audio_hz s).
  virtual bool add_audio(const int16_t* stereo, uint32_t frames) = 0;
  // Close the file. False + *err when the file could not be completed (the partial file is removed).
  virtual bool finish(std::string* err) = 0;
  // Throw the file away (a cancel or a failed run).
  virtual void abort() = 0;
  virtual std::string error() const = 0;   // the first error seen by add_* ("" = none)
};

// True when this build/machine can export: macOS arm64 and VideoToolbox creates an HEVC *hardware* encoder (probed once,
// cached). BLT2_VIDEO_EXPORT=off forces false (tests of the hidden button). Everywhere else false.
bool video_export_supported();
std::unique_ptr<VideoWriter> make_hevc_writer(const VideoSpec& spec, std::string* err);

// [3.7 P-KLIP] the replay player's short clip (app/replay/clip_window.h): H.264 + AAC (48 kHz stereo) in an .mp4 through the device's own
// encoder: macOS (both slices) AVFoundation / VideoToolbox (host/macos/video_writer_macos.mm), Windows Media Foundation
// (host/windows/clip_writer_mf.cpp), Android MediaCodec + MediaMuxer (android/src/android_clip_writer.cpp). Everywhere else
// (Linux, iOS until sprint Q) false and the factory refuses (video_writer_none.cpp). BLT2_CLIP_EXPORT=off forces false (tests).
// The writer takes the same calls as the HEVC one (the stacked picture, the game audio at spec.audio_hz) and never blocks the UI
// (the job runs on its own thread).
bool clip_export_supported();
std::unique_ptr<VideoWriter> make_clip_writer(const VideoSpec& spec, std::string* err);
#ifdef _WIN32
// [3.7 Y-WINDOWS] the player's Videos folder, UTF-8 (host/windows/clip_writer_mf.cpp: windows.h stays out of main_desktop.cpp)
std::string windows_videos_dir();
#endif
// [3.7 P-VIDEO2] the encoder of `codec` on this device takes pictures of this size (asked: a session of it is opened and thrown away; not
// cached, up to some 100 ms; any thread)
bool video_size_supported(VideoCodec codec, int w, int h);
// BLT2_CLIP_EXPORT=off (tests of the hidden button): the platforms' clip_export_supported() say false
bool clip_export_forced_off();

// Nearest-neighbour integer upscale of the stacked picture into `dst` (rows of `dst_stride` bytes, BGRA byte order = the
// little-endian ARGB8888 words), alpha forced opaque. Shared by the writers and the tests.
inline void scale_stacked(const uint32_t* src, int scale, uint8_t* dst, size_t dst_stride) {
  const size_t out_w = size_t(kExportW) * size_t(scale);
  for (int y = 0; y < kExportH; ++y) {
    uint32_t* row = reinterpret_cast<uint32_t*>(dst + size_t(y) * size_t(scale) * dst_stride);
    const uint32_t* s = src + size_t(y) * kExportW;
    if (scale == 4) {
      for (int x = 0; x < kExportW; ++x) {
        const uint32_t v = s[x] | 0xFF000000u;
        row[4 * x] = row[4 * x + 1] = row[4 * x + 2] = row[4 * x + 3] = v;
      }
    } else {
      for (int x = 0; x < kExportW; ++x) {
        const uint32_t v = s[x] | 0xFF000000u;
        for (int k = 0; k < scale; ++k) row[size_t(x) * size_t(scale) + size_t(k)] = v;
      }
    }
    for (int k = 1; k < scale; ++k) std::memcpy(dst + (size_t(y) * size_t(scale) + size_t(k)) * dst_stride, row, out_w * 4);
  }
}

}  // namespace blt2::host
