// app20/ui/screens/settings_view.h -- [3.6 I-EKRAN] the content of Ayarlar, shared by the desktop board (settings.cpp) and the phone /
// tablet-portrait board (mobile_boards.cpp draw_settings_mobile): which rows exist on this platform, their texts, values, options,
// enabled flags and actions. The layouts only place and size them. The Ses panel's one-line rows are a list both layouts walk, so a
// row added to `sound_rows` shows on both.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "ui/screens/common.h"

namespace blt2::ui::screens {

// one row of a panel: a label and its control
struct SettingRow {
  enum class Kind { Slider, OnOff, Seg } kind = Kind::OnOff;
  const char* id = "";
  std::string label;
  int value = 0;                          // Slider: 0..100; OnOff: 0 off / 1 on; Seg: the selected cell
  bool enabled = true;                    // Slider: false = dimmed (still movable, as the volume under "Ses: Kapalı")
  std::vector<std::string> options;       // Seg: the cells
  std::string caption;                    // a small line under the row ("1 Yumuşak tık · 2 Chip bip · 3 Tahta tık")
  std::function<void(Ctx&, int)> apply;   // the new value / cell / on-off
};

struct SettingsView {
  // Oyuncu
  std::string in_game_note;               // "Oyunun içinde: X. Oyun ç, ğ, ı, ö, ş, ü harflerini gösteremez."
  // Ses: "Ses" on/off beside the title, the volume, then the one-line rows
  SettingRow sound, volume;
  std::vector<SettingRow> sound_rows;     // Müzik, Efektler, Menü sesleri, (TEST) Ses seti
  // Ekran
  bool fullscreen_row = false;            // "Tam ekran" (never on a console or a phone / tablet)
  SettingRow fullscreen, fps, son_an;
  std::string filter_label;               // "Görüntü filtresi" (the Switch: "(dock)" / "(el)")
  std::vector<std::string> filter_names;
  std::vector<DisplayFilter> filter_kinds;
  int filter_sel = 0;
  bool filter_usable = false;
  uint32_t filter_grey = 0;               // [AND-15] cells this device cannot run
  std::string filter_status;
  ImU32 filter_status_col = 0;
  // Oyunları kaydet
  SettingRow replay_record;
  std::string replay_note;
  ImU32 replay_note_col = 0;
  // Kontroller
  const char* controls_note = nullptr;
  // [3.6 TURBO-AYAR, ruling 292] "Turbo bomba" (Kapalı / Açık) and its hint, in the Kontroller panel on every platform (PROPOSED texts)
  SettingRow bomb_turbo;
  std::string bomb_turbo_note;
  // the rows with a chevron and the quit button
  bool voice_row = false;                 // [v3-voice] "Sesli sohbet"
  std::string voice_sub;
  bool voice_sub_yellow = false;          // RV2-P1: this run's toggle holds the other mode
  Icon voice_icon = Icon::MicOff;
  bool own_key_row = false;               // [3.7 Z-ANAHTAR] "Spiker": the page of the player's own Claude key
  std::string own_key_sub;
  bool quit_row = false;                  // "Uygulamayı kapat"
};
SettingsView settings_view(const Ctx& c);
// [3.7 Y-OYUNFILTRE] only the filter_* fields: the in-game menu shows the same row (label, cells, greyed cells, status)
void settings_filter(const Ctx& c, SettingsView& v);
// a press on a filter cell `k` (greyed cells and the shown one do nothing)
void settings_pick_filter(Ctx& c, const SettingsView& v, int k);
// "Uygulamayı kapat": asks first while a match runs (Ayarlar opened from the Tab menu); `item_id` gets the focus back on Vazgeç
void settings_quit(Ctx& c, unsigned int item_id);

}  // namespace blt2::ui::screens
