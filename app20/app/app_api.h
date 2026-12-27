// app20/app/app_api.h -- SEAM HEADER 2 of 2 (owner: track A for the shape, track C implements it).
//
// The services interface of app/ (U3_PLAN 2 and 3): everything the Rust launcher did that is not
// painting, ported to C++ once and shared by macOS, Windows, Switch and later PS4. app/ has NO UI and
// NO emulator: it includes ui/ui_input.h (the seam types) and session/session_api.h (plain config /
// event types), nothing else from those layers, and it never includes SDL, ImGui or libnx.
//
// Conventions
//  * Names and behaviour are ported one-to-one from launcher/src/{net,storage,controls,protocol,ui,main}.rs;
//    the 35 Rust unit tests are the specification of tests/app_tests (docs/U3_PLAN.md 5, box U3-1 C).
//  * I/O lives behind small virtual interfaces (LobbyClient, LobbyService, LanDiscovery, RelayChild,
//    PlatformServices) so tests can mock them; pure logic is free functions (storage `decide`, address
//    forms, `classify_io`, ...). `make_*` factories are declared here and DEFINED by track C in app/*.cpp.
//  * Every threshold, timeout and string the Rust code has is kept (3 s lobby timeouts, 2.5 s poll,
//    8 s server keep, 10 s LAN empty state, 60 s relay idle exit ...). Do not "improve" them in the port.
//
// THREADING
//  * Main thread = window, events, UI, present AND emulation (as wp2 today). AppMachine's methods are
//    main-thread only, except post_command() (thread-safe queue: debug-port server thread, BLT2_AUTO_CMD
//    file poller).
//  * Worker threads (blocking sockets, as net.rs): lobby session poll, LAN discovery prober, internet
//    poller, relay-child watcher, connection test. Workers never touch UI-visible state and never call
//    ui/ or session/. Each service keeps its state under its own mutex and publishes it as an immutable
//    value ("mutex-swapped snapshot"): the main thread copies it once per frame inside
//    AppMachine::snapshot(). Results of async jobs come back through LobbyService::poll_events(),
//    drained in AppMachine::tick().
//  * A job tag ("host", "join", "list", "start", "ready", "chat", "inet_test") may be in flight once;
//    Busy flags in UiLan/UiInternet/UiParty come from that set (Ctl::is_busy).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/master/master_wire.h"   // [3.7 X-MASTER] Settings.master_cache
#include "app/cast/cast_link_api.h"   // [3.7 P-LANCAST]
#include "app/replay/direction.h"
#include "app/replay/sim_older.h"     // [3.7 P-ANALIZ]
#include "app/replay/spiker.h"        // [3.7 Z-FILM]
#include "app/speedtest.h"
#include "app/video_shelf.h"          // [3.7 P-GALERI]
#include "app/own_key.h"              // [3.7 Z-ANAHTAR]
#include "session/session_api.h"
#include "ui/ui_input.h"

namespace blt2::app {

// ═══════════════════════════════════════ 0. constants and platform ═══════════════════════════════

enum class Os : uint8_t { Windows, MacOs, Linux, Switch, Ps4, Android, IOS };   // [AND-OS] Android: phones and tablets (arm64 JIT, fastmem forced off)
                                                                                 // [IOS-OS] IOS: iPhone / iPad (arm64 interpreter only: no JIT)
// [IOS-OS] phones and tablets (touch, no folder to open, no video export, the system's file picker, the app's own folder)
inline constexpr bool is_mobile_os(Os o) { return o == Os::Android || o == Os::IOS; }

// Release channel (CMake -DBLT2_CHANNEL=test|live, default test; PLAN 8.1 rulings 14 and 29).
//   test: the TEST app of the 2.0 line: its own name, bundle id, data folder and lobby port (26790), so it sits next to
//         the live app and never touches its saves or its server (PLAN 8.1 ruling 14).
//   live: Canlı 2.0, the app the players install over Canlı 1.0: the 1.0 app's name ("Bomberman Land Touch! 2"), the same
//         per-user data folder ("Bomberman Land Touch 2", so saves, settings and the saved server address carry over, F10)
//         and the live lobby port 26700.
// The channel only chooses these names, the port and the TEST badges; it is a compile definition, so no hashed source file
// differs between the channels and both present the same network identity.
// [v3 polish 1] The public v3 channel (CMake BLT2_V3_SETUP=ON) carries the public name "Octoblast" (PLAN 8.1 ruling 61 (2))
// everywhere the app names itself (window, Hakkında, the hints that name the app, the macOS bundle, the Windows exe's
// version resource, the Switch NACP); the game's own name appears only where the player picks the ROM (Kurulum). It has
// its own per-user folder on every channel (finding F9: a 2.x app writing the settings file would drop the Kurulum's
// paths, so the two never share one). The 2.x friend package (BLT2_V3_SETUP=OFF) keeps every name below unchanged.
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
constexpr bool kPublicBrand = true;
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
constexpr bool kLiveChannel = true;
constexpr const char* kAppDirName = "Octoblast";             // per-user folder name (never a 2.x app's)
constexpr const char* kAppTitle = "Octoblast";               // window title, About
constexpr int kDefaultLobbyPort = 26700;
#else
constexpr bool kLiveChannel = false;
constexpr const char* kAppDirName = "Octoblast TEST";
constexpr const char* kAppTitle = "Octoblast TEST";
constexpr int kDefaultLobbyPort = 26790;
#endif
#elif defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
constexpr bool kPublicBrand = false;
constexpr bool kLiveChannel = true;
constexpr const char* kAppDirName = "Bomberman Land Touch 2";        // per-user folder name (= the 1.0 app's)
constexpr const char* kAppTitle = "Bomberman Land Touch! 2";         // window title, About
constexpr int kDefaultLobbyPort = 26700;      // lobby TCP + relay UDP + discovery of the live line
#else
constexpr bool kPublicBrand = false;
constexpr bool kLiveChannel = false;
constexpr const char* kAppDirName = "Bomberman Land Touch 2 TEST";   // per-user folder name; test: != the live name
constexpr const char* kAppTitle = "Bomberman Land Touch! 2 TEST";
constexpr int kDefaultLobbyPort = 26790;      // lobby TCP + relay UDP + discovery of the TEST build
#endif
constexpr int kLiveLobbyPort = 26700;         // the live line's port (test channel: kDefaultLobbyPort != kLiveLobbyPort)
constexpr int kBaseGameUdpPort = 26710;
constexpr int kNetProto = 2;                  // blt2-net NET_PROTO; rooms with another value show "Farklı sürüm"
constexpr const char* kDiscoveryMagicV2 = "BLT2_DISCOVER_V2";
constexpr int kRequestTimeoutMs = 3000;       // connect / write / read of one lobby request
constexpr double kRoomEmptyStateAfterS = 10;  // LAN "Henüz oda bulunamadı"
constexpr int kInternetPollMs = 2500;

using EnvFn = std::function<std::optional<std::string>(const std::string& name)>;   // getenv, mockable

// What the host/platform layer provides to app/ (implemented in host/, mocked in tests).
class PlatformServices {
 public:
  virtual ~PlatformServices() = default;
  virtual Os os() const = 0;
  virtual double now_s() const = 0;                          // monotonic seconds
  virtual std::string local_ip() const = 0;                  // detect_local_ip ("" if none)
  virtual void open_folder(const std::string& path) = 0;     // desktop; no-op elsewhere
  virtual void open_fix(FixKind fix) = 0;                    // Local Network settings / firewall.cpl
  virtual void set_clipboard(const std::string& text) = 0;
  virtual std::string display_path(const std::string& path) const = 0;   // "~/..." shortening, not on Windows
  // [3.5 EVT-2] Hand a file of the app's own folder to the system's own app for its type (Android: an intent over a content
  // provider; iOS: the share sheet). `mime` is "text/calendar" for the event calendar. true = the system took it (the answer of
  // the hand-off call, not of the app that opens it); false (the default: no such hand-off on this platform) = nothing happened.
  virtual bool share_file(const std::string& path, const std::string& mime) { (void)path; (void)mime; return false; }
};

// ═══════════════════════════════════ 1. storage (F10) and settings ═══════════════════════════════
// storage.rs. Rules (the user's own install never changes): translocated -> user folder; saves in a
// writable app -> the app; otherwise the user folder. An app without saves (the shared build, a friend's
// copy) never gets anything written into it (finding F10). Writability is tested by creating and deleting
// a probe file, never by the path alone. Saves are never moved or copied between the two places.
// [v3 polish round 1, PKG-10] That rule is the 2.x one (BundleRule::KeepSaves). A v3 build (BLT2_V3_SETUP, kBundleRule =
// BundleRule::Never) never keeps anything in its own folder (the Windows exe folder, the .app, a rom/ ancestor): replacing
// that folder on an update would delete the player's saves. Saves found there are copied ONCE into the user folder when it
// holds none (Reason::BundleSavesCopied; the originals are never deleted or changed, nothing in the user folder is
// overwritten, all or nothing); the app folder is not even probed. A failed copy (BundleSavesNotCopied) leaves the saves
// path empty, so no new save ends the retries at the next starts; so does [R1-CR-1, R1-CR-2] a start that needs the
// import but finds the user folder unwritable, or the app's saves folder unlistable. [RV-PL1-1, RV2-1..3, R1-CR-3] An
// import that did not end with every file in place (a crash, a refused rename, a failed copy) leaves
// saves/.blt2-import-unfinished, and maybe complete "*.blt2-import" files (each written as "*.blt2-import-part" and
// renamed once on the disk): the next start finishes it (BundleSavesCopied again; only what is missing, never over a
// file), even when the app folder has been replaced meanwhile. One import at a time per user folder (an OS lock on
// saves/.blt2-import-lock). With no usable user folder a v3 build still does not write into the app: the known user
// folder is used anyway (no save path while an import is due), or, with none at all, nothing is kept (empty paths).
//   macOS    ~/Library/Application Support/<kAppDirName>/        ("Bomberman Land Touch 2", TEST channel: "... TEST";
//                                                                  v3: "Octoblast", "Octoblast TEST")
//   Windows  %APPDATA%\<kAppDirName>\      (no APPDATA: no user folder, never HOME)
//   Linux    $XDG_DATA_HOME or ~/.local/share/<kAppDirName>/
//   Switch   sdmc:/switch/blt2/        PS4  /data/blt2/   (the Switch host sets BLT2_CONFIG_DIR: sdmc:/switch/blt2_20, v3:
//            sdmc:/switch/octoblast, host/switch/main_switch.cpp)
// BLT2_CONFIG_DIR (tests: a second app on one machine) overrides everything: DataDirs::config_dir.

enum class Location : uint8_t { Bundle, UserData, ConfigDir };
enum class Reason : uint8_t {
  BundleHasSaves, BundleHasNoSaves, Translocated, UserDataHasSaves, NotWritable, NoUserFolder, Override,
  BundleSavesCopied, BundleSavesNotCopied,   // [PKG-10] v3 only
};
const char* reason_code(Reason r);   // "bundle_has_saves" "bundle_has_no_saves" "translocated" "user_data_has_saves"
                                     // "bundle_not_writable" "no_user_folder" "BLT2_CONFIG_DIR"
                                     // [PKG-10] "bundle_saves_copied" "bundle_saves_not_copied"

// [PKG-10] The storage rule of the build: KeepSaves = the 2.x rule F10 (saves in a writable app folder stay there),
// Never = v3 (never the app's own folder). Callers pass it explicitly; the unit tests run both rules in either build.
enum class BundleRule : uint8_t { KeepSaves, Never };
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
inline constexpr BundleRule kBundleRule = BundleRule::Never;
#else
inline constexpr BundleRule kBundleRule = BundleRule::KeepSaves;
#endif

struct Facts {
  bool translocated = false;
  bool bundle_has_saves = false;
  bool bundle_writable = false;
  bool user_has_saves = false;
  bool import_unfinished = false;   // [RV-PL1-1] v3 only: import_unfinished(user folder)
};
// Pure. KeepSaves: the decision table of storage.rs, unchanged. Never: Location::UserData always, with
// BundleSavesCopied when the app folder holds saves and the user folder none, or when an earlier import was cut off
// (resolve_data_dirs then copies them / finishes it).
std::pair<Location, Reason> decide(const Facts& f, BundleRule rule);

struct DataDirs {
  Location location = Location::UserData;
  Reason reason = Reason::BundleHasNoSaves;
  std::string root;       // holds saves/, the settings file, logs/ (the runner's working dir outside the app)
                          // [PKG-10] "" only for a v3 build with no user folder at all: nothing is kept
  std::string saves;      // [PKG-10] "" also after a failed v3 copy (no save file until it works)
  std::string settings;   // <root>/launcher_settings.json (file name and keys kept: old files parse)
  std::string logs;       // "" = the caller's default log folder (app case)
  std::string note;       // [PKG-10] what a v3 build did about saves in its own folder (for the log); "" otherwise
  static DataDirs config_dir(const std::string& dir);
};

std::optional<std::string> user_data_dir_for(Os os, const EnvFn& env);   // pure, unit-tested on any host
bool is_translocated(const std::string& path);    // ".../AppTranslocation/<id>/d/..."
// at least one *.sav (case-insensitive), regular file. [R1-CR-2] `cannot_list` (optional) is set when `dir` is there (or
// its state cannot be read) but cannot be listed, or [R2-CR-2] holds a *.sav whose state cannot be read: the answer
// false is then not known. A missing `dir`, or a file: no saves
bool has_saves(const std::string& dir, bool* cannot_list = nullptr);
bool probe_writable(const std::string& dir);      // never creates `dir` itself
// [PKG-10, RV-PL1-1] the marker in <user>/saves that ba5c8d6 and earlier builds wrote when every temporary copy was
// complete. [R1-CR-3] Not written any more (each "*.blt2-import" is complete by itself); one left there still counts as
// an unfinished import, which removes it when every file is in place
inline constexpr const char* kImportPendingName = ".blt2-import-pending";
// [RV2-3] in <user>/saves: an import began and has not ended with every file in place. Written first, removed last
inline constexpr const char* kImportUnfinishedName = ".blt2-import-unfinished";
// [RV2-1] in <user>/saves: the file the import holds an OS lock on (flock / LockFileEx) while it runs. It stays there
inline constexpr const char* kImportLockName = ".blt2-import-lock";
// the user folder `user_dir` holds one of the two markers or a "*.blt2-import" file (in saves/ at any depth, or the
// settings files' next to it): an import there is unfinished. [R2-CR-2] So is a marker whose state cannot be read
bool import_unfinished(const std::string& user_dir);
DataDirs resolve_data_dirs(const std::string& base, const std::optional<std::string>& user_dir, BundleRule rule);

// ---- controls model (controls.rs, model part) ----
inline constexpr const char* kPadTargets[8] = {"A", "B", "X", "Y", "L", "R", "START", "SELECT"};
inline constexpr const char* kSdlButtons[15] = {"a", "b", "x", "y", "back", "guide", "start", "leftstick", "rightstick",
                                                "leftshoulder", "rightshoulder", "dpup", "dpdown", "dpleft", "dpright"};
// The SDL joystick hints the pad subsystem sets before SDL_Init; EQUAL to the runner's party list
// (wp2/src/party.cpp kPadSdlHints) -- one SDL instance now, but the list stays the contract.
inline constexpr const char* kPadSdlHints[4][2] = {{"SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1"},
                                                   {"SDL_JOYSTICK_MFI", "0"},
                                                   {"SDL_JOYSTICK_IOKIT", "1"},
                                                   {"SDL_JOYSTICK_HIDAPI", "1"}};

struct PadBindings {   // DS button -> SDL button name; default positional (A = "b", B = "a", X = "y", Y = "x")
  std::string a = "b", b = "a", x = "y", y = "x", l = "leftshoulder", r = "rightshoulder", start = "start", select = "back";
  std::string movement = "both";   // "dpad" | "lstick" | "both"
  const std::string& get(const std::string& ds) const;
  void set(const std::string& ds, const std::string& sdl);
};
struct PlayerPads { std::vector<PadBindings> pads = std::vector<PadBindings>(8); };   // P1..P8

struct KeyBindings {   // P1's keyboard (SDL scancode names); NDS_KEYMAP is its env string
  std::string up = "Up", down = "Down", left = "Left", right = "Right", a = "Z", b = "X", x = "S", y = "A", l = "Q", r = "W",
              start = "Return", select = "Backspace";
  std::string to_env_string() const;   // "UP=Up,DOWN=Down,...,SELECT=Backspace"
};

// [v3-r-app] PLAN 8.1 ruling 82: the voice push-to-talk pad button by default (Settings::voice_ptt_pad), and the one every
// build before it used and stored. settings_to_json writes the default in force as "voice_ptt_pad_default" next to
// "voice_ptt_pad"; a file without that key was written under kVoicePttPadDefaultBefore82 (every v3 build wrote the pad key
// explicitly, the default included), so its stored "righttrigger" reads as the new default.
// [3.6 D-SAHIP-CEVAP DAR-2] the defaults of Settings::sonan_hide_key / sonan_hide_pad (app/sonan_keys.h says why these are free)
inline constexpr const char* kSonanHideKeyDefault = "H";
inline constexpr const char* kSonanHidePadDefault = "rightstick";
inline constexpr const char* kVoicePttPadDefault = "lefttrigger";
inline constexpr const char* kVoicePttPadDefaultBefore82 = "righttrigger";

// [v3.1 LCAP + B10, additive] PLAN 8.1 rulings 92, 93, 101 (net/blt2-net src/lcap.rs, proto/lobby.rs MatchLcap /
// RoomLcap): the room creator's key-delay ceiling (DS frames L = 2..9 = 33..150 ms, default 5 = 83 ms) and what the
// server recommends for it.
constexpr int kLcapMin = 2;       // the stepper: 33 ms (ruling 111)
constexpr int kLcapMax = 9;       // 150 ms
constexpr int kLcapDefault = 5;   // 83 ms (ruling 92): a room without a pick, and an older server's fixed ceiling
// The ms the stepper shows for L (one DS frame taken as 16.7 ms: 33, 50, 67, 83, 100, 117, 133, 150; lcap::shown_ms).
inline int lcap_ms(int l) { return (l * 50 + 1) / 3; }
// The server's summary of the room's last match (MatchLcap). `cause`: "none" (smooth), "ceiling" (a higher ceiling makes
// it smooth), "link" (one or two players' spiky links, `slots` / `names`: never a higher ceiling), "player" (a player
// held the room up without a long round trip: a slow device), "network" (everyone's round trip is too long even for
// 150 ms), "hiccup" (outages the room shared: no ceiling helps). `rec_l`: the recommended ceiling (2..9). `late_fill`: B15
// was on (sized on the normal round trips).
struct MatchLcap {
  int secs = 0, slow_pct = 0, l_used = 0, l_max = 0, wanted_l = 0;
  std::string cause;
  std::vector<int> slots;
  std::vector<std::string> names;
  int rec_l = kLcapDefault;
  bool late_fill = false;
  bool operator==(const MatchLcap& o) const {
    return secs == o.secs && slow_pct == o.slow_pct && l_used == o.l_used && l_max == o.l_max && wanted_l == o.wanted_l &&
           cause == o.cause && slots == o.slots && names == o.names && rec_l == o.rec_l && late_fill == o.late_fill;
  }
  bool operator!=(const MatchLcap& o) const { return !(*this == o); }
};
// RoomDetail::lcap: present only for a room created with a ceiling on a server that has the feature (3.1+).
struct RoomLcap {
  int l_max = kLcapDefault;        // the ceiling in force (the pick, at most `bound`)
  int bound = kLcapDefault;        // the server's own ceiling (its --l-max)
  std::optional<int> live_l;       // the live recommendation (uncapped; above 9 no ceiling covers it)
  std::optional<int> live_slot;    // the member whose round trip sets it
  std::optional<MatchLcap> last;   // the last match's summary
  std::optional<int> cush;         // [3.6 C-PAY-ODA] the room's "Yetişme payı" (0 | 1 | 2 | 4); absent = "Oyuncu" (each its own)
  std::optional<int> turbo;        // [3.6 TURBO-BOMBA] the room's turbo bomb key: on = DS frames pressed (= released), 1..4; absent = off
  bool operator==(const RoomLcap& o) const {
    return l_max == o.l_max && bound == o.bound && live_l == o.live_l && live_slot == o.live_slot && last == o.last && cush == o.cush &&
           turbo == o.turbo;
  }
  bool operator!=(const RoomLcap& o) const { return !(*this == o); }
};

// [3.5 KUCUK-3] Gelişmiş > "Yetişme payı": the four choices 0, 1, 2 (default), 4; any other stored or requested value reads as 2
constexpr int late_cushion_max_choice(int v) { return (v == 0 || v == 1 || v == 4) ? v : 2; }
// [3.6 C-PAY-ODA, owner 7 Dec 2026] the room's "Yetişme payı": kRoomCushPlayer ("Oyuncu", the default: every member uses its own
// Gelişmiş value) or one of 0, 1, 2, 4 (every member uses that number; its own setting is kept, not overwritten). Any other value
// reads as "Oyuncu". On the wire (CreateRoom / SetRoomOptions `cush`) "Oyuncu" is kCushPlayerWire; in RoomLcap it is an absent cush.
constexpr int kRoomCushPlayer = -1;
constexpr int kCushPlayerWire = 255;   // net/blt2-net proto/lobby.rs CUSH_PLAYER
constexpr int room_cush_choice(int v) { return (v == 0 || v == 1 || v == 2 || v == 4) ? v : kRoomCushPlayer; }
// the cushion maximum in force on this device: the room's number when it set one, else the personal setting
constexpr int cushion_in_force(int personal, int room) {
  return room_cush_choice(room) != kRoomCushPlayer ? room_cush_choice(room) : late_cushion_max_choice(personal);
}

// [3.6 TURBO-BOMBA, 3 Dec 2026: a turbo for the bomb key, switched by a lobby setting; 3.6
// TURBO-AYAR, ruling 292: no separate turbo key; on or off in the settings, active where the room allows it] the turbo
// bomb: while the player holds the bomb key itself (the DS A button, from the same input the game gets) this device repeats it, kTurboHalf
// frames up and as many down (session/session_api.h bomb_turbo_pressed; docs/v36/TURBO-AYAR.md). Input only: what reaches the game and the
// network is ordinary key data, so lockstep and the digests are untouched and the game is not patched. It acts only where the player's
// setting (Settings::bomb_turbo, Ayarlar "Turbo bomba") is on AND the room allows it (RoomLcap::turbo, set by its creator, "Turbo bomba:
// Kapalı / Açık"); single player: the setting alone; a local Party never. On the wire 0 = off, 1..kTurboHalfMax = on.
constexpr int kTurboHalfMax = 4;       // net/blt2-net proto/lobby.rs TURBO_HALF_MAX
constexpr int kTurboHalfDefault = 2;   // "Açık": 2 frames down, 2 up = 15 presses a second (docs/v36/TURBO-BOMBA.md says why)
constexpr int turbo_choice(int v) { return (v >= 1 && v <= kTurboHalfMax) ? v : 0; }   // 0 = off; anything outside 0..4 reads as off

// launcher_settings.json. Keys and defaults kept from LauncherConfig (serde `#[serde(default)]`: a missing
// key takes its default, unknown keys are ignored) plus three additive keys for U3.
struct Settings {
  std::string player_name = "Bomber1";
  std::string lobby_server_addr;            // "127.0.0.1:26790"
  std::string new_room_name;
  std::string host_address;                 // "127.0.0.1:26710"
  int join_slot = 1;
  int local_test_count = 2;
  int timeout_ms = 35;
  std::string screen_layout = "stacked";    // ignored in U3 (one window) but kept so old files round-trip
  std::string fullscreen = "off";           // "off" | "borderless" | "exclusive"
  int internal_resolution = 1;
  int texture_upscale = 1;
  int antialiasing = 0;
  bool frame_interpolation = false;
  bool auto_enter_battle_lobby = true;
  KeyBindings keybindings;
  std::string net_mac;                      // generated once, "00:09:BF:xx:xx:xx"
  std::string net_backend = "wm";
  std::string language = "tr";              // "tr" | "en"
  int lobby_port = 0;                       // 0 = default
  std::string last_ip;
  std::string internet_server;              // typed by the player, saved with Kaydet. NO address in the source (ported test).
  PlayerPads pads;                          // key "pads": {"pads":[{...}x8]}
  // --- U3 additive keys (absent in old files -> these defaults) ---
  bool show_name_tags = false;              // key "show_name_tags" (user decision 20 Oct: off by default; Tab menu / Ayarlar switch it on)
  bool show_fps = false;                    // key "show_fps"
  bool sound = true;                        // key "sound"
  // --- [task E, additive] v2.1 ---
  int volume = 100;                         // key "volume": game volume 0..100 (V21-SES); a missing key = 100, out of range clamped
  // [3.5 SES-AYRI-1, additive] Ayarlar > Ses "Müzik" / "Efektler": the game's music and its sound effects 0..100, applied in
  // the core's mixer on this device only (wp2/patches/0006; never in a set, a savestate or a recording). Keys "music_volume" /
  // "effects_volume", written only when not 100 (a default file stays byte-identical); a missing key = 100, clamped, lenient.
  int music_volume = 100;
  int effects_volume = 100;
  // [3.5 KUCUK-2, ruling 243] Gelişmiş > "Yetişme payı": the highest level of the catch-up's adaptive cushion on this device
  // (session/net_late.h): 2 = today's (default), 4 = two more levels, [KUCUK-3] 1 = at most +1, 0 = no cushion. Pacing only (never in a
  // set, a record or what another station sees). Key "late_cushion_max", written only when not 2 (a default file stays byte-identical);
  // a missing key or a value outside {0, 1, 2, 4} = 2 (late_cushion_max_choice).
  int late_cushion_max = 2;
  // --- [B1, additive] menu sounds ---
  bool menu_sounds = true;                  // key "menu_sounds" (written only when false): Ayarlar "Menü sesleri"
  int menu_sound_set = 1;                   // key "menu_sound_set" (written only when not 1): the TEST channel's candidate set 1..3
  bool son_an = true;                       // [3.5 SONAN-35] key "son_an" (written only when false): Ayarlar "Son An" (the round-end clips)
  // --- [MUI-2, additive] the mobile touch controller (Kontroller > "Dokunmatik tuşlar"); both keys are written only when not the default ---
  int touch_mode = 0;                       // key "touch_mode" (written only when not 0): 0 Otomatik, 1 Hep açık, 2 Kapalı
  bool touch_haptic = true;                 // key "touch_haptic" (written only when false): "Dokununca titreşsin"
  int touch_dpad = 0;                       // [3.7 T-DPAD, additive] key "touch_dpad" (written only when not 0): "Yön tuşu" 0 Sabit, 1 Serbest
  // --- [v22-replay, additive] match replays (docs/V22_REPLAY_WIRE.md) ---
  bool replay_record = true;                // key "replay_record": Ayarlar "Oyunları kaydet" (room and party matches)
  int replay_keep = 5;                      // key "replay_keep": LEGACY (3.0 UI 3 | 5 | 10); read and written for old/new file
                                            // compatibility but no longer used: retention is replay_keep_matches/replay_cap_mb
  // [v31 replaykeep] retention of the automatic replays (replay/replay_store.h Retention). 0 = the platform default
  // (desktop 50 matches / 2000 MB, Switch 20 matches / 512 MB). Written only when set, so a default file is unchanged.
  int replay_keep_matches = 0;              // key "replay_keep_matches": 1..1000; anything else reads as 0
  int replay_cap_mb = 0;                    // key "replay_cap_mb": 50..100000 (decimal MB); anything else reads as 0
  // --- [v3-pub, additive] the Kurulum's files (written only when set, so a 2.x file stays byte-identical) ---
  std::string rom_path;                     // key "rom_path": the player's own ROM (the European image)
  std::string rom_stamp;                    // key "rom_stamp": "<size>:<mtime>" of the ROM when its SHA-1 was checked
  // --- [v3-upscale, additive] Ayarlar > Ekran "Görüntü filtresi" (ui_input.h DisplayFilter names) ---
  std::string display_filter = "standard";        // key "display_filter": the desktop's, the Switch's handheld mode
  std::string display_filter_docked = "standard"; // key "display_filter_docked": the Switch's docked mode (desktop: unused)
  // [3.5 VIDEO-CERCEVE] the "Videoya çevir" dialog's last choice (both written only when not the default: a default file stays
  // byte-identical): the picture's filter ("standard" = Filtresiz, "xbrz", "crt", "hqx") and the frame (A1 or none)
  std::string video_filter = "xbrz";        // key "video_filter"
  bool video_framed = true;                 // key "video_framed" (written only when false)
  bool video_captions = true;               // [3.7 P-VIDEO1] key "video_captions" (written only when false)
  bool video_spiker = true;                 // [3.7 Z-FILM] key "video_spiker" (written only when false): «Spiker» (ruling 457: on at first)
  bool video_high = false;                  // [3.7 P-VIDEO2] key "video_high" (written only when true)
  // [3.7 P-TELEFON] key "video_cost" (phones; written once something was measured): ms this device needed per second of video, by
  // picture (video_cost_index: framed / bare, Normal / Yüksek); 0 = not measured yet
  std::array<int, 4> video_cost{};
  // [3.7 P-GALERI2] key "videos_waiting" (iPhone / iPad; written only when not empty): the videos the app itself made that have no place yet,
  // "<file name>:<bytes>" (0 = still being made). What an ended app left goes into Photos at the next start; no other file of the folder does
  std::vector<std::string> videos_waiting;
  // [3.7 P-CILA4] key "videos_told": the names of those the player was told about ("in the Files app", because Photos failed): not said again
  std::vector<std::string> videos_told;
  // --- [v3-voice, additive] voice chat (docs/V3_VOICE.md; PLAN 8.1 rulings 54 and 60) ---
  bool voice_enabled = true;                // key "voice_enabled": listen + push-to-talk in rooms; off = no voice traffic at all
  int voice_volume = 100;                   // key "voice_volume": others' voices 0..200 ([v3-voice2] above 100 %, ruling 76)
  bool voice_always_on = false;             // key "voice_always_on": talk on voice activity instead of push-to-talk
                                            // ([v3-voice2] RV-E3: Ayarlar' choice; the toggle never writes it)
  std::string voice_mic;                    // key "voice_mic": capture device name, "" = system default
  std::string voice_ptt_key = "V";          // key "voice_ptt_key": SDL scancode name (no DS key and no host key uses V)
  // key "voice_ptt_pad": the triggers are free in the default pad map. [v3-r-app] PLAN 8.1 ruling 82: the left trigger
  // (LT / L2; the Switch's ZL) since 3.0 (kVoicePttPadDefault); a file that holds the default it was written under follows
  // the new one (settings_from_json, "voice_ptt_pad_default"), a stored other button is the player's choice and stays
  std::string voice_ptt_pad = kVoicePttPadDefault;
  // --- [v3-voice2, additive] PLAN 8.1 rulings 72, 75, 76 (docs/V3_VOICE2.md) ---
  int voice_mic_gain = 100;                 // key "voice_mic_gain": this device's microphone level 0..200 (what the room hears)
  bool voice_echo_cancel = true;            // key "voice_echo_cancel": the echo canceller (+ residual echo suppression)
  bool voice_noise_suppress = true;         // key "voice_noise_suppress"
  bool voice_agc = true;                    // key "voice_agc": automatic gain (a quiet microphone is raised)
  std::string voice_toggle_key = "M";       // key "voice_toggle_key": "Hep açık" on / off (no DS key, host key or chat uses M)
  // --- [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's hide / show shortcut (app/sonan_keys.h): a keyboard key and a pad button, device-wide.
  // Written only when not the default (a default file stays byte-identical). The default key H is in no DS key map, no host key, not the
  // push-to-talk key (V), the toggle key (M) or the "Patlatma skorları" key (K); the default button, the right stick click (R3), is in no default pad
  // map, not the stylus key (the Switch's ZR) and not the "Patlatma skorları" button (L3).
  std::string sonan_hide_key = kSonanHideKeyDefault;   // key "sonan_hide_key": SDL scancode name
  std::string sonan_hide_pad = kSonanHidePadDefault;   // key "sonan_hide_pad": SDL game-controller button name
  // --- [3.6 TURBO-AYAR, ruling 292] Ayarlar "Turbo bomba": holding the bomb key repeats it where the room allows the turbo (single player:
  // always). Key "bomb_turbo", written only when on (a default file stays byte-identical). The TURBO-BOMBA builds' "turbo_key" /
  // "turbo_pad" keys are ignored when read (no separate turbo key any more).
  bool bomb_turbo = false;
  // --- [v3.1 LCAP + B10, additive] (written only when set, so a 3.0 file stays byte-identical) ---
  int room_lcap = 0;                        // key "room_lcap": the "Oda kur" stepper's ceiling (L 2..9); 0 = the default (83 ms)
  std::optional<MatchLcap> lcap_last;       // key "lcap_last": the summary of the last match of a room this device hosted
  // [3.6 C-PAY-ODA / B-ONAY-278] the "Oda kur" panel's pick of the room's "Yetişme payı" (0 | 1 | 2 | 4); -1 = "Oyuncu". Memory only:
  // never saved or loaded (an old file's key "room_cush" is ignored), reset to "Oyuncu" when the panel opens and when a room is created
  int room_cush = kRoomCushPlayer;
  // [3.6 TURBO-BOMBA] the "Oda kur" panel's pick of the room's turbo bomb key (0 = Kapalı, kTurboHalfDefault = Açık). Memory only like
  // room_cush (ruling 278): never saved, reset to Kapalı when the panel opens and when a room is created
  int room_turbo = 0;
  // --- [3.5 YEREL-AD, additive] the names of this device's local guests, per seat: index 0 = P2 ... index 6 = P8 (as typed, <= 10
  // characters like player_name; "" = "Oyuncu N"). Key "guest_names", written only when one is set: a default file stays byte-identical. ---
  std::vector<std::string> guest_names;
  // --- [3.5 EVT-UI, additive] the event calendar's two device secrets (docs/v35/EVT-SRV.md §3); written only when set, so a 3.1 file
  // stays byte-identical. Never logged, never in an event, a screenshot or a request other than the one that needs it. ---
  std::string evt_key;                      // key "evt_key": this installation's answer key (32 hex)
  std::string evt_off_server;               // key "evt_off_server": [3.7 X-ODA H-129] the server address last seen without a calendar
  // --- [3.7 W-LIDER, additive] the leaderboard (rulings 328, 331): this installation's statistics key (key "stats_key", 32 hex, random on
  // first need; never logged, sent only to the internet server) and "İstatistiklere gir" (key "stats_on", default off). Each written only
  // when set, so an older file stays byte-identical. Deleting the app's data makes the device a new player. ---
  std::string stats_key;
  bool stats_on = false;
  // --- [3.7 X-MASTER, additive] the server list (docs/v37/X-MASTER.md). Each written only when set, so an older file stays byte-identical.
  // "master_server": the list's address the player typed ("" = the internet server's host on kDefaultLobbyPort + 1; no address ships).
  // "server_pw": [{"addr","key"}] (<= 32) the password keys the player chose to remember, per server address (64 hex: SHA-256 of the
  // password with the protocol's label, app/master/master_wire.h derive_key; the password itself is never stored, logged or sent).
  // "master_cache" / "master_cache_from": the last list read (<= 50 entries) and the master it came from, shown when the master is away. ---
  std::string master_server;
  std::vector<std::pair<std::string, std::string>> server_pw;
  std::vector<master::Entry> master_cache;
  std::string master_cache_from;
  std::vector<std::pair<std::string, std::string>> evt_tokens;   // key "evt_tokens": [{"id","token"}] of the events this device created (<= 16)
  // --- [3.5 HIZ-KAPI, additive] the device speed test (app/speedtest.h): the last finished verdict (key "speed_result", written only
  // once a test finished, so a 3.1 file stays byte-identical) and whether the first-run offer was shown (key "speed_offered", only when true) ---
  speedtest::Record speed;
  bool speed_offered = false;
};
bool settings_from_json(const std::string& text, Settings& out, std::string* err);   // old files parse
std::string settings_to_json(const Settings& s);                                    // pretty, stable key order
bool load_settings(const std::string& path, Settings& out, std::string* err);        // missing file = defaults, ok
// [3.7 Q-IOS6] the settings file is read at most up to kSettingsFileMax bytes (on iOS it is in the Files-visible Documents, where a planted
// huge file used to be read whole at every start). The limit is the JSON parser's own text limit (json.cpp kMaxText, 1 MiB): a bigger file
// never parsed, so nothing a player could have changes. 0 = missing / cannot open, 1 = read into *text, -1 = bigger than the limit or a
// read error (*err; the caller uses the defaults, as for a file that does not parse)
constexpr size_t kSettingsFileMax = size_t(1) << 20;
int read_settings_text(const std::string& path, std::string* text, std::string* err);
bool save_settings(const std::string& path, const Settings& s, std::string* err);   // write temp + rename

// "IP", "IP:port", "host", "host:port" -> "host:port" (default_port when none). nullopt when empty or malformed
// (whitespace/control chars, '/', '@', port 0 or non-numeric, host > 253 or with ':' or odd characters or a
// leading '.'/'-'). Ported test: server_address_forms.
std::optional<std::string> normalize_server_addr(const std::string& raw, int default_port);
// The internet server to use: BLT2_INTERNET_SERVER (tests) overrides settings.internet_server; "" = none.
std::string internet_addr(const Settings& s, const EnvFn& env, int default_port);
std::string auto_room_name(Lang lang, const std::string& player);   // "<Ad>'in odası" / "<Name>'s room" (tr_genitive: vowel harmony)
std::string tr_genitive(const std::string& name);
// [v3.1 B10, additive] the boards' lines for a match summary ("Son oyun: %14 yavaş. Sebep: Ekin'in bağlantısı dalgalı; ...
// Öneri: 67 ms") and for the live recommendation ("Ping'e göre: 67 ms"; live_l < 0 = none). app_state.cpp.
UiText lcap_advice_text(const MatchLcap& m);
UiText lcap_live_text(int live_l, const std::string& who);
std::string runner_name(const std::string& name, int slot);        // ASCII subset, <= 10 bytes, Turkish letters mapped; "" -> BomberN

// ---- [track C, additive] the remaining pure helpers of main.rs / net.rs / storage.rs (ported with their tests) ----
// The first 8 hex digits of a room identity ("16c20ed7887f9dfd" -> "16c20ed7"), "?" when shorter (RunnerInfo::short_id).
std::string short_identity(const std::string& room_identity);
// The room name to create: Settings::new_room_name unless empty or the 1.x default "Bomberman Battle Oda #1".
std::string room_name_for(const Settings& s);
// Per-install guest MAC in Nintendo's OUI, "00:09:BF:xx:xx:xx" (net.rs random_mac / valid_mac).
std::string random_mac();
// Same, with the entropy source given (fills n bytes, false = unavailable; nullptr = the OS source); tests stub it. SW-MAC (see settings_store.cpp).
using EntropyFn = bool (*)(unsigned char* out, size_t n);
std::string random_mac_with(EntropyFn entropy);
// The MAC to run with: `current` when it is valid and not the known Switch collision value 00:09:BF:5C:BB:91,
// else a fresh one (*regenerated tells which).
std::string ensure_net_mac(const std::string& current, EntropyFn entropy = nullptr, bool* regenerated = nullptr);
bool valid_mac(const std::string& mac);
// A path for display with the home folder shortened to "~" (never on Windows).
std::string display_path_for(const std::string& path, const EnvFn& env, bool windows);
// The folder that holds rom/ for an executable (main.rs base_dir_from_exe; pure, `has_rom` asks the file system).
std::optional<std::string> base_dir_from_exe(const std::string& exe, bool windows,
                                             const std::function<bool(const std::string&)>& has_rom);
// Where blt2-server is looked for, in order (next to the exe, the development build, the base dir).
std::vector<std::string> server_bin_candidates(const std::string& base_dir, const std::optional<std::string>& exe_dir,
                                               bool windows);
// [R3P-3] The packaged assets folder (fonts/, background.png) for an executable, found independently of the base dir: a
// v3 package ships no rom/, so a macOS bundle's base dir is Contents/MacOS, and a rom/ folder in an ancestor (a ROM kept
// next to a Windows folder) moves a Windows base dir above the package. In order: a macOS bundle's Contents/Resources/
// assets (the exe in Contents/MacOS), else the exe folder's assets/ (the Windows zip); then <base_dir>/assets (a 2.x
// package or a tree with rom/: the folder used before). The first for which `has_fonts` holds; none: the caller falls
// back to the build's source tree (BLT2_DEFAULT_ASSETS_DIR). Pure; `has_fonts` asks the file system.
std::optional<std::string> assets_dir_from_exe(const std::string& exe, const std::string& base_dir, bool windows,
                                               const std::function<bool(const std::string&)>& has_fonts);
// [v3 win, RV3W-1] The ROM file of a package's rom/ folder (the desktop host's start, main_desktop.cpp): the regular file
// with the extension .nds (any case) whose path sorts first; "" when there is none or the folder is missing. A name that
// cannot be turned into text (a Windows name that is not valid UTF-16) is skipped: it never throws.
std::string rom_file_in(const std::string& rom_dir);
// Best-effort local IPv4 (default-route trick, no packet is sent); "" if none. Desktop/Switch sockets.
std::string detect_local_ip();
// [3.5 EVT-UI] n random bytes from the OS source (the one the guest MAC uses; the Switch reads the kernel's entropy). false = none.
bool os_random_bytes(unsigned char* out, size_t n);
// The reason number of a runner's relay refusal line ("relay REJECTED this runner (reason N)"); kept for the
// CLI-mode log tools (U3 itself gets REJECT from SessionStats::relay_reject_reason).
constexpr const char* kRelayRejectMark = "relay REJECTED this runner (reason ";
std::optional<int> relay_reject_reason(const std::string& line);

// ═══════════════════════════════════════ 2. lobby: wire, client, service ═════════════════════════════
// Wire = blt2-net proto/lobby.rs (serde, one JSON object per line over TCP): externally tagged enums,
//   unit variants as strings   "ListRooms"  "LeftRoom"
//   struct variants            {"JoinRoom":{"room_id":"...","player_name":"...","client_ip_override":null,...}}
//   responses                  {"RoomList":{"rooms":[...]}}  {"JoinedRoom":{"assigned_slot":1,"room":{...},"player_token":"..."}}
//                              {"RoomState":{"room":{...},"launch":null}}  {"Error":{"message":"..."}}
// Optional fields are omitted when absent and default when missing. tests/app_tests re-emit the
// `lobby_compat` golden lines byte-identical and run against the real blt2-server (the conformance oracle).

// [v3 T2, additive] ruling 69 F2 (docs/V3_HOST_ROUNDOK_PLAN.md §3 F2; blt2-net proto/lobby.rs SeatCaps, MatchInfo):
// optional extension fields of the lobby wire, written after every older field of their object (serde's flattened *Ext
// types), absent unless the room has host migration. No PROTO_VERSION change.
constexpr const char* kFeatureHostmig = "hostmig";      // RoomSummary::features of a room with host migration
constexpr const char* kErrorRoomMoved = "ROOM_MOVED";   // ServerResponse::code: the LAN server closed the room after its
                                                        // own suspension (>= 5 s): re-home at once (plan finding 8)
// What a seat's device can do (CreateRoom / JoinRoom `caps`; the room's players list them back). No caps = a legacy desktop.
struct SeatCaps {
  bool parent = false;             // may be the parent (the WM host) of a match: a desktop, or a console with inethost
  bool lan_server = false;         // can run a LAN server (a re-home successor)
  std::optional<int> lan_port;     // the port that server would use (one-machine tests give each app its own)
  bool hostmig = false;            // the app takes host migration (session side); a room uses it when its creator says so
  bool operator==(const SeatCaps& o) const {
    return parent == o.parent && lan_server == o.lan_server && lan_port == o.lan_port && hostmig == o.hostmig;
  }
  bool operator!=(const SeatCaps& o) const { return !(*this == o); }
};
// The running match of a room with host migration (RoomDetail::match).
struct MatchInfo {
  int parent_slot = 0;             // the seat with the match's PARENT ticket (fixed at StartGame; the owner may change)
  bool host_statue = false;        // the relay made the parent a host statue: the match goes on
  bool parent_lost = false;        // the parent was lost with no statue: the match ends natively
  bool operator==(const MatchInfo& o) const {
    return parent_slot == o.parent_slot && host_statue == o.host_statue && parent_lost == o.parent_lost;
  }
  bool operator!=(const MatchInfo& o) const { return !(*this == o); }
};

struct LobbyPlayer {
  int slot = 0;
  std::string name, ip;
  int game_udp_port = 0;
  bool ready = false, is_host = false;
  std::optional<std::string> net_state;   // "lobby" | "connected" | "stalled" | "gone"
  std::optional<int> rtt_ms;              // per-member RTT (additive field; absent on older servers)
  // [task G, additive] V22 online party: a virtual player's owner (a device's local player 2..8, docs/V22_PARTY_NET.md);
  // absent for real players and on servers without party.
  std::optional<int> owner_slot;
  std::optional<SeatCaps> caps;           // [v3 T2, additive] rooms with host migration only (after owner_slot)
  // [v3.1 NAME-SEAT, additive] the player's DS aid in the running match (0..7 = the bomber the game draws in colour
  // `aid`, its HUD seat), from the relay's association order; absent before the relay seated the player, outside a
  // match and on servers before 3.1 (after caps). Read leniently: a value outside 0..255 is dropped, never an error.
  // ui_input.h seat_map_of() turns it into the match seat map.
  std::optional<int> aid;
  // [v3.1 B9, additive] 1 or 2 while the relay judges that this player slows the room (who leaves the sets late, not the
  // ping; with late fill: whose keys are being replaced); absent = no mark, outside a match, servers before B9 or with
  // --slow-mark off (after aid). Read leniently; shown to everybody (UiMember.slow).
  std::optional<int> slow;
  // [3.5 VI-1, additive] why a "gone" player is gone: "left" = it left on purpose ("Odadan çık", a clean end of its relay
  // session); absent = the connection was lost or the server does not say (today's "koptu"). Only with net_state "gone".
  // Read leniently (a non-string reads as absent); after slow (LobbyPlayerExt.gone_why).
  std::optional<std::string> gone_why;
};
struct RoomSummary {
  std::string room_id, room_name, host_name;
  int player_count = 0, max_players = 8;
  bool in_game = false;
  std::optional<int> net_proto;
  std::optional<std::string> mode;
  std::optional<std::vector<std::string>> features;   // [task G, additive] e.g. ["party"]; absent on older servers
  std::optional<std::string> rehome_of;               // [v3 T2, additive] the re-home tag the room was created with
  std::optional<int> l_max;                           // [v3.1 LCAP, additive] the room's ceiling (L); absent: an older room or server
  // [SEY-9, additive] RoomSummaryExt of a `--spectate on` server (net/blt2-net proto/lobby.rs; lobby_spect.txt): `watch` (the first
  // 16 hex of the room's watch identity), the registered spectators, the cap (8) and the running match's age in seconds. Absent on
  // every room that cannot be watched and on older servers.
  std::optional<std::string> watch;
  std::optional<int> spectators, spectators_max, match_age_s;
  // [BOT-1, additive] with features "takeover": the running match's computer seats a newcomer may take (after match_age_s)
  std::optional<int> com_seats;
  // [GEC-1, additive] with features "takeover": the running match's EMPTY seats a newcomer may join (after com_seats; a
  // newcomer goes to an empty seat first, so com_seats counts the computer seats left after them); absent while none
  std::optional<int> free_seats;
  // [SEC-8, additive] true for a private room (after free_seats): its room_name / host_name are placeholders in the list
  std::optional<bool> private_room;
  bool is_private() const { return private_room && *private_room; }
  bool supports_takeover() const;                     // [BOT-1] features has "takeover" (SpectateRoom mode "take" is taken)
  bool supports_party() const;                        // [task G] features has "party": SetLocalPlayers is taken
  bool supports_hostmig() const;                      // [v3 T2] features has "hostmig"
  bool supports_spectate() const;                     // [SEY-9] features has "spectate": the room can be watched (SpectateRoom is taken)
};
// [v3.1 B13, additive] one pick of the running match (RoomDetail::bets; net/blt2-net proto/lobby.rs BetWire): `slot` the
// bettor's lobby slot, `pick` the DS aid (seat) it picked, `pts` the players alive when it picked, `rnd` the app's round
// key (game serial << 8 | rounds played; ui/bahis.h).
struct BetWire {
  int slot = 0;
  int pick = 0;
  int pts = 1;
  uint32_t rnd = 0;
  std::optional<uint32_t> at;   // [3.6 D-KAHIN, additive] the pick's game tick of the round (after rnd; absent = none: the 3.5 line)
  bool operator==(const BetWire& o) const { return slot == o.slot && pick == o.pick && pts == o.pts && rnd == o.rnd && at == o.at; }
  bool operator!=(const BetWire& o) const { return !(*this == o); }
};
// [3.5 VI-1, additive] one departure of RoomDetail::departed (proto/lobby.rs Departed): `n` counts the room's departures from 1,
// `why` is "left" (LeaveRoom), "lost" (the lobby pruned a member that stopped polling) or "kicked" (SEC-8: the host removed it).
struct Departed {
  int n = 0;
  std::string name, why;
  bool operator==(const Departed& o) const { return n == o.n && name == o.name && why == o.why; }
  bool operator!=(const Departed& o) const { return !(*this == o); }
};
// [BOT-1, additive] one newcomer of RoomDetail::takers (proto/lobby.rs Taker): waiting for a computer seat (aid absent) or
// playing it since a round start (done).
struct Taker {
  std::string name;
  std::optional<int> aid;
  bool done = false;
  std::optional<int> rtt_ms;   // [3.6 A-YERINE-GEC H-120] the relay's round trip of its session (ms > 0), as a member's
  std::optional<int> voice;    // [3.7 X-GIRIS H-106] its voice seat (0..7) while it plays (a server before 3.7 does not say it)
  bool operator==(const Taker& o) const { return name == o.name && aid == o.aid && done == o.done && rtt_ms == o.rtt_ms && voice == o.voice; }
  bool operator!=(const Taker& o) const { return !(*this == o); }
};
// [3.7 X-GIRIS H-125, additive] RoomDetail.left_out: the lobby slots of the members that are not in the running match (they came too late
// or never connected), and how many seats a newcomer may take in it now (absent = none)
struct LeftOut {
  std::vector<int> slots;
  std::optional<int> seats;
};
struct RoomDetail {
  std::string room_id, room_name;
  int max_players = 8;
  bool in_game = false;
  std::vector<LobbyPlayer> players;
  std::vector<std::string> chat;          // "[Sistem] ..." or "name: message"
  std::optional<MatchInfo> match;         // [v3 T2, additive] while a match runs in a room with host migration (after chat)
  std::optional<RoomLcap> lcap;           // [v3.1 LCAP + B10, additive] the room's ceiling and recommendation (after match)
  // [v3.1 B13, additive] the picks of the running match, in the order they were made (after lcap); present (possibly
  // empty) only while a match runs on a server that takes bets: that is also how the app learns it may send SetBet
  std::optional<std::vector<BetWire>> bets;
  // [SEY-9, additive] RoomDetailExt of a `--spectate on` server: the spectators' names (outside a match only; players see who watches
  // in the lobby) and their count (always; in a match the app shows the count only)
  std::optional<std::vector<std::string>> spectators;
  std::optional<int> spectator_count;
  // [3.5 VI-1, additive] the newest departures (at most 4, oldest first; after spectator_count). Absent while nobody has left and
  // on servers before VI-1. An app shows each `n` once; the first state it sees only sets its mark.
  std::optional<std::vector<Departed>> departed;
  // [BOT-1, additive] the running match's newcomers for computer seats (after departed); absent while there is none
  std::optional<std::vector<Taker>> takers;
  // [SEC-3, additive] this seat's voice key (32 hex, after takers): only in the seat's own JoinedRoom / RoomState, inside the
  // encrypted lobby. B2V/2's keys come from it (never from the lobby token); it changes with every match.
  std::optional<std::string> voice_key;
  // [SEC-8, additive] a private room's join code (after voice_key): only in the answers to the room's current host, inside the
  // encrypted lobby; 6 symbols of A-Z (no I, O) and 2-9
  std::optional<std::string> join_code;
  // [3.5 ODA-YETKI, additive] the server takes CloseRoom / TransferHost for this room (`owner_ops: true`, after join_code; a dedicated
  // server with --owner-ops on). false = absent: the app offers neither "Odayı kapat" nor "Sahipliği devret" there
  bool owner_ops = false;
  // [3.7 W-LIDER, additive] the server counts this room's finished games into its leaderboard (`stats: true`, after owner_ops; a dedicated
  // server with --stats on). false = absent: the app sends no StatsReport there
  bool stats = false;
  // [3.7 P-LANCAST, additive] a LAN room's server takes CastHost (`cast_ok: true`) and the owner turned the internet cast on
  // (`cast: true`: every member shows the badge "Bu oda internetten izlenebilir"); after stats. false = absent
  bool cast_ok = false, cast = false;
  // [3.7 X-GIRIS H-125, additive] the running match's session is open without these members (`left_out`, after cast; a 3.7 server);
  // absent while everybody plays
  std::optional<LeftOut> left_out;
};
struct LaunchInstruction {                // how to start the game for a room
  std::string room_id;
  int assigned_slot = 0;
  std::string player_name, host_ip;
  int host_udp_port = 0;
  std::string peers_csv;
  std::optional<std::string> net_mode;    // "wm" | "legacy"
  std::optional<std::string> relay_addr;  // UDP relay; absent = same host and port as the lobby
  std::optional<std::string> ticket;      // "b2t1.<id>.<secret>"
  std::optional<std::string> role;        // "parent" | "child"
  std::optional<int> host_slot;
  // [task G, additive] V22: this device's virtual players in PARTY_INPUT key order (ascending slot); only in the
  // owner's own launch, absent otherwise.
  struct PartySlot {
    int slot = 0;
    std::string name;
    bool operator==(const PartySlot& o) const { return slot == o.slot && name == o.name; }
  };
  std::optional<std::vector<PartySlot>> party;
  // [REJOIN-1, additive] this player's return key for the running match (32 hex; a `--rejoin on` server, a watchable match):
  // RejoinRoom takes it after a drop. Never logged; kept in the data folder's blt2-rejoin.txt until the match ends.
  std::optional<std::string> rejoin;
};

// [task G, additive] V22: one local player of this device besides P1 (SetLocalPlayers). `game_name` is the in-game
// name (runner_name(): ASCII, <= 10 bytes); empty = runner_name(name) when sent. `color` 0..15, absent = the slot.
struct LocalPlayerSpec {
  std::string name, game_name;
  std::optional<int> color;
};

struct ClientRequest {
  enum class Kind : uint8_t { ListRooms, CreateRoom, JoinRoom, PollRoom, SetReady, SendChat, StartGame, LeaveRoom,
                              SetLocalPlayers /* [task G, additive] */, SetRoomOptions /* [v3.1 LCAP, additive] */,
                              SetBet /* [v3.1 B13, additive] */,
                              SpectateRoom, PollSpectate, LeaveSpectate /* [SEY-8, additive] */,
                              RejoinRoom /* [REJOIN-1, additive] */,
                              ListReplays, GetReplay /* [B5-2, additive] the server's stored replays (B5_PROTOCOL.md B.4) */,
                              Event /* [EVT-SRV, additive] the calendar's requests: evt_line (app/events/event_wire.h) */,
                              KickPlayer /* [SEC-8, additive] the host removes a seat (kick_target) */,
                              CloseRoom, TransferHost /* [3.5 ODA-YETKI, additive] the owner closes the room / makes kick_target the owner */,
                              SeedHost, SeedPoll, JoinAnswer /* [3.6 DURUM-UYGULAMA, additive] the state transfer (lobby_seed.txt) */,
                              Log /* [3.6 H-GUNLUK-YUKLE, additive] LogBegin / LogPart: log_line (app/logs/log_upload.h) */,
                              ReplayUp /* [3.7 P-YEREL, additive] ReplayUpBegin / ReplayUpPart: log_line (app/replay/replay_share.h) */,
                              Stats /* [3.7 W-LIDER, additive] StatsReport / StatsList / StatsMine: log_line (app/stats/stats_wire.h) */,
                              Master /* [3.7 X-MASTER, additive] ServerList to a master: log_line (app/master/master_wire.h) */,
                              Cast /* [3.7 P-LANCAST, additive] CastHost / CastOpen / CastPoll / CastClose / ListCasts: log_line (app/cast/cast_wire.h) */,
                              Spiker /* [3.7 Z-FILM, additive] SpikerGet / SpikerWrite: log_line (app/replay/spiker.h) */ };
  Kind kind = Kind::ListRooms;
  std::string room_id, room_name, player_name, message;
  std::optional<std::string> client_ip_override, client_build, player_token;
  std::optional<int> net_proto;
  int slot = 0;
  bool ready = false;
  std::vector<LocalPlayerSpec> players;   // [task G, additive] SetLocalPlayers: the full list (0..7; empty removes all)
  // [v3 T2, additive] CreateRoom / JoinRoom extension fields, after the variant's own fields (proto/lobby.rs
  // request_line): `caps`, then `rehome_of` (CreateRoom only). Absent = the T1 line, byte for byte. Read like the
  // server's request_ext: a malformed value reads as absent.
  std::optional<SeatCaps> caps;
  std::optional<std::string> rehome_of;
  // [v3.1 LCAP + B10, additive] CreateRoom `l_max` (after rehome_of) and SetRoomOptions' body: the ceiling (L 2..9);
  // PollRoom `ping_ms` (after player_token): this app's own lobby round trip. Absent = the 3.0 line, byte for byte.
  std::optional<int> l_max;
  std::optional<int> ping_ms;
  // [BOT-1, additive] CreateRoom / JoinRoom `take` (true, after watch): this app makes computer seats human ones at a round
  // start; PollRoom `com` (after ping_ms): the running match's computer seats as this app's game shows them (the parent)
  bool take = false;
  std::optional<int> com;
  // [GEC-1, additive] PollRoom `free` (after com): the running match's EMPTY seats as this app's game shows them (the parent;
  // none in a team match)
  std::optional<int> free;
  // [v3.1 B13, additive] SetBet's body (slot, player_token as the others): the pick (DS aid; absent withdraws), its points
  // (the players alive then, 1..8) and the round key (u32)
  std::optional<int> bet_pick, bet_pts, bet_alive;   // bet_alive [BAHIS2]: the seats the sender sees alive (bit s), 0..255
  std::optional<uint32_t> bet_rnd;
  std::optional<uint32_t> bet_at;   // [3.6 D-KAHIN, additive] SetBet `at` (after alive): the pick's game tick of the round; marks the lock rule
  // [SEY-8, additive] spectators (docs/v31/SEY_PROTOCOL.md §4, net/blt2-net/tests/golden/lobby_spect.txt): `watch` (64 hex,
  // the watch identity) after CreateRoom's l_max / JoinRoom's caps, `engine` ("jit-a64" | "jit-x64" | "interp") after
  // StartGame's player_token; absent = the 3.1 line, byte for byte. SpectateRoom: room_id, player_name, client_build,
  // net_proto, watch, spect_mode ("now" | "next"); PollSpectate / LeaveSpectate: room_id, spect, spect_token.
  std::optional<std::string> watch, engine;
  // [REPLAY-SIMID, additive] CreateRoom / JoinRoom `sim` (64 hex, after take): this seat's simulation watch identity, which a
  // `--replays on` server writes into the stored match of a parent that sent it (B5_PROTOCOL B.8, key "sim8"); absent = the line
  // as before, byte for byte
  std::optional<std::string> sim;
  std::string spect_mode;
  int spect = 0;
  std::string spect_token;
  // [3.7 N-DONUS, additive] LeaveSpectate `end` (after spect_token): why the view or return ends (a-z 0-9 _ @, at most 40; the server's
  // log only, a 3.6 server ignores it); absent = the line as before
  std::optional<std::string> spect_end;
  // [REJOIN-1, additive] RejoinRoom: room_id, slot, rejoin_key (32 hex), watch, client_build, net_proto
  std::string rejoin_key;
  // [B5-2, additive] ListReplays: replay_page; GetReplay: replay_id (64 hex), replay_offset
  uint32_t replay_page = 0;
  std::string replay_id;
  uint64_t replay_offset = 0;
  bool replay_points = false;   // [G-SUNUCU-NOKTA, additive] GetReplay: the match's round points (`"points":true`; absent when false)
  bool replay_talk = false;     // [G-ONE-CIKAN-2, additive] GetReplay: the match's talk markers (`"talk":true`; absent when false)
  // [EVT-SRV, additive] Event: the whole request line, built by app/events/event_wire.h (ListEvents, CreateEvent, EditEvent,
  // DeleteEvent, AnswerEvent); sent to the internet server only (docs/v35/EVT-SRV.md §5)
  std::string evt_line;
  // [3.6 H-GUNLUK-YUKLE, additive] Log: the whole request line (LogBegin or LogPart), built by app/logs/log_upload.h; sent to the internet
  // server only (docs/v36/H-GUNLUK-YUKLE.md); the line is up to ~34 KiB (the lobby channel carries up to 64 KiB)
  std::string log_line;
  // [SEC-8, additive] private rooms and the host kick (docs/v35/SEC-8.md): CreateRoom `private` (true; after sim); JoinRoom and
  // SpectateRoom `code` (the join code the player typed; after sim / mode); KickPlayer: room_id, slot, player_token, target
  // [3.5 ODA-YETKI] CloseRoom: room_id, slot, player_token; TransferHost: room_id, slot, player_token, target (= kick_target)
  bool private_room = false;
  std::optional<std::string> join_code;
  int kick_target = 0;
  // [3.5 HIZ-KAPI, additive] CreateRoom / JoinRoom `speed` (after private / code): the app's device speed verdict, true = passed (or a
  // console), false = failed or never done; absent = the line as before, byte for byte (docs/v35/HIZ-KAPI.md)
  std::optional<bool> speed;
  // [3.6 C-PAY-ODA, additive] CreateRoom `cush` (after speed) and SetRoomOptions `cush` (after l_max): 0 | 1 | 2 | 4, or
  // kCushPlayerWire = "Oyuncu"; absent = the line as before, byte for byte
  std::optional<int> cush;
  // [3.6 TURBO-BOMBA, additive] CreateRoom `turbo` (after cush) and SetRoomOptions `turbo` (after cush): 0 = off, 1..4 = on; absent = the
  // line as before, byte for byte
  std::optional<int> turbo;
  // [3.6 DURUM-UYGULAMA, additive] the round-start state transfer (net/blt2-net/tests/golden/lobby_seed.txt): SpectateRoom
  // (mode "take") and RejoinRoom `seed` (true, last); SeedHost: room_id, slot, player_token, watch; SeedPoll: room_id, slot,
  // player_token; JoinAnswer: room_id, slot, player_token, spect, accept. Absent = the line as before, byte for byte.
  bool seed = false;
  bool accept = false;
  // [3.7 W-LIDER, additive] CreateRoom (after turbo) / JoinRoom (after speed) `dev` (the device's statistics key, 32 hex; sent to the
  // internet server only), `dlabel` (the device label, <= 24 characters) and `stats` (the "İstatistiklere gir" switch); absent = the line
  // as before, byte for byte (net/blt2-net/tests/golden/lobby_stats.txt). Never logged.
  std::optional<std::string> stats_dev, stats_label;
  std::optional<bool> stats_on;
};
// [3.6 DURUM-UYGULAMA, additive] one entry of SeedState.joins: a newcomer the host is asked about (state "asked"), or one
// already answered / on its way ("granted", "refused", "sent", "ready", "done", "missed", "failed", "cancel"); `ret` = a
// player returning to its own seat (never asked).
struct SeedJoin {
  int spect = 0;
  std::string name, state;
  bool ret = false;
  bool operator==(const SeedJoin& o) const { return spect == o.spect && name == o.name && state == o.state && ret == o.ret; }
};
// [3.5 SURUM-BILDIRIM, additive] RoomList.latest: the newest released version a dedicated server announces (net/blt2-net proto/lobby.rs
// LatestVersion; docs/v35/SURUM-BILDIRIM.md). Untrusted text: parse_response keeps it only when app/latest_text.h accepts the version and
// the build, and drops a download line it does not accept; never an error for the list itself.
struct LatestVersion {
  std::string version;
  uint32_t build = 0;
  std::optional<std::string> download;
  bool operator==(const LatestVersion& o) const { return version == o.version && build == o.build && download == o.download; }
};

struct ServerResponse {
  enum class Kind : uint8_t { RoomList, JoinedRoom, RoomState, LeftRoom, Error, Spectating /* [SEY-8, additive] */,
                              ReplayList, ReplayPart /* [B5-2, additive] raw = the whole line (app/replay/server_replays.h reads it) */,
                              EventList, EventSaved, EventDeleted /* [EVT-SRV, additive] raw = the whole line (app/events/event_wire.h) */,
                              SeedState /* [3.6 DURUM-UYGULAMA, additive] room_id + seed_joins */,
                              LogReady, LogAck, LogDone /* [3.6 H-GUNLUK-YUKLE, additive] raw = the whole line (app/logs/log_upload.h reads it) */,
                              ReplayUpReady, ReplayUpAck, ReplayUpDone /* [3.7 P-YEREL, additive] raw = the whole line (app/replay/replay_share.h) */,
                              StatsTable, StatsDone /* [3.7 W-LIDER, additive] raw = the whole line (app/stats/stats_wire.h) */,
                              Servers /* [3.7 X-MASTER, additive] a master's server list; raw = the whole line (app/master/master_wire.h) */,
                              CastState, CastList /* [3.7 P-LANCAST, additive] raw = the whole line (app/cast/cast_wire.h) */,
                              Spiker /* [3.7 Z-FILM, additive] SpikerLines / SpikerState: raw = the whole line (app/replay/spiker.h) */ };
  Kind kind = Kind::Error;
  std::vector<RoomSummary> rooms;         // RoomList
  int assigned_slot = 0;                  // JoinedRoom
  RoomDetail room;                        // JoinedRoom, RoomState
  std::optional<std::string> player_token;
  std::optional<LaunchInstruction> launch;   // RoomState
  std::string message;                    // Error
  std::string raw;                        // [SEY-8, additive] Spectating: the whole line (spect/lobby_spect.h reads it)
  std::optional<std::string> code;        // [v3 T2, additive] Error: a machine-readable reason (kErrorRoomMoved)
  std::optional<LatestVersion> latest;    // [3.5 SURUM-BILDIRIM, additive] RoomList: the newest release (a dedicated server's operator set it)
  std::string seed_room;                  // [3.6 DURUM-UYGULAMA, additive] SeedState: room_id
  std::vector<SeedJoin> seed_joins;       // [3.6 DURUM-UYGULAMA, additive] SeedState: joins
  std::optional<uint32_t> cast_rooms;     // [3.7 P-LANCAST, additive] RoomList: the dedicated server's cast rooms (after latest)
};
std::string to_json_line(const ClientRequest& r);                                  // no trailing newline
bool parse_response(const std::string& line, ServerResponse& out, std::string* err);
// [track C, additive] the other two directions, for the lobby_compat golden lines (parse + re-emit byte-identical)
// and for test servers: serde field order, optional fields skipped when absent, client_ip_override/launch as null.
bool parse_request(const std::string& line, ClientRequest& out, std::string* err);
std::string to_json_line(const ServerResponse& r);

enum class NetHint : uint8_t { None, LocalNetwork, Refused, Timeout };
struct NetError {
  std::string message;
  NetHint hint = NetHint::None;
  bool not_sent = false;                  // the request was never sent (connect failed): safe to retry
};
// errno / WSA code -> hint: EPERM, EHOSTUNREACH (macOS 65, Linux 113, WSA 10065), ENETUNREACH (51/101/10051) ->
// LocalNetwork; ECONNREFUSED (61/111/10061) -> Refused; timeout/would-block -> Timeout. Ported: classify_io.
NetHint classify_io(int os_error, bool timed_out);
// [track C, additive] a receive error that only reports an earlier send's ICMP error (WSAECONNRESET, ECONNREFUSED)
// or a timeout: the probe keeps listening (net.rs transient_recv_error).
bool transient_recv_error(int os_error, bool timed_out);

struct LobbyResult {
  bool ok = false;
  ServerResponse response;
  NetError error;
};
// [DURUM-YOLLAR REV2-1] what the match host's uploader does with the lobby's answer to its SeedHost. An older server (3.5)
// does not know the request: it answers an Error without a code and counts a strike (20 in 60 s ban the address), so every
// refusal but SPECT_FULL ends the uploader for this match at once (a server without the transfer gets one SeedHost a match).
// No answer at all (connect / timeout; never a strike) and SPECT_FULL (a 3.6 server; a spectator place may free up): again.
enum class SeedHostNext { Retry, Off, Start };
inline SeedHostNext seed_host_next(const LobbyResult& r) {
  if (!r.ok) return SeedHostNext::Retry;
  if (r.response.kind == ServerResponse::Kind::Spectating) return SeedHostNext::Start;
  if (r.response.kind == ServerResponse::Kind::Error && r.response.code.value_or("") == "SPECT_FULL") return SeedHostNext::Retry;
  return SeedHostNext::Off;   // SEED_OFF, SEED_NOT_PARENT, ROOM_NOT_FOUND, SPECT_BUILD, no code (an older server), any other
}
// One blocking request (one JSON line per TCP connection), 3 s connect/write/read, IPv4 forced. Retries
// (up to `retries` more, 250 ms * attempt apart) ONLY when the request was never sent, so create/join/start
// are never applied twice. "host[:port]" resolves with `default_port`. Worker threads only.
class LobbyClient {
 public:
  virtual ~LobbyClient() = default;
  virtual LobbyResult request(const std::string& addr, int default_port, const ClientRequest& req, int retries) = 0;
  // [v3 T2, additive] the same with its own connect / write / read timeout (the LAN re-home polls, plan finding 3).
  // Default: request() with the usual 3 s (test fakes need not offer it).
  virtual LobbyResult request_timeout(const std::string& addr, int default_port, const ClientRequest& req, int retries,
                                      int timeout_ms) {
    (void)timeout_ms;
    return request(addr, default_port, req, retries);
  }
};
std::unique_ptr<LobbyClient> make_tcp_lobby_client();   // track C

bool resolve_v4(const std::string& addr, int default_port, std::string* host_port, std::string* err);
// relay address for a lobby address: same host, same port; a lobby on this machine is reached over loopback.
std::string relay_from_lobby(const std::string& lobby_addr, const std::string& local_ip, int port);

// Session-level lobby operations used by AppMachine (Ctl in main.rs): create/join/leave/ready/chat/start
// run as jobs on worker threads; the session worker polls PollRoom and turns room changes and the launch
// instruction (ticket + relay address) into events.
struct LobbySnapshot {                    // value copy for AppMachine::snapshot()
  bool in_session = false;
  std::string server_addr, room_id;
  int slot = 0;
  std::optional<std::string> token;
  RoomDetail room;
  int poll_failures = 0;
  bool launched = false;                  // a launch instruction was handed out for the current start
  // [SEC-3] the seat's newest voice key (RoomDetail.voice_key of its own answers; kept while an answer without it, e.g. a
  // LeaveRoom race, comes in): the voice seat's key, never the token
  std::optional<std::string> voice_key;
};
struct LobbyEvent {
  enum class Kind : uint8_t {
    Joined,        // create/join succeeded: snapshot() now has the room
    RoomChanged,   // new RoomState
    Launch,        // `launch` + `server_addr` + relay address (relay_from_lobby when launch.relay_addr is absent)
    Ended,         // the session ended: `problem` says why (RoomClosed, ConnectionLost, ...); detail = reason
    Failed,        // a job failed: `problem` + `detail` (hint-based: LocalNetwork / HostUnreachable / ServerFull ...)
    ChatLine,
    // [v3 T2, additive] ruling 69 F2 LAN re-home: the session ended because its server is gone (set_server_lost_rule:
    // n failed polls in a row, or a ROOM_MOVED error at once). `room`, `slot`, `server_addr`, `detail` = the room as
    // last seen, this device's seat, the lost server, why; `room_moved` = the server said ROOM_MOVED.
    ServerLost,
  };
  Kind kind = Kind::RoomChanged;
  ProblemCode problem = ProblemCode::Other;
  std::string detail;
  std::string server_addr;
  std::optional<LaunchInstruction> launch;
  std::string job;                        // "host" | "join" | "start" | ...
  // [track C, additive] Failed/Ended caused by a network error (not a lobby Error message): AppMachine turns it
  // into InternetDown when the server is the internet server (Ctl::is_internet), as the Rust launcher did.
  bool net_error = false;
  NetHint hint = NetHint::None;
  // [v3 T2, additive] ServerLost only
  std::optional<RoomDetail> room;
  int slot = -1;
  bool room_moved = false;
};
class LobbyService {
 public:
  virtual ~LobbyService() = default;
  virtual void create_room(const std::string& server_addr, const std::string& room_name, const std::string& player_name) = 0;
  virtual void join_room(const std::string& server_addr, const std::string& room_id, const std::string& player_name) = 0;
  virtual void leave(bool sync) = 0;      // sync = true on quit: wait for LeftRoom (bounded)
  virtual void set_ready(bool ready) = 0;
  virtual void send_chat(const std::string& message) = 0;
  virtual void start_game() = 0;          // host
  virtual void poke() = 0;                // poll now
  // [task G, additive] V22: this device's local players 2..8 into the room (job "party"; the room's RoomState or the
  // server's refusal arrives as RoomChanged / Failed). Not pure: other implementations (test fakes) need not offer it.
  virtual void set_local_players(const std::vector<LocalPlayerSpec>& players) { (void)players; }
  // [v3 T2, additive] ruling 69 F2: the caps this device sends with every later CreateRoom / JoinRoom (nullopt = none:
  // the T1 request, byte for byte; BLT2_HOSTMIG=off). Not pure: test fakes need not offer it.
  virtual void set_caps(const std::optional<SeatCaps>& caps) { (void)caps; }
  // [SEY-8, additive] spectators: the watch identity every later CreateRoom / JoinRoom carries and the engine StartGame
  // carries (nullopt = none: the 3.1 lines, byte for byte). Not pure.
  virtual void set_spect(const std::optional<std::string>& watch, const std::optional<std::string>& engine) {
    (void)watch;
    (void)engine;
  }
  // [BOT-1, additive] `take` on every later CreateRoom / JoinRoom (false = the line without it, byte for byte) and the
  // computer seats every later PollRoom carries (nullopt = none). Not pure.
  virtual void set_take(bool take) { (void)take; }
  // [REPLAY-SIMID, additive] the simulation watch identity every later CreateRoom / JoinRoom carries (nullopt = none)
  virtual void set_sim(const std::optional<std::string>& sim) { (void)sim; }
  // [3.5 HIZ-KAPI] the speed verdict the next CreateRoom / JoinRoom carries ("speed": true / false); nullopt = no field (the 3.1 line)
  virtual void set_speed(const std::optional<bool>& speed) { (void)speed; }
  virtual void set_com(const std::optional<int>& com) { (void)com; }
  // [GEC-1, additive] the empty seats every later PollRoom carries (nullopt = none: BOT-1's line, byte for byte). Not pure.
  virtual void set_free(const std::optional<int>& free) { (void)free; }
  // [3.5 SEC-8, additive] private rooms: the next CreateRoom makes a private room (`private`; false = the line without it, byte for byte);
  // the next JoinRoom carries this join code (consumed by that call); the host removes the seat `slot` (job "kick"; the answer is the new
  // room state, a refusal is a Failed event). Not pure.
  virtual void set_room_private(bool on) { (void)on; }
  virtual void set_join_code(const std::optional<std::string>& code) { (void)code; }
  virtual void kick_seat(int slot) { (void)slot; }
  // [3.5 ODA-YETKI, additive] the owner's powers in a room whose state carries `owner_ops`: close_room ends this session at once (like
  // leave(false)) and sends CloseRoom (job "close"); a refusal falls back to a LeaveRoom with the same token, so the seat never stays.
  // transfer_host makes the seat `slot` the owner (job "transfer"; the answer is the new room state, a refusal a Failed event). Not pure.
  virtual void close_room() {}
  virtual void transfer_host(int slot) { (void)slot; }
  // [v3 T2, additive] ruling 69 F2 LAN re-home (plan §3 F2, finding 3): `failed_polls` > 0 = that many failed polls in a
  // row end the session as ServerLost (not Ended) and a ROOM_MOVED error ends it as ServerLost at once; 0 = the old rule
  // (8 failed polls -> Ended; ROOM_MOVED -> Ended as RoomClosed). `poll_timeout_ms` > 0: the polls' timeout (0 = 3 s).
  virtual void set_server_lost_rule(int failed_polls, int poll_timeout_ms) {
    (void)failed_polls;
    (void)poll_timeout_ms;
  }
  // [v3 T2, additive] re-home: CreateRoom with `rehome_of` (the lost room's tag); otherwise create_room
  virtual void create_room_rehome(const std::string& server_addr, const std::string& room_name, const std::string& player_name,
                                  const std::string& rehome_of) {
    (void)rehome_of;
    create_room(server_addr, room_name, player_name);
  }
  // [v3.1 LCAP, additive] the ceiling (L 2..9) every later CreateRoom carries (nullopt = none: the 3.0 line). Not pure.
  virtual void set_l_max(const std::optional<int>& l) { (void)l; }
  // [v3.1 LCAP, additive] the owner changes the room's ceiling (SetRoomOptions, job "options"); sent only when the room's
  // state carries lcap (an older server would take the unknown request for garbage). Not pure.
  virtual void set_room_l_max(int l) { (void)l; }
  // [3.6 C-PAY-ODA, additive] the room's "Yetişme payı" every later CreateRoom carries (nullopt = none: the line before; a value is
  // 0 | 1 | 2 | 4 or kCushPlayerWire). Not pure.
  virtual void set_cush(const std::optional<int>& c) { (void)c; }
  // [3.6 C-PAY-ODA, additive] the owner changes the room's "Yetişme payı" (SetRoomOptions `cush`, job "options"; `c` = 0 | 1 | 2 | 4
  // or kRoomCushPlayer); sent only when the room's state carries lcap. Not pure.
  virtual void set_room_cush(int c) { (void)c; }
  // [3.6 TURBO-BOMBA, additive] the room's turbo bomb key every later CreateRoom carries (nullopt = none: the line before; 1..4 = on).
  // Not pure.
  virtual void set_turbo(const std::optional<int>& t) { (void)t; }
  // [3.6 TURBO-BOMBA, additive] the owner turns the room's turbo bomb key on (1..4) or off (0) (SetRoomOptions `turbo`, job "turbo"); sent
  // only when the room's state carries lcap. Not pure.
  virtual void set_room_turbo(int t) { (void)t; }
  // [v3.1 B13, additive] a dead player's pick of the round's winner (SetBet, job "bet"): `pick` = the DS aid (nullopt
  // withdraws it), `pts` = the players alive when it was made (1..8), `rnd` = the round key. Sent only while the room's
  // state carries bets (a server that takes them; an older one would take the unknown request for garbage). Not pure.
  // [v3.1 BAHIS2] `bettor_slot` = the lobby slot of a party guest of this device betting for its own seat (the request names
  // that seat and carries the owner's token; the server takes a virtual seat only with its owner's token), -1 = this device's
  // own seat (every earlier build). Picks are coalesced per bettor.
  // [3.6 D-KAHIN] `at` = the pick's game tick of the round (0 = none: the request of every earlier build)
  virtual void set_bet(const std::optional<int>& pick, int pts, uint32_t rnd, int bettor_slot = -1, int alive_mask = -1, uint32_t at = 0) {
    (void)at;
    (void)pick;
    (void)pts;
    (void)rnd;
    (void)bettor_slot;
    (void)alive_mask;   // [BAHIS2] the seats alive now (-1 = not said): the server refuses a pick whose seat died
  }
  // [3.7 W-LIDER, additive] the statistics fields every later CreateRoom / JoinRoom carries (dev = nullopt: none, the line before; the app
  // sets it only for an internet server). send_stats: a finished game's scorecard (ui/stats_result.h) to the current room, job "stats";
  // sent only while the room's state carries `stats`. `on`: the device's switch (the server notes it for the seat); nothing else changes.
  virtual void set_stats(const std::optional<std::string>& dev, const std::string& label, bool on) {
    (void)dev;
    (void)label;
    (void)on;
  }
  virtual void send_stats(const std::string& result_text, bool on) {
    (void)result_text;
    (void)on;
  }
  virtual bool busy(const std::string& job) const = 0;
  virtual std::optional<LobbySnapshot> snapshot() const = 0;
  virtual std::vector<LobbyEvent> take_events() = 0;
};
std::unique_ptr<LobbyService> make_lobby_service(LobbyClient& client, const PlatformServices& platform);   // track C

// [v3 T2, additive] ruling 69 F2 S6, the LAN re-home (plan §3 F2 "LAN host machine lost"; pure, every app of the room
// computes the same order from the same snapshot): the real seats whose caps say lan_server and hostmig, by slot, without
// the seat whose LAN server endpoint (its ip : caps.lan_port, else `default_port`) is the lost server. An address on this
// machine (127.x, localhost, `local_ip`) counts as `local_ip`. `addr` = where this app reaches the candidate's server
// (loopback when it runs here). Seats without caps (a T1 app) never re-home, so they are no candidates.
struct RehomeCandidate {
  int slot = -1;
  std::string name;
  std::string addr;        // "host:port" for this app's lobby requests
  std::string endpoint;    // "ip:port" as every app of the room names it
};
std::vector<RehomeCandidate> rehome_candidates(const RoomDetail& room, const std::string& lost_server, const std::string& local_ip,
                                               int default_port);
// The tag a re-homed room carries (CreateRoom rehome_of): "<lost room id>@<lost server endpoint>". The search takes any room
// whose tag starts with "<lost room id>@" on the successor's server (fresh, so its rooms are the re-homed one).
std::string rehome_tag(const std::string& room_id, const std::string& lost_server, const std::string& local_ip);
constexpr double kRehomeCandidateS = 20.0;   // how long the others look for a successor's room before the next one
constexpr int kRehomePollTimeoutMs = 1500;   // the optional 1.5 s LAN poll timeout (plan finding 3)

// ═══════════════════════════════════════ 3. LAN discovery V2 ═════════════════════════════════════
// net.rs spawn_prober: broadcast + subnet broadcast + loopback every ~2.5 s while enabled; a /24 unicast
// sweep, whole at first, then in slices ([3.7 Q-IOS2] a full round every 20 s, iOS 10 s, also while a server is visible); then ListRooms on every server found, with a
// smoothed round-trip estimate (0.7*prev + 0.3*sample, half the ListRooms time). Servers seen in the last
// 8 s are kept (one lost probe is not "gone"). Windows: SIO_UDP_CONNRESET off on the probe sockets.
struct FoundServer {
  std::string addr;                       // "ip:lobby_port" (the reply's source IP)
  int relay_port = 0;
  int proto = 0;
  std::vector<RoomSummary> rooms;
  double last_seen_s = 0;
  std::optional<float> rtt_ms;
};
struct ProbeSnapshot {
  std::vector<FoundServer> servers;       // sorted by addr
  std::optional<NetHint> hint;            // LocalNetwork = permission missing / AP isolation
  std::string hint_message;
  double hint_at_s = 0;
  uint64_t probes = 0;
};
class LanDiscovery {
 public:
  virtual ~LanDiscovery() = default;
  virtual void start(const std::string& local_ip, int port) = 0;
  virtual void set_enabled(bool on) = 0;  // the LAN screen is open
  virtual void wake() = 0;                // probe now (entering the LAN screen)
  virtual ProbeSnapshot snapshot() const = 0;
  virtual void stop() = 0;
};
std::unique_ptr<LanDiscovery> make_lan_discovery(LobbyClient& client, const PlatformServices& platform);   // track C
float smooth_rtt(std::optional<float> prev, float sample);
// One unicast V2 discovery to `target` ("ip:port") -> (relay_port, proto) within `wait_ms`, or nullopt.
std::optional<std::pair<int, int>> discover_at(const std::string& target, int wait_ms);

// ═══════════════════════════════════════ 4. relay child (desktop only) ═══════════════════════════
// blt2-server --mode lan as a child process while hosting a LAN room (ensure_local_server): reuse a server
// that already answers on 127.0.0.1, kill an orphan named by the pidfile (checked to really be blt2-server),
// require the TCP+UDP port free, spawn with `--mode lan --port P --idle-exit-secs 60 --pidfile F --party on
// [--advertise-ip IP]`, wait up to 4 s for ListRooms. Windows: CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP;
// Unix: own process group. NOT compiled on the Switch/PS4 (supported() == false; platform.can_host_lan == false).
// [v3 T1] ruling 69 seams (F4): available() and connect_host() are per instance, so an in-process server (a later
// host/switch object) can stand in without an app/ change. The defaults keep today's behaviour: available() is the static
// supported(), connect_host() is loopback.
struct RelayChildOptions {
  std::string server_bin;
  int port = kDefaultLobbyPort;
  std::string advertise_ip;
  std::string log_dir;
  std::string pidfile;                    // <tmp>/blt2-server-<port>.pid
  int idle_exit_secs = 60;
  // [v3 T2] ruling 69 F2 (plan finding 2): "on" | "off" = also pass `--k1 on --hostmig <value>` (the app's BLT2_HOSTMIG),
  // so the LAN child does not follow its build's defaults or the inherited environment; "" = neither (as T1)
  std::string hostmig;
  // [REJOIN-LAN] true = also pass `--rejoin on` (match return in this LAN room: the app sets it from its existing
  // BLT2_SPECTATE switch); false = the argument list of 3.1, byte for byte
  bool rejoin = false;
  // [BOT-1] true = also pass `--takeover on` (a newcomer may take a computer seat in this LAN room; needs `rejoin`): the app
  // sets it from BLT2_TAKEOVER (default off). false = the argument list before BOT-1, byte for byte.
  bool takeover = false;
  // [DURUM-YOLLAR] with `rejoin`: `--seed on` (the round-start state transfer, ruling 288: on by default; the app's BLT2_DURUM=0
  // kill switch passes `--seed off`). Without `rejoin` nothing is passed (the child's own default then follows --rejoin).
  bool seed = true;
  // [3.5 ODA-KAPAT] ruling 210: true = also pass `--host-leave-closes on` (this device's own member leaving its LAN room closes
  // the room for everyone; the app sets it from BLT2_HOST_LEAVE_CLOSES, default on). false = the argument list before it, byte for byte.
  bool host_leave_closes = false;
  // [3.7 P-YEREL] with `rejoin`: "" = nothing (the argument list before it, byte for byte); a folder = also pass `--replays on
  // --replay-dir <it> --replay-max-mb 512 --replay-max-files 100` (the LAN match's server recording, for "Sunucuya gönder")
  std::string replay_dir;
  // [3.7 X-ARAC, O-025] true (and a log_dir) = also pass `--event-log <log_dir>/lan-events.log --event-log-max-mb 1
  // --event-log-keep 2`: the room's event log as the internet server writes it (net/blt2-net evlog.rs: player names, no
  // address, port, ticket or chat). false = the argument list before it, byte for byte.
  bool event_log = false;
};
class RelayChild {
 public:
  virtual ~RelayChild() = default;
  static bool supported();
  // [v3 T1] this object can run a LAN room server here (default: supported(), the desktop child process)
  virtual bool available() const { return supported(); }
  // [v3 T1] the host this station's own lobby connection uses to reach the server it started (default: loopback)
  virtual std::string connect_host() const { return "127.0.0.1"; }
  // true = a server answers (Reused or Spawned); false + error otherwise (port in use, binary missing, exited at once)
  virtual bool ensure_local_server(const RelayChildOptions& opt, const std::function<void(const std::string&)>& log, std::string* error) = 0;
  virtual bool running() const = 0;
  virtual void stop() = 0;                // "LAN sunucusunu kapat"
};
std::unique_ptr<RelayChild> make_relay_child();   // track C (null object when !supported())

// ═══════════════════════════════════════ 5. input config (blt2-input/1) ═══════════════════════════
// The document the session reads (wp2/src/party.cpp load_config; docs/WP4_Y1.md 4.2, docs/WP4_U2.md 5).
struct PartyMember {
  std::optional<int> pad_id;              // SDL instance id; none = P1 (keyboard + first pad) or an automation-added player
  std::string pad_name, pad_path, pad_guid;
  // [v3-r-app] V3-SWPARTY C1 (V3_SWPARTY_PLAN.md §2.2 (b)): the pad's device index (PadInfo::index) from the Parti board's
  // pad press; -1 = none seen. The Switch's pads all share one GUID and name and have no path, so its input config matches
  // players by this index (input_config_json match_by_index); the desktop keeps matching by path / GUID / name
  int pad_index = -1;
  bool touch_swap = false;   // [3.7 Q-TABLETKOL] ruling 450: this pad was P1's until the player tapped the add card to play by touch (touch is P1 while it is here)
};
struct PadInfo {
  int id = -1, index = -1;
  std::string name, path, guid;
};
// players[] one per member: player, name, pad{match{path,guid,name}, buttons{8}, movement}; P1 also keyboard
// (NDS_KEYMAP string). Players without a seen pad get an empty match (the session gives them the next free pad).
// [v3-r-app] V3-SWPARTY C1, match_by_index (the Switch only): each match is {guid:"", index, name:"", path:""} with index =
// the member's pad_index (P1: first_pad->index; -1 when none was seen = no match, the next free pad), so the session's
// assign_pads tells the identical Switch pads apart by their slot. false (the default): the desktop document, byte for byte.
// [3.7 Q-KOL] with false too, two players whose pads have no path and the same GUID get that index form, when their index is known (phones, tablets).
std::string input_config_json(const std::string& keyboard_env, const PlayerPads& pads, const std::vector<PartyMember>& members,
                              const PadInfo* first_pad, const std::vector<std::string>& names, bool match_by_index = false);
bool write_input_config(const std::string& path, const std::string& json, std::string* err);
// "Sağ tuş" / "Right button" + hint "Xbox B / PS ○" for an SDL button name.
std::pair<UiText, std::string> pad_button_label(const std::string& sdl_name);

// ═══════════════════════════════════════ 6. problems and strings ═════════════════════════════════
// ui.rs Problem texts kept VERBATIM (TR/EN, per platform) and delivered pre-built as UiProblem.
const char* problem_code(ProblemCode p);                 // "local_network" "room_full" ... "build_mismatch" "crashed" "other"
std::optional<ProblemCode> problem_from_code(const std::string& code);
// ASCII Turkish lobby `Error` messages: "sunucu dolu" -> ServerFull; "dolu"/"bos slot kalmadi" -> RoomFull;
// "mac suruyor" -> RoomInGame; "bulunamadi" -> RoomClosed; "yetkisiz"/"slot odada degil" -> ConnectionLost; else Other.
ProblemCode problem_from_lobby_message(const std::string& message);
// [3.5 SEC-8] the same with the answer's machine-readable `code` (ROOM_CODE, ROOM_CODE_RATE, KICKED first; else by message)
ProblemCode problem_from_lobby_error(const std::string& message, const std::optional<std::string>& code);
ProblemCode net_problem(const NetError& e, bool in_session);   // LocalNetwork hint -> LocalNetwork (Firewall on Windows); else ConnectionLost / HostUnreachable
ProblemCode launch_problem(const std::string& session_error);  // missing ROM/files -> FilesMissing, else LaunchFailed
UiProblem make_problem(ProblemCode code, Os os, const std::string& detail, const std::string& own_identity = {},
                       const std::string& room_identity = {});
// Chat: "[Sistem] ..." lines are rewritten (joined / left / room created / match ended); "name: msg" gets the author.
UiChatLine parse_chat_line(const std::string& raw, const std::vector<std::pair<std::string, int>>& names_by_slot);
UiText chat_system_text(const std::string& system_line_without_prefix);
// [v3-r-app] the v3 server's ASCII Turkish replies (room moved, the create / join / chat rate refusals; V3_METIN_ONAYI rows
// 200-203) with Turkish letters and in English: the reply alone or at the end of a technical "...: <reply>" line; anything
// else UiText::same. The snapshot shows a problem card's detail through it, the party refusal card quotes through it.
UiText server_reply_text(const std::string& server_text);
// [SEC-4 SEC1-13] true when `server_text` is exactly one of the known v3 replies above
bool server_reply_known(const std::string& server_text);
// [SEC-4 SEC1-13] text a server sent that the UI shows as the server's own words (a toast, a quote, the detail line of a
// server refusal): a known reply in the reader's language, anything else the generic "Bir sorun oluştu"
UiText server_text_shown(const std::string& server_text);

// ═══════════════════════════════════════ 7. automation ═══════════════════════════════════════════
// The U2 hook, same names, now served by the debug port of the single binary (and by BLT2_AUTO_CMD files).
// Verbs (command line = verb [arg]): host, join, start, leave, single, party_add [pad name], party_remove N,
// party_start, ready on|off, chat <text>, ui <home|lan|internet|ip|advanced|settings|keys|controls [N]|party|
// chat on|off|p1pad on|off|room_name on|off>, ui_lang <tr|en>, ui_notice <code> [detail], ui_notice_detail on|off,
// ui_ip <text>, ui_inet <text>, ui_inet_edit on|off, ui_name <text>, ui_listen <DS button>, ui_logs on|off,
// ui_size W H, inet_save, inet_host, inet_join, ip_connect <addr>, kill_runner (ends the session), single_ui, shot [name], quit.
// Events go to the file named by BLT2_AUTO_STATUS as JSON lines {"t":..,"event":..,"detail":{..}}; the same events
// are returned by the debug verb `events`. Event names kept: command, ui_screen, problem, launched, launch_failed,
// shot_saved, shot_failed, inet_saved, inet_test, input_config, party_join, party_start, ui_size, ui_name, ui_assets.
struct AutoConfig {                       // from environment variables, all optional
  std::optional<std::string> mode;        // BLT2_AUTO=host|join
  std::optional<std::string> server;      // BLT2_AUTO_SERVER
  std::optional<std::string> room_name;   // BLT2_AUTO_ROOM_NAME
  std::optional<int> start_players;       // BLT2_AUTO_START
  int starts_max = 1;                     // BLT2_AUTO_STARTS
  std::optional<double> quit_after_launch;   // BLT2_AUTO_QUIT_AFTER_LAUNCH
  std::optional<std::string> status_path; // BLT2_AUTO_STATUS
  std::optional<std::string> cmd_path;    // BLT2_AUTO_CMD
  std::optional<int> debug_port;          // BLT2_RUNNER_DEBUG_PORT
  std::vector<std::pair<std::string, std::string>> runner_env;   // BLT2_RUNNER_ENV=K=V,K=V
  static AutoConfig from_env(const EnvFn& env);
  bool active() const;
};
struct AutoEvent {
  double t = 0;
  std::string event;
  std::string detail_json;                // a JSON object text
};

// ═════════════════════════ 7b. SHA-1 (the Kurulum's ROM check) ════════════════════
// [E-FREEBIOS] ruling 283 (owner, 7 Dec 2026): the real DS BIOS is gone. Every build runs melonDS's built-in FreeBIOS
// (BSD-2-Clause) with the generated firmware: one room class, nothing to find, check or block rooms for. Track D's bios/
// folder search, its cards and the v3 Kurulum's bios7/bios9 rows are removed; what stays here is the SHA-1 the ROM check uses.
std::string sha1_hex(const void* data, size_t size);       // lowercase hex
// [v3-pub, additive] a whole file, streamed; false when it cannot be read. `bytes`: how many were hashed.
bool sha1_file_hex(const std::string& path, std::string* hex, uint64_t* bytes = nullptr);
// [v3-pub round 2] the SHA-1 of a file's first `n` bytes and whether every byte after them equals `fill`, in one pass;
// false when the file cannot be read or is shorter than `n`.
bool sha1_file_prefix_hex(const std::string& path, uint64_t n, std::string* hex, bool* tail_is_fill, uint8_t fill = 0xFF);
bool bios_firmware_size_ok(uint64_t size);                 // 128, 256 or 512 KiB (a firmware.bin the Kurulum turns away)

// ═════════════════════ [v3-pub, additive] 7c. the first-run Kurulum (PLAN 8.1 rulings 48, 57) ═════════════════════
// A v3 build (CMake -DBLT2_V3_SETUP=ON, the public channel; AppConfig::v3_setup) ships no ROM. The player points to their
// own game file (the European image only, SHA-1 checked). [E-FREEBIOS] No BIOS is asked for any more: the built-in FreeBIOS
// and the generated firmware are the same for everyone, so every player is in one room class. Desktop: the system file
// dialog or a drop on the window, the path remembered in the settings; Switch / PS4: a fixed path.
// With the option OFF nothing of this runs (the 2.x friend package: rom/ in the package).
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
constexpr bool kV3Setup = true;
#else
constexpr bool kV3Setup = false;
#endif
static_assert((kBundleRule == BundleRule::Never) == kV3Setup, "[PKG-10] a v3 build never keeps saves in its own folder");
constexpr const char* kRomSha1 = "a6818fae967e9b9651e52d2a3ffa71d048f8a0e1";   // the European image (game code YB2P)
// [v3-pub round 2, ruling 61 (5)] trimmed copies are accepted too. A ROM is checked by its USED part: the bytes before the
// header's "total used ROM size" (u32 at 0x80; 0x28A9188 for this image, inside the part, so the hash also pins it) must
// hash to this SHA-1, and every byte after it, up to the card size of the header (128 KiB << byte 0x14 = 64 MiB here),
// must be the 0xFF a card holds there. The whole image (a6818fae…) and every trimmed copy of it pass; any change of a
// used byte, a non-0xFF byte in the tail or a file cut inside the used part does not. The session restores a trimmed
// copy to the whole image before the core sees it (session untrim_rom), so every player runs the same bytes.
constexpr const char* kRomUsedSha1 = "871fb44d0913f600ccb0b345ce3adfa624b60bae";
constexpr const char* kRomGameCode = "YB2P";
constexpr uint64_t kRomMaxSize = 512ull << 20;   // the largest DS card: a bigger file is refused without being read
// The Switch's fixed places ([v3 r-host] PLAN 8.1 ruling 85, replacing ruling 61 (3)'s two folders): ONLY under
// sdmc:/switch/octoblast/, the friends' NRO folder; the TEST NRO (its own data folder) reads the same files there. 3.0
// never reads blt2_20/ or blt2/: a 2.x player copies the game file into sdmc:/switch/octoblast/.
constexpr const char* kSwitchRomPath = "sdmc:/switch/octoblast/blt2.nds";

struct SetupAllowList {                   // lowercase SHA-1 hex; tests replace it for synthetic files
  std::vector<std::string> rom_used = {kRomUsedSha1};   // a ROM's used part (kRomUsedSha1)
};
// [E-FREEBIOS] the Kurulum's rows: the game file only (row 0)
constexpr int kSetupRows = 1;
static_assert(std::tuple_size<decltype(UiSetup::files)>::value == size_t(kSetupRows), "UiSetup::files has one entry per row");
// A DS ROM header's card layout (`header`: at least 0x160 bytes): the used size (u32 at 0x80) and the card size
// (128 KiB << byte 0x14; 0 when that byte is above 12, i.e. beyond 512 MiB).
uint64_t nds_header_used_size(const uint8_t* header);
uint64_t nds_header_card_size(const uint8_t* header);

// What a file is, by its content (never by its name): the row it belongs to and whether it is the right one.
enum class SetupVerdict : uint8_t {
  Ok,           // the right file for `slot`
  Missing,      // no such file
  Unreadable,   // exists, cannot be read
  Empty,        // 0 bytes
  Archive,      // zip / 7z / rar / gzip: extract it first
  NotNds,       // no DS header (not a DS ROM, not a BIOS or firmware size)
  OtherGame,    // a DS ROM of another game (game_code)
  OtherRegion,  // this game, another region (YB2E, YB2J, ...)
  RomChanged,   // YB2P, but changed: the used part's SHA-1 differs, the tail is not 0xFF, or the file is cut too short
  TooBig,       // above kRomMaxSize (a DSi NAND, a disc image, ...)
  BiosFile,     // [E-FREEBIOS] the size of a DS / DSi BIOS or a firmware (4, 16, 64, 128, 256, 512 KiB) and no DS header: not needed
};
struct SetupFileCheck {
  SetupVerdict verdict = SetupVerdict::Missing;
  int slot = -1;                          // what the file is: 0 the game; -1 not the game
  uint64_t size = 0;
  std::string sha1;                       // when the file was hashed (a ROM: the SHA-1 of its used part)
  std::string game_code;                  // a DS ROM's 4-letter code (header 0x0C), "" otherwise
  std::string stamp;                      // setup_file_stamp at the check
  bool hashed = false;                    // the content was read this time (not the ROM stamp shortcut)
  bool trimmed = false;                   // a ROM shorter than its card size (accepted when the used part is right)
};
// Classify `path` by content. `rom_stamp_ok`: a ROM whose stamp equals this skips the SHA-1 (the start-up re-check of a
// file accepted before; any change of size or time hashes again).
SetupFileCheck setup_check_file(const std::string& path, const SetupAllowList& allow, const std::string& rom_stamp_ok = {});
std::string setup_file_stamp(const std::string& path);    // "<size>:<mtime ticks>", "" when missing
bool nds_header_ok(const uint8_t* header, size_t n);      // the header CRC-16 at 0x15E over 0x000..0x15D (n >= 0x160)
// The sentence for a check (Ok included), for row `row` (-1: a drop that fits no row).
UiText setup_verdict_text(const SetupFileCheck& c, int row);
const char* setup_verdict_code(SetupVerdict v);           // "ok" "missing" ... (events, logs, tests)

// The Kurulum's row (the game file) and what the board shows; AppMachine owns one (v3 builds only).
class SetupModel {
 public:
  void configure(bool fixed_paths, SetupAllowList allow);
  void load(const Settings& s);           // desktop: the remembered paths (fixed paths: kSwitch*)
  void store(Settings& s);                // the accepted paths and the ROM stamp (a stamp withdrawn by refresh: cleared)
  // Check every row again; `full`: hash the ROM even when its stamp is unchanged ("Tekrar kontrol et"). [round 2, F2] A
  // ROM that was read and refused withdraws the stamp, so a same-size, same-time changed file is never trusted again;
  // `stamp_withdrawn()` then stays true until the next store() writes the cleared stamp into the settings.
  void refresh(bool full);
  bool stamp_withdrawn() const { return stamp_withdrawn_; }
  // A picked (`row` 0) or dropped (`row` -1) file: taken when it is the game file. Returns 0 when the file was taken,
  // else -1 (the row or the note says why).
  int offer(const std::string& path, int row);
  bool ready() const;
  bool fixed() const { return fixed_; }
  const std::string& path(int row) const { return path_[size_t(row)]; }
  const SetupFileCheck& check(int row) const { return check_[size_t(row)]; }
  UiSetup ui(const std::function<std::string(const std::string&)>& display) const;
  std::string json() const;               // {"ready":..,"rows":[{"path":..,"verdict":..},..]} (events, state)

 private:
  bool fixed_ = false;
  SetupAllowList allow_;
  std::array<std::string, kSetupRows> path_{};
  std::array<SetupFileCheck, kSetupRows> check_{};
  std::array<bool, kSetupRows> remembered_{};   // the path came from the settings (a missing file says "daha önce seçilen")
  std::string rom_stamp_;
  std::string rom_stamp_path_;            // the file rom_stamp_ belongs to (the Switch's row can move between folders)
  bool stamp_withdrawn_ = false;          // a read ROM was refused: store() clears the remembered stamp
  UiText note_;
  bool note_bad_ = false;
};

// ═══════════════════════════════════════ 8. the state machine ════════════════════════════════════

struct AppConfig {
  Os os = Os::MacOs;
  std::string base_dir;                   // Contents/Resources, the Windows exe folder, sdmc:/switch/blt2
  std::string assets_dir;                 // background.png, fonts/ (romfs:/ on the Switch)
  std::string rom_path;
  std::string server_bin;                 // blt2-server (desktop only)
  std::string app_title = kAppTitle;
  bool public_brand = kPublicBrand;       // [v3 polish 1] UiIdentity::public_brand (the word mark, Hakkında's line)
  std::string version = kV3Setup ? "3.7" : "2.2.0";   // [v3 r-host] ruling 78: Octoblast; 3.7 [VERS-37]; a 2.x build keeps 2.2.0
  std::string short_identity;             // first 8 hex of the room identity, from --print-identity logic
  std::string long_identity;
  bool jit_available = true;
  // The host's identity probe (real session: session::probe_identity): called once at start ([E-FREEBIOS] FreeBIOS and the
  // generated firmware: one class, nothing to re-probe); fills short_identity / long_identity / jit_available.
  std::function<bool(std::string* short_id, std::string* long_id, bool* room_jit)> identity_probe;
  bool test_build = !kLiveChannel;          // the TEST pill / "(TEST)" marks; Canlı 2.0 has none
  int default_lobby_port = kDefaultLobbyPort;
  EnvFn env;                              // defaults to getenv when empty
  // [v22-replay, additive] match replays (docs/V22_REPLAY_WIRE.md): the build's static identity (IdentityProbe::static_id,
  // 64 hex; the replays' compatibility check, with the class identity = the first word of long_identity) and whether
  // this build plays replays (session::replay_playback_supported()). The host fills both.
  std::string static_identity;
  bool replay_playback = true;
  // [SEY-8, additive] the watch identity (session::IdentityProbe::watch, 64 hex): spectators of this build are admitted
  // by it; "" = this build cannot watch or be watched (the stub). The host fills it.
  std::string watch_identity;
  // [REPLAY-SIMID, additive] the simulation identity of a class identity (session::sim_identity_for): sim static, sim class
  // (device recordings) and sim watch (server recordings), 64 hex each. Empty = this build has none: the recordings keep
  // the room-identity rule (static_identity / the class). The host fills it.
  std::function<bool(const std::string& class_id, std::string* sim_static, std::string* sim_class, std::string* sim_watch)>
      sim_identity;
  // [3.7 P-ANALIZ, additive] the released older builds whose room / Party / server recordings play here (app/replay/sim_older.h);
  // empty = none (their recordings show «Uyumsuz sürüm», as before). The host fills it.
  std::function<std::vector<replay::SimOlder>(const std::string& class_id)> sim_older;
  // [SEY-8, additive] starts a spectator link (session::spectator_link_start); empty = this build cannot watch. The host
  // fills it.
  std::function<std::shared_ptr<session::SpectatorLink>(const session::SpectatorConfig&, std::string*)> spectator_link;
  // [3.6 DURUM-UYGULAMA, additive] starts a seed session of the round-start state transfer (session::seed_link_start;
  // SpectatorConfig::seed 1 = the host's uploader, 2 = a newcomer); empty = this build has no state transfer (the stub).
  // `durum_join`: this build's core can take a host's state (the same builds that can watch). The host fills both
  // (host/common/app_config_fill.h: the link on every real build, also one that cannot watch); on by default (ruling 288),
  // BLT2_DURUM=0 is the kill switch.
  std::function<std::shared_ptr<session::SpectatorLink>(const session::SpectatorConfig&, std::string*)> durum_link;
  bool durum_join = false;
  // [3.7 P-YEREL-PARTI, additive] arms the server recording of the next Party session (lansrv/src/party_rec.h): the folder
  // (<data>/party_replays; "" = none), this build's watch8 and sim8 (16 hex) and engine name ("jit-a64" | "interp" | "jit-x64").
  // What it writes is the B5 file "Sunucuya gönder" sends for a Party row (docs/v37/P-YEREL-PARTI.md). Empty = this build cannot
  // (the stub; a build without the in-app LAN server code). The host fills it (host/common/app_config_fill.h); false + *err: not armed.
  struct PartyRecArm {
    std::string dir, watch8, sim8, engine;
  };
  std::function<bool(const PartyRecArm&, std::string*)> party_rec_arm;
  // [3.7 P-LANCAST, additive] starts the cast forwarder of one LAN match (app/cast/cast_link_api.h; lansrv/src/cast_link.h): the LAN
  // room's owner lets its matches be watched over the internet. Empty = this build cannot cast (the stub, iOS): no switch in the room.
  // The host fills it where the in-app LAN server code is linked (host/common/app_config_fill.h, BLT2_PARTY_REC builds).
  cast::LinkFn cast_link;
  // [h265, additive] "Videoya çevir" (docs/v31/w1_H265.md): the host can encode HEVC on this machine (macOS arm64 with the
  // hardware encoder, probed by VideoToolbox; phones: H.264, below; false everywhere else, so the button is not drawn) and the folder the videos go
  // to ("" = next to the replay file). The host fills both.
  // [3.7 P-TELEFON] ruling 419: phones and tablets too (H.264 through the clip writer, into the clips folder: VideoExportRequest::phone)
  bool video_export = false;
  std::string video_dir;
  // [3.7 P-TELEFON, additive] the largest «Videoya çevir» file this device's writer makes (0 = no limit of its own; Android: MediaMuxer's 4 GB).
  // A longer match gets fewer bits per second so that it fits (ui_input.h video_fit)
  uint64_t video_max_bytes = 0;
  // [3.7 P-GALERI, additive] phones: the gallery / the photo library (video_shelf.h); null = none (desktops, consoles)
  std::shared_ptr<VideoShelf> video_shelf;
  // [3.7 Z-ANAHTAR, additive] the system's safe store and HTTPS for the player's own Claude key (own_key.h); null = this build has no such page (the
  // consoles, Linux, the tests unless they give one). The desktop host's main fills it (Mac, Windows, Android, iOS)
  std::shared_ptr<OwnKeyHost> own_key;
  // [3.7 P-TELEFON, additive] tests: the free bytes of the disk a folder is on (< 0 = unknown); null = the file system's own answer
  std::function<int64_t(const std::string& dir)> free_space;
  // [3.7 P-KLIP, additive] the replay player's «Klip» (docs/v37/P-KLIP.md): the host can encode a short H.264 + AAC clip on this
  // device (host::clip_export_supported(): macOS through VideoToolbox, Windows through Media Foundation, Android through MediaCodec;
  // false elsewhere, so the button is not drawn) and the folder the clips go to ("" = <data>/clips: the phones, whose share
  // providers serve only that folder). The host fills both.
  bool clip_export = false;
  std::string clip_dir;
  // [3.7 P-VIDEO2, additive] which pictures of «Kalite: Yüksek» the device's encoders take (kVideoHigh*; host::video_high_offer(), which asks
  // them once on a thread of its own and says "all" until it knows). Called while a replay screen is up; null = all
  std::function<int()> video_high;
  // [3.7 P-ANALIZ, additive] «Analiz» in Tekrarlar (docs/v37/P-ANALIZ.md): the host runs the analysis job (the whole replay played
  // headless on its own thread, AppRequests::start_analysis). false = no button (a build
  // without playback, the Switch's GL 2D test build). Desktop / phones: host_loop.cpp; Switch, PS4: host/common/analysis_runner.h.
  bool replay_analysis = false;
  // [3.7 P-OZET, additive] a device recording is analysed by itself once its match ended and the app is back in the menus (one at a time, a
  // later match waits, any session, room, watch or the player's own video / analysis comes first). Desktops only (host/desktop/main_desktop.cpp:
  // not on the phones: battery and heat, «Analiz» stays their button); false = never (the Switch, the PS4, the tests unless they ask)
  bool auto_analysis = false;
  // [v3-pub, additive] the Kurulum (7c). v3_setup defaults to the build option; tests switch it on in any build.
  bool v3_setup = kV3Setup;
  bool setup_fixed_paths = false;         // the Switch: kSwitch* paths, no picker
  bool can_pick_files = false;            // the host has a file dialog (AppRequests::pick_file)
  SetupAllowList setup_allow;             // tests replace it for synthetic files; keep the default
  // [v3-voice, additive] the host has the voice engine (desktop builds); false (the default, the Switch): UiVoice::available
  // stays false and the UI shows nothing of voice chat
  bool voice_available = false;
  // [v3 T1, additive] ruling 69 F3: a console host may create İnternet rooms. The Switch host sets it from the CMake option
  // BLT2_SWITCH_INET_HOST and the NRO tokens inethost / noinethost (host/switch); false (the default): the console only
  // joins, as before (ruling 37, B2-F1). Desktops always host and ignore it. Read only through can_host_internet().
  bool console_inet_host = false;
  // [v3-r-app, additive] V3-SWPARTY C1 (bomberman-lt2 docs/release/V3_SWPARTY_PLAN.md §2.2 (a); ruling 73): the Switch's Parti
  // board may carry its local players into a LAN / İnternet room (PartyToRoom, the `party_room` verb), and the Switch's
  // input config matches pads by slot. The Switch host sets it from its own knob (C2: CMake option and NRO tokens); false
  // (the default): the console keeps its players at home, as before. Desktops always may and ignore it; the PS4 never.
  bool console_online_party = false;
  // [3.5 PS4-KLAVYE, additive] the PS4 host's system keyboard (IME dialog) loaded: the PS4 then has text entry like every other
  // platform (UiPlatform::text_entry, the guests' name sheet). false (the default): the PS4 keeps no text entry, as before (pickers,
  // no pencil). Every other platform has text entry anyway and ignores it.
  bool ps4_text_entry = false;
  // [v3 T2, additive] ruling 69 F2 (host migration, app side): send caps {hostmig: true} so the rooms this device creates
  // keep their match when the host drops (relay host statue), pass `--hostmig on` to the LAN child, follow owner changes
  // and end a match whose host left at its first host-driven screen. BLT2_HOSTMIG=0|off|false|no in the environment turns
  // it off (then the app behaves as T1: no caps, `--hostmig off` for its LAN child); 1|on|true|yes turns it on.
  bool hostmig = true;
  // [3.5 EVT-UI, additive] the event calendar (docs/v35/EVT-UI.md). Both empty = the real clock and the process' time zone; tests
  // inject a clock (Unix seconds) and a zone (seconds east of UTC at an instant; *known = false: no zone data).
  std::function<int64_t()> evt_clock;
  std::function<int(int64_t, bool*)> evt_zone;
  // [3.5 HIZ-KAPI, additive] the device speed test and the server gate (app/speedtest.h). `speed_supported`: this host runs the test
  // (the desktop host: Mac, Windows, Android, iOS; the Switch and the PS4 are exempt: fixed hardware, no test, always allowed).
  // `speed_device`: the device fingerprint (speedtest::device_key). `speed_gate`: the server gate (true by default; BLT2_SPEED_GATE=0
  // turns it off for tests). `speed_first_run`: offer the test once at the first Home (false in automation and tests).
  bool speed_supported = false;
  std::string speed_device;
  // [3.7 W-LIDER, additive] the device model for the leaderboard's device label ("Android <model>"; ruling 328: "the model where cheap").
  // Android: ro.product.model; every other host leaves it empty (the platform name alone). Never a serial or a MAC.
  std::string device_model;
  bool speed_gate = true;
  bool speed_first_run = false;
  // [3.7 Q-IOS4, additive] iOS: days until this copy's free-account profile expires, set (1 or 2) only on the day its card shows (the
  // host's own once-a-day rule, ios/app/src/expiry_notice.h); 0 = no card. The app shows it once, quietly, on the home screen.
  int expiry_days = 0;
  // [3.7 S-DIL, additive] ruling 489: the device's first preferred language ("tr", "tr-TR", "sv,tr"; "" = no answer). Read only at the very
  // first start, when there is no settings file yet (app/device_lang.h first_language: Turkish -> "tr", else "en"). The host fills it.
  std::string device_language;
};

// [v3-voice, additive] the voice seat of this device in the current room (the lobby credentials the voice engine uses;
// never shown, never logged). Only real seats: a party's virtual players have no voice (one microphone per device).
struct VoiceLink {
  std::string server;    // the lobby address "host:port" (voice uses its UDP port)
  std::string room_id;
  int slot = 0;
  std::string token;
};

// What the host owns and AppMachine borrows. Any pointer may be null in tests; the machine then skips
// the feature (no lobby -> host/join do nothing and report a toast).
struct AppServices {
  PlatformServices* platform = nullptr;
  LobbyClient* lobby_client = nullptr;
  LobbyService* lobby = nullptr;
  LanDiscovery* lan = nullptr;
  RelayChild* relay = nullptr;
};

// A raw key or pad event, already translated by the host to names (no SDL types cross the seam).
// Used for: party join by a pad press (Parti screen), rebind capture while UiControls::listening.active,
// pad plug/unplug. The host also keeps feeding ImGui; while listening it feeds ONLY the app.
struct RawInput {
  enum class Kind : uint8_t { KeyDown, PadButtonDown, PadAdded, PadRemoved };
  Kind kind = Kind::KeyDown;
  std::string key_name;                   // SDL scancode name ("Z"), KeyDown
  std::string button_name;                // SDL GameController button name ("b"), PadButtonDown
  PadInfo pad;                            // the pad behind PadButtonDown / PadAdded / PadRemoved
};

// [h265, additive] the replay -> video export (host/desktop/video_export). The app builds the request (a replay session
// config the host adds an AvSink to), the host runs it on its own thread and reports back every frame.
// [3.5 VIDEO-CERCEVE] the texts of the A1 frame in the player's language (rulings 204, 207): the host draws them
// (present/video_frame.h FrameText, field for field); "{n}" in players_fmt is the player count.
struct VideoFrameText {
  std::string players, room_label, round_label, clock_label, eliminated, mode_battle, mode_teams, mode_key, players_fmt, cpu;
  std::string room;          // the room's name (or "Tek oyunculu" / "Adsız oda")
  std::string replay_line;   // "Tekrar · 26 Kas 20:35"
  std::array<std::string, kMaxPlayers> names{};   // by seat (= DS aid), as the replay player's list names them; "" = none
  bool seat_map = false;     // the recording carries the room's seat map
  int rounds = 0;            // round_start marks of the recording (0 = unknown)
};
// [3.7 P-VIDEO2] AppConfig::video_high's bits
constexpr int kVideoHighClipFramed = 1, kVideoHighClipBare = 2, kVideoHighExportFramed = 4, kVideoHighExportBare = 8, kVideoHighAll = 15;
struct VideoExportRequest {
  session::SessionConfig cfg;   // kind Replay, replay_source set; the host adds av_sink
  std::string out_path;         // the .mp4 to write (the app picked a free name)
  uint32_t total_ms = 0;        // the replay's length (the progress fraction)
  int scale = 4;                // integer upscale of the stacked 256x384 picture
  // [3.5 VIDEO-CERCEVE] the export dialog's choices. Standard + not framed = the 3.1 video, byte for byte the same path.
  DisplayFilter filter = DisplayFilter::Standard;   // Standard = "Filtresiz" (the app's Standart: nearest)
  bool framed = false;          // Çerçeve "Çerçeveli" (A1, 1920x1080); false = "Yok" (the bare 1024x1536 picture)
  bool high = false;            // [3.7 P-VIDEO2] «Kalite: Yüksek» (ui_input.h video_picture): 3840x2160 framed, 1536x2304 bare
  // [3.7 P-TELEFON] «Videoya çevir» on a phone or tablet: H.264 (make_clip_writer), stopped when the app goes to the background;
  // max_bytes = AppConfig::video_max_bytes
  bool phone = false;
  uint64_t max_bytes = 0;
  // [3.7 P-GALERI] any video of a phone or tablet: <name>.part.mp4 until it is whole, or straight into the gallery (host/desktop/video_out.h);
  // space_dir = a folder of the disk it is on ("" = out_path's)
  bool shelf = false;
  std::string space_dir;
  VideoFrameText text;          // framed: the panels' texts
  std::string fonts_dir;        // framed: <assets>/fonts (the app's faces)
  // [3.5 VIDEO-SES] the dialog's own sound sliders (0..100), for THIS video only: never stored, never the device's Müzik / Efektler
  int music = 100;
  int effects = 100;
  // [3.7 P-KLIP, additive] on = a short clip (app/replay/clip_window.h), not the whole replay: H.264 + AAC (host::make_clip_writer),
  // the bare picture at `scale` (2) or [3.7 P-ANLAR] the filter / frame above, only the frames between the two set keys (the job asks the session for the jump to `from` on a
  // room / Party file: `jump`). Off = the "Videoya çevir" export above, unchanged.
  struct Clip {
    bool on = false;
    bool jump = true;               // false: a single-player file (no jump: it plays from its start, the frames before are dropped)
    uint32_t at_e = 0, at_n = 0;    // the moment (the set the player consumed last)
    uint32_t from_e = 0, from_n = 0, to_e = 0, to_n = 0;
    uint32_t max_frames = 0;
    // [3.7 P-VIDEO1, additive] a video of marked moments (app/replay/moments.h): the segments one after another in one file, every
    // window above unused. `captions`: the segment's texts (empty = «Yazılar» off); at = the set its moment starts at
    struct Caption {
      uint32_t at_n = 0;
      std::string title, names;
      // [3.7 P-CILA2 H-442 4, additive] who did what (moments::Who: actors, victims per event): the job says `names` again with the
      // seats' names of the frame's panel (a computer bomber's "CPU", as the panel beside it); empty = `names` as it is
      std::vector<std::pair<uint8_t, uint8_t>> who;
      // [3.7 P-CILA4] «Maç özeti»: `title` in its parts, "Tur 3 · " and its kinds (hl::Kind, their words), and the row's events: the job names only
      // the kinds its film shows (direction.h shows()). Empty = `title` as it is
      std::string lead;
      std::vector<std::pair<int, std::string>> kinds;
      std::vector<replay::hl::Event> events;
      // [3.7 Z-FILM] (H-498) the seats that were computer players at that moment: their name in it is the panel's "CPU", whoever took the seat later
      uint8_t cpu = 0;
    };
    struct Part {
      uint32_t e = 0, from_n = 0, to_n = 0;
      std::vector<Caption> captions;
    };
    std::vector<Part> parts;
    // [3.7 P-OZET, additive] the parts are a «Maç özeti»: the takes of `stories` one after another (app/replay/summary.h); every story is
    // directed on the output clock (direction.h), `story_captions[i][k]` = the text of its moment k, and the end card (3 s) follows the last one (summary.h EndCard; the job names the seats as the panel of the video's last frame does, a computer bomber "CPU")
    bool summary = false;
    std::vector<replay::summary::Story> stories;
    std::vector<std::vector<Caption>> story_captions;   // empty = «Yazılar» off
    struct Card {
      bool en = false;                 // the player's language
      std::string title, footer;       // made by the app (summary::card_title; the room and the date)
      uint8_t winners = 0;             // bit = DS aid
      std::array<int8_t, kMaxPlayers> seat_team{{-1, -1, -1, -1, -1, -1, -1, -1}};   // a team battle: the colour of the team's first seat
      struct Line {
        int kind = 0;
        uint8_t seats = 0;
        uint32_t value = 0;
      };
      std::vector<Line> lines;
    };
    Card card;
    // [3.7 P-CILA2 H-442 4, additive] the seats' names the captions were made from (text.names when framed) and whether the recording
    // carries the room's seat map: the panel's rule (present/video_frame.h PanelTracker) of a video without the frame
    std::array<std::string, kMaxPlayers> names{};
    bool seat_map = false;
    // [3.7 Z-FILM, additive] the match commentator (docs/v37/Z-FILM.md): `box` = where its lines arrive while the video is made (null = «Spiker»
    // off). `of` says for every moment which line is its own and what it is about: a «Maç özeti»: of[story][moment]; marked moments: of[part][k]
    struct Spiker {
      struct Moment {
        std::string key;                   // "" = it has none (no ★)
        uint32_t first = 0, last = 0;      // the sets of its first and last event
        uint8_t fallen = 0, seats = 0;     // who dies in it; everybody in it
        uint8_t cpu = 0;                   // [3.7 Z-ANAHTAR] who was a computer player then
      };
      std::shared_ptr<replay::spiker::Box> box;
      std::vector<std::vector<Moment>> of;
      bool en = false;                     // the film's language, as the captions'
      // [3.7 Z-ANAHTAR] a line can be a player's own words (Line::s): his name stands on the bubble; a computer, or a seat without a name: `computer`
      std::array<std::string, kMaxPlayers> names{};
      std::string computer;
      std::string speaker(const Moment& m, int seat) const {
        if (seat < 0 || seat >= kMaxPlayers) return {};
        return ((m.cpu >> seat) & 1u) != 0 || names[size_t(seat)].empty() ? computer : names[size_t(seat)];
      }
    };
    Spiker spiker;
  };
  Clip clip;
  // [3.7 P-ANLAR, additive] a stored server replay (cfg.replay_source unused): the spectator rebuild over this file link, a Party session
  // of `cfg`. A clip gives the round point at or before its window in `spect` (point_chain ...), so it does not play from set 0.
  bool server = false;
  session::SpectatorConfig spect;
  // [3.7 P-VIDEO1] a server replay's round points for clip.parts (set numbers, rising; empty = it has none): point i's containers are read
  // only when the job starts a view there (null = unusable: the view runs there instead). Called on the job's thread
  struct Points {
    uint32_t epoch = 0;
    std::vector<uint32_t> n;
    std::vector<int> round;   // [3.7 P-CILA4] the round each one starts (empty: i + 1)
    std::function<std::shared_ptr<std::vector<std::vector<uint8_t>>>(int i)> load;
  };
  Points points;
};
struct VideoExportReport {
  enum class State : uint8_t { Idle, Running, Done, Failed, Cancelled };
  State state = State::Idle;
  uint64_t frames = 0;          // video frames written
  double video_s = 0;           // their length
  double elapsed_s = 0;         // wall clock since the job started
  std::string path;             // the file (set from the start; present on disk once Done)
  std::string uri;              // [3.7 P-GALERI] Done, Android: the video in the gallery (content://...); `path` is then only its name
  std::string error;            // Failed: why (English, for the log / the card detail)
  bool lowered = false;         // [3.7 P-VIDEO2] the encoder failed at Yüksek: this is the Normal video made instead
  bool hidden = false;          // [3.7 Q-IOS4] Cancelled because the app went to the background (iOS); no file stays
};
const char* to_string(VideoExportReport::State s);

// [3.7 P-ANALIZ, additive] «Analiz» (docs/v37/P-ANALIZ.md; owner ruling 375): the whole replay played headless on the host's job thread
// from its first set to its end, as fast as the machine runs, no picture, no sound; the Maç Karnesi read after every step feeds the
// highlight detector (app/replay/highlight_list.h, as a playback does); at the end the job writes the result file
// (app/replay/analysis.h) into `out_dir` and reports Done. Device replays: a Replay session over `cfg.replay_source`; server replays:
// the spectator rebuild over a file link (`spect`: file_path, watch, sim_watch, rom_path), a Party session of `cfg`.
struct AnalysisRequest {
  session::SessionConfig cfg;       // device: kind Replay + replay_source; server: kind Party (the job adds the link)
  bool server = false;
  session::SpectatorConfig spect;   // server: the cached file's link configuration
  std::string out_dir;              // <root>/replay_analysis
  std::string content;              // 64 hex: SHA-256 of the replay file (the result's key)
  uint64_t replay_size = 0;
  uint32_t total_ms = 0;            // the replay's length (progress; 0 = unknown)
  int rounds = 0;                   // its round count when known (progress "Tur x/y"; 0 = unknown)
  // [3.7 P-ANLAR] server: the round points' file to write (`<id>.b5p` beside the replay), "" = the replay has usable ones. The same
  // playback takes them (SessionConfig::round_points); a moment then opens at its round's start instead of running there from set 0
  std::string points_path, points_id;
  size_t points_have = 0;           // [3.7 P-CILA4] usable points there are already: written only when the playback gives more
};
struct AnalysisReport {
  enum class State : uint8_t { Idle, Running, Done, Failed, Cancelled };
  State state = State::Idle;
  double fraction = 0;              // 0..1 (by the playback's time; 0 while it boots)
  int round = 0;                    // the round being played (1-based, 0 before the first)
  double elapsed_s = 0;
  std::string error;                // Failed: why (English, for the log)
  std::string facts;                // Done: analysis_facts_json of the stored result
};
const char* to_string(AnalysisReport::State s);

// [3.5 HIZ-KAPI, additive] the device speed test (host/desktop/speedtest_job): the app builds the request (the Party session config
// the test runs: the player's own ROM, a throw-away save), the host runs it on its own thread and reports back every frame.
struct SpeedRequest {
  session::SessionConfig cfg;   // kind Party, 8 players; the job adds the scripts, a temporary save, no sink, no audio
  int attempts = speedtest::kMaxAttempts;
  std::string json_path;        // tests / the main session: one JSON line per finished test is appended here ("" = none)
};
struct SpeedReport {
  enum class State : uint8_t { Idle, Running, Done, Failed, Cancelled };
  State state = State::Idle;
  int attempt = 1;              // 1-based, of `attempts`
  double progress = 0;          // 0..1 over the whole test
  double elapsed_s = 0;
  bool measuring = false;       // the 12 s window is running (the card says "Ölçülüyor")
  speedtest::Result result;     // Done: the verdict (Pass / Fail / Invalid)
  std::string error;            // Failed: why (English, for the log; the player sees the card's own text)
};
const char* to_string(SpeedReport::State s);

// [3.7 X-GIRIS H-125] the room host's START waits for the members on their way into the game's lobby (host/common/start_gate.h)
struct StartGateWant {
  int need = 0;          // members the match should have (0 = no wait: not this room's host, no match starting)
  uint8_t gone = 0;      // aids of members that are gone (their entry in the game's lobby table does not count)
  bool operator==(const StartGateWant& o) const { return need == o.need && gone == o.gone; }
};
struct StartGateView {
  bool waiting = false;  // the host's Recruiting is up and somebody is still on the way
  bool pressed = false;  // ... and the start was pressed: it goes through when they are in, or in left_s
  float left_s = 0;
  uint8_t in = 0;        // aids in the game's lobby now
};
// what the running session shows of its way into the room's match (every frame, host/common/session_control.h)
struct MatchEntryView {
  StartGateView gate;    // the room host's Recruiting
  int ds_l = -1;         // SessionStats::input_delay_L: >= 0 once this device's game is in the match
  bool battle = false;   // a battle runs on this device's screen (only looked at while ds_l is not known)
  bool joined = false;   // a member's game sits in the host's lobby ("Join ... Please wait.")
  bool moving = false;   // the host started and the member's game goes along: saving, associating again, the battle setup, the match
  bool in_match() const { return ds_l >= 0 || battle; }
};

// Requests from AppMachine to the host, taken once per frame (take_requests). The host executes them in
// this order: stop_session, start_session, window/sound/volume/pause/input_block, screenshot, quit.
struct AppRequests {
  bool stop_session = false;                           // destroy the EngineSession (Odadan çık / game ended)
  std::optional<session::SessionConfig> start_session; // create it (OYUNA BAŞLA / BAŞLAT / launch instruction)
  std::optional<FullscreenMode> fullscreen;            // apply to the window
  std::optional<bool> sound_on;
  std::optional<int> volume;                           // [task E] game volume 0..100 -> EngineSession::set_volume
  std::optional<std::pair<int, int>> mix_volume;       // [SES-AYRI-1] music, effects 0..100 -> EngineSession::set_mix_volumes
  std::optional<int> late_cushion_max;                 // [KUCUK-2] 2 | 4 ([KUCUK-3] or 0 | 1) -> EngineSession::set_late_cushion_max
  std::optional<bool> input_blocked;                   // Tab menu open: the game gets released keys
  std::optional<bool> paused;                          // single/party behind the menu; never in a room
  std::optional<std::pair<int, int>> window_size;      // ui_size W H (design points)
  std::optional<std::string> screenshot_name;          // shot [name] (host saves <BLT2_UI_SHOT_DIR>/<name>.png)
  std::optional<std::string> copy_text;
  bool quit = false;
  std::optional<bool> leave_guard_answer;              // [v22-s1] V22-BGUARD card -> EngineSession::answer_leave_guard
  std::optional<bool> match_host_gone;                 // [v3 T2] ruling 69 F2: the lobby's host statue for the running match
                                                       // (this station is a child) -> EngineSession::set_match_host_gone
  std::optional<int> pick_file;                        // [v3-pub] "Dosya seç" of Kurulum row 0..2: the host opens its
                                                       // file dialog and hands the choice to AppMachine::on_files
  // [v3-upscale] the display filter to show: `check` = the player turned it on (the host runs the 3 s check and reports
  // the result through AppMachine::on_display_filter); Standard never needs a check
  struct DisplayFilterRequest {
    DisplayFilter filter = DisplayFilter::Standard;
    bool check = false;
  };
  std::optional<DisplayFilterRequest> display_filter;
  // [h265, additive] start the replay -> video export / cancel the running one (the host reports through on_video_export)
  std::optional<VideoExportRequest> start_video_export;
  bool cancel_video_export = false;
  // [3.7 P-ANALIZ, additive] start the replay analysis / cancel the running one (the host reports through on_analysis)
  std::optional<AnalysisRequest> start_analysis;
  bool cancel_analysis = false;
  // [3.5 HIZ-KAPI, additive] start the device speed test / cancel the running one (the host reports through on_speedtest)
  std::optional<SpeedRequest> start_speedtest;
  bool cancel_speedtest = false;
  // [3.6 DURUM-UYGULAMA, additive] the state transfer (host/common/session_control.h hands them to session_api.h):
  // the app's part of the host's next J (the bets' board text) and the host's OK hold on Results (ruling 287)
  std::optional<std::string> durum_app_part;
  std::optional<bool> durum_ok_hold;
  // [3.7 X-GIRIS H-125, additive] whom the host's START waits for in the game's lobby (host/common/start_gate.h); sent when it changes
  std::optional<StartGateWant> start_gate;
};

// [v3-upscale] what the host tells the app about the display filter (check, watchdog, availability)
struct DisplayFilterReport {
  enum class Kind : uint8_t {
    CheckPassed,     // the 3 s check held >= 59.5 FPS: the app saves the filter
    CheckFailed,     // it did not (fps = measured): the app keeps the old setting and shows why
    NotMeasured,     // the window was hidden / minimised during the check: nothing saved, "try again"
    Unavailable,     // no GL context for filters on this host (detail = why): nothing saved
    WatchdogOff,     // in play, under 59.5 FPS for 10 s (fps = the last second): the app saves Standard + a toast
    BuildFailed,     // [CILA-MAC HQX-3] the filter's shader did not build on this device (detail = why): the app sets Standard + a toast
  };
  Kind kind = Kind::CheckPassed;
  DisplayFilter filter = DisplayFilter::Standard;
  float fps = 0;
  std::string detail;
};
const char* to_string(DisplayFilterReport::Kind k);

// The U3 state machine (app/app_state.cpp; the Rust launcher's Ctl + BombermanLauncherApp control layer).
//   Home -> {Party|Lan|Internet|Settings|Advanced|Controls} -> Room -> Booting -> Match <-> MatchMenu -> Room|Home
// Back stack: Settings returns to where it was opened from; Advanced to Settings; Controls to Settings, Party
// or MatchMenu (UiControls::back_to). A session ending returns to Room (room session) or Home/Party.
class AppMachine {
 public:
  AppMachine(AppConfig cfg, AppServices svc);
  ~AppMachine();

  // ---- main thread, every frame ----
  void apply(const UiAction& a);                       // the only way the UI changes anything
  void apply(const std::vector<UiAction>& actions);
  void on_raw_input(const RawInput& e);
  void on_session_event(const session::SessionEvent& e, const session::SessionStats& stats);
  // [v3-pub] files for the Kurulum: dropped on the window (`row` -1) or chosen in the file dialog for `row` 0..2
  void on_files(const std::vector<std::string>& paths, int row);
  void tick(double now_s);                             // drains LobbyService events, discovery, pollers, toast aging, auto hook
  // Fills the app/ part of UiFrameInput (see ui_input.h "WHO FILLS WHAT"); the host adds timing, window,
  // input and the match/session fields afterwards.
  UiFrameInput snapshot() const;
  AppRequests take_requests();

  // ---- thread safe ----
  void post_command(const std::string& line);          // automation verb (debug-port thread, BLT2_AUTO_CMD poller)
  std::vector<AutoEvent> take_events();                // for the debug verb `events` and the BLT2_AUTO_STATUS writer
  std::string state_json() const;                      // debug verb `state`: {"state":"lan","room":...,"problem":...}

  AppState state() const;
  const Settings& settings() const;
  // [3.6 C-PAY-ODA] the catch-up cushion maximum in force: the room's "Yetişme payı" when it set a number, else Gelişmiş's own
  // value. Hosts give it to session/net_late.h at every session start (AppRequests::late_cushion_max carries every change).
  int late_cushion_in_force() const;
  // [3.6 TURBO-BOMBA, TURBO-AYAR] the turbo bomb in force on this device: DS frames pressed (= released), 1..4; 0 = off. On only while
  // the player's "Turbo bomba" setting is on and: a room match whose room has it on (an older server, a room with turbo off: off);
  // single player (kTurboHalfDefault; no other human to be fair to). A local Party, a replay, no session: off. Hosts give it to
  // session::bomb_turbo_allow() every frame.
  int bomb_turbo_in_force() const;
  const DataDirs& data_dirs() const;
  // [v3-voice, additive] the room seat for voice (nullopt outside a LAN / İnternet room or with voice off) and the seats
  // this device muted in that room (bit = slot)
  std::optional<VoiceLink> voice_link() const;
  uint8_t voice_muted() const;
  // [v3-voice2, additive] RV-E3, ruling 75: the "Hep açık" in effect now (what the engine, the gesture and the marks use):
  // Settings::voice_always_on (Ayarlar' saved choice) unless this run's toggle (VoiceToggleOpenMic: both triggers, the
  // toggle key, ZL+ZR, the Switch's HOME-off) set it apart; that toggle is never saved
  bool voice_always_on_now() const;
  // [3.6 MIK-TEST, additive] Ayarlar > Sesli sohbet's microphone test (voice/mic_test.h): the player's request (dropped when the board
  // is left, voice goes off, a room or a match comes) and its "Kendimi duyayım" box; the host opens the capture for it while
  // voice::mic_test_state says Running. board: Sesli sohbet is the screen; in_match: a session runs (Ayarlar from the Tab menu).
  struct VoiceMicTest {
    bool asked = false;
    bool listen = false;
    bool board = false;
    bool in_match = false;
  };
  VoiceMicTest voice_mic_test() const;
  // [3.6 G-ONE-CIKAN] voice activity markers for the match recording (format_rev 5; who talked when, never audio): every host
  // calls it once per UI frame with the UiVoice it filled (VoiceHost::fill). The seats heard talking that this device did not
  // mute, plus this device's own seat while it transmits, go to the recording (RecorderSink::talk); nothing without one.
  void voice_activity(const UiVoice& v);
  // [3.6 G-ONE-CIKAN-2] the Maç Karnesi the host read this UI frame (in.match.karne after EngineSession::read_karne): every host calls
  // it once per frame while a match runs. A match being recorded writes its highlight primitives (RecorderSink::karne, format_rev
  // 6); a replay being watched grows its «Öne çıkan anlar» list from it. Read only (the card is a copy).
  void match_karne(const UiKarne& k);

  // ---- [v3-upscale] display filter (main thread) ----
  void on_video_export(const VideoExportReport& r);       // [h265] the host's export job, every frame while it exists
  void on_analysis(const AnalysisReport& r);              // [3.7 P-ANALIZ] the host's analysis job, every frame while it exists
  void on_speedtest(const SpeedReport& r);                // [3.5 HIZ-KAPI] the host's speed-test job, every frame while it exists
  // [3.6 DURUM-UYGULAMA] this station's core loaded a host's J: the app part that came with it (the bets' board) and the
  // restored scorecard's tracker serial (0 = the card was refused); session_control.h calls it (session::durum_take_loaded)
  void on_durum_loaded(const std::string& app_part, uint32_t tracker);
  void on_match_entry(const MatchEntryView& v);   // [3.7 X-GIRIS] every frame a session runs (session_control.h)
  // [3.7 P-CILA4] the stored server replay being watched takes its round starts' states (null: it does not): session_control.h asks the session
  // after every step and hands them over
  session::RoundPointTake* round_point_take();
  void on_round_point(session::RoundPoint&& p);
  void on_display_filter(const DisplayFilterReport& r);   // the host's check / watchdog result
  void set_display_docked(bool docked);                    // the Switch's operation mode (the per-mode setting it edits)
  // [PARTY-MOB] a mobile host (Android; iOS later) says every frame whether its window is a tablet (shorter side >= 600 dp, ui::mobile_class) or
  // a phone: a phone plays Party Mode as ONE local player, a tablet takes more players from Bluetooth pads (ruling 175). Cheap, no-op if unchanged.
  void set_size_class(bool tablet);
  // [3.7 Q-TABLETKOL] ruling 450, the one answer to "who plays player 1" on a phone or tablet: touch_holds_p1 = no connected controller is P1's
  // (UiInputInfo::touch_p1; the touch mode still decides above it, ui_pad_plays_p1_for); p1_pad_id = P1's controller, -1 when touch plays P1 or
  // there is none; touch_p1_map = the button map P1 has in the running match when that is a controller's (the touch buttons go through it when
  // they take P1 over; nullptr: the touch controller's own map is in force).
  bool touch_holds_p1() const;
  int p1_pad_id() const;
  int p1_match_pad_id() const;   // the pad that is P1's in the running match with guests, whatever the touch mode says now (-1: none)
  const PadBindings* touch_p1_map() const;
  // [3.7 Q-IOS4] a mobile host: the toasts were not seen this frame (the app in the background, or the frame that brings it back, whose
  // dt is the whole time away); the next tick does not age them. Cheap.
  void hold_toasts();
  DisplayFilter display_filter() const;                    // the saved filter of the current mode

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace blt2::app
