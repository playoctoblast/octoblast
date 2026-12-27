// app20/ui/screens/settings_view.cpp -- [3.6 I-EKRAN] the shared content of Ayarlar (settings_view.h).
#include "ui/screens/settings_view.h"

#include <algorithm>
#include <cstdio>

#include "imgui_internal.h"
#include "ui/filter_shown.h"   // [3.6 B-DOKU-STANDART] the filter the row shows as selected
#include "ui/pad_hint.h"   // pad_only
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

SettingRow onoff_row(const Ctx& c, const char* id, const std::string& label, bool on, std::function<void(Ctx&, int)> apply) {
  SettingRow r;
  r.kind = SettingRow::Kind::OnOff;
  r.id = id;
  r.label = label;
  r.value = on ? 1 : 0;
  r.options = {c.T("Kapalı", "Off"), c.T("Açık", "On")};
  r.apply = std::move(apply);
  return r;
}

SettingRow slider_row(const char* id, const std::string& label, int value, bool enabled, std::function<void(Ctx&, int)> apply) {
  SettingRow r;
  r.kind = SettingRow::Kind::Slider;
  r.id = id;
  r.label = label;
  r.value = value;
  r.enabled = enabled;
  r.apply = std::move(apply);
  return r;
}

}  // namespace

// [3.7 Y-OYUNFILTRE] the "Görüntü filtresi" row: one source for Ayarlar > Ekran and the in-game menu's page (overlay/tab_menu.cpp)
void settings_filter(const Ctx& c, SettingsView& v) {
  const UiSettings& s = c.in.settings;
  const UiPlatform& pf = c.in.platform;
  // [v3-upscale] Görüntü filtresi (the Switch: the value of the current mode, docked or handheld)
  const UiDisplayFilter& df = c.in.display;
  v.filter_label = !pf.is_switch ? c.T("Görüntü filtresi", "Display filter")
                   : df.switch_docked ? c.T("Görüntü filtresi (dock)", "Display filter (docked)")
                                      : c.T("Görüntü filtresi (el)", "Display filter (handheld)");
  const uint8_t offered = df.offered | uint8_t(1u << unsigned(DisplayFilter::Standard));
  for (DisplayFilter f : {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx}) {
    if ((offered & (1u << unsigned(f))) == 0) continue;
    v.filter_kinds.push_back(f);
    v.filter_names.push_back(f == DisplayFilter::Standard ? std::string(c.T("Standart", "Standard")) : f == DisplayFilter::Xbrz ? "xBRZ" : f == DisplayFilter::Crt ? "CRT" : "HQx");
  }
  // [AND-15] a choice this device cannot run is greyed (filter_offer.h); a greyed saved choice is not applied: Standart
  const auto greyed = [&df](DisplayFilter f) { return ui_filter_greyed(df, f); };
  const DisplayFilter shown = ui_filter_shown(df);   // [3.6 B-DOKU-STANDART] the same source as Gelişmiş > "Doku yumuşatma"
  size_t grey_n = 0;
  for (size_t i = 0; i < v.filter_kinds.size(); ++i) {
    if (greyed(v.filter_kinds[i])) {
      v.filter_grey |= 1u << unsigned(i);
      ++grey_n;
    }
    if (v.filter_kinds[i] == shown) v.filter_sel = int(i);
  }
  v.filter_usable = df.available && v.filter_kinds.size() > 1 && grey_n + 1 < v.filter_kinds.size();
  v.filter_status_col = col::kSoft;
  if (df.checking) {
    const std::string secs = std::to_string(int(df.check_left_s + 0.999f));
    v.filter_status = s.language == Lang::En ? "Testing… " + secs + " s" : "Deneniyor… " + secs + " sn";
    v.filter_status_col = col::kYellow;
  } else if (!df.note.empty()) {
    v.filter_status = df.note.get(s.language);
    v.filter_status_col = df.note_warn ? col::kRedText : col::kGreen;
  } else if (!v.filter_usable) {
    v.filter_status = c.T("Görüntü filtreleri bu cihazda çalışmıyor.", "Display filters do not work on this device.");
  } else {
    v.filter_status = c.T("Piksel sanatını yumuşatır. Açınca 3 sn denenir; 59,5 FPS tutmazsa açılmaz.", "Smooths the pixel art. Tested for 3 s when turned on; not turned on below 59.5 FPS.");
  }
}

SettingsView settings_view(const Ctx& c) {
  const UiSettings& s = c.in.settings;
  const UiPlatform& pf = c.in.platform;
  SettingsView v;
  {
    const std::string in_game = s.player_name_in_game.empty() ? own_name(c.in) : s.player_name_in_game;
    v.in_game_note = std::string(c.T("Oyunun içinde:", "In the game:")) + " " + in_game + ". " +
                     c.T("Oyun ç, ğ, ı, ö, ş, ü harflerini gösteremez.", "The game cannot show ç, ğ, ı, ö, ş, ü.");
  }
  // task E (V21-SES) + [B1] Menü sesleri + [3.5 SES-AYRI-1] Müzik / Efektler; the TEST channel's "Ses seti (deneme)": the three candidate
  // sets to listen to and choose from (the live build has the one chosen set and no such row)
  v.sound = onoff_row(c, "sound", c.T("Ses", "Sound"), s.sound_on, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetSound, k); });
  v.volume = slider_row("volume", c.T("Ses seviyesi", "Volume"), s.volume, s.sound_on, [](Ctx& cc, int x) { cc.emit(UiActionKind::SetVolume, x); });
  v.sound_rows.push_back(slider_row("music_volume", c.T("Müzik", "Music"), s.music_volume, s.sound_on,
                                    [](Ctx& cc, int x) { cc.emit(UiActionKind::SetMusicVolume, x); }));
  v.sound_rows.push_back(slider_row("effects_volume", c.T("Efektler", "Effects"), s.effects_volume, s.sound_on,
                                    [](Ctx& cc, int x) { cc.emit(UiActionKind::SetEffectsVolume, x); }));
  v.sound_rows.push_back(onoff_row(c, "menu_sounds", c.T("Menü sesleri", "Menu sounds"), s.menu_sounds, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetMenuSounds, k); }));
  if (c.in.identity.is_test_build) {
    SettingRow r;
    r.kind = SettingRow::Kind::Seg;
    r.id = "menu_sound_set";
    r.label = c.T("Ses seti (deneme)", "Sound set (test)");
    r.value = std::clamp(s.menu_sound_set, 1, 3) - 1;
    r.enabled = s.menu_sounds;
    r.options = {"1", "2", "3"};
    r.caption = c.T("1 Yumuşak tık · 2 Chip bip · 3 Tahta tık", "1 Soft click · 2 Chip blip · 3 Wooden tick");
    r.apply = [](Ctx& cc, int k) { cc.emit(UiActionKind::SetMenuSoundSet, k + 1); };
    v.sound_rows.push_back(std::move(r));
  }
  // Ekran. [3.5 PS4-12] no "Tam ekran" on a console; [MUI-1] nor on a phone or a tablet (the system owns the window)
  v.fullscreen_row = !pad_only(pf) && !pf.mobile();
  v.fullscreen = onoff_row(c, "fullscreen", c.T("Tam ekran", "Fullscreen"), s.fullscreen != FullscreenMode::Off, [](Ctx& cc, int k) {
    const UiSettings& ss = cc.in.settings;
    cc.emit(UiActionKind::SetFullscreen, k == 0 ? int(FullscreenMode::Off) : int(ss.fullscreen == FullscreenMode::Off ? FullscreenMode::Borderless : ss.fullscreen));
  });
  v.fps = onoff_row(c, "fps", c.T("FPS sayacı", "FPS counter"), s.fps_counter_on, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetFpsCounter, k); });
  // [3.5 SONAN-35] the round-end clips of every player (the label "Son An" / "Last Moment" was approved by the owner, 24 Nov 2026)
  v.son_an = onoff_row(c, "son_an", c.T("Son An", "Last Moment"), s.son_an, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetSonAn, k); });
  settings_filter(c, v);   // [3.7 Y-OYUNFILTRE] Görüntü filtresi
  // [v22-replay] "Oyunları kaydet"; [v31 replaykeep] the count is no longer a choice: the app keeps the newest matches within a disk cap,
  // oldest deleted first (replay_store.h Retention; settings-file keys replay_keep_matches / replay_cap_mb)
  v.replay_record = onoff_row(c, "replay_record", c.T("Oyunları kaydet", "Record games"), s.replay_record, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetReplayRecord, k); });
  {
    char cap[24];
    if (s.replay_cap_mb >= 1000) std::snprintf(cap, sizeof cap, "%.4g GB", double(float(s.replay_cap_mb) / 1000.0f));
    else std::snprintf(cap, sizeof cap, "%d MB", s.replay_cap_mb);
    char rb[200];
    std::snprintf(rb, sizeof rb, c.T("Son %d oyun saklanır (en çok %s). En eskisi silinir; Kaydet'e bastıkların silinmez.", "The last %d games are kept (up to %s). The oldest is deleted first; ones you Keep stay."),
                  std::max(1, s.replay_keep), cap);
    v.replay_note = rb;
    v.replay_note_col = s.replay_record ? col::kSoft : col::kMuted;
  }
  // [CILA2-UI] CILAUI K3: no keyboard (a console, a phone): Parti Modu's sentence for P1 there, then the other two
  v.controls_note = pad_only(pf) || !pf.has_keyboard
                        ? c.T("1. kontrolcü P1'i oynatır. Başka bir kontrolcü takan bir sonraki oyuncu olur. Tuşları her oyuncu için ayrı ayrı değiştirebilirsin.",
                              "The 1st pad plays P1. Each extra pad is the next player. You can change the buttons for every player.")
                        : c.T("Klavye ve 1. kontrolcü P1'i oynatır. Başka bir kontrolcü takan bir sonraki oyuncu olur. Tuşları her oyuncu için ayrı ayrı değiştirebilirsin.",
                              "The keyboard and the 1st pad play P1. Each extra pad is the next player. You can change the buttons for every player.");
  // [3.6 TURBO-AYAR, ruling 292: switched on and off in the settings, active where the room allows it] the player's turbo bomb: holding the
  // bomb key repeats it where the room allows it (single player: always); no separate key (PROPOSED texts, ruling 289)
  v.bomb_turbo = onoff_row(c, "bomb_turbo", c.T("Turbo bomba", "Turbo bomb"), s.bomb_turbo, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetBombTurbo, k); });
  v.bomb_turbo_note = c.T("Bomba tuşunu basılı tutunca art arda bırakır (oda izin verirse).", "Hold the bomb key to drop again and again (if the room allows it).");
  // [v3-voice] the Sesli sohbet row
  const UiVoice& vo = c.in.voice;
  v.voice_row = vo.available;
  if (v.voice_row) {
    v.voice_icon = vo.enabled ? Icon::Mic : Icon::MicOff;
    if (!vo.enabled) v.voice_sub = c.T("Kapalı", "Off");
    else if (pad_only(pf)) {   // [v3-switch-voice] the Switch (and [3.5 PS4-11] the PS4): the controller only
      v.voice_sub = std::string(c.T("Açık · bas-konuş: ", "On · push-to-talk: ")) + vo.ptt_pad_label;
      if (!vo.can_talk) v.voice_sub = c.T("Açık · yalnız dinliyorsun (mikrofon yok)", "On · listening only (no microphone)");
    } else if (pf.has_keyboard) {
      v.voice_sub = std::string(c.T("Açık · bas-konuş: ", "On · push-to-talk: ")) + vo.ptt_key_label + " / " + vo.ptt_pad_label;
    } else {   // a phone / tablet: no push-to-talk keys to name
      v.voice_sub = c.T("Açık", "On");
    }
    // [v3-voice2] RV-E3: Ayarlar' saved choice (this run's toggle shows on the pill and the board's note)
    if (vo.enabled && voice_always_on_saved(vo)) v.voice_sub = c.T("Açık · hep açık", "On · always on");
    // RV2-P1: while this run's toggle holds the other mode the row says the mode in effect, in the yellow of the board's note (which also
    // says what the next start brings back), not the saved "bas-konuş" next to an open microphone
    v.voice_sub_yellow = vo.enabled && vo.always_on_override;
    if (v.voice_sub_yellow) v.voice_sub = vo.always_on ? c.T("Açık · şimdilik hep açık", "On · always on for now") : c.T("Açık · şimdilik bas-konuş", "On · push-to-talk for now");
  }
  v.own_key_row = c.in.own_key.available;   // [3.7 Z-ANAHTAR] (PROPOSED texts)
  if (v.own_key_row)
    v.own_key_sub = c.in.own_key.kept == OwnKeyKept::Here ? c.T("Kendi Claude anahtarın kayıtlı", "Your own Claude key is stored") : c.T("Kendi Claude anahtarını ekle", "Add your own Claude key");
  v.quit_row = quit_offered(c.in);   // G06 fix F2
  return v;
}

void settings_pick_filter(Ctx& c, const SettingsView& v, int k) {
  if (k < 0 || size_t(k) >= v.filter_kinds.size() || !v.filter_usable) return;
  if ((v.filter_grey & (1u << unsigned(k))) != 0 || k == v.filter_sel) return;
  c.emit(UiActionKind::SetDisplayFilter, int(v.filter_kinds[size_t(k)]));
}

void settings_quit(Ctx& c, unsigned int item_id) {
  if (c.in.back_to == AppState::MatchMenu) open_quit_confirm(c, true, item_id);
  else c.emit(UiActionKind::Quit);
}

}  // namespace blt2::ui::screens
