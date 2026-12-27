// app20/app/app_state.cpp -- AppMachine: the U3 state machine (owner: track C).
//
// The Rust launcher's control layer (main.rs Ctl + BombermanLauncherApp: go, sync_shared, handle_ui_commands,
// start_single, start_party, handle_exit; screens.rs party_poll, save_server_address, test_internet,
// open_controls) ported onto UiAction / UiFrameInput / AppRequests:
//   Home -> {Party | Lan | Internet | Settings | Advanced | Controls} -> Room -> Booting -> Match <-> MatchMenu
//   -> Room | Home.
// The game is no longer a child process: a launch becomes AppRequests::start_session and the host creates the
// EngineSession in the same window; session events come back through on_session_event.
// Main thread only, except post_command / take_events / state_json (mutex-guarded queues).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>   // [3.7 N-DONUS] std::strlen
#include <deque>
#include <filesystem>
#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#endif
#include <fstream>
#include <map>
#include <exception>
#include <thread>   // [3.7 X-MASTER] the server list's pings
#include <sstream>

#include "app/app_api.h"
#include "app/device_lang.h"   // [3.7 S-DIL]
#include "app/events/event_time.h"   // [3.5 EVT-UI]
#include "app/events/event_wire.h"
#include "app/lobby_chan_client.h"
#include "app/logs/log_upload.h"   // [3.6 H-GUNLUK-YUKLE]
#include "app/matris_keys.h"   // [3.5 KUCUK-2]
#include "app/sonan_keys.h"    // [3.6 D-SAHIP-CEVAP DAR-2]
#include "app/internal.h"
#include "app/json.h"
#include "app/replay/clip_window.h"     // [3.7 P-KLIP] the replay player's «Klip»: the window and the file name
#include "app/replay/analysis.h"        // [3.7 P-ANALIZ] «Analiz»: the result files and the talk stars
#include "app/replay/moments.h"         // [3.7 P-VIDEO1] the marks of «Öne çıkan anlar», the video of the marked moments
#include "app/replay/summary.h"   // [3.7 P-OZET]
#include "app/replay/highlight_play.h"   // [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» of the replay being watched
#include "app/replay/replay_io.h"      // [v22-replay] the session's replay seams over Recorder / Reader
#include "app/replay/replay_store.h"   // [v22-replay] <data>/replays: names, list, pin, prune, compat
#include "app/replay/server_replays.h"   // [B5-2] the server's stored replays: parse, download cache
#include "app/replay/replay_share.h"     // [3.7 P-YEREL] "Sunucuya gönder": a LAN match's server recording goes up
#include "app/stats/stats_wire.h"   // [3.7 W-LIDER]
#include "app/master/master_wire.h"   // [3.7 X-MASTER]
#include "app/lobby_chan_client.h"   // [3.7 X-MASTER] learn, password keys
#include "app/cast/cast_wire.h"    // [3.7 P-LANCAST]
#include "app/strings.h"
#include "spect/lobby_spect.h"   // [SEY-8] the lobby's spectator lines (SEY-7)
#include "app/durum_rules.h"   // [3.7 R-DURUM] the held OK's cap per Results screen (H-373)
#include "app/utf8.h"
#include "app/voice_app.h"         // [v3-voice] settings -> UiVoice, push-to-talk binding

// [CLEAN-TAK-2] R-3: the WM layers A/C of a real app build in its "[app] identity" log line (the session's own identity line carries
// "wm=clean" in its canonical text); empty in builds without BLT2_APP_WM_LAYER (app_tests, ui_host)
#if defined(BLT2_APP_WM_LAYER)
static const char* const kAppWmLayerLog = " wm_layer=" BLT2_APP_WM_LAYER;
#else
static const char* const kAppWmLayerLog = "";
#endif
namespace blt2::app {

namespace fs = std::filesystem;

namespace {

bool is_ui_screen(AppState s) {
  switch (s) {
    case AppState::Home:
    case AppState::Party:
    case AppState::Lan:
    case AppState::Internet:
    case AppState::Settings:
    case AppState::Advanced:
    case AppState::Controls:
    case AppState::Replays:   // [v22-replay] "Tekrarlar"
    case AppState::Voice:     // [v3-voice] "Sesli sohbet"
    case AppState::Events:    // [3.5 EVT-UI] "Etkinlikler"
    case AppState::Leaders:   // [3.7 W-LIDER] "Liderlik Tablosu"
    case AppState::Servers:   // [3.7 X-MASTER] "Sunucular"
    case AppState::OwnKey:    // [3.7 Z-ANAHTAR] "Spiker"
      return true;
    default:
      return false;
  }
}

std::optional<AppState> parse_screen(const std::string& s) {
  if (s == "home") return AppState::Home;
  if (s == "party") return AppState::Party;
  if (s == "lan") return AppState::Lan;
  if (s == "internet") return AppState::Internet;
  if (s == "settings") return AppState::Settings;
  if (s == "ip" || s == "advanced") return AppState::Advanced;   // U2: "IP ile Bağlan" lives in Gelişmiş
  if (s == "keys" || s == "controls") return AppState::Controls;
  if (s == "replays") return AppState::Replays;   // [v22-replay]
  if (s == "voice") return AppState::Voice;       // [v3-voice]
  if (s == "events") return AppState::Events;     // [3.5 EVT-UI]
  if (s == "leaders") return AppState::Leaders;   // [3.7 W-LIDER]
  if (s == "servers") return AppState::Servers;   // [3.7 X-MASTER]
  if (s == "own_key") return AppState::OwnKey;    // [3.7 Z-ANAHTAR]
  return std::nullopt;
}

EnvFn default_env() {
  return [](const std::string& k) -> std::optional<std::string> {
    const char* v = std::getenv(k.c_str());
    if (!v) return std::nullopt;
    return std::string(v);
  };
}

std::string jstr(const std::string& s) { return json::quote(s); }

std::string display_key_name(Lang l, const std::string& sdl) {   // main.rs display_key_name
  const bool en = l == Lang::En;
  if (sdl == "Up") return en ? "Up arrow" : "Yukarı ok";
  if (sdl == "Down") return en ? "Down arrow" : "Aşağı ok";
  if (sdl == "Left") return en ? "Left arrow" : "Sol ok";
  if (sdl == "Right") return en ? "Right arrow" : "Sağ ok";
  if (sdl == "Return") return "Enter";
  if (sdl == "Space") return en ? "Space" : "Boşluk";
  return sdl;
}

std::string* key_slot(KeyBindings& k, const std::string& action) {
  if (action == "UP") return &k.up;
  if (action == "DOWN") return &k.down;
  if (action == "LEFT") return &k.left;
  if (action == "RIGHT") return &k.right;
  if (action == "A") return &k.a;
  if (action == "B") return &k.b;
  if (action == "X") return &k.x;
  if (action == "Y") return &k.y;
  if (action == "L") return &k.l;
  if (action == "R") return &k.r;
  if (action == "START") return &k.start;
  if (action == "SELECT") return &k.select;
  return nullptr;
}

}  // namespace

// [v3.1 B10] the server's match summary as the boards show it. The sentence (Turkish copy for the owner's approval,
// docs/v31/w1_LCAPB10.md): "Son oyun: %S yavaş. <cause> Öneri: N ms"; "link" names one or two players with the genitive
// suffix on the last name ("Ekin'in", "Ali ve Ayşe'nin"); "%S yavaş" is left out when the room never slowed.
UiText lcap_advice_text(const MatchLcap& m) {
  const int rec = lcap_ms(std::clamp(m.rec_l, kLcapMin, kLcapMax));
  const int slow = std::clamp(m.slow_pct, 0, 100);
  std::string names_tr, names_en;
  for (size_t i = 0; i < m.names.size() && i < 2; ++i) {
    const bool last = i + 1 == std::min<size_t>(m.names.size(), 2);
    if (i) {
      names_tr += " ve ";
      names_en += " and ";
    }
    names_tr += last ? tr_genitive(m.names[i]) : m.names[i];
    names_en += m.names[i] + (last ? "'s" : "");
  }
  const std::string who_tr = m.names.empty() ? std::string("Birinin") : names_tr;   // "link" always names someone
  const std::string who_en = m.names.empty() ? std::string("Someone's") : names_en;
  std::string plain_tr = m.names.empty() ? std::string("Bir oyuncu") : m.names[0];
  std::string plain_en = plain_tr;
  if (m.names.size() >= 2) {
    plain_tr = m.names[0] + " ve " + m.names[1];
    plain_en = m.names[0] + " and " + m.names[1];
  }
  std::string tr = slow > 0 ? "Son oyun: %" + std::to_string(slow) + " yavaş. " : std::string("Son oyun: ");
  std::string en = slow > 0 ? "Last game: " + std::to_string(slow) + "% slow. " : std::string("Last game: ");
  if (m.cause == "none") {
    tr = "Son oyun akıcı geçti. ";
    en = "The last game ran smoothly. ";
  } else if (m.cause == "ceiling") {
    tr += "Tavan kısa geldi. ";
    en += "The ceiling was too low. ";
  } else if (m.cause == "link" && m.late_fill) {
    tr = "Son oyun akıcı geçti; " + who_tr + " bağlantısı dalgalıydı, tuşları geç kaldı. ";
    en = "The last game ran smoothly; " + who_en + " connection was spiky, those keys arrived late. ";
  } else if (m.cause == "link") {
    tr += "Sebep: " + who_tr + " bağlantısı dalgalı; tavanı yükseltmek herkesi geciktirir. ";
    en += "Cause: " + who_en + " connection is spiky; a higher ceiling would delay everyone. ";
  } else if (m.cause == "player") {
    tr += plain_tr + " geride kaldı (cihaz ya da bağlantı). ";
    en += plain_en + " fell behind (device or connection). ";
  } else if (m.cause == "network") {
    tr += "Bağlantılar çok uzak; 150 ms bile yetmeyebilir. ";
    en += "The connections are too far; even 150 ms may not be enough. ";
  } else if (m.cause == "hiccup") {
    tr += "Kısa kesintiler; tavan çözmez. ";
    en += "Short dropouts; the ceiling does not help. ";
  }
  tr += "Öneri: " + std::to_string(rec) + " ms";
  en += "Suggested: " + std::to_string(rec) + " ms";
  return UiText(tr, en);
}

// [v3.1 B10] the live recommendation line: "Ping'e göre: 67 ms"; above 150 ms who sets it
UiText lcap_live_text(int live_l, const std::string& who) {
  if (live_l < 0) return UiText();
  if (live_l > kLcapMax) {
    const std::string w = who.empty() ? std::string() : " (" + who + ")";
    return UiText("Ping'e göre: 150 ms bile yetmez" + w, "By ping: even 150 ms is not enough" + w);
  }
  const std::string ms = std::to_string(lcap_ms(std::clamp(live_l, kLcapMin, kLcapMax))) + " ms";
  return UiText("Ping'e göre: " + ms, "By ping: " + ms);
}

namespace {

UiLcapAdvice lcap_advice(const MatchLcap& m) {
  UiLcapAdvice a;
  a.present = true;
  a.rec_l = std::clamp(m.rec_l, kLcapMin, kLcapMax);
  a.slow_pct = std::clamp(m.slow_pct, 0, 100);
  a.cause = m.cause;
  a.names = m.names;
  a.late_fill = m.late_fill;
  a.text = lcap_advice_text(m);
  return a;
}

MemberConn conn_of(const std::optional<std::string>& st) {
  if (!st) return MemberConn::Lobby;
  if (*st == "connected") return MemberConn::Connected;
  if (*st == "stalled") return MemberConn::Slow;
  if (*st == "gone") return MemberConn::Gone;
  return MemberConn::Lobby;
}

std::string upper_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  return s;
}

}  // namespace

struct AppMachine::Impl {
  AppConfig cfg;
  AppServices svc;
  EnvFn env;
  std::unique_ptr<PlatformServices> own_platform;   // when the host gave none
  Settings settings;
  DataDirs dirs;
  bool storage = false;
  std::string saved_json;
  AutoConfig autocfg;
  int lobby_port = kDefaultLobbyPort;
  std::string local_ip = "127.0.0.1";
  std::unique_ptr<InternetPoller> inet;
  JobRunner jobs;   // "host_prep" (relay child), "list" (IP ile Bağlan), "inet_test", "autolist"

  std::unique_ptr<OwnKeyDesk> okey;   // [3.7 Z-ANAHTAR] the player's own Claude key; null = this build has none

  // ---- screens ----
  AppState state = AppState::Home;
  std::vector<AppState> back_stack;
  AppState controls_back = AppState::Settings;
  int controls_player = 0;
  bool show_p1_pad = false;
  UiListening listening;
  double lan_entered_s = 0;
  std::optional<UiProblem> problem;
  bool hint_dismissed = false;   // [3.7 Q-IOS3] the Local Network hint was closed: it stays away until the LAN screen is opened again (it came back with the next refused probe)
  std::vector<UiToast> toasts;
  uint32_t next_toast_id = 1;
  double now_s = 0;
  std::vector<std::string> log_lines;
  bool inet_rejected = false;
  std::string inet_input;   // the "Sunucu adresi" field as automation set it (ui_inet), for inet_save

  // ---- lobby session view ----
  RoomMode room_mode = RoomMode::Lan;
  AppState room_origin = AppState::Lan;
  uint32_t chat_serial = 0;
  std::vector<std::pair<int, std::string>> last_net_states;   // (slot, net_state) for drop toasts
  std::string departed_room;   // [3.5 VI-1] the room whose server-side departures were last read, and the newest `n` already shown
  int departed_mark = 0;
  std::string last_seats;   // [v3.1 NAME-SEAT] the last logged slot:aid list of the room
  std::optional<MatchLcap> last_lcap_logged;   // [v3.1 B10] the last match summary logged
  // ---- [v3 T2] ruling 69 F2 (host migration, app side) ----
  bool hostmig = true;                 // AppConfig::hostmig after BLT2_HOSTMIG
  int last_owner_slot = -1;            // the room owner (is_host) of the last room state, for the owner-change toast
  bool statue_seen = false;            // the running match's host statue was announced
  UiRoom::Notice notice;               // the room board's line after an owner change / a match whose host left
  double notice_until_s = -1;
  // [LDN-KART] why a room match ended for this station by a drop (K1 / the host's console gone), seen by the lobby while
  // the match ran; read when the session ends by itself. Reset at every session start.
  bool sess_self_gone = false;         // the relay made this station's own seat "gone"
  // [3.7 N-DONUS] why this station's room match session ends (end_session logs it: the relay sees that end as the seat's own BYE, 'left');
  // set right before end_session by the paths that end a live match, cleared there; empty = another path of the app
  const char* end_cause = nullptr;
  int sess_undo_host_seen = 0, sess_undo_none_seen = 0;   // [3.7 X-ODA H-214] the server's undo lines in the room's chat while in_game
  bool sess_seen_in_game = false;      // [3.6 A-BAGLANAMAYAN] the room showed in_game while this session ran (a later in_game=false inside the first minutes = the start was undone)
  bool sess_host_gone = false;         // the room's owner (is_host) was "gone" while the match ran
  // [T-CILA3 RV-LK-2] when this station first saw the owner "gone" in the running match, and the lobby's reason then
  // ("left" = its relay session ended with its own BYE, as at an ordinary end; "" = lost): logged with match_ended_by_drop so the
  // apps' status.jsonl tells a clean end whose host closed first from a real drop (the guard needs that data; not changed here)
  double sess_host_gone_s = 0;
  std::string sess_host_gone_why;
  // [T-CILA7 RV-LK-2] The Result of a room match on this station's screen (UiKarne::show, fed by AppMachine::match_karne after
  // every UI frame): when the current stretch began and when it was last seen. A host seen "gone" while The Result was up (or a
  // moment after it, kResultHostWindowS) left at the match's ordinary end (its Quit, its BYE before this station's own GameQuit):
  // match_ended_by_drop then raises no "host ayrıldı" card. -1 = not seen in this session. Reset at every session start.
  double sess_result_from_s = -1;
  double sess_result_last_s = -1;
  bool self_nobind = false;             // [3.6 A-BAGLANAMAYAN] the lobby marked this station's seat "gone" with why "nobind"
  std::optional<UiRoom::Notice> carry_notice;   // the card of a match lost with the server: kept over the re-home join
  bool session_hostmig = false;        // the running room session was launched with SessionConfig::hostmig
  bool host_gone_sent = false;         // set_match_host_gone(true) was requested for the running session
  std::string relay_link;              // the session's last RelayLink state ("gone" = the relay link is lost)
  // ---- [v3 T2] ruling 69 F2 S6: the LAN re-home ----
  int lan_server_port = 0;             // this app's own LAN server: BLT2_LAN_SERVER_PORT (one-machine tests), else lobby_port
  int lost_rule = 0, lost_timeout = 0; // the ServerLost rule last given to the lobby service (0 = the old rule)
  struct Rehome {
    bool active = false;
    bool room_moved = false;
    RoomDetail room;                   // the room as last seen (the board keeps showing it)
    std::string lost_server, tag;
    int my_slot = -1;
    std::vector<int> tried;            // candidates given up on
    RehomeCandidate cand;              // the one tried now
    int attempt = 0;
    double started_s = 0, cand_s = 0, last_list_s = -1e9, join_s = 0;
    bool hosting = false;              // this app is the candidate: its server and CreateRoom are under way
    bool joining = false;              // a JoinRoom to the found room is under way
  } rh;

  // ---- results of jobs, applied on the main thread ----
  std::mutex job_mu;
  std::vector<std::function<void()>> job_results;
  std::string manual_addr;
  std::vector<RoomSummary> manual_rooms;
  std::optional<float> manual_rtt;
  UiConnTest conn_test;

  // ---- party / pads ----
  std::vector<PartyMember> party = std::vector<PartyMember>(1);   // P1 first (keyboard + first pad)
  std::vector<PadInfo> pads;

  // ---- [v22-party] V22 online party (docs/V22_PARTY_NET.md 8c): this device's local players in a LAN / İnternet room ----
  bool party_room = false;          // "Odaya katıl / Oda kur": the boards carry party[1..]; the next room seats them
  int party_room_sent = 0;          // SetLocalPlayers sent for the current room (that many virtual players); 0 = none
  bool party_room_seated = false;   // the room state shows them (owner_slot == my slot)
  // [v3.1 B11] local players added or taken out from the room screen (docs/v31/w1_B11.md)
  int party_room_expect = -1;       // the room must show this many local players of this device (>= 0 = a change is under way)
  int party_push_kind = 0;          // the last SetLocalPlayers: 0 = entering the room (a refusal leaves it), 1 = an edit on the
                                    // room screen (a refusal rolls it back), 2 = a resync after a pad went away (a refusal only warns)
  std::vector<PartyMember> party_prev;   // kind 1: the party before the edit
  bool party_prev_room = false;
  bool party_joined_valid = false;       // the party as the room was entered: restored when the room is left
  std::vector<PartyMember> party_joined;
  bool party_joined_room = false;
  bool party_resync = false;        // a pad of a local player went away: the server's list is stale
  double local_edit_not_before = 0;      // a press on an unused pad that was refused is not repeated for a second

  // ---- [v22-replay] match replays (docs/V22_REPLAY_WIRE.md) ----
  std::unique_ptr<replay::ReplayStore> rstore;          // <data>/replays (when the app has a data folder)
  std::shared_ptr<replay::RecorderSink> rec;            // the room / party match being recorded
  bool rec_keep = false;                                // Tab menu "Tekrarı kaydet" was pressed for it
  bool rec_fail_toasted = false;                        // "Bu oyun kaydedilemedi." was shown during the match
  bool end_clean = false;                               // the session ends by the game's own Quit (END clean)
  std::shared_ptr<replay::ReaderSource> play;           // the replay playing
  replay::hl::Playback hlp;                             // [3.6 G-ONE-CIKAN-2] its «Öne çıkan anlar» (a device file or a server replay)
  bool hl_ready_said = false;                           // the "highlights_ready" event of this list
  uint64_t hl_jumps = 0;
  std::shared_ptr<replay::RoundIndex> ridx;             // [REPLAY-IDX] <data>/replay_index: round starts of played replays
  std::string play_path;
  std::string replay_focus;                             // the row Tekrarlar focuses (the one played last)
  AppState replays_from = AppState::Home;               // where Tekrarlar was opened from (its Geri)
  std::vector<replay::ReplayInfo> rlist;                // list() cache, refreshed in tick() while the board is open
  bool rlist_dirty = true;

  // ---- [h265] "Videoya çevir": the host runs the job (AppRequests::start_video_export), this keeps what the card shows ----
  VideoExportReport vexp;                               // the job's last report; state Idle = no job and no card
  std::string vexp_path;                                // the replay being exported (kept active in the store meanwhile)
  std::string vexp_title;                               // "21 Eki 23:40 · Oda"
  uint32_t vexp_total_ms = 0;                           // its length (the progress fraction)
  // [3.7 P-KLIP] the job is a clip of the replay being watched (the card's own texts and buttons); the moment it was made at, for
  // «Tekrara dön» (the replay again, paused there: the jump waits until the new session consumed its first set)
  bool vexp_clip = false;
  bool clip_cancel_user = false;                        // the card's İptal (not a match that needed the emulator): the replay resumes
  std::string clip_resume_path;
  uint32_t clip_resume_e = 0, clip_resume_n = 0;
  bool clip_resume_pending = false;
  // [3.7 P-VIDEO1] the job is a video of marked moments (a clip job with segments: the same card, buttons and «Tekrara dön»)
  bool vexp_moments = false;
  bool vexp_phone = false;                              // [3.7 P-TELEFON] the whole replay on a phone or tablet (VideoExportRequest::phone)
  size_t vexp_cost = 0;                                 // [3.7 P-TELEFON] its picture (video_cost_index)
  // ---- [3.7 P-GALERI] phones: the gallery / Photos (app/video_shelf.h; docs/v37/P-GALERI.md) ----
  VideoHome vhome;
  VideoPlace vexp_place = VideoPlace::None;             // the card's finished video: where it is
  bool vexp_refused = false;                            // the card: no video, the gallery may not be used
  std::optional<VideoExportRequest> vexp_held;          // waits for the player's answer to the system's question
  // the marks of the replay being watched: per row of its complete list, and where they are kept (content "": only in memory)
  std::vector<bool> mk_rows;
  std::string mk_content;
  std::vector<replay::hl::ClockMark> mk_clock;   // [3.7 P-CILA3] the analysis' clock of the replay being watched (none: empty)
  uint64_t mk_size = 0;

  // ---- [3.7 P-ANALIZ] «Analiz»: the host runs the job (AppRequests::start_analysis), this keeps what the card shows ----
  AnalysisReport ana;                                   // the job's last report; Idle = no job and no card
  bool ana_server = false;                              // the replay is a server one (ana_target = its id, ana_file = its path)
  std::string ana_target, ana_file, ana_title;
  int ana_rounds = 0;
  int ana_moments = 0, ana_stars = 0;                   // Done: the list the result gives
  // which replay files have a result (the rows' mark): path -> (size, analysed), refreshed when a size changes or a job ends
  mutable std::map<std::string, std::pair<uint64_t, bool>> ana_known;
  mutable std::optional<std::vector<uint64_t>> ana_sizes;   // the replay sizes the stored results name (only those files are hashed)
  // ---- [3.7 P-OZET] «Maç özeti»: per analysed file the summary it gives (path -> (size, facts)); the queue of the device recordings analysed by
  // themselves after their match (desktops: AppConfig::auto_analysis), and whether the running job is one of them (no card) ----
  struct OzetFacts {
    int moments = -1, stars = 0;
    uint32_t ms = 0;
    uint32_t whole_ms = 0;   // [3.7 P-CILA3] the whole match's video (0: the analysis has no clock)
  };
  mutable std::map<std::string, std::pair<uint64_t, OzetFacts>> ozet_known;
  std::deque<std::string> ana_queue;
  bool ana_auto = false;
  double ana_auto_after = 0;   // the menus' clock before which no automatic analysis starts (a match just ended)
  // ---- [v3-voice] voice chat: the seats this device muted, for the room they were muted in ----
  uint8_t voice_muted = 0;
  std::string voice_room;
  // [v3-voice2] RV-E3, ruling 75: this run's "Hep açık" when the toggle (both triggers, the toggle key, ZL+ZR) or the
  // Switch's HOME set it apart from the saved Ayarlar choice; never saved, nullopt = the saved choice. One per device
  // (ruling 77: any local player's toggle flips it). Ayarlar' own control and "Sesli sohbet" off drop it.
  std::optional<bool> open_mic_override;
  // [3.6 MIK-TEST] Ayarlar > Sesli sohbet's microphone test (voice/mic_test.h): the player's request and its "Kendimi duyayım" box.
  // Never saved; dropped when the board is left (any screen change), voice goes off or a match starts (mic_test_drop).
  bool mic_test = false;
  bool mic_test_listen = false;

  // ---- session ----
  bool session_active = false;
  MatchKind match_kind = MatchKind::Single;
  double boot_started_s = 0;
  bool start_requested = false;
  int launched_slot = 0;

  // ---- automation ----
  AppRequests req;
  mutable std::mutex mu;   // commands + events (thread-safe API)
  std::vector<std::string> commands;
  std::vector<AutoEvent> events;
  std::vector<UiTextOverride> overrides;
  std::vector<UiDebugCmd> debug_cmds;
  uint32_t serial = 0;
  bool auto_hosted = false;
  int auto_starts_done = 0;
  double auto_last_start = -1e9;
  double auto_launched_at = -1;
  bool auto_quit_sent = false;
  double auto_last_poll = -1e9;
  double last_cmd_poll = -1e9;
  std::vector<std::string> reported_servers;
  double reported_hint_at = -1;
  bool exit_handled = false;
  std::string crash_marker;

  // [E-FREEBIOS] ruling 283: no real DS BIOS any more (track D's folder search and the Kurulum's bios7/bios9 rows are
  // gone); every session runs the built-in FreeBIOS with the generated firmware, the identity is probed once at start
  bool identity_probed = false;
  std::string identity_line;   // [3.7 X-ARAC, A-051] written at the first tick: the desktop opens its log file after this machine is built

  // ---- [v3-pub] the first-run Kurulum (app_api.h 7c): own ROM, built-in FreeBIOS, generated firmware ----
  bool setup_on = false;                // a v3 build (AppConfig::v3_setup): Kurulum replaces rom/
  bool setup_first_run = false;         // Kurulum must be finished before anything else (no "Geri")
  SetupModel setup;
  // ---- [v3-upscale] display filter (Ayarlar > Ekran "Görüntü filtresi") ----
  UiText filter_note;                   // the last check / watchdog result
  bool filter_note_warn = false;
  bool display_docked = false;          // the Switch: the docked mode's setting is the current one

  std::string& filter_setting() { return display_docked ? settings.display_filter_docked : settings.display_filter; }
  DisplayFilter current_filter() const {
    DisplayFilter f = DisplayFilter::Standard;
    display_filter_from_string(display_docked ? settings.display_filter_docked : settings.display_filter, &f);
    return f;
  }

  PlatformServices& platform() { return svc.platform ? *svc.platform : *own_platform; }
  const PlatformServices& platform() const { return svc.platform ? *svc.platform : *own_platform; }
  Os os() const { return cfg.os; }
  // [v3 T1] ruling 69 seams (plan F3/F4): who may host, one rule for the guards (host_lan, host_internet) and the
  // snapshot's platform flags. With console_inet_host false and the stock relay child this is exactly the old rule: a
  // desktop hosts both kinds, the Switch and the PS4 neither.
  // [AND-OS] an Android device is treated like a console here: no relay child process (an app cannot spawn one), a LAN room only
  // through an in-process server object (AND-9) and the internet "Oda Kur" only with console_inet_host.
  bool console_os() const { return os() == Os::Switch || os() == Os::Ps4 || is_mobile_os(os()); }   // [IOS-OS] iOS too: an app cannot spawn a relay child
  // [AND-OS] rulings s24 and s49 kept Parti Modu and Tek Oyunculu away from Android. [PARTY-MOB] owner, 16 Nov 2026 (ruling 175, s63):
  // they are back. Every platform plays locally; the one place to close the entries again, should a platform ever need it.
  bool local_play_ok() const { return true; }

  // ---- [PARTY-MOB] mobile (Android now; iOS with IOS-OS): the size class decides what the local play may be ----
  // A mobile platform: a phone plays Party Mode as ONE local player (touch or one pad); a tablet takes more players from Bluetooth pads
  // (rulings 173, 175; who is P1: ruling 450, below). Phone / tablet is the window's shorter side in dp (< 600 phone: the rule of
  // ui::mobile_class, MUI-1), handed over by the host through AppMachine::set_size_class. Before the first call the device counts
  // as a phone (the safe side: no second local player).
  bool mobile_os() const { return is_mobile_os(os()); }   // [IOS-OS]
  bool tablet_class = false;
  bool phone_one_player() const { return mobile_os() && !tablet_class; }
  // ---- [3.7 Q-TABLETKOL] ruling 450: who plays player 1. The one place: the board, the room, the match, the layout (UiInputInfo::touch_p1) and
  // the written input config all ask here. A desktop / console: the first pad, as ever. A phone or tablet: the first connected pad that is no
  // guest's; none, or the player chose touch on the board (PartyMember::touch_swap): touch. A match with guests keeps what it was launched with:
  // the session has P1's and the guests' pads by name (session/party.cpp assign_pads).
  struct LocalSeats {
    bool on = false;
    bool touch = false;                       // launched with touch as P1: stays so until the match ends
    int guests = 0;
    PadInfo p1;                               // launched with this pad as P1
    std::optional<decltype(PadInfo::id)> p1_id;   // P1's pad now; none = it is unplugged, touch plays
    PadBindings map;                          // P1's button map in the session
  } seats;
  bool seats_live() const { return seats.on && session_active; }
  TouchMode touch_mode() const { return TouchMode(std::clamp(settings.touch_mode, 0, 2)); }
  const PadInfo* p1_candidate() const {
    if (!mobile_os()) return pads.empty() ? nullptr : &pads.front();
    if (session_active && !seats.on) return pads.empty() ? nullptr : &pads.front();   // a match without guests: any pad is P1's
    if (!seats_live() && touch_mode() != TouchMode::Off &&
        std::any_of(party.begin(), party.end(), [](const PartyMember& x) { return x.touch_swap; })) return nullptr;
    for (const PadInfo& p : pads)
      if (seats_live() ? (!seats.touch && seats.p1_id && *seats.p1_id == p.id) : !pad_is_member(p.id)) return &p;
    return nullptr;
  }
  bool touch_holds_p1() const { return mobile_os() && p1_candidate() == nullptr; }
  // true: P1 is the touch controller here. Always false off a mobile platform.
  bool touch_p1_local() const {
    return mobile_os() && !ui_pad_plays_p1_for(touch_mode(), static_cast<int>(pads.size()), touch_holds_p1(), MatchKind::Room);
  }
  // P1's pad (nullptr: none, or touch plays P1)
  const PadInfo* p1_pad() const { return touch_p1_local() ? nullptr : p1_candidate(); }
  // a pad came or left during a match with guests: P1's own pad gives P1 to touch when it leaves and takes it back when it returns; another pad
  // does not (it may be a guest's that was away). The count: the session seats the guests first, so P1 has one only when there is one left over.
  void seats_follow(std::optional<decltype(PadInfo::id)> came) {
    if (!seats_live() || seats.touch) return;
    if (seats.p1_id && std::any_of(pads.begin(), pads.end(), [&](const PadInfo& p) { return p.id == *seats.p1_id; })) return;
    seats.p1_id.reset();
    if (static_cast<int>(pads.size()) <= seats.guests) return;
    const PadInfo& w = seats.p1;
    for (const PadInfo& p : pads) {
      const bool fits = seats.guests == 0 || (!w.path.empty() && w.path == p.path) || (!w.guid.empty() && w.guid == p.guid) ||
                        (w.path.empty() && w.guid.empty() && w.name == p.name);
      if (!fits || pad_is_member(p.id)) continue;
      if (!seats.p1_id || (came && p.id == *came)) seats.p1_id = p.id;   // two of one make: the one that just came
    }
  }
  // Kapalı has no touch controller: when only guests have a pad, one of them is P1's (a pad that stepped aside for touch first)
  void p1_needs_a_pad() {
    if (!mobile_os() || session_active || touch_mode() != TouchMode::Off || pads.empty() || p1_pad() != nullptr) return;
    size_t at = 0;
    for (size_t i = party.size(); i-- > 1;)
      if (party[i].pad_id && (at == 0 || party[i].touch_swap || !party[at].touch_swap)) at = i;
    if (at == 0) return;
    guest_names_leave(at);
    party.erase(party.begin() + static_cast<long>(at));
    if (ge.open && static_cast<int>(at) <= ge.seat) guest_entry_close("gone");
    if (party_room && in_lobby()) party_resync = true;
    event("party_leave", "{\"player\":" + std::to_string(at + 1) + ",\"why\":\"p1_pad\"}");
  }
  // the board's next free card (ui PartyJoin) and what a tap on it does on a tablet
  PartyJoin party_join() const {
    if (!mobile_os() || std::any_of(pads.begin(), pads.end(), [&](const PadInfo& p) { return pad_is_unused(p); })) return PartyJoin::Press;
    return touch_mode() == TouchMode::Auto && p1_pad() != nullptr ? PartyJoin::Touch : PartyJoin::None;
  }
  void party_card_tap() {
    const PartyJoin j = party_join();
    if (j == PartyJoin::None || party.size() >= 8) {
      event("local_play_refused", "{\"why\":\"no_pad\",\"kind\":\"party_add\"}");
      return;
    }
    const PadInfo* p = p1_pad();
    if (j == PartyJoin::Press) p = &*std::find_if(pads.begin(), pads.end(), [&](const PadInfo& x) { return pad_is_unused(x); });
    PartyMember pm;
    pm.pad_id = p->id;
    pm.pad_name = p->name;
    pm.pad_path = p->path;
    pm.pad_guid = p->guid;
    pm.pad_index = p->index;
    pm.touch_swap = j == PartyJoin::Touch;
    party.push_back(std::move(pm));
    event("party_join", "{\"player\":" + std::to_string(party.size()) + ",\"pad\":" + jstr(party.back().pad_name) + ",\"via\":\"card\",\"touch_p1\":" + (j == PartyJoin::Touch ? "true" : "false") + "}");
  }
  // the pad P1's Kontroller page is about
  const PadInfo* p1_page_pad() const { return mobile_os() && tablet_class ? p1_pad() : (pads.empty() ? nullptr : &pads.front()); }
  bool is_p1_pad(decltype(PadInfo::id) id) const {
    const PadInfo* p = p1_pad();
    return p != nullptr && p->id == id;
  }
  bool can_host_internet() const { return !console_os() || cfg.console_inet_host; }
  // [v3.1 LCAP] the "Oda kur" stepper's ceiling (L 2..9; the setting's 0 = the default 83 ms)
  // [3.6 C-PAY-ODA] CreateRoom's cush: a number for 0 | 1 | 2 | 4, nothing for "Oyuncu" (the default line, byte for byte)
  static std::optional<int> cush_wire_of(int choice) {
    return room_cush_choice(choice) == kRoomCushPlayer ? std::nullopt : std::optional<int>(room_cush_choice(choice));
  }
  // [3.6 C-PAY-ODA] the room's "Yetişme payı" as this device sees it: kRoomCushPlayer outside a room, in a room left at
  // "Oyuncu" and on a server without the field
  int room_cush_now() const {
    const std::optional<LobbySnapshot> snap = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    // [3.7 X-GIRIS H-222] a player without a lobby seat (a newcomer, a player back after an app restart or a kick): the room's number
    // comes with its registration's answer (SpectView.cush; a server before 3.7 does not say it: its own setting, as before)
    if (!snap && sp.on && (sp.rejoin || sp.take)) return sp.cush;
    if (!snap || !snap->room.lcap || !snap->room.lcap->cush) return kRoomCushPlayer;
    return room_cush_choice(*snap->room.lcap->cush);
  }
  int cush_in_force_now() const { return cushion_in_force(settings.late_cushion_max, room_cush_now()); }
  // [3.6 C-PAY-ODA] once a frame: the cushion maximum in force follows the room (a number) or this device's own setting
  // ("Oyuncu", no room, an older server); the host applies it like a Gelişmiş change (AppRequests::late_cushion_max)
  int room_cush_seen = kRoomCushPlayer;
  void room_cush_step() {
    const int room = room_cush_now();
    if (room == room_cush_seen) return;
    room_cush_seen = room;
    req.late_cushion_max = cush_in_force_now();
    log("[cush] room " + (room == kRoomCushPlayer ? std::string("Oyuncu") : std::to_string(room)) + ", in force " +
        std::to_string(*req.late_cushion_max) + " (own " + std::to_string(late_cushion_max_choice(settings.late_cushion_max)) + ")");
    event("room_cush", "{\"room\":" + (room == kRoomCushPlayer ? std::string("null") : std::to_string(room)) + ",\"in_force\":" +
                           std::to_string(*req.late_cushion_max) + "}");
  }
  // [3.6 TURBO-BOMBA] the room's turbo bomb key as this device sees it: 1..4 in a room that has it on, 0 everywhere else (no room, a
  // room with turbo off, an older server without the field)
  int room_turbo_now() const {
    const std::optional<LobbySnapshot> snap = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    if (!snap || !snap->room.lcap || !snap->room.lcap->turbo) return 0;
    return turbo_choice(*snap->room.lcap->turbo);
  }
  // [3.6 TURBO-BOMBA] CreateRoom's turbo: a number for on, nothing for off (the default line, byte for byte)
  // [3.7 M-PARTI2] the turbo of a returning player's / a newcomer's seat (AppMachine::bomb_turbo_in_force)
  int seat_turbo_now() const {
    if (sp.turbo > 0) return sp.turbo;
    const std::optional<LobbySnapshot> snap = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    if (!snap || !snap->in_session || snap->room_id.empty() || snap->room_id != sp.room_id) return 0;
    return room_turbo_now();
  }
  static std::optional<int> turbo_wire_of(int choice) { return turbo_choice(choice) == 0 ? std::nullopt : std::optional<int>(turbo_choice(choice)); }
  // [3.6 TURBO-BOMBA] once a frame: a change of the room's turbo is logged and raised as an event (the app's evidence; the hosts read
  // bomb_turbo_in_force() every frame)
  int room_turbo_seen = 0;
  void room_turbo_step() {
    const int room = room_turbo_now();
    if (room == room_turbo_seen) return;
    room_turbo_seen = room;
    log("[turbo] room " + (room == 0 ? std::string("off") : std::to_string(room) + " frames"));
    event("room_turbo", "{\"room\":" + std::to_string(room) + "}");
  }
  int lcap_pick() const { return settings.room_lcap >= kLcapMin && settings.room_lcap <= kLcapMax ? settings.room_lcap : kLcapDefault; }
  // a desktop: the child process (a rig without a relay service still creates the room, as before); a console: only with
  // an in-process server object that says it is available (none today: make_relay_child() is the null object there)
  bool can_host_lan() const {
    if (!console_os()) return RelayChild::supported();
    return svc.relay != nullptr && svc.relay->available();
  }
  Lang lang() const { return settings.language == "en" ? Lang::En : Lang::Tr; }
  double now() const { return svc.platform ? svc.platform->now_s() : mono_s(); }

  // [v3 T2] ruling 69 F2: what this device can do in a room (plan §3 F2, F3): parent = a desktop or a console with
  // console_inet_host, lan_server = can_host_lan() with the port its server would use, hostmig = this app takes host
  // migration. None at all with hostmig off (the T1 requests, byte for byte).
  std::optional<SeatCaps> my_caps() const {
    if (!hostmig) return std::nullopt;
    SeatCaps c;
    c.parent = can_host_internet();
    c.lan_server = can_host_lan();
    if (c.lan_server) c.lan_port = lan_server_port > 0 ? lan_server_port : lobby_port;
    c.hostmig = true;
    return c;
  }
  // the room has host migration: this app takes it and the server lists caps (only rooms whose creator asked for it)
  bool room_hostmig(const RoomDetail& r) const {
    return hostmig && std::any_of(r.players.begin(), r.players.end(), [](const LobbyPlayer& p) { return p.caps.has_value(); });
  }
  static int real_seats(const RoomDetail& r) {
    return static_cast<int>(std::count_if(r.players.begin(), r.players.end(), [](const LobbyPlayer& p) { return !p.owner_slot; }));
  }
  static const LobbyPlayer* seat(const RoomDetail& r, int slot) {
    for (const auto& p : r.players) {
      if (p.slot == slot) return &p;
    }
    return nullptr;
  }
  // the seat that holds the running match's PARENT ticket (the lobby's match info; the owner when there is none)
  static int match_parent_slot(const RoomDetail& r) {
    if (r.match) return r.match->parent_slot;
    for (const auto& p : r.players) {
      if (p.is_host) return p.slot;
    }
    return -1;
  }

  // ---------------------------------------------------------------- bookkeeping
  void log(const std::string& line) {
    log_lines.push_back(line);
    if (log_lines.size() > 250) log_lines.erase(log_lines.begin(), log_lines.begin() + static_cast<long>(log_lines.size() - 250));
  }

  // [3.7 N-DONUS] also into the log file on disk (stderr, as the session's [spect] lines): log() alone reaches only the
  // Gelişmiş screen's ring, and a player's app20.log after a game night did not say why its match had ended
  void log_file(const std::string& line) {
    log(line);
    std::fprintf(stderr, "%s\n", line.c_str());
  }

  void event(const std::string& name, const std::string& detail_json = "{}") {
    // [3.5 REJOIN-SW] the return's steps reach the app log too (the events alone go to the automation status file and a ring: on
    // the 30 Nov console session "no rejoin line in the log" proved nothing). Never the key: no event detail carries it.
    if (name.rfind("rejoin_", 0) == 0 || name == "spectate_failed") log("[app] " + name + " " + detail_json);
    AutoEvent e{wall_unix_s(), name, detail_json};
    if (autocfg.status_path) append_line(*autocfg.status_path, auto_event_line(e));
    std::lock_guard<std::mutex> lock(mu);
    events.push_back(std::move(e));
    if (events.size() > 2000) events.erase(events.begin(), events.begin() + 1000);
  }

  void toast(const UiText& t, ToastKind k = ToastKind::Info) {
    UiToast u;
    u.id = next_toast_id++;
    u.text = t;
    u.kind = k;
    toasts.push_back(u);
    if (toasts.size() > 6) toasts.erase(toasts.begin());
  }

  // [CILA-UI, B11-R4] a toast that is not stacked again while the same one is still up (a held or repeated press): its time restarts
  void toast_once(const UiText& t, ToastKind k = ToastKind::Info) {
    for (UiToast& u : toasts) {
      if (u.kind == k && u.text.tr == t.tr && u.text.en == t.en) {
        u.age_s = 0;
        return;
      }
    }
    toast(t, k);
  }

  void report(ProblemCode code, const std::string& detail) {
    log(std::string("[problem] ") + problem_code(code) + ": " + detail);
    event("problem", "{\"code\":" + jstr(problem_code(code)) + ",\"detail\":" + jstr(detail) + "}");
    std::string own, room_id;
    if (code == ProblemCode::BuildMismatch) own = cfg.short_identity.empty() ? "?" : cfg.short_identity;
    problem = make_problem(code, os(), detail, own, room_id);
  }

  void clear_problem() { problem.reset(); }

  // [v3-voice2] ruling 75: the host's "Hep açık" toggle (both triggers ~0.5 s, the toggle key, the Switch's ZL+ZR and
  // its HOME-off) and `voice openmic`, with a toast that says what the microphone does now. RV-E3 (ruling 75 "off again
  // in a new session unless the player chose it in Ayarlar"): it acts on this run only (open_mic_override); the saved
  // Bas-konuş | Hep açık changes only by Ayarlar' control (SetVoiceAlwaysOn), so a new start begins from that choice.
  void toggle_open_mic(bool open) {
    if (!cfg.voice_available || !settings.voice_enabled) return;
    if (open == settings.voice_always_on) open_mic_override.reset();   // back to the saved choice
    else open_mic_override = open;
    toast(open ? UiText("Mikrofon hep açık: konuşunca odadakiler duyar.", "Microphone always on: the room hears you when you speak.")
               : UiText("Bas-konuş: tuşu basılı tutunca duyarlar.", "Push-to-talk: they hear you while you hold the key."),
          open ? ToastKind::Good : ToastKind::Info);
    event("voice_open_mic", std::string("{\"open\":") + (open ? "true" : "false") + ",\"saved\":" +
                                (settings.voice_always_on ? "true" : "false") + "}");
  }

  // the "Hep açık" in effect now: the saved choice unless this run's toggle / HOME set it apart (RV-E3)
  bool always_on_now() const { return open_mic_override.value_or(settings.voice_always_on); }

  // [3.6 MIK-TEST] the microphone test: asked only on Sesli sohbet with voice on, outside a room and a match (the host stops it for
  // those too: voice/mic_test.h mic_test_state); a new test starts with "Kendimi duyayım" off
  void mic_test_set(bool on, const char* why) {
    const bool ok = on && cfg.voice_available && settings.voice_enabled && state == AppState::Voice && !session_active &&
                    !(svc.lobby && svc.lobby->snapshot());
    if (ok == mic_test && (ok || !mic_test_listen)) return;
    mic_test = ok;
    mic_test_listen = false;
    event("voice_mic_test", std::string("{\"on\":") + (ok ? "true" : "false") + ",\"why\":" + jstr(why) + "}");
  }
  void mic_test_drop(const char* why) {
    if (mic_test || mic_test_listen) mic_test_set(false, why);
  }
  void mic_test_listen_set(bool on) {
    const bool v = on && mic_test;
    if (v == mic_test_listen) return;
    mic_test_listen = v;
    event("voice_mic_test_listen", std::string("{\"on\":") + (v ? "true" : "false") + "}");
  }

  void save_now() {
    if (!storage) return;
    const std::string j = settings_to_json(settings);
    if (j == saved_json) return;
    std::string err;
    if (!save_settings(dirs.settings, settings, &err)) log("[app] settings not saved: " + err);
    saved_json = j;   // also on failure (read-only folder): no retry loop
  }

  void post_result(std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(job_mu);
    job_results.push_back(std::move(fn));
  }

  bool in_lobby() const { return svc.lobby && svc.lobby->snapshot().has_value(); }

  bool lobby_busy(const std::string& tag) const { return svc.lobby && svc.lobby->busy(tag); }

  std::string inet_addr() const { return internet_addr(settings, env, kDefaultLobbyPort); }

  bool is_internet(const std::string& addr) const {
    const std::string a = inet_addr();
    return !a.empty() && a == addr;
  }

  // ---------------------------------------------------------------- the room identity
  // [E-FREEBIOS] the identity a room of this build presents: the built-in FreeBIOS and the generated firmware on every
  // station, so it is probed once (at start) and never follows a file again
  void probe_identity() {
    if (identity_probed || !cfg.identity_probe) return;
    identity_probed = true;
    std::string sid, lid;
    bool rjit = cfg.jit_available;
    if (cfg.identity_probe(&sid, &lid, &rjit)) {
      cfg.short_identity = sid;
      cfg.long_identity = lid;
      cfg.jit_available = rjit;
      sim_to_lobby();   // [REPLAY-SIMID]
      identity_line = "[app] identity " + sid + " (FreeBIOS, generated firmware)" + kAppWmLayerLog;   // tick() writes it
    }
  }

  // [v3-pub] the Kurulum rows checked again. [round 2, F2] When the remembered ROM is not right any more, its stamp is
  // withdrawn and the settings forget it at once, so the next start (or Devam) reads the file in full.
  void setup_refresh(bool full) {
    setup.refresh(full);
    if (setup.stamp_withdrawn()) {
      setup.store(settings);
      save_now();
      log("[setup] ROM stamp withdrawn: the remembered ROM is not right now, the next check reads it in full");
    }
  }

  // [v3-pub] before anything that starts a session or enters a room: the game file must still be there and right (by
  // its stamp); otherwise Kurulum opens with the reason on the row. True = refused.
  bool setup_blocks(const std::string& what) {
    if (!setup_on) return false;
    setup_refresh(false);
    if (setup.ready()) return false;
    log("[setup] " + what + " refused: the Kurulum files are not ready");
    event("setup_needed", "{\"for\":" + jstr(what) + ",\"setup\":" + setup.json() + "}");
    setup_first_run = true;
    back_stack.clear();
    go(AppState::Setup);
    return true;
  }

  void setup_event() { event("setup", setup.json()); }

  // [v3 app polish, V2-2] the session refused the Kurulum's ROM ("rom_unknown": not the accepted image by SHA-1). It
  // changed since it was accepted with its size and time kept, so the stamp vouched for it. Now it is read in full: its
  // row says what is wrong and the stamp goes (F2, the settings forget it at once); a room is left; Kurulum opens as for
  // files that went away.
  void setup_rom_refused(const std::string& why) {
    log("[setup] the session refused the ROM (" + why + "): reading it in full");
    setup_refresh(true);
    if (in_lobby()) leave_room();
    event("setup_needed", "{\"for\":\"rom_unknown\",\"setup\":" + setup.json() + "}");
    setup_first_run = true;
    back_stack.clear();
    go(AppState::Setup);
  }


  // ---------------------------------------------------------------- [v22-party] V22 online party
  int party_room_wanted() const { return party_room && party.size() >= 2 ? static_cast<int>(party.size()) - 1 : 0; }
  bool party_room_pending() const { return party_room_expect >= 0; }
  // the names the room shows: P1 = the player's name, P2.. as on the Parti board
  std::string party_display_name(size_t i) const {
    if (i == 0) {
      const std::string n = utf8::trim(settings.player_name);
      return n.empty() ? std::string("Bomber1") : n;
    }
    const std::string g = guest_custom(i);   // [3.5 YEREL-AD]
    return g.empty() ? "Oyuncu " + std::to_string(i + 1) : g;
  }

  // ---------------------------------------------------------------- [3.5 SEC-8] private rooms and the host kick
  // The Oda Kur panel's "Özel oda" toggle, the join-code card (opened when a JoinRoom names a private room or the server refused the
  // code; the card holds the room it asks for) and whether the room this device sits in is private (it made it so, or joined it with a
  // code). The code itself is never kept here: the host reads it from the lobby snapshot, a joiner types it into the card once.
  bool create_private = [] {   // BLT2_AUTO_PRIVATE=1: the gates' hosts make private rooms (a test hook)
    const char* v = std::getenv("BLT2_AUTO_PRIVATE");
    return v != nullptr && *v != '\0' && *v != '0';
  }();
  struct JoinCodeCard {
    bool open = false;
    std::string room_id, addr;
    int players = 0;
    int error = 0;          // 0 none, 1 wrong, 2 throttled
    bool busy = false;
    bool sent = false;      // a code went out with this card (the join that follows makes the room private for us)
    int mode = 0;           // 0 = a join, 1 = "İzle" (watch), 2 = "Katıl / Yerine geç" on a running match (the spectator lane's take)
    uint32_t serial = 0;
  };
  std::optional<std::string> spect_code;   // the code of the watch / take request on its way (consumed by spect_room_verb)
  bool take_plain_next = false;   // [DURUM-YOLLAR] the next take registration goes without "seed" (the room had no transfer)
  JoinCodeCard jc;
  bool room_is_private = false;
  bool room_known_private(const std::string& server_addr, const std::string& room_id) const {
    if (svc.lan) {
      for (const auto& sv : svc.lan->snapshot().servers) {
        if (sv.addr != server_addr) continue;
        for (const auto& r : sv.rooms)
          if (r.room_id == room_id) return r.is_private();
      }
    }
    if (inet) {
      for (const auto& r : inet->state().rooms)
        if (r.room_id == room_id) return r.is_private();
    }
    for (const auto& r : manual_rooms)
      if (r.room_id == room_id) return r.is_private();
    return false;
  }
  static std::string norm_join_code(const std::string& raw) {   // as the servers read it: letters and digits, upper case, at most 16
    std::string o;
    for (unsigned char c : raw) {
      if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 'a' + 'A');
      if (((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) && o.size() < 16) o.push_back(static_cast<char>(c));
    }
    return o;
  }
  void join_code_open(const std::string& addr, const std::string& room_id, int players, int error, int mode = 0) {
    jc.open = true;
    jc.mode = mode;
    jc.room_id = room_id;
    jc.addr = addr;
    jc.players = players;
    jc.error = error;
    jc.busy = false;
    jc.sent = false;
    jc.serial += 1;
    event("join_code_open", "{\"room\":" + jstr(room_id) + ",\"error\":" + std::to_string(error) + "}");
  }
  void join_code_close(const char* why) {
    if (!jc.open) return;
    jc.open = false;
    jc.busy = false;
    event("join_code_close", std::string("{\"why\":") + jstr(why) + "}");
  }
  void join_code_submit(const std::string& raw) {
    if (!jc.open || jc.busy || in_lobby()) return;
    const std::string code = norm_join_code(raw);
    if (code.empty()) return;
    if (jc.mode != 0) {   // a watch / take of a private room: the code rides on the spectator lane's request (spect_room_verb)
      const int mode = jc.mode;
      const std::string room = jc.room_id, addr = jc.addr;
      spect_code = code;
      join_code_close("submitted");
      if (mode == 1) spect_ui_open(room, addr);
      else take_room_verb(room, addr);
      return;
    }
    jc.busy = true;
    jc.error = 0;
    jc.sent = true;
    room_code = code;   // [3.7 X-GIRIS] (memory only)
    if (!join(jc.addr, jc.room_id, jc.players, code)) {   // refused before sending (the Kurulum rule): the card is as it was
      jc.busy = false;
      jc.sent = false;
    }
  }
  void kick_seat(int slot) {
    if (!svc.lobby || !in_lobby() || rh.active) return;
    const auto snap = svc.lobby->snapshot();
    if (!snap || slot < 0 || slot >= kMaxPlayers || slot == snap->slot) return;
    bool host = false;
    for (const auto& p : snap->room.players) host = host || (p.slot == snap->slot && p.is_host);
    if (!host) return;
    event("kick_sent", "{\"slot\":" + std::to_string(slot) + "}");
    svc.lobby->kick_seat(slot);
  }

  // ---------------------------------------------------------------- [3.5 ODA-YETKI] the owner closes the room or hands it on
  // Rulings 213 and 214: in an internet room whose server takes them (RoomDetail::owner_ops; a dedicated relay with --owner-ops on) the
  // owner may close the room for everybody (the room screen and, during a game, the Tab menu) and hand it to another player (the room
  // screen, outside a game). LAN rooms keep ruling 210 (the room's own device leaving closes it) and never offer these. The server
  // checks the owner and the target again; the app only hides what would be refused.
  bool owner_ops_here() const {
    if (!svc.lobby || sp.on || rh.active || room_mode != RoomMode::Internet) return false;
    const auto snap = svc.lobby->snapshot();
    if (!snap || !snap->room.owner_ops) return false;
    for (const auto& p : snap->room.players)
      if (p.slot == snap->slot) return p.is_host;
    return false;
  }
  // a seat the owner may hand the room to: another real player of the room (not a local guest), whose device may lead a match (its
  // caps, in a room with host migration), not gone in the running match; the server also wants it to have polled in the last 6 s
  static bool can_own_seat(const LobbyPlayer& p, int my_slot) {
    if (p.slot == my_slot || p.owner_slot || p.is_host) return false;
    if (p.caps && !p.caps->parent) return false;
    return p.net_state.value_or("") != "gone";
  }
  void close_room_owner() {
    if (!owner_ops_here()) return;
    const auto snap = svc.lobby->snapshot();
    event("room_close_sent", "{\"room\":" + jstr(snap->room_id) + ",\"in_game\":" + (is_session_state(state) ? "true" : "false") + "}");
    if (is_session_state(state)) end_session(match_kind == MatchKind::Room);   // the game ends here; CloseRoom ends it for the others
    leave_room(true);
  }
  void transfer_owner(int slot) {
    if (!owner_ops_here() || is_session_state(state) || session_active) return;
    const auto snap = svc.lobby->snapshot();
    if (snap->room.in_game || slot < 0 || slot >= kMaxPlayers) return;
    const LobbyPlayer* t = seat(snap->room, slot);
    if (!t || !can_own_seat(*t, snap->slot)) return;
    event("transfer_sent", "{\"slot\":" + std::to_string(slot) + "}");
    svc.lobby->transfer_host(slot);
  }

  // ---------------------------------------------------------------- [3.5 YEREL-AD] the local guests' names
  // The name of the guest at party index `i` (1..7 = P2..P8) as the player typed it, trimmed; "" = none set ("Oyuncu N").
  std::string guest_custom(size_t i) const {
    if (i < 1 || i > 7 || i - 1 >= settings.guest_names.size()) return std::string();
    return utf8::trim(settings.guest_names[i - 1]);
  }
  // the name the game gets for that seat: the ASCII form of the name (player 1's rule, runner_name); the default "Oyuncu N" is
  // already ASCII and passes through byte for byte
  std::string guest_game_name(size_t i) const { return runner_name(party_display_name(i), static_cast<int>(i)); }
  // [3.7 M-PARTI2 YA-2] the guest at party index `i` leaves (call BEFORE party.erase): the guests after it move up one seat and
  // their names move with them; the leaver's name goes to the first seat after them, so a pad that joins again right away gets
  // its own name back. Before 3.7 the names stayed on the seats (P2's pad out: P3 then showed P2's name). Saved at once.
  void guest_names_leave(size_t i) { guest_names_leave(i, party.size()); }
  void guest_names_leave(size_t i, size_t n) {   // n = the size of the party the guest leaves
    if (i < 1 || i + 1 >= n) return;   // the last guest (or none): nothing moves
    if (settings.guest_names.size() < 7) settings.guest_names.resize(7);
    const auto b = settings.guest_names.begin();
    std::rotate(b + static_cast<long>(i - 1), b + static_cast<long>(i), b + static_cast<long>(n - 1));
    save_now();
  }
  // The sheet "Adı değiştir" (app-owned: a guest's pad opens it too). `seat` = party index.
  struct GuestEntry {
    bool open = false;
    int seat = 1;
    bool room = false;
    std::optional<decltype(PadInfo::id)> pad;   // the guest's own pad: its A / start confirms, B cancels
    uint32_t confirm_serial = 0;
    uint32_t type_serial = 0;   // [3.7 X-KONSOL H-031] a console: its A opens the system keyboard on the sheet's field
  };
  GuestEntry ge;
  std::optional<std::vector<std::string>> guest_names_prev;   // a rename sent to a room: what the refusal gives back
  bool room_running() const {   // the lobby says a match runs (the relay room is in game)
    const std::optional<LobbySnapshot> snap = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    return snap && snap->room.in_game;
  }
  bool guest_entry_offered() const {
    return (cfg.os != Os::Ps4 || cfg.ps4_text_entry) && !session_active && !phone_one_player() && local_play_ok() &&   // [3.5 PS4-KLAVYE]
           ((state == AppState::Party) || (state == AppState::Room && room_edit_context() && !room_running()));
  }
  void guest_entry_open(size_t seat, bool room, std::optional<decltype(PadInfo::id)> pad) {
    if (seat < 1 || seat >= party.size() || seat > 7 || !guest_entry_offered()) return;
    if (ge.open) return;
    ge.open = true;
    ge.seat = static_cast<int>(seat);
    ge.room = room;
    ge.pad = pad;
    add_override("guest_name", guest_custom(seat));   // the field starts with the name the seat has now
    event("guest_name_open", "{\"seat\":" + std::to_string(seat + 1) + ",\"room\":" + (room ? "true" : "false") + ",\"pad\":" + (pad ? "true" : "false") + "}");
  }
  void guest_entry_close(const char* why) {
    if (!ge.open) return;
    ge.open = false;
    ge.pad.reset();
    event("guest_name_close", std::string("{\"why\":") + jstr(why) + "}");
  }
  // sets the name of the guest at party index `seat` ("" = back to "Oyuncu N") and, in a room, sends the new list. Returns false
  // when nothing changed (a refusal keeps the old name).
  bool guest_name_set(size_t seat, const std::string& raw, const char* via) {
    if (seat < 1 || seat > 7 || seat >= party.size()) return false;
    const std::string clean = utf8::trim(utf8::take_chars(raw, 10));   // the length rule of player 1's name (SetPlayerName)
    if (session_active || room_running()) {
      event("guest_name_refused", "{\"why\":\"match\"}");   // a match runs: the emulated state is never touched; the name applies from the next match
      return false;
    }
    if (guest_custom(seat) == clean) return true;
    const bool in_room = state == AppState::Room && party_room && in_lobby() && svc.lobby;
    if (in_room) {
      if (!room_edit_allowed(true)) {
        event("guest_name_refused", "{\"why\":\"busy\"}");
        return false;
      }
      party_prev = party;
      party_prev_room = party_room;
      guest_names_prev = settings.guest_names;
    }
    if (settings.guest_names.size() < 7) settings.guest_names.resize(7);
    settings.guest_names[seat - 1] = clean;
    save_now();
    event("guest_name", "{\"seat\":" + std::to_string(seat + 1) + ",\"name\":" + jstr(clean) + ",\"game\":" + jstr(guest_game_name(seat)) +
                            ",\"room\":" + (in_room ? "true" : "false") + ",\"via\":" + jstr(via) + "}");
    if (in_room) push_local_players(1);
    return true;
  }
  // a pad press while a guest sheet could be open or opened: true = consumed
  bool guest_entry_pad(const RawInput& e) {
    if (ge.open) {
      // [3.7 M-PARTI REV-YA-4] while a sheet is open (by the pencil or by a pad) no other pad joins, leaves or opens a sheet: the
      // seats stay as they were when it opened (a guest leaving before this seat would otherwise move the sheet onto another seat)
      if (!ge.pad || *ge.pad != e.pad.id) return true;
      // [3.7 X-KONSOL H-031] on a console the name is typed on the system keyboard, which only the menus' pad could open: the guest's own A
      // opens it (its OK is the sheet's Tamam); start still confirms the name as it stands. Elsewhere there is a keyboard to type on
      const bool console = cfg.os == Os::Switch || cfg.os == Os::Ps4;
      if (console && e.button_name == "a") ++ge.type_serial;
      else if (e.button_name == "a" || e.button_name == "start") ++ge.confirm_serial;   // the sheet answers with GuestNameCommit(its text)
      else if (e.button_name == "b" || e.button_name == "back") guest_entry_close("pad_cancel");
      return true;
    }
    if (e.button_name != "y" || !guest_entry_offered()) return false;
    for (size_t i = 1; i < party.size(); ++i) {
      if (party[i].pad_id && *party[i].pad_id == e.pad.id) {
        guest_entry_open(i, state == AppState::Room, e.pad.id);
        return true;
      }
    }
    return false;
  }
  void party_room_reset() {
    party_room_sent = 0;
    party_room_seated = false;
    party_room_expect = -1;
    party_push_kind = 0;
    party_resync = false;
  }
  void party_room_off(const char* why) {
    if (!party_room) return;
    party_room = false;
    party_room_reset();
    event("party_room", std::string("{\"active\":false,\"why\":") + jstr(why) + "}");
  }
  // "Odaya katıl / Oda kur" -> LAN'da Oyna / İnternetten Oyna carrying the local players; Geri returns to the board
  void party_to_room(AppState target) {
    if (in_lobby() || session_active) return;
    if (party.size() < 2) {   // [PARTY-MOB] a phone's one player goes to the room screen as a plain player: no local players to carry
      if (!phone_one_player()) return;
      event("party_room", "{\"active\":false,\"solo\":true,\"mode\":" + jstr(target == AppState::Internet ? "internet" : "lan") + "}");
      go(target);
      back_stack.clear();
      back_stack.push_back(AppState::Party);
      return;
    }
    // no PARTY_INPUT seam in the PS4 runner (V22_PARTY_SEAM.md); [v3-r-app] V3-SWPARTY C1: the Switch only with its knob
    // (AppConfig::console_online_party; the automation verb `party_room` comes here too, so harnesses follow the knob)
    if (!local_play_ok()) return;   // [AND-OS]
    if ((os() == Os::Ps4 || os() == Os::Switch) && !cfg.console_online_party) return;   // [3.5 PS4-12] the PS4 with its knob too (parity with the Switch)
    party_room = true;
    party_room_reset();
    event("party_room", "{\"active\":true,\"mode\":" + jstr(target == AppState::Internet ? "internet" : "lan") +
                            ",\"local_players\":" + std::to_string(party.size() - 1) + "}");
    go(target);
    back_stack.clear();
    back_stack.push_back(AppState::Party);
  }
  // right after a create/join: the device's P2.. into the room (job "party"); refusals come back as Failed "party"
  void send_local_players() {
    const int n = party_room_wanted();
    if (n <= 0 || !svc.lobby) return;
    push_local_players(0);
  }
  // the full list of this device's local players (P2..; empty removes them all) to the server. kind: see party_push_kind.
  void push_local_players(int kind) {
    if (!svc.lobby) return;
    std::vector<LocalPlayerSpec> list;
    for (size_t i = 1; i < party.size() && i < static_cast<size_t>(kMaxPlayers); ++i) {
      LocalPlayerSpec p;
      // [3.7 M-PARTI2 S2-2, ruling 306] a guest without a typed name goes as "" (name and game name): every server (3.1+ relay,
      // lansrv, device room) then names it after the room seat it gets ("Oyuncu 4"), so the room list, the game, the name tags,
      // the results and the replays of every station show the seat's number; the Parti board keeps "Oyuncu 2". A typed name goes
      // as before (game_name: runner_name(name) by the service).
      p.name = guest_custom(i);
      list.push_back(p);
    }
    party_room_sent = static_cast<int>(list.size());
    party_room_seated = list.empty();
    party_room_expect = static_cast<int>(list.size());
    party_push_kind = kind;
    party_resync = false;
    svc.lobby->set_local_players(list);
    event("party_room_request", "{\"players\":" + std::to_string(party_room_sent) + (kind ? ",\"from_room\":true" : "") + "}");
  }

  // ---- [v3.1 B11] local players from the room screen: a button on an unused pad adds one, a minus (back) press on its pad or
  // the X on its card takes it out. The server takes the full list (SetLocalPlayers), refuses in a match, and says
  // "Odada yeterli yer yok." when the room is full; a refusal rolls the list back and stays in the room.
  bool room_edit_platform_ok() const {
    return local_play_ok() && !((os() == Os::Ps4 || os() == Os::Switch) && !cfg.console_online_party);   // as party_to_room
  }
  bool room_edit_context() const {
    return state == AppState::Room && !rh.active && !session_active && svc.lobby && in_lobby() && room_edit_platform_ok();
  }
  // true: the edit may go out now. Otherwise a toast with the server's own words says why (the server decides again).
  bool room_edit_allowed(bool say) {
    if (!room_edit_context()) return false;
    if (party_room_pending() || lobby_busy("party")) return false;   // the last change is still on its way
    const std::optional<LobbySnapshot> snap = svc.lobby->snapshot();
    if (!snap) return false;
    if (snap->room.in_game || start_requested || lobby_busy("start")) {
      if (say) toast_once(server_reply_text("Mac suruyor; yerel oyuncular mactan sonra eklenir."), ToastKind::Warn);   // [CILA-UI B11-R4] not once per press
      return false;
    }
    return true;
  }
  bool pad_is_member(decltype(PadInfo::id) id) const {
    return std::any_of(party.begin(), party.end(), [&](const PartyMember& x) { return x.pad_id && *x.pad_id == id; });
  }
  // a pad that is not P1's and plays nobody yet
  bool pad_is_unused(const PadInfo& p) const {
    return !is_p1_pad(p.id) && !pad_is_member(p.id);
  }
  void room_local_add(PartyMember pm, const std::string& why) {
    if (phone_one_player()) {   // [PARTY-MOB] ruling 175: a phone has one local player, in a room too
      event("local_play_refused", "{\"why\":\"phone\",\"kind\":\"room_local\"}");
      return;
    }
    if (!room_edit_allowed(true)) return;
    if (now() < local_edit_not_before) return;
    local_edit_not_before = now() + 1.0;
    if (party.size() >= static_cast<size_t>(kMaxPlayers)) return;
    const std::optional<LobbySnapshot> snap = svc.lobby->snapshot();
    if (!snap) return;
    if (static_cast<int>(snap->room.players.size()) >= snap->room.max_players) {   // the server would say the same
      toast_once(server_reply_text("Odada yeterli yer yok."), ToastKind::Warn);
      event("room_local_refused", "{\"why\":\"full\"}");
      return;
    }
    party_prev = party;
    party_prev_room = party_room;
    party.push_back(std::move(pm));
    party_room = true;
    event("party_join", "{\"player\":" + std::to_string(party.size()) + ",\"pad\":" + jstr(party.back().pad_name) + ",\"room\":true,\"via\":" + jstr(why) + "}");
    push_local_players(1);
  }
  void room_local_remove_index(size_t idx, const std::string& why) {
    if (idx < 1 || idx >= party.size() || !room_edit_allowed(true)) return;
    party_prev = party;
    party_prev_room = party_room;
    guest_names_prev = settings.guest_names;   // [3.7 M-PARTI2 YA-2] a refused change gives the names back with the party
    event("party_leave", "{\"player\":" + std::to_string(idx + 1) + ",\"room\":true,\"via\":" + jstr(why) + "}");
    guest_names_leave(idx);
    party.erase(party.begin() + static_cast<long>(idx));
    push_local_players(1);
  }
  // the X on a card: `slot` is the lobby slot of one of this device's local players (they sit in ascending slot order,
  // which is the order of party[1..], as the server hands the slots out)
  void room_local_remove_slot(int slot) {
    if (!room_edit_context()) return;
    const std::optional<LobbySnapshot> snap = svc.lobby->snapshot();
    if (!snap) return;
    std::vector<int> mine;
    for (const auto& p : snap->room.players)
      if (p.owner_slot && *p.owner_slot == snap->slot) mine.push_back(p.slot);
    std::sort(mine.begin(), mine.end());
    const auto it = std::find(mine.begin(), mine.end(), slot);
    if (it == mine.end()) return;
    room_local_remove_index(1 + static_cast<size_t>(it - mine.begin()), "card");
  }
  // a local player's pad went away (while in a room): tell the server the list is shorter now
  void room_local_resync() {
    if (!party_resync || !room_edit_context() || party_room_pending() || lobby_busy("party")) return;
    const std::optional<LobbySnapshot> snap = svc.lobby->snapshot();
    if (!snap || snap->room.in_game || start_requested) return;
    push_local_players(2);
  }
  // an unused pad is connected, the room has a seat and no match runs: the first free seat invites a button press
  bool room_local_add_hint(const LobbySnapshot& snap) const {
    if (phone_one_player() || !room_edit_context() || snap.room.in_game || start_requested || party_room_pending()) return false;
    if (static_cast<int>(snap.room.players.size()) >= snap.room.max_players || party.size() >= static_cast<size_t>(kMaxPlayers)) return false;
    return std::any_of(pads.begin(), pads.end(), [&](const PadInfo& p) { return pad_is_unused(p); });
  }
  // the party as the room was entered comes back when the room is left, so a room-screen change does not carry on to the
  // next room
  void party_restore_joined() {
    if (!party_joined_valid) return;
    party = party_joined;
    party_room = party_joined_room;
    party_joined_valid = false;
    party_joined.clear();
  }
  // [3.7 Q-TELEFON2, REV-TK-1; every system since 3.7 T-CILASON 6] a pad that goes away in a room leaves that kept party too, as it leaves the
  // board. It used to come back as a player nobody plays (the pad has a new id when it is plugged in again): touch stayed P1 by its old choice,
  // the pad moved no menu and its next press added one more player.
  void party_joined_pad_gone(decltype(PadInfo::id) id, bool was_member) {
    if (!party_joined_valid) return;
    for (size_t i = party_joined.size(); i-- > 1;) {
      if (!party_joined[i].pad_id || *party_joined[i].pad_id != id) continue;
      if (!was_member) guest_names_leave(i, party_joined.size());   // (else the names moved with the room's own list)
      party_joined.erase(party_joined.begin() + static_cast<long>(i));
    }
  }
  // the server refused them (or a launch left them out): the room is left and the card quotes the server
  void party_refused(const std::string& server_text) {
    event("party_refused", "{\"message\":" + jstr(server_text) + "}");
    log("[party] " + server_text);
    if (session_active) end_session(false);
    if (in_lobby()) leave_room();
    party_room_reset();
    report(ProblemCode::PartyRefused, server_text);
  }
  // the input config of a room launch with `n` local players (P1 + n-1 virtual), as the Y1 party writes it
  std::string write_party_input_config(int players, const char* why) {
    std::string path;
    if (!dirs.settings.empty()) path = (fs::u8path(dirs.settings).parent_path() / "input_config.json").u8string();
    std::vector<PartyMember> members(party.begin(), party.begin() + std::min<long>(static_cast<long>(party.size()), players));
    while (static_cast<int>(members.size()) < players) members.push_back(PartyMember{});
    std::vector<std::string> names;
    for (size_t i = 0; i < members.size(); ++i) names.push_back(i == 0 ? runner_name(settings.player_name, 0) : guest_game_name(i));   // [3.5 YEREL-AD] default "Oyuncu N": byte for byte as before
    // [v3-r-app] V3-SWPARTY C1: the Switch matches its identical pads by slot (Y1 local party and room party alike); the
    // desktop document is unchanged (match by path / GUID / name)
    // [PARTY-MOB] where touch plays P1, P1's pad.match names the touch controller by its name and its buttons are the controller's own
    // fixed map (the owner's pad rebinding is for real pads); the guests' pads come after it
    PadInfo touch_p1;
    PlayerPads cfg_pads = settings.pads;
    // [3.7 Q-TABLETKOL] one player (a return, a taken seat) has no guests: any pad is P1's
    const bool touch_first = players > 1 ? touch_p1_local() : mobile_os() && !ui_pad_plays_p1_for(touch_mode(), static_cast<int>(pads.size()), false, MatchKind::Room);
    const PadInfo* const p1 = touch_first ? nullptr : players > 1 ? p1_pad() : (pads.empty() ? nullptr : &pads.front());
    if (touch_first) {
      touch_p1.name = kTouchPadDeviceName;
      if (!cfg_pads.pads.empty()) {
        // the touch controller's buttons are SDL's A / B / X / Y / shoulders by LABEL (bomb = A, stop = B, Y = Y: the single-device map
        // sdl_controller_bit), not the positional map real pads use; the stick is the D-pad buttons
        PadBindings tb;
        tb.a = "a";
        tb.b = "b";
        tb.x = "x";
        tb.y = "y";
        tb.movement = "dpad";
        cfg_pads.pads[0] = tb;
      }
    }
    PadInfo first_pad = p1 != nullptr ? *p1 : touch_p1;
    seats = LocalSeats{};
    if (mobile_os() && tablet_class && (p1 != nullptr || players > 1)) {   // [3.7 Q-TABLETKOL] P1's pad may leave in the match: touch is its second choice
      seats.on = true;
      seats.touch = p1 == nullptr;
      seats.guests = players - 1;
      if (p1 != nullptr) {
        seats.p1 = *p1;
        seats.p1_id = p1->id;
        first_pad.name = kTouchPadDeviceName;   // the pad itself is found by its path / GUID / place, which the session tries first
      }
      if (!cfg_pads.pads.empty()) seats.map = cfg_pads.pads[0];
    }
    if (os() != Os::Switch) {   // [3.7 Q-KOL] two pads of one make on a phone or a tablet (input_config.cpp): the pad's place now, not when it was plugged in
      const bool phone = is_mobile_os(os());   // `pads` is in SDL's order; the other systems have a path (or keep the GUID)
      first_pad.index = phone && p1 != nullptr ? int(p1 - pads.data()) : -1;
      for (PartyMember& pm : members) {
        pm.pad_index = -1;
        for (size_t k = 0; pm.pad_id && k < pads.size(); ++k) {
          if (*pm.pad_id != pads[k].id) continue;
          if (phone) pm.pad_index = int(k);
          if (pm.pad_path.empty()) pm.pad_path = pads[k].path;   // the desktop host's pad press carries the id and the name only (host_loop.cpp raw_of):
          if (pm.pad_guid.empty()) pm.pad_guid = pads[k].guid;   // two pads of one make were told apart on no system
        }
      }
    }
    const std::string doc = input_config_json(settings.keybindings.to_env_string(), cfg_pads, members, touch_first || p1 != nullptr ? &first_pad : nullptr, names,
                                              os() == Os::Switch);
    std::string err;
    const bool written = !path.empty() && write_input_config(path, doc, &err);
    event("input_config", "{\"path\":" + jstr(path) + ",\"players\":" + std::to_string(players) + ",\"written\":" +
                              (written ? "true" : "false") + ",\"for\":" + jstr(why) + "}");
    return path;
  }

  // ---------------------------------------------------------------- navigation
  // [3.6 B-ONAY-278, ruling 278; 3.7 X-ODA H-237/240/275/276] the "Oda kur" panel opens at "Oyuncu" (and, [3.6 TURBO-BOMBA], turbo
  // Kapalı) EVERY time: whenever LAN'da Oyna or İnternetten Oyna is entered anew, from anywhere, the other of the two included. go() and
  // back() call this at once; the many paths that set `state` directly (a watch or a room ends, Kontroller's Geri, ...) are caught by
  // the call in tick(), before the next frame is built.
  AppState create_seen = AppState::Home;
  void create_pick_step() {
    if (state == create_seen) return;
    create_seen = state;
    if (state == AppState::Lan || state == AppState::Internet) settings.room_cush = kRoomCushPlayer, settings.room_turbo = 0;
  }

  void go(AppState s) {
    if (s == AppState::Events && !evt_available() && !evt_pending()) {   // [3.5 EVT-UI] no calendar here: no such screen (automation and actions)
      event("evt_refused", "{\"why\":\"no calendar\"}");
      return;
    }
    if (s == AppState::Leaders && !lb_possible()) {   // [3.7 W-LIDER] no internet server address: no such screen
      event("stats_refused", "{\"code\":\"no_server\"}");
      return;
    }
    if (s == AppState::Party && !local_play_ok()) {   // [AND-OS] no Parti board on Android (no such card; this covers automation and actions)
      event("local_play_refused", "{\"screen\":\"party\"}");
      return;
    }
    if ((s == AppState::Home || s == AppState::Party) && !in_lobby()) party_room_off("screen");   // [v22-party]
    if (s == AppState::Lan && state != AppState::Lan) {
      lan_entered_s = now();
      if (is_mobile_os(os())) {   // [3.7 Q-IOS2] a phone may have joined the Wi-Fi after the app started
        const std::string ip = platform().local_ip();
        if (!ip.empty()) local_ip = ip;
      }
      if (svc.lan) svc.lan->wake();
    }
    if (s == AppState::Internet && state != AppState::Internet && inet) {
      inet->set_enabled(true);
      inet->wake();
    }
    if (s != state) {
      clear_problem();
      listening = UiListening{};
      mic_test_drop("screen");   // [3.6 MIK-TEST] leaving Sesli sohbet ends the microphone test
    }
    // "Geri" returns to where Ayarlar/Gelişmiş/Kontroller (and [v22-replay] Tekrarlar) was opened from
    if (s == AppState::Replays && s != state) {
      sr.tab = false;   // [B5-2] the board opens on "Bu cihazda"
      refresh_replays();
      share_board_opened();   // [3.7 P-YEREL] the host's LAN recordings and whether the server takes them
    }   // the board's first frame shows the rows (its focus)
    if (s == AppState::Events && s != state) evt_screen_entered();   // [3.5 EVT-UI] a fresh list when the one shown is old
    if (s == AppState::Leaders && s != state) {   // [3.7 W-LIDER] a fresh table every visit
      lb.note.clear();
      lb_list();
    }
    if (s == AppState::Servers && !svc.lobby_client) return;   // [3.7 X-MASTER] no lobby client: no such screen
    if (s == AppState::OwnKey && !okey) return;   // [3.7 Z-ANAHTAR]
    if (s == AppState::OwnKey && s != state) okey->look();
    if (s == AppState::Settings && okey) okey->look();   // its row says whether a key is stored
    if (s == AppState::Servers && s != state) ml_entered();   // [3.7 X-MASTER] a fresh list unless one came in the last 30 s
    if ((s == AppState::Settings || s == AppState::Advanced || s == AppState::Controls || s == AppState::Replays ||
         s == AppState::Voice || s == AppState::Events || s == AppState::Leaders || s == AppState::Servers || s == AppState::OwnKey) && s != state &&
        (is_ui_screen(state) || state == AppState::Room || state == AppState::MatchMenu)) {
      back_stack.push_back(state);
    } else if (s == AppState::Home) {
      back_stack.clear();
    }
    if (s == AppState::Controls) {
      controls_back = back_stack.empty() ? AppState::Settings : back_stack.back();
    }
    state = s;
    create_pick_step();
    event("ui_screen", "{\"screen\":" + jstr(to_string(s)) + "}");
  }

  void back() {
    listening = UiListening{};
    AppState to = AppState::Home;
    if (!back_stack.empty()) {
      to = back_stack.back();
      back_stack.pop_back();
    }
    if (to != state) clear_problem();
    if ((to == AppState::Home || to == AppState::Party) && !in_lobby()) party_room_off("back");   // [v22-party]
    state = to;
    create_pick_step();
    event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
  }

  void open_controls(int player, AppState from) {
    controls_player = std::clamp(player, 0, 7);
    listening = UiListening{};
    if (state != AppState::Controls) {
      go(AppState::Controls);
      controls_back = from;
    }
  }

  // ---------------------------------------------------------------- lobby actions
  void host_lan() { host_lan_at(std::string(), std::string(), std::string()); }

  // [v3 T2] host_lan, and the LAN re-home successor (rehome_of non-empty): its server on this app's LAN port
  // (lan_server_port; = lobby_port unless BLT2_LAN_SERVER_PORT), then CreateRoom (tagged rehome_of for a re-home)
  void host_lan_at(const std::string& rehome_of, const std::string& rehome_name, const std::string& rehome_player) {
    if (in_lobby() || !svc.lobby) {
      if (!svc.lobby) toast(UiText("Lobi hizmeti yok.", "No lobby service."), ToastKind::Warn);
      return;
    }
    const bool rehome = !rehome_of.empty();
    if (!can_host_lan()) return;   // platform.can_host_lan == false: never hosts (a console without a server object)
    if (setup_blocks("host")) return;   // [v3-pub] the Kurulum's game file must be right
    if (!rehome && speed_blocks(speedtest::Room::Lan, "host")) return;   // [HIZ-KAPI] a LAN room only warns
    speed_to_lobby();   // [HIZ-KAPI]
    svc.lobby->set_stats(std::nullopt, std::string(), false);   // [3.7 W-LIDER] a LAN room: no statistics fields
    clear_problem();
    if (!rehome) toast(str::creating_room());
    const std::string room_name = rehome ? rehome_name : autocfg.room_name.value_or(room_name_for(settings));
    const std::string player = rehome ? rehome_player : settings.player_name;
    // [v3.1 LCAP] the room's ceiling (a re-homed room keeps the lost one's)
    svc.lobby->set_l_max(rehome && rh.room.lcap ? rh.room.lcap->l_max : lcap_pick());
    // [3.6 C-PAY-ODA] the room's "Yetişme payı" (a re-homed room keeps the lost one's; "Oyuncu" sends nothing: the line before)
    svc.lobby->set_cush(cush_wire_of(rehome && rh.room.lcap ? rh.room.lcap->cush.value_or(kRoomCushPlayer) : settings.room_cush));
    settings.room_cush = kRoomCushPlayer;   // [3.6 B-ONAY-278] the pick belongs to this room only: the next one starts at "Oyuncu"
    // [3.6 TURBO-BOMBA] the room's turbo bomb key (a re-homed room keeps the lost one's; off sends nothing: the line before)
    svc.lobby->set_turbo(turbo_wire_of(rehome && rh.room.lcap ? rh.room.lcap->turbo.value_or(0) : settings.room_turbo));
    settings.room_turbo = 0;   // [3.6 TURBO-BOMBA] like the cush (ruling 278): the next "Oda kur" starts at Kapalı
    svc.lobby->set_room_private(!rehome && create_private);   // [3.5 SEC-8]
    const int port = lan_server_port > 0 ? lan_server_port : lobby_port;
    RelayChildOptions opt;
    opt.server_bin = cfg.server_bin;
    opt.port = port;
    opt.advertise_ip = local_ip;
    opt.log_dir = dirs.logs.empty() ? dirs.root : dirs.logs;
    opt.hostmig = hostmig ? "on" : "off";   // [v3 T2] plan finding 2: --k1 on --hostmig <the app's value>
    opt.event_log = true;                    // [3.7 X-ARAC, O-025] the LAN room's event log, sent with "Günlüğü gönder" (log_sources)
    opt.host_leave_closes = oda_flag();     // [3.5 ODA-KAPAT] ruling 210
    opt.rejoin = spect_flag();              // [REJOIN-LAN] the child offers the match return with the app's existing switch
    opt.takeover = opt.rejoin && take_flag();   // [BOT-1] BLT2_TAKEOVER (default off)
    opt.seed = opt.rejoin && durum_on();        // [DURUM-YOLLAR] ruling 288: the state transfer (BLT2_DURUM=0: off)
    if (opt.rejoin) opt.replay_dir = lan_rec_dir();   // [3.7 P-YEREL] the LAN match's server recording ("Sunucuya gönder")
    RelayChild* relay = svc.relay;
    LobbyService* lobby = svc.lobby;
    // [v3 T1] the server object decides (desktop child: supported(), loopback; unchanged)
    const bool use_server = relay != nullptr && relay->available();
    const std::string connect = relay ? relay->connect_host() : std::string("127.0.0.1");
    jobs.run("host_prep", [this, relay, lobby, opt, port, room_name, player, use_server, connect, rehome_of]() {
      if (use_server) {
        std::vector<std::string> lines;
        std::string error;
        const bool ok = relay->ensure_local_server(opt, [&](const std::string& l) { lines.push_back(l); }, &error);
        post_result([this, ok, error, lines, port, rehome_of]() {
          for (const auto& l : lines) log(l);
          if (ok) {
            event("server_ready", "{\"port\":" + std::to_string(port) + "}");
          } else if (!rehome_of.empty() && rh.active) {   // [v3 T2] the successor cannot serve: the next candidate
            log("[rehome] this app's LAN server did not start: " + error);
            event("host_failed", "{\"error\":" + jstr(error) + ",\"rehome\":true}");
            rehome_skip("server");
          } else {
            const ProblemCode p = error.find("kullan") != std::string::npos      ? ProblemCode::PortInUse
                                  : error.find("bulunamadi") != std::string::npos ? ProblemCode::FilesMissing
                                                                                   : ProblemCode::Other;
            report(p, error);
            event("host_failed", "{\"error\":" + jstr(error) + "}");
          }
        });
        if (!ok) return;
      }
      if (rehome_of.empty()) lobby->create_room(connect + ":" + std::to_string(port), room_name, player);
      else lobby->create_room_rehome(connect + ":" + std::to_string(port), room_name, player, rehome_of);
    });
  }

  // ---------------------------------------------------------------- [v3 T2] ruling 69 F2 S6: the LAN re-home
  static bool lan_host(const std::string& addr) {   // a private / loopback / link-local IPv4: a LAN server, never the VPS
    std::string h = addr;
    if (const auto c = h.rfind(':'); c != std::string::npos) h = h.substr(0, c);
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(h.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return h == "localhost";
    return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31) || (a == 169 && b == 254);
  }

  // the ServerLost rule (plan §3 F2): a LAN room with host migration re-homes after 2 failed polls while this station's
  // relay link is gone, after 4 on the room screen, at once on ROOM_MOVED; the polls use the 1.5 s timeout there. Every
  // other room keeps the old rule (8 failed polls -> Ended), so T1 rooms and BLT2_HOSTMIG=off are unchanged.
  void update_lost_rule() {
    if (!svc.lobby) return;
    int want = 0, tmo = 0;
    if (hostmig && room_mode == RoomMode::Lan) {
      const std::optional<LobbySnapshot> s = svc.lobby->snapshot();
      if (s && room_hostmig(s->room) && lan_host(s->server_addr)) {
        const bool in_match = session_active && match_kind == MatchKind::Room;
        want = in_match ? (relay_link == "gone" ? 2 : 8) : 4;
        tmo = kRehomePollTimeoutMs;
      }
    }
    if (want == lost_rule && tmo == lost_timeout) return;
    lost_rule = want;
    lost_timeout = tmo;
    svc.lobby->set_server_lost_rule(want, tmo);
    log("[rehome] server-lost rule: " + (want ? std::to_string(want) + " failed polls, " + std::to_string(tmo) + " ms"
                                             : std::string("off (8 failed polls end the room)")));
  }

  void on_server_lost(const LobbyEvent& e) {
    party_room_reset();
    event("server_lost", "{\"server\":" + jstr(e.server_addr) + ",\"room_moved\":" + (e.room_moved ? "true" : "false") +
                             ",\"detail\":" + jstr(e.detail) + ",\"in_match\":" + (session_active ? "true" : "false") + "}");
    log("[rehome] " + e.detail);
    if (session_active && match_kind == MatchKind::Room && !sp.session) match_ended_by_drop(true, e.room ? &*e.room : nullptr, e.slot);   // [LDN-KART]
    if (session_active) end_session(false);   // the match on the lost server is lost (known issue, plan §10 answer 2)
    if (room_is_private) {   // [3.5 SEC-8] a re-homed room would be a new room without the code: a private room does not move
      room_is_private = false;
      report(ProblemCode::ConnectionLost, e.detail);
      if (state == AppState::Room || is_session_state(state)) state = room_origin;
      event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
      if (svc.lan) svc.lan->wake();
      return;
    }
    rh = Rehome{};
    rh.active = true;
    rh.room_moved = e.room_moved;
    rh.room = e.room.value_or(RoomDetail{});
    rh.lost_server = e.server_addr;
    rh.my_slot = e.slot;
    rh.tag = rehome_tag(rh.room.room_id, rh.lost_server, local_ip);
    rh.started_s = now();
    state = AppState::Room;
    back_stack.clear();
    event("ui_screen", "{\"screen\":\"room\"}");
    rehome_next();
  }

  void rehome_next() {
    const std::vector<RehomeCandidate> cands = rehome_candidates(rh.room, rh.lost_server, local_ip, lobby_port);
    const RehomeCandidate* next = nullptr;
    for (const auto& c : cands) {
      if (std::find(rh.tried.begin(), rh.tried.end(), c.slot) == rh.tried.end()) {
        next = &c;
        break;
      }
    }
    if (!next) {
      rehome_give_up(cands.empty() ? "no seat can serve the room" : "no successor's room was found");
      return;
    }
    rh.cand = *next;
    rh.attempt += 1;
    rh.cand_s = now();
    rh.last_list_s = -1e9;
    rh.hosting = rh.joining = false;
    const bool me = rh.cand.slot == rh.my_slot;
    event("rehome_candidate", "{\"slot\":" + std::to_string(rh.cand.slot) + ",\"name\":" + jstr(rh.cand.name) + ",\"addr\":" +
                                  jstr(rh.cand.addr) + ",\"me\":" + (me ? "true" : "false") + ",\"attempt\":" +
                                  std::to_string(rh.attempt) + ",\"tag\":" + jstr(rh.tag) + "}");
    log("[rehome] candidate " + std::to_string(rh.attempt) + ": slot " + std::to_string(rh.cand.slot) + " (" + rh.cand.name +
        ") at " + rh.cand.addr + (me ? " = this app" : ""));
    if (me) {
      rh.hosting = true;
      const LobbyPlayer* mine = seat(rh.room, rh.my_slot);
      host_lan_at(rh.tag, rh.room.room_name, mine ? mine->name : settings.player_name);
    }
  }

  void rehome_skip(const std::string& why) {
    if (!rh.active) return;
    log("[rehome] candidate slot " + std::to_string(rh.cand.slot) + " given up: " + why);
    rh.tried.push_back(rh.cand.slot);
    rehome_next();
  }

  void rehome_give_up(const std::string& why) {
    event("rehome_failed", "{\"why\":" + jstr(why) + ",\"attempts\":" + std::to_string(rh.attempt) + "}");
    log("[rehome] failed: " + why);
    rh = Rehome{};
    party_restore_joined();   // [v3.1 CILA2 REV-CILA-1] the room is left: the parked Parti-board party comes back
    report(ProblemCode::RoomClosed, "Oda tasinamadi / the room could not move: " + why);
    state = room_origin;
    back_stack.clear();
    event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
    if (svc.lan) svc.lan->wake();
  }

  void rehome_cancel() {
    event("rehome_cancelled", "{\"attempts\":" + std::to_string(rh.attempt) + "}");
    rh = Rehome{};
    party_restore_joined();   // [v3.1 CILA2 REV-CILA-1] as leave_room
    toast(str::left_room());
    state = room_origin;
    back_stack.clear();
    event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
    if (svc.lan) svc.lan->wake();
  }

  // every tick while re-homing: the others look for the successor's room (ListRooms every 1 s, 1.5 s timeout) for 20 s,
  // then try the next candidate; the successor waits for its CreateRoom
  void rehome_step() {
    if (!rh.active || in_lobby()) return;
    const double t = now();
    if (rh.hosting) {
      if (t - rh.cand_s >= kRehomeCandidateS + 10.0 && !lobby_busy("host") && !jobs.busy("host_prep")) rehome_skip("no room created");
      return;
    }
    if (rh.joining) {
      if (!lobby_busy("join") && t - rh.join_s >= 8.0) rh.joining = false;   // the answer was a refusal: look again
      return;
    }
    if (t - rh.cand_s >= kRehomeCandidateS) {
      rehome_skip("no room on its server after " + std::to_string(int(kRehomeCandidateS)) + " s");
      return;
    }
    if (!svc.lobby_client || t - rh.last_list_s < 1.0 || jobs.busy("rehome_list")) return;
    rh.last_list_s = t;
    LobbyClient* client = svc.lobby_client;
    const std::string addr = rh.cand.addr;
    const int attempt = rh.attempt;
    const std::string prefix = rh.room.room_id + "@";
    jobs.run("rehome_list", [this, client, addr, attempt, prefix]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::ListRooms;
      const LobbyResult r = client->request_timeout(addr, lobby_port, req, 0, kRehomePollTimeoutMs);
      std::string room_id;
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomList) {
        for (const auto& s : r.response.rooms) {
          if (s.rehome_of && s.rehome_of->compare(0, prefix.size(), prefix) == 0 && !s.in_game) room_id = s.room_id;
        }
      }
      post_result([this, addr, attempt, room_id]() {
        if (!rh.active || rh.attempt != attempt || rh.hosting || rh.joining || room_id.empty() || in_lobby()) return;
        const LobbyPlayer* mine = seat(rh.room, rh.my_slot);
        rh.joining = true;
        rh.join_s = now();
        event("rehome_join", "{\"room\":" + jstr(room_id) + ",\"server\":" + jstr(addr) + "}");
        stats_to_lobby(addr);   // [3.7 W-LIDER]
        svc.lobby->join_room(addr, room_id, mine ? mine->name : settings.player_name);
      });
    });
  }

  // the re-homed room was created or joined (LobbyEvent Joined)
  void rehome_done(const LobbyEvent& e) {
    event("rehomed", "{\"room\":" + jstr(e.detail) + ",\"server\":" + jstr(e.server_addr) + ",\"attempt\":" +
                         std::to_string(rh.attempt) + ",\"seconds\":" + std::to_string(now() - rh.started_s) +
                         ",\"host\":" + (rh.hosting ? "true" : "false") + "}");
    log("[rehome] the room moved to " + e.server_addr + " (" + e.detail + ") in " + std::to_string(now() - rh.started_s) + " s");
    rh = Rehome{};
  }

  void host_internet() {
    if (!can_host_internet()) return;   // platform.can_host_internet == false: joins only (B2-F1; a console without console_inet_host)
    if (setup_blocks("inet_host")) return;
    const std::string addr = inet_addr();
    if (addr.empty()) {
      report(ProblemCode::InternetNotReady, "");
      return;
    }
    if (in_lobby() || !svc.lobby) return;
    if (speed_blocks(speedtest::Room::Server, "inet_host")) return;   // [HIZ-KAPI] a server room needs a pass
    speed_to_lobby();
    clear_problem();
    toast(str::creating_room());
    svc.lobby->set_l_max(lcap_pick());   // [v3.1 LCAP]
    svc.lobby->set_cush(cush_wire_of(settings.room_cush));   // [3.6 C-PAY-ODA]
    settings.room_cush = kRoomCushPlayer;   // [3.6 B-ONAY-278] the pick belongs to this room only: the next one starts at "Oyuncu"
    svc.lobby->set_turbo(turbo_wire_of(settings.room_turbo));   // [3.6 TURBO-BOMBA]
    settings.room_turbo = 0;
    svc.lobby->set_room_private(create_private);   // [3.5 SEC-8]
    stats_to_lobby(addr);   // [3.7 W-LIDER]
    svc.lobby->create_room(addr, autocfg.room_name.value_or(room_name_for(settings)), settings.player_name);
  }

  bool join(const std::string& server_addr, const std::string& room_id, int player_count, const std::optional<std::string>& code = std::nullopt) {
    if (in_lobby() || !svc.lobby) return false;
    if (setup_blocks("join")) return false;
    if (speed_blocks(is_internet(server_addr) ? speedtest::Room::Server : speedtest::Room::Lan, "join")) return false;   // [HIZ-KAPI]
    speed_to_lobby();
    // [3.5 SEC-8] a private room asks for its code first (the card), unless the automation already has it (BLT2_AUTO_JOIN_CODE)
    if (!code && !autocfg_join_code().has_value() && room_known_private(server_addr, room_id)) {
      join_code_open(server_addr, room_id, player_count, 0);
      return false;
    }
    if (!code) {   // [3.5 SEC-8] gate hook: the host's code file is not there yet: no join (and no wrong code sent)
      if (auto ac = autocfg_join_code(); ac && norm_join_code(*ac).empty()) return false;
    }
    clear_problem();
    toast(str::connecting());
    std::string name = utf8::trim(settings.player_name);
    if (name == "Bomber1") name = "Bomber" + std::to_string(player_count + 1);
    if (code) svc.lobby->set_join_code(code);
    else if (auto ac = autocfg_join_code()) {
      svc.lobby->set_join_code(norm_join_code(*ac));
      jc.sent = true;
    }
    stats_to_lobby(server_addr);   // [3.7 W-LIDER] the key only for the internet server
    svc.lobby->join_room(server_addr, room_id, name);
    return true;
  }

  // [3.5 SEC-8] test hooks for the gates (never set in a package): BLT2_AUTO_JOIN_CODE = a code to join with; BLT2_AUTO_CODE_FILE = a file the
  // host of a private room writes its code to (mode 0600, removed again when an automatic host starts and when the app quits) and the
  // automatic joiners read it from (no file yet = no join yet). Nothing here is reachable without those variables.
  static std::string trim_code(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
  }
  std::optional<std::string> autocfg_join_code() const {
    if (const char* v = std::getenv("BLT2_AUTO_JOIN_CODE"); v && *v) return std::string(v);
    if (const char* f = std::getenv("BLT2_AUTO_CODE_FILE"); f && *f) {
      std::ifstream in(f, std::ios::binary);
      std::string c;
      if (in && std::getline(in, c) && !trim_code(c).empty()) return trim_code(c);
      return std::string("-");   // the host's file is not there yet: a code that cannot be right, so nobody is made to retry in a loop
    }
    return std::nullopt;
  }
  void auto_code_file_write(const std::string& code) const {
    const char* f = std::getenv("BLT2_AUTO_CODE_FILE");
    if (!f || !*f) return;
    std::ofstream out(f, std::ios::binary | std::ios::trunc);
    out << code << "\n";
    std::error_code ec;
    fs::permissions(fs::u8path(f), fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
  }
  void auto_code_file_clear() const {
    const char* f = std::getenv("BLT2_AUTO_CODE_FILE");
    if (!f || !*f) return;
    std::error_code ec;
    fs::remove(fs::u8path(f), ec);
  }

  // [3.6 DURUM-ROLE] test hook for tools/durum_role_gate.py (never set in a package, and only with BLT2_DURUM=1, the state
  // transfer's own flag): BLT2_DURUM_TEST_LOBBY = a file this app writes its lobby seat to once it is in a room ("room slot
  // token watch", mode 0600; removed again when an automatic host starts), so the gate's bridge can hand the core's
  // containers to the relay as this seat (SeedHost) and answer the newcomers' questions (JoinAnswer).
  static const char* durum_test_lobby_path() {
    const char* d = std::getenv("BLT2_DURUM");
    const char* f = std::getenv("BLT2_DURUM_TEST_LOBBY");
    return (d && *d == '1' && f && *f) ? f : nullptr;
  }
  void durum_test_lobby_write() const {
    const char* f = durum_test_lobby_path();
    if (!f || !svc.lobby) return;
    const auto js = svc.lobby->snapshot();
    if (!js || !js->token) return;
    {
      std::ofstream out(f, std::ios::binary | std::ios::trunc);
      out << js->room_id << " " << js->slot << " " << *js->token << " " << (cfg.watch_identity.empty() ? "-" : cfg.watch_identity) << "\n";
    }
    std::error_code ec;
    fs::permissions(fs::u8path(f), fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
  }
  void durum_test_lobby_clear() const {
    const char* f = durum_test_lobby_path();
    if (!f) return;
    std::error_code ec;
    fs::remove(fs::u8path(f), ec);
  }

  int room_player_count(const std::string& server_addr, const std::string& room_id) const {
    if (svc.lan) {
      for (const auto& s : svc.lan->snapshot().servers) {
        if (s.addr != server_addr) continue;
        for (const auto& r : s.rooms) {
          if (r.room_id == room_id) return r.player_count;
        }
      }
    }
    if (inet) {
      for (const auto& r : inet->state().rooms) {
        if (r.room_id == room_id) return r.player_count;
      }
    }
    for (const auto& r : manual_rooms) {
      if (r.room_id == room_id) return r.player_count;
    }
    return 0;
  }

  // [3.5 ODA-KAPAT] ruling 210 (SW-ODA ruling 148 everywhere): the LAN room this device sits in is served by this very device (the
  // desktop's own LAN server child, the Switch's and the phone's in-process server: the app reaches it over loopback, its own
  // LAN address or the host the relay child says). That device's member leaving the room closes it for everyone: the room
  // screen's "Odadan çık", the Tab menu's "Odadan çık" during a match, the app closing. An internet room (the relay's host
  // migration), a room on another device's server and a watcher never do.
  bool room_on_own_lan_server() const {
    if (!oda_flag() || room_mode != RoomMode::Lan || sp.on || !svc.lobby) return false;
    const auto snap = svc.lobby->snapshot();
    if (!snap) return false;
    const std::string& a = snap->server_addr;
    const auto c = a.rfind(':');
    const std::string host = c == std::string::npos ? a : a.substr(0, c);
    if (host == "127.0.0.1" || host == "localhost" || host == "[::1]" || (!local_ip.empty() && host == local_ip)) return true;
    return svc.relay && svc.relay->available() && host == svc.relay->connect_host();
  }

  void leave_room(bool close = false) {   // [3.5 ODA-YETKI] close: the owner's "Odayı kapat" (CloseRoom instead of LeaveRoom)
    if (rh.active) {   // [v3 T2] Odadan çık while the room moves: stop re-homing
      rehome_cancel();
      return;
    }
    if (!svc.lobby) return;
    auto snap = svc.lobby->snapshot();
    if (!snap) return;
    party_room_reset();   // [v22-party] the lobby removes this device's local players with it
    party_restore_joined();   // [v3.1 B11]
    left_game = left_out = lo_ended = false;   // [3.5 DONUS-DUGME], [3.7 X-GIRIS]
    room_code.clear();
    if (sp.on && !sp.rejoin) spect_stop(true);   // [3.7 X-GIRIS] a seat request from this room goes with it
    // [3.5 DONUS-DUGME] leaving the ROOM itself (the room screen's "Odadan çık", an owner's close) is a different thing from leaving the
    // game from the Tab menu: the room's server of a console / phone host drops the seat with it (the desk twin answers REJOIN_ENDED),
    // so no button is offered afterwards (never a dead one); the Tab menu's leave keeps the return on every server.
    if (rj.have) rejoin_forget("left_room");
    event(close ? "closed_room" : "left_room", "{\"room\":" + jstr(snap->room_id) + ",\"slot\":" + std::to_string(snap->slot) + "}");
    if (close) svc.lobby->close_room();
    else svc.lobby->leave(false);
    toast(close ? str::closed_room() : str::left_room());
    if (svc.lan) svc.lan->wake();
    state = room_origin;
    back_stack.clear();
    event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
  }

  // "IP ile Bağlan": one open room is joined at once, several are listed, none is explained (main.rs direct_connect)
  void direct_connect(const std::string& raw) {
    if (in_lobby() || !svc.lobby_client) return;
    if (setup_blocks("ip_connect")) return;
    clear_problem();
    toast(str::connecting());
    std::string addr = raw;
    std::string resolved;
    if (resolve_v4(raw, lobby_port, &resolved, nullptr)) {
      const auto c = resolved.rfind(':');
      const std::string ip = resolved.substr(0, c);
      addr = (ip == local_ip || ip.compare(0, 4, "127.") == 0) ? "127.0.0.1:" + resolved.substr(c + 1) : resolved;
    }
    LobbyClient* client = svc.lobby_client;
    const int port = lobby_port;
    jobs.run("list", [this, client, addr, port]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::ListRooms;
      const double t0 = mono_s();
      const LobbyResult r = client->request(addr, port, req, 1);
      const float ms = static_cast<float>((mono_s() - t0) * 1000.0 / 2.0);
      post_result([this, r, addr, ms]() { direct_connect_done(addr, r, ms); });
    });
  }

  void direct_connect_done(const std::string& addr, const LobbyResult& r, float ms) {
    if (r.ok) manual_rtt = ms;
    if (r.ok && r.response.kind == ServerResponse::Kind::RoomList) {
      const auto& rooms = r.response.rooms;
      event("direct_list", "{\"server\":" + jstr(addr) + ",\"rooms\":" + std::to_string(rooms.size()) + "}");
      std::vector<const RoomSummary*> open;
      for (const auto& x : rooms) {
        if (x.net_proto == kNetProto && !x.in_game && x.player_count < x.max_players) open.push_back(&x);
      }
      manual_addr = addr;
      manual_rooms = rooms;
      if (open.size() == 1) {
        join(addr, open[0]->room_id, open[0]->player_count);
        return;
      }
      if (open.empty()) {
        ProblemCode p = ProblemCode::NoOpenRoom;
        if (rooms.empty()) p = ProblemCode::NoOpenRoom;
        else if (std::all_of(rooms.begin(), rooms.end(), [](const RoomSummary& x) { return x.net_proto != kNetProto; })) p = ProblemCode::OldVersion;
        else if (std::all_of(rooms.begin(), rooms.end(), [](const RoomSummary& x) { return x.in_game; })) p = ProblemCode::RoomInGame;
        else if (std::all_of(rooms.begin(), rooms.end(), [](const RoomSummary& x) { return x.player_count >= x.max_players; })) p = ProblemCode::RoomFull;
        report(p, addr + ": " + std::to_string(rooms.size()) + " oda / rooms");
      } else {
        toast(str::rooms_at_address(static_cast<int>(open.size())));
      }
    } else if (r.ok && r.response.kind == ServerResponse::Kind::Error) {
      report(problem_from_lobby_message(r.response.message), r.response.message);
    } else if (!r.ok) {
      report(net_problem(r.error, false), r.error.message);
    }
  }

  // "Bağlantıyı test et": one ListRooms round trip to the saved server
  void test_internet() {
    const std::string addr = inet_addr();
    conn_test = UiConnTest{};
    if (addr.empty() || !svc.lobby_client) {
      conn_test.state = UiConnTest::State::Failed;
      conn_test.detail = "no address";
      return;
    }
    conn_test.state = UiConnTest::State::Running;
    LobbyClient* client = svc.lobby_client;
    jobs.run("inet_test", [this, client, addr]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::ListRooms;
      const double t0 = mono_s();
      const LobbyResult r = client->request(addr, kDefaultLobbyPort, req, 0);
      const float ms = static_cast<float>((mono_s() - t0) * 1000.0 / 2.0);
      post_result([this, r, addr, ms]() {
        conn_test = UiConnTest{};
        conn_test.ms = ms;
        if (r.ok && r.response.kind == ServerResponse::Kind::RoomList) {
          conn_test.state = UiConnTest::State::Ok;
          conn_test.detail = std::to_string(r.response.rooms.size()) + " oda / rooms";
        } else {
          conn_test.state = UiConnTest::State::Failed;
          conn_test.detail = r.ok ? addr + ": unexpected answer" : r.error.message;
        }
        event("inet_test", std::string("{\"server\":") + jstr(addr) + ",\"ok\":" +
                               (conn_test.state == UiConnTest::State::Ok ? "true" : "false") + ",\"ms\":" + std::to_string(ms) + "}");
      });
    });
  }

  bool save_server_address(const std::string& raw) {
    const std::string typed = utf8::trim(raw);
    if (!typed.empty() && !normalize_server_addr(typed, kDefaultLobbyPort)) {
      inet_rejected = true;
      return false;
    }
    inet_rejected = false;
    inet_input = typed;
    settings.internet_server = typed;
    save_now();
    // [SEC-2] saving an address again is how a player accepts a server's new key (the ServerKeyChanged card says so)
    // (every first-use key: no name lookup on the UI thread; pinned servers stay pinned)
    lobby_trust_forget("");
    if (inet) {
      inet->set_address(inet_addr());
      inet->wake();
    }
    return true;
  }

  // ---------------------------------------------------------------- sessions
  std::string saves_file(int slot) const {
    if (dirs.saves.empty()) return {};
    return (fs::u8path(dirs.saves) / ("blt2_slot" + std::to_string(slot) + ".sav")).u8string();
  }

  session::SessionConfig base_session(int slot, const std::string& player) const {
    session::SessionConfig c;
    c.rom_path = cfg.rom_path;
    c.save_path = saves_file(slot);
    c.player_name = runner_name(player, slot);
    if (valid_mac(settings.net_mac)) c.identity_mac = settings.net_mac;
    c.keymap = settings.keybindings.to_env_string();
    c.auto_battle_walk = settings.auto_enter_battle_lobby;
    c.debug_port = autocfg.debug_port.value_or(0);
    c.extra_env = autocfg.runner_env;   // BLT2_RUNNER_ENV=K=V,... (the automation hook; the session resets its managed variables first) [U3-3 integration, defect INT-1]
    c.takeover = take_flag();   // [BOT-1] the round-start rule in every session kind (off: BLT2_TAKEOVER unset)
    if (setup_on) {   // [v3-pub] the Kurulum's game file ([E-FREEBIOS] the built-in FreeBIOS, generated firmware: one class)
      c.rom_path = setup.path(0);
      c.require_known_rom = true;   // [v3 app polish, V2-2] the session refuses a ROM that is not the accepted image
    }
    return c;
  }

  // ---------------------------------------------------------------- [v22-replay] match replays
  // The class identity is the first word of long_identity ("<64 hex> (static …)").
  std::string class_identity() const { return cfg.long_identity.substr(0, cfg.long_identity.find(' ')); }
  replay::ReplayStore* store() {
    if (!storage) return nullptr;
    if (!rstore) rstore = std::make_unique<replay::ReplayStore>(dirs.root, cfg.static_identity, class_identity());
    else rstore->set_identity(cfg.static_identity, class_identity());
    std::string ss, sc;   // [REPLAY-SIMID] the simulation identity of the class shown
    if (!cfg.sim_identity || !cfg.sim_identity(class_identity(), &ss, &sc, nullptr)) ss.clear(), sc.clear();
    rstore->set_sim_identity(ss, sc);
    std::vector<std::pair<std::string, std::string>> older;   // [3.7 P-ANALIZ] 3.6's room recordings
    if (cfg.sim_older)
      for (const replay::SimOlder& o : cfg.sim_older(class_identity())) older.emplace_back(o.sim_static, o.sim_class);
    rstore->set_sim_older(std::move(older));
    return rstore.get();
  }
  // [REPLAY-IDX] the round index beside the replays (replay_index.h); a smaller cap on the Switch and phones
  std::shared_ptr<replay::RoundIndex> round_index() {
    if (!storage) return nullptr;
    if (!ridx) {
      const bool small = cfg.os == Os::Switch || is_mobile_os(cfg.os);
      ridx = std::make_shared<replay::RoundIndex>((fs::u8path(dirs.root) / "replay_index").u8string(),
                                                  small ? replay::kIndexCapSmall : replay::kIndexCapDesktop);
    }
    return ridx;
  }
  // [REPLAY-IDX] entries whose replay is gone (no replay file of the size the entry records), then the cap
  void prune_round_index() {
    replay::ReplayStore* st = store();
    if (!st) return;
    std::shared_ptr<replay::RoundIndex> ix = round_index();
    if (!ix) return;
    std::vector<uint64_t> sizes;
    for (const replay::ReplayInfo& r : st->list()) sizes.push_back(r.size_bytes);
    const int n = ix->prune(sizes);
    if (n > 0) event("replay_index_pruned", "{\"deleted\":" + std::to_string(n) + "}");
    prune_analysis(sizes);   // [3.7 P-ANALIZ]
  }
  // [3.7 P-ANALIZ] «Analiz» results whose replay is gone: no device replay and no cached server replay of the size a result records
  void prune_analysis(std::vector<uint64_t> sizes) {
    const std::string dir = analysis_dir();
    std::error_code ec;
    if (dir.empty() || (!fs::exists(fs::u8path(dir), ec) && !fs::exists(fs::u8path(marks_dir()), ec) && !fs::exists(fs::u8path(spiker_dir()), ec))) return;
    if (srv_cache()) {
      const fs::path cached = fs::u8path(dirs.root) / "server_replays";
      for (const fs::path& d : {cached, cached / "kept"}) {   // [3.7 P-ANLAR] and the kept ones
        ec.clear();
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
          std::error_code e2;
          if (it->path().extension().u8string() == ".b5r" && it->is_regular_file(e2)) sizes.push_back(uint64_t(it->file_size(e2)));
        }
      }
    }
    if (ana.state == AnalysisReport::State::Running) return;   // the running job's file is not listed yet
    const int mk = replay::moments::marks_prune(marks_dir(), sizes);   // [3.7 P-VIDEO1] the marks of replays that are gone
    if (mk > 0) event("replay_marks_pruned", "{\"deleted\":" + std::to_string(mk) + "}");
    if (const int sp_n = replay::spiker::prune(spiker_dir(), sizes); sp_n > 0) event("spiker_pruned", "{\"deleted\":" + std::to_string(sp_n) + "}");   // [3.7 Z-FILM]
    const int n = replay::hl::analysis_prune(dir, sizes);
    if (n > 0) event("replay_analysis_pruned", "{\"deleted\":" + std::to_string(n) + "}");
  }
  replay::Retention retention() const {
    return replay::resolve_retention(cfg.os == Os::Switch, settings.replay_keep_matches, settings.replay_cap_mb);
  }
  void refresh_replays() {
    replay::ReplayStore* st = store();
    rlist = st ? st->list() : std::vector<replay::ReplayInfo>{};
    refresh_kept();   // [3.7 P-ANLAR]
    rlist_dirty = false;
  }
  // A room or party launch: a sink for the session when recording is on and the disk has room (else a toast says why).
  std::shared_ptr<replay::RecorderSink> begin_recording(const std::string& room_name, const std::string& kind,
                                                        const std::vector<replay::ReplayPlayer>& players,
                                                        const std::vector<int>& local_slots) {
    end_recording(false);   // a previous one that was never finished (cannot happen: end_session finishes it)
    if (!settings.replay_record) {   // [CILA-UI, REPLAYKEEP RV-2] the reason goes to the log (a missing recording is no longer a mystery)
      log("[replay] not recording: \"Maclari kaydet\" is off");
      event("replay_not_recorded", "{\"why\":\"setting_off\",\"kind\":" + jstr(kind) + "}");
      return nullptr;
    }
    replay::ReplayStore* st = store();
    if (!st) {
      log("[replay] not recording: no storage in this run");
      event("replay_not_recorded", "{\"why\":\"no_storage\",\"kind\":" + jstr(kind) + "}");
      return nullptr;
    }
    UiText why;
    if (!replay::ReplayStore::can_record(st->free_bytes(), &why)) {
      toast(why, ToastKind::Warn);
      log("[replay] not recording: the disk has too little room");
      event("replay_not_recorded", "{\"why\":\"disk\",\"kind\":" + jstr(kind) + "}");
      return nullptr;
    }
    std::string err;
    if (!st->ensure_dirs(&err)) {
      log("[replay] " + err);
      event("replay_not_recorded", "{\"why\":\"dirs\",\"kind\":" + jstr(kind) + "}");
      return nullptr;
    }
    replay::ReplayHeader h;
    h.app_version = cfg.version;
    h.channel = kLiveChannel ? "live" : "test";
    h.created_unix = static_cast<int64_t>(wall_unix_s());
    h.room_name = room_name;
    h.room_kind = kind;
    h.local_slots = local_slots;
    h.players = players;
    const std::string path = st->new_path(h.created_unix, room_name);
    st->set_active(path);   // before any list(): a .part that is not active reads as a crashed recording (KI-7)
    rec = std::make_shared<replay::RecorderSink>(path, std::move(h));
    rec_keep = false;
    rec_fail_toasted = false;
    rec_seats_sent.clear();   // [REPLAY-FMT]
    event("replay_record", "{\"path\":" + jstr(path) + ",\"kind\":" + jstr(kind) + "}");
    return rec;
  }
  // The session is gone (or going: it is not stepped again before the host destroys it): END, rename, keep / prune.
  void end_recording(bool clean) {
    if (!rec) return;
    std::shared_ptr<replay::RecorderSink> r = std::move(rec);
    rec.reset();
    const bool had_seed = r->has_seed(), started = r->started();
    std::string err;
    const bool ok = r->finish(clean, &err);
    replay::ReplayStore* st = store();
    if (st) st->release(r->path());   // a "Tekrarı kaydet" asked during the match moves it to kept/ now
    if (!ok && had_seed && !rec_fail_toasted) toast(str::replay_failed(), ToastKind::Warn);
    if (!ok && started && had_seed) log("[replay] not saved: " + err);
    if (ok && st) {
      // [v31 replaykeep] the newest N matches within the disk cap; oldest deleted first (Retention in replay_store.h)
      const replay::Retention rt = retention();
      std::vector<std::string> gone;
      const int n = st->prune(rt.keep_matches, rt.cap_mb, &gone);
      if (n > 0) {
        std::string list;
        for (const std::string& g : gone) list += (list.empty() ? "" : ",") + jstr(g);
        event("replay_pruned", "{\"deleted\":" + std::to_string(n) + ",\"keep\":" + std::to_string(rt.keep_matches) +
                                   ",\"cap_mb\":" + std::to_string(rt.cap_mb) + ",\"paths\":[" + list + "]}");
        prune_round_index();   // [REPLAY-IDX] the round starts of the replays that went
      }
    }
    event("replay_recorded", "{\"path\":" + jstr(r->path()) + ",\"ok\":" + (ok ? "true" : "false") + ",\"clean\":" +
                                 (clean ? "true" : "false") + ",\"ticks\":" + std::to_string(r->ticks()) + ",\"seeded\":" +
                                 (had_seed ? "true" : "false") + ",\"kept\":" + (rec_keep ? "true" : "false") +
                                 ",\"error\":" + jstr(ok ? std::string() : err) + "}");
    if (ok && started && had_seed) analysis_auto_queue(r->path());   // [3.7 P-OZET] analysed by itself once back in the menus
    rec_keep = false;
    rlist_dirty = true;
  }
  void keep_current_replay() {
    if (!rec || !rec->started()) return;
    if (rec_keep) {   // [3.7 CO-1] the same Tab menu row turns it off again: the match goes back to the automatic retention
      if (replay::ReplayStore* st = store()) st->unpin(rec->path());   // still recording: forgets the pending pin
      rec_keep = false;
      event("replay_unkeep", "{\"path\":" + jstr(rec->path()) + "}");
      return;
    }
    if (replay::ReplayStore* st = store()) st->pin(rec->path());   // remembered while it records, done at release()
    rec_keep = true;
    toast(str::replay_kept(), ToastKind::Good);
    event("replay_keep", "{\"path\":" + jstr(rec->path()) + "}");
  }
  // [REPLAY-SP] what a replay of no room is called in the playback bar and the export title ("Tek oyunculu" is the match panel's)
  static std::string replay_title_name(const replay::ReplayHeader& h, Lang l) {
    if (!h.room_name.empty()) return h.room_name;
    if (h.room_kind == "single") return l == Lang::Tr ? "Tek oyunculu" : "Single player";
    return l == Lang::Tr ? "Ads\xC4\xB1z oda" : "Unnamed room";
  }
  // [REPLAY-IDX] the round index of a played file (room / Party files of format_rev 2; keyed by the file's content, so a renamed or
  // copied file still finds it). [3.7 P-KLIP] also the clip job's source: its jump to the window then loads a stored round start
  bool enable_round_index(replay::ReaderSource& src, const std::string& path) {
    if (src.header().format_rev < 2 || src.header().room_kind == "single" || env("BLT2_REPLAY_INDEX").value_or("") == "0") return false;
    std::shared_ptr<replay::RoundIndex> ix = round_index();
    if (!ix) return false;
    const std::string content = replay::replay_content_id(path);
    std::error_code fec;
    const uint64_t fsz = uint64_t(fs::file_size(fs::u8path(path), fec));
    if (content.empty() || fec) return false;
    replay::IndexIdent id;
    id.static_id = cfg.static_identity;
    id.class_id = class_identity();
    src.enable_index(ix, content, id, fsz);
    return src.index_enabled();
  }
  void play_replay(const std::string& path) {
    if (session_active) {
      toast(str::already_open());
      return;
    }
    if (setup_blocks("replay")) return;   // [v3-pub] the Kurulum's files must still be there
    if (server_file_path(path)) {   // [3.7 P-ANLAR] a server replay kept on this device
      if (!in_lobby() && !open_server_file(path)) toast(str::replay_open_failed(), ToastKind::Warn);
      return;
    }
    // BLT2_REPLAY_FORCE=1 (gates only): a build without layer C's hook still starts the session, which loads the seed,
    // checks its RAM hash and stops with the reason (v22_replay_gate.py "seed check")
    if (!cfg.replay_playback && env("BLT2_REPLAY_FORCE").value_or("") != "1") {
      toast(str::replay_cannot_play(), ToastKind::Warn);
      event("replay_play_failed", "{\"path\":" + jstr(path) + ",\"error\":\"no playback in this build\"}");
      return;
    }
    replay::ReplayStore* st = store();
    if (st && st->info(path).compat != replay::ReplayCompat::Ok) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      event("replay_play_failed", "{\"path\":" + jstr(path) + ",\"error\":\"incompatible\"}");
      return;
    }
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    if (!src->open(path, &err)) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      log("[replay] " + path + ": " + err);
      event("replay_play_failed", "{\"path\":" + jstr(path) + ",\"error\":" + jstr(err) + "}");
      return;
    }
    clear_problem();
    std::string name = utf8::trim(settings.player_name);
    if (name.empty()) name = "Bomber1";
    session::SessionConfig c = base_session(0, name);
    c.kind = session::SessionKind::Replay;
    c.replay_source = src;
    c.auto_battle_walk = false;
    if (auto e = env("BLT2_ROOM_ENGINE")) {   // the room engine hook of the gates, for replays too (interp vs JIT check)
      if (*e == "interp") c.engine = session::EngineChoice::Interp;
      else if (*e == "jit") c.engine = session::EngineChoice::Jit;
    }
    // [REPLAY-IDX] the round index: room / Party files of format_rev 2 (a rev 1 file jumps to its round seeds, a
    // single-player stream keeps a seed per round); keyed by the file's content, so a renamed or copied file still finds it
    const bool index_on = enable_round_index(*src, path);
    if (st) st->set_active(path);
    replays_from = back_stack.empty() ? AppState::Home : back_stack.back();
    play = src;
    play_path = path;
    replay_focus = path;
    hl_open_device(*src, path);   // [3.6 G-ONE-CIKAN-2] ([3.7 P-ANALIZ] with its «Analiz» result when there is one)
    begin_session(c, MatchKind::Replay);
    // [REPLAY-FMT] what opening the file cost (SEED chunks and raw bytes decompressed) and the seat map it carries
    event("replay_play", "{\"path\":" + jstr(path) + ",\"seeds\":" + std::to_string(src->seeds().size()) + ",\"rounds\":" +
                             std::to_string(src->rounds()) + ",\"open_seed_chunks\":" + std::to_string(src->open_seed_chunks()) +
                             ",\"open_raw_bytes\":" + std::to_string(src->open_raw_bytes()) + ",\"seats\":" +
                             std::to_string(src->seats().size()) + ",\"format_rev\":" + std::to_string(src->header().format_rev) +
                             ",\"index\":" + (index_on ? "true" : "false") + ",\"points\":" + std::to_string(src->point_count()) + "}");
  }
  void end_playback() {
    if (replay::ReplayStore* st = store(); st && !play_path.empty()) st->release(play_path);
    if (play) {
      const session::ReplayProgress& p = play->progress();
      const replay::ReaderSource::IndexCounters ic = play->index_counters();   // [REPLAY-IDX]
      event("replay_end", "{\"path\":" + jstr(play_path) + ",\"sets\":" + std::to_string(p.sets) + ",\"ended\":" +
                              (p.ended ? "true" : "false") + ",\"round\":" + std::to_string(p.round) + ",\"index\":{\"hits\":" +
                              std::to_string(ic.hits) + ",\"misses\":" + std::to_string(ic.misses) + ",\"bad\":" +
                              std::to_string(ic.bad) + ",\"stores\":" + std::to_string(ic.stores) + ",\"drops\":" +
                              std::to_string(ic.drops) + ",\"last_bad\":" + jstr(ic.last_bad) + "},\"points\":{\"hits\":" +
                              std::to_string(ic.point_hits) + ",\"bad\":" + std::to_string(ic.point_bad) + ",\"patches_max\":" +
                              std::to_string(ic.point_patches_max) + ",\"ms_max\":" + std::to_string(ic.point_ms_max) +
                              ",\"last_bad\":" + jstr(ic.point_last_bad) + "}}");   // [DURUM-TEKRAR]
    }
    play.reset();
    play_path.clear();
    hl_close();   // [3.6 G-ONE-CIKAN-2]
  }

  // ---- [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» (docs/v36/G-ONE-CIKAN-2.md) ----
  // [3.7 P-ANALIZ] the «Analiz» result of a replay file, when there is one (keyed by the file's content; a damaged or stale one is
  // dropped by the store)
  std::string analysis_dir() const { return storage && !dirs.root.empty() ? (fs::u8path(dirs.root) / "replay_analysis").u8string() : std::string(); }
  bool analysis_of(const std::string& path, replay::hl::AnalysisResult* out) const {
    const std::string dir = analysis_dir();
    if (dir.empty() || path.empty()) return false;
    std::error_code ec;
    const uint64_t sz = uint64_t(fs::file_size(fs::u8path(path), ec));
    if (ec || !fs::exists(fs::u8path(analysis_dir()), ec)) return false;
    const std::string content = replay::replay_content_id(path);
    std::string why;
    return !content.empty() && replay::hl::analysis_load(dir, content, sz, out, &why);
  }
  void hl_open_device(const replay::ReaderSource& src, const std::string& path = std::string()) {
    replay::hl::AnalysisResult ar;
    const bool analysed = src.header().room_kind != "single" && analysis_of(path, &ar);   // [3.7 P-ANALIZ]
    hlp.open_device(src, analysed ? &ar : nullptr);
    mk_clock = ar.clock;
    marks_open(path, analysed ? ar.content : std::string());   // [3.7 P-VIDEO1]
    hl_ready_said = false;
    hl_jumps = 0;
    if (hlp.on()) event("highlights_open", hlp.facts_json());
  }
  void hl_open_server(const std::string& path) {
    hlp.close();
    hl_ready_said = false;
    hl_jumps = 0;
    const fs::path p = fs::u8path(path);
    const std::string id = p.stem().u8string();
    srep::Talk talk;
    bool have_talk = false;
    if (p.extension().u8string() == ".b5r" && srep::id_valid(id)) {   // the markers beside the cached file (<id>.b5t), checked
      const fs::path tp = p.parent_path() / (id + ".b5t");
      std::error_code ec;
      const auto n = fs::file_size(tp, ec);
      if (!ec && n > 0 && n <= srep::kTalkMax) {
        have_talk = talk_beside(path, &talk);   // [3.7 P-ANALIZ] the same reader as the analysis summary
        if (!have_talk) log("[srep] the talk markers beside the replay were refused");
      }
    }
    replay::hl::AnalysisResult ar;   // [3.7 P-ANALIZ]
    const bool analysed = analysis_of(path, &ar);
    srep::Points marks;   // [3.7 P-ANLAR] the round starts under the room's session (points made on this device name their rebuild's)
    if (sp.pts_on) {
      marks = sp.pts;
      if (sp.file_epoch != 0) marks.ds_epoch = sp.file_epoch;
    }
    hlp.open_server(sp.pts_on ? &marks : nullptr, have_talk ? &talk : nullptr, analysed ? &ar : nullptr, sp.pts_more);
    mk_clock = ar.clock;
    marks_open(path, analysed ? ar.content : std::string());   // [3.7 P-VIDEO1]
    event("highlights_open", hlp.facts_json());
  }
  void hl_close() {
    if (hlp.on()) event("highlights_end", "{\"jumps\":" + std::to_string(hl_jumps) + ",\"list\":" + hlp.facts_json() + "}");
    hlp.close();
    mk_rows.clear();
    mk_content.clear();
    mk_clock.clear();
  }
  // ---- [3.7 P-VIDEO1] the marks of «Öne çıkan anlar» and the video made of them (docs/v37/P-VIDEO1.md; app/replay/moments.h) ----
  std::string marks_dir() const { return storage && !dirs.root.empty() ? (fs::u8path(dirs.root) / "replay_marks").u8string() : std::string(); }
  // only a complete list is marked (its rows do not move any more), and only where the video can be made
  bool marks_on() const { return hlp.on() && hlp.complete() && clip_offered(); }
  bool marks_by_n() const { return !play; }   // a server replay: set numbers only (its session's number may be a rebuild's)
  std::vector<replay::moments::Span> row_spans() const {
    std::vector<replay::moments::Span> v;
    for (const replay::hl::Row& r : hlp.rows()) v.push_back(replay::moments::Span{r.start, r.end});
    return v;
  }
  std::vector<replay::moments::Span> marked_spans() const {
    std::vector<replay::moments::Span> v;
    const std::vector<replay::hl::Row>& rows = hlp.rows();
    for (size_t i = 0; i < rows.size() && i < mk_rows.size(); ++i)
      if (mk_rows[i]) v.push_back(replay::moments::Span{rows[i].start, rows[i].end});
    return v;
  }
  // the marks kept for this file, put on the rows of its list; the ones whose moment a new analysis no longer has go
  void marks_open(const std::string& path, const std::string& content) {
    mk_rows.assign(hlp.rows().size(), false);
    mk_content.clear();
    const std::string dir = marks_dir();
    std::error_code ec;
    mk_size = path.empty() ? 0 : uint64_t(fs::file_size(fs::u8path(path), ec));
    if (!marks_on() || dir.empty() || path.empty() || ec) return;
    mk_content = content.empty() ? replay::replay_content_id(path) : content;
    replay::moments::Marks m;
    if (mk_content.empty() || !replay::moments::marks_load(dir, mk_content, mk_size, &m)) return;
    std::vector<replay::moments::Span> kept;
    mk_rows = replay::moments::resolve(m.spans, row_spans(), marks_by_n(), &kept);
    event("replay_marks_open", "{\"stored\":" + std::to_string(m.spans.size()) + ",\"marked\":" + std::to_string(kept.size()) + "}");
    if (kept.size() != m.spans.size()) marks_store();
  }
  void marks_store() {
    if (mk_content.empty()) return;
    std::string why;
    if (!replay::moments::marks_save(marks_dir(), mk_content, replay::moments::Marks{mk_size, marked_spans()}, &why))
      log("[replay] the marks could not be saved: " + why);
  }
  // a row's mark on / off, every ★ row, or none
  void marks_change(const char* op, int row) {
    if (!marks_on() || mk_rows.size() != hlp.rows().size()) return;
    const std::string o = op;
    if (o == "row") {
      if (row < 0 || size_t(row) >= mk_rows.size()) return;
      mk_rows[size_t(row)] = !mk_rows[size_t(row)];
    } else {
      for (size_t i = 0; i < mk_rows.size(); ++i) mk_rows[i] = o == "stars" ? (mk_rows[i] || hlp.rows()[i].star) : false;
    }
    marks_store();
    event("replay_mark", "{\"op\":" + jstr(o) + ",\"row\":" + std::to_string(row) + ",\"marked\":" +
                             std::to_string(marked_spans().size()) + ",\"ms\":" + std::to_string(marked_ms()) + "}");
  }
  std::vector<replay::moments::Segment> marked_segments() const { return replay::moments::segments(marked_spans(), hlp.end()); }
  uint32_t marked_ms() const { return replay::moments::total_ms(marked_segments(), mk_clock, marks_by_n()); }
  void marks_fill(UiReplayPlayer& pl) const {
    pl.video_captions = settings.video_captions;
    pl.video_spiker = settings.video_spiker;   // [3.7 Z-FILM]
    pl.can_mark = marks_on() && mk_rows.size() == pl.highlights.size() && !pl.highlights.empty();
    if (!pl.can_mark) return;
    for (size_t i = 0; i < mk_rows.size(); ++i) {
      pl.highlights[i].marked = mk_rows[i];
      pl.marked += mk_rows[i] ? 1 : 0;
    }
    if (pl.marked > 0) pl.marked_ms = marked_ms();
    const std::string f = play ? play_path : sp.file_path;   // [3.7 P-OZET] «Maç özeti» of the file being watched
    std::error_code ec;
    const uint64_t size = f.empty() ? 0 : uint64_t(fs::file_size(fs::u8path(f), ec));
    if (!f.empty() && !ec) {
      const OzetFacts o = ozet_cached(f, size, !play);
      pl.ozet = o.moments, pl.ozet_stars = o.stars, pl.ozet_ms = o.ms;
    }
  }
  void ozet_fill(UiReplayEntry& e, const std::string& path, uint64_t size, bool server) const {   // [3.7 P-OZET]
    e.ozet_auto = analysis_auto_of(path);
    if (!e.analysed) return;
    const OzetFacts f = ozet_cached(path, size, server);
    e.ozet = f.moments, e.ozet_stars = f.stars, e.ozet_ms = f.ms;
    e.video_ms = f.whole_ms;   // [3.7 P-CILA3]
  }
  // after every UI frame (AppMachine::match_karne): the card and the playback's position
  void hl_tick(const UiKarne& k) {
    if (!hlp.on()) return;
    if (play) {
      hlp.feed(k, play->progress(), 0, now());
    } else if (sp.on && sp.file) {
      if (sp.link) hlp.feed(k, sp.link->replay_progress(), uint32_t(sp.jumps), now());
    } else {
      hl_close();
      return;
    }
    if (!hl_ready_said && (hlp.complete() || !hlp.rows().empty())) {
      hl_ready_said = true;
      event("highlights_ready", hlp.facts_json());
    }
  }
  // a row: play from its start (device: the session's jump control; server: run forward, or start again at the round point at
  // or before it and run from there, or from set 0 without points)
  void hl_jump(int i) {
    replay::hl::Key t;
    int round = 0;
    if (!hlp.row_start(i, &t, &round)) return;
    ++hl_jumps;
    std::string how;
    if (play) {
      session::ReplayControls& c = play->controls_mut();
      ++c.jump;
      c.jump_e = t.epoch;
      c.jump_n = t.n;
      how = "session";
    } else if (spect_file_view()) {
      how = spect_file_goto(t.epoch, t.n);
    } else {
      return;
    }
    event("replay_highlight", "{\"row\":" + std::to_string(i) + ",\"round\":" + std::to_string(round) + ",\"e\":" +
                                  std::to_string(t.epoch) + ",\"n\":" + std::to_string(t.n) + ",\"how\":" + jstr(how) + "}");
  }
  // a stored server replay plays on from set `n`: how it gets there ("forward": the view runs to it, "point": it starts again at the round
  // point at or before it, "start": from set 0)
  std::string spect_file_goto(uint32_t e, uint32_t n) {
    std::string how;
    spect_points_look();
    const session::ReplayProgress pr = sp.link->replay_progress();
    const uint32_t at = pr.key_valid ? pr.key_n : 0;
    const int next_pt = spect_file_points_usable() ? sp.pts.after(at) : -1;
    const int pt = spect_file_points_usable() ? sp.pts.at_or_before(n) : -1;
    const bool ahead = pr.key_valid && n > at && !sp.file_ended && !pr.ended;
    const bool point_closer = next_pt >= 0 && sp.pts.entries[size_t(next_pt)].n <= n;
    uint32_t from = at;
    if (ahead && !point_closer) {
      how = "forward";
    } else if (pt >= 0 && spect_file_jump(pt)) {
      how = "point";
      from = sp.jump_n;
    } else {
      spect_file_restart();
      how = "start";
      from = 0;
    }
    sp.seek_from = from;   // [3.7 P-CILA4] the bar's percent
    sp.seek_to = n;
    ++sp.file_ctl.jump;
    sp.file_ctl.jump_e = e;
    sp.file_ctl.jump_n = n;
    spect_file_controls();
    return how;
  }


  // ---------------------------------------------------------------- [SEY-8] spectators (docs/v35/SEY-8.md)
  // On by default since 3.5 (BLT2_SPECTATE=0 switches it off; the İzle button and the viewer screen are SEY-9's): the app (1) sends its
  // watch identity with CreateRoom / JoinRoom and its engine with StartGame, so a dedicated server started with
  // `--spectate on` lists its rooms as watchable, and (2) takes the automation verbs `spectate ROOM [now|next]` (the lobby's
  // SpectateRoom / PollSpectate, then the relay with the ticket), `spectate_ticket RELAY TICKET [next]` (straight to the
  // relay, tests) and `spectate_stop`. A spectator session is a Party session over the link (session_api.h SpectatorLink):
  // it rebuilds the room's match and follows the room into its next matches; it writes no save, no replay and no seed.
  struct SpectApp {
    bool on = false;
    std::shared_ptr<session::SpectatorLink> link;
    std::string relay, ticket;
    bool next = false;
    // the lobby registration (spectate ROOM)
    bool lobby = false;
    std::string server, room_id, mode, token;
    int idx = -1;
    double last_poll = -10;
    std::string view_state;
    // sessions
    bool session = false, finish_pending = false;
    uint32_t epoch_started = 0;
    int matches = 0;
    std::string last_end;
    std::string end_code;   // [3.7 N-DONUS] the next LeaveSpectate's `end` (spect_end_code of the session's end; "app" = the app's own stop)
    std::string failed;
    // [3.7 X-KAPI3 XG2-4] a watcher whose server stopped answering: the view ended on its link (`lost`), or the registration's polls get no
    // answer. The polls go on; the first answer registers anew (spect_resume), since the server dropped the old registration after 30 s
    bool lost = false;
    double last_ok = -1;                // the server's last answer to this registration; -1 = none yet
    int old_idx = -1;                   // the registration before the resume, polled again when the new one got no answer
    std::string old_token;
    std::optional<std::string> code;    // a private room's code, for the resume
    bool rejoin = false;   // [REJOIN-1] a returning station's registration (RejoinRoom), one view only
    int rejoin_aid = -1;
    bool take = false;     // [BOT-1] a newcomer for a computer player's seat (SpectateRoom mode "take"), one view only
    durum_rules::NoSender sender;   // [3.7 N-CILA] is anybody still sending the state this station waits for
    bool seed = false;     // [DURUM-YOLLAR] the registration asked for the round-start state (SpectateRoom / RejoinRoom "seed")
    int cush = kRoomCushPlayer;   // [3.7 X-GIRIS H-222] the room's "Yetişme payı" likewise (SpectView.cush; not said: Oyuncu)
    int turbo = 0;         // [3.7 M-PARTI2] the room's turbo bomb as the newest Spectating answer says it (SpectView.turbo; 0 = off / not said)
    // [3.5 RJ-SES] a returning station / live newcomer without a lobby seat: its voice seat (Spectating.voice; -1 = none yet)
    int voice_slot = -1;
    std::string voice_key;
    bool file = false;     // [B5-2] a stored server replay (the cached file `file_path`), not a relay: one view, then Tekrarlar
    std::string file_path;
    // [B5-FMT2] the stored replay plays through the device player (pause, 1x/2x/4x, "Sonraki tur", "Tekrar bitti" with Çık): the
    // controls go to the link, the rebuild reports back; the length and the format from the file's header
    session::ReplayControls file_ctl;
    uint32_t file_total_ms = 0;
    int file_format = 0;
    std::string file_sim_older;         // [3.7 P-ANALIZ] the stored file is a released older build's (3.6): its sim watch
    bool file_same_sim = false;         // [3.7 P-ANLAR] its round points may be another build's of the same simulation (same_sim)
    uint32_t file_epoch = 0;            // [3.7 P-ANLAR] the recorded room's session (0 = an older file does not say)
    bool file_ended = false;   // the view played to its end (closed / result / room end): paused on the last frame until Çık
    std::string file_end_why;
    // [G-SUNUCU-NOKTA] the stored replay's round points (`<id>.b5p` beside the cached file, checked at open): «Sonraki tur» and
    // «Önceki tur» start the view again at a point (the session loads its state) instead of running there; without points
    // (or once a point did not load: `pts_bad`) «Sonraki tur» runs to the next round as before and «Önceki tur» is not offered
    bool pts_on = false, pts_bad = false;
    srep::Points pts;
    std::string pts_path, pts_id;
    // [3.7 P-CILA4] (H-441 4) a replay without points this build can use, or with the first rounds' only: a view that runs from set 0 takes the
    // state of every round start it passes (SessionConfig::round_points, as «Analiz»), uses it at once from the memory (`pts_mem`, the same
    // points as `pts`) and leaves it beside the replay when it goes (spect_take_end)
    bool take_on = false;                 // the running view takes them
    session::RoundPointTake taker;
    std::shared_ptr<std::vector<srep::PointBox>> took, pts_mem;
    uint32_t took_epoch = 0;
    uint64_t took_bytes = 0;
    bool pts_more = false;                // `pts` came from a view on this device: later rounds may be missing
    uint32_t seek_from = 0, seek_to = 0;  // the last jump's way (UiReplayPlayer::seek_pct); 0 = none
    std::shared_ptr<const std::vector<std::vector<uint8_t>>> jump_chain;   // the point the next view starts at (null: set 0)
    uint32_t jump_e = 0, jump_n = 0;
    int jump_round = 0;
    uint32_t jump_base_sets = 0;   // the set the current view started at (its progress counts from there)
    uint64_t jumps = 0;
  } sp;
  bool spect_resuming = false;  // [3.7 X-KAPI3] the next spect_room_verb resumes a watch whose server was gone (spect_resume)
  static constexpr double kSpectLostS = 10.0;   // so long without an answer of the server, the waiting card says the connection is lost
  unsigned spect_reg_gen = 0;   // [T-CILA2 IZLE-YETIM-LATE] counts the spectate registrations; an answer of an older one is not a live watch
  // [SEY-9] 3.5: spectating is open for everyone (owner, 17 Nov): the DEFAULT is on. BLT2_SPECTATE=0|off|false switches it off
  // (comparison tests: no `watch` / `engine` field in any lobby line, no spectator verb, no "İzle": the 3.1 lines byte for byte).
  bool spect_flag() const {
    auto v = env("BLT2_SPECTATE");
    if (!v) return true;
    const std::string t = utf8::trim(*v);
    return !(t == "0" || t == "off" || t == "false");
  }
  // [SEY-9] this build can watch (a host gave it the link and the identity) and the switch is on: the room rows draw "İzle"
  bool spect_available() const { return spect_flag() && !cfg.watch_identity.empty() && static_cast<bool>(cfg.spectator_link); }
  std::string own_engine_name() const {   // SEY_PROTOCOL §4.2: the parent's engine for the spectators' rebuild
    if (auto e = env("BLT2_ROOM_ENGINE"); e && *e == "interp") return "interp";
    if (!cfg.jit_available) return "interp";
#if defined(__x86_64__) || defined(_M_X64)
    return "jit-x64";
#else
    return "jit-a64";
#endif
  }
  // ruling 140 item 5: Apple Silicon catches up with a running match replayed from set 0; others wait for the next one. [3.7 T-CILA6]
  // ruling 356: this decides only the old catch-up now; a room whose running match sends the round-start state is watched from its
  // next round on EVERY build (spect_seed_room). BLT2_TEST_NO_CATCHUP=1 (TEST knob, the gates) makes an Apple Silicon Mac act as
  // the other builds (no catch-up from set 0), since Intel builds never run on this Mac (no Rosetta)
  bool mid_match_join_offered() const {
    if (const auto v = env("BLT2_TEST_NO_CATCHUP"); v && utf8::trim(*v) == "1") return false;
#if defined(__APPLE__) && TARGET_OS_OSX && defined(__aarch64__)   // [IOS-OS] a Mac only: iOS has no JIT to catch up with (the next match)
    return true;
#else
    return false;
#endif
  }
  // [3.7 T-CILA6 IZLE-SONRAKI-TUR, ruling 356] the room's running match sends the round-start state (the list's feature "seed": its
  // parent registered the uploader on a server with the transfer) and this app takes it (durum_on: BLT2_DURUM=0 is the kill switch):
  // "İzle" watches from the next round, on every platform. Otherwise: Apple Silicon asks (catch-up from set 0), the others wait for the
  // next match, as before.
  bool spect_seed_room(const std::string& room_id) const {
    if (!durum_on()) return false;
    const auto rs = find_summary(room_id);
    if (!rs || !rs->in_game || !rs->features) return false;
    for (const std::string& f : *rs->features)
      if (f == "seed") return true;
    return false;
  }
  void spect_link_up(const std::string& relay, const std::string& ticket, bool next) {
    if (sp.link) sp.link->stop();
    sp.link.reset();
    session::SpectatorConfig c;
    c.relay_addr = relay;
    c.ticket = ticket;
    c.watch = cfg.watch_identity;
    c.rom_path = setup_on ? setup.path(0) : cfg.rom_path;
    c.next_session = next;
    c.file_path = sp.file_path;   // [B5-2]
    if (sp.file && sp.jump_chain) {   // [G-SUNUCU-NOKTA] the view starts at a round point
      c.point_chain = sp.jump_chain;
      c.point_epoch = sp.jump_e;
      c.point_n = sp.jump_n;
      c.point_round = sp.jump_round;
    }
    c.sim_watch = own_sim_watch();   // [REPLAY-SIMID] a stored file of the same simulation plays (live views: unused)
    if (sp.file && !sp.file_sim_older.empty()) c.sim_watch = sp.file_sim_older;   // [3.7 P-ANALIZ] a stored file of 3.6
    // [3.7 T-CILA6] ruling 356: a watcher of a running match ("now") on a build without the catch-up from set 0 (ruling 140 item 5)
    // never replays the match from its start: when the round-start state does not come, its view of this match ends ("seed_next")
    // and the next match is watched, as before. Only its first view (later matches are watched from their start anyway)
    c.watch_round_only = !sp.file && !sp.rejoin && !sp.take && !next && sp.mode == "now" && sp.matches == 0 && !mid_match_join_offered();
    std::string err = "this build cannot watch";
    // [3.7 T-CILA6] a plain watcher asks for the state for its FIRST view only (the match it joined); a later match of the same
    // registration is watched from its start (set 0), as before ruling 356 on every build
    if (sp.seed && cfg.durum_link && relay.size() && (sp.rejoin || sp.take || sp.matches == 0)) {
      // [DURUM-YOLLAR] a returning player / a newcomer for a seat: the seed agent's lane is the rebuild's link (it streams from
      // set 0 like a spectator, so the rebuild has its tables and the fallback; the agent brings the host's base and J)
      c.seed = 2;
      c.seed_own = sp.rejoin;
      c.seed_rebuild = true;
      sp.link = cfg.durum_link(c, &err);
      event("durum_rebuild_link", "{\"own\":" + std::string(sp.rejoin ? "true" : "false") + ",\"ok\":" + (sp.link ? "true" : "false") + "}");
    }
    if (!sp.link && cfg.spectator_link) sp.link = cfg.spectator_link(c, &err);
    sp.relay = relay;
    sp.ticket = ticket;
    sp.next = next;
    sp.epoch_started = 0;
    if (!sp.link) {
      sp.failed = err;
      event("spectate_failed", "{\"error\":" + jstr(err) + "}");
      if (sp.rejoin && rj.going) {   // [3.5 REJOIN-SW] the return cannot start its view: no endless "Oyuna dönülüyor" card (CO-3)
        rj.going = false;
        rj.ended = "no_link";
        spect_stop(true);   // the lobby registration goes (the key was spent; the answer's next key is kept by rejoin_store)
        rejoin_card_impossible("REJOIN_LINK");
      }
      return;
    }
    sp.on = true;
    event("spectate_wait", "{\"relay\":" + jstr(relay) + ",\"next\":" + (next ? "true" : "false") + "}");
  }
  // [B5-2] play a stored server replay from its cached file (the Sunucu tab's Oynat, and the automation verb `spectate_file PATH`):
  // the SEY-8 rebuild over a file link; one view, no lobby registration, no ticket. The path is the app's own cache path.
  void spect_file_open(const std::string& path, const std::vector<std::pair<int, std::string>>& players = {}, const std::string& title = {}) {
    if (session_active || in_lobby()) return;
    spect_stop(false);
    sp = SpectApp{};
    sp.file = true;
    sp.file_path = path;
    {   // [B5-FMT2] the header's length and format (the board passed a checked file; the verb's path is checked here too)
      std::ifstream f(path, std::ios::binary);
      std::vector<uint8_t> b;
      if (f) b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
      srep::FileHead fh;
      std::string why;
      if (!b.empty() && b.size() <= srep::kFileMax + 65536 && srep::check_file(b, std::string(), &fh, &why)) {
        sp.file_total_ms = uint32_t(std::min<uint64_t>(fh.duration_ms, 0xFFFFFFFFu));
        sp.file_format = fh.format;
        sp.file_sim_older = older_sim_watch(fh.sim);   // [3.7 P-ANALIZ]
        sp.file_same_sim = same_sim(fh.sim);           // [3.7 P-ANLAR]
        sp.file_epoch = fh.ds_epoch;
      }
    }
    spect_file_points(path);   // [G-SUNUCU-NOKTA]
    hl_open_server(path);      // [3.6 G-ONE-CIKAN-2]
    su.ask = false;
    su.from_ui = false;
    su.live = true;   // no catch-up card, no "Canlı izliyorsun": the file plays from its start
    su.catching = false;
    su.players = players;   // the roster by seat (the file's header)
    su.spectators = 0;
    su.room_name = title;
    spect_link_up(std::string(), std::string(), false);
  }
  // [3.7 P-ANLAR] a stored server replay by its file alone (a kept one: no list row): the header names who played and when
  static bool server_file_path(const std::string& path) { return path.size() > 4 && path.compare(path.size() - 4, 4, ".b5r") == 0; }
  static bool read_server_file(const std::string& path, srep::FileHead* fh, std::string* why) {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    std::vector<uint8_t> b;
    if (f) b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    if (b.empty() || b.size() > srep::kFileMax + 65536) {
      *why = b.empty() ? "unreadable" : "too large";
      return false;
    }
    return srep::check_file(b, std::string(), fh, why);
  }
  bool server_file_plays(const srep::FileHead& h) const {   // this build's simulation, or a checked older one's (as the server's list)
    return srep::playable(h.watch, h.sim, own_watch8(), own_sim8()) || !older_sim_watch(h.sim).empty();
  }
  bool open_server_file(const std::string& path) {
    srep::FileHead fh;
    std::string why;
    if (!srv_available() || !read_server_file(path, &fh, &why) || !server_file_plays(fh)) {
      log("[srep] " + path + ": " + (why.empty() ? std::string("another version's") : why));
      event("replay_play_failed", "{\"path\":" + jstr(path) + ",\"error\":" + jstr(why.empty() ? std::string("incompatible") : why) + "}");
      return false;
    }
    std::vector<std::pair<int, std::string>> pl;
    for (const srep::Player& p : fh.players) pl.emplace_back(p.aid, p.name);
    replay_focus = path;
    spect_file_open(path, pl, fh.created_unix > 0 ? replay::when_text(fh.created_unix, lang()) : std::string());
    return true;
  }
  // the file link of a stored server replay for the host's jobs (the analysis, the clip, the video)
  session::SpectatorConfig server_file_link(const std::string& path, const std::string& sim8) const {
    session::SpectatorConfig c;
    c.watch = cfg.watch_identity;
    c.rom_path = setup_on ? setup.path(0) : cfg.rom_path;
    c.file_path = path;
    c.sim_watch = own_sim_watch();
    if (const std::string o = older_sim_watch(sim8); !o.empty()) c.sim_watch = o;   // a stored file of 3.6
    return c;
  }
  // [G-SUNUCU-NOKTA] the round points beside a cached server replay (<id>.b5r -> <id>.b5p), checked; none = as before
  void spect_file_points(const std::string& path) {
    sp.pts_on = sp.pts_bad = sp.pts_more = false;
    sp.pts = srep::Points{};
    sp.pts_mem.reset();
    const fs::path p = fs::u8path(path);
    const std::string id = p.stem().u8string();
    if (p.extension().u8string() != ".b5r" || !srep::id_valid(id) || !durum_on()) return;
    const std::string pp = (p.parent_path() / (id + ".b5p")).u8string();
    std::vector<uint8_t> b;
    std::string stat;
    if (!points_beside(path, &sp.pts, &b, &stat)) return;
    if (points_refused.count(id) || (stat != cfg.static_identity && !sp.file_same_sim)) {   // [3.7 P-CILA4] another build's, or they did not load here
      sp.pts = srep::Points{};
      event("srep_points_off", "{\"why\":\"other build\"}");
      return;
    }
    sp.pts_on = true;
    sp.pts_path = pp;
    sp.pts_id = id;
    sp.pts_more = !points_whole(path, sp.pts, sp.file_epoch);
    event("srep_points", "{\"points\":" + std::to_string(sp.pts.entries.size()) + ",\"bytes\":" + std::to_string(b.size()) +
                             ",\"own\":" + (stat == cfg.static_identity ? "true" : "false") + ",\"same_sim\":" + (sp.file_same_sim ? "true" : "false") + "}");
  }
  // the set the stored view stands at (a rebuild's consumed sets read as set numbers, also after a point's state_attach)
  uint32_t spect_file_set() const {
    if (!sp.link) return 0;
    const session::ReplayProgress pr = sp.link->replay_progress();
    return uint32_t(std::min<uint64_t>(pr.sets, 0xFFFFFFFFu));
  }
  bool spect_file_points_usable() const { return sp.file && sp.pts_on && !sp.pts_bad && !sp.pts.entries.empty(); }
  // [3.7 P-CILA4] are these points the whole match's? Points made on this device name their rebuild's session, not the room's: a view that was
  // left early has the first rounds only. An «Analiz» result says how many rounds there are; without one they count as not whole
  bool points_whole(const std::string& path, const srep::Points& pts, uint32_t room_epoch) const {
    if (room_epoch == 0 || pts.ds_epoch == room_epoch) return true;   // the server's
    replay::hl::AnalysisResult ar;
    return analysis_of(path, &ar) && pts.entries.size() >= ar.round_starts.size();
  }
  std::set<std::string> points_refused;   // the ids whose stored points did not load in this run: new ones are made
  // the running view's point did not load: the view plays from set 0, and these points are not used again
  void spect_points_look() {
    if (!sp.link || !sp.jump_chain || sp.pts_bad || !sp.link->replay_progress().points_failed) return;
    sp.pts_bad = true;
    points_refused.insert(sp.pts_id);
    event("srep_points_off", "{\"why\":\"load\"}");
  }
  // a view from set 0 starts: does it take the round starts' states?
  bool spect_take_wanted() const {
    const fs::path p = fs::u8path(sp.file_path);
    return sp.file && !sp.jump_chain && durum_on() && p.extension().u8string() == ".b5r" && srep::id_valid(p.stem().u8string()) &&
           (!spect_file_points_usable() || sp.pts_more);
  }
  void spect_take_start(session::SessionConfig* c) {
    sp.take_on = spect_take_wanted();
    if (!sp.take_on) return;
    c->round_points = true;
    sp.taker = session::RoundPointTake{};
    sp.took = std::make_shared<std::vector<srep::PointBox>>();
    sp.took_bytes = 0;
    event("srep_take", "{\"have\":" + std::to_string(sp.pts.entries.size()) + "}");
  }
  // one round start's state from the running view. Point i is round i + 1, so the first round without a state ends the taking: what came
  // before it stays right
  void spect_take(session::RoundPoint rp) {
    if (!sp.take_on || !sp.link) return;
    std::vector<srep::PointBox>& v = *sp.took;
    const auto off = [&](const char* why) {
      sp.take_on = false;
      event("srep_take_off", std::string("{\"why\":\"") + why + "\",\"points\":" + std::to_string(v.size()) + "}");
    };
    if (!v.empty() && rp.epoch != sp.took_epoch) return off("session");
    // a delta stands on the state before it; a whole one says nothing about what came between: the round counter does
    if (rp.full && sp.link->replay_progress().round > int(v.size()) + 1) return off("missed");
    const srep::Cache* c = srv_cache();
    if (sp.took_bytes + rp.box.size() > (c ? c->points_cap() : 0)) return off("size");
    sp.took_epoch = rp.epoch;
    sp.took_bytes += rp.box.size();
    v.push_back(srep::PointBox{rp.n, rp.full, std::move(rp.box)});
    const bool mine = sp.pts_mem == sp.took;
    if (!mine && spect_file_points_usable() && v.size() <= sp.pts.entries.size()) return;   // the ones there are reach further
    if (!mine) {
      sp.pts = srep::Points{};
      sp.pts.ds_epoch = sp.took_epoch;
      sp.pts_mem = sp.took;
      sp.pts_id = fs::u8path(sp.file_path).stem().u8string();
      sp.pts_on = sp.pts_more = true;
      sp.pts_bad = false;
    }
    for (size_t i = sp.pts.entries.size(); i < v.size(); ++i) {
      srep::PointEntry e;
      e.n = v[i].n;
      e.kind = v[i].full ? 1 : 2;
      e.base = v[i].full ? -1 : int(i) - 1;
      e.len = v[i].box.size();
      sp.pts.entries.push_back(e);
    }
    srep::Points marks = sp.pts;   // the list's rounds, under the room's session: these starts are exact, the ones it learns come up to a present later
    if (sp.file_epoch != 0) marks.ds_epoch = sp.file_epoch;
    hlp.know_rounds(marks);
    event("srep_take_point", "{\"round\":" + std::to_string(v.size()) + ",\"n\":" + std::to_string(v.back().n) + ",\"bytes\":" +
                                 std::to_string(sp.took_bytes) + "}");
  }
  // the view goes (a jump, Çık, another replay, a video of it): what it took is written beside the replay on a thread of its own, unless the
  // file there reaches further. No space, no file: the replay plays as before
  std::mutex points_file_mu;
  void spect_file_left() {
    spect_take_end();
    if (!sp.file_ended && !sp.session) return;   // it never played
    analysis_auto_queue(sp.file_path);           // desktops: the whole list and every round's point, quietly, once the menus are idle
  }
  void spect_take_end() {
    const bool took = sp.take_on || (sp.took && sp.pts_mem == sp.took);
    sp.take_on = false;
    if (!took || !sp.took || sp.pts_mem != sp.took || sp.took->empty()) return;
    const std::shared_ptr<const std::vector<srep::PointBox>> v = std::move(sp.took);
    sp.took.reset();
    const fs::path file = fs::u8path(sp.file_path);
    const std::string id = file.stem().u8string();
    const bool replace = points_refused.erase(id) != 0;
    const uint32_t epoch = sp.took_epoch, room = sp.file_epoch;
    const std::string own = cfg.static_identity;
    const bool same = sp.file_same_sim;
    jobs.run(std::string(), [this, v, file, id, epoch, room, own, same, replace]() {
      std::lock_guard<std::mutex> lk(points_file_mu);
      const fs::path to = file.parent_path() / fs::u8path(id + ".b5p"), tmp = file.parent_path() / fs::u8path(id + ".b5p.new");
      std::error_code ec;
      const char* why = "ok";
      {
        std::ifstream f(to, std::ios::binary);
        const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        srep::Points had;
        std::string w;
        if (!replace && !b.empty() && srep::parse_points(b, id, &had, &w)) {
          const bool fits = same || srep::point_static(&b[had.entries[0].offset], had.entries[0].len) == own;
          if (fits && (had.ds_epoch == room || had.entries.size() >= v->size())) why = "kept";
        }
      }
      size_t bytes = 0;
      if (std::string(why) == "ok") {
        const std::vector<uint8_t> b = srep::build_points(id, epoch, *v);
        bytes = b.size();
        bool good = false;
        if (!b.empty() && fs::exists(file, ec)) {   // the replay may have been deleted or moved meanwhile
          std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
          if (f) f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
          f.close();
          good = !f.fail();
          if (good) fs::rename(tmp, to, ec);
          if (!good || ec) {
            good = false;
            fs::remove(tmp, ec);
          }
        }
        if (!good) why = b.empty() ? "build" : "write";
      }
      post_result([this, id, why = std::string(why), bytes, n = v->size()]() {
        if (why == "ok")
          if (srep::Cache* c = srv_cache(); c && c->has(id)) c->evict(id);   // they count in the cache's size
        event("srep_take_saved", "{\"ok\":" + std::string(why == "ok" ? "true" : "false") + ",\"why\":\"" + why + "\",\"points\":" + std::to_string(n) +
                                     ",\"bytes\":" + std::to_string(bytes) + "}");
      });
    });
  }
  // [3.7 P-CILA4] (H-441 REV-3) the round point `i` starts: i + 1, or more when a round before it has no point and the list knows the rounds
  static constexpr uint32_t kPointSlack = 60;   // a round's first reported set comes at most this late after its state's
  int spect_point_round(int i) const { return std::max(i + 1, hlp.round_at(sp.pts.entries[size_t(i)].n, kPointSlack)); }
  int spect_file_prev_point() const {
    if (!spect_file_points_usable()) return -1;
    const int cur = sp.pts.at_or_before(spect_file_set());
    return cur >= 1 ? cur - 1 : -1;
  }
  int spect_file_next_point() const {
    if (!spect_file_points_usable()) return -1;
    return sp.pts.after(spect_file_set());
  }
  // «Sonraki tur» / «Önceki tur» on a stored replay with points: the view starts again at point `i` (round i + 1); false =
  // the points cannot be used (the caller does what it did before)
  bool spect_file_jump(int i) {
    if (i < 0 || !spect_file_points_usable() || size_t(i) >= sp.pts.entries.size()) return false;
    auto chain = spect_file_chain(i);
    if (!chain) return false;
    sp.jump_chain = chain;
    sp.jump_e = sp.pts.ds_epoch;
    sp.jump_n = sp.pts.entries[size_t(i)].n;
    sp.jump_round = spect_point_round(i);
    sp.seek_from = sp.seek_to = 0;
    ++sp.jumps;
    event("srep_point_jump", "{\"round\":" + std::to_string(sp.jump_round) + ",\"n\":" + std::to_string(sp.jump_n) + ",\"chain\":" +
                                 std::to_string(chain->size()) + ",\"from\":" + std::to_string(spect_file_set()) + "}");
    spect_take_end();   // [3.7 P-CILA4]
    // the running view ends quietly (no board, no "Tekrar bitti"); the next one starts at the point (spect_tick)
    if (session_active) {
      req.stop_session = true;
      session_active = false;
      req.input_blocked = false;
    }
    sp.session = false;
    sp.file_ended = false;
    sp.file_end_why.clear();
    sp.file_ctl.next_round = sp.file_ctl.prev_round = 0;
    sp.file_ctl.jump = 0;   // [G-ONE-CIKAN-2] a highlight row sets it again after this (the new view runs to it)
    spect_link_up(std::string(), std::string(), false);
    return true;
  }
  // the containers of point `i` (whole one first) from the file on the disk; null = they cannot be used (no point is from then on)
  std::shared_ptr<std::vector<std::vector<uint8_t>>> spect_file_chain(int i) {
    std::string why;
    auto chain = sp.pts_mem ? point_chain_mem(*sp.pts_mem, sp.pts, i) : point_chain_of(sp.pts_path, sp.pts_id, sp.pts, i, sp.file_same_sim, cfg.static_identity, class_identity(), &why);
    if (chain) return chain;
    sp.pts_bad = true;
    if (!why.empty()) log("[srep] the round points changed on the disk: " + why);
    return nullptr;
  }
  // [3.7 P-CILA4] the same from the points a view took (this build's own states)
  static std::shared_ptr<std::vector<std::vector<uint8_t>>> point_chain_mem(const std::vector<srep::PointBox>& v, const srep::Points& pts, int i) {
    const std::vector<int> ch = pts.chain(i);
    if (ch.empty() || pts.entries.size() > v.size()) return nullptr;
    auto chain = std::make_shared<std::vector<std::vector<uint8_t>>>();
    for (int k : ch) chain->push_back(v[size_t(k)].box);
    return chain;
  }
  // [3.7 P-VIDEO1] apart from the app's state: the video job reads a point on its own thread
  static std::shared_ptr<std::vector<std::vector<uint8_t>>> point_chain_of(const std::string& path, const std::string& id, const srep::Points& pts, int i,
                                                                           bool same_sim, const std::string& static_id, const std::string& class_id,
                                                                           std::string* why) {
    std::vector<uint8_t> b;
    {
      std::ifstream f(fs::u8path(path), std::ios::binary);
      if (f) b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    srep::Points again;
    if (b.empty() || !srep::parse_points(b, id, &again, why) || again.entries.size() != pts.entries.size()) {
      if (why->empty()) *why = "unreadable";
      return nullptr;
    }
    const std::vector<int> ch = pts.chain(i);
    if (ch.empty()) return nullptr;
    auto chain = std::make_shared<std::vector<std::vector<uint8_t>>>();
    for (int k : ch) {
      const srep::PointEntry& e = pts.entries[size_t(k)];
      std::vector<uint8_t> box(b.begin() + std::ptrdiff_t(e.offset), b.begin() + std::ptrdiff_t(e.offset + e.len));
      // [3.7 P-ANLAR] a point of another build of the same simulation (the 3.6 room host's): under this build's names
      if (same_sim && srep::point_static(box.data(), box.size()) != static_id) {
        std::vector<uint8_t> mine;
        if (srep::point_for_build(box, static_id, class_id, &mine)) box = std::move(mine);
      }
      chain->push_back(std::move(box));
    }
    return chain;
  }
  // [G-ONE-CIKAN-2] the stored view from set 0 again (a highlight row behind the view of a replay without round points)
  void spect_file_restart() {
    spect_take_end();   // [3.7 P-CILA4]
    sp.seek_from = sp.seek_to = 0;
    sp.jump_chain.reset();
    sp.jump_e = sp.jump_n = 0;
    sp.jump_round = 0;
    ++sp.jumps;
    event("srep_restart", "{\"from\":" + std::to_string(spect_file_set()) + "}");
    if (session_active) {
      req.stop_session = true;
      session_active = false;
      req.input_blocked = false;
    }
    sp.session = false;
    sp.file_ended = false;
    sp.file_end_why.clear();
    sp.file_ctl.next_round = sp.file_ctl.prev_round = 0;
    sp.file_ctl.jump = 0;
    spect_link_up(std::string(), std::string(), false);
  }
  void spect_file_round(bool next) {
    if (sp.link && sp.jump_chain) {
      const session::ReplayProgress pr = sp.link->replay_progress();
      spect_points_look();   // the last point did not load: «Sonraki tur» runs as before from now on
      if (!pr.started && !pr.points_failed && !pr.ended) return;   // the point is still loading
    }
    const int i = next ? spect_file_next_point() : spect_file_prev_point();
    if (i >= 0 || next) {   // [3.7 P-CILA4] (REV-3) the round asked for has no point of its own: the nearest one before it, then forward
      const int cur = hlp.round_at(spect_file_set(), kPointSlack);
      replay::hl::Key k;
      if (cur > 0 && hlp.round_start(next ? cur + 1 : cur - 1, &k)) {
        const int at = sp.pts.at_or_before(k.n + kPointSlack);
        if (at < 0 || sp.pts.entries[size_t(at)].n + kPointSlack < k.n) {
          event("srep_round_goto", "{\"round\":" + std::to_string(next ? cur + 1 : cur - 1) + ",\"how\":" + jstr(spect_file_goto(k.epoch, k.n)) + "}");
          return;
        }
      }
    }
    if (spect_file_jump(i)) return;
    if (next) {   // without points: run to the next round as before
      ++sp.file_ctl.next_round;
      spect_file_controls();
    }
  }
  void spect_ticket_verb(const std::string& arg) {
    std::istringstream is(arg);
    std::string relay, ticket, mode;
    is >> relay >> ticket >> mode;
    if (relay.empty() || ticket.empty()) return;
    sp = SpectApp{};
    spect_link_up(relay, ticket, mode == "next" || !mid_match_join_offered());
  }
  void spect_room_verb(const std::string& arg) {
    std::istringstream is(arg);
    std::string room, mode;
    is >> room >> mode;
    if (room.empty() || !svc.lobby_client) return;
    std::string server_arg;   // [BOT-1] `take`: the room's server (a LAN host's), after the mode
    is >> server_arg;
    const bool take = mode == "take";   // [BOT-1] never "next" (ruling 161: no next-match fallback)
    if (!take && mode != "next") mode = "now";
    // Intel Mac, Windows, Switch, Android, iOS: "Sonraki oyunu izle", unless the room sends the round-start state ([3.7 T-CILA6] ruling 356)
    // [3.7 X-KAPI3] a resumed watch keeps "now": the room list may be old after an outage, and without the state the view waits by itself
    const bool resume = std::exchange(spect_resuming, false);
    if (mode == "now" && !mid_match_join_offered() && !spect_seed_room(room) && !(resume && durum_on())) mode = "next";
    spect_stop(false);
    sp = SpectApp{};
    sp.take = take;
    su.ask = false;   // [SEY-9]
    su.from_ui = false;
    su.live = false;
    su.catching = false;
    su.players.clear();
    su.spectators = 0;
    su.room_name.clear();
    if (const auto rs = find_summary(room)) su.room_name = rs->room_name;
    sp.on = true;
    sp.lobby = true;
    sp.server = take && !server_arg.empty() ? server_arg : inet_addr();
    sp.room_id = room;
    sp.mode = mode;
    LobbyClient* client = svc.lobby_client;
    const std::string server = sp.server, watch = cfg.watch_identity;
    std::string name = utf8::trim(settings.player_name);
    // [3.6 A-YERINE-GEC H-119] a newcomer with the factory name sends none (as JoinRoom swaps it): the server names it after the
    // seat it gets ("Bomber<seat>"), not "Bomber1" beside the host's
    if (take && name == "Bomber1") name.clear();
    std::optional<std::string> code = spect_code;   // [3.5 SEC-8] a private room's code (kept until the answer: a refusal reopens the card)
    if (!code)   // the gates' hook: the code file of the host (BLT2_AUTO_CODE_FILE); no file yet = none sent (a refusal follows)
      if (auto ac = autocfg_join_code(); ac && !norm_join_code(*ac).empty()) code = norm_join_code(*ac);
    // [DURUM-YOLLAR] a newcomer for a seat asks for the round-start state (ruling 288: on by default); a server or room without
    // it answers SEED_NO_HOST / SEED_OFF and the same request goes again without (take_plain_next). A spectator of a running
    // match ("now") asks for it too: it watches from the next round (WATCH; a room without the transfer ignores the field)
    sp.code = code;
    const bool seed = (take || mode == "now") && durum_on() && !take_plain_next;
    take_plain_next = false;
    sp.seed = seed;
    const unsigned gen = ++spect_reg_gen;
    jobs.run("spect_reg", [this, client, server, room, mode, watch, name, code, seed, gen]() {
      ClientRequest req;
      req.kind = ClientRequest::Kind::SpectateRoom;
      req.join_code = code;
      req.room_id = room;
      req.player_name = name;
      req.client_build = std::string(kV3Setup ? "u3-app-3.7" : "u3-app-2.2.0");
      req.net_proto = kNetProto;
      req.watch = watch;
      req.spect_mode = mode;
      req.seed = seed;
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, gen, room, server]() { spect_reg_answer(r, gen, room, server); });
    });
    event("spectate_register", "{\"room\":" + jstr(room) + ",\"mode\":" + jstr(mode) + "}");
  }
  // [T-CILA2 IZLE-YETIM-LATE] the answer of a spectate registration. When the watch was given up meanwhile ("Vazgeç", another room,
  // the app's own stop) the lobby still holds a seat for this answer: it is sent a LeaveSpectate at once (before, the seat lived on
  // until the lobby's 30 s poll timeout). The same request exists in 3.6 servers: nothing new on the wire.
  void spect_reg_answer(const LobbyResult& r, unsigned gen, const std::string& room, const std::string& server) {
    if (gen == spect_reg_gen && sp.on && sp.lobby) {
      spect_answer(r, true);
      return;
    }
    if (!r.ok || r.response.kind != ServerResponse::Kind::Spectating || !svc.lobby_client) return;
    blt2::spect::lobby::Spectating x;
    std::string err;
    if (!blt2::spect::lobby::parse_spectating(r.response.raw, x, &err)) return;
    if (x.spect < 0 || x.spect_token.empty()) return;   // [T-CILA3 REV-2] no seat to give back: nothing is sent, nothing logged
    // [3.7 T-CILA7 REJOIN-KEY] a late RejoinRoom answer: the server spent the key that was sent and handed out the next one here
    // (the LeaveSpectate below does not give the old one back). Keep the new key, or the next «Oyuna dön» is refused (REJOIN_DENIED)
    if (rj.have && room == rj.room_id && server == rj.server) {
      json::Value v;
      std::string jerr;
      if (json::parse(r.response.raw, v, &jerr) && v.is_object() && !v.members().empty()) {
        const json::Value* rjv = v.members()[0].second.find("rejoin");
        const json::Value* key = rjv && rjv->is_object() ? rjv->find("key") : nullptr;
        if (key && key->is_string() && key->as_string().size() == 32 && key->as_string() != rj.key) {
          const bool offered = rj.offered, voluntary = rj.voluntary;   // rejoin_store resets the offer flags: the seat is still a statue
          const double gone_since = rj.gone_since;
          rejoin_store(rj.server, rj.room_id, rj.slot, key->as_string());
          rj.offered = offered;
          rj.voluntary = voluntary;
          rj.gone_since = gone_since;
          event("rejoin_late_key", "{\"room\":" + jstr(room) + "}");   // never the key
        }
      }
    }
    event("spectate_late_leave", "{\"room\":" + jstr(room) + "}");
    LobbyClient* client = svc.lobby_client;
    ClientRequest lr;
    lr.kind = ClientRequest::Kind::LeaveSpectate;
    lr.room_id = room;
    lr.spect = x.spect;
    lr.spect_token = x.spect_token;
    jobs.run("spect_leave_late", [this, client, server, lr]() { (void)client->request(server, lobby_port, lr, 0); });
  }
  // [3.7 X-KAPI3 XG2-4] the server of a lost watch answers again: a new registration for the same room, so a match that still runs is watched
  // from its next round and an idle room's next game as before; a room that is gone says so (spect_error_card)
  void spect_resume(bool alive) {
    const SpectApp old = sp;
    const bool ui = su.from_ui;
    const std::string name = su.room_name;
    event("spectate_resume", "{\"room\":" + jstr(old.room_id) + ",\"registration\":" + (alive ? "true" : "false") + "}");
    if (alive) spect_stop(true);   // the old registration goes at once
    spect_code = old.code;
    spect_resuming = true;
    // who asked for the next game and has not watched one yet still waits for the next one
    spect_room_verb(old.room_id + (old.mode == "next" && old.matches == 0 && !old.session ? " next" : " now"));
    su.from_ui = ui;
    if (su.room_name.empty()) su.room_name = name;
    sp.lost = true;   // the card stays until the answer
    sp.old_idx = old.idx;
    sp.old_token = old.token;
  }
  bool spect_unreachable() const {   // a plain watcher whose server does not answer (never while its view still runs)
    if (!sp.lobby || sp.session || sp.rejoin || sp.take) return false;
    return sp.lost || (sp.idx >= 0 && sp.last_ok >= 0 && now() - sp.last_ok >= kSpectLostS);
  }
  void spect_answer(const LobbyResult& r, bool reg) {
    if (!sp.on || !sp.lobby) return;
    if (!r.ok && reg && sp.lost) {   // [3.7 X-KAPI3] the resume got no answer either: the polls go on
      sp.idx = sp.old_idx;
      sp.token = sp.old_token;
      return;
    }
    if (r.ok) {
      const double silent = sp.last_ok < 0 ? 0 : now() - sp.last_ok;
      sp.last_ok = now();
      const bool gone = r.response.kind == ServerResponse::Kind::Error && r.response.code == std::optional<std::string>("SPECT_NOT_FOUND");
      if (!reg && sp.idx >= 0 && !sp.rejoin && !sp.take && !sp.file && (sp.lost || (gone && silent >= kSpectLostS))) {
        spect_resume(!gone);
        return;
      }
      if (reg) sp.lost = false;
    }
    if (!r.ok) {
      if (reg) {
        sp.failed = r.error.message;
        event("spectate_failed", "{\"error\":" + jstr(r.error.message) + "}");
        sp.on = false;
        if (sp.rejoin && rj.going) {   // [REJOIN-LAN] the server did not answer RejoinRoom: no endless "Oyuna dönülüyor"
          rj.going = false;
          rj.ended = "unreachable";
          event("rejoin_failed", "{\"code\":\"UNREACHABLE\"}");
          // this device's own LAN server child is gone (the host's machine or the child was closed): the relay died with it,
          // so the match is over; any other unreachable server may be this device's own link: the key stays for a retry
          const std::string host = sp.server.substr(0, sp.server.rfind(':'));
          const bool own_server = host == "127.0.0.1" || host == "localhost" || host == "[::1]" || (!local_ip.empty() && host == local_ip);
          if (own_server) {
            rejoin_forget("server_gone");
            rejoin_card_impossible("REJOIN_ENDED");
          } else {
            rejoin_card_impossible("REJOIN_LINK");
          }
        }
      }
      return;   // a failed poll: the next one in a second
    }
    if (r.response.kind == ServerResponse::Kind::Error) {
      if (reg && sp.take && sp.seed && (r.response.code == std::optional<std::string>("SEED_NO_HOST") ||
                                        r.response.code == std::optional<std::string>("SEED_OFF"))) {
        // [DURUM-YOLLAR] no state transfer in this match: the seat is taken the way it was before (from set 0)
        event("durum_take_plain", "{\"code\":" + jstr(r.response.code.value_or("")) + "}");
        const bool ui = su.from_ui;
        take_plain_next = true;
        spect_room_verb(sp.room_id + " take " + sp.server);
        su.from_ui = ui;
        return;
      }
      if (reg && !sp.rejoin && (r.response.code == std::optional<std::string>("ROOM_CODE") || r.response.code == std::optional<std::string>("ROOM_CODE_RATE"))) {
        // [3.5 SEC-8] the code was refused: the watch / take ends and the code card comes back with the line
        const std::string room = sp.room_id, server = sp.server;
        const int mode = sp.take ? 2 : 1, err = r.response.code == std::optional<std::string>("ROOM_CODE") ? 1 : 2;
        event("spectate_failed", "{\"error\":\"room code\"}");
        spect_code.reset();
        spect_stop(false);
        join_code_open(server, room, 0, err, mode);
        return;
      }
      event("spectate_failed", "{\"error\":" + jstr(r.response.message) + ",\"code\":" + jstr(r.response.code.value_or("")) + "}");
      sp.failed = r.response.code.value_or(r.response.message);
      const bool was_rejoin = sp.rejoin;
      if (was_rejoin && !reg && (r.response.code == std::optional<std::string>("KICKED") || r.response.code == std::optional<std::string>("KICK_BANNED"))) {
        rejoin_kicked(*r.response.code);   // [3.6 KATIL-1] the host kicked the returned player again
        return;
      }
      if (was_rejoin && rj.going && !reg && r.response.code.value_or("") == "SPECT_NOT_FOUND") {
        // [REJOIN-1] the lobby dropped the returning station's registration: the match ended (its keys went with it)
        rj.going = false;
        spect_stop(false);
        rejoin_view_end("room_end");
        return;
      }
      if (sp.take && !reg && r.response.code.value_or("") == "SPECT_NOT_FOUND") {
        // [BOT-2] the lobby dropped the newcomer's registration: the match ended before its seat (still catching up or
        // watching): the view ends as at the match end ("Oyun bitti.", the room list), not with the refusal card
        take_view_end("room_end");
        return;
      }
      if (was_rejoin) rj.going = false;   // [REJOIN-1] not a "Vazgeç": the stop below ends the view
      const bool had_session = sp.session || sp.matches > 0 || sp.idx >= 0 || sp.old_idx >= 0;   // [SEY-9] the watch was running (a gone room then says so)
      spect_stop(false);
      const bool was_take = sp.take;
      if (was_rejoin) rejoin_answer_error(r.response.code.value_or("REJOIN_FAILED"));
      else if (was_take) take_error_card(r.response.code.value_or(""), tk.join);   // [BOT-1] [GEC-1]
      else spect_error_card(r.response.code.value_or(""), had_session);   // [SEY-9]
      return;
    }
    if (r.response.kind != ServerResponse::Kind::Spectating) return;
    spect_code.reset();   // [3.5 SEC-8] the registration is in: the code is not needed again
    blt2::spect::lobby::Spectating x;
    std::string err;
    if (!blt2::spect::lobby::parse_spectating(r.response.raw, x, &err)) return;
    sp.idx = x.spect;
    sp.token = x.spect_token;
    su.players.clear();   // [SEY-9] who plays (name, aid) and how many watch, for the viewer's panels
    for (const auto& pl : x.view.players)
      if (pl.aid && *pl.aid >= 0 && *pl.aid < kMaxPlayers) su.players.emplace_back(*pl.aid, pl.name);
    su.spectators = x.view.spectators;
    sp.turbo = x.view.turbo ? turbo_choice(static_cast<int>(std::min<uint32_t>(*x.view.turbo, 99u))) : 0;   // [3.7 M-PARTI2] a 3.7 server's room turbo (absent: off, or an older server)
    sp.cush = x.view.cush ? room_cush_choice(static_cast<int>(std::min<uint32_t>(*x.view.cush, 99u))) : kRoomCushPlayer;   // [3.7 X-GIRIS H-222]
    if (!x.view.room_name.empty()) su.room_name = x.view.room_name;
    if (sp.rejoin) {   // [REJOIN-1] the returning station's seat and the NEXT return key (the one just used is spent)
      json::Value v;
      std::string jerr;
      if (json::parse(r.response.raw, v, &jerr) && v.is_object() && !v.members().empty()) {
        const json::Value* rjv = v.members()[0].second.find("rejoin");
        const json::Value* aid = rjv && rjv->is_object() ? rjv->find("aid") : nullptr;
        const json::Value* key = rjv && rjv->is_object() ? rjv->find("key") : nullptr;
        if (aid && aid->is_int() && aid->as_int() >= 0 && aid->as_int() <= 7) sp.rejoin_aid = int(aid->as_int());
        if (key && key->is_string() && key->as_string().size() == 32 && key->as_string() != rj.key)
          rejoin_store(rj.server, rj.room_id, rj.slot, key->as_string());
      }
      if (sp.rejoin_aid < 0) {
        spect_stop(true);
        rejoin_answer_error("REJOIN_FAILED");
        return;
      }
    }
    if (sp.rejoin || sp.take) {   // [3.5 RJ-SES] the voice seat of a station that plays without a lobby seat (kicked, app restarted, newcomer)
      json::Value v;
      std::string jerr;
      int vs = -1;
      std::string vk;
      if (json::parse(r.response.raw, v, &jerr) && v.is_object() && !v.members().empty()) {
        const json::Value* vo = v.members()[0].second.find("voice");
        const json::Value* slot = vo && vo->is_object() ? vo->find("slot") : nullptr;
        const json::Value* key = vo && vo->is_object() ? vo->find("voice_key") : nullptr;
        if (slot && slot->is_int() && slot->as_int() >= 0 && slot->as_int() <= 7 && key && key->is_string() && key->as_string().size() == 32) {
          vs = int(slot->as_int());
          vk = key->as_string();
        }
      }
      if (vs != sp.voice_slot || vk != sp.voice_key) {
        sp.voice_slot = vs;
        sp.voice_key = vk;
        event("spectate_voice", "{\"slot\":" + std::to_string(vs) + "}");   // never the key
      }
    }
    if (sp.rejoin) {   // [3.6 D-KUCUK H-341] the match's bets for a station without a lobby seat (absent: a server of 3.5 or `--bets off`)
      su.rj_bets = false;
      su.rj_seats.clear();
      su.rj_list.clear();
      json::Value v;
      std::string jerr;
      if (json::parse(r.response.raw, v, &jerr) && v.is_object() && !v.members().empty()) {
        const json::Value* bo = v.members()[0].second.find("bets");
        const json::Value* sl = bo && bo->is_object() ? bo->find("slots") : nullptr;
        const json::Value* ls = bo && bo->is_object() ? bo->find("list") : nullptr;
        bool good = sl && sl->is_array() && ls && ls->is_array() && sl->items().size() == x.view.players.size();
        // the returned station's own seat is usually not among the lobby's players (the lobby dropped its member while it was away): its
        // seat is the one RejoinRoom named (`rejoin`: slot, aid), its name its own
        int own_slot = -1;
        if (const json::Value* rjv = v.members()[0].second.find("rejoin"); rjv && rjv->is_object())
          if (const json::Value* rsl = rjv->find("slot"); rsl && rsl->is_int() && rsl->as_int() >= 0 && rsl->as_int() < kMaxPlayers) own_slot = int(rsl->as_int());
        std::vector<SpectUi::RjSeat> seats;
        std::vector<BetWire> list;
        for (size_t i = 0; good && i < x.view.players.size(); ++i) {
          const json::Value& e = sl->items()[i];
          const auto& pl = x.view.players[i];
          if (!e.is_int() || e.as_int() < 0 || e.as_int() >= kMaxPlayers) {
            good = false;
            break;
          }
          if (pl.aid && *pl.aid >= 0 && *pl.aid < kMaxPlayers) seats.push_back({*pl.aid, int(e.as_int()), pl.name});

        }
        for (size_t i = 0; good && ls && i < ls->items().size(); ++i) {
          const json::Value& e = ls->items()[i];
          const json::Value* a = e.is_object() ? e.find("slot") : nullptr;
          const json::Value* b = e.is_object() ? e.find("pick") : nullptr;
          const json::Value* c = e.is_object() ? e.find("pts") : nullptr;
          const json::Value* d = e.is_object() ? e.find("rnd") : nullptr;
          if (!a || !b || !c || !d || !a->is_int() || !b->is_int() || !c->is_int() || !d->is_int() || a->as_int() < 0 || a->as_int() > 255 ||
              b->as_int() < 0 || b->as_int() > 255 || c->as_int() < 0 || c->as_int() > 255 || d->as_int() < 0 || d->as_int() > 0xFFFFFFFFll) {
            good = false;
            break;
          }
          BetWire w{int(a->as_int()), int(b->as_int()), int(c->as_int()), uint32_t(d->as_int()), std::nullopt};
          if (const json::Value* at = e.find("at"); at && at->is_int() && at->as_int() >= 0 && at->as_int() <= 0xFFFFFFFFll) w.at = uint32_t(at->as_int());
          list.push_back(w);
        }
        if (good && own_slot >= 0 && sp.rejoin_aid >= 0 && sp.rejoin_aid < kMaxPlayers) {
          bool have_own = false;
          for (const auto& e : seats) have_own = have_own || e.slot == own_slot || e.aid == sp.rejoin_aid;
          if (!have_own) {
            std::string nm = utf8::trim(settings.player_name);
            if (nm.empty() || nm == "Bomber1") nm = "Bomber" + std::to_string(sp.rejoin_aid + 1);   // as the server names it
            seats.push_back({sp.rejoin_aid, own_slot, nm});
          }
        } else {
          good = false;   // no seat to place the picks for
        }
        if (good) {
          su.rj_bets = true;
          su.rj_seats = std::move(seats);
          su.rj_list = std::move(list);
        }
      }
    }
    if (x.view.state != sp.view_state) {
      sp.view_state = x.view.state;
      event("spectate_view", "{\"state\":" + jstr(x.view.state) + ",\"players\":" + std::to_string(x.view.players.size()) +
                                 ",\"spectators\":" + std::to_string(x.view.spectators) + "}");
    }
    if (x.launch && x.launch->ticket != sp.ticket) {   // a ticket for the running (or a new) relay room
      const std::string relay = x.launch->relay_addr.value_or(relay_from_lobby(sp.server, local_ip, lobby_port));
      const bool next = sp.mode == "next" && sp.matches == 0 && x.view.in_game && sp.ticket.empty();
      if (!sp.session) spect_link_up(relay, x.launch->ticket, next);
      else {   // the new ticket waits until the running view ended
        sp.relay = relay;
        sp.ticket = x.launch->ticket;
        sp.next = false;
      }
    }
  }
  // [3.7 N-DONUS] a session end's short code for the server's log (LeaveSpectate `end`, proto/lobby.rs end_code: a-z 0-9 _ @, at most
  // 40): "diverged_rec@<set>" (OwnRecordCheck: this seat's own record), "diverged_rng@<set>" (the BOT-2 RNG word), "diverged_stall",
  // "diverged", "link", "rejoin_refused_<n>", "take_refused_<n>", or the end word itself (closed, result, room_end, ...)
  static std::string spect_end_code(const std::string& why) {
    auto set_of = [&](const char* key) -> std::string {
      const size_t at = why.find(key);
      if (at == std::string::npos) return "";
      size_t i = at + std::strlen(key), j = i;
      while (j < why.size() && j - i < 12 && why[j] >= '0' && why[j] <= '9') ++j;
      return why.substr(i, j - i);
    };
    std::string code;
    if (why.rfind("diverged", 0) == 0) {
      if (why.find("record of input") != std::string::npos) code = "diverged_rec@" + set_of("(set ");
      else if (why.find("RNG at input") != std::string::npos) code = "diverged_rng@" + set_of("set ");
      else if (why.find("took no set") != std::string::npos) code = "diverged_stall";
      else code = "diverged";
    } else if (why.rfind("link", 0) == 0) {
      code = "link";
    } else if (why.rfind("rejoin_refused: ", 0) == 0 || why.rfind("take_refused: ", 0) == 0) {
      code = why.substr(0, why.find(':')) + "_" + set_of(": ");
    } else {
      code = why;
    }
    std::string out;
    for (char c : code)
      if (out.size() < 40 && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '@')) out += c;
    while (!out.empty() && (out.back() == '@' || out.back() == '_')) out.pop_back();
    return out.empty() ? "other" : out;
  }
  void spect_stop(bool leave_lobby_seat) {
    std::shared_ptr<session::SpectatorLink> last = sp.link;
    if (sp.lobby && leave_lobby_seat && sp.idx >= 0 && svc.lobby_client) {
      LobbyClient* client = svc.lobby_client;
      ClientRequest req;
      req.kind = ClientRequest::Kind::LeaveSpectate;
      req.room_id = sp.room_id;
      req.spect = sp.idx;
      req.spect_token = sp.token;
      req.spect_end = sp.end_code.empty() ? std::string("app") : sp.end_code;   // [3.7 N-DONUS]
      log_file("[spect] leave: end " + *req.spect_end + (sp.rejoin ? " (return)" : sp.take ? " (take)" : ""));
      const std::string server = sp.server;
      // [3.7 N-CILA] N-HOSTDONUS KI-4: a returned player that leaves by the menu says so BEFORE its relay session ends; the other way
      // round the others read the end alone for a moment, and it reads as a drop ("koptu")
      std::shared_ptr<session::SpectatorLink> after;
      if (sp.rejoin && last && (*req.spect_end == "gave_up" || *req.spect_end == "user") && last->status().rejoin_live_aid >= 0) after = last;
      if (jobs.run("spect_leave", [client, server, req, this, after]() {
            (void)client->request(server, lobby_port, req, 0);
            if (after) after->stop();
          }) && after)
        last.reset();
    }
    sp.end_code.clear();
    if (sp.file) spect_file_left();   // [3.7 P-CILA4]
    if ((sp.session || sp.file_ended) && session_active) end_session(false);   // [B5-FMT2] also a server replay paused at its end
    if (last) last->stop();
    const bool was = sp.on;
    sp.link.reset();
    sp.on = false;
    sp.file = false;   // [B5-2]
    sp.session = false;
    su.catching = false;
    su.rj_bets = false;   // [3.6 D-KUCUK H-341]
    su.rj_seats.clear();
    su.rj_list.clear();
    if (was && su.card) {   // [SEY-9] the waiting / catch-up card goes with the watch
      if (problem && problem->notice) clear_problem();
      su.card = false;
    }
    if (was) event("spectate_stopped", "{}");
  }
  // ───────────── [3.7 P-LANCAST] the LAN room owner's internet cast (docs/v37/P-LANCAST.md, owner ruling 354) ─────────────
  // The owner of a LAN room (the room's state carries `cast_ok`: its server keeps the set store) may let the room's matches be
  // watched over the internet: the room screen's switch (off by default, this room only, privacy). While it is on:
  //  * the internet server (whose RoomList carries `cast_rooms`) gets a watch-only cast room (CastOpen, then CastPoll every second
  //    with the room's player names, whether a match runs and a match counter; CastClose at the end);
  //  * the LAN server gets the cast registration (CastHost on: every member's state carries `cast`, the badge; PollSpectate every
  //    3 s brings its ticket while a match runs; CastHost off at the end);
  //  * during a match whose two tickets are known, the forwarder (cfg.cast_link, lansrv/src/cast_link.h) carries the LAN relay's
  //    records up to the internet relay. The LAN match never waits for any of it.
  // A refusal (an internet server without casts, a full server, a LAN server that does not take it) turns the switch off with a toast.
  struct CastApp {
    bool want = false;
    std::string room, lan, inet;   // the LAN room, its server, the internet server
    int slot = -1;
    std::optional<std::string> token;
    double first = 0;
    // the LAN registration
    bool lan_reg = false;
    int lan_spect = -1;
    std::string lan_tok, lan_ticket, lan_relay;
    double lan_next = 0, lan_keep = 0;
    // the internet cast room
    bool inet_open = false;
    std::string inet_room, inet_tok, up_ticket, up_relay;
    double inet_next = 0, poll_t = 0;
    int watchers = 0;
    uint32_t match_n = 0;
    bool was_in_game = false;
    // the forwarder of the running match
    std::shared_ptr<cast::Link> link;
    std::string link_lan, link_up, link_phase;
    double link_t = 0;
  } ca;
  bool cast_room_owner(const LobbySnapshot& s) const {
    for (const auto& p : s.room.players)
      if (p.slot == s.slot) return p.is_host;
    return false;
  }
  // the switch is offered: a LAN room this device owns, whose server takes CastHost, an internet server set, a build that casts
  bool cast_possible() const {
    if (!cfg.cast_link || cfg.watch_identity.empty() || room_mode != RoomMode::Lan || sp.on || rh.active || inet_addr().empty())
      return false;
    const std::optional<LobbySnapshot> s = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    return s && s->room.cast_ok && cast_room_owner(*s);
  }
  std::vector<std::string> cast_players(const LobbySnapshot& s) const {
    std::vector<std::string> v;
    for (const auto& p : s.room.players) v.push_back(p.name);
    return v;
  }
  std::string cast_host_name(const LobbySnapshot& s) const {
    for (const auto& p : s.room.players)
      if (p.is_host) return p.name;
    return std::string();
  }
  void cast_link_stop(const char* why) {
    if (!ca.link) return;
    const cast::LinkStatus st = ca.link->status();
    ca.link->stop();
    ca.link.reset();
    event("cast_link_end", "{\"why\":" + jstr(why) + ",\"records_in\":" + std::to_string(st.records_in) + ",\"records_up\":" +
                               std::to_string(st.records_up) + ",\"bytes_up\":" + std::to_string(st.bytes_up) + ",\"dropped\":" +
                               std::to_string(st.dropped) + ",\"overflows\":" + std::to_string(st.overflows) + ",\"up\":" + jstr(st.up) +
                               ",\"lan\":" + jstr(st.lan) + "}");
    ca.link_lan.clear();
    ca.link_up.clear();
    ca.link_phase.clear();
  }
  // the switch goes off (or the room is left): the forwarder stops, the internet room and the LAN registration are closed
  void cast_stop(const char* why) {
    if (!ca.want) return;
    cast_link_stop(why);
    LobbyClient* client = svc.lobby_client;
    if (client && ca.inet_open) {
      ClientRequest r;
      r.kind = ClientRequest::Kind::Cast;
      r.log_line = cast::cast_close_line(ca.inet_room, ca.inet_tok);
      const std::string server = ca.inet;
      jobs.run("cast_close", [client, server, r]() { (void)client->request(server, kDefaultLobbyPort, r, 0); });
    }
    if (client && ca.lan_reg) {
      ClientRequest r;
      r.kind = ClientRequest::Kind::Cast;
      r.log_line = cast::cast_host_line(ca.room, ca.slot, ca.token, cfg.watch_identity, false);
      const std::string server = ca.lan;
      jobs.run("cast_host_off", [this, client, server, r]() { (void)client->request(server, lobby_port, r, 0); });
    }
    event("cast_off", "{\"why\":" + jstr(why) + ",\"matches\":" + std::to_string(ca.match_n) + "}");
    ca = CastApp{};
  }
  // the owner's switch (UiActionKind::SetRoomCast, the automation verb `cast on|off`)
  void cast_set(bool on, const char* by) {
    if (!on) {
      cast_stop(by);
      return;
    }
    if (ca.want) return;
    const std::optional<LobbySnapshot> s = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    if (!s || !cast_possible()) {
      event("cast_refused", "{\"why\":\"not_possible\"}");
      return;
    }
    ca = CastApp{};
    ca.want = true;
    ca.room = s->room_id;
    ca.lan = s->server_addr;
    ca.slot = s->slot;
    ca.token = s->token;
    ca.inet = inet_addr();
    ca.first = ca.inet_next = ca.lan_next = now();
    ca.was_in_game = s->room.in_game;
    if (s->room.in_game) ca.match_n = 1;   // turned on mid-match: this match is the first one
    event("cast_on", "{\"by\":" + jstr(by) + ",\"in_game\":" + std::string(s->room.in_game ? "true" : "false") + "}");
  }
  // a refusal or a lost server ends the cast with a toast (the code names why; texts: ruling 429)
  void cast_refused(const std::string& code, const char* where) {
    event("cast_refused", "{\"code\":" + jstr(code) + ",\"where\":" + jstr(where) + "}");
    if (code == cast::kOff || code == "NO_CODE")
      toast(UiText("İnternet sunucusu yerel oda yayını almıyor.", "The internet server does not take LAN room casts."), ToastKind::Warn);
    else if (code == cast::kFull || code == "SPECT_FULL")
      toast(UiText("Sunucuda yayın yeri yok.", "The server has no room for another cast."), ToastKind::Warn);
    else
      toast(UiText("İnternetten izletme açılamadı.", "Watching over the internet could not be turned on."), ToastKind::Warn);
    cast_stop("refused");
  }
  static std::string cast_err_code(const LobbyResult& r) {
    if (!r.ok || r.response.kind != ServerResponse::Kind::Error) return std::string();
    return r.response.code.value_or("NO_CODE");
  }
  void cast_tick() {
    if (!ca.want) return;
    const double t = now();
    const std::optional<LobbySnapshot> s = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    if (!s || s->room_id != ca.room || s->server_addr != ca.lan) return cast_stop("left");
    if (!cast_room_owner(*s)) return cast_stop("not_owner");
    if (sp.on) return cast_stop("watching");
    LobbyClient* client = svc.lobby_client;
    if (!client) return;
    const bool in_game = s->room.in_game;
    if (in_game && !ca.was_in_game) {   // a new LAN match: new tickets on both sides, asked for at once
      ++ca.match_n;
      ca.lan_ticket.clear();
      ca.up_ticket.clear();
      ca.lan_keep = ca.poll_t = 0;
    }
    if (!in_game && ca.was_in_game) {
      ca.lan_ticket.clear();
      ca.up_ticket.clear();
      ca.poll_t = 0;
    }
    ca.was_in_game = in_game;
    // ── the internet cast room ──
    if (!ca.inet_open && t >= ca.inet_next && !jobs.busy("cast_open")) {
      if (t - ca.first > 30.0) return cast_refused("NET", "inet");
      ca.inet_next = t + 2.0;
      ClientRequest r;
      r.kind = ClientRequest::Kind::Cast;
      r.log_line = cast::cast_open_line(s->room.room_name, cast_host_name(*s), cast_players(*s), cfg.watch_identity, own_engine_name());
      const std::string server = ca.inet, room = ca.room;
      jobs.run("cast_open", [this, client, server, r, room]() {
        const LobbyResult res = client->request(server, kDefaultLobbyPort, r, 0);
        post_result([this, res, room]() {
          if (!ca.want || ca.room != room || ca.inet_open) return;
          cast::State st;
          if (res.ok && res.response.kind == ServerResponse::Kind::CastState && cast::parse_state(res.response.raw, &st)) {
            ca.inet_open = true;
            ca.inet_room = st.room_id;
            ca.inet_tok = st.cast_token;
            ca.watchers = st.watchers;
            ca.poll_t = 0;
            event("cast_room", "{\"room\":" + jstr(st.room_id) + "}");
            return;
          }
          const std::string code = cast_err_code(res);
          if (!code.empty()) cast_refused(code, "inet");   // no answer: again in two seconds
        });
      });
    }
    if (ca.inet_open && t - ca.poll_t >= cast::kPollEveryS && !jobs.busy("cast_poll")) {
      ca.poll_t = t;
      ClientRequest r;
      r.kind = ClientRequest::Kind::Cast;
      r.log_line = cast::cast_poll_line(ca.inet_room, ca.inet_tok, cast_players(*s), in_game, ca.match_n, cfg.watch_identity, own_engine_name());
      const std::string server = ca.inet, room = ca.room;
      const uint32_t mn = ca.match_n;
      jobs.run("cast_poll", [this, client, server, r, room, mn]() {
        const LobbyResult res = client->request(server, kDefaultLobbyPort, r, 0);
        post_result([this, res, room, mn]() {
          if (!ca.want || ca.room != room || !ca.inet_open) return;
          cast::State st;
          if (res.ok && res.response.kind == ServerResponse::Kind::CastState && cast::parse_state(res.response.raw, &st)) {
            ca.watchers = st.watchers;
            if (mn == ca.match_n && ca.was_in_game && st.launch) {
              ca.up_ticket = st.launch->ticket;
              ca.up_relay = st.launch->relay_addr.value_or(relay_from_lobby(ca.inet, local_ip, kDefaultLobbyPort));
            } else if (!st.launch) {
              ca.up_ticket.clear();
            }
            return;
          }
          const std::string code = cast_err_code(res);
          if (code == cast::kNotFound) {   // the server closed the cast room (a long silence): open a new one
            ca.inet_open = false;
            ca.inet_next = now();
            ca.first = now();
            ca.up_ticket.clear();
            event("cast_room_lost", "{}");
          } else if (!code.empty()) {
            cast_refused(code, "poll");
          }
        });
      });
    }
    // ── the LAN registration ──
    if (!ca.lan_reg && t >= ca.lan_next && !jobs.busy("cast_host")) {
      if (t - ca.first > 30.0) return cast_refused("NET", "lan");
      ca.lan_next = t + 2.0;
      ClientRequest r;
      r.kind = ClientRequest::Kind::Cast;
      r.log_line = cast::cast_host_line(ca.room, ca.slot, ca.token, cfg.watch_identity, true);
      const std::string server = ca.lan, room = ca.room;
      jobs.run("cast_host", [this, client, server, r, room]() {
        const LobbyResult res = client->request(server, lobby_port, r, 0);
        post_result([this, res, room]() {
          if (!ca.want || ca.room != room || ca.lan_reg) return;
          blt2::spect::lobby::Spectating x;
          std::string err;
          if (res.ok && res.response.kind == ServerResponse::Kind::Spectating && blt2::spect::lobby::parse_spectating(res.response.raw, x, &err)) {
            ca.lan_reg = true;
            ca.lan_spect = x.spect;
            ca.lan_tok = x.spect_token;
            ca.lan_keep = now();
            if (x.launch && ca.was_in_game) {
              ca.lan_ticket = x.launch->ticket;
              ca.lan_relay = x.launch->relay_addr.value_or(relay_from_lobby(ca.lan, local_ip, lobby_port));
            }
            event("cast_registered", "{\"spect\":" + std::to_string(x.spect) + "}");
            return;
          }
          const std::string code = cast_err_code(res);
          if (!code.empty()) cast_refused(code, "lan");
        });
      });
    }
    // the registration's heartbeat (30 s) and its ticket: every 3 s, every second while a running match has none yet
    const double keep_every = in_game && ca.lan_ticket.empty() ? 1.0 : 3.0;
    if (ca.lan_reg && t - ca.lan_keep >= keep_every && !jobs.busy("cast_keep")) {
      ca.lan_keep = t;
      ClientRequest r;
      r.kind = ClientRequest::Kind::PollSpectate;
      r.room_id = ca.room;
      r.spect = ca.lan_spect;
      r.spect_token = ca.lan_tok;
      const std::string server = ca.lan, room = ca.room;
      const uint32_t mn = ca.match_n;
      jobs.run("cast_keep", [this, client, server, r, room, mn]() {
        const LobbyResult res = client->request(server, lobby_port, r, 0);
        post_result([this, res, room, mn]() {
          if (!ca.want || ca.room != room || !ca.lan_reg) return;
          blt2::spect::lobby::Spectating x;
          std::string err;
          if (res.ok && res.response.kind == ServerResponse::Kind::Spectating && blt2::spect::lobby::parse_spectating(res.response.raw, x, &err)) {
            if (x.launch && mn == ca.match_n && ca.was_in_game) {
              ca.lan_ticket = x.launch->ticket;
              ca.lan_relay = x.launch->relay_addr.value_or(relay_from_lobby(ca.lan, local_ip, lobby_port));
            } else if (!x.launch) {
              ca.lan_ticket.clear();
            }
            return;
          }
          if (cast_err_code(res) == "SPECT_NOT_FOUND") {   // the registration timed out at the LAN server: again
            ca.lan_reg = false;
            ca.lan_next = now();
            ca.first = now();
            ca.lan_ticket.clear();
            event("cast_registration_lost", "{}");
          }
        });
      });
    }
    // ── the forwarder of the running match ──
    const bool want_link = in_game && !ca.lan_ticket.empty() && !ca.up_ticket.empty();
    if (ca.link && (!want_link || ca.link_lan != ca.lan_ticket || ca.link_up != ca.up_ticket)) cast_link_stop(want_link ? "new_tickets" : "match_end");
    if (want_link && !ca.link && t >= ca.link_t) {
      cast::LinkConfig c;
      c.lan_relay = ca.lan_relay;
      c.lan_ticket = ca.lan_ticket;
      c.up_relay = ca.up_relay;
      c.up_ticket = ca.up_ticket;
      c.watch = cfg.watch_identity;
      c.rom_path = setup_on ? setup.path(0) : cfg.rom_path;
      std::string e;
      ca.link = cfg.cast_link(c, &e);
      if (!ca.link) {
        ca.link_t = t + 5.0;
        event("cast_link_failed", "{\"error\":" + jstr(e) + "}");
      } else {
        ca.link_lan = ca.lan_ticket;
        ca.link_up = ca.up_ticket;
        event("cast_link_start", "{\"match\":" + std::to_string(ca.match_n) + "}");
      }
    }
    if (ca.link) {
      const cast::LinkStatus st = ca.link->status();
      const std::string ph = st.lan + "/" + st.up;
      if (ph != ca.link_phase) {
        ca.link_phase = ph;
        event("cast_link", "{\"lan\":" + jstr(st.lan) + ",\"up\":" + jstr(st.up) + ",\"records_up\":" + std::to_string(st.records_up) + "}");
      }
    }
  }

  // ───────────── [3.6 DURUM-UYGULAMA] the round-start state transfer (docs/v36/DURUM-UYGULAMA.md, ruling 287) ─────────────
  // Only with the durum flag (BLT2_DURUM=1) in a build whose host filled AppConfig::durum_link; off = nothing below runs.
  //  * the uploader: the host of a room match registers its seed session (SeedHost), keeps it (PollSpectate, 3 s), and
  //    its agent (session/durum_link.h) sends every container the core captures; SeedPoll (0.4 s) brings the questions;
  //  * the question card (UiDurum::asks): "Evet" / "Hayır" (DurumAnswer). The silence rule (H-299): a question with no
  //    answer when the host's core captures its next J (the next round start) is answered "no" by the app; the relay then
  //    tells the newcomer (REFUSED). A returning player (ret) is never asked (ruling 287 item 2);
  //  * the held OK: while a granted newcomer (or a returning player) is not READY, the host's A on Results does not reach
  //    the game (session_api.h durum_set_ok_hold) until the relay's 1-minute cap (MISSED) or this app's own guard, 65 s from
  //    the screen's J for the whole screen ([3.7 R-DURUM] app/durum_rules.h ok_hold; H-373);
  //  * the newcomer: only the gates' hook here (BLT2_DURUM_TEST_NEWCOMER, the host's own app loads: H-281); job 5 moves the
  //    real "Yerine geç" / "Oyuna dön" onto it.
  struct DurumAsk {
    double seen = 0;
    uint32_t j_at = 0;        // the uploader's J count when the question came (the silence rule's clock)
    bool on_results = false;  // it came while Results was up (the newest container a J)
    bool answered = false, accept = false, silent = false;
    std::string name;
  };
  struct DurumApp {
    bool up_want = false, up_off = false;
    bool up_had = false;        // [3.7 N-CILA] this match had an uploader: a lost one is registered again
    int up_losts = 0;           // how often: the wait before the next registration doubles (2 s .. 60 s)
    double up_first = 0, up_next = 0, keep_t = 0, poll_t = 0;
    std::string server, room, token;
    int slot = -1;
    int up_spect = -1;
    std::string up_tok;
    std::shared_ptr<session::SpectatorLink> up;
    std::string up_phase;
    std::vector<SeedJoin> joins;
    std::map<int, DurumAsk> asks;
    std::map<int, double> granted_since;   // spect -> when this app first saw it granted / sent (the held OK's newcomers)
    uint64_t j_key_last = 0;    // the uploader's newest J last seen, and when it came (the Results screen's start):
    double j_t = 0;             // the held OK's cap runs from this J ([3.7 R-DURUM] H-373; ruling 287 item 4)
    int answers = 0;
    bool hold = false;
    std::string hold_name;
    double hold_left = 0;
    bool test_up_killed = false;   // [DURUM-CIHAZ A-091] BLT2_DURUM_TEST_KILL_UP done in this match
    // the test newcomer
    std::string nc_mode;
    int nc_phase = 0;          // 0 idle, 1 registering, 2 running
    double nc_next = 0, nc_keep_t = 0;
    int nc_spect = -1, nc_runs = 0, nc_done = 0;
    // after a join ended (done / refused) the next one waits for the next round start: the uploader's next R (one join per
    // round, as a real newcomer; re-asking on the same Results screen would hold its OK again and load the same J)
    bool nc_wait_r = false;
    uint32_t nc_wait_uploads = 0;
    // [3.7 R-DURUM] gates only (BLT2_DURUM_TEST_NC_REASK): the asks again on one Results screen, that screen's J count and
    // when the newcomer last registered
    int nc_reasks = 0;
    uint32_t nc_reask_j = 0;
    double nc_reg_t = 0;
    std::string nc_tok, nc_last;
    std::shared_ptr<session::SpectatorLink> nc;
    // what the newcomer's load brought (UiDurum restore_*)
    uint32_t restore_serial = 0, restore_tracker = 0;
    std::string restore_text;
  } du;

  // [DURUM-YOLLAR] ruling 288: on by default wherever the host built the link; BLT2_DURUM=0 | off | false is the code's kill
  // switch (comparison tests: every 3.6 path before the transfer, unchanged). No setting row (ruling 288).
  bool durum_on() const {
    if (const auto v = env("BLT2_DURUM")) {
      const std::string t = utf8::trim(*v);
      if (t == "0" || t == "off" || t == "false") return false;
    }
    return static_cast<bool>(cfg.durum_link);
  }
  // A room match starts (launch_room): the host's uploader is wanted; the test newcomer hook is read.
  void durum_match_begin(bool role_host, const std::string& server_addr) {
    durum_match_end("new_match");
    if (!durum_on()) return;
    const std::optional<LobbySnapshot> js = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    if (role_host && js && js->token) {
      du.up_want = true;
      du.server = js->server_addr.empty() ? server_addr : js->server_addr;
      du.room = js->room_id;
      du.token = *js->token;
      du.slot = js->slot;
      du.up_first = du.up_next = now() + 0.5;
    }
    if (auto m = env("BLT2_DURUM_TEST_NEWCOMER"); m && (*m == "take" || *m == "rejoin") && role_host) {
      du.nc_mode = *m;
      du.nc_next = now() + 2.0;
    }
    event("durum_match", "{\"host\":" + std::string(du.up_want ? "true" : "false") + ",\"newcomer_hook\":" + jstr(du.nc_mode) + "}");
  }
  void durum_leave_spect(int spect, const std::string& tok, const char* tag) {
    if (spect < 0 || tok.empty() || !svc.lobby_client) return;
    LobbyClient* client = svc.lobby_client;
    ClientRequest r;
    r.kind = ClientRequest::Kind::LeaveSpectate;
    r.room_id = du.room;
    r.spect = spect;
    r.spect_token = tok;
    const std::string server = du.server;
    jobs.run(tag, [this, client, server, r]() { (void)client->request(server, lobby_port, r, 0); });
  }
  void durum_nc_stop(const char* why) {
    if (du.nc) du.nc->stop();
    du.nc.reset();
    if (du.nc_phase != 0) {
      durum_leave_spect(du.nc_spect, du.nc_tok, "durum_nc_leave");
      event("durum_nc_end", "{\"why\":" + jstr(why) + ",\"phase\":" + jstr(du.nc_last) + "}");
    }
    du.nc_phase = 0;
    du.nc_spect = -1;
    du.nc_tok.clear();
    du.nc_last.clear();
  }
  void durum_match_end(const char* why) {
    const bool had = du.up_want || du.up || du.nc || !du.nc_mode.empty();
    if (du.up) du.up->stop();
    du.up.reset();
    if (du.up_spect >= 0) durum_leave_spect(du.up_spect, du.up_tok, "durum_up_leave");
    durum_nc_stop(why);
    if (du.hold) req.durum_ok_hold = false;
    const uint32_t rs = du.restore_serial, rt = du.restore_tracker;
    const std::string rtext = du.restore_text;
    du = DurumApp{};
    du.restore_serial = rs;   // the UI's applied-serial stays monotone
    du.restore_tracker = rt;
    du.restore_text = rtext;
    if (had) event("durum_end", "{\"why\":" + jstr(why) + "}");
  }
  void durum_answer(int spect, bool accept, const char* by) {
    auto it = du.asks.find(spect);
    if (it == du.asks.end() || it->second.answered || !svc.lobby_client) return;
    it->second.answered = true;
    it->second.accept = accept;
    it->second.silent = std::string(by) == "silence";
    ++du.answers;
    LobbyClient* client = svc.lobby_client;
    ClientRequest r;
    r.kind = ClientRequest::Kind::JoinAnswer;
    r.room_id = du.room;
    r.slot = du.slot;
    r.player_token = du.token;
    r.spect = spect;
    r.accept = accept;
    const std::string server = du.server;
    jobs.run("durum_answer_" + std::to_string(spect), [this, client, server, r, spect, accept]() {
      const LobbyResult res = client->request(server, lobby_port, r, 1);
      post_result([this, res, spect, accept]() {
        const std::string code = res.ok && res.response.kind == ServerResponse::Kind::Error ? res.response.code.value_or("?") : "";
        event("durum_answer_sent", "{\"spect\":" + std::to_string(spect) + ",\"accept\":" + (accept ? "true" : "false") +
                                       ",\"ok\":" + (res.ok && code.empty() ? "true" : "false") + ",\"code\":" + jstr(code) + "}");
      });
    });
    event("durum_answer", "{\"spect\":" + std::to_string(spect) + ",\"accept\":" + (accept ? "true" : "false") + ",\"by\":" + jstr(by) + "}");
  }
  void durum_seed_answer(const LobbyResult& r) {
    if (!du.up_want || du.up) return;
    // [DURUM-YOLLAR REV2-1] every refusal but SPECT_FULL ends it for this match at once: a server without transfer (SEED_OFF)
    // or an older one that does not know SeedHost (an Error without a code, which it counts as a strike) gets one per match
    const SeedHostNext next = seed_host_next(r);
    if (next == SeedHostNext::Off) {
      const bool is_err = r.response.kind == ServerResponse::Kind::Error;
      const std::string code = is_err ? r.response.code.value_or("") : "";
      du.up_off = true;   // this server (or this seat) has no transfer: not again in this match
      event("durum_seed_off", "{\"code\":" + jstr(is_err ? (code.empty() ? std::string("NO_CODE") : code) : std::string("BAD_KIND")) + "}");
      return;
    }
    if (next == SeedHostNext::Retry) {
      if (now() - du.up_first > 120 && !du.up_had) {
        du.up_off = true;
        event("durum_seed_off", "{\"code\":\"TIMEOUT\"}");
      }
      return;   // no answer (or no spectator place yet): again in a second
    }
    blt2::spect::lobby::Spectating x;
    std::string err;
    if (!blt2::spect::lobby::parse_spectating(r.response.raw, x, &err) || !x.launch) {
      du.up_off = true;
      event("durum_seed_off", "{\"code\":\"BAD_ANSWER\"}");
      return;
    }
    du.up_spect = x.spect;
    du.up_tok = x.spect_token;
    session::SpectatorConfig c;
    c.relay_addr = x.launch->relay_addr.value_or(relay_from_lobby(du.server, local_ip, lobby_port));
    c.ticket = x.launch->ticket;
    c.watch = cfg.watch_identity;
    c.rom_path = setup_on ? setup.path(0) : cfg.rom_path;
    c.seed = 1;
    c.seed_points = x.view.points;   // [G-SUNUCU-NOKTA] the server keeps round points: the replay points go up too
    std::string e = "no state transfer in this build";
    du.up = cfg.durum_link(c, &e);
    if (!du.up) {
      du.up_off = true;
      event("durum_seed_off", "{\"code\":\"LINK\",\"error\":" + jstr(e) + "}");
      return;
    }
    du.up_had = true;
    du.keep_t = du.poll_t = now();
    event("durum_upload_start", "{\"spect\":" + std::to_string(du.up_spect) + "}");
  }
  // [3.7 N-CILA] N-HOSTDONUS KI-2: the uploader's registration or its relay session is gone while the match runs here (the lobby line
  // was down for its 30 s, or the link failed): it is registered again, so that newcomers get the state from the next round on, and
  // the ones that wait keep waiting for something. A match that is over answers SEED_NOT_PARENT, which ends it (durum_seed_answer)
  void durum_up_lost(const char* why) {
    if (du.up) du.up->stop();
    du.up.reset();
    du.up_spect = -1;
    du.up_tok.clear();
    du.up_phase.clear();
    du.joins.clear();
    du.up_next = now() + std::min(60.0, double(2 << std::min(du.up_losts++, 5)));
    event("durum_up_lost", "{\"why\":" + jstr(why) + "}");
    durum_hold_off("uploader_gone");   // [DURUM-YOLLAR H-316] no uploader, no newcomer to wait for
  }
  void durum_poll_answer(const LobbyResult& r) {
    if (!du.up) return;
    if (!r.ok || r.response.kind != ServerResponse::Kind::SeedState) return;
    du.joins = r.response.seed_joins;
    const double t = now();
    const session::SeedStatus us = du.up->seed_status();
    for (const SeedJoin& j : du.joins) {
      if (j.state == "asked" && !j.ret && !du.asks.count(j.spect)) {
        DurumAsk a;
        a.seen = t;
        a.j_at = us.j_seen;
        a.on_results = us.last_point == 1;
        a.name = j.name;
        du.asks[j.spect] = a;
        event("durum_ask", "{\"spect\":" + std::to_string(j.spect) + "}");   // never the name (a player's)
        const auto ta = env("BLT2_DURUM_TEST_ANSWER");   // the gates' answer (yes | no | first-no | silent)
        if (ta && (*ta == "yes" || *ta == "no" || *ta == "first-no"))
          durum_answer(j.spect, *ta == "yes" || (*ta == "first-no" && du.answers > 0), "test");
      }
      if ((j.state == "granted" || j.state == "sent") && !du.granted_since.count(j.spect)) du.granted_since[j.spect] = t;
    }
    // questions the relay no longer holds as "asked" go (a later newcomer may get the same index)
    for (auto it = du.asks.begin(); it != du.asks.end();) {
      bool asked = false;
      for (const SeedJoin& j : du.joins) asked = asked || (j.spect == it->first && j.state == "asked");
      if (!asked && (it->second.answered || t - it->second.seen > 2.0)) it = du.asks.erase(it);
      else ++it;
    }
    for (auto it = du.granted_since.begin(); it != du.granted_since.end();) {
      bool on = false;
      for (const SeedJoin& j : du.joins) on = on || (j.spect == it->first && (j.state == "granted" || j.state == "sent"));
      if (!on) it = du.granted_since.erase(it);
      else ++it;
    }
  }
  void durum_tick() {
    if (!du.up_want && du.nc_mode.empty()) return;
    const double t = now();
    if (!session_active) {
      durum_match_end("session_end");
      return;
    }
    LobbyClient* client = svc.lobby_client;
    if (!client) return;
    // ── the uploader ──
    if (du.up_want && !du.up && !du.up_off && t >= du.up_next && !jobs.busy("durum_seed")) {
      du.up_next = t + 1.0;
      ClientRequest r;
      r.kind = ClientRequest::Kind::SeedHost;
      r.room_id = du.room;
      r.slot = du.slot;
      r.player_token = du.token;
      r.watch = cfg.watch_identity;
      const std::string server = du.server;
      jobs.run("durum_seed", [this, client, server, r]() {
        const LobbyResult res = client->request(server, lobby_port, r, 0);
        post_result([this, res]() { durum_seed_answer(res); });
      });
    }
    if (du.up) {
      const session::SeedStatus us = du.up->seed_status();
      if (us.phase != du.up_phase) {
        du.up_phase = us.phase;
        event("durum_upload", "{\"phase\":" + jstr(us.phase) + ",\"uploads\":" + std::to_string(us.uploads) + ",\"stored\":" +
                                  std::to_string(us.stored) + ",\"refused\":" + std::to_string(us.refused) + ",\"j\":" + std::to_string(us.j_seen) + "}");
      }
      if (t - du.keep_t >= 3.0 && !jobs.busy("durum_keep")) {   // the registration's heartbeat (the lobby drops it after 30 s)
        du.keep_t = t;
        ClientRequest r;
        r.kind = ClientRequest::Kind::PollSpectate;
        r.room_id = du.room;
        r.spect = du.up_spect;
        r.spect_token = du.up_tok;
        const std::string server = du.server;
        jobs.run("durum_keep", [this, client, server, r]() {
          const LobbyResult res = client->request(server, lobby_port, r, 0);
          post_result([this, res, r]() {
            if (du.up && du.up_tok == r.spect_token && res.ok && res.response.kind == ServerResponse::Kind::Error &&
                res.response.code.value_or("") == "SPECT_NOT_FOUND") {
              durum_up_lost("SPECT_NOT_FOUND");   // [3.7 N-CILA] the lobby dropped it (30 s without a word), or the match is over there
            }
          });
        });
      }
      if (t - du.poll_t >= 0.4 && !jobs.busy("durum_poll")) {
        du.poll_t = t;
        ClientRequest r;
        r.kind = ClientRequest::Kind::SeedPoll;
        r.room_id = du.room;
        r.slot = du.slot;
        r.player_token = du.token;
        const std::string server = du.server;
        jobs.run("durum_poll", [this, client, server, r]() {
          const LobbyResult res = client->request(server, lobby_port, r, 0);
          post_result([this, res]() { durum_poll_answer(res); });
        });
      }
      // the silence rule (H-299): no answer by the next J = "no". A J is captured as Results comes up, so the host always has
      // one whole Results screen with the question on it: asked during a round = the J after the next one; asked on Results =
      // the next J (the end of the coming round)
      std::vector<int> silent;
      for (const auto& [sp_i, a] : du.asks)
        if (!a.answered && us.j_seen > a.j_at + (a.on_results ? 0u : 1u)) silent.push_back(sp_i);
      for (int s : silent) durum_answer(s, false, "silence");
      // the held OK (ruling 287 items 1, 4): while Results is up (the newest container a J), a granted newcomer that is not
      // READY yet holds it. [3.7 R-DURUM H-373] at most 65 s from that J for the whole screen (app/durum_rules.h ok_hold):
      // the relay's cap is 1 minute from J, so a grant later on the screen (a player who leaves and comes back, P20-HELD) gets
      // only the rest of it and never holds the OK again; 3.6 counted 65 s from every grant. A grant early in a long round
      // still has its whole minute from the J
      if (us.j_key && us.j_key != du.j_key_last) {   // [3.7 N-CILA] by its key: an uploader registered again brings the same screen's J once more
        du.j_key_last = us.j_key;
        du.j_t = t;
      }
      const int held_for = durum_rules::held_for(du.granted_since, du.j_t);   // [3.7 N-CILA] R-DURUM-1, REV-1
      const durum_rules::Hold hr = durum_rules::ok_hold(t, du.j_t, us.last_point == 1, held_for >= 0);
      const bool hold = hr.on;
      std::string name;
      const double left = hr.on ? hr.left_s : 0.0;
      if (hold)
        for (const SeedJoin& j : du.joins)
          if (j.spect == held_for) name = j.name;
      if (hold != du.hold) {
        du.hold = hold;
        req.durum_ok_hold = hold;
        event("durum_hold", "{\"on\":" + std::string(hold ? "true" : "false") + ",\"j\":" + std::to_string(us.j_seen) + "}");
      }
      du.hold_name = name;
      du.hold_left = left;
    }
    // [DURUM-CIHAZ A-091] gates only (BLT2_DURUM_TEST_KILL_UP): the uploader's link dies while a newcomer holds the OK; the
    // host app runs on. `hold`: gone for this match (no new SeedHost); `hold_retry`: the app registers again a second later
    if (du.hold && du.up && !du.test_up_killed) {
      const auto k = env("BLT2_DURUM_TEST_KILL_UP");
      if (k && (*k == "hold" || *k == "hold_retry")) {
        du.test_up_killed = true;
        du.up->stop();
        du.up.reset();
        du.up_off = *k == "hold";
        du.up_next = t + 1.0;
        event("durum_test_kill_up", "{\"mode\":" + jstr(*k) + "}");
      }
    }
    // [DURUM-YOLLAR H-316] every path that drops the uploader (or whose relay session ended) lets the held OK go
    if (du.hold && (!du.up || du.up->seed_status().phase == "off")) durum_hold_off("uploader_gone");
    if (du.up && du.up->seed_status().phase == "off") durum_up_lost("link");   // [3.7 N-CILA] its relay session ended: again in 2 s
    durum_nc_tick(t, client);
  }
  void durum_hold_off(const char* why) {
    du.granted_since.clear();
    du.asks.clear();
    if (!du.hold) return;
    du.hold = false;
    req.durum_ok_hold = false;
    event("durum_hold", "{\"on\":false,\"why\":" + jstr(why) + "}");
  }
  // ── the gates' newcomer (BLT2_DURUM_TEST_NEWCOMER=take|rejoin; the host's own app loads: H-281) ──
  void durum_nc_tick(double t, LobbyClient* client) {
    if (du.nc_mode.empty()) return;
    const int runs_max = [&] {
      const auto v = env("BLT2_DURUM_TEST_NEWCOMER_RUNS");
      return v ? std::max(0, std::atoi(v->c_str())) : 99;
    }();
    if (du.nc_phase == 0) {
      if (t < du.nc_next || du.nc_runs >= runs_max || !du.up || jobs.busy("durum_nc_reg")) return;
      const session::SeedStatus us = du.up->seed_status();
      if (us.stored == 0) return;   // the relay has no base yet: nothing to give a newcomer
      if (du.nc_wait_r) {
        // the next round's R made AND stored: a join granted before the relay stores the new R is MISSED at that store
        // (DURUM-ROLE §2), so the hook asks only once the round's base is in
        if (us.uploads <= du.nc_wait_uploads || us.last_point != 2 || us.stored < us.uploads) return;
        du.nc_wait_r = false;
      }
      ClientRequest r;
      if (du.nc_mode == "rejoin") {   // a member's own seat: "server room slot key" in the gate's file
        const auto f = env("BLT2_DURUM_TEST_REJOIN_IN");
        std::ifstream in(f ? *f : std::string());
        std::string srv, room, key;
        int slot = -1;
        if (!(in >> srv >> room >> slot >> key) || room != du.room || slot < 0 || key.size() != 32) {
          du.nc_next = t + 1.0;
          return;
        }
        r.kind = ClientRequest::Kind::RejoinRoom;
        r.room_id = room;
        r.slot = slot;
        r.rejoin_key = key;
        r.net_proto = kNetProto;
      } else {
        r.kind = ClientRequest::Kind::SpectateRoom;
        r.room_id = du.room;
        r.player_name = "";
        r.net_proto = kNetProto;
        r.spect_mode = "take";
      }
      r.client_build = std::string(kV3Setup ? "u3-app-3.7" : "u3-app-2.2.0");
      r.watch = cfg.watch_identity;
      r.seed = true;
      du.nc_phase = 1;
      ++du.nc_runs;
      du.nc_reg_t = t;
      const std::string server = du.server;
      jobs.run("durum_nc_reg", [this, client, server, r]() {
        const LobbyResult res = client->request(server, lobby_port, r, 1);
        post_result([this, res]() { durum_nc_answer(res); });
      });
      event("durum_nc_register", "{\"mode\":" + jstr(du.nc_mode) + ",\"run\":" + std::to_string(du.nc_runs) + "}");
      return;
    }
    if (du.nc_phase != 2 || !du.nc) return;
    if (t - du.nc_keep_t >= 1.0 && !jobs.busy("durum_nc_keep")) {
      du.nc_keep_t = t;
      ClientRequest r;
      r.kind = ClientRequest::Kind::PollSpectate;
      r.room_id = du.room;
      r.spect = du.nc_spect;
      r.spect_token = du.nc_tok;
      const std::string server = du.server;
      jobs.run("durum_nc_keep", [client, server, r, this]() { (void)client->request(server, lobby_port, r, 0); });
    }
    const session::SeedStatus s = du.nc->seed_status();
    if (s.phase != du.nc_last) {
      du.nc_last = s.phase;
      event("durum_nc_phase", "{\"phase\":" + jstr(s.phase) + ",\"misses\":" + std::to_string(s.misses) + ",\"loads\":" +
                                  std::to_string(s.loads) + ",\"load_e\":" + std::to_string(s.load_e) + ",\"load_n\":" + std::to_string(s.load_n) +
                                  ",\"last_status\":" + std::to_string(s.last_status) + ",\"welcomed_seed\":" + (s.welcomed_seed ? "true" : "false") + "}");
    }
    // [3.7 R-DURUM] gates only (BLT2_DURUM_TEST_NC_REASK=K; P20-HELD, H-373): a newcomer the relay called MISSED on a Results
    // screen (its minute there is over) leaves and asks again at once on the same screen, without waiting for the next round
    // start; then again every 30 s while that screen is still up; K asks again per match in all
    if (const auto rk = env("BLT2_DURUM_TEST_NC_REASK"); rk && du.up && s.phase != "done") {
      const session::SeedStatus us = du.up->seed_status();
      const bool again = du.nc_reasks == 0 ? s.misses > 0 : us.j_seen == du.nc_reask_j && t - du.nc_reg_t >= 30.0;
      if (du.nc_reasks < std::atoi(rk->c_str()) && us.last_point == 1 && again) {
        ++du.nc_reasks;
        du.nc_reask_j = us.j_seen;
        event("durum_nc_reask", "{\"n\":" + std::to_string(du.nc_reasks) + ",\"j\":" + std::to_string(us.j_seen) + "}");
        durum_nc_stop("reask");
        du.nc_next = t + 0.3;
        return;
      }
    }
    if (s.phase == "done") {
      ++du.nc_done;
      durum_nc_stop("done");
      du.nc_next = t + 2.0;
      du.nc_wait_r = true;
      du.nc_wait_uploads = du.up ? du.up->seed_status().uploads : 0;
    } else if (s.phase == "refused" || s.phase == "failed" || s.phase == "match_end" || s.phase == "host_gone" || s.phase == "link") {
      durum_nc_stop(s.phase.c_str());
      du.nc_next = t + 3.0;
      if (s.phase == "refused") {
        du.nc_wait_r = true;
        du.nc_wait_uploads = du.up ? du.up->seed_status().uploads : 0;
      }
    }
  }
  void durum_nc_answer(const LobbyResult& r) {
    if (du.nc_phase != 1) return;
    if (!r.ok || r.response.kind != ServerResponse::Kind::Spectating) {
      const std::string code = r.ok && r.response.kind == ServerResponse::Kind::Error ? r.response.code.value_or("?") : "UNREACHABLE";
      event("durum_nc_failed", "{\"code\":" + jstr(code) + "}");
      du.nc_phase = 0;
      du.nc_next = now() + 3.0;
      return;
    }
    blt2::spect::lobby::Spectating x;
    std::string err;
    if (!blt2::spect::lobby::parse_spectating(r.response.raw, x, &err) || !x.launch) {
      event("durum_nc_failed", "{\"code\":\"BAD_ANSWER\"}");
      du.nc_phase = 0;
      du.nc_next = now() + 3.0;
      return;
    }
    du.nc_spect = x.spect;
    du.nc_tok = x.spect_token;
    session::SpectatorConfig c;
    c.relay_addr = x.launch->relay_addr.value_or(relay_from_lobby(du.server, local_ip, lobby_port));
    c.ticket = x.launch->ticket;
    c.watch = cfg.watch_identity;
    c.rom_path = setup_on ? setup.path(0) : cfg.rom_path;
    c.seed = 2;
    c.seed_own = du.nc_mode == "rejoin";
    std::string e = "no state transfer in this build";
    du.nc = cfg.durum_link(c, &e);
    du.nc_phase = 2;   // the registration is the lobby's until it is left (durum_nc_stop)
    du.nc_keep_t = now();
    if (!du.nc) {
      event("durum_nc_failed", "{\"code\":\"LINK\",\"error\":" + jstr(e) + "}");
      durum_nc_stop("link");
      du.nc_next = now() + 3.0;
      return;
    }
    event("durum_nc_asked", "{\"spect\":" + std::to_string(du.nc_spect) + "}");
  }
  // the station's core loaded a host's J (session_control.h): the bets' board for the UI (UiDurum restore_*)
  void durum_loaded(const std::string& part, uint32_t tracker) {
    ++du.restore_serial;
    du.restore_tracker = tracker;
    du.restore_text = part;
    event("durum_loaded", "{\"tracker\":" + std::to_string(tracker) + ",\"part_bytes\":" + std::to_string(part.size()) + "}");
  }
  // UiDurum for the snapshot
  void durum_fill(UiDurum& d) const {
    d.restore_serial = du.restore_serial;
    d.restore_tracker = du.restore_tracker;
    d.restore_text = du.restore_text;
    if (!durum_on() || !session_active) return;
    d.on = true;
    d.host = du.up_want;
    for (const auto& [sp_i, a] : du.asks) {
      if (a.answered) continue;
      UiDurumAsk q;
      q.spect = sp_i;
      q.name = a.name;
      d.asks.push_back(q);
    }
    for (const SeedJoin& j : du.joins)
      if (j.ret && (j.state == "granted" || j.state == "sent")) d.returning.push_back(j.name);
    d.hold = du.hold;
    d.hold_left_s = float(du.hold_left);
    d.hold_name = du.hold_name;
    if (du.up) {
      const session::SeedStatus s = du.up->seed_status();
      if (s.phase == "up" && s.bytes_total > 0 && !du.granted_since.empty()) {   // only while a newcomer waits for it
        d.xfer = 1;
        d.pct = int(std::min<uint64_t>(100, s.bytes_done * 100 / s.bytes_total));
      }
    }
    // [DURUM-YOLLAR] the real newcomer (a returning player / a newcomer for a seat): its seed agent is the rebuild's link;
    // its lines (T9-T14) until its seat is its own
    const session::SpectatorLink* ncl = du.nc ? du.nc.get() : nullptr;
    const bool real = !ncl && sp.seed && sp.link && !seed_own_host() && (sp.rejoin || sp.take) && !(sp.rejoin && rj.live) && !(sp.take && tk.state == 2);
    if (real) ncl = sp.link.get();
    if (ncl) {
      const session::SeedStatus s = ncl->seed_status();
      const std::string& p = s.phase;
      if (real && (s.role != 2 || p == "done" || p == "late")) return;   // late: the rebuild is live already (no line)
      d.stage = p == "asked" ? 1 : (p == "granted" || p == "receiving" || p == "loading" || p == "ready") ? 2 : p == "refused" ? 3 : 5;
      if (s.misses > 0 && p == "granted") d.stage = 4;
      if (p == "receiving" || p == "granted") {
        d.xfer = 2;
        d.pct = s.bytes_total ? int(std::min<uint64_t>(100, s.bytes_done * 100 / s.bytes_total)) : 0;
        if (d.pct >= 100 && d.stage != 4) d.xfer = 4;   // [3.7 Q-ARKAPLAN DA-2] all here: "Hazır", as seed_card_line
      } else if (p == "loading") {
        d.xfer = 3;
        d.pct = 100;
      } else if (p == "ready" || p == "done") {
        d.xfer = 4;
        d.pct = 100;
      }
    }
  }

  // [3.7 N-CILA] N-HOSTDONUS KI-2: this station waits for the round-start state while nobody sends one any more. A 3.7 server ends the wait
  // itself; an older one stays silent, so the room list is asked (durum_rules.h NoSender). No new text: the card then shows the catch-up
  void seed_sender_tick(double t) {
    bool waits = false;
    if (sp.seed && sp.link && sp.lobby && !seed_own_host()) {
      const session::SeedStatus s = sp.link->seed_status();
      waits = s.role == 2 && s.welcomed_seed && (s.phase == "asked" || s.phase == "granted" || s.phase == "receiving");
    }
    if (!sp.sender.look(t, waits) || !svc.lobby_client) return;
    LobbyClient* client = svc.lobby_client;
    const std::string server = sp.server, room = sp.room_id;
    jobs.run("seed_sender", [this, client, server, room]() {
      ClientRequest q;
      q.kind = ClientRequest::Kind::ListRooms;
      const LobbyResult r = client->request(server, lobby_port, q, 0);
      bool running = false, seed = false;
      if (r.ok && r.response.kind == ServerResponse::Kind::RoomList)
        for (const RoomSummary& s : r.response.rooms)
          if (s.room_id == room && s.in_game) {
            running = true;
            if (s.features)
              for (const std::string& f : *s.features) seed = seed || f == "seed";
          }
      post_result([this, room, running, seed]() {
        if (!sp.link || sp.room_id != room || !sp.sender.seen(now(), running, seed)) return;
        sp.sender = durum_rules::NoSender{};
        event("seed_no_sender", "{}");
        sp.link->seed_give_up();
      });
    });
  }
  void spect_tick() {
    if (!sp.on) return;
    const double t = now();
    if (sp.lobby && sp.idx >= 0 && t - sp.last_poll >= 1.0 && !jobs.busy("spect_poll") && svc.lobby_client) {
      sp.last_poll = t;   // the registration's heartbeat (30 s timeout), also during the match
      LobbyClient* client = svc.lobby_client;
      ClientRequest req;
      req.kind = ClientRequest::Kind::PollSpectate;
      req.room_id = sp.room_id;
      req.spect = sp.idx;
      req.spect_token = sp.token;
      const std::string server = sp.server;
      jobs.run("spect_poll", [this, client, server, req]() {
        const LobbyResult r = client->request(server, lobby_port, req, 0);
        post_result([this, r]() { spect_answer(r, false); });
      });
    }
    seed_sender_tick(t);
    if (!sp.link || session_active) return;
    if ((sp.rejoin || sp.take) && sp.matches > 0) return;   // [REJOIN-1] [BOT-1] a returning station / newcomer: one view only
    sp.finish_pending = false;   // the ended view's session is gone (its teardown moved the link on to the next session)
    const session::SpectatorStatus st = sp.link->status();
    if (st.link == "failed" || st.link == "rejected" || (st.link == "closed" && !st.room_end)) {
      event("spectate_failed", "{\"error\":" + jstr(st.error) + ",\"reject\":" + std::to_string(st.reject) + ",\"bye\":" +
                                   std::to_string(st.bye) + "}");
      sp.link->stop();
      sp.link.reset();
      if (!sp.lobby) sp.on = false;
      return;
    }
    if (st.room_end && st.link != "bound") {   // the relay room closed: the lobby brings the next room's ticket
      sp.link->stop();
      sp.link.reset();
      if (!sp.lobby) sp.on = false;
      event("spectate_room_end", "{}");
      if (sp.lobby && !sp.ticket.empty()) sp.ticket.clear();
      return;
    }
    if (st.ready && st.ds_epoch != sp.epoch_started) {
      if (setup_blocks("spectate")) return;
      clear_problem();
        std::string name = utf8::trim(settings.player_name);
      if (name.empty()) name = "Bomber1";
      session::SessionConfig c = base_session(0, name);
      c.kind = session::SessionKind::Party;
      c.party_players = std::max(2, st.players);
      c.spectator = sp.link;
      c.rejoin_aid = sp.rejoin ? sp.rejoin_aid : -1;   // [REJOIN-1] a returning station drives its seat from the edge on
      c.take_seat = sp.take;   // [BOT-1] a newcomer asks for a computer seat at the edge
      c.durum = sp.seed && durum_on();   // [DURUM-YOLLAR] its core loads the room host's J (the rebuild holds the open for it)
      if (sp.file && sp.jump_chain) c.durum = true;   // [G-SUNUCU-NOKTA] its core loads the round point
      if (sp.file) spect_take_start(&c);   // [3.7 P-CILA4]
      // [3.5 RJ-KEYS] a returning / taking player plays its seat with P1's own devices and bindings (the touch controller on a
      // tablet, the Switch's pads by slot, the owner's pad map), as in a local Party; without it the rebuild's Party defaults
      // left the touch controller to nobody and used another pad map. Only player 1: the seat is this player's alone.
      if (sp.rejoin || sp.take) c.input_config_path = write_party_input_config(1, "rejoin");
      c.auto_battle_walk = true;   // the host walk to Recruiting; the rebuild presses the host's A
      sp.epoch_started = st.ds_epoch;
      sp.end_code.clear();   // [3.7 N-HOSTDONUS] N-DONUS REV-2: a new view: the last one's end is not its own
      sp.session = true;
      begin_session(c, MatchKind::Party);
      event("spectate_start", "{\"session\":" + std::to_string(st.ds_epoch) + ",\"players\":" + std::to_string(st.players) +
                                  ",\"engine\":" + std::to_string(st.host_engine) + ",\"live_n\":" + std::to_string(st.live_n) +
                                  ",\"buffered\":" + std::to_string(st.buffered) + "}");
    }
  }
  void spect_session_end(const std::string& why) {
    event("spectate_end", "{\"why\":" + jstr(why) + ",\"session\":" + std::to_string(sp.epoch_started) + "}");
    sp.last_end = why;
    sp.end_code = spect_end_code(why);   // [3.7 N-DONUS] the LeaveSpectate that follows names it
    ++sp.matches;
    sp.session = false;
    sp.finish_pending = true;
    if (sp.rejoin) {   // [REJOIN-1] one view: the match is over (or the return failed); the registration goes
      // [3.6 KATIL-1] a kick of the returned player ends its link at once (the relay's BYE), before its next poll: one question to the
      // lobby tells a kick (the registration's token answers KICKED / KICK_BANNED) from a lost link, which keeps its card
      const bool link_end = why.rfind("link", 0) == 0 && sp.lobby && sp.idx >= 0 && svc.lobby_client;
      ClientRequest kreq;
      kreq.kind = ClientRequest::Kind::PollSpectate;
      kreq.room_id = sp.room_id;
      kreq.spect = sp.idx;
      kreq.spect_token = sp.token;
      const std::string kserver = sp.server;
      if (session_active) end_session(in_lobby());
      spect_stop(true);
      if (link_end) {
        LobbyClient* client = svc.lobby_client;
        jobs.run("rejoin_kick_check", [this, client, kserver, kreq, why]() {
          const LobbyResult r = client->request(kserver, lobby_port, kreq, 0);
          post_result([this, r, why]() {
            const std::string code = r.ok && r.response.kind == ServerResponse::Kind::Error ? r.response.code.value_or("") : "";
            if (code == "KICKED" || code == "KICK_BANNED") rejoin_kicked(code);
            else rejoin_view_end(why);
          });
        });
        return;
      }
      rejoin_view_end(why);
      if (why.rfind("diverged", 0) == 0) {
        report(ProblemCode::Other, why);
        if (problem) {
          problem->title = UiText("Bu oyun bu cihazda aynı oynanmadı.", "This game did not play the same on this device.");
          problem->action = UiText("Oyuna dönülemedi.", "Could not return to the game.");
        }
      }
      return;
    }
    if (sp.take) {   // [BOT-1] one view: the match is over (or the takeover was refused); the registration goes
      take_view_end(why);
      return;
    }
    // [B5-FMT2] a stored replay that played to its end stays on its last frame, paused, with "Tekrar bitti" and Çık (the device
    // player's end); Çık (spect_user_stop) goes back to the Sunucu tab. A divergence or a failure ends the view as before.
    if (sp.file && session_active && (why == "closed" || why == "result" || why == "room_end")) {
      if (sp.take_on && sp.pts_mem == sp.took) sp.pts_more = false;   // [3.7 P-CILA4] every round went by
      sp.file_ended = true;
      sp.file_end_why = why;
      return;
    }
    // [3.7 N-HOSTDONUS] N-DONUS REV-2: a watcher stays registered for the next match: a match that simply ended is not the reason its
    // registration goes later (a view that failed stays the reason until the next view starts)
    if (why == "closed" || why == "result" || why == "room_end" || why == "seed_next") sp.end_code.clear();
    if (sp.file) spect_file_left();   // [3.7 P-CILA4]
    if (session_active) end_session(false);
    if (sp.file) {   // [B5-2] one view: the link goes with it (a divergence keeps its card, the board is behind it)
      if (sp.link) sp.link->stop();
      sp.link.reset();
      sp.on = false;
      sp.file = false;
      if (why.rfind("diverged", 0) == 0) {
        report(ProblemCode::Other, why);
        if (problem) {
          problem->title = UiText("Bu oyun bu cihazda aynı oynanmadı.", "This game did not play the same on this device.");
          problem->action = UiText("Bu tekrar izlenemedi.", "This replay could not be played.");
        }
      }
      return;
    }
    if (why == "seed_next") {
      // [3.7 T-CILA6] ruling 356: the running match's round-start state did not come and this build does not replay it from set 0:
      // the stream of this match stops quietly and the next match's ticket starts a new link ("Sonraki oyun bekleniyor.", as before)
      if (sp.link) sp.link->stop();
      sp.link.reset();
      if (!sp.lobby) sp.on = false;
      return;
    }
    if (why.rfind("diverged", 0) == 0) {
      // the card (proposed copy, needs the owner's approval: docs/v35/SEY-8.md needs_owner); the view waits for the next match
      report(ProblemCode::Other, why);
      if (problem) {
        problem->title = UiText("Bu oyun bu cihazda aynı oynanmadı.", "This game did not play the same on this device.");
        problem->action = UiText("Sonraki oyun izlenecek.", "The next game will be shown.");
      }
      if (sp.link) sp.link->stop();   // stop the stream of this match; the next ticket (next match) starts a new link
      sp.link.reset();
      if (!sp.lobby) sp.on = false;
    }
    if (why.rfind("link", 0) == 0) {
      // [3.7 X-KAPI3 XG2-4] the view ended on its link (no answer from the server, or the relay ended it): that link and its ticket are done.
      // The card says so (spect_cards) and the next answer of the server starts the watch again (spect_answer)
      if (sp.link) sp.link->stop();
      sp.link.reset();
      if (sp.lobby) sp.lost = true;
      else sp.on = false;
      return;
    }
    if (sp.lobby && !sp.link && !sp.ticket.empty() && why.rfind("diverged", 0) != 0) {
      // a ticket that came while the view ran (the next match's relay room)
      spect_link_up(sp.relay, sp.ticket, false);
    }
  }


  // ---------------------------------------------------------------- [3.5 EVT-UI] the event calendar (docs/v35/EVT-UI.md)
  // The calendar lives on the dedicated (internet) server only (docs/v35/EVT-SRV.md §5): every request goes to inet_addr(), never to a
  // LAN room's server, and only while BLT2_EVENTS is on (default ON since CLEAN-TAK-2, 1 Dec 2026;
  // BLT2_EVENTS=0 switches it off). Until the server has answered a list, `available` stays false and the boards show nothing new. EVENT_OFF, or a code-less
  // "Gecersiz istek." (a 3.1 relay), ends the probing for that address for the rest of the run (one line sent, never more). One request is in
  // flight at a time (a queue keeps the order); every server field is hostile (app/events/event_wire.h cleans it).
  static constexpr bool kEventsDefaultOn = true;
  static constexpr double kEvtFirstAt = 3.0, kEvtEverySecs = 60.0, kEvtRetrySecs = 30.0;
  static constexpr int kEvtPagesMax = 4;                 // 24 events listed at most
  static constexpr int64_t kEvtOnSecs = 3600;            // the Ana ekran line keeps an event this long after its start
  static constexpr size_t kEvtTokensMax = 16;
  struct Evt {
    enum class Avail : uint8_t { Unknown, On, Off } avail = Avail::Unknown;
    std::string server;                 // the address `avail` was learned for; another address starts over
    UiEvtState st = UiEvtState::Idle;
    std::string problem;
    std::vector<evt::Event> items;
    bool more = false;
    uint32_t total = 0;
    bool have_skew = false;
    int64_t skew = 0;                   // the server's clock minus this device's real clock
    double listed_at = -1e9, next_auto = 0;
    uint32_t gen = 0, pages = 0;
    std::vector<evt::Event> acc;        // the list being read (pages)
    int64_t acc_now = 0;
    struct Op {
      enum class K : uint8_t { List, Answer, Create, Delete } k = K::List;
      std::string line, id, token;
      uint32_t page = 0;
      int answer = 0;                   // Answer / the auto-answer after a Create: 1 yes, 2 no, 0 none
      uint32_t gen = 0;
    };
    std::deque<Op> q;
    bool inflight = false;
    std::string inflight_id;
    bool creating = false;
    bool maybe_ok = false;              // [3.5 EVT-BELKI] the server's last list said it knows "belki" (an older relay does not: no third button)
    std::string note;
    std::set<std::string> shown;        // ids a reminder card was raised for in this run
    bool rem = false;
    std::string rem_title, rem_when;
    int64_t inject_s = 0;               // BLT2_EVT_NOW_OFFSET_S: tests move this device's clock (after the server's correction)
  } ev;

  bool evt_on() const {
    auto v = env("BLT2_EVENTS");
    if (!v) return kEventsDefaultOn;
    const std::string t = utf8::trim(*v);
    if (t == "1" || t == "on" || t == "true" || t == "yes") return true;
    if (t == "0" || t == "off" || t == "false" || t == "no") return false;
    return kEventsDefaultOn;
  }
  bool evt_possible() const { return evt_on() && svc.lobby_client != nullptr && !inet_addr().empty(); }
  bool evt_available() const { return evt_possible() && ev.avail == Evt::Avail::On && ev.server == inet_addr(); }
  // [3.7 X-ODA H-129] the server has not answered yet: the Ana ekran line stands from the first frame (the cards do not jump when the
  // answer comes 3 s later). Not for a server this device already knows to have no calendar (settings "evt_off_server").
  bool evt_pending() const {
    if (!evt_possible()) return false;
    const std::string addr = inet_addr();
    if (ev.server == addr && ev.avail != Evt::Avail::Unknown) return false;
    return settings.evt_off_server != addr;
  }
  evt::OffsetFn evt_zone() const {
    if (cfg.evt_zone) return cfg.evt_zone;
    return evt::system_offset;
  }
  int64_t evt_real() const { return cfg.evt_clock ? cfg.evt_clock() : int64_t(wall_unix_s()); }
  int64_t evt_now() const { return evt_real() + (ev.have_skew ? ev.skew : 0) + ev.inject_s; }
  std::string evt_name() const {
    std::string n = evt::clean_name(settings.player_name);
    if (n.empty()) n = "Bomber1";
    return n;
  }
  // this installation's answer key: made once, kept in the settings file (never logged)
  std::string evt_key() {
    if (!evt::secret_valid(settings.evt_key)) {
      unsigned char b[16];
      if (!os_random_bytes(b, sizeof b)) return std::string();
      settings.evt_key = evt::secret_from_bytes(b);
      save_now();
    }
    return settings.evt_key;
  }
  const std::string* evt_token_of(const std::string& id) const {
    for (const auto& t : settings.evt_tokens)
      if (t.first == id) return &t.second;
    return nullptr;
  }
  void evt_forget_token(const std::string& id) {
    const size_t n = settings.evt_tokens.size();
    settings.evt_tokens.erase(std::remove_if(settings.evt_tokens.begin(), settings.evt_tokens.end(), [&](const auto& t) { return t.first == id; }),
                              settings.evt_tokens.end());
    if (settings.evt_tokens.size() != n) save_now();
  }
  void evt_remember_token(const std::string& id, const std::string& token) {
    evt_forget_token(id);
    settings.evt_tokens.emplace_back(id, token);
    while (settings.evt_tokens.size() > kEvtTokensMax) settings.evt_tokens.erase(settings.evt_tokens.begin());
    save_now();
  }
  void evt_reset_for_server() {
    const std::string now_addr = inet_addr();
    if (ev.server == now_addr) return;
    ev = Evt{};
    ev.server = now_addr;
    ev.next_auto = now() + kEvtFirstAt;
    if (auto v = env("BLT2_EVT_NOW_OFFSET_S")) ev.inject_s = std::strtoll(v->c_str(), nullptr, 10);
  }
  void evt_event(const char* what, const std::string& body = "{}") { event(what, body); }
  std::string evt_short(const std::string& id) const { return id.substr(0, 8); }

  void evt_enqueue(Evt::Op op) {
    op.gen = ev.gen;
    ev.q.push_back(std::move(op));
    evt_pump();
  }
  void evt_list_start() {
    if (!evt_possible()) return;
    evt_reset_for_server();   // a command can come before the first frame's reset
    if (ev.avail == Evt::Avail::Off) return;
    for (const auto& o : ev.q)
      if (o.k == Evt::Op::K::List) return;   // one list at a time
    if (ev.inflight && ev.inflight_id == "#list") return;
    ++ev.gen;
    ev.acc.clear();
    ev.pages = 0;
    if (ev.items.empty() && ev.avail == Evt::Avail::On) ev.st = UiEvtState::Loading;
    Evt::Op op;
    op.k = Evt::Op::K::List;
    op.page = 0;
    op.line = evt::list_request(0, evt_key(), true);
    evt_enqueue(std::move(op));
  }
  // [3.7 T-CILASON 10] XO-R2: «Yenile» takes the last failure's line away at once and shows that the list is being fetched (the retries the app
  // makes by itself leave the line until their answer)
  void evt_refresh() {
    ev.note.clear();
    if (!evt_available() && !evt_pending()) return;
    ev.problem.clear();
    if (ev.st == UiEvtState::Failed) ev.st = ev.items.empty() ? UiEvtState::Loading : UiEvtState::Ready;
    evt_list_start();
  }
  void evt_pump() {
    if (ev.inflight || ev.q.empty() || !svc.lobby_client) return;
    Evt::Op op = std::move(ev.q.front());
    ev.q.pop_front();
    if (op.line.empty()) {   // a field broke the format: nothing hostile is sent
      ev.note = "bad";
      evt_pump();
      return;
    }
    ev.inflight = true;
    ev.inflight_id = op.k == Evt::Op::K::List ? std::string("#list") : op.id;
    evt_event("evt_request", std::string("{\"k\":\"") + (op.k == Evt::Op::K::List ? "list" : op.k == Evt::Op::K::Answer ? "answer" : op.k == Evt::Op::K::Create ? "create" : "delete") + "\"}");
    LobbyClient* client = svc.lobby_client;
    const std::string server = inet_addr();
    ClientRequest req;
    req.kind = ClientRequest::Kind::Event;
    req.evt_line = op.line;
    jobs.run("evt_req", [this, client, server, req, op]() {
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, op]() { evt_answer(r, op); });
    });
  }
  static const char* evt_note_of(evt::Err e) {
    switch (e) {
      case evt::Err::Time: return "time";
      case evt::Err::Full: return "full";
      case evt::Err::AnswersFull: return "answers_full";
      case evt::Err::Limit: return "limit";
      case evt::Err::Busy: return "busy";
      case evt::Err::Denied: return "denied";
      case evt::Err::NotFound: return "notfound";
      default: return "bad";
    }
  }
  // the class of an Error answer: a code-less one is an older server ("Gecersiz istek.": it does not know the request)
  evt::Err evt_error_class(const ServerResponse& r) const {
    if (!r.code) return evt::Err::Off;
    return evt::class_of(*r.code);
  }
  void evt_replace(const evt::Event& e) {
    for (evt::Event& x : ev.items)
      if (x.id == e.id) {
        x = e;
        return;
      }
    ev.items.push_back(e);
    evt::order_events(&ev.items);
  }
  void evt_off(const char* why) {
    ev.avail = Evt::Avail::Off;
    if (settings.evt_off_server != ev.server) {   // [3.7 X-ODA H-129] no line at the next start either
      settings.evt_off_server = ev.server;
      save_now();
    }
    ev.items.clear();
    ev.q.clear();
    ev.rem = false;
    ev.st = UiEvtState::Idle;
    evt_event("evt_off", std::string("{\"why\":\"") + why + "\"}");
    if (state == AppState::Events) back();
  }
  void evt_answer(const LobbyResult& r, const Evt::Op& op) {
    ev.inflight = false;
    ev.inflight_id.clear();
    if (!evt_possible() || ev.server != inet_addr()) {   // the address changed or the switch went off under the request
      ev.q.clear();
      return;
    }
    const bool list = op.k == Evt::Op::K::List;
    if (list && op.gen != ev.gen) {   // an older list
      evt_pump();
      return;
    }
    if (!r.ok) {
      if (list) {
        ev.st = ev.avail == Evt::Avail::On ? UiEvtState::Failed : UiEvtState::Idle;
        ev.problem = "net";
        ev.next_auto = now() + kEvtRetrySecs;
      } else {
        ev.note = "net";
      }
      if (op.k == Evt::Op::K::Create) ev.creating = false;
      evt_event("evt_failed", "{\"why\":\"net\"}");
      evt_pump();
      return;
    }
    const ServerResponse& resp = r.response;
    if (resp.kind == ServerResponse::Kind::Error) {
      const evt::Err e = evt_error_class(resp);
      if (e == evt::Err::Off && !resp.code && op.k == Evt::Op::K::Answer && op.answer == 3) {
        // [3.5 EVT-BELKI] a relay that went back to a build without "belki" answered the third answer as unreadable: the calendar
        // itself still works (yes / no were fine), so only the third button goes away until the next list says otherwise
        ev.maybe_ok = false;
        ev.note = "bad";
        evt_event("evt_refused", "{\"code\":\"maybe\"}");
        evt_pump();
        return;
      }
      if (e == evt::Err::Off) {   // EVENT_OFF or an older server
        evt_off(resp.code ? "EVENT_OFF" : "old");
        return;
      }
      if (list) {
        ev.st = ev.avail == Evt::Avail::On ? UiEvtState::Failed : UiEvtState::Idle;
        ev.problem = e == evt::Err::Busy ? "busy" : "bad";
        ev.next_auto = now() + kEvtRetrySecs;
      } else {
        ev.note = evt_note_of(e);
        if (e == evt::Err::NotFound) {
          ev.items.erase(std::remove_if(ev.items.begin(), ev.items.end(), [&](const evt::Event& x) { return x.id == op.id; }), ev.items.end());
          evt_forget_token(op.id);
        }
        if (e == evt::Err::Denied) evt_forget_token(op.id);   // the token is lost or wrong: this device cannot change it
      }
      if (op.k == Evt::Op::K::Create) ev.creating = false;
      evt_event("evt_refused", std::string("{\"code\":") + jstr(evt::code_of(e)) + "}");
      evt_pump();
      return;
    }
    std::string why;
    switch (op.k) {
      case Evt::Op::K::List: {
        evt::List l;
        if (resp.kind != ServerResponse::Kind::EventList || evt::parse_list(resp.raw, op.page, &l, &why) != evt::Err::None) {
          log("[evt] a list answer was refused: " + why);
          ev.st = ev.avail == Evt::Avail::On ? UiEvtState::Failed : UiEvtState::Idle;
          ev.problem = "bad";
          ev.next_auto = now() + kEvtRetrySecs;
          break;
        }
        if (op.page == 0) {
          ev.have_skew = true;
          ev.skew = l.now_unix - evt_real();
          ev.total = l.total;
          ev.maybe_ok = l.maybe;   // [3.5 EVT-BELKI] an older relay does not say it: no "Belki" button, nothing "maybe" is ever sent to it
        }
        for (evt::Event& e : l.items) ev.acc.push_back(std::move(e));
        ++ev.pages;
        if (l.more && int(ev.pages) < kEvtPagesMax && !l.items.empty()) {
          Evt::Op nx;
          nx.k = Evt::Op::K::List;
          nx.page = op.page + 1;
          nx.line = evt::list_request(nx.page, evt_key(), true);
          nx.gen = ev.gen;
          ev.q.push_front(std::move(nx));
          break;
        }
        ev.more = l.more;
        ev.items = std::move(ev.acc);
        ev.acc.clear();
        evt::order_events(&ev.items);
        ev.avail = Evt::Avail::On;
        if (settings.evt_off_server == ev.server) {   // [3.7 X-ODA H-129] the server has a calendar now
          settings.evt_off_server.clear();
          save_now();
        }
        ev.st = UiEvtState::Ready;
        ev.problem.clear();
        ev.listed_at = now();
        ev.next_auto = now() + kEvtEverySecs;
        if (!ev.more) {   // a token of an event the server no longer lists is dead weight
          for (size_t i = settings.evt_tokens.size(); i-- > 0;) {
            const std::string id = settings.evt_tokens[i].first;
            if (std::none_of(ev.items.begin(), ev.items.end(), [&](const evt::Event& x) { return x.id == id; })) evt_forget_token(id);
          }
        }
        evt_event("evt_list", "{\"items\":" + std::to_string(ev.items.size()) + ",\"total\":" + std::to_string(ev.total) + ",\"pages\":" +
                                  std::to_string(ev.pages) + "}");
        break;
      }
      case Evt::Op::K::Answer:
      case Evt::Op::K::Create: {
        evt::Event e;
        std::string token;
        if (resp.kind != ServerResponse::Kind::EventSaved || evt::parse_saved(resp.raw, &e, &token, &why) != evt::Err::None) {
          log("[evt] a saved answer was refused: " + why);
          ev.note = "bad";
          if (op.k == Evt::Op::K::Create) ev.creating = false;
          break;
        }
        evt_replace(e);
        ev.note.clear();
        if (op.k == Evt::Op::K::Create) {
          ev.creating = false;
          if (evt::secret_valid(token)) evt_remember_token(e.id, token);
          toast(UiText("Etkinlik açıldı.", "Event created."), ToastKind::Good);
          Evt::Op a;   // the creator is coming
          a.k = Evt::Op::K::Answer;
          a.id = e.id;
          a.answer = 1;
          a.line = evt::answer_request(e.id, evt_key(), evt_name(), evt::Answer::Yes, ev.maybe_ok);
          evt_event("evt_created", "{\"id\":" + jstr(evt_short(e.id)) + "}");
          ev.q.push_front(std::move(a));
        } else {
          evt_event("evt_answered", "{\"id\":" + jstr(evt_short(e.id)) + ",\"yes\":" + std::to_string(e.yes_count()) + ",\"maybe\":" + std::to_string(e.maybe_count()) + ",\"no\":" + std::to_string(e.no_count()) + "}");
        }
        break;
      }
      case Evt::Op::K::Delete: {
        if (resp.kind != ServerResponse::Kind::EventDeleted || evt::parse_deleted(resp.raw, op.id, &why) != evt::Err::None) {
          ev.note = "bad";
          break;
        }
        ev.items.erase(std::remove_if(ev.items.begin(), ev.items.end(), [&](const evt::Event& x) { return x.id == op.id; }), ev.items.end());
        evt_forget_token(op.id);
        ev.note.clear();
        toast(UiText("Etkinlik iptal edildi.", "Event cancelled."), ToastKind::Info);
        evt_event("evt_deleted", "{\"id\":" + jstr(evt_short(op.id)) + "}");
        break;
      }
    }
    evt_pump();
  }
  const evt::Event* evt_find(const std::string& id) const {
    for (const evt::Event& e : ev.items)
      if (e.id == id) return &e;
    return nullptr;
  }
  // "first" (automation) = the soonest event
  std::string evt_resolve(const std::string& id) const {
    if (id == "first" && !ev.items.empty()) return ev.items.front().id;
    return id;
  }
  // the UI / automation entry points: each changes the server only through the queue
  void evt_do_answer(const std::string& id, int ans) {
    if (!evt_available() || !evt_find(id)) return;
    if (ans == 3 && !ev.maybe_ok) return;   // [3.5 EVT-BELKI] this server does not know "belki": nothing is sent
    const evt::Answer a = ans == 1 ? evt::Answer::Yes : ans == 2 ? evt::Answer::No : ans == 3 ? evt::Answer::Maybe : evt::Answer::None;
    Evt::Op op;
    op.k = Evt::Op::K::Answer;
    op.id = id;
    op.answer = ans;
    op.line = evt::answer_request(id, evt_key(), evt_name(), a, ev.maybe_ok);
    ev.note.clear();
    evt_enqueue(std::move(op));
  }
  void evt_do_create(const std::string& title, const std::string& note, int64_t start_unix) {
    if (!evt_available() || ev.creating) return;
    evt::Draft d;
    d.title = title;
    d.text = note;
    d.start_unix = start_unix;
    d.name = evt_name();
    Evt::Op op;
    op.k = Evt::Op::K::Create;
    op.line = evt::create_request(d);
    if (op.line.empty() || !evt::start_ok(start_unix, evt_now())) {
      ev.note = op.line.empty() ? "bad" : "time";
      return;
    }
    ev.creating = true;
    ev.note.clear();
    evt_enqueue(std::move(op));
  }
  void evt_do_create_local(const std::string& title, const std::string& note, int day, int minutes) {
    const evt::OffsetFn zone = evt_zone();
    const int64_t now_u = evt_now();
    const int64_t mid = evt::local_midnight(zone, now_u, std::clamp(day, 0, 90));
    bool k = false;
    const int off = zone(mid, &k);
    const evt::Civil c = evt::civil_from_unix(mid + off + 12 * 3600);
    minutes = std::clamp(minutes, 0, 24 * 60 - 1);
    evt_do_create(title, note, evt::unix_from_local(zone, c.year, c.month, c.day, minutes / 60, minutes % 60));
  }
  void evt_do_cancel(const std::string& id) {
    if (!evt_available()) return;
    const std::string* tok = evt_token_of(id);
    if (!tok || !evt_find(id)) return;
    Evt::Op op;
    op.k = Evt::Op::K::Delete;
    op.id = id;
    op.token = *tok;
    op.line = evt::delete_request(id, *tok);
    ev.note.clear();
    evt_enqueue(std::move(op));
  }
  bool evt_can_calendar() const {
    const Os o = cfg.os;
    if (o == Os::Switch || o == Os::Ps4) return false;   // no calendar and no way out of the app (docs/v35/EVT-UI.md §6)
    return is_mobile_os(o) || (storage && !dirs.root.empty());
  }
  void evt_do_calendar(const std::string& id) {
    const evt::Event* e = evt_find(id);
    if (!e || !evt_can_calendar()) return;
    // the calendar file in the app's own folder: desktops open it with the system, phones hand it to the system's calendar through
    // the host's hand-off (Android: content provider + intent; iOS: the share sheet; docs/v35/EVT-2.md); only when the host has no
    // such hand-off, or it fails, the phone's clipboard gets the old link
    std::error_code ec;
    const fs::path dir = fs::u8path(dirs.root) / "events";
    fs::create_directories(dir, ec);
    const fs::path file = dir / evt::ics_file_name(e->id);
    bool wrote = false;
    {
      std::ofstream out(file, std::ios::binary | std::ios::trunc);
      out << evt::ics_text(*e, evt_now());
      wrote = out.good();
    }
    if (wrote && is_mobile_os(cfg.os) && platform().share_file(file.u8string(), "text/calendar")) {
      toast(UiText("Takvim dosyası açılıyor.", "Opening the calendar file."), ToastKind::Good);
      evt_event("evt_calendar", "{\"how\":\"share\",\"ok\":true,\"name\":" + jstr(file.filename().u8string()) + "}");
      return;
    }
    if (is_mobile_os(cfg.os)) {   // no hand-off (or it failed): the link goes to the clipboard, as before
      platform().set_clipboard(evt::calendar_link(*e));
      toast(UiText("Takvim bağlantısı kopyalandı.", "Calendar link copied."), ToastKind::Good);
      evt_event("evt_calendar", "{\"how\":\"link\"}");
      return;
    }
    if (!wrote) {
      toast(UiText("Takvim dosyası yazılamadı.", "The calendar file could not be written."), ToastKind::Warn);
      evt_event("evt_calendar", "{\"how\":\"file\",\"ok\":false}");
      return;
    }
    platform().open_folder(file.u8string());   // the desktop's "open" on a .ics opens the calendar app
    toast(UiText("Takvim dosyası açılıyor.", "Opening the calendar file."), ToastKind::Good);
    evt_event("evt_calendar", "{\"how\":\"file\",\"ok\":true,\"name\":" + jstr(file.filename().u8string()) + "}");
  }
  void evt_screen_entered() {
    if (evt_available() && now() - ev.listed_at > 10.0) evt_list_start();
  }
  // each frame of the machine: the automatic list, the queue, the reminder
  void evt_tick() {
    if (!evt_possible()) {
      if (ev.avail != Evt::Avail::Unknown || !ev.items.empty() || ev.rem) ev = Evt{};
      return;
    }
    evt_reset_for_server();
    if (ev.avail == Evt::Avail::Off) return;
    // a match, and a LAN room (the calendar is the internet server's: a LAN player's room stays as it was, EVT-SRV §5), wait
    const bool busy_state = session_active || is_session_state(state) || (in_lobby() && room_mode == RoomMode::Lan);
    if (!busy_state && !ev.inflight && ev.q.empty() && now() >= ev.next_auto) {
      ev.next_auto = now() + kEvtEverySecs;   // set first: a failure moves it by its own rule
      evt_list_start();
    }
    evt_pump();
    // the reminder card: once per event, when its time has come and the app shows a screen (a match waits; the window is 10 min)
    if (!ev.rem && !busy_state && ev.avail == Evt::Avail::On) {
      const int64_t n = evt_now();
      for (const evt::Event& e : ev.items) {
        if (!evt::reminder_due(e.start_unix, n, evt::my_answer(e), ev.shown.count(e.id) != 0)) continue;
        ev.shown.insert(e.id);
        ev.rem = true;
        ev.rem_title = e.title;
        ev.rem_when = evt::when_text(e.start_unix, evt_zone(), lang() == Lang::En);
        evt_event("evt_reminder", "{\"id\":" + jstr(evt_short(e.id)) + "}");
        break;
      }
    }
  }
  void evt_fill(UiEvents& u) const {
    u.available = evt_available();
    u.pending = evt_pending();   // [3.7 X-ODA H-129]
    if (u.pending) {   // the board opened before the answer: it loads (or says it failed); nothing can be created yet
      u.state = ev.problem.empty() ? UiEvtState::Loading : UiEvtState::Failed;
      u.problem = ev.problem;
      u.busy = true;
    }
    if (!u.available) return;
    const bool en = lang() == Lang::En;
    const evt::OffsetFn zone = evt_zone();
    const int64_t n = evt_now();
    u.state = ev.st == UiEvtState::Idle ? UiEvtState::Ready : ev.st;
    u.problem = ev.problem;
    u.more = ev.more;
    u.busy = ev.creating;
    u.note = ev.note;
    u.can_calendar = evt_can_calendar();
    u.can_maybe = ev.maybe_ok;   // [3.5 EVT-BELKI]
    u.calendar_link = false;   // [EVT-2] phones hand a file now; the link is only the fallback, the button reads the same
    {
      bool k = false;
      const int off = zone(n, &k);
      u.utc_only = !k || off == 0;
    }
    for (const evt::Event& e : ev.items) {
      if (u.rows.size() >= size_t(kEvtPagesMax) * evt::kPageItems) break;
      UiEventRow r;
      r.id = e.id;
      r.title = e.title;
      r.text = e.text;
      r.creator = e.creator;
      r.when = evt::when_text(e.start_unix, zone, en);
      r.until = evt::until_text(e.start_unix, n, en);
      r.started = e.start_unix <= n;
      r.soon = r.started || e.start_unix - n <= 600;
      r.mine = evt_token_of(e.id) != nullptr;
      r.busy = ev.inflight && ev.inflight_id == e.id;
      const evt::Mine mine = evt::my_answer(e);
      r.my_answer = mine == evt::Mine::Yes ? 1 : mine == evt::Mine::No ? 2 : mine == evt::Mine::Maybe ? 3 : 0;
      r.yes_n = e.yes_count();
      r.maybe_n = e.maybe_count();
      r.no_n = e.no_count();
      for (const evt::AnswerEntry& a : e.answers) r.answers.push_back(UiEventAnswer{a.name, a.yes, a.maybe, a.me});
      u.rows.push_back(std::move(r));
    }
    if (const evt::Event* nx = evt::nearest_event(ev.items, n, kEvtOnSecs)) {   // the Ana ekran line
      u.home_have = true;
      u.home_title = nx->title;
      u.home_when = evt::when_text(nx->start_unix, zone, en);
      u.home_until = evt::until_text(nx->start_unix, n, en);
      u.home_soon = nx->start_unix - n <= 600;
    }
    u.reminder = ev.rem;
    u.rem_title = ev.rem_title;
    u.rem_when = ev.rem_when;
    if (state == AppState::Events) {   // the form's day list (31 days from today, local) and its opening choice
      for (int d = 0; d <= 30; ++d) u.days.push_back(evt::day_text(evt::local_midnight(zone, n, d), zone, en));
      const int64_t mid = evt::local_midnight(zone, n, 0);
      const int mins_now = int((n - mid) / 60);
      u.default_minutes = 21 * 60;
      u.default_day = mins_now + 60 < u.default_minutes ? 0 : 1;
    }
  }

  // ---------------------------------------------------------------- [3.7 W-LIDER] the leaderboard (rulings 328-331; docs/v37/W-LIDER.md)
  // The device's statistics key (settings "stats_key": random once, never logged) and its "İstatistiklere gir" switch (settings "stats_on",
  // default off) go with every CreateRoom / JoinRoom to the INTERNET server only (a LAN server gets neither: LAN games are not counted). A
  // finished room game's scorecard (the UI's StatsResult) goes to the room as StatsReport when the room's state carries `stats`; the server
  // counts it when most stations sent the same card. The "Liderlik Tablosu" board lists the server's table (StatsList, with this device's
  // own rows) and sends the switch and the reset (StatsMine). One request at a time; every server field is hostile (app/stats/stats_wire.h).
  struct Lb {
    UiStatsState st = UiStatsState::Idle;
    std::string server;                 // the address the table was read from; another address starts over
    std::string sort, asked_sort;       // the order wanted; [3.7 X-LIDERLIK] the order of the list request under way
    std::string rows_sort;              // [3.7 T-CILASON 7] the order `rows` are in
    uint32_t total = 0;
    std::vector<UiStatsRow> rows, mine;
    bool listing = false, busy = false, resetting = false;
    std::string note;
    uint32_t gen = 0;
  } lb;
  bool lb_possible() const { return svc.lobby_client != nullptr && !inet_addr().empty(); }
  // this installation's statistics key: made on first need, kept in the settings file (never logged)
  std::string stats_key() {
    if (!evt::secret_valid(settings.stats_key)) {
      unsigned char b[16];
      if (!os_random_bytes(b, sizeof b)) return std::string();
      settings.stats_key = evt::secret_from_bytes(b);
      save_now();
    }
    return settings.stats_key;
  }
  std::string stats_label() const {
    const char* plat = cfg.os == Os::MacOs ? "macOS" : cfg.os == Os::Windows ? "Windows" : cfg.os == Os::Linux ? "Linux"
                       : cfg.os == Os::Switch ? "Switch" : cfg.os == Os::Ps4 ? "PS4" : cfg.os == Os::Android ? "Android" : "iOS";
    return lider::device_label(plat, cfg.device_model);
  }
  // before every CreateRoom / JoinRoom: the key only for the internet server, and only once the device has one or the switch is on (a
  // device that never joined sends nothing at all)
  void stats_to_lobby(const std::string& addr) {
    if (!svc.lobby) return;
    const bool send = is_internet(addr) && (settings.stats_on || evt::secret_valid(settings.stats_key));
    std::optional<std::string> key;
    if (send) {
      const std::string k = stats_key();
      if (!k.empty()) key = k;
    }
    svc.lobby->set_stats(key, stats_label(), settings.stats_on);
  }
  void lb_reset_for_server() {
    const std::string a = inet_addr();
    if (lb.server == a) return;
    const std::string sort = lb.sort;
    lb = Lb{};
    lb.server = a;
    lb.sort = sort;
  }
  void lb_send(const std::string& line, bool list) {
    if (!lb_possible() || line.empty()) {
      if (line.empty()) lb.note = "bad";
      return;
    }
    if (list) {
      if (lb.listing) return;
      lb.listing = true;
      lb.asked_sort = lb.sort;
      if (lb.rows.empty() && lb.st != UiStatsState::Off) lb.st = UiStatsState::Loading;
    } else {
      if (lb.busy) return;
      lb.busy = true;
    }
    const uint32_t gen = ++lb.gen;
    event("stats_request", std::string("{\"k\":\"") + (list ? "list" : "mine") + "\"}");
    LobbyClient* client = svc.lobby_client;
    const std::string server = inet_addr();
    ClientRequest req;
    req.kind = ClientRequest::Kind::Stats;
    req.log_line = line;
    jobs.run(list ? "lb_list" : "lb_mine", [this, client, server, req, list, gen]() {
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, list, gen, server]() { lb_answer(r, list, gen, server); });
    });
  }
  void lb_list() {
    lb_reset_for_server();
    lb_send(lider::list_request(lb.sort, evt::secret_valid(settings.stats_key) ? settings.stats_key : std::string()), true);
  }
  // the switch: the device's own choice first (kept even when the server is away or has no table), then the server is told
  void lb_toggle(bool on) {
    if (settings.stats_on != on) {
      settings.stats_on = on;
      save_now();
    }
    event("stats_switch", std::string("{\"on\":") + (on ? "true" : "false") + "}");
    if (!on && !evt::secret_valid(settings.stats_key)) return;   // nothing was ever counted: nothing to hide
    lb_reset_for_server();
    if (lb.st != UiStatsState::Off) lb_send(lider::mine_request(stats_key(), on, false), false);
  }
  void lb_reset() {
    event("stats_reset", "{}");
    lb_reset_for_server();
    if (!evt::secret_valid(settings.stats_key)) {   // no key: no rows anywhere
      lb.note = "reset";
      return;
    }
    if (lb.st == UiStatsState::Off || lb.busy) return;
    lb.resetting = true;
    lb_send(lider::mine_request(settings.stats_key, settings.stats_on, true), false);
  }
  static UiStatsRow lb_row(const lider::Row& r) {
    UiStatsRow u;
    u.rank = r.rank;
    u.name = r.name;
    u.device = r.device;
    u.guest = r.guest;
    u.mine = r.mine;
    for (size_t i = 0; i < u.v.size() && i < r.v.size(); ++i) u.v[i] = r.v[i];
    return u;
  }
  static const char* lb_note_of(lider::Err e) {
    switch (e) {
      case lider::Err::Limit: return "limit";
      case lider::Err::Busy: return "busy";
      default: return "bad";
    }
  }
  // [3.7 T-CILASON 7] REV-3: a list that did not come: the yellow title goes back to the order of the rows on the screen
  void lb_sort_back() {
    if (!lb.rows.empty()) lb.sort = lb.rows_sort;
  }
  void lb_answer(const LobbyResult& r, bool list, uint32_t gen, const std::string& server) {
    (list ? lb.listing : lb.busy) = false;
    const bool was_reset = !list && lb.resetting;
    if (!list) lb.resetting = false;
    if (server != inet_addr() || lb.server != server) return;   // the address changed under the request
    if (!r.ok) {
      if (list) {
        lb.st = UiStatsState::Failed;
        lb.note = "net";
        lb_sort_back();
      } else {
        lb.note = "net";
      }
      event("stats_failed", "{\"why\":\"net\"}");
      return;
    }
    const ServerResponse& s = r.response;
    if (s.kind == ServerResponse::Kind::Error) {
      const lider::Err e = !s.code ? lider::Err::Off : lider::class_of(*s.code);
      if (e == lider::Err::Off) {
        lb.st = UiStatsState::Off;
        lb.rows.clear();
        lb.mine.clear();
      } else {
        lb.note = lb_note_of(e);
        if (list && lb.rows.empty()) lb.st = UiStatsState::Failed;
        if (list) lb_sort_back();
      }
      event("stats_refused", "{\"code\":" + jstr(e == lider::Err::Off ? std::string("off") : std::string(lb_note_of(e))) + "}");
      return;
    }
    std::string why;
    if (list && s.kind == ServerResponse::Kind::StatsTable) {
      if (gen != lb.gen && lb.busy) return;   // a toggle / reset went after it: its own list follows
      lider::Table t;
      if (lider::parse_table(s.raw, &t, &why) != lider::Err::None) {
        lb.note = "bad";
        if (lb.rows.empty()) lb.st = UiStatsState::Failed;
        lb_sort_back();
        return;
      }
      lb.rows.clear();
      lb.mine.clear();
      for (const auto& x : t.rows) lb.rows.push_back(lb_row(x));
      for (const auto& x : t.mine) lb.mine.push_back(lb_row(x));
      lb.total = t.total;
      lb.rows_sort = lb.asked_sort;
      lb.st = UiStatsState::Ready;
      event("stats_table", "{\"rows\":" + std::to_string(lb.rows.size()) + ",\"mine\":" + std::to_string(lb.mine.size()) + ",\"total\":" +
                               std::to_string(lb.total) + ",\"sort\":" + jstr(lb.asked_sort) + "}");
      if (lb.sort != lb.asked_sort) lb_list();   // [3.7 X-LIDERLIK] another title was pressed while this list was on its way
      return;
    }
    if (!list && s.kind == ServerResponse::Kind::StatsDone) {
      bool on = false;
      uint32_t removed = 0;
      if (lider::parse_done(s.raw, &on, &removed, &why) != lider::Err::None) {
        lb.note = "bad";
        return;
      }
      event("stats_done", "{\"on\":" + std::string(on ? "true" : "false") + ",\"removed\":" + std::to_string(removed) + "}");
      if (was_reset) lb.note = "reset";
      else lb.note.clear();
      lb_list();   // the table as it is now
      return;
    }
    lb.note = "bad";
  }
  void lb_fill(UiStats& u) const {
    u.available = lb_possible();
    if (!u.available) return;
    u.on = settings.stats_on;
    u.sort = lb.sort;
    if (lb.server != inet_addr()) return;
    u.state = lb.st;
    u.total = lb.total;
    u.rows = lb.rows;
    u.mine = lb.mine;
    u.busy = lb.busy;
    u.note = lb.note;
  }

  // ---------------------------------------------------------------- [3.7 X-MASTER] the server list and a server's password (docs/v37/X-MASTER.md)
  // "Sunucular" reads the list a master gives (listing is a server's own choice: `blt2-server --list-on`), measures every listed server's
  // ping itself (one TCP connect to its lobby port, at most 16 at once) and sorts by it; a server of another protocol is greyed. The master
  // is the internet server's host on kDefaultLobbyPort + 1 unless the player typed a "Liste adresi" (settings "master_server";
  // BLT2_MASTER_SERVER in tests): no address ships in the app. When the master does not answer, the last list (settings "master_cache",
  // the same checks as an answer) is shown and pinged. Picking a row makes it the internet server (as Kaydet does); when nothing was typed
  // and the row is on another host, the list's master becomes the typed "Liste adresi" (XR-1: else the next visit would ask the row's host,
  // where no master runs, and lose the cached list). The pick also trusts the key the
  // master proved for it when nothing is remembered for that address (lobby_chan_client.h learn). A password server: the player types the
  // password once; only its derived key is kept (per address, in the settings when "Şifreyi hatırla" is on, else for this run) and the
  // lobby channel proves it on its own whenever the server answers SERVER_LOCKED. A wrong password is forgotten at once.
  struct Ml {
    UiServersState st = UiServersState::Idle;
    std::string from;                  // the master the rows came from
    std::vector<master::Entry> rows;
    std::vector<float> ping;
    bool cached = false, busy = false;
    std::string note;
    std::string pw_addr, pw_name, pw_note;
    std::map<std::string, std::string> run_keys;   // addr -> key hex given for this run only ("Şifreyi hatırla" off)
    std::string wrong_for;             // the address whose password the server called wrong (the card says so until a new one)
    std::string last_code;             // the internet poller's last Error code
    uint32_t gen = 0;
    double listed_s = -1;
  } ml;
  struct MlFetch {
    bool ok = false;
    std::string why, detail;           // why: "net" | "limit" | "old" | "bad"
    std::vector<master::Entry> rows;
    std::vector<float> ping;
    bool cached = false;
  };
  static int master_port() { return kDefaultLobbyPort + 1; }
  std::string ml_override() const {
    if (auto v = env("BLT2_MASTER_SERVER"); v && !utf8::trim(*v).empty())
      return normalize_server_addr(utf8::trim(*v), master_port()).value_or(std::string());
    return settings.master_server;
  }
  std::string ml_master() const { return master::master_addr(inet_addr(), ml_override(), master_port()); }
  bool ml_saved_key(const std::string& addr, std::string* hex = nullptr) const {
    for (const auto& kv : settings.server_pw)
      if (kv.first == addr) {
        if (hex) *hex = kv.second;
        return true;
      }
    return false;
  }
  bool ml_pw_known(const std::string& addr) const { return ml_saved_key(addr) || ml.run_keys.count(addr) != 0; }
  // the pings: one TCP connect each (the lobby closes an empty connection without a strike), 16 at once, 1.5 s at most
  static std::vector<float> ml_pings(const std::vector<master::Entry>& rows) {
    std::vector<float> out(rows.size(), -1.0f);
    for (size_t at = 0; at < rows.size(); at += 16) {
      std::vector<std::thread> th;
      for (size_t i = at; i < rows.size() && i < at + 16; ++i) {
        auto one = [&rows, &out, i]() {
          net::V4 to;
          if (!net::parse_ipv4(rows[i].host, to.ip)) return;
          to.port = uint16_t(rows[i].port);
          net::IoErr e;
          const auto t0 = std::chrono::steady_clock::now();
          const net::sock_t s = net::tcp_connect(to, 1500, &e);
          if (s == net::kBadSock) return;
          out[i] = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
          net::close_sock(s);
        };
        try {
          th.emplace_back(one);
        } catch (const std::exception&) {   // a console out of threads: this one in line (never a crash)
          one();
        }
      }
      for (auto& t : th) t.join();
    }
    return out;
  }
  // the job: every page (at most kPagesRead), then the pings; the cache (the same master's) when the master does not answer
  static MlFetch ml_fetch(LobbyClient& client, const std::string& addr, int port, std::vector<master::Entry> cache) {
    MlFetch f;
    uint32_t pages = 1;
    for (uint32_t pg = 0; pg < pages && pg < master::kPagesRead; ++pg) {
      ClientRequest req;
      req.kind = ClientRequest::Kind::Master;
      req.log_line = master::list_request(pg);
      const LobbyResult r = client.request(addr, port, req, pg == 0 ? 1 : 0);
      if (!r.ok) {
        f.why = "net";
        f.detail = r.error.message;
        break;
      }
      if (r.response.kind == ServerResponse::Kind::Error) {
        const std::string code = r.response.code.value_or(std::string());
        f.why = code == master::kCodeListLimit ? "limit" : (code.empty() && r.response.message.find("Sunucu") == 0 ? "net" : "old");
        f.detail = r.response.message;
        break;
      }
      master::Page p;
      std::string why;
      if (r.response.kind != ServerResponse::Kind::Servers || !master::parse_servers(r.response.raw, &p, &why)) {
        f.why = r.response.kind == ServerResponse::Kind::Servers ? "bad" : "old";
        f.detail = why;
        break;
      }
      pages = std::min<uint32_t>(p.pages, master::kPagesRead);
      for (auto& e : p.servers) {
        const bool dup = std::any_of(f.rows.begin(), f.rows.end(), [&](const master::Entry& x) { return x.addr() == e.addr(); });
        if (!dup) f.rows.push_back(std::move(e));
      }
      if (pg + 1 == pages) f.ok = true;
    }
    if (!f.ok) {
      f.rows.clear();
      if (cache.empty()) return f;
      f.rows = std::move(cache);
      f.cached = true;
    }
    f.ping = ml_pings(f.rows);
    master::sort_by_ping(f.rows, f.ping);
    return f;
  }
  void ml_list() {
    if (!svc.lobby_client || ml.busy) return;
    const std::string addr = ml_master();
    if (addr.empty()) {
      ml.st = UiServersState::Failed;
      ml.note = "nomaster";
      event("servers_failed", "{\"why\":\"nomaster\"}");
      return;
    }
    ml.busy = true;
    if (ml.from != addr) {
      ml.rows.clear();
      ml.ping.clear();
      ml.cached = false;
    }
    if (ml.rows.empty()) ml.st = UiServersState::Loading;
    ml.note.clear();
    const uint32_t gen = ++ml.gen;
    event("servers_request", "{\"master\":" + jstr(addr) + "}");
    LobbyClient* client = svc.lobby_client;
    std::vector<master::Entry> cache = settings.master_cache_from == addr ? settings.master_cache : std::vector<master::Entry>();
    const int port = master_port();
    jobs.run("ml_list", [this, client, addr, gen, port, cache]() {
      MlFetch f = ml_fetch(*client, addr, port, cache);
      post_result([this, f, gen, addr]() { ml_answer(f, gen, addr); });
    });
  }
  void ml_answer(const MlFetch& f, uint32_t gen, const std::string& addr) {
    if (gen != ml.gen) return;
    ml.busy = false;
    if (addr != ml_master()) return;   // the address changed under the request
    ml.from = addr;
    ml.rows = f.rows;
    ml.ping = f.ping;
    ml.cached = f.cached;
    if (f.ok) {
      ml.st = UiServersState::Ready;
      ml.listed_s = now();
      settings.master_cache.assign(f.rows.begin(), f.rows.begin() + std::min(f.rows.size(), master::kPageMax));
      settings.master_cache_from = settings.master_cache.empty() ? std::string() : addr;
      save_now();
    } else {
      ml.st = UiServersState::Failed;
      ml.note = f.why;
    }
    std::string list = "[";
    for (size_t i = 0; i < ml.rows.size(); ++i) {
      const master::Entry& e = ml.rows[i];
      if (i) list += ",";
      list += "{\"addr\":" + jstr(e.addr()) + ",\"ping\":" + (ml.ping[i] < 0 ? std::string("null") : std::to_string(int(ml.ping[i] + 0.5f))) +
              ",\"password\":" + (e.password ? "true" : "false") + ",\"proto\":" + std::to_string(e.proto) + "}";
    }
    event(f.ok ? "servers_list" : "servers_failed", "{\"master\":" + jstr(addr) + ",\"ok\":" + (f.ok ? "true" : "false") + ",\"why\":" + jstr(f.why) +
                                                        ",\"cached\":" + (f.cached ? "true" : "false") + ",\"servers\":" + list + "]}");
    if (!f.ok && !f.detail.empty()) log("[servers] " + addr + ": " + f.detail);
  }
  void ml_entered() {
    ml.note.clear();
    if (!ml.busy && (ml.listed_s < 0 || now() - ml.listed_s > 30 || ml.from != ml_master())) ml_list();
  }
  void ml_set_master(const std::string& raw) {
    const std::string t = utf8::trim(raw);
    std::string n;
    if (!t.empty()) {
      const auto a = normalize_server_addr(t, master_port());
      if (!a) {
        ml.note = "bad";
        event("servers_failed", "{\"why\":\"address\"}");
        return;
      }
      n = *a;
    }
    if (n != settings.master_server) {
      settings.master_server = n;
      save_now();
    }
    ml.listed_s = -1;
    ml_list();
  }
  // a row: the internet server from now on (Kaydet's way), the master's key for it, then the password when it has one and none is known
  void ml_pick(const std::string& addr) {
    const auto it = std::find_if(ml.rows.begin(), ml.rows.end(), [&](const master::Entry& e) { return e.addr() == addr; });
    if (it == ml.rows.end() || it->proto != kNetProto) {
      event("server_pick_refused", "{\"addr\":" + jstr(addr) + ",\"why\":" + jstr(it == ml.rows.end() ? "unknown" : "version") + "}");
      return;
    }
    const master::Entry e = *it;
    const std::string list_from = ml.from, typed = ml_override();
    if (!save_server_address(e.addr())) return;
    // [XR-1] the list's master stays the master (and its cached list stays valid) although the internet server moved to the row's host
    if (const std::string pin = master::master_pin_on_pick(list_from, typed, e.addr(), master_port()); !pin.empty()) {
      settings.master_server = pin;
      save_now();
      event("servers_master_kept", "{\"master\":" + jstr(pin) + "}");
    }
    lchan::Key32 k{};
    std::string raw;
    if (lchan::unhex(e.key, &raw) && raw.size() == 32) {
      std::copy(raw.begin(), raw.end(), k.begin());
      lobby_channel().learn(e.addr(), k);
    }
    ml_install_keys();
    const bool ask = e.password && !ml_pw_known(e.addr());
    event("server_picked", "{\"addr\":" + jstr(e.addr()) + ",\"password\":" + (e.password ? "true" : "false") + ",\"ask\":" + (ask ? "true" : "false") + "}");
    if (ask) {
      ml.pw_addr = e.addr();
      ml.pw_name = e.name;
      ml.pw_note.clear();
      return;
    }
    ml.note = "picked";
    if (state == AppState::Servers) back();
  }
  void ml_password_open(const std::string& addr) {
    const std::string a = addr.empty() ? inet_addr() : addr;
    if (a.empty()) return;
    ml.pw_addr = a;
    ml.pw_name.clear();
    for (const auto& e : ml.rows)
      if (e.addr() == a) ml.pw_name = e.name;
    ml.pw_note = ml.wrong_for == a ? "wrong" : (ml.last_code == master::kCodeRate ? "rate" : "");
  }
  void ml_password(const std::string& pw, bool remember) {
    const std::string a = ml.pw_addr.empty() ? inet_addr() : ml.pw_addr;
    if (a.empty()) return;
    if (!master::password_ok(pw)) {
      ml.pw_note = "bad";
      event("server_password", "{\"ok\":false,\"why\":\"bad\"}");
      return;
    }
    const auto key = master::derive_key(pw);
    const std::string hex = lchan::hex(key.data(), key.size());
    auto& v = settings.server_pw;
    v.erase(std::remove_if(v.begin(), v.end(), [&](const auto& kv) { return kv.first == a; }), v.end());
    ml.run_keys.erase(a);
    if (remember) {
      if (v.size() >= 32) v.erase(v.begin());   // the oldest goes
      v.emplace_back(a, hex);
    } else {
      ml.run_keys[a] = hex;
    }
    save_now();
    if (ml.wrong_for == a) ml.wrong_for.clear();
    event("server_password", "{\"ok\":true,\"remember\":" + std::string(remember ? "true" : "false") + "}");   // never the password or its key
    ml.pw_addr.clear();
    ml.pw_name.clear();
    ml.pw_note.clear();
    ml_install_keys();
    if (state == AppState::Servers) back();
  }
  // every known key into the lobby channel, by the resolved address (a name lookup: a job)
  void ml_install_keys() {
    std::vector<std::pair<std::string, std::string>> all = settings.server_pw;
    for (const auto& kv : ml.run_keys) all.emplace_back(kv.first, kv.second);
    if (all.empty()) return;
    jobs.run("ml_keys", [this, all]() {
      for (const auto& kv : all) {
        std::string resolved, why, raw;
        if (!resolve_v4(kv.first, kDefaultLobbyPort, &resolved, &why) || !lchan::unhex(kv.second, &raw) || raw.size() != 32) continue;
        lchan::Key32 k{};
        std::copy(raw.begin(), raw.end(), k.begin());
        lobby_channel().set_password_key(resolved, k);
      }
      post_result([this]() {
        if (inet) inet->wake();
      });
    });
  }
  // every frame: a wrong password is forgotten here too (the channel already dropped it), the open panel says why
  void ml_step() {
    if (!inet) return;
    const InternetPoller::State st = inet->state();
    const std::string a = inet_addr();
    if (st.addr != a || st.code == ml.last_code) return;
    ml.last_code = st.code;
    if (st.code == master::kCodeWrong) {
      ml.wrong_for = a;
      auto& v = settings.server_pw;
      const size_t n = v.size();
      v.erase(std::remove_if(v.begin(), v.end(), [&](const auto& kv) { return kv.first == a; }), v.end());
      if (v.size() != n) save_now();
      ml.run_keys.erase(a);
      if (ml.pw_addr == a) ml.pw_note = "wrong";
      event("server_password_wrong", "{\"addr\":" + jstr(a) + "}");
    } else if (st.code == master::kCodeRate && ml.pw_addr == a) {
      ml.pw_note = "rate";
    }
  }
  int ml_card() const {   // UiInternet::password
    if (!inet) return 0;
    const InternetPoller::State st = inet->state();
    if (st.addr != inet_addr() || st.reachable.value_or(true)) return 0;
    if (st.code == master::kCodeRate) return 3;
    if (st.code == master::kCodeWrong) return 2;
    if (st.code == master::kCodeLocked) return ml.wrong_for == st.addr ? 2 : 1;
    return 0;
  }
  void ml_fill(UiServers& u) const {
    u.available = svc.lobby_client != nullptr;
    if (!u.available) return;
    u.state = ml.st;
    u.cached = ml.cached;
    u.master = ml_master();
    u.master_typed = settings.master_server;
    u.note = ml.note;
    u.busy = ml.busy;
    u.pw_addr = ml.pw_addr;
    u.pw_name = ml.pw_name;
    u.pw_note = ml.pw_note;
    const std::string cur = inet_addr();
    for (size_t i = 0; i < ml.rows.size(); ++i) {
      const master::Entry& e = ml.rows[i];
      UiServerRow r;
      r.addr = e.addr();
      r.name = e.name;
      r.version = e.version;
      r.players = e.players;
      r.rooms = e.rooms;
      r.ping_ms = i < ml.ping.size() ? ml.ping[i] : -1.0f;
      r.password = e.password;
      r.compatible = e.proto == kNetProto;
      r.remembered = ml_pw_known(r.addr);
      r.current = r.addr == cur;
      u.rows.push_back(std::move(r));
    }
  }

  // ---------------------------------------------------------------- [3.6 H-GUNLUK-YUKLE] the app's own log to the server
  // The log overlay's "Sunucuya gönder" (docs/v36/H-GUNLUK-YUKLE.md): the platform's log files (see log_sources) are read from their tail,
  // scrubbed of home paths, account / device names, addresses, MACs and keys (app/logs/log_upload.h), compressed, and sent to the INTERNET
  // server in LogBegin + LogPart requests over the lobby channel, one request in flight; a server before 3.6 answers a code-less Error
  // ("this server does not take logs yet"). Packing runs on a worker. Nothing runs by itself: only the player's press (or the `log_upload`
  // test command) starts it. Events: log_up_start / log_up_ready / log_up_done / log_up_failed (never a path, a name or an address).
  struct LogUp {
    UiLogUpState st = UiLogUpState::Idle;
    std::string note, id;
    uint64_t bytes = 0;
    uint32_t gen = 0;
    std::string server;
    std::shared_ptr<logup::Packed> pk;
    logup::Meta meta;
    std::string up;
    uint32_t part_max = 0;
    uint64_t off = 0;
    int fails = 0;
    std::string last_room;
    double room_at = -1e9;
  } lu;

  // The files of this platform, oldest first (name as sent, path); the app's in-memory log lines follow as app-ring.log. Desktop: <data>/logs (else <data>) app20.prev.log + app20.log (the
  // AppLog of host/desktop); Switch and PS4: <data>/app20.prev.log + app20.log; Android and iOS: <data>/octoblast.prev.log + octoblast.log
  // (the host's own file, kept one generation since this change). A missing file is skipped.
  std::vector<std::pair<std::string, std::string>> log_sources() const {
    const bool desktop = cfg.os == Os::MacOs || cfg.os == Os::Windows || cfg.os == Os::Linux;
    const std::string dir = desktop && !dirs.logs.empty() ? dirs.logs : dirs.root;
    std::vector<std::pair<std::string, std::string>> out;
    if (dir.empty()) return out;
    const bool mobile = is_mobile_os(cfg.os);
    const char* prev = mobile ? "octoblast.prev.log" : "app20.prev.log";
    const char* cur = mobile ? "octoblast.log" : "app20.log";
    out.emplace_back(prev, (fs::u8path(dir) / prev).u8string());
    out.emplace_back(cur, (fs::u8path(dir) / cur).u8string());
    // [3.7 X-ARAC, O-025] a desktop LAN room's own server writes its event log beside them (relay_child.cpp; at most 2 files of 1 MB)
    if (desktop)
      for (const char* f : {"lan-events.log.1", "lan-events.log"}) out.emplace_back(f, (fs::u8path(dir) / f).u8string());
    return out;
  }
  static const char* log_os_name(Os o) {
    switch (o) {
      case Os::MacOs: return "macos";
      case Os::Windows: return "windows";
      case Os::Linux: return "linux";
      case Os::Android: return "android";
      case Os::IOS: return "ios";
      case Os::Switch: return "switch";
      case Os::Ps4: return "ps4";
    }
    return "other";
  }
  logup::ScrubCtx log_scrub_ctx() const {
    logup::ScrubCtx x;
    for (const char* k : {"USER", "USERNAME", "LOGNAME"})
      if (auto v = env(k)) {
        const std::string t = utf8::trim(*v);
        if (!t.empty()) x.users.push_back(t);
      }
    if (auto v = env("COMPUTERNAME")) x.devices.push_back(utf8::trim(*v));
    if (auto v = env("HOSTNAME")) x.devices.push_back(utf8::trim(*v));
    x.devices.push_back(logup::host_name());
    for (size_t i = x.devices.size(); i-- > 0;) {   // the host name's first label too ("Ali-MacBook" of "Ali-MacBook.local")
      const size_t dot = x.devices[i].find('.');
      if (dot != std::string::npos && dot > 0) x.devices.push_back(x.devices[i].substr(0, dot));
    }
    x.devices.erase(std::remove_if(x.devices.begin(), x.devices.end(), [](const std::string& s) { return s.empty(); }), x.devices.end());
    // the lobby server's own address stays: it is not the player's
    std::string h = inet_addr();
    const size_t colon = h.rfind(':');
    if (colon != std::string::npos && h.find(':') == colon) h.erase(colon);
    if (!h.empty()) x.keep_ips.push_back(h);
    return x;
  }
  bool log_up_available() const { return svc.lobby_client != nullptr && !inet_addr().empty(); }
  bool log_up_running() const { return lu.st == UiLogUpState::Packing || lu.st == UiLogUpState::Sending; }
  UiLogUpload log_up_ui() const {
    UiLogUpload u;
    u.available = log_up_available() || log_up_running();
    u.state = lu.st;
    u.note = lu.note;
    u.id = lu.id;
    u.bytes = lu.bytes;
    if (lu.st == UiLogUpState::Sending && lu.pk && !lu.pk->zst.empty()) u.progress = float(double(lu.off) / double(lu.pk->zst.size()));
    return u;
  }
  void log_up_note_room() {
    if (!svc.lobby || now() - lu.room_at < 2.0) return;
    lu.room_at = now();
    if (const auto s = svc.lobby->snapshot()) {
      if (!s->room.room_id.empty()) lu.last_room = s->room.room_id;
      else if (!s->room_id.empty()) lu.last_room = s->room_id;
    }
  }
  void log_up_fail(const char* note) {
    lu.st = UiLogUpState::Failed;
    lu.note = note;
    lu.pk.reset();
    lu.up.clear();
    event("log_up_failed", std::string("{\"note\":\"") + note + "\"}");
  }
  void log_upload_start() {
    if (log_up_running()) return;
    lu.note.clear();
    lu.id.clear();
    lu.bytes = 0;
    if (inet_addr().empty()) {
      log_up_fail("noserver");
      return;
    }
    if (!svc.lobby_client) {
      log_up_fail("net");
      return;
    }
    log_up_note_room();
    ++lu.gen;
    lu.st = UiLogUpState::Packing;
    lu.server = inet_addr();
    lu.off = 0;
    lu.fails = 0;
    lu.meta = logup::Meta{};
    lu.meta.player = evt_name();
    lu.meta.room = lu.last_room;
    lu.meta.dev = logup::dev_id(evt_key());
    lu.meta.os = log_os_name(cfg.os);
    lu.meta.build = cfg.version;
    lu.meta.net = cfg.static_identity.size() >= 16 ? cfg.static_identity.substr(0, 16) : std::string();
    const auto sources = log_sources();
    // the app's own log lines (the ones the Günlük screen lists: at most the last 250) are not in any file: they go along as a third part,
    // but only beside real files (no file, nothing to send)
    std::string ring;
    for (const std::string& l : log_lines) ring += l + "\n";
    const logup::ScrubCtx ctx = log_scrub_ctx();
    const int64_t now_unix = int64_t(wall_unix_s());
    const uint32_t gen = lu.gen;
    event("log_up_start", "{}");
    std::fflush(stderr);   // the consoles buffer stderr: what the session wrote so far must be in the file
    jobs.run("log_pack", [this, sources, ring, ctx, now_unix, gen]() {
      std::vector<logup::Input> in;
      for (const auto& s : sources) {
        logup::Input f;
        f.name = s.first;
        if (logup::read_tail(s.second, logup::kReadTail, &f.text, &f.mtime)) in.push_back(std::move(f));
      }
      if (!in.empty() && !ring.empty()) {
        logup::Input f;
        f.name = "app-ring.log";
        f.text = ring;
        f.mtime = now_unix;
        in.push_back(std::move(f));
      }
      auto pk = std::make_shared<logup::Packed>();
      std::string why;
      const bool ok = !in.empty() && logup::package(in, ctx, now_unix, pk.get(), &why);
      post_result([this, gen, ok, pk, why, empty = in.empty()]() { log_up_packed(gen, ok, pk, empty ? std::string("empty") : why); });
    });
  }
  void log_up_packed(uint32_t gen, bool ok, const std::shared_ptr<logup::Packed>& pk, const std::string& why) {
    if (gen != lu.gen || lu.st != UiLogUpState::Packing) return;
    if (!ok) {
      log_up_fail(why == "too_big" ? "too_big" : why == "empty" ? "empty" : "other");
      return;
    }
    lu.pk = pk;
    lu.st = UiLogUpState::Sending;
    lu.off = 0;
    lu.up.clear();
    event("log_up_ready", "{\"bytes\":" + std::to_string(pk->zst.size()) + ",\"raw\":" + std::to_string(pk->raw) + ",\"files\":" +
                              std::to_string(pk->files.size()) + "}");
    log_up_send();
  }
  // one request in flight: LogBegin while there is no upload id yet, else the part at lu.off
  void log_up_send() {
    if (lu.st != UiLogUpState::Sending || !lu.pk) return;
    if (inet_addr() != lu.server) {   // the address changed under the upload
      log_up_fail("net");
      return;
    }
    ClientRequest req;
    req.kind = ClientRequest::Kind::Log;
    const bool begin = lu.up.empty();
    size_t n = 0;
    if (begin) {
      req.log_line = logup::begin_line(*lu.pk, lu.meta);
    } else {
      const size_t cap = lu.part_max ? std::min<size_t>(lu.part_max, logup::kPartMax) : logup::kPartMax;
      n = std::min<size_t>(cap, lu.pk->zst.size() - size_t(lu.off));
      req.log_line = logup::part_line(lu.up, lu.off, reinterpret_cast<const uint8_t*>(lu.pk->zst.data()) + lu.off, n);
    }
    LobbyClient* client = svc.lobby_client;
    const std::string server = lu.server;
    const uint32_t gen = lu.gen;
    const uint64_t off = lu.off;
    jobs.run("log_req", [this, client, server, req, gen, begin, off, n]() {
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, gen, begin, off, n]() { log_up_answer(r, gen, begin, off, n); });
    });
  }
  void log_up_answer(const LobbyResult& r, uint32_t gen, bool begin, uint64_t off, size_t n) {
    if (gen != lu.gen || lu.st != UiLogUpState::Sending || !lu.pk) return;
    if (!r.ok) {
      // a lost connection: a part is asked again (the server answers a repeated offset with where to go on), a LogBegin is not
      if (!begin && ++lu.fails <= 3) {
        log_up_send();
        return;
      }
      log_up_fail("net");
      return;
    }
    lu.fails = 0;
    const ServerResponse& resp = r.response;
    std::string why;
    if (resp.kind == ServerResponse::Kind::Error) {
      logup::Err e = logup::error_class(resp.code);
      if (e == logup::Err::Bad && begin) e = logup::Err::Other;
      log_up_fail(logup::err_note(e));
      return;
    }
    if (begin) {
      logup::Ready rd;
      if (resp.kind != ServerResponse::Kind::LogReady || !logup::parse_ready(resp.raw, &rd, &why) || rd.max_bytes < lu.pk->zst.size()) {
        log_up_fail(resp.kind == ServerResponse::Kind::LogReady && !why.empty() ? "bad" : "too_big");
        return;
      }
      lu.up = rd.up;
      lu.part_max = rd.part_max;
      log_up_send();
      return;
    }
    if (resp.kind == ServerResponse::Kind::LogDone) {
      logup::Done d;
      if (!logup::parse_done(resp.raw, lu.up, &d, &why) || d.bytes != lu.pk->zst.size()) {
        log_up_fail("bad");
        return;
      }
      lu.st = UiLogUpState::Done;
      lu.id = d.id;
      lu.bytes = d.bytes;
      lu.off = lu.pk->zst.size();
      event("log_up_done", "{\"id\":\"" + d.id + "\",\"bytes\":" + std::to_string(d.bytes) + "}");
      lu.pk.reset();
      lu.up.clear();
      return;
    }
    uint64_t next = 0;
    if (resp.kind != ServerResponse::Kind::LogAck || !logup::parse_ack(resp.raw, lu.up, &next, &why) || next < off + n || next > lu.pk->zst.size()) {
      log_up_fail("bad");
      return;
    }
    lu.off = next;   // a resent part answers with how far the server is: never behind this part
    if (lu.off >= lu.pk->zst.size()) {   // every byte acknowledged but no LogDone: the server did not finish it
      log_up_fail("bad");
      return;
    }
    log_up_send();
  }

  // ---------------------------------------------------------------- [3.7 P-YEREL] "Sunucuya gönder" (docs/v37/P-YEREL.md)
  // A LAN match this desktop hosted goes up to the internet server: its LAN server child records the same sanitised server recording
  // an internet room gets (<data>/lan_replays/<id>.b5r, relay_child.cpp); that file is sent with ReplayUpBegin / ReplayUpPart
  // (B5_PROTOCOL.md B.9), NEVER the replay file itself (<data>/replays). Whether the server takes uploads is read from its ListReplays
  // answer (`"upload":true`; a 3.6 server never says it and is never sent an upload request: it would count an unknown line against
  // the address). Only the player's press (or the `replay_share` test verb) starts it; one at a time; a failure is shown on the row and
  // never retried by itself. Events: rep_up_probe / rep_up_start / rep_up_done / rep_up_failed (never a path, a name or an address).
  struct ShareUp {
    int cap = 0;                          // 0 unknown, 1 asking, 2 takes uploads, 3 does not, 4 no answer
    bool cap_points = false;              // [3.7 Y-LANESIT] the server takes the round points with an upload (`upload_points`)
    std::string cap_server;
    double cap_at = -1e9;
    uint32_t cap_gen = 0;
    std::vector<rshare::LanFile> files;   // the host's LAN recordings, newest first (read when the board opens)
    std::vector<rshare::LanFile> pfiles;  // [3.7 P-YEREL-PARTI] this device's Party recordings (<data>/party_replays), newest first
    uint32_t scan_gen = 0;
    mutable std::map<std::string, int> match;   // local replay path -> files index (-1 none), rebuilt after a scan
    bool active = false;
    std::string path, server, sha, up, src;
    std::shared_ptr<std::vector<uint8_t>> bytes;
    uint32_t part_max = 0, gen = 0;
    uint64_t off = 0;
    uint64_t points = 0;                  // [3.7 Y-LANESIT] the bytes of round points at the end of `bytes` (0 = the file alone)
    int fails = 0;
    std::map<std::string, std::pair<UiShareState, std::string>> results;   // this run's outcomes by local replay path
    std::set<std::string> listed;         // [T-CILA3 KI-5] the match ids the server's newest ListReplays page holds (the probe's answer)
  } shu;
  std::string lan_rec_dir() const { return dirs.root.empty() ? std::string() : (fs::u8path(dirs.root) / "lan_replays").u8string(); }
  // [3.7 P-YEREL-PARTI] the Party recordings' folder (lansrv/src/party_rec.h writes it while a Party match is recorded)
  std::string party_rec_dir() const { return dirs.root.empty() ? std::string() : (fs::u8path(dirs.root) / "party_replays").u8string(); }
  void share_board_opened() {
    if (lan_rec_dir().empty()) return;
    const std::string dir = lan_rec_dir(), pdir = party_rec_dir();
    const uint32_t g = ++shu.scan_gen;
    jobs.run("rep_up_scan", [this, dir, pdir, g]() {
      auto files = std::make_shared<std::vector<rshare::LanFile>>(rshare::scan(dir));
      auto pfiles = std::make_shared<std::vector<rshare::LanFile>>(rshare::scan(pdir));
      post_result([this, g, files, pfiles]() {
        if (g != shu.scan_gen) return;
        shu.files = std::move(*files);
        shu.pfiles = std::move(*pfiles);
        shu.match.clear();
        if (!shu.files.empty() || !shu.pfiles.empty()) share_probe(false);
      });
    });
  }
  void share_probe(bool force) {
    const std::string server = inet_addr();
    if (server.empty() || !svc.lobby_client) return;
    if (!force && shu.cap_server == server && (shu.cap == 1 || (shu.cap == 2 && now() - shu.cap_at < 300.0) || now() - shu.cap_at < 30.0)) return;
    if (shu.cap_server != server) shu.listed.clear();   // [3.7 T-CILA4] KI5-STALE-LIST: another server's ids never carry over
    shu.cap = 1;
    shu.cap_points = false;
    shu.cap_server = server;
    shu.cap_at = now();
    const uint32_t g = ++shu.cap_gen;
    LobbyClient* client = svc.lobby_client;
    ClientRequest req;
    req.kind = ClientRequest::Kind::ListReplays;
    req.replay_page = 0;
    jobs.run("rep_up_probe", [this, client, server, req, g]() {
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, g]() {
        if (g != shu.cap_gen) return;
        srep::List l;
        if (!r.ok) shu.cap = 4, shu.listed.clear();   // [3.7 T-CILA4] KI5-STALE-LIST: no answer, no list
        else if (r.response.kind == ServerResponse::Kind::ReplayList && srep::parse_list(r.response.raw, 0, &l, nullptr) == srep::Err::None) {
          shu.cap = l.upload ? 2 : 3;
          shu.cap_points = l.upload_points;
          // [T-CILA3 KI-5] a match the server already holds (an upload of an earlier run, or its own recording) reads "Sunucuda" after
          // a restart too: the upload's match id is the LAN recording's (net/blt2-net tests/replays.rs p_yerel_*); only this page is read
          shu.listed.clear();
          for (const srep::Item& it : l.items) shu.listed.insert(it.id);
        } else shu.cap = 3, shu.listed.clear();   // REPLAY_OFF, an older server, a refused line ([3.7 T-CILA4] KI5-STALE-LIST: no list)
        shu.cap_at = now();
        event("rep_up_probe", std::string("{\"upload\":") + (shu.cap == 2 ? "true" : "false") + ",\"answer\":" + (shu.cap == 4 ? "false" : "true") + "}");
      });
    });
  }
  // the recordings a local replay's row is matched against: a LAN match's (lan_replays) or a Party match's (party_replays)
  const std::vector<rshare::LanFile>* share_list(const replay::ReplayInfo& r) const {
    if (r.room_kind == "lan") return &shu.files;
    if (r.room_kind == "party") return &shu.pfiles;   // [3.7 P-YEREL-PARTI]
    return nullptr;
  }
  // the recording of a local replay (-1 = none: not a LAN match this device hosted, nor a Party match of this device)
  int share_file_of(const replay::ReplayInfo& r) const {
    const std::vector<rshare::LanFile>* list = share_list(r);
    if (!list || list->empty()) return -1;
    const auto it = shu.match.find(r.path);
    if (it != shu.match.end()) return it->second;
    std::vector<std::string> names;
    for (const replay::ReplayPlayer& p : r.players) names.push_back(p.name);
    // [3.7 P-YEREL-PARTI] a Party match: the time alone (one device plays one Party match at a time; the game's names in the
    // recording are not the names the Party board gives its seats)
    const int i = rshare::match_local(*list, r.created_unix, r.duration_ms, names, r.room_kind == "lan");
    shu.match[r.path] = i;
    return i;
  }
  void share_fill(UiReplayEntry& e, const replay::ReplayInfo& r) const {
    if (share_file_of(r) < 0) return;
    if (shu.active && shu.path == r.path) {
      e.share = UiShareState::Sending;
      e.share_progress = shu.bytes && !shu.bytes->empty() ? float(double(shu.off) / double(shu.bytes->size())) : 0.0f;
      return;
    }
    if (const auto it = shu.results.find(r.path); it != shu.results.end()) {
      e.share = it->second.first;
      e.share_note = it->second.second;
      if (e.share == UiShareState::Done || shu.cap == 2) return;
    }
    // [3.7 T-CILA4] the index is into the row's own list (share_list: lan_replays or party_replays), never shu.files for a Party row
    if (const int fi = share_file_of(r); fi >= 0 && shu.cap_server == inet_addr() && shu.listed.count((*share_list(r))[size_t(fi)].id)) {
      e.share = UiShareState::Done;   // [T-CILA3 KI-5] the server's list has it: nothing to send (the same answer a second upload gets)
      e.share_note = "exists";
      return;
    }
    if (inet_addr().empty()) e.share = UiShareState::Off, e.share_note = "noserver";
    else if (shu.cap == 2) e.share = shu.active ? UiShareState::Off : UiShareState::Ready, e.share_note = shu.active ? "busy" : "";
    else if (shu.cap == 3) e.share = UiShareState::Off, e.share_note = "off";
    else if (shu.cap == 4) e.share = UiShareState::Off, e.share_note = "net";
    else e.share = UiShareState::Off, e.share_note = "probe";
  }
  void share_fail(const std::string& path, const char* note) {
    shu.active = false;
    shu.bytes.reset();
    shu.up.clear();
    shu.results[path] = {UiShareState::Failed, note};
    if (std::string(note) == "off") shu.cap = 3;
    event("rep_up_failed", std::string("{\"note\":\"") + note + "\"}");
  }
  void share_start(const std::string& path) {
    if (shu.active) return;
    const replay::ReplayInfo* r = nullptr;
    for (const replay::ReplayInfo& x : rlist)
      if (x.path == path) r = &x;
    const int fi = r ? share_file_of(*r) : -1;
    const std::vector<rshare::LanFile>* list = r ? share_list(*r) : nullptr;
    if (fi < 0 || !list) {
      event("rep_up_failed", "{\"note\":\"nofile\"}");
      return;
    }
    if (inet_addr().empty() || !svc.lobby_client || shu.cap != 2) {
      event("rep_up_failed", std::string("{\"note\":\"") + (shu.cap == 3 ? "off" : "noserver") + "\"}");
      return;
    }
    shu.results.erase(path);
    shu.active = true;
    shu.path = path;
    shu.server = inet_addr();
    shu.off = 0;
    shu.up.clear();
    shu.fails = 0;
    shu.part_max = 0;
    shu.points = 0;
    shu.src = r->room_kind == "party" ? "party" : "lan";   // [3.7 P-YEREL-PARTI] the server lists it as "Parti"
    const uint32_t g = ++shu.gen;
    const std::string file = (*list)[size_t(fi)].path;
    const std::string file_id = (*list)[size_t(fi)].id;
    const bool want_points = shu.cap_points;   // [3.7 Y-LANESIT] only to a server that says `upload_points`
    event("rep_up_start", "{\"bytes\":" + std::to_string((*list)[size_t(fi)].bytes) + ",\"src\":\"" + shu.src + "\"}");
    jobs.run("rep_up_read", [this, file, file_id, want_points, g, path]() {
      auto b = std::make_shared<std::vector<uint8_t>>();
      std::string why;
      bool ok = false;
      {
        std::ifstream in(fs::u8path(file), std::ios::binary);
        if (in) {
          in.seekg(0, std::ios::end);
          const std::streamoff n = in.tellg();
          if (n > 0 && uint64_t(n) <= srep::kFileMax) {
            b->resize(size_t(n));
            in.seekg(0);
            ok = bool(in.read(reinterpret_cast<char*>(b->data()), n));
          }
        }
      }
      srep::FileHead head;
      ok = ok && srep::check_file(*b, "", &head, &why);   // a damaged recording never goes up
      // [3.7 Y-LANESIT] YUKLENEN-TEKRAR-NOKTA: the match's round points after it (whole, of this match, within the cap) or nothing
      uint64_t pts_n = 0;
      if (ok && want_points) {
        const std::vector<uint8_t> pts = rshare::read_points_beside(file, file_id);
        pts_n = pts.size();
        b->insert(b->end(), pts.begin(), pts.end());
      }
      const std::string sha = ok ? srep::sha256_hex(b->data(), b->size()) : std::string();
      post_result([this, g, path, ok, b, sha, why, pts_n]() {
        if (g != shu.gen || !shu.active) return;
        if (!ok) {
          log("[rep_up] the recording was not sent: " + (why.empty() ? std::string("unreadable") : why));
          share_fail(path, "damaged");
          return;
        }
        shu.bytes = b;
        shu.sha = sha;
        shu.points = pts_n;
        share_send();
      });
    });
  }
  void share_send() {
    if (!shu.active || !shu.bytes) return;
    if (inet_addr() != shu.server) {
      share_fail(shu.path, "net");
      return;
    }
    ClientRequest req;
    req.kind = ClientRequest::Kind::ReplayUp;
    const bool begin = shu.up.empty();
    size_t n = 0;
    if (begin) {
      req.log_line = rshare::begin_line(shu.bytes->size(), shu.sha, shu.src.empty() ? "lan" : shu.src, settings.player_name, shu.points);
    } else {
      const size_t cap = shu.part_max ? std::min<size_t>(shu.part_max, rshare::kPartMax) : rshare::kPartMax;
      n = std::min<size_t>(cap, shu.bytes->size() - size_t(shu.off));
      req.log_line = rshare::part_line(shu.up, shu.off, shu.bytes->data() + shu.off, n);
    }
    LobbyClient* client = svc.lobby_client;
    const std::string server = shu.server;
    const uint32_t g = shu.gen;
    const uint64_t off = shu.off;
    jobs.run("rep_up_req", [this, client, server, req, g, begin, off, n]() {
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, g, begin, off, n]() { share_answer(r, g, begin, off, n); });
    });
  }
  void share_answer(const LobbyResult& r, uint32_t g, bool begin, uint64_t off, size_t n) {
    if (g != shu.gen || !shu.active || !shu.bytes) return;
    const std::string path = shu.path;
    if (!r.ok) {   // a lost connection: a part is asked again (the server answers a repeated offset with where to go on)
      if (!begin && ++shu.fails <= 3) {
        share_send();
        return;
      }
      share_fail(path, "net");
      return;
    }
    shu.fails = 0;
    const ServerResponse& resp = r.response;
    std::string why;
    if (resp.kind == ServerResponse::Kind::Error) {
      share_fail(path, rshare::err_note(rshare::error_class(resp.code)));
      return;
    }
    if (begin) {
      rshare::Ready rd;
      if (resp.kind != ServerResponse::Kind::ReplayUpReady || !rshare::parse_ready(resp.raw, &rd, &why)) {
        share_fail(path, "bad");
        return;
      }
      if (rd.max_bytes < shu.bytes->size()) {
        share_fail(path, "too_big");
        return;
      }
      shu.up = rd.up;
      shu.part_max = rd.part_max;
      share_send();
      return;
    }
    if (resp.kind == ServerResponse::Kind::ReplayUpDone) {
      rshare::Done d;
      if (!rshare::parse_done(resp.raw, shu.up, &d, &why) || off + n != shu.bytes->size()) {
        share_fail(path, "bad");
        return;
      }
      const uint64_t sent_points = shu.points;   // [3.7 Y-LANESIT]
      shu.active = false;
      shu.off = shu.bytes->size();
      shu.bytes.reset();
      shu.up.clear();
      shu.results[path] = {UiShareState::Done, d.stored ? "stored" : "exists"};
      // [3.7 T-CILA6] ruling 355: an upload that finishes while the player is on another screen says so once (Tekrarlar shows the row)
      const bool elsewhere = state != AppState::Replays;
      if (elsewhere) toast(UiText("Tekrar sunucuya gönderildi.", "The replay was sent to the server."), ToastKind::Good);
      event("rep_up_done", "{\"id\":\"" + d.id + "\",\"stored\":" + (d.stored ? "true" : "false") + ",\"toast\":" + (elsewhere ? "true" : "false") +
                               ",\"points\":" + (d.points ? "true" : "false") + ",\"points_sent\":" + std::to_string(sent_points) + "}");
      return;
    }
    uint64_t next = 0;
    if (resp.kind != ServerResponse::Kind::ReplayUpAck || !rshare::parse_ack(resp.raw, shu.up, &next, &why) || next < off + n ||
        next >= shu.bytes->size()) {
      share_fail(path, "bad");
      return;
    }
    shu.off = next;
    share_send();
  }

  // ---------------------------------------------------------------- [B5-2] the server's stored replays (docs/v35/B5-2.md)
  // Tekrarlar' "Sunucu" tab: ListReplays / GetReplay on the internet server (B5_PROTOCOL.md B.4) over the lobby channel, the file kept in
  // <data>/server_replays (bounded, oldest first), played through the SEY-8 rebuild over a file link (spect_file_open). Only while the
  // spectator switch is on (BLT2_SPECTATE) and this build can watch: with them off the board is the old one and nothing here runs. Every
  // server field is hostile (app/replay/server_replays.h); one request is in flight at a time; a failure is shown once and never retried
  // by itself (BUSY waits at least 1 s and asks the same offset again, a lost connection retries three times).
  struct SrvRep {
    bool tab = false;                     // the "Sunucu" tab is the shown one
    UiSrvState st = UiSrvState::Idle;
    std::string problem;                  // Unavailable / Failed: the code (ui_input.h UiSrvEntry's list)
    std::vector<srep::Item> items;        // this build's own matches (watch8), newest first
    int hidden = 0;                       // [3.7 P-CILA2 H-428] the listed matches of another version (not playable here): the card says so
    bool more = false;
    uint32_t gen = 0;                     // a list answer of an older request is dropped
    uint32_t pages = 0;
    double listed_at = -1e9;
    // the download
    bool dl_active = false, dl_waiting = false, dl_play = true;
    bool dl_keep = false;                 // [3.7 P-ANLAR] «Kaydet»: kept on this device when it is here, not played
    std::string dl_id, dl_error;
    srep::Item dl_item;
    uint64_t dl_got = 0, dl_total = 0;
    std::string dl_sha;
    uint32_t dl_gen = 0;
    int dl_tries = 0, dl_restarts = 0;
    double dl_next_at = 0;                // a retry waits until this time
    // [G-SUNUCU-NOKTA] after the file, its round points (<id>.b5p) when the server kept them and the cache can hold them: the
    // same parts machinery with `"points":true`; a points download that fails leaves the replay playable (no points)
    bool dl_pts = false;
    uint64_t dl_pts_want = 0;             // the list's points size (0 = none to fetch)
    // [G-ONE-CIKAN-2] then its talk markers (<id>.b5t, the «Öne çıkan anlar» list's talk rows) when the server has them: the same
    // parts with `"talk":true`, gathered in memory (at most ~80 KiB) and written whole; a failure plays without them
    bool dl_tlk = false;
    uint64_t dl_tlk_want = 0;
    std::vector<uint8_t> dl_tlk_buf;
    bool dl_inflight = false;
  } sr;
  mutable std::unique_ptr<srep::Cache> srcache_;
  bool srv_available() const { return spect_available() && cfg.replay_playback && storage && !dirs.root.empty(); }
  std::string own_watch8() const { return cfg.watch_identity.size() >= 16 ? cfg.watch_identity.substr(0, 16) : std::string(); }
  // [REPLAY-SIMID] the simulation watch identity of the class shown (64 hex, "" = none) and its first 16 hex ("sim8")
  std::string own_sim_watch() const {
    std::string sw;
    if (!cfg.sim_identity || !cfg.sim_identity(class_identity(), nullptr, nullptr, &sw)) sw.clear();
    return sw;
  }
  // [3.7 P-ANALIZ] the sim watch (64 hex) of a released older build whose recordings play here (AppConfig::sim_older) when `sim8` (a
  // stored match's 16 hex) is its; "" otherwise. Stored files only: a live view is admitted by the watch identity as before.
  std::string older_sim_watch(const std::string& sim8) const {
    if (sim8.size() != 16 || !cfg.sim_older) return {};
    for (const replay::SimOlder& o : cfg.sim_older(class_identity()))
      if (o.sim_watch.compare(0, 16, sim8) == 0) return o.sim_watch;
    return {};
  }
  // [REPLAY-SIMID] CreateRoom / JoinRoom carry the simulation watch identity when this build has one and its rooms can be
  // watched (a stored server match is a watchable match); set once the identity is probed
  void sim_to_lobby() {
    if (!svc.lobby || !spect_flag() || cfg.watch_identity.empty()) return;
    const std::string sw = own_sim_watch();
    svc.lobby->set_sim(sw.size() == 64 ? std::optional<std::string>(sw) : std::nullopt);
  }
  std::string own_sim8() const {
    const std::string sw = own_sim_watch();
    return sw.size() >= 16 ? sw.substr(0, 16) : std::string();
  }
  srep::Cache* srv_cache() const {
    if (!srv_available()) return nullptr;
    if (!srcache_) {
      const bool small = cfg.os == Os::Switch || is_mobile_os(cfg.os);
      srcache_ = std::make_unique<srep::Cache>((fs::u8path(dirs.root) / "server_replays").u8string(), small ? 24ull * 1000 * 1000 : 64ull * 1000 * 1000,
                                               small ? 40 : 100);
      srcache_->sweep(0);
    }
    return srcache_.get();
  }
  // ---- [3.7 P-ANLAR] «Kaydet» on a server replay: <root>/server_replays/kept, the same files under the same names, no cap, never evicted.
  // They are listed in "Bu cihazda" with the player's own replays, from the disk alone: what the server deletes stays here.
  mutable std::unique_ptr<srep::Cache> srkept_;
  struct KeptReplay {
    std::string id, path;
    uint64_t size = 0;
    fs::file_time_type mtime{};
    bool ok = false;        // the file reads (else "Bozuk")
    bool plays = false;     // this build's simulation (else "Uyumsuz sürüm")
    srep::FileHead head;
    int rounds = 0;         // from its round points, 0 = not known
  };
  std::vector<KeptReplay> klist;
  srep::Cache* srv_kept() const {
    if (!srv_available()) return nullptr;
    if (!srkept_)
      srkept_ = std::make_unique<srep::Cache>((fs::u8path(dirs.root) / "server_replays" / "kept").u8string(), uint64_t(1) << 60, 1 << 30);
    return srkept_.get();
  }
  // where the files of a match are: kept, else the cache (also for one that is not here yet)
  srep::Cache* srv_home(const std::string& id) const {
    srep::Cache* k = srv_kept();
    return k && srep::id_valid(id) && k->has(id) ? k : srv_cache();
  }
  void refresh_kept() {
    std::vector<KeptReplay> was;
    was.swap(klist);
    srep::Cache* k = srv_kept();
    if (!k) return;
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(dirs.root) / "server_replays" / "kept", ec), end; !ec && it != end; it.increment(ec)) {
      KeptReplay r;
      r.id = it->path().stem().u8string();
      if (it->path().extension().u8string() != ".b5r" || !srep::id_valid(r.id)) continue;
      std::error_code e2;
      r.size = uint64_t(it->file_size(e2));
      r.mtime = it->last_write_time(e2);
      r.path = k->path_of(r.id);
      for (KeptReplay& o : was)   // read once (the whole file is hashed)
        if (o.id == r.id && o.size == r.size && o.mtime == r.mtime && o.ok) r.ok = true, r.head = std::move(o.head), o.ok = false;
      std::string why;
      if (!r.ok) r.ok = read_server_file(r.path, &r.head, &why) && r.head.id == r.id;
      r.plays = r.ok && server_file_plays(r.head);
      srep::Points pts;
      if (points_beside(r.path, &pts, nullptr, nullptr) && points_whole(r.path, pts, r.head.ds_epoch)) r.rounds = int(pts.entries.size());   // [3.7 P-CILA4] not the first rounds' alone
      klist.push_back(std::move(r));
    }
  }
  bool srv_keep_now(const std::string& id) {
    srep::Cache *c = srv_cache(), *k = srv_kept();
    std::string why;
    bool good = c && k && srep::id_valid(id);
    const std::string was = good ? c->path_of(id) : std::string();
    if (good && !k->has(id)) {
      good = c->has(id);
      if (good) {
        std::error_code ec;
        fs::create_directories(fs::u8path(k->path_of(id)).parent_path(), ec);
        // its points and markers first: the replay's own file is what makes it a kept one
        for (const auto& [from, to] : {std::pair(c->points_path_of(id), k->points_path_of(id)), std::pair(c->talk_path_of(id), k->talk_path_of(id))})
          if (fs::exists(fs::u8path(from), ec)) fs::rename(fs::u8path(from), fs::u8path(to), ec);
        fs::rename(fs::u8path(c->path_of(id)), fs::u8path(k->path_of(id)), ec);
        good = !ec && k->has(id);
        if (!good) why = "disk";
        if (good) {   // [3.7 P-CILA4] (H-441 REV-2) the video card's «Tekrara dön» and the row in focus follow the file
          for (std::string* p : {&clip_resume_path, &vexp_path, &replay_focus})
            if (*p == was) *p = k->path_of(id);
          for (std::string& p : ana_queue)
            if (p == was) p = k->path_of(id);
        }
      } else {
        why = "not downloaded";
      }
    }
    toast(good ? str::srep_kept() : str::srep_not_kept(), good ? ToastKind::Good : ToastKind::Warn);
    event("srep_kept", "{\"id\":" + jstr(id.substr(0, 12)) + ",\"ok\":" + (good ? "true" : "false") + ",\"why\":" + jstr(why) + "}");
    rlist_dirty = true;
    return good;
  }
  // «Kaydet» on a server row: at once when the file is here, else it is downloaded first (its points and markers with it)
  void srv_keep(const std::string& id) {
    if (!srv_available() || session_active || sr.dl_active) return;
    analysis_auto_yield("keep");   // [3.7 P-OZET]
    if (ana.state == AnalysisReport::State::Running) {   // the job reads the file where it is, and writes its points beside it
      toast(str::analysis_busy());
      return;
    }
    if (vexp.state == VideoExportReport::State::Running) {   // [3.7 P-CILA4] so does a video's
      toast(str::video_busy());
      return;
    }
    if (srep::Cache* k = srv_kept(); k && k->has(id)) return;
    srv_open(id, true);
  }
  // a kept server replay goes (the row's Sil): its three files; the «Analiz» result is dropped by the caller
  bool srv_kept_remove(const std::string& path) {
    srep::Cache* k = srv_kept();
    const std::string id = fs::u8path(path).stem().u8string();
    if (!k || !srep::id_valid(id) || k->path_of(id) != path || !k->has(id)) return false;
    k->remove(id);
    return !k->has(id);
  }
  void srv_event(const char* what, const std::string& body = "{}") { event(what, body); }
  void srv_list_start() {
    if (!srv_available() || !svc.lobby_client) return;
    ++sr.gen;
    sr.st = UiSrvState::Loading;
    sr.problem.clear();
    sr.items.clear();
    sr.hidden = 0;
    sr.more = false;
    sr.pages = 0;
    srv_list_page(0);
    srv_event("srep_list_start");
  }
  void srv_list_page(uint32_t page) {
    LobbyClient* client = svc.lobby_client;
    const std::string server = inet_addr();
    const uint32_t gen = sr.gen;
    ClientRequest req;
    req.kind = ClientRequest::Kind::ListReplays;
    req.replay_page = page;
    jobs.run("srep_list", [this, client, server, req, gen, page]() {
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, gen, page]() { srv_list_answer(r, gen, page); });
    });
  }
  void srv_list_fail(UiSrvState st, const char* why) {
    sr.st = st;
    sr.problem = why;
    srv_event("srep_list_failed", std::string("{\"problem\":\"") + why + "\"}");
  }
  void srv_list_answer(const LobbyResult& r, uint32_t gen, uint32_t page) {
    if (gen != sr.gen) return;   // an older request
    if (!r.ok) {
      srv_list_fail(UiSrvState::Failed, "net");
      return;
    }
    if (r.response.kind == ServerResponse::Kind::Error) {   // REPLAY_OFF, or an older server: it does not know the request
      const srep::Err e = srep::error_class("{\"Error\":{\"message\":\"\",\"code\":" + jstr(r.response.code.value_or("")) + "}}");
      if (e == srep::Err::Off) srv_list_fail(UiSrvState::Unavailable, "off");
      else if (e == srep::Err::Busy) srv_list_fail(UiSrvState::Failed, "busy");
      else if (!r.response.code) srv_list_fail(UiSrvState::Unavailable, "old");
      else srv_list_fail(UiSrvState::Failed, "bad");
      return;
    }
    srep::List l;
    std::string why;
    if (r.response.kind != ServerResponse::Kind::ReplayList || srep::parse_list(r.response.raw, page, &l, &why) != srep::Err::None) {
      log("[srep] a list answer was refused: " + why);
      srv_list_fail(UiSrvState::Failed, "bad");
      return;
    }
    const std::string mine = own_watch8(), mine_sim = own_sim8();
    for (srep::Item& it : l.items) {   // only the matches this build can play ([REPLAY-SIMID] the same simulation)
      if (srep::playable(it.watch, it.sim, mine, mine_sim) || !older_sim_watch(it.sim).empty()) sr.items.push_back(std::move(it));   // [3.7 P-ANALIZ] or 3.6's
      else ++sr.hidden;   // [3.7 P-CILA2 H-428] counted, so the tab does not say "nothing on the server"
    }
    ++sr.pages;
    sr.more = l.more;
    if (l.more && int(sr.pages) < srep::kPagesMax && !l.items.empty()) {
      srv_list_page(page + 1);
      return;
    }
    sr.st = UiSrvState::Ready;
    sr.listed_at = now();
    srv_event("srep_list", "{\"items\":" + std::to_string(sr.items.size()) + ",\"hidden\":" + std::to_string(sr.hidden) + ",\"pages\":" + std::to_string(sr.pages) + ",\"more\":" +
                               (sr.more ? "true" : "false") + "}");
  }
  const srep::Item* srv_find(const std::string& id) const {
    for (const srep::Item& it : sr.items)
      if (it.id == id) return &it;
    return nullptr;
  }
  // the tab shown (or the board entered on it): a list when there is none or it is old; a failure is shown until "Yenile"
  void srv_tab(bool on) {
    sr.tab = on && srv_available();
    if (!sr.tab || !srv_cache()) return;
    const bool stale = now() - sr.listed_at > 30.0;
    if (sr.st == UiSrvState::Idle || (sr.st == UiSrvState::Ready && stale) || sr.st == UiSrvState::Failed) {
      if (sr.st != UiSrvState::Loading && !sr.dl_active) srv_list_start();
    }
  }
  void srv_refresh() {
    if (!srv_available() || sr.st == UiSrvState::Loading) return;
    srv_list_start();
  }
  // the files of sr.dl_item are all here: play it, or ([3.7 P-ANLAR] «Kaydet») keep it
  void srv_here(const srep::Item& it) {
    if (sr.dl_keep) srv_keep_now(it.id);
    else if (sr.dl_play) srv_play_cached(it);
  }
  void srv_play_cached(const srep::Item& it) {
    srep::Cache* c = srv_home(it.id);
    if (!c || !c->has(it.id)) return;
    c->touch(it.id);
    std::vector<std::pair<int, std::string>> pl;
    for (const srep::Player& p : it.players) pl.emplace_back(p.aid, p.name);
    spect_file_open(c->path_of(it.id), pl, replay::when_text(it.created_unix, lang()));
  }
  void srv_dl_fail(const char* code, bool drop_partial) {
    srep::Cache* c = srv_home(sr.dl_id);
    if (drop_partial && c) c->drop_partial(sr.dl_id);
    sr.dl_active = false;
    sr.dl_waiting = false;
    sr.dl_inflight = false;
    sr.dl_error = code;
    ++sr.dl_gen;
    srv_event("srep_failed", std::string("{\"code\":\"") + code + "\"}");
  }
  // "Oynat" on a row: the file is on the disk -> play; else download (from where a stopped one stopped) and play
  void srv_open(const std::string& id, bool keep = false) {
    if (!srv_available() || session_active || (in_lobby() && !keep) || sr.dl_active) return;
    const srep::Item* it = srv_find(id);
    srep::Cache* c = srv_home(id);
    if (!it || !c) return;
    sr.dl_keep = keep;   // [3.7 P-ANLAR]
    sr.dl_error.clear();
    sr.dl_pts = false;
    sr.dl_pts_want = srv_points_wanted(*it, c);
    sr.dl_tlk = false;   // [G-ONE-CIKAN-2]
    sr.dl_tlk_want = srv_talk_wanted(*it, c);
    if (c->has(id)) {
      if (sr.dl_pts_want || sr.dl_tlk_want) {   // [G-SUNUCU-NOKTA] the file is here, its points (or markers) are not: fetch them, then play
        sr.dl_item = *it;
        sr.dl_id = id;
        sr.dl_got = sr.dl_total = it->bytes;
        sr.dl_active = true;
        ++sr.dl_gen;
        if (sr.dl_pts_want) srv_points_start();
        else srv_talk_start();
        return;
      }
      srv_here(*it);
      return;
    }
    sr.dl_item = *it;
    sr.dl_id = id;
    sr.dl_total = it->bytes;
    sr.dl_sha.clear();
    const uint64_t have = c->partial_size(id);
    sr.dl_got = have < it->bytes ? have : 0;   // resume where the partial file ends
    if (sr.dl_got == 0) c->drop_partial(id);
    sr.dl_active = true;
    sr.dl_waiting = false;
    sr.dl_tries = 0;
    sr.dl_restarts = 0;
    sr.dl_next_at = 0;
    sr.dl_inflight = false;
    ++sr.dl_gen;
    srv_event("srep_download", "{\"id\":" + jstr(id.substr(0, 12)) + ",\"resume_from\":" + std::to_string(sr.dl_got) + ",\"bytes\":" +
                                   std::to_string(it->bytes) + "}");
    srv_get_next();
  }
  void srv_get_next() {
    if (!sr.dl_active || sr.dl_inflight || !svc.lobby_client) return;
    if (now() < sr.dl_next_at) return;   // a wait (BUSY, a lost connection): srv_tick asks again
    sr.dl_inflight = true;
    sr.dl_waiting = false;
    LobbyClient* client = svc.lobby_client;
    const std::string server = inet_addr();
    ClientRequest req;
    req.kind = ClientRequest::Kind::GetReplay;
    req.replay_id = sr.dl_id;
    req.replay_offset = sr.dl_got;
    req.replay_points = sr.dl_pts;   // [G-SUNUCU-NOKTA]
    req.replay_talk = sr.dl_tlk;     // [G-ONE-CIKAN-2]
    const uint32_t gen = sr.dl_gen;
    const std::string id = sr.dl_id;
    const uint64_t off = sr.dl_got;
    jobs.run("srep_get", [this, client, server, req, gen, id, off]() {
      const LobbyResult r = client->request(server, lobby_port, req, 0);
      post_result([this, r, gen, id, off]() { srv_get_answer(r, gen, id, off); });
    });
  }
  void srv_retry_later(double secs, bool busy) {
    sr.dl_inflight = false;
    sr.dl_waiting = busy;
    sr.dl_next_at = now() + secs;
  }
  void srv_get_answer(const LobbyResult& r, uint32_t gen, const std::string& id, uint64_t off) {
    if (gen != sr.dl_gen || !sr.dl_active || id != sr.dl_id || off != sr.dl_got) return;   // cancelled, or an old answer
    sr.dl_inflight = false;
    srep::Cache* c = srv_home(sr.dl_id);
    if (!c) {
      srv_dl_fail("disk", false);
      return;
    }
    if (sr.dl_pts && (!r.ok || r.response.kind == ServerResponse::Kind::Error) && sr.dl_tries >= 3) {
      srv_points_end(false, "net");   // [G-SUNUCU-NOKTA] the replay plays without its points
      return;
    }
    if (sr.dl_pts && r.ok && r.response.kind == ServerResponse::Kind::Error &&
        srep::error_class("{\"Error\":{\"message\":\"\",\"code\":" + jstr(r.response.code.value_or("")) + "}}") != srep::Err::Busy) {
      srv_points_end(false, "refused");
      return;
    }
    if (sr.dl_tlk && (!r.ok || r.response.kind == ServerResponse::Kind::Error) &&
        (sr.dl_tries >= 3 || (r.ok && srep::error_class("{\"Error\":{\"message\":\"\",\"code\":" + jstr(r.response.code.value_or("")) +
                                                         "}}") != srep::Err::Busy))) {
      srv_talk_end(false, r.ok ? "refused" : "net");   // [G-ONE-CIKAN-2] the replay plays without its markers
      return;
    }
    if (!r.ok) {   // the connection: three more tries, 1 s, 2 s, 4 s
      if (++sr.dl_tries > 3) srv_dl_fail("net", false);   // the partial file stays: "Tekrar dene" resumes it
      else srv_retry_later(double(1 << (sr.dl_tries - 1)), false);
      return;
    }
    if (r.response.kind == ServerResponse::Kind::Error) {
      switch (srep::error_class("{\"Error\":{\"message\":\"\",\"code\":" + jstr(r.response.code.value_or("")) + "}}")) {
        case srep::Err::Busy:   // at least 1 s, then the same offset again (up to about a minute in all)
          if (++sr.dl_tries > 14) srv_dl_fail("busy", false);
          else srv_retry_later(1.0 + std::min(4.0, 0.4 * sr.dl_tries), true);
          return;
        case srep::Err::NotFound: {
          const std::string gone = sr.dl_id;
          sr.items.erase(std::remove_if(sr.items.begin(), sr.items.end(), [&](const srep::Item& x) { return x.id == gone; }), sr.items.end());
          srv_dl_fail("notfound", true);
          return;
        }
        case srep::Err::Off: srv_dl_fail("off", true); return;
        default: srv_dl_fail("bad", true); return;
      }
    }
    srep::Part part;
    std::string why;
    if (r.response.kind != ServerResponse::Kind::ReplayPart ||
        srep::parse_part(r.response.raw, id, off, &part, &why,
                         sr.dl_pts ? c->points_cap() : (sr.dl_tlk ? srep::kTalkMax : srep::kFileMax + 65536)) != srep::Err::None) {
      log("[srep] a part answer was refused: " + why);
      if (sr.dl_pts) srv_points_end(false, "bad");   // [G-SUNUCU-NOKTA]
      else if (sr.dl_tlk) srv_talk_end(false, "bad");   // [G-ONE-CIKAN-2]
      else srv_dl_fail("bad", true);
      return;
    }
    if (sr.dl_pts) {   // [G-SUNUCU-NOKTA] the round points
      srv_points_part(part, off);
      return;
    }
    if (sr.dl_tlk) {   // [G-ONE-CIKAN-2] the talk markers
      srv_talk_part(part, off);
      return;
    }
    if (sr.dl_sha.empty()) {   // the first part of this try: what the file must be
      sr.dl_sha = part.sha256;
      sr.dl_total = part.total;
    } else if (part.sha256 != sr.dl_sha || part.total != sr.dl_total) {   // the file was replaced meanwhile: once from the start
      c->drop_partial(id);
      sr.dl_got = 0;
      sr.dl_sha.clear();
      if (++sr.dl_restarts > 1) srv_dl_fail("bad", true);
      else srv_retry_later(0.0, false);
      return;
    }
    if (part.total != sr.dl_item.bytes && off == 0) {   // the list said another size: still the same file only when the trailer agrees below
      sr.dl_item.bytes = part.total;
    }
    if (!c->append(id, off, part.data, &why)) {
      log("[srep] cache write refused: " + why);
      srv_dl_fail(why == "offset" ? "bad" : "disk", true);
      return;
    }
    sr.dl_got = off + part.data.size();
    sr.dl_tries = 0;
    if (sr.dl_got < sr.dl_total) {
      sr.dl_next_at = 0;
      srv_get_next();
      return;
    }
    srep::FileHead head;
    if (!c->finish(id, sr.dl_sha, &head, &why)) {
      log("[srep] the downloaded file was refused: " + why);
      if (++sr.dl_restarts > 1) {
        srv_dl_fail("bad", true);
      } else {   // a resumed partial file that does not match (the file changed): once from the start
        sr.dl_got = 0;
        sr.dl_sha.clear();
        sr.dl_next_at = 0;
        srv_get_next();
      }
      return;
    }
    srv_event("srep_done", "{\"id\":" + jstr(id.substr(0, 12)) + ",\"bytes\":" + std::to_string(sr.dl_total) + ",\"sets\":" +
                               std::to_string(head.sets) + "}");
    if (sr.dl_pts_want) {   // [G-SUNUCU-NOKTA] then its round points
      srv_points_start();
      return;
    }
    if (sr.dl_tlk_want) {   // [G-ONE-CIKAN-2] then its talk markers
      srv_talk_start();
      return;
    }
    sr.dl_active = false;
    const srep::Item it = sr.dl_item;
    srv_here(it);
  }
  // ---- [G-SUNUCU-NOKTA] the round points after the file ----
  // the points to fetch for an item: the server kept them, this build can use them, the cache holds them, not here yet
  uint64_t srv_points_wanted(const srep::Item& it, srep::Cache* c) const {
    if (!c || it.points == 0 || !durum_on() || it.points > c->points_cap() || c->has_points(it.id)) return 0;
    return it.points;
  }
  void srv_points_start() {
    srep::Cache* c = srv_home(sr.dl_id);
    sr.dl_pts = true;
    sr.dl_total = sr.dl_pts_want;
    const uint64_t have = c ? c->points_partial_size(sr.dl_id) : 0;
    sr.dl_got = have < sr.dl_total ? have : 0;
    if (sr.dl_got == 0 && c) c->drop_points(sr.dl_id);
    sr.dl_sha.clear();
    sr.dl_tries = 0;
    sr.dl_restarts = 0;
    sr.dl_next_at = 0;
    sr.dl_inflight = false;
    ++sr.dl_gen;
    srv_event("srep_points_download", "{\"resume_from\":" + std::to_string(sr.dl_got) + ",\"bytes\":" + std::to_string(sr.dl_total) + "}");
    srv_get_next();
  }
  void srv_points_end(bool ok, const char* why) {
    srep::Cache* c = srv_home(sr.dl_id);
    if (!ok && c) c->drop_points(sr.dl_id);
    srv_event("srep_points_done", std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"why\":" + jstr(why) + ",\"bytes\":" +
                                      std::to_string(sr.dl_got) + "}");
    sr.dl_pts = false;
    sr.dl_pts_want = 0;
    if (sr.dl_tlk_want) {   // [G-ONE-CIKAN-2] then its talk markers
      srv_talk_start();
      return;
    }
    sr.dl_active = false;
    sr.dl_inflight = false;
    sr.dl_waiting = false;
    ++sr.dl_gen;
    const srep::Item it = sr.dl_item;
    srv_here(it);
  }
  // ---- [G-ONE-CIKAN-2] the talk markers after the file (and its points) ----
  uint64_t srv_talk_wanted(const srep::Item& it, srep::Cache* c) const {
    if (!c || it.talk == 0 || it.talk > srep::kTalkMax || c->has_talk(it.id)) return 0;
    return it.talk;
  }
  void srv_talk_start() {
    sr.dl_tlk = true;
    sr.dl_total = sr.dl_tlk_want;
    sr.dl_got = 0;
    sr.dl_tlk_buf.clear();
    sr.dl_sha.clear();
    sr.dl_tries = 0;
    sr.dl_restarts = 0;
    sr.dl_next_at = 0;
    sr.dl_inflight = false;
    ++sr.dl_gen;
    srv_event("srep_talk_download", "{\"bytes\":" + std::to_string(sr.dl_total) + "}");
    srv_get_next();
  }
  void srv_talk_end(bool ok, const char* why) {
    srv_event("srep_talk_done", std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"why\":" + jstr(why) + ",\"bytes\":" +
                                    std::to_string(sr.dl_got) + "}");
    sr.dl_tlk = false;
    sr.dl_tlk_want = 0;
    sr.dl_tlk_buf.clear();
    sr.dl_tlk_buf.shrink_to_fit();
    sr.dl_active = false;
    sr.dl_inflight = false;
    sr.dl_waiting = false;
    ++sr.dl_gen;
    const srep::Item it = sr.dl_item;
    srv_here(it);
  }
  void srv_talk_part(const srep::Part& part, uint64_t off) {
    srep::Cache* c = srv_home(sr.dl_id);
    if (sr.dl_sha.empty()) {
      sr.dl_sha = part.sha256;
      sr.dl_total = part.total;
    } else if (part.sha256 != sr.dl_sha || part.total != sr.dl_total) {
      srv_talk_end(false, "changed");
      return;
    }
    if (part.total > srep::kTalkMax || off != sr.dl_tlk_buf.size()) {
      srv_talk_end(false, "bad");
      return;
    }
    sr.dl_tlk_buf.insert(sr.dl_tlk_buf.end(), part.data.begin(), part.data.end());
    sr.dl_got = sr.dl_tlk_buf.size();
    sr.dl_tries = 0;
    if (sr.dl_got < sr.dl_total) {
      sr.dl_next_at = 0;
      srv_get_next();
      return;
    }
    std::string why;
    srep::Talk t;
    if (!c || sr.dl_got != sr.dl_total || !c->store_talk(sr.dl_id, sr.dl_sha, sr.dl_tlk_buf, &t, &why)) {
      log("[srep] the downloaded talk markers were refused: " + why);
      srv_talk_end(false, "bad");
      return;
    }
    srv_talk_end(true, "ok");
  }
  void srv_points_part(const srep::Part& part, uint64_t off) {
    srep::Cache* c = srv_home(sr.dl_id);
    std::string why;
    if (sr.dl_sha.empty()) {
      sr.dl_sha = part.sha256;
      sr.dl_total = part.total;
    } else if (part.sha256 != sr.dl_sha || part.total != sr.dl_total) {
      srv_points_end(false, "changed");
      return;
    }
    if (!c || part.total > c->points_cap() || !c->append_points(sr.dl_id, off, part.data, &why)) {
      log("[srep] the points write was refused: " + why);
      srv_points_end(false, "disk");
      return;
    }
    sr.dl_got = off + part.data.size();
    sr.dl_tries = 0;
    if (sr.dl_got < sr.dl_total) {
      sr.dl_next_at = 0;
      srv_get_next();
      return;
    }
    srep::Points pts;
    if (!c->finish_points(sr.dl_id, sr.dl_sha, &pts, &why)) {
      log("[srep] the downloaded points were refused: " + why);
      srv_points_end(false, "bad");
      return;
    }
    srv_points_end(true, "ok");
  }
  void srv_cancel() {
    if (!sr.dl_active) return;
    sr.dl_active = false;
    sr.dl_waiting = false;
    sr.dl_inflight = false;
    sr.dl_pts = false;   // [G-SUNUCU-NOKTA] the partial points stay too
    sr.dl_tlk = false;   // [G-ONE-CIKAN-2]
    sr.dl_tlk_buf.clear();
    ++sr.dl_gen;   // the answer in flight is dropped; the partial file stays for a resume
    srv_event("srep_cancelled", "{\"got\":" + std::to_string(sr.dl_got) + "}");
  }
  void srv_close_card() { sr.dl_error.clear(); }
  void srv_tick() {
    if (sr.dl_active && !sr.dl_inflight && sr.dl_next_at > 0 && now() >= sr.dl_next_at) srv_get_next();
  }
  void srv_fill(UiSrvReplays& u) const {
    u.available = srv_available();
    if (!u.available) return;
    u.tab = sr.tab;
    u.state = sr.st;
    u.problem = sr.problem;
    u.more = sr.more;
    u.hidden = sr.hidden;   // [3.7 P-CILA2 H-428]
    for (const srep::Item& it : sr.items) {
      UiSrvEntry e;
      e.id = it.id;
      e.created_unix = it.created_unix;
      e.when = replay::when_text(it.created_unix, lang());
      for (const srep::Player& p : it.players) e.players.push_back(UiReplaySeat{p.aid, p.name});
      e.duration_ms = uint32_t(std::min<uint64_t>(it.duration_ms, 0xFFFFFFFFu));
      e.size_bytes = it.bytes;
      srep::Cache* c = srv_home(it.id);
      e.cached = c && c->has(it.id);
      e.kept = e.cached && c == srv_kept();   // [3.7 P-ANLAR]
      e.src = it.src;   // [3.7 P-YEREL] a match a player sent in
      e.by = it.by;
      if (e.cached) e.analysed = analysed_cached(c->path_of(it.id), it.bytes);   // [3.7 P-ANALIZ]
      e.ozet_auto = e.cached && !e.analysed && analysis_auto_of(c->path_of(it.id));   // [3.7 Q-TELEFON3]
      if (e.analysed) {   // [3.7 P-OZET]
        const OzetFacts f = ozet_cached(c->path_of(it.id), it.bytes, true);
        e.ozet = f.moments, e.ozet_stars = f.stars, e.ozet_ms = f.ms;
      }
      u.entries.push_back(std::move(e));
    }
    u.dl_active = sr.dl_active;
    u.dl_waiting = sr.dl_waiting;
    u.dl_keep = sr.dl_keep;
    u.dl_got = sr.dl_got;
    u.dl_total = sr.dl_total;
    if (sr.dl_active && sr.dl_pts_want) {   // [G-SUNUCU-NOKTA] one bar for the file and its points
      u.dl_total = sr.dl_item.bytes + sr.dl_pts_want;
      u.dl_got = sr.dl_pts ? sr.dl_item.bytes + std::min(sr.dl_got, sr.dl_pts_want) : sr.dl_got;
    } else if (sr.dl_active && sr.dl_tlk) {   // [G-ONE-CIKAN-2] the markers are small: the bar stays full meanwhile
      u.dl_total = u.dl_got = sr.dl_item.bytes;
    }
    u.dl_error = sr.dl_error;
    if (sr.dl_active || !sr.dl_error.empty()) {
      std::string t = replay::when_text(sr.dl_item.created_unix, lang());
      std::string names;
      for (const srep::Player& p : sr.dl_item.players) names += (names.empty() ? "" : ", ") + p.name;
      if (!names.empty()) t += "  \xC2\xB7  " + names;
      u.dl_title = t;
    }
  }

  // ---------------------------------------------------------------- [SEY-9] "İzle": the cards and the viewer's panels (docs/v35/SEY-9.md)
  // The room list's "İzle" (UiActionKind::SpectateRoom) starts a watch through the SEY-8 machinery above (`spect_room_verb`): on
  // Apple Silicon a running match first asks (the question card with the estimated catch-up time: "Şimdi izle" /
  // "Sonraki oyunu izle"); every other build, and a room whose match has not started, waits for the next match. The cards ride on
  // the Sorun card (`UiProblem::notice`: blue, eye): waiting, connecting, catching up (the REJOIN-1 progress card's twin),
  // the match over, the refusals. While the view runs the match overlay is the room's (MatchKind::Room, roster by seat from the
  // lobby's view) with `UiMatch::spect`; the Tab menu keeps its menu rows and offers "İzlemeyi bırak". All texts are proposals.
  struct SpectUi {
    bool ask = false;                 // the question card is up (a running match on a build that can join it)
    std::string ask_room, ask_server, ask_name;
    int ask_age = -1;                 // the match's age in seconds (the estimate), -1 = unknown
    bool card = false;                // the notice card on screen is ours
    bool from_ui = false;             // the watch was started by the room list's "İzle" (the automation verb leaves the screen alone)
    bool live = false;                // the view reached the live edge (the card is gone)
    bool catching = false;
    uint32_t epoch = 0;               // the view `live` belongs to
    double last_card_s = 0;
    std::string room_name;            // the watched room (list row, then the lobby's view)
    std::string auto_room;            // automation: `watch_ui ROOM` waits for the room to be listed, then presses its "İzle"
    std::vector<std::pair<int, std::string>> players;   // (aid, name) of the room's players from the lobby's view
    int spectators = 0;               // the room's spectators (the lobby's view)
    // [3.6 D-KUCUK H-341] a returned station's view of the match's bets (the server's `Spectating.bets`, `--bets on` servers of 3.6 only):
    // who sits where (view.players order: bomber, lobby slot, name) and the picks; rj_bets = the server sent it
    struct RjSeat { int aid = -1, slot = -1; std::string name; };
    bool rj_bets = false;
    std::vector<RjSeat> rj_seats;
    std::vector<BetWire> rj_list;
  } su;
  // [3.6 D-KUCUK H-341] the returned station's SetBet: the newest pick waits while one is on its way (a quick change of mind is never
  // dropped), the answer is the registration's Spectating (the picks as the server holds them)
  std::mutex rj_bet_mu;
  std::optional<ClientRequest> rj_bet_req;
  bool rj_bet_loop = false;
  int rj_bet_seq = 0;
  void rj_bet_send(ClientRequest req) {
    LobbyClient* client = svc.lobby_client;
    if (!client) return;
    const std::string server = sp.server;
    {
      std::lock_guard<std::mutex> lock(rj_bet_mu);
      rj_bet_req = std::move(req);
      if (rj_bet_loop) return;   // the running loop sends it next
      rj_bet_loop = true;
    }
    jobs.run("rj_bet#" + std::to_string(++rj_bet_seq), [this, client, server]() {
      for (;;) {
        ClientRequest r;
        {
          std::lock_guard<std::mutex> lock(rj_bet_mu);
          if (!rj_bet_req) {
            rj_bet_loop = false;
            return;
          }
          r = std::move(*rj_bet_req);
          rj_bet_req.reset();
        }
        const LobbyResult res = client->request(server, lobby_port, r, 0);
        // a refused pick (locked, lost, no match) is no reason to end the view: only the Spectating answer is taken
        post_result([this, res]() {
          if (res.ok && res.response.kind == ServerResponse::Kind::Spectating) spect_answer(res, false);
          else if (res.ok && res.response.kind == ServerResponse::Kind::Error) event("bahis_refused", "{\"code\":" + jstr(res.response.code.value_or("")) + "}");
        });
      }
    });
  }
  std::optional<RoomSummary> find_summary(const std::string& room_id) const {
    if (inet) {
      for (const auto& r : inet->state().rooms)
        if (r.room_id == room_id) return r;
    }
    for (const auto& c : cl.rooms)   // [3.7 P-LANCAST] a cast room is watched as a server room is (SpectateRoom on the internet server)
      if (c.room_id == room_id) return cast_summary(c);
    return std::nullopt;
  }
  // ── [3.7 P-LANCAST] the internet list's cast rooms (ListCasts, every 3 s while İnternetten Oyna shows a server with cast rooms) ──
  struct CastList {
    std::string addr;
    std::vector<cast::Summary> rooms;
    double next = 0;
  } cl;
  static RoomSummary cast_summary(const cast::Summary& c) {
    RoomSummary r;
    r.room_id = c.room_id;
    r.room_name = c.room_name;
    r.host_name = c.host_name;
    r.player_count = int(c.players.size());
    r.max_players = 8;
    r.in_game = c.in_game;
    r.net_proto = kNetProto;
    r.features = std::vector<std::string>{"spectate"};
    r.watch = c.watch;
    r.spectators = c.spectators;
    r.spectators_max = c.spectators_max;
    if (c.match_age_s) r.match_age_s = int(std::min<uint32_t>(*c.match_age_s, 1u << 30));
    return r;
  }
  void cast_list_tick() {
    if (!inet || !svc.lobby_client) return;
    const InternetPoller::State st = inet->state();
    const bool want = state == AppState::Internet && st.reachable == std::optional<bool>(true) && st.cast_rooms && *st.cast_rooms > 0;
    if (!want) {
      if (!st.cast_rooms || *st.cast_rooms == 0 || st.addr != cl.addr) cl.rooms.clear();
      return;
    }
    const double t = now();
    if (t < cl.next || jobs.busy("cast_list")) return;
    cl.next = t + 3.0;
    LobbyClient* client = svc.lobby_client;
    const std::string addr = st.addr;
    ClientRequest r;
    r.kind = ClientRequest::Kind::Cast;
    r.log_line = cast::list_casts_line();
    jobs.run("cast_list", [this, client, addr, r]() {
      const LobbyResult res = client->request(addr, kDefaultLobbyPort, r, 0);
      post_result([this, res, addr]() {
        std::vector<cast::Summary> v;
        if (res.ok && res.response.kind == ServerResponse::Kind::CastList && cast::parse_list(res.response.raw, &v)) {
          cl.addr = addr;
          cl.rooms = std::move(v);
        } else if (res.ok) {
          cl.rooms.clear();   // a refusal (CAST_OFF): nothing to list
        }
      });
    });
  }
  // the estimate before joining (SEY-8: the unmeasured speed 300 DS frames per second, the 1,620 frames of the walk to the room's
  // DataSharing open; one set per frame): (walk + age * 59.83) / (300 - 59.83) seconds
  static int spect_eta_estimate_s(int match_age_s) {
    constexpr double kRate = 59.8261, kFast = 300.0, kWalk = 1620.0;
    return int((kWalk + double(std::max(0, match_age_s)) * kRate) / (kFast - kRate) + 0.5);
  }
  static UiText eta_phrase(int secs) {   // "yaklaşık 40 sn" / "about 40 s", over a minute and a half in minutes
    if (secs < 90) {
      const int v = std::max(5, (secs + 2) / 5 * 5);
      return UiText("yaklaşık " + std::to_string(v) + " sn", "about " + std::to_string(v) + " s");
    }
    const int mins = (secs + 30) / 60;
    return UiText("yaklaşık " + std::to_string(mins) + " dk", "about " + std::to_string(mins) + " min");
  }
  // [3.7 N-HOSTDONUS] H-430: the room's host returning to its own seat never gets a state (only the host sends one): its view plays
  // from set 0 (spect_session.cpp install), so the cards show the catch-up, whatever the relay says about a transfer
  bool seed_own_host() const { return sp.rejoin && sp.rejoin_aid == 0; }
  // [DURUM-YOLLAR] while the round-start state transfer of a returning / taking station runs (its seed agent in a transfer
  // phase): the card's line is the transfer's (T9-T12, T14, approved texts), not the replay-from-the-start one
  std::optional<UiText> seed_card_line() const {
    if (!sp.seed || !sp.link || seed_own_host()) return std::nullopt;
    const session::SeedStatus s = sp.link->seed_status();
    if (s.role != 2) return std::nullopt;
    const std::string& p = s.phase;
    const bool watch = !sp.rejoin && !sp.take;   // a spectator: no answer to wait for, no seat to be ready for
    const int pct = s.bytes_total ? int(std::min<uint64_t>(100, s.bytes_done * 100 / s.bytes_total)) : 0;
    if (p == "asked" && !watch) return UiText("Odanın kurucusunun cevabı bekleniyor…", "Waiting for the room host's answer…");
    // [3.7 T-CILA6] ruling 356: a watcher waits for the next round's state (not the replay from the start the card's line describes)
    if (p == "asked" && watch) return UiText("Sonraki tur başlayınca izlemeye başlarsın.", "You start watching when the next round begins.");
    if (p == "granted" && s.misses > 0) return UiText("Yetişemedin: sonraki turda yeniden deneniyor.", "Too late: trying again next round.");
    // [3.7 T-CILA6] a watcher whose state has arrived waits for the round boundary (the load): it says so, not "%100" for a minute
    if (watch && (p == "granted" || p == "receiving") && s.bytes_total && pct >= 100)
      return UiText("Sonraki tur başlayınca izlemeye başlarsın.", "You start watching when the next round begins.");
    // [3.7 Q-ARKAPLAN DA-2] and so does a returning player / a newcomer: the state is here, the load waits for the round's end
    if ((p == "granted" || p == "receiving") && s.bytes_total && pct >= 100)
      return UiText("Hazır: sonraki turda oyundasın.", "Ready: you play from the next round.");
    if (p == "granted" || p == "receiving")
      return UiText("Oyun durumu alınıyor: %" + std::to_string(pct), "Receiving the game state: " + std::to_string(pct) + "%");
    if (p == "loading") return UiText("Oyun durumu yükleniyor…", "Loading the game state…");
    if (p == "ready" && !watch) return UiText("Hazır: sonraki turda oyundasın.", "Ready: you play from the next round.");
    return std::nullopt;
  }
  UiProblem spect_notice(const UiText& title, const UiText& action) const {
    UiProblem p = make_problem(ProblemCode::Other, os(), "");
    p.notice = true;
    p.title = title;
    p.action = action;
    p.detail.clear();
    return p;
  }
  void spect_ask_card() {
    UiProblem p = spect_notice(UiText("Oyun sürüyor.", "A game is running."), UiText());
    if (su.ask_age >= 0) {
      const UiText e = eta_phrase(spect_eta_estimate_s(su.ask_age));
      p.action = UiText("Şimdi izlersen oyuna yetişmen " + e.tr + " sürer; ya da sonraki oyunu izleyebilirsin.",
                        "If you watch now, catching up with the game takes " + e.en + "; or you can watch the next game.");
    } else {
      p.action = UiText("Şimdi izlersen önce oyunun şu ana kadarki kısmı hızla oynatılır; ya da sonraki oyunu izleyebilirsin.",
                        "If you watch now, the game so far is replayed fast first; or you can watch the next game.");
    }
    p.main_label = UiText("Şimdi izle", "Watch now");
    p.main_emit = 1;
    p.recheck_label = UiText("Sonraki oyunu izle", "Watch the next game");
    p.recheck_emit = 3;
    problem = p;
    su.card = true;
  }
  // "İzle" on a room row
  void spect_ui_open(const std::string& room_id, const std::string& server) {
    if (!spect_available() || !svc.lobby_client) return;
    if (session_active || in_lobby()) return;   // not while this device plays
    // [3.7 IZLE-YETIM H-140] a second press on the room already watched / being registered opened another registration on the server
    // (5 in 14 s, four of them left to time out): ignored. A press on ANOTHER room closes the current watch first (as 3.6 replaced it)
    if ((sp.on || su.ask) && (sp.on ? sp.room_id : su.ask_room) == room_id) {
      event("spectate_refused", "{\"why\":\"busy\"}");
      return;
    }
    if (sp.on) spect_stop(true);
    su.ask = false;
    const auto rs = find_summary(room_id);
    if (!rs || !rs->supports_spectate() || (rs->spectators && rs->spectators_max && *rs->spectators >= *rs->spectators_max)) {
      event("spectate_refused", "{\"why\":\"not watchable\"}");
      return;
    }
    if (rs->is_private() && !spect_code) {   // [3.5 SEC-8] a private room is watched with its code too: the card first
      join_code_open(server, room_id, 0, 0, 1);
      return;
    }
    clear_problem();
    su.card = false;
    if (rs->in_game && spect_seed_room(room_id)) {   // [3.7 T-CILA6] ruling 356: from the next round, every platform, no question
      event("spectate_round", "{\"room\":" + jstr(room_id) + "}");
      spect_room_verb(room_id + " now");
      su.from_ui = true;
      return;
    }
    if (rs->in_game && mid_match_join_offered()) {
      su.ask = true;
      su.ask_room = room_id;
      su.ask_server = server;
      su.ask_name = rs->room_name;
      su.ask_age = rs->match_age_s ? *rs->match_age_s : -1;
      event("spectate_ask", "{\"room\":" + jstr(room_id) + ",\"age_s\":" + std::to_string(su.ask_age) + ",\"eta_s\":" +
                                std::to_string(su.ask_age >= 0 ? spect_eta_estimate_s(su.ask_age) : -1) + "}");
      spect_ask_card();
      return;
    }
    spect_room_verb(room_id + " next");
    su.from_ui = true;
  }
  void spect_ui_choose(bool now_mode) {   // the question card's two buttons
    if (!su.ask) return;
    const std::string room = su.ask_room;
    su.ask = false;
    clear_problem();
    su.card = false;
    spect_room_verb(room + (now_mode ? " now" : " next"));
    su.from_ui = true;
  }
  // "Vazgeç" / "İzlemeyi bırak": the watch ends; the room list again
  // [B5-FMT2] the device player's controls on a stored server replay (the bar, and the verbs replay_pause / replay_speed / replay_next)
  bool spect_file_view() const { return sp.on && sp.file && sp.link && (sp.session || sp.file_ended); }
  // [3.7 M-DONUS RJ-MENU-PAUSE] a session on the room's set stream (a watcher, a returning player, a newcomer on a computer seat): the
  // Tab menu never pauses it (a watcher's stream goes on; a returner's catch-up and its seat go on, its keys released by the menu)
  bool menu_runs() const { return sp.on && sp.session; }
  void spect_file_controls() {
    if (sp.link) sp.link->set_replay_controls(sp.file_ctl);
    event("replay_controls", "{\"paused\":" + std::string(sp.file_ctl.paused ? "true" : "false") + ",\"speed\":" +
                                 std::to_string(sp.file_ctl.speed) + ",\"next_round\":" + std::to_string(sp.file_ctl.next_round) +
                                 ",\"server\":true}");
  }
  void spect_user_stop() {
    su.ask = false;
    spect_code.reset();   // [3.5 SEC-8]
    const bool was_view = sp.session && session_active;
    const bool file_view = sp.file;   // [B5-2]
    if (sp.end_code.empty()) sp.end_code = "user";   // [3.7 N-DONUS] LeaveSpectate's end: the player's own stop
    spect_stop(true);
    if (su.card || (problem && problem->notice)) clear_problem();
    su.card = false;
    if (was_view || is_session_state(state)) {
      if (sp.file || file_view) state = AppState::Replays;   // [B5-2]
      else state = room_or(AppState::Internet);   // [3.7 X-GIRIS]
      back_stack.clear();
      event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
    }
  }
  // [3.6 S10-2] the owner's card (6 Dec 2026), after the Switch's memory guard ended the watch (SpectateStop with value 1)
  void spect_guard_card() {
    UiProblem p = make_problem(ProblemCode::Other, os(), "");
    p.detail.clear();
    p.title = UiText("İzleme durdu.", "Watching stopped.");
    p.action = UiText("Konsol oyuna yetişemedi.", "The console could not keep up.");
    problem = p;
  }
  void spect_error_card(const std::string& code, bool had_session) {
    UiProblem p = make_problem(ProblemCode::Other, os(), code);
    p.detail.clear();
    if (code == "SPECT_FULL") {
      p.title = UiText("İzleyici yeri kalmadı.", "No watch seats left.");
      p.action = UiText("Bu odanın 8 izleyici yeri dolu.", "All 8 watch seats of this room are taken.");
    } else if (code == "SPECT_SERVER_FULL") {
      p.title = UiText("Sunucuda izleyici yeri kalmadı.", "The server has no watch seats left.");
      p.action = UiText("Biraz sonra yine dene.", "Try again in a moment.");
    } else if (code == "SPECT_BUILD") {
      p.title = UiText("Bu oda izlenemiyor.", "This room cannot be watched.");
      p.action = UiText("Odadaki oyuncuların uygulaması bununkinden farklı sürüm.", "The players in this room run a different version of the app.");
      p.version_refusal = true;   // [3.5 SURUM-BILDIRIM]
    } else if (code == "SPECT_NOT_FOUND" && had_session) {
      p.title = UiText("Oda kapandı.", "The room closed.");
      p.action = UiText("İzleme bitti. Başka bir odayı listeden seçebilirsin.", "Watching has ended. You can pick another room from the list.");
    } else {
      p.title = UiText("Bu oda izlenemiyor.", "This room cannot be watched.");
      p.action = UiText("Oda kapanmış ya da izlemeye açık değil.", "The room is closed or not open for watching.");
    }
    problem = p;
    su.card = false;
  }
  // every tick: the card of the watch in progress, the flip to live, the viewer's flags
  void spect_cards() {
    if (!su.auto_room.empty() && !sp.on && !su.ask && find_summary(su.auto_room)) {
      const std::string r = su.auto_room;
      su.auto_room.clear();
      spect_ui_open(r, inet_addr());
    }
    if (su.ask) {
      if (!problem) spect_ask_card();   // the question stays until it is answered or closed
      return;
    }
    if (!sp.on || sp.rejoin) {
      su.catching = false;
      return;
    }
    if (sp.file) {   // [B5-2] a stored replay plays from its start: no catch-up card, no "live" toast
      su.live = true;
      su.catching = false;
      return;
    }
    // this device leaves the room list while only a registration waits: the watch goes (a running view is never ended here)
    if (su.from_ui && sp.lobby && !sp.take && !sp.session && !session_active && state != AppState::Internet && !is_session_state(state) && !(left_out && state == AppState::Room)) {   // [BOT-1] a newcomer (LAN or internet list) keeps its registration
      spect_stop(true);
      return;
    }
    if (problem && !problem->notice) return;   // another card (an error) owns the screen
    std::optional<UiProblem> want;
    session::SpectatorStatus st;
    const bool have_st = sp.link != nullptr;
    if (have_st) st = sp.link->status();
    if (sp.session) {
      if (st.ds_epoch != su.epoch) {
        su.epoch = st.ds_epoch;
        su.live = false;
      }
      const uint64_t played = st.sets > st.buffered ? st.sets - st.buffered : 0;
      const uint64_t lag = st.live_n > played ? st.live_n - played : 0;
      if (!su.live && st.sets > 0 && lag <= 24) {
        su.live = true;
        // [3.6 F-YERINE-KENAR, BOT1-7] a newcomer ("Yerine geç" / an empty seat) is not here to watch: its own take card follows
        if (!sp.take) toast(UiText("Canlı izliyorsun.", "You are watching live."), ToastKind::Good);
        event("spectate_live", "{\"session\":" + std::to_string(st.ds_epoch) + ",\"lag\":" + std::to_string(lag) +
                                   ",\"toast\":" + (sp.take ? "false" : "true") + "}");
      }
      su.catching = !su.live;
      if (su.live && sp.take && tk.state != 2) want = take_wait_card();   // [BOT-1] watching until the round start
      if (!su.live) {
        const int pct = st.live_n > 0 ? std::clamp(int(double(played) * 100.0 / double(st.live_n)), 0, 99) : 0;
        const double pre = st.sets == 0 ? 1620.0 : 0.0;
        const int eta = int((pre + double(lag)) / (300.0 - 59.8261) + 0.5);
        const UiText e = eta_phrase(eta);
        UiProblem p = spect_notice(UiText("Oyuna yetişiliyor… %" + std::to_string(pct), "Catching up with the game… " + std::to_string(pct) + "%"),
                                   UiText("Oyun baştan hızla oynatılıyor; yetişince canlı izlersin. Kalan süre " + e.tr + ".",
                                          "The game is replayed fast from the start; you watch live once it catches up. Time left " + e.en + "."));
        p.progress = float(pct) / 100.0f;
        if (const auto l = seed_card_line()) p.action = *l;   // [DURUM-YOLLAR]
        p.recheck_label = UiText("Vazgeç", "Cancel");
        p.recheck_emit = 4;
        want = p;
      }
    } else {
      su.catching = false;
      UiProblem p;
      if (spect_unreachable()) {   // [3.7 X-KAPI3 XG2-4]
        p = spect_notice(UiText("Bağlantı koptu", "Connection lost"), UiText("Sunucuya ulaşılamıyor.", "The server cannot be reached."));
        p.recheck_label = UiText("İzlemeyi bırak", "Stop watching");
      } else if (sp.view_state == "unwatchable") {
        p = spect_notice(UiText("Bu oyun izlenemiyor.", "This game cannot be watched."),
                         UiText("Odayı kuranın uygulaması izlemeye hazır değil.", "The room host's app is not ready for watching."));
        p.recheck_label = UiText("Vazgeç", "Cancel");
      } else if ((sp.take && sp.matches == 0) ||   // [3.7 X-GIRIS] a seat request never waits for "the next game", also before its answer came
                 (sp.link && !sp.ticket.empty() && st.link != "closed" && !(sp.next && st.link == "bound"))) {   // (a "next" watch bound to a running match waits below)
        p = spect_notice(UiText("Oyuna bağlanılıyor…", "Connecting to the game…"), UiText("Birkaç saniye sürer.", "This takes a few seconds."));
        p.recheck_label = UiText("Vazgeç", "Cancel");
      } else if (sp.matches > 0 && (sp.last_end == "closed" || sp.last_end == "result" || sp.last_end == "room_end")) {
        p = spect_notice(UiText("Oyun bitti.", "The game is over."),
                         UiText("Oda yeni bir oyun başlatınca izlemeye devam edersin.", "You keep watching when the room starts a new game."));
        p.recheck_label = UiText("İzlemeyi bırak", "Stop watching");
      } else {
        p = spect_notice(UiText("Sonraki oyun bekleniyor.", "Waiting for the next game."),
                         UiText("Oda yeni bir oyun başlatınca izlemeye kendiliğinden başlarsın.", "You start watching on your own when the room starts a new game."));
        p.recheck_label = UiText("Vazgeç", "Cancel");
      }
      p.recheck_emit = 4;
      want = p;
    }
    if (!want) {
      if (su.card && problem && problem->notice) clear_problem();
      su.card = false;
      return;
    }
    if (!problem || !su.card || now() - su.last_card_s >= 0.5 || problem->title.tr != want->title.tr) {
      problem = *want;
      su.card = true;
      su.last_card_s = now();
    }
  }

  // ---------------------------------------------------------------- [BOT-1] a newcomer takes a computer player's seat (docs/v35/BOT-1.md)
  // Behind BLT2_TAKEOVER (default ON since KATIL-35; =0 switches it off): the app (1) sends `take` with CreateRoom / JoinRoom, so a server
  // with `--takeover on` offers a room only when every player's app has it; (2) runs the round-start rule in every session
  // (SessionConfig::takeover); (3) as the match parent sends the running match's computer seats with PollRoom (`com`); (4) as a
  // newcomer ("Yerine geç" on a room row, the automation verb `take ROOM [SERVER]`) registers with SpectateRoom mode "take",
  // rebuilds and watches the running round, and at the live edge asks for the lowest free computer seat; the seat is its own
  // from the next round start on the same screen. A player only needs the switch (its session runs the rule); a newcomer
  // also needs a build that can watch (spect_available: the rebuild needs the spectator link); elsewhere the row shows no button. Switch local wireless (LDN) rooms have no relay: never offered there.
  // Texts: strings.h [3.5 BOT-1] (approved by the owner 23 Nov 2026).
  struct TakeApp {
    int com = -1;          // the computer seats this app's game shows (session events); -1 = none sent
    int free = -1;         // [GEC-1] the empty seats this app's game shows (PollRoom.free); -1 = none sent
    int free_seen = 0;     // [GEC-1] every seat this app's game showed empty in this match (a joined seat was one of them)
    int state = -1;        // the newcomer's state (SessionStats::take_state)
    int aid = -1;
    bool join = false;     // [GEC-1] the newcomer's row offered empty seats ("· N boş yer"): it joins one (empty seat first)
    bool toasted = false;
  } tk;
  // [3.5 ODA-KAPAT] ruling 210 (SW-ODA ruling 148 on every platform): the room's own device leaving its LAN room closes the room.
  // On by default; BLT2_HOST_LEAVE_CLOSES=0|off|false turns the desktop child's rule and this app's Tab-menu / closing rule off.
  bool oda_flag() const {
    auto v = env("BLT2_HOST_LEAVE_CLOSES");
    if (!v) return true;
    const std::string t = utf8::trim(*v);
    return !(t == "0" || t == "off" || t == "false");
  }
  // [BOT-2] THE SWITCH: the default when BLT2_TAKEOVER is unset (owner 23 Nov 2026: on in 3.5; flipped by KATIL-35 on 2 Dec).
  // BLT2_TAKEOVER=1|on|true / 0|off|false overrides it.
  static constexpr bool kTakeoverDefault = true;   // [3.5 KATIL-35] ON (owner 23 Nov: on in 3.5; 2 Dec: the device round runs now)
  bool take_flag() const {
    auto v = env("BLT2_TAKEOVER");
    if (!v) return kTakeoverDefault;
    const std::string t = utf8::trim(*v);
    if (t == "1" || t == "on" || t == "true") return true;
    if (t == "0" || t == "off" || t == "false") return false;
    return kTakeoverDefault;
  }
  bool take_cap() const { return take_flag() && spect_available(); }
  // the session's TakeOver event: the computer seats (PollRoom.com of a room session) and the newcomer's progress
  void take_event(const session::SessionStats& st) {
    const int com = (session_active && match_kind == MatchKind::Room) ? int(st.com_seats) : -1;
    if (com != tk.com && svc.lobby) {
      tk.com = com;
      svc.lobby->set_com(com >= 0 ? std::optional<int>(com) : std::nullopt);
    }
    // [GEC-1] the empty seats (none in a team match: the session's rule) beside the computer seats
    const int fr = (session_active && match_kind == MatchKind::Room) ? int(st.free_seats) : -1;
    if (fr > 0) tk.free_seen |= fr;
    if (fr != tk.free && svc.lobby) {
      tk.free = fr;
      svc.lobby->set_free(fr >= 0 ? std::optional<int>(fr) : std::nullopt);
    }
    if (!sp.take) return;
    if (st.take_state != tk.state || st.take_aid != tk.aid) {
      tk.state = st.take_state;
      tk.aid = st.take_aid;
      event("take_state", "{\"state\":" + std::to_string(tk.state) + ",\"aid\":" + std::to_string(tk.aid) + "}");
      if (tk.state == 2 && !tk.toasted) {
        tk.toasted = true;
        if (su.card && problem && problem->notice) clear_problem();
        su.card = false;
        toast(str::take_now_playing(tk.aid + 1), ToastKind::Good);
      }
    }
  }
  void take_reset_com() {   // the match ended: no more `com` in the polls
    if (tk.com >= 0 && svc.lobby) svc.lobby->set_com(std::nullopt);
    tk.com = -1;
    if (tk.free >= 0 && svc.lobby) svc.lobby->set_free(std::nullopt);   // [GEC-1]
    tk.free = -1;
    tk.free_seen = 0;
  }
  // "Yerine geç" on a room row / `take ROOM [SERVER]`
  void take_room_verb(const std::string& room, const std::string& server) {
    if (!take_cap() || !svc.lobby_client || room.empty()) {
      event("take_refused", "{\"why\":\"off\"}");
      return;
    }
    if (session_active || (in_lobby() && !left_out)) return;   // not while this device plays ([3.7 X-GIRIS] left out of its room's match: it does not)
    // [GEC-1] GEC0-R4: a device that brings several local players (Parti) cannot join: a newcomer gets ONE seat (the relay
    // gives one seat per newcomer); it joins the next match from the room list as a party
    if (party_room_wanted() > 0) {
      event("take_refused", "{\"why\":\"party\"}");
      return;
    }
    if (room_known_private(server, room) && !spect_code) {   // [3.5 SEC-8] a private room's seat is taken with its code: the card first
      join_code_open(server, room, 0, 0, 2);
      return;
    }
    clear_problem();
    su.card = false;
    tk = TakeApp{};
    if (const auto rs = find_summary(room)) tk.join = rs->free_seats && *rs->free_seats > 0;   // [GEC-1]
    if (left_out) tk.join = true;   // [3.7 X-GIRIS] the room's state counts the free seats of both kinds together
    spect_room_verb(room + " take" + (server.empty() ? std::string() : " " + server));
    su.from_ui = true;
    event("take_register", "{\"room\":" + jstr(room) + "}");
  }
  UiProblem take_wait_card() const {
    // [GEC-1] an empty-seat join has no "computer player" line before the relay named its seat
    UiProblem p = spect_notice(str::take_wait_title(), tk.state == 1 ? str::take_wait_seat(tk.aid + 1) : tk.join ? UiText() : str::take_wait_line());
    p.recheck_label = UiText("Vazgeç", "Cancel");
    p.recheck_emit = 4;
    return p;
  }
  void take_error_card(const std::string& code, bool join = false) {
    UiProblem p = make_problem(ProblemCode::Other, os(), code);
    p.detail.clear();
    p.title = str::take_impossible_title();
    if (join) {   // [GEC-1] an empty-seat join: "Bu oyunda boş yer kalmadı." alone, the other refusals under BOT-1's "other" line
      p.title = (code == "TAKE_NONE" || code == "take_none" || code == "5") ? str::join_impossible_none() : str::take_impossible_other();
      p.action = UiText();
      if (code == "SPECT_BUILD") { p.action = UiText("Odadaki oyuncuların uygulaması bununkinden farklı sürüm.", "The players in this room run a different version of the app."); p.version_refusal = true; }   // [3.5 SURUM-BILDIRIM]
      else if (code == "6") p.action = str::take_impossible_host();
      else if (code == "SEED_REFUSED") p.action = UiText("Odanın kurucusu bu tur kabul etmedi.", "The room host said no this time.");   // [DURUM-YOLLAR] T13
      problem = p;
      su.card = false;
      return;
    }
    if (code == "TAKE_NONE" || code == "take_none" || code == "5") p.action = str::take_impossible_none();
    else if (code == "SEED_REFUSED") p.action = UiText("Odanın kurucusu bu tur kabul etmedi.", "The room host said no this time.");   // [DURUM-YOLLAR] T13
    else if (code == "SPECT_BUILD") { p.action = UiText("Odadaki oyuncuların uygulaması bununkinden farklı sürüm.", "The players in this room run a different version of the app."); p.version_refusal = true; }   // [3.5 SURUM-BILDIRIM]
    else if (code == "SPECT_FULL" || code == "SPECT_SERVER_FULL") p.action = UiText("Bu odanın 8 izleyici yeri dolu.", "All 8 watch seats of this room are taken.");
    else if (code == "6") p.action = str::take_impossible_host();
    else p.action = str::take_impossible_other();
    problem = p;
    su.card = false;
  }
  void take_view_end(const std::string& why) {
    const bool played = tk.state == 2;
    const bool join = tk.join;   // [GEC-1]
    event("take_end", "{\"why\":" + jstr(why) + ",\"played\":" + (played ? "true" : "false") + "}");
    if (session_active) end_session(false);
    spect_stop(true);
    tk = TakeApp{};
    if (su.card || (problem && problem->notice)) clear_problem();
    su.card = false;
    if (why.rfind("take_refused: ", 0) == 0) take_error_card(why.substr(14), join);
    else if (why == "take_none") take_error_card("TAKE_NONE", join);
    else if (why == "take_host_no") take_error_card("SEED_REFUSED", join);   // [DURUM-YOLLAR] the room host said no (T13)
    else if (why.rfind("diverged", 0) == 0) {
      report(ProblemCode::Other, why);
      if (problem) {
        problem->title = UiText("Bu oyun bu cihazda aynı oynanmadı.", "This game did not play the same on this device.");
        problem->action = str::take_impossible_other();
      }
    } else {
      toast(UiText("Oyun bitti.", "The game is over."), ToastKind::Info);
    }
    state = room_or(AppState::Internet);   // [3.7 X-GIRIS] a member that was left out has its room to go back to
    back_stack.clear();
    event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
  }

  // ---------------------------------------------------------------- [3.7 X-GIRIS] joining late (docs/v37/X-GIRIS.md)
  // H-125, the host's half: whom this device's START waits for in the game's own lobby (host/common/start_gate.h holds the press): the
  // room's other members that are not gone. Every other device, every other moment: nobody.
  bool launched_host = false;           // the running room session is the match's host (launch_room)
  StartGateWant gate_sent;
  MatchEntryView entry;                 // what the session shows of its way into the match (session_control.h, every frame)
  // H-125, the other half: the room's match opened without this device. Its own session is ended (it could only wait there), the room
  // screen says so and offers a seat in the running match ("Katıl": the next free one, from the next round), else to watch it.
  bool left_out = false;                // until the room's match ends, the room is left or the next match starts
  double lo_listed_since = 0;           // the server lists this seat as left out (RoomDetail::left_out) since then
  bool lo_ended = false;                // this device's session of the running match ended before its game got into it (dropped, left, closed)
  bool lo_quit = false;                 // ... by the player's own "Odadan çık": it is not told that it came too late
  std::string room_code;                // the code this device joined its private room with (memory only; for the seat in its match)
  static constexpr double kLeftOutListedS = 3.0, kLeftOutMovingS = 20.0;

  void start_gate_step(const std::optional<LobbySnapshot>& snap) {
    StartGateWant w;
    if (session_active && match_kind == MatchKind::Room && !sp.on && launched_host && !entry.in_match() && snap && snap->room.in_game) {
      for (const auto& p : snap->room.players) {
        if (p.slot == snap->slot) continue;
        if (p.net_state.value_or("") != "gone") ++w.need;
        else if (p.aid && *p.aid > 0 && *p.aid < kMaxPlayers) w.gone = uint8_t(w.gone | (1u << *p.aid));
      }
    }
    if (w == gate_sent) return;
    gate_sent = w;
    req.start_gate = w;
    event("start_gate", "{\"need\":" + std::to_string(w.need) + ",\"gone\":" + std::to_string(int(w.gone)) + "}");
  }
  // "Left out" is said only when the server says that the match is open and this device is not in it. (A game that is out of the host's lobby
  // proves nothing: the player or the host may have backed out of it. A server before 3.7 lists nobody: the member waits there as before.)
  void left_out_step(const std::optional<LobbySnapshot>& snap) {
    if (!snap || !snap->room.in_game) left_out = lo_ended = false;
    const bool own = session_active && match_kind == MatchKind::Room && !sp.on && !launched_host && !entry.in_match();
    const bool ended = !session_active && lo_ended && !left_out;
    const auto lo = snap && snap->room.in_game && (own || ended) ? snap->room.left_out : std::nullopt;
    if (!lo || std::find(lo->slots.begin(), lo->slots.end(), snap->slot) == lo->slots.end()) {
      lo_listed_since = 0;
      return;
    }
    if (ended) return left_out_after_end();   // no game of this device is on its way any more: nothing to wait for
    if (lo_listed_since <= 0) lo_listed_since = now();
    // the server lists every member for a moment at each start: the session opens before the members' games have associated again (saving
    // comes first). A game that is on that way, or still shows the host's lobby, gets the long time; one that stands on the room list or
    // has not even booted is out
    if (now() - lo_listed_since >= (entry.joined || entry.moving ? kLeftOutMovingS : kLeftOutListedS)) left_out_leave("listed");
  }
  void left_out_after_end() {   // its session had ended on the way (the app was in the background, the link was lost), then the match opened
    event("left_out", "{\"why\":\"ended\"}");
    log_file("[room] the match started without this device, whose session had ended on its way: the room offers a way in");
    const bool quit = lo_quit;
    left_out_mark();
    if (!quit) toast(str::left_out(), ToastKind::Warn);
  }
  void left_out_leave(const char* why) {
    event("left_out", "{\"why\":" + jstr(why) + "}");
    log_file(std::string("[room] the match started without this device (") + why + "): its session ends, the room offers a way in");
    end_cause = "left_out";
    end_session(true);
    left_out_mark();
    toast(str::left_out(), ToastKind::Warn);
  }
  // this device has no seat in the running match: a kept return key could only fail (H-213: the server has no bomber for it)
  void left_out_mark() {
    left_out = true;
    left_game = in_lobby();
    lo_listed_since = 0;
    lo_ended = lo_quit = false;
    if (rj.have) rejoin_forget("left_out");
  }
  // back on the room screen from a seat request / a watch while the match still runs: the offer again
  AppState room_or(AppState other) {
    if (!in_lobby()) return other;
    if (left_out) left_game = true;
    return AppState::Room;
  }
  bool left_out_here(const LobbySnapshot& snap) const { return left_out && left_game && snap.room.in_game && !session_active && !rh.active && !sp.on; }
  bool left_out_can_take(const LobbySnapshot& snap) const {
    return left_out_here(snap) && take_cap() && party_room_wanted() == 0 && party_room_sent == 0 && snap.room.left_out && snap.room.left_out->seats;
  }
  bool left_out_can_watch(const LobbySnapshot& snap) const {
    if (!left_out_here(snap) || left_out_can_take(snap) || room_mode != RoomMode::Internet || !spect_available()) return false;
    const auto rs = find_summary(snap.room_id);
    if (!rs || !rs->supports_spectate() || (rs->spectators && rs->spectators_max && *rs->spectators >= *rs->spectators_max)) return false;
    return mid_match_join_offered() || spect_seed_room(snap.room_id);   // (else only the next game could be watched: this device plays that one)
  }
  void left_out_go(bool take) {   // the room screen's button
    const std::optional<LobbySnapshot> snap = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
    if (!snap || !(take ? left_out_can_take(*snap) : left_out_can_watch(*snap))) return;
    if (!room_code.empty()) spect_code = room_code;
    if (take) {
      take_room_verb(snap->room_id, snap->server_addr);
      return;
    }
    clear_problem();
    su.card = false;
    spect_room_verb(snap->room_id + " now");
    su.from_ui = true;
  }

  // H-036 (T2B-3): a returned player that had no seat in the room any more (the app was restarted) goes back into the room when the match
  // ends, if the room is still there and has a place; otherwise the Ana ekran, with the reason. A kicked player is not taken back in.
  struct RoomBack {
    bool on = false;
    std::string server, room;
    double until = 0, next = 0;
  } rb;
  static constexpr double kRoomBackS = 15.0;   // the lobby ends the match a moment after its players do
  void room_back_begin(const std::string& server, const std::string& room) {
    rb = RoomBack{true, server, room, now() + kRoomBackS, now()};
    event("room_back", "{\"state\":\"wait\",\"room\":" + jstr(room) + "}");
  }
  void room_back_end(const char* why) {
    if (!rb.on) return;
    rb.on = false;
    event("room_back", "{\"state\":" + jstr(why) + "}");
  }
  void room_back_step() {
    if (!rb.on) return;
    if (in_lobby() || session_active || sp.on || state != AppState::Home || problem) return room_back_end("other");   // the player went on
    if (now() < rb.next || jobs.busy("room_back") || !svc.lobby_client) return;
    rb.next = now() + 1.0;
    LobbyClient* client = svc.lobby_client;
    const std::string server = rb.server, room = rb.room;
    jobs.run("room_back", [this, client, server, room]() {
      ClientRequest r;
      r.kind = ClientRequest::Kind::ListRooms;
      const LobbyResult res = client->request(server, lobby_port, r, 0);
      post_result([this, res, room]() { room_back_answer(res, room); });
    });
  }
  void room_back_answer(const LobbyResult& res, const std::string& room) {
    if (!rb.on || rb.room != room) return;
    const bool late = now() >= rb.until;
    if (!res.ok || res.response.kind != ServerResponse::Kind::RoomList) {
      if (late) room_back_end("unreachable");
      return;
    }
    for (const RoomSummary& r : res.response.rooms) {
      if (r.room_id != room) continue;
      if (r.in_game) {   // its match is not over yet (or the next one runs already)
        if (late) {
          room_back_end("in_game");
          report(ProblemCode::RoomInGame, "");
        }
        return;
      }
      const std::string server = rb.server;
      if (r.player_count >= r.max_players) {
        room_back_end("full");
        report(ProblemCode::RoomFull, "");
        return;
      }
      room_back_end("join");
      state = is_internet(server) ? AppState::Internet : AppState::Lan;   // the room's list is behind it, as for every join
      if (r.is_private()) join_code_open(server, room, r.player_count, 0);
      else join(server, room, r.player_count);
      return;
    }
    room_back_end("gone");
    report(ProblemCode::RoomClosed, "");
  }

  // ---------------------------------------------------------------- [REJOIN-1] a dropped player returns (docs/v35/REJOIN-1.md)
  // A server started with `--rejoin on` (with `--spectate on`) gives every player of a watchable internet match a return key
  // in its own launch. It is kept in RAM and in the data folder's blt2-rejoin.txt (owner-only, never the save, never logged)
  // until the match ends. When this player drops (its relay state "gone" while the match runs) or the app starts with a
  // kept key, the card offers "Oyuna geri dön": RejoinRoom (the key is spent; the answer brings the next one), then a
  // returning spectator session (SessionConfig::rejoin_aid): the match is rebuilt from set 0, and at the live edge the
  // relay gives this station its seat back. The card shows the catch-up and offers "Vazgeç" (also the menu's leave); the
  // seat then stays a statue. Without a key nothing here runs (every 3.1 / SEY path unchanged). Texts are proposals.
  struct RejoinApp {
    bool have = false;              // a key for a running match (RAM; mirrored in blt2-rejoin.txt)
    std::string server, room_id, key;
    int slot = -1;
    int64_t written = 0;            // unix s
    bool offered = false;           // the offer card is up (or was closed for this drop)
    bool going = false;             // RejoinRoom sent / a returning view runs
    bool live = false;              // the relay gave this station its seat (REJOIN_LIVE)
    int aid = -1;
    double started_s = 0;
    double last_card_s = 0;
    std::string ended;              // why the last return ended (state JSON)
    int returns = 0;
    double gone_since = 0;          // the room shows this player's relay state "gone" since then (0 = not)
    int entered = -1;               // [3.7 X-GIRIS H-213] this device's game got into the key's match (1), had not yet (0), not known (-1: an older key file)
    bool kicked = false;            // [3.7 X-GIRIS] the room's owner removed this player: it is not put back into the room afterwards
    bool voluntary = false;         // [3.5 DONUS-DUGME] this player left the game itself (the Tab menu's "Odadan çık"): offered as soon as the seat is "gone"
  } rj;
  // [3.5 DONUS-DUGME] this station's own game of the room ended while the room's game goes on (it left, was dropped, HOME): the room
  // screen is then not an "opening" screen. Set by end_session, cleared when a session starts, the lobby is left or the room's game ends.
  bool left_game = false;
  // the ONE red button "Oyuna dön" (ruling 269) is wanted: a kept key, the build can rebuild, an offer was raised, nothing returns now
  bool rejoin_button() const { return rj.have && rj.offered && !rj.going && rejoin_possible(); }
  static constexpr int64_t kRejoinKeepS = 6 * 3600;   // a kept key older than this is stale (no match lasts that long)
  std::string rejoin_path() const { return storage ? (fs::u8path(dirs.root) / "blt2-rejoin.txt").u8string() : std::string(); }
  void rejoin_store(const std::string& server, const std::string& room_id, int slot, const std::string& key) {
    {   // [3.6 DURUM-UYGULAMA] the gates' own-seat return (durum_role_gate.py --app --newcomer rejoin; BLT2_DURUM=1 only): this
        // member's newest key for the host app's test newcomer ("server room slot key", mode 0600; never in a package)
      const auto f = env("BLT2_DURUM_TEST_REJOIN_OUT");
      const auto d = env("BLT2_DURUM");
      if (f && !f->empty() && d && *d == "1") {
        {
          std::ofstream out(*f, std::ios::binary | std::ios::trunc);
          out << server << " " << room_id << " " << slot << " " << key << "\n";
        }
        std::error_code ec;
        fs::permissions(fs::u8path(*f), fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
      }
    }
    rj.have = true;
    rj.gone_since = 0;   // [AND11-1] a new match's key: its seat is live
    rj.offered = false;
    rj.voluntary = false;
    rj.server = server;
    rj.room_id = room_id;
    rj.slot = slot;
    rj.key = key;
    rj.written = static_cast<int64_t>(wall_unix_s());
    rejoin_save();
  }
  void rejoin_save() {
    const std::string path = rejoin_path();
    if (path.empty()) return;
    std::error_code ec;
    const fs::path tmp = fs::u8path(path + ".tmp");
    {
      std::ofstream f(tmp, std::ios::trunc | std::ios::binary);
      if (!f) return;
      f << "blt2-rejoin/1\nserver=" << rj.server << "\nroom=" << rj.room_id << "\nslot=" << rj.slot << "\nkey=" << rj.key
        << "\nwritten=" << rj.written << "\n";
      if (rj.entered >= 0) f << "entered=" << rj.entered << "\n";   // [3.7 X-GIRIS] (an older app skips the line)
    }
    fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);   // owner only
    fs::rename(tmp, fs::u8path(path), ec);
    if (ec) fs::remove(tmp, ec);
  }
  // [3.7 X-GIRIS H-213] a key is worth something once this device's game was in the match: before that the match has no bomber of it and the
  // server refuses the return (REJOIN_ENDED). Kept in the key file too, for an app that was closed on its way.
  bool rejoin_useless() const { return rj.have && rj.entered == 0; }
  void rejoin_entry() {   // the running session reported its way in (on_match_entry)
    if (!rj.have || !session_active || match_kind != MatchKind::Room || sp.on || rj.entered == 1 || rj.entered == int(entry.in_match())) return;
    rj.entered = entry.in_match();
    rejoin_save();
  }
  void rejoin_forget(const std::string& why) {
    if (rj.have || why == "stale" || why == "malformed") event("rejoin_forget", "{\"why\":" + jstr(why) + "}");
    rj.have = false;
    rj.key.clear();
    rj.offered = false;
    rj.voluntary = false;
    rj.kicked = false;
    rj.entered = -1;
    rj.gone_since = 0;   // [AND11-1] a "gone" seat of the match just forgotten must not end the next match's session at its start
    const std::string path = rejoin_path();
    if (!path.empty()) {
      std::error_code ec;
      fs::remove(fs::u8path(path), ec);
    }
  }
  void rejoin_load() {
    const std::string path = rejoin_path();
    if (path.empty()) return;
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return;
    if (!rejoin_possible()) {   // [3.5 REJOIN-SW] this build cannot return (no spectator link): a kept key is no offer
      f.close();
      rejoin_forget("unsupported");
      return;
    }
    std::string line, server, room, key;
    int slot = -1;
    int64_t written = 0;
    int entered = -1;
    bool magic = false;
    while (std::getline(f, line)) {
      if (line == "blt2-rejoin/1") magic = true;
      const size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
      if (k == "server") server = v;
      else if (k == "room") room = v;
      else if (k == "slot") slot = std::atoi(v.c_str());
      else if (k == "key") key = v;
      else if (k == "written") written = std::atoll(v.c_str());
      else if (k == "entered") entered = v == "0" ? 0 : 1;
    }
    f.close();
    const int64_t age = static_cast<int64_t>(wall_unix_s()) - written;
    bool hex = key.size() == 32;
    for (char c : key) hex = hex && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    if (!magic || !hex || server.empty() || room.empty() || slot < 0 || slot > 7 || age < 0 || age > kRejoinKeepS) {
      rejoin_forget(magic ? "stale" : "malformed");
      return;
    }
    rj.have = true;
    rj.entered = entered;
    if (rejoin_useless()) return rejoin_forget("never_in");   // [3.7 X-GIRIS] closed on its way: the room list offers a free seat of the match
    rj.server = server;
    rj.room_id = room;
    rj.slot = slot;
    rj.key = key;
    rj.written = written;
    event("rejoin_kept", "{\"room\":" + jstr(room) + ",\"slot\":" + std::to_string(slot) + ",\"age_s\":" + std::to_string(age) + "}");
    rejoin_offer(false);
  }
  // the offer card ("Oyuna geri dön"); `dropped` = this running app lost its seat (else: started with a kept key)
  // [3.5 REJOIN-SW] the return is a spectator-style rebuild from set 0 (RejoinRoom, then the spectator lane): a build without the
  // link (the host gave it none: the PS4 until a console round proves one) or with the feature off can never complete it, so it
  // must not keep a key, offer the card ("Oyuna geri dön") or load a kept file: the player gets the plain "Oyundan düştün" strip.
  bool rejoin_possible() const { return spect_available(); }
  void rejoin_offer(bool dropped) {
    if (!rj.have || rj.going || !rejoin_possible()) return;
    rj.offered = true;
    // [3.5 DONUS-DUGME] ruling 269: no card, no sentence: the screens show ONE red button "Oyuna dön" (UiRejoin / UiRoom::can_return).
    // The crash card of the same restart and the plain "Bağlantı koptu" card of a lost lobby session would only explain what the
    // button already answers: they go (any other card stays).
    if (problem && (problem->code == ProblemCode::Crashed || problem->code == ProblemCode::ConnectionLost)) clear_problem();
    event("rejoin_offer", "{\"dropped\":" + std::string(dropped ? "true" : "false") + ",\"room\":" + jstr(rj.room_id) + "}");
  }
  void rejoin_card_impossible(const std::string& code) {
    UiProblem p = make_problem(ProblemCode::Other, os(), code);
    p.title = code == "REJOIN_DENIED"      ? UiText("Bu geri dönüş artık geçerli değil.", "This return is no longer valid.")
              : code == "REJOIN_LIVE_SEAT" ? UiText("Bu oyuncu zaten oyunda.", "This player is already in the game.")
              : code == "REJOIN_ENDED"     ? UiText("Oyun bitti, geri dönülemez.", "The game is over; you cannot return.")
                                           : UiText("Oyuna dönülemedi.", "Could not return to the game.");
    p.action = UiText("Yeni bir oyuna odalardan katılabilirsin.", "You can join a new game from the rooms.");
    problem = p;
  }
  // "Oyuna geri dön": RejoinRoom on the kept key's server
  void rejoin_start() {
    if (!rj.have || rj.going || !svc.lobby_client) {
      event("rejoin_refused", "{\"why\":" + jstr(!rj.have ? "no key" : rj.going ? "already returning" : "no lobby") + "}");
      return;
    }
    if (setup_blocks("rejoin")) return;
    if (session_active) end_session(true);   // the dead match session of this station (its seat is a statue now)
    if (!rj.have) return;   // [3.7 X-GIRIS] its game had never got into the match
    spect_stop(false);
    sp = SpectApp{};
    sp.on = true;
    sp.lobby = true;
    sp.rejoin = true;
    sp.server = rj.server;
    sp.room_id = rj.room_id;
    sp.mode = "now";
    rj.going = true;
    rj.live = false;
    rj.voluntary = false;
    left_game = false;
    rj.aid = -1;
    rj.started_s = now();
    rj.ended.clear();
    ++rj.returns;
    clear_problem();
    rejoin_progress_card(0);
    LobbyClient* client = svc.lobby_client;
    ClientRequest req;
    req.kind = ClientRequest::Kind::RejoinRoom;
    req.room_id = rj.room_id;
    req.slot = rj.slot;
    req.rejoin_key = rj.key;
    req.watch = cfg.watch_identity;
    req.client_build = std::string(kV3Setup ? "u3-app-3.7" : "u3-app-2.2.0");
    req.net_proto = kNetProto;
    // [DURUM-YOLLAR] the own seat comes back with the round-start state (never asked, ruling 287 item 2); a server or room
    // without the transfer ignores the field (the return then rebuilds from set 0, as before)
    req.seed = durum_on();
    sp.seed = req.seed;
    const std::string server = rj.server, room = rj.room_id;
    // [T-CILA3 IZLE-YETIM-LATE-REJOIN] the RejoinRoom answer goes through spect_reg_answer as a SpectateRoom answer does: when the
    // return was given up before it came ("Vazgeç", the menu's leave), its registration is sent a LeaveSpectate at once (the same
    // request rejoin_give_up sends for a known seat) instead of living until the lobby's 30 s timeout
    const unsigned gen = ++spect_reg_gen;
    jobs.run("rejoin", [this, client, server, req, gen, room]() {
      const LobbyResult r = client->request(server, lobby_port, req, 1);
      post_result([this, r, gen, room, server]() { spect_reg_answer(r, gen, room, server); });
    });
    event("rejoin_start", "{\"room\":" + jstr(rj.room_id) + ",\"slot\":" + std::to_string(rj.slot) + "}");
  }
  void rejoin_progress_card(int pct) {
    UiProblem p = make_problem(ProblemCode::Other, os(), "");
    p.title = UiText("Oyuna dönülüyor… %" + std::to_string(pct), "Returning to the game… " + std::to_string(pct) + "%");
    p.action = UiText("Oyun baştan hızla oynatılıyor; yetişince bombacın yine senin.",
                      "The game is replayed fast from the start; once it catches up your bomber is yours again.");
    if (const auto l = seed_card_line()) p.action = *l;   // [DURUM-YOLLAR] the state transfer runs instead
    p.recheck_label = UiText("Vazgeç", "Give up");
    p.recheck_emit = 2;
    problem = p;
    rj.last_card_s = now();
  }
  // "Vazgeç" (the card, the menu's leave, `rejoin_cancel`): the returning view ends; the seat stays a statue; the key is kept
  void rejoin_give_up(const std::string& why) {
    if (!rj.going) return;
    // [3.7 Q-ARKAPLAN] a returned game left again (the Tab menu; a phone hidden for 4 s) is a game left like the first one: the room says
    // so ("Oyun sürüyor", not "Açılıyor…" until the match ends) and «Oyuna dön» comes back: as soon as the room shows the seat gone,
    // at once when it was never taken back
    rj.voluntary = true;
    rj.gone_since = rj.live ? 0 : now();
    left_game = in_lobby();
    rj.going = false;
    rj.live = false;
    rj.ended = "gave_up";
    event("rejoin_gave_up", "{\"why\":" + jstr(why) + "}");
    if (sp.end_code.empty()) sp.end_code = "gave_up";   // [3.7 N-DONUS]
    spect_stop(true);
    clear_problem();
    toast(UiText("Oyuna dönüş bırakıldı; bombacın yerinde kalıyor.", "Return cancelled; your bomber stays where it is."), ToastKind::Info);
    if (!session_active && state != AppState::Room) {
      state = in_lobby() ? AppState::Room : AppState::Home;
      event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
    }
    if (!in_lobby()) rejoin_offer(false);   // [3.7 Q-ARKAPLAN] returned from the home page: no room list tells it here (rejoin_watch)
  }
  // every tick: this station's seat stayed "gone" for 4 s while the match goes on with somebody live (at the match's own
  // end every session ends and the room leaves in_game within a moment): its match session, if any, is dead (the relay
  // made the seat a statue); the room screen offers the return
  void rejoin_watch() {
    if (!rj.have || rj.going || rj.offered || rj.gone_since <= 0 || now() - rj.gone_since < (rj.voluntary ? 0.0 : 4.0) || !svc.lobby) return;   // [3.5 DONUS-DUGME] a player's own leave needs no waiting
    const std::optional<LobbySnapshot> snap = svc.lobby->snapshot();
    if (!snap || snap->room_id != rj.room_id || !snap->room.in_game) return;
    bool other_live = false;
    for (const auto& p : snap->room.players)
      if (p.slot != snap->slot && (p.net_state.value_or("") == "connected" || p.net_state.value_or("") == "stalled")) other_live = true;
    if (!other_live) return;
    if (session_active && match_kind == MatchKind::Room) end_session(true);
    rejoin_offer(true);
  }
  // [3.5 KATIL-35] a player who is out of the room (kicked, lost link) has no room snapshot to tell it the game ended: the red button's
  // game is over when the key's server lists the room again WITHOUT a running game (ruling 269: the button goes by itself)
  // The lists are trusted only after the player has been on that list screen for 12 s: the LAN list and the internet list a player left
  // behind when it entered its room are stale (a LAN row from before the match started says "no game"), the screen's own polling then
  // replaces them; on any other screen nothing polls and nothing is judged.
  double rj_list_since = 0;
  void rejoin_list_watch() {
    const bool on_list = state == AppState::Lan || state == AppState::Internet;
    if (!rj.have || !rj.offered || rj.going || session_active || in_lobby() || !on_list) {
      rj_list_since = 0;
      return;
    }
    if (rj_list_since <= 0) rj_list_since = now();
    if (now() - rj_list_since < 12.0) return;
    auto over = [&](const std::vector<RoomSummary>& rooms) {
      for (const auto& r : rooms)
        if (r.room_id == rj.room_id) return !r.in_game;
      return false;
    };
    bool end = false;
    if (inet) {
      const auto st = inet->state();
      if (st.addr == rj.server) end = over(st.rooms);
    }
    if (!end && svc.lan) {
      for (const auto& srv : svc.lan->snapshot().servers)
        if (srv.addr == rj.server && over(srv.rooms)) end = true;
    }
    if (end) rejoin_forget("match_over");
  }
  // every tick while returning: the catch-up card, the flip to live
  void rejoin_tick() {
    if (!rj.going || !sp.link) return;
    const session::SpectatorStatus st = sp.link->status();
    if (!rj.live && st.rejoin_live_aid >= 0) {
      rj.live = true;
      rj.aid = st.rejoin_live_aid;
      clear_problem();
      toast(UiText("Oyuna döndün!", "You are back in the game!"), ToastKind::Good);
      event("rejoin_live", "{\"aid\":" + std::to_string(st.rejoin_live_aid) + ",\"from\":" + std::to_string(st.rejoin_from) +
                               ",\"secs\":" + std::to_string(now() - rj.started_s) + "}");
      return;
    }
    if (!rj.live && now() - rj.last_card_s >= 0.5) {
      const double played = st.sets > st.buffered ? double(st.sets - st.buffered) : 0.0;
      const int pct = st.live_n > 0 ? std::clamp(int(played * 100.0 / double(st.live_n)), 0, 99) : 0;
      rejoin_progress_card(pct);
    }
  }
  void rejoin_answer_error(const std::string& code) {
    left_game = in_lobby();   // [3.7 Q-ARKAPLAN] the room again, its game goes on without this device
    rj.going = false;
    rj.ended = code;
    event("rejoin_failed", "{\"code\":" + jstr(code) + "}");
    if (code == "REJOIN_ENDED" || code == "REJOIN_DENIED" || code == "REJOIN_OFF") rejoin_forget(code);
    rejoin_card_impossible(code);
  }
  // [3.6 KATIL-1] the host kicked the returned player (kick 2 or 3 of the same game; the lobby told its registration's token KICKED or
  // KICK_BANNED): the same outcome as the first kick (the Ended handler): kick 1 and 2 = a short notice and the red "Oyuna dön" on the list
  // (the key of its last return is kept), the ban kick = the ban card and no key
  void rejoin_kicked(const std::string& code) {
    const bool ban = code == "KICK_BANNED";
    event("kicked", ban ? "{\"ban\":true,\"again\":true}" : "{\"again\":true}");
    rj.going = false;
    rj.live = false;
    rj.ended = "kicked";
    if (session_active) end_session(false);
    spect_stop(true);
    if (ban) {
      rejoin_forget("kicked");
      clear_problem();
      report(ProblemCode::KickBanned, "");
    } else {
      rj.voluntary = rj.kicked = true;
      rejoin_offer(true);
      clear_problem();
      toast(UiText("Oda sahibi seni odadan attı.", "The room owner kicked you from the room."), ToastKind::Warn);
    }
    if (is_session_state(state) || state == AppState::Room || state == AppState::Home || state == AppState::Settings) {
      state = is_internet(rj.server) ? AppState::Internet : AppState::Lan;
      back_stack.clear();
      event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
    }
  }
  // the returning view ended (spect_session_end): the match is over, or it failed
  void rejoin_view_end(const std::string& why) {
    const bool was_live = rj.live;
    left_game = in_lobby();   // [3.7 Q-ARKAPLAN] as in rejoin_give_up (a game that is over: the room's next state clears it)
    rj.going = false;
    rj.live = false;
    rj.ended = why;
    event("rejoin_end", "{\"why\":" + jstr(why) + ",\"live\":" + (was_live ? "true" : "false") + "}");
    if (why == "closed" || why == "result" || why == "room_end" || why == "parent_lost") {
      const bool kicked = rj.kicked;
      rejoin_forget("match_over");
      clear_problem();
      toast(UiText("Oyun bitti.", "The game is over."), ToastKind::Info);
      if (!in_lobby() && !kicked && was_live) room_back_begin(rj.server, rj.room_id);   // [3.7 X-GIRIS H-036]
    } else if (why.rfind("rejoin_refused", 0) == 0) {
      rj.offered = false;   // [3.5 DONUS-DUGME] a return that failed is not offered again as a button (its card says so)
      rejoin_card_impossible("REJOIN_RELAY");
    } else if (why.rfind("diverged", 0) != 0) {
      rj.offered = false;
      rejoin_card_impossible("REJOIN_LINK");
    } else {
      rj.offered = false;   // diverged: the same rebuild would diverge again
    }
  }

  // ---------------------------------------------------------------- [h265] replay -> video
  bool video_card() const { return vexp.state != VideoExportReport::State::Idle; }
  // [3.5 VIDEO-CERCEVE] `value` = the dialog's choice (video_export_value, ui_input.h): remembered in the settings and put into
  // the request; 0 = the 3.1 action (Filtresiz, no frame: the bare 1024x1536 picture)
  void export_replay(const std::string& path, int value = 0) {
    analysis_auto_yield("video");   // [3.7 P-OZET]
    if (vexp.state == VideoExportReport::State::Running) {
      toast(str::video_busy());
      return;
    }
    if (ana.state == AnalysisReport::State::Running) {   // [3.7 P-ANALIZ] the emulator is taken (the card has no such button then)
      toast(str::analysis_busy());
      return;
    }
    const bool phone = is_mobile_os(os());   // [3.7 P-TELEFON] ruling 419
    if (!cfg.video_export || !cfg.replay_playback) {
      toast(phone ? str::video_device_cannot() : str::video_cannot(), ToastKind::Warn);
      event("replay_export_failed", "{\"path\":" + jstr(path) + ",\"error\":\"not available\"}");
      return;
    }
    if (session_active || in_lobby()) {   // the export owns the emulator while it runs: a room's match could not start
      toast(str::video_leave_room(), ToastKind::Warn);
      event("replay_export_failed", "{\"path\":" + jstr(path) + ",\"error\":\"in a room\"}");
      return;
    }
    if (setup_blocks("replay")) return;
    const bool server = server_file_path(path);   // [3.7 P-ANLAR] a kept server replay
    replay::ReplayStore* st = store();
    if (!server && st && st->info(path).compat != replay::ReplayCompat::Ok) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      event("replay_export_failed", "{\"path\":" + jstr(path) + ",\"error\":\"incompatible\"}");
      return;
    }
    VideoExportRequest r;
    ExportFile x;
    std::string err;
    if (!export_file(path, &r, &x, &err)) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      log("[replay] " + path + ": " + err);
      event("replay_export_failed", "{\"path\":" + jstr(path) + ",\"error\":" + jstr(err) + "}");
      return;
    }
    clear_problem();
    // the file: the video folder (the host's ~/Movies), else next to the replay; a free name
    const fs::path rp = fs::u8path(path);
    fs::path dir = phone ? clip_folder() : cfg.video_dir.empty() ? rp.parent_path() : fs::u8path(cfg.video_dir);   // [3.7 P-TELEFON] phones share from there only
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string stem = phone ? whole_video_stem(x.stem) : x.stem;
    fs::path out = dir / fs::u8path(stem + ".mp4");
    for (int k = 2; fs::exists(out, ec) && k < 1000; ++k) out = dir / fs::u8path(stem + "-" + std::to_string(k) + ".mp4");
    r.out_path = out.u8string();
    r.total_ms = x.total_ms;
    if (const uint32_t ms = ozet_cached(path, uint64_t(fs::file_size(rp, ec)), server).whole_ms; ms > 0) r.total_ms = ms;   // [3.7 P-CILA3] as the window
    export_choice(&r, value, x, !r.clip.on);
    r.phone = phone;   // [3.7 P-TELEFON]
    r.max_bytes = cfg.video_max_bytes;
    if (!video_space_ok(r, dir, path, "replay_export_failed")) return;   // [3.7 P-GALERI]
    if (st && !server) st->set_active(path);
    if (phone) clip_forget();   // [3.7 P-TELEFON]
    vexp = VideoExportReport{};
    vexp.state = VideoExportReport::State::Running;
    vexp.path = r.out_path;
    vexp_path = path;
    vexp_total_ms = r.total_ms;
    vexp_title = x.title;
    vexp_phone = phone;   // [3.7 P-TELEFON]
    vexp_cost = video_cost_index(r.framed, r.high);
    replay_focus = path;
    event("replay_export", "{\"path\":" + jstr(path) + ",\"out\":" + jstr(vexp.path) + ",\"total_ms\":" +
                               std::to_string(vexp_total_ms) + ",\"filter\":" + jstr(to_string(r.filter)) +
                               ",\"framed\":" + (r.framed ? "true" : "false") + ",\"high\":" + (r.high ? "true" : "false") +
                               ",\"music\":" + std::to_string(r.music) +
                               ",\"effects\":" + std::to_string(r.effects) + "}");
    video_start(std::move(r));
  }
  // ---------------------------------------------------------------- [3.7 P-GALERI] where a phone's videos go (ruling 435)
  bool shelf_direct() const { return cfg.video_shelf && cfg.video_shelf->direct(); }
  // every video's start: on Android 8 / 9 the job waits until the player allowed the gallery; refused = no video and the card says why
  void video_start(VideoExportRequest r) {
    r.shelf = is_mobile_os(os());
    if (shelf_direct()) r.space_dir = cfg.video_shelf->space_dir();
    vexp_place = VideoPlace::None;
    vexp_refused = false;
    vexp_held.reset();
    if (cfg.video_shelf && !shelf_direct()) video_waits(r.out_path, 0);   // [3.7 P-GALERI2] before the file can be whole
    if (vhome.start(cfg.video_shelf.get()) == VideoHome::Start::Go) {
      req.start_video_export = std::move(r);
      return;
    }
    vexp_held = std::move(r);
    event("replay_video_ask", "{}");
  }
  // a job that never started ends here (the host has none to report); `s` = Failed or Cancelled
  void video_held_end(VideoExportReport::State s, const std::string& error) {
    vexp_held.reset();
    vhome.start_drop();
    vexp_refused = s == VideoExportReport::State::Failed;
    held_end = VideoExportReport{};
    held_end->state = s;
    held_end->path = vexp.path;
    held_end->error = error;
  }
  bool video_place_open = false;                        // [3.7 P-GALERI2] Tekrarlar is on the screen
  std::optional<VideoExportReport> held_end;            // handed to on_video_export by the next tick
  void video_cancel() {   // the running job, or the one that still waits
    if (vexp_held) video_held_end(VideoExportReport::State::Cancelled, "");
    else req.cancel_video_export = true;
  }
  // iOS: the file is whole and the share sheet was asked for; Android: it is in the gallery already
  void video_finished(const VideoExportReport& r) {
    if (!r.uri.empty()) vexp_place = VideoPlace::Gallery;
    else if (cfg.video_shelf && !cfg.video_shelf->direct()) {
      std::error_code ec;
      const auto n = fs::file_size(fs::u8path(r.path), ec);
      video_waits(r.path, ec ? 0 : int64_t(n));   // [3.7 P-GALERI2]
      vhome.finished(r.path);
    }
    if (vexp_place != VideoPlace::None) video_place_event(r.path, vexp_place, "");
  }
  void video_place_event(const std::string& path, VideoPlace p, const std::string& error) {
    event("replay_video_place", "{\"name\":" + jstr(fs::u8path(path).filename().u8string()) + ",\"place\":" + jstr(to_string(p)) + ",\"error\":" + jstr(error) + "}");
  }
  // [3.7 P-GALERI2] Settings::videos_waiting: on the disk before the app can be ended; `bytes` < 0 = the video has its place, or there is none
  void video_waits(const std::string& path, int64_t bytes) {
    const std::string key = fs::u8path(path).filename().u8string() + ":";
    auto& w = settings.videos_waiting;
    if (bytes < 0 && w.empty()) return;
    w.erase(std::remove_if(w.begin(), w.end(), [&](const std::string& x) { return x.compare(0, key.size(), key) == 0; }), w.end());
    if (bytes >= 0) w.push_back(key + std::to_string(bytes));
    save_now();
  }
  // at the start: the app's own finished videos that still lie in the clips folder go to Photos if that is allowed already. Not asked yet: they
  // wait for a later start; refused: Files is their place. A file that was renamed, changed or put there by the player is not on the list
  void videos_left() {
    if (!cfg.video_shelf || shelf_direct() || settings.videos_waiting.empty()) return;
    const VideoShelf::Access a = cfg.video_shelf->access();
    std::vector<std::string> keep;
    for (const std::string& e : settings.videos_waiting) {
      const size_t c = e.rfind(':');
      const std::string name = e.substr(0, c);
      if (c == std::string::npos || !replay::clip::file_name_ok(name)) continue;
      const fs::path p = clip_folder() / fs::u8path(name);
      std::error_code ec;
      if (fs::symlink_status(p, ec).type() != fs::file_type::regular) continue;
      const auto n = fs::file_size(p, ec);
      const std::string want = e.substr(c + 1);
      if (ec || n == 0 || (want != "0" && want != std::to_string(n))) continue;
      if (a == VideoShelf::Access::Refused) continue;
      keep.push_back(e);
      if (a == VideoShelf::Access::Granted) vhome.leftover(p.u8string());
    }
    event("videos_left", "{\"noted\":" + std::to_string(settings.videos_waiting.size()) + ",\"waiting\":" + std::to_string(keep.size()) + "}");
    settings.videos_waiting = std::move(keep);
    auto& told = settings.videos_told;   // [3.7 P-CILA4] of the ones that still wait
    told.erase(std::remove_if(told.begin(), told.end(), [&](const std::string& n) {
      return std::none_of(settings.videos_waiting.begin(), settings.videos_waiting.end(), [&](const std::string& e) { return e.compare(0, n.size() + 1, n + ":") == 0; });
    }), told.end());
    save_now();
  }
  // [3.7 P-CILA3] the same while the app runs: the permission was given now, or Photos failed a while ago (GAL-7, REV-GAL2-1). The list stays as it
  // is; a video that is being made or moved is not touched
  bool photos_ok = false;           // the permission at the last look
  double photos_look = 0;           // the next look
  double photos_again = -1;         // when a video Photos failed at is tried again (-1: none is)
  double photos_wait = 60;          // ... doubled every time, at most a quarter of an hour
  void videos_again() {
    if (shelf_direct() || settings.videos_waiting.empty() || now() < photos_look) return;
    photos_look = now() + 1.0;
    const bool ok = cfg.video_shelf->access() == VideoShelf::Access::Granted;
    const bool given = ok && !photos_ok;
    photos_ok = ok;
    if (!given && (!ok || photos_again < 0 || now() < photos_again)) return;
    photos_again = -1;
    int n = 0;
    for (const std::string& e : settings.videos_waiting) {
      const size_t c = e.rfind(':');
      const std::string name = e.substr(0, c), want = c == std::string::npos ? std::string("0") : e.substr(c + 1);
      if (want == "0" || !replay::clip::file_name_ok(name)) continue;   // 0: not known to be whole
      const std::string p = (clip_folder() / fs::u8path(name)).u8string();
      std::error_code ec;
      if (vhome.pending(p) || fs::symlink_status(fs::u8path(p), ec).type() != fs::file_type::regular) continue;
      if (std::to_string(fs::file_size(fs::u8path(p), ec)) != want || ec) continue;
      vhome.leftover(p);
      ++n;
    }
    if (n > 0) event("videos_again", "{\"count\":" + std::to_string(n) + "}");
  }
  UiText video_place_text(VideoPlace p) const {
    return p == VideoPlace::Gallery ? str::video_in_gallery() : p == VideoPlace::Photos ? str::video_in_photos() : str::video_in_files(kAppTitle);
  }
  void video_home_tick() {
    if (!cfg.video_shelf) return;
    if (vexp_held) {
      const VideoHome::Start a = vhome.start_answer(cfg.video_shelf.get());
      if (a == VideoHome::Start::Go) {
        req.start_video_export = std::move(*vexp_held);
        vexp_held.reset();
      } else if (a == VideoHome::Start::Refused) {
        video_held_end(VideoExportReport::State::Failed, "no access to the gallery");
      }
    }
    if (const bool here = state == AppState::Replays; here != video_place_open) {   // [3.7 P-GALERI2]
      video_place_open = here;
      if (here) cfg.video_shelf->opened();
    }
    if (state == AppState::Replays)   // [3.7 P-CILA4] (GAL-6) older videos that wait for space: the known message says how much
      if (const int64_t n = cfg.video_shelf->take_short(); n > 0) {
        toast(str::video_no_space(uint64_t(n)), ToastKind::Warn);
        toasts.back().wrap = true;
        event("replay_videos_short", "{\"missing\":" + std::to_string(n) + "}");
      }
    // [3.7 P-CILA4] (GAL-2) the twin kept for the card's «Paylaş» goes with the card
    if (!vexp_twin.empty() && !(vexp.state == VideoExportReport::State::Done && vexp.path == vexp_twin_of) && !cfg.video_shelf->sharing()) {
      cfg.video_shelf->let_go(vexp_twin);
      vexp_twin.clear();
      vexp_twin_of.clear();
    }
    videos_again();
    VideoHome::End e;
    if (vhome.tick(cfg.video_shelf.get(), &e)) {
      const bool card = vexp.state == VideoExportReport::State::Done && vexp.path == e.path;
      if (std::string twin = vhome.take_kept(); !twin.empty()) {   // [3.7 P-CILA4]
        if (card && e.place == VideoPlace::Photos && vexp_twin.empty()) vexp_twin = std::move(twin), vexp_twin_of = e.path;
        else cfg.video_shelf->let_go(twin);
      }
      const std::string name = fs::u8path(e.path).filename().u8string();
      auto& told = settings.videos_told;
      if (!e.again) {
        told.erase(std::remove(told.begin(), told.end(), name), told.end());   // (saved by video_waits)
        video_waits(e.path, -1);   // [3.7 P-GALERI2]
        photos_wait = 60;
      } else {   // [3.7 P-CILA3] Photos failed: the video is in Files meanwhile and stays on the list
        photos_ok = true;
        photos_again = now() + photos_wait;
        photos_wait = std::min(photos_wait * 2, 900.0);
        // [3.7 P-CILA4] (REV-CILA3-1) said once per video, also over the app's starts
        const bool said = std::find(told.begin(), told.end(), name) != told.end();
        if (!said) {
          told.push_back(name);
          save_now();
        }
        if (e.old && said) {   // not said a second time
          log("[video] Photos failed again: " + e.error);
          return;
        }
      }
      if (card) vexp_place = e.place;
      if (!card || state != AppState::Replays) {   // its card is gone: a toast says it
        toast(video_place_text(e.place), ToastKind::Good);
        toasts.back().wrap = true;
      }
      if (!e.error.empty()) log("[video] stays in Files: " + e.error);
      video_place_event(e.path, e.place, e.error);
    }
    if (const int n = cfg.video_shelf->take_moved(); n > 0) {
      toast(str::videos_moved(), ToastKind::Good);
      toasts.back().wrap = true;
      event("replay_videos_moved", "{\"count\":" + std::to_string(n) + "}");
    }
  }
  // the card's file can be handed to another app: not while it moves into Photos, nor from there (the app may only add to Photos)
  // [3.7 P-CILA4] unless its twin was kept for that (VideoShelf::keep)
  std::string vexp_twin, vexp_twin_of;
  bool video_can_share() const { return (vexp_place != VideoPlace::Photos || (!vexp_twin.empty() && vexp_twin_of == vexp.path)) && !vhome.pending(vexp.path); }
  // [3.7 P-TELEFON] the disk before a whole replay's video, [3.7 P-CILA3] and before the marked moments' (up to many minutes) and the «Maç özeti»
  // (every platform): its estimated size, 15 % for a slowed game and the encoder, and 100 MB for everything else the device writes. False = not
  // started, the toast says how much is missing; nothing was removed or ended for it. An unknown disk is not refused
  bool video_space_ok(const VideoExportRequest& r, const fs::path& folder, const std::string& path, const char* failed) {
    const std::string dir = shelf_direct() && !cfg.video_shelf->space_dir().empty() ? cfg.video_shelf->space_dir() : folder.u8string();
    const double s = r.total_ms / 1000.0;
    const bool whole = !r.clip.on, captions = r.clip.summary || r.clip.spiker.box || (!r.clip.parts.empty() && !r.clip.parts.front().captions.empty());
    const double need = video_file_mb(video_fit(video_picture(whole, r.filter, r.framed, captions, r.high), s, whole ? r.max_bytes : 0), whole, s) * 1e6 * 1.15 + 100e6;
    int64_t have = -1;
    if (cfg.free_space) {
      have = cfg.free_space(dir);
    } else {
      std::error_code ec;
      const fs::space_info si = fs::space(fs::u8path(dir), ec);
      if (!ec && si.available != static_cast<std::uintmax_t>(-1)) have = int64_t(std::min<uint64_t>(si.available, uint64_t(INT64_MAX)));
    }
    if (have < 0 || double(have) >= need) return true;
    toast(str::video_no_space(uint64_t(need - double(have))), ToastKind::Warn);
    toasts.back().wrap = true;
    event(failed, "{\"path\":" + jstr(path) + ",\"error\":\"no space\",\"need\":" + std::to_string(int64_t(need)) + ",\"free\":" + std::to_string(have) + "}");
    return false;
  }
  // [3.7 P-TELEFON] a phone's whole video: a name the share providers take (clip_window.h file_name_ok), with its own ending
  static constexpr const char* kWholeEnd = "-tum-mac";
  static std::string whole_video_stem(const std::string& replay_stem) {
    std::string s;
    for (char ch : replay_stem) {   // as moments::file_name
      const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
      s += ok ? ch : '-';
      if (s.size() >= 96) break;
    }
    return s + kWholeEnd;
  }
  // [3.7 P-TELEFON, P-GALERI] at the app's start: the half file of a video the system killed the app in (<name>.part.mp4) goes. A finished video
  // is never deleted: on iOS it is in the Files app, on Android the shelf moves what older builds kept in the app's folder to the gallery
  void videos_tidy() {
    if (!is_mobile_os(os())) return;
    std::error_code ec;
    std::vector<fs::path> gone;
    for (fs::directory_iterator it(clip_folder(), ec), end; !ec && it != end; it.increment(ec)) {
      const std::string n = it->path().filename().u8string();
      constexpr size_t kPart = 9;   // ".part.mp4"
      if (n.size() > kPart && n.compare(n.size() - kPart, kPart, ".part.mp4") == 0 && replay::clip::file_name_ok(n.substr(0, n.size() - kPart) + ".mp4"))
        gone.push_back(it->path());
    }
    for (const fs::path& p : gone) fs::remove(p, ec);
    if (!gone.empty()) event("videos_tidy", "{\"removed\":" + std::to_string(gone.size()) + "}");
    if (cfg.video_shelf) cfg.video_shelf->tidy(clip_folder().u8string());
    videos_left();   // [3.7 P-GALERI2]
  }
  // [3.7 P-TELEFON] ms per second of video on this phone: measured, else a careful guess (22 Dec 2026, summaries at Normal / Yüksek framed:
  // iPhone 15 2.1 / 3.4 s, iPad Air M3 1.9 / 3.1 s; no Android phone was measured)
  std::array<int, 4> video_costs() const {
    if (!is_mobile_os(os())) return {};
    std::array<int, 4> c = os() == Os::IOS ? std::array<int, 4>{2500, 2000, 4000, 3000} : std::array<int, 4>{4000, 3000, 8000, 6000};
    for (size_t i = 0; i < c.size(); ++i)
      if (settings.video_cost[i] > 0) c[i] = settings.video_cost[i];
    return c;
  }
  // a finished video of 20 s or more says how fast this phone is; a whole replay's number is the better one: a film's only fills a gap
  void video_cost_note(const VideoExportReport& r) {
    if (!is_mobile_os(os()) || r.lowered || r.video_s < 20 || r.elapsed_s <= 0 || vexp_cost >= settings.video_cost.size()) return;
    int& c = settings.video_cost[vexp_cost];
    if (!vexp_phone && c > 0) return;
    c = int(std::clamp(r.elapsed_s * 1000.0 / r.video_s, 1.0, 60000.0));
    save_now();
  }
  // [3.7 P-ANLAR] what a video or a clip is made from: a device recording, or a stored server replay (its file link, a Party rebuild)
  struct ExportFile {
    std::shared_ptr<replay::ReaderSource> src;   // a device recording
    srep::FileHead head;                         // a server replay
    std::string title, stem;                     // the card's line, the .mp4's name
    uint32_t total_ms = 0;
  };
  bool export_file(const std::string& path, VideoExportRequest* r, ExportFile* x, std::string* err) {
    std::string name = utf8::trim(settings.player_name);
    if (name.empty()) name = "Bomber1";
    r->cfg = base_session(0, name);
    if (auto e = env("BLT2_ROOM_ENGINE")) {   // the gates' engine hook, as for a played replay
      if (*e == "interp") r->cfg.engine = session::EngineChoice::Interp;
      else if (*e == "jit") r->cfg.engine = session::EngineChoice::Jit;
    }
    if (server_file_path(path)) {
      if (!srv_available() || !read_server_file(path, &x->head, err) || !server_file_plays(x->head)) {
        if (err->empty()) *err = "incompatible";
        return false;
      }
      r->server = true;
      r->spect = server_file_link(path, x->head.sim);
      r->cfg.kind = session::SessionKind::Party;
      const int64_t at = x->head.created_unix;
      x->stem = fs::u8path(replay::file_name_for(at, UiText("Sunucu", "Server").get(lang()), replay::local_tz_offset(at))).stem().u8string();
      x->title = replay::when_text(at, lang()) + " \xC2\xB7 " + UiText("Sunucu", "Server").get(lang());
      x->total_ms = uint32_t(std::min<uint64_t>(x->head.duration_ms, 0xFFFFFFFFu));
      return true;
    }
    x->src = std::make_shared<replay::ReaderSource>();
    if (!x->src->open(path, err)) return false;
    r->cfg.kind = session::SessionKind::Replay;
    r->cfg.replay_source = x->src;
    r->cfg.auto_battle_walk = false;
    x->stem = fs::u8path(path).stem().u8string();
    x->title = replay::when_text(x->src->header().created_unix, lang()) + " \xC2\xB7 " + replay_title_name(x->src->header(), lang());
    x->total_ms = x->src->total_ms();
    return true;
  }
  // the settings window's choice («Videoya çevir» and, [3.7 P-ANLAR], «Paylaş») into the request; filter and frame are remembered (one choice
  // for both windows), the sound is this video's only. 0 = Filtresiz, no frame
  // [3.7 P-VIDEO2] what the device's encoder takes at «Yüksek»: bit 0 framed, bit 1 bare (`whole` = «Videoya çevir», else the clips)
  int video_high_bits(bool whole) const {
    const int b = cfg.video_high ? cfg.video_high() : kVideoHighAll;
    if (is_mobile_os(os())) whole = false;   // [3.7 P-TELEFON] the same H.264 encoder and sizes as the clips
    return (whole ? b >> 2 : b) & 3;
  }
  void export_choice(VideoExportRequest* r, int value, const ExportFile& x, bool whole) {
    if ((value & kVideoExportDialog) == 0) return;
    const int fi = value & 0x0F;
    r->filter = fi < kDisplayFilterCount ? static_cast<DisplayFilter>(fi) : DisplayFilter::Standard;
    r->framed = (value & kVideoExportFramed) != 0;
    r->music = video_export_music(value);   // [3.5 VIDEO-SES] this video only: not remembered, not the device's sliders
    r->effects = video_export_effects(value);
    const bool high = (value & kVideoExportHigh) != 0;   // [3.7 P-VIDEO2]
    r->high = high && (video_high_bits(whole) & (r->framed ? 1 : 2)) != 0;
    if (settings.video_filter != to_string(r->filter) || settings.video_framed != r->framed || settings.video_high != high) {
      settings.video_filter = to_string(r->filter);
      settings.video_framed = r->framed;
      settings.video_high = high;
      save_now();
    }
    if (r->framed) {
      r->text = x.src ? video_frame_text(*x.src) : video_frame_text(x.head);
      if (!x.src) {
        srep::Points pts;
        if (points_beside(r->spect.file_path, &pts, nullptr, nullptr) && points_whole(r->spect.file_path, pts, x.head.ds_epoch)) r->text.rounds = int(pts.entries.size());
      }
      r->fonts_dir = (cfg.assets_dir.empty() ? std::string("fonts") : cfg.assets_dir + "/fonts");
    }
  }
  // [3.7 P-ANLAR] a server replay's: who sat where from the file's header (no room name in it)
  VideoFrameText video_frame_text(const srep::FileHead& h) const {
    VideoFrameText t = video_frame_labels();
    t.room = UiText("Sunucu", "Server").get(lang());
    t.replay_line = UiText("Tekrar", "Replay").get(lang()) + " \xC2\xB7 " + replay::when_text(h.created_unix, lang());
    t.seat_map = !h.players.empty();
    for (const srep::Player& p : h.players)
      if (p.aid >= 0 && p.aid < kMaxPlayers) t.names[size_t(p.aid)] = p.name;
    return t;
  }
  // [3.5 VIDEO-CERCEVE] the A1 frame's texts (proposals: docs/v35/VIDEO-CERCEVE.md) and who sat where, as the replay player's
  // list names them (the seat map of the recording, a seated entry without a name taking its slot's header name; an older
  // file: the header's players by slot)
  VideoFrameText video_frame_labels() const {
    const Lang l = lang();
    const auto T = [l](const char* tr, const char* en) { return std::string(l == Lang::Tr ? tr : en); };
    VideoFrameText t;
    t.players = T("Oyuncular", "Players");
    t.room_label = T("Oda", "Room");
    t.round_label = T("Tur", "Round");
    t.clock_label = T("S\xC3\xBCre", "Time");
    t.eliminated = T("elendi", "out");
    t.mode_battle = T("Sava\xC5\x9F", "Battle");
    t.mode_teams = T("Tak\xC4\xB1m sava\xC5\x9F\xC4\xB1", "Team battle");
    t.mode_key = T("Anahtar oyunu", "Key game");
    t.players_fmt = T("{n} oyuncu", "{n} players");
    t.cpu = "CPU";
    return t;
  }
  // [3.7 P-CILA4] (K-5) the captions' names: with the match's seat map a seat nobody of the room holds is a computer bomber
  static std::array<std::string, kMaxPlayers> caption_seats(const VideoFrameText& t) {
    std::array<std::string, kMaxPlayers> n = t.names;
    if (t.seat_map)
      for (std::string& s : n)
        if (s.empty()) s = t.cpu;
    return n;
  }
  VideoFrameText video_frame_text(const replay::ReaderSource& src) const {
    const Lang l = lang();
    const auto T = [l](const char* tr, const char* en) { return std::string(l == Lang::Tr ? tr : en); };
    VideoFrameText t = video_frame_labels();
    const replay::ReplayHeader& h = src.header();
    t.room = replay_title_name(h, l);
    t.replay_line = T("Tekrar", "Replay") + " \xC2\xB7 " + replay::when_text(h.created_unix, l);
    t.rounds = src.rounds();
    const std::vector<replay::SeatEntry> fs = src.seats();
    if (!fs.empty()) {
      t.seat_map = true;
      for (const replay::SeatEntry& e : fs) {
        if (e.aid >= kMaxPlayers) continue;
        std::string n = e.name;
        if (n.empty())
          for (const replay::ReplayPlayer& pl : h.players)
            if (pl.slot == e.slot) n = pl.name;
        t.names[e.aid] = n;
      }
    } else {
      for (const replay::ReplayPlayer& pl : h.players)
        if (pl.slot >= 0 && pl.slot < kMaxPlayers) t.names[size_t(pl.slot)] = pl.name;
    }
    return t;
  }
  void export_cancel() {
    if (vexp.state == VideoExportReport::State::Running) video_cancel();
    if (vexp.state == VideoExportReport::State::Running && vexp_clip) clip_cancel_user = true;   // [3.7 P-KLIP] the replay resumes
  }
  void export_close() {
    if (vexp.state != VideoExportReport::State::Done && vexp.state != VideoExportReport::State::Failed) return;
    vexp = VideoExportReport{};
    vexp_title.clear();
    if (vexp_clip) clip_forget();
    vexp_phone = false;   // [3.7 P-TELEFON]
    event("replay_export_closed", "{}");
  }

  // ---------------------------------------------------------------- [3.7 P-ANALIZ] «Analiz» (docs/v37/P-ANALIZ.md; ruling 375)
  // A row's «Analiz» (device replays and downloaded server replays): the host's job plays the whole file headless as fast as the
  // machine runs (host/desktop/analysis_job.h), the highlight detector reads the Maç Karnesi of every step, and the result goes to
  // <data>/replay_analysis/<content>.hla. Opening the replay later shows the complete «Öne çıkan anlar» at once (every round, also a
  // server replay from its first second), with the talk stars (analysis.h). One job at a time; the emulator is single, so it is
  // refused in a room or during a session, and a session started meanwhile cancels it (begin_session).
  bool analysis_offered() const { return cfg.replay_analysis && cfg.replay_playback && !analysis_dir().empty(); }
  bool analysis_refused(const std::string& target) {
    analysis_auto_yield("analyse");   // [3.7 P-OZET] the player's own «Analiz» comes first
    const auto failed = [&](const char* why) {
      event("replay_analysis_failed", "{\"target\":" + jstr(target) + ",\"error\":" + jstr(why) + "}");
      return true;
    };
    if (!analysis_offered()) {
      toast(str::analysis_cannot(), ToastKind::Warn);
      return failed("not available");
    }
    if (ana.state == AnalysisReport::State::Running || vexp.state == VideoExportReport::State::Running || speed_running()) {
      toast(vexp.state == VideoExportReport::State::Running ? str::video_busy() : str::analysis_busy());
      return failed("busy");
    }
    if (session_active || in_lobby() || (sp.on && sp.lobby)) {   // the job owns the emulator while it runs: a room's match could not start
      toast(str::analysis_leave_room(), ToastKind::Warn);
      return failed("in a room");
    }
    if (setup_blocks("replay")) return failed("setup");
    return false;
  }
  // the rows' mark: a file is hashed once per (path, size), and only when a stored result is of a replay of its size
  bool analysed_cached(const std::string& path, uint64_t size) const {
    if (!analysis_offered() || path.empty()) return false;
    auto it = ana_known.find(path);
    if (it != ana_known.end() && it->second.first == size) return it->second.second;
    if (ana_known.size() > 512) ana_known.clear();
    bool yes = false;
    const std::string dir = analysis_dir();
    if (!ana_sizes) ana_sizes = replay::hl::analysis_sizes(dir);
    if (std::find(ana_sizes->begin(), ana_sizes->end(), size) != ana_sizes->end()) {
      std::error_code ec;
      const std::string content = replay::replay_content_id(path);
      // [3.7 P-ANLAR] a result this build reads, not just a file: one of an older analysis version is "not analysed"
      replay::hl::AnalysisResult ar;
      std::string why;
      yes = !content.empty() && fs::exists(fs::u8path(replay::hl::analysis_path(dir, content)), ec) &&
            replay::hl::analysis_load(dir, content, size, &ar, &why) &&
            ar.version >= replay::hl::kAnalysisVersionFull;   // [3.7 P-VIDEO2] an older one still gives its list; «Analiz» is offered again
    }
    ana_known[path] = {size, yes};
    return yes;
  }
  void analysis_begin(AnalysisRequest r, bool server, const std::string& target, const std::string& file, const std::string& title) {
    ana = AnalysisReport{};
    ana.state = AnalysisReport::State::Running;
    ana_server = server;
    ana_target = target;
    ana_file = file;
    ana_title = title;
    ana_rounds = r.rounds;
    ana_moments = ana_stars = 0;
    vexp = VideoExportReport{};   // one card at a time (a finished video card goes)
    vexp_title.clear();
    event("replay_analysis", "{\"target\":" + jstr(target) + ",\"server\":" + (server ? "true" : "false") + ",\"content\":" +
                                 jstr(r.content) + ",\"total_ms\":" + std::to_string(r.total_ms) + ",\"rounds\":" + std::to_string(r.rounds) + "}");
    req.start_analysis = std::move(r);
  }
  AnalysisRequest analysis_request_base(const std::string& file) const {
    AnalysisRequest r;
    std::string name = utf8::trim(settings.player_name);
    if (name.empty()) name = "Bomber1";
    r.cfg = base_session(0, name);
    if (auto e = env("BLT2_ROOM_ENGINE")) {   // the gates' engine hook, as for a played replay
      if (*e == "interp") r.cfg.engine = session::EngineChoice::Interp;
      else if (*e == "jit") r.cfg.engine = session::EngineChoice::Jit;
    }
    r.out_dir = analysis_dir();
    std::error_code ec;
    r.replay_size = uint64_t(fs::file_size(fs::u8path(file), ec));
    r.content = replay::replay_content_id(file);
    return r;
  }
  // [3.7 Q-TELEFON3] (REV-CILA4-1) the file that is being analysed by itself: its row says so
  bool analysis_auto_of(const std::string& path) const {
    return ana_auto && ana.state == AnalysisReport::State::Running && fs::u8path(ana_file) == fs::u8path(path);
  }
  // ... and «Analiz» on it shows the running job with its card, it does not begin again (true: shown). From here on it is the player's own:
  // İptal, the result's card, and no quiet second try after it had to go
  bool analysis_show_auto(const std::string& path, const std::string& target, const std::string& title) {
    if (!analysis_auto_of(path)) return false;
    ana_auto = false;
    ana_target = target;
    if (!title.empty()) ana_title = title;
    vexp = VideoExportReport{};   // one card at a time, as analysis_begin
    vexp_title.clear();
    clear_problem();
    event("replay_analysis_shown", "{\"target\":" + jstr(target) + "}");
    return true;
  }
  void analyse_replay(const std::string& path) {
    if (server_file_path(path)) {   // [3.7 P-ANLAR] a kept server replay
      std::string title;
      for (const KeptReplay& k : klist)
        if (k.path == path) title = replay::when_text(k.head.created_unix, lang()) + " \xC2\xB7 " + UiText("Sunucu", "Server").get(lang());
      analyse_server_file(path, std::string(), title);
      return;
    }
    if (analysis_show_auto(path, path, std::string()) || analysis_refused(path)) return;   // [3.7 Q-TELEFON3]
    replay::ReplayStore* st = store();
    if (st && st->info(path).compat != replay::ReplayCompat::Ok) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      event("replay_analysis_failed", "{\"target\":" + jstr(path) + ",\"error\":\"incompatible\"}");
      return;
    }
    auto src = std::make_shared<replay::ReaderSource>();
    std::string err;
    if (!src->open(path, &err) || src->header().room_kind == "single") {   // a single-player file has no card: no list
      toast(err.empty() ? str::analysis_cannot() : str::replay_open_failed(), ToastKind::Warn);
      if (!err.empty()) log("[replay] " + path + ": " + err);
      event("replay_analysis_failed", "{\"target\":" + jstr(path) + ",\"error\":" + jstr(err.empty() ? std::string("single player") : err) + "}");
      return;
    }
    clear_problem();
    AnalysisRequest r = analysis_request_base(path);
    if (r.content.empty()) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      event("replay_analysis_failed", "{\"target\":" + jstr(path) + ",\"error\":\"unreadable\"}");
      return;
    }
    r.cfg.kind = session::SessionKind::Replay;
    r.cfg.replay_source = src;
    r.cfg.auto_battle_walk = false;
    r.total_ms = src->total_ms();
    r.rounds = int(src->rounds());
    if (st) st->set_active(path);   // not pruned while the job reads it
    const replay::ReplayHeader& h = src->header();
    analysis_begin(std::move(r), false, path, path, replay::when_text(h.created_unix, lang()) + " \xC2\xB7 " + replay_title_name(h, lang()));
  }
  // the job of a stored server replay whose header is read and checked
  AnalysisRequest server_analysis(const std::string& path, const srep::FileHead& fh) {
    AnalysisRequest r = analysis_request_base(path);
    r.server = true;
    r.cfg.kind = session::SessionKind::Party;
    r.spect = server_file_link(path, fh.sim);
    r.total_ms = uint32_t(std::min<uint64_t>(fh.duration_ms, 0xFFFFFFFFu));
    if (srep::Cache* c = srv_home(fh.id)) c->touch(fh.id);   // the newest: not evicted while the job reads it
    // [3.7 P-ANLAR] a replay without round points this build can use gets them from this playback; [3.7 P-CILA4] so does one that has only the
    // first rounds' (a view that was left early made them)
    srep::Points pts;
    std::string stat;
    const bool have = points_beside(path, &pts, nullptr, &stat) && !points_refused.count(fh.id) && (stat == cfg.static_identity || same_sim(fh.sim));
    const bool whole = have && points_whole(path, pts, fh.ds_epoch);
    if (whole) r.rounds = int(pts.entries.size());
    const fs::path p = fs::u8path(path);
    if (durum_on() && !whole && p.extension().u8string() == ".b5r" && p.stem().u8string() == fh.id) {
      r.points_path = (p.parent_path() / (fh.id + ".b5p")).u8string();
      r.points_id = fh.id;
      r.points_have = have ? pts.entries.size() : 0;
    }
    return r;
  }
  // a cached server replay (<root>/server_replays/<id>.b5r; the automation verb gives the path, the board the id)
  void analyse_server_file(const std::string& path, const std::string& id, const std::string& title) {
    if (analysis_show_auto(path, id.empty() ? path : id, title) || analysis_refused(id.empty() ? path : id)) return;   // [3.7 Q-TELEFON3]
    srep::FileHead fh;
    std::string why;
    if (!read_server_file(path, &fh, &why) || !spect_available()) {
      toast(str::analysis_cannot(), ToastKind::Warn);
      event("replay_analysis_failed", "{\"target\":" + jstr(id.empty() ? path : id) + ",\"error\":" + jstr(why.empty() ? std::string("unplayable") : why) + "}");
      return;
    }
    clear_problem();
    analysis_begin(server_analysis(path, fh), true, id.empty() ? path : id, path, title);
  }
  void analyse_server(const std::string& id) {
    srep::Cache* c = srv_home(id);
    const srep::Item* it = srv_find(id);
    if (!c || !c->has(id)) {
      toast(str::analysis_cannot(), ToastKind::Warn);
      event("replay_analysis_failed", "{\"target\":" + jstr(id) + ",\"error\":\"not downloaded\"}");
      return;
    }
    std::string title;
    if (it) {
      title = replay::when_text(it->created_unix, lang());
      std::string names;
      for (const srep::Player& p : it->players) names += (names.empty() ? "" : ", ") + p.name;
      if (!names.empty()) title += " \xC2\xB7 " + names;
    }
    analyse_server_file(c->path_of(id), id, title);
  }
  // [3.7 P-CILA4] (PA-6) «Analiz» in the list's card of the replay being watched: the playback ends, the analysis takes the emulator, its card is up
  void analyse_watched() {
    const bool device = play && session_active && match_kind == MatchKind::Replay, server = !device && spect_file_view();
    if ((!device && !server) || !analysis_offered()) return;
    if (vexp.state == VideoExportReport::State::Running) {
      toast(str::video_busy());
      return;
    }
    const std::string path = device ? play_path : sp.file_path, title = su.room_name;
    if (device) {
      end_session(false);
      analyse_replay(path);
      return;
    }
    spect_user_stop();
    // [3.7 Q-TELEFON3] (REV-CILA4-2) the card is on both tabs; behind it the one that lists the replay: a kept one is on both, so the tab it was
    // opened from stays; one that is only in the cache is on "Sunucu"
    const std::string id = fs::u8path(path).stem().u8string();
    const srep::Cache *k = srv_kept(), *c = srv_cache();
    if (!sr.tab && srep::id_valid(id) && !(k && k->has(id)) && c && c->has(id)) srv_tab(true);
    analyse_server_file(path, std::string(), title);
  }
  void analysis_cancel() {
    if (ana.state == AnalysisReport::State::Running) req.cancel_analysis = true;
  }
  // the running analysis goes at once, with a toast and no card: a session starts ("session", begin_session), or [3.7 P-CILA2 PA-R1]
  // a room's lobby is up ("lobby") or a watcher's / returning / seat-taking registration runs ("watch") (analysis_room_tick). The host
  // stops the job (AppRequests::cancel_analysis); on_analysis hears nothing of it any more
  void analysis_drop(const char* why) {
    if (analysis_auto_yield(why)) return;   // [3.7 P-OZET] the automatic one goes without a toast and waits again
    req.cancel_analysis = true;
    if (replay::ReplayStore* st = ana_server ? nullptr : store()) st->release(ana_file);
    ana = AnalysisReport{};
    toast(str::analysis_cancelled());
    event("replay_analysis_end", std::string("{\"state\":\"cancelled\",\"why\":\"") + why + "\"}");
  }
  // [3.7 P-CILA2 PA-R1] (reviewer of P-ANALIZ, by reading the code) entering a room's lobby left the job running until the match: on the
  // Switch it shares core 2 with the voice and the in-app LAN server. Every way into a lobby ends in one of these two states (created,
  // joined, LAN, a re-homed room, a Party room: the lobby's snapshot; watching, returning to a game, taking a seat: the registration),
  // so they are checked every frame, after the lobby's events
  void analysis_room_tick() {
    if (ana.state != AnalysisReport::State::Running) return;
    if (in_lobby()) analysis_drop("lobby");
    else if (sp.on && sp.lobby) analysis_drop("watch");
  }
  void analysis_close() {
    if (ana.state != AnalysisReport::State::Done && ana.state != AnalysisReport::State::Failed) return;
    ana = AnalysisReport{};
    event("replay_analysis_closed", "{}");
  }
  // [3.7 P-ANLAR] a stored server replay of this build's simulation, or of a checked older build's (sim_older.h): states made from it by
  // either build are the same game's, so its round points may be given this build's names (srep::point_for_build)
  bool same_sim(const std::string& sim8) const { return sim8.size() == 16 && (sim8 == own_sim8() || !older_sim_watch(sim8).empty()); }
  // the round points beside a stored server replay (<id>.b5r -> <id>.b5p), checked; *stat = the build they name (its static identity)
  bool points_beside(const std::string& path, srep::Points* pts, std::vector<uint8_t>* bytes, std::string* stat) {
    const fs::path p = fs::u8path(path);
    const std::string id = p.stem().u8string();
    if (p.extension().u8string() != ".b5r" || !srep::id_valid(id)) return false;
    const fs::path pp = p.parent_path() / fs::u8path(id + ".b5p");
    std::error_code ec;
    const auto n = fs::file_size(pp, ec);
    if (ec || n > srep::kPointsMax) return false;
    std::ifstream f(pp, std::ios::binary);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string why;
    if (!srep::parse_points(b, id, pts, &why)) {
      log("[srep] the round points beside the replay were refused: " + why);
      return false;
    }
    if (stat) *stat = srep::point_static(&b[pts->entries[0].offset], pts->entries[0].len);
    if (bytes) *bytes = std::move(b);
    return true;
  }
  // the talk markers beside a cached server replay (<id>.b5t), checked
  bool talk_beside(const std::string& path, srep::Talk* talk) {
    const fs::path p = fs::u8path(path);
    const std::string id = p.stem().u8string();
    if (p.extension().u8string() != ".b5r" || !srep::id_valid(id)) return false;
    const fs::path tp = p.parent_path() / (id + ".b5t");
    std::error_code ec;
    const auto n = fs::file_size(tp, ec);
    if (ec || n == 0 || n > srep::kTalkMax) return false;
    std::ifstream f(tp, std::ios::binary);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string why;
    return srep::parse_talk(b, id, talk, &why);
  }
  // the list a stored result gives (what the replay player will show): its rows as JSON; *moments / *stars counted
  std::string analysis_rows(const std::string& file, bool server, int* moments, int* stars) {
    replay::hl::AnalysisResult ar;
    if (!analysis_of(file, &ar)) return "null";
    replay::hl::Playback pb;
    if (server) {
      srep::Talk talk;
      const bool have = talk_beside(file, &talk);
      srep::Points pts;
      bool have_pts = false;
      have_pts = points_beside(file, &pts, nullptr, nullptr);
      pts.ds_epoch = ar.end.epoch;   // [3.7 P-ANLAR] the room's session, as hl_open_server
      pb.open_server(have_pts ? &pts : nullptr, have ? &talk : nullptr, &ar);
    } else {
      replay::ReaderSource src;
      std::string err;
      if (!src.open(file, &err)) return "null";
      pb.open_device(src, &ar);
    }
    if (moments) *moments = int(pb.rows().size());
    if (stars) {
      *stars = 0;
      for (const replay::hl::Row& r : pb.rows()) *stars += r.star ? 1 : 0;
    }
    return pb.rows_json();
  }

  // ---------------------------------------------------------------- [3.7 P-KLIP] the replay player's «Klip» (docs/v37/P-KLIP.md)
  // The moment being watched (the set consumed last) gives the window (app/replay/clip_window.h: 10 s before, 5 s after); the host's
  // export job plays the file again headless in clip mode and encodes only that window (H.264 + AAC, host::make_clip_writer). The
  // emulator is single, so the playback ends first (back to Tekrarlar, where the clip card takes the rows' place); «Tekrara dön»
  // plays the file again, paused at the moment. Phones hand the finished file to the system's share sheet, desktops open its folder,
  // both once by themselves when it is done and again from the card's button. [3.7 P-ANLAR] «Paylaş» first opens the settings window of
  // «Videoya çevir» (ui/replay/replay_highlights.cpp), and stored server replays have it too.
  bool clip_offered() const { return cfg.clip_export && cfg.replay_playback; }
  fs::path clip_folder() const {
    if (!cfg.clip_dir.empty()) return fs::u8path(cfg.clip_dir);
    return fs::u8path(dirs.root.empty() ? std::string(".") : dirs.root) / "clips";   // the phones' share providers serve only this
  }
  void clip_choice(UiReplayPlayer& pl) const {   // [3.7 P-ANLAR] its settings window starts at the last choice, the same one as «Videoya çevir»
    display_filter_from_string(settings.video_filter, &pl.video_filter);
    pl.video_framed = settings.video_framed;
    pl.video_high = settings.video_high;   // [3.7 P-VIDEO2]
    pl.video_high_ok = video_high_bits(false);
  }
  static std::string clip_clock(uint32_t ms) {
    const uint32_t t = ms / 1000;
    char b[24];
    if (t >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", t / 3600, (t / 60) % 60, t % 60);
    else std::snprintf(b, sizeof b, "%u:%02u", t / 60, t % 60);
    return b;
  }
  void clip_forget() {
    vexp_clip = false;
    vexp_phone = false;     // [3.7 P-TELEFON]
    vexp_moments = false;   // [3.7 P-VIDEO1]
    clip_cancel_user = false;
    clip_resume_path.clear();
    clip_resume_pending = false;
  }
  // `value` = the settings window's choice (video_export_value, as «Videoya çevir»; 0 = the bare 512x768 picture). [3.7 P-ANLAR] also the
  // stored server replay being watched: the job rebuilds it from the round point at or before the window (or from set 0)
  void clip_replay(int value = 0) {
    analysis_auto_yield("clip");   // [3.7 P-OZET]
    if (vexp.state == VideoExportReport::State::Running) {
      toast(str::video_busy());
      return;
    }
    if (!clip_offered()) {
      toast(str::clip_cannot(), ToastKind::Warn);
      event("replay_clip_failed", "{\"error\":\"not available\"}");
      return;
    }
    const bool device = play && session_active && match_kind == MatchKind::Replay;
    const bool server = !device && spect_file_view();
    if (!device && !server) {
      event("replay_clip_failed", "{\"error\":\"no replay playing\"}");
      return;
    }
    const session::ReplayProgress pr = device ? play->progress() : sp.link->replay_progress();
    if (!pr.started || !pr.key_valid) {
      event("replay_clip_failed", "{\"error\":\"the replay has not started\"}");
      return;
    }
    const std::string path = device ? play_path : sp.file_path;
    VideoExportRequest r;
    ExportFile x;
    std::string err;
    if (!export_file(path, &r, &x, &err)) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      log("[replay] " + path + ": " + err);
      event("replay_clip_failed", "{\"path\":" + jstr(path) + ",\"error\":" + jstr(err) + "}");
      return;
    }
    const bool index_on = device && enable_round_index(*x.src, path);
    const replay::clip::Window w = replay::clip::window_at(replay::clip::Key{pr.key_e, pr.key_n});
    int point = -1;
    if (server && spect_file_points_usable() && (point = sp.pts.at_or_before(w.from.n)) >= 0) {
      if (auto chain = spect_file_chain(point)) {
        r.spect.point_chain = chain;
        r.spect.point_epoch = sp.pts.ds_epoch;
        r.spect.point_n = sp.pts.entries[size_t(point)].n;
        r.spect.point_round = spect_point_round(point);
      } else {
        point = -1;
      }
    }
    const fs::path dir = clip_folder();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string file = replay::clip::file_name(x.stem, pr.t_ms);
    fs::path out = dir / fs::u8path(file);
    for (int k = 2; fs::exists(out, ec) && k < 1000; ++k)
      out = dir / fs::u8path(file.substr(0, file.size() - 4) + "-" + std::to_string(k) + ".mp4");
    r.out_path = out.u8string();
    r.scale = replay::clip::kScale;
    r.total_ms = uint32_t(double(w.frames()) * 1000.0 / replay::clip::kSetsPerSecond);
    r.clip.on = true;
    export_choice(&r, value, x, !r.clip.on);
    r.clip.jump = device && x.src->header().room_kind != "single";
    r.clip.at_e = w.at.e;
    r.clip.at_n = w.at.n;
    r.clip.from_e = w.from.e;
    r.clip.from_n = w.from.n;
    r.clip.to_e = w.to.e;
    r.clip.to_n = w.to.n;
    r.clip.max_frames = w.max_frames;
    clip_launch(path, x.title + " \xC2\xB7 " + clip_clock(pr.t_ms), r, device, w.at.e, w.at.n);
    event("replay_clip", "{\"path\":" + jstr(path) + ",\"out\":" + jstr(r.out_path) + ",\"t_ms\":" + std::to_string(pr.t_ms) +
                             ",\"at\":[" + std::to_string(w.at.e) + "," + std::to_string(w.at.n) + "],\"from\":[" + std::to_string(w.from.e) +
                             "," + std::to_string(w.from.n) + "],\"to\":[" + std::to_string(w.to.e) + "," + std::to_string(w.to.n) +
                             "],\"jump\":" + (r.clip.jump ? "true" : "false") + ",\"index\":" + (index_on ? "true" : "false") +
                             ",\"server\":" + (server ? "true" : "false") + ",\"point\":" + std::to_string(point + 1) + ",\"filter\":" +
                             jstr(to_string(r.filter)) + ",\"framed\":" + (r.framed ? "true" : "false") + ",\"high\":" + (r.high ? "true" : "false") + ",\"music\":" +
                             std::to_string(r.music) + ",\"effects\":" + std::to_string(r.effects) + "}");
    video_start(std::move(r));
  }
  // the job takes over: the playback ends, the card is up, «Tekrara dön» goes back to set (e, n)
  void clip_launch(const std::string& path, const std::string& title, const VideoExportRequest& r, bool device, uint32_t e, uint32_t n) {
    // the playback ends (the emulator is the job's now); the host stops the session before it starts the job (DesktopApp::execute)
    if (device) {
      end_session(false);
    } else {
      spect_user_stop();
      sr.tab = false;   // the card takes the rows' place on "Bu cihazda"
    }
    clip_forget();
    clip_resume_path = path;
    clip_resume_e = e;
    clip_resume_n = n;
    replay::ReplayStore* st = store();
    if (st && device) st->set_active(path);
    vexp = VideoExportReport{};
    vexp.state = VideoExportReport::State::Running;
    vexp.path = r.out_path;
    vexp_path = path;
    vexp_total_ms = r.total_ms;
    vexp_title = title;
    vexp_clip = true;
    vexp_cost = video_cost_index(r.framed, r.high);   // [3.7 P-TELEFON]
    replay_focus = path;
  }
  // [3.7 P-VIDEO1] «Video oluştur»: one MP4 of the marked moments of the replay being watched, in the match's order (docs/v37/
  // P-VIDEO1.md). `value` = the settings window's choice (video_export_value, kVideoExportCaptions)
  void moments_video(int value) {
    const auto failed = [&](const std::string& why) { event("replay_moments_failed", "{\"error\":" + jstr(why) + "}"); };
    analysis_auto_yield("moments");   // [3.7 P-OZET]
    if (vexp.state == VideoExportReport::State::Running) {
      toast(str::video_busy());
      return failed("busy");
    }
    if (!clip_offered()) {
      toast(str::video_device_cannot(), ToastKind::Warn);
      return failed("not available");
    }
    const bool device = play && session_active && match_kind == MatchKind::Replay;
    const bool server = !device && spect_file_view();
    if (!device && !server) return failed("no replay playing");
    const session::ReplayProgress pr = device ? play->progress() : sp.link->replay_progress();
    if (!pr.started || !pr.key_valid) return failed("the replay has not started");
    const std::vector<replay::moments::Segment> segs = marks_on() ? marked_segments() : std::vector<replay::moments::Segment>();
    if (segs.empty()) return failed("no moment is marked");
    const std::string path = device ? play_path : sp.file_path;
    VideoExportRequest r;
    ExportFile x;
    std::string err;
    if (!export_file(path, &r, &x, &err)) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      log("[replay] " + path + ": " + err);
      return failed(err);
    }
    if (device) enable_round_index(*x.src, path);
    const fs::path dir = clip_folder();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string file = replay::moments::file_name(x.stem);
    fs::path out = dir / fs::u8path(file);
    for (int k = 2; fs::exists(out, ec) && k < 1000; ++k)
      out = dir / fs::u8path(file.substr(0, file.size() - 4) + "-" + std::to_string(k) + ".mp4");
    r.out_path = out.u8string();
    r.scale = replay::clip::kScale;
    r.total_ms = marked_ms();   // [3.7 P-CILA3] what the window said
    r.clip.on = true;
    export_choice(&r, value, x, !r.clip.on);
    const bool captions = (value & kVideoExportCaptions) != 0;
    if (settings.video_captions != captions) {
      settings.video_captions = captions;
      save_now();
    }
    r.clip.jump = device;
    if (spiker_wanted(value)) r.fonts_dir = (cfg.assets_dir.empty() ? std::string("fonts") : cfg.assets_dir + "/fonts");   // [3.7 Z-FILM]
    const replay::spiker::Match then = spiker_match(path, x, hlp.rows(), hlp.prim_log(), hlp.round_keys());   // [3.7 Z-FILM]
    // the captions: the list's own words and the names it shows
    VideoFrameText who;
    if (captions) {
      who = x.src ? video_frame_text(*x.src) : video_frame_text(x.head);
      r.fonts_dir = (cfg.assets_dir.empty() ? std::string("fonts") : cfg.assets_dir + "/fonts");
      who.names = caption_seats(who);   // [3.7 P-CILA4]
      r.clip.names = who.names;   // [3.7 P-CILA2 H-442 4]
      r.clip.seat_map = who.seat_map;
    }
    std::vector<size_t> row_of;   // marked_spans() index -> the list's row
    for (size_t i = 0; i < mk_rows.size(); ++i)
      if (mk_rows[i]) row_of.push_back(i);
    UiReplayPlayer ui;
    hlp.fill(ui);
    std::string parts;
    std::vector<replay::spiker::Moment> talk;   // [3.7 Z-FILM]
    if (spiker_wanted(value)) {
      talk = replay::spiker::moments(then);
      r.clip.spiker.en = lang() == Lang::En;
      spiker_names(&r.clip.spiker, x);   // [3.7 Z-ANAHTAR]
      if (!talk.empty()) r.clip.spiker.box = spiker_box();
    }
    for (const replay::moments::Segment& s : segs) {
      if (r.clip.spiker.box) {
        r.clip.spiker.of.emplace_back();
        for (size_t k : s.moments) r.clip.spiker.of.back().push_back(spiker_about(talk, hlp.rows(), row_of[k]));
      }
      VideoExportRequest::Clip::Part p;
      p.e = s.from.epoch;
      p.from_n = s.from.n;
      p.to_n = s.to.n;
      for (size_t k : s.moments) {
        if (!captions) break;
        const size_t i = row_of[k];
        const replay::hl::Row& row = hlp.rows()[i];
        const uint8_t cpu = replay::spiker::cpus(then, row);   // [3.7 Z-FILM] (H-498)
        p.captions.push_back({row.start.n, replay::moments::title_text(lang(), row.round, moment_label(lang(), ui.highlights[i])),
                              replay::moments::who_text(row.who, names_then(who, cpu)), {}, {}, {}, {}, cpu});
        for (const replay::moments::Who& w : row.who) p.captions.back().who.emplace_back(w.actors, w.victims);   // [3.7 P-CILA2 H-442 4]
      }
      parts += (parts.empty() ? "" : ",") + std::string("[") + std::to_string(p.e) + "," + std::to_string(p.from_n) + "," + std::to_string(p.to_n) +
               "," + std::to_string(s.moments.size()) + "]";
      r.clip.parts.push_back(std::move(p));
    }
    if (server && spect_file_points_usable()) {   // a segment is reached from its round's point, not by playing the match up to it
      r.points.epoch = sp.pts.ds_epoch;
      for (size_t i = 0; i < sp.pts.entries.size(); ++i) r.points.n.push_back(sp.pts.entries[i].n), r.points.round.push_back(spect_point_round(int(i)));
      r.points.load = [file = sp.pts_path, id = sp.pts_id, pts = sp.pts, same = sp.file_same_sim, st = cfg.static_identity, cl = class_identity(), mem = sp.pts_mem](int i) {
        std::string why;
        if (mem) return point_chain_mem(*mem, pts, i);   // [3.7 P-CILA4]
        return point_chain_of(file, id, pts, i, same, st, cl, &why);
      };
    }
    if (!video_space_ok(r, dir, path, "replay_moments_failed")) return;   // [3.7 P-CILA3]
    const int n = int(row_of.size());
    clip_launch(path, x.title + " \xC2\xB7 " + str::video_moments(n).get(lang()), r, device, pr.key_e, pr.key_n);
    vexp_moments = true;
    event("replay_moments", "{\"path\":" + jstr(path) + ",\"out\":" + jstr(r.out_path) + ",\"moments\":" + std::to_string(n) + ",\"total_ms\":" +
                                std::to_string(r.total_ms) + ",\"at\":[" + std::to_string(pr.key_e) + "," + std::to_string(pr.key_n) + "],\"parts\":[" +
                                parts + "],\"points\":" + std::to_string(r.points.n.size()) + ",\"server\":" + (server ? "true" : "false") +
                                ",\"filter\":" + jstr(to_string(r.filter)) + ",\"framed\":" + (r.framed ? "true" : "false") + ",\"high\":" + (r.high ? "true" : "false") + ",\"captions\":" +
                                (captions ? "true" : "false") + ",\"spiker\":" + (r.clip.spiker.box ? "true" : "false") + ",\"music\":" + std::to_string(r.music) +
                                ",\"effects\":" + std::to_string(r.effects) + "}");
    spiker_order(path, x, r.clip.spiker.box, std::move(talk), device || !then.scenes.empty());   // [3.7 Z-FILM]
    video_start(std::move(r));
  }
  // ---------------------------------------------------------------- [3.7 Z-FILM] the match commentator (docs/v37/Z-FILM.md, SPIKER_PROTOCOL.md)
  // A film is ordered: its replay's lines are taken from the disk, else asked of the internet server while the film is being made (the job waits at
  // the first picture that needs them, spiker.h kWaitS at the most). Only a server whose ReplayList says `spiker` is asked, and only about a match
  // it holds: a LAN or Party match nobody sent up answers SPIKER_NOT_FOUND. Nothing but numbers goes out (the list), and nothing is uploaded for it.
  // Whatever goes wrong, the film is the one without lines and nobody is told: that is today's film.
  // `may_write` false: the server's lines are taken if there are any, but no list is sent: this one does not know who was a computer when (a server
  // replay without this version's analysis), and the first list a server gets counts for ever.
  // Events: spiker {"step": "list" | "file" | "stored" | "ask" | "writing" | "lines" | "none", ...}: numbers and reasons, never a name or a line
  struct SpikerAsk {
    enum class Step : uint8_t { Off, Ids, List, Get, Write, Wait, Own /* [3.7 Z-ANAHTAR] the player's own key writes */ } step = Step::Off;
    std::shared_ptr<replay::spiker::Box> box;
    uint32_t gen = 0;
    std::string content, server;
    uint64_t size = 0;
    std::vector<replay::spiker::Moment> list;
    std::vector<std::string> names, ids;
    size_t at = 0;            // the id being asked
    int lost = 0, writes = 0, busy = 0;
    double next = 0, since = 0;
    bool stood_by = false;    // "writing" was said
    bool may_write = true;
    bool listed = false;      // the server said that it has a commentator
    std::vector<replay::spiker::Moment> whole;   // [3.7 Z-ANAHTAR] the list before the server's match was looked for
    replay::spiker::Names seats;                 // who sat where (as the film's captions name them)
    bool own = false;                            // the own key had its turn
  } spk;
  std::string spiker_file;    // TEST builds: a lines file used instead of asking (`replay_spiker_file PATH|off`): one film per style
  std::string spiker_dir() const { return storage && !dirs.root.empty() ? (fs::u8path(dirs.root) / "replay_spiker").u8string() : std::string(); }
  // the window's switch, remembered
  bool spiker_wanted(int value) {
    if ((value & kVideoExportDialog) == 0) return false;
    const bool on = (value & kVideoExportSpiker) != 0;
    if (settings.video_spiker != on) {
      settings.video_spiker = on;
      save_now();
    }
    return on;
  }
  std::shared_ptr<replay::spiker::Box> spiker_box() const {
    double wait = replay::spiker::kWaitS;
    if (cfg.test_build)
      if (const auto e = env("BLT2_SPIKER_WAIT")) wait = std::clamp(std::atof(e->c_str()), 0.0, 600.0);   // the gates
    return std::make_shared<replay::spiker::Box>(wait);
  }
  // per round the game it belongs to, by the recording's MatchEnd marks (an analysis before version 8, or none)
  static std::vector<uint32_t> games_of(const replay::ReaderSource& src, const std::vector<replay::hl::Key>& rounds) {
    std::vector<uint32_t> g;
    for (const replay::hl::Key& k : rounds) {
      uint32_t n = 1;
      for (const session::ReplayMark& m : src.marks())
        if (m.kind == session::ReplayMarkKind::MatchEnd && replay::hl::key_less(replay::hl::Key{m.ds_epoch, m.n}, k)) ++n;
      g.push_back(n);
    }
    return g;
  }
  // what the films know of a match beyond its list: who was who when, where everybody stood (the analysis; else what the recording itself says)
  replay::spiker::Match spiker_match(const std::string& path, const ExportFile& x, const std::vector<replay::hl::Row>& rows, const std::vector<replay::hl::PrimEv>& prims,
                                     const std::vector<replay::hl::Key>& starts) const {
    replay::spiker::Match m;
    m.rows = &rows;
    m.prims = prims;
    m.round_starts = starts;
    if (replay::hl::AnalysisResult ar; analysis_of(path, &ar)) m.scenes = ar.scenes, m.round_games = ar.round_games, m.cards = ar.cards;
    m.whole = !x.src || (!x.src->seeds().empty() && x.src->seeds().front().next_n <= replay::spiker::kWindowFrom);   // a server's replay always begins with the match
    if (!x.src) return m;
    if (m.round_games.empty()) m.round_games = games_of(*x.src, starts);
    for (const replay::SeatMap& s : x.src->seat_maps()) {
      uint8_t held = 0;
      for (const replay::SeatEntry& e : s.seats) held = uint8_t(held | (1u << e.aid));
      m.held.emplace_back(replay::hl::Key{s.ds_epoch, s.n}, held);
    }
    return m;
  }
  static std::array<std::string, kMaxPlayers> names_then(const VideoFrameText& t, uint8_t cpu) {   // (H-498)
    std::array<std::string, kMaxPlayers> n = t.names;
    for (int q = 0; q < kMaxPlayers; ++q)
      if ((cpu >> q) & 1u) n[size_t(q)] = t.cpu;
    return n;
  }
  static VideoExportRequest::Clip::Spiker::Moment spiker_about(const std::vector<replay::spiker::Moment>& talk, const std::vector<replay::hl::Row>& rows, size_t row) {
    VideoExportRequest::Clip::Spiker::Moment a;
    for (const replay::hl::Event& e : rows[row].events) {
      a.first = a.last == 0 ? e.first.n : std::min(a.first, e.first.n);
      a.last = std::max(a.last, e.last.n);
      a.seats = uint8_t(a.seats | e.seats | e.victims);
    }
    for (const replay::spiker::Moment& t : talk) {
      if (t.row != int(row)) continue;
      a.key = t.key();
      a.last = t.n;
      a.cpu = t.c;   // [3.7 Z-ANAHTAR]
      for (const auto& h : t.h) {
        a.fallen = uint8_t(a.fallen | (1u << h.second));
        if (h.first < kMaxPlayers) a.seats = uint8_t(a.seats | (1u << h.first));
      }
      if (t.x >= 0) a.seats = uint8_t(a.seats | (1u << t.x));
    }
    a.seats = uint8_t(a.seats | a.fallen);
    return a;
  }
  // [3.7 Z-ANAHTAR] the names a speaking player's bubble shows
  void spiker_names(VideoExportRequest::Clip::Spiker* s, const ExportFile& x) const {
    s->names = (x.src ? video_frame_text(*x.src) : video_frame_text(x.head)).names;
    s->computer = UiText("bilgisayar", "the computer").get(lang());
  }
  void spiker_event(const char* step, const std::string& more = "") { event("spiker", std::string("{\"step\":\"") + step + "\"" + more + "}"); }
  // [3.7 Z-ANAHTAR] the server cannot write this match (rulings 455-457: its lines first, then the own key, else today's film): the player's own key, if
  // there is one, writes them here. The lines stay on this device. Not when the server tried and nothing usable came (protocol §2), not when the film
  // no longer waits, not with a list that does not know who was a computer (may_write)
  bool spiker_own(const char* why) {
    static const char* const kCannot[] = {"no server", "no answer", "the server has no commentator", "not on the server", "not taken", "no match id", "the list is too long",
                                          "an answer that cannot be read", "refused"};
    const std::string w = why;
    if (!okey || spk.own || !spk.box || spk.box->settled() || !spk.may_write || vexp.state != VideoExportReport::State::Running) return false;
    if (w.rfind("SPIKER_", 0) != 0 && std::none_of(std::begin(kCannot), std::end(kCannot), [&](const char* c) { return w == c; })) return false;
    OwnKeyDesk::Job j{spk.content, spiker_dir(), spk.list.empty() ? spk.whole : spk.list, spk.seats};
    if (j.list.empty() || j.dir.empty()) return false;
    spk.own = true;
    spk.step = SpikerAsk::Step::Own;
    const uint32_t g = ++spk.gen;
    const uint64_t size = spk.size;
    const std::string content = spk.content, dir = j.dir;
    okey->write(std::move(j), [this, g, w, size, content, dir](OwnKeyDesk::Written r) {
      if (r.why == OwnKeyWhy::Ok) {
        std::string err;
        if (!replay::spiker::save(dir, content, size, r.lines, &err)) log("[spiker] the lines could not be kept: " + err);
      }
      if (g != spk.gen) return;   // the film is over: the next one of this match finds the kept lines
      if (r.why == OwnKeyWhy::Ok) return spiker_end(std::move(r.lines.lines), "own", "");
      if (const UiText t = own_key_says(r.why); !t.empty()) spiker_toast(t);
      spiker_end({}, "none", r.why == OwnKeyWhy::None ? w.c_str() : to_string(r.why));
    });
    return true;
  }
  void spiker_toast(const UiText& t) {   // why the own key wrote nothing: the player pays for it, so he is told
    UiToast u;
    u.id = next_toast_id++;
    u.text = UiText("Spiker: " + t.tr, "Commentator: " + t.en);
    u.kind = ToastKind::Warn;
    u.ttl_s = 9.0f;
    u.wrap = true;
    toasts.push_back(u);
    if (toasts.size() > 6) toasts.erase(toasts.begin());
  }
  void spiker_end(std::vector<replay::spiker::Line> lines, const char* step, const char* why) {
    if (std::strcmp(step, "none") == 0 && spiker_own(why)) return;   // [3.7 Z-ANAHTAR]
    const size_t n = lines.size();
    if (spk.box) spk.box->settle(std::move(lines));
    spiker_event(step, ",\"why\":" + jstr(why) + ",\"lines\":" + std::to_string(n) + ",\"after_s\":" + std::to_string(int(now() - spk.since)) + ",\"late\":" +
                           (spk.box && spk.box->late() ? "true" : "false"));
    spk.step = SpikerAsk::Step::Off;
    ++spk.gen;
  }
  void spiker_order(const std::string& path, const ExportFile& x, const std::shared_ptr<replay::spiker::Box>& box, std::vector<replay::spiker::Moment> list, bool may_write) {
    const uint32_t g = spk.gen + 1;
    spk = SpikerAsk{};
    spk.gen = g;
    if (!box) return;
    spk.box = box;
    spk.since = now();
    spk.list = std::move(list);
    spk.may_write = may_write;
    if (okey) {   // [3.7 Z-ANAHTAR]
      spk.whole = spk.list;
      const VideoFrameText t = x.src ? video_frame_text(*x.src) : video_frame_text(x.head);
      for (int q = 0; q < kMaxPlayers; ++q)
        if (!t.names[size_t(q)].empty()) spk.seats[q] = t.names[size_t(q)];
    }
    {   // which moment has which key (numbers): what a lines file of the gates is made from
      std::string s;
      for (const replay::spiker::Moment& t : spk.list) s += (s.empty() ? "" : ",") + std::string("{\"k\":\"") + t.key() + "\",\"row\":" + std::to_string(t.row) + ",\"n\":" + std::to_string(t.n) + "}";
      spiker_event("list", ",\"moments\":[" + s + "]");
    }
    if (!spiker_file.empty()) {
      replay::spiker::Lines l;
      std::string why;
      const bool ok = replay::spiker::read_file(spiker_file, &l, &why);
      return spiker_end(std::move(l.lines), "file", ok ? "" : why.c_str());
    }
    std::error_code ec;
    spk.size = uint64_t(fs::file_size(fs::u8path(path), ec));
    spk.content = replay::replay_content_id(path);
    if (replay::spiker::Lines l; replay::spiker::load(spiker_dir(), spk.content, spk.size, &l) && !l.lines.empty()) return spiker_end(std::move(l.lines), "stored", "");
    spk.server = inet_addr();
    if (spk.server.empty() || !svc.lobby_client) return spiker_end({}, "none", "no server");
    if (x.src) {
      for (const replay::ReplayPlayer& p : x.src->header().players) spk.names.push_back(p.name);
      for (const replay::SeatEntry& s : x.src->seats()) spk.names.push_back(s.name);
      spk.step = SpikerAsk::Step::Ids;
      jobs.run("spiker_id", [this, path, g]() {
        const auto m = std::make_shared<replay::spiker::MatchIds>(replay::spiker::match_ids(path));
        post_result([this, m, g]() {
          if (g != spk.gen) return;
          spk.ids = m->ids;
          auto& v = spk.list;   // a file can hold more than one session; the match on the server is the first one's
          v.erase(std::remove_if(v.begin(), v.end(), [&](const replay::spiker::Moment& t) { return t.epoch != m->epoch; }), v.end());
          if (spk.ids.empty() || v.empty()) return spiker_end({}, "none", "no match id");
          spiker_ask(SpikerAsk::Step::List);
        });
      });
      return;
    }
    for (const srep::Player& p : x.head.players) spk.names.push_back(p.name);
    spk.ids = {x.head.id};
    spiker_ask(SpikerAsk::Step::List);
  }
  void spiker_ask(SpikerAsk::Step step) {
    spk.step = step;
    ClientRequest q;
    if (step == SpikerAsk::Step::List) {
      q.kind = ClientRequest::Kind::ListReplays;
      q.replay_page = 0;
    } else {
      q.kind = ClientRequest::Kind::Spiker;
      q.log_line = step == SpikerAsk::Step::Get ? replay::spiker::get_line(spk.ids[spk.at]) : replay::spiker::write_line(spk.ids[spk.at], spk.list);
      if (q.log_line.empty()) return spiker_end({}, "none", "the list is too long");
    }
    LobbyClient* client = svc.lobby_client;
    const std::string server = spk.server;
    const uint32_t g = spk.gen;
    jobs.run("spiker_ask", [this, client, server, q, g]() {
      const LobbyResult r = client->request(server, lobby_port, q, 1);
      post_result([this, r, g]() {
        if (g == spk.gen) spiker_answer(r);
      });
    });
  }
  void spiker_again(double in_s) {
    spk.step = SpikerAsk::Step::Wait;
    spk.next = now() + in_s;
  }
  void spiker_answer(const LobbyResult& r) {
    using K = replay::spiker::Answer::Kind;
    if (!r.ok) {   // no connection: a few more tries, the server may be back in a moment
      if (++spk.lost > 4) return spiker_end({}, "none", "no answer");
      return spiker_again(2.0);
    }
    if (spk.step == SpikerAsk::Step::List) {
      srep::List l;
      if (r.response.kind != ServerResponse::Kind::ReplayList || srep::parse_list(r.response.raw, 0, &l, nullptr) != srep::Err::None || l.spiker < replay::spiker::kListVersion)
        return spiker_end({}, "none", "the server has no commentator");
      spk.lost = 0;
      spk.listed = true;
      return spiker_ask(SpikerAsk::Step::Get);
    }
    spk.lost = 0;
    const std::string line = r.response.kind == ServerResponse::Kind::Error ? "{\"Error\":{\"message\":\"\",\"code\":" + jstr(r.response.code.value_or("")) + "}}" : r.response.raw;
    replay::spiker::Answer a = replay::spiker::parse_answer(line, spk.ids[spk.at], spk.names);
    switch (a.kind) {
      case K::Lines: {
        if (a.lines.lines.empty()) return spiker_end({}, "none", "no line passed the check");
        std::string why;
        if (!replay::spiker::save(spiker_dir(), spk.content, spk.size, a.lines, &why)) log("[spiker] the lines could not be kept: " + why);
        return spiker_end(std::move(a.lines.lines), "lines", "");
      }
      case K::None:   // nobody asked yet, or the server started anew while they were being written
        if (!spk.may_write) return spiker_end({}, "none", "not analysed");
        if (++spk.writes > 3) return spiker_end({}, "none", "not taken");
        spiker_event("ask", ",\"moments\":" + std::to_string(spk.list.size()));
        return spiker_ask(SpikerAsk::Step::Write);
      case K::Writing:
        if (!spk.stood_by) spiker_event("writing");
        spk.stood_by = true;
        return spiker_again(a.wait_ms / 1000.0);
      case K::Failed: return spiker_end({}, "none", "failed");
      case K::NotFound:
        if (++spk.at < spk.ids.size()) return spiker_ask(SpikerAsk::Step::Get);
        return spiker_end({}, "none", "not on the server");
      case K::Refused:
        if (a.code == "SPIKER_BUSY" && ++spk.busy <= 6) return spiker_again(5.0);
        return spiker_end({}, "none", a.code.empty() ? "refused" : a.code.c_str());
      case K::Bad: break;
    }
    spiker_end({}, "none", "an answer that cannot be read");
  }
  void spiker_tick() {
    if (spk.step == SpikerAsk::Step::Off) return;
    if (spk.step == SpikerAsk::Step::Own) {   // [3.7 Z-ANAHTAR] a cancelled film cancels the request; a finished one leaves it: it is paid for, and its lines are kept
      if (vexp.state == VideoExportReport::State::Running) return;
      if (vexp.state != VideoExportReport::State::Done) okey->cancel();
    }
    if (vexp.state != VideoExportReport::State::Running) return spiker_end({}, "none", "the film ended first");   // what the server writes stays there for the next one
    if (spk.step == SpikerAsk::Step::Wait && now() >= spk.next) spiker_ask(spk.listed ? SpikerAsk::Step::Get : SpikerAsk::Step::List);
  }
  // ---------------------------------------------------------------- [3.7 P-OZET] «Maç özeti» (docs/v37/P-OZET.md; ruling 376, part 2)
  // An analysed replay (device or server) gives one video of at most 3 minutes by itself: every ★ moment of its list (starless ones only in a
  // short video), each told as a story with its set-up and its result (app/replay/summary.h), directed (app/replay/direction.h: slow motion,
  // camera, sound, fades), the captions of «Video oluştur» and a 3 s end card. The
  // same job as «Video oluştur» makes it from the replay through the headless session (video_export.cpp run_moments): nothing here changes
  // what a session sees.
  struct SummaryBuild {
    replay::summary::Plan plan;
    replay::summary::EndCard card;
    std::vector<replay::hl::Row> rows;
    std::vector<UiHighlight> ui;   // the rows as the player shows them (their names)
    std::vector<replay::hl::ClockMark> clock;   // [3.7 P-CILA3]
    std::vector<replay::hl::Key> round_starts;  // [3.7 P-CILA4]
    std::vector<replay::hl::PrimEv> prims;      // [3.7 Z-FILM]
  };
  // the plan of an analysed file (false: no result of this version, or it cannot be read; an empty plan: no moment)
  bool summary_build(const std::string& file, bool server, SummaryBuild* b) {
    replay::hl::AnalysisResult ar;
    if (!analysis_of(file, &ar) || ar.version < replay::hl::kAnalysisVersionFull) return false;
    b->clock = ar.clock;   // [3.7 P-CILA3]
    b->round_starts = ar.round_starts;
    replay::hl::Playback pb;
    if (server) {
      srep::Talk talk;
      const bool have = talk_beside(file, &talk);
      srep::Points pts;
      const bool have_pts = points_beside(file, &pts, nullptr, nullptr);
      pts.ds_epoch = ar.end.epoch;   // the room's session, as analysis_rows
      pb.open_server(have_pts ? &pts : nullptr, have ? &talk : nullptr, &ar);
    } else {
      replay::ReaderSource src;
      std::string err;
      if (!src.open(file, &err) || src.header().room_kind == "single") return false;
      pb.open_device(src, &ar);
    }
    b->rows = pb.rows();
    UiReplayPlayer ui;
    pb.fill(ui);
    b->ui = std::move(ui.highlights);
    std::vector<replay::hl::PrimEv> prims;
    for (const replay::HlPrim& p : ar.prims) prims.push_back(replay::hl::from_stored(p));
    std::vector<replay::summary::Moment> all;
    for (size_t i = 0; i < b->rows.size(); ++i) {
      const replay::hl::Row& r = b->rows[i];
      replay::summary::Moment m;
      m.row = i;
      m.start = r.start, m.end = r.end, m.at = r.at;
      m.star = r.star, m.score = r.score, m.round = r.round;
      m.events = r.events;
      for (const replay::hl::Key& k : ar.round_starts) {   // its round's sets
        if (k.epoch != r.at.epoch) continue;
        if (k.n <= r.at.n) m.first = std::max(m.first, k.n);
        else if (m.last == 0 || k.n - 1 < m.last) m.last = k.n - 1;
      }
      for (const replay::hl::PrimEv& p : prims)
        if (p.at.epoch == r.at.epoch && p.at.n >= m.first && (m.last == 0 || p.at.n <= m.last)) m.log.push_back(p);
      all.push_back(std::move(m));
    }
    b->prims = std::move(prims);   // [3.7 Z-FILM]
    b->plan = replay::summary::pick(all, ar.end);
    b->card = replay::summary::end_card(ar.cards);
    return true;
  }
  // the rows' «Maç özeti»: a file is planned once per (path, size) and only when it is analysed (analysed_cached)
  OzetFacts ozet_cached(const std::string& path, uint64_t size, bool server) const {
    if (!clip_offered() || !analysed_cached(path, size)) return OzetFacts{};
    auto it = ozet_known.find(path);
    if (it != ozet_known.end() && it->second.first == size) return it->second.second;
    if (ozet_known.size() > 512) ozet_known.clear();
    OzetFacts f;
    SummaryBuild b;
    // (const: the snapshot asks; the build reads the files beside the replay, and the readers log what they refuse)
    if (const_cast<Impl*>(this)->summary_build(path, server, &b)) {
      f.moments = int(b.plan.chosen.size());
      for (const replay::summary::Moment& m : b.plan.chosen) f.stars += m.star ? 1 : 0;
      f.ms = b.plan.shown_ms(b.clock, server);   // [3.7 P-CILA3]
      if (!b.clock.empty()) f.whole_ms = uint32_t(b.clock.back().pictures * 1000.0 / replay::hl::kSetsPerSecond + 0.5);
    }
    ozet_known[path] = {size, f};
    return f;
  }
  // a summary is asked: «Maç özeti» of a row (`kind` 0: a device path or a kept server replay's, 1: a Sunucu row's id) or of the replay being
  // watched (2). `value` = the settings window's choice (video_export_value, kVideoExportCaptions), as «Video oluştur»
  void summary_video(const std::string& target, int kind, int value) {
    const auto failed = [&](const std::string& why) {
      event("replay_summary_failed", "{\"target\":" + jstr(target) + ",\"error\":" + jstr(why) + "}");
    };
    analysis_auto_yield("summary");
    if (vexp.state == VideoExportReport::State::Running) {
      toast(str::video_busy());
      return failed("busy");
    }
    if (!clip_offered()) {
      toast(str::video_device_cannot(), ToastKind::Warn);
      return failed("not available");
    }
    if (ana.state == AnalysisReport::State::Running) {
      toast(str::analysis_busy());
      return failed("busy");
    }
    bool device = false, server = false;
    std::string path;
    session::ReplayProgress pr;
    if (kind == 2) {
      device = play && session_active && match_kind == MatchKind::Replay;
      server = !device && spect_file_view();
      if (!device && !server) return failed("no replay playing");
      pr = device ? play->progress() : sp.link->replay_progress();
      path = device ? play_path : sp.file_path;
    } else {
      if (session_active || in_lobby() || (sp.on && sp.lobby)) {   // the job owns the emulator while it runs
        toast(str::video_leave_room(), ToastKind::Warn);
        return failed("in a room");
      }
      if (setup_blocks("replay")) return failed("setup");
      if (kind == 1) {
        srep::Cache* c = srv_home(target);
        if (!c || !c->has(target)) return failed("not downloaded");
        path = c->path_of(target);
      } else {
        path = target;
      }
      server = server_file_path(path);
      device = !server;
      if (device) {
        replay::ReplayStore* st = store();
        if (st && st->info(path).compat != replay::ReplayCompat::Ok) {
          toast(str::replay_open_failed(), ToastKind::Warn);
          return failed("incompatible");
        }
      }
    }
    SummaryBuild b;
    if (!summary_build(path, server, &b)) {
      toast(str::summary_analyse_first(), ToastKind::Warn);
      return failed("not analysed");
    }
    if (b.plan.stories.empty()) {
      toast(str::summary_none(), ToastKind::Warn);
      return failed("no moments");
    }
    for (const std::string& l : b.plan.log) log("[ozet] " + l);
    VideoExportRequest r;
    ExportFile x;
    std::string err;
    if (!export_file(path, &r, &x, &err)) {
      toast(str::replay_open_failed(), ToastKind::Warn);
      log("[replay] " + path + ": " + err);
      return failed(err);
    }
    if (device) enable_round_index(*x.src, path);
    const fs::path dir = clip_folder();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string file = replay::summary::file_name(x.stem);
    fs::path out = dir / fs::u8path(file);
    for (int k = 2; fs::exists(out, ec) && k < 1000; ++k)
      out = dir / fs::u8path(file.substr(0, file.size() - 4) + "-" + std::to_string(k) + ".mp4");
    r.out_path = out.u8string();
    r.scale = replay::clip::kScale;
    r.total_ms = b.plan.shown_ms(b.clock, server);
    r.clip.on = true;
    r.clip.summary = true;
    export_choice(&r, value, x, false);
    const bool captions = (value & kVideoExportCaptions) != 0;
    if ((value & kVideoExportDialog) != 0 && settings.video_captions != captions) {
      settings.video_captions = captions;
      save_now();
    }
    r.clip.jump = device;
    VideoFrameText who = x.src ? video_frame_text(*x.src) : video_frame_text(x.head);
    who.names = caption_seats(who);   // [3.7 P-CILA4]
    r.fonts_dir = (cfg.assets_dir.empty() ? std::string("fonts") : cfg.assets_dir + "/fonts");   // the end card always has text
    r.clip.names = who.names;
    r.clip.seat_map = who.seat_map;
    std::string parts;
    const replay::spiker::Match then = spiker_match(path, x, b.rows, b.prims, b.round_starts);   // [3.7 Z-FILM]
    for (const replay::summary::Story& st : b.plan.stories) {
      for (const replay::summary::Take& t : st.takes) {
        VideoExportRequest::Clip::Part p;
        p.e = st.epoch;
        p.from_n = t.from;
        p.to_n = t.to;
        r.clip.parts.push_back(std::move(p));
      }
      std::vector<VideoExportRequest::Clip::Caption> texts;
      for (size_t k = 0; k < st.moments.size(); ++k) {
        const replay::summary::Moment& m = b.plan.chosen[st.moments[k]];
        const replay::hl::Row& row = b.rows[m.row];
        parts += (parts.empty() ? "" : ",") + std::string("{\"row\":") + std::to_string(m.row) + ",\"round\":" + std::to_string(row.round) + ",\"at_s\":" + std::to_string(row.at_s) +
                 ",\"star\":" + (row.star ? "true" : "false") + ",\"story\":" + std::to_string(&st - b.plan.stories.data()) + ",\"kinds\":[";
        for (size_t q = 0; q < row.kinds.size(); ++q) parts += (q ? "," : "") + std::to_string(int(row.kinds[q]));
        int before = 0;   // who had died in the round until then: what a last-standing story has to choose from (tools/ozet_gate.py)
        for (const replay::hl::PrimEv& p : m.log) before += p.what == replay::hl::Prim::Death && p.at.n < m.at.n ? 1 : 0;
        parts += "],\"at\":" + std::to_string(m.at.n) + ",\"deaths_before\":" + std::to_string(before) + ",\"takes\":[";
        for (size_t q = 0; k == 0 && q < st.takes.size(); ++q)
          parts += (q ? ",[" : "[") + std::to_string(st.takes[q].from) + "," + std::to_string(st.takes[q].to) + "]";
        parts += "]}";
        if (!captions || m.row >= b.ui.size()) continue;
        VideoExportRequest::Clip::Caption c{st.starts[k], replay::moments::title_text(lang(), row.round, moment_label(lang(), b.ui[m.row])),
                                            replay::moments::who_text(row.who, names_then(who, replay::spiker::cpus(then, row))), {}, {}, {}, {}, replay::spiker::cpus(then, row)};
        for (const replay::moments::Who& w : row.who) c.who.emplace_back(w.actors, w.victims);
        c.lead = replay::moments::title_text(lang(), row.round, std::string());   // [3.7 P-CILA4]
        for (size_t q = 0; q < row.kinds.size(); ++q)
          c.kinds.emplace_back(int(row.kinds[q]), moment_kind_text(lang(), uint8_t(row.kinds[q]), q < row.counts.size() ? row.counts[q] : 0));
        c.events = row.events;
        texts.push_back(std::move(c));
      }
      if (captions) r.clip.story_captions.push_back(std::move(texts));
    }
    r.clip.stories = b.plan.stories;
    {   // the end card
      VideoExportRequest::Clip::Card& c = r.clip.card;
      c.en = lang() == Lang::En;
      c.title = replay::summary::card_title(lang(), b.card);
      c.footer = x.title;
      c.winners = b.card.winners;
      for (int s = 0; s < kMaxPlayers; ++s) {   // a team battle: the team's colour is its first seat's (the panel's rule)
        const int8_t t = b.card.seat_team[size_t(s)];
        if (t < 0) continue;
        for (int q = 0; q < kMaxPlayers; ++q)
          if (b.card.seat_team[size_t(q)] == t) {
            c.seat_team[size_t(s)] = int8_t(q);
            break;
          }
      }
      for (const replay::summary::CardLine& l : b.card.lines) c.lines.push_back({l.kind, l.seats, l.value});
    }
    int point_count = 0;
    if (server) {   // a piece is reached from its round's point, not by playing the match up to it
      srep::Points pts;
      srep::FileHead fh;
      std::string why;
      if (durum_on() && points_beside(path, &pts, nullptr, nullptr) && read_server_file(path, &fh, &why)) {
        const fs::path pp = fs::u8path(path);
        const std::string id = pp.stem().u8string();
        r.points.epoch = pts.ds_epoch;
        for (const srep::PointEntry& e : pts.entries) {
          const int known = int(std::count_if(b.round_starts.begin(), b.round_starts.end(), [&](const replay::hl::Key& k) { return k.n <= e.n + kPointSlack; }));
          r.points.n.push_back(e.n), r.points.round.push_back(std::max(int(r.points.n.size()), known));   // [3.7 P-CILA4] (REV-3)
        }
        point_count = int(pts.entries.size());
        r.points.load = [file = (pp.parent_path() / (id + ".b5p")).u8string(), id, pts, same = same_sim(fh.sim), st = cfg.static_identity,
                         cl = class_identity()](int i) {
          std::string w;
          return point_chain_of(file, id, pts, i, same, st, cl, &w);
        };
      }
    }
    std::vector<replay::spiker::Moment> talk;   // [3.7 Z-FILM]
    if (spiker_wanted(value)) {
      talk = replay::spiker::moments(then);
      for (const replay::summary::Story& st : b.plan.stories) {
        r.clip.spiker.of.emplace_back();
        for (size_t k : st.moments) r.clip.spiker.of.back().push_back(spiker_about(talk, b.rows, b.plan.chosen[k].row));
      }
      r.clip.spiker.en = lang() == Lang::En;
      spiker_names(&r.clip.spiker, x);   // [3.7 Z-ANAHTAR]
      if (!talk.empty()) r.clip.spiker.box = spiker_box();
    }
    if (!video_space_ok(r, dir, path, "replay_summary_failed")) return;   // [3.7 P-CILA3]
    const int n = int(b.plan.chosen.size());
    const std::string title = x.title + " \xC2\xB7 " + str::summary_title().get(lang());
    if (kind == 2) {
      clip_launch(path, title, r, device, pr.key_e, pr.key_n);
    } else {   // from the list: the card takes the rows' place, nothing to go back to
      if (server) sr.tab = false;
      clip_forget();
      replay::ReplayStore* st = store();
      if (st && device) st->set_active(path);
      vexp = VideoExportReport{};
      vexp.state = VideoExportReport::State::Running;
      vexp.path = r.out_path;
      vexp_path = path;
      vexp_total_ms = r.total_ms;
      vexp_title = title;
      vexp_clip = true;
      vexp_cost = video_cost_index(r.framed, r.high);   // [3.7 P-TELEFON]
      replay_focus = path;
    }
    vexp_moments = true;
    event("replay_summary", "{\"path\":" + jstr(path) + ",\"out\":" + jstr(r.out_path) + ",\"moments\":" + std::to_string(n) + ",\"stars\":" +
                                std::to_string(b.plan.stars - b.plan.stars_dropped) + ",\"stars_list\":" + std::to_string(b.plan.stars) +
                                ",\"stars_dropped\":" + std::to_string(b.plan.stars_dropped) + ",\"rows\":" + std::to_string(b.rows.size()) +
                                ",\"pieces\":" + std::to_string(b.plan.stories.size()) + ",\"total_ms\":" + std::to_string(r.total_ms) +
                                ",\"chosen\":[" + parts + "],\"points\":" + std::to_string(point_count) + ",\"server\":" + (server ? "true" : "false") +
                                ",\"from\":" + std::to_string(kind) + ",\"card\":{\"known\":" + (b.card.known ? "true" : "false") + ",\"winners\":" +
                                std::to_string(b.card.winners) + ",\"lines\":" + std::to_string(b.card.lines.size()) + "},\"filter\":" +
                                jstr(to_string(r.filter)) + ",\"framed\":" + (r.framed ? "true" : "false") + ",\"high\":" + (r.high ? "true" : "false") +
                                ",\"captions\":" + (captions ? "true" : "false") + ",\"spiker\":" + (r.clip.spiker.box ? "true" : "false") + ",\"music\":" +
                                std::to_string(r.music) + ",\"effects\":" + std::to_string(r.effects) + "}");
    spiker_order(path, x, r.clip.spiker.box, std::move(talk), true);   // [3.7 Z-FILM]
    video_start(std::move(r));
  }

  // ---- [3.7 P-OZET] the analysis after a match, by itself (AppConfig::auto_analysis: desktops) ----
  // A device recording that ended well joins the queue; in the menus (no session, no room, no watch, no job, no setup), a few seconds after
  // the match, the oldest one is analysed with no card (its row says «Analiz ediliyor»). Anything the player starts first takes the emulator:
  // the job is dropped quietly and the file waits in the queue again. [3.7 P-CILA4] (H-441 4) A server replay joins when it was watched and has no
  // result yet: its next opening has every moment and every round at once.
  static constexpr size_t kAnaQueueMax = 4;
  static constexpr double kAnaAutoDelayS = 3.0;
  void analysis_auto_queue(const std::string& path) {
    if (!cfg.auto_analysis || path.empty()) return;
    if (server_file_path(path)) {
      std::error_code ec;
      const uint64_t size = uint64_t(fs::file_size(fs::u8path(path), ec));
      if (ec || !srep::id_valid(fs::u8path(path).stem().u8string()) || analysed_cached(path, size)) return;
    }
    if (std::find(ana_queue.begin(), ana_queue.end(), path) != ana_queue.end()) return;
    ana_queue.push_back(path);
    ana_auto_after = std::max(ana_auto_after, now() + kAnaAutoDelayS);   // [3.7 P-CILA4] a few seconds in the menus first: the player may go straight on
    while (ana_queue.size() > kAnaQueueMax) ana_queue.pop_front();
    event("replay_analysis_queued", "{\"path\":" + jstr(path) + ",\"queue\":" + std::to_string(ana_queue.size()) + "}");
  }
  // the player wants the emulator: a running automatic job goes quietly and its file waits again (true: one went)
  bool analysis_auto_yield(const char* why) {
    if (!ana_auto || ana.state != AnalysisReport::State::Running) return false;
    req.cancel_analysis = true;
    if (replay::ReplayStore* st = store()) st->release(ana_file);
    ana_queue.push_front(ana_file);
    while (ana_queue.size() > kAnaQueueMax) ana_queue.pop_back();
    ana = AnalysisReport{};
    ana_auto = false;
    ana_auto_after = now() + kAnaAutoDelayS;
    event("replay_analysis_end", std::string("{\"state\":\"cancelled\",\"why\":\"") + why + "\",\"auto\":true}");
    return true;
  }
  void analysis_auto_tick() {
    if (!cfg.auto_analysis || ana_queue.empty()) return;
    const bool menus = !is_session_state(state) && state != AppState::Room && state != AppState::Setup;
    if (!menus || session_active || in_lobby() || sp.on || rb.on || ana.state == AnalysisReport::State::Running ||   // [3.7 Q-TELEFON3] rb: on its way back into its room
        vexp.state == VideoExportReport::State::Running || speed_running() || !analysis_offered()) {
      ana_auto_after = std::max(ana_auto_after, now() + kAnaAutoDelayS);
      return;
    }
    if (now() < ana_auto_after) return;
    const std::string path = ana_queue.front();
    ana_queue.pop_front();
    std::error_code ec;
    const uint64_t size = uint64_t(fs::file_size(fs::u8path(path), ec));
    if (ec || analysed_cached(path, size)) return;
    const VideoExportReport keep = vexp;   // no card of its own: a finished video's card stays
    const std::string keep_title = vexp_title;
    if (server_file_path(path)) {   // [3.7 P-CILA4]
      srep::FileHead fh;
      std::string why;
      if (!spect_available() || !read_server_file(path, &fh, &why) || !server_file_plays(fh)) return;
      analysis_begin(server_analysis(path, fh), true, path, path, std::string());
    } else {
      replay::ReplayStore* st = store();
      if (st && st->info(path).compat != replay::ReplayCompat::Ok) return;
      auto src = std::make_shared<replay::ReaderSource>();
      std::string err;
      if (!src->open(path, &err) || src->header().room_kind == "single") return;   // a single-player file has no list
      AnalysisRequest r = analysis_request_base(path);
      if (r.content.empty()) return;
      r.cfg.kind = session::SessionKind::Replay;
      r.cfg.replay_source = src;
      r.cfg.auto_battle_walk = false;
      r.total_ms = src->total_ms();
      r.rounds = int(src->rounds());
      if (st) st->set_active(path);
      const replay::ReplayHeader& h = src->header();
      analysis_begin(std::move(r), false, path, path, replay::when_text(h.created_unix, lang()) + " \xC2\xB7 " + replay_title_name(h, lang()));
    }
    vexp = keep;
    vexp_title = keep_title;
    ana_auto = true;
  }
  // «Paylaş» (phones: the host's share hook, the system's share sheet) / «Klasörü aç» (desktops); `automatic` = the card's first look
  void clip_share(bool automatic) {
    if ((!vexp_clip && !vexp_phone) || vexp.state != VideoExportReport::State::Done) return;   // [3.7 P-TELEFON] a phone's whole replay too
    std::error_code ec;
    if (!video_can_share()) return;   // [3.7 P-GALERI]
    const fs::path f = fs::u8path(vexp_place == VideoPlace::Photos ? vexp_twin : vexp.path);   // [3.7 P-CILA4]
    if (vexp.uri.empty() && !fs::exists(f, ec)) {
      event("replay_clip_share", "{\"how\":\"none\",\"ok\":false,\"error\":\"no file\"}");
      return;
    }
    if (is_mobile_os(os())) {
      const bool ok = platform().share_file(vexp.uri.empty() ? f.u8string() : vexp.uri, "video/mp4");
      if (!ok) toast(vexp_moments || vexp_phone ? str::video_share_failed() : str::clip_share_failed(), ToastKind::Warn);
      event("replay_clip_share", "{\"how\":\"share\",\"ok\":" + std::string(ok ? "true" : "false") + ",\"auto\":" +
                                     (automatic ? "true" : "false") + ",\"name\":" + jstr(f.filename().u8string()) + "}");
      return;
    }
    platform().open_folder(f.parent_path().u8string());
    if (automatic) toast(vexp_moments ? str::video_saved() : str::clip_saved(), ToastKind::Good);
    event("replay_clip_share", "{\"how\":\"folder\",\"ok\":true,\"auto\":" + std::string(automatic ? "true" : "false") +
                                   ",\"name\":" + jstr(f.filename().u8string()) + "}");
  }
  // «Tekrara dön»: the card closes, the replay plays again; clip_tick() jumps to the moment once the session consumed a set
  void clip_resume() {
    if (clip_resume_path.empty()) return;
    if (vexp.state == VideoExportReport::State::Running) return;   // İptal first (the card has no «Tekrara dön» while it runs)
    const std::string path = clip_resume_path;
    const uint32_t e = clip_resume_e, n = clip_resume_n;
    vexp = VideoExportReport{};
    vexp_title.clear();
    clip_forget();
    if (server_file_path(path)) {   // [3.7 P-ANLAR] the view starts at the round point at or before the moment, runs to it and waits there
      const bool opened = open_server_file(path) && sp.on && sp.link;
      const std::string how = opened ? spect_file_goto(e, n) : std::string("none");
      if (opened) {
        sp.file_ctl.paused = true;
        spect_file_controls();
      } else {
        toast(str::replay_open_failed(), ToastKind::Warn);
      }
      event("replay_clip_resume", "{\"path\":" + jstr(path) + ",\"at\":[" + std::to_string(e) + "," + std::to_string(n) + "],\"playing\":" +
                                      (opened ? "true" : "false") + ",\"how\":" + jstr(how) + "}");
      return;
    }
    play_replay(path);
    if (play && play_path == path) {
      clip_resume_path = path;
      clip_resume_e = e;
      clip_resume_n = n;
      clip_resume_pending = true;
    }
    event("replay_clip_resume", "{\"path\":" + jstr(path) + ",\"at\":[" + std::to_string(e) + "," + std::to_string(n) + "],\"playing\":" +
                                    (clip_resume_pending ? "true" : "false") + "}");
  }
  // every tick: the resumed playback's jump. Asked only after the session consumed its first set: the session takes the counter's
  // value at its first look as the start value (replay.cpp play_plan), so a change made before that would be lost
  void clip_tick() {
    if (!clip_resume_pending) return;
    if (!play || play_path != clip_resume_path) {
      clip_forget();
      return;
    }
    const session::ReplayProgress& pr = play->progress();
    if (!pr.started || pr.sets == 0) return;
    session::ReplayControls& c = play->controls_mut();
    ++c.jump;
    c.jump_e = clip_resume_e;
    c.jump_n = clip_resume_n;
    c.paused = true;
    event("replay_clip_resumed", "{\"at\":[" + std::to_string(clip_resume_e) + "," + std::to_string(clip_resume_n) + "]}");
    clip_forget();
  }

  // ---------------------------------------------------------------- [3.5 HIZ-KAPI] the device speed test and the server gate
  // app/speedtest.h holds the threshold, the verdict and the gate decision; host/desktop/speedtest_job.cpp runs the test (one
  // EngineSession per process: like the video export it needs the emulator, so it never runs beside a match). The card (UiSpeed) is
  // app-owned: opened by the first-run offer, by a server room that needs a pass, by the server's SPEED_GATE refusal, or by Gelişmiş.
  SpeedReport spd;                       // the job's last report; Idle = no job
  int speed_stage = 0;                   // UiSpeed::stage
  int speed_why = 0;                     // UiSpeed::why (OFFER)
  uint32_t speed_serial = 0;
  bool speed_gate_on() const { return cfg.speed_gate && cfg.speed_supported; }
  std::string speed_key() const { return cfg.version + "/" + cfg.short_identity; }
  bool speed_running() const { return spd.state == SpeedReport::State::Running; }
  // what a room of this kind needs from this device (Allow, Warn: LAN only, Refuse: the relay would refuse a server room)
  bool speed_local_refusal = true;       // BLT2_SPEED_NO_LOCAL_GATE=1 (gates only): the app sends its honest flag but does not stop itself, so the relay's refusal can be tested
  speedtest::GateAnswer speed_answer(speedtest::Room kind) const {
    if (!cfg.speed_gate || !speed_local_refusal) return {speedtest::Gate::Allow, speedtest::Why::Ok};   // an automated TEST app (or BLT2_SPEED_GATE=0): no rules
    return speedtest::gate_for(kind, cfg.speed_supported, settings.speed, speed_key(), cfg.speed_device);
  }
  // the flag the next CreateRoom / JoinRoom carries (true = passed, or fixed hardware, or no rules for this app)
  void speed_to_lobby() {
    if (!svc.lobby) return;
    const bool ok = !cfg.speed_gate || speedtest::send_flag(cfg.speed_supported, settings.speed, speed_key(), cfg.speed_device);
    svc.lobby->set_speed(ok);
  }
  void speed_open(int why) {
    if (!speed_gate_on() || session_active) return;
    if (speed_stage == 2) return;   // running: its card stays
    speed_stage = 1;
    speed_why = why;
    ++speed_serial;
    problem.reset();
    event("speed_card", "{\"stage\":\"offer\",\"why\":" + std::to_string(why) + "}");
  }
  // before a room is made or joined: true = stop. Today never: a LAN room only warns, a server room is left to the relay's answer
  bool speed_blocks(speedtest::Room kind, const char* what) {
    const speedtest::GateAnswer a = speed_answer(kind);
    if (a.gate == speedtest::Gate::Allow) return false;
    if (a.gate == speedtest::Gate::Refuse) {
      // [HIZ-KAPI round 1] a server room is NOT refused here: the relay decides (--speed-gate on|off). The app only sends its honest
      // flag; when the relay answers SPEED_GATE the speed card opens (handled with the lobby errors). A relay with the gate off, or a
      // 3.1 relay, lets the device in, so the VPS switch is the one real switch.
      event("speed_server_no_pass", "{\"for\":" + jstr(what) + ",\"why\":" + std::to_string(int(a.why)) + "}");
      return false;
    }
    event("speed_warn", "{\"for\":" + jstr(what) + ",\"why\":" + std::to_string(int(a.why)) + "}");   // LAN: a warning, never a stop
    toast(a.why == speedtest::Why::Failed
              ? UiText("Bu cihaz hız denemesini geçemedi: odada yavaş kalabilir.", "This device did not pass the speed test: it may be slow in the room.")
              : UiText("Bu cihazın hızı denenmedi: odada yavaş kalabilir.", "This device's speed was not tested: it may be slow in the room."),
          ToastKind::Warn);
    return false;
  }
  bool speed_start() {
    if (!speed_gate_on() || speed_running()) return false;
    if (session_active || in_lobby()) {   // the test owns the emulator: never beside a match or a room
      toast(UiText("Hız denemesi için önce odadan çık.", "Leave the room before the speed test."), ToastKind::Warn);
      return false;
    }
    if (vexp.state == VideoExportReport::State::Running) {
      toast(str::video_busy());
      return false;
    }
    analysis_auto_yield("speedtest");   // [3.7 P-OZET]
    if (ana.state == AnalysisReport::State::Running) {   // [3.7 P-ANALIZ] the emulator is taken
      toast(str::analysis_busy());
      return false;
    }
    if (setup_blocks("speedtest")) return false;
    if (dirs.root.empty()) {   // nothing is kept in this run (no folder for the test's throw-away save)
      toast(UiText("Bu çalıştırmada hız denemesi yapılamıyor.", "The speed test cannot run in this run."), ToastKind::Warn);
      return false;
    }
    clear_problem();
    SpeedRequest r;
    r.cfg = base_session(0, "Bomber1");
    r.cfg.kind = session::SessionKind::Party;
    r.cfg.party_players = 8;
    r.cfg.save_path = (fs::u8path(dirs.root) / "speedtest-tmp" / "speed.sav").u8string();   // never the player's own save
    r.cfg.debug_port = 0;
    r.attempts = speedtest::kMaxAttempts;
    if (auto j = env("BLT2_SPEEDTEST_JSON"); j && !utf8::trim(*j).empty()) r.json_path = utf8::trim(*j);
    spd = SpeedReport{};
    spd.state = SpeedReport::State::Running;
    spd.result.verdict = speedtest::Verdict::None;
    speed_stage = 2;
    ++speed_serial;
    req.start_speedtest = std::move(r);
    event("speedtest_start", "{\"attempts\":" + std::to_string(speedtest::kMaxAttempts) + "}");
    return true;
  }
  void speed_cancel() {
    if (speed_running()) req.cancel_speedtest = true;
  }
  void speed_close() {
    if (speed_stage == 2) return;   // running: Vazgeç cancels, nothing else closes it
    if (speed_stage != 0) event("speed_card_closed", "{}");
    speed_stage = 0;
    if (spd.state != SpeedReport::State::Running) spd = SpeedReport{};
  }
  // the host's job report (every frame while it exists)
  void speed_report(const SpeedReport& r) {
    using S = SpeedReport::State;
    if (spd.state != S::Running || r.state == S::Idle) return;
    spd = r;
    if (r.state == S::Running) return;
    if (r.state == S::Cancelled) {
      speed_stage = 0;
      spd = SpeedReport{};
      toast(UiText("Hız denemesi iptal edildi.", "The speed test was cancelled."));
      event("speedtest_end", "{\"state\":\"cancelled\"}");
      return;
    }
    if (r.state == S::Failed) {
      speed_stage = 5;
      log("[speed] the test could not run: " + r.error);
      event("speedtest_end", "{\"state\":\"failed\",\"error\":" + jstr(r.error) + "}");
      return;
    }
    const speedtest::Record rec = speedtest::record_of(r.result, speed_key(), cfg.speed_device, wall_unix_s());
    if (rec.present) {   // a pass or a fail is kept (an invalid run is no verdict: nothing is stored)
      settings.speed = rec;
      save_now();
    }
    const speedtest::Verdict v = r.result.verdict;
    speed_stage = v == speedtest::Verdict::Pass ? 3 : v == speedtest::Verdict::Fail ? 4 : 5;
    char b[256];
    std::snprintf(b, sizeof b, "{\"state\":\"done\",\"verdict\":\"%s\",\"fps\":%.1f,\"p99_ms\":%.2f,\"attempts\":%d,\"why\":%s}",
                  speedtest::to_string(v), r.result.st.fps, r.result.st.p99_ms, r.result.attempts, jstr(r.result.why).c_str());
    event("speedtest_end", b);
  }
  // the first Home after Kurulum: the test is offered once (never in automation, never while a room or a match is up)
  void speed_first_run_tick() {
    if (!cfg.speed_first_run || !speed_gate_on() || settings.speed_offered || settings.speed.present) return;
    if (state != AppState::Home || session_active || in_lobby() || speed_stage != 0 || problem) return;
    if (setup_on) {
      setup_refresh(false);
      if (!setup.ready()) return;
    }
    settings.speed_offered = true;
    save_now();
    speed_open(0);
  }

  // [3.7 Q-IOS4] iOS: the expiry card, once, on the first home screen (never over a match, a room or the speed test's offer)
  bool expiry_shown = false;
  bool toast_hold = false;   // [3.7 Q-IOS4] the host says the toasts were not seen this frame (hold_toasts)
  void expiry_tick() {
    if (expiry_shown || cfg.expiry_days <= 0 || os() != Os::IOS) return;
    if (state != AppState::Home || session_active || in_lobby() || problem || speed_stage != 0) return;
    expiry_shown = true;
    UiToast u;
    u.id = next_toast_id++;
    u.text = str::ios_expiry(cfg.expiry_days);
    u.kind = ToastKind::Warn;
    u.ttl_s = 12.0f;   // a quiet notice that can be read: longer than a toast, not a card that must be closed
    u.wrap = true;     // the whole sentence, never "…"
    toasts.push_back(u);
    if (toasts.size() > 6) toasts.erase(toasts.begin());
    event("ios_expiry_notice", "{\"days\":" + std::to_string(cfg.expiry_days) + "}");
  }

  void begin_session(const session::SessionConfig& c, MatchKind kind) {
    if (okey) okey->cancel(), spk.own = true;   // [3.7 Z-ANAHTAR] no request while a match runs, and none of a film that is about to be cancelled
    if (speed_running()) req.cancel_speedtest = true;   // [HIZ-KAPI] the emulator is needed
    if (vexp.state == VideoExportReport::State::Running) video_cancel();   // [h265] the emulator is needed
    if (ana.state == AnalysisReport::State::Done || ana.state == AnalysisReport::State::Failed) ana = AnalysisReport{};   // [3.7 P-ANALIZ]
    if (ana.state == AnalysisReport::State::Running) analysis_drop("session");   // [3.7 P-ANALIZ] likewise: the analysis goes (a toast says so)
    req.start_session = c;
    if (c.input_config_path.empty()) seats.on = false;   // [3.7 Q-TABLETKOL] a match without this device's guests
    session_active = true;
    left_game = false;   // [3.5 DONUS-DUGME]
    sess_self_gone = sess_host_gone = false;   // [LDN-KART]
    sess_host_gone_s = 0;   // [T-CILA3 RV-LK-2]
    sess_host_gone_why.clear();
    sess_result_from_s = sess_result_last_s = -1;   // [T-CILA7 RV-LK-2]
    sess_seen_in_game = false;
    match_kind = kind;
    entry = MatchEntryView{};   // [3.7 X-GIRIS]
    rb.on = false;
    boot_started_s = now();
    auto_launched_at = now();
    state = AppState::Booting;
    if (!crash_marker.empty()) {
      std::ofstream f(fs::u8path(crash_marker), std::ios::trunc);
      f << "session started " << wall_unix_s() << "\n";
    }
    event("ui_screen", "{\"screen\":\"booting\"}");
  }

  void end_session(bool to_room) {
    if (rj.going && sp.rejoin && sp.session && session_active) {   // [REJOIN-1] the menu's leave during a return: "Vazgeç"
      sp.session = false;
      req.stop_session = true;
      session_active = false;
      req.input_blocked = false;
      rejoin_give_up("leave");
      return;
    }
    if (session_active && match_kind == MatchKind::Room && !sp.on) {   // [3.7 N-DONUS] the seat's own BYE: which path
      const char* why = end_cause ? end_cause : "app";
      log_file(std::string("[room] this station's match session ends (") + why + ", screen " + to_string(state) + (sess_self_gone ? ", seat gone" : "") +
          (sess_host_gone ? ", host gone" : "") + "): the relay gets its BYE");
      event("own_session_end", "{\"why\":" + jstr(why) + "}");
    }
    end_cause = nullptr;
    if (session_active) req.stop_session = true;
    if (session_active && match_kind == MatchKind::Room && !sp.on && in_lobby()) left_game = true;   // [3.5 DONUS-DUGME]
    if (session_active && match_kind == MatchKind::Room && !sp.on) {   // [3.7 X-GIRIS]
      lo_ended = in_lobby() && !launched_host && !entry.in_match();
      if (rejoin_useless()) rejoin_forget("never_in");
    }
    durum_match_end("session_end");   // [3.6 DURUM-UYGULAMA]
    session_active = false;
    req.input_blocked = false;
    take_reset_com();   // [BOT-1]
    end_recording(end_clean);   // [v22-replay] the host destroys the session before it steps again
    end_clean = false;
    if (!crash_marker.empty()) {
      std::error_code ec;
      fs::remove(fs::u8path(crash_marker), ec);
    }
    if (match_kind == MatchKind::Replay) {   // [v22-replay] back to Tekrarlar, the row just played focused
      end_playback();
      state = AppState::Replays;
      back_stack.clear();
      back_stack.push_back(replays_from);
      refresh_replays();   // the row just played is there on the board's first frame (focus_path)
      event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
      return;
    }
    if (to_room && in_lobby()) {
      state = AppState::Room;
    } else if (sp.on && sp.file) {   // [B5-2] a stored server replay ended: back to the Sunucu tab
      state = AppState::Replays;
      back_stack.clear();
      back_stack.push_back(replays_from);
      event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
      return;
    } else if (sp.on && !sp.rejoin && (sp.session || sp.finish_pending)) {   // [SEY-9] a watcher's view ended: the room list again
      state = room_or(AppState::Internet);   // [3.7 X-GIRIS]
    } else if (sp.on && sp.rejoin && !in_lobby()) {   // [3.5 KATIL-35] a returned player outside the room (kicked, link lost) lands on the Ana ekran, not on the Parti board
      state = AppState::Home;
    } else {
      state = match_kind == MatchKind::Party ? AppState::Party : AppState::Home;
      if (in_lobby()) state = AppState::Room;
    }
    back_stack.clear();
    event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
  }

  // "Tek Oyunculu": the old single-player launch (no network, no battle-lobby walk); `follow_auto_enter`: the
  // automation `single` verb keeps the setting, as in the Rust launcher
  // [3.5 KUCUK-4, ruling 255] `skip_intro`: the player's own start (Parti, BAŞLAT with one player; the automation verb
  // single_menu) skips the game's opening and title to its Select Mode; BLT2_SKIP_INTRO=0 turns it off. The automation verbs
  // single / single_ui keep the old boot (the gates' frame-keyed boot schedules).
  void start_single(bool follow_auto_enter = false, bool skip_intro = false) {
    if (!local_play_ok()) {   // [AND-OS] rulings s24, s49
      event("local_play_refused", "{\"kind\":\"single\"}");
      return;
    }
    if (session_active) {
      toast(str::already_open());
      return;
    }
    if (setup_blocks("single")) return;   // [v3-pub]
    clear_problem();
    std::string name = utf8::trim(settings.player_name);
    if (name.empty()) name = "Bomber1";
    session::SessionConfig c = base_session(0, name);
    c.kind = session::SessionKind::Single;
    c.auto_battle_walk = follow_auto_enter ? settings.auto_enter_battle_lobby : false;
    c.skip_intro = skip_intro && env("BLT2_SKIP_INTRO").value_or("") != "0";   // [KUCUK-4]
    {   // [REPLAY-SP] ruling 177: a single-player match is recorded like a room's (the console's input, frame by frame)
      replay::ReplayPlayer pl;
      pl.slot = 0;
      pl.name = name;
      c.replay_sink = begin_recording(std::string(), "single", {pl}, {0});
    }
    begin_session(c, MatchKind::Single);
    event("launched", "{\"slot\":0,\"host\":true,\"net\":false,\"single\":true}");
    toast(str::game_open(), ToastKind::Good);
  }

  // 2..8 players on this computer (Y1): input config next to the settings, then the party session
  void start_party(int n) {
    if (!local_play_ok()) {   // [AND-OS] rulings s24, s49
      event("local_play_refused", "{\"kind\":\"party\"}");
      return;
    }
    if (session_active) {
      toast(str::already_open());
      return;
    }
    if (setup_blocks("party")) return;   // [v3-pub]
    clear_problem();
    const std::string path = write_party_input_config(n, "party");
    std::string name = utf8::trim(settings.player_name);
    if (name.empty()) name = "Bomber1";
    session::SessionConfig c = base_session(0, name);
    c.kind = session::SessionKind::Party;
    c.party_players = n;
    c.input_config_path = path;
    c.auto_battle_walk = true;   // WP4_Y1 4.1: the host walk puts every virtual player in the room
    {   // [v22-replay] a party match is recorded as a room of this computer's players
      std::vector<replay::ReplayPlayer> players;
      std::vector<int> local;
      for (int i = 0; i < n && i < kMaxPlayers; ++i) {
        replay::ReplayPlayer pl;
        pl.slot = i;
        pl.name = party_display_name(static_cast<size_t>(i));
        players.push_back(pl);
        local.push_back(i);
      }
      c.replay_sink = begin_recording(std::string(), "party", players, local);
    }
    if (cfg.party_rec_arm) {   // [3.7 P-YEREL-PARTI] its server recording too (what "Sunucuya gönder" sends for this Party row)
      AppConfig::PartyRecArm a;
      if (c.replay_sink) a = {party_rec_dir(), own_watch8(), own_sim8(), own_engine_name()};
      std::string e;
      const bool armed = cfg.party_rec_arm(a, &e);
      if (!armed && !a.dir.empty()) log("[party_rec] this match's server recording is off: " + e);
      // [3.7 Y-NOKTA] (H-410) with its round points (`<id>.b5p`): the host's state capture runs in the recorded Party session
      // (as in a room the device hosts; BLT2_DURUM=0 turns it off), so an upload plays from any round as a LAN room's does
      if (armed && !a.dir.empty()) c.durum = durum_on();
    }
    begin_session(c, MatchKind::Party);
    event("launched", "{\"slot\":0,\"host\":true,\"net\":false,\"party\":" + std::to_string(n) + "}");
    toast(str::game_open(), ToastKind::Good);
  }

  void party_start() {
    const int n = std::max<int>(1, static_cast<int>(party.size()));
    event("party_start", "{\"players\":" + std::to_string(n) + "}");
    if (n <= 1) start_single(false, true);   // [KUCUK-4] straight to the game's menu
    else start_party(n);
  }

  void launch_room(const LaunchInstruction& in, const std::string& server_addr) {
    const bool wm = in.net_mode && *in.net_mode == "wm" && in.ticket.has_value();
    const bool role_host = in.role ? *in.role == "parent"
                                   : (in.host_slot ? *in.host_slot == in.assigned_slot : in.assigned_slot == 0);
    if (!wm) {   // the 2.0 session has no LocalMp wireless path (WP3): a legacy instruction cannot start
      report(ProblemCode::LaunchFailed, "legacy launch instruction without a relay ticket (" + server_addr + ")");
      event("launch_failed", "{\"error\":\"legacy launch instruction\"}");
      return;
    }
    if (setup_blocks("launch")) {   // [v3-pub] the Kurulum's game file went away after joining
      event("launch_failed", "{\"error\":\"setup\"}");
      // [v3 app polish, V3P-5] a v3 build's Kurulum file went away while it sat in the room: Kurulum is open now
      // (setup_blocks). The seat is given up instead of staying in the room with no session; Kurulum stays in front
      // with the reason on the row.
      if (in_lobby()) {
        leave_room();
        go(AppState::Setup);
      }
      return;
    }
    // [v22-party] V22_PARTY_NET.md 8c: a launch must carry exactly the local players this device asked the lobby to seat;
    // one that leaves them out (a server without the feature, a lobby that lost them) is refused, not started without them
    const int party_want = party_room_sent;
    const int party_got = in.party ? static_cast<int>(in.party->size()) : 0;
    if (party_want > 0 && party_got != party_want) {
      event("launch_failed", "{\"error\":\"party\",\"want\":" + std::to_string(party_want) + ",\"got\":" + std::to_string(party_got) + "}");
      party_refused("Sunucu yerel oyunculari maca almadi (" + std::to_string(party_want) + " istendi, " + std::to_string(party_got) +
                    " geldi).");
      return;
    }
    if (sp.on && !sp.rejoin && in_lobby()) spect_stop(true);   // [3.7 X-GIRIS] the next match starts while this member still sits in / watches the last one
    if (session_active) end_session(true);
    left_out = false;
    launched_host = role_host;
    lo_ended = lo_quit = false;
    rj.entered = -1;
    session::SessionConfig c = base_session(in.assigned_slot, in.player_name);
    c.kind = role_host ? session::SessionKind::RoomHost : session::SessionKind::RoomClient;
    if (party_got > 0) {   // pads P2..P(n+1) of this device drive its virtual players (session/party.cpp room mode)
      c.room_party_players = std::min(party_got, kMaxPlayers - 1);
      c.input_config_path = write_party_input_config(1 + c.room_party_players, "room");
    }
    c.relay_addr = in.relay_addr.value_or(relay_from_lobby(server_addr, local_ip, lobby_port));
    c.ticket = *in.ticket;
    rj.kicked = false;   // [3.7 X-GIRIS]
    if (in.rejoin && rejoin_possible()) rejoin_store(server_addr, in.room_id, in.assigned_slot, *in.rejoin);   // [3.5 REJOIN-SW] only where the return can run   // [REJOIN-1] [REJOIN-LAN] a server room, or a LAN room whose server child runs --rejoin on
    else if (rj.have) rejoin_forget("new_match");
    if (in.rejoin && !rejoin_possible()) log("[app] rejoin: the room offers a return but this build cannot do it (no spectator link / feature off): none is offered");
    {   // [v3 T2] ruling 69 F2: a room with host migration (the session watches for the host statue, REJECT 6, the link)
      const std::optional<LobbySnapshot> hs = svc.lobby ? svc.lobby->snapshot() : std::nullopt;
      c.hostmig = hs && room_hostmig(hs->room);
      session_hostmig = c.hostmig;
      host_gone_sent = false;
      relay_link.clear();
    }
    c.slot = in.assigned_slot;
    c.role = role_host ? "parent" : "child";
    // automation hook, parity with the Rust launcher's BLT2_ROOM_ENGINE (U3-3 mixed-engine gate): force this station's
    // engine; unset/auto = ruling 38 (JIT when this build's JIT is a lockstep-class member, else the interpreter)
    if (auto e = env("BLT2_ROOM_ENGINE")) {
      if (*e == "interp") c.engine = session::EngineChoice::Interp;
      else if (*e == "jit") c.engine = session::EngineChoice::Jit;
    }
    launched_slot = in.assigned_slot;
    notice = UiRoom::Notice{};   // [v3 T2] a new match: the room's old line goes
    {   // [v22-replay] the room's players as the lobby shows them; this device's seats are the local ones
      std::vector<replay::ReplayPlayer> players;
      std::vector<int> local{in.assigned_slot};
      std::string room_name;
      if (svc.lobby) {
        if (auto snap = svc.lobby->snapshot()) {
          room_name = snap->room.room_name;
          for (const LobbyPlayer& p : snap->room.players) {
            replay::ReplayPlayer pl;
            pl.slot = p.slot;
            pl.name = p.name;
            players.push_back(pl);
          }
        }
      }
      if (in.party)
        for (const auto& ps : *in.party) local.push_back(ps.slot);
      c.replay_sink = begin_recording(room_name, room_mode == RoomMode::Internet ? "internet" : "lan", players, local);
    }
    c.durum = durum_on();   // [3.6 DURUM-UYGULAMA] the core captures / loads (BLT2_DURUM=1; off by default)
    begin_session(c, MatchKind::Room);
    durum_match_begin(role_host, server_addr);
    toast(str::game_open(), ToastKind::Good);
    event("launched", "{\"slot\":" + std::to_string(in.assigned_slot) + ",\"host\":" + (role_host ? "true" : "false") +
                          ",\"net\":true,\"relay\":" + jstr(c.relay_addr) + ",\"party\":" + std::to_string(c.room_party_players) + "}");
  }

  // ---------------------------------------------------------------- lobby events
  void on_lobby_event(const LobbyEvent& e) {
    using K = LobbyEvent::Kind;
    switch (e.kind) {
      case K::Joined: {
        const bool rehomed = rh.active;   // [v3 T2] the re-homed room
        if (rehomed) rehome_done(e);
        const bool internet = is_internet(e.server_addr);
        room_mode = internet ? RoomMode::Internet : RoomMode::Lan;
        if (state == AppState::Internet || state == AppState::Lan || state == AppState::Advanced) room_origin = state;
        else room_origin = internet ? AppState::Internet : AppState::Lan;
        if (room_origin == AppState::Advanced) room_origin = AppState::Lan;
        clear_problem();
        if (rehomed) {
          toast(str::room_moved(), ToastKind::Good);
          event(e.job == "host" ? "room_created" : "room_joined",
                "{\"room\":" + jstr(e.detail) + ",\"server\":" + jstr(e.server_addr) + ",\"rehome\":true}");
        } else if (e.job == "host") {
          toast(internet ? str::room_created_internet() : str::room_created_lan(), ToastKind::Good);
          event("room_created", "{\"room\":" + jstr(e.detail) + ",\"server\":" + jstr(e.server_addr) +
                                    (internet ? ",\"internet\":true}" : "}"));
        } else {
          toast(str::joined_room(), ToastKind::Good);
          event("room_joined", "{\"room\":" + jstr(e.detail) + ",\"server\":" + jstr(e.server_addr) + "}");
        }
        {   // [3.5 SEC-8] the room is private when the host got its code, or when this device joined it with one
          const auto js0 = svc.lobby->snapshot();
          room_is_private = (js0 && js0->room.join_code.has_value()) || jc.sent;
          if (js0 && js0->room.join_code && e.job == "host") auto_code_file_write(*js0->room.join_code);   // [3.5 SEC-8] gate hook
          durum_test_lobby_write();   // [3.6 DURUM-ROLE] gate hook (BLT2_DURUM=1 + BLT2_DURUM_TEST_LOBBY only)
          jc.sent = false;
          join_code_close("joined");
        }
        chat_serial += 1;
        last_net_states.clear();
        last_owner_slot = -1;   // [v3 T2] the owner as the room was joined: a later change is announced
        statue_seen = false;
        notice = UiRoom::Notice{};
        if (rehomed && carry_notice) {   // [LDN-KART] the match lost with the server: its card survives the move
          notice = *carry_notice;
          notice_until_s = now() + 60.0;
        }
        carry_notice.reset();
        if (auto js = svc.lobby->snapshot()) {
          for (const auto& p : js->room.players) {
            if (p.is_host) last_owner_slot = p.slot;
          }
        }
        if (svc.lan) svc.lan->set_enabled(false);
        state = AppState::Room;
        back_stack.clear();
        event("ui_screen", "{\"screen\":\"room\"}");
        party_room_reset();
        if (!rehomed) {   // [v3.1 B11] the party as the room was entered; a room-screen change is undone when the room is left
          party_joined = party;
          party_joined_room = party_room;
          party_joined_valid = true;
          // [v3.1 CILA B11-R1] a Parti-board party that was left behind (party_room off) is not in this room: only P1 stays
          // in the working list (the board's party comes back in party_restore_joined when the room is left)
          if (!party_room && party.size() > 1) party.erase(party.begin() + 1, party.end());
        }
        send_local_players();   // [v22-party] before anybody can start: OYUNA BAŞLA waits until the room shows them
        break;
      }
      case K::RoomChanged: {
        on_room_changed();
        break;
      }
      case K::ChatLine: chat_serial += 1; break;
      case K::Launch:
        if (e.launch) launch_room(*e.launch, e.server_addr);
        break;
      case K::Ended: {
        room_is_private = false;   // [3.5 SEC-8]
        room_code.clear();   // [3.7 X-GIRIS]
        left_out = lo_ended = false;
        // [3.5 KATIL-35] kick 1 or 2 out of a running game (owner, 2 Dec 2026): the kicked player is offered the way back like anyone out
        // of a game (the red "Oyuna dön" on the list it lands on; the server kept its return key); the ban kick (the 3rd) and a device
        // that cannot return (no kept key / no spectator link) get the card as before and no key (SEC-8B)
        bool kick_return = false;
        if (e.problem == ProblemCode::Kicked || e.problem == ProblemCode::KickBanned) {   // [3.5 ODA-AT] or the ban kick
          event("kicked", e.problem == ProblemCode::KickBanned ? "{\"ban\":true}" : "{}");
          kick_return = e.problem == ProblemCode::Kicked && rj.have && !rejoin_useless() && !rj.going && rejoin_possible() && e.server_addr == rj.server;
          if (!kick_return) rejoin_forget("kicked");   // [3.5 SEC-8B] ruling 191 stays for the ban kick and for a device without a return
        }
        party_room_reset();   // [v22-party]
        party_restore_joined();   // [v3.1 B11]
        ProblemCode p = e.problem;
        if (e.net_error && is_internet(e.server_addr)) p = ProblemCode::InternetDown;
        event("session_ended", "{\"reason\":" + jstr(e.detail) + "}");
        end_cause = "session_error";   // [3.7 N-DONUS]
        if (session_active) end_session(false);
        if (kick_return) {   // [3.5 KATIL-35] no card: a toast says it, the list shows the red button
          rj.voluntary = true;
          rj.kicked = true;   // [3.7 X-GIRIS]
          rejoin_offer(true);
          clear_problem();
          toast(UiText("Oda sahibi seni odadan attı.", "The room owner kicked you from the room."), ToastKind::Warn);   // [3.6 TX-REV-2] short notices end with a full stop
        } else {
          report(p, e.detail);
        }
        if (state == AppState::Room || state == AppState::Home || state == AppState::Settings || is_session_state(state)) {
          state = room_origin;
          event("ui_screen", "{\"screen\":" + jstr(to_string(state)) + "}");
        }
        // [3.5 REJOIN-SW] a long absence (HOME for 25 s or more: the lobby takes the seat out after its stale time and the next poll
        // ends this lobby session) is not the end of the game: the relay keeps the seat as a statue and the kept key is good until the
        // match ends, so the card offers the return instead of the plain "Bağlantı koptu". Only the app's own lost link (not a closed
        // room, not a kick); a game that has ended since answers REJOIN_ENDED with its own card.
        if (p == ProblemCode::ConnectionLost && rj.have && !rj.going && rejoin_possible() && e.server_addr == rj.server) rejoin_offer(true);
        if (svc.lan) svc.lan->wake();
        break;
      }
      case K::ServerLost:   // [v3 T2] ruling 69 F2 S6
        on_server_lost(e);
        break;
      case K::Failed: {
        if (rh.active && (e.job == "host" || e.job == "join")) {   // [v3 T2] during the re-home: no card, go on
          log("[rehome] " + e.job + " failed: " + e.detail);
          event(e.job == "host" ? "host_failed" : "join_failed", "{\"error\":" + jstr(e.detail) + ",\"rehome\":true}");
          if (e.job == "host") rehome_skip("CreateRoom failed");
          else rh.joining = false;
          break;
        }
        if (e.job == "party" && party_push_kind != 0 && state == AppState::Room) {   // [v3.1 B11] a refused room-screen change
          event("room_local_refused", "{\"message\":" + jstr(e.detail) + ",\"kind\":" + std::to_string(party_push_kind) + "}");
          log("[party] room edit refused: " + e.detail);
          if (party_push_kind == 1) {   // back to the party as it was; the server kept its list
            party = party_prev;
            party_room = party_prev_room;
            party_room_sent = party_room_wanted();
            if (guest_names_prev) {   // [3.5 YEREL-AD] a refused rename: the old names come back
              settings.guest_names = *guest_names_prev;
              save_now();
            }
          }
          guest_names_prev.reset();
          party_room_seated = true;
          party_room_expect = -1;
          party_push_kind = 0;
          toast(server_text_shown(e.detail), ToastKind::Warn);   // [SEC-4 SEC1-13] a known reply, else generic
          break;
        }
        if (e.job == "party") {   // [v22-party] the server's refusal, verbatim on the card; the room is left
          party_refused(e.detail);
          break;
        }
        if (e.job == "options") {   // [v3.1 LCAP] a refused ceiling change: a status line (the room shows the real one)
          log("[lcap] " + e.detail);
          break;
        }
        if (e.job == "bet") {   // [v3.1 B13] a refused pick (the match just ended, an older server): a status line, no card
          log("[bahis] " + e.detail);
          break;
        }
        if (e.job == "chat" || e.job == "ready") {   // a lost chat line or ready toggle: a status line, no card
          log(e.detail);
          // [v3 app polish, V3P-8] the v3 server's chat rate limit says what to do
          toast(e.job == "chat" && e.problem == ProblemCode::RateLimited ? str::chat_too_fast() : str::send_failed(), ToastKind::Warn);
          break;
        }
        if (e.job == "kick") {   // [3.5 SEC-8] the host's removal did not go through: a status line, no card
          log("[kick] " + e.detail);
          toast(str::send_failed(), ToastKind::Warn);
          break;
        }
        if (e.job == "transfer") {   // [3.5 ODA-YETKI] the hand-over did not go through (the seat left, a game started): the room as it was
          log("[transfer] " + e.detail);
          event("transfer_failed", "{\"detail\":" + jstr(e.detail) + "}");
          toast(str::send_failed(), ToastKind::Warn);
          break;
        }
        if (e.job == "join" && jc.open && jc.busy && (e.problem == ProblemCode::RoomCodeWrong || e.problem == ProblemCode::RoomCodeThrottled)) {
          jc.busy = false;   // [3.5 SEC-8] the card stays open and says what is wrong (no problem card)
          jc.sent = false;
          jc.error = e.problem == ProblemCode::RoomCodeWrong ? 1 : 2;
          event("join_failed", "{\"error\":\"room code\"}");
          break;
        }
        if (e.job == "join" && jc.open) join_code_close("failed");   // any other refusal: the usual card
        jc.sent = false;
        if (e.problem == ProblemCode::SpeedGate) {   // [HIZ-KAPI] the dedicated server wants a pass: the speed card, not a problem card
          event("speed_refused", "{\"for\":\"server\",\"why\":0}");
          speed_open(settings.speed.present && !speedtest::record_passes(settings.speed) ? 2 : 1);   // [ruling 208] a pass stored under an older threshold reads as a fail
          break;
        }
        ProblemCode p = e.problem;
        if (e.net_error && is_internet(e.server_addr) && (e.job == "host" || e.job == "join")) p = ProblemCode::InternetDown;
        if (e.net_error && e.hint == NetHint::LocalNetwork && os() == Os::Windows) p = ProblemCode::LocalNetwork;
        report(p, e.detail);
        if (e.job == "host") event("host_failed", "{\"error\":" + jstr(e.detail) + "}");
        if (e.job == "join") event("join_failed", "{\"error\":" + jstr(e.detail) + "}");
        break;
      }
    }
  }

  // [REPLAY-FMT, NS-1 / KARNE-4] the recording of this room's match gets the server's seat map (aid, slot, name of each
  // seated member, as the match panel shows it from the lobby snapshot; written to the file when it changes): its replay
  // then names the right bomber. Every tick (the aids arrive with lobby polls that need not raise a room event).
  std::string rec_seats_sent;
  void rec_seats_step() {
    if (!rec || match_kind != MatchKind::Room || !svc.lobby) return;
    const auto snap = svc.lobby->snapshot();
    if (!snap || !snap->room.in_game) return;
    std::vector<replay::SeatEntry> sv;
    std::string key, js = "[";
    for (const auto& p : snap->room.players)
      if (p.aid && *p.aid >= 0 && *p.aid < kMaxPlayers && p.slot >= 0 && p.slot < kMaxPlayers) {
        sv.push_back(replay::SeatEntry{uint8_t(*p.aid), uint8_t(p.slot), p.name});
        key += std::to_string(*p.aid) + ":" + std::to_string(p.slot) + ":" + p.name + "|";
        js += std::string(js.size() > 1 ? "," : "") + "{\"aid\":" + std::to_string(*p.aid) + ",\"slot\":" + std::to_string(p.slot) + "}";
      }
    // [GEC-1] (closes BOT1-4 for device replays) a newcomer who plays a seat since a round start (the lobby's takers, done):
    // its name at its seat. It has no lobby slot, so the entry carries the lowest lobby slot no player and no other entry
    // uses (the SEAT chunk needs one 0..7; the roster reads the name from the entry for it). Same SEAT chunk version: every
    // reader reads it as before.
    if (snap->room.takers && !sv.empty()) {
      int used = 0;
      for (const auto& e : sv) used |= 1 << e.slot;
      for (const auto& p : snap->room.players)
        if (p.slot >= 0 && p.slot < kMaxPlayers) used |= 1 << p.slot;
      for (const Taker& t : *snap->room.takers) {
        if (!t.done || !t.aid || *t.aid <= 0 || *t.aid >= kMaxPlayers) continue;
        if (std::any_of(sv.begin(), sv.end(), [&](const replay::SeatEntry& e) { return e.aid == *t.aid; })) continue;
        int slot = 0;
        while (slot < kMaxPlayers && (used & (1 << slot))) ++slot;
        if (slot >= kMaxPlayers) break;
        used |= 1 << slot;
        sv.push_back(replay::SeatEntry{uint8_t(*t.aid), uint8_t(slot), t.name});
        key += std::to_string(*t.aid) + ":" + std::to_string(slot) + ":" + t.name + "|";
        js += ",{\"aid\":" + std::to_string(*t.aid) + ",\"slot\":" + std::to_string(slot) + ",\"joined\":true}";
      }
    }
    if (sv.empty() || key == rec_seats_sent) return;
    rec_seats_sent = key;
    event("replay_seats", "{\"seats\":" + js + "]}");
    rec->seats(std::move(sv));
  }

  void on_room_changed() {
    if (!svc.lobby) return;
    auto snap = svc.lobby->snapshot();
    if (!snap) return;
    // [v3 T2] ruling 69 F2: in a host-migration room the host's drop is announced by the statue toast below (the match
    // goes on) or ends the match (parent lost); its K1 toast is not shown
    const bool hm_room = room_hostmig(snap->room);
    const int parent_slot = hm_room ? match_parent_slot(snap->room) : -1;
    // K1 drop shown in a match: a member whose relay state turned "gone"
    std::vector<std::pair<int, std::string>> states;
    for (const auto& p : snap->room.players) {
      const std::string st = p.net_state.value_or("");
      const bool nobind = st == "gone" && p.gone_why.value_or("") == "nobind";   // [3.6 A-BAGLANAMAYAN] its relay session never came up
      if (session_active && match_kind == MatchKind::Room && snap->room.in_game && st == "gone") {   // [LDN-KART]
        if (p.slot == snap->slot) sess_self_gone = true;
        else if (p.is_host) {
          if (!sess_host_gone) {   // [T-CILA3 RV-LK-2] the first sight: when and why (the reason may arrive a poll later)
            sess_host_gone_s = now();
            const std::string d = "{\"slot\":" + std::to_string(p.slot) + ",\"why\":" + jstr(p.gone_why.value_or("")) + "}";
            event("sess_host_gone", d);
            log("[ldn-kart] sess_host_gone " + d);   // the app log too: real sessions write no status file
          }
          if (p.gone_why) sess_host_gone_why = *p.gone_why;
          sess_host_gone = true;
        }
      }
      if (nobind && p.slot == snap->slot && session_active && match_kind == MatchKind::Room && snap->room.in_game)
        self_nobind = true;
      states.emplace_back(p.slot, st);
      if (st == "gone" && p.slot != snap->slot && snap->room.in_game && !(hm_room && p.slot == parent_slot)) {
        const bool was_gone = std::any_of(last_net_states.begin(), last_net_states.end(),
                                          [&](const auto& x) { return x.first == p.slot && x.second == "gone"; });
        // [3.7 X-GIRIS] a member the match opened without has no bomber that could stand still: the sentence of one that never connected
        const auto& lo = snap->room.left_out;
        const bool outside = lo && std::find(lo->slots.begin(), lo->slots.end(), p.slot) != lo->slots.end();
        if (!was_gone)   // [3.5 VI-1] a deliberate leave (gone_why "left") has its own sentence; [3.6] so has a seat that never connected
          toast(nobind || outside ? str::member_nobind(p.name)
                : p.gone_why.value_or("") == "left" ? str::member_left_match(p.name) : str::member_dropped(p.name), ToastKind::Drop);
      }
    }
    last_net_states = std::move(states);
    if (session_active && match_kind == MatchKind::Room) {   // [3.6 A-BAGLANAMAYAN] the lobby undid a start whose host never bound
      // [3.7 X-ODA H-214] only the server's own two undo lines say that the START was undone; any other end of a match inside the first
      // minutes (the owner ended or left it, it was simply over) takes its ordinary path, as after 120 s
      int n_undo_host = 0, n_undo_none = 0;
      for (const std::string& line : snap->room.chat) {
        if (line.rfind("[Sistem] ", 0) != 0) continue;
        if (line.find(" oyuna baglanamadi (host); ") != std::string::npos) ++n_undo_host;
        else if (line.find("Oyun baslatilamadi (kimse baglanmadi)") != std::string::npos) ++n_undo_none;
      }
      if (snap->room.in_game) {
        sess_seen_in_game = true;
        sess_undo_host_seen = n_undo_host;
        sess_undo_none_seen = n_undo_none;
      } else if (sess_seen_in_game && now() - boot_started_s < 120.0) {
        sess_seen_in_game = false;
        if (n_undo_host > sess_undo_host_seen) {   // the room owner's own session never came up
          event("start_undone", "{}");
          log("[nobind] the room left in_game inside the first minutes: the start was undone (the host never connected)");
          end_session(true);
          toast(str::start_undone(), ToastKind::Warn);
        } else if (n_undo_none > sess_undo_none_seen) {   // nobody connected at all
          event("start_undone", "{\"why\":\"no_connect\"}");
          log("[nobind] the room left in_game inside the first minutes: the start was undone (nobody connected)");
          end_session(true);
          toast(str::start_undone_nobody(), ToastKind::Warn);
        }
      }
    }
    if (self_nobind) {   // [3.6 A-BAGLANAMAYAN] this device's own session never came up: the match goes on without it
      self_nobind = false;
      event("self_nobind", "{}");
      log("[nobind] the room dropped this station from the starting match: its relay session did not come up in time");
      end_session(true);
      left_out_mark();   // [3.7 X-GIRIS H-213] the match has no seat of this device to return to: a free seat is offered instead
      toast(str::you_nobind(), ToastKind::Warn);
      notice = UiRoom::Notice{UiRoom::NoticeKind::MatchDropped, std::string(), false};
      notice_until_s = now() + 60.0;
    }
    // [3.5 VI-1] someone left the room outside a match: say it once ("left" on purpose / "lost" the connection). The first state of
    // a room only sets the mark (a late joiner does not hear old departures); servers before VI-1 list none.
    {
      int newest = 0;
      if (snap->room.departed)
        for (const auto& d : *snap->room.departed) newest = std::max(newest, d.n);
      if (departed_room != snap->room_id) {
        departed_room = snap->room_id;
        departed_mark = newest;
      } else if (newest > departed_mark) {
        if (snap->room.departed && !snap->room.in_game)
          for (const auto& d : *snap->room.departed)
            if (d.n > departed_mark)
              toast(d.why == "left" ? str::member_left_lobby(d.name)
                    : d.why == "kicked" ? str::member_kicked_lobby(d.name)   // [3.5 SEC-8]
                                        : str::member_lost_lobby(d.name),
                    ToastKind::Info);
        departed_mark = newest;
      }
    }
    if (rj.have && snap->room_id == rj.room_id) {   // [REJOIN-1]
      const LobbyPlayer* me = nullptr;
      for (const auto& p : snap->room.players)
        if (p.slot == snap->slot) me = &p;
      if (!snap->room.in_game) left_game = false;   // [3.5 DONUS-DUGME]
      if (!snap->room.in_game && !rj.going) {
        rejoin_forget("match_over");
      } else if (snap->room.in_game && me && me->net_state.value_or("") == "gone") {
        if (rj.gone_since <= 0) rj.gone_since = now();   // rejoin_watch decides once it lasts (not the match's own end)
      } else {
        rj.gone_since = 0;
      }
    }
    if (hm_room) hostmig_room_changed(*snap);   // [v3 T2]
    std::string players = "[";
    for (size_t i = 0; i < snap->room.players.size(); ++i) {
      const auto& p = snap->room.players[i];
      if (i) players += ",";
      players += "{\"slot\":" + std::to_string(p.slot) + ",\"name\":" + jstr(p.name) + ",\"host\":" + (p.is_host ? "true" : "false") +
                 ",\"net\":" + (p.net_state ? jstr(*p.net_state) : std::string("null")) +
                 (p.gone_why ? ",\"why\":" + jstr(*p.gone_why) : std::string()) +   // [3.5 VI-1]
                 ",\"owner\":" + (p.owner_slot ? std::to_string(*p.owner_slot) : std::string("null")) +   // [v22-party]
                 ",\"aid\":" + (p.aid ? std::to_string(*p.aid) : std::string("null")) +   // [v3.1 NAME-SEAT]
                 ",\"slow\":" + (p.slow ? std::to_string(*p.slow) : std::string("null")) + "}";   // [v3.1 B9]
    }
    players += "]";
    // [v3.1 NAME-SEAT] the server's slot -> aid map, logged when it changes ("slot:aid" per seated member)
    std::string seats;
    for (const auto& p : snap->room.players) {
      if (p.aid) seats += (seats.empty() ? "" : " ") + std::to_string(p.slot) + ":" + std::to_string(*p.aid);
    }
    if (seats != last_seats) {
      log("[seats] slot:aid " + (seats.empty() ? std::string("-") : seats) + " (own slot " + std::to_string(snap->slot) + ")");
      last_seats = seats;
    }

    lcap_room_changed(*snap);   // [v3.1 B10]
    event("room_state", "{\"room\":" + jstr(snap->room_id) + ",\"in_game\":" + (snap->room.in_game ? "true" : "false") +
                            ",\"players\":" + players + "}");
    if (!snap->room.in_game) start_requested = false;
    if (party_room_expect >= 0) {   // [v22-party] the room shows this device's local players ([v3.1 B11] also after an edit)
      int mine = 0;
      for (const auto& p : snap->room.players) mine += (p.owner_slot && *p.owner_slot == snap->slot) ? 1 : 0;
      if (mine == party_room_expect) {
        party_room_seated = true;
        party_room_expect = -1;
        party_push_kind = 0;
        guest_names_prev.reset();   // [3.5 YEREL-AD]
        event("party_room_seated", "{\"players\":" + std::to_string(mine) + "}");
      }
    }
    room_local_resync();   // [v3.1 B11]
    auto_start_step(*snap);
  }

  // [v3.1 B10] a new match summary in the room: logged and, when this device owns the room, kept for its next "Oda kur"
  // (ruling 101: shown next to the stepper, never selected by itself)
  void lcap_room_changed(const LobbySnapshot& snap) {
    if (!snap.room.lcap || !snap.room.lcap->last) return;
    const MatchLcap& m = *snap.room.lcap->last;
    if (last_lcap_logged && *last_lcap_logged == m) return;
    last_lcap_logged = m;
    std::string slots;
    for (int x : m.slots) slots += (slots.empty() ? "" : ",") + std::to_string(x);
    log("[lcap] match summary: slow " + std::to_string(m.slow_pct) + "% cause " + m.cause + " [" + slots + "] rec L=" +
        std::to_string(m.rec_l) + " (wanted " + std::to_string(m.wanted_l) + ", used " + std::to_string(m.l_used) + ", ceiling " +
        std::to_string(m.l_max) + (m.late_fill ? ", late fill" : "") + ")");
    event("lcap_summary", "{\"slow_pct\":" + std::to_string(m.slow_pct) + ",\"cause\":" + jstr(m.cause) + ",\"rec_l\":" +
                              std::to_string(m.rec_l) + "}");
    bool host = false;
    for (const auto& p : snap.room.players) host = host || (p.slot == snap.slot && p.is_host);
    if (host && settings.lcap_last != m) {
      settings.lcap_last = m;
      save_now();
    }
  }

  // [v3 T2] ruling 69 F2: the owner changed (the lobby elects one at any time, also in a match), the match's host became a
  // statue (the match goes on). Toasts and automation events; the owner's OYUNA BAŞLA follows is_host as before.
  void hostmig_room_changed(const LobbySnapshot& snap) {
    int owner = -1;
    for (const auto& p : snap.room.players) {
      if (p.is_host) owner = p.slot;
    }
    if (owner >= 0 && last_owner_slot >= 0 && owner != last_owner_slot) {
      const LobbyPlayer* o = seat(snap.room, owner);
      const std::string name = o ? o->name : std::string();
      toast(owner == snap.slot ? str::owner_is_me() : str::owner_changed(name), ToastKind::Info);
      if (notice.kind != UiRoom::NoticeKind::MatchOverHostLeft || now() >= notice_until_s) {   // the match-over line stays
        notice = UiRoom::Notice{UiRoom::NoticeKind::OwnerChanged, name, owner == snap.slot};
        notice_until_s = now() + 15.0;
      }
      event("owner_changed", "{\"slot\":" + std::to_string(owner) + ",\"name\":" + jstr(name) + ",\"me\":" +
                                 (owner == snap.slot ? "true" : "false") + ",\"in_game\":" + (snap.room.in_game ? "true" : "false") + "}");
    }
    if (owner >= 0) last_owner_slot = owner;
    const bool statue = snap.room.match && snap.room.match->host_statue;
    if (statue && !statue_seen) {
      const int ps = snap.room.match->parent_slot;
      const LobbyPlayer* p = seat(snap.room, ps);
      if (ps != snap.slot)   // [3.5 VI-1]
        toast(p && p->gone_why.value_or("") == "left" ? str::host_left_statue(p->name) : str::host_statue(p ? p->name : std::string()), ToastKind::Drop);
      event("host_statue", "{\"slot\":" + std::to_string(ps) + "}");
    }
    statue_seen = statue;
    hostmig_session_follow(snap);
  }

  // [v3 T2] ruling 69 F2 (plan §3 F2 "Session"): what the running room session does with the lobby's match info.
  //  * the host became a statue and this station is a child: the session plays on to the first host-driven screen
  //    (set_match_host_gone -> MatchOverHostGone);
  //  * the host became a statue and this station IS that host (its app comes back: a frozen process, a network gap):
  //    its session is stale (the relay retired its ticket, S2-5): it ends quietly, the seat stays;
  //  * the parent was lost with no statue (before DataSharing, a 2-station room): the match ended natively; the
  //    session is torn down at once, before the game's error screen.
  void hostmig_session_follow(const LobbySnapshot& snap) {
    if (!session_active || match_kind != MatchKind::Room || !session_hostmig || !snap.room.match) return;
    const MatchInfo& mi = *snap.room.match;
    if (mi.host_statue && mi.parent_slot != launched_slot) {
      if (!host_gone_sent) {
        host_gone_sent = true;
        req.match_host_gone = true;
        event("match_host_gone", "{\"parent\":" + std::to_string(mi.parent_slot) + "}");
      }
    } else if (mi.host_statue && mi.parent_slot == launched_slot) {
      event("stale_session_ended", "{\"why\":\"host_statue\"}");
      log("[hostmig] this station's match goes on without it (host statue of its own slot): the stale session ends");
      end_session(true);
      toast(str::match_left_for_you(), ToastKind::Warn);
    } else if (mi.parent_lost && mi.parent_slot != launched_slot) {
      match_over_host_left("parent_lost");
    }
  }

  // [v3 T2] the match ended because its host left: the session goes, the seat stays, the card names the new owner
  void match_over_host_left(const std::string& why) {
    event("match_over_host_gone", "{\"why\":" + jstr(why) + "}");
    log("[hostmig] match over, the host left (" + why + ")");
    end_clean = true;   // [v22-replay] the match ended by itself (no error): the replay's END says clean
    if (session_active) end_session(true);
    std::string owner;
    bool me = false;
    if (svc.lobby) {
      if (auto s = svc.lobby->snapshot()) {
        for (const auto& p : s->room.players) {
          if (p.is_host) {
            owner = p.name;
            me = p.slot == s->slot;
          }
        }
      }
    }
    UiToast t;
    t.id = next_toast_id++;
    t.text = str::match_over_host_left(owner, me);
    t.kind = ToastKind::Warn;
    t.ttl_s = 10.0f;
    toasts.push_back(t);
    if (toasts.size() > 6) toasts.erase(toasts.begin());
    notice = UiRoom::Notice{UiRoom::NoticeKind::MatchOverHostLeft, owner, me};   // until the next match starts (or 60 s)
    notice_until_s = now() + 60.0;
  }

  // [LDN-KART] a room match ended by itself because of a drop (acceptance 1 of V35 LDN-KART; console 31e D18/D19): the
  // LDN link (or any other link under the room) may be fine, the app's own relay/lobby link is what dropped. Returns to the
  // room with a card that says whose it was: the room's owner left (or its console paused: the server went), or this
  // device was dropped. `server_lost` = the lobby's server (the owner's console) is gone. Texts are PROPOSALS.
  // [T-CILA7 RV-LK-2] the host was first seen "gone" while this station's game showed The Result, or at most
  // kResultHostWindowS after it left it (the Quit's fade-out; this station runs behind the host by the input delay and the
  // link's latency). A host gone before The Result came up (a drop in the battle) never counts.
  static constexpr double kResultHostWindowS = 3.0;
  bool host_gone_at_result() const {
    if (!sess_host_gone || sess_result_from_s < 0) return false;
    return sess_host_gone_s > sess_result_from_s && sess_host_gone_s - sess_result_last_s <= kResultHostWindowS;
  }

  void match_ended_by_drop(bool server_lost, const RoomDetail* lost_room = nullptr, int lost_slot = -1) {
    std::string owner;
    bool me = false;
    bool owner_known = false;
    bool owner_gone = false;   // [T-CILA2 RV-LK-1] the seat that still reads "owner" is the one that left
    const RoomDetail* room = lost_room;
    std::optional<LobbySnapshot> snap;
    if (!room && svc.lobby) {
      snap = svc.lobby->snapshot();
      if (snap) room = &snap->room;
    }
    const int my_slot = lost_room ? lost_slot : (snap ? snap->slot : -1);
    if (room) {
      for (const auto& p : room->players) {
        if (p.is_host) {
          owner = p.name;
          me = p.slot == my_slot;
          owner_known = true;
          owner_gone = p.net_state.value_or("") == "gone";
        }
      }
    }
    const bool host_left = !me && (server_lost || sess_host_gone) && !(sess_self_gone && !server_lost);
    const std::string drop_d = "{\"host_left\":" + std::string(host_left ? "true" : "false") + ",\"server_lost\":" +
                                     (server_lost ? "true" : "false") + ",\"self_gone\":" + (sess_self_gone ? "true" : "false") +
                                     ",\"host_gone\":" + (sess_host_gone ? "true" : "false") +
                                     // [T-CILA3 RV-LK-2] the host's reason and how long before this end it was seen gone
                                     (sess_host_gone ? ",\"host_why\":" + jstr(sess_host_gone_why) + ",\"host_gone_ago_ms\":" +
                                                           std::to_string(static_cast<long long>((now() - sess_host_gone_s) * 1000.0))
                                                     : std::string()) +
                                     "}";
    if (host_left && !server_lost && host_gone_at_result()) {
      // [T-CILA7 RV-LK-2] an ordinary end: the host pressed Quit on The Result and its session closed (BYE) a moment before this
      // station's own game quit (lockstep: it runs up to the input delay plus the link's latency behind the host); the lobby
      // reported the host "gone" in between. Not a drop: no card, no toast (INT-OLCUM KI-INT-3: 1 in 45 member finishes)
      const std::string d = "{\"host_why\":" + jstr(sess_host_gone_why) + ",\"host_gone_after_result_ms\":" +
                            std::to_string(static_cast<long long>((sess_host_gone_s - sess_result_from_s) * 1000.0)) +
                            ",\"result_left_ms\":" +
                            std::to_string(static_cast<long long>((sess_host_gone_s - sess_result_last_s) * 1000.0)) + "}";
      event("host_gone_at_result", d);
      log("[ldn-kart] host_gone_at_result " + d);
      return;
    }
    event("match_ended_by_drop", drop_d);
    log("[ldn-kart] match_ended_by_drop " + drop_d);   // [T-CILA3 RV-LK-2] the app log too (no names: flags and times only)
    UiRoom::Notice n;
    UiToast t;
    t.id = next_toast_id++;
    t.kind = ToastKind::Warn;
    t.ttl_s = 10.0f;
    if (host_left) {
      // [T-CILA2 RV-LK-1] the room's owner may still be the host that just left (the server is lost, or its seat is "gone"): the
      // strip must not say "<that host> starts the next game"; no name is shown until the room has a new owner
      if (!owner_known || server_lost || owner_gone) owner.clear();
      n = UiRoom::Notice{UiRoom::NoticeKind::MatchOverHostLeft, owner, false};
      t.text = str::match_over_host_left(owner, false);
    } else {
      if (rj.have && !rejoin_useless() && rejoin_possible()) return;   // [3.5 DONUS-DUGME] the red "Oyuna dön" button says it: no strip, no toast
      n = UiRoom::Notice{UiRoom::NoticeKind::MatchDropped, std::string(), false};
      t.text = str::match_dropped_for_you();
    }
    toasts.push_back(t);
    if (toasts.size() > 6) toasts.erase(toasts.begin());
    if (server_lost) {
      carry_notice = n;   // the re-home join resets the room's notice; this one comes back with it
    }
    notice = n;
    notice_until_s = now() + 60.0;
  }

  void auto_start_step(const LobbySnapshot& s) {
    if (!autocfg.start_players) return;
    const int n = *autocfg.start_players;
    bool am_host = false;
    for (const auto& p : s.room.players) {
      if (p.slot == s.slot) am_host = p.is_host;
    }
    const int count = static_cast<int>(s.room.players.size());
    if (!am_host || s.room.in_game || count < std::max(n, 1)) return;
    if (auto_starts_done >= autocfg.starts_max) return;
    if (now() - auto_last_start < 8.0) return;
    auto_starts_done += 1;
    auto_last_start = now();
    event("auto_start", "{\"players\":" + std::to_string(count) + "}");
    start_game();
  }

  void start_game() {
    if (!svc.lobby || !in_lobby()) return;
    if (party_room_pending() || lobby_busy("party")) {   // [v22-party] the local players are not in the room yet ([3.5 YEREL-AD] nor a rename under way)
      toast(UiText("Yerel oyuncular odaya giriyor…", "Your local players are joining the room…"), ToastKind::Warn);
      return;
    }
    start_requested = true;
    toast(str::starting_game());
    svc.lobby->start_game();
  }

  // ---------------------------------------------------------------- automation
  std::vector<std::pair<std::string, RoomSummary>> lan_rooms() const {
    std::vector<std::pair<std::string, RoomSummary>> v;
    if (svc.lan) {
      for (const auto& s : svc.lan->snapshot().servers) {
        for (const auto& r : s.rooms) v.emplace_back(s.addr, r);
      }
    }
    for (const auto& r : manual_rooms) {
      const bool dup = std::any_of(v.begin(), v.end(), [&](const auto& x) { return x.first == manual_addr && x.second.room_id == r.room_id; });
      if (!dup) v.emplace_back(manual_addr, r);
    }
    return v;
  }

  bool room_wanted(const RoomSummary& r, bool need_proto) const {
    return !r.in_game && r.player_count < r.max_players && (!need_proto || r.net_proto == kNetProto) &&
           (!autocfg.room_name || *autocfg.room_name == r.room_name);
  }

  void auto_join_once() {
    if (in_lobby() || lobby_busy("join")) return;
    if (autocfg.server) {   // a fixed lobby: list it and join the first open room
      if (!svc.lobby_client) return;
      LobbyClient* client = svc.lobby_client;
      const std::string addr = *autocfg.server;
      const int port = lobby_port;
      jobs.run("autolist", [this, client, addr, port]() {
        ClientRequest req;
        req.kind = ClientRequest::Kind::ListRooms;
        const LobbyResult r = client->request(addr, port, req, 1);
        if (!r.ok || r.response.kind != ServerResponse::Kind::RoomList) return;
        post_result([this, addr, rooms = r.response.rooms]() {
          for (const auto& x : rooms) {
            if (room_wanted(x, false)) {
              join(addr, x.room_id, x.player_count);
              return;
            }
          }
        });
      });
      return;
    }
    for (const auto& [addr, r] : lan_rooms()) {
      if (room_wanted(r, true)) {
        join(addr, r.room_id, r.player_count);
        return;
      }
    }
  }

  void inet_join_once() {
    if (in_lobby() || lobby_busy("join") || !inet) return;
    const auto st = inet->state();
    for (const auto& r : st.rooms) {
      if (room_wanted(r, true)) {
        join(st.addr, r.room_id, r.player_count);
        return;
      }
    }
  }

  void add_override(const std::string& field, const std::string& text) {
    UiTextOverride o;
    o.field = field;
    o.text = text;
    o.serial = ++serial;
    overrides.erase(std::remove_if(overrides.begin(), overrides.end(), [&](const UiTextOverride& x) { return x.field == field; }),
                    overrides.end());
    overrides.push_back(o);
  }

  void add_debug(const std::string& verb, const std::string& arg) {
    UiDebugCmd d;
    d.verb = verb;
    d.arg = arg;
    d.serial = ++serial;
    debug_cmds.erase(std::remove_if(debug_cmds.begin(), debug_cmds.end(), [&](const UiDebugCmd& x) { return x.verb == verb; }),
                     debug_cmds.end());
    debug_cmds.push_back(d);
  }

  // [v22-s1] V22-BGUARD: the card's answer goes to the session (only while a session runs; the UI shows the card only then)
  void answer_leave_guard(bool leave) {
    if (!session_active) return;
    req.leave_guard_answer = leave;
    event("leave_guard_answer", std::string("{\"leave\":") + (leave ? "true" : "false") + "}");
  }

  // ---------------------------------------------------------------- [v3-pub] Kurulum
  void open_setup() {
    if (!setup_on || state == AppState::Setup || is_session_state(state)) return;
    setup_refresh(false);
    if (!setup_first_run) back_stack.push_back(state);
    clear_problem();
    state = AppState::Setup;
    event("ui_screen", "{\"screen\":\"setup\"}");
    setup_event();
  }

  void files_in(const std::vector<std::string>& paths, int row) {
    if (!setup_on || setup.fixed()) {
      log("[setup] files ignored (not a v3 desktop build)");
      return;
    }
    if (state != AppState::Setup) {   // a drop on another screen never changes the game's files behind the player's back
      log("[setup] files ignored outside Kurulum");
      return;
    }
    int taken = 0;
    for (const std::string& p : paths) {
      const int r = setup.offer(p, row);
      event("setup_file", "{\"path\":" + jstr(p) + ",\"row\":" + std::to_string(row) + ",\"taken\":" + std::to_string(r) + "}");
      log("[setup] " + p + (r >= 0 ? " -> row " + std::to_string(r) : std::string(" refused")));
      if (r >= 0) ++taken;
    }
    if (taken > 0 || setup.stamp_withdrawn()) {
      setup.store(settings);   // remembered at once ("changes are saved by themselves"); a withdrawn ROM stamp too
      save_now();
    }
    setup_event();
  }

  void setup_recheck() {
    if (!setup_on) return;
    setup_refresh(true);
    if (setup.ready()) {
      setup.store(settings);
      save_now();
    }
    // [E-FREEBIOS] PROPOSAL texts (one file now)
    toast(setup.ready() ? UiText("Oyun dosyası hazır.", "The game file is ready.")
                        : UiText("Oyun dosyası hâlâ eksik ya da hatalı.", "The game file is still missing or wrong."),
          setup.ready() ? ToastKind::Good : ToastKind::Warn);
    setup_event();
  }

  void setup_continue() {
    if (!setup_on || state != AppState::Setup) return;
    setup_refresh(false);
    if (!setup.ready()) {
      toast(UiText("Önce oyun dosyasının doğru olması gerekiyor.", "The game file must be right first."), ToastKind::Warn);   // [E-FREEBIOS] PROPOSAL
      setup_event();
      return;
    }
    setup.store(settings);
    save_now();
    event("setup_done", setup.json());
    const bool was_first = setup_first_run;
    setup_first_run = false;
    if (!was_first && !back_stack.empty()) {
      back();
    } else {
      back_stack.clear();
      go(AppState::Home);
    }
    toast(UiText("Kurulum tamam.", "Setup done."), ToastKind::Good);
  }

  void run_command(const std::string& line) {
    // [3.7 X-MASTER] the server password never reaches the event log, not even from a test's command
    // ([3.7 Z-ANAHTAR] nor does the player's own Claude key)
    event("command", "{\"cmd\":" + jstr(line.rfind("ml_password ", 0) == 0 ? std::string("ml_password ***") : line.rfind("own_key save", 0) == 0 ? std::string("own_key save ***") : line) + "}");
    const auto sp = line.find(' ');
    const std::string verb = sp == std::string::npos ? line : line.substr(0, sp);
    const std::string arg = sp == std::string::npos ? std::string() : utf8::trim(line.substr(sp + 1));
    if (verb == "ui") {
      const auto sp2 = arg.find(' ');
      const std::string screen = sp2 == std::string::npos ? arg : arg.substr(0, sp2);
      const std::string rest = sp2 == std::string::npos ? std::string() : utf8::trim(arg.substr(sp2 + 1));
      if (screen == "setup") {   // [v3-pub] Kurulum (v3 builds only)
        open_setup();
      } else if (screen == "chat" || screen == "room_name" || screen == "evt_form" || screen == "evt_confirm" || screen == "evt_title") {   // [3.5 EVT-UI] the last three
        add_debug("ui " + screen, rest.empty() ? "on" : rest);
      } else if (screen == "p1pad") {
        show_p1_pad = rest != "off";
        add_debug("ui p1pad", rest.empty() ? "on" : rest);
      } else if (auto s = parse_screen(screen)) {
        if (*s == AppState::Controls) {
          std::string n = rest;
          while (!n.empty() && (n[0] == 'p' || n[0] == 'P')) n.erase(0, 1);
          const int k = std::atoi(n.c_str());
          open_controls((k < 1 ? 1 : (k > 8 ? 8 : k)) - 1, AppState::Settings);
        } else {
          go(*s);
          if (*s == AppState::Settings || *s == AppState::Advanced) {
            back_stack.clear();
            if (*s == AppState::Advanced) back_stack.push_back(AppState::Settings);
          }
        }
      }
    } else if (verb == "cast") {   // [3.7 P-LANCAST] `cast on|off`: the LAN room owner's switch, for the tests
      cast_set(utf8::trim(arg) == "on", "command");
    } else if (verb == "log_upload") {   // [3.6 H-GUNLUK-YUKLE] the log overlay's button, for the tests
      log_upload_start();
    } else if (verb == "replay_share") {   // [3.7 P-YEREL] `replay_share PATH|first|probe`: the row's "Sunucuya gönder", for the tests
      const std::string a = utf8::trim(arg);
      if (a == "probe") {
        share_board_opened();
        share_probe(true);
      } else {
        std::string p = a;
        if (a == "first" || a.empty()) {
          p.clear();
          for (const replay::ReplayInfo& r : rlist)
            if (p.empty() && share_file_of(r) >= 0) p = r.path;
        }
        share_start(p);
      }
    } else if (verb == "touch" && !kLiveChannel) {   // [3.7 Q-CUBUK] `touch tune ...` from the command file of a TEST app on a device (ui/ui_input.h)
      const bool ok = arg.rfind("tune", 0) == 0 && touch_tune_command(arg.substr(4));
      event("touch_tune", std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"tune\":" + touch_tune_json() + "}");
    } else if (verb == "ui_lang") {
      settings.language = upper_ascii(arg) == "EN" ? "en" : "tr";
      save_now();
    } else if (verb == "ui_notice") {
      const auto sp2 = arg.find(' ');
      const std::string code = sp2 == std::string::npos ? arg : arg.substr(0, sp2);
      const std::string detail = sp2 == std::string::npos ? std::string() : arg.substr(sp2 + 1);
      if (auto p = problem_from_code(code)) report(*p, detail);
      else clear_problem();
    } else if (verb == "ui_notice_detail" || verb == "ui_inet_edit" || verb == "ui_logs" ||
               verb == "ui_voice_menu" || verb == "ui_filter_menu") {   // [v3-voice] the Tab menu's voice page; [Y-OYUNFILTRE] the filter page
      add_debug(verb, arg.empty() ? "on" : arg);
    } else if (verb == "ui_ip") {
      add_override("ip", arg);
    } else if (verb == "ui_inet") {
      inet_input = arg;
      add_override("server", arg);
    } else if (verb == "inet_save") {
      const bool ok = save_server_address(inet_input);
      if (ok) add_debug("ui_inet_edit", "off");
      event("inet_saved", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
    } else if (verb == "ui_name") {
      settings.player_name = utf8::take_chars(arg, 10);
      add_override("name", settings.player_name);
      save_now();
      event("ui_name", "{\"name\":" + jstr(settings.player_name) + "}");
    } else if (verb == "ui_size") {
      int w = 0, h = 0;
      std::string a = arg;
      std::replace(a.begin(), a.end(), 'x', ' ');
      std::istringstream in(a);
      if (in >> w >> h && w > 0 && h > 0) {
        req.window_size = std::make_pair(w, h);
        event("ui_size", "{\"design\":[" + std::to_string(w) + "," + std::to_string(h) + "]}");
      }
    } else if (verb == "ui_listen") {
      for (const char* t : kPadTargets) {
        if (upper_ascii(arg) == t) {
          listening.active = true;
          listening.is_pad = true;
          listening.target = t;
        }
      }
    } else if (verb == "party_add" && state == AppState::Room) {   // [v3.1 B11] a pad-less local player from the room screen
      PartyMember m;
      m.pad_name = arg.empty() ? "Test pad" : arg;
      room_local_add(std::move(m), "command");
    } else if (verb == "party_remove" && state == AppState::Room) {   // `party_remove P3` / `party_remove 3`
      std::string n = arg;
      while (!n.empty() && (n[0] == 'p' || n[0] == 'P')) n.erase(0, 1);
      const int k = n.empty() ? static_cast<int>(party.size()) : std::atoi(n.c_str());
      if (k >= 2 && k <= static_cast<int>(party.size())) room_local_remove_index(static_cast<size_t>(k - 1), "command");
    } else if (verb == "party_add") {
      if (phone_one_player()) {   // [PARTY-MOB] ruling 175
        event("local_play_refused", "{\"why\":\"phone\",\"kind\":\"party_add\"}");
      } else if (party.size() < 8) {
        PartyMember m;
        m.pad_name = arg.empty() ? "Test pad" : arg;
        party.push_back(m);
        event("party_join", "{\"player\":" + std::to_string(party.size()) + ",\"pad\":" + jstr(arg) + "}");
      }
    } else if (verb == "party_remove") {
      std::string n = arg;
      while (!n.empty() && (n[0] == 'p' || n[0] == 'P')) n.erase(0, 1);
      const int k = n.empty() ? static_cast<int>(party.size()) : std::atoi(n.c_str());
      if (k >= 2 && k <= static_cast<int>(party.size())) {
        guest_names_leave(static_cast<size_t>(k - 1));   // [3.7 M-PARTI2 YA-2]
        party.erase(party.begin() + (k - 1));
      }
    } else if (verb == "guest_name") {   // [3.5 YEREL-AD] `guest_name 3 Ayse`: P3's name (P2..P8; no name = back to "Oyuncu N"), as the sheet would
      std::string n = arg;
      while (!n.empty() && (n[0] == 'p' || n[0] == 'P')) n.erase(0, 1);
      const int k = std::atoi(n.c_str());
      const size_t sp = n.find(' ');
      const std::string nm = sp == std::string::npos ? std::string() : n.substr(sp + 1);
      if (k >= 2 && k <= static_cast<int>(party.size())) guest_name_set(static_cast<size_t>(k - 1), nm, "command");
      else event("guest_name_refused", "{\"why\":\"no such guest\"}");
    } else if (verb == "party_start") {
      party_start();
    } else if (verb == "ready") {
      if (svc.lobby) svc.lobby->set_ready(arg != "off");
    } else if (verb == "chat") {
      if (!arg.empty() && svc.lobby) svc.lobby->send_chat(arg);
    } else if (verb == "shot") {
      std::string safe;
      for (char c : (arg.empty() ? std::string("shot") : arg)) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') safe.push_back(c);
      }
      req.screenshot_name = safe.empty() ? "shot" : safe;
    } else if (verb == "ip_connect") {
      if (!arg.empty()) direct_connect(arg);
    } else if (verb == "speedtest") {   // [3.5 HIZ-KAPI] `speedtest [start|cancel|close|ask]` (no argument = start)
      if (arg.empty() || arg == "start") speed_start();
      else if (arg == "cancel") speed_cancel();
      else if (arg == "close") speed_close();
      else if (arg == "ask") speed_open(0);
    } else if (verb == "speed_result") {   // [HIZ-KAPI] test hook: `speed_result pass|fail|none` sets the stored verdict of this build and device
      if (arg == "none") {
        settings.speed = speedtest::Record{};
      } else if (arg == "pass" || arg == "fail") {
        speedtest::Result r;
        r.verdict = arg == "pass" ? speedtest::Verdict::Pass : speedtest::Verdict::Fail;
        r.st.fps = arg == "pass" ? 200.0 : 40.0;
        r.st.p99_ms = arg == "pass" ? 9.0 : 30.0;
        settings.speed = speedtest::record_of(r, speed_key(), cfg.speed_device, wall_unix_s());
      }
      save_now();
    } else if (verb == "inet_host") {
      host_internet();
    } else if (verb == "inet_join") {
      inet_join_once();
    } else if (verb == "private") {   // [3.5 SEC-8] `private on|off`: the next room made is (not) private
      create_private = arg == "on" || arg == "1";
    } else if (verb == "kick") {      // [3.5 SEC-8] `kick <slot>`
      kick_seat(std::atoi(arg.c_str()));
    } else if (verb == "close_room") {   // [3.5 ODA-YETKI] the owner's "Odayı kapat" (in the room or in a game)
      close_room_owner();
    } else if (verb == "transfer") {     // [3.5 ODA-YETKI] `transfer <slot>`: the owner's "Sahipliği devret"
      transfer_owner(std::atoi(arg.c_str()));
    } else if (verb == "join_code") {   // [3.5 SEC-8] `join_code <code>`: types the code into the open card and presses Katıl
      join_code_submit(arg);
    } else if (verb == "host") {
      host_lan();
    } else if (verb == "join") {
      auto_join_once();
    } else if (verb == "start") {
      start_game();
    } else if (verb == "leave") {
      if (is_session_state(state)) end_session(true);
      leave_room();
    } else if (verb == "kill_runner") {
      if (session_active) end_session(true);
    } else if (verb == "single") {
      start_single(true);
    } else if (verb == "single_ui") {
      start_single(false);
    } else if (verb == "single_menu") {   // [KUCUK-4] the player's BAŞLAT with one player: the intro skipped (= party_start alone)
      start_single(false, true);
    } else if (verb == "quit") {
      quit();
    } else if (verb == "setup_file" || verb == "setup_pick") {   // [v3-pub] `setup_file <path>` = a drop, `setup_pick <row> <path>`
      int row = -1;
      std::string path = arg;
      if (verb == "setup_pick") {
        const auto sp3 = arg.find(' ');
        row = std::atoi(arg.substr(0, sp3).c_str());
        path = sp3 == std::string::npos ? std::string() : utf8::trim(arg.substr(sp3 + 1));
        if (row < 0 || row >= kSetupRows) {   // [F3] the board has row 0 ([E-FREEBIOS]); anything else is refused, never an index
          log("[setup] setup_pick: row " + std::to_string(row) + " is not 0, ignored");
          path.clear();
        }
      }
      if (!path.empty()) files_in({path}, row);
    } else if (verb == "setup_continue") {
      setup_continue();
    } else if (verb == "setup_recheck") {
      setup_recheck();
    } else if (verb == "party_room") {   // [v22-party] `party_room lan|internet|off`: the Parti board's "Odaya katıl / Oda kur"
      if (arg == "off") party_room_off("command");
      else party_to_room(arg == "internet" || arg == "inet" ? AppState::Internet : AppState::Lan);
    } else if (verb == "voice") {   // [v3-voice] `voice on|off`, `voice always on|off`, `voice volume N`, `voice mute N on|off`
      std::vector<std::string> w;
      for (size_t p = 0; p < arg.size();) {
        const size_t q = arg.find(' ', p);
        w.push_back(arg.substr(p, q == std::string::npos ? std::string::npos : q - p));
        if (q == std::string::npos) break;
        p = q + 1;
      }
      const bool on = w.size() > 1 && (w.back() == "on" || w.back() == "1");
      // [v3-voice2] RV-E3: `voice off` and `voice always` (Ayarlar' control) drop this run's toggle; `voice openmic` is the
      // toggle (this run only, nothing saved)
      if (w.size() == 1 && (w[0] == "on" || w[0] == "off")) {
        settings.voice_enabled = w[0] == "on";
        if (!settings.voice_enabled) open_mic_override.reset();
      } else if (w.size() == 2 && w[0] == "always") {
        settings.voice_always_on = on;
        open_mic_override.reset();
      } else if (w.size() == 2 && w[0] == "volume") settings.voice_volume = std::clamp(std::atoi(w[1].c_str()), 0, 200);
      // [v3-voice2] `voice mic N`, `voice aec|ns|agc on|off`, `voice togglekey K`, `voice openmic on|off` (= the toggle)
      else if (w.size() == 2 && w[0] == "mic") settings.voice_mic_gain = std::clamp(std::atoi(w[1].c_str()), 0, 200);
      else if (w.size() == 2 && w[0] == "aec") settings.voice_echo_cancel = on;
      else if (w.size() == 2 && w[0] == "ns") settings.voice_noise_suppress = on;
      else if (w.size() == 2 && w[0] == "agc") settings.voice_agc = on;
      else if (w.size() == 2 && w[0] == "togglekey") settings.voice_toggle_key = w[1];
      else if (w.size() == 2 && w[0] == "openmic") toggle_open_mic(on);
      // [3.6 MIK-TEST] `voice test on|off`, `voice testlisten on|off` (the board's button and box)
      else if (w.size() == 2 && w[0] == "test") mic_test_set(on, "automation");
      else if (w.size() == 2 && w[0] == "testlisten") mic_test_listen_set(on);
      else if (w.size() == 3 && w[0] == "mute") {
        const int k = std::atoi(w[1].c_str());
        if (k >= 0 && k < kMaxPlayers) voice_muted = on ? uint8_t(voice_muted | (1u << k)) : uint8_t(voice_muted & ~(1u << k));
      } else if (w.size() == 2 && w[0] == "key") settings.voice_ptt_key = w[1];
      else if (w.size() == 2 && w[0] == "pad" && voice_pad_name_ok(w[1])) settings.voice_ptt_pad = w[1];
      save_now();
      event("voice", "{\"enabled\":" + std::string(settings.voice_enabled ? "true" : "false") + ",\"always_on\":" +
                         (settings.voice_always_on ? "true" : "false") + ",\"always_on_now\":" +
                         (always_on_now() ? "true" : "false") + ",\"volume\":" + std::to_string(settings.voice_volume) +
                         ",\"muted\":" + std::to_string(voice_muted) + ",\"mic_gain\":" + std::to_string(settings.voice_mic_gain) +
                         ",\"aec\":" + (settings.voice_echo_cancel ? "true" : "false") + ",\"ns\":" +
                         (settings.voice_noise_suppress ? "true" : "false") + ",\"agc\":" + (settings.voice_agc ? "true" : "false") +
                         ",\"toggle_key\":" + jstr(settings.voice_toggle_key) + "}");
    } else if (verb == "guard") {   // [v22-s1] V22-BGUARD: `guard yes|no` answers the card as Evet / Hayır would
      answer_leave_guard(arg == "yes" || arg == "evet" || arg == "1");
    } else if (verb == "replays") {   // [v22-replay] the board
      go(AppState::Replays);
    } else if (verb == "replay_list") {   // [v22-replay] event replay_list: every file with its compat / flags
      refresh_replays();
      std::string list = "[";
      for (size_t i = 0; i < rlist.size(); ++i) {
        const replay::ReplayInfo& r = rlist[i];
        list += std::string(i ? "," : "") + "{\"path\":" + jstr(r.path) + ",\"compat\":" + jstr(replay::to_string(r.compat)) +
                ",\"partial\":" + (r.partial ? "true" : "false") + ",\"pinned\":" + (r.pinned ? "true" : "false") +
                ",\"seeds\":" + std::to_string(r.seeds) + ",\"ticks\":" + std::to_string(r.ticks) + ",\"rounds\":" +
                std::to_string(r.rounds) + ",\"duration_ms\":" + std::to_string(r.duration_ms) + ",\"size\":" +
                std::to_string(r.size_bytes) + ",\"kind\":" + jstr(r.room_kind) + ",\"clean\":" + (r.clean ? "true" : "false") + "}";
      }
      for (const KeptReplay& r : klist)   // [3.7 P-ANLAR] the kept server replays
        list += std::string(list.size() > 1 ? "," : "") + "{\"path\":" + jstr(r.path) + ",\"compat\":\"" + (!r.ok ? "damaged" : r.plays ? "ok" : "other_version") +
                "\",\"pinned\":true,\"rounds\":" + std::to_string(r.rounds) + ",\"duration_ms\":" + std::to_string(r.head.duration_ms) + ",\"size\":" +
                std::to_string(r.size) + ",\"kind\":\"server\"}";
      event("replay_list", "{\"entries\":" + list + "]}");
    } else if ((verb == "spectate" || verb == "spectate_ticket" || verb == "spectate_stop" || verb == "watch_ui" || verb == "watch_choose" ||
                verb == "watch_stop" || verb == "spectate_file") && !spect_available()) {   // [SEY-8] [SEY-9] off (BLT2_SPECTATE=0) or a build that cannot watch
      event("spectate_refused", "{\"why\":\"spectating is off (BLT2_SPECTATE=0) or this build cannot watch\"}");
    } else if (verb == "spectate") {   // [SEY-8] `spectate ROOM_ID [now|next]`: the lobby's SpectateRoom on the internet server
      spect_room_verb(arg);
    } else if (verb == "take") {   // [BOT-1] `take ROOM_ID [SERVER]`: a newcomer for a computer seat (BLT2_TAKEOVER=1)
      std::istringstream ts(arg);
      std::string troom, tserver;
      ts >> troom >> tserver;
      take_room_verb(troom, tserver);
    } else if (verb == "spectate_ticket") {   // [SEY-8] `spectate_ticket RELAY TICKET [next]`: straight to the relay (tests)
      spect_ticket_verb(arg);
    } else if (verb == "spectate_stop") {   // [SEY-8]
      spect_stop(true);
    } else if (verb == "spectate_file") {   // [B5-2] `spectate_file PATH`: a stored replay file (tests; the board's Oynat does the same)
      spect_file_open(arg);
    } else if (verb == "srep_tab" || verb == "srep_list" || verb == "srep_get" || verb == "srep_cancel" || verb == "srep_keep") {   // [B5-2] the Sunucu tab by verb
      if (!srv_available()) {
        event("srep_refused", "{\"why\":\"server replays need the spectator switch and a build that can play\"}");
      } else if (verb == "srep_tab") {
        if (state != AppState::Replays) go(AppState::Replays);
        srv_tab(arg != "off");
      } else if (verb == "srep_list") {
        srv_refresh();
      } else if (verb == "srep_get" || verb == "srep_keep") {   // `srep_get ID|first`, [3.7 P-ANLAR] `srep_keep ID|first`: the row's «Kaydet»
        std::string id = utf8::trim(arg);
        if (id == "first" && !sr.items.empty()) id = sr.items.front().id;
        if (verb == "srep_keep") srv_keep(id);
        else srv_open(id);
      } else {
        srv_cancel();
      }
    } else if (verb == "own_key" && okey) {   // [3.7 Z-ANAHTAR] (tests) the page's buttons: `own_key save KEY | check | erase | look`; the answers are "own_key" events
      if (arg.rfind("save ", 0) == 0) okey->save(utf8::trim(arg.substr(5)));
      else if (arg == "check") okey->check(session_active);
      else if (arg == "erase") okey->erase();
      else okey->look();
    } else if (verb == "ml_list" || verb == "ml_state" || verb == "ml_pick" || verb == "ml_password" || verb == "ml_master" || verb == "ml_pw_open") {
      // [3.7 X-MASTER] the server list by verb (tests): `ml_list` (asks the master), `ml_master ADDR` ("" = the default), `ml_pick IP:PORT`,
      // `ml_pw_open [IP:PORT]`, `ml_password PW [0]` (0 = this run only), `ml_state` (one "ml_state" event: the board as the UI gets it;
      // never a password or a key)
      const std::string t = utf8::trim(arg);
      if (verb == "ml_list") {
        ml.note.clear();
        ml_list();
      } else if (verb == "ml_master") {
        ml_set_master(t);
      } else if (verb == "ml_pick") {
        ml_pick(t);
      } else if (verb == "ml_pw_open") {
        ml_password_open(t);
      } else if (verb == "ml_password") {
        const auto sp = t.rfind(' ');
        const bool tail = sp != std::string::npos && (t.substr(sp + 1) == "0" || t.substr(sp + 1) == "1");
        ml_password(tail ? t.substr(0, sp) : t, !(tail && t.substr(sp + 1) == "0"));
      } else {
        UiServers u;
        ml_fill(u);
        static const char* const st_names[] = {"idle", "loading", "ready", "failed"};
        std::string rows = "[";
        for (const UiServerRow& r : u.rows) {
          if (rows.size() > 1) rows += ",";
          rows += "{\"addr\":" + jstr(r.addr) + ",\"name\":" + jstr(r.name) + ",\"version\":" + jstr(r.version) + ",\"players\":" +
                  std::to_string(r.players) + ",\"rooms\":" + std::to_string(r.rooms) + ",\"ping\":" +
                  (r.ping_ms < 0 ? std::string("null") : std::to_string(int(r.ping_ms + 0.5f))) + ",\"password\":" + (r.password ? "true" : "false") +
                  ",\"compatible\":" + (r.compatible ? "true" : "false") + ",\"remembered\":" + (r.remembered ? "true" : "false") +
                  ",\"current\":" + (r.current ? "true" : "false") + "}";
        }
        event("ml_state", "{\"available\":" + std::string(u.available ? "true" : "false") + ",\"state\":\"" + st_names[int(u.state)] +
                              "\",\"cached\":" + (u.cached ? "true" : "false") + ",\"master\":" + jstr(u.master) + ",\"note\":" + jstr(u.note) +
                              ",\"pw_addr\":" + jstr(u.pw_addr) + ",\"pw_note\":" + jstr(u.pw_note) + ",\"card\":" + std::to_string(ml_card()) +
                              ",\"rows\":" + rows + "]}");
      }
    } else if (verb == "stats_state" || verb == "stats_list" || verb == "stats_on" || verb == "stats_reset") {
      // [3.7 W-LIDER] the leaderboard by verb (tests): `stats_list [SORT]` (asks the internet server), `stats_on 1|0` (the switch),
      // `stats_reset`, `stats_state` (one "stats_state" event: the switch, the board's state and every row as the UI gets it)
      if (verb == "stats_list") {
        const std::string k = utf8::trim(arg);
        bool ok = false;
        for (int i = 0; i < kStatsSortCount; ++i) ok = ok || k == kStatsSorts[i];
        if (ok) lb.sort = k;
        lb.note.clear();
        lb_list();
      } else if (verb == "stats_on") {
        lb_toggle(utf8::trim(arg) == "1");
      } else if (verb == "stats_reset") {
        lb_reset();
      } else {
        UiStats u;
        lb_fill(u);
        auto rows = [](const std::vector<UiStatsRow>& v) {
          std::string o = "[";
          for (const UiStatsRow& r : v) {
            if (o.size() > 1) o += ",";
            o += "{\"r\":" + std::to_string(r.rank) + ",\"n\":" + jstr(r.name) + ",\"d\":" + jstr(r.device) + ",\"g\":" + (r.guest ? "true" : "false") +
                 ",\"v\":[";
            for (size_t i = 0; i < r.v.size(); ++i) o += (i ? "," : "") + std::to_string(r.v[i]);
            o += "]}";
          }
          return o + "]";
        };
        static const char* const st_names[] = {"idle", "loading", "ready", "failed", "off"};
        event("stats_state", "{\"available\":" + std::string(u.available ? "true" : "false") + ",\"on\":" + (u.on ? "true" : "false") +
                                 ",\"state\":\"" + st_names[int(u.state)] + "\",\"sort\":" + jstr(u.sort) + ",\"total\":" + std::to_string(u.total) +
                                 ",\"note\":" + jstr(u.note) + ",\"rows\":" + rows(u.rows) + ",\"mine\":" + rows(u.mine) + "}");
      }
    } else if (verb == "evt_state" || verb == "evt_refresh" || verb == "evt_answer" || verb == "evt_cancel" || verb == "evt_create" ||
               verb == "evt_create_in" || verb == "evt_cal" || verb == "evt_close_card" || verb == "evt_zone" || verb == "evt_note") {
      // [3.5 EVT-UI] the calendar by verb (tests): `evt_state` (one event line), `evt_refresh`, `evt_answer ID|first yes|no|maybe|none`,
      // `evt_cancel ID|first`, `evt_create DAY HH:MM Title...` (local), `evt_create_in SECONDS Title...` (SECONDS after the server's clock),
      // `evt_cal ID|first`, `evt_close_card [go]`. Nothing here when the switch is off or the server has no calendar.
      if (!evt_possible()) {
        event("evt_refused", "{\"why\":\"BLT2_EVENTS is off or no internet server\"}");
      } else if (verb == "evt_state") {
        std::string rows = "[";
        for (size_t i = 0; i < ev.items.size(); ++i) {
          const evt::Event& e = ev.items[i];
          rows += std::string(i ? "," : "") + "{\"id\":" + jstr(evt_short(e.id)) + ",\"title\":" + jstr(e.title) + ",\"start\":" +
                  std::to_string(e.start_unix) + ",\"yes\":" + std::to_string(e.yes_count()) + ",\"maybe\":" + std::to_string(e.maybe_count()) + ",\"no\":" + std::to_string(e.no_count()) +
                  ",\"me\":" + std::to_string(int(evt::my_answer(e))) + ",\"mine\":" + (evt_token_of(e.id) ? "true" : "false") + ",\"names\":[";
          for (size_t k = 0; k < e.answers.size(); ++k) rows += std::string(k ? "," : "") + jstr(e.answers[k].name) + "";
          rows += "]}";
        }
        rows += "]";
        UiEvents u;
        evt_fill(u);
        event("evt_state", "{\"available\":" + std::string(evt_available() ? "true" : "false") + ",\"avail\":" + std::to_string(int(ev.avail)) +
                               ",\"can_maybe\":" + (ev.maybe_ok ? "true" : "false") + ",\"state\":" + std::to_string(int(ev.st)) + ",\"reminder\":" + (ev.rem ? "true" : "false") + ",\"rem_title\":" +
                               jstr(ev.rem_title) + ",\"note\":" + jstr(ev.note) + ",\"home\":" + jstr(u.home_when + " | " + u.home_until) +
                               ",\"now\":" + std::to_string(evt_now()) + ",\"rows\":" + rows + "}");
      } else if (verb == "evt_refresh") {
        evt_list_start();
      } else if (verb == "evt_answer") {
        std::istringstream as(arg);
        std::string aid, aans;
        as >> aid >> aans;
        evt_do_answer(evt_resolve(aid), aans == "yes" ? 1 : aans == "no" ? 2 : aans == "maybe" ? 3 : 0);
      } else if (verb == "evt_cancel") {
        evt_do_cancel(evt_resolve(utf8::trim(arg)));
      } else if (verb == "evt_create") {
        std::istringstream as(arg);
        int day = 1;
        std::string hhmm;
        as >> day >> hhmm;
        std::string title;
        std::getline(as, title);
        const size_t colon = hhmm.find(':');
        const int mins = colon == std::string::npos ? 21 * 60 : std::atoi(hhmm.c_str()) * 60 + std::atoi(hhmm.c_str() + colon + 1);
        evt_do_create_local(utf8::trim(title), "", day, mins);
      } else if (verb == "evt_create_in") {
        std::istringstream as(arg);
        long long secs = 60;
        as >> secs;
        std::string title;
        std::getline(as, title);
        evt_do_create(utf8::trim(title), "", evt_now() + secs);
      } else if (verb == "evt_cal") {
        evt_do_calendar(evt_resolve(utf8::trim(arg)));
      } else if (verb == "evt_close_card") {
        ev.rem = false;
        if (utf8::trim(arg) == "go" && evt_available() && is_ui_screen(state)) go(AppState::Events);
      } else {
        ev.note.clear();
      }
    } else if (verb == "watch_ui") {   // [SEY-9] `watch_ui ROOM_ID`: the room list's "İzle" (opens İnternetten Oyna; the row is clicked once it is listed)
      if (state != AppState::Internet && !is_session_state(state)) go(AppState::Internet);
      su.auto_room = arg;
    } else if (verb == "watch_choose") {   // [SEY-9] `watch_choose now|next`: the question card's buttons
      spect_ui_choose(arg != "next");
    } else if (verb == "watch_stop") {   // [SEY-9] "Vazgeç" / the Tab menu's "İzlemeyi bırak"
      spect_user_stop();
    } else if (verb == "rejoin") {   // [REJOIN-1] "Oyuna geri dön" (the kept key)
      rejoin_start();
    } else if (verb == "rejoin_cancel") {   // [REJOIN-1] "Vazgeç"
      rejoin_give_up("verb");
    } else if (verb == "replay_play") {   // [v22-replay] `replay_play PATH` or `replay_play N` (N-th row, 0 = newest)
      std::string path = arg;
      if (!arg.empty() && arg.find_first_not_of("0123456789") == std::string::npos) {
        refresh_replays();
        const size_t k = static_cast<size_t>(std::atoi(arg.c_str()));
        path = k < rlist.size() ? rlist[k].path : std::string();
      }
      if (!path.empty()) play_replay(path);
    } else if (verb == "replay_export") {   // [h265] `replay_export PATH` or `replay_export N` (N-th row, 0 = newest)
      std::string path = arg;
      int value = 0;
      std::istringstream as(arg);   // [3.7 P-VIDEO2] `replay_export N [high] FILTER framed|bare`: with the window's choice
      std::string row, filter, frame;
      as >> row;
      if (!row.empty() && row.find_first_not_of("0123456789") == std::string::npos) {
        refresh_replays();
        const size_t k = static_cast<size_t>(std::atoi(row.c_str()));
        path = k < rlist.size() ? rlist[k].path : std::string();
        const bool high = auto_high(&as, &filter);
        as >> frame;
        DisplayFilter df = DisplayFilter::Standard;
        if (!filter.empty() && display_filter_from_string(filter, &df)) value = video_export_value(df, frame == "framed") | (high ? kVideoExportHigh : 0);
      }
      if (!path.empty()) export_replay(path, value);
    } else if (verb == "replay_analyse") {   // [3.7 P-ANALIZ] `replay_analyse PATH` or `replay_analyse N` (N-th row, 0 = newest): a row's «Analiz»
      std::string path = arg;
      if (!arg.empty() && arg.find_first_not_of("0123456789") == std::string::npos) {
        refresh_replays();
        const size_t k = static_cast<size_t>(std::atoi(arg.c_str()));
        path = k < rlist.size() ? rlist[k].path : std::string();
      }
      if (!path.empty()) analyse_replay(path);
    } else if (verb == "replay_analyse_server") {   // [3.7 P-ANALIZ] `replay_analyse_server ID`: a cached server row's «Analiz»
      analyse_server(arg);
    } else if (verb == "srep_keep_now") {   // [3.7 P-CILA4] tests: `srep_keep_now ID`: the end of «Kaydet» on a match that is here
      srv_keep_now(arg);
    } else if (verb == "replay_analyse_here") {   // [3.7 P-CILA4]
      analyse_watched();
    } else if (verb == "replay_analyse_file") {   // [3.7 P-ANALIZ] tests: `replay_analyse_file PATH` = a stored server replay file (.b5r)
      const std::string stem = fs::u8path(arg).stem().u8string();
      analyse_server_file(arg, srep::id_valid(stem) ? stem : std::string(), "test");
    } else if (verb == "replay_analyse_cancel") {
      analysis_cancel();
    } else if (verb == "replay_analyse_close") {
      analysis_close();
    } else if (verb == "replay_analysis_rows") {   // [3.7 P-ANALIZ] tests: `replay_analysis_rows server|device PATH`: the stored result's list
      std::istringstream as(arg);
      std::string kind, path;
      as >> kind;
      std::getline(as, path);
      path = utf8::trim(path);
      int moments = 0, stars = 0;
      const std::string rows = analysis_rows(path, kind == "server", &moments, &stars);
      event("replay_analysis_rows", "{\"path\":" + jstr(path) + ",\"moments\":" + std::to_string(moments) + ",\"stars\":" +
                                        std::to_string(stars) + ",\"rows\":" + rows + "}");
    } else if (verb == "replay_export_mix") {   // [3.5 VIDEO-SES] tests: `replay_export_mix MUSIC EFFECTS PATH` = the dialog's sliders, the bare video
      std::istringstream as(arg);
      int mus = 100, eff = 100;
      as >> mus >> eff;
      std::string path;
      std::getline(as, path);
      path = utf8::trim(path);
      if (!path.empty()) export_replay(path, video_export_value(DisplayFilter::Standard, false, mus, eff));
    } else if (verb == "replay_export_cancel") {
      export_cancel();
    } else if (verb == "replay_export_close") {
      export_close();
    } else if (verb == "replay_pause") {
      if (play) play->controls_mut().paused = arg.empty() ? !play->controls_mut().paused : (arg != "off");
      else if (spect_file_view()) {   // [B5-FMT2] the same verbs on a stored server replay
        this->sp.file_ctl.paused = arg.empty() ? !this->sp.file_ctl.paused : (arg != "off");
        spect_file_controls();
      }
    } else if (verb == "replay_speed") {
      if (play) play->controls_mut().speed = std::atoi(arg.c_str()) >= 4 ? 4 : (std::atoi(arg.c_str()) >= 2 ? 2 : 1);
      else if (spect_file_view()) {
        this->sp.file_ctl.speed = std::atoi(arg.c_str()) >= 4 ? 4 : (std::atoi(arg.c_str()) >= 2 ? 2 : 1);
        spect_file_controls();
      }
    } else if (verb == "replay_next") {
      if (play) ++play->controls_mut().next_round;
      else if (spect_file_view()) spect_file_round(true);   // [G-SUNUCU-NOKTA] a round point when the replay has them
    } else if (verb == "replay_prev") {   // [DURUM-TEKRAR] "Önceki tur" (device replays)
      if (play) ++play->controls_mut().prev_round;
      else if (spect_file_view()) spect_file_round(false);   // [G-SUNUCU-NOKTA] a server replay with round points
    } else if (verb == "replay_highlights") {   // [3.6 G-ONE-CIKAN-2] event replay_highlights: the list now (rows, keys, kinds)
      event("replay_highlights", hlp.rows_json());
    } else if (verb == "replay_highlight") {    // [3.6 G-ONE-CIKAN-2] `replay_highlight N`: row N, as the card's button
      hl_jump(std::atoi(arg.c_str()));
    } else if (verb == "replay_clip") {   // [3.7 P-KLIP] the player's «Paylaş» (the clip); [3.7 P-ANLAR] `replay_clip FILTER framed|bare [MUSIC EFFECTS]`
      std::istringstream as(arg);
      std::string filter, frame;
      int mus = 100, eff = 100;
      const bool high = auto_high(&as, &filter);
      as >> frame >> mus >> eff;
      DisplayFilter df = DisplayFilter::Standard;
      const bool said = !filter.empty() && display_filter_from_string(filter, &df);
      if (as.fail() && !as.eof()) mus = eff = 100;
      clip_replay(said ? video_export_value(df, frame == "framed", mus, eff) | (high ? kVideoExportHigh : 0) : 0);
    } else if (verb == "replay_mark") {   // [3.7 P-VIDEO1] `replay_mark N | stars | clear`: a row's mark, as the list's buttons
      const bool row = !arg.empty() && arg.find_first_not_of("0123456789") == std::string::npos;
      if (row) marks_change("row", std::atoi(arg.c_str()));
      else if (arg == "stars" || arg == "clear") marks_change(arg.c_str(), -1);
    } else if (verb == "replay_mark_video") {   // [3.7 P-VIDEO1] `replay_mark_video FILTER framed|bare captions|plain [MUSIC EFFECTS]`: «Video oluştur»
      std::istringstream as(arg);
      std::string filter, frame, cap;
      int mus = 100, eff = 100;
      const bool high = auto_high(&as, &filter);
      as >> frame >> cap;
      if (!(as >> mus >> eff)) mus = eff = 100;
      DisplayFilter df = DisplayFilter::Standard;
      display_filter_from_string(filter, &df);
      moments_video(video_export_value(df, frame == "framed", mus, eff) | auto_words(cap) | (high ? kVideoExportHigh : 0));
    } else if (verb == "replay_summary") {   // [3.7 P-OZET] `replay_summary playing|PATH|server:ID|N [high] FILTER framed|bare captions|plain [MUSIC EFFECTS]`
      std::istringstream as(arg);
      std::string target, filter, frame, cap;
      int mus = 100, eff = 100;
      as >> target;
      const bool high = auto_high(&as, &filter);
      as >> frame >> cap;
      if (!(as >> mus >> eff)) mus = eff = 100;
      DisplayFilter df = DisplayFilter::Standard;
      display_filter_from_string(filter, &df);
      const int value = video_export_value(df, frame == "framed", mus, eff) | auto_words(cap) | (high ? kVideoExportHigh : 0);
      int kind = 0;
      if (target == "playing") {
        kind = 2, target.clear();
      } else if (target.rfind("server:", 0) == 0) {
        kind = 1, target = target.substr(7);
      } else if (!target.empty() && target.find_first_not_of("0123456789") == std::string::npos) {
        refresh_replays();
        const size_t k = static_cast<size_t>(std::atoi(target.c_str()));
        target = k < rlist.size() ? rlist[k].path : std::string();
      }
      summary_video(target, kind, value);
    } else if (verb == "replay_spiker_file" && cfg.test_build) {   // [3.7 Z-FILM] `replay_spiker_file PATH|off`: the next films take their lines from it
      spiker_file = arg == "off" ? std::string() : arg;
    } else if (verb == "replay_auto_analysis") {   // [3.7 P-OZET] tests: `replay_auto_analysis PATH` = a match just recorded it
      analysis_auto_queue(arg);
    } else if (verb == "replay_clip_share") {   // [3.7 P-KLIP] the card's «Paylaş» / «Klasörü aç»
      clip_share(false);
    } else if (verb == "replay_clip_resume") {   // [3.7 P-KLIP] the card's «Tekrara dön»
      clip_resume();
    } else if (verb == "replay_exit") {
      if (session_active && match_kind == MatchKind::Replay) end_session(false);
      else if (spect_file_view()) spect_user_stop();
    } else if (verb == "replay_keep") {
      keep_current_replay();
    } else if (verb == "replay_record") {
      settings.replay_record = arg != "off";
      save_now();
    } else {
      log("[auto] bilinmeyen komut / unknown command: " + line);
      event("unknown_command", "{\"verb\":" + jstr(verb) + "}");
    }
  }

  // [3.7 P-VIDEO2] the video verbs' optional first word `high` («Kalite: Yüksek»), then the filter's name
  // captions | plain, each with "+spiker" ([3.7 Z-FILM] «Spiker» on)
  static int auto_words(const std::string& w) {
    return (w.compare(0, 8, "captions") == 0 ? kVideoExportCaptions : 0) | (w.size() > 7 && w.compare(w.size() - 7, 7, "+spiker") == 0 ? kVideoExportSpiker : 0);
  }
  static bool auto_high(std::istringstream* as, std::string* filter) {
    *as >> *filter;
    if (*filter != "high") return false;
    filter->clear();
    *as >> *filter;
    return true;
  }
  void auto_step() {
    if (!autocfg.active()) return;
    if (now() - auto_last_poll < 0.25) return;
    auto_last_poll = now();
    const std::string mode = autocfg.mode.value_or("");
    if ((mode == "host" || mode == "inet_host") && !auto_hosted) auto_code_file_clear();   // [3.5 SEC-8] a stale file of an earlier run
    if ((mode == "host" || mode == "inet_host") && !auto_hosted) durum_test_lobby_clear();   // [3.6 DURUM-ROLE] the same
    if (mode == "host" && !auto_hosted && !in_lobby()) {
      auto_hosted = true;
      host_lan();
    } else if (mode == "join" && !in_lobby()) {
      auto_join_once();
    } else if (mode == "inet_host" && !auto_hosted && !in_lobby() && inet && inet->state().reachable == std::optional<bool>(true)) {
      auto_hosted = true;
      host_internet();
    } else if (mode == "inet_join" && !in_lobby()) {
      inet_join_once();
    }
    if (autocfg.quit_after_launch && auto_launched_at >= 0 && !auto_quit_sent && now() - auto_launched_at >= *autocfg.quit_after_launch) {
      auto_quit_sent = true;
      event("auto_quit", "{\"after_s\":" + std::to_string(*autocfg.quit_after_launch) + "}");
      quit();
    }
  }

  // main.rs handle_exit: quitting never ends a running match for the others -- in a match we just stop polling
  // (the relay keeps us until the session ends); otherwise we leave the room synchronously.
  void quit() {
    req.quit = true;
    if (exit_handled) return;
    exit_handled = true;
    save_now();
    if (sp.on && !sp.rejoin) spect_stop(true);   // [SEY-9] a watcher closing the app leaves the room's watch seat (else the lobby frees it after 30 s)
    if (!svc.lobby) return;
    auto snap = svc.lobby->snapshot();
    // [3.5 ODA-KAPAT] the room's own device closing the app closes its LAN room, in a match too
    const bool in_game = snap && snap->room.in_game && session_active && !(match_kind == MatchKind::Room && room_on_own_lan_server());
    event("launcher_exit", std::string("{\"left_room\":") + (in_game ? "false,\"match_running\":true}" : "true}"));
    if (!in_game) svc.lobby->leave(true);
  }

  // ---------------------------------------------------------------- snapshot helpers
  UiRoomRow row_of(const std::string& addr, const RoomSummary& r, std::optional<float> rtt, RoomMode mode) const {
    UiRoomRow row;
    row.room_id = r.room_id;
    row.server_addr = addr;
    row.name = r.room_name;
    row.host_name = r.host_name;
    if (r.is_private()) {   // [3.5 SEC-8] the server sent placeholders; the lists draw their own words (a lock, "Özel oda"), the card names the room
      row.name = lang() == Lang::En ? "Private room" : "Özel oda";
      row.host_name.clear();
    }
    if (lang() == Lang::En && r.room_id == kChanOldServerRoomId && r.room_name == kChanOldServerRoom) {   // [3.7 T-CILA4] ruling 312
      row.name = kChanOldServerRoomEn;
      row.host_name = "Server";
    }
    row.players = r.player_count;
    row.max_players = r.max_players;
    row.in_game = r.in_game;
    row.compatible = r.net_proto == kNetProto;
    row.rtt_ms = rtt ? *rtt : -1.0f;
    row.mode = mode;
    row.supports_party = r.supports_party();   // [v22-party]
    row.is_private = r.is_private();           // [3.5 SEC-8]
    row.l_max = r.l_max ? *r.l_max : -1;       // [v3.1 LCAP]
    row.watchable = r.supports_spectate() && r.watch.has_value();   // [SEY-9] (ruling 289: a lobby room keeps its "İzle" = watch the next game)
    row.spectators = r.spectators ? *r.spectators : 0;
    row.spectators_max = r.spectators_max ? *r.spectators_max : 0;
    row.match_age_s = r.match_age_s ? *r.match_age_s : -1;
    // [GEC-1] empty seats too (free_seats); the host line names the empty seats when there is one (a newcomer goes there first)
    row.free_seats = r.free_seats ? *r.free_seats : 0;
    row.com_seats = r.com_seats ? *r.com_seats : 0;
    row.takeable = r.supports_takeover() && (row.com_seats > 0 || row.free_seats > 0);   // [BOT-1]
    row.take_label = str::take_button();
    row.take_seats = row.free_seats > 0 ? str::join_row_seats(row.free_seats) : str::take_row_seats(row.com_seats);
    return row;
  }

  bool lan_hint_visible(const ProbeSnapshot& p) const {
    return p.hint && *p.hint == NetHint::LocalNetwork && now() - p.hint_at_s < 30.0 && !hint_dismissed;
  }
};

// ═══════════════════════════════════════ AppMachine ═══════════════════════════════════════

AppMachine::AppMachine(AppConfig cfg, AppServices svc) : impl_(new Impl) {
  Impl& m = *impl_;
  m.cfg = std::move(cfg);
  m.svc = svc;
  m.env = m.cfg.env ? m.cfg.env : default_env();
  if (!m.svc.platform) m.own_platform = make_basic_platform(m.cfg.os);
  m.autocfg = AutoConfig::from_env(m.env);

  // data folders (storage.rs): BLT2_CONFIG_DIR, the consoles' fixed folder, or the F10 decision for base_dir
  std::optional<std::string> config_dir;
  if (auto v = m.env("BLT2_CONFIG_DIR"); v && !utf8::trim(*v).empty()) config_dir = *v;
  if (config_dir) {
    std::error_code ec;
    fs::create_directories(fs::u8path(*config_dir) / "saves", ec);
    m.dirs = DataDirs::config_dir(*config_dir);
    m.storage = true;
  } else if (m.cfg.os == Os::Switch || m.cfg.os == Os::Ps4 || is_mobile_os(m.cfg.os)) {   // [AND-OS] Android, [IOS-OS] iOS: the app's own folder (base_dir)
    const std::string d = user_data_dir_for(m.cfg.os, m.env).value_or(m.cfg.base_dir);
    std::error_code ec;
    fs::create_directories(fs::u8path(d) / "saves", ec);
    m.dirs = DataDirs::config_dir(d);
    m.dirs.location = Location::UserData;
    m.dirs.reason = Reason::BundleHasNoSaves;
    m.storage = true;
  } else if (!m.cfg.base_dir.empty()) {
    // [PKG-10] the build's rule (compile time, never a runtime switch): 2.x keeps its F10 rule, v3 never the app's folder
    m.dirs = resolve_data_dirs(m.cfg.base_dir, user_data_dir_for(m.cfg.os, m.env), kBundleRule);
    m.storage = !m.dirs.root.empty();   // "" only for a v3 build with no user folder at all: nothing is kept
  }
  bool first_start = true;   // [3.7 S-DIL] no saved settings yet
  if (m.storage) {
    std::string err;
    const int got = read_settings_text(m.dirs.settings, &m.saved_json, &err);   // [3.7 Q-IOS6] at most kSettingsFileMax bytes
    std::error_code ec;
    first_start = got == 0 && !fs::exists(fs::u8path(m.dirs.settings), ec);   // a file that cannot be opened is not a first start
    if (got != 0) {
      if (got < 0 || !settings_from_json(m.saved_json, m.settings, &err)) {
        m.settings = Settings{};   // serde failure -> defaults, as the Rust launcher
        m.log("[app] " + m.dirs.settings + ": " + err + " (defaults used)");
      }
    }
    m.crash_marker = (fs::u8path(m.dirs.root) / "blt2-session.marker").u8string();
    lobby_trust_set_file((fs::u8path(m.dirs.root) / "lobby_servers.txt").u8string());   // [SEC-2] first-use server keys
  }
  if (m.cfg.own_key && m.storage) {   // [3.7 Z-ANAHTAR] (a phone's data folder is always given and changes its path with an update: not in the name)
    Impl* p = &m;
    m.okey = std::make_unique<OwnKeyDesk>(m.cfg.own_key, own_key_scope(kAppDirName, is_mobile_os(m.cfg.os) ? std::string() : config_dir.value_or("")),
                                          OwnKeyDesk::Wire{[p](std::function<void()> f) { p->jobs.run(std::string(), std::move(f)); }, [p](std::function<void()> f) { p->post_result(std::move(f)); },
                                                           [p](const char* step, const std::string& more) { p->event("own_key", std::string("{\"step\":\"") + step + "\"" + more + "}"); }});
  }
  m.settings.net_backend = "wm";   // WP3: the 2.0 session has no LocalMp path
  if (first_start) {   // [3.7 S-DIL] ruling 489: the device's language once; save_now() below keeps it like a chosen one
    m.settings.language = first_language(m.cfg.device_language);
    m.log_file("[app] first start: device language '" + m.cfg.device_language + "' -> " + m.settings.language);
  }
  if (m.settings.language != "en") m.settings.language = "tr";
  m.settings.net_mac = ensure_net_mac(m.settings.net_mac);   // SW-MAC: invalid or the known Switch collision value -> fresh
  m.local_ip = m.platform().local_ip();
  if (m.local_ip.empty()) m.local_ip = "127.0.0.1";
  int port = m.cfg.default_lobby_port;
  if (m.settings.lobby_port != 0) port = m.settings.lobby_port;
  if (auto v = m.env("BLT2_LOBBY_PORT")) {
    const int p = std::atoi(utf8::trim(*v).c_str());
    if (p > 0 && p <= 65535) port = p;
  }
  m.lobby_port = port;
  // [v3 T2] the port of this app's own LAN server (host_lan, the re-home, caps.lan_port): BLT2_LAN_SERVER_PORT gives every
  // app of a one-machine test its own (the LAN list still probes lobby_port); unset = lobby_port, as before
  m.lan_server_port = port;
  if (auto v = m.env("BLT2_LAN_SERVER_PORT")) {
    const int p = std::atoi(utf8::trim(*v).c_str());
    if (p > 0 && p <= 65535) m.lan_server_port = p;
  }
  // [v3 T2] ruling 69 F2: BLT2_HOSTMIG (plan §4: on by default, off = T1 behaviour), then the caps every later CreateRoom /
  // JoinRoom carries
  m.hostmig = m.cfg.hostmig;
  if (auto v = m.env("BLT2_HOSTMIG")) {
    const std::string h = utf8::trim(*v);
    if (h == "0" || h == "off" || h == "false" || h == "no") m.hostmig = false;
    if (h == "1" || h == "on" || h == "true" || h == "yes") m.hostmig = true;
  }
  if (m.svc.lobby) m.svc.lobby->set_caps(m.my_caps());
  if (m.svc.lobby && m.take_flag()) {   // [BOT-1] BLT2_TAKEOVER=1: this app runs the round-start rule, so its rooms may take newcomers
    m.svc.lobby->set_take(true);
    m.log("[app] takeover (BLT2_TAKEOVER): on");
  }
  if (m.svc.lobby && m.spect_flag() && !m.cfg.watch_identity.empty()) {   // [SEY-8] BLT2_SPECTATE=1: rooms can be watched
    m.svc.lobby->set_spect(m.cfg.watch_identity, m.own_engine_name());
    m.log("[app] spectators (BLT2_SPECTATE): watch " + m.cfg.watch_identity.substr(0, 16) + ", engine " + m.own_engine_name());
  }
  m.sim_to_lobby();   // [REPLAY-SIMID] the simulation watch identity a --replays server keys stored matches by
  if (auto v = m.env("BLT2_SPEED_RESULT")) {   // [3.5 HIZ-KAPI] gates only: a stored verdict for this build and device (pass | fail | none)
    const std::string r = utf8::trim(*v);
    if (r == "none") m.settings.speed = speedtest::Record{};
    else if (r == "pass" || r == "fail") {
      speedtest::Result res;
      res.verdict = r == "pass" ? speedtest::Verdict::Pass : speedtest::Verdict::Fail;
      res.st.fps = r == "pass" ? 200.0 : 40.0;
      res.st.p99_ms = r == "pass" ? 9.0 : 30.0;
      m.settings.speed = speedtest::record_of(res, m.speed_key(), m.cfg.speed_device, wall_unix_s());
    }
  }
  if (auto v = m.env("BLT2_SPEED_NO_LOCAL_GATE"); v && utf8::trim(*v) == "1") m.speed_local_refusal = false;
  m.speed_to_lobby();   // [HIZ-KAPI] before the first CreateRoom / JoinRoom
  m.log(std::string("[app] host migration (BLT2_HOSTMIG): ") + (m.hostmig ? "on" : "off"));
  if (utf8::trim(m.settings.lobby_server_addr).empty()) m.settings.lobby_server_addr = m.local_ip + ":" + std::to_string(port);
  m.inet_input = m.settings.internet_server;
  m.save_now();   // once when missing or older (new MAC, new keys)
  // [v3-pub] Kurulum first: the remembered files (or the Switch's fixed ones) are checked; until all three are right the
  // app opens on Kurulum (the ROM is re-hashed only when its size or time changed since it was accepted)
  m.setup_on = m.cfg.v3_setup;
  if (m.setup_on) {
    m.setup.configure(m.cfg.setup_fixed_paths || m.cfg.os == Os::Switch || m.cfg.os == Os::Ps4, m.cfg.setup_allow);
    m.setup.load(m.settings);
    m.setup_refresh(false);
    if (m.setup.ready()) {
      m.setup.store(m.settings);   // a re-hashed ROM gets its new stamp
      m.save_now();
    } else {
      m.state = AppState::Setup;
      m.setup_first_run = true;
    }
    m.log(std::string("[setup] v3 Kurulum: ") + (m.setup.ready() ? "ready" : "needed") + (m.setup.fixed() ? " (fixed paths)" : ""));
    m.setup_event();
  }
  m.probe_identity();   // [E-FREEBIOS] FreeBIOS + generated firmware: once

  if (m.storage) m.videos_tidy();   // [3.7 P-TELEFON] (phones only)
  if (!m.crash_marker.empty()) {
    std::error_code ec;
    if (fs::exists(fs::u8path(m.crash_marker), ec)) {
      m.report(ProblemCode::Crashed, "crash marker from the previous run: " + m.crash_marker);
      fs::remove(fs::u8path(m.crash_marker), ec);
    }
  }
  m.rejoin_load();   // [REJOIN-1] a kept return key: the card offers "Oyuna geri dön" (it replaces the crash card)
  if (m.svc.lan) {
    m.svc.lan->start(m.local_ip, m.lobby_port);
    m.svc.lan->set_enabled(false);
  }
  if (m.svc.lobby_client) {
    m.inet = std::make_unique<InternetPoller>(*m.svc.lobby_client);
    m.inet->set_address(m.inet_addr());
    // [3.7 X-MASTER] tests: BLT2_SERVER_PASSWORD = the internet server's password for this run (as "Şifreyi hatırla" off; never logged)
    if (auto v = m.env("BLT2_SERVER_PASSWORD"); v && master::password_ok(*v) && !m.inet_addr().empty()) {
      const auto k = master::derive_key(*v);
      m.ml.run_keys[m.inet_addr()] = lchan::hex(k.data(), k.size());
    }
    m.ml_install_keys();   // [3.7 X-MASTER] the remembered password keys into the lobby channel
  }
  m.log("[app] base=" + m.cfg.base_dir + " mac=" + m.settings.net_mac + " lobby_port=" + std::to_string(m.lobby_port) +
        " local_ip=" + m.local_ip);
  if (m.storage) {
    m.log("[app] saves=" + m.dirs.saves + " settings=" + m.dirs.settings + " (" + reason_code(m.dirs.reason) + ")");
  }
  if (!m.dirs.note.empty()) m.log("[app] data: " + m.dirs.note);   // [PKG-10] v3 only
  m.event("launcher_start", "{\"local_ip\":" + jstr(m.local_ip) + ",\"port\":" + std::to_string(m.lobby_port) +
                                ",\"mac\":" + jstr(m.settings.net_mac) + ",\"short_id\":" + jstr(m.cfg.short_identity) + "}");
  if (m.autocfg.active()) {
    m.event("auto_begin", "{\"mode\":" + (m.autocfg.mode ? jstr(*m.autocfg.mode) : std::string("null")) + "}");
  }
}

AppMachine::~AppMachine() {
  Impl& m = *impl_;
  if (m.okey) m.okey->cancel();   // [3.7 Z-ANAHTAR] a request under way ends now
  m.jobs.join_all();   // jobs post results into impl_; they must finish before it goes
  m.inet.reset();
}

AppState AppMachine::state() const { return impl_->state; }
const Settings& AppMachine::settings() const { return impl_->settings; }
int AppMachine::late_cushion_in_force() const { return impl_->cush_in_force_now(); }   // [3.6 C-PAY-ODA]

// [3.6 TURBO-BOMBA, TURBO-AYAR ruling 292] the turbo bomb in force: only with the player's "Turbo bomba" setting on; then a room match
// follows the room (its creator's "Turbo bomba"), single player has it (no other player to be fair to); a local Party, a replay and
// everything outside a match have none
int AppMachine::bomb_turbo_in_force() const {
  const Impl& m = *impl_;
  if (!m.session_active || !m.settings.bomb_turbo) return 0;
  // (a watcher's own DS takes no input at all: the session's g_input_blocked keeps the turbo off there, as every key; a returning
  // player and a newcomer who takes a seat play their seat, so the rule is the room's, as for any member)
  if (m.match_kind == MatchKind::Room) return m.room_turbo_now();
  // [3.7 M-PARTI2, H-384] a returning player ("Oyuna dön") and a newcomer for a seat ("Yerine geç" / Katıl) run a Party session on the
  // room's stream: before 3.7 that read as a local Party (0). Their seat follows the room: the Spectating answer's turbo (a 3.7 server),
  // else the lobby room's when this device still sits in that room (a 3.6 server); else off. The turbo is plain key data (the seat's
  // keys go to the relay as REJOIN_KEYS), so every station sees the same keys (ruling 133).
  if (m.match_kind == MatchKind::Party && m.sp.on && m.sp.session && (m.sp.rejoin || m.sp.take)) return m.seat_turbo_now();
  if (m.match_kind == MatchKind::Single) return kTurboHalfDefault;
  return 0;
}

// [v3-voice] the voice seat: a LAN / İnternet room with this device's real slot and (SEC-3) its voice key from the lobby
std::optional<VoiceLink> AppMachine::voice_link() const {
  const Impl& m = *impl_;
  if (!m.cfg.voice_available || !m.settings.voice_enabled || !m.svc.lobby) return std::nullopt;
  const std::optional<LobbySnapshot> snap = m.svc.lobby->snapshot();
  // SEC-3 (SEC1-02): no voice without the seat's voice key (never the lobby token: B2V/2 servers give every seat a key)
  // [3.7 X-GIRIS] a member that took a seat in the running match speaks on that seat's voice (the others hear and see it there)
  const bool seat_voice = m.sp.on && m.sp.take && m.sp.voice_slot >= 0 && !m.sp.voice_key.empty();
  if (!snap || !snap->in_session || snap->room_id.empty() || !snap->voice_key || snap->voice_key->empty() || seat_voice) {
    // [3.5 RJ-SES] a returning station or a live newcomer outside the room (kicked, app restarted, "Yerine geç"): the voice
    // seat its own Spectating answer gave (a plain spectator gets none: no voice, as before)
    if (m.sp.on && (m.sp.rejoin || m.sp.take) && m.sp.voice_slot >= 0 && !m.sp.voice_key.empty() && !m.sp.server.empty()) {
      VoiceLink l;
      l.server = m.sp.server;
      l.room_id = m.sp.room_id;
      l.slot = m.sp.voice_slot;
      l.token = m.sp.voice_key;
      return l;
    }
    return std::nullopt;
  }
  VoiceLink l;
  l.server = snap->server_addr;
  l.room_id = snap->room_id;
  l.slot = snap->slot;
  l.token = *snap->voice_key;   // VoiceLink.token: the IKM of B2V/2's keys
  return l;
}

uint8_t AppMachine::voice_muted() const { return impl_->voice_muted; }

// [3.6 G-ONE-CIKAN] the recording's voice activity markers: others heard (not the ones this player muted) + this device's own
// transmission. A player with voice off sends nothing and is heard by nobody, so no station marks him.
void AppMachine::voice_activity(const UiVoice& v) {
  Impl& m = *impl_;
  if (!m.rec) return;
  uint8_t slots = 0;
  for (int i = 0; i < kMaxPlayers; ++i)
    if (v.seats[size_t(i)].speaking && !v.seats[size_t(i)].muted) slots = uint8_t(slots | (1u << i));
  if (v.talking) {
    if (const std::optional<VoiceLink> l = voice_link(); l && l->slot >= 0 && l->slot < kMaxPlayers) slots = uint8_t(slots | (1u << l->slot));
  }
  m.rec->talk(slots);
}
// [3.6 G-ONE-CIKAN-2] see app_api.h
void AppMachine::match_karne(const UiKarne& k) {
  Impl& m = *impl_;
  if (m.session_active && m.match_kind == MatchKind::Room) {   // [T-CILA7 RV-LK-2] The Result on screen (see sess_result_from_s)
    const double t = m.now();
    if (k.show) {
      if (m.sess_result_last_s < 0 || t - m.sess_result_last_s > 5.0) m.sess_result_from_s = t;   // a new stretch of The Result
      m.sess_result_last_s = t;
    }
  }
  if (m.rec) m.rec->karne(k);
  m.hl_tick(k);
}
bool AppMachine::voice_always_on_now() const { return impl_->always_on_now(); }   // [v3-voice2] RV-E3
AppMachine::VoiceMicTest AppMachine::voice_mic_test() const {   // [3.6 MIK-TEST]
  const Impl& m = *impl_;
  VoiceMicTest t;
  t.asked = m.mic_test;
  t.listen = m.mic_test && m.mic_test_listen;
  t.board = m.state == AppState::Voice;
  t.in_match = m.session_active;
  return t;
}
const DataDirs& AppMachine::data_dirs() const { return impl_->dirs; }

void AppMachine::apply(const std::vector<UiAction>& actions) {
  for (const auto& a : actions) apply(a);
}

void AppMachine::apply(const UiAction& a) {
  Impl& m = *impl_;
  Settings& s = m.settings;
  bool changed_settings = false;
  switch (a.kind) {
    case UiActionKind::None: break;
    case UiActionKind::Navigate: {
      const auto target = static_cast<AppState>(a.value);
      if (target == AppState::Setup) {   // [v3-pub] Gelişmiş's "Değiştir"
        m.open_setup();
        break;
      }
      if (!is_ui_screen(target)) break;
      if (target == AppState::Controls) {
        m.open_controls(a.index >= 0 ? a.index : m.controls_player, m.state);
      } else {
        m.go(target);
      }
      break;
    }
    case UiActionKind::Back:
      if (m.state == AppState::Setup && (m.setup_first_run || !m.setup.ready())) break;   // [v3-pub] Kurulum first
      if (m.state == AppState::Replays && m.video_card()) {   // [h265] Geri / B on the export card: İptal, then Tamam
        if (m.vexp.state == VideoExportReport::State::Running) m.export_cancel();
        else m.export_close();
        break;
      }
      if (m.state == AppState::Controls) {
        m.listening = UiListening{};
        const AppState to = m.controls_back;
        if (!m.back_stack.empty()) m.back_stack.pop_back();
        m.state = to;
        m.event("ui_screen", "{\"screen\":" + jstr(to_string(to)) + "}");
      } else {
        m.back();
      }
      break;
    case UiActionKind::HostLanRoom: m.host_lan(); break;
    case UiActionKind::HostInternetRoom: m.host_internet(); break;
    case UiActionKind::JoinRoom: m.join(a.text2, a.text, m.room_player_count(a.text2, a.text)); break;
    case UiActionKind::SetRoomPrivate: m.create_private = a.value != 0; break;   // [3.5 SEC-8]
    case UiActionKind::JoinCodeSubmit: m.join_code_submit(a.text); break;
    case UiActionKind::JoinCodeCancel: m.join_code_close("cancel"); break;
    case UiActionKind::SpeedStart: m.speed_start(); break;   // [3.5 HIZ-KAPI]
    case UiActionKind::SpeedCancel: m.speed_cancel(); break;
    case UiActionKind::SpeedClose: m.speed_close(); break;
    case UiActionKind::SpeedAsk: m.speed_open(0); break;
    case UiActionKind::DurumAnswer: m.durum_answer(a.index, a.value != 0, "ui"); break;   // [3.6 DURUM-UYGULAMA]
    case UiActionKind::DurumAppPart:
      if (m.durum_on() && m.session_active) m.req.durum_app_part = a.text;
      break;
    case UiActionKind::KickSeat: m.kick_seat(a.index); break;
    case UiActionKind::CloseRoom: m.close_room_owner(); break;          // [3.5 ODA-YETKI]
    case UiActionKind::TransferHost: m.transfer_owner(a.index); break;  // [3.5 ODA-YETKI] index = the lobby slot
    case UiActionKind::LeaveRoom:
      if (m.sp.on && !m.sp.rejoin && is_session_state(m.state)) {   // [SEY-9] the Tab menu's "İzlemeyi bırak"
        m.spect_user_stop();
        break;
      }
      if (is_session_state(m.state)) {
        // [3.5 ODA-KAPAT] the room's own device leaving during a match closes the room (a member's leave: the room stays)
        const bool closes = m.match_kind == MatchKind::Room && m.room_on_own_lan_server();
        if (m.match_kind == MatchKind::Room && !closes && m.rj.have) m.rj.voluntary = true;   // [3.5 DONUS-DUGME] ruling 269: the return stays offered, at once
        m.lo_quit = m.match_kind == MatchKind::Room;   // [3.7 X-GIRIS]
        m.end_cause = "user_leave";   // [3.7 N-DONUS] the player's own Odadan çık
        m.end_session(m.match_kind == MatchKind::Room);   // Odadan çık: the room stays (a second match can start)
        if (closes) m.leave_room();
      } else {
        m.leave_room();
      }
      break;
    case UiActionKind::StartMatch: m.start_game(); break;
    case UiActionKind::SetReady:
      if (m.svc.lobby) m.svc.lobby->set_ready(a.value != 0);
      break;
    case UiActionKind::SendChat: {
      const std::string msg = utf8::trim(a.text);
      if (!msg.empty() && m.svc.lobby) m.svc.lobby->send_chat(msg);
      break;
    }
    case UiActionKind::SetRoomName: s.new_room_name = utf8::trim(a.text); changed_settings = true; break;
    case UiActionKind::SetRoomLcap: {   // [v3.1 LCAP] the stepper; the room's (index 1) also becomes the next room's
      const int l = std::clamp(a.value, kLcapMin, kLcapMax);
      s.room_lcap = l;
      changed_settings = true;
      if (a.index == 1 && m.svc.lobby) {
        auto snap = m.svc.lobby->snapshot();
        bool host = false;
        for (const auto& p : snap ? snap->room.players : std::vector<LobbyPlayer>{}) host = host || (p.slot == snap->slot && p.is_host);
        if (snap && snap->room.lcap && host && !snap->room.in_game && !m.session_active) m.svc.lobby->set_room_l_max(l);
      }
      m.event("lcap_set", "{\"l\":" + std::to_string(l) + ",\"room\":" + (a.index == 1 ? "true" : "false") + "}");
      break;
    }
    case UiActionKind::SetRoomCush: {   // [3.6 C-PAY-ODA] the room's "Yetişme payı" (value -1 = Oyuncu, 0 | 1 | 2 | 4); index 1 = the
                                        // room's own (sent to the lobby); index 0 = the "Oda kur" panel's pick for the room about to
                                        // be created. [3.6 B-ONAY-278] Neither is kept for the next room and nothing is saved.
      const int c = room_cush_choice(a.value);
      if (a.index != 1) s.room_cush = c;
      if (a.index == 1 && m.svc.lobby) {
        auto snap = m.svc.lobby->snapshot();
        bool host = false;
        for (const auto& p : snap ? snap->room.players : std::vector<LobbyPlayer>{}) host = host || (p.slot == snap->slot && p.is_host);
        if (snap && snap->room.lcap && host && !snap->room.in_game && !m.session_active) m.svc.lobby->set_room_cush(c);
      }
      m.event("cush_set", "{\"cush\":" + (c == kRoomCushPlayer ? std::string("null") : std::to_string(c)) + ",\"room\":" +
                              (a.index == 1 ? "true" : "false") + "}");
      break;
    }
    case UiActionKind::SetRoomTurbo: {   // [3.6 TURBO-BOMBA] the room's "Turbo bomba" (value 0 = Kapalı; 1..4 = Açık with that many frames
                                         // pressed / released, the UI sends kTurboHalfDefault; anything else = Kapalı); index 1 = the room's own
                                         // (its owner, outside a match: SetRoomOptions), index 0 = the "Oda kur" panel's pick (memory only,
                                         // like the cush: ruling 278)
      const int t = turbo_choice(a.value);
      if (a.index != 1) s.room_turbo = t;
      if (a.index == 1 && m.svc.lobby) {
        auto snap = m.svc.lobby->snapshot();
        bool host = false;
        for (const auto& p : snap ? snap->room.players : std::vector<LobbyPlayer>{}) host = host || (p.slot == snap->slot && p.is_host);
        if (snap && snap->room.lcap && host && !snap->room.in_game && !m.session_active) m.svc.lobby->set_room_turbo(t);
      }
      m.event("turbo_set", "{\"turbo\":" + std::to_string(t) + ",\"room\":" + (a.index == 1 ? "true" : "false") + "}");
      break;
    }
    case UiActionKind::SetRoomCast:   // [3.7 P-LANCAST] the LAN room owner's "İnternetten izlenebilsin" (value 1 / 0)
      m.cast_set(a.value != 0, "ui");
      break;
    case UiActionKind::PlaceBet: {   // [v3.1 B13] a dead player's pick (value: ui/bahis.h bahis_action_value)
      const int seat = bahis_value_seat(a.value), pts = std::clamp(bahis_value_pts(a.value), 1, 8);
      const uint16_t key = bahis_value_key(a.value);
      const bool withdraw = seat == kBahisWithdraw;
      if (!withdraw && (seat < 0 || seat >= kMaxPlayers)) break;
      const int bettor = bahis_value_bettor(a.value);   // [v3.1 BAHIS2] -1 = this device's own seat, else a guest's lobby slot
      // [3.6 D-KAHIN] text = the pick's game tick of the round (decimal): SetBet `at` (the 5-second rule's input and the lock's marker)
      uint32_t at = 0;
      if (!a.text.empty() && a.text.size() <= 10 && a.text.find_first_not_of("0123456789") == std::string::npos) {
        const unsigned long long v = std::strtoull(a.text.c_str(), nullptr, 10);
        at = v <= 0xFFFFFFFFull ? uint32_t(v) : 0u;
      }
      m.event("bahis_pick", "{\"seat\":" + std::string(withdraw ? "-1" : std::to_string(seat)) + ",\"pts\":" + std::to_string(pts) +
                                ",\"key\":" + std::to_string(key) + ",\"bettor\":" + std::to_string(bettor) + ",\"at\":" + std::to_string(at) + "}");
      int rj_own_slot = -1;   // [3.6 D-KUCUK H-341] a returned station: its own seat's lobby slot (the lobby view's)
      if (m.sp.on && m.sp.rejoin && m.su.rj_bets)
        for (const auto& e : m.su.rj_seats)
          if (e.aid == m.sp.rejoin_aid) rj_own_slot = e.slot;
      if (rj_own_slot >= 0 && m.sp.idx >= 0) {   // its own seat, by its registration
        ClientRequest req;
        req.kind = ClientRequest::Kind::SetBet;
        req.room_id = m.sp.room_id;
        req.slot = bettor >= 0 ? bettor : rj_own_slot;
        req.player_token = m.sp.token;
        if (!withdraw) {
          req.bet_pick = seat;
          req.bet_pts = pts;
        }
        req.bet_rnd = key;
        if (a.index >= 0 && a.index <= 255) req.bet_alive = a.index;
        if (at != 0) req.bet_at = at;
        m.rj_bet_send(std::move(req));
      } else if (m.svc.lobby) m.svc.lobby->set_bet(withdraw ? std::nullopt : std::optional<int>(seat), pts, key, bettor, a.index >= 0 && a.index <= 255 ? a.index : -1, at);   // [BAHIS2] index = the alive mask
      break;
    }
    case UiActionKind::ConnectByIp: {
      const std::string addr = utf8::trim(a.text);
      if (addr.empty()) break;
      s.last_ip = addr;
      changed_settings = true;
      m.direct_connect(addr);
      break;
    }
    case UiActionKind::SaveServerAddress: {
      const bool ok = m.save_server_address(a.text);
      m.event("inet_saved", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
      break;
    }
    case UiActionKind::TestInternet: m.test_internet(); break;
    case UiActionKind::StopLanServer:
      if (m.svc.relay) {
        m.svc.relay->stop();
        m.toast(str::lan_server_stopped());
        m.event("server_stopped", "{}");
      }
      break;
    case UiActionKind::SetPlayerName: s.player_name = utf8::take_chars(a.text, 10); changed_settings = true; break;
    case UiActionKind::SetLanguage: s.language = a.value == static_cast<int>(Lang::En) ? "en" : "tr"; changed_settings = true; break;
    case UiActionKind::SetFullscreen:
      s.fullscreen = a.value == 0 ? "off" : (a.value == 1 ? "borderless" : "exclusive");
      m.req.fullscreen = static_cast<FullscreenMode>(std::clamp(a.value, 0, 2));
      changed_settings = true;
      break;
    case UiActionKind::ToggleFullscreen:
      s.fullscreen = s.fullscreen == "off" ? "borderless" : "off";
      m.req.fullscreen = s.fullscreen == "off" ? FullscreenMode::Off : FullscreenMode::Borderless;
      changed_settings = true;
      break;
    case UiActionKind::SetNameTags: s.show_name_tags = a.value != 0; changed_settings = true; break;
    case UiActionKind::SetFpsCounter: s.show_fps = a.value != 0; changed_settings = true; break;
    case UiActionKind::SetSound:
      s.sound = a.value != 0;
      m.req.sound_on = s.sound;
      changed_settings = true;
      break;
    case UiActionKind::SetTextureSmoothing: s.texture_upscale = a.value != 0 ? 2 : 1; changed_settings = true; break;
    case UiActionKind::SetAutoBattleMenu: s.auto_enter_battle_lobby = a.value != 0; changed_settings = true; break;
    case UiActionKind::SetLobbyPort:   // takes effect at the next start (as U1)
      s.lobby_port = std::clamp(a.value, 0, 65535);
      changed_settings = true;
      break;
    case UiActionKind::PartyAdd:
      if (m.phone_one_player()) {   // [PARTY-MOB] ruling 175
        m.event("local_play_refused", "{\"why\":\"phone\",\"kind\":\"party_add\"}");
        break;
      }
      if (m.mobile_os()) {   // [3.7 Q-TABLETKOL] ruling 450
        m.party_card_tap();
        break;
      }
      if (m.party.size() < 8) {
        m.party.push_back(PartyMember{});
        m.event("party_join", "{\"player\":" + std::to_string(m.party.size()) + ",\"pad\":\"\"}");
      }
      break;
    case UiActionKind::PartyRemove:
      if (m.state == AppState::Room) {   // [v3.1 B11] the X on a local player's card: index = its lobby slot
        m.room_local_remove_slot(a.index);
        break;
      }
      if (a.index >= 1 && a.index < static_cast<int>(m.party.size())) {
        m.guest_names_leave(static_cast<size_t>(a.index));   // [3.7 M-PARTI2 YA-2]
        m.party.erase(m.party.begin() + a.index);
      }
      break;
    case UiActionKind::GuestNameOpen: {   // [3.5 YEREL-AD] the pencil on a guest's card (mouse / touch / keyboard / the P1 pad's focus)
      size_t seat = 0;
      if (a.value == 1 && m.state == AppState::Room && m.svc.lobby) {   // the room screen: index = the guest's lobby slot (as PartyRemove)
        if (const std::optional<LobbySnapshot> snap = m.svc.lobby->snapshot()) {
          std::vector<int> mine;
          for (const auto& p : snap->room.players)
            if (p.owner_slot && *p.owner_slot == snap->slot) mine.push_back(p.slot);
          std::sort(mine.begin(), mine.end());
          const auto it = std::find(mine.begin(), mine.end(), a.index);
          if (it != mine.end()) seat = 1 + static_cast<size_t>(it - mine.begin());
        }
      } else if (a.index >= 1) {
        seat = static_cast<size_t>(a.index);
      }
      m.guest_entry_open(seat, a.value == 1, std::nullopt);
      break;
    }
    case UiActionKind::GuestNameCommit:
      if (m.ge.open) {
        const size_t seat = static_cast<size_t>(m.ge.seat);
        const bool ok = m.guest_name_set(seat, a.text, "sheet");
        (void)ok;
        m.guest_entry_close("commit");
      }
      break;
    case UiActionKind::GuestNameCancel: m.guest_entry_close("cancel"); break;
    case UiActionKind::PartyStart:
    case UiActionKind::StartSingle: m.party_start(); break;
    case UiActionKind::ControlsSelectPlayer:
      m.controls_player = std::clamp(a.index, 0, 7);
      m.listening = UiListening{};
      break;
    case UiActionKind::ControlsBeginListen:
      m.controls_player = std::clamp(a.index >= 0 ? a.index : m.controls_player, 0, 7);
      m.listening.active = true;
      m.listening.is_pad = a.value != 0;
      m.listening.target = a.text;
      break;
    case UiActionKind::ControlsCancelListen: m.listening = UiListening{}; break;
    case UiActionKind::ControlsCommitBinding: {
      const int p = std::clamp(a.index >= 0 ? a.index : m.controls_player, 0, 7);
      if (a.value != 0) {
        while (s.pads.pads.size() < 8) s.pads.pads.push_back(PadBindings{});
        s.pads.pads[static_cast<size_t>(p)].set(a.text, a.text2);
      } else if (std::string* k = key_slot(s.keybindings, a.text)) {
        *k = a.text2;
      }
      m.listening = UiListening{};
      changed_settings = true;
      break;
    }
    case UiActionKind::ControlsResetDefaults: {
      const int p = std::clamp(a.index >= 0 ? a.index : m.controls_player, 0, 7);
      while (s.pads.pads.size() < 8) s.pads.pads.push_back(PadBindings{});
      s.pads.pads[static_cast<size_t>(p)] = PadBindings{};
      if (p == 0) {
        s.keybindings = KeyBindings{};
        s.sonan_hide_key = kSonanHideKeyDefault;   // [3.6 D-SAHIP-CEVAP DAR-2] P1's "Varsayılana dön" brings the Son An key and button back too
        s.sonan_hide_pad = kSonanHidePadDefault;
      }
      changed_settings = true;
      break;
    }
    case UiActionKind::ControlsCyclePad: {   // "Başka kontrolcü seç": the next connected pad nobody else holds
      const int p = std::clamp(a.index >= 0 ? a.index : m.controls_player, 0, 7);
      if (p == 0 || p >= static_cast<int>(m.party.size()) || m.pads.empty()) break;
      PartyMember& mem = m.party[static_cast<size_t>(p)];
      size_t start = 0;
      for (size_t i = 0; i < m.pads.size(); ++i) {
        if (mem.pad_id && m.pads[i].id == *mem.pad_id) start = i + 1;
      }
      for (size_t k = 0; k < m.pads.size(); ++k) {
        const PadInfo& cand = m.pads[(start + k) % m.pads.size()];
        const bool taken = m.is_p1_pad(cand.id) ||
                           std::any_of(m.party.begin(), m.party.end(), [&](const PartyMember& x) { return x.pad_id && *x.pad_id == cand.id; });
        if (!taken) {
          mem.pad_id = cand.id;
          mem.pad_name = cand.name;
          mem.pad_path = cand.path;
          mem.pad_guid = cand.guid;
          break;
        }
      }
      break;
    }
    case UiActionKind::ControlsSetMovement: {
      const int p = std::clamp(a.index >= 0 ? a.index : m.controls_player, 0, 7);
      while (s.pads.pads.size() < 8) s.pads.pads.push_back(PadBindings{});
      const auto mv = static_cast<Movement>(a.value);
      s.pads.pads[static_cast<size_t>(p)].movement = mv == Movement::DPad ? "dpad" : (mv == Movement::LStick ? "lstick" : "both");
      changed_settings = true;
      break;
    }
    case UiActionKind::ControlsShowP1Pad: m.show_p1_pad = a.value != 0; break;
    case UiActionKind::MenuOpen:
      if (m.state == AppState::Match && m.match_kind != MatchKind::Replay && !m.spect_file_view()) {   // [v22-replay] no Tab menu (KI-5); [B5-FMT2] nor on a server replay
        m.state = AppState::MatchMenu;
        m.req.input_blocked = true;
        // single/party may pause; multiplayer never does, nor does a session on the room's stream: a watcher ([SEY-9]), and since 3.7
        // (M-DONUS, H-103 RJ-MENU-PAUSE) a returning player and a newcomer too: the menu paused the returner's own catch-up
        if (m.match_kind != MatchKind::Room && !m.menu_runs()) m.req.paused = true;
      }
      break;
    case UiActionKind::MenuClose:
      if (m.state == AppState::MatchMenu) {
        m.state = AppState::Match;
        m.req.input_blocked = false;
        if (m.match_kind != MatchKind::Room) m.req.paused = false;
      }
      break;
    case UiActionKind::ProblemFix:
      if (m.problem && m.problem->fix != FixKind::None) m.platform().open_fix(m.problem->fix);
      // [3.7 AYAR-AC] the probe's Local Network hint card has no app problem behind it (it is built in snapshot()): its fix button
      // carries the FixKind in the action's value, so the button did nothing on the Mac
      else if (!m.problem && a.value != 0 && a.value == int(make_problem(ProblemCode::LocalNetwork, m.os(), "").fix) && (m.state == AppState::Lan || m.state == AppState::Advanced) &&
               m.svc.lan && m.lan_hint_visible(m.svc.lan->snapshot()))
        m.platform().open_fix(FixKind(a.value));   // the card's own fix: Local Network settings (Mac), the firewall (Windows)
      break;
    case UiActionKind::ProblemDismiss:
      // the card on screen may be the prober's Local Network hint (no app problem): remember which hint was closed
      if (m.svc.lan && (m.problem ? m.problem->code == ProblemCode::LocalNetwork : m.lan_hint_visible(m.svc.lan->snapshot()))) m.hint_dismissed = true;
      if (m.su.ask) m.su.ask = false;   // [SEY-9] the question card closed: nothing starts
      else if (m.problem && m.problem->notice && m.sp.on && !m.sp.rejoin && !m.sp.session) {   // [SEY-9] the waiting card's X is "Vazgeç"
        m.spect_user_stop();
        break;
      }
      m.su.card = false;
      m.clear_problem();
      break;
    case UiActionKind::CopyText:
      m.req.copy_text = a.text;
      m.toast(m.room_is_private && !a.text.empty() && m.svc.lobby && m.svc.lobby->snapshot() && m.svc.lobby->snapshot()->room.join_code == a.text
                  ? str::code_copied()   // [3.5 SEC-8] the room code
                  : str::address_copied(),
              ToastKind::Good);
      break;
    case UiActionKind::OpenFolder:
      if (a.value == 0) m.platform().open_folder(m.dirs.logs.empty() ? m.dirs.root : m.dirs.logs);
      else m.platform().open_folder(m.dirs.root);
      break;
    case UiActionKind::Quit: m.quit(); break;
    case UiActionKind::BiosRecheck: break;   // [E-FREEBIOS] no BIOS card any more (the UI enum keeps the value)
    case UiActionKind::RejoinMatch: m.rejoin_start(); break;          // [REJOIN-1] the card's "Oyuna geri dön"
    case UiActionKind::RejoinGiveUp: m.rejoin_give_up("card"); break;   // [REJOIN-1] the card's "Vazgeç"
    case UiActionKind::SpectateRoom: m.spect_ui_open(a.text, a.text2); break;   // [SEY-9] "İzle"
    case UiActionKind::LeftOutGo: m.left_out_go(a.value == 1); break;          // [3.7 X-GIRIS] the room screen: 1 "Katıl", 0 "İzle"
    case UiActionKind::TakeSeat: m.take_room_verb(a.text, a.text2); break;    // [BOT-1] "Yerine geç"
    case UiActionKind::SpectateNow: m.spect_ui_choose(true); break;
    case UiActionKind::SpectateNext: m.spect_ui_choose(false); break;
    case UiActionKind::SpectateStop:
      m.spect_user_stop();
      if (a.value == 1) m.spect_guard_card();   // [3.6 S10-2] the Switch's memory guard ended the watch: say why
      break;
    case UiActionKind::SetVolume:   // task E (V21-SES): moving the slider while the sound is off turns it on
      s.volume = std::clamp(a.value, 0, 100);
      m.req.volume = s.volume;
      if (!s.sound) {
        s.sound = true;
        m.req.sound_on = true;
      }
      changed_settings = true;
      break;
    case UiActionKind::SetMusicVolume:     // [SES-AYRI-1] as SetVolume: moving a slider while the sound is off turns it on
    case UiActionKind::SetEffectsVolume:
      (a.kind == UiActionKind::SetMusicVolume ? s.music_volume : s.effects_volume) = std::clamp(a.value, 0, 100);
      m.req.mix_volume = std::make_pair(std::clamp(s.music_volume, 0, 100), std::clamp(s.effects_volume, 0, 100));
      if (!s.sound) {
        s.sound = true;
        m.req.sound_on = true;
      }
      changed_settings = true;
      break;
    case UiActionKind::SetLateCushionMax:   // [3.5 KUCUK-2] Gelişmiş "Yetişme payı": [KUCUK-3] 0 | 1 | 2 | 4 (anything else reads as 2); device only
      s.late_cushion_max = late_cushion_max_choice(a.value);
      m.req.late_cushion_max = m.cush_in_force_now();   // [3.6 C-PAY-ODA] a room's number stays in force; the setting is kept for later
      changed_settings = true;
      break;
    case UiActionKind::SetMenuSounds: s.menu_sounds = a.value != 0; changed_settings = true; break;   // [B1]
    case UiActionKind::SetSonAn: s.son_an = a.value != 0; changed_settings = true; break;   // [3.5 SONAN-35]
    case UiActionKind::SetBombTurbo: s.bomb_turbo = a.value != 0; changed_settings = true; break;   // [3.6 TURBO-AYAR] Ayarlar "Turbo bomba"
    case UiActionKind::SetTouchMode: s.touch_mode = std::clamp(a.value, 0, 2); changed_settings = true; break;   // [MUI-2]
    case UiActionKind::SetTouchHaptic: s.touch_haptic = a.value != 0; changed_settings = true; break;   // [MUI-2]
    case UiActionKind::SetTouchDpad: s.touch_dpad = std::clamp(a.value, 0, 1); changed_settings = true; break;   // [3.7 T-DPAD]
    case UiActionKind::SetMenuSoundSet: s.menu_sound_set = std::clamp(a.value, 1, 3); changed_settings = true; break;   // [B1]
    case UiActionKind::PartyToRoom:   // [v22-party] "Odaya katıl / Oda kur" on the Parti board
      m.party_to_room(a.value == 1 ? AppState::Internet : AppState::Lan);
      break;
    case UiActionKind::PartyRoomCancel:
      m.party_room_off("cancel");
      break;
    // [v22-replay] match replays (docs/V22_REPLAY_WIRE.md)
    case UiActionKind::ReplayPlay: m.play_replay(a.text); break;
    case UiActionKind::ReplayPin:
    case UiActionKind::ReplayUnpin:
    case UiActionKind::ReplayDelete:
      if (replay::ReplayStore* st = m.store()) {
        // [REPLAY-IDX] a deleted replay takes its round starts with it (by content: copies of it keep theirs until pruned)
        int idx_gone = 0;
        bool ana_gone = false;
        if (a.kind == UiActionKind::ReplayDelete) {
          const std::string content = replay::replay_content_id(a.text);
          if (std::shared_ptr<replay::RoundIndex> ix = m.round_index()) idx_gone = ix->drop_content(content);
          // [3.7 P-ANALIZ] its «Analiz» result goes with it (by content, as the round index); a job reading it stops first
          if (m.ana.state == AnalysisReport::State::Running && m.ana_file == a.text) m.analysis_cancel();
          if (const std::string dir = m.analysis_dir(); !dir.empty() && !content.empty()) ana_gone = replay::hl::analysis_drop(dir, content);
          if (ana_gone) m.ana_known.clear(), m.ana_sizes.reset(), m.ozet_known.clear();   // (a copy of the file loses its mark too)
          replay::moments::marks_drop(m.marks_dir(), content);   // [3.7 P-VIDEO1]
          replay::spiker::drop(m.spiker_dir(), content);   // [3.7 Z-FILM]
        }
        std::string err;
        const bool ok = Impl::server_file_path(a.text)   // [3.7 P-ANLAR] a kept server replay: only Sil
                            ? a.kind == UiActionKind::ReplayDelete && m.srv_kept_remove(a.text)
                        : a.kind == UiActionKind::ReplayPin   ? st->pin(a.text, &err)
                        : a.kind == UiActionKind::ReplayUnpin ? st->unpin(a.text, &err)
                                                              : st->remove(a.text, &err);
        if (!ok) m.log("[replay] " + std::string(to_string(a.kind)) + " " + a.text + ": " + err);
        m.event("replay_file", "{\"op\":" + jstr(to_string(a.kind)) + ",\"path\":" + jstr(a.text) + ",\"ok\":" +
                                   (ok ? "true" : "false") + ",\"index_deleted\":" + std::to_string(idx_gone) +
                                   ",\"analysis_deleted\":" + (ana_gone ? "true" : "false") + "}");
        m.rlist_dirty = true;
      }
      break;
    case UiActionKind::ReplayTogglePause:
      if (m.play) m.play->controls_mut().paused = !m.play->controls_mut().paused;
      else if (m.spect_file_view()) {   // [B5-FMT2] a stored server replay: the same bar
        m.sp.file_ctl.paused = !m.sp.file_ctl.paused;
        m.spect_file_controls();
      }
      break;
    case UiActionKind::ReplaySetSpeed:
      if (m.play) m.play->controls_mut().speed = a.value >= 4 ? 4 : (a.value >= 2 ? 2 : 1);
      else if (m.spect_file_view()) {
        m.sp.file_ctl.speed = a.value >= 4 ? 4 : (a.value >= 2 ? 2 : 1);
        m.spect_file_controls();
      }
      break;
    case UiActionKind::ReplayNextRound:
      if (m.play) ++m.play->controls_mut().next_round;
      else if (m.spect_file_view()) m.spect_file_round(true);   // [G-SUNUCU-NOKTA]
      break;
    case UiActionKind::ReplayPrevRound:   // [DURUM-TEKRAR]
      if (m.play) ++m.play->controls_mut().prev_round;
      else if (m.spect_file_view()) m.spect_file_round(false);   // [G-SUNUCU-NOKTA]
      break;
    case UiActionKind::ReplayHighlight:   // [3.6 G-ONE-CIKAN-2]
      m.hl_jump(a.value);
      break;
    case UiActionKind::ReplayExit:
      if (m.session_active && m.match_kind == MatchKind::Replay) m.end_session(false);
      else if (m.spect_file_view()) m.spect_user_stop();   // [B5-FMT2] Çık: back to the Sunucu tab
      break;
    case UiActionKind::ReplayKeepCurrent: m.keep_current_replay(); break;
    case UiActionKind::ReplayExport: m.export_replay(a.text, a.value); break;   // [h265] [3.5 VIDEO-CERCEVE] value = the dialog's choice
    case UiActionKind::ReplayExportCancel: m.export_cancel(); break;
    case UiActionKind::ReplayExportClose: m.export_close(); break;
    case UiActionKind::ReplayClip: m.clip_replay(a.value); break;              // [3.7 P-KLIP]
    case UiActionKind::ReplayClipShare: m.clip_share(false); break;
    case UiActionKind::ReplayClipResume: m.clip_resume(); break;
    case UiActionKind::ReplayMark: m.marks_change("row", a.value); break;   // [3.7 P-VIDEO1]
    case UiActionKind::ReplayMarkStars: m.marks_change("stars", -1); break;
    case UiActionKind::ReplayMarkClear: m.marks_change("clear", -1); break;
    case UiActionKind::ReplayMarkVideo: m.moments_video(a.value); break;
    case UiActionKind::ReplaySummary: m.summary_video(a.text, a.index, a.value); break;   // [3.7 P-OZET]
    case UiActionKind::ReplayAnalyse:   // [3.7 P-ANALIZ] value 1 = a server replay (text = its id)
      if (a.value == 1) m.analyse_server(a.text);
      else if (a.value == 2) m.analyse_watched();   // [3.7 P-CILA4]
      else m.analyse_replay(a.text);
      break;
    case UiActionKind::ReplayAnalyseCancel: m.analysis_cancel(); break;
    case UiActionKind::ReplayAnalyseClose: m.analysis_close(); break;
    // [B5-2] Tekrarlar' "Sunucu" tab
    case UiActionKind::ServerReplayTab: m.srv_tab(a.value == 1); break;
    // [3.5 EVT-UI] the event calendar: every one acts only while the calendar is available (a hostile id is looked up, never trusted)
    case UiActionKind::EventsRefresh: m.evt_refresh(); break;
    // [3.7 W-LIDER] the leaderboard: the finished game's card (to the room), and the board's controls
    case UiActionKind::StatsResult:
      if (m.svc.lobby && m.in_lobby() && m.room_mode == RoomMode::Internet) {
        m.event("stats_sent", "{}");
        m.svc.lobby->send_stats(a.text, m.settings.stats_on);
      }
      break;
    case UiActionKind::StatsRefresh: m.lb.note.clear(); m.lb_list(); break;
    case UiActionKind::StatsSort: {
      bool ok = false;
      for (int i = 0; i < kStatsSortCount; ++i) ok = ok || a.text == kStatsSorts[i];
      if (ok && a.text != m.lb.sort) {
        m.lb.sort = a.text;
        m.lb.note.clear();
        m.lb_list();
      }
      break;
    }
    case UiActionKind::StatsToggle: m.lb_toggle(a.value != 0); break;
    case UiActionKind::StatsReset: m.lb_reset(); break;
    // [3.7 X-MASTER] the Sunucular board (a row's address is looked up in the list, never trusted)
    case UiActionKind::ServersRefresh: m.ml.note.clear(); m.ml_list(); break;
    case UiActionKind::ServerPick: m.ml_pick(a.text); break;
    case UiActionKind::ServerPassword: m.ml_password(a.text, a.value != 0); break;
    case UiActionKind::ServerPasswordOpen: m.ml_password_open(a.text); break;
    case UiActionKind::ServerPasswordCancel: m.ml.pw_addr.clear(); m.ml.pw_name.clear(); m.ml.pw_note.clear(); break;
    case UiActionKind::MasterAddress: m.ml_set_master(a.text); break;
    case UiActionKind::EventAnswer: m.evt_do_answer(a.text, a.value); break;
    case UiActionKind::EventCreate: m.evt_do_create_local(utf8::trim(a.text), utf8::trim(a.text2), a.index, a.value); break;
    case UiActionKind::EventCancel: m.evt_do_cancel(a.text); break;
    case UiActionKind::EventCalendar: m.evt_do_calendar(a.text); break;
    case UiActionKind::EventReminderClose:
      m.ev.rem = false;
      if (a.value == 1 && m.evt_available() && m.state != AppState::Events && is_ui_screen(m.state)) m.go(AppState::Events);
      break;
    case UiActionKind::EventNoteClose: m.ev.note.clear(); break;
    case UiActionKind::LogUpload: m.log_upload_start(); break;   // [3.6 H-GUNLUK-YUKLE]
    case UiActionKind::ReplayShare: m.share_start(a.text); break;   // [3.7 P-YEREL]
    case UiActionKind::ServerReplayRefresh: m.srv_refresh(); break;
    case UiActionKind::ServerReplayOpen: m.srv_open(a.text); break;
    case UiActionKind::ServerReplayKeep: m.srv_keep(a.text); break;   // [3.7 P-ANLAR]
    case UiActionKind::ServerReplayCancel: m.srv_cancel(); break;
    case UiActionKind::ServerReplayClose: m.srv_close_card(); break;
    case UiActionKind::ServerReplayRetry: {
      const std::string id = m.sr.dl_id;
      m.srv_close_card();
      if (!id.empty()) m.srv_open(id, m.sr.dl_keep);
      break;
    }
    case UiActionKind::SetReplayRecord: s.replay_record = a.value != 0; changed_settings = true; break;
    case UiActionKind::SetReplayKeep:
      s.replay_keep = (a.value == 3 || a.value == 10) ? a.value : 5;
      changed_settings = true;
      break;
    // [v3-voice] voice chat
    case UiActionKind::SetVoiceEnabled:
      s.voice_enabled = a.value != 0;
      if (!s.voice_enabled) m.open_mic_override.reset();   // [v3-voice2] RV-E3: voice off ends this run's toggle
      if (!s.voice_enabled) m.mic_test_drop("voice_off");   // [3.6 MIK-TEST]
      changed_settings = true;
      break;
    case UiActionKind::SetVoiceVolume: s.voice_volume = std::clamp(a.value, 0, 200); changed_settings = true; break;
    case UiActionKind::SetVoiceAlwaysOn:   // Ayarlar' Bas-konuş | Hep açık (the board, the Tab page): saved
      s.voice_always_on = a.value != 0;
      m.open_mic_override.reset();   // [v3-voice2] RV-E3: the player's choice replaces this run's toggle
      changed_settings = true;
      break;
    // [3.7 Z-ANAHTAR] the page "Spiker"
    case UiActionKind::OwnKeyPaste: if (m.okey) m.okey->paste(); break;
    case UiActionKind::OwnKeySave: if (m.okey) m.okey->save(a.text); break;
    case UiActionKind::OwnKeyCheck: if (m.okey) m.okey->check(m.session_active); break;
    case UiActionKind::OwnKeyErase: if (m.okey) m.okey->erase(); break;
    case UiActionKind::SetVoiceMic: s.voice_mic = a.text.size() <= 256 ? a.text : std::string(); changed_settings = true; break;
    case UiActionKind::VoiceBeginBind:
      m.listening = UiListening{};
      m.listening.active = true;
      m.listening.is_pad = a.value == 1;
      m.listening.target = a.value == 1 ? kVoicePadTarget : (a.value == 2 ? kVoiceToggleTarget : kVoiceKeyTarget);   // [v3-voice2] 2
      break;
    // [v3-voice2] rulings 72, 75, 76
    case UiActionKind::SetVoiceMicGain: s.voice_mic_gain = std::clamp(a.value, 0, 200); changed_settings = true; break;
    case UiActionKind::SetVoiceEchoCancel: s.voice_echo_cancel = a.value != 0; changed_settings = true; break;
    case UiActionKind::SetVoiceNoiseSuppress: s.voice_noise_suppress = a.value != 0; changed_settings = true; break;
    case UiActionKind::SetVoiceAgc: s.voice_agc = a.value != 0; changed_settings = true; break;
    case UiActionKind::VoiceToggleOpenMic: m.toggle_open_mic(a.value != 0); break;
    case UiActionKind::VoiceMicTest: m.mic_test_set(a.value != 0, "player"); break;   // [3.6 MIK-TEST]
    case UiActionKind::VoiceMicTestListen: m.mic_test_listen_set(a.value != 0); break;
    case UiActionKind::HostNotice:   // [3.6 PS4-MIK-YOK-YAZI] the owner's texts (6 Dec 2026), one warning toast each
      if (a.value == 1) m.toast(UiText("Mikrofon açılamadı. Diğerleri seni duyamıyor.", "Couldn't access the microphone. The others can't hear you."), ToastKind::Warn);
      else if (a.value == 2) m.toast(UiText("Oyun sesi açılamadı. Uygulamayı kapatıp yeniden aç.", "Couldn't start the game sound. Close the app and open it again."), ToastKind::Warn);
      break;
    case UiActionKind::VoiceMuteSeat:
      if (a.index >= 0 && a.index < kMaxPlayers) {
        const uint8_t bit = uint8_t(1u << a.index);
        m.voice_muted = a.value != 0 ? uint8_t(m.voice_muted | bit) : uint8_t(m.voice_muted & ~bit);
        m.event("voice_mute", "{\"slot\":" + std::to_string(a.index) + ",\"muted\":" + (a.value != 0 ? "true" : "false") + "}");
      }
      break;
    case UiActionKind::LeaveGuardAnswer:   // [v22-s1] V22-BGUARD: the session lets one B through (1) or drops it (0)
      m.answer_leave_guard(a.value != 0);
      break;
    case UiActionKind::SetupPick:   // [v3-pub] the host opens its file dialog for row 0..2
      if (m.setup_on && !m.setup.fixed() && m.cfg.can_pick_files && a.value >= 0 && a.value <= 2) {
        m.req.pick_file = a.value;
        m.event("setup_pick", "{\"row\":" + std::to_string(a.value) + "}");
      }
      break;
    case UiActionKind::SetupContinue: m.setup_continue(); break;
    case UiActionKind::SetupRecheck: m.setup_recheck(); break;
    case UiActionKind::SetDisplayFilter: {   // [v3-upscale] Standard at once; any other filter after the host's check
      if (a.value < 0 || a.value >= kDisplayFilterCount) break;
      const auto f = static_cast<DisplayFilter>(a.value);
      AppRequests::DisplayFilterRequest r;
      r.filter = f;
      r.check = f != DisplayFilter::Standard;
      m.req.display_filter = r;
      m.filter_note = UiText();
      m.filter_note_warn = false;
      if (f == DisplayFilter::Standard) {
        m.filter_setting() = to_string(f);
        changed_settings = true;
      }
      m.event("display_filter", "{\"op\":\"request\",\"filter\":" + jstr(to_string(f)) + ",\"docked\":" +
                                    (m.display_docked ? "true" : "false") + "}");
      break;
    }
  }
  if (changed_settings) m.save_now();
}

void AppMachine::on_files(const std::vector<std::string>& paths, int row) { impl_->files_in(paths, row); }
// ───────────────────────────── [v3-upscale] display filter ─────────────────────────────

const char* to_string(DisplayFilterReport::Kind k) {
  switch (k) {
    case DisplayFilterReport::Kind::CheckPassed: return "check_passed";
    case DisplayFilterReport::Kind::CheckFailed: return "check_failed";
    case DisplayFilterReport::Kind::NotMeasured: return "not_measured";
    case DisplayFilterReport::Kind::Unavailable: return "unavailable";
    case DisplayFilterReport::Kind::WatchdogOff: return "watchdog_off";
    case DisplayFilterReport::Kind::BuildFailed: return "build_failed";
  }
  return "?";
}

namespace {
const char* filter_label(DisplayFilter f) {
  switch (f) {
    case DisplayFilter::Xbrz: return "xBRZ";
    case DisplayFilter::Crt: return "CRT";
    case DisplayFilter::Hqx: return "HQx";
    case DisplayFilter::Standard: break;
  }
  return "Standart";
}
std::string fps_text(float fps, bool tr) {   // "47,8" / "47.8"
  char b[32];
  std::snprintf(b, sizeof b, "%.1f", double(fps));
  std::string t = b;
  if (tr) {
    for (char& ch : t) {
      if (ch == '.') ch = ',';
    }
  }
  return t;
}
}  // namespace

const char* to_string(VideoExportReport::State s) {
  switch (s) {
    case VideoExportReport::State::Idle: return "idle";
    case VideoExportReport::State::Running: return "running";
    case VideoExportReport::State::Done: return "done";
    case VideoExportReport::State::Failed: return "failed";
    case VideoExportReport::State::Cancelled: return "cancelled";
  }
  return "idle";
}

const char* to_string(AnalysisReport::State s) {   // [3.7 P-ANALIZ]
  switch (s) {
    case AnalysisReport::State::Idle: return "idle";
    case AnalysisReport::State::Running: return "running";
    case AnalysisReport::State::Done: return "done";
    case AnalysisReport::State::Failed: return "failed";
    case AnalysisReport::State::Cancelled: return "cancelled";
  }
  return "idle";
}

const char* to_string(SpeedReport::State s) {   // [3.5 HIZ-KAPI]
  switch (s) {
    case SpeedReport::State::Idle: return "idle";
    case SpeedReport::State::Running: return "running";
    case SpeedReport::State::Done: return "done";
    case SpeedReport::State::Failed: return "failed";
    case SpeedReport::State::Cancelled: return "cancelled";
  }
  return "idle";
}

// [h265] the host's export job, reported every frame while it exists. A report with no card (Idle) is ignored: a late report
// of a job the app already closed.
void AppMachine::on_video_export(const VideoExportReport& r) {
  Impl& m = *impl_;
  using S = VideoExportReport::State;
  if (m.vexp.state == S::Idle || r.state == S::Idle) return;
  const bool was_running = m.vexp.state == S::Running;
  const std::string path = m.vexp.path;
  m.vexp = r;
  if (m.vexp.path.empty()) m.vexp.path = path;
  if (!was_running || r.state == S::Running) return;
  if (r.state != S::Done) m.video_waits(m.vexp.path, -1);   // [3.7 P-GALERI2] no file came of it
  // the job ended: the store may prune the replay again
  if (replay::ReplayStore* st = m.store(); st && !m.vexp_path.empty()) st->release(m.vexp_path);
  m.event("replay_export_end", "{\"state\":" + jstr(to_string(r.state)) + ",\"path\":" + jstr(m.vexp.path) + ",\"frames\":" +
                                   std::to_string(r.frames) + ",\"video_s\":" + std::to_string(r.video_s) + ",\"elapsed_s\":" +
                                   std::to_string(r.elapsed_s) + ",\"lowered\":" + (r.lowered ? "true" : "false") + ",\"hidden\":" + (r.hidden ? "true" : "false") + ",\"error\":" + jstr(r.error) + "}");
  if (r.lowered && r.state == S::Done) m.toast(str::video_lowered(), ToastKind::Warn);   // [3.7 P-VIDEO2]
  if (r.state == S::Done) m.video_cost_note(r);   // [3.7 P-TELEFON]
  if (m.vexp_clip) {   // [3.7 P-KLIP] the clip's own end: shared / its folder opened once by itself, a cancel from İptal resumes the replay
    m.event("replay_clip_end", "{\"state\":" + jstr(to_string(r.state)) + ",\"path\":" + jstr(m.vexp.path) + ",\"frames\":" +
                                   std::to_string(r.frames) + ",\"video_s\":" + std::to_string(r.video_s) + ",\"elapsed_s\":" +
                                   std::to_string(r.elapsed_s) + ",\"lowered\":" + (r.lowered ? "true" : "false") + ",\"hidden\":" + (r.hidden ? "true" : "false") + ",\"error\":" + jstr(r.error) + "}");
    if (r.state == S::Done) {
      m.clip_share(true);
      m.video_finished(m.vexp);   // [3.7 P-GALERI]
    } else if (r.state == S::Cancelled) {
      const bool resume = m.clip_cancel_user && !m.session_active;
      m.vexp = VideoExportReport{};
      m.vexp_title.clear();
      if (r.hidden) {   // [3.7 Q-IOS4] the whole sentence (a wrapped pill), read on return
        m.toast(m.vexp_moments ? str::video_stopped_hidden() : str::clip_stopped_hidden(), ToastKind::Warn);
        m.toasts.back().wrap = true;
      }
      else m.toast(m.vexp_moments ? str::video_cancelled() : str::clip_cancelled());
      if (resume) m.clip_resume();
      else m.clip_forget();
    } else if (r.state == S::Failed) {
      m.log("[replay] clip failed: " + r.error);
    }
    m.rlist_dirty = true;
    return;
  }
  if (r.state == S::Cancelled) {   // no card for a cancel: back to the rows with a toast
    m.vexp = VideoExportReport{};
    m.vexp_title.clear();
    m.toast(r.hidden ? str::video_stopped_hidden() : str::video_cancelled(), r.hidden ? ToastKind::Warn : ToastKind::Info);   // [3.7 Q-IOS4]
    if (r.hidden) m.toasts.back().wrap = true;
  } else if (r.state == S::Failed) {
    m.log("[replay] video export failed: " + r.error);
  } else if (r.state == S::Done && m.vexp_phone) {   // [3.7 P-TELEFON] the share sheet once by itself, as a clip
    m.clip_share(true);
    m.video_finished(m.vexp);   // [3.7 P-GALERI]
  }
  m.rlist_dirty = true;
}

void AppMachine::on_speedtest(const SpeedReport& r) { impl_->speed_report(r); }   // [3.5 HIZ-KAPI]

// [3.7 P-ANALIZ] the host's analysis job, every frame while it runs and once at its end; nothing after the app closed the card (a
// cancel from a session start)
void AppMachine::on_analysis(const AnalysisReport& r) {
  Impl& m = *impl_;
  using S = AnalysisReport::State;
  if (m.ana.state != S::Running || r.state == S::Idle) return;
  m.ana = r;
  if (r.state == S::Running) return;
  if (!m.ana_server) {
    if (replay::ReplayStore* st = m.store()) st->release(m.ana_file);
  }
  if (r.state == S::Done) {
    m.ana_known.clear();   // the rows' marks again
    m.ana_sizes.reset();
    m.ozet_known.clear();   // [3.7 P-OZET]
    m.analysis_rows(m.ana_file, m.ana_server, &m.ana_moments, &m.ana_stars);
    if (m.ana_server) {   // [3.7 P-ANLAR] the round points it wrote count in the cache's size
      const std::string id = fs::u8path(m.ana_file).stem().u8string();
      m.points_refused.erase(id);   // [3.7 P-CILA4]
      if (srep::Cache* c = m.srv_cache(); c && c->has(id)) c->evict(id);
    }
  }
  m.event("replay_analysis_end", "{\"state\":" + jstr(to_string(r.state)) + ",\"target\":" + jstr(m.ana_target) + ",\"server\":" +
                                     (m.ana_server ? "true" : "false") + ",\"elapsed_s\":" + std::to_string(r.elapsed_s) +
                                     ",\"moments\":" + std::to_string(m.ana_moments) + ",\"stars\":" + std::to_string(m.ana_stars) +
                                     ",\"facts\":" + (r.facts.empty() ? std::string("null") : r.facts) + ",\"error\":" + jstr(r.error) +
                                     ",\"auto\":" + (m.ana_auto ? "true" : "false") + "}");
  if (m.ana_auto) {   // [3.7 P-OZET] the automatic one has no card: its row says what came of it
    if (r.state == S::Failed) m.log("[replay] automatic analysis failed: " + r.error);
    m.ana = AnalysisReport{};
    m.ana_auto = false;
    m.ana_auto_after = m.now() + Impl::kAnaAutoDelayS;
    m.rlist_dirty = true;
    return;
  }
  if (r.state == S::Cancelled) {   // no card for a cancel: back to the rows with a toast
    m.ana = AnalysisReport{};
    m.toast(str::analysis_cancelled());
  } else if (r.state == S::Failed) {
    m.log("[replay] analysis failed: " + r.error);
  }
  m.rlist_dirty = true;
}
void AppMachine::on_match_entry(const MatchEntryView& v) {   // [3.7 X-GIRIS]
  const bool battle = impl_->entry.battle || v.battle;   // (once seen: also between its rounds)
  impl_->entry = v;
  impl_->entry.battle = battle;
  impl_->rejoin_entry();
}
session::RoundPointTake* AppMachine::round_point_take() { return impl_->sp.take_on ? &impl_->sp.taker : nullptr; }   // [3.7 P-CILA4]
void AppMachine::on_round_point(session::RoundPoint&& p) { impl_->spect_take(std::move(p)); }
void AppMachine::on_durum_loaded(const std::string& app_part, uint32_t tracker) { impl_->durum_loaded(app_part, tracker); }   // [3.6 DURUM-UYGULAMA]

void AppMachine::on_display_filter(const DisplayFilterReport& r) {
  Impl& m = *impl_;
  const std::string name = filter_label(r.filter);
  const std::string en_name = r.filter == DisplayFilter::Standard ? "Standard" : name;
  switch (r.kind) {
    case DisplayFilterReport::Kind::CheckPassed:
      m.filter_setting() = to_string(r.filter);
      // [3.7 T-CILASON 9] PS4GPU2-10: outside a match the number is how fast this device draws (73, 118); the game never runs faster than 60, so no
      // more is shown. The measurement and its log lines (the hosts') keep the real one
      m.filter_note = UiText(name + " açık (ölçülen " + fps_text(std::min(r.fps, 60.0f), true) + " FPS).",
                             en_name + " is on (measured " + fps_text(std::min(r.fps, 60.0f), false) + " FPS).");
      m.filter_note_warn = false;
      m.save_now();
      break;
    case DisplayFilterReport::Kind::CheckFailed:
      m.filter_note = UiText(name + " açılmadı: bu cihazda 59,5 FPS tutmadı (ölçülen " + fps_text(r.fps, true) + " FPS).",
                             en_name + " was not turned on: this device did not hold 59.5 FPS (measured " +
                                 fps_text(r.fps, false) + " FPS).");
      m.filter_note_warn = true;
      break;
    case DisplayFilterReport::Kind::NotMeasured:
      m.filter_note = UiText(name + " denenemedi: pencere görünmüyordu. Pencere açıkken yeniden seç.",
                             en_name + " could not be tested: the window was hidden. Choose it again with the window open.");
      m.filter_note_warn = true;
      break;
    case DisplayFilterReport::Kind::Unavailable:
      m.filter_note = UiText("Görüntü filtreleri bu cihazda çalışmıyor (OpenGL açılamadı).",
                             "Display filters do not work on this device (OpenGL could not be opened).");
      m.filter_note_warn = true;
      break;
    case DisplayFilterReport::Kind::WatchdogOff:
      m.filter_setting() = to_string(DisplayFilter::Standard);
      m.filter_note = UiText("Görüntü filtresi kapatıldı: oyun 10 sn boyunca 59,5 FPS'in altında kaldı.",
                             "The display filter was turned off: the game stayed under 59.5 FPS for 10 s.");
      m.filter_note_warn = true;
      m.toast(m.filter_note, ToastKind::Warn);
      m.save_now();
      break;
    case DisplayFilterReport::Kind::BuildFailed:   // [CILA-MAC HQX-3] PROPOSED text; the setting must not say a filter the screen cannot draw
      m.filter_setting() = to_string(DisplayFilter::Standard);
      m.filter_note = UiText(name + " açılmadı: bu cihazda filtrenin gölgelendiricisi derlenemedi. Standart kullanılıyor.",
                             en_name + " was not turned on: its shader could not be built on this device. Standard is used.");
      m.filter_note_warn = true;
      m.toast(m.filter_note, ToastKind::Warn);
      m.save_now();
      break;
  }
  m.log("[display] " + std::string(to_string(r.kind)) + " " + to_string(r.filter) + " fps " + fps_text(r.fps, false) +
        (r.detail.empty() ? std::string() : " (" + r.detail + ")"));
  char fb[32];
  std::snprintf(fb, sizeof fb, "%.2f", double(r.fps));
  m.event("display_filter", "{\"op\":" + jstr(to_string(r.kind)) + ",\"filter\":" + jstr(to_string(r.filter)) + ",\"fps\":" +
                                fb + ",\"saved\":" + jstr(m.filter_setting()) + ",\"docked\":" + (m.display_docked ? "true" : "false") +
                                ",\"detail\":" + jstr(r.detail) + "}");
}

void AppMachine::hold_toasts() { impl_->toast_hold = true; }   // [3.7 Q-IOS4]

void AppMachine::set_size_class(bool tablet) {   // [PARTY-MOB]
  Impl& m = *impl_;
  m.tablet_class = tablet;
  // a window that became phone-sized (split screen, a folded device) keeps one local player; a room or a match is left as it is
  // ([3.7 Q-TABLETKOL] and trimmed once it is over: asked every frame)
  if (!tablet && m.phone_one_player() && m.party.size() > 1 && !m.in_lobby() && !m.session_active) {
    m.party.resize(1);
    m.event("party_leave", "{\"player\":2,\"why\":\"phone_size\"}");
  }
}

bool AppMachine::touch_holds_p1() const { return impl_->touch_holds_p1(); }   // [3.7 Q-TABLETKOL]
int AppMachine::p1_pad_id() const { return impl_->p1_pad() != nullptr ? impl_->p1_pad()->id : -1; }
int AppMachine::p1_match_pad_id() const { return impl_->seats_live() && impl_->seats.p1_id ? *impl_->seats.p1_id : -1; }
const PadBindings* AppMachine::touch_p1_map() const { return impl_->seats_live() && !impl_->seats.touch ? &impl_->seats.map : nullptr; }

void AppMachine::set_display_docked(bool docked) {
  Impl& m = *impl_;
  if (m.display_docked == docked) return;
  m.display_docked = docked;
  m.filter_note = UiText();
  m.filter_note_warn = false;
}

DisplayFilter AppMachine::display_filter() const { return impl_->current_filter(); }

void AppMachine::on_raw_input(const RawInput& e) {
  Impl& m = *impl_;
  Settings& s = m.settings;
  switch (e.kind) {
    case RawInput::Kind::PadAdded:
      if (std::none_of(m.pads.begin(), m.pads.end(), [&](const PadInfo& p) { return p.id == e.pad.id; })) m.pads.push_back(e.pad);
      m.seats_follow(e.pad.id);   // [3.7 Q-TABLETKOL]
      break;
    case RawInput::Kind::PadRemoved: {
      m.pads.erase(std::remove_if(m.pads.begin(), m.pads.end(), [&](const PadInfo& p) { return p.id == e.pad.id; }), m.pads.end());
      const bool was_member = m.pad_is_member(e.pad.id);
      // pads that went away leave their slot (P1 stays)
      for (size_t i = m.party.size(); i-- > 1;) {
        if (m.party[i].pad_id && *m.party[i].pad_id == e.pad.id) {
          m.guest_names_leave(i);   // [3.7 M-PARTI2 YA-2] the names follow the guests that move up
          m.party.erase(m.party.begin() + static_cast<long>(i));
          if (m.ge.open && static_cast<int>(i) <= m.ge.seat) m.guest_entry_close("gone");   // [3.7 M-PARTI REV-YA-4] the seats moved under the sheet
          if (m.party_room && m.in_lobby()) m.party_resync = true;   // [v3.1 B11] the server still lists that local player
        }
      }
      m.party_joined_pad_gone(e.pad.id, was_member);   // [3.7 Q-TELEFON2]
      m.seats_follow(std::nullopt);   // [3.7 Q-TABLETKOL]
      m.room_local_resync();
      break;
    }
    case RawInput::Kind::PadButtonDown: {
      if (m.listening.active && m.listening.target == kSonanPadTarget) {   // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's pad button (any pad: device-wide)
        const bool known = std::find(std::begin(kSdlButtons), std::end(kSdlButtons), e.button_name) != std::end(kSdlButtons);
        if (known && !sonan_hide_pad_taken(s, e.button_name)) {   // a button the game, push-to-talk or "Patlatma skorları" uses is refused: keep listening
          s.sonan_hide_pad = e.button_name;
          m.save_now();
          m.listening = UiListening{};
        }
        break;
      }
      if (m.listening.active && m.listening.target == kVoicePadTarget) {   // [v3-voice] the push-to-talk pad button
        if (voice_pad_name_ok(e.button_name)) {
          s.voice_ptt_pad = e.button_name;
          m.save_now();
        }
        m.listening = UiListening{};
        break;
      }
      if (m.listening.active && m.listening.is_pad) {
        // P1 rebinding listens to the first pad; P2+ to their own (or any pad when the player has none yet)
        bool ok = true;
        if (m.controls_player == 0) {
          const PadInfo* const own = m.p1_page_pad();
          ok = own == nullptr || own->id == e.pad.id;
        } else if (m.controls_player < static_cast<int>(m.party.size()) && m.party[static_cast<size_t>(m.controls_player)].pad_id) {
          ok = *m.party[static_cast<size_t>(m.controls_player)].pad_id == e.pad.id;
        }
        if (!ok) break;
        while (s.pads.pads.size() < 8) s.pads.pads.push_back(PadBindings{});
        s.pads.pads[static_cast<size_t>(m.controls_player)].set(m.listening.target, e.button_name);
        m.listening = UiListening{};
        m.save_now();
        break;
      }
      if (m.guest_entry_pad(e)) break;   // [3.5 YEREL-AD] a guest's Y opens the name sheet; while it is open that pad's A confirms, B cancels
      if (m.state == AppState::Room) {   // [v3.1 B11] the room screen: an unused pad joins, a local player's pad leaves on "back" (minus)
        if (!m.room_edit_context() || m.pads.empty()) break;
        if (m.phone_one_player()) break;   // [PARTY-MOB] ruling 175: no second local player on a phone
        if (m.is_p1_pad(e.pad.id)) break;
        if (m.pad_is_member(e.pad.id)) {
          if (e.button_name != "back") break;
          for (size_t i = 1; i < m.party.size(); ++i) {
            if (m.party[i].pad_id && *m.party[i].pad_id == e.pad.id) {
              m.room_local_remove_index(i, "pad");
              break;
            }
          }
          break;
        }
        PartyMember pm;
        pm.pad_id = e.pad.id;
        pm.pad_name = e.pad.name;
        pm.pad_path = e.pad.path;
        pm.pad_guid = e.pad.guid;
        pm.pad_index = e.pad.index;
        if (std::none_of(m.pads.begin(), m.pads.end(), [&](const PadInfo& p) { return p.id == e.pad.id; })) m.pads.push_back(e.pad);
        m.room_local_add(std::move(pm), "pad");
        break;
      }
      if (m.state != AppState::Party) break;
      if (m.phone_one_player()) break;   // [PARTY-MOB] ruling 175: no join prompt, no second local player on a phone
      const bool is_first = m.is_p1_pad(e.pad.id);
      const bool member = std::any_of(m.party.begin(), m.party.end(), [&](const PartyMember& x) { return x.pad_id && *x.pad_id == e.pad.id; });
      if (is_first || member || m.party.size() >= 8) break;
      PartyMember pm;
      pm.pad_id = e.pad.id;
      pm.pad_name = e.pad.name;
      pm.pad_path = e.pad.path;
      pm.pad_guid = e.pad.guid;
      pm.pad_index = e.pad.index;   // [v3-r-app] V3-SWPARTY C1: the Switch's input config matches by this slot
      if (std::none_of(m.pads.begin(), m.pads.end(), [&](const PadInfo& p) { return p.id == e.pad.id; })) m.pads.push_back(e.pad);
      m.party.push_back(pm);
      m.event("party_join", "{\"player\":" + std::to_string(m.party.size()) + ",\"pad\":" + jstr(e.pad.name) + "}");
      break;
    }
    case RawInput::Kind::KeyDown: {
      if (m.listening.active && (m.listening.target == kVoicePadTarget || m.listening.target == kSonanPadTarget) && e.key_name == "Escape") {
        m.listening = UiListening{};
        break;
      }
      if (!m.listening.active || m.listening.is_pad) break;
      if (e.key_name == "Escape") {
        m.listening = UiListening{};
        break;
      }
      if (m.listening.target == kVoiceKeyTarget || m.listening.target == kVoiceToggleTarget) {
        // [v3-voice] the push-to-talk key; [v3-voice2] the "Hep açık" toggle key (not Tab / F11: the host's own)
        if (!e.key_name.empty() && e.key_name != "Tab" && e.key_name != "F11") {
          (m.listening.target == kVoiceKeyTarget ? s.voice_ptt_key : s.voice_toggle_key) = e.key_name;
          m.save_now();
        }
        m.listening = UiListening{};
        break;
      }
      if (m.listening.target == kSonanKeyTarget) {   // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's key: a key the game, the host, push-to-talk or "Patlatma skorları" uses is refused
        if (e.key_name.empty() || sonan_hide_key_taken(s, e.key_name)) break;   // keep listening
        s.sonan_hide_key = e.key_name;
        m.save_now();
        m.listening = UiListening{};
        break;
      }
      if (std::string* k = key_slot(s.keybindings, m.listening.target)) {
        *k = e.key_name;
        m.save_now();
      }
      m.listening = UiListening{};
      break;
    }
  }
}

void AppMachine::on_session_event(const session::SessionEvent& e, const session::SessionStats& stats) {
  Impl& m = *impl_;
  using K = session::SessionEventKind;
  switch (e.kind) {
    case K::PhaseChanged:
      if (e.phase == session::SessionPhase::InGame && m.state == AppState::Booting) {
        m.state = AppState::Match;
        m.event("ui_screen", "{\"screen\":\"match\"}");
      } else if (e.phase == session::SessionPhase::Ended && m.sp.session) {   // [SEY-8]
        m.spect_session_end("closed");
      } else if (e.phase == session::SessionPhase::Ended) {
        m.event("session_end", "{\"phase\":\"ended\"}");
        if (m.session_active && m.match_kind == MatchKind::Room && (m.sess_self_gone || m.sess_host_gone)) m.match_ended_by_drop(false);   // [LDN-KART]
        m.end_cause = "session_ended";   // [3.7 N-DONUS]
        m.end_session(true);
      } else if (e.phase == session::SessionPhase::Crashed) {
        m.end_cause = "crashed";   // [3.7 N-DONUS]
        m.end_session(true);
        m.report(ProblemCode::Crashed, e.text);
      }
      break;
    case K::Rejected: {
      const int reason = e.reason >= 0 ? e.reason : stats.relay_reject_reason;
      if (reason == 6 && m.session_hostmig && m.match_kind == MatchKind::Room) {
        // [v3 T2] ruling 69 F2 (stage 2 S2-5): the relay retired this station's ticket after its host statue; the old host's
        // stale session ends quietly, the seat stays (the lobby launches nobody twice for one ticket)
        m.event("stale_session_ended", "{\"why\":\"reject_room_closed\"}");
        m.log("[hostmig] relay REJECT ROOM_CLOSED after the WELCOME: this station's match goes on without it");
        if (m.session_active) m.end_session(true);
        m.toast(str::match_left_for_you(), ToastKind::Warn);
        break;
      }
      m.event("build_rejected", "{\"slot\":" + std::to_string(m.launched_slot) + ",\"reason\":" + std::to_string(reason) +
                                    ",\"short_id\":" + jstr(m.cfg.short_identity) + "}");
      if (reason == 4) {
        // the session stays offline (the card says it can be closed); "Odadan çık" ends it
        const UiText d = str::build_mismatch_detail(m.cfg.short_identity.empty() ? "?" : m.cfg.short_identity, m.cfg.jit_available);   // U3-3: AppConfig::jit_available = the room engine of this build
        m.report(ProblemCode::BuildMismatch, d.get(m.lang()));
      } else {
        m.report(ProblemCode::ConnectionLost, "relay REJECT " + std::to_string(reason) + (e.text.empty() ? "" : ": " + e.text));
      }
      break;
    }
    case K::GameQuit:
      if (m.sp.session) {   // [SEY-8] the rebuilt game left the match by itself (after The Result's Quit): the view ended
        m.spect_session_end("closed");
        break;
      }
      m.event("game_quit", e.text.empty() ? std::string("{}") : "{\"detail\":" + jstr(e.text) + "}");   // [3.7 N-DONUS] detail
      // [3.7 N-DONUS] the game's own leave: after The Result's Quit, or its wireless layer's ~4 s timeout (wm_timeouts > 0: no round
      // reached this station for ~4 s, the original drop tolerance)
      if (!e.text.empty()) m.log_file("[room] the game left its match by itself: " + e.text);
      if (m.session_active && m.match_kind == MatchKind::Room && (m.sess_self_gone || m.sess_host_gone)) m.match_ended_by_drop(false);   // [LDN-KART]
      m.end_clean = true;   // [v22-replay] the match set ended by the game's own Quit: the replay's END says clean
      m.end_cause = "game_quit";   // [3.7 N-DONUS]
      m.end_session(true);
      break;
    case K::Error:
      if (m.setup_on && e.text.rfind("rom_unknown", 0) == 0) {   // [v3 app polish, V2-2] the Kurulum's ROM changed
        m.event("launch_failed", "{\"error\":" + jstr(e.text) + "}");
        if (m.session_active) m.end_session(false);
        m.setup_rom_refused(e.text);
        break;
      }
      if (m.match_kind == MatchKind::Replay) {   // [v22-replay] back to Tekrarlar with a toast
        m.event("replay_error", "{\"error\":" + jstr(e.text) + "}");
        m.log("[replay] " + e.text);
        m.toast(e.text.find("cannot play replays") != std::string::npos ? str::replay_cannot_play() : str::replay_stopped(),
                ToastKind::Warn);
        if (m.session_active) m.end_session(false);
        break;
      }
      m.event("launch_failed", "{\"error\":" + jstr(e.text) + "}");
      m.end_session(true);
      m.report(launch_problem(e.text), e.text);
      break;
    case K::MatchOverHostGone:   // [v3 T2] ruling 69 F2: the game reached a host-driven screen (or the watchdog fired)
      if (m.match_kind == MatchKind::Room && m.session_active) m.match_over_host_left(e.text);
      break;
    case K::RelayLink:   // [v3 T2] the LAN re-home rule reads "gone"
      m.relay_link = e.text;
      m.event("relay_link", "{\"state\":" + jstr(e.text) + "}");
      break;
    case K::SpectateEnd:   // [SEY-8] the spectator's view ended (closed, result, room_end, link, or diverged: the card)
      if (m.sp.session) m.spect_session_end(e.text);
      break;
    case K::TakeOver:   // [BOT-1] the computer seats / the newcomer's state
      m.take_event(stats);
      break;
    case K::RendererStopped:   // [SW-2D S2] fail closed: the session already stopped; leave the room, then the card
      m.event("renderer_stopped", "{\"detail\":" + jstr(e.text) + "}");
      if (m.session_active) m.end_session(false);
      if (m.in_lobby()) m.leave_room();
      m.report(ProblemCode::RendererStopped, e.text);
      break;
  }
}

void AppMachine::tick(double now_s) {
  Impl& m = *impl_;
  const double dt = m.now_s > 0 ? now_s - m.now_s : 0;
  m.now_s = now_s;
  if (!m.identity_line.empty()) {   // [3.7 X-ARAC, A-051] on disk on every platform
    m.log_file(m.identity_line);
    m.identity_line.clear();
  }
  {   // [v3-voice] mutes belong to one room
    const std::optional<LobbySnapshot> vs = m.svc.lobby ? m.svc.lobby->snapshot() : std::nullopt;
    const std::string room = vs ? vs->server_addr + "|" + vs->room_id : std::string();
    if (room != m.voice_room) {
      m.voice_room = room;
      m.voice_muted = 0;
    }
  }
  if (m.ge.open && !(m.guest_entry_offered() && m.ge.seat >= 1 && m.ge.seat < static_cast<int>(m.party.size())))
    m.guest_entry_close("gone");   // [3.5 YEREL-AD] the screen, the room or the guest's seat went away under the sheet
  {   // [3.7 Q-IOS4] a phone's toasts do not age unseen: not while the app is in the background, not by the frame that brings it back
    // (its dt is the whole time away): «the video stopped because the app went to the background» is read on return
    if (!m.toast_hold)
      for (auto& t : m.toasts) t.age_s += static_cast<float>(dt);
    m.toast_hold = false;
  }
  m.toasts.erase(std::remove_if(m.toasts.begin(), m.toasts.end(), [](const UiToast& t) { return t.age_s >= t.ttl_s; }), m.toasts.end());

  // automation commands: debug port / tests (post_command) and the BLT2_AUTO_CMD file
  std::vector<std::string> cmds;
  {
    std::lock_guard<std::mutex> lock(m.mu);
    cmds.swap(m.commands);
  }
  if (m.autocfg.cmd_path && m.now() - m.last_cmd_poll >= 0.25) {
    m.last_cmd_poll = m.now();
    for (auto& c : take_command_file(*m.autocfg.cmd_path)) cmds.push_back(std::move(c));
  }
  for (const auto& c : cmds) m.run_command(c);
  m.p1_needs_a_pad();   // [3.7 Q-TABLETKOL] Kapalı on a phone / tablet
  m.room_local_resync();
  m.video_home_tick();   // [3.7 P-GALERI]
  m.spiker_tick();       // [3.7 Z-FILM]
  if (m.held_end) {
    const VideoExportReport r = *m.held_end;
    m.held_end.reset();
    on_video_export(r);
  }
  m.spect_tick();   // [SEY-8]
  m.durum_tick();   // [3.6 DURUM-UYGULAMA] nothing while the flag is off
  m.cast_tick();    // [3.7 P-LANCAST] nothing while the owner's switch is off
  m.cast_list_tick();   // [3.7 P-LANCAST] the internet list's cast rooms
  m.srv_tick();     // [B5-2]
  m.evt_tick();     // [3.5 EVT-UI] the automatic list, the queue, the reminder (nothing at all while BLT2_EVENTS is off)
  m.log_up_note_room();   // [3.6 H-GUNLUK-YUKLE] the room the app was in last (every 2 s; the log upload names it)
  m.spect_cards();   // [SEY-9]
  m.rejoin_tick();    // [REJOIN-1] the catch-up card, the flip to live
  m.rejoin_watch();   // [REJOIN-1] this player's own drop
  m.rejoin_list_watch();   // [3.5 KATIL-35] the game of a kept key ended (seen in the room list)
  {   // [3.7 X-GIRIS]
    const std::optional<LobbySnapshot> gs = m.svc.lobby ? m.svc.lobby->snapshot() : std::nullopt;
    m.start_gate_step(gs);
    m.left_out_step(gs);
    m.room_back_step();
  }
  m.speed_first_run_tick();   // [3.5 HIZ-KAPI] the one-time offer of the speed test
  m.expiry_tick();   // [3.7 Q-IOS4] iOS: the expiry card
  m.clip_tick();   // [3.7 P-KLIP] «Tekrara dön»: the resumed replay's jump to the clip's moment

  // [v22-replay] the Tekrarlar list (a directory scan) only while the board shows it; a recording that failed mid-match
  if (m.state == AppState::Replays && m.rlist_dirty) m.refresh_replays();
  if (m.rec && m.rec->failed() && !m.rec_fail_toasted) {
    m.rec_fail_toasted = true;
    m.toast(str::replay_failed(), ToastKind::Warn);
    m.event("replay_record_failed", "{\"error\":" + jstr(m.rec->error()) + "}");
  }

  // results of the app's own jobs
  std::vector<std::function<void()>> results;
  {
    std::lock_guard<std::mutex> lock(m.job_mu);
    results.swap(m.job_results);
  }
  for (auto& r : results) r();

  // lobby session events
  if (m.svc.lobby) {
    for (const auto& e : m.svc.lobby->take_events()) m.on_lobby_event(e);
  }
  m.rec_seats_step();     // [REPLAY-FMT]
  m.room_cush_step();     // [3.6 C-PAY-ODA]
  m.room_turbo_step();    // [3.6 TURBO-BOMBA]
  m.update_lost_rule();   // [v3 T2] ruling 69 F2 S6
  m.rehome_step();
  m.analysis_room_tick();   // [3.7 P-CILA2 PA-R1] a lobby or a watcher's registration ends a running «Analiz»
  m.analysis_auto_tick();   // [3.7 P-OZET] a finished match's recording, analysed by itself in the menus

  // discovery while the LAN list is on screen (or the automation joins from it); the internet poller while
  // "İnternetten Oyna" is open; neither inside a room
  const bool in_lobby = m.in_lobby();
  if (m.svc.lan) {
    const bool want = !in_lobby && (m.state == AppState::Lan || (m.state == AppState::Advanced && m.os() != Os::IOS) ||   // [3.7 Q-IOS2] iOS asks its permission question at the first packet: the LAN screen only
                                    (m.autocfg.mode && *m.autocfg.mode == "join" && !m.autocfg.server));
    m.svc.lan->set_enabled(want);
    if (m.state != AppState::Lan && m.state != AppState::Advanced) m.hint_dismissed = false;   // [3.7 Q-IOS3]
  }
  if (m.inet) {
    m.inet->set_address(m.inet_addr());
    m.ml_step();   // [3.7 X-MASTER] a wrong password is forgotten
    const bool want = (m.left_out && m.room_mode == RoomMode::Internet && m.state == AppState::Room) ||   // [3.7 X-GIRIS] can its match be watched
                      (!in_lobby && (m.state == AppState::Internet || (m.autocfg.mode && m.autocfg.mode->compare(0, 4, "inet") == 0)));
    m.inet->set_enabled(want);
  }

  // discovery results and Local Network hints for the event log
  if (m.autocfg.status_path && m.svc.lan) {
    const ProbeSnapshot p = m.svc.lan->snapshot();
    std::vector<std::string> servers;
    for (const auto& s : p.servers) servers.push_back(s.addr + " rooms=" + std::to_string(s.rooms.size()));
    if (servers != m.reported_servers) {
      std::string list = "[";
      for (size_t i = 0; i < servers.size(); ++i) list += (i ? "," : "") + jstr(servers[i]);
      m.event("servers_found", "{\"servers\":" + list + "]}");
      m.reported_servers = servers;
    }
    if (p.hint && p.hint_at_s != m.reported_hint_at) {
      m.reported_hint_at = p.hint_at_s;
      m.event("net_hint", "{\"local_network\":" + jstr(p.hint_message) + "}");
    }
  }
  m.auto_step();
  // [3.6 MIK-TEST] the microphone test ends with the board, voice chat, a room or a match (whichever path changed them this tick:
  // an action, an automation verb, a lobby event)
  if (m.mic_test) {
    if (m.state != AppState::Voice) m.mic_test_drop("screen");
    else if (!m.settings.voice_enabled) m.mic_test_drop("voice_off");
    else if (m.session_active) m.mic_test_drop("match");
    else if (m.svc.lobby && m.svc.lobby->snapshot()) m.mic_test_drop("room");
  }
  m.create_pick_step();   // [3.7 X-ODA] a screen reached without go() / back(); last, so the next frame sees it
}

AppRequests AppMachine::take_requests() {
  AppRequests r = std::move(impl_->req);
  impl_->req = AppRequests{};
  return r;
}

void AppMachine::post_command(const std::string& line) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  impl_->commands.push_back(line);
}

std::vector<AutoEvent> AppMachine::take_events() {
  std::lock_guard<std::mutex> lock(impl_->mu);
  std::vector<AutoEvent> out;
  out.swap(impl_->events);
  return out;
}

std::string AppMachine::state_json() const {
  const Impl& m = *impl_;
  json::Value o = json::Value::object();
  o.set("state", to_string(m.state));
  // [3.7 M-DONUS RJ-MENU-PAUSE] the open Tab menu pauses this match (single / local Party); never a session on the room's stream
  o.set("menu_pauses", m.state == AppState::MatchMenu && m.match_kind != MatchKind::Room && !m.menu_runs());
  o.set("language", m.settings.language);
  o.set("cush_own", late_cushion_max_choice(m.settings.late_cushion_max));   // [3.6 C-PAY-ODA] Gelişmiş's value
  o.set("cush_in_force", m.cush_in_force_now());                              // what the cushion uses now
  o.set("turbo_in_force", bomb_turbo_in_force());                             // [3.6 TURBO-BOMBA] 0 = off
  o.set("turbo_pick", m.settings.room_turbo);                                 // [3.6 TURBO-BOMBA] the "Oda kur" panel's pick
  o.set("bomb_turbo", m.settings.bomb_turbo);                                 // [3.6 TURBO-AYAR] Ayarlar "Turbo bomba"
  std::optional<LobbySnapshot> snap = m.svc.lobby ? m.svc.lobby->snapshot() : std::nullopt;
  if (snap) {
    json::Value r = json::Value::object();
    if (snap->room.lcap && snap->room.lcap->cush) r.set("cush", *snap->room.lcap->cush);   // [3.6 C-PAY-ODA] absent = Oyuncu
    r.set("turbo", m.room_turbo_now());   // [3.6 TURBO-BOMBA] 0 = off
    r.set("id", snap->room_id);
    r.set("server", snap->server_addr);
    r.set("slot", snap->slot);
    r.set("players", static_cast<int>(snap->room.players.size()));
    r.set("in_game", snap->room.in_game);
    r.set("owner_ops", snap->room.owner_ops);   // [3.5 ODA-YETKI] the server takes the owner's CloseRoom / TransferHost
    for (const auto& p : snap->room.players)
      if (p.is_host) r.set("owner", p.slot);   // [3.5 ODA-YETKI] the owner's lobby slot
    {   // [SEY-9] who watches the room (the names only outside a match)
      r.set("spectator_count", snap->room.spectator_count ? *snap->room.spectator_count : (snap->room.spectators ? int(snap->room.spectators->size()) : 0));
      json::Value names = json::Value::array();
      if (snap->room.spectators)
        for (const auto& n : *snap->room.spectators) names.push(n);
      r.set("spectator_names", std::move(names));
    }
    if (snap->room.takers) {   // [BOT-1]
      json::Value tl = json::Value::array();
      for (const Taker& t : *snap->room.takers) {
        json::Value e = json::Value::object();
        e.set("name", t.name);
        e.set("aid", t.aid ? *t.aid : -1);
        e.set("done", t.done);
        e.set("voice", t.voice ? *t.voice : -1);   // [3.7 X-GIRIS H-106]
        tl.push(std::move(e));
      }
      r.set("takers", std::move(tl));
    }
    r.set("left_out", m.left_out);   // [3.7 X-GIRIS H-125]
    r.set("can_take", m.left_out_can_take(*snap));
    r.set("can_watch", m.left_out_can_watch(*snap));
    o.set("room", std::move(r));
  } else {
    o.set("room", json::Value());
  }
  if (m.svc.lan && m.state == AppState::Lan) {   // [3.7 Q-IOS2] the LAN list as this device sees it (gates only)
    const ProbeSnapshot ps = m.svc.lan->snapshot();
    json::Value l = json::Value::object();
    json::Value rooms = json::Value::array();
    for (const auto& s : ps.servers)
      for (const auto& rm : s.rooms) rooms.push(s.addr + " " + rm.room_id);
    l.set("rooms", std::move(rooms));
    l.set("hint", ps.hint ? json::Value(ps.hint_message) : json::Value());
    l.set("probes", static_cast<int>(ps.probes));
    o.set("lan_list", std::move(l));
  }
  if (m.gate_sent.need > 0) {   // [3.7 X-GIRIS H-125] this device hosts the start of a match: whom its START waits for
    json::Value g = json::Value::object();
    g.set("need", m.gate_sent.need);
    g.set("waiting", m.entry.gate.waiting);
    g.set("pressed", m.entry.gate.pressed);
    g.set("in", int(m.entry.gate.in));
    json::Value names = json::Value::array();
    for (const std::string& n : snapshot().match.start_wait.names) names.push(n);
    g.set("names", std::move(names));
    o.set("start_wait", std::move(g));
  }
  o.set("problem", m.problem ? json::Value(problem_code(m.problem->code)) : json::Value());
  o.set("session", m.session_active);
  o.set("hostmig", m.hostmig);   // [v3 T2]
  if (m.sp.on || m.sp.matches > 0 || !m.sp.failed.empty() || m.su.ask || !m.su.auto_room.empty()) {   // [SEY-8] [SEY-9]
    json::Value sj = json::Value::object();
    sj.set("on", m.sp.on);
    sj.set("session", m.sp.session);
    sj.set("matches", m.sp.matches);
    sj.set("last_end", m.sp.last_end);
    sj.set("failed", m.sp.failed);
    sj.set("view", m.sp.view_state);
    sj.set("ask", m.su.ask);   // [SEY-9] the question card is up
    sj.set("live", m.su.live);
    sj.set("catching", m.su.catching);
    sj.set("card", m.su.card && m.problem ? m.problem->title.tr : std::string());   // the notice card on screen (its Turkish title)
    sj.set("card_line", m.su.card && m.problem ? m.problem->action.tr : std::string());   // [3.7 T-CILA6] and its line (the gates)
    sj.set("mode", m.sp.mode);   // [3.7 T-CILA6] "now" | "next" | "take" as registered
    sj.set("from_ui", m.su.from_ui);
    sj.set("lost", m.spect_unreachable());   // [3.7 X-KAPI3]
    sj.set("spectators", m.su.spectators);
    sj.set("room_name", m.su.room_name);
    sj.set("players", static_cast<int>(m.su.players.size()));
    if (m.sp.link) {
      const session::SpectatorStatus st = m.sp.link->status();
      sj.set("link", st.link);
      sj.set("ds_epoch", static_cast<int>(st.ds_epoch));
      sj.set("live_n", static_cast<int>(st.live_n));
      sj.set("buffered", static_cast<int>(st.buffered));
      sj.set("sets", static_cast<int>(st.sets));
    }
    o.set("spectate", std::move(sj));
  }
  if (m.rj.have || m.rj.going || m.rj.returns > 0) {   // [REJOIN-1] (never the key)
    json::Value rj = json::Value::object();
    rj.set("have", m.rj.have);
    rj.set("room", m.rj.room_id);
    rj.set("slot", m.rj.slot);
    rj.set("offered", m.rj.offered);
    rj.set("button", m.rejoin_button());   // [3.5 DONUS-DUGME] the red "Oyuna dön" is wanted (some screen draws it)
    rj.set("going", m.rj.going);
    rj.set("live", m.rj.live);
    rj.set("aid", m.rj.aid);
    rj.set("returns", m.rj.returns);
    rj.set("ended", m.rj.ended);
    o.set("rejoin", std::move(rj));
  }
  {   // [3.5 KATIL-35] "Yerine geç": this app's switch and ability, and how many listed rooms would draw the button now (gates, state JSON only)
    json::Value tk = json::Value::object();
    tk.set("flag", m.take_flag());
    tk.set("cap", m.take_cap());
    int rows = 0;
    auto count = [&](const std::vector<RoomSummary>& rooms) {
      for (const auto& r : rooms)
        if (r.in_game && r.net_proto == kNetProto && r.supports_takeover() && ((r.com_seats && *r.com_seats > 0) || (r.free_seats && *r.free_seats > 0))) ++rows;
    };
    if (m.inet) count(m.inet->state().rooms);
    if (m.svc.lan)
      for (const auto& srv : m.svc.lan->snapshot().servers) count(srv.rooms);
    tk.set("rows", rows);
    o.set("take", std::move(tk));
  }
  if (m.rh.active) {             // [v3 T2] the LAN re-home in progress
    json::Value rh = json::Value::object();
    rh.set("candidate", m.rh.cand.slot);
    rh.set("addr", m.rh.cand.addr);
    rh.set("attempt", m.rh.attempt);
    rh.set("me", m.rh.cand.slot == m.rh.my_slot);
    rh.set("tag", m.rh.tag);
    o.set("rehome", std::move(rh));
  }
  o.set("party", static_cast<int>(m.party.size()));
  {   // [3.7 M-PARTI2 S2-2] the names the Parti board shows (P1, then "Oyuncu 2" or the typed name): the gates' readout
    json::Value pn = json::Value::array();
    for (size_t i = 0; i < m.party.size() && i < static_cast<size_t>(kMaxPlayers); ++i) pn.push(m.party_display_name(i));
    o.set("party_names", std::move(pn));
  }
  {   // [v22-party]
    json::Value pr = json::Value::object();
    pr.set("active", m.party_room_wanted() > 0);
    pr.set("sent", m.party_room_sent);
    pr.set("seated", m.party_room_seated);
    o.set("party_room", std::move(pr));
  }
  {   // [3.5 HIZ-KAPI] the speed test and its gate
    json::Value sp = json::Value::object();
    sp.set("supported", m.cfg.speed_supported);
    sp.set("gate", m.cfg.speed_gate);
    sp.set("stage", m.speed_stage);
    sp.set("running", m.speed_running());
    sp.set("verdict", std::string(speedtest::to_string(m.settings.speed.present ? m.settings.speed.verdict : speedtest::Verdict::None)));
    sp.set("current", m.settings.speed.present && m.settings.speed.key == m.speed_key() && m.settings.speed.device == m.cfg.speed_device);
    sp.set("fps", m.settings.speed.present ? m.settings.speed.fps : 0.0);
    o.set("speed", std::move(sp));
  }
  {   // [v3-upscale]
    json::Value d = json::Value::object();
    d.set("chosen", to_string(m.current_filter()));
    d.set("desktop", m.settings.display_filter);
    d.set("docked", m.settings.display_filter_docked);
    d.set("switch_docked", m.display_docked);
    d.set("note", m.filter_note.tr);
    d.set("note_warn", m.filter_note_warn);
    o.set("display", std::move(d));
  }
  {   // [v22-replay]
    json::Value rp = json::Value::object();
    rp.set("recording", m.rec != nullptr && m.rec->started());
    rp.set("record_path", m.rec ? m.rec->path() : std::string());
    rp.set("kept", m.rec_keep);
    rp.set("playing", m.play != nullptr);
    rp.set("play_path", m.play_path);
    if (m.play) {
      const session::ReplayProgress& p = m.play->progress();
      rp.set("started", p.started);
      rp.set("round", p.round);
      rp.set("t_ms", static_cast<int64_t>(p.t_ms));
      rp.set("sets", static_cast<int64_t>(p.sets));
      rp.set("seeking", p.seeking);
      rp.set("ended", p.ended);
      rp.set("can_next_round", p.can_next_round);
      rp.set("can_prev_round", p.can_prev_round);   // [DURUM-TEKRAR]
      rp.set("paused", m.play->controls().paused);
      rp.set("speed", m.play->controls().speed);
    }
    rp.set("list", static_cast<int>(m.rlist.size()));
    rp.set("can_play", m.cfg.replay_playback);
    rp.set("can_export", m.cfg.video_export && m.cfg.replay_playback);   // [h265] [3.7 P-TELEFON]
    {
      json::Value ex = json::Value::object();
      ex.set("state", to_string(m.vexp.state));
      ex.set("frames", static_cast<int64_t>(m.vexp.frames));
      ex.set("video_s", m.vexp.video_s);
      ex.set("elapsed_s", m.vexp.elapsed_s);
      ex.set("path", m.vexp.path);
      ex.set("error", m.vexp.error);
      ex.set("clip", m.vexp_clip);   // [3.7 P-KLIP]
      ex.set("phone", m.vexp_phone);   // [3.7 P-TELEFON]
      ex.set("place", to_string(m.vexp_place));   // [3.7 P-GALERI]
      rp.set("export", std::move(ex));
    }
    {   // [3.7 P-KLIP] the player's «Paylaş» (the clip) and the resumed replay's pending jump
      json::Value cl = json::Value::object();
      cl.set("offered", m.clip_offered());
      cl.set("dir", m.clip_folder().u8string());
      cl.set("resume_path", m.clip_resume_path);
      cl.set("resume_pending", m.clip_resume_pending);
      cl.set("moments", m.vexp_moments);   // [3.7 P-VIDEO1]
      rp.set("clip", std::move(cl));
    }
    o.set("replay", std::move(rp));
  }
  if (m.setup_on) {   // [v3-pub]
    json::Value sv;
    if (json::parse(m.setup.json(), sv)) o.set("setup", std::move(sv));
  }
  return json::dump(o);
}

UiFrameInput AppMachine::snapshot() const {
  const Impl& m = *impl_;
  const Lang lang = m.lang();
  UiFrameInput in;
  const Os os = m.cfg.os;
  in.platform.kind = os == Os::Windows ? PlatformKind::Windows
                   : os == Os::MacOs   ? PlatformKind::Mac
                   : os == Os::Switch  ? PlatformKind::Switch
                   : os == Os::Ps4     ? PlatformKind::Ps4
                   : os == Os::Android ? PlatformKind::Android
                   : os == Os::IOS     ? PlatformKind::IOS   // [IOS-OS]
                                       : PlatformKind::Linux;
  in.platform.is_switch = os == Os::Switch;
  in.platform.is_windows = os == Os::Windows;
  in.platform.is_macos = os == Os::MacOs;
  in.platform.can_host_lan = m.can_host_lan();             // [v3 T1] the relay child is a desktop process (a console: none yet)
  in.platform.can_host_internet = m.can_host_internet();   // [v3 T1] ruling 37 (the Switch only joins) unless console_inet_host
  // [v3-r-app] V3-SWPARTY C1: the Parti board may carry its players into a room (desktops; the Switch with its knob)
  in.platform.online_party = (os != Os::Switch && os != Os::Ps4) || ((os == Os::Switch || os == Os::Ps4) && m.cfg.console_online_party);   // [3.5 PS4-12] the PS4 too   // [PARTY-MOB] Android joins the desktops (s63)
  in.platform.can_open_folder = os != Os::Switch && os != Os::Ps4 && !is_mobile_os(os);   // [AND-OS] no file manager to open
  in.platform.has_touch = os == Os::Switch || is_mobile_os(os);
  // [AND-OS] a phone has no physical keyboard or mouse (the soft keyboard is AND-KB; a Bluetooth keyboard is not planned)
  in.platform.has_keyboard = os != Os::Switch && os != Os::Ps4 && !is_mobile_os(os);
  in.platform.has_mouse = os != Os::Switch && os != Os::Ps4 && !is_mobile_os(os);
  in.platform.clipboard = os != Os::Ps4;   // [3.5 SEC-8] the room code's "Kopyala"
  in.platform.text_entry = os != Os::Ps4 || m.cfg.ps4_text_entry;   // [3.5 YEREL-AD] [3.5 PS4-KLAVYE] the PS4: with its system keyboard
  in.platform.can_local_play = m.local_play_ok();                // [AND-OS] rulings s24, s49
  in.platform.can_export_video = os != Os::Switch && os != Os::Ps4;   // [3.7 P-TELEFON] ruling 419: phones too, not the consoles
  in.platform.can_take = m.take_cap();   // [BOT-1] "Yerine geç"
  in.platform.can_spectate = m.spect_available();              // [SEY-9] "İzle" (the host gave the app a spectator link and the identity)

  in.identity.app_title = m.cfg.app_title;
  in.identity.public_brand = m.cfg.public_brand;   // [v3 polish 1]
  in.identity.version = m.cfg.version;
  in.identity.is_test_build = m.cfg.test_build;
#if defined(BLT2_APP_WM_LAYER)
  in.identity.net_layer = BLT2_APP_WM_LAYER;   // [CLEAN-TAK-2] R-3: the WM layers of this build (Hakkında / Gelişmiş version line)
#endif
  in.identity.default_lobby_port = m.cfg.default_lobby_port;
  in.identity.short_id = m.cfg.short_identity;
  in.identity.long_id = m.cfg.long_identity;
  in.identity.mac = m.settings.net_mac;
  if (m.storage) {
    in.identity.data_dir_display = m.platform().display_path(m.dirs.root);
    in.identity.data_reason = reason_code(m.dirs.reason);
    in.identity.logs_dir_display = m.platform().display_path(m.dirs.logs.empty() ? m.dirs.root : m.dirs.logs);
  }

  in.state = m.state;
  const Settings& s = m.settings;
  in.settings.player_name = s.player_name;
  in.settings.player_name_in_game = runner_name(s.player_name, 0);
  in.settings.language = lang;
  in.settings.fullscreen = s.fullscreen == "off" ? FullscreenMode::Off
                          : s.fullscreen == "exclusive" ? FullscreenMode::Exclusive
                                                        : FullscreenMode::Borderless;
  in.settings.name_tags_on = s.show_name_tags;
  in.settings.fps_counter_on = s.show_fps;
  in.settings.sound_on = s.sound;
  in.settings.volume = std::clamp(s.volume, 0, 100);
  in.settings.music_volume = std::clamp(s.music_volume, 0, 100);       // [SES-AYRI-1]
  in.settings.effects_volume = std::clamp(s.effects_volume, 0, 100);
  in.settings.late_cushion_max = late_cushion_max_choice(s.late_cushion_max);   // [KUCUK-2] [KUCUK-3]
  in.settings.late_cushion_room = m.room_cush_now();   // [3.6 C-PAY-ODA]
  {   // [KUCUK-2, ruling 239] what the "Patlatma skorları" button's hint shows: L3 / the key, or neither when the player bound them
    const MatrisShortcut sc = matris_shortcut(s);
    in.input.matris_pad = sc.pad;
    in.input.matris_key = sc.key;
    const SonanHideShortcut sh = sonan_hide_shortcut(s);   // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's hide / show key and button
    in.input.sonan_hide_key = sh.key;
    in.input.sonan_hide_pad = sh.pad.empty() ? std::string() : sh.pad == "rightstick" ? std::string("R3") : sh.pad == "leftstick" ? std::string("L3")
                                                              : pad_button_label(sh.pad).first.get(lang);
    // [3.7 T-CILASON 3] the game's A of player 1 on this device, for "Devam etmek için …"
    in.input.game_a_pad = s.pads.pads.empty() ? PadBindings{}.a : s.pads.pads.front().a;
    in.input.game_a_pad_label = pad_button_label(in.input.game_a_pad).first;
    in.input.game_a_key = display_key_name(lang, s.keybindings.a);
  }
  in.settings.menu_sounds = s.menu_sounds;   // [B1]
  in.settings.son_an = s.son_an;   // [3.5 SONAN-35]
  in.settings.bomb_turbo = s.bomb_turbo;   // [3.6 TURBO-AYAR]
  in.settings.touch_mode = TouchMode(std::clamp(s.touch_mode, 0, 2));   // [MUI-2]
  in.settings.touch_haptic = s.touch_haptic;
  in.settings.touch_dpad = std::clamp(s.touch_dpad, 0, 1);   // [3.7 T-DPAD]
  in.settings.menu_sound_set = std::clamp(s.menu_sound_set, 1, 3);
  in.settings.replay_record = s.replay_record;   // [v22-replay]
  in.settings.replay_keep = m.retention().keep_matches;   // [v31 replaykeep] effective, shown read-only in Ayarlar
  in.settings.replay_cap_mb = int(m.retention().cap_mb);
  in.settings.texture_smoothing = s.texture_upscale > 1;
  in.display.chosen = m.current_filter();   // [v3-upscale] (the host adds offered / available / checking / active)
  in.display.note = m.filter_note;
  in.display.note_warn = m.filter_note_warn;
  in.display.switch_docked = m.display_docked;
  in.settings.auto_battle_menu = s.auto_enter_battle_lobby;
  in.settings.lobby_port = s.lobby_port;
  in.settings.server_address = m.inet_addr();
  in.settings.server_saved = !in.settings.server_address.empty();
  in.settings.last_ip = s.last_ip;
  in.settings.room_name = room_name_for(s);
  const std::string custom = utf8::trim(s.new_room_name);
  in.settings.room_name_is_auto = custom.empty() || custom == "Bomberman Battle Oda #1";
  in.settings.room_lcap_l = m.lcap_pick();   // [v3.1 LCAP + B10]
  in.settings.room_cush = room_cush_choice(s.room_cush);   // [3.6 C-PAY-ODA]
  in.settings.room_turbo = turbo_choice(s.room_turbo);     // [3.6 TURBO-BOMBA]
  if (s.lcap_last) in.settings.lcap_last = lcap_advice(*s.lcap_last);

  // ---- room ----
  std::optional<LobbySnapshot> snap = m.svc.lobby ? m.svc.lobby->snapshot() : std::nullopt;
  if (snap) {
    UiRoom& r = in.room;
    r.present = true;
    r.room_id = snap->room_id;
    r.name = snap->room.room_name;
    r.mode = m.room_mode;
    r.my_slot = snap->slot;
    r.max_players = snap->room.max_players;
    std::vector<std::pair<std::string, int>> names;
    for (const auto& p : snap->room.players) {
      if (p.slot < 0 || p.slot >= kMaxPlayers) continue;
      UiMember& mem = r.members[static_cast<size_t>(p.slot)];
      mem.present = true;
      mem.slot = p.slot;
      mem.name = p.name;
      mem.is_host = p.is_host;
      mem.is_me = p.slot == snap->slot;
      mem.ready = p.ready;
      mem.conn = conn_of(p.net_state);
      mem.left = mem.conn == MemberConn::Gone && p.gone_why.value_or("") == "left";   // [3.5 VI-1] "Odadan çıktı", not "koptu"
      if (const auto& lo = snap->room.left_out; lo && mem.conn == MemberConn::Gone)   // [3.7 X-GIRIS]
        mem.outside = std::find(lo->slots.begin(), lo->slots.end(), p.slot) != lo->slots.end();
      mem.rtt_ms = p.rtt_ms && *p.rtt_ms > 0 ? *p.rtt_ms : -1;   // 0 / absent = unknown (relay: 0 before the first sample)
      mem.owner_slot = p.owner_slot ? *p.owner_slot : -1;          // [v22-party] a local player of that device
      mem.aid = p.aid && *p.aid >= 0 && *p.aid < kMaxPlayers ? *p.aid : -1;   // [v3.1 NAME-SEAT] its bomber, from the server
      mem.slow = p.slow ? std::clamp(*p.slow, 0, 2) : 0;   // [v3.1 B9] only in a running match; the UI ignores it elsewhere
      if (p.is_host) r.host_name = p.name;
      if (mem.is_me) r.i_am_host = p.is_host;
      names.emplace_back(p.name, p.slot);
    }
    for (const auto& line : snap->room.chat) r.chat.push_back(parse_chat_line(line, names));
    r.chat_serial = m.chat_serial;
    r.weak_connection = snap->poll_failures > 0;
    const bool starting = m.start_requested || m.lobby_busy("start");
    r.phase = (snap->room.in_game || m.session_active) ? RoomPhase::InMatch : (starting ? RoomPhase::Starting : RoomPhase::Lobby);
    r.start_enabled = r.i_am_host && snap->room.players.size() >= 2 && !starting && !snap->room.in_game && !m.session_active &&
                      !m.party_room_pending() && !m.lobby_busy("party");   // [v22-party] not before the room shows this device's local players ([3.5 YEREL-AD] nor a rename under way)
    // [v3 T2] ruling 69 F2: whether this station leaving ends the match for the others (the quit card's line)
    r.local_add_hint = m.room_local_add_hint(*snap);   // [v3.1 B11]
    r.local_edit_busy = m.party_room_pending() || m.lobby_busy("party");
    r.is_private = snap->room.join_code.has_value() || m.room_is_private;   // [3.5 SEC-8]
    r.join_code = snap->room.join_code.value_or(std::string());
    r.can_kick = r.i_am_host && !m.rh.active;
    // [3.5 ODA-YETKI] the owner's powers in an internet room whose server takes them; transfer only outside a game
    r.can_close = m.owner_ops_here();
    r.can_transfer = r.can_close && r.phase == RoomPhase::Lobby;
    r.out_of_game = m.left_game && snap->room.in_game && !m.session_active && !m.rh.active;   // [3.5 DONUS-DUGME] ruling 269
    r.can_return = r.out_of_game && m.rejoin_button() && m.rj.room_id == snap->room_id;
    r.left_out = m.left_out && snap->room.in_game;   // [3.7 X-GIRIS H-125] also while its seat request runs
    r.can_take = m.left_out_can_take(*snap);
    r.can_watch = m.left_out_can_watch(*snap);
    r.leave_closes = !m.rh.active && m.room_on_own_lan_server();   // [3.5 UI-KUCUK] ruling 222: the UI asks before "Odadan çık" closes the room
    for (const auto& p : snap->room.players)
      if (p.slot >= 0 && p.slot < kMaxPlayers) r.members[size_t(p.slot)].can_own = r.can_transfer && Impl::can_own_seat(p, snap->slot);
    r.hostmig = m.room_hostmig(snap->room);
    r.host_leave_keeps_match = r.hostmig && (Impl::match_parent_slot(snap->room) != snap->slot || Impl::real_seats(snap->room) >= 3);
    if (const auto& lc = snap->room.lcap) {   // [v3.1 LCAP + B10] visible to everybody in the room
      r.lcap.present = true;
      r.lcap.l_max = lc->l_max;
      r.lcap.bound = std::clamp(lc->bound, kLcapMin, kLcapMax);
      r.lcap.can_edit = r.i_am_host && r.phase == RoomPhase::Lobby;
      r.lcap.cush = lc->cush ? room_cush_choice(*lc->cush) : kRoomCushPlayer;   // [3.6 C-PAY-ODA]
      r.lcap.turbo = lc->turbo ? turbo_choice(*lc->turbo) : 0;                 // [3.6 TURBO-BOMBA]
      r.lcap.live_l = lc->live_l ? *lc->live_l : -1;
      if (lc->live_slot) {
        for (const auto& p : snap->room.players) {
          if (p.slot == *lc->live_slot) r.lcap.live_name = p.name;
        }
      }
      r.lcap.live_text = lcap_live_text(r.lcap.live_l, r.lcap.live_name);
      if (lc->last) r.lcap.last = lcap_advice(*lc->last);
    }
    if (snap->room.bets) {   // [v3.1 B13] a server that takes bets lists them (possibly none) while a match runs
      r.bets.supported = true;
      for (const BetWire& b : *snap->room.bets) r.bets.list.push_back(UiBet{b.slot, b.pick, b.pts, b.rnd, b.at.value_or(0u)});   // [3.6 D-KAHIN] + at
    }
    r.spectator_count = snap->room.spectator_count ? *snap->room.spectator_count : (snap->room.spectators ? int(snap->room.spectators->size()) : 0);   // [SEY-9]
    // [3.7 P-LANCAST] the badge for everybody in the room; the owner's switch where the cast is possible (or already on)
    r.cast_badge = snap->room.cast;
    r.cast_can = m.ca.want || m.cast_possible();
    r.cast_on = m.ca.want;
    r.cast_live = m.ca.link && m.ca.link->status().up == "bound";
    r.cast_watchers = m.ca.want ? m.ca.watchers : 0;
    if (!snap->room.in_game && !m.session_active && snap->room.spectators) r.spectator_names = *snap->room.spectators;   // names in the lobby, the number in a match
    if (snap->room.takers)   // [BOT-1] the newcomers of the running match
      for (const Taker& t : *snap->room.takers)
      {
        // [GEC-1] a seat this app's game showed empty in this match: "Ali, N. bombacı olarak oyuna katıldı."; a waiting
        // newcomer while the game still shows empty seats goes to one of them (no computer-player line then)
        const bool empty_left = m.tk.free > 0;
        if (t.done && t.aid && *t.aid > 0 && *t.aid < kMaxPlayers && (m.tk.free_seen & (1 << *t.aid)))
          r.take_lines.push_back(str::join_room_line(t.name, *t.aid + 1));
        else if (t.done && t.aid)
          r.take_lines.push_back(str::take_room_line(t.name, *t.aid + 1));
        else if (!empty_left)
          r.take_lines.push_back(str::take_room_waiting(t.name));
      }
    if (m.notice.kind != UiRoom::NoticeKind::None && m.now() < m.notice_until_s) r.notice = m.notice;
  } else if (m.rh.active) {
    // [v3 T2] ruling 69 F2 S6: the room as it was last seen while it moves to the successor's server (no actions)
    UiRoom& r = in.room;
    r.present = true;
    r.room_id = m.rh.room.room_id;
    r.name = m.rh.room.room_name;
    r.mode = RoomMode::Lan;
    r.my_slot = m.rh.my_slot;
    r.max_players = m.rh.room.max_players;
    std::vector<std::pair<std::string, int>> names;
    for (const auto& p : m.rh.room.players) {
      if (p.slot < 0 || p.slot >= kMaxPlayers) continue;
      UiMember& mem = r.members[static_cast<size_t>(p.slot)];
      mem.present = true;
      mem.slot = p.slot;
      mem.name = p.name;
      mem.is_host = p.slot == m.rh.cand.slot;   // the successor becomes the owner of the moved room
      mem.is_me = p.slot == m.rh.my_slot;
      mem.owner_slot = p.owner_slot ? *p.owner_slot : -1;
      if (mem.is_host) r.host_name = p.name;
      if (mem.is_me) r.i_am_host = mem.is_host;
      names.emplace_back(p.name, p.slot);
    }
    for (const auto& line : m.rh.room.chat) r.chat.push_back(parse_chat_line(line, names));
    r.chat_serial = m.chat_serial;
    r.phase = RoomPhase::Lobby;
    r.start_enabled = false;
    r.hostmig = true;
    r.rehome.active = true;
    r.rehome.room_moved = m.rh.room_moved;
    r.rehome.me = m.rh.cand.slot == m.rh.my_slot;
    r.rehome.successor = m.rh.cand.name;
    r.rehome.attempt = std::max(1, m.rh.attempt);
    r.rehome.seconds = static_cast<float>(m.now() - m.rh.started_s);
  }

  // ---- LAN ----
  ProbeSnapshot probe;
  if (m.svc.lan) probe = m.svc.lan->snapshot();
  in.lan.searching = m.svc.lan != nullptr && m.state == AppState::Lan && !snap;
  in.lan.seconds_in_screen = m.state == AppState::Lan ? m.now() - m.lan_entered_s : 0;
  for (const auto& srv : probe.servers) {
    for (const auto& room : srv.rooms) in.lan.rooms.push_back(m.row_of(srv.addr, room, srv.rtt_ms, RoomMode::Lan));
  }
  for (const auto& room : m.manual_rooms) {
    const bool dup = std::any_of(in.lan.rooms.begin(), in.lan.rooms.end(),
                                 [&](const UiRoomRow& x) { return x.server_addr == m.manual_addr && x.room_id == room.room_id; });
    if (!dup) in.lan.rooms.push_back(m.row_of(m.manual_addr, room, m.manual_rtt, RoomMode::Lan));
  }
  in.lan.create_private = m.create_private;   // [3.5 SEC-8]
  in.lan.create_busy = m.jobs.busy("host_prep") || m.lobby_busy("host");
  in.lan.join_busy = m.lobby_busy("join");
  const bool hint = m.lan_hint_visible(probe);
  if ((m.problem && m.problem->code == ProblemCode::LocalNetwork) || hint) {
    in.lan.create_blocked_reason = UiText("Önce izni ver", "Allow access first");
  }

  // ---- internet ----
  in.internet.address = m.inet_addr();
  in.internet.has_address = !in.internet.address.empty();
  in.internet.address_rejected = m.inet_rejected;
  in.internet.password = m.ml_card();   // [3.7 X-MASTER]
  in.internet.create_private = m.create_private;   // [3.5 SEC-8]
  in.internet.create_busy = m.lobby_busy("host");
  in.internet.join_busy = m.lobby_busy("join") || m.su.ask || (m.sp.on && m.sp.lobby && m.sp.idx < 0 && !m.sp.rejoin);   // [3.7 IZLE-YETIM] grey only while a watch registration is in flight (or the question card is up), not for the whole watch
  if (m.inet) {
    const InternetPoller::State st = m.inet->state();
    const bool now_addr = st.addr == in.internet.address;
    if (in.internet.has_address && now_addr && st.reachable) {
      in.internet.reach = *st.reachable ? Reach::Reachable : Reach::Unreachable;
    }
    in.internet.first_poll_pending = in.internet.has_address && (!now_addr || !st.reachable);
    if (now_addr) {
      for (const auto& room : st.rooms) in.internet.rooms.push_back(m.row_of(st.addr, room, st.rtt_ms, RoomMode::Internet));
      if (m.cl.addr == st.addr) {   // [3.7 P-LANCAST] the cast rooms: watch only, their own label ("Yerel oda")
        for (const auto& c : m.cl.rooms) {
          UiRoomRow row = m.row_of(st.addr, Impl::cast_summary(c), st.rtt_ms, RoomMode::Internet);
          row.cast = true;
          row.watchable = true;
          row.compatible = m.cfg.watch_identity.size() >= 16 && c.watch == m.cfg.watch_identity.substr(0, 16);
          row.takeable = false;
          row.take_seats = UiText();
          row.free_seats = row.com_seats = 0;
          in.internet.rooms.push_back(std::move(row));
        }
      }
      in.internet.rtt_ms = st.rtt_ms ? *st.rtt_ms : -1.0f;
      in.internet.detail = st.detail;
    }
    if (st.latest) {   // [3.5 SURUM-BILDIRIM] the newest release an internet server announced (the UI compares and shows the card)
      in.update.known = true;
      in.update.version = st.latest->version;
      in.update.build = st.latest->build;
      in.update.download = st.latest->download.value_or(std::string());
    }
  }
  if (!in.internet.has_address) {
    in.internet.create_blocked_reason = UiText("Önce sunucu adresini gir.", "Enter the server address first.");
  } else if (in.internet.first_poll_pending) {
    in.internet.create_blocked_reason = UiText("Sunucuya bağlanılıyor…", "Connecting to the server…");
  } else if (in.internet.reach != Reach::Reachable) {
    in.internet.create_blocked_reason = UiText("Sunucuya ulaşılamıyor.", "The server cannot be reached.");
  }

  // [E-FREEBIOS] in.bios stays at its default (Ready): the built-in FreeBIOS never blocks a room
  in.back_to = m.back_stack.empty() ? AppState::Home : m.back_stack.back();   // task E: Ayarlar asks first when opened from the Tab menu

  // ---- advanced ----
  in.advanced.my_address = m.local_ip + ":" + std::to_string(m.lobby_port);
  in.advanced.ip_busy = m.jobs.busy("list") || m.lobby_busy("join");
  in.advanced.manual_server = m.manual_addr;
  for (const auto& room : m.manual_rooms) in.advanced.manual_rooms.push_back(m.row_of(m.manual_addr, room, m.manual_rtt, RoomMode::Lan));
  in.advanced.internet_test = m.conn_test;
  in.advanced.lan_server_running = m.svc.relay && m.svc.relay->running();
  in.advanced.log_lines = m.log_lines;
  in.advanced.log_upload = m.log_up_ui();   // [3.6 H-GUNLUK-YUKLE]

  // ---- party ----
  in.party.count = static_cast<int>(m.party.size());
  for (size_t i = 0; i < m.party.size() && i < static_cast<size_t>(kMaxPlayers); ++i) {
    UiPartySlot& slot = in.party.slots[i];
    const PartyMember& pm = m.party[i];
    slot.joined = true;
    if (i == 0) {
      slot.name = runner_name(s.player_name, 0);
      slot.device = m.pads.empty() ? DeviceKind::Keyboard : DeviceKind::KeyboardAndPad;
      if (m.touch_p1_local()) {   // [PARTY-MOB] touch plays P1; the pads are the guests'
        slot.device = DeviceKind::None;
      } else if (const PadInfo* const p1 = m.p1_pad()) {
        slot.pad_number = static_cast<int>(p1 - m.pads.data()) + 1;
        slot.device_name = p1->name;
      }
    } else {
      slot.name = m.party_display_name(i);   // [3.5 YEREL-AD] the guest's own name, else "Oyuncu N"
      slot.device = DeviceKind::Pad;
      slot.device_name = pm.pad_name;
      if (pm.pad_id) {
        for (size_t k = 0; k < m.pads.size(); ++k) {
          if (m.pads[k].id == *pm.pad_id) slot.pad_number = static_cast<int>(k + 1);
        }
      }
    }
  }
  in.party.pads_ok = true;
  in.party.join = m.party_join();   // [3.7 Q-TABLETKOL]
  in.input.touch_p1 = m.touch_holds_p1();
  in.guest_entry.open = m.ge.open;   // [3.5 YEREL-AD]
  in.guest_entry.seat = m.ge.seat;
  in.guest_entry.room = m.ge.room;
  in.guest_entry.by_pad = m.ge.pad.has_value();
  in.guest_entry.confirm_serial = m.ge.confirm_serial;
  in.guest_entry.type_serial = m.ge.type_serial;
  in.guest_entry.current = m.ge.open ? m.guest_custom(static_cast<size_t>(m.ge.seat)) : std::string();
  in.join_code.open = m.jc.open;   // [3.5 SEC-8]
  in.join_code.room_id = m.jc.room_id;
  in.join_code.server_addr = m.jc.addr;
  in.join_code.error = m.jc.error;
  in.join_code.busy = m.jc.busy;
  in.join_code.open_serial = m.jc.serial;
  {   // [3.5 HIZ-KAPI] the speed-test card
    UiSpeed& sp = in.speed;
    sp.available = m.speed_gate_on();
    sp.stage = m.speed_stage;
    sp.why = m.speed_why;
    sp.open_serial = m.speed_serial;
    sp.progress = static_cast<float>(m.spd.progress);
    sp.measuring = m.spd.measuring;
    sp.attempt = m.spd.attempt;
    sp.attempts = speedtest::kMaxAttempts;
    sp.fps = static_cast<float>(m.spd.result.st.fps);
    sp.p99_ms = static_cast<float>(m.spd.result.st.p99_ms);
    sp.min_fps = static_cast<float>(speedtest::kPassMinFps);
    sp.max_p99_ms = static_cast<float>(speedtest::kPassMaxP99Ms);
    sp.has_last = m.settings.speed.present && m.settings.speed.key == m.speed_key() && m.settings.speed.device == m.cfg.speed_device;
    sp.last_pass = sp.has_last && speedtest::record_passes(m.settings.speed);
    sp.last_fps = sp.has_last ? static_cast<float>(m.settings.speed.fps) : 0.0f;
  }
  in.party.start_busy = m.session_active;
  // [v22-party] the local players carried into a room
  in.party_room.active = m.party_room_wanted() > 0;
  in.party_room.local_players = m.party_room_wanted();
  if (in.party_room.active) {
    for (size_t i = 0; i < m.party.size() && i < static_cast<size_t>(kMaxPlayers); ++i) in.party_room.names.push_back(m.party_display_name(i));
  }
  in.party_room.seating = m.party_room_pending();

  // ---- controls ----
  UiControls& c = in.controls;
  c.player = m.controls_player;
  c.show_p1_pad = m.show_p1_pad;
  static const char* kKeyActions[12] = {"UP", "DOWN", "LEFT", "RIGHT", "A", "B", "X", "Y", "L", "R", "START", "SELECT"};
  KeyBindings kb = s.keybindings;
  for (const char* act : kKeyActions) {
    UiKeyRow row;
    row.action = act;
    row.key = *key_slot(kb, act);
    row.key_label = display_key_name(lang, row.key);
    c.keyboard_rows.push_back(row);
  }
  const PadBindings pb = static_cast<size_t>(m.controls_player) < s.pads.pads.size() ? s.pads.pads[static_cast<size_t>(m.controls_player)] : PadBindings{};
  for (const char* t : kPadTargets) {
    UiPadRow row;
    row.ds_button = t;
    row.sdl_name = pb.get(t);
    auto [label, hint_text] = pad_button_label(row.sdl_name);
    row.label = label;
    row.hint = hint_text;
    c.pad_rows.push_back(row);
  }
  {   // [3.6 D-SAHIP-CEVAP DAR-2] the app's own key rows (P1's pages): the Son An board's hide / show key and pad button
    c.sonan_key.action = kSonanKeyTarget;
    c.sonan_key.key = s.sonan_hide_key;
    c.sonan_key.key_label = display_key_name(lang, s.sonan_hide_key);
    c.sonan_pad.ds_button = kSonanPadTarget;
    c.sonan_pad.sdl_name = s.sonan_hide_pad;
    auto [slabel, shint] = pad_button_label(s.sonan_hide_pad);
    c.sonan_pad.label = slabel;
    c.sonan_pad.hint = shint;
  }
  c.movement = pb.movement == "dpad" ? Movement::DPad : (pb.movement == "lstick" ? Movement::LStick : Movement::Both);
  c.listening = m.listening;
  for (size_t k = 0; k < m.pads.size(); ++k) {
    UiPadInfo pi;
    pi.id = m.pads[k].id;
    pi.name = m.pads[k].name;
    pi.player = m.p1_page_pad() == &m.pads[k] ? 0 : -1;
    for (size_t i = 1; i < m.party.size(); ++i) {
      if (m.party[i].pad_id && *m.party[i].pad_id == pi.id) pi.player = static_cast<int>(i);
    }
    c.pads.push_back(pi);
  }
  if (m.controls_player == 0) {
    c.player_pad_name = m.p1_page_pad() != nullptr ? m.p1_page_pad()->name : std::string();
  } else if (m.controls_player < static_cast<int>(m.party.size())) {
    const PartyMember& pm = m.party[static_cast<size_t>(m.controls_player)];
    c.player_pad_name = pm.pad_id ? pm.pad_name : std::string();
  }
  c.back_to = m.controls_back;

  // ---- boot / match ----
  if (snap && m.entry.gate.waiting && m.gate_sent.need > 0 && m.state == AppState::Match) {   // [3.7 X-GIRIS H-125] the host waits for them
    in.match.start_wait.waiting = true;
    in.match.start_wait.pressed = m.entry.gate.pressed;
    in.match.start_wait.left_s = m.entry.gate.left_s;
    // [3.7 X-GIRIS2 XG-REV-1] the server tells a member's aid a moment after the game's lobby shows it: a member without one is named
    // only while nobody of them can be the one that is in already (else the card says "Bir oyuncu")
    int missing = m.gate_sent.need;
    for (int a = 1; a < 8; ++a) missing -= (m.entry.gate.in & ~m.gate_sent.gone & (1u << a)) != 0;
    std::vector<std::string> surely, maybe;
    for (const auto& p : snap->room.players) {
      if (p.slot == snap->slot || p.net_state.value_or("") == "gone") continue;
      if (!p.aid || *p.aid < 0 || *p.aid >= 8) maybe.push_back(p.name);
      else if (!(m.entry.gate.in & (1u << *p.aid))) surely.push_back(p.name);
    }
    if (static_cast<int>(surely.size() + maybe.size()) <= missing) surely.insert(surely.end(), maybe.begin(), maybe.end());
    in.match.start_wait.names = surely;
  }
  if (m.state == AppState::Booting) {
    in.boot.phase = str::booting();
    in.boot.seconds = m.now() - m.boot_started_s;
  }
  // [SEY-9] this device WATCHES (a view runs): the match overlay is the room's, the roster the recorded room's by seat
  const bool watching = m.sp.on && !m.sp.rejoin && (m.sp.session || m.sp.finish_pending) && is_session_state(m.state);
  // [3.6 D-KUCUK H-341] a returned station plays without a lobby seat: when the server sends the match's bets (3.6, `--bets on`) its
  // overlay is the room's (the roster by bomber, the bets board, its own pick), the data coming from its registration
  const bool rj_room = !watching && m.sp.on && m.sp.rejoin && m.su.rj_bets && m.sp.rejoin_aid >= 0 && m.sp.session && is_session_state(m.state);
  in.match.kind = (watching || rj_room) ? MatchKind::Room : m.match_kind;
  in.match.menu_runs = m.menu_runs();   // [3.7 M-DONUS RJ-MENU-PAUSE] the hosts' `paused`: the menu does not pause a stream session
  bool replay_seats = false;   // [REPLAY-FMT] the replay's file carries the seat map: the roster is by seat (as in a room)
  if (watching) {
    for (const auto& pl : m.su.players) {
      if (pl.first < 0 || pl.first >= kMaxPlayers) continue;
      UiMember& mem = in.match.roster[static_cast<size_t>(pl.first)];
      mem.present = true;
      mem.slot = pl.first;
      mem.name = pl.second;
      mem.is_host = pl.first == 0;
      mem.is_me = false;
      mem.conn = MemberConn::Connected;
    }
    in.match.spect.active = !(m.sp.take && m.tk.state == 2);   // [BOT-1] a newcomer playing its seat is not a watcher any more
    if (m.sp.take && m.tk.state >= 1 && m.tk.aid > 0 && m.tk.aid < kMaxPlayers) {
      UiMember& mem = in.match.roster[static_cast<size_t>(m.tk.aid)];
      mem.present = true;
      mem.slot = m.tk.aid;
      mem.name = utf8::trim(m.settings.player_name);
      if (mem.name.empty() || mem.name == "Bomber1") mem.name = "Bomber" + std::to_string(m.tk.aid + 1);   // [3.6 A-YERINE-GEC H-119] as the server names it
      mem.is_me = m.tk.state == 2;
      mem.conn = MemberConn::Connected;
    }
    in.match.spect.catching_up = m.su.catching;
    in.match.spect.spectators = m.su.spectators;
    in.match.spect.room_name = m.su.room_name;
    in.match.spect.replay = m.sp.file;   // [B5-2]
    if (m.sp.file && m.sp.link) {
      // [B5-FMT2] a stored server replay plays through the device player: the bar (pause, 1x/2x/4x, "Sonraki tur", Çık) and the
      // players panel instead of the room panel; the room line is "Sunucu" (the list has no room name), the date the item's
      in.match.kind = MatchKind::Replay;
      UiReplayPlayer& pl = in.replay.player;
      pl.room_name = UiText("Sunucu", "Server").get(lang);
      pl.when = m.su.room_name;
      pl.paused = m.sp.file_ctl.paused;
      pl.speed = m.sp.file_ctl.speed;
      const session::ReplayProgress pr = m.sp.link->replay_progress();
      pl.round = std::max(1, pr.round);
      pl.rounds = 0;   // not known before the end (the file carries no round index: docs/v35/B5-FMT2.md §2)
      pl.t_ms = pr.t_ms;
      pl.total_ms = std::max(m.sp.file_total_ms, pr.t_ms);
      pl.can_next_round = (pr.can_next_round || m.spect_file_next_point() >= 0) && !m.sp.file_ended;
      pl.can_prev_round = m.spect_file_prev_point() >= 0 && !pr.seeking;   // [G-SUNUCU-NOKTA] only with round points
      pl.seeking = pr.seeking;
      if (m.sp.seek_to > m.sp.seek_from && !m.sp.file_ended && !pr.ended && !(pr.key_valid && pr.key_n >= m.sp.seek_to)) {   // [3.7 P-CILA4] also while the view starts anew
        pl.seeking = true;
        pl.can_prev_round = false;
        const uint32_t at = pr.key_valid ? std::max(pr.key_n, m.sp.seek_from) : m.sp.seek_from;
        pl.seek_pct = int(100.0 * double(at - m.sp.seek_from) / double(m.sp.seek_to - m.sp.seek_from));
      }
      pl.ended = pr.ended || m.sp.file_ended;
      m.hlp.fill(pl);   // [3.6 G-ONE-CIKAN-2]
      m.marks_fill(pl);   // [3.7 P-VIDEO1]
      pl.can_clip = m.clip_offered();   // [3.7 P-ANLAR]
      pl.can_analyse = m.analysis_offered() && !m.hlp.complete();   // [3.7 P-CILA4]
      m.clip_choice(pl);
    }
  } else if (rj_room) {
    // [3.6 D-KUCUK H-341] roster[aid] = who sits at that bomber (the lobby view's names, the lobby slot of each); UiSeatMap from the server
    UiSeatMap sm;
    sm.from_server = true;
    for (const auto& e : m.su.rj_seats) {
      UiMember& mem = in.match.roster[size_t(e.aid)];
      mem.present = true;
      mem.slot = e.slot;
      mem.aid = e.aid;
      mem.name = e.name;
      mem.is_host = e.slot == 0;
      mem.is_me = e.aid == m.sp.rejoin_aid;
      mem.conn = MemberConn::Connected;
      sm.slot_of_seat[size_t(e.aid)] = int8_t(e.slot);
      if (sm.seat_of_slot[size_t(e.slot)] < 0) sm.seat_of_slot[size_t(e.slot)] = int8_t(e.aid);
    }
    in.match.seats = sm;
    replay_seats = true;   // (the seat map is the server's: not seat = slot)
    in.room.bets.supported = true;
    for (const BetWire& b : m.su.rj_list) in.room.bets.list.push_back(UiBet{b.slot, b.pick, b.pts, b.rnd, b.at.value_or(0u)});
  } else if (m.match_kind == MatchKind::Replay) {   // [v22-replay] the recorded room's seats; this device's are "(sen)"
    const std::vector<replay::SeatEntry> fs = m.play ? m.play->seats() : std::vector<replay::SeatEntry>{};
    if (m.play && !fs.empty()) {
      // [REPLAY-FMT, NS-1 / KARNE-4] roster[aid] = who sat at that bomber (UiSeatMap, as a live room shows it); a seated
      // entry without a name takes the header's name of its slot
      const replay::ReplayHeader& h = m.play->header();
      UiSeatMap sm;
      sm.from_server = true;
      for (const replay::SeatEntry& e : fs) {
        UiMember& mem = in.match.roster[e.aid];
        mem.present = true;
        mem.slot = e.slot;
        mem.aid = e.aid;
        mem.name = e.name;
        if (mem.name.empty())
          for (const replay::ReplayPlayer& pl : h.players)
            if (pl.slot == e.slot) mem.name = pl.name;
        mem.is_host = e.slot == 0;
        mem.is_me = std::find(h.local_slots.begin(), h.local_slots.end(), int(e.slot)) != h.local_slots.end();
        sm.slot_of_seat[e.aid] = int8_t(e.slot);
        if (sm.seat_of_slot[e.slot] < 0) sm.seat_of_slot[e.slot] = int8_t(e.aid);
      }
      in.match.seats = sm;
      replay_seats = true;
    } else if (m.play) {
      const replay::ReplayHeader& h = m.play->header();
      for (const replay::ReplayPlayer& pl : h.players) {
        if (pl.slot < 0 || pl.slot >= kMaxPlayers) continue;
        UiMember& mem = in.match.roster[static_cast<size_t>(pl.slot)];
        mem.present = true;
        mem.slot = pl.slot;
        mem.name = pl.name;
        mem.is_host = pl.slot == 0;
        mem.is_me = std::find(h.local_slots.begin(), h.local_slots.end(), pl.slot) != h.local_slots.end();
      }
    }
  } else if (m.match_kind == MatchKind::Room && snap) {
    // [v3.1 NAME-SEAT] by seat (= DS aid, the bomber's colour): the server's aid of each member, else seat = slot
    std::array<UiMember, kMaxPlayers> playing = in.room.members;
    if (snap->room.left_out)   // [3.7 X-GIRIS] a member the match went on without, and that left its session, is no bomber of it
      for (const int ls : snap->room.left_out->slots)
        if (playing[static_cast<size_t>(ls)].conn == MemberConn::Gone) playing[static_cast<size_t>(ls)] = UiMember{};
    in.match.seats = seat_map_of(playing);
    in.match.roster = roster_by_seat(playing, in.match.seats);
    if (snap->room.takers)   // [BOT-1] a computer seat a newcomer plays since a round start carries the newcomer's name
      for (const Taker& t : *snap->room.takers) {
        if (!t.done || !t.aid || *t.aid < 1 || *t.aid >= kMaxPlayers) continue;
        UiMember& mem = in.match.roster[static_cast<size_t>(*t.aid)];
        if (mem.present) continue;
        mem.present = true;
        mem.aid = *t.aid;
        mem.name = t.name;
        mem.slot = t.voice.value_or(-1);   // [3.7 X-GIRIS H-106] its own voice seat; -1 (a server that does not say it) = no speaking mark
        mem.conn = MemberConn::Connected;
        if (t.rtt_ms) mem.rtt_ms = *t.rtt_ms;   // [3.6 A-YERINE-GEC H-120] the relay's round trip of its session
      }
  } else {
    for (int i = 0; i < kMaxPlayers && i < in.party.count; ++i) {
      UiMember& mem = in.match.roster[static_cast<size_t>(i)];
      mem.present = true;
      mem.slot = i;
      mem.name = in.party.slots[static_cast<size_t>(i)].name;
      mem.is_me = i == 0;
      mem.is_host = i == 0;
      mem.input = i == 0 ? InputKind::Keyboard : InputKind::Pad;
      if (m.match_kind == MatchKind::Single) break;
    }
  }
  if ((m.match_kind != MatchKind::Room || !snap) && !replay_seats) in.match.seats = seat_map_of(in.match.roster);   // seat = slot (no aids)
  // [3.5 REJOIN-SW] the returning player's fast replay of the match so far is a catch-up too: the hosts' clock and watchdog rules
  // treat it as one (the Switch's 1785 MHz, no ladder step, no filter verdict). `active` stays false: it is not a watcher's view.
  if (m.rj.going && !m.rj.live) in.match.spect.catching_up = true;
  // [3.5 RJ-KEYS HITCH-5] after REJOIN_LIVE (or a newcomer's take) the rebuild may still drain a backlog unpaced: the Switch's governor
  // must not judge that as 1x play (on the console of 2 Dec 2026 it stepped the clock up for good)
  if ((m.rj.going || m.sp.take) && m.sp.session && m.sp.link) {
    const session::SpectatorStatus ss = m.sp.link->status();
    const uint64_t played = ss.sets > ss.buffered ? ss.sets - ss.buffered : 0;
    in.match.spect.backlog = uint64_t(ss.live_n) > played + 24;
  }

  // ---- [v22-replay] Tekrarlar and the playback bar ----
  // [REPLAY-SP] a single-player session that is not in a match yet (menus, the story) has recorded nothing: no row yet
  in.match.replay_recording = m.rec && m.rec->started() && !m.rec->failed() && (m.match_kind != MatchKind::Single || m.rec->has_seed());
  in.match.replay_kept = m.rec_keep;
  {
    UiReplayList& rl = in.replay.list;
    rl.recording_on = s.replay_record;
    rl.keep_auto = m.retention().keep_matches;
    rl.focus_path = m.replay_focus;
    rl.can_play = m.cfg.replay_playback;
    m.evt_fill(in.events);   // [3.5 EVT-UI] all default (nothing drawn) unless the calendar is on and the server has one
    m.lb_fill(in.stats);     // [3.7 W-LIDER] available with an internet server address
    m.ml_fill(in.servers);   // [3.7 X-MASTER] available with a lobby client
    if (m.okey) m.okey->fill(&in.own_key);   // [3.7 Z-ANAHTAR]
    m.srv_fill(rl.server);   // [B5-2] the Sunucu tab (available only with the spectator switch on)
    rl.can_export = m.cfg.video_export && m.cfg.replay_playback && in.platform.can_export_video;   // [h265] [AND-OS]
    {   // [3.5 VIDEO-CERCEVE] the export dialog opens with the last choice
      DisplayFilter vf = DisplayFilter::Xbrz;
      if (display_filter_from_string(s.video_filter, &vf)) rl.video_filter = vf;
      rl.video_framed = s.video_framed;
      rl.video_captions = s.video_captions;   // [3.7 P-OZET]
      rl.video_spiker = s.video_spiker;   // [3.7 Z-FILM]
      rl.video_high = s.video_high;   // [3.7 P-VIDEO2]
      if (rl.can_export && in.state == AppState::Replays) rl.video_high_ok = m.video_high_bits(true);
      rl.video_cost = m.video_costs();   // [3.7 P-TELEFON]
      rl.video_max_bytes = m.cfg.video_max_bytes;
    }
    rl.can_analyse = m.analysis_offered();   // [3.7 P-ANALIZ]
    rl.server.can_analyse = rl.can_analyse;
    if (m.clip_offered() && in.state == AppState::Replays) rl.ozet_high_ok = m.video_high_bits(false);   // [3.7 P-OZET] the H.264 encoder's
    if (m.ana.state != AnalysisReport::State::Idle && m.ana.state != AnalysisReport::State::Cancelled && !m.ana_auto) {   // [3.7 P-OZET] no card for the automatic one
      UiReplayAnalysis& x = rl.analysis;
      x.state = m.ana.state == AnalysisReport::State::Running ? UiAnalysisState::Running
                : m.ana.state == AnalysisReport::State::Done  ? UiAnalysisState::Done
                                                              : UiAnalysisState::Failed;
      x.title = m.ana_title;
      x.server = m.ana_server && srep::id_valid(m.ana_target);   // [3.7 P-ANLAR] a kept one opens by its path, as a device replay
      x.path = m.ana_target;
      x.fraction = float(m.ana.fraction);
      x.round = m.ana.round;
      x.rounds = m.ana_rounds;
      x.moments = m.ana_moments;
      x.stars = m.ana_stars;
    }
    if (m.video_card()) {
      UiReplayExport& x = rl.export_job;
      const VideoExportReport& v = m.vexp;
      x.state = v.state == VideoExportReport::State::Running ? UiExportState::Running
                : v.state == VideoExportReport::State::Done  ? UiExportState::Done
                                                             : UiExportState::Failed;
      x.title = m.vexp_title;
      const fs::path op = fs::u8path(v.path);
      x.file_name = op.filename().u8string();
      if (!is_mobile_os(os)) x.folder = op.parent_path().u8string();   // [3.7 P-GALERI] a phone says x.place
      const double total_s = double(m.vexp_total_ms) / 1000.0;
      x.fraction = v.state == VideoExportReport::State::Done ? 1.0f
                   : total_s > 0.5 ? float(std::min(1.0, v.video_s / total_s)) : 0.0f;
      x.speed_x = v.elapsed_s > 0.5 ? float(v.video_s / v.elapsed_s) : 0.0f;
      x.eta_s = (x.speed_x > 0.05f && total_s > v.video_s) ? uint32_t((total_s - v.video_s) / double(x.speed_x) + 0.5) : 0u;
      x.error = v.error;
      x.clip = m.vexp_clip;   // [3.7 P-KLIP]
      x.moments = m.vexp_moments;   // [3.7 P-VIDEO1]
      x.phone = m.vexp_phone;       // [3.7 P-TELEFON]
      x.spiker = v.state == VideoExportReport::State::Running && m.spk.box && !m.spk.box->settled();   // [3.7 Z-FILM]
      x.clip_share = (m.vexp_clip || m.vexp_phone) && v.state == VideoExportReport::State::Done && m.video_can_share() ? uint8_t(is_mobile_os(os) ? 2 : 1) : uint8_t(0);
      if (m.vexp_place != VideoPlace::None && v.state == VideoExportReport::State::Done) x.place = m.video_place_text(m.vexp_place).get(lang);   // [3.7 P-GALERI]
      else if (m.vhome.saving(v.path)) x.place = str::video_to_photos().get(lang);
      if (m.vexp_refused && v.state == VideoExportReport::State::Failed) x.refused = str::video_gallery_refused().get(lang);
      x.clip_resume = m.vexp_clip && v.state != VideoExportReport::State::Running && !m.clip_resume_path.empty();
    }
    for (const replay::ReplayInfo& r : m.rlist) {
      UiReplayEntry e;
      e.path = r.path;
      e.file_name = r.file_name;
      e.created_unix = r.created_unix;
      e.when = replay::when_text(r.created_unix, lang);
      e.room_name = r.room_name;
      e.room_kind = r.room_kind;
      for (const replay::ReplayPlayer& p : r.players) e.players.push_back(UiReplaySeat{p.slot, p.name});
      e.duration_ms = r.duration_ms;
      e.rounds = r.rounds;
      e.size_bytes = r.size_bytes;
      e.pinned = r.pinned;
      e.partial = r.partial;
      e.compat = static_cast<UiReplayCompat>(static_cast<int>(r.compat));
      m.share_fill(e, r);   // [3.7 P-YEREL]
      if (r.room_kind != "single" && r.compat == replay::ReplayCompat::Ok) e.analysed = m.analysed_cached(r.path, r.size_bytes);   // [3.7 P-ANALIZ]
      m.ozet_fill(e, r.path, r.size_bytes, false);   // [3.7 P-OZET]
      rl.entries.push_back(std::move(e));
    }
    for (const Impl::KeptReplay& r : m.klist) {   // [3.7 P-ANLAR] the server replays kept on this device, among the player's own by date
      UiReplayEntry e;
      e.path = r.path;
      e.file_name = fs::u8path(r.path).filename().u8string();
      e.created_unix = r.head.created_unix;
      e.when = replay::when_text(r.head.created_unix, lang);
      e.room_kind = "server";
      e.server = true;
      for (const srep::Player& p : r.head.players) e.players.push_back(UiReplaySeat{p.aid, p.name});
      e.duration_ms = uint32_t(std::min<uint64_t>(r.head.duration_ms, 0xFFFFFFFFu));
      e.rounds = uint16_t(std::min(r.rounds, 999));
      e.size_bytes = r.size;
      e.pinned = true;
      e.compat = !r.ok ? UiReplayCompat::Damaged : r.plays ? UiReplayCompat::Ok : UiReplayCompat::OtherVersion;
      if (r.plays) e.analysed = m.analysed_cached(r.path, r.size);
      if (r.plays) m.ozet_fill(e, r.path, r.size, true);   // [3.7 P-OZET]
      rl.entries.push_back(std::move(e));
    }
    if (!m.klist.empty())
      std::stable_sort(rl.entries.begin(), rl.entries.end(), [](const UiReplayEntry& a, const UiReplayEntry& b) { return a.created_unix > b.created_unix; });
  }
  if (m.play) {
    UiReplayPlayer& pl = in.replay.player;
    const replay::ReplayHeader& h = m.play->header();
    pl.room_name = h.room_kind == "single" ? Impl::replay_title_name(h, lang) : h.room_name;
    pl.when = replay::when_text(h.created_unix, lang);
    const session::ReplayControls ctl = m.play->controls();
    pl.paused = ctl.paused;
    pl.speed = ctl.speed;
    const session::ReplayProgress& pr = m.play->progress();
    pl.round = std::max(1, pr.round);
    pl.rounds = m.play->rounds();
    pl.t_ms = pr.t_ms;
    pl.total_ms = m.play->total_ms();
    pl.can_next_round = pr.can_next_round;
    pl.can_prev_round = pr.can_prev_round;   // [DURUM-TEKRAR]
    pl.seeking = pr.seeking;
    pl.ended = pr.ended;
    m.hlp.fill(pl);   // [3.6 G-ONE-CIKAN-2]
    m.marks_fill(pl);   // [3.7 P-VIDEO1]
    m.clip_choice(pl);                // [3.7 P-ANLAR]
    pl.can_clip = m.clip_offered();   // [3.7 P-KLIP]
    pl.can_analyse = m.analysis_offered() && m.hlp.on() && !m.hlp.complete();   // [3.7 P-CILA4]
  }

  // ---- [v3-voice] voice chat (the host adds the live part) ----
  fill_voice(s, m.cfg.voice_available, snap.has_value(), m.voice_muted, m.listening, in.voice, m.open_mic_override);
  // [3.6 MIK-TEST] the microphone test's request and, while none is asked, why one cannot start (the host fills the rest)
  in.voice.mic_test = m.mic_test;
  in.voice.mic_test_listen = m.mic_test_listen;
  in.voice.mic_test_state = !m.mic_test && m.cfg.voice_available
                                ? uint8_t(!s.voice_enabled ? 6 : (m.session_active ? 5 : (snap.has_value() ? 4 : 0)))
                                : uint8_t(0);

  // ---- problem card: an app problem, else the probe's Local Network hint on the network screens ----
  if (m.problem) {
    in.problem = m.problem;
    // [v3-r-app] a known v3 server reply behind "Ayrıntı" reads in the UI's language (the log and the event keep the wire text)
    // [SEC-4 SEC1-13] the cards whose detail is the server's own sentence show a known reply only, else the generic line
    const bool server_said = m.problem->code == ProblemCode::PartyRefused || m.problem->code == ProblemCode::RateLimited;
    in.problem->detail = (server_said ? server_text_shown(m.problem->detail) : server_reply_text(m.problem->detail)).get(lang);
  } else if (hint && (m.state == AppState::Lan || m.state == AppState::Advanced)) {
    in.problem = make_problem(ProblemCode::LocalNetwork, os, probe.hint_message);
  }
  in.rejoin.offer = m.rejoin_button();   // [3.5 DONUS-DUGME] ruling 269: the red "Oyuna dön" (no card)
  // ---- [v3-pub] Kurulum ----
  if (m.setup_on) {
    in.setup = m.setup.ui([&](const std::string& p) { return m.platform().display_path(p); });
    in.setup.can_pick = in.setup.can_pick && m.cfg.can_pick_files;
    in.setup.can_drop = in.setup.can_drop && !is_mobile_os(os);   // [AND-OS] a phone has no window to drop files on: the system picker only (AND-7)
    in.setup.first_run = m.setup_first_run;
  }
  m.durum_fill(in.durum);   // [3.6 DURUM-UYGULAMA]
  in.toasts = m.toasts;
  in.text_overrides = m.overrides;
  in.debug_cmds = m.debug_cmds;
  return in;
}

}  // namespace blt2::app
