// app20/ui/screens/advanced.cpp -- Gelişmiş (canvas Gelismis.dc.html; screens.rs s_advanced): IP ile Bağlan, İnternet
// sunucusu (Kaydet, Bağlantıyı test et), Teknik seçenekler, the save-location / identity strip, Günlük and Hakkında.
// U3: "Açık oyunları kapat" became "LAN sunucusunu kapat" (one process; U3_PLAN 4). Owner: track B.
#include <algorithm>
#include <cmath>   // std::floor (HIZ-KAPI); the PS4 toolchain has no transitive <cmath> here (PS4-7)
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "imgui_internal.h"
#include "ui/filter_shown.h"   // [3.6 B-DOKU-STANDART] ruling 280
#include "ui/screens/build_label.h"   // [KUCUK-TEMIZLIK 3] the build number beside the version
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

// [3.5 KUCUK-2, ruling 243] "Yetişme payı": the highest level of the late-fill catch-up's cushion on this device, 2 kare (default) | 4 kare.
// Texts APPROVED by the owner (ruling 248, TR + EN). The helper line says what it trades; the setting is this device's only.
// [3.5 KUCUK-3] four choices: 0 (kapalı) | 1 kare | 2 kare (önerilen) | 4 kare. The 0 / 1 texts are PROPOSED.
// [3.5 KUCUK-4, ruling 259] the helper line is exactly the owner's sentence (TR + EN), replacing the three sentences of KUCUK-2 / KUCUK-3.
namespace cushion_text {
constexpr const char* kLabelTr = "Yetişme payı";
constexpr const char* kLabelEn = "Catch-up margin";
constexpr const char* kOpt0Tr = "0 (kapalı)";   // [KUCUK-3]
constexpr const char* kOpt0En = "0 (off)";
constexpr const char* kOpt1Tr = "1 kare";       // [KUCUK-3]
constexpr const char* kOpt1En = "1 frame";
constexpr const char* kOpt2Tr = "2 kare (önerilen)";
constexpr const char* kOpt2En = "2 frames (recommended)";
constexpr const char* kOpt4Tr = "4 kare";
constexpr const char* kOpt4En = "4 frames";
constexpr const char* kHelpTr = "Yetişme payı kötü bağlantıda takılmaları azaltır, tuş gecikmesi ekler.";   // [KUCUK-4, ruling 259]
constexpr const char* kHelpEn = "Catch-up margin reduces stutter on a bad connection and adds key delay.";
// [3.6 C-PAY-ODA] approved by the owner (ruling 278, TR + EN): while the room's owner chose a number for the room's "Yetişme payı", the helper
// line says that the room's number is in force here (this device's own choice stays and applies again in an "Oyuncu" room)
constexpr const char* kRoomTr = "Bu odada oda kurucusunun seçimi geçerli: %d. Senin seçimin sonraki odalarda geçerli.";
constexpr const char* kRoomEn = "In this room the host's choice applies: %d. Your choice applies in later rooms.";
}  // namespace cushion_text

// [3.6 C-PAY-ODA] the helper line under "Yetişme payı": the owner's sentence, or the room's note while a room's number is in force
static std::string cushion_help(const Ctx& c) {
  const int room = c.in.settings.late_cushion_room;
  if (room != 0 && room != 1 && room != 2 && room != 4) return c.T(cushion_text::kHelpTr, cushion_text::kHelpEn);
  char b[200];
  std::snprintf(b, sizeof b, c.T(cushion_text::kRoomTr, cushion_text::kRoomEn), room);
  return b;
}
static ImU32 cushion_help_col(const Ctx& c) { return c.in.settings.late_cushion_room >= 0 ? col::kText : col::kSoft; }

// [KUCUK-3] the four cells of "Yetişme payı" in one row ("cushion/seg0".."seg3"): cell i stands for kCushValues[i]. Where the four names
// fit their cells side by side the cells carry them; where they do not (the desktop's middle column, the phones) the cells carry the
// bare numbers 0 1 2 4 and the label above reads "Yetişme payı · <the chosen one's full name>", so every choice stays one press away
// and no name is ever cut.
static constexpr int kCushValues[4] = {0, 1, 2, 4};
static int cushion_cell(int v) { return v == 0 ? 0 : v == 1 ? 1 : v == 4 ? 3 : 2; }   // a value outside the four is the default 2
static std::vector<std::string_view> cushion_names(const Ctx& c) {
  using namespace cushion_text;
  return {c.T(kOpt0Tr, kOpt0En), c.T(kOpt1Tr, kOpt1En), c.T(kOpt2Tr, kOpt2En), c.T(kOpt4Tr, kOpt4En)};
}
// segmented(): the cells share the row minus 10, a name gets its cell minus 8; 6 more as breathing room (as segmented_rows)
static bool cushion_names_fit(const Ctx& c, float row_w) {
  float widest = 0.0f;
  for (std::string_view l : cushion_names(c)) widest = std::max(widest, c.p.measure(Face::Bold, 15.5f, l).x);
  return widest <= (row_w - 10.0f) / 4.0f - 14.0f;
}
static std::string cushion_label_of(const Ctx& c, int cell) {
  return std::string(c.T(cushion_text::kLabelTr, cushion_text::kLabelEn)) + " \xC2\xB7 " + std::string(cushion_names(c)[size_t(cell)]);
}
static std::string cushion_label(const Ctx& c, bool names) {
  return names ? std::string(c.T(cushion_text::kLabelTr, cushion_text::kLabelEn)) : cushion_label_of(c, cushion_cell(c.in.settings.late_cushion_max));
}
// whether "Yetişme payı · <name>" fits `w` on one line (Face::Black 15) for every one of the four names
static bool cushion_label_fits(const Ctx& c, float w) {
  for (int i = 0; i < 4; ++i)
    if (c.p.measure(Face::Black, 15, cushion_label_of(c, i)).x > w) return false;
  return true;
}
static void cushion_row(Ctx& c, const Rect& r, bool names) {
  const int sel = cushion_cell(c.in.settings.late_cushion_max);
  const std::vector<std::string_view> labels = names ? cushion_names(c) : std::vector<std::string_view>{"0", "1", "2", "4"};
  const int k = segmented(c, r, "cushion", labels, sel);
  if (k >= 0 && k < 4 && k != sel) c.emit(UiActionKind::SetLateCushionMax, kCushValues[k]);   // the value, never a toggle
}


// [3.6 I-EKRAN] the content of Gelişmiş, shared by the desktop board (draw_advanced) and the one-column board (draw_advanced_mobile:
// phones, tablet portrait and a desktop window too short for the three columns): which rows and buttons exist, their texts, enabled
// flags and actions. The two layouts only place and size them.
struct AdvIpRoom {
  std::string name, id, addr;
};
struct AdvancedView {
  // IP ile Bağlan
  bool ip_enabled = false;            // not while a join runs or the BIOS blocks rooms
  std::string ip_button;              // "Bağlan" or "…"
  std::vector<AdvIpRoom> ip_rooms;    // two or more open rooms at the typed address: one Katıl row each (at most 3)
  std::string my_address;             // "Senin adresin:" (— when unknown)
  bool has_address = false;
  std::string port_help;              // the text under "Farklı ağlardan IP ile katılmak"
  // İnternet sunucusu
  bool test_enabled = false;
  std::string test_text;              // Deneniyor… / Ulaşıldı · n ms / Ulaşılamadı (empty: nothing)
  ImU32 test_dot = 0;
  std::string saved_line;             // Kayıtlı: … / Bu adres geçersiz.
  ImU32 saved_col = 0;
  // Teknik seçenekler
  bool tex_row = false;               // [3.6 A-ODA-EKRAN] H-099 "Doku yumuşatma": only the Switch build reads the setting, and only with the Standart filter (ruling 280); the key stays in the settings file everywhere
  bool excl_row = false;              // "Tam ekranda çözünürlüğü değiştir" (a computer)
  bool excl_on = false;
  bool stop_lan_row = false;          // "LAN sunucusunu kapat" (a console: only where it hosts device rooms)
  bool stop_lan_enabled = false;
  std::string port_value;             // the lobby port field ("" = default)
  std::string port_hint;
  bool speed_row = false;             // [3.5 HIZ-KAPI] "Hız denemesi"
  std::string speed_line;
  ImU32 speed_col = 0;
  std::string version;                // "Sürüm …"
  // the save location, the network identity, the game files / BIOS
  std::string saves_dir, saves_why, identity_line;
  bool open_saves = false;            // "Klasörü aç" beside the saves line
  bool setup_line = false;            // a v3 build: the Kurulum's files and "Değiştir"
  bool files_ok = false;
  std::string files_word, files_where;
  std::string bios_word, bios_where;  // otherwise "BIOS: <word> · <folder> [· the three file names]"
  ImU32 bios_dot = 0;
  bool open_bios = false;
};

static std::string data_why(const Ctx& c) {
  const std::string& code = c.in.identity.data_reason;
  const bool mob = c.in.platform.mobile();   // a phone / tablet names only the first three reasons (no app folder of its own to talk about)
  if (code == "config_dir") return "BLT2_CONFIG_DIR";
  if (code == "bundle") return c.T("Oyun kayıtları ve ayarlar uygulamanın içinde tutuluyor.", "Game saves and settings are kept inside the app.");
  if (code == "user_data_has_saves") return c.T("İlk açılışta buraya yazıldı.", "Written here on the first start.");
  if (mob) return std::string();
  if (code == "bundle_has_no_saves") return c.T("Uygulamanın içine hiçbir şey yazılmaz.", "Nothing is written into the app.");
  // [PKG-10] v3 builds: saves found in the app's own folder are copied here once; the app's folder is never used
  if (code == "bundle_saves_copied") return c.T("Uygulamanın klasöründeki kayıtlar buraya kopyalandı; asılları yerinde duruyor.", "The saves in the app's folder were copied here; the originals were left in place.");
  if (code == "bundle_saves_not_copied") return c.T("Uygulamanın klasöründeki kayıtlar kopyalanamadı (asılları yerinde); kopyalanana kadar oyun kaydedilmez.", "The saves in the app's folder could not be copied (the originals are still there); the game does not save until they are.");
  if (code == "no_user_folder" && c.in.setup.enabled) return c.T("Bu klasöre yazılamıyor; kayıtlar saklanamayabilir.", "This folder cannot be written; saves may not be kept.");
  if (!code.empty()) return c.T("Uygulamanın klasörüne yazılamadığı için burada.", "Here because the app's folder cannot be written.");
  return std::string();
}

static AdvancedView advanced_view(const Ctx& c) {
  const UiSettings& s = c.in.settings;
  const UiAdvanced& adv = c.in.advanced;
  AdvancedView v;
  const bool bios_lock = bios_blocks_rooms(c.in.bios);   // IP ile Bağlan joins a room: blocked like LAN / İnternet
  v.ip_enabled = !adv.ip_busy && !bios_lock;
  v.ip_button = adv.ip_busy ? "\xE2\x80\xA6" : c.T("Bağlan", "Connect");
  std::vector<const UiRoomRow*> open;
  for (const UiRoomRow& r : adv.manual_rooms)
    if (r.compatible && !r.in_game && r.players < r.max_players) open.push_back(&r);
  if (open.size() > 1)
    for (size_t i = 0; i < open.size() && i < 3; ++i)
      v.ip_rooms.push_back({open[i]->name, open[i]->room_id, adv.manual_server.empty() ? open[i]->server_addr : adv.manual_server});
  v.has_address = !adv.my_address.empty();
  v.my_address = v.has_address ? adv.my_address : std::string("\xE2\x80\x94");
  {
    char txt[400];
    const int port = s.lobby_port > 0 ? s.lobby_port : c.in.identity.default_lobby_port;
    std::snprintf(txt, sizeof txt, "%s %d %s", c.T("Odayı kuran kişinin modeminde TCP ve UDP", "On the host's router, TCP and UDP port"), port,
                  c.T("bağlantı noktası bu cihaza yönlendirilmeli. Katılanlar kurucunun internet (dış) IP adresini yazar.",
                      "must be forwarded to the host's device. The others type the host's public IP address."));
    v.port_help = txt;
  }
  v.test_enabled = adv.internet_test.state != UiConnTest::State::Running && s.server_saved;
  switch (adv.internet_test.state) {
    case UiConnTest::State::Running: v.test_dot = col::kYellow, v.test_text = c.T("Deneniyor…", "Trying…"); break;
    case UiConnTest::State::Ok: {
      char buf[96];
      std::snprintf(buf, sizeof buf, "%s \xC2\xB7 %.0f ms", c.T("Ulaşıldı", "Reached"), double(adv.internet_test.ms));
      v.test_dot = col::kGreen, v.test_text = buf;
      break;
    }
    case UiConnTest::State::Failed: v.test_dot = col::kRed, v.test_text = c.T("Ulaşılamadı", "Not reached"); break;
    case UiConnTest::State::Idle: break;
  }
  if (c.in.internet.address_rejected) {
    v.saved_line = c.T("Bu adres geçersiz.", "This address is not valid.");
    v.saved_col = col::kRedText;
  } else {
    v.saved_line = std::string(c.T("Kayıtlı:", "Saved:")) + " " + (s.server_saved && !s.server_address.empty() ? s.server_address : std::string(c.T("yok", "none")));
    v.saved_col = col::kSoft;
  }
  const bool desk = !pad_only(c.in.platform);   // [3.5 PS4-12] no fullscreen / LAN-server rows on the PS4 either
  v.tex_row = c.in.platform.is_switch && ui_filter_shown(c.in.display) == DisplayFilter::Standard;   // [3.6 A-ODA-EKRAN] H-099, [B-DOKU-STANDART] ruling 280: only while Standart is the selected filter (xBRZ, HQx and CRT ignore it)
  v.excl_row = desk && !c.in.platform.mobile();   // a phone / tablet has no fullscreen mode (as Ayarlar' "Tam ekran")
  v.excl_on = s.fullscreen == FullscreenMode::Exclusive;
  // [3.7 Y-MOBIL] KONSOL-LAN-KAPAT (H-409): the Switch and the PS4 that can host a device room stop their in-app server too (the action is
  // the same svc.relay->stop(); only the fullscreen row stays desktop-only)
  v.stop_lan_row = desk || c.in.platform.can_host_lan;
  v.stop_lan_enabled = adv.lan_server_running;
  v.port_value = s.lobby_port > 0 ? std::to_string(s.lobby_port) : std::string();
  v.port_hint = std::to_string(c.in.identity.default_lobby_port);
  v.speed_row = c.in.speed.available;   // [3.5 HIZ-KAPI] the speed test: the entry to take it again (the Switch and PS4 never show it)
  if (v.speed_row) {
    const UiSpeed& sp = c.in.speed;
    const std::string fps = std::to_string(static_cast<int>(sp.last_fps + 0.5f));
    if (sp.has_last && sp.last_pass) v.speed_line = std::string(c.T("Geçti: ", "Passed: ")) + fps + c.T(" kare/sn. Sunucu odaları açık.", " frames/s. Server rooms are open.");
    else if (sp.has_last) v.speed_line = std::string(c.T("Geçemedi: ", "Not passed: ")) + fps + c.T(" kare/sn. Yalnız LAN odaları açık.", " frames/s. Only LAN rooms are open.");
    else v.speed_line = c.T("Henüz denenmedi. Sunucu odaları için gerekli.", "Not taken yet. Needed for server rooms.");
    v.speed_col = sp.has_last && !sp.last_pass ? col::kRedText : col::kSoft;
  }
  {
    char ver[160];
    std::snprintf(ver, sizeof ver, "%s %s%s", c.T("Sürüm", "Version"), build_label_text(c).c_str(), build_marks(c).c_str());
    v.version = ver;
  }
  v.saves_dir = c.in.identity.data_dir_display.empty() ? std::string("\xE2\x80\x94") : c.in.identity.data_dir_display;
  v.saves_why = data_why(c);
  v.identity_line = std::string(c.in.identity.is_test_build ? c.T("Ağ kimliği (TEST)", "Network identity (TEST)") : c.T("Ağ kimliği", "Network identity")) + ": " +
                    (c.in.identity.long_id.empty() ? c.in.identity.short_id : c.in.identity.long_id);
  if (!c.in.identity.mac.empty()) v.identity_line += "  \xC2\xB7  MAC " + c.in.identity.mac;
  const bool folder = c.in.platform.can_open_folder;
  v.open_saves = folder;
  if (c.in.setup.enabled) {   // [v3-pub] a v3 build: the Kurulum's files instead of the bios/ folder, and "Değiştir" opens Kurulum again
    const UiSetup& su = c.in.setup;
    v.setup_line = true;
    v.files_ok = su.ready;
    v.files_word = su.ready ? c.T("hazır", "ready") : c.T("eksik", "missing");
    v.files_where = su.files[0].path_display.empty() ? std::string("\xE2\x80\x94") : su.files[0].path_display;
  } else {   // track D: "BIOS: hazır / eksik / hatalı" with the folder (in use, or where the three files go) and its own Klasörü aç
    const UiBios& b = c.in.bios;
    v.bios_dot = b.status == BiosStatus::Ready ? col::kGreen : b.status == BiosStatus::Missing ? col::kYellow : col::kRed;
    v.files_ok = b.status == BiosStatus::Ready;
    v.bios_word = b.status == BiosStatus::Ready ? c.T("hazır", "ready") : b.status == BiosStatus::Missing ? c.T("eksik", "missing") : c.T("hatalı", "wrong");
    if (b.status == BiosStatus::Invalid && !b.bad_files.empty()) {
      std::string names;
      for (const std::string& n : b.bad_files) names += (names.empty() ? "" : ", ") + n;
      v.bios_word += " (" + names + ")";
    }
    v.bios_where = b.dir_display.empty() ? std::string("\xE2\x80\x94") : b.dir_display;
    v.open_bios = folder && !b.dir_display.empty();
  }
  return v;
}
// the BIOS line: "BIOS: <word> <sep> <folder>" and, while files are missing, where the three files go
static std::string bios_line(const Ctx& c, const AdvancedView& v, const char* sep) {
  std::string l = std::string("BIOS: ") + v.bios_word + sep + v.bios_where;
  if (c.in.bios.status == BiosStatus::Missing) l += std::string(sep) + c.T("bios7.bin, bios9.bin, firmware.bin buraya", "bios7.bin, bios9.bin, firmware.bin go here");
  return l;
}
static std::string files_line(const Ctx& c, const AdvancedView& v, const char* sep) {
  return std::string(c.T("Oyun dosyası (ROM): ", "Game file (ROM): ")) + v.files_word + sep + v.files_where;
}
static std::string saves_line(const Ctx& c, const AdvancedView& v, const char* sep) {
  return std::string(c.T("Kayıtlar:", "Saves:")) + " " + v.saves_dir + (v.saves_why.empty() ? std::string() : sep + v.saves_why);
}
// the actions (both layouts)
static void adv_connect(Ctx& c, const AdvancedView& v, const std::string& ip) {
  if (v.ip_enabled) c.emit(UiActionKind::ConnectByIp, 0, -1, ip);
}
static void adv_join(Ctx& c, const AdvancedView& v, const AdvIpRoom& r) {
  if (!bios_blocks_rooms(c.in.bios)) c.emit(UiActionKind::JoinRoom, 0, -1, r.id, r.addr);
  (void)v;
}
static void adv_copy(Ctx& c, const AdvancedView& v) {
  if (v.has_address) c.emit(UiActionKind::CopyText, 0, -1, c.in.advanced.my_address);
}
static void adv_excl(Ctx& c, const AdvancedView& v) {
  const FullscreenMode fm = c.in.settings.fullscreen;
  c.emit(UiActionKind::SetFullscreen, int(v.excl_on ? (fm == FullscreenMode::Off ? FullscreenMode::Off : FullscreenMode::Borderless) : FullscreenMode::Exclusive));
}
static void adv_about() {
  state().show_about = true;
  state().about_page = 0;
}

// [MUI-1] Gelişmiş on the mobile layouts: the same panels in one column (the IP join, the internet server, the technical options, the
// storage lines); about / log stay the full-window cards they are.
// [3.6 B-DOKU-STANDART] ruling 280: the display filter changed while the pad cursor stood on the Doku row (now hidden): the focus moves to the
// panel's next row instead of staying on an item that is no longer drawn (it would answer no key until the next move found a new item). Called from
// where the row would stand (the desktop column, the one-column list), so the ids hash in the scope the row's own cells had.
static void doku_focus_leaves(Ctx& c, bool excl_row) {
  if (!c.in.platform.is_switch) return;
  ImGui::PushID("tex");
  const ImGuiID t0 = ImGui::GetID("seg0"), t1 = ImGui::GetID("seg1");
  ImGui::PopID();
  const ImGuiID f = ImGui::GetFocusID();
  if (f != 0 && (f == t0 || f == t1) && state().nav_target == 0) {   // (one request: the item takes it a frame later, a new request every frame would never land)
    state().nav_target = ImGui::GetID(excl_row ? "cb_excl" : "cb_auto");
    state().nav_target_frame = ImGui::GetFrameCount();
  }
}

static void draw_advanced_mobile(Ctx& c) {
  const UiSettings& s = c.in.settings;
  const auto v = std::make_shared<const AdvancedView>(advanced_view(c));
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Gelişmiş", "Advanced");
  const MobileChrome ch = mobile_chrome(c, t);
  if (ch.back) c.emit(UiActionKind::Back);
  const float W = mobile_column(c).w() - 12;
  std::vector<MRow> rows;
  if (c.in.problem) {
    MRow r;
    r.h = problem_card_height(c, W, *c.in.problem);
    r.gap_after = 12;
    r.draw = [W](Ctx& cc, const Rect& rc) { problem_card(cc, ImVec2(rc.x0, rc.y0), W, *cc.in.problem, true); };
    rows.push_back(r);
  }
  {
    MPanel pn(c, W, c.T("IP ile Bağlan", "Join by IP"));
    pn.note(c.T("Oda listede görünmüyorsa, odayı kuranın adresini yazarak katıl.", "If the room does not show up in the list, type the host's address to join."), col::kMuted, 14.5f);
    pn.label(c.T("Adres", "Address"));
    auto ip_text = std::make_shared<std::string>(s.last_ip);
    pn.custom(54, [ip_text, v](Ctx& cc, const Rect& r) {
      const FieldResult fr = text_field(cc, r, "ip", cc.in.settings.last_ip, cc.T("Örn. 192.168.1.20", "e.g. 192.168.1.20"), 17);
      *ip_text = fr.text;
      if (fr.submitted) adv_connect(cc, *v, fr.text);
    });
    pn.button("ip_go", v->ip_enabled ? Btn::Yellow : Btn::Off, std::nullopt, v->ip_button, 18, [ip_text, v](Ctx& cc) { adv_connect(cc, *v, *ip_text); });
    if (!v->ip_rooms.empty()) {
      for (size_t i = 0; i < v->ip_rooms.size(); ++i) {
        char hid[24];
        std::snprintf(hid, sizeof hid, "ip_room%zu", i);
        const std::string hids = hid;
        pn.custom(48, [=](Ctx& cc, const Rect& rr) {
          const AdvIpRoom& room = v->ip_rooms[i];
          const Hit h = hit(cc, rr, hids.c_str());
          cc.p.rect_filled(rr, 12, h.hovered ? col::kRowHover : col::kRow);
          cc.p.text(ImVec2(rr.x0 + 14, rr.cy()), Align::LeftCenter, Face::Black, 15, col::kText, cc.p.fit(room.name, Face::Black, 15, rr.w() - 90));
          cc.p.text(ImVec2(rr.x1 - 14, rr.cy()), Align::RightCenter, Face::Black, 15, col::kAccent, cc.T("Katıl", "Join"));
          if (h.focused) focus_ring(cc, rr, 12);
          if (h.clicked) adv_join(cc, *v, room);
        });
      }
    } else {
      pn.custom(56, [v](Ctx& cc, const Rect& mr) {
        const Painter& p = cc.p;
        p.rect_filled(mr, 14, col::kRow);
        const std::string pre = std::string(cc.T("Senin adresin:", "Your address:")) + " ";
        const Rect pr = p.text(ImVec2(mr.x0 + 14, mr.cy()), Align::LeftCenter, Face::Bold, 14, col::kSoft, pre);
        p.text(ImVec2(pr.x1, mr.cy()), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(v->my_address, Face::Black, 15, mr.w() - 14 - pr.w() - 100));
        if (button(cc, Rect::xywh(mr.x1 - 92, mr.cy() - 24, 86, 48), "copy_ip", v->has_address ? Btn::Nav : Btn::Off, std::nullopt, cc.T("Kopyala", "Copy"), 14).clicked)
          adv_copy(cc, *v);
      });
    }
    pn.custom(48, [](Ctx& cc, const Rect& er) {
      const Hit eh = hit(cc, er, "port_help");
      paint_icon(cc.p, ImVec2(er.x0 + 8, er.cy()), state().show_port_help ? Icon::ChevronUp : Icon::Chevron, 16, col::kText);
      cc.p.text(ImVec2(er.x0 + 28, er.cy()), Align::LeftCenter, Face::Black, 14, col::kText, cc.p.fit(cc.T("Farklı ağlardan IP ile katılmak", "Joining by IP from other networks"), Face::Black, 14, er.w() - 30));
      if (eh.focused) focus_ring(cc, er, 8);
      if (eh.clicked) state().show_port_help = !state().show_port_help;
    });
    if (state().show_port_help) pn.note(v->port_help, col::kMuted, 14);
    rows.push_back(pn.row());
  }
  {
    MPanel pn(c, W, c.T("İnternet sunucusu", "Internet server"));
    pn.note(c.T("Arkadaşından aldığın adresi yaz, Kaydet'e bas. Sunucu değişirse yenisini yazıp yine kaydet.", "Type the address your friend gave you and press Save. If the server changes, type the new one and save again."), col::kMuted, 14.5f);
    pn.label(c.T("Sunucu adresi", "Server address"));
    auto srv = std::make_shared<std::string>(s.server_address);
    pn.custom(54, [srv](Ctx& cc, const Rect& r) {
      const FieldResult fr = text_field(cc, r, "server", cc.in.settings.server_address, cc.T("İnternetten Oyna için", "for Play Online"), 17);
      if (state().field_now.on && state().field_now.pt_y0 == r.y0) state().field_now.below_pt = 10 + 54;   // [3.7 Q-IOS3] «Kaydet» stays over the keyboard
      *srv = fr.text;
      if (fr.submitted) cc.emit(UiActionKind::SaveServerAddress, 0, -1, fr.text);
    });
    pn.button("adv_inet_save", Btn::Yellow, std::nullopt, c.T("Kaydet", "Save"), 18, [srv](Ctx& cc) { cc.emit(UiActionKind::SaveServerAddress, 0, -1, *srv); });
    pn.button("inet_test", v->test_enabled ? Btn::Outline : Btn::Off, std::nullopt, c.T("Bağlantıyı test et", "Test the connection"), 16, [](Ctx& cc) { cc.emit(UiActionKind::TestInternet); });
    if (!v->test_text.empty()) pn.custom(24, [v](Ctx& cc, const Rect& r) {
      cc.p.circle_filled(ImVec2(r.x0 + 7, r.cy()), 5, v->test_dot);
      cc.p.text(ImVec2(r.x0 + 20, r.cy()), Align::LeftCenter, Face::Black, 15, v->test_dot, cc.p.fit(v->test_text, Face::Black, 15, r.w() - 20));
    });
    pn.note(v->saved_line, v->saved_col, 14);
    rows.push_back(pn.row());
  }
  {
    MPanel pn(c, W, c.T("Teknik seçenekler", "Technical options"));
    if (!v->tex_row) pn.hook([excl = v->excl_row](Ctx& cc) { doku_focus_leaves(cc, excl); });   // [3.6 B-DOKU-STANDART]
    if (v->tex_row) pn.onoff("tex", c.T("Doku yumuşatma", "Texture smoothing"), s.texture_smoothing, true, [](Ctx& cc, int k) { cc.emit(UiActionKind::SetTextureSmoothing, k); });
    if (v->excl_row)
      pn.check("cb_excl", c.T("Tam ekranda çözünürlüğü değiştir", "Change the resolution in fullscreen"), v->excl_on, [v](Ctx& cc) { adv_excl(cc, *v); });
    pn.check("cb_auto", c.T("Ağ oyununda menüye kendiliğinden gir", "Open the network menu by itself"), s.auto_battle_menu,
             [](Ctx& cc) { cc.emit(UiActionKind::SetAutoBattleMenu, cc.in.settings.auto_battle_menu ? 0 : 1); });
    pn.label(c.T("Ağ bağlantı noktası", "Network port"));
    pn.custom(54, [v](Ctx& cc, const Rect& r) {
      const FieldResult pf = text_field(cc, r, "lobby_port", v->port_value, v->port_hint, 16, 5, false, false, true);
      if (pf.changed) cc.emit(UiActionKind::SetLobbyPort, std::atoi(pf.text.c_str()));
    });
    // [KUCUK-2] [KUCUK-3] four cells of a sensible width (a full-width row on a wide window left the d-pad no way from one cell to the next)
    const float cush_w = std::min(pn.content_w(), 560.0f);
    const bool cush_names = cushion_names_fit(c, cush_w);
    // the chosen name beside the label where it fits there, else on its own line under the cells (the narrowest phones in English)
    const bool cush_inline = cush_names || cushion_label_fits(c, pn.content_w());
    pn.label(cush_inline ? cushion_label(c, cush_names) : std::string(c.T(cushion_text::kLabelTr, cushion_text::kLabelEn)));
    pn.custom(58, [cush_w, cush_names](Ctx& cc, const Rect& r) { cushion_row(cc, Rect::xywh(r.x0, r.y0, std::min(r.w(), cush_w), 58), cush_names); });
    if (!cush_inline) pn.note(std::string(cushion_names(c)[size_t(cushion_cell(s.late_cushion_max))]), col::kText, 14.5f);
    pn.note(cushion_help(c), cushion_help_col(c), 13.5f);   // [3.6 C-PAY-ODA] or the room's note
    pn.button("logs", Btn::Outline, std::nullopt, c.T("Günlüğü göster", "Show log"), 16, [](Ctx&) { state().show_logs = true; });
    if (v->stop_lan_row)
      pn.button("stop_lan", v->stop_lan_enabled ? Btn::Danger : Btn::Off, std::nullopt, c.T("LAN sunucusunu kapat", "Stop the LAN server"), 16, [v](Ctx& cc) {
        if (v->stop_lan_enabled) cc.emit(UiActionKind::StopLanServer);
      });
    pn.button("about", Btn::Nav, Icon::Info, c.T("Hakkında ve lisanslar", "About and licences"), 16, [](Ctx&) { adv_about(); });
    if (v->speed_row) {
      pn.button("speed", Btn::Nav, Icon::Gauge, c.T("Hız denemesi", "Speed test"), 16, [](Ctx& cc) { cc.emit(UiActionKind::SpeedAsk); });
      pn.note(v->speed_line, v->speed_col, 13.5f);
    }
    pn.note(v->version, col::kSoft, 13.5f);
    rows.push_back(pn.row());
  }
  {
    MPanel pn(c, W, c.T("Bilgi", "Info"));
    pn.note(saves_line(c, *v, "  \xC2\xB7  "), col::kSoft, 14);
    if (v->open_saves) pn.button("open_saves", Btn::Nav, std::nullopt, c.T("Klasörü aç", "Open folder"), 16, [](Ctx& cc) { cc.emit(UiActionKind::OpenFolder, 1); });
    pn.note(v->identity_line, col::kSoft, 14);
    if (v->setup_line) {
      pn.note(files_line(c, *v, "  \xC2\xB7  "), v->files_ok ? col::kSoft : col::kText, 14);
      pn.button("open_setup", Btn::Nav, std::nullopt, c.T("Değiştir", "Change"), 16, [](Ctx& cc) { cc.emit(nav_action(AppState::Setup)); });
    } else {
      pn.note(bios_line(c, *v, "  \xC2\xB7  "), v->files_ok ? col::kSoft : col::kText, 14);
      if (v->open_bios) pn.button("open_bios", Btn::Nav, std::nullopt, c.T("Klasörü aç", "Open folder"), 16, [](Ctx& cc) { cc.emit(UiActionKind::OpenFolder, 2); });
    }
    rows.push_back(pn.row());
  }
  mobile_rows(c, ch.body, "m_advanced", rows);
}

// [KUCUK-2] the desktop layout's middle column has room for the "Yetişme payı" panel under "İnternet sunucusu" only when the three panels
// are tall enough (the panel row's height as chrome() and draw_advanced() work it out below); a shorter window uses the one-column layout
// (it scrolls and holds the same row in "Teknik seçenekler"). A problem card above the panels (a transient state) keeps the wide layout
// (the version line stays on screen, check_cila2_ui) and only leaves the new panel out when it no longer fits.
// [3.6 J-CILA-UI] CILA-UI-8: with a problem card at 1280x720 the bottom strip (saves, identity, BIOS) ran 40 points off the window. Where
// the full strip (22 gap + 88 + 8) has no room under the panels, the strip packs tighter (12 gap + 74 + 8) and the panels give up to 20
// points (330 -> 310: "IP ile Bağlan" ends 305 under its top; "Teknik seçenekler" scales its rows). Without a problem card nothing moves.
static constexpr float kStripFull = 22.0f + 88.0f + 8.0f, kStripCompactGap = 12.0f, kStripCompactH = 74.0f;
static bool advanced_strip_compact(const Ctx& c, float top) {
  return c.f.h - 24.0f - top - std::clamp(c.f.h - 24.0f - top - 110.0f, 330.0f, 470.0f) < kStripFull;
}
static float advanced_panel_h(const Ctx& c, float top) {
  const float h = std::clamp(c.f.h - 24.0f - top - 110.0f, 330.0f, 470.0f);
  if (!advanced_strip_compact(c, top)) return h;
  return std::clamp(c.f.h - 24.0f - top - kStripCompactGap - kStripCompactH - 8.0f, 310.0f, h);
}
// [KUCUK-3] the panel's rhythm: the label at +20, the four cells at +30 (38 high), the helper from +74, 6 below it. The helper is drawn
// at 13 points where it fits, else at 12; "İnternet sunucusu" (300 high) gives up the empty room under its last line when the helper
// needs it. The panel is drawn only where the helper fits whole (at 12 points); otherwise the one-column layout holds the row.
static const char* inet_desc(const Ctx& c) {
  return c.T("Arkadaşından aldığın adresi yaz, Kaydet'e bas. Sunucu değişirse yenisini yazıp yine kaydet.",
             "Type the address your friend gave you and press Save. If the server changes, type the new one and save again.");
}
static constexpr float kInetH = 300.0f;
static float inet_content_h(const Ctx& c, float w) {   // as the panel draws below: its last line (Kayıtlı) ends 18 points under its centre
  return 66.0f + c.p.block_height(inet_desc(c), Face::Bold, 15, w, 20) + 26.0f + 62.0f + 60.0f + 18.0f;
}
static float cushion_help_h(const Ctx& c, float w, float size) {
  return c.p.block_height(cushion_help(c), Face::Bold, size, w, size + 3.0f);   // [3.6 C-PAY-ODA] or the room's note
}
static float cushion_need(const Ctx& c, float w, float size) { return 74.0f + cushion_help_h(c, w, size) + 6.0f; }
static float inet_panel_h(const Ctx& c, float w, float panel_h) {
  return std::min(kInetH, std::max(inet_content_h(c, w), panel_h - 12.0f - cushion_need(c, w, 13.0f)));
}
static bool advanced_wide_fits(const Ctx& c) {
  const float top = c.f.compact ? 154.0f : 200.0f;   // chrome()'s body top (ty + th + 4)
  const float panel_h = advanced_panel_h(c, top);
  const float w = (content_rect(c).w() - 2 * 20.0f) / 3 - 2 * kPad;   // draw_advanced's column (gap 20) less its padding
  return panel_h - 12.0f - inet_panel_h(c, w, panel_h) >= cushion_need(c, w, 12.0f) && (cushion_names_fit(c, w) || cushion_label_fits(c, w));
}

void draw_advanced(Ctx& c) {
  if (mobile_layout(c) || !advanced_wide_fits(c)) {   // [MUI-1] [KUCUK-2]
    draw_advanced_mobile(c);
    return;
  }
  const Painter& p = c.p;
  const UiSettings& s = c.in.settings;
  const AdvancedView v = advanced_view(c);
  UiState& st = state();
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Gelişmiş", "Advanced");
  t.sub = c.T("Çoğu kişinin bunlara ihtiyacı olmaz.", "Most people never need these.");
  const Chrome ch = chrome(c, t, false, false);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const float nh = inline_problem(c, body.min(), body.w());
  const float top = body.y0 + (nh > 0 ? nh + 14 : 0.0f);
  const float gap = 20;
  const float cw = (body.w() - 2 * gap) / 3;
  const float w = cw - 2 * kPad;
  const float x0 = body.x0;
  // track D: the bottom strip has a third line (BIOS), so the panels leave 24 more points for it
  const float panel_h = advanced_panel_h(c, top);   // [KUCUK-2] was clamp(body.y1 - top - 128, 330, 470); 110 leaves the middle column room for its second panel
  // IP ile Bağlan
  {
    const Rect ir = Rect::xywh(x0, top, cw, panel_h);
    panel(c, ir);
    const float x = ir.x0 + kPad;
    p.text(ImVec2(x, ir.y0 + 34), Align::LeftCenter, Face::Display, 24, col::kText, c.T("IP ile Bağlan", "Join by IP"));
    const float dh = p.text_block(ImVec2(x, ir.y0 + 56), c.T("Oda listede görünmüyorsa, odayı kuranın adresini yazarak katıl.",
                                                             "If the room does not show up in the list, type the host's address to join."),
                                  Face::Bold, 15, col::kMuted, w, false, 20);
    float y = ir.y0 + 66 + dh;
    p.text(ImVec2(x, y + 10), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Adres", "Address"));
    y += 26;
    const float bw = 104;
    const FieldResult fr = text_field(c, Rect::xywh(x, y, w - bw - 10, 50), "ip", s.last_ip, c.T("Örn. 192.168.1.20", "e.g. 192.168.1.20"), 17);
    bool go = fr.submitted;
    if (button(c, Rect::xywh(x + w - bw, y, bw, 50), "ip_go", v.ip_enabled ? Btn::Yellow : Btn::Off, std::nullopt, v.ip_button, 18).clicked) go = true;
    if (go) adv_connect(c, v, fr.text);
    y += 62;
    if (!v.ip_rooms.empty()) {
      for (size_t i = 0; i < v.ip_rooms.size(); ++i) {
        const Rect rr = Rect::xywh(x, y, w, 44);
        char id[24];
        std::snprintf(id, sizeof id, "ip_room%zu", i);
        const Hit h = hit(c, rr, id);
        p.rect_filled(rr, 12, h.hovered ? col::kRowHover : col::kRow);
        p.text(ImVec2(rr.x0 + 14, rr.cy()), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(v.ip_rooms[i].name, Face::Black, 15, w - 90));
        p.text(ImVec2(rr.x1 - 14, rr.cy()), Align::RightCenter, Face::Black, 15, col::kAccent, c.T("Katıl", "Join"));
        if (h.focused) focus_ring(c, rr, 12);
        if (h.clicked) adv_join(c, v, v.ip_rooms[i]);
        y += 50;
      }
    } else {
      const Rect mr = Rect::xywh(x, y, w, 56);
      p.rect_filled(mr, 14, col::kRow);
      const std::string pre = std::string(c.T("Senin adresin:", "Your address:")) + " ";
      const Rect pr = p.text(ImVec2(mr.x0 + 14, mr.cy()), Align::LeftCenter, Face::Bold, 15, col::kSoft, pre);
      p.text(ImVec2(pr.x1, mr.cy()), Align::LeftCenter, Face::Black, 15.5f, col::kText, p.fit(v.my_address, Face::Black, 15.5f, mr.w() - 14 - pr.w() - 110));
      if (button(c, Rect::xywh(mr.x1 - 96, mr.cy() - 19, 86, 38), "copy_ip", v.has_address ? Btn::Nav : Btn::Off, std::nullopt,
                 c.T("Kopyala", "Copy"), 14).clicked) {
        adv_copy(c, v);
      }
      y += 70;
    }
    const Rect er = Rect::xywh(x, y, w, 40);
    const Hit eh = hit(c, er, "port_help");
    paint_icon(p, ImVec2(x + 8, er.y0 + 12), st.show_port_help ? Icon::ChevronUp : Icon::Chevron, 16, col::kText);
    p.text_block(ImVec2(x + 26, er.y0 + 1), c.T("Farklı ağlardan IP ile katılmak (port yönlendirme)", "Joining by IP from other networks (port forwarding)"),
                 Face::Black, 15, col::kText, w - 26, false, 20);
    if (eh.focused) focus_ring(c, er, 8);
    if (eh.clicked) st.show_port_help = !st.show_port_help;
    if (st.show_port_help) p.text_block(ImVec2(x, y + 46), v.port_help, Face::Bold, 14, col::kMuted, w, false, 19);
  }
  // İnternet sunucusu
  const float inet_h = inet_panel_h(c, w, panel_h);   // [KUCUK-3] 300, or down to its content when "Yetişme payı" needs the room
  {
    const Rect sr = Rect::xywh(x0 + cw + gap, top, cw, inet_h);
    panel(c, sr);
    const float x = sr.x0 + kPad;
    p.text(ImVec2(x, sr.y0 + 34), Align::LeftCenter, Face::Display, 24, col::kText, c.T("İnternet sunucusu", "Internet server"));
    const float dh = p.text_block(ImVec2(x, sr.y0 + 56), inet_desc(c), Face::Bold, 15, col::kMuted, w, false, 20);
    float y = sr.y0 + 66 + dh;
    p.text(ImVec2(x, y + 10), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Sunucu adresi", "Server address"));
    y += 26;
    const float bw = 104;
    const FieldResult fr = text_field(c, Rect::xywh(x, y, w - bw - 10, 50), "server", s.server_address, c.T("İnternetten Oyna için", "for Play Online"), 17);
    bool save = fr.submitted;
    if (button(c, Rect::xywh(x + w - bw, y, bw, 50), "adv_inet_save", Btn::Yellow, std::nullopt, c.T("Kaydet", "Save"), 18).clicked) save = true;
    if (save) c.emit(UiActionKind::SaveServerAddress, 0, -1, fr.text);
    y += 62;
    if (button(c, Rect::xywh(x, y, 196, 46), "inet_test", v.test_enabled ? Btn::Outline : Btn::Off, std::nullopt,
               c.T("Bağlantıyı test et", "Test the connection"), 15).clicked) {
      c.emit(UiActionKind::TestInternet);
    }
    if (!v.test_text.empty()) {
      p.circle_filled(ImVec2(x + 212, y + 23), 5, v.test_dot);
      p.text(ImVec2(x + 224, y + 23), Align::LeftCenter, Face::Black, 15, v.test_dot, p.fit(v.test_text, Face::Black, 15, w - 224));
    }
    y += 60;
    p.text(ImVec2(x, y), Align::LeftCenter, Face::Bold, 14, v.saved_col, p.fit(v.saved_line, Face::Bold, 14, w));
  }
  // [KUCUK-2] Yetişme payı: under İnternet sunucusu
  if (panel_h - 12 - inet_h >= cushion_need(c, w, 12.0f)) {
    const Rect cr = Rect::xywh(x0 + cw + gap, top + inet_h + 12, cw, panel_h - 12 - inet_h);
    panel(c, cr);
    const float x = cr.x0 + kPad;
    const bool names = cushion_names_fit(c, w);   // [KUCUK-3]
    p.text(ImVec2(x, cr.y0 + 20), Align::LeftCenter, Face::Black, 15, col::kSoft, p.fit(cushion_label(c, names), Face::Black, 15, w));
    cushion_row(c, Rect::xywh(x, cr.y0 + 30, w, 38), names);
    const float hs = cushion_need(c, w, 13.0f) <= cr.h() ? 13.0f : 12.0f;
    p.text_block(ImVec2(x, cr.y0 + 74), cushion_help(c), Face::Bold, hs, cushion_help_col(c), w, false, hs + 3.0f);   // [3.6 C-PAY-ODA]
  }
  // Teknik seçenekler
  {
    const Rect tr = Rect::xywh(x0 + 2 * (cw + gap), top, cw, panel_h);
    panel(c, tr);
    const float x = tr.x0 + kPad;
    p.text(ImVec2(x, tr.y0 + 34), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Teknik seçenekler", "Technical options"));
    // [CILA2-UI] the "Sürüm" line is reserved at the foot of the panel: when the panel is shorter than its rows (a problem card above
    // the panels), every row height and gap takes the same smaller rhythm (k < 1), so the version (and "Hakkında") never drop out; it
    // used to be drawn only if it fitted (y + 16 < tr.y1). Where the rows fitted before, k = 1 and nothing moves.
    const float rows_h = (v.tex_row ? 24.0f + 60.0f : 0.0f) + (v.excl_row ? 36.0f : 0.0f) + 42.0f + 56.0f + 56.0f + 56.0f;   // the natural rhythm, as below
    const float k = std::min(1.0f, (panel_h - 62.0f - 17.0f) / rows_h);
    const auto k_ = [k](float h) { return h * k; };
    float y = tr.y0 + 62;
    if (!v.tex_row) doku_focus_leaves(c, v.excl_row);   // [3.6 B-DOKU-STANDART]
    if (v.tex_row) {   // [3.6 A-ODA-EKRAN] H-099: the Switch only
      p.text(ImVec2(x, y + 8), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Doku yumuşatma", "Texture smoothing"));
      y += k_(24);
      const int tsel = s.texture_smoothing ? 1 : 0;
      const int tk = segmented(c, Rect::xywh(x, y, w, k_(46)), "tex", {c.T("Kapalı", "Off"), c.T("Açık", "On")}, tsel);
      if (tk >= 0 && tk != tsel) c.emit(UiActionKind::SetTextureSmoothing, tk);
      y += k_(60);
    }
    if (v.excl_row) {
      if (checkbox(c, Rect::xywh(x, y, w, k_(30)), "cb_excl", v.excl_on, c.T("Tam ekranda çözünürlüğü değiştir", "Change the resolution in fullscreen"))) adv_excl(c, v);
      y += k_(36);
    }
    if (checkbox(c, Rect::xywh(x, y, w, k_(30)), "cb_auto", s.auto_battle_menu, c.T("Ağ oyununda menüye kendiliğinden gir", "Open the network menu by itself"))) {
      c.emit(UiActionKind::SetAutoBattleMenu, s.auto_battle_menu ? 0 : 1);
    }
    y += k_(42);
    p.text(ImVec2(x, y + k_(22)), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Ağ bağlantı noktası", "Network port"));
    const FieldResult pf = text_field(c, Rect::xywh(x + w - 110, y, 110, k_(44)), "lobby_port", v.port_value, v.port_hint, 16, 5, false, false, true);
    if (pf.changed) c.emit(UiActionKind::SetLobbyPort, std::atoi(pf.text.c_str()));
    y += k_(56);
    const float hw = (w - 10) / 2;
    if (button(c, Rect::xywh(x, y, hw, k_(44)), "logs", Btn::Outline, std::nullopt, c.T("Günlüğü göster", "Show log"), 14.5f).clicked) st.show_logs = true;
    if (v.stop_lan_row) {
      if (button(c, Rect::xywh(x + hw + 10, y, hw, k_(44)), "stop_lan", v.stop_lan_enabled ? Btn::Danger : Btn::Off, std::nullopt,
                 c.T("LAN sunucusunu kapat", "Stop the LAN server"), 14.5f).clicked &&
          v.stop_lan_enabled) {
        c.emit(UiActionKind::StopLanServer);
      }
    }
    y += k_(56);
    const bool speed_entry = v.speed_row;   // [3.5 HIZ-KAPI] the speed test's entry shares the row
    const float aw = speed_entry ? std::floor((w - 10) * 0.58f) : w;
    if (button(c, Rect::xywh(x, y, aw, k_(44)), "about", Btn::Nav, Icon::Info, c.T("Hakkında ve lisanslar", "About and licences"), 14.5f).clicked) adv_about();
    if (speed_entry && button(c, Rect::xywh(x + aw + 10, y, w - aw - 10, k_(44)), "speed", Btn::Nav, std::nullopt, c.T("Hız denemesi", "Speed test"), 14.5f).clicked)
      c.emit(UiActionKind::SpeedAsk);
    y += k_(56);
    // one line, cut with "…" if it must (the panel keeps exactly this line's room)
    p.text(ImVec2(x, y), Align::LeftTop, Face::Bold, 13.5f, col::kSoft, p.fit(v.version, Face::Bold, 13.5f, w));
  }
  // the save location and the network identity (full width)
  {
    const bool cmp = advanced_strip_compact(c, top);   // [3.6 J-CILA-UI] CILA-UI-8: lines at 14 / 35 / 56, buttons 30 high
    const float sgap = cmp ? kStripCompactGap : 22.0f;
    const Rect br = Rect::xywh(x0, top + panel_h + sgap, body.w(), std::max(cmp ? kStripCompactH : 88.0f, body.y1 - top - panel_h - sgap - 8));
    panel(c, br);
    const float x = br.x0 + kPad;
    const std::string line1 = saves_line(c, v, "   \xC2\xB7   ");
    const std::string& line2 = v.identity_line;
    const float fw = br.w() - 2 * kPad - (v.open_saves ? 150.0f : 0.0f);
    p.text(ImVec2(x, br.y0 + (cmp ? 14.0f : 22.0f)), Align::LeftCenter, Face::Bold, 14, col::kSoft, p.fit(line1, Face::Bold, 14, fw));
    p.text(ImVec2(x, br.y0 + (cmp ? 35.0f : 46.0f)), Align::LeftCenter, Face::Bold, 14, col::kSoft, p.fit(line2, Face::Bold, 14, fw));
    if (v.open_saves && button(c, Rect::xywh(br.x1 - kPad - 130, br.y0 + (cmp ? 5.0f : 12.0f), 130, cmp ? 30.0f : 42.0f), "open_saves", Btn::Nav, std::nullopt,
                               c.T("Klasörü aç", "Open folder"), 14.5f).clicked) {
      c.emit(UiActionKind::OpenFolder, 1);
    }
    const float ly = br.y0 + (cmp ? 56.0f : 72.0f);
    const float bh2 = cmp ? 30.0f : 34.0f;   // the second button (Değiştir / Klasörü aç) beside the third line
    if (v.setup_line) {   // [v3-pub] a v3 build: the Kurulum's files instead of the bios/ folder, and "Değiştir" opens Kurulum again
      p.circle_filled(ImVec2(x + 5, ly), 5, v.files_ok ? col::kGreen : col::kYellow);
      p.text(ImVec2(x + 16, ly), Align::LeftCenter, Face::Bold, 14, v.files_ok ? col::kSoft : col::kText, p.fit(files_line(c, v, "   \xC2\xB7   "), Face::Bold, 14, br.w() - 2 * kPad - 166));
      if (button(c, Rect::xywh(br.x1 - kPad - 130, ly - bh2 / 2, 130, bh2), "open_setup", Btn::Nav, std::nullopt, c.T("Değiştir", "Change"), 14.5f).clicked) {
        c.emit(nav_action(AppState::Setup));
      }
      return;
    }
    // track D: "BIOS: hazır / eksik / hatalı" with the folder (in use, or where the three files go) and its own Klasörü aç
    p.circle_filled(ImVec2(x + 5, ly), 5, v.bios_dot);
    p.text(ImVec2(x + 16, ly), Align::LeftCenter, Face::Bold, 14, v.files_ok ? col::kSoft : col::kText, p.fit(bios_line(c, v, "   \xC2\xB7   "), Face::Bold, 14, fw - 16));
    if (v.open_bios && button(c, Rect::xywh(br.x1 - kPad - 130, ly - bh2 / 2, 130, bh2), "open_bios", Btn::Nav, std::nullopt, c.T("Klasörü aç", "Open folder"), 14.5f).clicked) {
      c.emit(UiActionKind::OpenFolder, 2);
    }
  }
}

}  // namespace blt2::ui::screens
