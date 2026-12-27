// app20/tests/app_tests/test_v3_r_app.cpp -- [v3-r-app] the APP + UI lane of the 3.0 pre-freeze batch (docs/V3_R_APP.md):
//   1. PLAN 8.1 ruling 82: the desktop pad's push-to-talk default is the left trigger; a file's stored old default follows
//      it, a stored choice stays; the default DS and party pad maps leave the triggers to voice;
//   2. ruling 83: voice comes on by default as push-to-talk (listening on, the microphone only on the key);
//   4. the v3 relay's ASCII Turkish chat lines and replies (V3_METIN_ONAYI rows 197-203) read with Turkish letters and in
//      English, unknown server text as it came;
//   5. V3-SWPARTY C1: the desktop input_config.json bytes are pinned (the Switch-only match_by_index changes none of them).
// The Switch knob's machine tests are in test_v22_party_app.cpp (next to the V22 party rig), the open-microphone screens
// in ui_host --voice-sweep.
#include <algorithm>

#include "app/app_api.h"
#include "app/json.h"
#include "app/voice_app.h"
#include "golden_input_config.h"
#include "test_main.h"
#include "test_util.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define DEFPORT "26700"
#else
#define DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class RPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os_ = Os::MacOs;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class RLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  void seat(const std::vector<std::string>& chat) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" DEFPORT;
    s.room_id = "ODA-7";
    s.slot = 1;
    s.token = "tok";
    s.voice_key = std::string(32, 'a');   // SEC-3: the seat's voice key from the lobby (B2V/2 never uses the token)
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    for (int i = 0; i < 2; ++i) {
      LobbyPlayer p;
      p.slot = i;
      p.name = i == 0 ? "Mert" : "Ayse";
      p.is_host = i == 0;
      s.room.players.push_back(p);
    }
    s.room.chat = chat;
    snap = s;
  }
  void push(LobbyEvent::Kind k, const std::string& job, ProblemCode p, const std::string& detail) {
    LobbyEvent e;
    e.kind = k;
    e.job = job;
    e.problem = p;
    e.server_addr = "127.0.0.1:" DEFPORT;
    e.detail = detail;
    pending.push_back(e);
  }
};

struct RRig {
  test::Scratch dir;
  RPlatform plat;
  RLobby lobby;
  std::unique_ptr<AppMachine> m;
  explicit RRig(const std::string& name, Os os = Os::MacOs, bool keep_dir = false) : dir(name) {
    (void)keep_dir;
    start(os);
  }
  // a fresh machine over the same data folder (the next app start)
  void start(Os os = Os::MacOs) {
    m.reset();
    plat.os_ = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.voice_available = true;
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  fs::path settings_file() const { return dir.dir / "data" / "launcher_settings.json"; }
  void tick() { m->tick(plat.t += 0.1); }
};

Settings read(const std::string& text) {
  Settings s;
  std::string err;
  CHECK(settings_from_json(text, s, &err));
  return s;
}

const char* const kKeyboard = "UP=Up,DOWN=Down,LEFT=Left,RIGHT=Right,A=Z,B=X,X=S,Y=A,L=Q,R=W,START=Return,SELECT=Backspace";

PartyMember pad_member(int id, const char* name, const char* path, const char* guid, int index = -1) {
  PartyMember m;
  m.pad_id = id;
  m.pad_name = name;
  m.pad_path = path;
  m.pad_guid = guid;
  m.pad_index = index;
  return m;
}

}  // namespace

// ───────────────────────────────── 1. ruling 82: push-to-talk on the left trigger ─────────────────────────────────

TEST(v3_r_app_ptt_default_is_the_left_trigger) {
  const Settings s;
  CHECK_EQ(s.voice_ptt_pad, std::string("lefttrigger"));
  CHECK_EQ(std::string(kVoicePttPadDefault), std::string("lefttrigger"));
  CHECK_EQ(s.voice_ptt_key, std::string("V"));          // the keyboard default stays V
  CHECK_EQ(s.voice_toggle_key, std::string("M"));
  CHECK_EQ(voice_pad_label(s.voice_ptt_pad), std::string("LT / ZL"));   // V3_METIN_ONAYI row 132
  UiVoice v;
  fill_voice(s, true, true, 0, UiListening{}, v);
  CHECK_EQ(v.ptt_pad, std::string("lefttrigger"));
  CHECK_EQ(v.ptt_key_label + " / " + v.ptt_pad_label, std::string("V / LT / ZL"));   // rows 83 and 103 ({key} / {pad})
  CHECK(!v.ptt_pad_used_by_game && !v.ptt_key_used_by_game);   // no "the game uses this one too" warning by default
  CHECK(voice_pad_name_ok("lefttrigger") && voice_pad_name_ok("righttrigger"));   // both triggers stay bindable
}

TEST(v3_r_app_ptt_old_default_follows_and_choices_stay) {
  // a v3 build before ruling 82 wrote the key always, its default "righttrigger" included, and no default marker: that
  // stored old default is the default, not a choice, so it reads as the left trigger now
  CHECK_EQ(read("{\"voice_ptt_pad\": \"righttrigger\"}").voice_ptt_pad, std::string("lefttrigger"));
  CHECK_EQ(read("{\"voice_enabled\": true, \"voice_ptt_key\": \"V\", \"voice_ptt_pad\": \"righttrigger\"}").voice_ptt_pad,
           std::string("lefttrigger"));
  // any other stored button was the player's choice then (the old default was the right trigger): kept
  for (const char* b : {"a", "leftshoulder", "rightshoulder", "x", "lefttrigger", "back"})
    CHECK_EQ(read(std::string("{\"voice_ptt_pad\": \"") + b + "\"}").voice_ptt_pad, std::string(b));
  // a file written after the ruling says its default: the right trigger stored there is a choice and stays
  CHECK_EQ(read("{\"voice_ptt_pad\": \"righttrigger\", \"voice_ptt_pad_default\": \"lefttrigger\"}").voice_ptt_pad,
           std::string("righttrigger"));
  CHECK_EQ(read("{\"voice_ptt_pad\": \"lefttrigger\", \"voice_ptt_pad_default\": \"lefttrigger\"}").voice_ptt_pad,
           std::string("lefttrigger"));
  // a future default change moves a stored default the same way (the stored marker names it)
  CHECK_EQ(read("{\"voice_ptt_pad\": \"x\", \"voice_ptt_pad_default\": \"x\"}").voice_ptt_pad, std::string("lefttrigger"));
  // no key, a bad key: the default (lenient as before, the file is never thrown away)
  CHECK_EQ(read("{\"player_name\": \"Ali\"}").voice_ptt_pad, std::string("lefttrigger"));
  CHECK_EQ(read("{\"voice_ptt_pad\": 5, \"voice_ptt_pad_default\": 7}").voice_ptt_pad, std::string("lefttrigger"));
  CHECK_EQ(read("{\"voice_ptt_pad\": \"\"}").voice_ptt_pad, std::string("lefttrigger"));
}

TEST(v3_r_app_ptt_settings_round_trip_keeps_choices) {
  const std::string plain = settings_to_json(Settings{});
  CHECK(plain.find("\"voice_ptt_pad\": \"lefttrigger\"") != std::string::npos);
  CHECK(plain.find("\"voice_ptt_pad_default\": \"lefttrigger\"") != std::string::npos);
  CHECK(plain.find("righttrigger") == std::string::npos);
  CHECK(plain.find("rom_path") == std::string::npos);   // the v3-pub "only when set" keys stay absent
  for (const char* b : {"lefttrigger", "righttrigger", "a", "leftshoulder"}) {
    Settings s;
    s.voice_ptt_pad = b;
    const std::string text = settings_to_json(s);
    const Settings back = read(text);
    CHECK_EQ(back.voice_ptt_pad, std::string(b));   // an explicit right trigger survives every later start
    CHECK_EQ(settings_to_json(back), text);         // stable
  }
  // an old file rewritten once: the old default became the new one, and the marker is there from then on
  const Settings migrated = read("{\"voice_ptt_pad\": \"righttrigger\", \"voice_ptt_key\": \"B\"}");
  const std::string text = settings_to_json(migrated);
  CHECK(text.find("\"voice_ptt_pad\": \"lefttrigger\"") != std::string::npos);
  CHECK(text.find("\"voice_ptt_key\": \"B\"") != std::string::npos);
  CHECK_EQ(read(text).voice_ptt_pad, std::string("lefttrigger"));
}

TEST(v3_r_app_ptt_machine_migrates_and_keeps_a_rebound_trigger) {
  RRig r("r-app-ptt-machine");
  // the default on a first start
  CHECK_EQ(r.m->snapshot().voice.ptt_pad_label, std::string("LT / ZL"));
  // a settings file from a v3 TEST build before ruling 82 (its default stored explicitly) in the data folder
  test::write_file(r.settings_file(), "{\"player_name\": \"Ayse\", \"voice_ptt_pad\": \"righttrigger\", \"voice_ptt_key\": \"V\"}");
  r.start();
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.voice.ptt_pad, std::string("lefttrigger"));
  CHECK_EQ(in.voice.ptt_pad_label, std::string("LT / ZL"));
  // the player rebinds the controller push-to-talk to the right trigger (the board's "Kontrolcü" row, then the trigger)
  r.m->apply(make_action(UiActionKind::VoiceBeginBind, {}, 1));
  CHECK(r.m->snapshot().voice.binding_pad);
  RawInput ri;
  ri.kind = RawInput::Kind::PadButtonDown;
  ri.button_name = "righttrigger";
  ri.pad.id = 4;
  ri.pad.index = 0;
  r.m->on_raw_input(ri);
  in = r.m->snapshot();
  CHECK(!in.voice.binding_pad);
  CHECK_EQ(in.voice.ptt_pad_label, std::string("RT / ZR"));
  const std::string saved = test::read_file(r.settings_file());
  CHECK(saved.find("\"voice_ptt_pad\": \"righttrigger\"") != std::string::npos);
  CHECK(saved.find("\"voice_ptt_pad_default\": \"lefttrigger\"") != std::string::npos);
  // the next start keeps the choice (an explicit stored choice is kept; only the default changed)
  r.start();
  CHECK_EQ(r.m->snapshot().voice.ptt_pad, std::string("righttrigger"));
  CHECK_EQ(r.m->snapshot().voice.ptt_pad_label, std::string("RT / ZR"));
  // and back to the left trigger: stays the left trigger
  r.m->apply(make_action(UiActionKind::VoiceBeginBind, {}, 1));
  ri.button_name = "lefttrigger";
  r.m->on_raw_input(ri);
  r.start();
  CHECK_EQ(r.m->snapshot().voice.ptt_pad, std::string("lefttrigger"));
}

TEST(v3_r_app_default_pad_maps_leave_the_triggers_to_voice) {
  // ruling 82 needs the left trigger free: no default DS map (P1..P8, the Kontroller defaults and the party seats) binds
  // a trigger, so the game never sees the push-to-talk press
  const Settings s;
  CHECK_EQ(s.pads.pads.size(), static_cast<size_t>(8));
  for (const PadBindings& p : s.pads.pads) {
    for (const char* t : kPadTargets) {
      const std::string b = p.get(t);
      CHECK(b != "lefttrigger" && b != "righttrigger");
      CHECK(std::find(std::begin(kSdlButtons), std::end(kSdlButtons), b) != std::end(kSdlButtons));
    }
    CHECK(!voice_pad_used_by_game(p, "lefttrigger") && !voice_pad_used_by_game(p, "righttrigger"));
  }
  // the room party / Y1 party document of 8 default seats carries no trigger either (the session maps only what it reads)
  std::vector<PartyMember> members(8);
  const std::string doc = input_config_json(kKeyboard, s.pads, members, nullptr, {});
  CHECK(doc.find("trigger") == std::string::npos);
  const std::string sw = input_config_json(kKeyboard, s.pads, members, nullptr, {}, true);
  CHECK(sw.find("trigger") == std::string::npos);
  // the default keyboard map does not use V (the keyboard push-to-talk) nor M (the "Hep açık" key)
  CHECK(!voice_key_used_by_game(s.keybindings, "V") && !voice_key_used_by_game(s.keybindings, "M"));
  // a pad map someone bound to the left trigger (a hand-edited file) shows the board's warning
  PadBindings odd;
  odd.l = "lefttrigger";
  CHECK(voice_pad_used_by_game(odd, "lefttrigger"));
}

// ───────────────────────────────── 2. ruling 83: voice on by default, push-to-talk ─────────────────────────────────

TEST(v3_r_app_voice_comes_on_as_push_to_talk) {
  const Settings s;
  CHECK(s.voice_enabled);        // voice chat on: listening in every room
  CHECK(!s.voice_always_on);     // push-to-talk: the microphone only on the key
  CHECK_EQ(s.voice_volume, 100);
  UiVoice v;
  fill_voice(s, true, true, 0, UiListening{}, v);
  CHECK(v.available && v.enabled && v.in_room && !v.always_on && !v.always_on_override);
  for (const UiVoiceSeat& seat : v.seats) CHECK(!seat.muted);   // everyone is heard: nobody muted by default
  // a fresh machine in a room: the same, and the room's voice seat is this device's real seat (VoiceLink, no team)
  RRig r("r-app-voice-defaults");
  r.lobby.seat({});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.voice.enabled && in.voice.in_room && !in.voice.always_on);
  CHECK(!r.m->voice_always_on_now());
  const std::optional<VoiceLink> link = r.m->voice_link();
  CHECK(link.has_value());
  if (link) CHECK_EQ(link->slot, 1);
  if (link) CHECK(link->token == std::string(32, 'a'));   // SEC-3: the voice key, never the lobby token
}

// ───────────────────────────────── 4. the v3 relay's lines and replies ─────────────────────────────────

TEST(v3_r_app_relay_host_migration_lines_read_in_both_languages) {
  const std::vector<std::pair<std::string, int>> names = {{"Mert", 0}, {"Ayse", 1}};
  struct Case {
    const char* wire;
    const char* tr;
    const char* en;
  } cases[] = {
      {"[Sistem] Oda sahibi artik Ayse.", "Oda sahibi artık Ayse.", "The room owner is now Ayse."},   // row 197
      {"[Sistem] Mert koptu; mac suruyor.", "Mert koptu; oyun sürüyor.", "Mert dropped; the game goes on."},   // row 198
      {"[Sistem] Host koptu; mac suruyor.", "Oda sahibi koptu; oyun sürüyor.", "The room owner dropped; the game goes on."},
      {"[Sistem] Host koptu; mac bitti.", "Oda sahibi koptu; oyun bitti.", "The room owner dropped; the game is over."},   // row 199
      // [TEXT-OYUN-2 TO-R1] 3.5 VI-1: left on purpose
      {"[Sistem] Mert odadan ayrildi; mac suruyor.", "Mert odadan çıktı; oyun sürüyor.", "Mert left the room; the game goes on."},
      {"[Sistem] Host odadan ayrildi; mac suruyor.", "Oda sahibi odadan çıktı; oyun sürüyor.",
       "The room owner left the room; the game goes on."},
      {"[Sistem] Host odadan ayrildi; mac bitti.", "Oda sahibi odadan çıktı; oyun bitti.", "The room owner left the room; the game is over."},
      // the older lines keep their texts
      {"[Sistem] Ayse odaya katildi (Slot 1).", "Ayse odaya katıldı.", "Ayse joined the room."},
      {"[Sistem] Mac bitti, oda tekrar hazir.", "Oyun bitti, oda tekrar hazır.", "The game ended; the room is ready again."},
      // [3.7 X-GIRIS2] the start line, new and a 3.6 server's, and the lines that had no Turkish letters
      {"[Sistem] Oyun başladı.", "Oyun başladı.", "The game started."},
      {"[Sistem] HOST OYUNU BASLATTI! Tum oyuncularda Bomberman aciliyor...", "Oyun başladı.", "The game started."},
      {"[Sistem] Oyun baslatilamadi (kimse baglanmadi), oda tekrar hazir.", "Oyun başlatılamadı (kimse bağlanmadı), oda tekrar hazır.",
       "The game could not start: nobody could connect to it. The room is ready again."},
      {"[Sistem] Ali oyuna baglanamadi (host); oyun iptal edildi, oda tekrar hazir.",
       "Ali oyuna bağlanamadı (host); oyun iptal edildi, oda tekrar hazır.",
       "Ali (host) could not connect to the game; it was cancelled and the room is ready again."},
      {"[Sistem] Can oyuna bağlanamadı; oyun onsuz sürüyor.", "Can oyuna bağlanamadı; oyun onsuz sürüyor.",
       "Can could not connect to the game; it goes on without them."},
      {"[Sistem] Can oyuna baglanamadi; oyun onsuz suruyor.", "Can oyuna bağlanamadı; oyun onsuz sürüyor.",
       "Can could not connect to the game; it goes on without them."},
      {"[Sistem] Can zaman aşımı nedeniyle ayrıldı.", "Can zaman aşımı nedeniyle ayrıldı.", "Can timed out and left."},
      {"[Sistem] Can zaman asimi nedeniyle ayrildi.", "Can zaman aşımı nedeniyle ayrıldı.", "Can timed out and left."},
      // unknown server text, and look-alikes: as it came
      {"[Sistem] Sunucu yeni bir sey soyledi.", "Sunucu yeni bir sey soyledi.", "Sunucu yeni bir sey soyledi."},
      {"[Sistem] Oda sahibi artik .", "Oda sahibi artik .", "Oda sahibi artik ."},
      {"[Sistem] koptu; mac suruyor.", "koptu; mac suruyor.", "koptu; mac suruyor."},
      {"[Sistem]  odadan ayrildi; mac suruyor.", " odadan ayrildi; mac suruyor.", " odadan ayrildi; mac suruyor."},
  };
  for (const Case& k : cases) {
    const UiChatLine l = parse_chat_line(k.wire, names);
    CHECK(l.system);
    CHECK_EQ(l.text.get(Lang::Tr), std::string(k.tr));
    CHECK_EQ(l.text.get(Lang::En), std::string(k.en));
  }
  // a player's own words that look like the line stay the player's (only "[Sistem] " lines are the server's)
  const UiChatLine own = parse_chat_line("Mert: Host koptu; mac bitti.", names);
  CHECK(!own.system && own.text.get(Lang::Tr) == "Host koptu; mac bitti.");
}

TEST(v3_r_app_server_replies_read_in_both_languages) {
  struct Case {
    const char* wire;
    const char* tr;
    const char* en;
  } cases[] = {
      {"Oda tasindi: sunucu bir sure durdu.", "Oda taşındı: sunucu bir süre durdu.", "The room moved: the server stopped for a while."},   // 200
      {"Cok sik oda kuruluyor; biraz bekleyip tekrar dene.", "Çok sık oda kuruluyor; biraz bekleyip tekrar dene.",
       "Rooms are being created too often; wait a little and try again."},   // 201
      {"Cok sik katilma istegi; biraz bekleyip tekrar dene.", "Çok sık katılma isteği; biraz bekleyip tekrar dene.",
       "Too many join requests; wait a little and try again."},   // 202
      {"Cok hizli yaziyorsun; biraz bekle.", "Çok hızlı yazıyorsun; biraz bekle.", "You are typing too fast; wait a moment."},   // 203
      // the app's own technical prefix stays, the reply after it is translated
      {"Oda kapandi / room closed: Oda tasindi: sunucu bir sure durdu.", "Oda kapandi / room closed: Oda taşındı: sunucu bir süre durdu.",
       "Oda kapandi / room closed: The room moved: the server stopped for a while."},
      // anything else: as it came (2.x replies, other servers, a reply inside a longer sentence)
      {"Bu oda dolu (8/8)!", "Bu oda dolu (8/8)!", "Bu oda dolu (8/8)!"},
      {"Oda tasindi: sunucu bir sure durdu. Ek", "Oda tasindi: sunucu bir sure durdu. Ek", "Oda tasindi: sunucu bir sure durdu. Ek"},
      {"", "", ""},
  };
  for (const Case& k : cases) {
    const UiText t = server_reply_text(k.wire);
    CHECK_EQ(t.tr, std::string(k.tr));
    CHECK_EQ(t.en, std::string(k.en));
  }
  // the 2.2.1-era row-203 toast is the same sentence (str::chat_too_fast, row 71)
  CHECK_EQ(server_reply_text("Cok hizli yaziyorsun; biraz bekle.").tr, std::string("Çok hızlı yazıyorsun; biraz bekle."));
  // the party refusal card quotes a known reply in the reader's language, an unknown one verbatim
  const UiProblem p = make_problem(ProblemCode::PartyRefused, Os::MacOs, "Cok sik katilma istegi; biraz bekleyip tekrar dene.");
  CHECK(p.action.get(Lang::Tr).find("“Çok sık katılma isteği; biraz bekleyip tekrar dene.”") != std::string::npos);
  CHECK(p.action.get(Lang::En).find("“Too many join requests; wait a little and try again.”") != std::string::npos);
  CHECK_EQ(p.detail, std::string("Cok sik katilma istegi; biraz bekleyip tekrar dene."));   // the wire text stays the record
  const UiProblem q = make_problem(ProblemCode::PartyRefused, Os::MacOs, "Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor.");
  // [KARNE-2, B11-R5] approved text, both languages; the wire text stays the record
  CHECK(q.action.get(Lang::En).find("“This server does not support more than one player from the same device.”") != std::string::npos);
  CHECK(q.action.get(Lang::Tr).find("“Bu sunucu aynı cihazdan birden fazla oyuncuyu desteklemiyor.”") != std::string::npos);
  CHECK_EQ(q.detail, std::string("Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor."));
}

TEST(v3_r_app_server_reply_on_the_card_follows_the_language) {
  RRig r("r-app-reply-card");
  r.m->apply(nav_action(AppState::Internet));
  r.lobby.push(LobbyEvent::Kind::Failed, "host", ProblemCode::RateLimited, "Cok sik oda kuruluyor; biraz bekleyip tekrar dene.");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->code == ProblemCode::RateLimited);
  if (in.problem) CHECK_EQ(in.problem->detail, std::string("Çok sık oda kuruluyor; biraz bekleyip tekrar dene."));
  r.m->apply(make_action(UiActionKind::SetLanguage, {}, static_cast<int>(Lang::En)));
  in = r.m->snapshot();
  if (in.problem) CHECK_EQ(in.problem->detail, std::string("Rooms are being created too often; wait a little and try again."));
  // the automation event keeps the server's own words
  bool found = false;
  for (const auto& e : r.m->take_events())
    if (e.event == "problem" && e.detail_json.find("Cok sik oda kuruluyor") != std::string::npos) found = true;
  CHECK(found);
  // a room closed by ROOM_MOVED (the old rule): the technical line keeps its prefix, the reply is translated
  r.m->apply(make_action(UiActionKind::ProblemDismiss));
  r.m->apply(make_action(UiActionKind::SetLanguage, {}, static_cast<int>(Lang::Tr)));
  r.lobby.seat({});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  r.lobby.snap.reset();
  r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::RoomClosed,
               "Oda kapandi / room closed: Oda tasindi: sunucu bir sure durdu.");
  r.tick();
  in = r.m->snapshot();
  CHECK(in.problem && in.problem->code == ProblemCode::RoomClosed);
  if (in.problem) CHECK_EQ(in.problem->detail, std::string("Oda kapandi / room closed: Oda taşındı: sunucu bir süre durdu."));
  // an unknown reply: verbatim in both languages
  r.m->apply(make_action(UiActionKind::ProblemDismiss));
  r.lobby.push(LobbyEvent::Kind::Failed, "join", ProblemCode::Other, "Sunucu bakimda.");
  r.tick();
  in = r.m->snapshot();
  if (in.problem) CHECK_EQ(in.problem->detail, std::string("Sunucu bakimda."));
}

TEST(v3_r_app_room_chat_shows_the_relay_lines_translated) {
  RRig r("r-app-chat");
  r.lobby.seat({"[Sistem] Ayse odaya katildi (Slot 1).", "[Sistem] Mert koptu; mac suruyor.", "[Sistem] Oda sahibi artik Ayse.",
                "Ayse: selam"});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.room.chat.size(), static_cast<size_t>(4));
  if (in.room.chat.size() == 4) {
    CHECK(in.room.chat[1].system && in.room.chat[1].text.get(Lang::Tr) == "Mert koptu; oyun sürüyor.");
    CHECK(in.room.chat[1].text.get(Lang::En) == "Mert dropped; the game goes on.");
    CHECK(in.room.chat[2].system && in.room.chat[2].text.get(Lang::Tr) == "Oda sahibi artık Ayse.");
    CHECK(!in.room.chat[3].system && in.room.chat[3].text.get(Lang::Tr) == "selam");
  }
}

// ───────────────────────────────── 5. V3-SWPARTY C1: input_config.json ─────────────────────────────────

TEST(v3_r_app_desktop_input_config_bytes_unchanged) {
  // the inputs that wrote golden_input_config.h with the b359b12 input_config_json (see that file)
  {
    PadInfo first;
    first.id = 3;
    first.index = 0;
    first.name = "Xbox Wireless Controller";
    first.path = "/dev/hid/xbox-1";
    first.guid = "030000005e040000e002000000006800";
    PlayerPads pads;
    pads.pads[1].set("R", "x");
    pads.pads[2].movement = "lstick";
    // C1 fills pad_index from the Parti board; the desktop document must not show it
    const std::vector<PartyMember> members = {
        PartyMember{}, pad_member(7, "DualSense Wireless Controller", "/dev/hid/ds-2", "050000004c050000e60c000000010000", 1),
        pad_member(9, "8BitDo Pro 2", "/dev/hid/8bd-3", "05000000c82d00000660000000010000", 2)};
    const std::vector<std::string> names = {"Ayse", "Oyuncu 2", "Oyuncu 3"};
    CHECK_EQ(input_config_json(kKeyboard, pads, members, &first, names), std::string(test::kGoldenInputConfigDistinct));
    CHECK_EQ(input_config_json(kKeyboard, pads, members, &first, names, false), std::string(test::kGoldenInputConfigDistinct));
  }
  {
    PadInfo first;
    first.id = 1;
    first.index = 0;
    first.name = "Xbox Wireless Controller";
    first.path = "/dev/hid/a";
    first.guid = "030000005e040000e002000000006800";
    const std::vector<PartyMember> members = {
        PartyMember{}, pad_member(2, "Xbox Wireless Controller", "/dev/hid/b", "030000005e040000e002000000006800", 1), PartyMember{}};
    CHECK_EQ(input_config_json(kKeyboard, PlayerPads{}, members, &first, {"Ali", "Oyuncu 2", "Oyuncu 3"}),
             std::string(test::kGoldenInputConfigIdentical));
  }
}

TEST(v3_r_app_switch_input_config_matches_by_slot) {
  PadInfo first;
  first.id = 10;
  first.index = 0;
  first.name = "Switch Controller";
  first.guid = "0000000053776974636820436f6e7400";
  // P2 pressed on the light-3 controller (slot 2), P3 on slot 1, P4 was added without a pad press
  const std::vector<PartyMember> members = {PartyMember{}, pad_member(12, "Switch Controller", "", first.guid.c_str(), 2),
                                            pad_member(11, "Switch Controller", "", first.guid.c_str(), 1), PartyMember{}};
  PlayerPads pads;
  pads.pads[1].set("A", "y");
  const std::string doc = input_config_json(kKeyboard, pads, members, &first, {"Ayse", "Oyuncu 2", "Oyuncu 3", "Oyuncu 4"}, true);
  json::Value j;
  CHECK(json::parse(doc, j));
  const auto& pl = j["players"].items();
  CHECK_EQ(pl.size(), static_cast<size_t>(4));
  if (pl.size() == 4) {
    const int64_t want[4] = {0, 2, 1, -1};
    for (size_t i = 0; i < 4; ++i) {
      const json::Value& m = pl[i]["pad"]["match"];
      CHECK_EQ(m["index"].as_int(99), want[i]);
      CHECK(m["guid"].as_string().empty() && m["name"].as_string().empty() && m["path"].as_string().empty());
      CHECK(pl[i]["pad"]["buttons"].is_object() && pl[i]["pad"]["buttons"].size() == 8);   // the button map stays
      CHECK_EQ(pl[i]["pad"]["movement"].as_string(), std::string("both"));
    }
    CHECK_EQ(pl[1]["pad"]["buttons"]["A"].as_string(), std::string("y"));
    CHECK_EQ(pl[0]["keyboard"].as_string(), std::string(kKeyboard));
  }
  // no first pad seen: P1 has no match either (the session's defaults: the first free pad)
  const std::string none = input_config_json(kKeyboard, PlayerPads{}, std::vector<PartyMember>(1), nullptr, {}, true);
  json::Value k;
  CHECK(json::parse(none, k));
  CHECK_EQ(k["players"].items()[0]["pad"]["match"]["index"].as_int(99), static_cast<int64_t>(-1));
}
