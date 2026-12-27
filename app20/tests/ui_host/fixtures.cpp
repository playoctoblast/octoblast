// app20/tests/ui_host/fixtures.cpp -- hand-built UiFrameInput states (owner: track B). The awkward data is on purpose:
// 8 members, Turkish letters in every name (ş ğ ı İ ö ü ç Ş Ğ Ö Ü Ç), Slow/Gone members, a CPU, long names, chat with
// system lines. The JSON states in states/ start from these and change what a screenshot needs.
#include "fixtures.h"

namespace blt2::tools {

namespace {

UiRoomRow room(const char* id, const char* name, const char* host, int players, bool in_game, float rtt, bool compatible = true) {
  UiRoomRow r;
  r.room_id = id;
  r.server_addr = "192.168.1.20:26790";
  r.name = name;
  r.host_name = host;
  r.players = players;
  r.in_game = in_game;
  r.rtt_ms = rtt;
  r.compatible = compatible;
  return r;
}

UiMember member(int slot, const char* name, bool host, bool me, MemberConn conn, int rtt, bool ready = false) {
  UiMember m;
  m.present = true;
  m.slot = slot;
  m.name = name;
  m.is_host = host;
  m.is_me = me;
  m.conn = conn;
  m.rtt_ms = rtt;
  m.ready = ready;
  return m;
}

UiChatLine chat(int slot, const char* author, const char* text) {
  UiChatLine c;
  c.slot = slot;
  c.author = author;
  c.text = UiText::same(text);
  return c;
}

UiChatLine sys(const char* tr, const char* en) {
  UiChatLine c;
  c.system = true;
  c.text = UiText(tr, en);
  return c;
}

UiKeyRow key(const char* action, const char* k, const char* label) {
  UiKeyRow r;
  r.action = action;
  r.key = k;
  r.key_label = label;
  return r;
}

UiPadRow pad(const char* ds, const char* sdl, const char* tr, const char* en, const char* hint) {
  UiPadRow r;
  r.ds_button = ds;
  r.sdl_name = sdl;
  r.label = UiText(tr, en);
  r.hint = hint;
  return r;
}

}  // namespace

UiFrameInput base_fixture() {
  UiFrameInput in;
  in.platform.kind = PlatformKind::Mac;
  in.platform.is_macos = true;
  in.identity.build = "1234";   // [3.5 SURUM-YAZI] fixed, so the main screen's pictures do not change with every commit
  in.identity.short_id = "73ee1ba6";
  in.identity.long_id = "73ee1ba6c0de5a1d (oda: JIT, tek oyunculu: JIT)";
  in.identity.mac = "00:09:BF:12:34:56";
  in.identity.data_dir_display = "~/Library/Application Support/Bomberman Land Touch 2 TEST";
  in.identity.data_reason = "bundle_has_no_saves";
  in.identity.logs_dir_display = "~/Library/Logs/Bomberman Land Touch 2 TEST";
  in.bios.dir_display = "~/Library/Application Support/Bomberman Land Touch 2 TEST/bios";   // track D: Ready (Gelişmiş line)
  in.settings.player_name = "Ayşe";
  in.settings.player_name_in_game = "Ayse";
  in.settings.room_name = "Ayşe'nin odası";
  in.settings.room_name_is_auto = true;
  in.settings.fps_counter_on = true;
  // [v3-upscale] a desktop host that runs the display filters (Standart / xBRZ / CRT / HQx)
  in.display.offered = uint8_t((1u << unsigned(DisplayFilter::Standard)) | (1u << unsigned(DisplayFilter::Xbrz)) |
                               (1u << unsigned(DisplayFilter::Crt)) | (1u << unsigned(DisplayFilter::Hqx)));
  in.display.available = true;
  in.settings.server_address = "oyun.example.net:26790";
  in.settings.server_saved = true;
  in.settings.last_ip = "192.168.1.20";
  in.input.pads_connected = 2;
  in.party.count = 3;
  const char* pnames[3] = {"Ayşe", "Oyuncu 2", "Oyuncu 3"};
  for (int i = 0; i < 3; ++i) {
    in.party.slots[size_t(i)].joined = true;
    in.party.slots[size_t(i)].name = pnames[i];
    in.party.slots[size_t(i)].device = i == 0 ? DeviceKind::KeyboardAndPad : DeviceKind::Pad;
    in.party.slots[size_t(i)].pad_number = i + 1;
  }
  in.party.slots[1].device_name = "Xbox Wireless Controller";
  in.party.slots[2].device_name = "DualSense Wireless Controller";
  return in;
}

bool fixture_for(const std::string& name, UiFrameInput& out) {
  UiFrameInput in = base_fixture();
  bool known = false;
  for (AppState s : {AppState::Home, AppState::Party, AppState::Lan, AppState::Internet, AppState::Settings, AppState::Advanced,
                     AppState::Controls, AppState::Room, AppState::Booting, AppState::Match, AppState::MatchMenu, AppState::Setup}) {
    if (name == to_string(s)) {
      in.state = s;
      known = true;
    }
  }
  if (!known) return false;
  if (in.state == AppState::Setup) {   // [v3-pub] Kurulum, first run, nothing chosen yet (the state files fill the rows)
    in.setup.enabled = true;
    in.setup.first_run = true;
    in.setup.can_pick = true;
    in.setup.can_drop = true;
  }

  in.lan.searching = true;
  in.lan.rooms = {room("r1", "Ayşe'nin odası", "Ayşe", 3, false, 12), room("r2", "Cuma akşamı", "Zeynep", 8, false, 80),
                  room("r3", "Turnuva Öğleden Sonra", "Çağrı", 5, true, 190), room("r4", "Gökçe'nin odası", "Gökçe", 2, false, 34, false)};
  in.internet.has_address = true;
  in.internet.address = "oyun.example.net:26790";
  in.internet.reach = Reach::Reachable;
  in.internet.rtt_ms = 41;
  in.internet.rooms = {room("i1", "Şule'nin odası", "Şule", 4, false, -1), room("i2", "İlker ve arkadaşları", "İlker", 6, true, -1)};
  for (UiRoomRow& r : in.internet.rooms) {
    r.server_addr = "oyun.example.net:26790";
    r.mode = RoomMode::Internet;
  }
  in.advanced.my_address = "192.168.1.34";
  in.advanced.lan_server_running = true;
  in.advanced.internet_test.state = UiConnTest::State::Ok;
  in.advanced.internet_test.ms = 38;
  for (int i = 0; i < 40; ++i) {
    in.advanced.log_lines.push_back("[launcher] lan: probe " + std::to_string(i) + " -> 2 rooms (192.168.1.20:26790, 12 ms)");
  }

  in.room.present = true;
  in.room.room_id = "r1";
  in.room.name = "Ayşe'nin odası";
  in.room.mode = RoomMode::Lan;
  in.room.i_am_host = true;
  in.room.my_slot = 0;
  in.room.host_name = "Ayşe";
  in.room.members[0] = member(0, "Ayşe", true, true, MemberConn::Connected, 4);
  in.room.members[1] = member(1, "Mert", false, false, MemberConn::Connected, 22, true);
  in.room.members[2] = member(2, "Şule", false, false, MemberConn::Slow, 140);
  in.room.members[3] = member(3, "Gökçe", false, false, MemberConn::Connected, 61, true);
  in.room.members[4] = member(4, "İlker", false, false, MemberConn::Connected, 18);
  in.room.members[5] = member(5, "Çağrı", false, false, MemberConn::Gone, -1);
  in.room.start_enabled = true;
  in.room.input_delay_L = 3;
  in.room.chat = {sys("Ayşe odayı kurdu. Arkadaşların odanı listede görecek.", "Ayşe created the room. Your friends will see it in the list."),
                  chat(1, "Mert", "hazır mısınız?"),
                  chat(2, "Şule", "evet, başlayalım! bu sefer ben kazanacağım, söz"),
                  sys("Gökçe odaya katıldı.", "Gökçe joined the room."),
                  chat(4, "İlker", "ğüşıöç ĞÜŞİÖÇ: harfler tamam mı?"),
                  chat(0, "Ayşe", "Tab ile menü açılıyor")};
  in.room.chat_serial = 6;

  in.controls.player = 1;
  in.controls.keyboard_rows = {key("UP", "Up", "Yukarı ok"),   key("DOWN", "Down", "Aşağı ok"), key("LEFT", "Left", "Sol ok"),
                               key("RIGHT", "Right", "Sağ ok"), key("A", "X", "X"),             key("B", "Z", "Z"),
                               key("X", "S", "S"),             key("Y", "A", "A"),             key("L", "Q", "Q"),
                               key("R", "W", "W"),             key("START", "Return", "Enter"), key("SELECT", "Right Shift", "Sağ Shift")};
  in.controls.pad_rows = {pad("A", "b", "Sağ tuş", "Right button", "Xbox B / PS \xE2\x97\x8B"),
                          pad("B", "a", "Alt tuş", "Bottom button", "Xbox A / PS \xE2\x9C\x95"),
                          pad("X", "y", "Üst tuş", "Top button", "Xbox Y / PS \xE2\x96\xB3"),
                          pad("Y", "x", "Sol tuş", "Left button", "Xbox X / PS \xE2\x96\xA1"),
                          pad("L", "leftshoulder", "Sol omuz", "Left shoulder", "LB / L1"),
                          pad("R", "rightshoulder", "Sağ omuz", "Right shoulder", "RB / R1"),
                          pad("START", "start", "Başlat", "Start", "Menu / Options"),
                          pad("SELECT", "back", "Seç", "Select", "View / Share")};
  in.controls.sonan_key = key("SONAN_HIDE_KEY", "H", "H");   // [3.6 D-SAHIP-CEVAP DAR-2] the Son An hide / show key (the default)
  in.controls.sonan_pad = pad("SONAN_HIDE_PAD", "rightstick", "Sağ çubuğa bas", "Right stick click", "R3");
  UiPadInfo p1;
  p1.id = 0, p1.name = "Xbox Wireless Controller", p1.player = 1;
  UiPadInfo p2;
  p2.id = 1, p2.name = "DualSense Wireless Controller", p2.player = 2;
  in.controls.pads = {p1, p2};
  in.controls.player_pad_name = "Xbox Wireless Controller";

  in.boot.phase = UiText("Açılıyor…", "Starting…");

  if (is_session_state(in.state)) {
    in.room.phase = RoomPhase::InMatch;
    in.match.kind = MatchKind::Room;
    in.match.roster = in.room.members;
    in.match.seats = seat_map_of(in.match.roster);   // [v3.1 B13] seat = slot (no server aids in the fixtures)
    in.match.ds_rect = default_ds_rect(in.window.fb_w, in.window.fb_h);
    in.match.fps = 59.8f;
    in.match.emu_ms = 3.1f;
    in.match.input_delay_L = 3;
    in.match.own_rtt_ms = 4;
    in.match.ram.valid = true;
    in.match.ram.n_players = 8;
    in.match.ram.own_slot = 0;
    // field cells (x, y) in the stacked 256x384 picture, (+8, +24) included: cell centre = 8 + 16 * col, 24 + 16 * row
    const int cells[8][2] = {{1, 0}, {13, 0}, {1, 20}, {13, 20}, {7, 4}, {4, 10}, {10, 14}, {7, 17}};
    for (int s = 0; s < 8; ++s) {
      UiRamSlot& r = in.match.ram.slot[size_t(s)];
      r.valid = true;
      r.x = int16_t(8 + 8 + 16 * cells[s][0]);
      r.y = int16_t(24 + 8 + 16 * cells[s][1]);
      r.hud_row = int8_t(s / 4);
      r.hud_col = int8_t(s % 4);
      r.kind = s < 6 ? RamKind::Human : RamKind::Cpu;
    }
    in.match.ram.slot[4].dying = true;
    in.match.ram.slot[4].alive = false;
  }
  if (in.state == AppState::Match || in.state == AppState::MatchMenu) {
    UiToast t;
    t.id = 1;
    t.text = UiText("Çağrı koptu, karakteri yerinde duruyor.", "Çağrı dropped, the character stays in place.");
    t.kind = ToastKind::Drop;
    t.age_s = 1.0f;
    in.toasts.push_back(t);
  }
  if (in.state == AppState::Booting) {
    in.room.phase = RoomPhase::InMatch;
    for (UiMember& m : in.room.members) m.conn = m.present ? MemberConn::Lobby : m.conn;
  }
  out = in;
  return true;
}

}  // namespace blt2::tools
