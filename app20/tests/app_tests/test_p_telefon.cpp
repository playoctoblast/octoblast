// app20/tests/app_tests/test_p_telefon.cpp -- [3.7 P-TELEFON] «Videoya çevir» on phones and tablets (ruling 419; docs/v37/P-TELEFON.md): where it
// is offered, the request (clips folder, a name the share providers take), the time / size the window counts with, the disk before the start
// (every platform), the background, the share sheet, the half file of a killed app. Offline.
#include <algorithm>

#include "app/app_api.h"
#include "app/replay/clip_window.h"
#include "app/replay/replay_io.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class TlPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os o = Os::IOS;
  std::vector<std::string> shared, folders;
  Os os() const override { return o; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string& f) override { folders.push_back(f); }
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  bool share_file(const std::string& path, const std::string&) override { return shared.push_back(path), true; }
  std::string display_path(const std::string& p) const override { return p; }
};

struct TlRig {
  test::Scratch dir;
  TlPlatform plat;
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  int64_t free_bytes = int64_t(500) * 1000000000;
  TlRig(const std::string& name, Os os) : dir(name) {
    plat.o = os;
    std::map<std::string, std::string> env;
    if (os == Os::MacOs) env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.base_dir = (dir.dir / "data").u8string();
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = true;
    cfg.video_export = true;
    cfg.free_space = [this](const std::string&) { return free_bytes; };
    boot();
  }
  void boot() {
    AppServices svc;
    svc.platform = &plat;
    m.reset();
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  fs::path data() const { return dir.dir / "data"; }
  // a finished recording of `ms` milliseconds (the file's own clock: its sets)
  std::string make_replay(const std::string& file, uint32_t sets = 40) {
    const fs::path d = data() / "replays";
    fs::create_directories(d);
    const std::string path = test::S(d / file);
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
    h.created_unix = 1792000000;
    h.local_slots = {1};
    h.players = {replay::ReplayPlayer{0, "Ali"}, replay::ReplayPlayer{1, "Veli"}};
    replay::RecorderSink s(path, h);
    s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
    session::ReplayBlob b1{"melonds_state", std::vector<uint8_t>(4096, 0x5A)};
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n", meta = "blt2-replay-meta 1\nconsumed 1\n";
    session::ReplayBlob b2{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())};
    session::ReplayBlob b3{"meta", std::vector<uint8_t>(meta.begin(), meta.end())};
    session::ReplaySeedPoint at;
    at.ds_epoch = 7, at.next_n = 1, at.frame = 100;
    s.seed(at, {b1, b2, b3});
    for (uint32_t n = 1; n <= sets; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7, st.n = n, st.frame = 100 + n, st.recv_bitmap = 3, st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7};
      s.set(st);
    }
    return s.finish(true) ? path : std::string();
  }
  std::optional<VideoExportRequest> start(const std::string& path, int value) {
    m->apply(nav_action(AppState::Replays));
    tick();
    m->apply(make_action(UiActionKind::ReplayExport, path, value));
    return m->take_requests().start_video_export;
  }
  void report(VideoExportReport::State s, double video_s = 0, double elapsed_s = 0, bool hidden = false, const std::string& path = "") {
    VideoExportReport r;
    r.state = s, r.video_s = video_s, r.elapsed_s = elapsed_s, r.hidden = hidden, r.path = path;
    m->on_video_export(r);
  }
  std::string toast() const {
    const UiFrameInput in = m->snapshot();
    return in.toasts.empty() ? "" : in.toasts.back().text.tr;
  }
};

const int kFramed = video_export_value(DisplayFilter::Xbrz, true);

}  // namespace

TEST(p_telefon_offered_on_phones_not_on_consoles) {
  for (Os os : {Os::IOS, Os::Android, Os::MacOs}) {
    TlRig r("tel-offer", os);
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    const UiFrameInput in = r.m->snapshot();
    CHECK(in.platform.can_export_video && in.replay.list.can_export);
    // the window tells the time on a phone only; every picture has a number there
    for (int v : in.replay.list.video_cost) CHECK((v > 0) == (os != Os::MacOs));
  }
  for (Os os : {Os::Switch, Os::Ps4}) {
    TlRig r("tel-console", os);
    CHECK(!r.m->snapshot().platform.can_export_video && !r.m->snapshot().replay.list.can_export);
  }
}

TEST(p_telefon_request_card_and_share) {
  for (Os os : {Os::IOS, Os::Android}) {
    TlRig r("tel-life", os);
    r.cfg.video_max_bytes = os == Os::Android ? 3400000000ull : 0;
    r.boot();
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    CHECK(!path.empty());
    auto v = r.start(path, kFramed);
    CHECK(v.has_value());
    if (!v) return;
    CHECK(v->phone && v->shelf && !v->clip.on && v->framed && !v->high && v->filter == DisplayFilter::Xbrz && v->max_bytes == r.cfg.video_max_bytes);
    const fs::path out = fs::u8path(v->out_path);
    CHECK_EQ(out.filename().u8string(), std::string("20261025-120000_oda-tum-mac.mp4"));
    CHECK_EQ(out.parent_path().filename().u8string(), std::string("clips"));   // the one folder the share providers serve
    CHECK(replay::clip::file_name_ok(out.filename().u8string()));
    UiFrameInput in = r.m->snapshot();
    CHECK(in.replay.list.export_job.state == UiExportState::Running && in.replay.list.export_job.phone && !in.replay.list.export_job.clip);
    // done: the share sheet opens once by itself, the card's «Paylaş» opens it again, «Tamam» closes the card
    test::write_file(out, "x");
    r.report(VideoExportReport::State::Done, 60, 120, false, v->out_path);
    CHECK_EQ(r.plat.shared.size(), size_t(1));
    CHECK(!r.plat.shared.empty() && r.plat.shared[0] == v->out_path && r.plat.folders.empty());
    in = r.m->snapshot();
    CHECK(in.replay.list.export_job.state == UiExportState::Done && in.replay.list.export_job.clip_share == 2 && !in.replay.list.export_job.clip_resume);
    r.m->apply(make_action(UiActionKind::ReplayClipShare));
    CHECK_EQ(r.plat.shared.size(), size_t(2));
    r.m->apply(make_action(UiActionKind::ReplayExportClose));
    CHECK(r.m->snapshot().replay.list.export_job.state == UiExportState::None);
    r.m->apply(make_action(UiActionKind::ReplayClipShare));
    CHECK_EQ(r.plat.shared.size(), size_t(2));
  }
}

TEST(p_telefon_cancel_and_background) {
  TlRig r("tel-hidden", Os::Android);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.start(path, kFramed).has_value());
  r.m->apply(make_action(UiActionKind::ReplayExportCancel));
  CHECK(r.m->take_requests().cancel_video_export);
  r.report(VideoExportReport::State::Cancelled);
  CHECK_EQ(r.toast(), std::string("Video iptal edildi."));
  CHECK(r.start(path, kFramed).has_value());
  r.report(VideoExportReport::State::Cancelled, 0, 0, true);
  CHECK_EQ(r.toast(), std::string("Uygulama arka plana geçtiği için video durdu. Yeniden yapabilirsin."));
  CHECK(r.m->snapshot().toasts.back().wrap);
  CHECK(r.m->snapshot().replay.list.export_job.state == UiExportState::None);
  CHECK(r.plat.shared.empty());
}

// too little space: nothing starts, the sentence says how much is missing. The desktop too (H-443 item 4), its request otherwise unchanged
TEST(p_telefon_disk_checked_before_the_start) {
  for (Os os : {Os::IOS, Os::Android, Os::MacOs}) {
    TlRig r("tel-disk", os);
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep", 60000);   // ~1000 s: 1.26 GB framed at Normal, 1.55 GB asked for
    r.free_bytes = 1200000000;
    CHECK(!r.start(path, kFramed).has_value());
    const std::string t = r.toast();
    CHECK(t.rfind("Yer yetmiyor: bu video için yaklaşık ", 0) == 0 && t.find(" MB daha boş yer gerekiyor.") != std::string::npos);
    CHECK(r.m->snapshot().toasts.back().wrap);
    CHECK(r.m->snapshot().replay.list.export_job.state == UiExportState::None);
    bool told = false;
    for (const auto& e : r.m->take_events()) told = told || (e.event == "replay_export_failed" && e.detail_json.find("no space") != std::string::npos);
    CHECK(told);
    CHECK(!r.start(path, kFramed | kVideoExportHigh).has_value());   // 3.1 GB
    CHECK(r.toast().find(" GB daha") != std::string::npos);
    r.free_bytes = 2000000000;
    auto v = r.start(path, kFramed);
    CHECK(v.has_value() && v->phone == (os != Os::MacOs) && v->shelf == v->phone);
    r.report(VideoExportReport::State::Cancelled);
    r.free_bytes = -1;   // a disk that does not answer is not refused
    CHECK(r.start(path, kFramed).has_value());
  }
}

TEST(p_telefon_speed_is_learnt) {
  TlRig r("tel-speed", Os::IOS);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  const auto cost = [&] { return r.m->snapshot().replay.list.video_cost; };
  const std::array<int, 4> first = cost();
  CHECK(first[2] > first[0] && first[3] > first[1]);   // Yüksek is slower
  const auto make = [&](int value, double video_s, double elapsed) {
    CHECK(r.start(path, value).has_value());
    r.report(VideoExportReport::State::Done, video_s, elapsed);
    r.m->apply(make_action(UiActionKind::ReplayExportClose));
  };
  make(kFramed, 10, 40);   // too short to say anything
  CHECK(cost() == first);
  make(kFramed, 600, 900);
  CHECK_EQ(cost()[video_cost_index(true, false)], 1500);
  make(kFramed | kVideoExportHigh, 100, 330);
  CHECK_EQ(cost()[video_cost_index(true, true)], 3300);
  CHECK_EQ(cost()[video_cost_index(false, false)], first[1]);
  r.boot();   // remembered
  r.m->apply(nav_action(AppState::Replays));
  CHECK_EQ(cost()[0], 1500);
  CHECK_EQ(cost()[2], 3300);
  TlRig d("tel-speed-mac", Os::MacOs);   // a desktop learns and writes nothing
  const std::string p2 = d.make_replay("20261025-120000_oda.blt2rep");
  CHECK(d.start(p2, kFramed).has_value());
  d.report(VideoExportReport::State::Done, 600, 60);
  CHECK(d.m->snapshot().replay.list.video_cost == (std::array<int, 4>{}));
}

TEST(p_telefon_what_a_killed_app_left) {
  for (Os os : {Os::IOS, Os::Android, Os::MacOs}) {
    TlRig r("tel-tidy", os);
    const fs::path clips = r.data() / "clips";
    fs::create_directories(clips);
    const char* const names[] = {"a_oda-tum-mac.part.mp4", "a_oda-tum-mac-2.part.mp4", "a_oda-tum-mac.mp4", "a_oda-tum-mac-3.mp4",
                                 "b_oda-ozet.part.mp4",    "oda-ozet-20261025-1200.mp4", "a_oda-secmeler.mp4", "x y.part.mp4"};
    for (const char* n : names) test::write_file(clips / n, "x");
    r.boot();
    for (size_t i = 0; i < 8; ++i) {
      const bool gone = os != Os::MacOs && (i < 2 || i == 4);   // [3.7 P-GALERI] every video's half file; a finished video is never deleted
      CHECK_EQ(fs::exists(clips / names[i]), !gone);
    }
  }
}

// a long match on a device whose writer ends at 4 GB: fewer bits per second, the same size in the window and in the file
TEST(p_telefon_long_matches_fit) {
  const VideoPicture high = video_picture(true, DisplayFilter::Xbrz, true, false, true);
  const uint64_t max = 3400000000ull;
  CHECK_EQ(video_fit(high, 600, max).bitrate, high.bitrate);
  CHECK_EQ(video_fit(high, 1800, 0).bitrate, high.bitrate);
  const VideoPicture p = video_fit(high, 1800, max);
  CHECK(p.bitrate < high.bitrate && p.bitrate > 14000000 && p.w == high.w && p.h == high.h);
  CHECK(video_file_mb(p, true, 1800) <= 3400.1 && video_file_mb(p, true, 1800) > 3390);
  CHECK_EQ(video_fit(high, 1e6, max).bitrate, 1500000);
}
