// app20/host/macos/video_writer_macos.mm -- [h265] "Videoya çevir" on macOS: AVFoundation (AVAssetWriter) + VideoToolbox, system
// frameworks only. HEVC video through the *hardware* encoder (kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder)
// and AAC audio in an .mp4. Apple Silicon only (arm64 slice); the x86_64 slice and Intel Macs get "not supported", so the button
// is not drawn there. Compiled with ARC (-fobjc-arc, CMakeLists.txt).
// [3.7 P-KLIP] the same writer makes the replay player's short clip (make_clip_writer): H.264 (VideoToolbox, the hardware encoder
// preferred) + AAC, on both slices: Intel Macs have the H.264 encoder too. "Videoya çevir" stays Apple Silicon only (rulings 94 / s52).
// [3.7 Q-IOS4] iOS (iPhone, iPad, their simulator) compiles this same writer for the H.264 videos (the clip, «Video oluştur», «Maç özeti»):
// AVFoundation and VideoToolbox are the same there. [3.7 P-TELEFON] «Videoya çevir» (ruling 419) is H.264 there too, as on Android. iOS stops a
// hidden app's encoder: once the app went to the background (ui/app_lifecycle.h counts it) the writer makes no encoder call any more and
// fails; the host cancels the job and the partial file is removed (host_loop.cpp).
#include "host/desktop/video_writer.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#endif

#if defined(__APPLE__) && (TARGET_OS_OSX || TARGET_OS_IOS)   // [3.7 P-KLIP] both slices: the clip. [3.7 Q-IOS4] iOS: the H.264 videos

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <unistd.h>

#if TARGET_OS_IOS
#include "ui/app_lifecycle.h"   // [3.7 Q-IOS4] the background count
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

namespace blt2::host {
namespace {

constexpr int32_t kDsTimescale = 33513982;    // the DS bus clock: one DS frame = 560190 ticks (59.8261 Hz), exactly
constexpr int64_t kDsFrameTicks = 560190;
constexpr size_t kMaxQueuedFrames = 120;   // stacked 256x384 pictures waiting for the encoder (47 MB)
constexpr size_t kMaxQueuedChunks = 600;   // audio chunks (one per DS frame)
constexpr int kWaitMs = 60000;                // the encoder may stall this long before a call gives up
constexpr const char* kHiddenError = "stopped: the app went to the background";   // [3.7 Q-IOS4] video_export_hidden_error()

// [3.7 S-IOS17] the encoder specification: a hardware encoder required, or only preferred. iOS has these two VideoToolbox names from 17.4 only,
// and the package runs from iOS 16.0: there the names are null, so they are read nowhere else than behind this check. An older iOS gets an empty
// specification (VideoToolbox picks the encoder itself). On macOS the check is always true.
NSDictionary* hardware_spec(bool require) {
  if (@available(iOS 17.4, *))
    return @{(__bridge NSString*)(require ? kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder
                                          : kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder) : @YES};
  return @{};
}

bool probe_hardware_hevc() {
#if TARGET_OS_IOS
  return false;   // [3.7 P-TELEFON] «Videoya çevir» on iOS goes through make_clip_writer (H.264), main_desktop.cpp
#elif !defined(__aarch64__)
  return false;   // the x86_64 slice: "Videoya çevir" is Apple Silicon only (rulings 94 / s52)
#else
  const char* off = std::getenv("BLT2_VIDEO_EXPORT");
  if (off != nullptr && std::strcmp(off, "off") == 0) return false;
  @autoreleasepool {
    NSDictionary* spec = hardware_spec(true);
    VTCompressionSessionRef s = nullptr;
    const OSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, kExportW * 4, kExportH * 4, kCMVideoCodecType_HEVC,
                                                   (__bridge CFDictionaryRef)spec, nullptr, nullptr, nullptr, nullptr, &s);
    if (st != noErr || s == nullptr) return false;
    VTCompressionSessionInvalidate(s);
    CFRelease(s);
    return true;
  }
#endif
}

// [3.7 P-KLIP] an H.264 encoder session at the clip's size: the hardware one first, else whatever VideoToolbox offers (logged)
bool probe_h264(bool* hardware) {
  if (clip_export_forced_off()) return false;
  @autoreleasepool {
    const bool can_ask = hardware_spec(true).count != 0;   // [3.7 S-IOS17] false: iOS before 17.4, which encoder answers is not known
    for (int pass = 0; pass < 2; ++pass) {
      NSDictionary* spec = pass == 0 ? hardware_spec(true) : @{};
      VTCompressionSessionRef s = nullptr;
      const OSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, kExportW * 2, kExportH * 2, kCMVideoCodecType_H264,
                                                     (__bridge CFDictionaryRef)spec, nullptr, nullptr, nullptr, nullptr, &s);
      if (st == noErr && s != nullptr) {
        VTCompressionSessionInvalidate(s);
        CFRelease(s);
        *hardware = can_ask && pass == 0;
        std::fprintf(stderr, "[clip] H.264 encoder: %s\n", !can_ask    ? "the system's choice (this iOS cannot be asked for a hardware one)"
                                                           : pass == 0 ? "hardware"
                                                                       : "software (no hardware encoder answered)");
        return true;
      }
    }
  }
  std::fprintf(stderr, "[clip] no H.264 encoder\n");
  return false;
}

class MacWriter final : public VideoWriter {
  struct QFrame {   // [3.5 VIDEO-CERCEVE] the stacked picture and the composer's data of that frame
    std::vector<uint32_t> px;
    std::shared_ptr<const void> meta;
  };

 public:
  ~MacWriter() override {
    if (!done_) abort();
    if (pool_ != nullptr) CVPixelBufferPoolRelease(pool_);
    if (afmt_ != nullptr) CFRelease(afmt_);
  }

  bool open(const VideoSpec& spec, std::string* err) {
    @autoreleasepool {
      path_ = spec.path;
#if TARGET_OS_IOS
      bg_seq_ = blt2::ui::ui_app_background_seq().load();   // [3.7 Q-IOS4]
#endif
      scale_ = spec.scale < 1 ? 1 : spec.scale;
      hz_ = spec.audio_hz;
      composer_ = spec.composer;   // [3.5 VIDEO-CERCEVE]
      const bool h264 = spec.codec == VideoCodec::H264;   // [3.7 P-KLIP] the clip
      w_ = composer_ ? composer_->width() : kExportW * scale_;
      h_ = composer_ ? composer_->height() : kExportH * scale_;
      NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:spec.path.c_str()]];
      [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
      NSError* e = nil;
      writer_ = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:&e];
      if (writer_ == nil) return fail_open(err, "cannot create the file", e);

      // pixel art is flat colour: ~0.12 bit per pixel is plenty at 60 fps (4x: about 11 Mbit/s)
      const int bitrate = spec.bitrate > 0 ? spec.bitrate : int(double(w_) * double(h_) * 60.0 * 0.12);
      NSDictionary* comp = h264 ? @{
        AVVideoAverageBitRateKey : @(bitrate),
        AVVideoExpectedSourceFrameRateKey : @60,
        AVVideoMaxKeyFrameIntervalKey : @60,
        AVVideoProfileLevelKey : AVVideoProfileLevelH264HighAutoLevel,
      } : @{
        AVVideoAverageBitRateKey : @(bitrate),
        AVVideoExpectedSourceFrameRateKey : @60,
        AVVideoMaxKeyFrameIntervalKey : @120,
      };
      // HEVC ("Videoya çevir"): the hardware encoder or nothing; H.264 (the clip): the hardware encoder when there is one
      NSDictionary* enc = hardware_spec(!h264);
      NSMutableDictionary* vset = [@{
        AVVideoCodecKey : h264 ? AVVideoCodecTypeH264 : AVVideoCodecTypeHEVC,
        AVVideoWidthKey : @(w_),
        AVVideoHeightKey : @(h_),
        AVVideoCompressionPropertiesKey : comp,
        AVVideoColorPropertiesKey : @{
          AVVideoColorPrimariesKey : AVVideoColorPrimaries_ITU_R_709_2,
          AVVideoTransferFunctionKey : AVVideoTransferFunction_ITU_R_709_2,
          AVVideoYCbCrMatrixKey : AVVideoYCbCrMatrix_ITU_R_709_2,
        },
      } mutableCopy];
#if TARGET_OS_OSX
      vset[AVVideoEncoderSpecificationKey] = enc;
#else
      (void)enc;   // [3.7 Q-IOS4] iOS has no such key: the system takes its own (hardware) encoder; same settings otherwise
#endif
      vin_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:vset];
      vin_.expectsMediaDataInRealTime = NO;
      vin_.mediaTimeScale = 600000;
      NSDictionary* pba = @{
        (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
        (__bridge NSString*)kCVPixelBufferWidthKey : @(w_),
        (__bridge NSString*)kCVPixelBufferHeightKey : @(h_),
      };
      adaptor_ = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:vin_
                                                                                  sourcePixelBufferAttributes:pba];
      // [VIDEO-SIGTRAP] the frames come from a pool this writer owns, never from adaptor_.pixelBufferPool: that getter
      // returns the encoder's pool without a reference (AVFigAssetWriterTrack copies the property and releases it before
      // returning), and VideoToolbox replaces that pool a few frames in (about frame 8, once the hardware encoder is
      // prepared) and frees the old one on its own thread. A frame taken from the old pointer in that window was a
      // use-after-free: SIGTRAP in CVPixelBufferPoolCreatePixelBuffer under load (docs/v35/VIDEO-SIGTRAP.md). Same
      // pixels as before (32BGRA, w_ x h_, IOSurface-backed like the encoder's pool); the codec settings do not change.
      NSDictionary* pool_attrs = @{
        (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
        (__bridge NSString*)kCVPixelBufferWidthKey : @(w_),
        (__bridge NSString*)kCVPixelBufferHeightKey : @(h_),
        (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
      };
      if (CVPixelBufferPoolCreate(kCFAllocatorDefault, nullptr, (__bridge CFDictionaryRef)pool_attrs, &pool_) != kCVReturnSuccess ||
          pool_ == nullptr)
        return fail_open(err, "no pixel buffer pool", nil);

      AudioStreamBasicDescription asbd{};
      asbd.mSampleRate = hz_;
      asbd.mFormatID = kAudioFormatLinearPCM;
      asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
      asbd.mChannelsPerFrame = 2;
      asbd.mBitsPerChannel = 16;
      asbd.mBytesPerFrame = 4;
      asbd.mFramesPerPacket = 1;
      asbd.mBytesPerPacket = 4;
      if (CMAudioFormatDescriptionCreate(kCFAllocatorDefault, &asbd, 0, nullptr, 0, nullptr, nullptr, &afmt_) != noErr)
        return fail_open(err, "cannot describe the audio", nil);
      AudioChannelLayout layout{};
      layout.mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
      NSDictionary* aset = @{
        AVFormatIDKey : @(kAudioFormatMPEG4AAC),
        AVSampleRateKey : @48000,
        AVNumberOfChannelsKey : @2,
        AVEncoderBitRateKey : @(spec.audio_bitrate > 0 ? spec.audio_bitrate : 192000),
        AVChannelLayoutKey : [NSData dataWithBytes:&layout length:sizeof layout],
      };
      ain_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:aset sourceFormatHint:afmt_];
      ain_.expectsMediaDataInRealTime = NO;

      if (![writer_ canAddInput:vin_] || ![writer_ canAddInput:ain_]) return fail_open(err, "the writer refuses the settings", nil);
      [writer_ addInput:vin_];
      [writer_ addInput:ain_];
      if (![writer_ startWriting]) return fail_open(err, "the encoder did not start", writer_.error);
      [writer_ startSessionAtSourceTime:kCMTimeZero];
      return true;
    }
  }

  // AVAssetWriter interleaves its inputs: an input is "not ready" until the other one has caught up. One thread feeding both
  // inputs one after the other (video, then that frame's audio) would wait for itself, so both go through small queues and
  // pump() hands each input whatever it is ready for.
  bool add_video(const uint32_t* stacked, std::shared_ptr<const void> meta) override {
    if (!err_.empty() || done_) return false;
    vq_.push_back(QFrame{std::vector<uint32_t>(stacked, stacked + size_t(kExportW) * kExportH), std::move(meta)});
    return pump_until([this] { return vq_.size() <= kMaxQueuedFrames; });
  }

  bool add_audio(const int16_t* stereo, uint32_t frames) override {
    if (!err_.empty() || done_) return false;
    if (frames == 0) return true;
    aq_.emplace_back(stereo, stereo + size_t(frames) * 2);
    return pump_until([this] { return aq_.size() <= kMaxQueuedChunks; });
  }

  bool finish(std::string* err) override {
    if (done_) return err_.empty();
    @autoreleasepool {
      if (err_.empty()) {
        bool vfin = false, afin = false;
        int waited = 0;
        while (err_.empty() && !(vfin && afin)) {
          if (!pump()) break;
          if (!afin && aq_.empty()) { [ain_ markAsFinished]; afin = true; }   // finishing one releases the other's interleave
          if (!vfin && vq_.empty()) { [vin_ markAsFinished]; vfin = true; }
          if (!(vfin && afin)) {
            if (hidden()) fail(kHiddenError);   // [3.7 Q-IOS4]
            ::usleep(500);
            if (++waited > kWaitMs * 2) fail("the encoder stopped answering");
          }
        }
      }
      done_ = true;
      if (err_.empty() && hidden()) fail(kHiddenError);   // [3.7 Q-IOS4] the last frames were taken, but the file is not closed in the background
      if (err_.empty()) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [writer_ finishWritingWithCompletionHandler:^{
          dispatch_semaphore_signal(sem);
        }];
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, int64_t(kWaitMs) * NSEC_PER_MSEC)) != 0) {
          err_ = "the encoder did not finish in time";
        } else if (writer_.status != AVAssetWriterStatusCompleted) {
          err_ = describe("the file was not completed", writer_.error);
        }
      }
      if (!err_.empty()) {
        [writer_ cancelWriting];
        ::unlink(path_.c_str());
        if (err != nullptr) *err = err_;
        return false;
      }
    }
    return true;
  }

  void abort() override {
    if (done_) return;
    done_ = true;
    @autoreleasepool {
      if (writer_ != nil && writer_.status == AVAssetWriterStatusWriting) [writer_ cancelWriting];
      ::unlink(path_.c_str());
    }
  }

  std::string error() const override { return err_; }

 private:
  static std::string describe(const char* what, NSError* e) {
    std::string s = what;
    if (e != nil) s += std::string(": ") + [[e localizedDescription] UTF8String];
    return s;
  }
  // [3.7 Q-IOS4] iOS: the app went to the background after this file was opened (Mac: never)
  bool hidden() const {
#if TARGET_OS_IOS
    return blt2::ui::ui_app_background_seq().load() != bg_seq_;
#else
    return false;
#endif
  }
  bool fail(const std::string& m) {
    if (err_.empty()) err_ = m;
    return false;
  }
  bool fail_writer(const char* what) { return fail(describe(what, writer_.error)); }
  bool fail_open(std::string* err, const char* what, NSError* e) {
    err_ = describe(what, e);
    if (err != nullptr) *err = err_;
    done_ = true;
    return false;
  }
  // Hand the queued frames / audio to the inputs that are ready for them. False once the writer failed.
  bool pump() {
    if (hidden()) return fail(kHiddenError);   // [3.7 Q-IOS4] no encoder call once the app went to the background
    @autoreleasepool {
      for (bool progress = true; progress;) {
        progress = false;
        if (writer_.status == AVAssetWriterStatusFailed || writer_.status == AVAssetWriterStatusCancelled)
          return fail_writer("the encoder stopped");
        if (!vq_.empty() && vin_.readyForMoreMediaData) {
          if (!append_video(vq_.front())) return false;
          vq_.pop_front();
          progress = true;
        }
        if (!aq_.empty() && ain_.readyForMoreMediaData) {
          if (!append_audio(aq_.front())) return false;
          aq_.pop_front();
          progress = true;
        }
      }
    }
    return err_.empty();
  }
  template <class Ok>
  bool pump_until(Ok ok) {
    if (!pump()) return false;
    for (int ms = 0; !ok(); ++ms) {
      ::usleep(500);
      if (!pump()) return false;
      if (ms > kWaitMs * 2) return fail("the encoder stopped answering");
    }
    return true;
  }
  bool append_video(const QFrame& q) {
    CVPixelBufferRef pb = nullptr;
    if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool_, &pb) != kCVReturnSuccess || pb == nullptr)
      return fail("no pixel buffer");
    if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) {   // [VIDEO-SIGTRAP] unchecked before
      CVPixelBufferRelease(pb);
      return fail("no pixel buffer memory");
    }
    uint8_t* base = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pb));
    if (base == nullptr || CVPixelBufferGetBytesPerRow(pb) < size_t(w_) * 4 || CVPixelBufferGetHeight(pb) < size_t(h_)) {
      CVPixelBufferUnlockBaseAddress(pb, 0);
      CVPixelBufferRelease(pb);
      return fail("no pixel buffer memory");
    }
    if (composer_) composer_->compose(q.px.data(), q.meta.get(), base, CVPixelBufferGetBytesPerRow(pb));   // [3.5 VIDEO-CERCEVE]
    else scale_stacked(q.px.data(), scale_, base, CVPixelBufferGetBytesPerRow(pb));
    CVPixelBufferUnlockBaseAddress(pb, 0);
    CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    const CMTime t = CMTimeMake(int64_t(vframes_) * kDsFrameTicks, kDsTimescale);
    const BOOL ok = [adaptor_ appendPixelBuffer:pb withPresentationTime:t];
    CVPixelBufferRelease(pb);
    if (!ok) return fail_writer("the video frame was refused");
    ++vframes_;
    return true;
  }
  bool append_audio(const std::vector<int16_t>& pcm) {
    const uint32_t frames = uint32_t(pcm.size() / 2);
    const size_t bytes = pcm.size() * 2;
    CMBlockBufferRef bb = nullptr;
    if (CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, bytes, kCFAllocatorDefault, nullptr, 0, bytes,
                                           kCMBlockBufferAssureMemoryNowFlag, &bb) != noErr || bb == nullptr)
      return fail("no audio block");
    CMBlockBufferReplaceDataBytes(pcm.data(), bb, 0, bytes);
    CMSampleBufferRef sb = nullptr;
    const OSStatus st = CMAudioSampleBufferCreateReadyWithPacketDescriptions(
        kCFAllocatorDefault, bb, afmt_, CMItemCount(frames), CMTimeMake(int64_t(asamples_), hz_), nullptr, &sb);
    CFRelease(bb);
    if (st != noErr || sb == nullptr) return fail("no audio sample buffer");
    const BOOL ok = [ain_ appendSampleBuffer:sb];
    CFRelease(sb);
    if (!ok) return fail_writer("the audio was refused");
    asamples_ += frames;
    return true;
  }

  AVAssetWriter* writer_ = nil;
  AVAssetWriterInput* vin_ = nil;
  AVAssetWriterInput* ain_ = nil;
  AVAssetWriterInputPixelBufferAdaptor* adaptor_ = nil;
  CVPixelBufferPoolRef pool_ = nullptr;   // [VIDEO-SIGTRAP] owned (+1), released in the destructor
  CMAudioFormatDescriptionRef afmt_ = nullptr;
  std::string path_, err_;
  int scale_ = 4, hz_ = 32728, w_ = 0, h_ = 0;
  uint64_t vframes_ = 0, asamples_ = 0;
  std::deque<QFrame> vq_;
  std::shared_ptr<FrameComposer> composer_;
  std::deque<std::vector<int16_t>> aq_;
  bool done_ = false;
  [[maybe_unused]] unsigned bg_seq_ = 0;   // [3.7 Q-IOS4] ui_app_background_seq() when the file was opened (iOS)
};

}  // namespace

// [3.7 P-VIDEO2] the hardware encoder only: a software H.264 encoder at 3840x2160 would take many times the video's length
bool video_size_supported(VideoCodec codec, int w, int h) {
  @autoreleasepool {
    NSDictionary* spec = hardware_spec(true);   // [3.7 S-IOS17] iOS before 17.4: any encoder that takes the size
    VTCompressionSessionRef s = nullptr;
    const OSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, w, h, codec == VideoCodec::H264 ? kCMVideoCodecType_H264 : kCMVideoCodecType_HEVC,
                                                   (__bridge CFDictionaryRef)spec, nullptr, nullptr, nullptr, nullptr, &s);
    const bool ok = st == noErr && s != nullptr && VTCompressionSessionPrepareToEncodeFrames(s) == noErr;
    if (s != nullptr) {
      VTCompressionSessionInvalidate(s);
      CFRelease(s);
    }
    return ok;
  }
}

bool video_export_supported() {
  static const bool ok = probe_hardware_hevc();
  return ok;
}

std::unique_ptr<VideoWriter> make_hevc_writer(const VideoSpec& spec, std::string* err) {
  if (!video_export_supported()) {
#if defined(__aarch64__)
    if (err) *err = "this Mac has no HEVC hardware encoder";
#else
    if (err) *err = "video export needs an Apple Silicon Mac";
#endif
    return nullptr;
  }
  VideoSpec s = spec;
  s.codec = VideoCodec::Hevc;
  auto w = std::make_unique<MacWriter>();
  if (!w->open(s, err)) return nullptr;
  return w;
}

// [3.7 P-KLIP]
bool clip_export_supported() {
  static const bool ok = [] {
    bool hw = false;
    return probe_h264(&hw);
  }();
  return ok && !clip_export_forced_off();
}

std::unique_ptr<VideoWriter> make_clip_writer(const VideoSpec& spec, std::string* err) {
  if (!clip_export_supported()) {
    if (err) *err = "this device has no H.264 encoder";
    return nullptr;
  }
  VideoSpec s = spec;
  s.codec = VideoCodec::H264;
  auto w = std::make_unique<MacWriter>();
  if (!w->open(s, err)) return nullptr;
  return w;
}

}  // namespace blt2::host

#else  // any other Apple target (tvOS, watchOS: never built): not offered

namespace blt2::host {

bool video_export_supported() { return false; }
bool video_size_supported(VideoCodec, int, int) { return false; }   // [3.7 P-VIDEO2]

std::unique_ptr<VideoWriter> make_hevc_writer(const VideoSpec&, std::string* err) {
  if (err) *err = "video export needs an Apple Silicon Mac";
  return nullptr;
}

bool clip_export_supported() { return false; }

std::unique_ptr<VideoWriter> make_clip_writer(const VideoSpec&, std::string* err) {
  if (err) *err = "clips are not available on this device";
  return nullptr;
}

}  // namespace blt2::host

#endif
