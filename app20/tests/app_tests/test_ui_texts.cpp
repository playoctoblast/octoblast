// app20/tests/app_tests/test_ui_texts.cpp -- launcher/src/ui.rs tests, ported one-to-one (names kept).
// widescreen_rule and quality_colours test the shared pure rules in ui/ui_input.h (widescreen_frame,
// content_width, rtt_quality), which track B's ui/ uses for the same decisions.
#include <cmath>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

TEST(runner_names_are_ascii_and_short) {
  CHECK_EQ(runner_name("Ayşe", 1), std::string("Ayse"));
  CHECK_EQ(runner_name("Şükrü", 0), std::string("Sukru"));
  CHECK_EQ(runner_name("Çağrı", 0), std::string("Cagri"));
  CHECK_EQ(runner_name("Ömer", 0), std::string("Omer"));
  CHECK_EQ(runner_name("Işık", 0), std::string("Isik"));
  CHECK_EQ(runner_name("İSMAİL ÖZGÜR", 0), std::string("ISMAIL OZG"));
  CHECK_EQ(runner_name("  Ali  Veli ", 0), std::string("Ali Veli"));
  CHECK_EQ(runner_name("Bomber1", 0), std::string("Bomber1"));
  CHECK_EQ(runner_name("😀\"$`", 2), std::string("Bomber3"));
  CHECK_EQ(runner_name("", 0), std::string("Bomber1"));
  CHECK_EQ(runner_name("abcdefghi ğ", 0), std::string("abcdefghi"));
  for (const char* n : {"Ayşe", "Şükrü", "Çağrı", "Ömer", "Işık", "Ğğ Üü", "x\xcc\x81y"}) {
    const std::string r = runner_name(n, 0);
    CHECK(!r.empty() && r.size() <= 10);
    CHECK(std::all_of(r.begin(), r.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; }));
    CHECK(r.front() != ' ' && r.back() != ' ');
  }
}

TEST(genitive_follows_vowel_harmony) {
  CHECK_EQ(tr_genitive("Ali"), std::string("Ali'nin"));
  CHECK_EQ(tr_genitive("Mert"), std::string("Mert'in"));
  CHECK_EQ(tr_genitive("Ahmet"), std::string("Ahmet'in"));
  CHECK_EQ(tr_genitive("Ayşe"), std::string("Ayşe'nin"));
  CHECK_EQ(tr_genitive("Okan"), std::string("Okan'ın"));
  CHECK_EQ(tr_genitive("Burak"), std::string("Burak'ın"));
  CHECK_EQ(tr_genitive("Oğuz"), std::string("Oğuz'un"));
  CHECK_EQ(tr_genitive("Türkü"), std::string("Türkü'nün"));
  CHECK_EQ(tr_genitive("Bomber1"), std::string("Bomber1'in"));
  CHECK_EQ(tr_genitive("Bomber2"), std::string("Bomber2'nin"));
  CHECK_EQ(tr_genitive("Bomber6"), std::string("Bomber6'nın"));
  CHECK_EQ(tr_genitive("Bomber9"), std::string("Bomber9'un"));
  CHECK_EQ(auto_room_name(Lang::Tr, "Ali"), std::string("Ali'nin odası"));
  CHECK_EQ(auto_room_name(Lang::En, "Ali"), std::string("Ali's room"));
  CHECK_EQ(auto_room_name(Lang::Tr, "xyz"), std::string("Oda: xyz"));
}

TEST(lobby_messages_map_to_problems) {
  CHECK(problem_from_lobby_message("Bu oda dolu (8/8)!") == ProblemCode::RoomFull);
  CHECK(problem_from_lobby_message("Bos slot kalmadi!") == ProblemCode::RoomFull);
  CHECK(problem_from_lobby_message("Bu odada mac suruyor.") == ProblemCode::RoomInGame);
  CHECK(problem_from_lobby_message("Oda bulunamadi: ODA-001") == ProblemCode::RoomClosed);
  CHECK(problem_from_lobby_message("Yetkisiz istek.") == ProblemCode::ConnectionLost);
  CHECK(problem_from_lobby_message("Sunucu dolu: oda kurulamiyor.") == ProblemCode::ServerFull);
  CHECK(problem_from_lobby_message("??") == ProblemCode::Other);
  // [v3 app polish, V3P-8] the v3 server's rate refusals, verbatim from net/blt2-net/src/lobby.rs
  CHECK(problem_from_lobby_message("Cok sik oda kuruluyor; biraz bekleyip tekrar dene.") == ProblemCode::RateLimited);
  CHECK(problem_from_lobby_message("Cok sik katilma istegi; biraz bekleyip tekrar dene.") == ProblemCode::RateLimited);
  CHECK(problem_from_lobby_message("Cok hizli yaziyorsun; biraz bekle.") == ProblemCode::RateLimited);
  const ProblemCode all[] = {ProblemCode::LocalNetwork, ProblemCode::Firewall,        ProblemCode::RoomFull,     ProblemCode::RoomInGame,
                             ProblemCode::RoomClosed,   ProblemCode::ConnectionLost,  ProblemCode::HostUnreachable,
                             ProblemCode::NoOpenRoom,   ProblemCode::OldVersion,      ProblemCode::PortInUse,    ProblemCode::FilesMissing,
                             ProblemCode::LaunchFailed, ProblemCode::ServerFull,      ProblemCode::InternetDown, ProblemCode::InternetNotReady,
                             ProblemCode::BuildMismatch, ProblemCode::Crashed,        ProblemCode::Other,        ProblemCode::RateLimited};
  for (ProblemCode p : all) {
    CHECK(problem_from_code(problem_code(p)) == std::optional<ProblemCode>(p));
    for (Os os : {Os::MacOs, Os::Windows, Os::Linux, Os::Switch}) {
      const UiProblem u = make_problem(p, os, "x");
      CHECK(!u.title.get(Lang::Tr).empty() && !u.action.get(Lang::En).empty());
    }
  }
}

// [CARDS170, owner ruling 170] no card tells the player to download the game; FilesMissing, LaunchFailed and Crashed
// all send them back to whoever first sent it (BuildMismatch has its own longer wording, checked loosely).
TEST(cards170_no_card_says_download_the_game) {
  const std::string tr_tail = "Oyunu size ilk gönderen kişiden yeniden isteyip onu açın. Başka bir yerden ya da başkasının paylaştığı bir bağlantıdan indirmeyin.";
  const std::string en_tail = "Ask the person who first sent you the game for it again and open that copy. Do not download it from anywhere else or from a link someone else shares.";
  for (Os os : {Os::MacOs, Os::Windows, Os::Linux, Os::Switch}) {
    const UiProblem fm = make_problem(ProblemCode::FilesMissing, os, "x");
    CHECK_EQ(fm.action.get(Lang::Tr), tr_tail);
    CHECK_EQ(fm.action.get(Lang::En), en_tail);
    for (ProblemCode c : {ProblemCode::LaunchFailed, ProblemCode::Crashed}) {
      const UiProblem u = make_problem(c, os, "x");
      CHECK_EQ(u.action.get(Lang::Tr), std::string("Tekrar deneyin; olmazsa ") + char(tr_tail[0] + 32) + tr_tail.substr(1));
      CHECK_EQ(u.action.get(Lang::En), std::string("Try again; if it still fails, ") + char(en_tail[0] + 32) + en_tail.substr(1));
    }
    for (ProblemCode c : {ProblemCode::LaunchFailed, ProblemCode::Crashed, ProblemCode::FilesMissing, ProblemCode::BuildMismatch}) {
      const UiProblem u = make_problem(c, os, "x");
      CHECK(u.action.get(Lang::Tr).find("yeniden indirin") == std::string::npos);
      CHECK(u.action.get(Lang::En).find("download the game again") == std::string::npos);
    }
  }
}

TEST(widescreen_rule) {
  UiScaleFrame f = widescreen_frame(1280.0f, 800.0f);
  CHECK_EQ(f.scale, 1.0f);
  CHECK(!f.narrow && !f.compact);
  f = widescreen_frame(1920.0f, 1080.0f);
  CHECK(std::abs(f.scale - 1.35f) < 1e-4f && std::abs(f.w - 1422.2f) < 0.5f && !f.narrow);
  f = widescreen_frame(2560.0f, 1440.0f);
  CHECK(std::abs(f.scale - 1.8f) < 1e-4f);
  f = widescreen_frame(3440.0f, 1440.0f);
  CHECK(std::abs(f.scale - 1.8f) < 1e-4f);
  CHECK(std::abs(content_width(f.w, f) - 1520.0f) < 0.5f);   // 1600 minus the gutters
  f = widescreen_frame(1366.0f, 690.0f);
  CHECK_EQ(f.scale, 1.0f);
  CHECK(f.compact && !f.narrow);
  f = widescreen_frame(960.0f, 720.0f);
  CHECK(f.narrow && f.compact);
  CHECK_EQ(widescreen_frame(5000.0f, 4000.0f).scale, 2.0f);
}

TEST(quality_colours) {
  CHECK(rtt_quality(3.0f) == RttQuality::Good);
  CHECK(rtt_quality(120.0f) == RttQuality::Fair);
  CHECK(rtt_quality(400.0f) == RttQuality::Poor);
  CHECK(rtt_quality(-1.0f) == RttQuality::Unknown);
}

// ---- U3 additions: platform variants and chat lines ----

TEST(u3_problem_variants_per_platform) {
  const UiProblem mac = make_problem(ProblemCode::LocalNetwork, Os::MacOs, "d");
  CHECK_EQ(mac.title.get(Lang::Tr), std::string("Yerel ağa erişim izni yok"));
  CHECK_EQ(mac.steps.size(), static_cast<size_t>(4));
  CHECK(mac.fix == FixKind::OpenLocalNetworkSettings);
  CHECK_EQ(mac.fix_label.get(Lang::Tr), std::string("Ayarları Aç"));
  const UiProblem win = make_problem(ProblemCode::LocalNetwork, Os::Windows, "d");
  CHECK(win.fix == FixKind::OpenFirewallSettings);
  CHECK(win.title.get(Lang::En).find("Windows Firewall") != std::string::npos);
  CHECK(make_problem(ProblemCode::Firewall, Os::Windows, "").fix == FixKind::OpenFirewallSettings);
  const UiProblem lin = make_problem(ProblemCode::LocalNetwork, Os::Linux, "d");
  CHECK(lin.fix == FixKind::None && lin.action.get(Lang::Tr).find(std::to_string(kDefaultLobbyPort)) != std::string::npos);
  const UiProblem bm = make_problem(ProblemCode::BuildMismatch, Os::MacOs, "x", "16c20ed7");
  CHECK(bm.detail_always_visible);
  CHECK_EQ(bm.own_identity, std::string("16c20ed7"));
  NetError e;
  e.hint = NetHint::LocalNetwork;
  CHECK(net_problem(e, true) == ProblemCode::LocalNetwork);
  e.hint = NetHint::Refused;
  CHECK(net_problem(e, true) == ProblemCode::ConnectionLost);
  CHECK(net_problem(e, false) == ProblemCode::HostUnreachable);
}

TEST(u3_chat_lines_are_rewritten) {
  const std::vector<std::pair<std::string, int>> names = {{"Ali", 0}, {"Veli", 3}};
  UiChatLine l = parse_chat_line("[Sistem] Veli odaya katildi (Slot 3).", names);
  CHECK(l.system);
  CHECK_EQ(l.text.get(Lang::Tr), std::string("Veli odaya katıldı."));
  CHECK_EQ(l.text.get(Lang::En), std::string("Veli joined the room."));
  l = parse_chat_line("[Sistem] Ali odadan ayrildi.", names);
  CHECK_EQ(l.text.get(Lang::Tr), std::string("Ali odadan ayrıldı."));
  l = parse_chat_line("[Sistem] 'ODA-001' odasi Ali tarafindan kuruldu.", names);
  CHECK(l.text.get(Lang::Tr).rfind("Oda kuruldu.", 0) == 0);
  l = parse_chat_line("[Sistem] Mac bitti, oda tekrar hazir.", names);
  CHECK_EQ(l.text.get(Lang::Tr), std::string("Oyun bitti, oda tekrar hazır."));
  l = parse_chat_line("Veli: selam: naber", names);
  CHECK(!l.system);
  CHECK_EQ(l.author, std::string("Veli"));
  CHECK_EQ(l.slot, 3);
  CHECK_EQ(l.text.get(Lang::En), std::string("selam: naber"));
  l = parse_chat_line("garip satir", names);
  CHECK(!l.system && l.author.empty() && l.text.get(Lang::Tr) == "garip satir");
}
