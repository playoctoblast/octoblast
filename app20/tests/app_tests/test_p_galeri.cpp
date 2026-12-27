// app20/tests/app_tests/test_p_galeri.cpp -- [3.7 P-GALERI] where a phone's finished videos go (ruling 435; docs/v37/P-GALERI.md): the order of the
// steps (app/video_shelf.h) with a fake gallery / photo library, the card and the messages, the file rules of host/desktop/video_out.h. Offline.
#include <fcntl.h>

#include "app/app_api.h"
#include "app/replay/replay_io.h"
#include "host/desktop/video_out.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

struct FakeShelf final : public VideoShelf {
  bool android = false;
  Access acc = Access::Granted;
  bool front = true, away = false, sheet = false, fail = false, slow = false;
  int asked = 0, tidied = 0, moved = 0, visits = 0;
  std::string tidy_dir;
  std::vector<std::string> library, saving;   // file names in the library; handed to save()
  Access access() override { return acc; }
  void ask() override { ++asked, acc = Access::Ask; }
  bool in_front() const override { return front; }
  bool hidden() const override { return away; }
  bool direct() const override { return android; }
  std::string space_dir() const override { return android ? "/gallery-disk" : ""; }
  void tidy(const std::string& clips) override { ++tidied, tidy_dir = clips; }
  void opened() override { ++visits; }
  int take_moved() override { return std::exchange(moved, 0); }
  bool sharing() const override { return sheet; }
  void save(const std::string& path) override {
    saving.push_back(path);
    if (!fail) library.push_back(fs::u8path(path).filename().u8string()), fs::remove(fs::u8path(path));
  }
  Save saved(std::string* err) override {
    if (slow) return Save::Running;
    if (fail) *err = "the disk is full";
    return fail ? Save::Failed : Save::Done;
  }
};

class GaPlatform final : public PlatformServices {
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

struct GaRig {
  test::Scratch dir;
  GaPlatform plat;
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  std::shared_ptr<FakeShelf> shelf = std::make_shared<FakeShelf>();
  int64_t free_bytes = int64_t(500) * 1000000000;
  GaRig(const std::string& name, Os os) : dir(name) {
    plat.o = os;
    std::map<std::string, std::string> env;
    if (os == Os::MacOs) env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    cfg.v3_setup = false;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.os = os;
    cfg.base_dir = (dir.dir / "data").u8string();
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = true;
    cfg.video_export = true;
    shelf->android = os == Os::Android;
    cfg.video_shelf = shelf;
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
  UiReplayExport card() const { return m->snapshot().replay.list.export_job; }
  std::string toast() const {
    const UiFrameInput in = m->snapshot();
    return in.toasts.empty() ? "" : in.toasts.back().text.tr;
  }
};

const int kFramed = video_export_value(DisplayFilter::Xbrz, true);

std::string place_event(AppMachine& m) {
  std::string out;
  for (const auto& e : m.take_events())
    if (e.event == "replay_video_place") out = e.detail_json;
  return out;
}

}  // namespace

// iPhone / iPad: share sheet first, then the question (the first finished video, not before), then the move; the card says where it is
TEST(p_galeri_ios_share_ask_save) {
  GaRig r("gal-ios", Os::IOS);
  FakeShelf& s = *r.shelf;
  s.acc = VideoShelf::Access::Ask;
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  auto v = r.start(path, kFramed);
  CHECK(v.has_value() && v->shelf && v->space_dir.empty() && s.asked == 0 && s.tidied == 1);
  if (!v) return;
  test::write_file(fs::u8path(v->out_path), "x");
  s.sheet = true;   // the sheet the app opens by itself
  r.report(VideoExportReport::State::Done, 60, 120, false, v->out_path);
  CHECK_EQ(r.plat.shared.size(), size_t(1));
  for (int i = 0; i < 5; ++i) r.tick();
  CHECK(s.asked == 0 && s.saving.empty() && fs::exists(fs::u8path(v->out_path)));   // the receiver may still read the file
  s.sheet = false;
  s.front = false;   // something over the app, or the app in the background: the question waits
  for (int i = 0; i < 5; ++i) r.tick();
  CHECK_EQ(s.asked, 0);
  s.front = true;
  for (int i = 0; i < 5; ++i) r.tick();
  CHECK(s.asked == 1 && s.saving.empty());
  s.acc = VideoShelf::Access::Granted;
  s.slow = true;
  s.away = true;   // answered, then the app was left: the move waits for the return
  r.tick();
  r.tick();
  CHECK(s.saving.empty());
  s.away = false;
  r.tick();
  r.tick();
  CHECK_EQ(s.saving.size(), size_t(1));
  CHECK_EQ(int(r.card().clip_share), 0);   // moving: nothing to share
  CHECK_EQ(r.card().place, std::string("Fotoğraflar'a kaydediliyor…"));
  s.slow = false;
  r.tick();
  CHECK(s.library == std::vector<std::string>{"20261025-120000_oda-tum-mac.mp4"});
  CHECK(!fs::exists(fs::u8path(v->out_path)));
  CHECK_EQ(r.card().place, std::string("Fotoğraflar'a kaydedildi."));
  CHECK_EQ(int(r.card().clip_share), 0);
  CHECK(place_event(*r.m).find("\"place\":\"photos\"") != std::string::npos);
  r.m->apply(make_action(UiActionKind::ReplayClipShare));
  CHECK_EQ(r.plat.shared.size(), size_t(1));
  // the second video: no question; the card is closed before the library answers: a toast says it
  r.m->apply(make_action(UiActionKind::ReplayExportClose));
  v = r.start(path, kFramed);
  CHECK(v.has_value());
  test::write_file(fs::u8path(v->out_path), "x");
  s.slow = true;
  r.report(VideoExportReport::State::Done, 60, 120, false, v->out_path);
  r.tick();
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayExportClose));
  s.slow = false;
  r.tick();
  CHECK_EQ(r.toast(), std::string("Fotoğraflar'a kaydedildi."));
  CHECK(s.asked == 1 && s.library.size() == 2);
}

TEST(p_galeri_ios_refused_or_failed_stays_in_files) {
  for (bool refused : {true, false}) {
    GaRig r("gal-ios-no", Os::IOS);
    FakeShelf& s = *r.shelf;
    s.acc = refused ? VideoShelf::Access::Ask : VideoShelf::Access::Granted;
    s.fail = true;
    auto v = r.start(r.make_replay("20261025-120000_oda.blt2rep"), kFramed);
    CHECK(v.has_value());
    if (!v) return;
    test::write_file(fs::u8path(v->out_path), "x");
    r.report(VideoExportReport::State::Done, 60, 120, false, v->out_path);
    r.tick();
    if (refused) s.acc = VideoShelf::Access::Refused;
    for (int i = 0; i < 4; ++i) r.tick();
    CHECK(fs::exists(fs::u8path(v->out_path)) && s.library.empty() && s.saving.size() == (refused ? 0u : 1u));
    CHECK_EQ(r.card().place, std::string("Dosyalar uygulamasında: ") + kAppTitle + " › clips");
    CHECK_EQ(int(r.card().clip_share), 2);   // it can still be shared, any number of times
    r.m->apply(make_action(UiActionKind::ReplayClipShare));
    CHECK_EQ(r.plat.shared.size(), size_t(2));
    for (int i = 0; i < 4; ++i) r.tick();
    CHECK(s.asked == (refused ? 1 : 0) && fs::exists(fs::u8path(v->out_path)));
    CHECK(place_event(*r.m).find("\"place\":\"files\"") != std::string::npos);
    r.boot();   // the next start keeps it
    CHECK(fs::exists(fs::u8path(v->out_path)));
  }
}

// a cancel, a failure and a stop in the background give the library nothing and ask nothing
TEST(p_galeri_nothing_finished_nothing_saved) {
  for (Os os : {Os::IOS, Os::Android}) {
    GaRig r("gal-none", os);
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    for (int k = 0; k < 3; ++k) {
      CHECK(r.start(path, kFramed).has_value());
      r.report(k == 1 ? VideoExportReport::State::Failed : VideoExportReport::State::Cancelled, 0, 0, k == 2);
      for (int i = 0; i < 4; ++i) r.tick();
      CHECK(r.card().place.empty() && r.card().refused.empty());
      r.m->apply(make_action(UiActionKind::ReplayExportClose));
    }
    CHECK(r.shelf->saving.empty() && r.shelf->asked == 0 && r.plat.shared.empty());
  }
}

// Android 10+: straight into the gallery; the share sheet gets the gallery's address, again and again; the disk is the gallery's
TEST(p_galeri_android_gallery) {
  GaRig r("gal-and", Os::Android);
  std::vector<std::string> asked;
  r.cfg.free_space = [&asked](const std::string& d) { return asked.push_back(d), int64_t(500) * 1000000000; };
  r.boot();
  auto v = r.start(r.make_replay("20261025-120000_oda.blt2rep"), kFramed);
  CHECK(v.has_value() && v->shelf && v->space_dir == "/gallery-disk" && asked == std::vector<std::string>{"/gallery-disk"} && r.shelf->asked == 0);
  if (!v) return;
  VideoExportReport d;
  d.state = VideoExportReport::State::Done;
  d.path = v->out_path;
  d.uri = "content://media/external_primary/video/media/42";
  r.m->on_video_export(d);
  CHECK(r.plat.shared == std::vector<std::string>{d.uri});
  for (int i = 0; i < 3; ++i) r.tick();
  CHECK_EQ(r.card().place, std::string("Galeriye kaydedildi."));
  CHECK(r.card().clip_share == 2 && r.shelf->saving.empty());
  r.m->apply(make_action(UiActionKind::ReplayClipShare));
  CHECK_EQ(r.plat.shared.size(), size_t(2));
}

// Android 8 / 9: the question comes before the job; allowed = the job starts, refused = no video, the card says why; the next one asks again
TEST(p_galeri_android_old_permission) {
  GaRig r("gal-old", Os::Android);
  FakeShelf& s = *r.shelf;
  s.acc = VideoShelf::Access::Refused;   // from an earlier question
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(!r.start(path, kFramed).has_value() && s.asked == 1);
  CHECK(r.card().state == UiExportState::Running);
  r.tick();
  CHECK(!r.m->take_requests().start_video_export);
  s.acc = VideoShelf::Access::Refused;
  r.tick();
  CHECK(!r.m->take_requests().start_video_export && r.card().state == UiExportState::Failed);
  CHECK(r.card().refused.rfind("Galeriye kaydetme izni verilmedi", 0) == 0);
  r.m->apply(make_action(UiActionKind::ReplayExportClose));
  // allowed
  CHECK(!r.start(path, kFramed).has_value() && s.asked == 2);
  s.acc = VideoShelf::Access::Granted;
  r.tick();
  auto v = r.m->take_requests().start_video_export;
  CHECK(v.has_value() && v->shelf);
  r.report(VideoExportReport::State::Cancelled);
  // İptal while the question is up: nothing starts, also not when the answer comes
  s.acc = VideoShelf::Access::Refused;
  CHECK(!r.start(path, kFramed).has_value() && s.asked == 3);
  r.m->apply(make_action(UiActionKind::ReplayExportCancel));
  CHECK(!r.m->take_requests().cancel_video_export);
  r.tick();
  CHECK(r.card().state == UiExportState::None && r.toast() == "Video iptal edildi.");
  s.acc = VideoShelf::Access::Granted;
  r.tick();
  CHECK(!r.m->take_requests().start_video_export);
}

// the app's start: the shelf gets the hidden folder once; what it moved is said once; the app itself deletes no finished video
TEST(p_galeri_older_videos_move_once) {
  GaRig r("gal-old-videos", Os::Android);
  const fs::path f = r.data() / "clips" / "a_oda-tum-mac.mp4";
  fs::create_directories(f.parent_path());
  test::write_file(f, "x");
  r.shelf->tidied = 0;
  r.boot();
  CHECK(r.shelf->tidied == 1 && fs::u8path(r.shelf->tidy_dir) == f.parent_path() && fs::exists(f));
  r.shelf->moved = 3;
  r.tick();
  CHECK_EQ(r.toast(), std::string("Eski videoların galeriye taşındı."));
  const size_t n = r.m->snapshot().toasts.size();
  r.tick();
  CHECK_EQ(r.m->snapshot().toasts.size(), n);
}

// [P-GALERI2] GAL-3: the app ended between the end of a video and its move
TEST(p_galeri_ios_left_over_moves_at_a_later_start) {
  using Access = VideoShelf::Access;
  for (Access then : {Access::Granted, Access::Refused, Access::Ask}) {
    GaRig r("gal-left", Os::IOS);
    FakeShelf& s = *r.shelf;
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    const fs::path clips = r.data() / "clips";
    auto v = r.start(path, kFramed);
    CHECK(v.has_value());
    if (!v) return;
    test::write_file(fs::u8path(v->out_path), "video");
    s.sheet = true;   // ended under the share sheet
    r.report(VideoExportReport::State::Done, 60, 120, false, v->out_path);
    for (int i = 0; i < 3; ++i) r.tick();
    test::write_file(clips / "benim.mp4", "mine");                             // the player's own
    test::write_file(clips / "20261025-120000_oda-tum-mac-2.mp4", "video");   // a copy the player made
    s.sheet = false, s.acc = then;
    r.boot();
    CHECK(s.asked == 0);
    for (int i = 0; i < 5; ++i) r.tick();
    const bool gone = then == Access::Granted;
    CHECK_EQ(fs::exists(fs::u8path(v->out_path)), !gone);
    CHECK(s.library == (gone ? std::vector<std::string>{"20261025-120000_oda-tum-mac.mp4"} : std::vector<std::string>{}));
    CHECK_EQ(r.toast(), std::string(gone ? "Fotoğraflar'a kaydedildi." : ""));
    CHECK(s.asked == 0 && fs::exists(clips / "benim.mp4") && fs::exists(clips / "20261025-120000_oda-tum-mac-2.mp4"));
    // allowed later: refused at a start = Files is its place; not asked yet = it still waits
    s.acc = Access::Granted;
    r.boot();
    for (int i = 0; i < 5; ++i) r.tick();
    CHECK_EQ(fs::exists(fs::u8path(v->out_path)), then == Access::Refused);
    CHECK_EQ(s.library.size(), size_t(then == Access::Refused ? 0 : 1));
    r.boot();
    for (int i = 0; i < 5; ++i) r.tick();
    CHECK(s.library.size() <= 1 && s.asked == 0 && fs::exists(clips / "benim.mp4"));
  }
}

TEST(p_galeri_ios_left_over_not_touched) {
  // k: 0 renamed by the player, 1 another file under the name, 2 refused while the app ran and allowed later, 3 ended before the app heard of
  // the end (the file has its name already), 4 cancelled and then a file of the player under the name, 5 only half written
  for (int k = 0; k < 6; ++k) {
    GaRig r("gal-left-no", Os::IOS);
    FakeShelf& s = *r.shelf;
    auto v = r.start(r.make_replay("20261025-120000_oda.blt2rep"), kFramed);
    CHECK(v.has_value());
    if (!v) return;
    const fs::path f = fs::u8path(v->out_path);
    fs::path stays = f;
    s.acc = k == 2 ? VideoShelf::Access::Refused : VideoShelf::Access::Granted;
    s.sheet = k < 2;
    if (k == 4) r.report(VideoExportReport::State::Cancelled);
    if (k < 5) test::write_file(f, "video");
    else test::write_file(fs::u8path(host::video_part_path(v->out_path)), "vid");
    if (k < 3) r.report(VideoExportReport::State::Done, 60, 120, false, v->out_path);
    for (int i = 0; i < 3; ++i) r.tick();
    if (k == 0) fs::rename(f, stays = f.parent_path() / "yeni-ad.mp4");
    if (k == 1) test::write_file(f, "something longer");
    s.sheet = false, s.acc = VideoShelf::Access::Granted;
    r.boot();
    for (int i = 0; i < 5; ++i) r.tick();
    CHECK_EQ(s.library.size(), size_t(k == 3 ? 1 : 0));
    CHECK_EQ(fs::exists(stays), k != 3 && k != 5);
    CHECK_EQ(s.asked, 0);
  }
}

// [P-GALERI2] REV-GAL-2: the shelf hears that Tekrarlar was opened, once per visit
TEST(p_galeri_replays_opened) {
  GaRig r("gal-open", Os::Android);
  r.tick();
  CHECK_EQ(r.shelf->visits, 0);
  r.m->apply(nav_action(AppState::Replays));
  for (int i = 0; i < 4; ++i) r.tick();
  CHECK_EQ(r.shelf->visits, 1);
  r.m->apply(nav_action(AppState::Home));
  r.tick();
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  CHECK_EQ(r.shelf->visits, 2);
}

TEST(p_galeri_desktop_unchanged) {
  GaRig r("gal-mac", Os::MacOs);
  r.cfg.video_shelf.reset();   // main_desktop.cpp gives a desktop none
  r.boot();
  auto v = r.start(r.make_replay("20261025-120000_oda.blt2rep"), kFramed);
  CHECK(v.has_value() && !v->shelf && v->space_dir.empty());
  r.report(VideoExportReport::State::Done, 60, 30, false, v->out_path);
  CHECK(r.card().place.empty() && r.card().clip_share == 0 && r.plat.shared.empty());
}

#if !defined(_WIN32)
// host/desktop/video_out.h: a desktop's file, an iPhone's half file, a gallery entry
TEST(p_galeri_video_out) {
  test::Scratch dir("gal-out");
  const std::string out = test::S(dir.dir / "a.mp4");
  std::string err;
  {
    host::VideoSpec q;
    host::VideoOut o(out, false, nullptr);
    CHECK(o.open(&q, &err) && q.path == out && q.fd == -1);
    test::write_file(fs::u8path(q.path), "x");
    CHECK(o.commit(&err) && o.path() == out && o.uri().empty());
  }
  CHECK(fs::exists(fs::u8path(out)));
  fs::remove(fs::u8path(out));
  {
    host::VideoSpec q;
    host::VideoOut o(out, true, nullptr);
    CHECK(o.open(&q, &err) && fs::u8path(q.path).filename() == "a.part.mp4");
    CHECK(!o.commit(&err) && err.find("could not be renamed") != std::string::npos);   // the writer left no file
    test::write_file(fs::u8path(q.path), "x");
    CHECK(o.commit(&err) && fs::exists(fs::u8path(out)) && !fs::exists(fs::u8path(q.path)));
  }
  struct Store final : public host::GalleryStore {
    int live = 0, shown = 0;
    bool refuse = false, full = false;
    bool create(const std::string& name, Entry* e, std::string* er) override {
      if (full) return *er = "no room", false;
      e->fd = ::open("/dev/null", O_RDWR);
      e->id = "content://media/7", e->name = name;
      return ++live > 0;
    }
    bool publish(Entry* e, std::string* er) override {
      if (refuse) return *er = "refused", false;
      e->name = "a (1).mp4";
      return --live, ++shown > 0;
    }
    void discard(const std::string&) override { --live; }
  } g;
  {
    host::VideoSpec q;
    host::VideoOut o(out, true, &g);
    CHECK(o.open(&q, &err) && q.fd >= 0 && g.live == 1);
    CHECK(o.commit(&err) && o.uri() == "content://media/7" && fs::u8path(o.path()).filename() == "a (1).mp4");
  }
  CHECK(g.live == 0 && g.shown == 1);
  for (bool refuse : {false, true}) {   // never committed; the gallery refuses to show it
    g.refuse = refuse;
    host::VideoSpec q;
    host::VideoOut o(out, true, &g);
    CHECK(o.open(&q, &err));
    if (refuse) CHECK(!o.commit(&err) && err == "refused");
  }
  CHECK(g.live == 0 && g.shown == 1);
  g.full = true;
  host::VideoSpec q;
  host::VideoOut o(out, true, &g);
  CHECK(!o.open(&q, &err) && err == "no room");
}
#endif
