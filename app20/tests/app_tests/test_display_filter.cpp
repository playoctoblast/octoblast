// app20/tests/app_tests/test_display_filter.cpp -- [v3-upscale] the "Görüntü filtresi" setting in the app: the settings
// keys, the request a choice makes, what the host's check / watchdog reports do (save only a passed filter, Standard
// after the watchdog), and the Switch's per-mode values (docs/V3_UPSCALE.md).
#include "app/app_api.h"
#include "ui/filter_shown.h"   // [3.6 B-DOKU-STANDART]
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class DfPlatform final : public PlatformServices {
 public:
  Os os_ = Os::MacOs;
  double t = 100.0;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct DfRig {
  test::Scratch dir;
  DfPlatform plat;
  std::unique_ptr<AppMachine> m;
  explicit DfRig(const std::string& name, Os os = Os::MacOs) : dir(name) {
    plat.os_ = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  DisplayFilterReport rep(DisplayFilterReport::Kind k, DisplayFilter f, float fps) {
    DisplayFilterReport r;
    r.kind = k;
    r.filter = f;
    r.fps = fps;
    return r;
  }
};

}  // namespace

TEST(display_filter_settings_keys) {
  Settings s;
  CHECK_EQ(s.display_filter, std::string("standard"));
  CHECK_EQ(s.display_filter_docked, std::string("standard"));
  std::string err;
  Settings a;
  CHECK(settings_from_json("{\"display_filter\":\"xbrz\",\"display_filter_docked\":\"crt\"}", a, &err));
  CHECK_EQ(a.display_filter, std::string("xbrz"));
  CHECK_EQ(a.display_filter_docked, std::string("crt"));
  Settings b;   // lenient: an unknown name reads as standard, the rest of the file is kept
  CHECK(settings_from_json("{\"display_filter\":\"super8x\",\"player_name\":\"Ayşe\"}", b, &err));
  CHECK_EQ(b.display_filter, std::string("standard"));
  CHECK_EQ(b.player_name, std::string("Ayşe"));
  Settings c;
  CHECK(settings_from_json(settings_to_json(a), c, &err));
  CHECK_EQ(c.display_filter, std::string("xbrz"));
  CHECK_EQ(c.display_filter_docked, std::string("crt"));
  DisplayFilter f = DisplayFilter::Standard;
  CHECK(display_filter_from_string("crt", &f) && f == DisplayFilter::Crt);
  CHECK(!display_filter_from_string("CRT", &f));
  CHECK_EQ(std::string(to_string(UiActionKind::SetDisplayFilter)), std::string("set_display_filter"));
}

TEST(display_filter_choice_is_checked_before_it_is_saved) {
  DfRig r("df-check");
  CHECK(r.m->display_filter() == DisplayFilter::Standard);
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Xbrz)));
  AppRequests q = r.m->take_requests();
  CHECK(q.display_filter.has_value() && q.display_filter->filter == DisplayFilter::Xbrz && q.display_filter->check);
  CHECK(r.m->display_filter() == DisplayFilter::Standard);   // nothing saved yet
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
  // the check fails: still Standard, a note says why
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckFailed, DisplayFilter::Xbrz, 47.8f));
  UiFrameInput in = r.m->snapshot();
  CHECK(in.display.chosen == DisplayFilter::Standard);
  CHECK(in.display.note_warn);
  CHECK(in.display.note.tr.find("59,5") != std::string::npos && in.display.note.tr.find("47,8") != std::string::npos);
  CHECK(in.display.note.en.find("47.8") != std::string::npos);
  // a second try passes: saved, a plain note
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Xbrz)));
  in = r.m->snapshot();
  CHECK(in.display.note.empty());   // a new choice clears the old note
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Xbrz, 60.0f));
  in = r.m->snapshot();
  CHECK(in.display.chosen == DisplayFilter::Xbrz);
  CHECK(!in.display.note_warn);
  CHECK_EQ(r.m->settings().display_filter, std::string("xbrz"));
  // [3.7 T-CILASON 9] PS4GPU2-10: a check in the menus measures how fast the device draws; no more than the game's 60 is shown
  CHECK_EQ(in.display.note.tr, std::string("xBRZ açık (ölçülen 60,0 FPS)."));
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Xbrz, 73.4f));
  CHECK_EQ(r.m->snapshot().display.note.tr, std::string("xBRZ açık (ölçülen 60,0 FPS)."));
  CHECK_EQ(r.m->snapshot().display.note.en, std::string("xBRZ is on (measured 60.0 FPS)."));
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Xbrz, 59.7f));
  CHECK_EQ(r.m->snapshot().display.note.en, std::string("xBRZ is on (measured 59.7 FPS)."));
  // Standard needs no check and is saved at once
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Standard)));
  q = r.m->take_requests();
  CHECK(q.display_filter.has_value() && q.display_filter->filter == DisplayFilter::Standard && !q.display_filter->check);
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
  // an out-of-range value is ignored
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, 99));
  CHECK(!r.m->take_requests().display_filter.has_value());
}

TEST(display_filter_watchdog_saves_standard_and_toasts) {
  DfRig r("df-watchdog");
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Crt)));
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Crt, 59.9f));
  CHECK_EQ(r.m->settings().display_filter, std::string("crt"));
  const size_t toasts = r.m->snapshot().toasts.size();
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::WatchdogOff, DisplayFilter::Crt, 51.0f));
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
  CHECK(in.display.chosen == DisplayFilter::Standard);
  CHECK(in.display.note_warn);
  CHECK(in.toasts.size() == toasts + 1 && in.toasts.back().kind == ToastKind::Warn);
  CHECK(in.toasts.back().text.tr.find("10 sn") != std::string::npos);
  // unavailable / not measured: nothing saved
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::Unavailable, DisplayFilter::Xbrz, 0));
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::NotMeasured, DisplayFilter::Xbrz, 0));
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
  CHECK(r.m->snapshot().display.note.tr.find("denenemedi") != std::string::npos);
}

// [CILA-MAC HQX-3] a filter whose shader does not build on this device: the setting must not keep naming it
TEST(display_filter_build_failed_resets_setting_and_toasts) {
  DfRig r("df-buildfailed");
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Hqx)));
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Hqx, 59.9f));   // the check passes: it drew Standart
  CHECK_EQ(r.m->settings().display_filter, std::string("hqx"));
  const size_t toasts = r.m->snapshot().toasts.size();
  DisplayFilterReport bf = r.rep(DisplayFilterReport::Kind::BuildFailed, DisplayFilter::Hqx, 0);
  bf.detail = "display filter program hqx_scale3: 0:1: error";
  r.m->on_display_filter(bf);
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
  CHECK(in.display.chosen == DisplayFilter::Standard);
  CHECK(in.display.note_warn);
  CHECK(in.display.note.tr.find("HQx açılmadı") != std::string::npos);
  CHECK(in.toasts.size() == toasts + 1 && in.toasts.back().kind == ToastKind::Warn);
  CHECK_EQ(std::string(to_string(DisplayFilterReport::Kind::BuildFailed)), std::string("build_failed"));
  // nothing else chosen: the same report with the saved filter already Standard stays Standard
  r.m->on_display_filter(bf);
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
}

TEST(display_filter_switch_keeps_one_value_per_mode) {
  DfRig r("df-switch", Os::Switch);
  r.m->set_display_docked(true);
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Xbrz)));
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Xbrz, 59.8f));
  CHECK_EQ(r.m->settings().display_filter_docked, std::string("xbrz"));
  CHECK_EQ(r.m->settings().display_filter, std::string("standard"));
  CHECK(r.m->snapshot().display.switch_docked);
  r.m->set_display_docked(false);   // handheld: its own value
  CHECK(r.m->display_filter() == DisplayFilter::Standard);
  CHECK(!r.m->snapshot().display.switch_docked);
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Crt)));
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Crt, 59.8f));
  CHECK_EQ(r.m->settings().display_filter, std::string("crt"));
  CHECK_EQ(r.m->settings().display_filter_docked, std::string("xbrz"));
  r.m->set_display_docked(true);
  CHECK(r.m->display_filter() == DisplayFilter::Xbrz);
  // the watchdog in docked mode resets only the docked value
  r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::WatchdogOff, DisplayFilter::Xbrz, 50.0f));
  CHECK_EQ(r.m->settings().display_filter_docked, std::string("standard"));
  CHECK_EQ(r.m->settings().display_filter, std::string("crt"));
}

// [AND-15] the same rules on Android (ruling 161: no platform difference): a passed check is saved and survives a restart
// (a new AppMachine on the same data folder, as the phone app after Android killed it); a watchdog trip saves Standart with
// the existing toast; the host's Unavailable (no OpenGL ES 3.0 context) saves nothing and shows the existing note.
TEST(display_filter_android_check_restart_watchdog) {
  test::Scratch dir("df-android");
  DfPlatform plat;
  plat.os_ = Os::Android;
  auto make = [&]() {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.os = Os::Android;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    return std::make_unique<AppMachine>(cfg, svc);
  };
  auto rep = [](DisplayFilterReport::Kind k, DisplayFilter f, float fps) {
    DisplayFilterReport r;
    r.kind = k;
    r.filter = f;
    r.fps = fps;
    return r;
  };
  {
    auto m = make();
    // no ES 3.0 context: nothing saved, the existing note
    m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Xbrz)));
    m->on_display_filter(rep(DisplayFilterReport::Kind::Unavailable, DisplayFilter::Xbrz, 0));
    UiFrameInput in = m->snapshot();
    CHECK(in.display.chosen == DisplayFilter::Standard);
    CHECK(in.display.note.tr.find("Görüntü filtreleri bu cihazda çalışmıyor") != std::string::npos);
    CHECK_EQ(m->settings().display_filter, std::string("standard"));
    // the check passes on a device that can: saved
    m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Hqx)));
    m->on_display_filter(rep(DisplayFilterReport::Kind::CheckPassed, DisplayFilter::Hqx, 59.8f));
    CHECK_EQ(m->settings().display_filter, std::string("hqx"));
  }
  {
    auto m = make();   // restart
    CHECK(m->display_filter() == DisplayFilter::Hqx);
    CHECK(m->snapshot().display.chosen == DisplayFilter::Hqx);
    const size_t toasts = m->snapshot().toasts.size();
    m->on_display_filter(rep(DisplayFilterReport::Kind::WatchdogOff, DisplayFilter::Hqx, 48.0f));
    UiFrameInput in = m->snapshot();
    CHECK(in.display.chosen == DisplayFilter::Standard);
    CHECK(in.toasts.size() == toasts + 1 && in.toasts.back().kind == ToastKind::Warn);
    CHECK(in.toasts.back().text.tr.find("59,5") != std::string::npos);
    CHECK_EQ(m->settings().display_filter, std::string("standard"));
  }
  {
    auto m = make();   // the watchdog's Standart survives the restart too
    CHECK(m->display_filter() == DisplayFilter::Standard);
  }
}

// [3.6 B-DOKU-STANDART] ruling 280: the Gelişmiş "Doku yumuşatma" row hides while a filter other than Standart is selected; the value is
// not touched by any filter change (the key stays, and switching back to Standart shows the saved value), and the screen reads the same
// filter the filter row shows (ui_filter_shown).
TEST(texture_smoothing_value_is_kept_while_the_filter_hides_its_row) {
  DfRig r("df-doku", Os::Switch);
  r.m->apply(make_action(UiActionKind::SetTextureSmoothing, {}, 1));
  CHECK(r.m->snapshot().settings.texture_smoothing);
  CHECK(ui_filter_shown(r.m->snapshot().display) == DisplayFilter::Standard);   // row shown
  for (DisplayFilter f : {DisplayFilter::Xbrz, DisplayFilter::Hqx, DisplayFilter::Crt}) {
    r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(f)));
    r.m->on_display_filter(r.rep(DisplayFilterReport::Kind::CheckPassed, f, 60.0f));
    UiFrameInput in = r.m->snapshot();
    CHECK(in.display.chosen == f);
    CHECK(ui_filter_shown(in.display) == f);   // row hidden
    CHECK(in.settings.texture_smoothing);       // value kept
  }
  r.m->apply(make_action(UiActionKind::SetDisplayFilter, {}, int(DisplayFilter::Standard)));
  UiFrameInput in = r.m->snapshot();
  CHECK(ui_filter_shown(in.display) == DisplayFilter::Standard);   // row back
  CHECK(in.settings.texture_smoothing);                            // with the saved value
  // the settings file keeps the key through the round trip
  Settings s2;
  std::string err;
  CHECK(settings_from_json(settings_to_json(r.m->settings()), s2, &err));
  CHECK(s2.texture_upscale > 1);
  // a check in progress shows the filter being tried (as the filter row does), a greyed saved choice shows as Standart
  UiDisplayFilter d;
  d.chosen = DisplayFilter::Standard;
  d.checking = true;
  d.checking_filter = DisplayFilter::Crt;
  CHECK(ui_filter_shown(d) == DisplayFilter::Crt);
  d.checking = false;
  d.chosen = DisplayFilter::Xbrz;
  d.unfit = uint8_t(1u << unsigned(DisplayFilter::Xbrz));
  CHECK(ui_filter_shown(d) == DisplayFilter::Standard);
}
