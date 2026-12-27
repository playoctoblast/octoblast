// app20/host/windows/clip_writer_mf.cpp -- [3.7 P-KLIP] the replay player's short clip on Windows (docs/v37/P-KLIP.md): Media
// Foundation's sink writer (mfreadwrite) with the system's H.264 and AAC encoders into an .mp4. host::make_clip_writer /
// clip_export_supported for the Windows build (video_writer.h); macOS has video_writer_macos.mm, Android android_clip_writer.cpp.
// Windows 8+ ships both encoders (the "N" editions without the Media Feature Pack do not: the button is then not drawn).
// The sink writer picks the hardware H.264 encoder when the GPU has one (MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS), else Microsoft's
// software one. Input: NV12 (converted here from the stacked BGRA picture, BT.709 limited range, and the file says so, as the Mac's does) and 16-bit stereo PCM at 48 kHz
// (resampled from the game's 32,728 Hz: host/desktop/pcm_resample.h; the AAC encoder takes 44.1 / 48 kHz only).
// Everything runs on the export job's thread; COM and MF are started there and stopped with the writer.
// (The build needs MinGW's mfplat / mfreadwrite / mfuuid / ole32: app20/CMakeLists.txt, the WIN32 branch.)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00   // MFTEnumEx, the sink writer's hardware transforms (Windows 8+; the app targets Windows 10/11)
#endif
#include <windows.h>
#include <codecapi.h>   // eAVEncH264VProfile_High
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <knownfolders.h>
#include <shlobj.h>   // SHGetKnownFolderPath

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "host/desktop/pcm_resample.h"
#include "host/desktop/video_writer.h"
#include "host/desktop/yuv709.h"

namespace blt2::host {
namespace {

constexpr UINT32 kAudioHz = 48000;
constexpr UINT32 kFpsNum = 33513982, kFpsDen = 560190;   // the DS's 59.8261 Hz exactly (6 x 355 x 263 cycles a frame)
constexpr double kDsFrameHz = 59.8261;

template <class T>
void release(T*& p) {
  if (p != nullptr) {
    p->Release();
    p = nullptr;
  }
}

std::wstring widen(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n > 0 ? n : 0), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
  return w;
}

std::string hr_text(const char* what, HRESULT hr) {
  char b[96];
  std::snprintf(b, sizeof b, "%s (0x%08lx)", what, (unsigned long)hr);
  return b;
}

// [3.7 Y-WINDOWS] the colours of the picture, on the encoder's output and input type: BT.709 as in the Mac's files (video_writer_macos.mm). The
// writer converted with BT.601 and named no matrix; a player takes BT.709 for an unnamed HD picture, so reds and greens were off.
HRESULT set_colour(IMFMediaType* t) {
  HRESULT hr = t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
  if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
  if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
  if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
  return hr;
}

// COM + Media Foundation for the calling thread, undone in reverse
class MfScope {
 public:
  MfScope() {
    const HRESULT c = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    com_ = SUCCEEDED(c);   // S_FALSE (already initialised on this thread) also needs its CoUninitialize
    mf_ = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
  }
  ~MfScope() {
    if (mf_) MFShutdown();
    if (com_) CoUninitialize();
  }
  bool ok() const { return mf_; }

 private:
  bool com_ = false, mf_ = false;
};

class MfClipWriter final : public VideoWriter {
 public:
  ~MfClipWriter() override {
    if (!done_) abort();
    release(sink_);
  }

  // [3.7 Y-WINDOWS] High profile first (as the Mac's files; without a word the encoder writes Constrained Baseline, which looks worse at the same
  // bit rate), whatever the encoder does by itself when it refuses that
  bool open(const VideoSpec& spec, std::string* err) {
    scope_ = std::make_unique<MfScope>();
    if (!scope_->ok()) return fail_open(err, "Media Foundation did not start");
    if (open_as(spec, eAVEncH264VProfile_High, err)) return true;
    std::fprintf(stderr, "[clip] again without the High profile\n");
    err_.clear();
    done_ = false;
    return open_as(spec, 0, err);
  }

  bool open_as(const VideoSpec& spec, UINT32 profile, std::string* err) {
    path_ = spec.path;
    scale_ = spec.scale < 1 ? 1 : spec.scale;
    composer_ = spec.composer;   // [3.7 P-ANLAR] the display filter / the frame
    w_ = UINT32(composer_ ? composer_->width() : kExportW * scale_);
    h_ = UINT32(composer_ ? composer_->height() : kExportH * scale_);
    resampler_ = std::make_unique<PcmResampler>(spec.audio_hz, int(kAudioHz));
    DeleteFileW(widen(path_).c_str());

    IMFAttributes* attr = nullptr;
    HRESULT hr = MFCreateAttributes(&attr, 1);   // the container comes from the .mp4 extension
    if (SUCCEEDED(hr)) hr = attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    if (SUCCEEDED(hr)) hr = MFCreateSinkWriterFromURL(widen(path_).c_str(), nullptr, attr, &sink_);
    release(attr);
    if (FAILED(hr)) return fail_open(err, hr_text("cannot create the file", hr));

    // video: H.264 out, NV12 in
    IMFMediaType* out = nullptr;
    IMFMediaType* in = nullptr;
    hr = MFCreateMediaType(&out);
    if (SUCCEEDED(hr)) hr = out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AVG_BITRATE, UINT32(spec.bitrate > 0 ? spec.bitrate : 1000000));
    if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(out, MF_MT_FRAME_SIZE, w_, h_);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(out, MF_MT_FRAME_RATE, kFpsNum, kFpsDen);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(out, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr)) hr = set_colour(out);
    if (SUCCEEDED(hr) && profile != 0) hr = out->SetUINT32(MF_MT_MPEG2_PROFILE, profile);
    if (SUCCEEDED(hr)) hr = sink_->AddStream(out, &vstream_);
    release(out);
    if (FAILED(hr)) return fail_open(err, hr_text("no H.264 encoder", hr));
    hr = MFCreateMediaType(&in);
    if (SUCCEEDED(hr)) hr = in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(in, MF_MT_FRAME_SIZE, w_, h_);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(in, MF_MT_FRAME_RATE, kFpsNum, kFpsDen);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(in, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_DEFAULT_STRIDE, w_);
    if (SUCCEEDED(hr)) hr = set_colour(in);
    if (SUCCEEDED(hr)) {   // no B pictures: with them the file's picture starts one frame after its sound (seen with the High profile)
      const GUID b_pictures = {STATIC_CODECAPI_AVEncMPVDefaultBPictureCount};
      IMFAttributes* enc = nullptr;
      if (profile != 0 && SUCCEEDED(MFCreateAttributes(&enc, 1))) enc->SetUINT32(b_pictures, 0);
      hr = sink_->SetInputMediaType(vstream_, in, enc);
      if (FAILED(hr) && enc != nullptr) hr = sink_->SetInputMediaType(vstream_, in, nullptr);   // an encoder that does not know the setting
      release(enc);
    }
    release(in);
    if (FAILED(hr)) return fail_open(err, hr_text("the H.264 encoder takes no NV12 input", hr));

    // audio: AAC-LC out (MF wants the byte rate: 12000 = 96 kbps), 16-bit PCM 48 kHz stereo in
    hr = MFCreateMediaType(&out);
    if (SUCCEEDED(hr)) hr = out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioHz);
    if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, aac_byte_rate(spec.audio_bitrate));
    if (SUCCEEDED(hr)) hr = sink_->AddStream(out, &astream_);
    release(out);
    if (FAILED(hr)) return fail_open(err, hr_text("no AAC encoder", hr));
    hr = MFCreateMediaType(&in);
    if (SUCCEEDED(hr)) hr = in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioHz);
    if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kAudioHz * 4);
    if (SUCCEEDED(hr)) hr = sink_->SetInputMediaType(astream_, in, nullptr);
    release(in);
    if (FAILED(hr)) return fail_open(err, hr_text("the AAC encoder refuses 48 kHz stereo", hr));

    hr = sink_->BeginWriting();
    if (FAILED(hr)) return fail_open(err, hr_text("the encoders did not start", hr));
    bgra_.resize(size_t(w_) * h_ * 4);
    std::fprintf(stderr, "[clip] Media Foundation writer ready: %ux%u\n", w_, h_);
    return true;
  }

  bool add_video(const uint32_t* stacked, std::shared_ptr<const void> meta) override {
    if (!err_.empty() || done_) return false;
    if (composer_) composer_->compose(stacked, meta.get(), bgra_.data(), size_t(w_) * 4);
    else scale_stacked(stacked, scale_, bgra_.data(), size_t(w_) * 4);
    const DWORD n = DWORD(size_t(w_) * h_ * 3 / 2);
    IMFMediaBuffer* buf = nullptr;
    HRESULT hr = MFCreateMemoryBuffer(n, &buf);
    BYTE* p = nullptr;
    if (SUCCEEDED(hr)) hr = buf->Lock(&p, nullptr, nullptr);
    if (SUCCEEDED(hr)) {
      to_nv12(p);
      buf->Unlock();
      hr = buf->SetCurrentLength(n);
    }
    const LONGLONG t0 = LONGLONG(double(vframes_) * 1e7 / kDsFrameHz);
    const LONGLONG t1 = LONGLONG(double(vframes_ + 1) * 1e7 / kDsFrameHz);
    if (SUCCEEDED(hr)) hr = write(vstream_, buf, t0, t1 - t0);
    release(buf);
    if (FAILED(hr)) return fail(hr_text("the H.264 encoder refused a frame", hr));
    ++vframes_;
    return true;
  }

  bool add_audio(const int16_t* stereo, uint32_t frames) override {
    if (!err_.empty() || done_) return false;
    pcm_.clear();
    resampler_->push(stereo, frames, &pcm_);
    if (pcm_.empty()) return true;
    const uint32_t pairs = uint32_t(pcm_.size() / 2);
    const DWORD n = DWORD(pairs * 4);
    IMFMediaBuffer* buf = nullptr;
    HRESULT hr = MFCreateMemoryBuffer(n, &buf);
    BYTE* p = nullptr;
    if (SUCCEEDED(hr)) hr = buf->Lock(&p, nullptr, nullptr);
    if (SUCCEEDED(hr)) {
      std::memcpy(p, pcm_.data(), n);
      buf->Unlock();
      hr = buf->SetCurrentLength(n);
    }
    const LONGLONG t0 = LONGLONG(double(aframes_) * 1e7 / double(kAudioHz));
    const LONGLONG t1 = LONGLONG(double(aframes_ + pairs) * 1e7 / double(kAudioHz));
    if (SUCCEEDED(hr)) hr = write(astream_, buf, t0, t1 - t0);
    release(buf);
    if (FAILED(hr)) return fail(hr_text("the AAC encoder refused audio", hr));
    aframes_ += pairs;
    return true;
  }

  bool finish(std::string* err) override {
    if (done_) return err_.empty();
    done_ = true;
    if (err_.empty()) {
      const HRESULT hr = sink_->Finalize();
      if (FAILED(hr)) fail(hr_text("the file was not completed", hr));
    }
    release(sink_);
    if (!err_.empty()) {
      DeleteFileW(widen(path_).c_str());
      if (err) *err = err_;
      return false;
    }
    std::fprintf(stderr, "[clip] written: %llu frames, %llu audio pairs\n", (unsigned long long)vframes_, (unsigned long long)aframes_);
    return true;
  }

  void abort() override {
    if (done_) return;
    done_ = true;
    release(sink_);   // without Finalize: the half file is removed
    DeleteFileW(widen(path_).c_str());
  }

  std::string error() const override { return err_; }

 private:
  static UINT32 aac_byte_rate(int bps) {   // the MF AAC encoder's four rates
    const UINT32 b = UINT32(bps > 0 ? bps : 96000) / 8;
    return b <= 12000 ? 12000 : b <= 16000 ? 16000 : b <= 20000 ? 20000 : 24000;
  }
  HRESULT write(DWORD stream, IMFMediaBuffer* buf, LONGLONG t, LONGLONG d) {
    IMFSample* s = nullptr;
    HRESULT hr = MFCreateSample(&s);
    if (SUCCEEDED(hr)) hr = s->AddBuffer(buf);
    if (SUCCEEDED(hr)) hr = s->SetSampleTime(t);
    if (SUCCEEDED(hr)) hr = s->SetSampleDuration(d);
    if (SUCCEEDED(hr)) hr = sink_->WriteSample(stream, s);
    release(s);
    return hr;
  }
  void to_nv12(BYTE* dst) const { bgra_to_yuv709(bgra_.data(), int(w_), int(h_), dst, int(w_), int(h_), true); }   // [3.7 P-RENK] yuv709.h
  bool fail(const std::string& m) {
    if (err_.empty()) err_ = m;
    std::fprintf(stderr, "[clip] %s\n", m.c_str());
    return false;
  }
  bool fail_open(std::string* err, const std::string& what) {
    fail(what);
    if (err) *err = err_;
    done_ = true;
    release(sink_);
    if (!path_.empty()) DeleteFileW(widen(path_).c_str());
    return false;
  }

  std::unique_ptr<MfScope> scope_;   // first in, last out (the members below release before it)
  IMFSinkWriter* sink_ = nullptr;
  DWORD vstream_ = 0, astream_ = 0;
  std::string path_, err_;
  int scale_ = 2;
  std::shared_ptr<FrameComposer> composer_;
  UINT32 w_ = 0, h_ = 0;
  bool done_ = false;
  uint64_t vframes_ = 0, aframes_ = 0;
  std::vector<uint8_t> bgra_;
  std::vector<int16_t> pcm_;
  std::unique_ptr<PcmResampler> resampler_;
};

// an H.264 and an AAC encoder are registered (Windows "N" editions without the Media Feature Pack have neither)
bool probe() {
  if (clip_export_forced_off()) return false;
  MfScope scope;
  if (!scope.ok()) return false;
  auto count = [](const GUID& cat, const GUID& major, const GUID& sub) {
    MFT_REGISTER_TYPE_INFO info{major, sub};
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    if (FAILED(MFTEnumEx(cat, MFT_ENUM_FLAG_ALL, nullptr, &info, &acts, &n))) return 0u;
    for (UINT32 i = 0; i < n; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
    return n;
  };
  const UINT32 v = count(MFT_CATEGORY_VIDEO_ENCODER, MFMediaType_Video, MFVideoFormat_H264);
  const UINT32 a = count(MFT_CATEGORY_AUDIO_ENCODER, MFMediaType_Audio, MFAudioFormat_AAC);
  std::fprintf(stderr, "[clip] encoders: %u H.264, %u AAC\n", v, a);
  return v > 0 && a > 0;
}

}  // namespace

bool clip_export_supported() {
  static const bool ok = probe();
  return ok && !clip_export_forced_off();
}

// [3.7 P-VIDEO2] asked with the writer itself (the sink writer, its encoder and BeginWriting) on a file in the temp folder that goes away
bool video_size_supported(VideoCodec codec, int w, int h) {
  if (codec != VideoCodec::H264 || !clip_export_supported()) return false;
  struct Size final : FrameComposer {
    int w = 0, h = 0;
    int width() const override { return w; }
    int height() const override { return h; }
    void compose(const uint32_t*, const void*, uint8_t*, size_t) override {}
  };
  wchar_t dir[MAX_PATH + 1] = {};
  const DWORD n = GetTempPathW(MAX_PATH, dir);
  if (n == 0 || n > MAX_PATH) return true;   // nowhere to ask: the job finds out
  char path[MAX_PATH * 4] = {};
  if (WideCharToMultiByte(CP_UTF8, 0, dir, -1, path, int(sizeof path), nullptr, nullptr) == 0) return true;
  auto size = std::make_shared<Size>();
  size->w = w, size->h = h;
  VideoSpec spec;
  spec.path = std::string(path) + "octoblast-video-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(h) + ".mp4";
  spec.composer = size;
  spec.bitrate = 25000000;
  spec.audio_bitrate = 96000;
  std::string why;
  MfClipWriter writer;
  if (!writer.open(spec, &why)) return false;
  writer.abort();
  return true;
}

// [3.7 Y-WINDOWS] the Videos folder Explorer shows (the player may have moved it to another drive or into OneDrive), as every Windows program
// finds it; %USERPROFILE%/Videos when Windows does not say
std::string windows_videos_dir() {
  std::wstring dir;
  PWSTR w = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, KF_FLAG_DEFAULT, nullptr, &w)) && w != nullptr) dir = w;
  CoTaskMemFree(w);
  if (dir.empty()) {
    const wchar_t* h = _wgetenv(L"USERPROFILE");
    if (h == nullptr || *h == L'\0') return std::string();
    dir = std::wstring(h) + L"\\Videos";
  }
  const int n = WideCharToMultiByte(CP_UTF8, 0, dir.data(), int(dir.size()), nullptr, 0, nullptr, nullptr);
  std::string out(size_t(n > 0 ? n : 0), '\0');
  if (n > 0) WideCharToMultiByte(CP_UTF8, 0, dir.data(), int(dir.size()), &out[0], n, nullptr, nullptr);
  return out;
}

std::unique_ptr<VideoWriter> make_clip_writer(const VideoSpec& spec, std::string* err) {
  if (!clip_export_supported()) {
    if (err) *err = "this PC has no H.264 / AAC encoder (Media Feature Pack)";
    return nullptr;
  }
  auto w = std::make_unique<MfClipWriter>();
  if (!w->open(spec, err)) return nullptr;
  return w;
}

}  // namespace blt2::host
