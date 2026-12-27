// app20/host/desktop/video_writer_none.cpp -- [h265] builds without the macOS HEVC writer (Windows, Linux, the Switch never
// compiles host/desktop): "Videoya çevir" is not offered. The macOS build compiles host/macos/video_writer_macos.mm instead.
// [3.7 P-KLIP] the replay player's clip: Windows (host/windows/clip_writer_mf.cpp) and Android (android/src/android_clip_writer.cpp)
// have their own clip writers; the rest (Linux, iOS until sprint Q) get the refusals below, so the button is not drawn there.
#include "host/desktop/video_writer.h"

namespace blt2::host {

bool video_export_supported() { return false; }

std::unique_ptr<VideoWriter> make_hevc_writer(const VideoSpec&, std::string* err) {
  if (err) *err = "video export is not available in this build";
  return nullptr;
}

#if !defined(_WIN32) && !defined(__ANDROID__)
bool clip_export_supported() { return false; }
bool video_size_supported(VideoCodec, int, int) { return false; }   // [3.7 P-VIDEO2]

std::unique_ptr<VideoWriter> make_clip_writer(const VideoSpec&, std::string* err) {
  if (err) *err = "clips are not available in this build";
  return nullptr;
}
#endif

}  // namespace blt2::host
