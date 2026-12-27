// app20/tests/video_export/video_export_tests.mm -- [h265] the replay -> HEVC export, macOS only (docs/v31/w1_H265.md).
//   video_export_tests                run the stub session's replay through VideoExportJob + the real VideoToolbox writer and check
//                                     the .mp4 with AVFoundation (codec, size, duration, frame count, audio track)
//   video_export_tests --frame FILE SECONDS OUT.png   one decoded frame as a PNG
//   video_export_tests --probe FILE   print what AVFoundation sees in any .mp4 (the real-session exports are checked with this)
// Skips (exit 0, "SKIP") where the machine has no HEVC hardware encoder. Not part of any identity input.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"   // the synchronous track getters are fine in a test tool
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <thread>
#include <fcntl.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "app/replay/clip_window.h"   // [3.7 P-KLIP]
#include "app/replay/replay_io.h"
#include "host/desktop/video_export.h"
#include "host/desktop/video_out.h"   // [3.7 P-GALERI]
#include "host/desktop/video_writer.h"
#include "present/video_frame.h"   // [3.7 Z-FILM]
#include "session/audio_gain.h"   // [3.5 VIDEO-SES] the sliders' curve

namespace fs = std::filesystem;
using namespace blt2;

namespace {

int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

struct Probe {
  bool ok = false;
  double video_s = 0, audio_s = 0, container_s = 0;
  long frames = 0;
  int w = 0, h = 0;
  float fps = 0;
  std::string vcodec, acodec;
  int audio_tracks = 0, video_tracks = 0;
  long audio_samples_pcm = 0;
};

std::string fourcc(FourCharCode c) {
  char b[5] = {char(c >> 24), char(c >> 16), char(c >> 8), char(c), 0};
  return b;
}

Probe probe(const std::string& path) {
  Probe p;
  @autoreleasepool {
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    AVURLAsset* a = [AVURLAsset URLAssetWithURL:url options:nil];
    NSArray<AVAssetTrack*>* vt = [a tracksWithMediaType:AVMediaTypeVideo];
    NSArray<AVAssetTrack*>* at = [a tracksWithMediaType:AVMediaTypeAudio];
    p.video_tracks = int(vt.count);
    p.audio_tracks = int(at.count);
    p.container_s = CMTimeGetSeconds(a.duration);
    if (vt.count) {
      AVAssetTrack* v = vt[0];
      p.video_s = CMTimeGetSeconds(v.timeRange.duration);
      p.w = int(v.naturalSize.width);
      p.h = int(v.naturalSize.height);
      p.fps = v.nominalFrameRate;
      for (id d in v.formatDescriptions) p.vcodec = fourcc(CMFormatDescriptionGetMediaSubType((__bridge CMFormatDescriptionRef)d));
      NSError* e = nil;
      AVAssetReader* r = [AVAssetReader assetReaderWithAsset:a error:&e];
      AVAssetReaderTrackOutput* o = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:v outputSettings:nil];
      [r addOutput:o];
      if (r != nil && [r startReading]) {
        for (;;) {
          CMSampleBufferRef sb = [o copyNextSampleBuffer];
          if (sb == nullptr) break;
          p.frames += long(CMSampleBufferGetNumSamples(sb));
          CFRelease(sb);
        }
      }
    }
    if (at.count) {
      AVAssetTrack* t = at[0];
      p.audio_s = CMTimeGetSeconds(t.timeRange.duration);
      for (id d in t.formatDescriptions) p.acodec = fourcc(CMFormatDescriptionGetMediaSubType((__bridge CMFormatDescriptionRef)d));
      // decode to PCM to count what really plays
      NSError* e = nil;
      AVAssetReader* r = [AVAssetReader assetReaderWithAsset:a error:&e];
      NSDictionary* pcm = @{AVFormatIDKey : @(kAudioFormatLinearPCM), AVLinearPCMBitDepthKey : @16, AVLinearPCMIsFloatKey : @NO,
                            AVLinearPCMIsBigEndianKey : @NO, AVLinearPCMIsNonInterleaved : @NO};
      AVAssetReaderTrackOutput* o = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:t outputSettings:pcm];
      [r addOutput:o];
      if (r != nil && [r startReading]) {
        for (;;) {
          CMSampleBufferRef sb = [o copyNextSampleBuffer];
          if (sb == nullptr) break;
          p.audio_samples_pcm += long(CMSampleBufferGetNumSamples(sb));
          CFRelease(sb);
        }
      }
    }
    p.ok = vt.count > 0;
  }
  return p;
}

void print(const Probe& p) {
  std::printf("video tracks=%d codec=%s size=%dx%d nominal_fps=%.2f frames=%ld video_s=%.3f\n", p.video_tracks, p.vcodec.c_str(), p.w,
              p.h, double(p.fps), p.frames, p.video_s);
  std::printf("audio tracks=%d codec=%s audio_s=%.3f decoded_pcm_frames=%ld (%.3f s at 48 kHz)\n", p.audio_tracks, p.acodec.c_str(),
              p.audio_s, p.audio_samples_pcm, double(p.audio_samples_pcm) / 48000.0);
  std::printf("container duration=%.3f s\n", p.container_s);
}

std::string make_replay(const fs::path& dir, uint32_t sets = 600, const char* name = "20261025-120000_oda.blt2rep") {
  fs::create_directories(dir);
  const std::string path = (dir / name).string();
  replay::ReplayHeader h;
  h.room_name = "Oda";
  h.room_kind = "lan";
  h.created_unix = 1792000000;
  h.local_slots = {1};
  h.players = {replay::ReplayPlayer{0, "A"}, replay::ReplayPlayer{1, "B"}};
  replay::RecorderSink s(path, h);
  s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
  session::ReplayBlob b1{"melonds_state", std::vector<uint8_t>(4096, 0x5A)};
  const std::string lc = "blt2-layerc-session 1\nnext_n 1\n";
  session::ReplayBlob b2{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())};
  const std::string meta = "blt2-replay-meta 1\nconsumed 1\n";
  session::ReplayBlob b3{"meta", std::vector<uint8_t>(meta.begin(), meta.end())};
  session::ReplaySeedPoint at;
  at.ds_epoch = 7;
  at.next_n = 1;
  at.frame = 100;
  s.seed(at, {b1, b2, b3});
  for (uint32_t n = 1; n <= sets; ++n) {   // 600 sets = 10 s at 60 sets/s
    session::ReplaySet st;
    st.ds_epoch = 7;
    st.n = n;
    st.frame = 100 + n;
    st.recv_bitmap = 3;
    st.data_len = 4;
    st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7};
    s.set(st);
  }
  return s.finish(true) ? path : std::string();
}


// [3.5 VIDEO-SES] the export's mix: a fake writer keeps the PCM the job hands to the encoder. The stub session plays two tones
// (440 Hz = the "music" bus, 1000 Hz = the "effects" bus, each scaled by its slider with the game volume's curve); the job sets the
// request's sliders on the session before the first frame. No encoder, no device: runs everywhere the host builds.
class PcmWriter final : public host::VideoWriter {
 public:
  explicit PcmWriter(std::vector<int16_t>* pcm) : pcm_(pcm) {}
  bool add_video(const uint32_t*, std::shared_ptr<const void>) override { return true; }
  bool add_audio(const int16_t* s, uint32_t frames) override {
    pcm_->insert(pcm_->end(), s, s + size_t(frames) * 2);
    return true;
  }
  bool finish(std::string*) override { return true; }
  void abort() override {}
  std::string error() const override { return ""; }

 private:
  std::vector<int16_t>* pcm_;
};

// the amplitude of the `hz` component of the left channel (a single-bin DFT is close enough for a pure tone)
double tone_amp(const std::vector<int16_t>& pcm, double hz) {
  const size_t n = pcm.size() / 2;
  double re = 0, im = 0;
  for (size_t i = 0; i < n; ++i) {
    const double ph = 2.0 * 3.14159265358979 * hz * double(i) / double(session::kExportAudioHz);
    re += double(pcm[2 * i]) * std::cos(ph);
    im += double(pcm[2 * i]) * std::sin(ph);
  }
  return 2.0 * std::sqrt(re * re + im * im) / double(n);
}

std::vector<int16_t> mix_export(const std::string& rep, const fs::path& dir, int music, int effects, bool* ok) {
  auto src = std::make_shared<replay::ReaderSource>();
  std::string err;
  if (!src->open(rep, &err)) {
    *ok = false;
    return {};
  }
  app::VideoExportRequest r;
  r.cfg.kind = session::SessionKind::Replay;
  r.cfg.replay_source = src;
  r.out_path = (dir / "mix.mp4").string();
  r.total_ms = src->total_ms();
  r.music = music;
  r.effects = effects;
  std::vector<int16_t> pcm;
  host::VideoExportJob job(r, [&pcm](const host::VideoSpec&, std::string*) { return std::unique_ptr<host::VideoWriter>(new PcmWriter(&pcm)); });
  const auto t0 = std::chrono::steady_clock::now();
  while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60))
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  *ok = job.report().state == app::VideoExportReport::State::Done;
  return pcm;
}

void mix_tests() {
  const fs::path dir = fs::temp_directory_path() / ("blt2_video_ses_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(dir, ec);
  const std::string rep = make_replay(dir);
  CHECK(!rep.empty());
  struct Case { int m, e; };
  const Case cases[] = {{100, 100}, {0, 100}, {100, 0}, {50, 100}, {100, 30}, {0, 0}};
  std::vector<int16_t> full;
  double fm = 0, fe = 0;
  for (const Case& c : cases) {
    bool ok = false;
    const std::vector<int16_t> pcm = mix_export(rep, dir, c.m, c.e, &ok);
    CHECK(ok && pcm.size() > 2 * 1000);
    if (!ok || pcm.empty()) continue;
    const double am = tone_amp(pcm, 440.0), ae = tone_amp(pcm, 1000.0);
    std::printf("export mix %3d/%3d: %zu pairs, music tone %.1f, effects tone %.1f\n", c.m, c.e, pcm.size() / 2, am, ae);
    if (c.m == 100 && c.e == 100) {
      full = pcm;
      fm = am;
      fe = ae;
      CHECK(fm > 7500.0 && fm < 8100.0 && fe > 2800.0 && fe < 3100.0);   // the stub's tones at full level
    }
    const double gm = double(session::volume_to_q15(c.m)) / double(session::kGainUnity);   // the same curve as the device sliders
    const double ge = double(session::volume_to_q15(c.e)) / double(session::kGainUnity);
    CHECK(std::abs(am - fm * gm) < 60.0);   // 0 removes the bus completely, a mid value scales by the curve
    CHECK(std::abs(ae - fe * ge) < 60.0);
    if (c.m == 0) CHECK(am < 20.0);
    if (c.e == 0) CHECK(ae < 20.0);
    if (c.m == 0 && c.e == 0) {
      for (int16_t v : pcm)
        if (v != 0) {
          CHECK(false);
          break;
        }
    }
  }
  // the export is deterministic: the same request again is sample-identical
  bool ok1 = false;
  const std::vector<int16_t> again = mix_export(rep, dir, 100, 100, &ok1);
  CHECK(ok1 && again == full);
  fs::remove_all(dir, ec);
}

}  // namespace

// --frame FILE SECONDS OUT.png: one decoded video frame as a PNG (the layout check of a real export)
int frame_png(const char* path, double sec, const char* out) {
  @autoreleasepool {
    AVURLAsset* a = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]] options:nil];
    AVAssetImageGenerator* g = [AVAssetImageGenerator assetImageGeneratorWithAsset:a];
    g.requestedTimeToleranceBefore = kCMTimeZero;
    g.requestedTimeToleranceAfter = kCMTimeZero;
    NSError* e = nil;
    CGImageRef img = [g copyCGImageAtTime:CMTimeMakeWithSeconds(sec, 600) actualTime:nullptr error:&e];
    if (img == nullptr) {
      std::printf("frame_error %s\n", e ? [[e localizedDescription] UTF8String] : "?");
      return 1;
    }
    CGImageDestinationRef d = CGImageDestinationCreateWithURL(
        (__bridge CFURLRef)[NSURL fileURLWithPath:[NSString stringWithUTF8String:out]], (__bridge CFStringRef)UTTypePNG.identifier, 1, nullptr);
    CGImageDestinationAddImage(d, img, nullptr);
    const bool ok = CGImageDestinationFinalize(d);
    std::printf("frame %zux%zu -> %s %s\n", CGImageGetWidth(img), CGImageGetHeight(img), out, ok ? "ok" : "FAILED");
    CFRelease(d);
    CGImageRelease(img);
    return ok ? 0 : 1;
  }
}

// [3.5 VIDEO-CERCEVE] one decoded frame as RGBA pixels (top row first); empty on an error
std::vector<uint8_t> frame_rgba(const char* path, double sec, int* w, int* h) {
  std::vector<uint8_t> px;
  @autoreleasepool {
    AVURLAsset* a = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]] options:nil];
    AVAssetImageGenerator* g = [AVAssetImageGenerator assetImageGeneratorWithAsset:a];
    g.requestedTimeToleranceBefore = kCMTimeZero;
    g.requestedTimeToleranceAfter = kCMTimeZero;
    NSError* e = nil;
    CGImageRef img = [g copyCGImageAtTime:CMTimeMakeWithSeconds(sec, 600) actualTime:nullptr error:&e];
    if (img == nullptr) return px;
    *w = int(CGImageGetWidth(img));
    *h = int(CGImageGetHeight(img));
    px.assign(size_t(*w) * size_t(*h) * 4, 0);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(px.data(), size_t(*w), size_t(*h), 8, size_t(*w) * 4, cs,
                                             kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGContextDrawImage(ctx, CGRectMake(0, 0, *w, *h), img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    CGImageRelease(img);
  }
  return px;
}

bool write_image(const std::vector<uint8_t>& rgba, int w, int h, const char* out, bool jpeg) {
  CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef ctx = CGBitmapContextCreate(const_cast<uint8_t*>(rgba.data()), size_t(w), size_t(h), 8, size_t(w) * 4, cs,
                                           kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
  CGImageRef img = CGBitmapContextCreateImage(ctx);
  CGImageDestinationRef d = CGImageDestinationCreateWithURL(
      (__bridge CFURLRef)[NSURL fileURLWithPath:[NSString stringWithUTF8String:out]],
      (__bridge CFStringRef)(jpeg ? UTTypeJPEG.identifier : UTTypePNG.identifier), 1, nullptr);
  NSDictionary* opts = jpeg ? @{(__bridge NSString*)kCGImageDestinationLossyCompressionQuality : @0.88} : nil;
  CGImageDestinationAddImage(d, img, (__bridge CFDictionaryRef)opts);
  const bool ok = CGImageDestinationFinalize(d);
  CFRelease(d);
  CGImageRelease(img);
  CGContextRelease(ctx);
  CGColorSpaceRelease(cs);
  return ok;
}

// [3.5 VIDEO-CERCEVE] --still FILE SECONDS OUT.jpg: a frame of an A1 export with the two DS screens REPLACED by a neutral
// placeholder (grey tiles, nothing of the game) before anything is written: the only form in which an export's frame may go under
// docs/. Refuses anything that is not 1920x1080 (a bare export is all game picture).
int still_jpg(const char* path, double sec, const char* out) {
  int w = 0, h = 0;
  std::vector<uint8_t> px = frame_rgba(path, sec, &w, &h);
  if (px.empty() || w != 1920 || h != 1080) {
    std::printf("still: not an A1 frame (%dx%d)\n", w, h);
    return 1;
  }
  for (int y = 12 - 1; y < 12 + 1056 + 1; ++y)
    for (int x = 608 - 1; x < 608 + 704 + 1; ++x) {
      const bool tile = ((x - 608) / 44 + (y - 12) / 44) % 2 != 0;
      const bool seam = y == 12 + 528 || y == 12 + 527;
      const uint8_t v = seam ? 40 : (tile ? 74 : 86);
      uint8_t* p = &px[(size_t(y) * size_t(w) + size_t(x)) * 4];
      p[0] = v, p[1] = uint8_t(v + 4), p[2] = uint8_t(v + 14), p[3] = 255;
    }
  const bool ok = write_image(px, w, h, out, true);
  std::printf("still %dx%d at %.2f s -> %s %s (DS area replaced)\n", w, h, sec, out, ok ? "ok" : "FAILED");
  return ok ? 0 : 1;
}

// [3.5 VIDEO-CERCEVE] --crop FILE SECONDS X Y W H ZOOM OUT.png: a part of a frame, enlarged by ZOOM (nearest), for the filter
// before/after comparison. It holds game pixels: write it OUTSIDE git and docs.
int crop_png(const char* path, double sec, int cx, int cy, int cw, int ch, int zoom, const char* out) {
  int w = 0, h = 0;
  const std::vector<uint8_t> px = frame_rgba(path, sec, &w, &h);
  if (px.empty() || cx < 0 || cy < 0 || cw <= 0 || ch <= 0 || cx + cw > w || cy + ch > h || zoom < 1 || zoom > 16) return 1;
  std::vector<uint8_t> o(size_t(cw) * size_t(zoom) * size_t(ch) * size_t(zoom) * 4);
  for (int y = 0; y < ch * zoom; ++y)
    for (int x = 0; x < cw * zoom; ++x)
      std::memcpy(&o[(size_t(y) * size_t(cw * zoom) + size_t(x)) * 4], &px[(size_t(cy + y / zoom) * size_t(w) + size_t(cx + x / zoom)) * 4], 4);
  const bool ok = write_image(o, cw * zoom, ch * zoom, out, false);
  std::printf("crop %dx%d+%d+%d x%d -> %s %s\n", cw, ch, cx, cy, zoom, out, ok ? "ok" : "FAILED");
  return ok ? 0 : 1;
}

// [3.7 P-KLIP] the replay player's clip with the real writer (H.264 + AAC through VideoToolbox / AVFoundation, both Mac slices)
// over the stub session (its replay honours the «Öne çıkan anlar» jump since P-KLIP): the window around the set (7, 1000) of a
// 1500-set file is 10 s before it (from 402) to 5 s after (to 1299): 897 frames, 512x768; then a window cut by the file's end,
// a cancel (no file stays) and a window past the end (fails: no frames).
void clip_tests() {
  if (!host::clip_export_supported()) {
    std::printf("SKIP clip: no H.264 encoder here\n");
    return;
  }
  const fs::path dir = fs::temp_directory_path() / ("blt2_clip_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(dir, ec);
  const std::string rep = make_replay(dir, 1500, "20261025-120000_klip.blt2rep");
  CHECK(!rep.empty());
  auto run = [&](uint32_t at_n, const std::string& out, bool cancel_early, app::VideoExportReport* got) {
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    CHECK(src->open(rep, &err));
    const replay::clip::Window w = replay::clip::window_at(replay::clip::Key{7, at_n});
    app::VideoExportRequest r;
    r.cfg.kind = session::SessionKind::Replay;
    r.cfg.replay_source = src;
    r.out_path = out;
    r.scale = replay::clip::kScale;
    r.total_ms = uint32_t(double(w.frames()) * 1000.0 / replay::clip::kSetsPerSecond);
    r.clip.on = true;
    r.clip.jump = true;
    r.clip.at_e = w.at.e;
    r.clip.at_n = w.at.n;
    r.clip.from_e = w.from.e;
    r.clip.from_n = w.from.n;
    r.clip.to_e = w.to.e;
    r.clip.to_n = w.to.n;
    r.clip.max_frames = w.max_frames;
    host::VideoExportJob job(r);
    if (cancel_early) {
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      job.cancel();
    }
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60))
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    *got = job.report();
    std::printf("clip at %u: state=%s frames=%llu video_s=%.2f elapsed_s=%.2f err='%s'\n", at_n, app::to_string(got->state),
                (unsigned long long)got->frames, got->video_s, got->elapsed_s, got->error.c_str());
    return w;
  };
  {   // the full window
    app::VideoExportReport rp;
    const std::string out = (dir / "klip.mp4").string();
    const replay::clip::Window w = run(1000, out, false, &rp);
    CHECK(rp.state == app::VideoExportReport::State::Done);
    CHECK(long(rp.frames) >= long(w.to.n - w.from.n) - 2 && long(rp.frames) <= long(w.to.n - w.from.n) + 2);
    const Probe p = probe(out);
    print(p);
    std::error_code e2;
    const auto size = fs::file_size(out, e2);
    std::printf("clip size=%llu bytes\n", (unsigned long long)size);
    CHECK(p.ok && p.video_tracks == 1 && p.audio_tracks == 1);
    CHECK(p.vcodec == "avc1");
    CHECK(p.acodec == "aac ");
    CHECK(p.w == 512 && p.h == 768);
    CHECK(p.frames == long(rp.frames));
    CHECK(std::abs(p.video_s - 15.0) < 0.2);
    CHECK(std::abs(p.audio_s - p.video_s) < 0.25);
    CHECK(size > 10000 && size < 6000000);
  }
  {   // near the end: the file ends inside the window (the clip is shorter, still a file)
    app::VideoExportReport rp;
    const std::string out = (dir / "klip_end.mp4").string();
    run(1400, out, false, &rp);
    CHECK(rp.state == app::VideoExportReport::State::Done);
    const Probe p = probe(out);
    CHECK(p.ok && p.vcodec == "avc1" && p.video_s > 9.0 && p.video_s < 12.5);
  }
  {   // cancel: no file stays
    app::VideoExportReport rp;
    const std::string out = (dir / "klip_cancel.mp4").string();
    run(1000, out, true, &rp);
    CHECK(rp.state == app::VideoExportReport::State::Cancelled || rp.state == app::VideoExportReport::State::Done);
    if (rp.state == app::VideoExportReport::State::Cancelled) CHECK(!fs::exists(out));
  }
  {   // a window past the end: no frames, a clean failure, no file
    app::VideoExportReport rp;
    const std::string out = (dir / "klip_none.mp4").string();
    run(3000, out, false, &rp);
    CHECK(rp.state == app::VideoExportReport::State::Failed);
    CHECK(!fs::exists(out));
  }
  fs::remove_all(dir, ec);
}

// [3.7 P-VIDEO1] a video of three pieces of one match with the real writer over the stub session: one file, the pieces' frames added up, the sound
// as long as the picture, with captions framed (1920x1080) and bare (1024x1536) and without any (512x768); a cancel leaves no file.
// `keep`: the folder the videos stay in (--moments OUT_DIR)
void moments_tests(const char* keep) {
  if (!host::clip_export_supported()) {
    std::printf("SKIP moments: no H.264 encoder here\n");
    return;
  }
  const fs::path dir = keep ? fs::path(keep) : fs::temp_directory_path() / ("blt2_moments_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  if (!keep) fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  fs::remove(dir / "20261025-120000_anlar.blt2rep", ec);   // (--moments again into the same folder)
  const std::string rep = make_replay(dir, 2400, "20261025-120000_anlar.blt2rep");
  CHECK(!rep.empty());
  const auto run = [&](const std::string& out, bool framed, bool captions, bool cancel_early) {
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    CHECK(src->open(rep, &err));
    app::VideoExportRequest r;
    r.cfg.kind = session::SessionKind::Replay;
    r.cfg.replay_source = src;
    r.out_path = out;
    r.scale = replay::clip::kScale;
    r.framed = framed;
    r.fonts_dir = BLT2_TEST_FONTS_DIR;
    r.text.players = "Oyuncular";
    r.text.names[0] = "Ali", r.text.names[1] = "Veli", r.text.names[2] = "Can";
    r.text.rounds = 3;
    r.clip.on = r.clip.jump = true;
    const uint32_t w[3][2] = {{200, 440}, {900, 1200}, {2000, 2180}};
    const char* const title[3] = {"Tur 1 \xC2\xB7 Çoklu öldürme", "Tur 2 \xC2\xB7 Tekme kombosu", "Tur 3 \xC2\xB7 Çifte ölüm"};
    const char* const names[3] = {"Ali \xE2\x86\x92 Veli, Can", "Can \xE2\x86\x92 Ali", "Ali, Veli"};
    for (int i = 0; i < 3; ++i) {
      app::VideoExportRequest::Clip::Part p;
      p.e = 7, p.from_n = w[i][0], p.to_n = w[i][1];
      if (captions) p.captions.push_back({w[i][0], title[i], names[i]});
      r.clip.parts.push_back(p);
      r.total_ms += uint32_t(double(w[i][1] - w[i][0]) * 1000.0 / replay::clip::kSetsPerSecond);
    }
    host::VideoExportJob job(r);
    if (cancel_early) {
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      job.cancel();
    }
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(120)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const app::VideoExportReport g = job.report();
    std::printf("moments framed=%d captions=%d: state=%s frames=%llu elapsed_s=%.2f err='%s'\n", framed, captions, app::to_string(g.state),
                (unsigned long long)g.frames, g.elapsed_s, g.error.c_str());
    return g;
  };
  struct V {
    const char* file;
    bool framed, captions;
    int w, h;
  };
  for (const V& v : {V{"framed.mp4", true, true, 1920, 1080}, V{"bare.mp4", false, true, 1024, 1536}, V{"plain.mp4", false, false, 512, 768}}) {
    const std::string out = (dir / v.file).string();
    const app::VideoExportReport g = run(out, v.framed, v.captions, false);
    CHECK(g.state == app::VideoExportReport::State::Done);
    CHECK(long(g.frames) >= 720 - 6 && long(g.frames) <= 720 + 6);   // 240 + 300 + 180
    const Probe p = probe(out);
    print(p);
    CHECK(p.ok && p.video_tracks == 1 && p.audio_tracks == 1 && p.vcodec == "avc1" && p.acodec == "aac ");
    CHECK(p.w == v.w && p.h == v.h && p.frames == long(g.frames));
    CHECK(std::abs(p.audio_s - p.video_s) < 0.1);
  }
  const app::VideoExportReport c = run((dir / "cancel.mp4").string(), true, true, true);
  CHECK(c.state == app::VideoExportReport::State::Cancelled || c.state == app::VideoExportReport::State::Done);
  if (c.state == app::VideoExportReport::State::Cancelled) CHECK(!fs::exists(dir / "cancel.mp4"));
  if (!keep) fs::remove_all(dir, ec);
}

// [3.7 P-VIDEO2] «Kalite: Yüksek» with the real encoder: the sizes of the choice, the same sound, and an encoder that refuses or fails there: the
// video is made at Normal and the report says so
class FailingWriter final : public host::VideoWriter {
 public:
  FailingWriter(std::unique_ptr<host::VideoWriter> w, int after) : w_(std::move(w)), left_(after) {}
  bool add_video(const uint32_t* p, std::shared_ptr<const void> m) override { return left_-- > 0 && w_->add_video(p, std::move(m)); }
  bool add_audio(const int16_t* a, uint32_t n) override { return w_->add_audio(a, n); }
  bool finish(std::string* e) override { return w_->finish(e); }
  void abort() override { w_->abort(); }
  std::string error() const override { return "made to fail"; }

 private:
  std::unique_ptr<host::VideoWriter> w_;
  int left_;
};
void quality_tests() {
  if (!host::clip_export_supported()) return;
  CHECK(!host::video_size_supported(host::VideoCodec::H264, 16384, 16384));   // the question has two answers
  int bits = host::video_high_offer();
  CHECK(bits == app::kVideoHighAll);   // not known yet: all
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  bits = host::video_high_offer();
  std::printf("high quality offered: %d\n", bits);
#if defined(__aarch64__)
  CHECK(bits == app::kVideoHighAll);
#endif
  const fs::path dir = fs::temp_directory_path() / ("blt2_quality_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  const std::string rep = make_replay(dir, 1200, "20261025-120000_kalite.blt2rep");
  // how: 0 = the real writer, 1 = none for a picture larger than Normal's, 2 = it fails after 40 frames there, 3 = it always fails
  const auto run = [&](const std::string& out, bool framed, bool captions, bool high, int how) {
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    CHECK(src->open(rep, &err));
    app::VideoExportRequest r;
    r.cfg.kind = session::SessionKind::Replay;
    r.cfg.replay_source = src;
    r.out_path = out;
    r.scale = replay::clip::kScale;
    r.framed = framed;
    r.high = high;
    r.fonts_dir = BLT2_TEST_FONTS_DIR;
    r.text.names[0] = "Ali";
    r.clip.on = r.clip.jump = true;
    for (uint32_t from : {100u, 700u}) {
      app::VideoExportRequest::Clip::Part p;
      p.e = 7, p.from_n = from, p.to_n = from + 180;
      if (captions) p.captions.push_back({from, "Tur 1 \xC2\xB7 Beleşçi", "Ali"});
      r.clip.parts.push_back(p);
    }
    host::VideoExportJob::WriterFactory make;
    if (how != 0) make = [how](const host::VideoSpec& q, std::string* e) -> std::unique_ptr<host::VideoWriter> {
      const bool large = q.composer ? q.composer->height() > 1536 : q.scale > 4;
      if (how == 1 && large) {
        *e = "refused";
        return nullptr;
      }
      auto w = host::make_clip_writer(q, e);
      if (w && ((how == 2 && large) || how == 3)) return std::make_unique<FailingWriter>(std::move(w), 40);
      return w;
    };
    host::VideoExportJob job(r, make);
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(120)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const app::VideoExportReport g = job.report();
    std::printf("quality framed=%d captions=%d high=%d how=%d: state=%s lowered=%d frames=%llu elapsed_s=%.2f err='%s'\n", framed, captions, high, how,
                app::to_string(g.state), g.lowered, (unsigned long long)g.frames, g.elapsed_s, g.error.c_str());
    return g;
  };
  struct V {
    bool framed, captions, high;
    int how, w, h;
    bool lowered;
  };
  const V all[] = {{true, true, true, 0, 3840, 2160, false},  {false, true, true, 0, 1536, 2304, false}, {false, false, true, 0, 1536, 2304, false},
                   {true, true, true, 1, 1920, 1080, true},   {true, false, true, 2, 1920, 1080, true},  {false, false, true, 2, 512, 768, true},
                   {true, true, false, 0, 1920, 1080, false}};
  long frames = 0;
  for (const V& v : all) {
    const std::string out = (dir / "q.mp4").string();
    const app::VideoExportReport g = run(out, v.framed, v.captions, v.high, v.how);
    CHECK(g.state == app::VideoExportReport::State::Done && g.lowered == v.lowered);
    const Probe p = probe(out);
    print(p);
    CHECK(p.ok && p.w == v.w && p.h == v.h && p.vcodec == "avc1" && p.audio_tracks == 1);
    CHECK(p.frames == long(g.frames) && std::abs(p.audio_s - p.video_s) < 0.1);
    if (frames == 0) frames = p.frames;
    CHECK(p.frames == frames);   // the quality changes the picture only
  }
  const app::VideoExportReport g = run((dir / "bad.mp4").string(), true, false, true, 3);   // Normal fails too: an error and no file
  CHECK(g.state == app::VideoExportReport::State::Failed && g.error == "made to fail" && !fs::exists(dir / "bad.mp4"));
  fs::remove_all(dir, ec);
}

// [3.7 P-GALERI] a gallery in a folder: an entry is ".pending-N" until it is published; the writer writes one byte per frame into its descriptor
class FakeGallery final : public host::GalleryStore {
 public:
  explicit FakeGallery(fs::path d) : dir(std::move(d)) { fs::create_directories(dir); }
  bool create(const std::string& name, Entry* e, std::string* err) override {
    e->id = "content://media/" + std::to_string(++created);
    e->name = name;
    names[e->id] = name;
    e->fd = ::open(pending(e->id).c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (e->fd < 0) *err = "cannot open";
    return e->fd >= 0;
  }
  bool publish(Entry* e, std::string* err) override {
    if (refuse_publish) return *err = "refused", false;
    fs::rename(pending(e->id), dir / names[e->id]);
    return ++published > 0;
  }
  void discard(const std::string& id) override {
    ++discarded;
    fs::remove(pending(id));
  }
  uint64_t seen(const std::string& name) const { return fs::exists(dir / name) ? uint64_t(fs::file_size(dir / name)) : 0; }
  int created = 0, published = 0, discarded = 0;
  bool refuse_publish = false;

 private:
  fs::path pending(const std::string& id) const { return dir / (".pending-" + id.substr(id.rfind('/') + 1)); }
  fs::path dir;
  std::map<std::string, std::string> names;
};
class FdWriter final : public host::VideoWriter {
 public:
  FdWriter(int fd, int fail_after) : fd_(::dup(fd)), left_(fail_after > 0 ? fail_after : 1 << 30) {}
  ~FdWriter() override { abort(); }
  bool add_video(const uint32_t*, std::shared_ptr<const void>) override { return left_-- > 0 && ::write(fd_, "f", 1) == 1; }
  bool add_audio(const int16_t*, uint32_t) override { return true; }
  bool finish(std::string*) override { return abort(), true; }
  void abort() override {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
  }
  std::string error() const override { return "made to fail"; }

 private:
  int fd_, left_;
};

// [3.7 P-TELEFON] the whole replay as a phone makes it: H.264 at the window's rate, the desktop's frame count and length, <name>.part.mp4 while it
// is written and the real name only at the end; a cancel, a failing encoder and an existing folder leave nothing half made
void phone_tests() {
  if (!host::clip_export_supported()) {
    std::printf("SKIP phone: no H.264 encoder here\n");
    return;
  }
  const fs::path dir = fs::temp_directory_path() / ("blt2_phone_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(dir, ec);
  const std::string rep = make_replay(dir, 1500, "20261025-120000_telefon.blt2rep");
  const auto files = [&] {
    std::vector<std::string> v;
    for (const auto& e : fs::directory_iterator(dir))
      if (e.path().extension() == ".mp4") v.push_back(e.path().filename().string());
    return v;
  };
  struct Asked {
    std::string path;
    int bitrate = 0, audio = 0;
    host::VideoCodec codec = host::VideoCodec::Hevc;
  } asked;
  const auto request = [&](bool framed, DisplayFilter f, bool high, uint64_t max_bytes) {
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    CHECK(src->open(rep, &err));
    app::VideoExportRequest r;
    r.cfg.kind = session::SessionKind::Replay;
    r.cfg.replay_source = src;
    r.total_ms = src->total_ms();
    r.out_path = (dir / "tel-tum-mac.mp4").string();
    r.framed = framed, r.filter = f, r.high = high, r.phone = r.shelf = true, r.max_bytes = max_bytes;
    r.fonts_dir = BLT2_TEST_FONTS_DIR;
    r.text.names[0] = "Ali";
    return r;
  };
  const auto wait = [](host::VideoExportJob& job) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(120)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return job.report();
  };
  const auto spy = [&](int fail_after) -> host::VideoExportJob::WriterFactory {
    return [&asked, fail_after](const host::VideoSpec& q, std::string* e) -> std::unique_ptr<host::VideoWriter> {
      asked = Asked{q.path, q.bitrate, q.audio_bitrate, q.codec};
      auto w = host::make_clip_writer(q, e);
      return w && fail_after > 0 ? std::unique_ptr<host::VideoWriter>(std::make_unique<FailingWriter>(std::move(w), fail_after)) : std::move(w);
    };
  };
  struct V {
    bool framed;
    DisplayFilter f;
    bool high;
    int w, h, bitrate;
  };
  long frames = 0;
  for (const V& v : {V{true, DisplayFilter::Xbrz, false, 1920, 1080, 10000000}, V{true, DisplayFilter::Standard, true, 3840, 2160, 25000000},
                     V{false, DisplayFilter::Standard, false, 1024, 1536, 11324620}, V{false, DisplayFilter::Crt, true, 1536, 2304, 25000000}}) {
    host::VideoExportJob job(request(v.framed, v.f, v.high, 0), spy(0));
    const app::VideoExportReport g = wait(job);
    const Probe p = probe(g.path);
    print(p);
    CHECK(g.state == app::VideoExportReport::State::Done && !g.lowered && g.path == (dir / "tel-tum-mac.mp4").string());
    CHECK(asked.codec == host::VideoCodec::H264 && asked.bitrate == v.bitrate && asked.audio == 192000);
    CHECK(fs::path(asked.path).filename() == "tel-tum-mac.part.mp4");
    CHECK(files() == std::vector<std::string>{"tel-tum-mac.mp4"});
    CHECK(p.ok && p.vcodec == "avc1" && p.acodec == "aac " && p.w == v.w && p.h == v.h && p.frames == long(g.frames) && p.frames > 1000);
    CHECK(std::abs(p.audio_s - p.video_s) < 0.1);
    if (frames == 0) frames = p.frames;
    CHECK(p.frames == frames);
    fs::remove(dir / "tel-tum-mac.mp4", ec);
  }
  {   // the same replay as the desktop makes it (no phone flag, any writer): the same frames
    app::VideoExportRequest r = request(true, DisplayFilter::Xbrz, false, 0);
    r.phone = r.shelf = false;
    host::VideoExportJob job(r, spy(0));
    const app::VideoExportReport g = wait(job);
    CHECK(g.state == app::VideoExportReport::State::Done && long(g.frames) == frames && asked.path == r.out_path && asked.codec == host::VideoCodec::Hevc);
    fs::remove(r.out_path, ec);
  }
  {   // a writer whose files end early: the rate the window counted with
    const app::VideoExportRequest r = request(true, DisplayFilter::Xbrz, false, 10000000);
    host::VideoExportJob job(r, spy(0));
    CHECK(wait(job).state == app::VideoExportReport::State::Done);
    CHECK(asked.bitrate < 10000000 && asked.bitrate == video_fit(video_picture(true, DisplayFilter::Xbrz, true, false, false), r.total_ms / 1000.0, 10000000).bitrate);
    CHECK(fs::file_size(r.out_path) < 10000000);
    fs::remove(r.out_path, ec);
  }
  for (int ms : {0, 5, 40, 150, 400}) {   // cancel at different moments: nothing stays (or it had ended before)
    host::VideoExportJob job(request(true, DisplayFilter::Xbrz, false, 0), spy(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    const auto t0 = std::chrono::steady_clock::now();
    job.cancel();
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("phone cancel after %d ms: %s, %llu frames, %.3f s\n", ms, app::to_string(job.report().state), (unsigned long long)job.report().frames, took);
    CHECK(job.report().state == app::VideoExportReport::State::Cancelled && files().empty() && took < 5);
  }
  {   // the encoder fails at Yüksek in the middle and again at Normal: an error, no file
    host::VideoExportJob job(request(true, DisplayFilter::Xbrz, true, 0), spy(40));
    const app::VideoExportReport g = wait(job);
    CHECK(g.state == app::VideoExportReport::State::Failed && g.lowered && files().empty());
  }
  // [3.7 P-GALERI] the gallery way (Android): the writer writes into the entry's descriptor; one published entry after a video, none after a
  // cancel, a failing encoder (one entry for each of its two tries) or a gallery that refuses to publish. A clip goes the same way
  FakeGallery g(dir / "gallery");
  host::gallery_store() = &g;
  const auto fd_writer = [](int fail_after) -> host::VideoExportJob::WriterFactory {
    return [fail_after](const host::VideoSpec& q, std::string*) { return std::make_unique<FdWriter>(q.fd, fail_after); };
  };
  {
    host::VideoExportJob job(request(true, DisplayFilter::Xbrz, false, 0), fd_writer(0));
    const app::VideoExportReport r = wait(job);
    CHECK(r.state == app::VideoExportReport::State::Done && r.uri == "content://media/1" && fs::path(r.path).filename() == "tel-tum-mac.mp4");
    CHECK(g.published == 1 && g.discarded == 0 && g.seen("tel-tum-mac.mp4") == r.frames && files().empty());
  }
  {
    host::VideoExportJob job(request(true, DisplayFilter::Xbrz, false, 0), fd_writer(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    job.cancel();
    CHECK(g.published + g.discarded == g.created && files().empty());
  }
  {
    const int before = g.published, d0 = g.discarded;
    {
      host::VideoExportJob job(request(true, DisplayFilter::Xbrz, true, 0), fd_writer(40));
      const app::VideoExportReport r = wait(job);
      CHECK(r.state == app::VideoExportReport::State::Failed && r.lowered && r.uri.empty());
    }
    CHECK(g.published == before && g.discarded == d0 + 2);
  }
  {
    g.refuse_publish = true;
    {
      host::VideoExportJob job(request(true, DisplayFilter::Xbrz, false, 0), fd_writer(0));
      CHECK(wait(job).state == app::VideoExportReport::State::Failed);
    }
    g.refuse_publish = false;
    CHECK(g.published + g.discarded == g.created);
  }
  {
    app::VideoExportRequest r = request(false, DisplayFilter::Standard, false, 0);
    r.phone = false;
    r.scale = 2;
    r.clip.on = r.clip.jump = true;
    r.clip.at_e = r.clip.from_e = r.clip.to_e = 7;
    r.clip.from_n = 300, r.clip.at_n = 500, r.clip.to_n = 540;
    r.clip.max_frames = 400;
    const int before = g.published;
    host::VideoExportJob job(r, fd_writer(0));
    const app::VideoExportReport c = wait(job);
    CHECK(c.state == app::VideoExportReport::State::Done && !c.uri.empty() && g.published == before + 1);
  }
  host::gallery_store() = nullptr;
  fs::remove_all(dir, ec);
}

// [3.7 P-OZET] «Maç özeti» with the real writer over the stub session: two stories (one take, then two with a dissolve), each with a
// third-speed plateau and two ramps, then the 179-frame end card in silence. Compare the decoded audio duration too
// (the card's frames go in with their own silence: the writer interleaves the two and stops taking pictures far ahead of the sound)
constexpr long kSummary = 2 * 240 + 60 - 12 + 2 * 86 + 179;   // the takes less the dissolve, two ramps and plateaus, the end card
void summary_tests() {
  if (!host::clip_export_supported()) {
    std::printf("SKIP summary: no H.264 encoder here\n");
    return;
  }
  const fs::path dir = fs::temp_directory_path() / ("blt2_summary_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  const std::string rep = make_replay(dir, 1600, "20261025-120000_ozet.blt2rep");
  CHECK(!rep.empty());
  const auto run = [&](const std::string& out, bool framed) {
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    CHECK(src->open(rep, &err));
    app::VideoExportRequest r;
    r.cfg.kind = session::SessionKind::Replay;
    r.cfg.replay_source = src;
    r.out_path = out;
    r.scale = replay::clip::kScale;
    r.framed = framed;
    r.fonts_dir = BLT2_TEST_FONTS_DIR;
    r.text.names[0] = "Ali", r.text.names[1] = "Veli";
    r.clip.on = r.clip.jump = r.clip.summary = true;
    r.clip.names[0] = "Ali", r.clip.names[1] = "Veli";
    namespace su = replay::summary;
    for (int k = 0; k < 2; ++k) {
      su::Story st;
      st.epoch = 7;
      st.star = true;
      st.moments = {size_t(k)};
      if (k == 0) st.takes = {{200, 440}};
      else st.takes = {{700, 760}, {900, 1140}};
      st.starts = {st.takes[0].from};
      su::Beat act;
      act.at = k == 0 ? 320 : 1020;
      st.beats = {act};
      for (const su::Take& t : st.takes) {
        app::VideoExportRequest::Clip::Part p;
        p.e = 7, p.from_n = t.from, p.to_n = t.to;
        r.clip.parts.push_back(p);
      }
      r.clip.stories.push_back(st);
      r.clip.story_captions.push_back({{st.takes[0].from, "Tur 1 \xC2\xB7 Çoklu öldürme", "Ali \xE2\x86\x92 Veli"}});
    }
    r.clip.card.title = "Kazanan";
    r.clip.card.footer = "Oda";
    r.clip.card.winners = 0x01;
    r.clip.card.lines.push_back({1, 0x01, 3});
    r.total_ms = uint32_t(double(kSummary) * 1000.0 / replay::clip::kSetsPerSecond);
    host::VideoExportJob job(r);
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(120)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const app::VideoExportReport g = job.report();
    std::printf("summary framed=%d: state=%s frames=%llu elapsed_s=%.2f err='%s'\n", framed, app::to_string(g.state), (unsigned long long)g.frames,
                g.elapsed_s, g.error.c_str());
    return g;
  };
  for (const bool framed : {true, false}) {
    const std::string out = (dir / (framed ? "framed.mp4" : "bare.mp4")).string();
    const app::VideoExportReport g = run(out, framed);
    CHECK(g.state == app::VideoExportReport::State::Done);
    const long want = kSummary;
    CHECK(long(g.frames) >= want - 6 && long(g.frames) <= want + 6);
    const Probe p = probe(out);
    print(p);
    CHECK(p.ok && p.video_tracks == 1 && p.audio_tracks == 1 && p.vcodec == "avc1" && p.acodec == "aac ");
    CHECK(p.w == (framed ? 1920 : 1024) && p.h == (framed ? 1080 : 1536) && p.frames == long(g.frames));
    CHECK(std::abs(p.audio_s - p.video_s) <= 0.040);
    CHECK(std::abs(double(p.audio_samples_pcm)/48000.0 - p.video_s) <= .040);
  }
  fs::remove_all(dir, ec);
}

// [3.7 Z-FILM] the commentator in the job, before any encoder: every composed picture's hash. Without lines (none come, the wait is over, the switch is
// off) the film is the one before, picture by picture and sample by sample; with lines only the pictures of a bubble's time differ, and only inside the
// bubble; lines that come late find their place because the job plays on and waits; a cancel ends the waiting
class HashWriter final : public host::VideoWriter {
 public:
  struct Film {
    std::vector<uint64_t> whole, rest;   // per picture: all of it, and without the two places a bubble can be at
    std::vector<int16_t> pcm;
  };
  HashWriter(const host::VideoSpec& s, std::vector<present::video::CaptionBox> places, Film* f) : c_(s.composer), places_(std::move(places)), f_(f) {}
  bool add_video(const uint32_t* px, std::shared_ptr<const void> meta) override {
    if (!c_) {
      f_->whole.push_back(hash(px, size_t(256) * 384));
      return true;
    }
    const int w = c_->width(), h = c_->height();
    pic_.resize(size_t(w) * size_t(h));
    c_->compose(px, meta.get(), reinterpret_cast<uint8_t*>(pic_.data()), size_t(w) * 4);
    f_->whole.push_back(hash(pic_.data(), pic_.size()));
    for (const auto& b : places_)
      for (int y = b.y; y < b.y + b.h; ++y) std::fill_n(pic_.begin() + long(y) * w + b.x, b.w, 0u);
    f_->rest.push_back(hash(pic_.data(), pic_.size()));
    return true;
  }
  bool add_audio(const int16_t* a, uint32_t n) override {
    f_->pcm.insert(f_->pcm.end(), a, a + size_t(n) * 2);
    return true;
  }
  bool finish(std::string*) override { return true; }
  void abort() override {}
  std::string error() const override { return ""; }

 private:
  static uint64_t hash(const uint32_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
  }
  std::shared_ptr<host::FrameComposer> c_;
  std::vector<present::video::CaptionBox> places_;
  std::vector<uint32_t> pic_;
  Film* f_;
};

void spiker_tests() {
  namespace su = replay::summary;
  namespace sp = replay::spiker;
  namespace pv = present::video;
  const fs::path dir = fs::temp_directory_path() / ("blt2_spiker_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  const std::string rep = make_replay(dir, 1600, "20261025-120000_spiker.blt2rep");
  CHECK(!rep.empty());
  const std::vector<sp::Line> said = {{"g1r1d1", "Veli yine yerde. Alışmış.", "Veli is down. Again."}, {"g1r2x", "Ali çıktı, kapıyı da kapattı.", "Ali left and shut the door."}};
  struct Made {
    app::VideoExportReport rep;
    HashWriter::Film film;
  };
  // `how`: 0 off, 1 no line comes, 2 both lines at once, 3 both after a while, 4 the wait is over first, 5 nobody answers and it is cancelled
  const auto make = [&](bool summary, bool framed, bool captions, int how) {
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    CHECK(src->open(rep, &err));
    app::VideoExportRequest r;
    r.cfg.kind = session::SessionKind::Replay;
    r.cfg.replay_source = src;
    r.out_path = (dir / "x.mp4").string();
    r.scale = replay::clip::kScale;
    r.framed = framed;
    r.fonts_dir = BLT2_TEST_FONTS_DIR;
    r.text.names[0] = r.clip.names[0] = "Ali", r.text.names[1] = r.clip.names[1] = "Veli";
    r.clip.on = r.clip.jump = true;
    r.clip.summary = summary;
    if (how != 0) {
      r.clip.spiker.box = std::make_shared<sp::Box>(how == 4 ? 0.2 : 60);
      if (how == 1) r.clip.spiker.box->settle({});
      if (how == 2) r.clip.spiker.box->settle(said);
    }
    for (int k = 0; k < 2; ++k) {
      const uint32_t at = k == 0 ? 320 : 1020;
      const app::VideoExportRequest::Clip::Caption cap{k == 0 ? 200u : 700u, "Tur 1 \xC2\xB7 Çoklu öldürme", "Ali \xE2\x86\x92 Veli", {}, {}, {}, {}, 0};
      su::Story st;
      st.epoch = 7, st.star = true, st.moments = {size_t(k)};
      if (k == 0) st.takes = {{200, 500}};
      else st.takes = {{700, 760}, {900, 1200}};
      st.starts = {st.takes[0].from};
      su::Beat act;
      act.at = at;
      st.beats = {act};
      const std::vector<app::VideoExportRequest::Clip::Spiker::Moment> of = {{said[size_t(k)].k, at, at, 0b10, 0b11}};
      if (how != 0) r.clip.spiker.of.push_back(of);
      if (summary) {
        for (const su::Take& t : st.takes) r.clip.parts.push_back({7, t.from, t.to, {}});
        r.clip.stories.push_back(st);
        if (captions) r.clip.story_captions.push_back({cap});
      } else {
        app::VideoExportRequest::Clip::Part p{7, k == 0 ? 200u : 900u, k == 0 ? 500u : 1200u, {}};
        if (captions) p.captions = {cap};
        r.clip.parts.push_back(p);
      }
    }
    pv::BubblePainter b(framed, BLT2_TEST_FONTS_DIR);
    std::vector<pv::CaptionBox> places;
    for (const sp::Line& l : said)
      for (bool up : {false, true}) places.push_back(b.box({l.tr, up}));
    auto m = std::make_shared<Made>();
    const auto box = r.clip.spiker.box;
    host::VideoExportJob job(r, [&](const host::VideoSpec& s, std::string*) { return std::unique_ptr<host::VideoWriter>(new HashWriter(s, places, &m->film)); });
    const auto t0 = std::chrono::steady_clock::now();
    const auto secs = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    bool stood = false;
    while (!job.finished() && secs() < 60) {
      stood = stood || (box && box->waiting());
      if (how == 3 && stood) box->settle(said);
      if (how == 5 && stood) job.cancel();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (how == 3 || how == 5) CHECK(stood);
    if (how == 4) CHECK(box->late());
    m->rep = job.report();
    CHECK(m->rep.state == (how == 5 ? app::VideoExportReport::State::Cancelled : app::VideoExportReport::State::Done));
    return m;
  };
  for (const bool summary : {true, false})
    for (const bool framed : {true, false})
      for (const bool captions : {true, false}) {
        const auto off = make(summary, framed, captions, 0), none = make(summary, framed, captions, 1), with = make(summary, framed, captions, 2);
        CHECK(!off->film.whole.empty() && none->film.whole == off->film.whole && none->film.pcm == off->film.pcm);
        CHECK(with->film.pcm == off->film.pcm && with->film.whole.size() == off->film.whole.size());
        if (!off->film.rest.empty()) CHECK(with->film.rest == off->film.rest);   // (marks without captions or a frame have no composer without lines)
        size_t runs = 0, spoken = 0;
        for (size_t i = 0; i < off->film.whole.size() && i < with->film.whole.size() && !off->film.rest.empty(); ++i) {
          const bool now = with->film.whole[i] != off->film.whole[i];
          spoken += now;
          runs += now && (i == 0 || with->film.whole[i - 1] == off->film.whole[i - 1]);
        }
        if (!off->film.rest.empty()) CHECK(runs == 2 && spoken >= 2 * size_t(su::kBubbleMin));
        std::printf("spiker summary=%d framed=%d captions=%d: %zu pictures, %zu with a bubble in %zu runs\n", summary, framed, captions, with->film.whole.size(), spoken, runs);
        if (framed == captions) continue;
        const auto later = make(summary, framed, captions, 3);
        CHECK(later->film.whole == with->film.whole && later->film.pcm == with->film.pcm);
        CHECK(make(summary, framed, captions, 4)->film.whole == off->film.whole);
      }
  make(true, true, true, 5);
  make(false, false, false, 5);
  fs::remove_all(dir, ec);
}

int main(int argc, char** argv) {
  if (argc >= 5 && std::strcmp(argv[1], "--frame") == 0) return frame_png(argv[2], std::atof(argv[3]), argv[4]);
  if (argc >= 5 && std::strcmp(argv[1], "--still") == 0) return still_jpg(argv[2], std::atof(argv[3]), argv[4]);
  if (argc >= 10 && std::strcmp(argv[1], "--crop") == 0)
    return crop_png(argv[2], std::atof(argv[3]), std::atoi(argv[4]), std::atoi(argv[5]), std::atoi(argv[6]), std::atoi(argv[7]),
                    std::atoi(argv[8]), argv[9]);
  if (argc >= 3 && std::strcmp(argv[1], "--probe") == 0) {
    const Probe p = probe(argv[2]);
    print(p);
    return p.ok ? 0 : 1;
  }
  if (argc >= 2 && std::strcmp(argv[1], "--supported") == 0) {
    std::printf("supported=%d\n", host::video_export_supported() ? 1 : 0);
    std::printf("clip_supported=%d\n", host::clip_export_supported() ? 1 : 0);   // [3.7 P-KLIP]
    return 0;
  }
  if (argc >= 2 && std::strcmp(argv[1], "--summary") == 0) {   // [3.7 P-OZET] the summary's videos only
    summary_tests();
    std::printf(g_fail ? "FAILED %d\n" : "OK summary\n", g_fail);
    return g_fail ? 1 : 0;
  }
  if (argc >= 2 && std::strcmp(argv[1], "--spiker") == 0) {   // [3.7 Z-FILM]
    spiker_tests();
    std::printf(g_fail ? "FAILED %d\n" : "OK spiker\n", g_fail);
    return g_fail ? 1 : 0;
  }
  if (argc >= 2 && std::strcmp(argv[1], "--phone") == 0) {   // [3.7 P-TELEFON]
    phone_tests();
    std::printf(g_fail ? "FAILED %d\n" : "OK phone\n", g_fail);
    return g_fail ? 1 : 0;
  }
  if (argc >= 3 && std::strcmp(argv[1], "--moments") == 0) {   // [3.7 P-VIDEO1] the three videos stay in OUT_DIR (synthetic pictures)
    moments_tests(argv[2]);
    return g_fail ? 1 : 0;
  }
  mix_tests();   // [3.5 VIDEO-SES] needs no encoder
  clip_tests();  // [3.7 P-KLIP] the H.264 clip (both slices)
  moments_tests(nullptr);   // [3.7 P-VIDEO1]
  quality_tests();   // [3.7 P-VIDEO2]
  summary_tests();   // [3.7 P-OZET]
  phone_tests();     // [3.7 P-TELEFON]
  spiker_tests();    // [3.7 Z-FILM]
  if (!host::video_export_supported()) {
    if (g_fail) { std::printf("FAILED %d\n", g_fail); return 1; }
    std::printf("SKIP: no HEVC hardware encoder here\n");
    return 0;
  }
  // [CILA-TOOLS VIDEO-TMP] a folder per process: two ctest runs at the same time (two worktrees) no longer remove each
  // other's files (the fixed name made 16 of 16 concurrent runs fail)
  const fs::path dir = fs::temp_directory_path() / ("blt2_video_export_tests_" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(dir, ec);
  const std::string rep = make_replay(dir);
  CHECK(!rep.empty());
  auto src = std::make_shared<replay::ReaderSource>();
  std::string err;
  CHECK(src->open(rep, &err));

  // 1. a full export with the real writer
  app::VideoExportRequest r;
  r.cfg.kind = session::SessionKind::Replay;
  r.cfg.replay_source = src;
  r.out_path = (dir / "out.mp4").string();
  r.total_ms = src->total_ms();
  r.scale = 4;
  {
    host::VideoExportJob job(r);
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60))
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const app::VideoExportReport rep1 = job.report();
    std::printf("export: state=%s frames=%llu video_s=%.2f elapsed_s=%.2f err='%s'\n", app::to_string(rep1.state),
                (unsigned long long)rep1.frames, rep1.video_s, rep1.elapsed_s, rep1.error.c_str());
    CHECK(rep1.state == app::VideoExportReport::State::Done);
    CHECK(rep1.frames > 0);
    const Probe p = probe(r.out_path);
    print(p);
    CHECK(p.ok && p.video_tracks == 1 && p.audio_tracks == 1);
    CHECK(p.vcodec == "hvc1" || p.vcodec == "hev1");
    CHECK(p.acodec == "aac ");
    CHECK(p.w == 256 * 4 && p.h == 384 * 4);
    CHECK(p.frames == long(rep1.frames));
    CHECK(std::abs(p.video_s - double(rep1.frames) / session::kDsFrameHz) < 0.05);
    CHECK(std::abs(p.audio_s - p.video_s) < 0.25);   // AAC priming / the last partial packet
    CHECK(std::abs(double(p.audio_samples_pcm) / 48000.0 - p.video_s) < 0.25);
  }

  // 2. cancel: the thread stops, no file stays
  {
    r.out_path = (dir / "cancel.mp4").string();
    host::VideoExportJob job(r);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    job.cancel();
    const app::VideoExportReport c = job.report();
    std::printf("cancel: state=%s frames=%llu\n", app::to_string(c.state), (unsigned long long)c.frames);
    CHECK(c.state == app::VideoExportReport::State::Cancelled || c.state == app::VideoExportReport::State::Done);
    if (c.state == app::VideoExportReport::State::Cancelled) CHECK(!fs::exists(r.out_path));
  }

  // 3. an unwritable path fails cleanly
  {
    r.out_path = "/nonexistent-dir-h265/x.mp4";
    host::VideoExportJob job(r);
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30))
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::printf("bad path: state=%s err='%s'\n", app::to_string(job.report().state), job.report().error.c_str());
    CHECK(job.report().state == app::VideoExportReport::State::Failed);
  }

  // 5. [3.5 VIDEO-CERCEVE] the dialog's choices with the real writer: A1 (1920x1080) with and without a filter, a filter on the
  // bare picture (1024x1536); each a playable file of the same length, the A1 frame's background in the app's colour
  for (const auto& [filter, framed] : {std::pair<DisplayFilter, bool>{DisplayFilter::Xbrz, true}, {DisplayFilter::Standard, true},
                                       {DisplayFilter::Crt, true}, {DisplayFilter::Hqx, false}}) {
    app::VideoExportRequest q = r;
    q.out_path = (dir / ("opt_" + std::to_string(int(filter)) + (framed ? "_a1" : "_bare") + ".mp4")).string();
    q.filter = filter;
    q.framed = framed;
    q.fonts_dir = BLT2_TEST_FONTS_DIR;
    q.text.players = "Oyuncular";
    q.text.room = "Oda";
    q.text.replay_line = "Tekrar";
    q.text.names[0] = "A";
    q.text.names[1] = "B";
    q.text.rounds = 1;
    host::VideoExportJob job(q);
    const auto t0 = std::chrono::steady_clock::now();
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(120))
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const app::VideoExportReport rp = job.report();
    std::printf("export filter=%d framed=%d: state=%s frames=%llu elapsed_s=%.2f err='%s'\n", int(filter), framed ? 1 : 0,
                app::to_string(rp.state), (unsigned long long)rp.frames, rp.elapsed_s, rp.error.c_str());
    CHECK(rp.state == app::VideoExportReport::State::Done);
    const Probe p = probe(q.out_path);
    print(p);
    CHECK(p.ok && p.video_tracks == 1 && p.audio_tracks == 1 && (p.vcodec == "hvc1" || p.vcodec == "hev1"));
    CHECK(framed ? (p.w == 1920 && p.h == 1080) : (p.w == 1024 && p.h == 1536));
    CHECK(p.frames == long(rp.frames));
    if (framed) {
      int w = 0, h = 0;
      const std::vector<uint8_t> f = frame_rgba(q.out_path.c_str(), 5.0, &w, &h);
      CHECK(w == 1920 && h == 1080 && !f.empty());
      if (!f.empty()) {   // the corner: ui/theme.h kBg (11, 16, 48), within the codec's error
        const uint8_t* c = &f[(size_t(8) * size_t(w) + 8) * 4];
        std::printf("  corner rgb %d %d %d\n", c[0], c[1], c[2]);
        CHECK(std::abs(c[0] - 11) <= 12 && std::abs(c[1] - 16) <= 12 && std::abs(c[2] - 48) <= 12);   // the 4:2:0 HEVC of a dark navy
      }
    }
  }

  // 4. BLT2_VIDEO_EXPORT=off hides the button on a next start (the probe is cached per process: checked by the ctest wrapper)
  fs::remove_all(dir, ec);
  std::printf(g_fail == 0 ? "OK\n" : "FAILED %d\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
