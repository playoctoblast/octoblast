// app20/tests/app_tests/test_setup.cpp -- [v3-pub] the first-run Kurulum (app/setup.cpp, AppMachine's v3 policy).
// Every file here is SYNTHETIC: a made-up DS header with a correct header CRC, repeated ASCII text of the BIOS sizes.
// No ROM, BIOS or firmware bytes; the allow-list is replaced by the SHA-1 of the synthetic ROM.
// [E-FREEBIOS] ruling 283: the Kurulum asks for the game file only; a BIOS or firmware file is turned away (BiosFile).
#include <algorithm>
#include <cstring>

#include "app/app_api.h"
#include "app/json.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

uint16_t crc16(const std::string& d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; ++i) {
    crc ^= uint8_t(d[i]);
    for (int b = 0; b < 8; ++b) crc = (crc & 1) ? uint16_t((crc >> 1) ^ 0xA001) : uint16_t(crc >> 1);
  }
  return crc;
}

// A synthetic "DS ROM": a 0x200-byte header with the game code, the card size (byte 0x14: 128 KiB << shift), the used
// size (u32 at 0x80) and a valid header CRC; filler text up to the used size, then the card's 0xFF up to the card size
// (a whole "image"; substr() of it makes a trimmed copy). The card is 1 MiB: 128/256/512 KiB would also be firmware sizes.
constexpr size_t kSynUsed = 200 * 1024;
std::string synthetic_rom(const std::string& code, size_t used = kSynUsed, uint8_t card_shift = 3, const std::string& tag = "rom") {
  std::string d = test::synthetic_bytes(tag, std::max<size_t>(used, 0x200));
  std::memcpy(&d[0], "SYNTHETICGAM", 12);
  std::memcpy(&d[0x0C], code.data(), 4);
  d[0x14] = char(card_shift);
  for (int i = 0; i < 4; ++i) d[0x80 + i] = char((used >> (8 * i)) & 0xFF);
  const uint16_t c = crc16(d, 0x15E);
  d[0x15E] = char(c & 0xFF);
  d[0x15F] = char(c >> 8);
  d.resize(std::max(d.size(), size_t(0x20000) << card_shift), char(0xFF));
  return d;
}
std::string used_sha1(const std::string& rom) {
  size_t used = 0;
  for (int i = 0; i < 4; ++i) used |= size_t(uint8_t(rom[0x80 + i])) << (8 * i);
  return sha1_hex(rom.data(), used);
}

constexpr size_t kSynBios7Size = 16 * 1024, kSynBios9Size = 4 * 1024;   // the DS BIOS sizes

struct Files {
  fs::path rom, bios7, bios9;
  SetupAllowList allow;
};

Files write_set(const fs::path& dir) {
  fs::create_directories(dir);
  Files f;
  f.rom = dir / "my game (copy).nds";
  f.bios7 = dir / "biosnds7.rom";   // [E-FREEBIOS] BIOS-sized files a 3.5 player may still have: never needed now
  f.bios9 = dir / "biosnds9.rom";
  const std::string rom = synthetic_rom(kRomGameCode);
  test::write_file(f.rom, rom);
  test::write_file(f.bios7, test::synthetic_bytes("bios7", kSynBios7Size));
  test::write_file(f.bios9, test::synthetic_bytes("bios9", kSynBios9Size));
  f.allow.rom_used = {used_sha1(rom)};
  return f;
}

std::string S(const fs::path& p) { return p.u8string(); }

class Plat final : public PlatformServices {
 public:
  Os os_ = Os::MacOs;
  double t = 10.0;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "127.0.0.1"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

// [v3 app polish, V3P-5] a lobby with one seat (the room the rig sits in) and the calls the machine made
class MiniLobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string&, const std::string&, const std::string&) override { calls.push_back("create"); }
  void join_room(const std::string&, const std::string&, const std::string&) override { calls.push_back("join"); }
  void leave(bool) override {
    calls.push_back("leave");
    snap.reset();
  }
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
  void seat(int my_slot) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:26790";
    s.room_id = "ODA-001";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-001";
    s.room.room_name = "Oda";
    for (int i = 0; i <= my_slot; ++i) {
      LobbyPlayer p;
      p.slot = i;
      p.name = i == 0 ? "Ali" : "Veli";
      p.is_host = i == 0;
      s.room.players.push_back(p);
    }
    snap = s;
  }
};

struct V3Rig {
  test::Scratch dir;
  Plat plat;
  Files files;
  LobbyService* lobby = nullptr;   // [v3 app polish] optional (make() again after setting it)
  std::unique_ptr<AppMachine> m;
  explicit V3Rig(const std::string& name, bool v3 = true, Os os = Os::MacOs) : dir(name) {
    files = write_set(dir.dir / "mine");
    make(v3, os);
  }
  void make(bool v3, Os os = Os::MacOs) {
    m.reset();
    plat.os_ = os;
    AppConfig cfg;
    cfg.os = os;
    cfg.rom_path = "/rom/packaged.nds";
    cfg.v3_setup = v3;
    cfg.can_pick_files = true;
    cfg.setup_allow = files.allow;
    cfg.env = test::env_of({{"BLT2_CONFIG_DIR", S(dir.dir / "data")}});
    cfg.identity_probe = [](std::string* s, std::string* l, bool*) {   // [E-FREEBIOS] the one class: FreeBIOS
      *s = "freebio5";
      *l = "freebios class";
      return true;
    };
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = lobby;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
};

}  // namespace

TEST(setup_classifies_files_by_content) {
  test::Scratch d("setup-classify");
  const Files f = write_set(d.dir / "set");
  // the right game file, whatever its name
  SetupFileCheck c = setup_check_file(S(f.rom), f.allow);
  CHECK(c.verdict == SetupVerdict::Ok && c.slot == 0);
  CHECK_EQ(c.game_code, std::string("YB2P"));
  CHECK_EQ(c.sha1, f.allow.rom_used[0]);
  CHECK(!c.trimmed && c.hashed);
  // [E-FREEBIOS] BIOS files are no row any more: turned away, not the game
  c = setup_check_file(S(f.bios7), f.allow);
  CHECK(c.verdict == SetupVerdict::BiosFile && c.slot == -1);
  c = setup_check_file(S(f.bios9), f.allow);
  CHECK(c.verdict == SetupVerdict::BiosFile && c.slot == -1);
  // the real allow-list refuses the synthetic ROM
  const SetupAllowList real;
  CHECK_EQ(real.rom_used[0], std::string(kRomUsedSha1));
  CHECK(setup_check_file(S(f.rom), real).verdict == SetupVerdict::RomChanged);
  CHECK(setup_check_file(S(f.bios7), real).verdict == SetupVerdict::BiosFile);
  // ROM variants
  auto put = [&](const std::string& name, const std::string& bytes) {
    test::write_file(d.dir / name, bytes);
    return setup_check_file(S(d.dir / name), f.allow);
  };
  std::string changed = synthetic_rom(kRomGameCode);
  changed[0x1000] ^= 1;   // a patched / damaged image: same header
  c = put("changed.nds", changed);
  CHECK(c.verdict == SetupVerdict::RomChanged && c.slot == 0);
  c = put("cut.nds", synthetic_rom(kRomGameCode).substr(0, kSynUsed - 1024));   // cut inside the game data
  CHECK(c.verdict == SetupVerdict::RomChanged);
  c = put("usa.nds", synthetic_rom("YB2E"));
  CHECK(c.verdict == SetupVerdict::OtherRegion && c.slot == 0 && c.game_code == "YB2E");
  c = put("other.nds", synthetic_rom("AMCE"));
  CHECK(c.verdict == SetupVerdict::OtherGame && c.slot == -1 && c.game_code == "AMCE");
  std::string bad_crc = synthetic_rom(kRomGameCode);
  bad_crc[0x15E] ^= 0x5A;
  CHECK(put("badcrc.nds", bad_crc).verdict == SetupVerdict::NotNds);
  CHECK(put("text.txt", "hello\n").verdict == SetupVerdict::NotNds);
  // archives by magic, never extracted
  CHECK(put("game.zip", std::string("PK\x03\x04", 4) + test::synthetic_bytes("zip", 5000)).verdict == SetupVerdict::Archive);
  CHECK(put("game.7z", std::string("7z\xBC\xAF\x27\x1C", 6) + test::synthetic_bytes("7z", 5000)).verdict == SetupVerdict::Archive);
  CHECK(put("game.rar", std::string("Rar!\x1A\x07", 6) + test::synthetic_bytes("rar", 5000)).verdict == SetupVerdict::Archive);
  // BIOS-family sizes: one verdict, "not needed"
  CHECK(put("bios7i.bin", test::synthetic_bytes("dsi", 64 * 1024)).verdict == SetupVerdict::BiosFile);
  for (int kib : {128, 256, 512}) CHECK(put("firmware.bin", test::synthetic_bytes("fw", size_t(kib) * 1024)).verdict == SetupVerdict::BiosFile);
  CHECK(put("other7.bin", test::synthetic_bytes("other7", kSynBios7Size)).verdict == SetupVerdict::BiosFile);
  CHECK(put("other9.bin", test::synthetic_bytes("other9", kSynBios9Size)).verdict == SetupVerdict::BiosFile);
  CHECK(put("short7.bin", test::synthetic_bytes("s7", kSynBios7Size - 1)).verdict == SetupVerdict::NotNds);
  CHECK(put("empty.bin", "").verdict == SetupVerdict::Empty);
  // missing, a folder, too big (sparse: never read)
  CHECK(setup_check_file(S(d.dir / "nope.nds"), f.allow).verdict == SetupVerdict::Missing);
  CHECK(setup_check_file(S(d.dir), f.allow).verdict == SetupVerdict::Missing);
  CHECK(setup_check_file("", f.allow).verdict == SetupVerdict::Missing);
  {
    std::ofstream(d.dir / "huge.img", std::ios::binary).put('x');
    std::error_code ec;
    fs::resize_file(d.dir / "huge.img", kRomMaxSize + 1, ec);
    if (!ec) CHECK(setup_check_file(S(d.dir / "huge.img"), f.allow).verdict == SetupVerdict::TooBig);
    fs::remove(d.dir / "huge.img", ec);
  }
  // the header check itself
  const std::string h = synthetic_rom(kRomGameCode, 0x200);
  CHECK(nds_header_ok(reinterpret_cast<const uint8_t*>(h.data()), h.size()));
  CHECK(!nds_header_ok(reinterpret_cast<const uint8_t*>(h.data()), 0x15F));
  std::string lower_code = synthetic_rom("yb2p", 0x200);
  CHECK(!nds_header_ok(reinterpret_cast<const uint8_t*>(lower_code.data()), lower_code.size()));
}

// [round 2, ruling 61 (5)] a trimmed copy of the right image passes; a changed one, trimmed or not, never does
TEST(setup_trimmed_roms_pass_and_changed_ones_do_not) {
  test::Scratch d("setup-trim");
  const Files f = write_set(d.dir / "set");
  const std::string whole = synthetic_rom(kRomGameCode);
  CHECK_EQ(whole.size(), size_t(1024 * 1024));
  CHECK_EQ(nds_header_used_size(reinterpret_cast<const uint8_t*>(whole.data())), uint64_t(kSynUsed));
  CHECK_EQ(nds_header_card_size(reinterpret_cast<const uint8_t*>(whole.data())), uint64_t(1024 * 1024));
  auto put = [&](const std::string& name, const std::string& bytes) {
    test::write_file(d.dir / name, bytes);
    return setup_check_file(S(d.dir / name), f.allow);
  };
  SetupFileCheck c = put("whole.nds", whole);
  CHECK(c.verdict == SetupVerdict::Ok && c.slot == 0 && !c.trimmed);
  // trimmed to the used size, and trimmed with a piece of the 0xFF tail left (any length up to the card)
  c = put("trim.nds", whole.substr(0, kSynUsed));
  CHECK(c.verdict == SetupVerdict::Ok && c.slot == 0 && c.trimmed && c.sha1 == f.allow.rom_used[0]);
  CHECK(setup_verdict_text(c, 0).tr.find("kırpılmış kopya") != std::string::npos);
  c = put("trim_ff.nds", whole.substr(0, kSynUsed + 0x88));
  CHECK(c.verdict == SetupVerdict::Ok && c.trimmed);
  c = put("trim_almost.nds", whole.substr(0, whole.size() - 1));
  CHECK(c.verdict == SetupVerdict::Ok && c.trimmed);
  // changed: a used byte (whole or trimmed), a non-0xFF byte in the tail, a header that claims less, padding past the card
  std::string w2 = whole;
  w2[0x3000] ^= 1;
  CHECK(put("w_changed.nds", w2).verdict == SetupVerdict::RomChanged);
  CHECK(put("t_changed.nds", w2.substr(0, kSynUsed)).verdict == SetupVerdict::RomChanged);
  std::string tail = whole.substr(0, kSynUsed + 4096);
  tail[kSynUsed + 100] = 0x00;
  CHECK(put("t_tail.nds", tail).verdict == SetupVerdict::RomChanged);
  std::string w3 = whole;
  w3[w3.size() - 1] = 0x00;   // the whole image's last tail byte
  CHECK(put("w_tail.nds", w3).verdict == SetupVerdict::RomChanged);
  CHECK(put("too_short.nds", whole.substr(0, kSynUsed - 1)).verdict == SetupVerdict::RomChanged);
  CHECK(put("over.nds", whole + std::string(1, char(0xFF))).verdict == SetupVerdict::RomChanged);
  // a header edited to claim a smaller used part: the header is inside the used part, so its hash changes too
  std::string lie = synthetic_rom(kRomGameCode, kSynUsed - 4096);
  CHECK(put("lie.nds", lie).verdict == SetupVerdict::RomChanged);
  // a card size byte beyond 512 MiB, or a used size past the card: refused without reading
  std::string badcard = whole;
  badcard[0x14] = 13;
  const uint16_t cc = crc16(badcard, 0x15E);
  badcard[0x15E] = char(cc & 0xFF);
  badcard[0x15F] = char(cc >> 8);
  c = put("badcard.nds", badcard);
  CHECK(c.verdict == SetupVerdict::RomChanged && !c.hashed);
}

TEST(setup_rom_stamp_shortcut) {
  test::Scratch d("setup-stamp");
  const Files f = write_set(d.dir / "set");
  const SetupFileCheck first = setup_check_file(S(f.rom), f.allow);
  CHECK(first.verdict == SetupVerdict::Ok && !first.stamp.empty());
  CHECK_EQ(setup_file_stamp(S(f.rom)), first.stamp);
  CHECK(setup_file_stamp(S(d.dir / "nope")).empty());
  // the same size and time: trusted without hashing (the start-up check); a new time hashes again
  std::error_code ec;
  const auto t = fs::last_write_time(f.rom, ec);
  std::string changed = synthetic_rom(kRomGameCode);
  changed[0x2000] ^= 1;
  test::write_file(f.rom, changed);
  fs::last_write_time(f.rom, t, ec);
  CHECK(setup_check_file(S(f.rom), f.allow, first.stamp).verdict == SetupVerdict::Ok);
  CHECK(setup_check_file(S(f.rom), f.allow).verdict == SetupVerdict::RomChanged);
  fs::last_write_time(f.rom, t + std::chrono::seconds(5), ec);
  CHECK(setup_check_file(S(f.rom), f.allow, first.stamp).verdict == SetupVerdict::RomChanged);
}

TEST(setup_texts_are_bilingual_and_never_point_to_downloads) {
  for (int v = 0; v <= int(SetupVerdict::BiosFile); ++v) {
    SetupFileCheck c;
    c.verdict = SetupVerdict(v);
    c.slot = 1;
    c.size = 256 * 1024;
    c.game_code = "YB2E";
    const UiText t = setup_verdict_text(c, 0);
    CHECK(!t.tr.empty() && !t.en.empty());
    for (const std::string& s : {t.tr, t.en}) {
      CHECK(s.find("http") == std::string::npos && s.find("www") == std::string::npos && s.find(".com") == std::string::npos);
      CHECK(s.find("Nintendo") == std::string::npos && s.find("Konami") == std::string::npos);
    }
    CHECK(std::string(setup_verdict_code(SetupVerdict(v))) != "?");
  }
  SetupFileCheck fw;   // [E-FREEBIOS] a BIOS or firmware file: "not needed", and the size
  fw.verdict = SetupVerdict::BiosFile;
  fw.size = 256 * 1024;
  CHECK(setup_verdict_text(fw, 0).tr.find("gerekmez") != std::string::npos);
  CHECK(setup_verdict_text(fw, 0).en.find("not needed") != std::string::npos);
  CHECK(setup_verdict_text(fw, 0).tr.find("256 KB") != std::string::npos);
}

TEST(setup_model_sorts_offers_into_rows) {
  test::Scratch d("setup-model");
  const Files f = write_set(d.dir / "set");
  SetupModel m;
  m.configure(false, f.allow);
  m.load(Settings{});
  m.refresh(false);
  CHECK(!m.ready());
  UiSetup u = m.ui(nullptr);
  CHECK(u.enabled && !u.fixed_paths && u.can_pick && !u.ready);
  for (const UiSetupFile& x : u.files) CHECK(x.state == SetupFileState::Missing && x.path_display.empty() && x.problem.empty());
  CHECK_EQ(u.files.size(), size_t(1));   // [E-FREEBIOS] one row: the game file
  // a BIOS file picked for the row: shown on the row as "not needed"
  CHECK_EQ(m.offer(S(f.bios9), 0), -1);
  u = m.ui(nullptr);
  CHECK(u.files[0].state == SetupFileState::Wrong && u.files[0].problem.tr.find("gerekmez") != std::string::npos);
  CHECK(u.note.empty());
  // a firmware drop: the same
  test::write_file(d.dir / "fw.bin", test::synthetic_bytes("fw", 256 * 1024));
  CHECK_EQ(m.offer(S(d.dir / "fw.bin"), -1), -1);
  u = m.ui(nullptr);
  CHECK(!m.ready());
  // drops sort by content
  CHECK_EQ(m.offer(S(f.rom), -1), 0);
  CHECK(m.ready());
  // a junk drop now: the row stays right, the note says why
  test::write_file(d.dir / "photo.jpg", test::synthetic_bytes("jpg", 9000));
  CHECK_EQ(m.offer(S(d.dir / "photo.jpg"), -1), -1);
  CHECK(m.ready());
  u = m.ui(nullptr);
  CHECK(u.note_bad && u.note.tr.find("photo.jpg") != std::string::npos);
  // a BIOS file picked for the row that is right: refused, the row keeps its file
  CHECK_EQ(m.offer(S(f.bios7), 0), -1);
  CHECK(m.ready() && m.path(0) == S(f.rom));
  // stored, loaded, refreshed: still ready; then the ROM goes away -> the remembered-file sentence
  Settings s;
  m.store(s);
  CHECK(s.rom_path == S(f.rom) && !s.rom_stamp.empty());
  CHECK(settings_to_json(s).find("bios") == std::string::npos);   // [E-FREEBIOS] no BIOS key is written
  SetupModel m2;
  m2.configure(false, f.allow);
  m2.load(s);
  m2.refresh(false);
  CHECK(m2.ready());
  fs::rename(f.rom, d.dir / "moved.nds");
  m2.refresh(false);
  CHECK(!m2.ready());
  u = m2.ui(nullptr);
  CHECK(u.files[0].state == SetupFileState::Missing && u.files[0].problem.tr.find("Daha önce seçilen") != std::string::npos);
  // a wrong file is shown but never stored
  Settings s2 = s;
  m2.offer(S(d.dir / "photo.jpg"), 0);
  m2.store(s2);
  CHECK_EQ(s2.rom_path, s.rom_path);
  json::Value jv;
  CHECK(json::parse(m2.json(), jv));
}

TEST(setup_settings_keys_round_trip_and_stay_absent_when_unset) {
  const std::string plain = settings_to_json(Settings{});
  CHECK(plain.find("rom_path") == std::string::npos && plain.find("bios7_path") == std::string::npos &&
        plain.find("rom_stamp") == std::string::npos);
  Settings s;
  s.rom_path = "/x/oyun ğüşiöç.nds";
  s.rom_stamp = "123:456";
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK(back.rom_path == s.rom_path && back.rom_stamp == s.rom_stamp);
  // [E-FREEBIOS] a 3.5 file with BIOS paths still loads; the keys are ignored and never written back
  Settings old35;
  CHECK(settings_from_json("{\"rom_path\":\"/r.nds\",\"bios7_path\":\"C:\\\\b\\\\7.bin\",\"bios9_path\":\"/b/9\"}", old35, &err));
  CHECK(old35.rom_path == "/r.nds" && settings_to_json(old35).find("bios") == std::string::npos);
  // lenient: a non-string never throws the whole file away
  Settings lenient;
  CHECK(settings_from_json("{\"player_name\":\"Ali\",\"rom_path\":5,\"bios7_path\":null}", lenient, &err));
  CHECK(lenient.player_name == "Ali" && lenient.rom_path.empty());
}

TEST(setup_v3_machine_first_run_to_single_player) {
  V3Rig r("setup-m-first");
  CHECK(r.m->state() == AppState::Setup);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Setup && in.setup.enabled && in.setup.first_run && !in.setup.ready && in.setup.can_pick);
  CHECK_EQ(in.identity.short_id, std::string("freebio5"));   // [E-FREEBIOS] FreeBIOS's class, the only one
  // nothing starts and Back does nothing on the first run
  r.m->apply(make_action(UiActionKind::StartSingle));
  CHECK(!r.m->take_requests().start_session);
  CHECK(r.m->state() == AppState::Setup);
  r.m->apply(make_action(UiActionKind::Back));
  CHECK(r.m->state() == AppState::Setup);
  r.m->apply(make_action(UiActionKind::SetupContinue));   // not ready: a toast, no change
  CHECK(r.m->state() == AppState::Setup);
  // Dosya seç -> the host's dialog for that row; the dialog's answer comes back through on_files
  r.m->apply(make_action(UiActionKind::SetupPick, {}, 0));
  CHECK(r.m->take_requests().pick_file == std::optional<int>(0));
  r.m->on_files({S(r.files.bios7)}, 0);   // a BIOS file: not needed, the board stays not ready
  CHECK(!r.m->snapshot().setup.ready);
  // a drop of a BIOS file and the game at once: the game lands on the row
  r.m->on_files({S(r.files.bios9), S(r.files.rom)}, -1);
  in = r.m->snapshot();
  CHECK(in.setup.ready);
  CHECK_EQ(in.identity.short_id, std::string("freebio5"));   // the files never change the class
  r.m->apply(make_action(UiActionKind::SetupContinue));
  CHECK(r.m->state() == AppState::Home);
  // single player: own ROM, FreeBIOS + generated firmware in the session, no BIOS warning
  r.m->apply(make_action(UiActionKind::StartSingle));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session.has_value());
  if (q.start_session) CHECK_EQ(q.start_session->rom_path, S(r.files.rom));
  for (const UiToast& t : r.m->snapshot().toasts) CHECK(t.text.tr.find("BIOS") == std::string::npos);
  // the settings remember the files: a new start opens on Ana ekran
  r.make(true);
  CHECK(r.m->state() == AppState::Home);
  CHECK(r.m->snapshot().setup.ready);
}

TEST(setup_v3_machine_files_gone_and_reopen) {
  V3Rig r("setup-m-gone");
  r.m->on_files({S(r.files.rom)}, -1);
  r.m->apply(make_action(UiActionKind::SetupContinue));
  CHECK(r.m->state() == AppState::Home);
  // Gelişmiş -> Değiştir opens Kurulum with a way back
  r.m->apply(nav_action(AppState::Settings));
  r.m->apply(nav_action(AppState::Advanced));
  r.m->apply(nav_action(AppState::Setup));
  CHECK(r.m->state() == AppState::Setup);
  CHECK(!r.m->snapshot().setup.first_run);
  r.m->apply(make_action(UiActionKind::Back));
  CHECK(r.m->state() == AppState::Advanced);
  // a drop outside Kurulum changes nothing
  test::write_file(r.dir.dir / "other.nds", synthetic_rom("AMCE"));
  r.m->on_files({S(r.dir.dir / "other.nds")}, -1);
  CHECK(r.m->snapshot().setup.ready);
  // the game file goes away: the next start opens Kurulum (no way back) with the reason on the row
  std::error_code ec;
  fs::copy_file(r.files.rom, r.dir.dir / "again.nds", ec);
  fs::remove(r.files.rom, ec);
  r.m->apply(nav_action(AppState::Home));
  r.m->apply(make_action(UiActionKind::StartSingle));
  CHECK(!r.m->take_requests().start_session);
  CHECK(r.m->state() == AppState::Setup);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.setup.first_run && in.setup.files[0].state == SetupFileState::Missing);
  // rooms are refused the same way (no lobby call happens: there is no lobby in this rig)
  // automation: setup_file / setup_continue
  r.m->post_command("setup_file " + S(r.dir.dir / "again.nds"));
  r.m->tick(20);
  r.m->post_command("setup_continue");
  r.m->tick(21);
  CHECK(r.m->state() == AppState::Home);
  const std::string sj = r.m->state_json();
  CHECK(sj.find("\"setup\"") != std::string::npos && sj.find("\"ready\":true") != std::string::npos);
}

// [round 2, F2] a ROM refused after a read withdraws its stamp (memory and settings): a same-size changed file with
// the old time is never accepted again by the shortcut
TEST(setup_f2_refused_rom_withdraws_the_stamp) {
  test::Scratch d("setup-f2");
  const Files f = write_set(d.dir / "set");
  SetupModel m;
  m.configure(false, f.allow);
  m.load(Settings{});
  CHECK_EQ(m.offer(S(f.rom), -1), 0);
  Settings s;
  m.store(s);
  CHECK(!s.rom_stamp.empty() && !m.stamp_withdrawn());
  // the same path now holds a changed image of the same size, with the old time
  std::error_code ec;
  const auto t = fs::last_write_time(f.rom, ec);
  std::string changed = synthetic_rom(kRomGameCode);
  changed[0x2000] ^= 1;
  test::write_file(f.rom, changed);
  fs::last_write_time(f.rom, t, ec);
  CHECK_EQ(setup_file_stamp(S(f.rom)), s.rom_stamp);   // the shortcut would trust it
  m.refresh(false);
  CHECK(m.ready());                                    // (the shortcut, as before: nothing was read)
  m.refresh(true);                                     // Tekrar kontrol et reads it
  CHECK(!m.ready() && m.check(0).verdict == SetupVerdict::RomChanged && m.stamp_withdrawn());
  m.refresh(false);                                    // Devam / a start: read again, still refused
  CHECK(!m.ready() && m.check(0).verdict == SetupVerdict::RomChanged && m.check(0).hashed);
  m.store(s);
  CHECK(s.rom_stamp.empty() && s.rom_path == S(f.rom) && !m.stamp_withdrawn());
  SetupModel m2;   // a new start with those settings reads the file
  m2.configure(false, f.allow);
  m2.load(s);
  m2.refresh(false);
  CHECK(!m2.ready() && m2.check(0).verdict == SetupVerdict::RomChanged && m2.check(0).hashed);
  // the right image back (same size, same time): read, accepted, a new stamp
  test::write_file(f.rom, synthetic_rom(kRomGameCode));
  fs::last_write_time(f.rom, t, ec);
  m2.refresh(false);
  CHECK(m2.ready());
  m2.store(s);
  CHECK(!s.rom_stamp.empty());
  // a drop of the remembered file itself, now changed, on a ready board: the row says so and the stamp goes
  test::write_file(f.rom, changed);
  fs::last_write_time(f.rom, t, ec);
  CHECK_EQ(m2.offer(S(f.rom), -1), -1);
  CHECK(!m2.ready() && m2.check(0).verdict == SetupVerdict::RomChanged && m2.stamp_withdrawn());
}

TEST(setup_f2_machine_never_starts_a_changed_rom) {
  V3Rig r("setup-m-f2");
  r.m->on_files({S(r.files.rom)}, -1);
  r.m->apply(make_action(UiActionKind::SetupContinue));
  CHECK(r.m->state() == AppState::Home);
  const fs::path settings = r.dir.dir / "data" / "launcher_settings.json";
  Settings s;
  std::string err;
  CHECK(load_settings(S(settings), s, &err) && !s.rom_stamp.empty());
  std::error_code ec;
  const auto t = fs::last_write_time(r.files.rom, ec);
  std::string changed = synthetic_rom(kRomGameCode);
  changed[0x2000] ^= 1;
  test::write_file(r.files.rom, changed);
  fs::last_write_time(r.files.rom, t, ec);
  // Gelişmiş -> Değiştir -> Tekrar kontrol et: refused, and the settings forget the stamp at once
  r.m->apply(nav_action(AppState::Setup));
  r.m->apply(make_action(UiActionKind::SetupRecheck));
  CHECK(!r.m->snapshot().setup.ready);
  CHECK(load_settings(S(settings), s, &err) && s.rom_stamp.empty());
  r.m->apply(make_action(UiActionKind::SetupContinue));   // Devam: read again, refused
  CHECK(r.m->state() == AppState::Setup);
  r.m->apply(make_action(UiActionKind::StartSingle));   // before round 2 the stamp started a match with it
  CHECK(!r.m->take_requests().start_session);
  CHECK(r.m->state() == AppState::Setup);
  // and a new start of the app reads it again
  r.make(true);
  CHECK(r.m->state() == AppState::Setup);
}

// [round 2, F3] the automation verb's row is checked; the host's on_files row is clamped (an index never leaves the board)
TEST(setup_f3_rows_outside_the_board) {
  V3Rig r("setup-m-f3");
  test::write_file(r.dir.dir / "junk.bin", test::synthetic_bytes("junk", 777));
  for (const char* row : {"7", "100", "-3", "1", "3", "-1"}) {
    r.m->post_command(std::string("setup_pick ") + row + " " + S(r.dir.dir / "junk.bin"));
    r.m->tick(5);
  }
  r.m->on_files({S(r.dir.dir / "junk.bin")}, 100);
  r.m->on_files({S(r.dir.dir / "junk.bin")}, -50);
  UiFrameInput in = r.m->snapshot();
  for (const UiSetupFile& x : in.setup.files) CHECK(x.state == SetupFileState::Missing);
  r.m->post_command("setup_pick 9 " + S(r.files.rom));   // refused by the verb even for a good file
  r.m->tick(6);
  CHECK(r.m->snapshot().setup.files[0].state == SetupFileState::Missing);
  r.m->on_files({S(r.files.rom)}, 42);                    // the host path: a drop, sorted by content
  CHECK(r.m->snapshot().setup.files[0].state == SetupFileState::Ok);
  SetupModel m;
  m.configure(false, r.files.allow);
  m.load(Settings{});
  CHECK_EQ(m.offer(S(r.dir.dir / "junk.bin"), 5), -1);
  CHECK_EQ(m.offer(S(r.files.rom), 1000), 0);
}

// [v3 app polish, V2-2] the stamp trusted a same-size changed ROM with the old time; a v3 session now refuses any image
// that is not the accepted one ("rom_unknown"), and the machine reads the file in full and opens Kurulum on it
TEST(setup_v22_session_refuses_a_changed_rom) {
  V3Rig r("setup-v22");
  r.m->on_files({S(r.files.rom)}, -1);
  r.m->apply(make_action(UiActionKind::SetupContinue));
  CHECK(r.m->state() == AppState::Home);
  const fs::path settings = r.dir.dir / "data" / "launcher_settings.json";
  Settings st;
  std::string err;
  CHECK(load_settings(S(settings), st, &err) && !st.rom_stamp.empty());
  // the remembered file is changed in place, same size, old time: the stamp still vouches for it
  std::error_code ec;
  const auto t = fs::last_write_time(r.files.rom, ec);
  std::string changed = synthetic_rom(kRomGameCode);
  changed[0x3000] ^= 1;
  test::write_file(r.files.rom, changed);
  fs::last_write_time(r.files.rom, t, ec);
  r.m->apply(make_action(UiActionKind::StartSingle));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session.has_value());
  if (q.start_session) CHECK(q.start_session->require_known_rom);   // every v3 session asks for the accepted image
  CHECK(r.m->state() == AppState::Booting);
  // the session's answer: create failed, "rom_unknown" (session/emu_session.cpp core_start)
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::Error;
  ev.text = "rom_unknown: the ROM file is not the European image the Kurulum accepted (it changed since)";
  r.m->on_session_event(ev, session::SessionStats{});
  CHECK(r.m->state() == AppState::Setup);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.setup.first_run && !in.setup.ready && in.setup.files[0].state == SetupFileState::Wrong);
  CHECK(!in.problem.has_value());   // Kurulum's row says it, no launch card
  CHECK(r.m->take_requests().stop_session);
  CHECK(load_settings(S(settings), st, &err) && st.rom_stamp.empty());   // the next start reads it again
  r.m->apply(make_action(UiActionKind::StartSingle));
  CHECK(!r.m->take_requests().start_session);
  // the right image back: ready again, and the session flag stays on
  test::write_file(r.files.rom, synthetic_rom(kRomGameCode));
  r.m->apply(make_action(UiActionKind::SetupRecheck));
  CHECK(r.m->snapshot().setup.ready);
}

// [v3 app polish, V3P-5] the Kurulum's files went away while seated in a room: the launch opens Kurulum and gives the seat
// up (before, the lobby seat stayed with no session behind it)
TEST(setup_v3p5_launch_refused_leaves_the_room) {
  V3Rig r("setup-v3p5");
  MiniLobby lobby;
  r.lobby = &lobby;
  r.make(true);
  r.m->on_files({S(r.files.rom)}, -1);
  r.m->apply(make_action(UiActionKind::SetupContinue));
  CHECK(r.m->state() == AppState::Home);
  lobby.seat(1);
  std::error_code ec;
  fs::remove(r.files.rom, ec);
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:26790";
  LaunchInstruction li;
  li.assigned_slot = 1;
  li.player_name = "Veli";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = "child";
  li.host_slot = 0;
  li.relay_addr = "127.0.0.1:26790";
  l.launch = li;
  lobby.pending.push_back(l);
  r.m->tick(30);
  CHECK(!r.m->take_requests().start_session);
  CHECK(r.m->state() == AppState::Setup);
  CHECK(std::find(lobby.calls.begin(), lobby.calls.end(), "leave") != lobby.calls.end());
  CHECK(!lobby.snap.has_value());
  UiFrameInput in = r.m->snapshot();
  CHECK(in.setup.first_run && in.setup.files[0].state == SetupFileState::Missing);
  // a 2.x build (v3 OFF) is untouched by this: no Kurulum, no leave
}

TEST(setup_v3_off_is_the_2x_app) {
  V3Rig r("setup-m-off", false);
  CHECK(r.m->state() == AppState::Home);
  const UiFrameInput in = r.m->snapshot();
  CHECK(!in.setup.enabled);
  r.m->on_files({S(r.files.rom)}, -1);   // ignored
  r.m->apply(make_action(UiActionKind::SetupPick, {}, 0));
  CHECK(!r.m->take_requests().pick_file);
  r.m->apply(nav_action(AppState::Setup));
  CHECK(r.m->state() == AppState::Home);
  r.m->apply(make_action(UiActionKind::StartSingle));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session.has_value());
  if (q.start_session) CHECK_EQ(q.start_session->rom_path, std::string("/rom/packaged.nds"));
  CHECK(r.m->state_json().find("\"setup\"") == std::string::npos);
}

#if !defined(_WIN32)   // the Switch's "sdmc:/..." paths, relative to a scratch working folder on the desk
TEST(setup_v3_switch_fixed_paths) {
  test::Scratch d("setup-switch");
  const fs::path old = fs::current_path();
  fs::current_path(d.dir);
  {
    Files f = write_set(d.dir / "src");
    fs::create_directories(fs::path("sdmc:/switch/octoblast/bios"));   // a 3.5 card's BIOS folder: ignored now
    fs::copy_file(f.bios7, fs::path("sdmc:/switch/octoblast/bios/bios7.bin"));
    V3Rig r("setup-switch-rig", true, Os::Switch);
    r.files = f;
    r.make(true, Os::Switch);
    CHECK(r.m->state() == AppState::Setup);
    UiFrameInput in = r.m->snapshot();
    CHECK(in.setup.fixed_paths && !in.setup.can_pick && !in.setup.can_drop);
    CHECK_EQ(in.setup.files.size(), size_t(1));   // [E-FREEBIOS] the game file only
    CHECK_EQ(in.setup.files[0].path_display, std::string("/switch/octoblast/blt2.nds"));   // [v3 r-host] ruling 85
    CHECK(in.setup.files[0].state == SetupFileState::Missing);
    CHECK_EQ(in.setup.files[0].problem.tr, std::string("Dosya yok: SD kartta bu adla bu yolda olmalı."));
    CHECK_EQ(in.setup.files[0].problem.en, std::string("Not there: it must be on the SD card under this name and path."));
    r.m->apply(make_action(UiActionKind::SetupPick, {}, 0));   // no picker on the Switch
    CHECK(!r.m->take_requests().pick_file);
    r.m->on_files({S(f.rom)}, -1);   // no drops either
    CHECK(!r.m->snapshot().setup.ready);
    fs::copy_file(f.rom, kSwitchRomPath);
    r.m->apply(make_action(UiActionKind::SetupRecheck));
    CHECK(r.m->snapshot().setup.ready);
    r.m->apply(make_action(UiActionKind::SetupContinue));
    CHECK(r.m->state() == AppState::Home);
    r.m->apply(make_action(UiActionKind::StartSingle));
    const AppRequests q = r.m->take_requests();
    CHECK(q.start_session && q.start_session->rom_path == kSwitchRomPath);
    // the Switch never stores its fixed paths
    Settings s;
    std::string err;
    CHECK(load_settings(S(r.dir.dir / "data" / "launcher_settings.json"), s, &err));
    CHECK(s.rom_path.empty());
  }
  fs::current_path(old);
}

// [v3 r-host] PLAN 8.1 ruling 85 (replacing ruling 61 (3)): the Switch reads the ROM ONLY from
// sdmc:/switch/octoblast/; the 2.x folders sdmc:/switch/blt2_20/ and sdmc:/switch/blt2/ are never read
TEST(setup_v3_switch_only_octoblast) {
  test::Scratch d("setup-switch2");
  const fs::path old = fs::current_path();
  fs::current_path(d.dir);
  {
    CHECK_EQ(std::string(kSwitchRomPath), std::string("sdmc:/switch/octoblast/blt2.nds"));
    Files f = write_set(d.dir / "src");
    for (const char* dir : {"sdmc:/switch/blt2", "sdmc:/switch/blt2_20"}) {   // the right file in both 2.x folders
      fs::create_directories(fs::path(dir));
      fs::copy_file(f.rom, fs::path(dir) / "blt2.nds");
    }
    V3Rig r("setup-switch2-rig", true, Os::Switch);
    r.files = f;
    r.make(true, Os::Switch);
    CHECK(r.m->state() == AppState::Setup);   // not read: the Kurulum asks for the file under /switch/octoblast/
    UiFrameInput in = r.m->snapshot();
    CHECK(!in.setup.ready);
    for (const UiSetupFile& x : in.setup.files) {
      CHECK(x.state == SetupFileState::Missing);
      CHECK(x.path_display.rfind("/switch/octoblast/", 0) == 0);
      CHECK(x.problem.tr.find("blt2") == std::string::npos);
      CHECK(x.problem.en.find("blt2") == std::string::npos);
    }
    SetupModel m;
    m.configure(true, f.allow);
    m.load(Settings{});
    m.refresh(false);
    CHECK(!m.ready() && m.path(0) == kSwitchRomPath && m.check(0).verdict == SetupVerdict::Missing);
    // a wrong ROM in /switch/octoblast/: shown there with its reason, whatever the 2.x folders hold
    fs::create_directories(fs::path("sdmc:/switch/octoblast"));
    test::write_file(kSwitchRomPath, test::synthetic_bytes("not a rom", 5000));
    m.refresh(true);
    CHECK(!m.ready() && m.path(0) == kSwitchRomPath && m.check(0).verdict == SetupVerdict::NotNds);
    // the right file in /switch/octoblast/: ready, and the session gets that path
    fs::remove(kSwitchRomPath);
    fs::copy_file(f.rom, kSwitchRomPath);
    m.refresh(false);
    CHECK(m.ready() && m.path(0) == kSwitchRomPath);
    r.m->apply(make_action(UiActionKind::SetupRecheck));
    CHECK(r.m->snapshot().setup.ready);
    r.m->apply(make_action(UiActionKind::SetupContinue));
    r.m->apply(make_action(UiActionKind::StartSingle));
    const AppRequests q = r.m->take_requests();
    CHECK(q.start_session && q.start_session->rom_path == kSwitchRomPath);
  }
  fs::current_path(old);
}
#endif
