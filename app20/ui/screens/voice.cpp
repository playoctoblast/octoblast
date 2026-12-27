// app20/ui/screens/voice.cpp -- [v3-voice] "Sesli sohbet" (Ayarlar > Sesli sohbet; docs/V3_VOICE.md). Desktop only: the
// board exists only where UiVoice::available. Three columns: on/off + how to talk + status and the voices' volume; the
// microphone (choice, level, [v3-voice2] "Senin sesin" 0..200 %, echo / noise / automatic level); the push-to-talk key
// and pad button and [v3-voice2] the "Hep açık" toggle key (rebinding by the next press, the Kontroller machinery).
// Every change is emitted at once. Per-seat mute lives where the seats are: the room's cards and the Tab menu's voice
// page. Turkish copy: proposals (V3_VOICE.md section 6, V3_VOICE2.md "Texts"). The columns fill the body's height (512
// points at 1366x690, the smallest window of the shot matrix); the microphone list gets what the rest leaves.
// [v3-switch-voice] PLAN 8.1 ruling 71 (docs/V3_SWITCH_VOICE.md): the Switch's variant, behind platform.is_switch (the
// desktop draws as before): the microphone column names the input the Switch found (no list: the choice is automatic,
// the headset jack in practice) and says why it cannot talk; the push-to-talk column has the controller row only (ZL;
// ZR is the docked touch key) and the ZL + ZR hint for "Hep açık"; no keyboard rows.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

#include "imgui_internal.h"
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

std::string link_line(const Ctx& c, const UiVoice& v, ImU32* dot) {
  if (!v.enabled) {
    *dot = col::kGreyDot;
    return c.T("Kapalı: mikrofon açılmaz, ses gönderilmez ve alınmaz.", "Off: no microphone, nothing sent or received.");
  }
  if (!v.in_room) {
    *dot = col::kGreyDot;
    return c.T("Bir odaya girince bağlanır.", "Connects when you are in a room.");
  }
  int n = 0;
  for (const UiVoiceSeat& s : v.seats) n += s.has_voice ? 1 : 0;
  char b[160];
  switch (v.link) {
    case VoiceLinkState::Live:
      *dot = col::kGreen;
      std::snprintf(b, sizeof b, c.T("Bağlı · odada %d kişi sesli sohbette", "Connected · %d in the room have voice"), n);
      return b;
    case VoiceLinkState::Connecting:
      *dot = col::kYellow;
      return c.T("Bağlanılıyor…", "Connecting…");
    case VoiceLinkState::NoVoiceServer:
      *dot = col::kGreyDot;
      return c.T("Bu odanın sunucusunda sesli sohbet yok.", "This room's server has no voice chat.");
    case VoiceLinkState::Rejected:
      *dot = col::kRedText;
      return c.T("Sunucu sesli sohbeti kabul etmedi.", "The server refused voice chat.");
    case VoiceLinkState::Failed:
      *dot = col::kRedText;
      return c.T("Sesli sohbet başlatılamadı.", "Voice chat could not start.");
    case VoiceLinkState::Off: break;
  }
  *dot = col::kGreyDot;
  return c.T("Bağlı değil.", "Not connected.");
}

// [v3-switch-voice] the Switch's input in one line, and why it cannot talk (UiVoice::mic_kind / can_talk / mic_failed)
const char* switch_mic_name(const Ctx& c, const UiVoice& v) {
  switch (v.mic_kind) {
    case 1: return c.T("USB mikrofon", "USB microphone");
    case 2: return c.T("Kulaklık girişi", "Headset jack");
    case 3: return c.T("Mikrofon", "Microphone");
    case 4: return c.T("Mikrofon yok", "No microphone");
    default: return c.T("Mikrofon aranıyor…", "Looking for a microphone…");
  }
}

// the long line under the input: why it cannot talk (red), else how the Switch picks its input
const char* switch_mic_hint(const Ctx& c, const UiVoice& v, bool* warn) {
  *warn = false;
  if (v.test_source) return c.T("Test sesi kullanılıyor. Gerçek mikrofon açılmaz.", "A test sound is used. The real microphone stays closed.");
  if (c.in.platform.kind == PlatformKind::Ps4 && v.mic_failed && v.mic_refused) {   // [3.6 PS4-MIK-YOK-YAZI] the PS4 refuses the open
    *warn = true;   // plugging in again would not help (owner's text, 6 Dec 2026)
    return c.T("PS4 mikrofonu şu an açmıyor. Biraz bekle; düzelmezse uygulamayı kapatıp yeniden aç.",
               "The PS4 is not opening the microphone right now. Wait a little; if it does not get better, close the app and open it again.");
  }
  if (!v.can_talk) {
    *warn = true;
    // [PS4-MIK-1] the PS4 sees the headset and its microphone, yet only exact zeros came: the system may hold the microphone muted
    if (c.in.platform.kind == PlatformKind::Ps4 && v.mic_kind != 4)   // [3.6 MIK-TEXT-APPROVAL] the owner's sentence (6 Dec 2026)
      return c.T("Mikrofonunuz kapalı olabilir, PS menüsünden \"sessize al\" durumunu kontrol edin.",
                 "Your microphone may be muted: check the \"mute\" setting in the PS menu.");
    return v.mic_kind == 4 ? c.T("Mikrofon yok: odadakileri duyarsın ama konuşamazsın. Konuşmak için mikrofonlu kulaklığı kulaklık "
                                 "girişine tak.",
                                 "No microphone: you hear the room but cannot talk. To talk, plug a headset with a microphone into "
                                 "the headset jack.")
                           : c.T("Kulaklık girişinde mikrofon yok: yalnız dinliyorsun. Konuşmak için mikrofonlu kulaklığı kulaklık "
                                 "girişine tak.",
                                 "No microphone in the headset jack: you only listen. To talk, plug a headset with a microphone into "
                                 "the headset jack.");
  }
  if (v.mic_failed) {
    *warn = true;
    return c.T("Mikrofondan ses gelmiyor. Kulaklığı çıkarıp yeniden tak.", "No sound from the microphone. Unplug the headset and plug it "
                                                                           "in again.");
  }
  if (c.in.platform.kind == PlatformKind::Ps4)   // [3.5 PS4-11]
    return c.T("PS4'te mikrofon olarak DualShock 4'ün kulaklık girişine takılan mikrofonlu kulaklık çalışır; seçim kendiliğinden yapılır.",
               "On the PS4 a headset with a microphone in the DualShock 4's headset jack is the microphone; it is picked by itself.");
  return c.T("Switch'te mikrofon olarak kulaklık girişine takılan mikrofonlu kulaklık çalışır; seçim kendiliğinden yapılır.",
             "On the Switch a headset with a microphone in the headset jack is the microphone; it is picked by itself.");
}

// the short line under the level bar
const char* switch_mic_note(const Ctx& c, const UiVoice& v) {
  if (!v.test_source && !v.can_talk) return c.T("Yalnız dinliyorsun.", "You only listen.");
  if (v.talking) return c.T("Konuşuyorsun: odadakiler duyuyor.", "You are talking: the room hears you.");
  if (v.mic_open) return c.T("Mikrofon açık.", "The microphone is open.");
  return c.T("Mikrofon yalnızca odada, konuşmak istediğinde açılır.", "The microphone opens only in a room, when you want to talk.");
}

// ─────────────── [3.6 I-EKRAN] the content of Sesli sohbet, shared by the desktop board and the one-column board ───────────────
// Which rows exist on this platform, their texts, flags and actions; draw_voice and draw_voice_mobile only place and size them. A
// push-to-talk row added to `binds` (or a cleaning box to `boxes`) shows on both.
struct VoiceMicRow {
  std::string name;    // "" = the system default
  std::string label;
  bool sel = false;
};
struct VoiceBox {
  const char* id;
  std::string label;
  bool on;
  UiActionKind kind;
};
struct VoiceBind {
  std::string label;   // Klavye / Kontrolcü / Hep açık tuşu
  const char* id;
  std::string text;    // the bound key, or "Bir tuşa bas…" while listening
  bool listening = false;
  bool used = false;   // the game uses it too / it does something else
  std::string used_text;
  int kind = 0;        // 0 key, 1 pad, 2 toggle key
  Icon icon = Icon::Keyboard;
};
struct VoiceView {
  int saved_mode = 0;                 // Bas-konuş 0 / Hep açık 1
  std::string mode_hint;
  bool mode_note = false;             // RV-E3: this run's toggle holds the other mode (yellow)
  std::string link;
  ImU32 link_dot = 0;
  // the microphone
  bool fixed_mic = false;             // [v3-switch-voice] the Switch / PS4: one line for the input it found
  std::string fixed_mic_name, fixed_mic_hint;
  bool fixed_mic_warn = false;
  bool test_source = false;           // the automated tests' sound
  std::string test_text;
  std::vector<VoiceMicRow> mics;      // the system default, then the host's list
  std::string mics_more;              // when the list is cut
  std::string mic_note;
  bool mic_note_warn = false;
  std::vector<VoiceBox> boxes;        // echo / noise / automatic level
  // push-to-talk
  std::vector<VoiceBind> binds;
  bool glyphs = false;                // [3.5 PS4-12] the PS4's lines name buttons ({L2}): hint_block
  std::string ptt_hint, ptt_tip;      // under the rows
  bool ptt_tip_optional = false;      // the desktop's toggle tip gives way to the Vazgeç button when short of room
  bool cancel = false;                // Vazgeç while a row listens
  // [3.6 MIK-TEST] the microphone test (UiVoice::mic_test*): its button, its "Kendimi duyayım" box, the bar's source and the note
  bool mt_on = false;                 // the test is asked (the button stops it)
  bool mt_can = false;                // the button can start one (voice on, no room, no match)
  bool mt_run = false;                // the host runs it: the bar shows the test's level
  std::string mt_button, mt_listen;
  int mt_level = 0, mt_gate = 0;      // 0..100 on the bar
  bool mt_speech = false;
};

VoiceView voice_view(const Ctx& c) {
  const UiVoice& v = c.in.voice;
  const UiPlatform& pf = c.in.platform;
  VoiceView w;
  const bool saved = voice_always_on_saved(v);
  w.saved_mode = saved ? 1 : 0;
  w.mode_note = v.enabled && v.always_on_override;
  if (w.mode_note) w.mode_hint = open_mic_session_note(c, v);
  else if (saved) w.mode_hint = c.T("Mikrofon ses duyunca gönderir; sessizken susar.", "Sends while the microphone hears speech.");
  else if (pf.mobile()) w.mode_hint = c.T("Ekrandaki konuşma tuşunu basılı tuttuğun sürece odadakiler seni duyar.", "The room hears you while you hold the talk button.");   // MUI-2
  else w.mode_hint = c.T("Tuşu basılı tuttuğun sürece odadakiler seni duyar.", "The room hears you while you hold the key.");
  w.link = link_line(c, v, &w.link_dot);
  const bool sw = pf.is_switch || pf.kind == PlatformKind::Ps4;   // [v3-switch-voice] [3.5 PS4-11] the PS4: the same pad-only board
  if (sw) {
    w.fixed_mic = true;
    w.fixed_mic_name = switch_mic_name(c, v);
    w.fixed_mic_hint = switch_mic_hint(c, v, &w.fixed_mic_warn);
  } else if (v.test_source) {
    w.test_source = true;
    w.test_text = c.T("Test sesi kullanılıyor (otomatik test). Gerçek mikrofon açılmaz.", "A test sound is used (automated test). The real microphone stays closed.");
  } else {
    std::vector<std::string> names;
    names.push_back("");
    for (const std::string& m : v.mics) names.push_back(m);
    if (!v.mic.empty() && std::find(v.mics.begin(), v.mics.end(), v.mic) == v.mics.end()) names.push_back(v.mic);
    for (const std::string& n : names) w.mics.push_back({n, n.empty() ? std::string(c.T("Sistemin varsayılanı", "System default")) : n, n == v.mic});
    w.mics_more = c.T("Daha fazla mikrofon var: sistem ayarlarından varsayılanı seç.", "More microphones: pick the default in the system settings.");
  }
  if (sw) {
    w.mic_note = switch_mic_note(c, v);   // [v3-switch-voice] (the reason, if any, is under the input line above)
  } else if (v.mic_silent) {
    w.mic_note_warn = true;
    w.mic_note = pf.kind == PlatformKind::IOS ? c.T("Mikrofondan ses gelmiyor. iOS Ayarları > Octoblast > Mikrofon'dan izin ver.",   // [IOS-OS]
                                                    "No sound from the microphone. Allow it in iOS Settings > Octoblast > Microphone.")
                 : pf.kind == PlatformKind::Android ? c.T("Mikrofondan ses gelmiyor. Android Ayarları > Uygulamalar > Octoblast > İzinler > Mikrofon'dan izin ver.",
                                                          "No sound from the microphone. Allow it in Android Settings > Apps > Octoblast > Permissions > Microphone.")
                 : pf.is_windows ? c.T("Mikrofondan ses gelmiyor. Ayarlar › Gizlilik ve güvenlik › Mikrofon'dan izin ver.",
                                       "No sound from the microphone. Allow it in Settings › Privacy & security › Microphone.")
                                 : c.T("Mikrofondan ses gelmiyor. Sistem Ayarları › Gizlilik ve Güvenlik › Mikrofon'dan izin ver.",
                                       "No sound from the microphone. Allow it in System Settings › Privacy & Security › Microphone.");
  } else if (v.talking) {
    w.mic_note = c.T("Konuşuyorsun: odadakiler duyuyor.", "You are talking: the room hears you.");
  } else if (v.mic_open) {
    w.mic_note = c.T("Mikrofon açık.", "The microphone is open.");
  } else {
    w.mic_note = c.T("Mikrofon yalnızca bir odadayken ve konuşmak istediğinde açılır.", "The microphone opens only in a room, when you want to talk.");
  }
  // [3.6 MIK-TEST] the microphone test (texts PROPOSED, ruling 289): its note takes the microphone note's place while it is asked, but
  // the "no sound: allow the microphone" warning above stays first (the likely answer when the bar does not move)
  w.mt_on = v.mic_test;
  w.mt_can = v.enabled && (v.mic_test || v.mic_test_state == 0);
  w.mt_run = v.mic_test && v.mic_test_state == 1;
  w.mt_button = v.mic_test ? c.T("Denemeyi bitir", "Stop the test") : c.T("Mikrofonu dene", "Test the microphone");
  w.mt_listen = c.T("Kendimi duyayım (kulaklıkla)", "Hear myself (with headphones)");
  w.mt_level = int(std::lround(std::clamp(v.mic_test_level, 0.0f, 1.0f) * 100.0f));
  w.mt_gate = int(std::lround(std::clamp(v.mic_test_gate, 0.0f, 1.0f) * 100.0f));
  w.mt_speech = v.mic_test_speech;
  if (v.mic_test && !(v.mic_silent && w.mt_run)) {
    w.mic_note_warn = false;
    switch (v.mic_test_state) {
      case 1:
        if (v.mic_test_listen) w.mic_note = c.T("Sesini biraz gecikmeyle duyuyorsun. Hoparlörde çınlar: kulaklık tak.",
                                                "You hear yourself a moment later. Speakers feed back: use headphones.");
        else if (v.mic_test_speech) w.mic_note = c.T("Sesin geliyor: mikrofon çalışıyor.", "Your voice comes through: the microphone works.");
        else w.mic_note = c.T("Konuş: çubuk oynamalı. Ses kimseye gitmez.", "Speak: the bar should move. Nothing is sent to anyone.");
        break;
      case 2: w.mic_note = c.T("Deneme bekliyor: pencere öne gelince sürer.", "The test waits until the window is in front again."); break;
      case 3:
        w.mic_note_warn = true;
        w.mic_note = sw ? c.T("Mikrofon bulunamadı: mikrofonlu kulaklığı tak, sonra yeniden dene.",
                              "No microphone found: plug in a headset with a microphone, then try again.")
                        : c.T("Mikrofon açılamadı. Takılı ve izinli olduğuna bak, sonra yeniden dene.",
                              "Couldn't access the microphone. Check that it is connected and allowed, then try again.");
        break;
      default: break;   // 4..6 stop it within a frame (the app drops the request)
    }
  }
  // [v3-voice2] ruling 72: the cleaning (each on by default)
  w.boxes = {{"voice_aec", c.T("Yankıyı engelle", "Cancel echo"), v.echo_cancel, UiActionKind::SetVoiceEchoCancel},
             {"voice_ns", c.T("Gürültüyü azalt", "Reduce noise"), v.noise_suppress, UiActionKind::SetVoiceNoiseSuppress},
             {"voice_agc", c.T("Sesimi otomatik ayarla", "Level my voice automatically"), v.agc, UiActionKind::SetVoiceAgc}};
  // the push-to-talk rows
  const bool ps4 = pf.kind == PlatformKind::Ps4;   // [3.5 PS4-11] L2 / R2 / X instead of ZL / ZR / B
  const auto bind = [&](const char* label, const char* id, const std::string& value, bool listening, bool used, int kind) {
    VoiceBind b;
    b.label = label;
    b.id = id;
    b.listening = listening;
    b.text = listening ? std::string(kind == 1 ? c.T("Kontrolcüde bir tuşa ya da tetiğe bas…", "Press a button or trigger…")
                                               : c.T("Bir tuşa bas… (Esc: vazgeç)", "Press a key… (Esc: cancel)"))
                       : value;
    b.used = used;
    b.used_text = kind == 2 ? c.T("Bu tuş başka bir işe de bağlı: başka bir tuş seç.", "This key does something else too: pick another one.")
                            : c.T("Bu tuş oyunda da kullanılıyor: konuşurken oyun da onu alır.", "The game uses this one too: it gets it while you talk.");
    b.kind = kind;
    b.icon = kind == 1 ? Icon::Gamepad : Icon::Keyboard;
    w.binds.push_back(std::move(b));
  };
  if (sw) {   // [v3-switch-voice] the controller only: ZL (never ZR, the docked touch key); [3.5 PS4-11] the PS4: L2 (never R2)
    bind(c.T("Kontrolcü", "Controller"), "voice_pad", v.ptt_pad_label, v.binding_pad, false, 1);
    w.glyphs = ps4;   // [3.5 PS4-12] the PS4's lines name the buttons with shapes and chips ({L2}, the cross \xE2\x9C\x95 ...), drawn by hint_block
    w.ptt_hint = ps4 ? (v.binding_pad ? c.T("Boş bir tuşa bas: {L2}, sol ya da sağ çubuğa basma. \xE2\x9C\x95: vazgeç.", "Press a free button: {L2}, or click a stick. \xE2\x9C\x95: cancel.")
                                      : c.T("Varsayılan {L2}. {R2} dokunma tuşudur, kullanılamaz.", "{L2} by default. {R2} is the touch button and cannot be used."))
                     : v.binding_pad ? c.T("Boş bir tuşa bas: ZL, sol ya da sağ çubuğa basma. B: vazgeç.", "Press a free button: ZL, or click a stick. B: cancel.")
                                     : c.T("Varsayılan ZL. ZR dokunma tuşudur, kullanılamaz.", "ZL by default. ZR is the touch button and cannot be used.");
    w.ptt_tip = ps4 ? c.T("Hep açık'ı açıp kapatmak için {L2} ile {R2}'yi yarım saniye birlikte basılı tut. Mikrofon açıkken oyuncu "
                          "listesinde yeşil \"Mikrofon açık\" yazar.",
                          "To turn Always on on or off, hold {L2} and {R2} together for half a second. While the microphone is open "
                          "the player list shows a green \"Mic open\".")
                    : c.T("Hep açık'ı açıp kapatmak için ZL ile ZR'yi yarım saniye birlikte basılı tut. Mikrofon açıkken oyuncu "
                          "listesinde yeşil \"Mikrofon açık\" yazar.",
                          "To turn Always on on or off, hold ZL and ZR together for half a second. While the microphone is open "
                          "the player list shows a green \"Mic open\".");
    w.cancel = v.binding_pad;
  } else if (!pf.mobile()) {
    bind(c.T("Klavye", "Keyboard"), "voice_key", v.ptt_key_label, v.binding_key, v.ptt_key_used_by_game, 0);
    bind(c.T("Kontrolcü", "Controller"), "voice_pad", v.ptt_pad_label, v.binding_pad, v.ptt_pad_used_by_game, 1);
    bind(c.T("Hep açık tuşu", "Always-on key"), "voice_toggle_key", v.toggle_key_label, v.binding_toggle, v.toggle_key_conflict, 2);
    w.ptt_hint = c.T("Varsayılan: klavyede V, kontrolcüde sol tetik (LT / ZL / L2). Oyun tetikleri kullanmaz.",
                     "Default: V on the keyboard, the left trigger (LT / ZL / L2) on a pad. The game does not use the triggers.");
    char tip[220];
    std::snprintf(tip, sizeof tip,
                  c.T("Hep açık'ı açıp kapatmak için %s tuşuna bas ya da iki tetiği yarım saniye birlikte basılı tut.",
                      "To turn Always on on or off, press %s or hold both triggers together for half a second."),
                  v.toggle_key_label.c_str());
    w.ptt_tip = tip;
    w.ptt_tip_optional = true;
    w.cancel = v.binding_key || v.binding_pad || v.binding_toggle;
  } else {   // a phone / tablet talks with the on-screen button (MUI-2); a connected pad's button can still be set
    bind(c.T("Kontrolcü", "Controller"), "voice_pad", v.ptt_pad_label, v.binding_pad, v.ptt_pad_used_by_game, 1);
    w.cancel = v.binding_pad;
  }
  return w;
}

// the actions (both layouts)
void voice_mode(Ctx& c, const VoiceView& w, int a) {
  const UiVoice& v = c.in.voice;
  if (a >= 0 && (a != w.saved_mode || v.always_on_override) && v.enabled) c.emit(UiActionKind::SetVoiceAlwaysOn, a);
}
void voice_box(Ctx& c, const VoiceBox& b) {
  if (c.in.voice.enabled) c.emit(b.kind, b.on ? 0 : 1);
}
// [3.6 MIK-TEST] the test's button and its "Kendimi duyayım" box (ticking the box with no test running starts one with it)
void voice_mic_test(Ctx& c, const VoiceView& w) {
  if (w.mt_on) c.emit(UiActionKind::VoiceMicTest, 0);
  else if (w.mt_can) c.emit(UiActionKind::VoiceMicTest, 1);
}
void voice_mic_test_listen(Ctx& c, const VoiceView& w) {
  const bool on = c.in.voice.mic_test && c.in.voice.mic_test_listen;
  if (on) {
    c.emit(UiActionKind::VoiceMicTestListen, 0);
  } else if (w.mt_can) {
    if (!w.mt_on) c.emit(UiActionKind::VoiceMicTest, 1);
    c.emit(UiActionKind::VoiceMicTestListen, 1);
  }
}
// the level bar: the test's level and its speech gate mark while it runs, else the room's microphone level
void voice_level_bar(const Painter& p, const Rect& r, const VoiceView& w, const UiVoice& v) {
  if (w.mt_run) {
    paint_level_bar(p, r, w.mt_level, false, w.mt_speech);
    if (w.mt_gate > 0) {   // the "Hep açık" gate: above it the room would hear you
      const float gx = r.x0 + r.w() * float(w.mt_gate) / 100.0f;
      p.line(ImVec2(gx, r.cy() - 9), ImVec2(gx, r.cy() + 9), 2.0f, col::kYellow);
    }
    return;
  }
  const int lvl = int(std::lround(std::clamp(v.mic_level, 0.0f, 1.0f) * 100.0f));
  paint_level_bar(p, r, v.mic_open ? lvl : 0, !v.mic_open, v.talking);
}

void voice_bind(Ctx& c, const VoiceView& w, const VoiceBind& b) {
  const bool pad_only = c.in.platform.is_switch || c.in.platform.kind == PlatformKind::Ps4;
  // [v3-switch-voice] the Switch rebinds its controller row too (the host passes only a free button or ZL; B cancels)
  if (!b.listening && (!pad_only || b.kind == 1)) c.emit(UiActionKind::VoiceBeginBind, b.kind);
  (void)w;
}

}  // namespace


// ─────────────────────────── [MUI-1] Sesli sohbet on the mobile layouts ───────────────────────────
// One column of panels. [3.6 I-EKRAN] The content comes from voice_view (the desktop board's too); a phone talks with its on-screen
// button (MUI-2), so its push-to-talk panel holds only the pad's row.
void draw_voice_mobile(Ctx& c) {
  const UiVoice& v = c.in.voice;
  const auto w = std::make_shared<const VoiceView>(voice_view(c));
  if (!v.available) {
    c.emit(UiActionKind::Back);
    return;
  }
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Sesli sohbet", "Voice chat");
  const MobileChrome ch = mobile_chrome(c, t);
  if (ch.back) c.emit(UiActionKind::Back);
  const float W = mobile_column(c).w() - 12;
  std::vector<MRow> rows;
  if (c.in.problem && shows_problem_inline(c.in.state)) {
    MRow r;
    r.h = problem_card_height(c, W, *c.in.problem);
    r.gap_after = 12;
    r.draw = [W](Ctx& cc, const Rect& rc) { problem_card(cc, ImVec2(rc.x0, rc.y0), W, *cc.in.problem, true); };
    rows.push_back(r);
  }
  {
    MPanel pn(c, W, c.T("Sesli sohbet", "Voice chat"));
    pn.note(c.T("Odadaki herkes duyar. Değişiklikler kendiliğinden kaydedilir.", "Everyone in the room hears you. Changes are saved by themselves."), col::kSoft, 14);
    pn.onoff("voice_on", c.T("Sesli sohbet", "Voice chat"), v.enabled, true, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetVoiceEnabled, k); });
    pn.label(c.T("Konuşma", "Talking"));
    pn.seg("voice_mode", {c.T("Bas-konuş", "Push-to-talk"), c.T("Hep açık", "Always on")}, w->saved_mode, v.enabled,
           [w](Ctx& cc, int a) { voice_mode(cc, *w, a); });
    pn.note(w->mode_hint, w->mode_note ? col::kYellow : col::kMuted, 14);
    const ImU32 dot = w->link_dot;
    const std::string line = w->link;
    pn.custom(std::max(24.0f, c.p.block_height(line, Face::Bold, 14, W - 36 - 22, 18)), [line, dot](Ctx& cc, const Rect& r) {
      cc.p.circle_filled(ImVec2(r.x0 + 7, r.y0 + 9), 6, dot);
      cc.p.text_block(ImVec2(r.x0 + 22, r.y0), line, Face::Bold, 14, col::kSoft, r.w() - 22, false, 18);
    });
    rows.push_back(pn.row());
  }
  {
    MPanel pn(c, W, c.T("Konuşanların sesi", "Voices"));
    pn.slider("voice_volume", [](const Ctx& cc) { return cc.in.voice.volume; }, !v.enabled, 200, [](Ctx& cc, int nv) { cc.emit(UiActionKind::SetVoiceVolume, nv); });
    pn.note(c.T("100'ün üstü sessiz konuşanları yükseltir.", "Above 100 raises quiet talkers."), col::kMuted, 14);
    rows.push_back(pn.row());
  }
  {
    MPanel pn(c, W, c.T("Mikrofon", "Microphone"));
    if (w->test_source) pn.note(w->test_text, col::kSoft, 14);
    for (size_t i = 0; i < w->mics.size() && i < 4; ++i) {
      const bool sel = w->mics[i].sel;
      const std::string label = w->mics[i].label;
      char id[24];
      std::snprintf(id, sizeof id, "voice_mic_%zu", i);
      const std::string ids = id, nm = w->mics[i].name;
      const bool en = v.enabled;
      pn.custom(48, [=](Ctx& cc, const Rect& rr) {
        const Painter& p = cc.p;
        const Hit h = hit(cc, rr, ids.c_str(), en);
        p.rect_filled(rr, 12, sel ? mix(col::kRow, col::kFocus, 0.18f) : (h.hovered ? col::kRowHover : col::kRow));
        p.rect_stroke(rr, 12, sel ? 2.0f : 1.0f, sel ? col::kFocus : col::kPanelBorder);
        if (sel) paint_icon(p, ImVec2(rr.x0 + 22, rr.cy()), Icon::Check, 16, col::kGreen);
        p.text(ImVec2(rr.x0 + 42, rr.cy()), Align::LeftCenter, Face::Bold, 15, en ? col::kText : col::kMuted, p.fit(label, Face::Bold, 15, rr.w() - 54));
        if (h.focused) focus_ring(cc, rr, 12);
        if (h.clicked && !sel) cc.emit(UiActionKind::SetVoiceMic, 0, -1, nm);
      });
    }
    pn.label(c.T("Ses düzeyi", "Level"));
    // [3.6 MIK-TEST] the test's button above the bar, its "Kendimi duyayım" box under the note
    pn.button("voice_mic_test", w->mt_on ? Btn::Outline : (w->mt_can ? Btn::Nav : Btn::Off), w->mt_on ? Icon::Close : Icon::Mic, w->mt_button, 16,
              [w](Ctx& cc) { voice_mic_test(cc, *w); });
    pn.custom(24, [w](Ctx& cc, const Rect& r) { voice_level_bar(cc.p, Rect::xywh(r.x0, r.y0 + 2, r.w(), 20), *w, cc.in.voice); });
    pn.note(w->mic_note, w->mic_note_warn ? col::kRedText : col::kMuted, 14);
    pn.check("voice_mic_test_listen", w->mt_listen, v.mic_test && v.mic_test_listen, [w](Ctx& cc) { voice_mic_test_listen(cc, *w); });
    pn.label(c.T("Senin sesin", "Your voice"));
    pn.slider("voice_mic_gain", [](const Ctx& cc) { return cc.in.voice.mic_gain; }, !v.enabled, 200, [](Ctx& cc, int ng) { cc.emit(UiActionKind::SetVoiceMicGain, ng); });
    for (const VoiceBox& b : w->boxes) pn.check(b.id, b.label, b.on, [b](Ctx& cc) { voice_box(cc, b); });
    rows.push_back(pn.row());
  }
  if (!w->binds.empty()) {   // [3.6 I-EKRAN] the push-to-talk rows (a phone: the pad's button only)
    MPanel pn(c, W, c.T("Bas-konuş tuşu", "Push-to-talk"));
    for (size_t i = 0; i < w->binds.size(); ++i) {
      const VoiceBind& b = w->binds[i];
      pn.label(b.label);
      pn.button(b.id, b.listening ? Btn::Yellow : Btn::Outline, b.icon, b.text, 16, [w, i](Ctx& cc) { voice_bind(cc, *w, w->binds[i]); });
      if (b.used) pn.note(b.used_text, col::kYellow, 13.5f);
    }
    if (!w->ptt_hint.empty()) pn.note(w->ptt_hint, col::kMuted, 14);
    if (!w->ptt_tip.empty()) pn.note(w->ptt_tip, col::kMuted, 14);
    if (w->cancel) pn.button("voice_bind_cancel", Btn::Nav, Icon::Close, c.T("Vazgeç", "Cancel"), 16, [](Ctx& cc) { cc.emit(UiActionKind::ControlsCancelListen); });
    rows.push_back(pn.row());
  }
  mobile_rows(c, ch.body, "m_voice", rows);
}

void draw_voice(Ctx& c) {
  if (mobile_layout(c)) {   // [MUI-1]
    draw_voice_mobile(c);
    return;
  }
  const Painter& p = c.p;
  const UiVoice& v = c.in.voice;
  const VoiceView vw = voice_view(c);   // [3.6 I-EKRAN] the content; this board only places it
  if (!v.available) {   // the Switch (and BLT2_VOICE=0): there is no voice chat, leave the board
    c.emit(UiActionKind::Back);
    return;
  }
  Title t;
  t.back = c.T("Geri", "Back");
  t.icon = TitleIcon{Icon::Mic, rgb(96, 165, 250), rgb(29, 78, 216)};
  t.title = c.T("Sesli sohbet", "Voice chat");
  t.sub = c.T("Odadaki herkes duyar. Değişiklikler kendiliğinden kaydedilir.", "Everyone in the room hears you. Changes are saved by themselves.");
  const Chrome ch = chrome(c, t, false, false);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const float nh = inline_problem(c, body.min(), body.w());
  const float top = body.y0 + (nh > 0 ? nh + 14 : 0.0f);
  const float gap = 20;
  const float cw = (body.w() - 2 * gap) / 3;
  const float x0 = body.x0;
  const bool compact = c.f.compact;
  // every column ends on the body's bottom edge. [3.7 T-CILA6] ruling 361: a short body's columns reach down to 440 points as before, but
  // never closer than 6 points to the window's bottom edge (the old fixed 440 ran 18 points past a 1024x576 window), and never shorter
  // than 400 (what the microphone column's rows need: the 960x540 desktop minimum); a body of 440 or more is laid out exactly as before
  const float col_h = std::max(body.y1 - top, std::clamp(c.f.h - 6.0f - top, 400.0f, 440.0f));

  // ---- 1. on/off, how to talk, status; the voices' volume
  {
    // [3.7 T-CILA6] ruling 361: a body shorter than 410 points (the 960x540 desktop minimum) gives the first panel only what its lines
    // need, so the voices' slider stays inside the window; a taller body is laid out as before
    const float avail = body.y1 - top;
    const bool short_body = avail < 410.0f;
    const float h1 = short_body ? std::max(240.0f, avail - 130.0f) : compact ? 280.0f : 300.0f;
    const Rect r = Rect::xywh(x0, top, cw, h1);
    panel(c, r);
    const float x = r.x0 + kPad, w = cw - 2 * kPad;
    float segw = std::min(190.0f, w * 0.6f);
    float title = 24;
    if (c.in.platform.mobile()) {   // [3.7 Q-IOS5] SES-BASLIK: on a tablet the title stays whole: the switch gives way (down to 150), then its size
      const float tw = p.measure(Face::Display, 24, c.T("Sesli sohbet", "Voice chat")).x;
      segw = std::clamp(w - 12.0f - tw, std::min(150.0f, segw), segw);
      if (tw > w - segw - 12) title = std::max(18.0f, std::floor(24 * (w - segw - 12) / tw));
    }
    // [v3-voice2] the title gives way to the switch in narrow windows (it ran under it at 960 points)
    p.text(ImVec2(x, r.y0 + 34), Align::LeftCenter, Face::Display, title, col::kText,
           p.fit(c.T("Sesli sohbet", "Voice chat"), Face::Display, title, w - segw - 10));
    const int on = v.enabled ? 1 : 0;
    const int k = segmented(c, Rect::xywh(r.x0 + kPad + w - segw, r.y0 + 12, segw, 44), "voice_on", {c.T("Kapalı", "Off"), c.T("Açık", "On")}, on);
    if (k >= 0 && k != on) c.emit(UiActionKind::SetVoiceEnabled, k);
    p.text(ImVec2(x, r.y0 + 82), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Konuşma", "Talking"));
    // [v3-voice2] RV-E3: the saved choice. While this run's toggle holds the other mode a note takes the hint's place, and
    // picking either segment (the selected one too) saves it and ends the toggle.
    const int a = segmented(c, Rect::xywh(x, r.y0 + 98, w, 52), "voice_mode", {c.T("Bas-konuş", "Push-to-talk"), c.T("Hep açık", "Always on")}, vw.saved_mode,
                            v.enabled);
    voice_mode(c, vw, a);
    p.text_block(ImVec2(x, r.y0 + 162), vw.mode_hint, Face::Bold, 14, vw.mode_note ? col::kYellow : col::kMuted, w, false, 19);
    const ImU32 dot = vw.link_dot;
    const std::string& line = vw.link;
    const float ly = r.y1 - 40;
    p.circle_filled(ImVec2(x + 7, ly + 9), 6, dot);
    p.text_block(ImVec2(x + 22, ly), line, Face::Bold, 14, col::kSoft, w - 22, false, 18);
    const Rect vr = Rect{r.x0, r.y1 + 22, r.x1, top + col_h};
    panel(c, vr);
    p.text(ImVec2(x, vr.y0 + (short_body ? 28.0f : 34.0f)), Align::LeftCenter, Face::Display, 22, col::kText, c.T("Konuşanların sesi", "Voices"));
    // [v3-voice2] ruling 76: up to 200 % (a limiter keeps loud voices from clipping)
    const int nv = slider(c, Rect::xywh(x, vr.y0 + (short_body ? 50.0f : 70.0f), w, 52), "voice_volume", v.volume, !v.enabled, false, 200);
    if (nv >= 0) c.emit(UiActionKind::SetVoiceVolume, nv);
    if (vr.h() >= 170) {
      p.text_block(ImVec2(x, vr.y0 + 136), c.T("100'ün üstü sessiz konuşanları yükseltir.", "Above 100 raises quiet talkers."), Face::Bold,
                   14, col::kMuted, w, false, 18);
    }
  }

  // ---- 2. the microphone: choice, level, [v3-voice2] "Senin sesin", echo / noise / automatic level
  {
    const Rect r = Rect::xywh(x0 + cw + gap, top, cw, col_h);
    panel(c, r);
    const float x = r.x0 + kPad, w = cw - 2 * kPad;
    p.text(ImVec2(x, r.y0 + 34), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Mikrofon", "Microphone"));
    // bottom up: three checkboxes, the "Senin sesin" slider, the level bar and its note; the list gets the rest
    const float cb_step = 34;
    const float cb_top = r.y1 - 12 - 3 * cb_step;
    const Rect sl = Rect::xywh(x, cb_top - 10 - 48, w, 48);
    const float sl_label = sl.y0 - 13;
    // [3.6 MIK-TEST] roomy columns: the label's line holds the test's button, the "Kendimi duyayım" box sits under the note. Short
    // ones (one microphone row would not fit above the button, or that layout would cost the list a row): the level line, the bar
    // and the note keep their old places, the button sits right of a shorter bar, and the note's band holds the box while the test
    // runs (a red note wins)
    const float list_y = r.y0 + 66;
    // the microphone rows the list shows above a level label at lvl, gap above it (the list below uses the same rule)
    auto list_rows = [&](float lvl, float gap) -> size_t {
      const std::vector<VoiceMicRow>& names = vw.mics;
      const float room = lvl - gap - list_y;
      size_t fit = size_t(std::max(1.0f, std::floor((room + 6) / 46.0f)));
      if (names.size() > fit) {
        const float with_more = std::floor((room + 6 - p.block_height(vw.mics_more, Face::Bold, 13, w, 16) - 4) / 46.0f);
        if (with_more >= 1.0f) fit = size_t(with_more);
      }
      return std::min(names.size(), std::min<size_t>(fit, compact ? 4 : 5));
    };
    float listen_y = sl_label - 18 - 32;
    float note_y = listen_y - 4 - 38;
    const float lvl_roomy = note_y - 30 - 23, lvl_short = sl_label - 18 - 38 - 30 - 13;
    const bool roomy = lvl_roomy - 17 - 6 >= list_y + 40 &&
                       (vw.fixed_mic || vw.test_source || list_rows(lvl_roomy, 23) >= list_rows(lvl_short, 16));
    if (!roomy) {
      note_y = sl_label - 18 - 38;
      listen_y = note_y + 4;
    }
    const bool box_shown = roomy || (vw.mt_run && !vw.mic_note_warn);
    const bool note_shown = roomy || !box_shown;
    // [3.7 T-CILA6] a short column while the test runs (the box in the note's band, the note under the list): the band is the box's own
    // height (32, was the note's 38) and the list starts 8 points higher, so the running note keeps its line under a one-row list in a
    // 1024x576 window as it had in the old (overflowing) 440-point column
    const bool short_run = !roomy && box_shown;
    if (short_run) {
      note_y = sl_label - 18 - 32;
      listen_y = note_y + 2;
    }
    const float bar_y = note_y - 30;
    const float lvl_label = roomy ? bar_y - 13 - 10 : bar_y - 13;
    const float list_gap = roomy ? 23 : 16;   // the list's bottom above the level label (short: the old 16)
    float y = short_run && !vw.fixed_mic && !vw.test_source ? list_y - 8 : list_y;   // the device list only (the note goes under it)
    float list_end = 1e9f;   // [T-CILA3 MT-3] the bottom of the microphone list (its rows and "more" line); none: the other branches
    if (vw.fixed_mic) {
      // one line for the input the Switch found (chosen automatically: USB first, then the headset jack)
      const Rect rr = Rect::xywh(x, y, w, 46);
      p.rect_filled(rr, 12, col::kRow);
      p.rect_stroke(rr, 12, 1.0f, col::kPanelBorder);
      paint_icon(p, ImVec2(rr.x0 + 22, rr.cy()), v.can_talk ? Icon::Mic : Icon::MicOff, 18, v.can_talk ? col::kGreen : col::kMuted);
      p.text(ImVec2(rr.x0 + 42, rr.cy()), Align::LeftCenter, Face::Bold, 16, col::kText, p.fit(vw.fixed_mic_name, Face::Bold, 16, rr.w() - 54));
      // [3.6 MIK-TEST] the test's line sits higher: a short window sets the hint a little tighter so it never runs into it
      const bool tight = p.block_height(vw.fixed_mic_hint, Face::Bold, 14, w, 19) > lvl_label - 22 - (y + 58);
      p.text_block(ImVec2(x, y + (tight ? 52 : 58)), vw.fixed_mic_hint, Face::Bold, tight ? 13 : 14,
                   vw.fixed_mic_warn ? col::kRedText : col::kMuted, w, false, tight ? 17 : 19);
    } else if (vw.test_source) {
      p.text_block(ImVec2(x, y), vw.test_text, Face::Bold, 14, col::kSoft, w, false, 19);
    } else {
      // the system default, then the devices the host listed (only while this board is open)
      const std::vector<VoiceMicRow>& names = vw.mics;
      const std::string& more = vw.mics_more;
      const float more_h = p.block_height(more, Face::Bold, 13, w, 16) + 4;
      // [3.6 MIK-TEST] down to the test's button (short: the level label). [3.7 T-CILA6] a short column with the test running measures the
      // list as it was before the test started (the 6 points of the narrower band and the 8 of the higher start go to the note under the
      // list, not to another row or the "more" line), so starting the test never changes which microphones are listed
      const float room = short_run ? lvl_label - 6 - list_gap - list_y : lvl_label - list_gap - y;
      size_t fit = size_t(std::max(1.0f, std::floor((room + 6) / 46.0f)));
      bool more_line = true;
      if (names.size() > fit) {   // a line for "more" ([3.6 MIK-TEST] none when not even one row would be left with it)
        const float with_more = std::floor((room + 6 - more_h) / 46.0f);
        if (with_more >= 1.0f) fit = size_t(with_more);
        else more_line = false;
      }
      const size_t shown = std::min(names.size(), std::min<size_t>(fit, compact ? 4 : 5));
      // [v3-voice2] the chosen microphone stays in sight: it takes the last row when the list is cut before it
      std::vector<size_t> order;
      for (size_t i = 0; i < shown; ++i) order.push_back(i);
      for (size_t i = shown; i < names.size(); ++i) {
        if (names[i].sel && !order.empty()) order.back() = i;
      }
      for (size_t i : order) {
        const Rect rr = Rect::xywh(x, y, w, 40);
        char id[24];
        std::snprintf(id, sizeof id, "voice_mic_%zu", i);
        const Hit h = hit(c, rr, id, v.enabled);
        const bool sel = names[i].sel;
        p.rect_filled(rr, 12, sel ? mix(col::kRow, col::kFocus, 0.18f) : (h.hovered ? col::kRowHover : col::kRow));
        p.rect_stroke(rr, 12, sel ? 2.0f : 1.0f, sel ? col::kFocus : col::kPanelBorder);
        if (sel) paint_icon(p, ImVec2(rr.x0 + 20, rr.cy()), Icon::Check, 16, col::kGreen);
        const std::string& label = names[i].label;
        p.text(ImVec2(rr.x0 + 38, rr.cy()), Align::LeftCenter, Face::Bold, 15, v.enabled ? col::kText : col::kMuted,
               p.fit(label, Face::Bold, 15, rr.w() - 50));
        if (h.focused) focus_ring(c, rr, 12);
        if (h.clicked && !sel) c.emit(UiActionKind::SetVoiceMic, 0, -1, names[i].name);
        y += 46;
      }
      if (names.size() > shown && more_line) p.text_block(ImVec2(x, y - 2), more, Face::Bold, 13, col::kFaint, w, false, 16);
      list_end = y - 6 + ((names.size() > shown && more_line) ? more_h : 0.0f);
    }
    // the level while the microphone is open (what the room hears: after the cleaning and "Senin sesin")
    // [3.6 MIK-TEST] the test's button on the label's line (right; short columns: right of the bar), the bar shows the test while
    // it runs, its box under the note
    // [T-CILA2 MT-4] the button text may shrink to 75 % (widgets.cpp): the button gets the width that 75 % needs (up to 72 % of the column)
    // when 58 % would cut it ("Denemeyi…" at 800 pt); wide columns are unchanged
    const float tb_w0 = std::min(w * 0.58f, std::max(150.0f, p.measure(Face::Bold, 15, vw.mt_button).x + 56));
    const float tb_need = p.measure(Face::Bold, 15 * 0.75f, vw.mt_button).x + 15 * 0.9f + 10 + 20 + 4;
    const float tb_w = std::max(tb_w0, std::min(w * 0.72f, tb_need));
    p.text(ImVec2(x, lvl_label), Align::LeftCenter, Face::Black, 15, col::kSoft,
           p.fit(c.T("Ses düzeyi", "Level"), Face::Black, 15, roomy ? w - tb_w - 8 : w));
    if (button(c, Rect::xywh(x + w - tb_w, roomy ? lvl_label - 17 : bar_y + 10 - 17, tb_w, 34), "voice_mic_test",
               vw.mt_on ? Btn::Outline : (vw.mt_can ? Btn::Nav : Btn::Off), vw.mt_on ? Icon::Close : Icon::Mic, vw.mt_button, 15)
            .clicked)
      voice_mic_test(c, vw);
    voice_level_bar(p, Rect::xywh(x, bar_y, roomy ? w : w - tb_w - 10, 20), vw, v);
    if (note_shown)
      p.text_block(ImVec2(x, note_y), vw.mic_note, Face::Bold, 14, vw.mic_note_warn ? col::kRedText : col::kMuted, w, false, 18);
    else if (!vw.mic_note.empty()) {
      // [T-CILA3 MT-3] short column, test running: the box took the note's band; the note goes under the microphone list when the
      // list left the room for it (the list never gives up a row for it: no room, no note, as before)
      const float nh = p.block_height(vw.mic_note, Face::Bold, 14, w, 18);
      // [3.7 T-CILA6] 8 points under the list, 10 above the level label (were 10 and 14; the texts stay apart)
      if (list_end + 8 + nh <= lvl_label - 10)
        p.text_block(ImVec2(x, list_end + 8), vw.mic_note, Face::Bold, 14, col::kMuted, w, false, 18);
    }
    if (box_shown && checkbox(c, Rect::xywh(x, listen_y, w, 30), "voice_mic_test_listen", v.mic_test && v.mic_test_listen, vw.mt_listen))
      voice_mic_test_listen(c, vw);
    // [v3-voice2] ruling 76: this device's microphone level, up to 200 %
    p.text(ImVec2(x, sl_label), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Senin sesin", "Your voice"));
    const int ng = slider(c, sl, "voice_mic_gain", v.mic_gain, !v.enabled, false, 200);
    if (ng >= 0) c.emit(UiActionKind::SetVoiceMicGain, ng);
    // [v3-voice2] ruling 72: the cleaning (each on by default)
    for (size_t i = 0; i < vw.boxes.size(); ++i) {
      const Rect br = Rect::xywh(x, cb_top + float(i) * cb_step, w, 30);
      if (checkbox(c, br, vw.boxes[i].id, vw.boxes[i].on, vw.boxes[i].label)) voice_box(c, vw.boxes[i]);
    }
  }

  // ---- 3. the push-to-talk key and button; [v3-voice2] the "Hep açık" toggle key
  {
    const Rect r = Rect::xywh(x0 + 2 * (cw + gap), top, cw, col_h);
    panel(c, r);
    const float x = r.x0 + kPad, w = cw - 2 * kPad;
    p.text(ImVec2(x, r.y0 + 34), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Bas-konuş tuşu", "Push-to-talk"));
    float y = r.y0 + 72;
    const float row_step = compact ? 70.0f : 76.0f;
    for (const VoiceBind& b : vw.binds) {
      p.text(ImVec2(x, y), Align::LeftCenter, Face::Black, 15, col::kSoft, b.label);
      const Rect br = Rect::xywh(x, y + 16, w, compact ? 46.0f : 52.0f);
      if (button(c, br, b.id, b.listening ? Btn::Yellow : Btn::Outline, b.icon, b.text, 18).clicked) voice_bind(c, vw, b);
      y += row_step;
      if (b.used) {
        p.text_block(ImVec2(x, y - 4), b.used_text, Face::Bold, 13.5f, col::kYellow, w, false, 18);
        y += 40;
      }
    }
    if (vw.glyphs) {   // [3.5 PS4-12] the PS4's lines name the buttons with shapes and chips: hint_block
      y += 2 + hint_block(p, ImVec2(x, y + 2), vw.ptt_hint, Face::Bold, 14, col::kMuted, w, 19) + 14;
      hint_block(p, ImVec2(x, y), vw.ptt_tip, Face::Bold, 14, col::kMuted, w, 19);
    } else if (!vw.ptt_tip_optional) {   // the Switch: the hint, then the ZL + ZR tip
      if (!vw.ptt_hint.empty()) {
        p.text_block(ImVec2(x, y + 2), vw.ptt_hint, Face::Bold, 14, col::kMuted, w, false, 19);
        y += 2 + p.block_height(vw.ptt_hint, Face::Bold, 14, w, 19) + 14;
      }
      if (!vw.ptt_tip.empty()) p.text_block(ImVec2(x, y), vw.ptt_tip, Face::Bold, 14, col::kMuted, w, false, 19);
    } else {   // a computer: the defaults, then the toggle tip where it leaves the Vazgeç button its room
      p.text_block(ImVec2(x, y + 2), vw.ptt_hint, Face::Bold, 14, col::kMuted, w, false, 19);
      y += 2 + p.block_height(vw.ptt_hint, Face::Bold, 14, w, 19) + 8;
      // [3.7 T-CILA6] the optional tip only where it fits in the column (the 960x540 minimum has no room for it under three keys)
      const float tip_h = p.block_height(vw.ptt_tip, Face::Bold, 14, w, 19);
      if ((!vw.cancel || y + 60 < r.y1 - 72) && y + tip_h <= r.y1 - 8)
        p.text_block(ImVec2(x, y), vw.ptt_tip, Face::Bold, 14, col::kMuted, w, false, 19);
    }
    if (vw.cancel) {
      if (button(c, Rect::xywh(x, r.y1 - 72, w, 50), "voice_bind_cancel", Btn::Nav, Icon::Close, c.T("Vazgeç", "Cancel"), 17).clicked)
        c.emit(UiActionKind::ControlsCancelListen);
    }
  }
}

}  // namespace blt2::ui::screens
