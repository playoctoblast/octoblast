// app20/tests/video_export/clip_win_tests.cpp -- [3.7 P-CILA] the replay player's clip on Windows (docs/v37/P-CILA.md): the twin of
// video_export_tests.mm's clip part for host/windows/clip_writer_mf.cpp (Media Foundation's sink writer, H.264 + AAC in an .mp4).
//   clip_win_tests               run the stub session's replay through VideoExportJob (clip mode) + the real Media Foundation writer and
//                                check the .mp4 with Media Foundation's source reader (streams, codec, size, duration, frame count)
//   clip_win_tests --supported   print clip_supported=0|1 (BLT2_CLIP_EXPORT=off must print 0)
//   clip_win_tests --probe FILE  print what the source reader sees in any .mp4
// Skips (exit 0, "SKIP") where the PC has no H.264 / AAC encoder (Windows "N" editions). Windows only; not an identity input.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>

#include <SDL.h>   // blt2_host_desktop links SDL2main on Windows: SDL.h turns main() into SDL_main (as host_tests.cpp does)

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app/replay/clip_window.h"
#include "app/replay/replay_io.h"
#include "host/desktop/video_export.h"
#include "host/desktop/video_writer.h"

namespace fs = std::filesystem;
using namespace blt2;

namespace {

int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

struct Probe {
  bool ok = false;
  double container_s = 0, video_s = 0, audio_s = 0;
  long frames = 0, audio_samples = 0;
  int w = 0, h = 0;
  int video_streams = 0, audio_streams = 0;
  std::string vcodec, acodec;
};

std::wstring widen(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n > 0 ? n : 0), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
  return w;
}

template <class T>
void release(T*& p) {
  if (p != nullptr) {
    p->Release();
    p = nullptr;
  }
}

// read every sample of one stream (compressed: no decoder needed); count and end time (start of the last sample + its duration)
void read_stream(IMFSourceReader* rd, DWORD index, long* count, double* end_s) {
  rd->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
  rd->SetStreamSelection(index, TRUE);
  PROPVARIANT pos;
  PropVariantInit(&pos);
  pos.vt = VT_I8;
  pos.hVal.QuadPart = 0;
  rd->SetCurrentPosition(GUID_NULL, pos);
  PropVariantClear(&pos);
  LONGLONG end = 0;
  for (int guard = 0; guard < 200000; ++guard) {
    DWORD actual = 0, flags = 0;
    LONGLONG ts = 0;
    IMFSample* s = nullptr;
    const HRESULT hr = rd->ReadSample(index, 0, &actual, &flags, &ts, &s);
    if (FAILED(hr)) break;
    if (s != nullptr) {
      ++*count;
      LONGLONG d = 0;
      s->GetSampleDuration(&d);
      if (ts + d > end) end = ts + d;
      release(s);
    }
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
  }
  *end_s = double(end) / 1e7;
}

std::string subtype_name(const GUID& g) {
  if (g == MFVideoFormat_H264) return "avc1";
  if (g == MFVideoFormat_HEVC) return "hvc1";
  if (g == MFAudioFormat_AAC) return "aac ";
  if (g == MFAudioFormat_PCM) return "lpcm";
  return "other";
}

Probe probe(const std::string& path) {
  Probe p;
  IMFSourceReader* rd = nullptr;
  if (FAILED(MFCreateSourceReaderFromURL(widen(path).c_str(), nullptr, &rd))) return p;
  PROPVARIANT v;
  PropVariantInit(&v);
  if (SUCCEEDED(rd->GetPresentationAttribute(DWORD(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &v)) && v.vt == VT_UI8)
    p.container_s = double(v.uhVal.QuadPart) / 1e7;
  PropVariantClear(&v);
  DWORD vidx = DWORD(-1), aidx = DWORD(-1);
  for (DWORD i = 0; i < 16; ++i) {
    IMFMediaType* t = nullptr;
    const HRESULT hr = rd->GetNativeMediaType(i, 0, &t);
    if (hr == MF_E_INVALIDSTREAMNUMBER) break;
    if (FAILED(hr)) continue;
    GUID major{}, sub{};
    t->GetGUID(MF_MT_MAJOR_TYPE, &major);
    t->GetGUID(MF_MT_SUBTYPE, &sub);
    if (major == MFMediaType_Video) {
      ++p.video_streams;
      if (vidx == DWORD(-1)) vidx = i;
      p.vcodec = subtype_name(sub);
      UINT32 w = 0, h = 0;
      MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
      p.w = int(w);
      p.h = int(h);
    } else if (major == MFMediaType_Audio) {
      ++p.audio_streams;
      if (aidx == DWORD(-1)) aidx = i;
      p.acodec = subtype_name(sub);
    }
    release(t);
  }
  if (vidx != DWORD(-1)) read_stream(rd, vidx, &p.frames, &p.video_s);
  if (aidx != DWORD(-1)) read_stream(rd, aidx, &p.audio_samples, &p.audio_s);
  release(rd);
  p.ok = p.video_streams > 0;
  return p;
}

void print(const Probe& p) {
  std::printf("probe ok=%d video_streams=%d audio_streams=%d vcodec=%s acodec=%s size=%dx%d frames=%ld video_s=%.3f audio_s=%.3f "
              "audio_samples=%ld container_s=%.3f\n",
              p.ok ? 1 : 0, p.video_streams, p.audio_streams, p.vcodec.c_str(), p.acodec.c_str(), p.w, p.h, p.frames, p.video_s,
              p.audio_s, p.audio_samples, p.container_s);
}

// video_export_tests.mm make_replay: a stub-session replay of `sets` sets (60 sets/s) with one seed point at the start
std::string make_replay(const fs::path& dir, uint32_t sets, const char* name) {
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
  for (uint32_t n = 1; n <= sets; ++n) {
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

// the same four cases as video_export_tests.mm clip_tests: the full window around (7, 1000) of a 1500-set file (897 frames, 15 s,
// 512x768), a window cut by the file's end, a cancel (no file stays) and a window past the end (fails, no file)
void clip_tests() {
  if (!host::clip_export_supported()) {
    std::printf("SKIP clip: no H.264 / AAC encoder here\n");
    return;
  }
  const fs::path dir = fs::temp_directory_path() / ("blt2_clip_win_tests_" + std::to_string(static_cast<unsigned long>(GetCurrentProcessId())));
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
    while (!job.finished() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(180))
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
    CHECK(p.ok && p.video_streams == 1 && p.audio_streams == 1);
    CHECK(p.vcodec == "avc1");
    CHECK(p.acodec == "aac ");
    CHECK(p.w == 512 && p.h == 768);
    CHECK(p.frames == long(rp.frames));
    CHECK(std::abs(p.video_s - 15.0) < 0.2);
    CHECK(std::abs(p.audio_s - p.video_s) < 0.25);
    CHECK(size > 10000 && size < 8500000);   // 15 s at the 4 Mbit/s of P-VIDEO2 (was 1): this encoder fills its rate, 7.8 MB; Apple's stays under 6
  }
  {   // near the end: the file ends inside the window (the clip is shorter, still a file)
    app::VideoExportReport rp;
    const std::string out = (dir / "klip_end.mp4").string();
    run(1400, out, false, &rp);
    CHECK(rp.state == app::VideoExportReport::State::Done);
    const Probe p = probe(out);
    print(p);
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

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "--supported") == 0) {
    std::printf("clip_supported=%d\n", host::clip_export_supported() ? 1 : 0);
    return 0;
  }
  // the probe's own Media Foundation (the writer starts and stops its own on the job's thread)
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  const bool mf = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
  int rc = 0;
  if (argc >= 3 && std::strcmp(argv[1], "--probe") == 0) {
    const Probe p = probe(argv[2]);
    print(p);
    rc = p.ok ? 0 : 1;
  } else {
    clip_tests();
    if (g_fail) {
      std::printf("FAILED %d\n", g_fail);
      rc = 1;
    } else {
      std::printf("OK clip_win_tests\n");
    }
  }
  if (mf) MFShutdown();
  if (com) CoUninitialize();
  return rc;
}
