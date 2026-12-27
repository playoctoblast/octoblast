// app20/tests/app_tests/test_v3_voice2.cpp -- [v3-voice2] the app side of PLAN 8.1 rulings 72, 75, 76, 77
// (docs/V3_VOICE2.md): the new settings keys (defaults, round trip, clamps to 0..200, old files), the UiVoice fields
// fill_voice writes, the toggle key's conflict check and its rebinding (VoiceBeginBind 2 + the next key), the
// VoiceToggleOpenMic action (RV-E3: "Hep açık" for this run only, never saved, a toast, nothing when voice is off; Ayarlar'
// SetVoiceAlwaysOn saves and ends it; a new start begins from the saved choice), the mic gain / cleaning actions, and the
// party mapping of the voice marks (voice_slot_of).
#include <string>

#include "app/app_api.h"
#include "app/voice_app.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class V2Platform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override { return 10.0; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct V2Rig {
  test::Scratch dir;
  V2Platform plat;
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  V2Rig(const std::string& name, bool voice) : dir(name) {
    cfg.v3_setup = false;
    cfg.os = Os::Linux;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.voice_available = voice;
    cfg.env = test::env_of({{"BLT2_CONFIG_DIR", (dir.dir / "data").u8string()}});
    start();
  }
  // a new app start on the same data folder (the old machine goes first, as at a real exit)
  void start() {
    m.reset();
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  Settings stored() const {
    Settings s;
    std::string err;
    load_settings((dir.dir / "data" / "launcher_settings.json").u8string(), s, &err);
    return s;
  }
};

}  // namespace

TEST(v3_voice2_settings_defaults_round_trip_and_clamps) {
  Settings s;
  CHECK_EQ(s.voice_mic_gain, 100);
  CHECK(s.voice_echo_cancel && s.voice_noise_suppress && s.voice_agc);
  CHECK_EQ(s.voice_toggle_key, std::string("M"));
  CHECK_EQ(s.voice_volume, 100);
  s.voice_mic_gain = 180;
  s.voice_volume = 175;
  s.voice_echo_cancel = false;
  s.voice_noise_suppress = false;
  s.voice_agc = false;
  s.voice_toggle_key = "N";
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK_EQ(back.voice_mic_gain, 180);
  CHECK_EQ(back.voice_volume, 175);   // above 100 now survives the round trip (ruling 76)
  CHECK(!back.voice_echo_cancel && !back.voice_noise_suppress && !back.voice_agc);
  CHECK_EQ(back.voice_toggle_key, std::string("N"));
  // clamps and lenience (a bad value keeps the default, never drops the file)
  CHECK(settings_from_json("{\"voice_mic_gain\": 450, \"voice_volume\": 999}", back, &err));
  CHECK_EQ(back.voice_mic_gain, 200);
  CHECK_EQ(back.voice_volume, 200);
  CHECK(settings_from_json("{\"voice_mic_gain\": -4, \"voice_echo_cancel\": \"yes\", \"voice_toggle_key\": \"\"}", back, &err));
  CHECK_EQ(back.voice_mic_gain, 0);
  CHECK(back.voice_echo_cancel);
  CHECK_EQ(back.voice_toggle_key, std::string("M"));
  // a v3-voice file (no new keys): the defaults (AEC, NS, AGC on; 100 %; M)
  CHECK(settings_from_json("{\"voice_enabled\": true, \"voice_volume\": 80}", back, &err));
  CHECK(back.voice_echo_cancel && back.voice_noise_suppress && back.voice_agc);
  CHECK_EQ(back.voice_mic_gain, 100);
  CHECK_EQ(back.voice_volume, 80);
  s.voice_mic_gain = 900;
  CHECK(settings_to_json(s).find("\"voice_mic_gain\": 200") != std::string::npos);
}

TEST(v3_voice2_fill_voice_and_toggle_key_conflict) {
  Settings s;
  UiVoice v;
  fill_voice(s, true, true, 0, UiListening{}, v);
  CHECK_EQ(v.mic_gain, 100);
  CHECK(v.echo_cancel && v.noise_suppress && v.agc);
  CHECK_EQ(v.toggle_key, std::string("M"));
  CHECK_EQ(v.toggle_key_label, std::string("M"));
  CHECK(!v.toggle_key_conflict);   // M: no DS key, no host key, not the push-to-talk key
  CHECK(!v.binding_toggle);
  s.voice_volume = 160;
  fill_voice(s, true, true, 0, UiListening{}, v);
  CHECK_EQ(v.volume, 160);
  s.voice_toggle_key = "V";   // the push-to-talk key
  CHECK(voice_toggle_key_conflict(s));
  s.voice_toggle_key = "Z";   // P1's A
  CHECK(voice_toggle_key_conflict(s));
  s.voice_toggle_key = "Tab";   // the host's menu key
  CHECK(voice_toggle_key_conflict(s));
  s.voice_toggle_key = "B";
  CHECK(!voice_toggle_key_conflict(s));
  UiListening l;
  l.active = true;
  l.target = kVoiceToggleTarget;
  fill_voice(s, true, true, 0, l, v);
  CHECK(v.binding_toggle && !v.binding_key && !v.binding_pad);
}

TEST(v3_voice2_toggle_open_mic_action) {
  V2Rig r("v3v2-toggle", true);
  CHECK(!r.m->settings().voice_always_on);
  CHECK(!r.m->voice_always_on_now());
  const size_t t0 = r.m->snapshot().toasts.size();
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));
  CHECK(r.m->voice_always_on_now());        // open now (the engine, the gesture's next press)
  CHECK(!r.m->settings().voice_always_on);  // RV-E3: the saved choice stays Bas-konuş ...
  CHECK(!r.stored().voice_always_on);       // ... and nothing is written
  UiFrameInput in = r.m->snapshot();
  CHECK(in.voice.always_on);                // the pill and the marks
  CHECK(in.voice.always_on_override);       // the board and the Tab row show the saved Bas-konuş, with the note
  CHECK(!voice_always_on_saved(in.voice));
  CHECK(in.toasts.size() == t0 + 1);
  CHECK(in.toasts.back().text.tr.find("hep açık") != std::string::npos);
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 0));
  CHECK(!r.m->voice_always_on_now());
  in = r.m->snapshot();
  CHECK(!in.voice.always_on && !in.voice.always_on_override);   // back on the saved choice: no note
  CHECK(!r.stored().voice_always_on);
  CHECK(in.toasts.back().text.tr.find("Bas-konuş") != std::string::npos);
  // voice off: the toggle does nothing (no toast, no change)
  r.m->apply(make_action(UiActionKind::SetVoiceEnabled, {}, 0));
  const size_t t1 = r.m->snapshot().toasts.size();
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));
  CHECK(!r.m->voice_always_on_now());
  CHECK(!r.m->settings().voice_always_on);
  CHECK(r.m->snapshot().toasts.size() == t1);
  CHECK_EQ(std::string(to_string(UiActionKind::VoiceToggleOpenMic)), std::string("voice_toggle_open_mic"));
  // a build without voice chat: nothing either
  V2Rig n("v3v2-novoice", false);
  n.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));
  CHECK(!n.m->settings().voice_always_on);
  CHECK(!n.m->voice_always_on_now());
}

// RV-E3, ruling 75 ("open mic ... is off again in a new session unless the player chose it in Ayarlar"): the toggle
// (both triggers, M, ZL+ZR) opens the microphone for this run only; the saved Bas-konuş | Hep açık stays and a new start
// begins from it. (This test fails on 165c37c, where the toggle flipped and saved the setting.)
TEST(v3_voice2_toggle_is_session_only) {
  V2Rig r("v3v2-session", true);
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));
  CHECK(r.m->snapshot().voice.always_on);   // open now: the pill, the marks
  CHECK(!r.m->settings().voice_always_on);  // the Ayarlar choice is untouched
  CHECK(!r.stored().voice_always_on);       // nothing written
  r.start();
  CHECK(!r.m->snapshot().voice.always_on);  // a new start: push-to-talk, the saved choice
  CHECK(!r.m->settings().voice_always_on);
}

// RV-E3: the other direction. "Hep açık" chosen in Ayarlar is saved (the board's control); a toggle off (the key, the
// triggers) or the Switch's HOME-off (the Switch host applies the same VoiceToggleOpenMic 0) closes it for this run only:
// nothing is written and the next start opens it again
TEST(v3_voice2_ayarlar_saves_home_off_does_not) {
  V2Rig r("v3v2-home", true);
  r.m->apply(make_action(UiActionKind::SetVoiceAlwaysOn, {}, 1));   // Ayarlar' Hep açık
  CHECK(r.m->settings().voice_always_on);
  CHECK(r.stored().voice_always_on);   // saved at once
  CHECK(r.m->voice_always_on_now());
  UiFrameInput in = r.m->snapshot();
  CHECK(in.voice.always_on && !in.voice.always_on_override && voice_always_on_saved(in.voice));
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 0));   // HOME (or LT+RT / M)
  CHECK(!r.m->voice_always_on_now());
  CHECK(r.m->settings().voice_always_on);
  CHECK(r.stored().voice_always_on);   // not saved
  in = r.m->snapshot();
  CHECK(!in.voice.always_on);          // the pill goes
  CHECK(in.voice.always_on_override);  // the board still shows the saved Hep açık, with the note
  CHECK(voice_always_on_saved(in.voice));
  r.start();
  CHECK(r.m->voice_always_on_now());   // a new start: the saved Hep açık
  CHECK(r.m->snapshot().voice.always_on && !r.m->snapshot().voice.always_on_override);
}

// RV-E3: Ayarlar' control (the board's segments, the Tab row) saves and ends this run's toggle, also when the player picks
// the choice that is already saved (back to it now); "Sesli sohbet" off ends it too; `voice openmic` is the toggle (not
// saved), `voice always` is Ayarlar' control (saved)
TEST(v3_voice2_ayarlar_choice_ends_the_toggle) {
  V2Rig r("v3v2-ends", true);
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));
  CHECK(r.m->voice_always_on_now());
  r.m->apply(make_action(UiActionKind::SetVoiceAlwaysOn, {}, 0));   // the selected "Bas-konuş" picked again
  CHECK(!r.m->voice_always_on_now());
  CHECK(!r.m->snapshot().voice.always_on_override);
  CHECK(!r.stored().voice_always_on);
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));
  r.m->apply(make_action(UiActionKind::SetVoiceAlwaysOn, {}, 1));   // "Hep açık" picked: kept from now on
  CHECK(r.m->voice_always_on_now());
  CHECK(r.stored().voice_always_on);
  CHECK(!r.m->snapshot().voice.always_on_override);
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 0));
  CHECK(!r.m->voice_always_on_now());
  r.m->apply(make_action(UiActionKind::SetVoiceEnabled, {}, 0));    // voice off ends the toggle
  r.m->apply(make_action(UiActionKind::SetVoiceEnabled, {}, 1));
  CHECK(r.m->voice_always_on_now());   // the saved Hep açık again
  CHECK(!r.m->snapshot().voice.always_on_override);
  // the automation verbs
  r.m->post_command("voice always off");
  r.m->tick(10.0);
  CHECK(!r.stored().voice_always_on);
  r.m->post_command("voice openmic on");
  r.m->tick(10.0);
  CHECK(r.m->voice_always_on_now());
  CHECK(!r.stored().voice_always_on);   // the toggle: not saved
  CHECK(!r.m->settings().voice_always_on);
  r.m->post_command("voice always off");   // Ayarlar' choice: ends the toggle
  r.m->tick(10.0);
  CHECK(!r.m->voice_always_on_now());
}

// RV-E3 + ruling 77: one toggle per device. A party's local players share this device's microphone, so the toggle has no
// seat: whichever local pad held both triggers, the one VoiceToggleOpenMic flips the same device-wide mode, and the seat
// marks of every local seat read that one UiVoice::always_on
TEST(v3_voice2_toggle_is_one_per_device) {
  V2Rig r("v3v2-party", true);
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));   // P2's pad
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 0));   // P3's pad closes the same microphone
  CHECK(!r.m->voice_always_on_now());
  CHECK(!r.m->snapshot().voice.always_on_override);
}

// RV-E3: fill_voice's mapping (the app's part of UiVoice): the mode in effect and the saved choice
TEST(v3_voice2_fill_voice_override) {
  Settings s;
  UiVoice v;
  fill_voice(s, true, true, 0, UiListening{}, v);
  CHECK(!v.always_on && !v.always_on_override && !voice_always_on_saved(v));
  fill_voice(s, true, true, 0, UiListening{}, v, true);
  CHECK(v.always_on && v.always_on_override && !voice_always_on_saved(v));
  fill_voice(s, true, true, 0, UiListening{}, v, false);   // equal to the saved choice: no override
  CHECK(!v.always_on && !v.always_on_override);
  s.voice_always_on = true;
  fill_voice(s, true, true, 0, UiListening{}, v, false);
  CHECK(!v.always_on && v.always_on_override && voice_always_on_saved(v));
  fill_voice(s, true, true, 0, UiListening{}, v);
  CHECK(v.always_on && !v.always_on_override && voice_always_on_saved(v));
}

// [w1-hep] VOICE-HEP-UI: the Tab page's "Hep açık" row shows the mode in effect (UiVoice::always_on) and a click emits
// SetVoiceAlwaysOn(!always_on). That action saves the new value and ends this run's toggle, so after the click the row, the
// saved choice and the engine agree (no override, no note).
TEST(v3_voice2_tab_row_click_sets_saved_and_session) {
  V2Rig r("v3v2-tabrow", true);
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 1));   // ZL+ZR / M: on for this run only
  UiFrameInput in = r.m->snapshot();
  CHECK(in.voice.always_on && in.voice.always_on_override);   // the row shows "açık (bu oturum)"
  r.m->apply(make_action(UiActionKind::SetVoiceAlwaysOn, {}, in.voice.always_on ? 0 : 1));   // the click: turns it off
  in = r.m->snapshot();
  CHECK(!in.voice.always_on && !in.voice.always_on_override);
  CHECK(!r.m->voice_always_on_now() && !r.m->settings().voice_always_on && !r.stored().voice_always_on);
  // the other way: saved on, closed for this run (HOME / M), the row shows "kapalı (bu oturum)"; the click turns it on and saves
  r.m->apply(make_action(UiActionKind::SetVoiceAlwaysOn, {}, 1));
  r.m->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, 0));
  in = r.m->snapshot();
  CHECK(!in.voice.always_on && in.voice.always_on_override);
  r.m->apply(make_action(UiActionKind::SetVoiceAlwaysOn, {}, in.voice.always_on ? 0 : 1));
  in = r.m->snapshot();
  CHECK(in.voice.always_on && !in.voice.always_on_override);
  CHECK(r.m->voice_always_on_now() && r.m->settings().voice_always_on && r.stored().voice_always_on);
}

TEST(v3_voice2_level_and_cleaning_actions) {
  V2Rig r("v3v2-levels", true);
  r.m->apply(make_action(UiActionKind::SetVoiceMicGain, {}, 145));
  r.m->apply(make_action(UiActionKind::SetVoiceVolume, {}, 190));
  r.m->apply(make_action(UiActionKind::SetVoiceEchoCancel, {}, 0));
  r.m->apply(make_action(UiActionKind::SetVoiceNoiseSuppress, {}, 0));
  r.m->apply(make_action(UiActionKind::SetVoiceAgc, {}, 0));
  CHECK_EQ(r.m->settings().voice_mic_gain, 145);
  CHECK_EQ(r.m->settings().voice_volume, 190);
  const Settings st = r.stored();
  CHECK_EQ(st.voice_mic_gain, 145);
  CHECK_EQ(st.voice_volume, 190);
  CHECK(!st.voice_echo_cancel && !st.voice_noise_suppress && !st.voice_agc);
  r.m->apply(make_action(UiActionKind::SetVoiceMicGain, {}, 999));
  CHECK_EQ(r.m->settings().voice_mic_gain, 200);
  const UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.voice.mic_gain, 200);
  CHECK(!in.voice.echo_cancel && !in.voice.noise_suppress && !in.voice.agc);
}

TEST(v3_voice2_toggle_key_rebinding) {
  V2Rig r("v3v2-bind", true);
  r.m->apply(make_action(UiActionKind::VoiceBeginBind, {}, 2));
  CHECK(r.m->snapshot().voice.binding_toggle);
  RawInput k;
  k.kind = RawInput::Kind::KeyDown;
  k.key_name = "Tab";   // the host's own key is refused (listening ends)
  r.m->on_raw_input(k);
  CHECK_EQ(r.m->settings().voice_toggle_key, std::string("M"));
  CHECK(!r.m->snapshot().voice.binding_toggle);
  r.m->apply(make_action(UiActionKind::VoiceBeginBind, {}, 2));
  k.key_name = "B";
  r.m->on_raw_input(k);
  CHECK_EQ(r.m->settings().voice_toggle_key, std::string("B"));
  CHECK_EQ(r.stored().voice_toggle_key, std::string("B"));
  CHECK_EQ(r.m->settings().voice_ptt_key, std::string("V"));   // the push-to-talk key is untouched
  // VoiceBeginBind 0 still binds the push-to-talk key
  r.m->apply(make_action(UiActionKind::VoiceBeginBind, {}, 0));
  k.key_name = "C";
  r.m->on_raw_input(k);
  CHECK_EQ(r.m->settings().voice_ptt_key, std::string("C"));
  CHECK_EQ(r.m->settings().voice_toggle_key, std::string("B"));
}

TEST(v3_voice2_party_marks_follow_the_device) {
  // ruling 77: a party's local players (owner_slot) carry their device's voice marks and mute
  UiMember real, local, empty;
  real.present = true;
  real.slot = 2;
  local.present = true;
  local.slot = 3;
  local.owner_slot = 2;
  empty.present = false;
  empty.owner_slot = 5;   // stale data on a free seat is ignored
  CHECK_EQ(voice_slot_of(real, 2), 2);
  CHECK_EQ(voice_slot_of(local, 3), 2);
  CHECK_EQ(voice_slot_of(empty, 6), 6);
  UiMember bad = local;
  bad.owner_slot = 9;   // out of range: the seat itself
  CHECK_EQ(voice_slot_of(bad, 3), 3);
  // a whole room: devices {0,1}, {2,3,4}, {5}
  std::array<UiMember, kMaxPlayers> roster{};
  for (int i = 0; i < 6; ++i) {
    roster[size_t(i)].present = true;
    roster[size_t(i)].slot = i;
  }
  roster[1].owner_slot = 0;
  roster[3].owner_slot = 2;
  roster[4].owner_slot = 2;
  UiVoice v;
  v.seats[2].speaking = true;   // the server forwards the device's voice under its real seat
  v.seats[5].muted = true;
  int speaking = 0, muted = 0;
  for (int i = 0; i < 6; ++i) {
    const int vs = voice_slot_of(roster[size_t(i)], i);
    speaking |= v.seats[size_t(vs)].speaking ? (1 << i) : 0;
    muted |= v.seats[size_t(vs)].muted ? (1 << i) : 0;
  }
  CHECK_EQ(speaking, (1 << 2) | (1 << 3) | (1 << 4));   // every seat of the talking device
  CHECK_EQ(muted, 1 << 5);
}
