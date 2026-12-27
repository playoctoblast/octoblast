// app20/ui/ui_input.h -- SEAM HEADER 1 of 2 (owner: track A; B and C only ask for changes).
//
// The whole contract between the UI (ui/, track B) and everything else:
//
//     app/ + host/ + session/  --UiFrameInput-->  ui::draw()  --UiAction-->  app/ (AppState::apply)
//
//  * UiFrameInput is an IMMUTABLE per-frame snapshot. ui:: reads it, never writes it, and keeps no
//    pointer into it past the call. It is plain data (std::string / std::vector / std::array), so a
//    test can build any screen state by hand (ui_host does exactly that).
//  * UiAction is everything the UI can ask for. The UI never performs a side effect itself (no
//    network, no file, no process, no window call); it only returns actions. app/ applies them.
//  * Plain C++17. No SDL, libnx, ImGui or emulator types appear here, so this header is included by
//    ui/, app/, session/ and host/ alike (it is the only ui/ header the other layers may include).
//
// EVOLUTION RULE: adding a field with a default value or a new enumerator at the END is non-breaking
// and may be done by the owner of the layer that needs it, in a small commit that says so; renaming,
// reordering or removing needs the A owner. Always build designated-style (`x.field = ...`), never
// positional aggregate initialisation, so additive changes stay source compatible.
//
// WHO FILLS WHAT (the table is repeated in app20/README.md):
//   app/ (AppState::snapshot)  state, settings, identity, platform, lan, internet, advanced, party,
//                              controls, room, boot, match.kind, match.roster, problem, toasts,
//                              text_overrides, debug_cmds, bios, back_to
//   host/ (per frame)          timing, window, input, match.ds_rect, match.fps, match.emu_ms,
//                              match.input_delay_L, match.own_rtt_ms, match.paused, match.ram,
//                              match.ds_texture_*, match.ok_wait, match.leave_guard, room.input_delay_L (mirror of the
//                              session value)
//   session/ (ram_view::read)  match.ram (UiRamSnapshot) -- the host copies it in after RunFrame
//   ui/                        consumes everything, emits UiAction
//
// Strings: names, addresses, chat lines and technical details are plain UTF-8 std::string. Texts that
// the APP composes from state (problem cards, toasts, chat system lines, error reasons) arrive
// bilingual as UiText so a language switch applies at once. Static board labels ("Oyuncular", "Boş
// yer", "OYUNA BAŞLA", ...) live in ui/ (track B's own TR/EN table), not here.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace blt2 {

constexpr int kMaxPlayers = 8;  // every mode: rooms, party, HUD rows

// ───────────────────────────────────────────── basics ─────────────────────────────────────────────

enum class Lang : uint8_t { Tr, En };

// A message in both languages (the U2 launcher's `Txt`).
struct UiText {
  std::string tr;
  std::string en;
  UiText() = default;
  UiText(std::string t, std::string e) : tr(std::move(t)), en(std::move(e)) {}
  static UiText same(const std::string& s) { return UiText(s, s); }  // names, numbers, addresses
  const std::string& get(Lang l) const { return (l == Lang::En && !en.empty()) ? en : tr; }
  bool empty() const { return tr.empty() && en.empty(); }
};

enum class PlatformKind : uint8_t { Mac, Windows, Linux, Switch, Ps4, Android, IOS };   // [AND-OS] Android appended (values of the others unchanged)
                                                                                         // [IOS-OS] IOS appended (iPhone / iPad)

struct UiPlatform {
  PlatformKind kind = PlatformKind::Mac;
  bool is_switch = false;         // pad-only, 1280x720 compact variant, no Select-to-menu keyboard hints
  bool is_windows = false;        // firewall note on the LAN screen, firewall problem card
  bool is_macos = false;          // Local Network permission chips
  bool can_host_lan = true;       // the Switch: its in-process LAN server (ruling 69 F4; BLT2_SWITCH_LAN_HOST ON
                                  // since v3 stage 5 / console C3). FALSE (a "nolanhost" NRO; before 3.0 every Switch,
                                  // PLAN 8.1 ruling 37): "Oda kur" (LAN) is drawn greyed out with a short note
  bool can_host_internet = true;  // the Switch: AppConfig::console_inet_host (ruling 69 F3; BLT2_SWITCH_INET_HOST ON since
                                  // v3 stage 4). FALSE (a "noinethost" NRO, B2-F1 polish 2): the internet "Oda Kur" is
                                  // greyed out with the same kind of note
  bool can_open_folder = true;    // desktop only ("Klasörü aç")
  bool online_party = true;       // [v3-r-app] V3-SWPARTY C1: the Parti board can take its players into a room (desktops;
                                  // the Switch with AppConfig::console_online_party; C2 draws the button from it)
  bool has_keyboard = true;
  bool has_mouse = true;
  bool has_touch = false;
  bool can_local_play = true;     // [AND-OS, additive] Parti Modu / Tek Oyunculu: false on Android (phones AND tablets; rulings s24, s49):
                                  // the home screen draws no such card and the app refuses the entry. true everywhere else
  bool can_export_video = true;   // [AND-OS, additive] "Videoya çevir": not on the consoles ([3.7 P-TELEFON] phones too: ruling 419). The replay board's can_export
                                  // already carries it; the flag lets other screens ask the platform directly
  bool can_wireless = false;      // [v3.1 LDN-7, additive] the Switch's local wireless (LDN, host/switch/ldn/ldn_ui.h fills it
                                  // per frame): LAN'da Oyna shows the "Wi-Fi | Kablosuz (yalnız Switch)" selector; false on
                                  // the desktops (no visible change there)
  bool can_take = false;         // [BOT-1, additive] this build takes computer seats (BLT2_TAKEOVER and can_spectate): "Yerine geç"
  bool can_spectate = false;      // [SEY-9, additive] this build can watch a room (the host gave the app a spectator link and a watch
                                  // identity: today the desktops): the room rows draw "İzle". false = no button (the Switch, the phones,
                                  // until their hosts take it: SEY-10 / KI-8-6)
  // [3.5 YEREL-AD, additive] a way to type text here: the desktops' keyboard, the Switch's system keyboard, the phones' soft keyboard.
  // false on the PS4 (no text-entry path yet): the guests' rename action is not offered there, they keep "Oyuncu N"
  bool text_entry = true;
  // [3.5 SEC-8, additive] the host can put text on a clipboard (every platform but the PS4): the room code's "Kopyala"
  bool clipboard = true;
  bool can_vibrate = true;        // [3.7 Q-IOS3, additive] false on an iPad: Kontroller leaves out «Dokununca titreşsin»
  bool mobile() const { return kind == PlatformKind::Android || kind == PlatformKind::IOS; }   // [IOS-OS] phones and tablets: touch layouts, the touch controller, no window chrome
};

// ───────────────────────────────────────────── states ─────────────────────────────────────────────

// U3_PLAN 2: Home -> {Party | Lan | Internet | Settings | Advanced | Controls} -> Room -> Booting ->
// Match <-> MatchMenu -> Room | Home. "Oyuna başla"/BAŞLAT creates the EngineSession in the same window.
enum class AppState : uint8_t {
  Home,
  Party,       // "Bu Bilgisayarda Oyna"
  Lan,
  Internet,
  Settings,    // Ayarlar
  Advanced,    // Gelişmiş (IP ile Bağlan lives here)
  Controls,    // Kontroller (also reachable from the Tab menu; Back returns to MatchMenu)
  Room,        // the lobby room (Oda), LAN or internet
  Booting,     // session created, boot fast-forward / auto-battle walk: window shows the room, "Açılıyor…"
  Match,       // DS game visible, panels + tags + toast around it
  MatchMenu,   // Match + the Tab menu open (multiplayer keeps running behind it)
  Replays,     // [v22-replay, additive] "Tekrarlar": the recorded matches (UiFrameInput::replay.list); a replay plays in Match
  Setup,       // [v3-pub, additive] "Kurulum": the first run of a v3 build (own ROM; [E-FREEBIOS] no BIOS), also from Gelişmiş
  Voice,       // [v3-voice, additive] "Sesli sohbet": voice chat settings (from Ayarlar; never from the Tab menu, whose own
               // voice rows stay inside the menu so a room match keeps running)
  Events,      // [3.5 EVT-UI, additive] "Etkinlikler": the event calendar of the internet server (UiFrameInput::events)
  Leaders,     // [3.7 W-LIDER, additive] "Liderlik Tablosu": the internet server's leaderboard (UiFrameInput::stats)
  Servers,     // [3.7 X-MASTER, additive] "Sunucular": the master's server list and a server's password (UiFrameInput::servers)
  OwnKey,      // [3.7 Z-ANAHTAR, additive] "Spiker": the player's own Claude key (from Ayarlar; UiFrameInput::own_key)
};

inline bool is_session_state(AppState s) {
  return s == AppState::Booting || s == AppState::Match || s == AppState::MatchMenu;
}

// ───────────────────────────────────────────── frame ──────────────────────────────────────────────

struct UiTiming {
  double time_s = 0;     // monotonic seconds since process start (animations: spinner, toast fade, 10 s LAN empty state)
  float dt_s = 1.0f / 60.0f;
  uint64_t frame = 0;
};

struct UiWindow {
  int fb_w = 1280;           // framebuffer pixels: what ImGui draws into. The UI works in these pixels.
  int fb_h = 720;
  float dpi_scale = 1.0f;    // framebuffer pixels per OS-window point (Retina = 2). The U2 widescreen rule
                             // (s = clamp(min(W/1280, H/800), 1, 2), narrow < 1180, compact < 760) is applied
                             // to W = fb_w / dpi_scale, H = fb_h / dpi_scale, then drawn at s * dpi_scale.
  bool fullscreen = false;
  bool focused = true;
  float kb_inset_px = 0;     // [MUI-1, additive] the soft keyboard's height over the bottom of the window, framebuffer pixels
                             // (0 = hidden or none); the mobile room chat lifts itself over it
};

// [MUI-1] The window's framebuffer-pixels-per-dp. The desktop hosts measure it as framebuffer / window size; on Android SDL reports
// the window in pixels too (ratio 1), so the platform entry point hands the display density over (ui_mobile_state().density) and it
// is used while the window itself claims 1.
inline float ui_dpi(const UiWindow& w);

enum class InputDevice : uint8_t { Keyboard, Mouse, Pad, Touch };

// [MUI-2] The on-screen touch controller of a mobile platform. Kontroller > "Dokunmatik tuşlar": Otomatik = it hides while a pad is
// connected (the pad is P1), Hep açık = it stays (touch is P1, pads start at P2), Kapalı = never drawn (pads only). Touch input is
// always player 1. The values are the persisted order (settings key "touch_mode": 1 = Hep açık, 2 = Kapalı; Otomatik is not written).
enum class TouchMode : uint8_t { Auto = 0, Always = 1, Off = 2 };
// The buttons of the touch controller (the order is the bit index of UiTouchPad::down).
enum class TouchBtn : uint8_t { Bomb = 0, Stop, Talk, Y, R, L, Count };

// [MUI-2] Host -> UI: what the fingers are doing on the controller right now (pressed look, the stick knob). Filled by the
// host's touch router on a mobile platform; every other host leaves it empty.
struct UiTouchPad {
  uint8_t down = 0;     // bit (1 << TouchBtn) while a finger holds that button
  bool stick = false;   // a finger holds the stick
  float sx = 0, sy = 0; // the knob's offset from the ring's centre, in ring radii (|v| <= 0.55)
  // [3.7 T-DPAD, Q-CUBUK, additive] the floating stick ("Yön tuşu: Serbest"): its ring's centre as an offset from the fixed ring's centre, in
  // fixed ring radii, held or at rest (sx, sy are then the knob's offset in the FLOATING ring's radii, |v| <= 1)
  bool pivot = false;
  float px = 0, py = 0;
  bool placed = false;  // [Q-CUBUK] the ring is where a finger put it (false: at its start place)
  uint8_t dirs = 0;     // [Q-CUBUK] the directions that are sent (touch_pad.h kStick*)
  bool drag = false;    // [Q-CUBUK] the held finger follows «kaydırma» (a TEST app's trial variant): px, py are the finger, no ring is drawn
};

struct UiInputInfo {
  InputDevice last_device = InputDevice::Mouse;  // picks glyphs/hints: "Tab: menü" vs "− basılı tut"
  int pads_connected = 0;
  // [3.7 Q-TABLETKOL, additive] ruling 450: touch is player 1 although controllers are connected (every one plays a guest, or the player chose touch
  // on the Parti board). The app decides it (AppMachine::touch_holds_p1); false everywhere but on a phone / tablet.
  bool touch_p1 = false;
  float menu_chord_progress = 0;  // 0..1: hold Select/− for 0.6 s in a match (draw a ring); 0 = not held
  bool quit_chord = false;        // [SW-A2, additive] one frame: the Switch host's − held 0.6 s on Ana ekran -> the quit card
  bool handheld_merge = false;    // [v3.1 SWPARTY, additive] C3b: the Switch host sees the Joy-Cons on the console (Handheld)
                                  // AND a controller on No1 connected; SDL's pad 0 reads both, so both drive P1. The Parti
                                  // board shows a hint (host/switch/swparty.h)
  UiTouchPad touch;               // [MUI-2, additive] the touch controller's live state (Android host)
  // [3.5 KUCUK-2, ruling 239, additive] the "Patlatma skorları" shortcut (app/matris_keys.h): one frame true when the host saw L3 (a pad's left
  // stick click) or the key; whether the card opens is the UI's decision (only while dead, between rounds, for a watcher / replay).
  bool matris_shortcut = false;
  bool matris_pad = true;         // L3 is free on this device (no player's pad binding / push-to-talk uses it): the button's hint says "L3"
  std::string matris_key = "K";   // the keyboard key's label; empty = the player bound it, the key shortcut is off
  // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's hide / show shortcut (app/sonan_keys.h): one frame true when the host took the key or the pad button
  // (never the game's); the UI hides the board, or brings it back (Son An only: nothing else listens). The two names say what does it on this
  // device now ("" = off: the player bound that key / button to something else): the pad button's label ("R3" for the right stick's click, else its
  // name on Kontroller) and the keyboard key's label (its SDL scancode name).
  bool sonan_hide_shortcut = false;
  std::string sonan_hide_pad = "R3";
  std::string sonan_hide_key = "H";
  // [3.7 Y-MOBIL, additive] PS-SIMGE-MASAUSTU: the pad pressed last is a PlayStation pad (SDL_GameControllerGetType: 3 = PS3, 4 = DualShock 4,
  // 5 = DualSense; 0 = any other). With last_device == Pad the hints draw its buttons (ui/pad_hint.h ps_pad). The PS4 app leaves it 0
  // (its platform already draws them).
  uint8_t pad_ps = 0;
  // [3.7 Q-KOL, additive] H-474: the letters and the menu button of the pad pressed last when it is no PlayStation pad (host/common/input_kind.h
  // pad_words): 0 = Xbox letters, the menu button's name not known; 1 = Xbox One / Series; 2 = Nintendo (A right, B bottom); 3 = Xbox 360
  uint8_t pad_family = 0;
  // [3.7 T-CILASON 3, additive] what is the game's A for player 1: the pad button he chose on Kontroller (SDL's name) with its label there, and the
  // keyboard key's label (ui/pad_hint.h game_a_name; "Devam etmek için …")
  std::string game_a_pad = "b";
  UiText game_a_pad_label;
  std::string game_a_key;
};

// "TEST 2.0 · id" pill, Gelişmiş identity/save-location lines, Hakkında.
struct UiIdentity {
  std::string app_title = "Bomberman Land Touch! 2 TEST";
  std::string version = "2.2.0";
  std::string build;               // [3.5 SURUM-YAZI, additive] the build number beside the version on the main screen ("3.5 (1234)"); empty = the
                                   // number compiled into the UI (ui/build_stamp.h); ui_host sets a fixed one so its pictures do not move per commit
  bool is_test_build = true;       // a TEST app is never mistaken for the live one
  std::string net_layer;           // [CLEAN-TAK-2, additive] R-3: "clean" | "old" (the WM layers A/C of a real app build); "" = not known, no mark
  int default_lobby_port = 26790;  // the build's default lobby/relay port (TEST 26790, Canlı 26700; app/ fills it)
  std::string short_id;            // first 8 hex of the room identity ("73ee1ba6")
  std::string long_id;             // full identity line (Gelişmiş)
  std::string mac;                 // guest MAC shown under Gelişmiş
  std::string data_dir_display;    // save/settings folder, home shortened to ~ (storage display_path)
  std::string data_reason;         // "translocated" | "bundle_has_no_saves" | ... (storage Reason::code)
  std::string logs_dir_display;
  // [v3 polish 1, additive] the public v3 channel ("Octoblast", app/app_api.h kPublicBrand): the boards draw its word mark
  // and Hakkında says it is an unofficial fan project. false = the 2.x names and art, unchanged.
  bool public_brand = false;
};

// ─────────────────────────────────────────── settings ─────────────────────────────────────────────

enum class FullscreenMode : uint8_t { Off, Borderless, Exclusive };  // Exclusive: Gelişmiş option only

// [v3-upscale, additive] Ayarlar > Ekran "Görüntü filtresi" (ACIK_ISLER V3-UPSCALE, PLAN 8.1 rulings 48 and 56): a
// pixel-art scaling filter the host runs on the GPU over the two finished 256x192 DS screens. Presentation only: the
// game, lockstep and the network identity never see it, so players with different filters share a room. Standard =
// today's nearest scaling. Hqx = hq2x/hq3x/hq4x (filled in after the first cut; docs/V3_UPSCALE.md section 8).
enum class DisplayFilter : uint8_t { Standard, Xbrz, Crt, Hqx };
inline constexpr int kDisplayFilterCount = 4;

// [v3.1 B10, additive] the server's summary of a room's last match (app_api.h MatchLcap), as the boards show it
struct UiLcapAdvice {
  bool present = false;
  int rec_l = 5;                    // the recommended ceiling (L 2..9; ms = (L * 50 + 1) / 3)
  int slow_pct = 0;                 // the share of the match the room ran slow
  std::string cause;                // "none" | "ceiling" | "link" | "player" | "network" | "hiccup"
  std::vector<std::string> names;   // the players of "link" / "player" (one or two)
  bool late_fill = false;           // B15 late fill was on: the room did not wait for the late player
  UiText text;                      // the sentence the boards show (app/ composes it: names, Turkish suffixes)
};

struct UiSettings {
  std::string player_name;          // as typed (UTF-8, <= 10 characters, Turkish letters allowed)
  std::string player_name_in_game;  // the ASCII form the game accepts (ui::runner_name): "Oyunun içinde: Ayse"
  Lang language = Lang::Tr;
  FullscreenMode fullscreen = FullscreenMode::Off;
  bool name_tags_on = false;        // Tab menu "İsim etiketleri", remembered; OFF by default (user decision 20 Oct 2026: nothing over the bombers unless asked)
  bool fps_counter_on = false;      // Tab menu + Ayarlar "FPS sayacı", remembered (SPEC item 6)
  bool sound_on = true;             // Tab menu "Ses"
  // Gelişmiş technical options (a board may omit controls it does not draw)
  bool texture_smoothing = false;
  bool auto_battle_menu = true;     // auto_enter_battle_lobby
  int lobby_port = 0;               // 0 = the build's default (UiIdentity::default_lobby_port: TEST 26790, Canlı 26700)
  // İnternetten Oyna: the player types the address once and saves it with Kaydet; NO address ships
  // in the source. Accepted forms: IP, IP:port, host, host:port.
  std::string server_address;       // normalised "host:port" as saved ("" = none)
  bool server_saved = false;        // server_address is non-empty
  std::string last_ip;              // last "IP ile Bağlan" address
  std::string room_name;            // the name a new room gets (custom or "<Ad>'in odası")
  bool room_name_is_auto = true;
  // [task E, additive] V21-SES: game volume 0..100 (Ayarlar "Ses seviyesi", Tab menu "Ses" left/right). Applied by
  // the host to the samples only (session/audio_gain.h): game, lockstep and pacing never see it.
  int volume = 100;
  // [3.5 SES-AYRI-1, additive] Ayarlar > Ses "Müzik" / "Efektler" 0..100: the game's music and its effects, scaled in the core's
  // mixer on this device only (never seen by the game, a set or a recording); the game volume above multiplies both
  int music_volume = 100;
  int effects_volume = 100;
  // [3.5 KUCUK-2, additive] Gelişmiş > "Yetişme payı": the highest level of the catch-up's cushion on this device, 2 (default) | 4
  // ([KUCUK-3] or 0 | 1)
  int late_cushion_max = 2;
  // [3.6 C-PAY-ODA, additive] the room's "Yetişme payı" while this device sits in a room that set a number (0 | 1 | 2 | 4): Gelişmiş
  // notes that the room's value is in force; -1 = none ("Oyuncu", no room, an older server)
  int late_cushion_room = -1;
  // [B1, additive] Ayarlar "Menü sesleri": a short sound on focus change, confirm and back in the menus (never in a match's own
  // buttons). Played by the host with the game volume; the TEST channel's Ayarlar also offers the candidate sets 1..3.
  bool menu_sounds = true;
  int menu_sound_set = 1;
  // [3.5 SONAN-35, additive] Ayarlar "Son An": the round-end clips of every player (on by default in every mode; ruling 161)
  bool son_an = true;
  bool bomb_turbo = false;   // [3.6 TURBO-AYAR] Ayarlar "Turbo bomba": holding the bomb key repeats it where the room allows it (default off)
  // [v22-replay, additive] Ayarlar "Oyunları kaydet" (room and party matches are recorded) and "Saklanacak oyun sayısı"
  bool replay_record = true;
  int replay_keep = 5;              // [v31 replaykeep] how many automatic replays are kept (the app fills the effective count; Kalıcı ones always)
  int replay_cap_mb = 2000;         // [v31 replaykeep] ... and the most MB they may take together (shown read-only in Ayarlar)
  // [v3.1 LCAP + B10, additive] the "Oda kur" panel: the key-delay ceiling the next room gets (L 2..9, rulings 93, 111), and the
  // last match summary of a room this device hosted (shown next to the stepper, never selected by itself)
  int room_lcap_l = 5;
  UiLcapAdvice lcap_last;
  int room_cush = -1;   // [3.6 C-PAY-ODA] the "Oda kur" panel's "Yetişme payı" for the next room: -1 = Oyuncu, 0 | 1 | 2 | 4
  int room_turbo = 0;   // [3.6 TURBO-BOMBA] the "Oda kur" panel's "Turbo bomba" for the next room: 0 = Kapalı, else Açık
  // [MUI-2, additive] Kontroller > "Dokunmatik tuşlar" (mobile): the mode and "Dokununca titreşsin". Not used off mobile.
  TouchMode touch_mode = TouchMode::Auto;
  bool touch_haptic = true;
  int touch_dpad = 0;   // [3.7 T-DPAD, additive] "Yön tuşu": 0 Sabit (the default, ruling 359), 1 Serbest (the floating stick)
};

// ──────────────────────────────────────── rooms and members ───────────────────────────────────────

enum class RoomMode : uint8_t { Lan, Internet };

enum class MemberKind : uint8_t { Human, Bot };

// Lobby net_state: "lobby" | "connected" | "stalled" | "gone" (relay view; blt2-net LobbyPlayer).
enum class MemberConn : uint8_t { Lobby, Connected, Slow, Gone };

enum class InputKind : uint8_t { Unknown, Keyboard, Pad };

// One seat of the 8. Used by the room cards, the match roster and the party list.
struct UiMember {
  bool present = false;      // false = "Boş yer"
  // 0..7 = the LOBBY slot (room cards, chat, voice seats). [v3.1 NAME-SEAT] It is NOT the bomber: the game draws bomber
  // aid n in colour n (HUD seat n), and in a room the aids follow the order in which the stations associated, which
  // need not be the slot order (live 3.0, 6 Nov: slot 6 = aid 1). The match roster is indexed by seat (UiSeatMap).
  int slot = 0;
  std::string name;
  bool is_host = false;      // crown + "Kurucu"
  bool is_me = false;        // "(sen)"
  bool ready = false;        // "Hazır" chip (joiner's optional ready mark)
  MemberKind kind = MemberKind::Human;  // lobby rooms: always Human; the match overlay gets "CPU" from RAM (UiRamSlot::kind)
  MemberConn conn = MemberConn::Lobby;  // connected/slow/gone in a match (K1: Gone = "koptu")
  // [3.5 VI-1, additive] with conn == Gone: the player LEFT on purpose ("Odadan çık"; LobbyPlayer.gone_why "left"): the UI says
  // "çıktı" / "Odadan çıktı" instead of "koptu" / "Bağlantı koptu". false = the connection was lost (or the server does not say).
  bool left = false;
  bool outside = false;      // [3.7 X-GIRIS, additive] with conn == Gone: the running match opened without this member: "Oyun dışı"
  int rtt_ms = -1;           // per-member RTT; -1 = unknown (PLAN 8.1 ruling 37: additive lobby field; own ping from wmnet)
  InputKind input = InputKind::Unknown;  // "Klavye"/"Kontrolcü" line; remote cards stay hidden until the protocol carries it
  // [v22-party, additive] V22 online party: a local player of the device seated at `owner_slot` (LobbyPlayer::owner_slot;
  // ready / conn mirror the owner); -1 = a real player. Its OK mark is not shown (it decides nothing: S1-1)
  int owner_slot = -1;
  // [v3.1 NAME-SEAT, additive] the DS aid the server reported for this member in the running match (LobbyPlayer.aid,
  // 0..7), -1 = not reported (before the relay seated it, outside a match, a server before 3.1)
  int aid = -1;
  // [v3.1 B9, additive] the relay's "this player slows the room" mark (LobbyPlayer.slow): 0 = none, 1 = the room waits for
  // this player now and then, 2 = often. Judged from who leaves the sets late, not from the ping. Shown to everybody
  // (side panel); the player himself also gets a short notice (toast.cpp).
  int slow = 0;
  // [3.5 ODA-YETKI, additive] the owner may hand the room to this member (UiRoom::can_transfer and a real player whose device may lead a
  // game); false everywhere else
  bool can_own = false;
};

// [v3.1 NAME-SEAT] Which lobby slot plays which bomber in a match. A "seat" is the DS aid: the bomber the game draws
// in colour `seat`, its HUD place, the index of UiRamSnapshot::slot, UiOkWait::mark and UiMatch::roster. The lobby
// slot is UiMember::slot (room cards, chat lines, UiVoice::seats). Use these two functions for any per-player data that
// must meet the right bomber (the panel, name tags, the match report card, latency warnings, the "Son An" board):
//   aid_for_slot(slot)  the seat of the member in lobby slot `slot`, -1 = not seated (no such member)
//   slot_for_aid(aid)   the lobby slot of the member playing seat `aid`, -1 = nobody (a CPU, an empty seat)
// from_server: at least one seat came from the server (LobbyPlayer.aid). Without any (a server before 3.1, single
// player, party, replays) the map is seat = slot, the behaviour before 3.1.
struct UiSeatMap {
  std::array<int8_t, kMaxPlayers> seat_of_slot{{-1, -1, -1, -1, -1, -1, -1, -1}};
  std::array<int8_t, kMaxPlayers> slot_of_seat{{-1, -1, -1, -1, -1, -1, -1, -1}};
  bool from_server = false;
  int aid_for_slot(int slot) const { return slot >= 0 && slot < kMaxPlayers ? seat_of_slot[size_t(slot)] : -1; }
  int slot_for_aid(int aid) const { return aid >= 0 && aid < kMaxPlayers ? slot_of_seat[size_t(aid)] : -1; }
};

// [v3.1 NAME-SEAT] The seat map of the members by lobby slot (UiRoom::members): a member's server aid (0..7, the first
// member naming an aid keeps it) is its seat. When no member has one, every member sits at its own slot (seat = slot,
// as before 3.1). Otherwise a member without an aid (not seated yet) takes its own slot's seat if that is free, else
// the lowest free seat; this guess lasts until the server names its aid (the next lobby poll, ~1 s).
inline UiSeatMap seat_map_of(const std::array<UiMember, kMaxPlayers>& by_slot) {
  UiSeatMap m;
  for (int s = 0; s < kMaxPlayers; ++s) {
    const UiMember& mem = by_slot[size_t(s)];
    if (!mem.present || mem.aid < 0 || mem.aid >= kMaxPlayers || m.slot_of_seat[size_t(mem.aid)] >= 0) continue;
    m.seat_of_slot[size_t(s)] = int8_t(mem.aid);
    m.slot_of_seat[size_t(mem.aid)] = int8_t(s);
    m.from_server = true;
  }
  for (int pass = 0; pass < 2; ++pass) {   // 0: own slot's seat when free, 1: the lowest free seat
    for (int s = 0; s < kMaxPlayers; ++s) {
      if (!by_slot[size_t(s)].present || m.seat_of_slot[size_t(s)] >= 0) continue;
      int seat = -1;
      if (pass == 0) {
        if (m.slot_of_seat[size_t(s)] < 0) seat = s;
      } else {
        for (int k = 0; k < kMaxPlayers && seat < 0; ++k)
          if (m.slot_of_seat[size_t(k)] < 0) seat = k;
      }
      if (seat < 0) continue;
      m.seat_of_slot[size_t(s)] = int8_t(seat);
      m.slot_of_seat[size_t(seat)] = int8_t(s);
    }
  }
  return m;
}

// [v3.1 NAME-SEAT] The members re-indexed by seat (UiMatch::roster): roster[seat] = the member of slot_for_aid(seat),
// its UiMember::slot still the lobby slot.
inline std::array<UiMember, kMaxPlayers> roster_by_seat(const std::array<UiMember, kMaxPlayers>& by_slot, const UiSeatMap& m) {
  std::array<UiMember, kMaxPlayers> r{};
  for (int seat = 0; seat < kMaxPlayers; ++seat) {
    const int s = m.slot_for_aid(seat);
    if (s >= 0) r[size_t(seat)] = by_slot[size_t(s)];
  }
  return r;
}

// A row of a room list (LAN, İnternet, "IP ile Bağlan" results).
struct UiRoomRow {
  std::string room_id;
  std::string server_addr;   // "ip:port" of the lobby that lists it; JoinRoom echoes it back
  std::string name;
  std::string host_name;
  int players = 0;
  int max_players = 8;
  bool in_game = false;      // "Oyun sürüyor"
  bool compatible = true;    // false: another net_proto -> "Farklı sürüm"
  float rtt_ms = -1;         // -1 unknown; dot + word: <= 50 İyi, <= 150 Orta, else Zayıf
  RoomMode mode = RoomMode::Lan;
  bool supports_party = false;   // [v22-party, additive] RoomSummary::supports_party(): the server seats local players
  int l_max = -1;                // [v3.1 LCAP, additive] the room's key-delay ceiling (L); -1 = not reported (an older room/server)
  bool wireless = false;         // [v3.1 LDN-7, additive] a Kablosuz (LDN) room: the "Kablosuz" badge; no ping (no RTT before
                                 // Connect), so the quality column shows link_level as bars instead
  int link_level = -1;           // [v3.1 LDN-7, additive] LDN signal 0..3 from the scan; -1 = none to show (this console's own room)
  // [SEY-9, additive] spectators (RoomSummary::supports_spectate / spectators / spectators_max): a watchable room shows "İzle"; the button
  // is grey while the room's watch seats are full. spectators_max <= 0 = unknown (the button shows, the server decides).
  bool watchable = false;
  int spectators = 0;
  int spectators_max = 0;
  int match_age_s = -1;          // the running match's age (the estimate on the question card); -1 = unknown
  // [BOT-1, additive] RoomSummary::supports_takeover / com_seats: the running match has free computer seats a newcomer may take
  // at the next round start ("Yerine geç", shown only where UiPlatform::can_take)
  bool takeable = false;
  int com_seats = 0;
  int free_seats = 0;            // [GEC-1, additive] RoomSummary::free_seats: the empty seats ("· N boş yer"; a newcomer goes there first)
  UiText take_label, take_seats;   // app/strings.h take_button(), take_row_seats(n): the button and the host line's tail
  // [3.5 SEC-8, additive] a private room (RoomSummary::is_private): the list shows a lock and "Özel oda" instead of the name (the server
  // already hid it: `name` / `host_name` are its placeholders); Katıl asks for the code
  bool is_private = false;
  // [3.7 P-LANCAST, additive] a LAN room cast to this internet server (ListCasts): watch only; the join button's place shows the label
  // "Yerel oda" (never a join, never "Yerine geç")
  bool cast = false;
  bool watch_full() const { return spectators_max > 0 && spectators >= spectators_max; }
};

struct UiChatLine {
  bool system = false;       // system lines are already rewritten into plain Turkish/English by app/
  int slot = -1;             // author seat for the colour; -1 = unknown/system
  std::string author;
  UiText text;               // chat: same text in both; system: translated
};

enum class RoomPhase : uint8_t {
  Lobby,      // waiting; host: OYUNA BAŞLA enabled with >= 2 members; joiner: Hazırım toggle
  Starting,   // StartGame sent: "AÇILIYOR…" (button off)
  InMatch,    // a match is running in this room (reached while the session is Booting/Match)
};

// [v3.1 B13] Ölüler Bahsi: the picks of the running match as the room's server lists them (RoomDetail::bets). `slot` = the
// bettor's LOBBY slot, `pick` = the DS aid (seat) it picked, `pts` = the players alive when it picked, `rnd` = the round key
// (UiKarne::round_key). Picks of the two newest rounds of every slot are listed, in the order they were made.
struct UiBet {
  int slot = 0;
  int pick = 0;
  int pts = 1;
  uint32_t rnd = 0;
  // [3.6 D-KAHIN, additive] the game tick of the round at which the pick was made on the picker's device (UiKarne::round_tick, 1..):
  // the 5-second rule's input (ui/bahis.h bahis_late), the same number on every device because it travels with the pick. 0 = unknown
  // (a pick of an older app, or a server that does not carry it): never judged late.
  uint32_t at = 0;
};
struct UiBets {
  bool supported = false;    // the room's state carries `bets`: a server that takes them (3.1 with --bets on); else no bet UI
  std::vector<UiBet> list;
};

// ── the PlaceBet action value: seat | points << 4 | round key << 8 ──
constexpr int kBahisWithdraw = 15;   // `seat` of a withdrawal
// [v3.1 BAHIS2] bits 24..27: the bettor's LOBBY slot + 1 when a party guest of this device bets for its own seat (the server
// takes the owner's token for a virtual seat); 0 = this device's own seat, the value of every earlier build.
inline int bahis_action_value(int seat, int pts, uint16_t key, int bettor_slot = -1) {
  return (((bettor_slot >= 0 && bettor_slot < 15 ? bettor_slot + 1 : 0) & 15) << 24) | (int(key) << 8) | ((pts & 15) << 4) | (seat & 15);
}
inline int bahis_value_seat(int v) { return v & 15; }
inline int bahis_value_pts(int v) { return (v >> 4) & 15; }
inline uint16_t bahis_value_key(int v) { return uint16_t((v >> 8) & 0xFFFF); }
inline int bahis_value_bettor(int v) { return ((v >> 24) & 15) - 1; }   // -1 = this device's own seat

// [v3.1 BAHIS2] The DS keys the devices of this device's players hold NOW (the host copies EngineSession::read_local_keys):
// keys[0] = the owner (P1: the keyboard and the first pad), keys[1..n-1] = the party guests P2.. in ascending lobby slot (the
// order of the PARTY_INPUT keys). DS key bits as in the game (wp2 sdl_io): the stick is already folded into the D-pad bits.
// Read only: a dead player's direct pick (ui/bahis.h BahisPadCursor) takes its edges from here; the game still gets the keys.
constexpr uint16_t kDsKeyA = 1u << 0, kDsKeyB = 1u << 1, kDsKeyRight = 1u << 4, kDsKeyLeft = 1u << 5, kDsKeyUp = 1u << 6,
                   kDsKeyDown = 1u << 7;
constexpr uint16_t kDsKeySelect = 1u << 2;   // DS Select bit (the old short-Select opening of "Patlatma skorları" is gone since KUCUK-2: Select reaches only the game; ui_host's `ds` step still uses it)
struct UiLocalKeys {
  int n = 0;                                  // players with their own devices on this machine (0 = not known)
  std::array<uint16_t, kMaxPlayers> keys{};   // 0 for a player whose devices are idle (or the Tab menu has the devices)
};


struct UiRoom {
  bool present = false;      // false -> the Room screen has nothing to draw
  std::string room_id;
  std::string name;
  RoomMode mode = RoomMode::Lan;
  bool i_am_host = false;
  int my_slot = 0;
  int max_players = 8;
  std::array<UiMember, kMaxPlayers> members{};  // indexed by slot
  std::string host_name;
  std::vector<UiChatLine> chat;     // oldest first; read-only on screen during a match (SPEC)
  uint32_t chat_serial = 0;         // bumps when a line is added (unread counter, stick-to-bottom)
  bool weak_connection = false;     // poll failures > 0: "Bağlantı zayıf, yeniden deneniyor…"
  RoomPhase phase = RoomPhase::Lobby;
  bool start_enabled = false;       // host and >= 2 members and not busy
  int input_delay_L = -1;           // "Gecikme L·16,7 ms (otomatik)" from the session's DS_OPEN; -1 = not known yet (host fills)
  // [v3 T2, additive] ruling 69 F2 (app/ fills): the room has host migration (the app's BLT2_HOSTMIG and the room's caps)
  bool hostmig = false;
  // [v3 T2, additive] this station leaving the running match does not end it for the others (the quit card's wording): a
  // child of the match, or its parent in a host-migration room with >= 3 real seats (the relay's min live 2). false =
  // the old rule: the host's quit ends the match for everyone.
  bool host_leave_keeps_match = false;
  // [v3 T2, additive] ruling 69 F2 LAN re-home (app/ fills): the room's LAN server is gone and the room moves to another
  // player's server. While active the board shows the room as it was last seen (no actions but Odadan çık) with an overlay.
  struct Rehome {
    bool active = false;
    bool room_moved = false;     // the server said ROOM_MOVED (it was suspended), not "unreachable"
    bool me = false;             // this device is the successor: it starts the new server and the room
    std::string successor;       // the successor's name ("" while none is left)
    int attempt = 1;             // 1 = the first candidate, 2 = the next one, ...
    float seconds = 0;           // since the server was lost
  } rehome;
  // [v3 T2, additive] ruling 69 F2 (app/ fills): a line the board shows for a while after the room changed hands.
  //   OwnerChanged       the lobby elected a new owner (`name`, `me`): the new owner starts the next match
  //   MatchOverHostLeft  the match ended because its host left (the relay's host statue reached a host-driven screen, or
  //                      the parent was lost); `name` / `me` = who starts the next match
  enum class NoticeKind : uint8_t { None, OwnerChanged, MatchOverHostLeft, MatchDropped };   // [LDN-KART] MatchDropped: this device was dropped from the match (K1)
  struct Notice {
    NoticeKind kind = NoticeKind::None;
    std::string name;
    bool me = false;
  } notice;
  // [v3.1 B11, additive] local players added from the room screen (app/ fills): the first free seat says "Bir tuşa bas"
  // while an unused pad is connected, the room has a free seat and no match runs; `local_edit_busy` = a change of the
  // device's local players is on its way to the server (the X buttons wait). The X on a local player's card emits
  // PartyRemove with index = its lobby slot.
  bool local_add_hint = false;
  bool local_edit_busy = false;
  // [v3.1 LCAP + B10, additive] the room's key-delay ceiling and the recommendation (visible to everybody in the room)
  struct Lcap {
    bool present = false;       // the server keeps the room's ceiling (3.1); false: an older server, fixed 83 ms
    int l_max = 5;              // the ceiling in force (L)
    int bound = 5;              // the server's own ceiling: the stepper's top
    bool can_edit = false;      // this device owns the room and no match is running (SetRoomLcap index 1)
    int live_l = -1;            // the live recommendation from the members' round trips (L, uncapped); -1 = none yet
    std::string live_name;      // the member whose round trip sets it
    UiText live_text;           // "Ping'e göre: 67 ms" (app/ composes it); empty = none
    UiLcapAdvice last;          // the server's summary of the room's last match
    int cush = -1;              // [3.6 C-PAY-ODA] the room's "Yetişme payı": -1 = Oyuncu, 0 | 1 | 2 | 4 (SetRoomCush index 1 when can_edit)
    int turbo = 0;              // [3.6 TURBO-BOMBA] the room's "Turbo bomba": 0 = Kapalı, else Açık (SetRoomTurbo index 1 when can_edit)
  } lcap;
  // [v3.1 B13, additive] the dead players' bets of the running match (app/ fills from the room state)
  UiBets bets;
  // [SEY-9, additive] the room's spectators: in the lobby the players see their names, during the match only their number
  // (app/ fills `spectator_names` only while no match runs; the server sends names only then)
  std::vector<std::string> spectator_names;
  int spectator_count = 0;
  // [BOT-1, additive] the running match's newcomers for computer seats, one line each (app/strings.h take_room_line /
  // take_room_waiting); drawn under the spectators' line
  std::vector<UiText> take_lines;
  // [3.5 SEC-8, additive] a private room: the host sees its join code (6 symbols; the server sends it to the room's current host only)
  // with "Kopyala" where the platform has a clipboard; `can_kick` = this device owns the room: a seat's "At" is drawn (never on itself,
  // never on a local guest)
  bool is_private = false;
  std::string join_code;
  bool can_kick = false;
  // [3.5 ODA-YETKI, additive] (rulings 213, 214; app/ fills) this device owns an internet room whose server takes the owner's powers:
  // `can_close` = "Odayı kapat" (the room screen's owner card, the Tab menu in a game); `can_transfer` = "Sahipliği devret" (the owner
  // card, outside a game only), offered for the members whose UiMember::can_own is set. Both false in LAN rooms (ruling 210).
  bool can_close = false;
  bool can_transfer = false;
  // [3.5 UI-KUCUK, additive] (ruling 222; app/ fills) this device's own member leaving this LAN / local-play room closes it for everyone
  // (ODA-KAPAT, ruling 210: the device that serves the room). "Odadan çık" (the room screen, the Tab menu in a game) then asks the close
  // question first when other players are in the room. False for a member, an internet room, a watcher, BLT2_HOST_LEAVE_CLOSES=off.
  bool leave_closes = false;
  // [3.5 DONUS-DUGME, additive] (ruling 269; app/ fills) this device's own game of the room ended for it while the room's game goes on
  // (it left from the Tab menu, its link dropped, HOME / sleep): the room screen is not the "opening" screen then. `can_return` = the
  // return into that game is really possible (a kept key of THIS room, the device can rebuild, nothing returning yet): the bottom bar
  // shows ONE red button "Oyuna dön" (UiActionKind::RejoinMatch). Both false everywhere else.
  bool out_of_game = false;
  bool can_return = false;
  // [3.7 X-GIRIS H-125, additive] (app/ fills) the running match opened without this device (`left_out`, also while it takes a seat); `can_take`: it has a free seat, the
  // bottom bar shows "Katıl" (LeftOutGo value 1: a seat from the next round, the room is kept); `can_watch`: none, but it can be watched
  // ("İzle", LeftOutGo value 0). Neither: the quiet "Oyun sürüyor"
  bool left_out = false;
  bool can_take = false;
  bool can_watch = false;
  // [3.7 P-LANCAST, additive] (owner ruling 354; app/ fills) watching this LAN room over the internet. `cast_badge`: the room's server says
  // its matches can be watched over the internet (everybody in the room sees it); `cast_can`: this device owns the room and may switch it
  // (SetRoomCast value 1 / 0; off by default); `cast_on`: the owner's switch is on; `cast_live`: the running match goes up now;
  // `cast_watchers`: the internet watchers registered (the owner's line only)
  bool cast_badge = false;
  bool cast_can = false;
  bool cast_on = false;
  bool cast_live = false;
  int cast_watchers = 0;
};

// [3.5 DONUS-DUGME, additive] the return offer outside the room screen (Ana ekran after an app restart with a kept key, the LAN /
// İnternet lists after the lobby session ended): the same ONE red button "Oyuna dön" at the bottom of the board.
struct UiRejoin {
  bool offer = false;
};

// ─────────────────────────────────────── list screens ─────────────────────────────────────────────

struct UiLan {
  bool searching = true;            // discovery probe running: spinner "Aranıyor"
  double seconds_in_screen = 0;     // after 10 s without rooms: "Henüz oda bulunamadı" + hint box
  std::vector<UiRoomRow> rooms;
  bool create_busy = false;         // "Kuruluyor…"
  bool join_busy = false;           // Katıl disabled while a join is in flight
  UiText create_blocked_reason;     // non-empty: Oda Kur off with this line ("Önce izni ver"); empty = allowed
                                    // (a Switch that does not host: platform.can_host_lan == false, drawn by ui/)
  bool wireless = false;            // [v3.1 LDN-7, additive] platform.can_wireless: the selector is on "Kablosuz" (the host's
                                    // state: the list shows LDN rooms, Oda Kur creates one, the internet note is shown)
  bool create_private = false;      // [3.5 SEC-8, additive] the Oda Kur panel's "Özel oda" toggle
};

enum class Reach : uint8_t { Unknown, Reachable, Unreachable };

struct UiConnTest {               // Gelişmiş "Bağlantıyı test et"
  enum class State : uint8_t { Idle, Running, Ok, Failed };
  State state = State::Idle;
  float ms = 0;                   // "Ulaşıldı · N ms"
  std::string detail;
};

struct UiInternet {
  bool has_address = false;         // false: the first-run "Sunucu adresini gir" form, Oda Kur off
  std::string address;              // saved, normalised
  Reach reach = Reach::Unknown;     // Unreachable: red card + Adresi değiştir + LAN'da Oyna
  bool first_poll_pending = false;  // "Bağlanılıyor…" only on the first connection (later polls are silent, 2.5 s)
  std::vector<UiRoomRow> rooms;
  float rtt_ms = -1;
  std::string detail;               // technical reason in small monospace under the unreachable card
  bool address_rejected = false;    // last Kaydet refused (malformed address)
  bool create_busy = false;
  bool join_busy = false;
  UiText create_blocked_reason;     // e.g. "Önce sunucu adresini gir."
  bool create_private = false;      // [3.5 SEC-8, additive] the Oda Kur panel's "Özel oda" toggle
  // [3.7 X-MASTER, additive] the server answered that it has a password: 0 = no, 1 = locked (no password given), 2 = the password given
  // was wrong (forgotten), 3 = too many wrong passwords (wait). The unreachable card then offers "Şifreyi gir" (the Sunucular board).
  int password = 0;
};

// [3.6 H-GUNLUK-YUKLE, additive] the log overlay's "Sunucuya gönder": the app's own log, scrubbed on the device, to the internet server.
// `available` = an internet server address is set (the button exists); every other field is the last send's progress / result.
enum class UiLogUpState : uint8_t { Idle, Packing, Sending, Done, Failed };
struct UiLogUpload {
  bool available = false;
  UiLogUpState state = UiLogUpState::Idle;
  float progress = 0;      // Sending: 0..1
  std::string note;        // Failed: "off" | "old" | "limit" | "busy" | "full" | "too_big" | "net" | "empty" | "noserver" | "bad" | "other"
  std::string id;          // Done: the 8-hex code the owner finds the file by
  uint64_t bytes = 0;      // Done: the compressed size that was sent
};

struct UiAdvanced {
  std::string my_address;           // "Senin adresin" + Kopyala (CopyText)
  bool ip_busy = false;
  std::string manual_server;        // server of manual_rooms
  std::vector<UiRoomRow> manual_rooms;  // shown when more than one room is open at the typed address
  UiConnTest internet_test;
  bool lan_server_running = false;  // "LAN sunucusunu kapat" enabled (desktop)
  std::vector<std::string> log_lines;   // last 250, oldest first (log overlay)
  UiLogUpload log_upload;               // [3.6 H-GUNLUK-YUKLE, additive]
};

// ──────────────────────────────────────────── party / controls ────────────────────────────────────

enum class DeviceKind : uint8_t { None, Keyboard, KeyboardAndPad, Pad };

struct UiPartySlot {
  bool joined = false;
  std::string name;                 // P1: the game name; others "Oyuncu N"
  DeviceKind device = DeviceKind::None;
  int pad_number = 0;               // "Kontrolcü k" (1-based); 0 = none
  std::string device_name;          // "Xbox Wireless Controller"
};

// [3.5 YEREL-AD, additive] the name sheet of a local guest ("Adı değiştir"): app-owned (a pad press of the guest opens it too), drawn by the
// UI as a card over the Parti board and the room screen. `seat` = the guest's party index (1..7 = P2..P8). The sheet's text field is "guest_name".
struct UiGuestEntry {
  bool open = false;
  int seat = 1;                     // party index 1..7 (P2..P8)
  bool room = false;                // opened from the room screen
  bool by_pad = false;              // the guest's own pad opened it: that pad's A confirms and B cancels
  uint32_t confirm_serial = 0;      // raised when the guest's pad confirmed: the sheet answers with GuestNameCommit(its text)
  uint32_t type_serial = 0;         // [3.7 X-KONSOL H-031] raised when the guest's pad wants to type (Switch, PS4): the sheet makes its field active
  std::string current;              // the name the seat has now ("" = "Oyuncu N")
};

// [3.5 SEC-8, additive] the join-code card of a private room: app-owned (the app opens it when a JoinRoom names a private room, or when the
// server refused the code), drawn by the UI over any board, the same on every platform. The typing is the platform's own text entry
// (`UiPlatform::text_entry`); where there is none (the PS4) the card is a six-cell picker the pad edits. UI-local until Katıl
// (JoinCodeSubmit) or Vazgeç (JoinCodeCancel). `error`: 0 none, 1 the server said the code is wrong, 2 too many wrong codes (wait).
struct UiJoinCode {
  bool open = false;
  std::string room_id, server_addr;
  int error = 0;
  bool busy = false;                // the join is on its way
  uint32_t open_serial = 0;         // raised at every opening, so a reopened card starts empty
};

// [3.5 HIZ-KAPI, additive] the device speed-test card (docs/v35/HIZ-KAPI.md): app-owned, drawn by the UI over any board that is not a
// match, the same on every platform that runs the test. `stage`: 0 closed; 1 OFFER (the first-run offer, a refused server room, or the
// Gelişmiş entry: "Şimdi dene" / "Sonra"); 2 RUNNING (progress, "Vazgeç"); 3 PASS; 4 FAIL (with a "Tekrar dene"); 5 COULD NOT RUN
// ("Tekrar dene"). `why` (OFFER only): 0 first run / the player asked, 1 a server room needs the test (never done), 2 the last test failed,
// 3 the app was updated (asked again). `from_room`: 1 the card was raised by a server room that waits for a pass.
struct UiSpeed {
  bool available = false;           // this device runs the test and the app has the rules on (Gelişmiş shows its entry; never on the Switch / PS4)
  int stage = 0;
  int why = 0;
  float progress = 0;               // RUNNING: 0..1
  bool measuring = false;           // RUNNING: the 12 s window is on
  int attempt = 1, attempts = 1;    // RUNNING: "deneme 1/2"
  float fps = 0, p99_ms = 0;        // PASS / FAIL: what was measured
  float min_fps = 120, max_p99_ms = 16.7f;   // the threshold the app judged by (app/speedtest.h)
  bool last_pass = false;           // OFFER from the Gelişmiş entry: the stored verdict is a pass
  bool has_last = false;
  float last_fps = 0;
  uint32_t open_serial = 0;         // raised at every opening
};

// [3.7 Q-TABLETKOL] ruling 450: what the board's next free card offers. Press: a controller joins by a button press (a tap / click adds a player
// too); Touch (a tablet): a tap makes touch player 1 and P1's controller the next player; None (a tablet): nothing to add, no card
enum class PartyJoin : uint8_t { Press, Touch, None };
struct UiParty {                    // "Bu Bilgisayarda Oyna" and the Kontroller player list
  std::array<UiPartySlot, kMaxPlayers> slots{};   // P1..P8
  int count = 1;                    // joined players; BAŞLAT: 1 -> StartSingle, 2+ -> PartyStart
  bool pads_ok = true;              // the pad subsystem works (else the join card says why)
  bool start_busy = false;
  PartyJoin join = PartyJoin::Press;   // [3.7 Q-TABLETKOL]
};

enum class Movement : uint8_t { Both, DPad, LStick };

struct UiKeyRow {                   // P1 keyboard rows (12: 6 + 6)
  std::string action;               // "UP" "DOWN" "LEFT" "RIGHT" "A" "B" "X" "Y" "L" "R" "START" "SELECT"
  std::string key;                  // SDL scancode name ("Z")
  std::string key_label;            // display name in the current language
};

struct UiPadRow {                   // the 8 pad buttons of the selected player
  std::string ds_button;            // "A" "B" "X" "Y" "L" "R" "START" "SELECT"
  std::string sdl_name;             // SDL GameController button name ("b")
  UiText label;                     // "Sağ tuş" / "Right button"
  std::string hint;                 // "Xbox B / PS ○"
};

// [3.6 TURBO-BOMBA] the "Turbo bomba" switch's "Açık": DS frames the bomb is pressed, then released (app_api.h kTurboHalfDefault)
constexpr int kUiTurboHalfDefault = 2;

struct UiListening {                // "Kontrolcüde bir tuşa bas…" state; raw presses are routed host -> app, not through ImGui
  bool active = false;
  bool is_pad = false;              // false = keyboard row
  std::string target;               // DS button or keyboard action being bound
};

struct UiPadInfo {
  int id = -1;
  std::string name;
  int player = -1;                  // 0-based player holding it, -1 = free
};

struct UiControls {
  int player = 0;                   // selected P1..P8 (0-based)
  bool show_p1_pad = false;         // P1 pad page instead of the keyboard rows
  std::vector<UiKeyRow> keyboard_rows;   // P1 only
  std::vector<UiPadRow> pad_rows;
  Movement movement = Movement::Both;
  UiListening listening;
  std::vector<UiPadInfo> pads;      // connected controllers
  std::string player_pad_name;      // selected player's pad ("" = "Kontrolcü takılı değil")
  AppState back_to = AppState::Settings;  // where Back returns (Settings / Party / MatchMenu)
  // [3.6 D-SAHIP-CEVAP DAR-2] the app's own key rows (not DS buttons): the key that hides / shows the Son An board, on P1's pages. `action` /
  // `ds_button` = "SONAN_HIDE" (UiListening::target); the key row's `key_label` and the pad row's `label` / `hint` are what is bound now.
  UiKeyRow sonan_key;
  UiPadRow sonan_pad;
};

// ─────────────────────────────────────── boot, match, problems ────────────────────────────────────

struct UiBoot {
  UiText phase;                     // "Açılıyor…"
  double seconds = 0;
};

struct UiRect {
  int x = 0, y = 0, w = 0, h = 0;   // framebuffer pixels
};

// [MUI-1] The size class of a window on a mobile platform: by the window's shorter side in dp (< 600 phone, else tablet) and its
// aspect (height > width = portrait). Only ever applied for a mobile platform (ui::draw); TabletL (1280x800 and the like) keeps the
// desktop boards and the wide match overlay (layout D). Lives here (no dependencies) so the unit tests reach it without ImGui.
namespace ui {
enum class Mob : uint8_t { None, PhoneP, PhoneL, TabletP, TabletL };
inline Mob mobile_class(int fb_w, int fb_h, float dpi) {
  if (dpi <= 0) dpi = 1;
  const float ww = float(fb_w) / dpi, wh = float(fb_h) / dpi;
  const bool phone = (ww < wh ? ww : wh) < 600.0f;
  const bool portrait = fb_h > fb_w;
  if (phone) return portrait ? Mob::PhoneP : Mob::PhoneL;
  return portrait ? Mob::TabletP : Mob::TabletL;
}
}  // namespace ui

// The process-wide switch the hosts reach through default_ds_rect (which they call with the window size only). ui::init and
// ui::draw refresh it from the frame; a frame's host-side default_ds_rect may therefore see the previous frame's pad flag.
struct UiMobileState {
  bool enabled = false;
  float dpi = 1.0f;
  bool pad = false;
  float density = 0.0f;   // the display density the platform entry point found (Android: SDL_GetDisplayDPI / 160); 0 = unknown
  float pt_per_mm = 0.0f; // [3.7 Q-CUBUK] how many window points (iOS points, Android dp) one real millimetre of the glass is; 0 = unknown
};
inline UiMobileState& ui_mobile_state() {
  static UiMobileState s;
  return s;
}
// [3.7 Q-CUBUK] points per real millimetre, never nonsense: an iPad 5.2, an iPhone 6.0 to 6.5, an iPad mini 6.4, Android 160 / 25.4 = 6.3 by
// definition of the dp (4.2 to 9 with the system's display size setting). Outside that, or not told: Android's definition.
inline float ui_pt_per_mm() {
  const float v = ui_mobile_state().pt_per_mm;
  return v >= 3.5f && v <= 9.5f ? v : 160.0f / 25.4f;
}

// [3.7 Q-CUBUK] what the main session may change on a running TEST app (the automation verb `touch tune`, touch_tune_command below; the rules are ui/touch_pad.h's); a live
// build never changes it. One for the process: the router and the drawing read the same numbers. Here and not in touch_pad.h because app/ may see this header only.
struct TouchTune {
  float r_mm = 8.0f;       // the floating ring's radius
  float dead = 0.25f;      // a direction is taken at this distance from the ring's centre, of its radius
  float release = 0.17f;   // ... and let go inside this one
  bool fade_out = false;   // after the lift: false = the ring stays, dimmed; true = it fades out completely
  float buttons = 1.0f;    // the sizes of an upright tablet's buttons: times this
  float gap = 6.0f;        // the clear gap between them, mm (smaller tablets: in proportion)
  bool drag = false;       // false = the ring; true = «kaydırma», no ring: the finger's movement counts (touch_pad.h touch_drag_move)
  float start_mm = 2.0f;   // «kaydırma»: this much movement starts a direction
  float turn_mm = 3.2f;    // ... and this much in another direction turns
};
inline TouchTune& touch_tune() {
  static TouchTune t;
  return t;
}

// [3.7 Q-CUBUK] `touch tune [mode=ring|drag] [r=MM] [dead=X] [release=X] [lift=stay|fade] [start=MM] [turn=MM] [buttons=X] [gap=MM]` on a TEST app (host_loop.cpp over the debug port, app_state.cpp from
// the command file, for a device): the words after "tune"; without any, the numbers as they are; "reset" = the built-in ones. False = a word it does
// not know or a number out of range: nothing is changed.
inline bool touch_tune_command(const std::string& words) {
  TouchTune t = touch_tune();
  size_t i = 0;
  while (i < words.size()) {
    const size_t e = std::min(words.find(' ', i), words.size());
    const std::string w = words.substr(i, e - i);
    i = e + 1;
    if (w.empty()) continue;
    const size_t eq = w.find('=');
    const std::string k = w.substr(0, eq), v = eq == std::string::npos ? std::string() : w.substr(eq + 1);
    const float f = float(std::atof(v.c_str()));
    if (w == "reset") t = TouchTune{};
    else if (k == "r" && f >= 4.0f && f <= 16.0f) t.r_mm = f;
    else if (k == "dead" && f >= 0.05f && f <= 0.8f) t.dead = f;
    else if (k == "release" && f >= 0.02f && f <= 0.8f) t.release = f;
    else if (k == "buttons" && f >= 0.5f && f <= 2.0f) t.buttons = f;
    else if (k == "gap" && f >= 1.0f && f <= 12.0f) t.gap = f;
    else if (k == "start" && f >= 0.5f && f <= 8.0f) t.start_mm = f;
    else if (k == "turn" && f >= 1.0f && f <= 12.0f) t.turn_mm = f;
    else if (w == "mode=ring") t.drag = false;
    else if (w == "mode=drag") t.drag = true;
    else if (w == "lift=stay") t.fade_out = false;
    else if (w == "lift=fade") t.fade_out = true;
    else return false;
  }
  if (t.release > t.dead) return false;
  touch_tune() = t;
  return true;
}
inline std::string touch_tune_json() {
  const TouchTune& t = touch_tune();
  char b[256];
  std::snprintf(b, sizeof b, "{\"mode\":\"%s\",\"r_mm\":%.2f,\"dead\":%.3f,\"release\":%.3f,\"lift\":\"%s\",\"start\":%.2f,\"turn\":%.2f,\"buttons\":%.2f,\"gap\":%.2f,\"pt_per_mm\":%.3f}",
                t.drag ? "drag" : "ring", double(t.r_mm), double(t.dead), double(t.release), t.fade_out ? "fade" : "stay", double(t.start_mm), double(t.turn_mm),
                double(t.buttons), double(t.gap), double(ui_pt_per_mm()));
  return b;
}

// [MUI-1] The mobile (Android; later iOS) match geometry, one definition for the host and ui/. Switched on per platform
// (UiMobileState::enabled, set by ui::init / ui::draw from UiPlatform); off, default_ds_rect is the desktop rule below, byte for
// byte as before. Units: framebuffer pixels. "Design point" (pt) = fb px / px_per_pt, px_per_pt = widescreen scale * dpi (1 pt = 1 dp
// on every phone and tablet window below 1280x800 dp).
//   portrait (height > width; phones layout A, tablets B):
//     strip   = full-width band at the top, 56 pt: the in-match top strip (Adlar, menu button, players).
//     touch   = full-width band at the bottom, round(0.22 * H) pt (150..300): the touch controller's reserved rectangle.
//     ds      = the 2:3 DS picture fitted into what is left (as wide as the window when it fits), centred in it.
//     a pad connected for player 1: touch = 0 and the picture is fitted into the whole area below the strip, centred.
//   landscape (phones C, tablets D): the picture is the desktop rule (full height, 2:3, centred); the two side bands carry the
//     controller (touch_left, touch_right); with a pad they stay empty.
//     [MUI-1B] phone landscape (C): the top of each side band is the top strip and is NOT part of the touch rectangles:
//       strip_left  = x 0..ds.x, 100 pt high: the Adlar pill (y 8..56) and under it the one row of the players' dots;
//       strip_right = x ds.x+ds.w..W, 64 pt high: the FPS badge and the menu button (the toast starts right under it);
//       touch_left / touch_right = the same bands from the strip's bottom edge to the window's bottom: nothing but the controller.
//     `strip` (the full-width band) stays empty in landscape: the picture lies in its middle.
//     tablet landscape (D): the wide overlay's panels fill the upper bands, so touch_left / touch_right are the bottom 250 pt only
//       (the controller area the panels already leave free, Layout::touch); no strip rectangles.
struct UiMobileGeomRect {
  int x = 0, y = 0, w = 0, h = 0;
};
struct UiMobileGeom {
  UiMobileGeomRect ds, strip, touch, touch_left, touch_right;
  UiMobileGeomRect strip_left, strip_right;   // [MUI-1B] phone landscape only: the strip parts beside the picture (see above)
  bool portrait = false;
  bool pad = false;          // the touch controller is gone (a pad plays player 1)
  float px_per_pt = 1.0f;
  bool tablet = false;       // [3.7 Q-CUBUK] the window's shorter side is 600 pt or more
  float px_per_mm = 160.0f / 25.4f;   // [3.7 Q-CUBUK] framebuffer pixels per real millimetre (ui_pt_per_mm)
};
inline UiMobileGeom mobile_match_geom(int fb_w, int fb_h, float dpi, bool pad) {
  UiMobileGeom g;
  if (dpi <= 0) dpi = 1;
  const float win_w = float(fb_w) / dpi, win_h = float(fb_h) / dpi;
  float s = win_w / 1280.0f < win_h / 800.0f ? win_w / 1280.0f : win_h / 800.0f;
  s = s < 1.0f ? 1.0f : (s > 2.0f ? 2.0f : s);
  const float px = s * dpi;
  g.px_per_pt = px;
  g.px_per_mm = ui_pt_per_mm() * dpi;
  g.tablet = (win_w < win_h ? win_w : win_h) >= 600.0f;
  g.pad = pad;
  g.portrait = fb_h > fb_w;
  if (!g.portrait) {
    int h = fb_h;
    int w = (h * 2) / 3;
    if (w > fb_w) {
      w = fb_w;
      h = (w * 3) / 2;
    }
    g.ds = UiMobileGeomRect{(fb_w - w) / 2, (fb_h - h) / 2, w, h};
    const int rx = g.ds.x + g.ds.w;
    const bool tablet = (win_w < win_h ? win_w : win_h) >= 600.0f;
    int top_l = 0, top_r = 0;   // where the touch bands start
    if (tablet) {
      int ch = int(250.0f * px + 0.5f);   // [MUI-1B] layout D: the bottom 250 pt, as Layout::touch
      if (ch > fb_h) ch = fb_h;
      top_l = top_r = fb_h - ch;
    } else {
      top_l = int(100.0f * px + 0.5f);    // [MUI-1B] layout C: the strips above the bands
      top_r = int(64.0f * px + 0.5f);
      if (top_l > fb_h / 2) top_l = fb_h / 2;
      if (top_r > fb_h / 2) top_r = fb_h / 2;
      g.strip_left = UiMobileGeomRect{0, 0, g.ds.x, top_l};
      g.strip_right = UiMobileGeomRect{rx, 0, fb_w - rx, top_r};
    }
    if (!pad) {
      g.touch_left = UiMobileGeomRect{0, top_l, g.ds.x, fb_h - top_l};
      g.touch_right = UiMobileGeomRect{rx, top_r, fb_w - rx, fb_h - top_r};
    }
    return g;
  }
  const float H_pt = float(fb_h) / px;
  const int strip_h = int(56.0f * px + 0.5f);
  float ctrl_pt = 0.22f * H_pt;
  ctrl_pt = ctrl_pt < 150.0f ? 150.0f : (ctrl_pt > 300.0f ? 300.0f : ctrl_pt);
  int ctrl_h = pad ? 0 : int(float(int(ctrl_pt + 0.5f)) * px + 0.5f);
  if (strip_h + ctrl_h > fb_h) ctrl_h = fb_h > strip_h ? fb_h - strip_h : 0;
  g.strip = UiMobileGeomRect{0, 0, fb_w, strip_h};
  const int free_y0 = strip_h, free_y1 = fb_h - ctrl_h, free_h = free_y1 - free_y0 > 0 ? free_y1 - free_y0 : 0;
  int w = (free_h * 2) / 3;
  if (w > fb_w) w = fb_w;
  const int h = (w * 3) / 2;
  g.ds = UiMobileGeomRect{(fb_w - w) / 2, free_y0 + (free_h - h) / 2, w, h};
  if (ctrl_h > 0) {
    g.touch = UiMobileGeomRect{0, free_y1, fb_w, ctrl_h};
    g.touch_left = UiMobileGeomRect{0, free_y1, fb_w / 2, ctrl_h};
    g.touch_right = UiMobileGeomRect{fb_w / 2, free_y1, fb_w - fb_w / 2, ctrl_h};
  }
  return g;
}
inline float ui_dpi(const UiWindow& w) {
  const float d = w.dpi_scale > 0 ? w.dpi_scale : 1.0f;
  const UiMobileState& s = ui_mobile_state();
  return (s.enabled && d <= 1.0f && s.density > 1.0f) ? s.density : d;
}

// Where the stacked 256x384 DS picture goes: full window height, 2:3, centred; fitted by width if the
// window is narrower than that. Host and ui/ use the same function so the panels fit around it. [MUI-1] On a mobile platform
// (ui_mobile_state().enabled) a portrait window gets the layout of mobile_match_geom (strip on top, touch controller below).
inline UiRect default_ds_rect(int fb_w, int fb_h) {
  if (ui_mobile_state().enabled) {
    const UiMobileGeom g = mobile_match_geom(fb_w, fb_h, ui_mobile_state().dpi, ui_mobile_state().pad);
    return UiRect{g.ds.x, g.ds.y, g.ds.w, g.ds.h};
  }
  int h = fb_h;
  int w = (h * 2) / 3;
  if (w > fb_w) {
    w = fb_w;
    h = (w * 3) / 2;
  }
  return UiRect{(fb_w - w) / 2, (fb_h - h) / 2, w, h};
}

enum class RamKind : uint8_t { Unknown, Human, Cpu };

// One bomber, read by session/ram_view from emulated RAM (U3_RAM 5a, with the verifier's corrections).
// Read-only; never cache object addresses; x/y are positions in the stacked 256x384 picture already
// including the (+8, +24) field offset: tag anchor = ds_rect.x + x * ds_rect.w / 256 (same for y / 384).
struct UiRamSlot {
  bool valid = false;               // guard passed for this slot (pointer, +0x58/+0x59/+0x5B/+0x1C8 checks)
  int16_t x = 0;
  int16_t y = 0;
  bool alive = true;                // death from the object (+0x1CA != 6 / +0x0C != 0), never the alive array alone
  bool dying = false;               // object state 6: dim the tag
  bool visible = true;              // +0x0C != 0: false once the death animation is over -> hide the tag
  RamKind kind = RamKind::Unknown;  // Cpu only for slot < n_players with a valid pointer
  int8_t hud_row = 0;               // 0 = top screen HUD (slots 0..3), 1 = bottom (slots 4..7)
  int8_t hud_col = 0;               // 0..3 left to right (the clock sits between columns 1 and 2)
};

// [v22-s1, additive] V22-TEAMS (docs/U3_RAM_V22.md 5): the game's team setting, the same bytes on every station (the
// host's rules). Read on EVERY screen (menus, Results, battle), independently of UiRamSnapshot::valid.
//  * on       team battle: some present seat (0x0210E0AC + s != 0) has a team (0x0210E0B5 + s < 4) and the present
//             seats form at least two groups. Off for a plain battle, before Set Players, or when the bytes look wrong.
//  * team[s]  0..3 = "Takım 1..4", -1 = no team (an unassigned player fights alone; empty seats are -1 too). Only
//             meaningful while `on`.
struct UiTeams {
  bool on = false;
  std::array<int8_t, kMaxPlayers> team{{-1, -1, -1, -1, -1, -1, -1, -1}};
};

struct UiRamSnapshot {
  bool valid = false;               // false on menus/Results/transitions -> no tags that frame
  int n_players = 0;                // 0x021375F4, 2..8 when valid
  int own_slot = 0;
  std::array<UiRamSlot, kMaxPlayers> slot{};
  // [SONAN2] the round is decided (last survivor, time up, objective: the game starts its end-of-round sequence, about
  // 6 s of victory pose and banners before Results): u16 0x02139DD0 (the round-end countdown, 0 until the decision, then
  // 959) != 0. Read only; meaningful when `valid`. Only the Son An recorder reads it (the survivors' clips end there).
  bool decided = false;
  UiTeams teams;                    // [v22-s1, additive] V22-TEAMS; NOT gated by `valid` (see UiTeams)
  // [3.7 X-GIRIS H-125, additive] the game's wireless phase (WLWork + 0x12F) and comm state (+ 0x131), NOT gated by `valid`: a member's way
  // into the host's match is 8 (the room list; comm 10 = joined, waiting) -> 9, 10 (saving, associating again) -> 5, 6 (setup) -> 7 (the
  // match session). -1 = not known (no wireless work area)
  int wl_phase = -1;
  int wl_comm = -1;
};

// [v22-replay, additive] Replay: a recorded match plays (SessionKind::Replay); the bar (UiFrameInput::replay.player)
// replaces the room panel, the game gets no input, no Tab menu
enum class MatchKind : uint8_t { Single, Party, Room, Replay };

// [task E, additive] V21-OK: the round-end / waiting screen on which the game waits until every human pressed A.
// CONTRACT for the implementer of EngineSession::read_ok_wait (session/, owner's Mac):
//  * active   true from the first frame the game shows that waiting screen (detected from emulated RAM, read-only)
//             to the first frame it is gone (the next round, Results, a menu, the session ending). While false the
//             other fields are ignored and the UI shows nothing of this.
//  * seconds  wall-clock seconds since `active` turned on (host clock; the UI shows its reminder from 4 s). [v22-s1]
//             The real session restarts this clock when the local player presses A on that screen (the reminder is
//             for "has not pressed for a few seconds", ACIK_ISLER V21-OK; on the deciding round the game marks a press
//             only ~2.9 s later, U3_RAM_V22 3.3).
//  * mark[i]  i = HUD slot (the same index as UiRamSnapshot::slot and UiMatch::roster). Waiting = a human seat whose
//             A press for this screen is not in the lockstep input record yet; Pressed = it is (sticky until
//             `active` turns off); None = a CPU, an empty seat, a slot >= the game's player count, or not known.
//             Pressed is decided from the confirmed lockstep inputs, so every station shows the same marks.
//  The session never writes emulated state for this (overlay rule: read-only).
enum class OkMark : uint8_t { None, Waiting, Pressed };

struct UiOkWait {
  bool active = false;
  float seconds = 0;
  float countdown_s = -1;   // F1 (ruling 69): seconds left until the waiting stations are pressed for (remaining consumed sets / 59.8261); -1 = no countdown (not armed, Single, local Party, Replay, flag off). Pauses during stalls. Every station shows the same value.
  std::array<OkMark, kMaxPlayers> mark{};   // all None
};

// [v22-s1, additive] V22-BGUARD (PLAN 8.1 ruling 50 "2"; docs/U3_RAM_V22.md 4): the waiting screens on which the game
// leaves the room on B with no question of its own -- a client's "Join ... Please wait." (it leaves the room) and the
// host's "Recruiting" (it closes the room for everyone). There the session holds the local B (keys and pads, and a
// touch on the bottom bar's Back) before the emulator reads it and raises `asking`; the UI then shows "Odadan çıkmak
// istediğine emin misin?" (Evet / Hayır) and answers with UiActionKind::LeaveGuardAnswer. Only "Evet" lets one B
// through to the game. Never on other screens; the game, lockstep and the network identity never see the guard.
struct UiLeaveGuard {
  bool screen = false;   // the RAM says: B here leaves the room (debugging / automation; the UI draws nothing for it)
  bool asking = false;   // the confirmation card is up: keys and pads go to the UI, the game sees released keys
  bool host = false;     // the host's Recruiting: B would close the room for everyone
};

// ───────────── [v3.1 KARNE] the "Oyun Karnesi": the per-game report card (PLAN 8.1 rulings 101-102; docs/v31/w1_KARNE.md) ─────────────
// CONTRACT for the implementer of EngineSession::read_karne (session/karne_ram.*, owner's Mac):
//  * Every device tallies its own card from its own emulated RAM, read only, one read per emulated frame (the same lockstep
//    state on every station). Nothing is sent over the network and nothing is written to emulated state.
//  * One game = the rounds from the first battle after a start (rounds-played counter 0, or a battle after The Result)
//    until the game's "The Result" screen (scene 0x14). `show` is true exactly on that screen; `game` bumps when the next
//    game starts and every count restarts from zero then.
//  * Per seat (= DS aid, the index of UiRamSnapshot::slot / UiMatch::roster; names come from the UI, latched per game):
//      items       pickups (all kinds, the bomber's per-life counter summed over lives)
//      kills       other players killed (the game's own credit: the PLACER of the bomb, also after a kick or throw)
//      streak      best run of kills with no own death in between (the run is cut by the bomber's own death)
//      kick_kills  kills of another player by a bomb this seat was the LAST KICKER of (credit goes to the kicker)
//      throw_kills the same for the last holder/thrower
//      combo_kills kills where the seat was the kicker or the thrower (once per kill)
//      steps       cells walked (the game's per-round step table, summed over rounds)
//    Key mode (rules mode 4, the "sick key" stage) only: key_frames (DS frames the seat held the key = was sick),
//    goals (rounds in which it reached the goal), key_steals (took the key from another holder).
struct UiKarneSeat {
  bool present = false;      // a bomber of this game (seat < the game's player count)
  uint16_t items = 0;
  uint16_t kills = 0;
  uint16_t streak = 0;
  uint16_t kick_kills = 0;
  uint16_t throw_kills = 0;
  uint16_t combo_kills = 0;
  uint32_t steps = 0;
  uint32_t key_frames = 0;
  uint16_t goals = 0;
  uint16_t key_steals = 0;
  // [v3.1 B13] Kâhin: points of the seat's bets that came true this game, and how many (UI fills them, ui/bahis.h)
  uint16_t kahin_pts = 0;
  uint16_t kahin_hits = 0;
  // [CILA-UI, ruling 161] "Ölüler kulübü" and "Baş belası" (additive; session/karne_ram.* fills them, same RAM reads):
  //  * dead_frames  DS frames the seat spent dead (from its death until the round was decided), summed over rounds
  //  * kills_on[v]  kills this seat made on seat v (the game's own credit; a self-kill is not counted)
  uint32_t dead_frames = 0;
  std::array<uint16_t, kMaxPlayers> kills_on{};
  // [KARNE-2, 22 Nov] the seven titles of the old draft (additive; session/karne_ram.* fills them, same RAM reads):
  //  * alive_frames DS frames the seat was alive in the battle, until the round was decided (the mirror of dead_frames)
  //  * bombs_set    bombs the seat put down (the game's own per-round counter, summed over rounds)
  //  * throws       bombs the seat threw (the game's per-round throw counter, summed; kicks do not count)
  //  * deaths       the seat's deaths, any cause
  //  * self_kills   deaths by the seat's own bomb
  //  * grave_kills  kills the seat made after its own death (the game's "revenge bomb" flag in the victim's killer byte)
  uint32_t alive_frames = 0;
  uint32_t bombs_set = 0;
  uint16_t throws = 0;
  uint16_t deaths = 0;
  uint16_t self_kills = 0;
  uint16_t grave_kills = 0;
  // [ANAHTAR-KARNE, ruling 206] "Uzman hırsız" (key mode only; session/karne_ram.* fills it, same RAM reads): how many times the seat
  // STOLE the key (the key_steals event) and then reached the goal in that same round without losing the key again in between
  uint16_t key_expert = 0;
  // [3.7 W-LIDER, ruling 329] rounds the seat won in this game: the game's own winners mask 0x0210E1E0 at each round it decided (the
  // read the Ölüler Bahsi already uses; a draw wins nobody). The leaderboard's "rounds won" and, from it, the game's winner.
  uint16_t round_wins = 0;
};

// [v3.1 B13] a closed round as the tracker saw it (the Ölüler Bahsi's judge): `key` = the round key, `winner_mask` = the
// game's own winners mask 0x0210E1E0 at the round's end (bit s = seat s won; 0 = a draw: nobody wins), `valid` = the round
// was decided (the game reached its end-of-round sequence); an undecided round (cut short) settles no bets.
struct UiBahisResult {
  uint16_t key = 0;
  uint8_t winner_mask = 0;
  bool valid = false;
  // [3.6 D-KAHIN, additive] the round's decision as a game tick of the round (the first tick the game marked it decided; 0 = unknown or not
  // decided) and the seats alive at that tick (bit s): the 5-second rule counts back from `end_tick`, a pick whose seat is not in
  // `alive_end` scores 0. The tracker counts game ticks (3.6 D-KARNE), so both are the same on every station.
  uint32_t end_tick = 0;
  uint8_t alive_end = 0;
};
constexpr int kBahisResultRing = 8;

// [3.7 P-ANLAR, additive] one bomb that was kicked / thrown more than once and killed `victim` (see UiKarne::bomb_kills)
constexpr int kBombLinks = 12;       // kicks and throws kept per bomb (the newest ones)
constexpr int kBombKillRing = 8;
struct UiBombLink {
  int8_t seat = -1;
  bool thrown = false;               // false = kicked
};
struct UiBombKill {
  int8_t victim = -1;
  uint8_t n = 0;                     // links used
  std::array<UiBombLink, kBombLinks> link{};
};
struct UiKarne {
  bool show = false;         // The Result screen of a tracked game: the card is up
  bool live = false;         // a game is being tracked (a battle was seen since its start)
  uint32_t game = 0;         // game serial (1, 2, ...); 0 = no game seen yet; a new value = a new game, counts restarted
  int rounds = 0;            // rounds counted into the card
  int n_players = 0;         // the game's player count
  bool key_mode = false;     // the key rows apply (rules mode 4, or a key was seen)
  // [ANAHTAR-HUD, rulings 205 / 207] who carries the key RIGHT NOW: bit s = seat s held the key (object byte +0x1E1 == 8) in the last
  // emulated frame of the battle; 0 = nobody (the key lies on the floor / is not picked up yet), always 0 outside a battle round. The
  // same read as the card's carry time (one tracker, no second reader); the players list shows it only while key_mode && round_open.
  uint8_t key_holders = 0;
  std::array<UiKarneSeat, kMaxPlayers> seat{};
  // [v3.1 B13, additive] Ölüler Bahsi inputs from the tracker (the same RAM reads, one per emulated frame):
  //  * tracker        a serial of the tracker (one per session): a new value = a new match, the bets' board starts over
  //  * round_open     a battle round is being tracked now
  //  * round_key      that round's key: (game serial & 0xFF) << 8 | (rounds played & 0xFF); the bets are filed under it
  //  * results_total  rounds closed since the tracker started (monotone); results[i % kBahisResultRing] is round i's
  //                   result for i in [total - ring, total): the UI reads every frame, the ring only has to cover a stall
  uint32_t tracker = 0;
  bool round_open = false;
  uint16_t round_key = 0;
  uint32_t results_total = 0;
  std::array<UiBahisResult, kBahisResultRing> results{};
  // [3.6 D-KAHIN, additive] the game ticks of the open round so far (1 on its first tick; 0 outside a round): a pick carries it (UiBet::at)
  uint32_t round_tick = 0;
  // [3.6 D-SAHIP-CEVAP K9] who killed each seat in the round `round_key` names (its LAST death): the killer's seat, the seat's own number for a death
  // by its own bomb, -1 = no death yet, or no player cause (a falling block, the time running out). The very killer byte (+0x1D6, the table
  // 0x02139EE4) that fills kills_on, so every station says the same; the Son An board names the killer on the death tile. Reset when a round opens; a
  // killer on the dead seat's own team is named too (OLM-5 only keeps it out of the kill counts). Not in the state container (round-local).
  std::array<int8_t, kMaxPlayers> death_killer{{-1, -1, -1, -1, -1, -1, -1, -1}};
  // [v3.1 B13] the UI's Kâhin tally (ui/bahis.h fills it before karne_rows): the row exists while the match takes bets
  bool kahin_on = false;
  // [3.7 P-ANLAR, additive] the kills (and own-bomb deaths) whose bomb was kicked or thrown two times or more, with the whole history of
  // that bomb, for «Öne çıkan anlar» (Tekme düellosu, Karışık kombo): bomb_kills_total of them so far in the session, entry i at
  // bomb_kills[i % kBombKillRing] for the last kBombKillRing. Not a card row: not in the card's digest, the debug text or a state container
  uint32_t bomb_kills_total = 0;
  std::array<UiBombKill, kBombKillRing> bomb_kills{};
};

struct UiMatch {
  MatchKind kind = MatchKind::Single;
  // --- app/ fills ---
  // names/conn/rtt/input by SEAT (= DS aid, HUD slot, bomber colour; [v3.1 NAME-SEAT] roster_by_seat of the room,
  // so roster[s].slot is the lobby slot, which need not be s), from the room or the party list
  std::array<UiMember, kMaxPlayers> roster{};
  UiSeatMap seats;                  // [v3.1 NAME-SEAT, additive] seat <-> lobby slot of `roster` (identity outside rooms)
  // --- host/ + session/ fill ---
  UiRect ds_rect;                   // where the host drew the DS picture (default_ds_rect)
  float fps = 0;                    // presented DS frames per second (SPEC item 6)
  float emu_ms = 0;                 // emulator ms per frame (detail line)
  int input_delay_L = -1;           // lockstep input delay in frames; -1 = none (single/party)
  int own_rtt_ms = -1;              // own ping from the wmnet client stats
  bool net_late = false;            // [B15, additive] host/session: the relay is substituting this station's late
                                    // records (late fill): the overlay shows the small network icon
  bool paused = false;              // single/party may pause behind the Tab menu; multiplayer never does
  // [3.7 M-DONUS RJ-MENU-PAUSE, additive] app/: this session runs on the room's set stream (a watcher, a returning player, a newcomer on a
  // computer seat): the Tab menu never pauses it (the hosts' `paused` reads it), whatever its MatchKind
  bool menu_runs = false;
  UiRamSnapshot ram;
  uint64_t ds_texture_top = 0;      // OPTIONAL opaque texture handles (cast of ImTextureID). 0 = the host already
  uint64_t ds_texture_bottom = 0;   // drew the DS picture before ui::draw (the normal case); the UI never relies on them
  UiOkWait ok_wait;                 // [task E, additive] V21-OK: who pressed A on the round-end screen (host copies
                                    // EngineSession::read_ok_wait in Match/MatchMenu; inactive everywhere else)
  UiLeaveGuard leave_guard;         // [v22-s1, additive] V22-BGUARD: host copies EngineSession::read_leave_guard
  // [3.7 X-GIRIS H-125, additive] app/: this device hosts and its game's lobby is open while members are still on their way (names); after
  // the start press (`pressed`) the start is held until they are in, at most `left_s` more seconds
  struct StartWait {
    bool waiting = false;
    bool pressed = false;
    float left_s = 0;
    std::vector<std::string> names;
  } start_wait;
  UiKarne karne;                    // [v3.1 KARNE, additive] the Oyun Karnesi: host copies EngineSession::read_karne
  UiLocalKeys local_keys;           // [v3.1 BAHIS2, additive] the DS keys of this device's players: host copies EngineSession::read_local_keys
  // [v22-replay, additive] app/: this room / party match is being recorded (the Tab menu offers "Tekrarı kaydet"), and
  // the player asked to keep it already
  bool replay_recording = false;
  bool replay_kept = false;
  // [SEY-9, additive] this device WATCHES the match (kind = Room, the roster = the room's players by seat): the right panel says so
  // (room, spectators' number), the Tab menu offers only the menu rows and "İzlemeyi bırak", the game gets none of this device's keys
  struct Spect {
    bool active = false;
    bool catching_up = false;       // the fast replay of the match so far runs (the card is up)
    int spectators = 0;             // the room's spectators (this device included)
    std::string room_name;
    bool replay = false;            // [B5-2, additive] a stored server replay plays (a file, not a live room): "Tekrar", no spectator count
    // [3.5 RJ-KEYS HITCH-5, additive] a returning / taking player's rebuild, live, still more than 24 sets behind the relay's edge
    // (it drains them unpaced): not 1x play for the Switch's clock ladder (main_switch.cpp GovernorFrame::replay_not_1x)
    bool backlog = false;
  } spect;
};

enum class ProblemCode : uint8_t {
  LocalNetwork,       // macOS Local Network permission / AP isolation
  Firewall,           // Windows firewall variant
  RoomFull, RoomInGame, RoomClosed, ConnectionLost, HostUnreachable, NoOpenRoom,
  OldVersion, PortInUse, FilesMissing, LaunchFailed, ServerFull,
  InternetDown,       // the internet server does not answer ("unreachable" card)
  InternetNotReady,   // no server address yet
  BuildMismatch,      // relay REJECT 4: different build; shows own/room identity
  Crashed,            // crash marker from the previous run: "Oyun beklenmedik şekilde kapandı"
  Other,
  // [track D, additive] the real DS BIOS (docs/U3_D_BIOS.md)
  BiosMissing,        // no bios7.bin / bios9.bin / firmware.bin in any searched folder: rooms blocked
  BiosInvalid,        // a folder holds them, but one has the wrong size or is not the known DS dump
  // [v22-party, additive] V22 online party: the server refused this device's local players (SetLocalPlayers) or the
  // launch left them out; the card quotes the server's text (UiProblem::detail) and the room was left
  PartyRefused,
  // [SW-2D S2, additive] BLT2_RENDERER=gl: the game started a display capture, which the GL renderer does not run (the
  // S1 tripwire, fail closed); the session stopped and the room was left (session::SessionEventKind::RendererStopped)
  RendererStopped,
  // [v3 app polish, V3P-8] the v3 server's rate limits (net/blt2-net lobby.rs ERR_CREATE_RATE / ERR_JOIN_RATE /
  // ERR_CHAT_RATE): too many room creations or joins in a short time; the card asks to wait (a chat refusal is a toast)
  RateLimited,
  // [SEC-2, additive] the B2L/3 lobby channel (app/lobby_chan_client.h): the server speaks the 3.1 lobby; a remembered
  // server key no longer matches; the server did not prove its (pinned) key
  ServerOld,
  ServerKeyChanged,
  ServerUnverified,
  // [3.5 SEC-8, additive] private rooms (net/blt2-net lobby_private.rs): the code was missing or wrong; too many wrong codes from this
  // address; the host removed this player from the room (the room is left)
  RoomCodeWrong,
  RoomCodeThrottled,
  Kicked,
  // [3.5 HIZ-KAPI, additive] the dedicated server refused CreateRoom / JoinRoom: the app's speed verdict is not a pass (net/blt2-net lobby_speed.rs
  // SPEED_GATE); the card offers the speed test
  SpeedGate,
  // [3.5 ODA-AT, additive] ruling 254: the third kick from one room banned this player's address from that room (KICK_BANNED): the
  // kicked app's card and every later join to that room
  KickBanned,
};

// OpenBiosFolder: [track D, additive] "Klasörü aç" on the BIOS cards (desktop)
enum class FixKind : uint8_t { None, OpenLocalNetworkSettings, OpenFirewallSettings, OpenBiosFolder };

// The Sorun card: red badge, title, one action sentence, settings-path chips, one fix button, "Ayrıntı".
struct UiProblem {
  ProblemCode code = ProblemCode::Other;
  UiText title;
  UiText action;
  std::vector<UiText> steps;        // macOS Local Network path chips
  FixKind fix = FixKind::None;
  UiText fix_label;                 // "Ayarları Aç" / "Güvenlik Duvarını Aç"
  std::string detail;               // technical line behind "Ayrıntı"
  bool detail_always_visible = false;   // BuildMismatch
  std::string own_identity;         // BuildMismatch: this app's short identity
  std::string room_identity;        // BuildMismatch: the room's, if known
  UiText recheck_label;             // [track D, additive] non-empty: a second button ("Tekrar kontrol et") -> BiosRecheck
  uint8_t recheck_emit = 0;         // [REJOIN-1, additive] what that button emits: 0 BiosRecheck, 1 RejoinMatch, 2 RejoinGiveUp,
                                    // [SEY-9] 3 SpectateNext, 4 SpectateStop
  // [SEY-9, additive] a notice card (blue, not red: "izleme" cards are not errors) and its yellow main button
  bool notice = false;              // draws the card in the info colours with the eye (spectate) or the info mark instead of the shield
  UiText main_label;                // non-empty: a yellow main button (in front of `fix` / `recheck`)
  uint8_t main_emit = 0;            // 1 SpectateNow
  float progress = -1;              // 0..1: a thin bar under the title (the catch-up); < 0 = none
  // [3.5 SURUM-BILDIRIM, additive] a refusal because of another version (BuildMismatch, OldVersion, SPECT_BUILD): when an internet server
  // announced a newer release than this app (UiFrameInput::update), the card adds the "Yeni sürüm var" line under its action
  bool version_refusal = false;
};

enum class ToastKind : uint8_t { Info, Good, Warn, Drop };   // Drop: "<isim> koptu, karakteri yerinde duruyor"

struct UiToast {
  uint32_t id = 0;
  UiText text;
  ToastKind kind = ToastKind::Info;
  float age_s = 0;
  float ttl_s = 4.0f;               // app/ removes it after ttl; the UI fades the last second
  bool wrap = false;                // [3.7 Q-IOS4] a board pill that wraps instead of "…" (the iOS expiry notice: every word counts)
};

// Automation: text a UI-owned field should take (verbs ui_name, ui_inet, ui_ip, room name, chat draft).
// The UI applies each serial once. Field ids: "name" "server" "ip" "room_name" "chat".
struct UiTextOverride {
  std::string field;
  std::string text;
  uint32_t serial = 0;
};

// Automation: screenshot-state hooks of the U2 `ui` family that only change how the UI draws
// (ui_notice_detail on|off, ui_inet_edit on|off, ui_logs on|off, ui_listen <btn>, ui chat on|off,
// ui p1pad on|off, ui room_name on|off). Verb and arg are passed through; unknown verbs are ignored.
struct UiDebugCmd {
  std::string verb;
  std::string arg;
  uint32_t serial = 0;
};

// ─────────────────────────────── [track D, additive] the real DS BIOS ──────────────────────────────
// PLAN 8.1 rulings 20/32: 2.0 runs on the real DS BIOS and firmware, the same files for everyone; they are never
// shipped. Without them (or with a wrong one) LAN and İnternet rooms are blocked (everyone in a room needs the same
// BIOS, the network identity refuses mixed rooms); single player and party start with the built-in FreeBIOS.
enum class BiosStatus : uint8_t { Ready, Missing, Invalid };

// [v3-upscale, additive] the "Görüntü filtresi" row. The choice is saved per device (the Switch: per mode, docked and
// handheld). Turning a filter on runs a short check (the host measures 3 s with the filter drawn; below 59.5 FPS it
// is not turned on); during play a watchdog turns it off after 10 s under 59.5 FPS.
struct UiDisplayFilter {
  // --- app/ fills ---
  DisplayFilter chosen = DisplayFilter::Standard;   // the saved choice (the Switch: of the current mode)
  UiText note;                      // the last check / watchdog result ("" = none)
  bool note_warn = false;           // the note says "not turned on" / "turned off"
  bool switch_docked = false;       // the Switch: `chosen` belongs to the docked mode (false: handheld)
  // --- host/ fills ---
  uint8_t offered = 0;              // bit (1 << DisplayFilter) per filter this build offers; 0 = no filters (the row
                                    // shows Standart only, greyed, with a note); Standard is always offered
  bool available = false;           // the host can run them now (GL 3.3 core / ES 3.0 context opened)
  uint8_t unfit = 0;                // [AND-15] bits of `offered` that are greyed on this device (present/filter_offer.h:
                                    // measured never to fit, or the TEST knob); a greyed saved choice shows as Standart
  bool checking = false;            // the check runs: the UI shows "Deneniyor…" and the time left
  DisplayFilter checking_filter = DisplayFilter::Standard;
  float check_left_s = 0;
  DisplayFilter active = DisplayFilter::Standard;   // what the screen shows now (debugging, ui_host states)
};

struct UiBios {
  BiosStatus status = BiosStatus::Ready;   // Ready by default, so hand-built frames (ui_host fixtures) draw as before
  std::string dir_display;                 // the folder in use (Ready / Invalid) or where to put the files (Missing)
  std::vector<std::string> bad_files;      // Invalid: the files that failed ("bios7.bin"), in bios7, bios9, firmware order
};
inline bool bios_blocks_rooms(const UiBios& b) { return b.status != BiosStatus::Ready; }

// ───────────────────────── [v22-replay, additive] match replays (moved verbatim from ui/replay/replay_view.h) ─────────────
// What the replay UI reads and emits (task H; docs/V22_REPLAY.md, docs/V22_REPLAY_WIRE.md). Field names follow
// app/replay/replay_store.h ReplayInfo, so the app maps one onto the other field by field.
enum class UiReplayCompat : uint8_t { Ok, OtherVersion, OtherBios, Damaged };   // = replay::ReplayCompat

struct UiReplaySeat {
  int slot = 0;
  std::string name;
};

// One row of "Tekrarlar" (= ReplayInfo, plus `when`).
enum class UiShareState : uint8_t { None, Off, Ready, Sending, Done, Failed };   // [3.7 P-YEREL]
struct UiReplayEntry {
  std::string path;                 // the id the actions carry back
  std::string file_name;
  int64_t created_unix = 0;
  std::string when;                 // app: replay::when_text(created_unix, language) -> "21 Eki 23:40"
  std::string room_name;
  std::string room_kind;            // "lan" | "internet" | "party"
  std::vector<UiReplaySeat> players;
  uint32_t duration_ms = 0;         // 0 when partial (no END)
  uint16_t rounds = 0;
  uint64_t size_bytes = 0;
  bool pinned = false;              // Kalıcı (kept/), else Otomatik
  bool partial = false;             // Yarım
  UiReplayCompat compat = UiReplayCompat::Ok;
  // [3.7 P-YEREL, additive] "Sunucuya gönder": a LAN match this device hosted (its server recording is on the disk, never the replay
  // file itself). None = no button (not a LAN match of this host); Off = greyed with `share_note` as its reason ("off": the server does
  // not take uploads, "noserver": no internet server set, "probe": the server is being asked); Ready; Sending (`share_progress`);
  // Done (`share_note` "stored" | "exists"); Failed (`share_note` = rshare::err_note, or "net"; the button sends it again).
  UiShareState share = UiShareState::None;
  std::string share_note;
  float share_progress = 0;
  bool analysed = false;            // [3.7 P-ANALIZ, additive] an «Analiz» result of this file is stored (the row shows it, no button)
  bool server = false;              // [3.7 P-ANLAR, additive] a server replay kept on this device (room_kind "server"): always Kalıcı, no Kaydet
  // [3.7 P-OZET, additive] «Maç özeti» of an analysed file (app/replay/summary.h): -1 = none offered (not analysed, or no video here), 0 = the
  // analysis found no moment («Öne çıkan an yok»), else the moments the summary shows, of them `ozet_stars` ★, `ozet_ms` long (the end card
  // included). `ozet_auto`: the file is being analysed by itself after its match (no card; the row says so)
  int ozet = -1;
  int ozet_stars = 0;
  uint32_t ozet_ms = 0;
  bool ozet_auto = false;
  uint32_t video_ms = 0;            // [3.7 P-CILA3, additive] how long «Videoya çevir» of an analysed file is (every picture; 0 = not known: duration_ms)
};

// [h265, additive] "Videoya çevir": the export card that replaces the rows while a job exists (docs/v31/w1_H265.md)
enum class UiExportState : uint8_t { None, Running, Done, Failed };
struct UiReplayExport {
  UiExportState state = UiExportState::None;
  std::string title;                // "21 Eki 23:40 · Oda" (the replay being exported)
  std::string file_name;            // the .mp4
  std::string folder;               // where it is (Done)
  float fraction = 0;               // 0..1
  float speed_x = 0;                // video seconds per wall-clock second
  uint32_t eta_s = 0;               // seconds left at that speed (0 = not known yet)
  std::string error;                // Failed: the reason (English, short); not drawn since ruling 148 (the card has a fixed text, this goes to the log)
  // [3.7 P-KLIP, additive] the card is a clip's (the replay player's «Klip»): its own texts; Done offers `clip_share` (1 = «Klasörü
  // aç»: desktops, 2 = «Paylaş»: phones, 0 = none) and, with `clip_resume`, «Tekrara dön» (the replay again at the clip's moment)
  bool clip = false;
  uint8_t clip_share = 0;
  bool clip_resume = false;
  bool moments = false;             // [3.7 P-VIDEO1] a clip card whose file is a video of marked moments: it says «video», not «klip»
  bool phone = false;               // [3.7 P-TELEFON] «Videoya çevir» on a phone or tablet: keep the app in front, minutes left; Done: «Paylaş» (clip_share 2)
  // [3.7 P-GALERI, additive] phones: where the finished video is, one sentence of the app; Failed: no video because the gallery was refused ("" = neither)
  std::string place;
  std::string refused;
  bool spiker = false;              // [3.7 Z-FILM] Running: the match commentator's lines are still being written
};

// [B5-2, additive] the "Sunucu" tab of Tekrarlar: the internet server's stored matches (docs/v35/B5-2.md). `available` false (the
// spectator / replay switches off, a build that cannot watch or play) = no tab at all: the board is the 3.1 / 3.5 one.
enum class UiSrvState : uint8_t { Idle, Loading, Ready, Unavailable, Failed };
// problem codes (what the card says): "off" (this server keeps no replays), "old" (an older server), "net" (no answer), "busy",
// "notfound", "bad" (a damaged or changed file), "disk", "other_build" (the match was played by another version of the app)
struct UiSrvEntry {
  std::string id;                   // 64 hex: the id the actions carry back
  int64_t created_unix = 0;
  std::string when;                 // "21 Eki 23:40"
  std::vector<UiReplaySeat> players;
  uint32_t duration_ms = 0;
  uint64_t size_bytes = 0;
  bool cached = false;              // downloaded already: "Oynat" starts at once
  std::string src;                  // [3.7 P-YEREL, additive] "lan" | "party": a match a player sent in; "" = an internet room's
  std::string by;                   // [3.7 P-YEREL, additive] who sent it (cleaned), "" when none
  bool analysed = false;            // [3.7 P-ANALIZ, additive] cached and an «Analiz» result of the file is stored
  bool kept = false;                // [3.7 P-ANLAR, additive] «Kaydet»: kept on this device (it is in "Bu cihazda" too; no button)
  bool ozet_auto = false;           // [3.7 Q-TELEFON3, additive] it is being analysed by itself: the row says so; «Analiz» shows that job's card
  int ozet = -1;                    // [3.7 P-OZET, additive] as UiReplayEntry
  int ozet_stars = 0;
  uint32_t ozet_ms = 0;
};
struct UiSrvReplays {
  bool available = false;
  bool tab = false;                 // the Sunucu tab is the shown one
  UiSrvState state = UiSrvState::Idle;
  std::string problem;              // Unavailable / Failed: the code above
  std::vector<UiSrvEntry> entries;  // newest first
  bool more = false;                // the server has older ones than the page limit
  // a download (the card replaces the rows)
  bool dl_active = false;
  bool dl_keep = false;             // [3.7 P-ANLAR, additive] the download is a «Kaydet»: kept when it is done, not played
  bool dl_waiting = false;          // the server asked to wait (REPLAY_BUSY): the bar stands still, a line says so
  std::string dl_title;             // "21 Eki 23:40 · Ayşe, Mert"
  uint64_t dl_got = 0, dl_total = 0;
  std::string dl_error;             // the card's code (see above); the card stays until "Kapat" / "Tekrar dene"
  bool can_analyse = false;         // [3.7 P-ANALIZ, additive] a cached row gets «Analiz» (UiReplayList::can_analyse)
  int hidden = 0;                   // [3.7 P-CILA2 H-428, additive] stored matches of another version, left out of `entries` (this build cannot play them)
};

// [3.7 P-ANALIZ, additive] «Analiz» (docs/v37/P-ANALIZ.md): the card that takes the rows' place (both tabs) while an analysis runs /
// has just finished or failed. Running: the replay, a progress bar, "Tur x / y", İptal. Done: how many moments and stars, «Oynat»
// (the replay with its complete «Öne çıkan anlar»), Tamam. Failed: Tamam.
enum class UiAnalysisState : uint8_t { None, Running, Done, Failed };
struct UiReplayAnalysis {
  UiAnalysisState state = UiAnalysisState::None;
  std::string title;                // "16 Ara 21:55 · Oda"
  bool server = false;              // the replay is a server one (`path` = its id)
  std::string path;                 // the device path / the server id («Oynat»)
  float fraction = 0;               // 0..1
  int round = 0, rounds = 0;        // the round being played, of how many (0 = unknown)
  int moments = 0, stars = 0;       // Done: the rows of the list and how many of them are starred
};

struct UiReplayList {
  UiSrvReplays server;              // [B5-2, additive]
  bool can_analyse = false;         // [3.7 P-ANALIZ] the host runs «Analiz» (AppConfig::replay_analysis): the rows' button is drawn
  UiReplayAnalysis analysis;        // [3.7 P-ANALIZ] state != None: the card replaces the rows
  bool can_export = false;              // [h265] the host can encode HEVC and the build plays replays: "Videoya çevir" is drawn
  // [3.5 VIDEO-CERCEVE] the export dialog's start values (the last choice, from the settings)
  DisplayFilter video_filter = DisplayFilter::Xbrz;   // Standard = "Filtresiz"
  bool video_framed = true;                           // Çerçeve: "Çerçeveli" (A1) / "Yok"
  bool video_high = false;                            // [3.7 P-VIDEO2] Kalite: "Normal" / "Yüksek"
  int video_high_ok = 3;                              // the device's encoder takes Yüksek: bit 0 framed, bit 1 bare
  // [3.7 P-TELEFON, additive] «Videoya çevir» on a phone or tablet: ms this device needs per second of video (video_cost_index; all 0 = a
  // desktop: the window says nothing about the time) and the largest file its writer makes (0 = any)
  std::array<int, 4> video_cost{};
  uint64_t video_max_bytes = 0;
  bool video_spiker = true;                           // [3.7 Z-FILM, additive] «Spiker» of both windows
  bool video_captions = true;                         // [3.7 P-OZET, additive] «Yazılar» of «Maç özeti» (the same choice as «Video oluştur»)
  int ozet_high_ok = 3;                               // [3.7 P-OZET, additive] «Maç özeti»: what the clip encoder takes at Yüksek (as video_high_ok)
  UiReplayExport export_job;            // [h265] state != None: the card replaces the rows
  std::vector<UiReplayEntry> entries;   // newest first
  bool recording_on = true;             // Ayarlar "Oyunları kaydet"
  int keep_auto = 50;                   // how many automatic ones are kept (the app fills the platform's / settings' value)
  std::string focus_path;               // the row to focus when the board opens (e.g. the one just played)
  bool can_play = true;                 // [v22-replay wire] false: this build cannot play replays (Oynat greyed)
};

// [3.6 G-ONE-CIKAN-2] one row of «Öne çıkan anlar» (app/replay/highlight_list.h Row): the round (the player's own "Tur k" count; 0 =
// before the first), the seconds into it, the event kinds (app/replay/highlights.h Kind values, time order), the
// seats (bit = DS aid: the replay's roster names them), the star and whether there was a lot of talk around it.
struct UiHighlight {
  int round = 0;
  uint32_t at_s = 0;
  std::vector<uint8_t> kinds;
  std::vector<uint16_t> counts;   // [3.7 P-ANLAR] per kind (highlight_list.h Row::counts); a kick duel shows its kicks
  uint8_t seats = 0;
  bool talk = false;      // [3.7 P-ANLAR] a lot of talk around it (3 or more players): the talk icon
  bool star = false;      // [3.7 P-ANLAR] a big event (★): only a mark, the rows are in the match's order
  uint8_t talkers = 0;    // [3.7 P-ANALIZ] who was heard around it (bit = DS aid), apart from the seats of the event
  bool marked = false;    // [3.7 P-VIDEO1] the player marked it for the video
};

// The playback bar (a replay session is running).
struct UiReplayPlayer {
  std::string room_name;
  std::string when;
  bool paused = false;
  int speed = 1;                    // 1, 2 or 4 (DS frames per present)
  int round = 1;                    // k of n (1-based); rounds 0 = unknown
  int rounds = 0;
  uint32_t t_ms = 0;                // position / total
  uint32_t total_ms = 0;
  bool can_next_round = false;      // a later SEED or round_start mark exists
  bool seeking = false;             // "İleri sarılıyor…": running unpaced to the next round
  int seek_pct = -1;                // [3.7 P-CILA4] how far that run is (-1 = its end is not known)
  bool ended = false;               // past the last tick: paused on the last frame
  bool can_prev_round = false;      // [DURUM-TEKRAR] "Önceki tur": a round before the one being watched (drawn only when true)
  // [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar»: the rows (best first), whether the list is still growing while the file plays (1) or
  // complete (2; 0 = no list: a single-player file), the row the playback stands in (-1 none)
  std::vector<UiHighlight> highlights;
  int hl_state = 0;
  int hl_current = -1;
  bool can_analyse = false;         // [3.7 P-CILA4] «Analiz» in the list's card: the list is not complete and the file can be analysed
  bool can_clip = false;            // [3.7 P-KLIP] «Paylaş» is drawn: the host can encode a clip ([3.7 P-ANLAR] server replays too)
  // [3.7 P-ANLAR, additive] the start values of its settings window: the last choice, shared with UiReplayList::video_filter / video_framed
  DisplayFilter video_filter = DisplayFilter::Xbrz;
  bool video_framed = true;
  bool video_high = false;          // [3.7 P-VIDEO2] as UiReplayList's
  int video_high_ok = 3;
  // [3.7 P-VIDEO1, additive] the marks of «Öne çıkan anlar» and the video made of them: can_mark = the list is complete and this device can
  // make the video; how many rows are marked (UiHighlight::marked) and how long their video is; its captions as chosen last time
  bool can_mark = false;
  int marked = 0;
  uint32_t marked_ms = 0;
  bool video_captions = true;
  bool video_spiker = true;         // [3.7 Z-FILM]
  // [3.7 P-OZET, additive] «Maç özeti» of the file being watched: as UiReplayEntry::ozet (-1 = no button)
  int ozet = -1;
  int ozet_stars = 0;
  uint32_t ozet_ms = 0;
};

enum class ReplayActionKind : uint8_t {
  None,
  Play,         // path
  Pin,          // path ("Kaydet")
  Unpin,        // path ("Kalıcıdan çıkar")
  Delete,       // path, after the inline confirm
  Back,         // leave "Tekrarlar"
  TogglePause,  // Durdur / Devam
  SetSpeed,     // value = 1 | 2 | 4
  NextRound,    // Sonraki tur
  Exit,         // Çık (back to "Tekrarlar")
  Export,       // [h265] path ("Videoya çevir")
  ExportCancel, // [h265] "İptal" on the running export card
  ExportClose,  // [h265] "Tamam" on the finished / failed card
  ServerTab,    // [B5-2] value 0 = "Bu cihazda", 1 = "Sunucu"
  ServerRefresh,   // [B5-2] "Yenile"
  ServerOpen,   // [B5-2] path = the id: play it (downloaded first when it is not on the disk yet)
  ServerCancel, // [B5-2] "Vazgeç" on the running download
  ServerClose,  // [B5-2] "Kapat" on the error card
  ServerRetry,  // [B5-2] "Tekrar dene" on the error card (the same download again, from where it stopped)
  Share,        // [3.7 P-YEREL] path: "Sunucuya gönder" (the match's server recording goes up, never the replay file)
  PrevRound,    // [DURUM-TEKRAR] Önceki tur
  HighlightsOpen,   // [3.6 G-ONE-CIKAN-2] the bar's «Öne çıkan anlar»: opens the list card (UI-only state)
  Highlight,        // [3.6 G-ONE-CIKAN-2] value = the row (UiReplayPlayer::highlights index): play from there
  Clip,             // [3.7 P-KLIP] the bar's «Klip»; [3.7 P-ANLAR] value = video_export_value() of its settings window
  ClipShare,        // [3.7 P-KLIP] the clip card's «Paylaş» / «Klasörü aç»
  ClipResume,       // [3.7 P-KLIP] the clip card's «Tekrara dön»
  Analyse,          // [3.7 P-ANALIZ] a row's «Analiz»: path = the device path (value 0) or the server id (value 1)
  AnalyseCancel,    // [3.7 P-ANALIZ] the running card's İptal
  AnalyseClose,     // [3.7 P-ANALIZ] the finished / failed card's Tamam
  ServerKeep,       // [3.7 P-ANLAR] a server row's «Kaydet»: path = the id
  Summary,          // [3.7 P-OZET] a row's «Maç özeti»: path = the device path (a kept server replay's too), value = video_export_value()
  ServerSummary,    // [3.7 P-OZET] a Sunucu row's «Maç özeti»: path = the id, value as Summary
};

struct ReplayAction {
  ReplayActionKind kind = ReplayActionKind::None;
  std::string path;
  int value = 0;
};

inline const char* to_string(ReplayActionKind k) {
  switch (k) {
    case ReplayActionKind::None: return "none";
    case ReplayActionKind::Play: return "replay_play";
    case ReplayActionKind::Pin: return "replay_pin";
    case ReplayActionKind::Unpin: return "replay_unpin";
    case ReplayActionKind::Delete: return "replay_delete";
    case ReplayActionKind::Back: return "replay_back";
    case ReplayActionKind::TogglePause: return "replay_toggle_pause";
    case ReplayActionKind::SetSpeed: return "replay_set_speed";
    case ReplayActionKind::NextRound: return "replay_next_round";
    case ReplayActionKind::Exit: return "replay_exit";
    case ReplayActionKind::Export: return "replay_export";
    case ReplayActionKind::ExportCancel: return "replay_export_cancel";
    case ReplayActionKind::ExportClose: return "replay_export_close";
    case ReplayActionKind::ServerTab: return "replay_server_tab";
    case ReplayActionKind::ServerRefresh: return "replay_server_refresh";
    case ReplayActionKind::ServerOpen: return "replay_server_open";
    case ReplayActionKind::ServerCancel: return "replay_server_cancel";
    case ReplayActionKind::ServerClose: return "replay_server_close";
    case ReplayActionKind::ServerRetry: return "replay_server_retry";
    case ReplayActionKind::Share: return "replay_share";   // [3.7 P-YEREL]
    case ReplayActionKind::PrevRound: return "replay_prev_round";
    case ReplayActionKind::HighlightsOpen: return "replay_highlights_open";   // [3.6 G-ONE-CIKAN-2]
    case ReplayActionKind::Highlight: return "replay_highlight_row";
    case ReplayActionKind::Clip: return "replay_clip";   // [3.7 P-KLIP]
    case ReplayActionKind::ClipShare: return "replay_clip_share";
    case ReplayActionKind::ClipResume: return "replay_clip_resume";
    case ReplayActionKind::Analyse: return "replay_analyse";   // [3.7 P-ANALIZ]
    case ReplayActionKind::AnalyseCancel: return "replay_analyse_cancel";
    case ReplayActionKind::AnalyseClose: return "replay_analyse_close";
    case ReplayActionKind::ServerKeep: return "server_replay_keep";   // [3.7 P-ANLAR]
    case ReplayActionKind::Summary: return "replay_summary";          // [3.7 P-OZET]
    case ReplayActionKind::ServerSummary: return "server_replay_summary";
  }
  return "none";
}

// app/ fills both: the list on "Tekrarlar", the player while a replay plays (MatchKind::Replay)
struct UiReplay {
  UiReplayList list;
  UiReplayPlayer player;
};

// ─────────────────────────── [v3-pub, additive] the first-run Kurulum (PLAN 8.1 rulings 48, 57) ───────────────────────────
// A v3 build (CMake BLT2_V3_SETUP, the public channel) ships no ROM: the player points to their own ROM (the European
// image, checked by SHA-1). [E-FREEBIOS] ruling 283: the built-in FreeBIOS and the generated firmware for everyone, so the
// game file is the only row. Desktop: "Dosya seç" (the system file dialog) or a drop on the window; the path is
// remembered in the settings. Switch / PS4: a fixed path and "Tekrar kontrol et".
enum class SetupFileState : uint8_t { Missing, Ok, Wrong };

struct UiSetupFile {
  SetupFileState state = SetupFileState::Missing;
  std::string path_display;   // the chosen file (desktop, home shortened to ~) or the fixed SD path (Switch); "" = none yet
  UiText problem;             // Wrong (and a remembered file that went missing): one sentence on what is wrong
};

struct UiSetup {
  bool enabled = false;       // a v3 build: Kurulum exists (Gelişmiş shows "Oyun dosyaları" with "Değiştir" instead of the
                              // track-D BIOS folder line); false in 2.x builds and in hand-built frames
  std::array<UiSetupFile, 1> files{};   // 0 the game (ROM) ([E-FREEBIOS] app_api.h kSetupRows)
  bool fixed_paths = false;   // the Switch: the files sit at fixed SD paths (no picker; "Tekrar kontrol et")
  bool can_pick = true;       // desktop: "Dosya seç" opens the system file dialog (UiActionKind::SetupPick)
  bool can_drop = true;       // desktop: files dropped on the window are sorted by content
  bool ready = false;         // the game file Ok: "Devam" (UiActionKind::SetupContinue)
  bool first_run = true;      // false: opened again from Gelişmiş (a "Geri" pill; Devam saves and returns)
  UiText note;                // what the last pick or drop did ("Oyun dosyası hazır: ..."), empty = nothing yet
  bool note_bad = false;      // the note reports a refusal (drawn in red)
};

// ───────────────────────────── [v3-voice, additive] voice chat (docs/V3_VOICE.md) ─────────────────────────────
// PLAN 8.1 rulings 54 and 60: room-wide voice through the room's server, push-to-talk on a free key / trigger. Desktop
// only: on the Switch `available` is false and the UI draws nothing of it. app/ fills the settings part and the per-seat
// mute marks; the host fills the live part (link state, who speaks, own talking, the microphone list and level).
enum class VoiceLinkState : uint8_t { Off, Connecting, Live, NoVoiceServer, Rejected, Failed };

struct UiVoiceSeat {
  bool speaking = false;          // this seat's voice arrived in the last 250 ms (muted seats too: the icon says so)
  bool muted = false;             // this device does not play it (per room; the player chose it)
  bool has_voice = false;         // the seat has a live voice session on the server
};

struct UiVoice {
  bool available = false;         // the build has voice (desktop); false on the Switch: nothing is drawn
  bool enabled = true;            // Ayarlar "Sesli sohbet" on (listening + push-to-talk); off = no socket, no packet, no mic
  int volume = 100;               // others' voices 0..200 ([v3-voice2] above 100 %, ruling 76; the UI sends multiples of 5)
  bool always_on = false;         // "Hep açık": talk when the microphone hears speech (default off: push-to-talk); [v3-voice2]
                                  // RV-E3: the one in effect now (the pill, the seat marks, the Tab subtitle)
  std::string mic;                // chosen capture device ("" = the system default)
  std::vector<std::string> mics;  // capture devices (host; only while the Sesli sohbet board is open)
  std::string ptt_key;            // SDL scancode name, default "V"
  std::string ptt_pad;            // SDL GameController button name or "lefttrigger"/"righttrigger", default "lefttrigger"
                                  // ([v3-r-app] PLAN 8.1 ruling 82; the right trigger before it)
  std::string ptt_key_label;      // display names ("V", "LT / ZL")
  std::string ptt_pad_label;
  bool ptt_key_used_by_game = false;   // P1's keyboard map has the push-to-talk key (the board warns)
  bool ptt_pad_used_by_game = false;   // P1's pad map has the push-to-talk button (the board warns)
  bool binding_key = false;       // "Bir tuşa bas…" (keyboard) / "Kontrolcüde bir tuşa bas…" (pad); raw input goes to app/
  bool binding_pad = false;
  VoiceLinkState link = VoiceLinkState::Off;
  bool in_room = false;           // a LAN / İnternet room (voice works only there)
  bool talking = false;           // this device transmits right now
  bool ptt_down = false;          // the push-to-talk key / button is held
  float mic_level = 0;            // 0..1 while the microphone is open
  bool mic_open = false;          // the capture device is open (host)
  bool mic_silent = false;        // open but only silence for 2 s: likely no permission (the board shows where to allow it)
  bool test_source = false;       // automation: an injected microphone (BLT2_VOICE_TEST_SOURCE)
  std::array<UiVoiceSeat, kMaxPlayers> seats{};   // by slot
  // [v3-voice2, additive] PLAN 8.1 rulings 72, 75, 76 (docs/V3_VOICE2.md)
  int mic_gain = 100;             // "Senin sesin": this device's microphone level 0..200 (what the room hears; app)
  bool echo_cancel = true;        // "Yankıyı engelle" (app)
  bool noise_suppress = true;     // "Gürültüyü azalt" (app)
  bool agc = true;                // "Sesimi otomatik ayarla" (app)
  std::string toggle_key;         // the "Hep açık" toggle key (SDL scancode name), default "M" (app)
  std::string toggle_key_label;
  bool toggle_key_conflict = false;   // P1's keyboard map, a host key or the push-to-talk key has it (the board warns)
  bool binding_toggle = false;    // "Bir tuşa bas…" on the toggle key's row
  float gesture = 0;              // 0..1 while both triggers are held together (the toggle fires at 1; host)
  // RV-E3, ruling 75: always_on is this run's toggle (both triggers, the toggle key, ZL+ZR, the Switch's HOME), not the
  // saved choice: Ayarlar' Bas-konuş | Hep açık (the board, the Tab row) shows voice_always_on_saved() = the other value
  // and a note says what the next start does (app)
  bool always_on_override = false;
  // [v3-switch-voice, additive] PLAN 8.1 ruling 71 (docs/V3_SWITCH_VOICE.md): the Switch host fills these; the desktop
  // keeps the defaults (its board lists the microphones instead)
  uint8_t mic_kind = 0;           // the input the Switch found: 0 not known, 1 USB, 2 the headset jack, 3 other, 4 none listed
  bool can_talk = true;           // false: this device only listens (no input listed, or the jack has no microphone)
  bool mic_failed = false;        // the input could not be opened or stopped answering (the next press tries again)
  bool mic_refused = false;       // [3.6 PS4-MIK-YOK-YAZI] with mic_failed: the PS4 itself refuses the open (not a cable): another text
  // [v3-voice2, additive] review V3R-2 (ruling 75: a clear mark while the microphone is open): the capture is open or asked
  // to open, so the first sound it hears is sent, even while can_talk is false (the jack looked empty, or 2 s of exact
  // zeros). The "Mikrofon açık" mark shows while can_talk || mic_live (open_mic_shown). The desktop leaves it false (its
  // can_talk is always true).
  bool mic_live = false;
  // [3.6 MIK-TEST, additive] Ayarlar > Sesli sohbet's microphone test (voice/mic_test.h): the player's request (app) and what the
  // host does with it. mic_test_state: 0 off, 1 running (the bar moves), 2 waits for the focus / the window, 3 no microphone (none
  // listed, no permission, the open failed), 4 a room owns the microphone, 5 a match runs, 6 voice chat is off (voice/mic_test.h
  // MicTestState). A host without voice leaves 0.
  bool mic_test = false;           // the test is asked (app; dropped when the board is left, voice goes off or a match starts)
  bool mic_test_listen = false;    // "Kendimi duyayım": the delayed self-listen is asked (app; off at every new test)
  uint8_t mic_test_state = 0;      // host
  float mic_test_level = 0;        // host: 0..1 on the in-room bar's scale (after the cleaning and "Senin sesin")
  float mic_test_peak = 0;         // host: held 1 s
  float mic_test_gate = 0;         // host: where the "Hep açık" speech gate sits on the bar (0 = no mark)
  bool mic_test_speech = false;    // host: the gate hears speech now (the bar turns green)
};

// [v3-voice2, additive] RV-E3: Ayarlar' saved Bas-konuş | Hep açık (always_on is the one in effect now)
inline bool voice_always_on_saved(const UiVoice& v) { return v.always_on != v.always_on_override; }

// [v3-voice2, additive] ruling 77: one microphone per device. A party's local players (owner_slot >= 0) talk through
// their device's real seat, so every voice mark (speaking, muted) and the mute button of a seat use that seat's slot.
inline int voice_slot_of(const UiMember& m, int slot) {
  return m.present && m.owner_slot >= 0 && m.owner_slot < kMaxPlayers ? m.owner_slot : slot;
}

// [v3.1 NAME-SEAT] The roster member of lobby slot `slot` (UiMatch::roster is indexed by seat), nullptr when none.
inline const UiMember* roster_member_of_slot(const UiMatch& m, int slot) {
  const int seat = m.seats.aid_for_slot(slot);
  return seat >= 0 && m.roster[size_t(seat)].present ? &m.roster[size_t(seat)] : nullptr;
}

// ────────────────────────────────────────── the snapshot ──────────────────────────────────────────

// [3.5 EVT-UI, additive] The event calendar (docs/v35/EVT-UI.md; server half docs/v35/EVT-SRV.md). The app does every time
// conversion: the texts below are ready to draw, in the UI language, in this device's own time zone. Nothing here is drawn while
// `available` is false (the switch off, no internet server, a server without a calendar): the boards are then exactly the old ones.
enum class UiEvtState : uint8_t { Idle, Loading, Ready, Failed };
struct UiEventAnswer {
  std::string name;
  bool yes = false;   // "Geliyorum"; false = "Gelemiyorum" (or "Belki", see `maybe`)
  bool maybe = false; // [3.5 EVT-BELKI] "Belki" (yes is false then)
  bool me = false;    // this device's own answer
};
struct UiEventRow {
  std::string id;            // 16 hex
  std::string title, text, creator;
  std::string when;          // "Cuma 28 Kas 21:00" (+ " UTC" on a device with no zone data)
  std::string until;         // "2 gün 3 saat sonra" / "Başladı"
  bool started = false;      // the start has passed
  bool soon = false;         // within 10 minutes (or started): the yellow state
  bool mine = false;         // this device created it: "İptal et"
  bool busy = false;         // a request for this event is in flight: its buttons wait
  int my_answer = 0;         // 0 none, 1 coming, 2 not coming, 3 maybe [3.5 EVT-BELKI]
  int yes_n = 0, no_n = 0, maybe_n = 0;
  std::vector<UiEventAnswer> answers;   // in the order of the first answer
};
struct UiEvents {
  bool available = false;
  UiEvtState state = UiEvtState::Idle;
  std::string problem;       // Failed: "net" | "busy" | "bad"
  std::vector<UiEventRow> rows;   // soonest first
  bool more = false;         // the server has more than the app lists
  bool busy = false;         // a create / cancel is in flight
  std::string note;          // a refusal to show once: "full" | "limit" | "time" | "busy" | "bad" | "denied" | "notfound" | "answers_full" | "net"
  bool can_calendar = false; // the "Takvime ekle" button exists on this platform
  bool pending = false;      // [3.7 X-ODA H-129] the server has not answered yet: the Ana ekran line stands (title only)
  bool calendar_link = false;   // ... and it copies a link (phones) instead of opening a file (desktop)
  bool utc_only = false;     // this device has no zone data: every time reads UTC
  bool can_maybe = false;    // [3.5 EVT-BELKI] the server knows "Belki": the third button and the third count line exist
  // the Ana ekran line: the nearest event that has not ended
  bool home_have = false;
  std::string home_title, home_when, home_until;
  bool home_soon = false;
  // the reminder card (an event's time has come while the app is open)
  bool reminder = false;
  std::string rem_title, rem_when;
  // the "Yeni etkinlik" form's choices: the next days (local, from today), the day and time it opens on
  std::vector<std::string> days;
  int default_day = 1;
  int default_minutes = 21 * 60;
};


// [3.7 W-LIDER, additive] the internet server's leaderboard (rulings 328-331; docs/v37/W-LIDER.md). app/ fills it (all default = nothing
// drawn): `available` = an internet server address is set (the "Liderlik" button on İnternetten Oyna). Every text was cleaned by app/
// (app/stats/stats_wire.h). `v` holds kStatsCols numbers in ui/stats_result.h kStatsColNames order.
// The columns of the server's table (net/blt2-net proto/lobby.rs): a seat's card holds kStatsSeatCols numbers (STATS_SEAT_COLS order), a row
// kStatsCols (STATS_COLS: games, wins, then the seat columns); the sort keys (STATS_SORTS): "" = the default order (wins, win rate, kills),
// "rate" and "kd" computed. Shared by the UI (ui/stats_result.h, the board) and app/ (app/stats/stats_wire.h).
constexpr int kStatsSeatCols = 14;
constexpr int kStatsCols = 16;
inline const char* const kStatsColNames[kStatsCols] = {"games", "wins", "rounds", "kills", "deaths", "self", "kick", "throw",
                                                       "combo", "streak", "grave", "items", "bombs", "goals", "steals", "kahin"};
inline const char* const kStatsSorts[] = {"",      "games", "wins",   "rate",  "rounds", "kills", "deaths", "kd",     "self",  "kick",
                                          "throw", "combo", "streak", "grave", "items",  "bombs", "goals",  "steals", "kahin"};
constexpr int kStatsSortCount = int(sizeof(kStatsSorts) / sizeof(kStatsSorts[0]));
constexpr uint32_t kStatsSeatValueMax = 1000000;   // net/blt2-net lobby_stats.rs SEAT_VALUE_MAX
constexpr uint32_t kStatsRoundsMax = 1000;         // ROUNDS_MAX
enum class UiStatsState : uint8_t { Idle, Loading, Ready, Failed, Off /* this server keeps no leaderboard */ };
struct UiStatsRow {
  uint32_t rank = 0;            // 0 = a row of this device the others do not see (its toggle is off)
  std::string name, device;
  bool guest = false;           // a Party guest of that device
  bool mine = false;            // one of this device's rows
  std::array<uint64_t, kStatsCols> v{};
};
struct UiStats {
  bool available = false;
  UiStatsState state = UiStatsState::Idle;
  bool on = false;              // the device's "İstatistiklere gir" (settings; default off, ruling 331)
  std::string sort;             // "" = the default order (wins, win rate, kills); else a kStatsSorts key
  uint32_t total = 0;           // the rows the server lists (hidden devices left out)
  std::vector<UiStatsRow> rows; // the top rows, in order
  std::vector<UiStatsRow> mine; // this device's own rows
  bool busy = false;            // a toggle / reset is on its way
  std::string note;             // one line to show: "reset" (done) | "net" | "busy" | "limit" | "bad"
};

// [3.7 X-MASTER, additive] "Sunucular" (docs/v37/X-MASTER.md): the server list a master gives (listing is opt-in for a server), each
// server's ping as this device measured it, and the password panel of a server that has one. `available` = the app has a lobby client.
enum class UiServersState : uint8_t { Idle, Loading, Ready, Failed };
struct UiServerRow {
  std::string addr;             // "ip:port" (the row's id)
  std::string name, version;    // cleaned by the app
  uint32_t players = 0, rooms = 0;
  float ping_ms = -1;           // < 0 = no answer
  bool password = false;        // the lock icon
  bool compatible = true;       // false: another protocol ("Farklı sürüm", greyed, cannot be picked)
  bool remembered = false;      // a password is remembered for it
  bool current = false;         // the internet server in use
};
struct UiServers {
  bool available = false;
  UiServersState state = UiServersState::Idle;
  bool cached = false;          // the master did not answer: the last list is shown
  std::string master;           // the list's address in use ("" = none: no internet server and none typed)
  std::string master_typed;     // the "Liste adresi" field ("" = the default: the internet server's host)
  std::vector<UiServerRow> rows;   // sorted by ping (no answer last)
  std::string note;             // "net" | "limit" | "bad" | "nomaster" | "old" | "picked" (one line)
  bool busy = false;
  // the password panel: open for `pw_addr` (a listed server or the internet server in use); pw_note "" | "wrong" | "rate" | "bad"
  std::string pw_addr, pw_name, pw_note;
};

// [3.7 Z-ANAHTAR, additive] "Spiker" (from Ayarlar; docs/v37/Z-ANAHTAR.md): the player's own Claude key. The key itself never comes here, only its last
// four characters. `available` = this build has the system's safe store and its HTTPS (never on the Switch / PS4: no film there).
enum class OwnKeyKept : uint8_t { None, Here, Locked };
struct UiOwnKey {
  bool available = false;
  OwnKeyKept kept = OwnKeyKept::None;
  std::string tail;             // Here: "AB12"
  bool busy = false;            // being stored, removed or tried: the buttons wait
  bool checking = false;        // «Dene» runs
  UiText note;                  // what the last press did
  bool note_good = true;
};

// [v22-party, additive] V22 online party ("Odaya katıl / Oda kur" on Bu Bilgisayarda Oyna): this device's local players
// go into a LAN / İnternet room together. While `active` the LAN / İnternet boards show the list with a Vazgeç, and the
// rows of servers without the feature (UiRoomRow::supports_party) or without enough free seats cannot be joined.
struct UiPartyRoom {
  bool active = false;
  int local_players = 0;            // P2.. of this device (1..7), besides P1
  std::vector<std::string> names;   // P1 first, then the names the room shows for P2..
  bool seating = false;             // in a room: SetLocalPlayers sent, the room does not show them yet (OYUNA BAŞLA waits)
};

// [3.5 SURUM-BILDIRIM, additive] (docs/v35/SURUM-BILDIRIM.md, ruling 265): the newest released version the internet server
// announced in its room list (app/: the İnternetten Oyna poller keeps the highest build it saw since the app started). Only a
// notice: the UI shows the text, nothing is ever opened, downloaded or run. Both texts were checked and cleaned by app/ with
// app/latest_text.h (untrusted server text). The UI compares `build` with this app's own build number (ui/build_stamp.h) and
// shows the "Yeni sürüm var" card once per start; an equal or older build shows nothing.
struct UiUpdate {
  bool known = false;
  std::string version;              // 1..16 of 0-9 A-Z a-z . - + (inner spaces)
  uint32_t build = 0;               // 1..2^31-1
  std::string download;             // one line of text (a web address, say); "" = none; shown as text only
};

// [3.6 DURUM-UYGULAMA, additive] round-start state transfer (docs/v36/DURUM-UYGULAMA.md, ruling 287). All default = off: no
// card, no line, no pill on any board. Filled only while the durum flag is on (BLT2_DURUM=1 / SessionConfig::durum).
struct UiDurumAsk {                 // a newcomer the host must answer ("asked" in SeedState); never a returning own seat
  int spect = 0;                    // the spectator id the answer names (JoinAnswer)
  std::string name;                 // the newcomer's name as the server gave it (untrusted text, shown as text only)
  float left_s = 0;                 // seconds until the silence rule answers "no" (H-299); 0 = at the next round start
};
struct UiDurum {
  bool on = false;                  // the flag is on and this station takes part (host uploader or a joining newcomer)
  bool host = false;                // this station is the room's host (the uploader)
  std::vector<UiDurumAsk> asks;     // open questions, oldest first (the card shows the first one)
  std::vector<std::string> returning;   // names coming back to their own seats this round (never asked; ruling 287)
  bool hold = false;                // Results: the host's OK is held for a granted newcomer that is not ready yet
  float hold_left_s = 0;            // seconds until the 1-minute cap lets the round go without it
  std::string hold_name;            // whom the host waits for (the first not-ready one)
  // progress line (every screen, host and newcomer): 0 = nothing to show
  int xfer = 0;                     // 1 sending the state (host), 2 receiving it (newcomer), 3 loading it (newcomer), 4 ready
  int pct = 0;                      // 0..100 of the current container
  int stage = 0;                    // newcomer: 1 asked (waiting for the host), 2 granted, 3 refused, 4 missed (next round), 5 failed
  // the newcomer's restored bets' board: set once per load (serial raised); the UI applies `restore_text` to its BahisBoard
  // when UiKarne::tracker equals `restore_tracker` (the restored scorecard), so both start from the host's J
  uint32_t restore_serial = 0;
  uint32_t restore_tracker = 0;
  std::string restore_text;
};

struct UiFrameInput {
  UiTiming timing;                  // host
  UiWindow window;                  // host
  UiInputInfo input;                // host
  UiPlatform platform;              // app (static)
  UiIdentity identity;              // app (static)

  AppState state = AppState::Home;  // app
  UiSettings settings;              // app
  UiLan lan;                        // app
  UiInternet internet;              // app
  UiAdvanced advanced;              // app
  UiParty party;                    // app
  UiControls controls;              // app
  UiRoom room;                      // app (+ room.input_delay_L from host)
  UiBoot boot;                      // app
  UiMatch match;                    // app (roster, kind) + host/session (the rest)

  std::optional<UiProblem> problem; // app: the card to show over the current screen, if any
  UiRejoin rejoin;                  // app ([3.5 DONUS-DUGME, additive]): the return offer's red button on Ana ekran / LAN / İnternet
  std::vector<UiToast> toasts;      // app: newest last
  std::vector<UiTextOverride> text_overrides;   // app (automation)
  std::vector<UiDebugCmd> debug_cmds;           // app (automation)
  UiBios bios;                      // app ([track D, additive]): Ana ekran cards, LAN/İnternet blocking, Gelişmiş line
  AppState back_to = AppState::Home;  // app ([task E, additive]): where "Geri" returns from the current board (the top
                                      // of the app's back stack); Ayarlar opened from the Tab menu = MatchMenu
  UiPartyRoom party_room;           // app ([v22-party, additive])
  UiReplay replay;                  // app ([v22-replay, additive]): Tekrarlar and the playback bar
  UiSetup setup;                    // app ([v3-pub, additive]): the Kurulum board (AppState::Setup)
  UiDisplayFilter display;          // app + host ([v3-upscale, additive]): Ayarlar > Ekran "Görüntü filtresi"
  UiVoice voice;                    // app (settings, mutes) + host (live state) ([v3-voice, additive])
  UiEvents events;                  // app ([3.5 EVT-UI, additive]): the event calendar; all default = nothing new on any board
  UiStats stats;                    // app ([3.7 W-LIDER, additive]): the leaderboard; all default = nothing drawn
  UiServers servers;                // app ([3.7 X-MASTER, additive]): the server list; all default = nothing drawn
  UiOwnKey own_key;                 // app ([3.7 Z-ANAHTAR, additive]): the player's own Claude key; all default = nothing drawn
  UiGuestEntry guest_entry;         // app ([3.5 YEREL-AD, additive]): the local guests' name sheet
  UiJoinCode join_code;             // app ([3.5 SEC-8, additive]): the code card of a private room
  UiSpeed speed;                    // app ([3.5 HIZ-KAPI, additive]): the device speed-test card
  UiUpdate update;                  // app ([3.5 SURUM-BILDIRIM, additive]): the newest version an internet server announced
  UiDurum durum;                    // app ([3.6 DURUM-UYGULAMA, additive]): the state-transfer question card, held OK, progress line
};

// ──────────────────────────────────────────── actions ─────────────────────────────────────────────

// Payload convention (UiAction fields): text, text2 = strings; index = seat/player/row; value = enum or
// bool as int. Unused fields stay default. Every kind is listed with its payload:
enum class UiActionKind : uint16_t {
  None = 0,

  // navigation
  Navigate,               // value = (int)AppState target in {Home Party Lan Internet Settings Advanced Controls};
                          // index = player for Controls (Tuşlar button), else -1. App keeps the back stack.
                          // [v3.1 LDN-7, additive] target Lan from LAN'da Oyna's selector (platform.can_wireless only):
                          // index 0 = Wi-Fi, 1 = Kablosuz. The Switch host takes it (host/switch/ldn/ldn_ui.h); the app
                          // never sees it (it would only stay on Lan)
  Back,                   // "Geri": app picks the target (Settings returns to where it was opened from, ...)

  // rooms
  HostLanRoom,            // Oda Kur on LAN'da Oyna (never emitted when platform.can_host_lan is false)
  HostInternetRoom,       // Oda Kur on İnternetten Oyna
  JoinRoom,               // text = room_id, text2 = server_addr (UiRoomRow)
  LeaveRoom,              // "Odadan çık"; from the Tab menu also ends a single/party session (app decides by match.kind)
  StartMatch,             // OYUNA BAŞLA (host)
  SetReady,               // Hazırım toggle: value = 1/0
  SendChat,               // text
  SetRoomName,            // text ("" = automatic name)
  ConnectByIp,            // IP ile Bağlan: text = address
  SaveServerAddress,      // Kaydet: text (may be empty = clear). App validates; Settings.server_* reflect the result
  TestInternet,           // Bağlantıyı test et
  StopLanServer,          // "LAN sunucusunu kapat"

  // settings (each writes the store at once; "changes are saved by themselves")
  SetPlayerName,          // text (UI truncates to 10 characters)
  SetLanguage,            // value = (int)Lang
  SetFullscreen,          // value = (int)FullscreenMode
  SetNameTags,            // value = 1/0
  SetFpsCounter,          // value = 1/0
  SetSound,               // value = 1/0
  SetTextureSmoothing,    // value = 1/0
  SetAutoBattleMenu,      // value = 1/0
  SetLobbyPort,           // value = port, 0 = default

  // party (Bu Bilgisayarda Oyna)
  PartyAdd,               // a player joins without a pad press (mouse/touch/automation)
  PartyRemove,            // index = 0-based player (P2..P8); on the Room screen [v3.1 B11] the lobby slot of a local player
  PartyStart,             // BAŞLAT with 2+ players
  StartSingle,            // BAŞLAT with 1 player: the old single-player launch, byte for byte

  // controls (Kontroller)
  ControlsSelectPlayer,   // index
  ControlsBeginListen,    // index = player, text = target (DS button / keyboard action), value = 1 for a pad button, 0 for a key
  ControlsCancelListen,
  ControlsCommitBinding,  // index = player, text = target, text2 = SDL button / scancode name, value = is_pad.
                          // The normal path needs NO UiAction: while UiControls::listening.active the HOST routes the next
                          // raw key / pad press to AppState::on_raw_input and the app commits. This kind exists for
                          // synthetic input (ui_host scripts, a future on-screen picker).
  ControlsResetDefaults,  // index = player ("Varsayılana dön")
  ControlsCyclePad,       // index = player ("Başka kontrolcü seç")
  ControlsSetMovement,    // index = player, value = (int)Movement
  ControlsShowP1Pad,      // value = 1/0 (P1 pad page vs keyboard rows)

  // in-match Tab menu (toggles reuse the Set* kinds above)
  MenuOpen,               // Tab / hold Select-− 0.6 s
  MenuClose,              // Devam / Esc / B
  ToggleFullscreen,       // flips Off <-> Borderless (F11 is handled by the host, same effect)

  // problem cards and misc
  ProblemFix,             // the yellow fix button: app runs FixKind (open Local Network / firewall settings)
  ProblemDismiss,         // closes the card
  CopyText,               // text -> clipboard (host), app shows "Adres kopyalandı."
  OpenFolder,             // value = 0 logs, 1 save/settings folder, 2 BIOS folder ([track D, additive]) (desktop only)
  Quit,

  // [track D, additive]
  BiosRecheck,            // "Tekrar kontrol et" on the BIOS cards: search and check the BIOS folders again

  // [task E, additive]
  SetVolume,              // value = game volume 0..100 (the UI sends multiples of 5); turns the sound on if it was off
  // [3.5 SES-AYRI-1, additive] Ayarlar > Ses "Müzik" / "Efektler": value = 0..100 (multiples of 5); turn the sound on if it was off
  SetMusicVolume,
  SetEffectsVolume,
  // [3.5 KUCUK-2, additive] Gelişmiş > "Yetişme payı": value = 2 | 4, [KUCUK-3] or 0 | 1 (the highest level of the late-fill catch-up's
  // cushion; this device only)
  SetLateCushionMax,

  // [v22-s1, additive]
  LeaveGuardAnswer,       // V22-BGUARD card: value = 1 "Evet" (one B goes to the game), 0 "Hayır" (the B is dropped)

  // [v22-party, additive] V22 online party
  PartyToRoom,            // "Odaya katıl / Oda kur" with 2+ players: value = 0 LAN'da Oyna, 1 İnternetten Oyna
  PartyRoomCancel,        // the boards' Vazgeç: rooms without the local players again

  // [v22-replay, additive] match replays (the board's and the bar's ReplayActions, mapped one to one by ui.cpp)
  ReplayPlay,             // text = path ("Oynat")
  ReplayPin,              // text = path ("Kaydet": kept for good)
  ReplayUnpin,            // text = path ("Kalıcıdan çıkar")
  ReplayDelete,           // text = path ("Sil", after the inline confirm)
  ReplayTogglePause,      // the bar: Durdur / Devam
  ReplaySetSpeed,         // value = 1 | 2 | 4
  ReplayNextRound,        // "Sonraki tur"
  ReplayExit,             // "Çık": back to Tekrarlar
  ReplayKeepCurrent,      // Tab menu "Tekrarı kaydet": the match being recorded is kept for good
  SetReplayRecord,        // Ayarlar "Oyunları kaydet": value = 1/0
  SetReplayKeep,          // Ayarlar "Saklanacak oyun sayısı": value = 3 | 5 | 10
  // [v3-pub, additive] the Kurulum board
  SetupPick,              // "Dosya seç": value = row (0 the game); the host opens the file dialog
  SetupContinue,          // "Devam" (only when UiSetup::ready): save the paths, go to Ana ekran
  SetupRecheck,           // "Tekrar kontrol et" (the Switch's fixed paths; desktop: the remembered files again)

  // [v3-upscale, additive]
  SetDisplayFilter,       // Ayarlar > Ekran "Görüntü filtresi": value = (int)DisplayFilter. A filter other than Standard
                          // is checked first (3 s); the app saves it only when the check passes

  // [v3-voice, additive] voice chat
  SetVoiceEnabled,        // value = 1/0
  SetVoiceVolume,         // value = 0..100
  SetVoiceAlwaysOn,       // value = 1 "Hep açık" (voice activity) / 0 push-to-talk
  SetVoiceMic,            // text = capture device name ("" = system default)
  VoiceBeginBind,         // value = 0 keyboard key, 1 pad button: the next raw press becomes the push-to-talk binding
  VoiceMuteSeat,          // index = slot, value = 1 mute / 0 unmute (this device only, for the current room)
                          // [v3-voice2] VoiceBeginBind value = 2: the "Hep açık" toggle key
  // [v3-voice2, additive] PLAN 8.1 rulings 72, 75, 76
  SetVoiceMicGain,        // value = 0..200 ("Senin sesin")
  SetVoiceEchoCancel,     // value = 1/0
  SetVoiceNoiseSuppress,  // value = 1/0
  SetVoiceAgc,            // value = 1/0
  VoiceToggleOpenMic,     // value = 1 "Hep açık" / 0 push-to-talk: the host's toggle (both triggers ~0.5 s, the toggle
                          // key); like SetVoiceAlwaysOn, plus a toast
  HostNotice,             // [3.6 PS4-MIK-YOK-YAZI] the host asks for one warning toast: value = 1 the PS4 refused the
                          // microphone, 2 the PS4 could not open the game's sound (the host sends each once per run)
  // [B1, additive] menu sounds
  SetMenuSounds,          // Ayarlar "Menü sesleri": value = 1/0
  SetMenuSoundSet,        // Ayarlar "Ses seti" (TEST channel only): value = 1..3, one of the candidate sets
  SetSonAn,               // [3.5 SONAN-35] Ayarlar "Son An": value = 1/0
  // [h265, additive] "Videoya çevir" (Tekrarlar)
  ReplayExport,           // text = path; [3.5 VIDEO-CERCEVE] value = video_export_value() of the dialog (0 = the 3.1 bare video)
  ReplayExportCancel,     // the running card's "İptal"
  ReplayExportClose,      // the finished / failed card's "Tamam"
  // [B5-2, additive] Tekrarlar' "Sunucu" tab
  ServerReplayTab,        // value 0 = "Bu cihazda", 1 = "Sunucu"
  ServerReplayRefresh,
  ServerReplayOpen,       // text = the id
  ServerReplayCancel,
  ServerReplayClose,
  ServerReplayRetry,
  ServerReplayKeep,       // [3.7 P-ANLAR, additive] text = the id: «Kaydet» (downloaded first when it is not here)
  ReplayShare,            // [3.7 P-YEREL, additive] text = the replay's path: "Sunucuya gönder"
  // [v3.1 LCAP, additive] the key-delay ceiling stepper (ruling 93): value = L 2..9; index 0 = the "Oda kur" panel (the next
  // room's ceiling, remembered), 1 = the room (its owner, outside a match: SetRoomOptions)
  SetRoomLcap,
  // [v3.1 B13, additive] Ölüler Bahsi: a dead player's pick of the round's winner. value = bahis_action_value(): the seat
  // (0..7, 15 = withdraw the pick), the points (the players alive now) and the round key. The app sends SetBet.
  // [3.6 D-KAHIN] text = the round's game tick of the pick (UiKarne::round_tick, decimal; empty = none): SetBet `at`.
  PlaceBet,
  // [MUI-2, additive] Kontroller > "Dokunmatik tuşlar" (mobile)
  SetTouchMode,           // value = TouchMode (0 Otomatik, 1 Hep açık, 2 Kapalı)
  SetTouchHaptic,         // value = 1/0 "Dokununca titreşsin"
  // [REJOIN-1, additive] the return card (docs/v35/REJOIN-1.md): "Oyuna geri dön" and, while catching up, "Vazgeç"
  RejoinMatch,
  LeftOutGo,          // [3.7 X-GIRIS] the room screen of a member the match started without: value 1 = "Katıl" (a free seat), 0 = "İzle"
  RejoinGiveUp,
  // [SEY-9, additive] spectators (docs/v35/SEY-9.md)
  SpectateRoom,           // "İzle" on a room row: text = room_id, text2 = server_addr (the app answers: the question card on a running match)
  SpectateNow,            // the question card's "Şimdi izle": join the running match (catch up first)
  SpectateNext,           // the question card's "Sonraki oyunu izle"
  SpectateStop,           // "Vazgeç" on the waiting / catch-up cards, the Tab menu's "İzlemeyi bırak" (value 1 [3.6 S10-2]: the Switch memory guard ended it)
  // [BOT-1, additive] "Yerine geç" on a room row: text = room_id, text2 = server_addr (a newcomer for a computer seat)
  TakeSeat,
  // [3.5 EVT-UI, additive] the event calendar (docs/v35/EVT-UI.md); only ever emitted while UiEvents::available
  EventsRefresh,          // "Yenile"
  EventAnswer,            // text = event id, value = 1 "Geliyorum" / 2 "Gelemiyorum" / 3 "Belki" / 0 take the answer back
  EventCreate,            // text = title, text2 = note ("" = none), index = day (0 = today, local), value = minutes after local midnight
  EventCancel,            // text = event id ("İptal et"; only the device that created it)
  EventCalendar,          // text = event id ("Takvime ekle": desktop = the .ics file opens, phones = the link is copied)
  EventReminderClose,     // the reminder card: value = 1 "Etkinlikler" (go to the screen too), 0 "Tamam"
  EventNoteClose,         // the screen's one-line answer of the server (a refusal) is dismissed
  // [3.5 YEREL-AD, additive] a local guest's name ("Adı değiştir"). Open: index = the guest's party index (1..7) on the Parti board, its
  // LOBBY slot on the room screen (value = 1, as PartyRemove). Commit: text = the typed name ("" = back to "Oyuncu N"). Cancel: no payload.
  GuestNameOpen,
  GuestNameCommit,
  GuestNameCancel,
  // [3.5 SEC-8, additive] private rooms and the host kick (docs/v35/SEC-8.md, ruling 166). Only ever emitted where the board shows the
  // control. SetRoomPrivate: the Oda Kur panel's "Özel oda" toggle, value = 1/0. JoinCodeSubmit: the code card's "Katıl", text = the code as
  // typed or picked. JoinCodeCancel: its "Vazgeç". KickSeat: the host's "At" after the in-page question, index = the member's lobby slot.
  SetRoomPrivate,
  JoinCodeSubmit,
  JoinCodeCancel,
  KickSeat,
  // [3.5 ODA-YETKI, additive] the owner's powers (rulings 213, 214), emitted only after the owner card's question: CloseRoom ("Kapat"),
  // TransferHost ("Devret", index = the new owner's lobby slot).
  CloseRoom,
  TransferHost,
  // [3.5 HIZ-KAPI, additive] the speed-test card: SpeedStart ("Şimdi dene" / "Tekrar dene"), SpeedCancel ("Vazgeç" while it runs),
  // SpeedClose ("Sonra" / "Tamam" / "Kapat"). SpeedAsk: the Gelişmiş entry opens the card.
  SpeedStart,
  SpeedCancel,
  SpeedClose,
  SpeedAsk,
  // [3.6 C-PAY-ODA, additive] the room's "Yetişme payı" (owner 7 Dec 2026): value -1 = "Oyuncu" (each its own Gelişmiş value),
  // 0 | 1 | 2 | 4 = every member uses that number; index 0 = the "Oda kur" panel (the next room's, remembered), 1 = the room (its
  // owner, outside a match: SetRoomOptions)
  SetRoomCush,
  // [3.6 DURUM-UYGULAMA, additive] the host's answer to a newcomer's question card: index = spect, value = 1 "Evet" / 0 "Hayır"
  DurumAnswer,
  // [3.6 DURUM-UYGULAMA, additive] the bets' board as text (BahisBoard::save) whenever it changed while UiDurum::on: the app
  // hands it to the session (the app part of the host's next J). text = the board; never shown.
  DurumAppPart,
  ReplayPrevRound,        // [DURUM-TEKRAR, additive] the replay bar's "Önceki tur"
  LogUpload,              // [3.6 H-GUNLUK-YUKLE, additive] the log overlay's "Sunucuya gönder" (only while UiLogUpload::available and not running)
  ReplayHighlight,        // [3.6 G-ONE-CIKAN-2, additive] an «Öne çıkan anlar» row: value = its index in UiReplayPlayer::highlights
  // [3.6 TURBO-BOMBA, additive] the room's "Turbo bomba": value 0 = Kapalı, 1..4 = Açık with that many DS frames pressed and released (the
  // switch sends kUiTurboHalfDefault); index 0 = the "Oda kur" panel (memory only), 1 = the room (its owner, outside a match: SetRoomOptions)
  SetRoomTurbo,
  // [3.6 MIK-TEST, additive] Ayarlar > Sesli sohbet's microphone test: value 1 = start, 0 = stop (only on that board, voice on, no room
  // and no match); its "Kendimi duyayım" box: value 1/0 (only while the test is asked)
  VoiceMicTest,
  VoiceMicTestListen,
  SetBombTurbo,           // [3.6 TURBO-AYAR, additive] Ayarlar "Turbo bomba": value = 1/0
  // [3.7 W-LIDER, additive] the leaderboard (docs/v37/W-LIDER.md). StatsResult: a room match's finished game, once, when its card has shown
  // for a moment (text = ui/stats_result.h stats_result_text; the app sends it only to an internet room whose state carries `stats`).
  // The page: StatsRefresh ("Yenile"), StatsSort (text = a kStatsSorts key), StatsToggle ("İstatistiklere gir": value 1/0), StatsReset
  // ("İstatistiklerimi sıfırla", after the page's own question).
  StatsResult,
  StatsRefresh,
  StatsSort,
  StatsToggle,
  StatsReset,
  // [3.7 X-MASTER, additive] the Sunucular board: ServersRefresh ("Yenile"), ServerPick (text = "ip:port" of a row), ServerPassword (text =
  // the password typed, value = 1 remember / 0 this run only; the app keeps only the derived key), ServerPasswordOpen (text = the address
  // the panel is for; "" = the internet server in use), ServerPasswordCancel, MasterAddress (text = the "Liste adresi" typed; "" = default)
  ServersRefresh,
  ServerPick,
  ServerPassword,
  ServerPasswordOpen,
  ServerPasswordCancel,
  MasterAddress,
  SetRoomCast,            // [3.7 P-LANCAST, additive] the LAN room owner's "İnternetten izlenebilsin": value 1 = on, 0 = off (only while UiRoom::cast_can)
  // [3.7 P-KLIP, additive] the replay player's «Klip» (only while UiReplayPlayer::can_clip): a short MP4 of the moment being watched;
  // the clip card's «Paylaş» (phones: the system's share sheet) / «Klasörü aç» (desktops) and «Tekrara dön» (the replay again, paused
  // at that moment)
  ReplayClip,             // [3.7 P-ANLAR] value = video_export_value() of the settings window (0 = the bare picture, 512x768)
  ReplayClipShare,
  ReplayClipResume,
  SetTouchDpad,           // [3.7 T-DPAD, additive] Kontroller > Dokunmatik tuşlar "Yön tuşu": value 0 = Sabit, 1 = Serbest
  // [3.7 P-ANALIZ, additive] «Analiz» in Tekrarlar: text = the device path (value 0) or the server replay's id (value 1); its card's
  // İptal and Tamam
  ReplayAnalyse,
  ReplayAnalyseCancel,
  ReplayAnalyseClose,
  // [3.7 P-VIDEO1, additive] «Öne çıkan anlar» (only while UiReplayPlayer::can_mark): value = the row, its mark on / off; every ★ row
  // marked; no row marked; «Video oluştur»: one MP4 of the marked ones, value = video_export_value() of the settings window
  ReplayMark,
  ReplayMarkStars,
  ReplayMarkClear,
  ReplayMarkVideo,
  // [3.7 P-OZET, additive] «Maç özeti»: value = video_export_value() of the settings window; index = 0: text = a device path (a kept server
  // replay's too), 1: text = a Sunucu row's id, 2: the replay being watched (text empty)
  ReplaySummary,
  // [3.7 Z-ANAHTAR, additive] the page "Spiker": OwnKeyPaste ("Yapıştır": the host reads the clipboard), OwnKeySave (text = the key typed; it goes to
  // the system's store and nowhere else: never log this action's text), OwnKeyCheck ("Dene"), OwnKeyErase ("Sil", after the page's own question)
  OwnKeyPaste,
  OwnKeySave,
  OwnKeyCheck,
  OwnKeyErase,
};

// [PARTY-MOB] The name of the touch controller's SDL virtual pad (host/desktop/host_loop.cpp attaches it, session/sdl_io.h kTouchPadName
// is the same text; a host test pins that). The app writes it into P1's pad.match in a tablet Party's input config.
inline constexpr const char* kTouchPadDeviceName = "Octoblast touch controller";

// [MUI-1] A mobile platform's controller rule, the one "a pad is connected" state: while a pad is connected (UiInputInfo::pads_connected)
// it plays player 1 and the touch controller goes away, on a phone and on a tablet alike (ruling 450; it replaces the tablet half of ruling 175).
// `touch_p1` (UiInputInfo::touch_p1) is the exception: controllers are connected, but none of them is player 1's.
// Used for the match geometry (mobile_match_geom's `pad`) and the layout queries below.
//   [MUI-2] the mode (UiSettings::touch_mode) decides first: Kapalı = the controller is never there (the picture fills its area, as
//   with a pad); Hep açık = it is always there, pad or not; Otomatik (the default, and what this function was before) = the rule above.
inline bool ui_pad_plays_p1_for(TouchMode mode, int pads_connected, bool touch_p1, MatchKind kind) {
  if (kind == MatchKind::Replay) return false;   // a replay has no input: its bar takes the controller's area
  if (mode == TouchMode::Off) return true;
  if (mode == TouchMode::Always) return false;
  return pads_connected > 0 && !touch_p1;
}
inline bool ui_pad_plays_p1(const UiFrameInput& in) {
  return ui_pad_plays_p1_for(in.settings.touch_mode, in.input.pads_connected, in.input.touch_p1, in.match.kind);
}
// Brings the process-wide mobile switch in step with a frame (ui::init, ui::draw and the test harness call it before default_ds_rect).
inline void ui_mobile_sync(const UiFrameInput& in) {
  UiMobileState& s = ui_mobile_state();
  s.enabled = in.platform.mobile();
  s.dpi = ui_dpi(in.window);
  s.pad = ui_pad_plays_p1(in);
}
// The layout query MUI-2 (the touch controller) uses: the match geometry of this frame's window, pad rule applied. On a
// platform that is not mobile it is the desktop rule with no touch rectangles.
inline UiMobileGeom ui_match_geom(const UiFrameInput& in) {
  return mobile_match_geom(in.window.fb_w, in.window.fb_h, ui_dpi(in.window), ui_pad_plays_p1(in));
}

// [B1] What ui::draw() raised for the host to play (ui.h take_menu_sfx): the selection moved (Focus), an item was pressed
// (Confirm), B / Esc / a back button / a closing card (Back). Never raised in a match's own screen (AppState::Match: the
// bomb, pause and push-to-talk buttons), never while UiSettings::menu_sounds is off.
enum class UiSfxEvent : uint8_t { Focus, Confirm, Back };

struct UiAction {
  UiActionKind kind = UiActionKind::None;
  std::string text;
  std::string text2;
  int index = -1;
  int value = 0;
};

inline UiAction make_action(UiActionKind k, std::string text = {}, int value = 0, int index = -1, std::string text2 = {}) {
  UiAction a;
  a.kind = k;
  a.text = std::move(text);
  a.text2 = std::move(text2);
  a.index = index;
  a.value = value;
  return a;
}
inline UiAction nav_action(AppState target, int player = -1) {
  return make_action(UiActionKind::Navigate, {}, static_cast<int>(target), player);
}

// ───────────────────────────── [track C, additive] the two pure UI rules of ui.rs ─────────────────────────────
// Ported with their Rust tests (widescreen_rule, quality_colours) so that ui/ and app/ share one definition.

// The U2 widescreen rule (ui.rs frame_for): design base 1280x800 points, s = clamp(min(W/1280, H/800), 1, 2);
// w/h = the window in design points after scaling; narrow below 1180 wide, compact below 760 high.
struct UiScaleFrame {
  float scale = 1.0f;
  float w = 1280.0f;
  float h = 800.0f;
  bool narrow = false;
  bool compact = false;
};
inline UiScaleFrame widescreen_frame(float win_w, float win_h) {
  float s = win_w / 1280.0f < win_h / 800.0f ? win_w / 1280.0f : win_h / 800.0f;
  s = s < 1.0f ? 1.0f : (s > 2.0f ? 2.0f : s);
  UiScaleFrame f;
  f.scale = s;
  f.w = win_w / s;
  f.h = win_h / s;
  f.narrow = f.w < 1180.0f;
  f.compact = f.h < 760.0f;
  return f;
}
// ui.rs content_rect: the centred content column, at most 1600 points minus 40-point gutters (20 when narrow).
inline float content_width(float full_w, const UiScaleFrame& f) {
  const float gutter = f.narrow ? 20.0f : 40.0f;
  return (full_w < 1600.0f ? full_w : 1600.0f) - 2.0f * gutter;
}

// ui.rs rtt_color: green up to 50 ms ("İyi"), yellow up to the 150 ms ceiling ("Orta", PLAN 8 Q2), red above
// ("Zayıf"), grey when unknown (rtt < 0).
enum class RttQuality : uint8_t { Unknown, Good, Fair, Poor };
inline RttQuality rtt_quality(float rtt_ms) {
  if (rtt_ms < 0) return RttQuality::Unknown;
  if (rtt_ms <= 50.0f) return RttQuality::Good;
  if (rtt_ms <= 150.0f) return RttQuality::Fair;
  return RttQuality::Poor;
}

// Stable names for automation events, logs and tests (the debug-port `ui`/`events` verbs print these).
inline const char* to_string(AppState s) {
  switch (s) {
    case AppState::Home: return "home";
    case AppState::Party: return "party";
    case AppState::Lan: return "lan";
    case AppState::Internet: return "internet";
    case AppState::Settings: return "settings";
    case AppState::Advanced: return "advanced";
    case AppState::Controls: return "controls";
    case AppState::Room: return "room";
    case AppState::Booting: return "booting";
    case AppState::Match: return "match";
    case AppState::MatchMenu: return "match_menu";
    case AppState::Replays: return "replays";
    case AppState::Setup: return "setup";
    case AppState::Voice: return "voice";
    case AppState::Events: return "events";   // [3.5 EVT-UI]
    case AppState::Leaders: return "leaders";   // [3.7 W-LIDER]
    case AppState::Servers: return "servers";   // [3.7 X-MASTER]
    case AppState::OwnKey: return "own_key";    // [3.7 Z-ANAHTAR]
  }
  return "?";
}

inline const char* to_string(UiActionKind k) {
  switch (k) {
    case UiActionKind::None: return "none";
    case UiActionKind::Navigate: return "navigate";
    case UiActionKind::Back: return "back";
    case UiActionKind::HostLanRoom: return "host_lan_room";
    case UiActionKind::HostInternetRoom: return "host_internet_room";
    case UiActionKind::JoinRoom: return "join_room";
    case UiActionKind::LeaveRoom: return "leave_room";
    case UiActionKind::StartMatch: return "start_match";
    case UiActionKind::SetReady: return "set_ready";
    case UiActionKind::SendChat: return "send_chat";
    case UiActionKind::SetRoomName: return "set_room_name";
    case UiActionKind::ConnectByIp: return "connect_by_ip";
    case UiActionKind::SaveServerAddress: return "save_server_address";
    case UiActionKind::TestInternet: return "test_internet";
    case UiActionKind::StopLanServer: return "stop_lan_server";
    case UiActionKind::SetPlayerName: return "set_player_name";
    case UiActionKind::SetLanguage: return "set_language";
    case UiActionKind::SetFullscreen: return "set_fullscreen";
    case UiActionKind::SetNameTags: return "set_name_tags";
    case UiActionKind::SetFpsCounter: return "set_fps_counter";
    case UiActionKind::SetSound: return "set_sound";
    case UiActionKind::SetTextureSmoothing: return "set_texture_smoothing";
    case UiActionKind::SetAutoBattleMenu: return "set_auto_battle_menu";
    case UiActionKind::SetLobbyPort: return "set_lobby_port";
    case UiActionKind::PartyAdd: return "party_add";
    case UiActionKind::PartyRemove: return "party_remove";
    case UiActionKind::PartyStart: return "party_start";
    case UiActionKind::StartSingle: return "start_single";
    case UiActionKind::ControlsSelectPlayer: return "controls_select_player";
    case UiActionKind::ControlsBeginListen: return "controls_begin_listen";
    case UiActionKind::ControlsCancelListen: return "controls_cancel_listen";
    case UiActionKind::ControlsCommitBinding: return "controls_commit_binding";
    case UiActionKind::ControlsResetDefaults: return "controls_reset_defaults";
    case UiActionKind::ControlsCyclePad: return "controls_cycle_pad";
    case UiActionKind::ControlsSetMovement: return "controls_set_movement";
    case UiActionKind::ControlsShowP1Pad: return "controls_show_p1_pad";
    case UiActionKind::MenuOpen: return "menu_open";
    case UiActionKind::MenuClose: return "menu_close";
    case UiActionKind::ToggleFullscreen: return "toggle_fullscreen";
    case UiActionKind::ProblemFix: return "problem_fix";
    case UiActionKind::ProblemDismiss: return "problem_dismiss";
    case UiActionKind::CopyText: return "copy_text";
    case UiActionKind::OpenFolder: return "open_folder";
    case UiActionKind::Quit: return "quit";
    case UiActionKind::BiosRecheck: return "bios_recheck";
    case UiActionKind::SetVolume: return "set_volume";
    case UiActionKind::SetMusicVolume: return "set_music_volume";       // [SES-AYRI-1]
    case UiActionKind::SetEffectsVolume: return "set_effects_volume";
    case UiActionKind::SetLateCushionMax: return "set_late_cushion_max";   // [KUCUK-2]
    case UiActionKind::LeaveGuardAnswer: return "leave_guard_answer";
    case UiActionKind::PartyToRoom: return "party_to_room";
    case UiActionKind::PartyRoomCancel: return "party_room_cancel";
    case UiActionKind::ReplayPlay: return "replay_play";
    case UiActionKind::ReplayPin: return "replay_pin";
    case UiActionKind::ReplayUnpin: return "replay_unpin";
    case UiActionKind::ReplayDelete: return "replay_delete";
    case UiActionKind::ReplayTogglePause: return "replay_toggle_pause";
    case UiActionKind::ReplaySetSpeed: return "replay_set_speed";
    case UiActionKind::ReplayNextRound: return "replay_next_round";
    case UiActionKind::ReplayExit: return "replay_exit";
    case UiActionKind::ReplayKeepCurrent: return "replay_keep_current";
    case UiActionKind::SetReplayRecord: return "set_replay_record";
    case UiActionKind::SetReplayKeep: return "set_replay_keep";
    case UiActionKind::SetupPick: return "setup_pick";
    case UiActionKind::SetupContinue: return "setup_continue";
    case UiActionKind::SetupRecheck: return "setup_recheck";
    case UiActionKind::SetDisplayFilter: return "set_display_filter";
    case UiActionKind::SetVoiceEnabled: return "set_voice_enabled";
    case UiActionKind::SetVoiceVolume: return "set_voice_volume";
    case UiActionKind::SetVoiceAlwaysOn: return "set_voice_always_on";
    case UiActionKind::SetVoiceMic: return "set_voice_mic";
    case UiActionKind::VoiceBeginBind: return "voice_begin_bind";
    case UiActionKind::VoiceMuteSeat: return "voice_mute_seat";
    case UiActionKind::SetVoiceMicGain: return "set_voice_mic_gain";
    case UiActionKind::SetVoiceEchoCancel: return "set_voice_echo_cancel";
    case UiActionKind::SetVoiceNoiseSuppress: return "set_voice_noise_suppress";
    case UiActionKind::SetVoiceAgc: return "set_voice_agc";
    case UiActionKind::VoiceToggleOpenMic: return "voice_toggle_open_mic";
    case UiActionKind::HostNotice: return "host_notice";
    case UiActionKind::SetMenuSounds: return "set_menu_sounds";
    case UiActionKind::SetMenuSoundSet: return "set_menu_sound_set";
    case UiActionKind::SetSonAn: return "set_son_an";
    case UiActionKind::ReplayExport: return "replay_export";
    case UiActionKind::ReplayExportCancel: return "replay_export_cancel";
    case UiActionKind::ReplayExportClose: return "replay_export_close";
    case UiActionKind::ServerReplayTab: return "server_replay_tab";   // [B5-2]
    case UiActionKind::ServerReplayRefresh: return "server_replay_refresh";
    case UiActionKind::ServerReplayOpen: return "server_replay_open";
    case UiActionKind::ServerReplayCancel: return "server_replay_cancel";
    case UiActionKind::ServerReplayClose: return "server_replay_close";
    case UiActionKind::ServerReplayRetry: return "server_replay_retry";
    case UiActionKind::ServerReplayKeep: return "server_replay_keep";   // [3.7 P-ANLAR]
    case UiActionKind::ReplayShare: return "replay_share";   // [3.7 P-YEREL]
    case UiActionKind::SetRoomLcap: return "set_room_lcap";   // [v3.1 LCAP]
    case UiActionKind::SetTouchMode: return "set_touch_mode";   // [MUI-2]
    case UiActionKind::SetTouchHaptic: return "set_touch_haptic";   // [MUI-2]
    case UiActionKind::PlaceBet: return "place_bet";   // [v3.1 B13]
    case UiActionKind::RejoinMatch: return "rejoin_match";     // [REJOIN-1]
    case UiActionKind::LeftOutGo: return "left_out_go";        // [3.7 X-GIRIS]
    case UiActionKind::RejoinGiveUp: return "rejoin_give_up";  // [REJOIN-1]
    case UiActionKind::SpectateRoom: return "spectate_room";   // [SEY-9]
    case UiActionKind::SpectateNow: return "spectate_now";
    case UiActionKind::SpectateNext: return "spectate_next";
    case UiActionKind::SpectateStop: return "spectate_stop";
    case UiActionKind::TakeSeat: return "take_seat";   // [BOT-1]
    case UiActionKind::EventsRefresh: return "events_refresh";   // [3.5 EVT-UI]
    case UiActionKind::EventAnswer: return "event_answer";
    case UiActionKind::EventCreate: return "event_create";
    case UiActionKind::EventCancel: return "event_cancel";
    case UiActionKind::EventCalendar: return "event_calendar";
    case UiActionKind::EventReminderClose: return "event_reminder_close";
    case UiActionKind::EventNoteClose: return "event_note_close";
    case UiActionKind::GuestNameOpen: return "guest_name_open";
    case UiActionKind::GuestNameCommit: return "guest_name_commit";
    case UiActionKind::GuestNameCancel: return "guest_name_cancel";
    case UiActionKind::SetRoomPrivate: return "set_room_private";   // [3.5 SEC-8]
    case UiActionKind::JoinCodeSubmit: return "join_code_submit";
    case UiActionKind::JoinCodeCancel: return "join_code_cancel";
    case UiActionKind::KickSeat: return "kick_seat";
    case UiActionKind::CloseRoom: return "close_room";   // [3.5 ODA-YETKI]
    case UiActionKind::TransferHost: return "transfer_host";
    case UiActionKind::SpeedStart: return "speed_start";   // [3.5 HIZ-KAPI]
    case UiActionKind::SpeedCancel: return "speed_cancel";
    case UiActionKind::SpeedClose: return "speed_close";
    case UiActionKind::SpeedAsk: return "speed_ask";
    case UiActionKind::SetRoomCush: return "set_room_cush";   // [3.6 C-PAY-ODA]
    case UiActionKind::DurumAnswer: return "durum_answer";    // [3.6 DURUM-UYGULAMA]
    case UiActionKind::DurumAppPart: return "durum_app_part";
    case UiActionKind::ReplayPrevRound: return "replay_prev_round";   // [DURUM-TEKRAR]
    case UiActionKind::LogUpload: return "log_upload";                // [3.6 H-GUNLUK-YUKLE]
    case UiActionKind::ReplayHighlight: return "replay_highlight";    // [3.6 G-ONE-CIKAN-2]
    case UiActionKind::SetRoomTurbo: return "set_room_turbo";        // [3.6 TURBO-BOMBA]
    case UiActionKind::VoiceMicTest: return "voice_mic_test";              // [3.6 MIK-TEST]
    case UiActionKind::VoiceMicTestListen: return "voice_mic_test_listen";
    case UiActionKind::SetBombTurbo: return "set_bomb_turbo";        // [3.6 TURBO-AYAR]
    case UiActionKind::StatsResult: return "stats_result";           // [3.7 W-LIDER]
    case UiActionKind::StatsRefresh: return "stats_refresh";
    case UiActionKind::StatsSort: return "stats_sort";
    case UiActionKind::StatsToggle: return "stats_toggle";
    case UiActionKind::StatsReset: return "stats_reset";
    case UiActionKind::ServersRefresh: return "servers_refresh";     // [3.7 X-MASTER]
    case UiActionKind::ServerPick: return "server_pick";
    case UiActionKind::ServerPassword: return "server_password";
    case UiActionKind::ServerPasswordOpen: return "server_password_open";
    case UiActionKind::ServerPasswordCancel: return "server_password_cancel";
    case UiActionKind::MasterAddress: return "master_address";
    case UiActionKind::SetRoomCast: return "set_room_cast";          // [3.7 P-LANCAST]
    case UiActionKind::ReplayClip: return "replay_clip";             // [3.7 P-KLIP]
    case UiActionKind::ReplayClipShare: return "replay_clip_share";
    case UiActionKind::ReplayClipResume: return "replay_clip_resume";
    case UiActionKind::SetTouchDpad: return "set_touch_dpad";        // [3.7 T-DPAD]
    case UiActionKind::ReplayAnalyse: return "replay_analyse";       // [3.7 P-ANALIZ]
    case UiActionKind::ReplayAnalyseCancel: return "replay_analyse_cancel";
    case UiActionKind::ReplayAnalyseClose: return "replay_analyse_close";
    case UiActionKind::ReplayMark: return "replay_mark";             // [3.7 P-VIDEO1]
    case UiActionKind::ReplayMarkStars: return "replay_mark_stars";
    case UiActionKind::ReplayMarkClear: return "replay_mark_clear";
    case UiActionKind::ReplayMarkVideo: return "replay_mark_video";
    case UiActionKind::ReplaySummary: return "replay_summary";       // [3.7 P-OZET]
    case UiActionKind::OwnKeyPaste: return "own_key_paste";          // [3.7 Z-ANAHTAR]
    case UiActionKind::OwnKeySave: return "own_key_save";
    case UiActionKind::OwnKeyCheck: return "own_key_check";
    case UiActionKind::OwnKeyErase: return "own_key_erase";
  }
  return "?";
}

// [3.5 VIDEO-CERCEVE] UiActionKind::ReplayExport's value from the "Videoya çevir" dialog: the flag, the filter (bits 0..3) and the
// frame (bit 4). 0 (no flag) = the 3.1 action: Filtresiz, no frame.
constexpr int kVideoExportDialog = 0x100;
constexpr int kVideoExportFramed = 0x10;
constexpr int kVideoExportCaptions = 0x20;   // [3.7 P-VIDEO1] ReplayMarkVideo: «Yazılar» on
constexpr int kVideoExportHigh = 0x40;       // [3.7 P-VIDEO2] «Kalite: Yüksek»
constexpr int kVideoExportSpiker = 0x80;     // [3.7 Z-FILM] ReplayMarkVideo, ReplaySummary: «Spiker» on
// [3.5 VIDEO-SES] + the dialog's own "Müzik" / "Efektler" (0..100, the exported video's sound only): bits 12..18 hold
// 100 - music, bits 19..25 hold 100 - effects, so 100 / 100 (the default of every opening) leaves the value exactly as in
// VIDEO-CERCEVE.
constexpr int kVideoExportMusicShift = 12;
constexpr int kVideoExportEffectsShift = 19;
inline int video_export_value(DisplayFilter f, bool framed, int music = 100, int effects = 100) {
  const int m = music < 0 ? 0 : music > 100 ? 100 : music;
  const int e = effects < 0 ? 0 : effects > 100 ? 100 : effects;
  return kVideoExportDialog | (static_cast<int>(f) & 0x0F) | (framed ? kVideoExportFramed : 0) |
         ((100 - m) << kVideoExportMusicShift) | ((100 - e) << kVideoExportEffectsShift);
}
// [3.7 P-VIDEO2] the picture and the video bit rate of every choice of that window: the job encodes with them, the window shows the file size
// they give (docs/v37/P-VIDEO2.md: how the rates were measured). `whole` = «Videoya çevir» (HEVC), else a clip / the marked moments (H.264).
// Frame «Yok» at Normal keeps the sizes it had: 1024x1536, or 512x768 for a clip with neither a filter nor captions
struct VideoPicture {
  int w = 0, h = 0, bitrate = 0;
};
constexpr VideoPicture video_picture(bool whole, DisplayFilter f, bool framed, bool captions, bool high) {
  if (framed) return high ? VideoPicture{3840, 2160, 25000000} : VideoPicture{1920, 1080, 10000000};
  if (high) return VideoPicture{1536, 2304, 25000000};
  if (whole) return VideoPicture{1024, 1536, 11324620};   // 0.12 bit per pixel at 60 fps, the writer's own rule
  if (f == DisplayFilter::Standard && !captions) return VideoPicture{512, 768, 4000000};
  return VideoPicture{1024, 1536, 10000000};
}
// [3.7 P-TELEFON] the bit rate that keeps a whole replay of that length under `max_bytes` (0 = no limit); never below 1.5 Mbit/s
constexpr VideoPicture video_fit(VideoPicture p, double seconds, uint64_t max_bytes) {
  if (max_bytes == 0 || seconds <= 0 || (double(p.bitrate) + 192000.0) * seconds / 8.0 <= double(max_bytes)) return p;
  const double b = double(max_bytes) * 8.0 / seconds - 192000.0;
  p.bitrate = b < 1500000.0 ? 1500000 : int(b);
  return p;
}
constexpr size_t video_cost_index(bool framed, bool high) { return (framed ? 0u : 1u) + (high ? 2u : 0u); }
// the file's size with the sound (clips 96 kbit/s, the whole replay 192)
constexpr double video_file_mb(const VideoPicture& p, bool whole, double seconds) {
  return (double(p.bitrate) + (whole ? 192000.0 : 96000.0)) * seconds / 8e6;
}
inline int video_export_music(int value) {
  const int d = (value >> kVideoExportMusicShift) & 0x7F;
  return d > 100 ? 0 : 100 - d;
}
inline int video_export_effects(int value) {
  const int d = (value >> kVideoExportEffectsShift) & 0x7F;
  return d > 100 ? 0 : 100 - d;
}

// [v3-upscale] "standard" | "xbrz" | "crt" | "hqx" (settings file, automation, logs)
inline const char* to_string(DisplayFilter f) {
  switch (f) {
    case DisplayFilter::Standard: return "standard";
    case DisplayFilter::Xbrz: return "xbrz";
    case DisplayFilter::Crt: return "crt";
    case DisplayFilter::Hqx: return "hqx";
  }
  return "standard";
}
inline bool display_filter_from_string(const std::string& s, DisplayFilter* out) {
  for (int i = 0; i < kDisplayFilterCount; ++i) {
    if (s == to_string(static_cast<DisplayFilter>(i))) {
      *out = static_cast<DisplayFilter>(i);
      return true;
    }
  }
  return false;
}

// ── [3.7 P-VIDEO1] the names of the «Öne çıkan anlar» moments ── in one place: the list (ui/replay/replay_highlights.cpp) and the captions of a
// video of marked moments (app/app_state.cpp) say the same words. Here because app/ may include no other ui/ header; moved from
// replay_highlights.cpp, the words unchanged.
// [3.7 P-ANLAR] "3" -> "3'lü" (the number is read out: iki, üç, dört ...)
inline const char* moment_tr_fold(int n) {
  static const char* const k[10] = {"lu", "li", "li", "l\xC3\xBC", "l\xC3\xBC", "li", "l\xC4\xB1", "li", "li", "lu"};
  return k[size_t(n < 0 ? 0 : n % 10)];
}

// app/replay/highlights.h Kind; `count` = UiHighlight::counts of that kind (0 = not known)
inline std::string moment_kind_text(Lang lang, uint8_t k, int count) {
  const bool tr = lang == Lang::Tr;
  switch (k) {
    case 0: return tr ? "Çift ölüm" : "Double death";
    case 1: return tr ? "Çoklu öldürme" : "Multi-kill";
    case 2: return tr ? "Öldürme serisi" : "Kill streak";
    case 3: return tr ? "Tekmeyle öldürme" : "Kick kill";
    case 4: return tr ? "Fırlatmayla öldürme" : "Throw kill";
    case 5: return tr ? "Çalıp çıkış" : "Steal and exit";
    case 6: return tr ? "Son anda çalıp çıkış" : "Last-second steal and exit";
    case 7: return tr ? "Üçlü ölüm" : "Triple death";
    case 8: return tr ? "Anahtar kapışması" : "Key scramble";
    case 9: {
      std::string s = tr ? "Tekme düellosu" : "Kick duel";
      if (count >= 2) {
        char b[32];
        if (tr) std::snprintf(b, sizeof b, " (%d'%s)", count, moment_tr_fold(count));
        else std::snprintf(b, sizeof b, " (%d kicks)", count);
        s += b;
      }
      return s;
    }
    case 10: return tr ? "Karşılıklı öldürme" : "Mutual kill";
    case 11: return tr ? "Beraberinde götürme" : "Took one along";
    case 12: return tr ? "Hırsızı vurma" : "Thief killed";
    case 13: return tr ? "Karışık kombo" : "Mixed combo";
    case 14: return tr ? "Son kalan" : "Last one standing";
    case 16: return tr ? "Bahtsız" : "Unlucky";
    case 15: return tr ? "Beleşçi" : "Freeloader";   // [3.7 P-VIDEO2]
  }
  return "?";
}

// a row's label: its kinds in time order ("Çoklu öldürme + Tekmeyle öldürme")
inline std::string moment_label(Lang lang, const UiHighlight& h) {
  std::string s;
  for (size_t i = 0; i < h.kinds.size(); ++i)
    s += (s.empty() ? "" : " + ") + moment_kind_text(lang, h.kinds[i], i < h.counts.size() ? int(h.counts[i]) : 0);
  if (s.empty()) s = lang == Lang::Tr ? "Konuşma" : "Talk";
  return s;
}

}  // namespace blt2
