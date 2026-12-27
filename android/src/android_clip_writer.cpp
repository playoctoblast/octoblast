// android/src/android_clip_writer.cpp -- [3.7 P-KLIP] the replay player's short clip on Android (docs/v37/P-KLIP.md): the phone's own
// encoders through the NDK's MediaCodec (H.264 "video/avc", AAC "audio/mp4a-latm") and MediaMuxer (MPEG-4), libmediandk, API 21+
// (the app's minSdk is 26). host::make_clip_writer / clip_export_supported for the Android build (video_writer.h); the other
// platforms have theirs (macOS video_writer_macos.mm, Windows clip_writer_mf.cpp, the rest video_writer_none.cpp).
//
// Everything runs on the export job's thread (host/desktop/video_export.cpp), synchronously: a frame is converted (the stacked
// 256x384 picture, nearest x2, BGRA -> YUV 4:2:0, BT.709 limited range as in the Mac's and Windows' files: host/desktop/yuv709.h),
// queued, and both encoders' outputs are drained after every call. The muxer starts once both
// tracks have their format; what the encoders give before that is kept in memory (a few frames).
// The game audio (32,728 Hz) is resampled to 48 kHz (host/desktop/pcm_resample.h): AAC encoders take only the standard rates.
// MediaCodec's createEncoderByType picks the device's preferred encoder for the type (the vendor's hardware one where there is one).
// Input colour: COLOR_FormatYUV420SemiPlanar (21) first, COLOR_FormatYUV420Planar (19) when the encoder refuses it.
#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "host/desktop/pcm_resample.h"
#include "host/desktop/video_writer.h"
#include "host/desktop/yuv709.h"

namespace blt2::host {
namespace {

constexpr const char* kTag = "octoblast";
constexpr const char* kVideoMime = "video/avc";
constexpr const char* kAudioMime = "audio/mp4a-latm";
constexpr int kAudioHz = 48000;
constexpr double kDsFrameHz = 59.8261;
constexpr int kColorSemiPlanar = 21;   // MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar (NV12)
constexpr int kColorPlanar = 19;       // COLOR_FormatYUV420Planar (I420)
constexpr int64_t kDequeueUs = 10000;
constexpr int kWaitMs = 10000;         // the encoder may stall this long before a call gives up
// [3.7 P-TELEFON] the system's MP4 writer keeps 32-bit offsets: past 4 GiB it would stop or give a broken file without a word. The app plans a
// whole match for 3.4 GB (AppConfig::video_max_bytes); a much longer one than planned ends cleanly here
constexpr uint64_t kMaxFile = 4200000000ull;
constexpr uint32_t kFlagCodecConfig = 2, kFlagEos = 4;   // MediaCodec.BUFFER_FLAG_*

// [3.7 P-RENK] H-477: the file names the matrix of yuv709.h. The keys by their names (MediaFormat.KEY_COLOR_*, API 24; the app runs from 26):
// the NDK's AMEDIAFORMAT_KEY_COLOR_* symbols came with API 28. Somebody who does not know a key passes over it.
void set_colour(AMediaFormat* f) {
  AMediaFormat_setInt32(f, "color-standard", 1);   // MediaFormat.COLOR_STANDARD_BT709
  AMediaFormat_setInt32(f, "color-range", 2);      // COLOR_RANGE_LIMITED
  AMediaFormat_setInt32(f, "color-transfer", 3);   // COLOR_TRANSFER_SDR_VIDEO
}

bool configure_video(AMediaCodec* c, int w, int h, int color, int bitrate, bool named) {
  AMediaFormat* f = AMediaFormat_new();
  AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, kVideoMime);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, w);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, h);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, color);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_BIT_RATE, bitrate);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_FRAME_RATE, 60);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
  if (named) set_colour(f);
  const media_status_t st = AMediaCodec_configure(c, f, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
  AMediaFormat_delete(f);
  return st == AMEDIA_OK;
}

// how the encoder may be asked, in this order; the last two only for one that refuses a format with colour keys (the muxer still names them)
struct Ask { int color; bool named; };
constexpr Ask kAsks[] = {{kColorSemiPlanar, true}, {kColorPlanar, true}, {kColorSemiPlanar, false}, {kColorPlanar, false}};

class AndroidClipWriter final : public VideoWriter {
  struct Pending {   // an encoded sample before the muxer started
    bool video = false;
    std::vector<uint8_t> data;
    AMediaCodecBufferInfo info{};
  };

 public:
  ~AndroidClipWriter() override {
    if (!done_) abort();
    release();
  }

  bool open(const VideoSpec& spec, std::string* err) {
    path_ = spec.path;
    scale_ = spec.scale < 1 ? 1 : spec.scale;
    composer_ = spec.composer;   // [3.7 P-ANLAR] the display filter / the frame
    w_ = composer_ ? composer_->width() : kExportW * scale_;
    h_ = composer_ ? composer_->height() : kExportH * scale_;
    in_hz_ = spec.audio_hz;
    resampler_ = std::make_unique<PcmResampler>(in_hz_, kAudioHz);
    if (spec.fd >= 0) {   // [3.7 P-GALERI] an entry of the gallery: whoever opened it removes it after a failure
      path_.clear();
      fd_ = ::dup(spec.fd);
    } else {
      ::unlink(path_.c_str());
      fd_ = ::open(path_.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
    }
    if (fd_ < 0) return fail_open(err, "cannot create the file");
    muxer_ = AMediaMuxer_new(fd_, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
    if (muxer_ == nullptr) return fail_open(err, "no muxer");

    venc_ = AMediaCodec_createEncoderByType(kVideoMime);
    if (venc_ == nullptr) return fail_open(err, "no H.264 encoder");
    bool configured = false;
    bool named = true;
    for (const Ask& a : kAsks) {
      if (configure_video(venc_, w_, h_, a.color, spec.bitrate > 0 ? spec.bitrate : 1000000, a.named)) {
        color_ = a.color;
        named = a.named;
        configured = true;
        break;
      }
      // a refused configure leaves the codec in an error state on some devices: a fresh one for the next try
      AMediaCodec_delete(venc_);
      venc_ = AMediaCodec_createEncoderByType(kVideoMime);
      if (venc_ == nullptr) return fail_open(err, "no H.264 encoder");
    }
    if (!configured) return fail_open(err, "the H.264 encoder takes no YUV 4:2:0 input");
    input_layout();
    if (AMediaCodec_start(venc_) != AMEDIA_OK) return fail_open(err, "the H.264 encoder did not start");
    vstarted_ = true;

    aenc_ = AMediaCodec_createEncoderByType(kAudioMime);
    if (aenc_ == nullptr) return fail_open(err, "no AAC encoder");
    AMediaFormat* af = AMediaFormat_new();
    AMediaFormat_setString(af, AMEDIAFORMAT_KEY_MIME, kAudioMime);
    AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_SAMPLE_RATE, kAudioHz);
    AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
    AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_BIT_RATE, spec.audio_bitrate > 0 ? spec.audio_bitrate : 96000);
    AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_AAC_PROFILE, 2);   // MediaCodecInfo.CodecProfileLevel.AACObjectLC
    AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, 16384);
    const media_status_t ast = AMediaCodec_configure(aenc_, af, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
    AMediaFormat_delete(af);
    if (ast != AMEDIA_OK) return fail_open(err, "the AAC encoder refuses 48 kHz stereo");
    if (AMediaCodec_start(aenc_) != AMEDIA_OK) return fail_open(err, "the AAC encoder did not start");
    astarted_ = true;
    rgba_.resize(size_t(w_) * size_t(h_) * 4);
    yuv_.assign(size_t(stride_) * size_t(slice_) * 3 / 2, 0);
    __android_log_print(ANDROID_LOG_INFO, kTag, "[clip] encoders ready: %dx%d, colour %d, rows %d x %d, BT.709 %s", w_, h_, color_, stride_, slice_,
                        named ? "named" : "not taken by the encoder");
    return true;
  }

  bool add_video(const uint32_t* stacked, std::shared_ptr<const void> meta) override {
    if (!err_.empty() || done_) return false;
    if (composer_) composer_->compose(stacked, meta.get(), rgba_.data(), size_t(w_) * 4);
    else scale_stacked(stacked, scale_, rgba_.data(), size_t(w_) * 4);
    to_yuv();
    const int64_t pts = int64_t(double(vframes_) * 1e6 / kDsFrameHz);
    if (!queue_input(venc_, yuv_.data(), yuv_.size(), pts, 0)) return false;
    ++vframes_;
    return drain(false);
  }

  bool add_audio(const int16_t* stereo, uint32_t frames) override {
    if (!err_.empty() || done_) return false;
    resampler_->push(stereo, frames, &pcm_);
    if (!feed_audio(false)) return false;
    return drain(false);
  }

  bool finish(std::string* err) override {
    if (done_) return err_.empty();
    if (err_.empty()) {
      feed_audio(true);   // the rest of the samples, then the end of both streams
      if (err_.empty()) queue_input(aenc_, nullptr, 0, apts(), kFlagEos);
      if (err_.empty()) queue_input(venc_, nullptr, 0, int64_t(double(vframes_) * 1e6 / kDsFrameHz), kFlagEos);
      if (err_.empty()) drain(true);
    }
    done_ = true;
    if (err_.empty() && muxing_) {
      if (AMediaMuxer_stop(muxer_) != AMEDIA_OK) err_ = "the file was not completed";
      muxing_ = false;
    } else if (err_.empty()) {
      err_ = "the encoders gave no format";
    }
    release();
    if (!err_.empty()) {
      ::unlink(path_.c_str());
      if (err) *err = err_;
      return false;
    }
    __android_log_print(ANDROID_LOG_INFO, kTag, "[clip] written: %llu frames, %llu audio pairs", (unsigned long long)vframes_,
                        (unsigned long long)aframes_);
    return true;
  }

  void abort() override {
    if (done_) return;
    done_ = true;
    release();
    ::unlink(path_.c_str());
  }

  std::string error() const override { return err_; }

 private:
  bool fail(const std::string& m) {
    if (err_.empty()) err_ = m;
    __android_log_print(ANDROID_LOG_ERROR, kTag, "[clip] %s", m.c_str());
    return false;
  }
  bool fail_open(std::string* err, const char* what) {
    fail(what);
    if (err) *err = err_;
    done_ = true;
    release();
    ::unlink(path_.c_str());
    return false;
  }
  void release() {
    if (venc_ != nullptr) {
      if (vstarted_) AMediaCodec_stop(venc_);
      AMediaCodec_delete(venc_);
      venc_ = nullptr;
    }
    if (aenc_ != nullptr) {
      if (astarted_) AMediaCodec_stop(aenc_);
      AMediaCodec_delete(aenc_);
      aenc_ = nullptr;
    }
    vstarted_ = astarted_ = false;
    if (muxer_ != nullptr) {
      if (muxing_) AMediaMuxer_stop(muxer_);
      AMediaMuxer_delete(muxer_);
      muxer_ = nullptr;
      muxing_ = false;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }
  // [3.7 P-ANLAR] 1920x1080 is not a multiple of 16: an encoder may want its input rows longer or its luma plane taller (1088). It says so
  // in its input format (AMediaCodec_getInputFormat, API 28; looked up, the app runs from API 26): tight planes when it says nothing.
  void input_layout() {
    stride_ = w_;
    slice_ = h_;
    using Fn = AMediaFormat* (*)(AMediaCodec*);
    const Fn fn = reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, "AMediaCodec_getInputFormat"));
    AMediaFormat* f = fn != nullptr ? fn(venc_) : nullptr;
    if (f == nullptr) return;
    int32_t a = 0, b = 0;
    if (AMediaFormat_getInt32(f, "stride", &a) && a >= w_ && a <= w_ * 2) stride_ = a;
    if (AMediaFormat_getInt32(f, "slice-height", &b) && b >= h_ && b <= h_ * 2) slice_ = b;
    AMediaFormat_delete(f);
  }
  int64_t apts() const { return int64_t(double(aframes_) * 1e6 / double(kAudioHz)); }

  void to_yuv() { bgra_to_yuv709(rgba_.data(), w_, h_, yuv_.data(), stride_, slice_, color_ == kColorSemiPlanar); }   // [3.7 P-RENK] yuv709.h

  // one input buffer: waits (draining the outputs meanwhile, so a full encoder frees its buffers) up to kWaitMs
  bool queue_input(AMediaCodec* c, const uint8_t* data, size_t n, int64_t pts, uint32_t flags) {
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
      const ssize_t ix = AMediaCodec_dequeueInputBuffer(c, kDequeueUs);
      if (ix >= 0) {
        size_t cap = 0;
        uint8_t* buf = AMediaCodec_getInputBuffer(c, size_t(ix), &cap);
        if (buf == nullptr || cap < n) return fail("an encoder input buffer is too small");
        if (n > 0) std::memcpy(buf, data, n);
        if (AMediaCodec_queueInputBuffer(c, size_t(ix), 0, n, uint64_t(pts), flags) != AMEDIA_OK) return fail("an encoder refused its input");
        return true;
      }
      if (!drain(false)) return false;
      if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(kWaitMs)) return fail("an encoder stopped taking input");
    }
  }

  // the resampled PCM in input-buffer-sized pieces (`all`: also the last partial piece)
  bool feed_audio(bool all) {
    constexpr size_t kChunk = 1024;   // stereo pairs per input buffer (4 KB)
    size_t off = 0;
    while (pcm_.size() - off >= kChunk * 2 || (all && pcm_.size() > off)) {
      const size_t pairs = std::min(kChunk, (pcm_.size() - off) / 2);
      if (pairs == 0) break;
      if (!queue_input(aenc_, reinterpret_cast<const uint8_t*>(pcm_.data() + off), pairs * 4, apts(), 0)) return false;
      aframes_ += pairs;
      off += pairs * 2;
    }
    pcm_.erase(pcm_.begin(), pcm_.begin() + std::ptrdiff_t(off));
    return true;
  }

  // both encoders' outputs to the muxer (kept until it started); `to_end`: until both said end-of-stream
  bool drain(bool to_end) {
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
      bool any = false;
      if (!veos_ && !drain_one(venc_, true, &any)) return false;
      if (!aeos_ && !drain_one(aenc_, false, &any)) return false;
      if (!to_end) {
        if (!any) return true;
        continue;
      }
      if (veos_ && aeos_) return true;
      if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(kWaitMs)) return fail("the encoders did not finish in time");
    }
  }
  bool drain_one(AMediaCodec* c, bool video, bool* any) {
    AMediaCodecBufferInfo info{};
    const ssize_t ix = AMediaCodec_dequeueOutputBuffer(c, &info, 0);
    if (ix == AMEDIACODEC_INFO_TRY_AGAIN_LATER || ix == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
      if (ix == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) *any = true;
      return true;
    }
    *any = true;
    if (ix == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
      AMediaFormat* f = AMediaCodec_getOutputFormat(c);
      if (video) set_colour(f);   // [3.7 P-RENK] the .mp4's own colour note ("colr"), also when the encoder left it out of its format
      const ssize_t t = AMediaMuxer_addTrack(muxer_, f);
      AMediaFormat_delete(f);
      if (t < 0) return fail("the muxer refused a track");
      (video ? vtrack_ : atrack_) = t;
      if (vtrack_ >= 0 && atrack_ >= 0 && !muxing_) {
        if (AMediaMuxer_start(muxer_) != AMEDIA_OK) return fail("the muxer did not start");
        muxing_ = true;
        for (const Pending& p : pending_) {
          AMediaCodecBufferInfo pi = p.info;
          pi.offset = 0;
          if (AMediaMuxer_writeSampleData(muxer_, size_t(p.video ? vtrack_ : atrack_), p.data.data(), &pi) != AMEDIA_OK)
            return fail("the muxer refused a sample");
        }
        pending_.clear();
      }
      return true;
    }
    if (ix < 0) return fail("an encoder failed");
    size_t cap = 0;
    uint8_t* buf = AMediaCodec_getOutputBuffer(c, size_t(ix), &cap);
    const bool eos = (info.flags & kFlagEos) != 0;
    if (buf != nullptr && info.size > 0 && (info.flags & kFlagCodecConfig) == 0) {
      written_ += uint64_t(info.size);
      if (written_ > kMaxFile) {   // [3.7 P-TELEFON]
        AMediaCodec_releaseOutputBuffer(c, size_t(ix), false);
        return fail("the video would pass 4 GB");
      }
      if (muxing_) {
        if (AMediaMuxer_writeSampleData(muxer_, size_t(video ? vtrack_ : atrack_), buf + info.offset, &info) != AMEDIA_OK) {
          AMediaCodec_releaseOutputBuffer(c, size_t(ix), false);
          return fail("the muxer refused a sample");
        }
      } else {
        Pending p;
        p.video = video;
        p.data.assign(buf + info.offset, buf + info.offset + info.size);
        p.info = info;
        pending_.push_back(std::move(p));
      }
    }
    AMediaCodec_releaseOutputBuffer(c, size_t(ix), false);
    if (eos) (video ? veos_ : aeos_) = true;
    return true;
  }

  std::string path_, err_;
  std::shared_ptr<FrameComposer> composer_;
  int scale_ = 2, w_ = 0, h_ = 0, stride_ = 0, slice_ = 0, in_hz_ = 32728, color_ = kColorSemiPlanar;
  int fd_ = -1;
  AMediaMuxer* muxer_ = nullptr;
  AMediaCodec* venc_ = nullptr;
  AMediaCodec* aenc_ = nullptr;
  bool vstarted_ = false, astarted_ = false, muxing_ = false, veos_ = false, aeos_ = false, done_ = false;
  ssize_t vtrack_ = -1, atrack_ = -1;
  uint64_t vframes_ = 0, aframes_ = 0;
  uint64_t written_ = 0;   // [3.7 P-TELEFON] encoded bytes
  std::vector<uint8_t> rgba_, yuv_;
  std::vector<int16_t> pcm_;
  std::unique_ptr<PcmResampler> resampler_;
  std::deque<Pending> pending_;
};

bool probe() {
  if (clip_export_forced_off()) return false;
  AMediaCodec* v = AMediaCodec_createEncoderByType(kVideoMime);
  AMediaCodec* a = AMediaCodec_createEncoderByType(kAudioMime);
  const bool ok = v != nullptr && a != nullptr;
  if (v != nullptr) AMediaCodec_delete(v);
  if (a != nullptr) AMediaCodec_delete(a);
  __android_log_print(ANDROID_LOG_INFO, kTag, "[clip] encoders: %s", ok ? "H.264 + AAC" : "missing");
  return ok;
}

}  // namespace

bool clip_export_supported() {
  static const bool ok = probe();
  return ok && !clip_export_forced_off();
}

// [3.7 P-VIDEO2] the NDK has no list of a codec's capabilities: an encoder is configured and started at that size, as the writer does
bool video_size_supported(VideoCodec codec, int w, int h) {
  if (codec != VideoCodec::H264 || !clip_export_supported()) return false;
  bool ok = false;
  for (const Ask& a : kAsks) {
    AMediaCodec* c = AMediaCodec_createEncoderByType(kVideoMime);
    if (c == nullptr) break;
    ok = configure_video(c, w, h, a.color, 25000000, a.named) && AMediaCodec_start(c) == AMEDIA_OK;
    if (ok) AMediaCodec_stop(c);
    AMediaCodec_delete(c);
    if (ok) break;
  }
  __android_log_print(ANDROID_LOG_INFO, kTag, "[clip] the encoder %s %dx%d", ok ? "takes" : "refuses", w, h);
  return ok;
}

std::unique_ptr<VideoWriter> make_clip_writer(const VideoSpec& spec, std::string* err) {
  if (!clip_export_supported()) {
    if (err) *err = "this phone has no H.264 / AAC encoder";
    return nullptr;
  }
  auto w = std::make_unique<AndroidClipWriter>();
  if (!w->open(spec, err)) return nullptr;
  return w;
}

}  // namespace blt2::host
