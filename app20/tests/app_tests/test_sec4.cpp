// app20/tests/app_tests/test_sec4.cpp -- [SEC-4] SEC1-13: server text the UI shows as the server's own words.
// docs/v35/SEC-4.md. Every genuine refusal of our servers (blt2-net lobby*.rs, lansrv) shows as in 3.1: a translated
// row in the reader's language, the others verbatim. Any other text never appears with the server's authority.
#include <string>

#include "app/app_api.h"
#include "test_main.h"

using namespace blt2;
using namespace blt2::app;

TEST(sec4_genuine_server_refusals_are_known) {
  const char* genuine[] = {
      // lobby.rs / lansrv lobby.cpp
      "Oda tasindi: sunucu bir sure durdu.", "Cok sik oda kuruluyor; biraz bekleyip tekrar dene.",
      "Cok sik katilma istegi; biraz bekleyip tekrar dene.", "Cok hizli yaziyorsun; biraz bekle.",
      "Sunucu dolu: oda kurulamiyor.", "Bu baglantidan cok fazla oda/oyuncu var.", "Bu baglantidan cok fazla oyuncu var.",
      "Bu odada mac suruyor.", "Bu oda dolu (8/8)!", "Bos slot kalmadi!", "Sadece oda sahibi (Host) oyunu baslatabilir!",
      "Yetkisiz istek.", "Oda bulunamadi.", "Bu slot odada degil.", "Istek cok uzun.", "Gecersiz istek.", "Yanit cok buyuk.",
      "Sunucu kilit hatasi", "Sunucu hatasi: guvenli rastgele sayi uretilemedi; tekrar dene.",
      // lobby_party.rs
      "Odada yeterli yer yok.", "Mac suruyor; yerel oyuncular mactan sonra eklenir.",
      "Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor.",
      // lobby_bets.rs, lobby_lcap.rs
      "Bahis bu sunucuda kapali.", "Bahis sadece mac suruyorken yapilir.", "Gecersiz bahis.",
      "Seciminiz elendi; bu turda yeniden secilemez.", "Bu sunucu gecikme tavani secimini desteklemiyor.",
      "Gecikme tavanini yalnizca oda sahibi degistirebilir.", "Mac suruyor: tavan mac bitince degistirilebilir.",
      // lobby.rs format!("Oda bulunamadi: {}", 16 chars of the id)
      "Oda bulunamadi: ODA-7", "Oda bulunamadi: 0123456789abcdef",
  };
  for (const char* g : genuine) {
    CHECK(server_reply_known(g));
    const UiText t = server_text_shown(g);
    CHECK(t.tr != "Bir sorun oluştu");
    CHECK_EQ(t.tr, server_reply_text(g).tr);   // exactly what 3.1 showed
    CHECK_EQ(t.en, server_reply_text(g).en);
  }
}

// [TEXT-OYUN-2 TO-R2] the three refusals that named the "mac" show with "oyun" / "game"; the wire keys stay as the servers write them
TEST(text_oyun_2_game_refusals_read_without_mac) {
  struct Case {
    const char* wire;
    const char* tr;
    const char* en;
  } cases[] = {
      {"Bu odada mac suruyor.", "Bu odada oyun sürüyor.", "A game is running in this room."},
      {"Bahis sadece mac suruyorken yapilir.", "Bahis yalnız oyun sürerken yapılır.", "Bets can be placed only while a game is running."},
      {"Mac suruyor: tavan mac bitince degistirilebilir.", "Oyun sürüyor: tavan oyun bitince değiştirilebilir.",
       "A game is running: the cap can be changed when it ends."},
      {"Mac suruyor; yerel oyuncular mactan sonra eklenir.", "Oyun sürüyor; yerel oyuncular oyundan sonra eklenir.",
       "A game is running; local players can be added after it."},
  };
  for (const Case& k : cases) {
    CHECK(server_reply_known(k.wire));
    const UiText t = server_text_shown(k.wire);
    CHECK_EQ(t.tr, std::string(k.tr));
    CHECK_EQ(t.en, std::string(k.en));
    CHECK(t.tr.find("maç") == std::string::npos && t.tr.find("mac") == std::string::npos);
    CHECK(t.en.find("match") == std::string::npos);
    // behind the app's own technical head ("Oda kapandi / room closed: <reply>") the reply part is translated too
    const UiText h = server_reply_text(std::string("Oda kapandi: ") + k.wire);
    CHECK_EQ(h.tr, std::string("Oda kapandi: ") + k.tr);
    CHECK_EQ(h.en, std::string("Oda kapandi: ") + k.en);
  }
}

TEST(sec4_other_server_text_is_replaced) {
  const char* other[] = {
      "Yeni sürüm: http://example.invalid/octoblast.zip adresinden indir!",
      "Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor. Ek",   // a genuine reply with a tail
      "Oda bulunamadi: ",                                                   // nothing after the head
      "Oda bulunamadi: 0123456789abcdefX",                                  // 17 id characters
      "Oda bulunamadi: www.example.invalid",                                // not id characters
      "",
  };
  for (const char* o : other) {
    CHECK(!server_reply_known(o));
    CHECK_EQ(server_text_shown(o).tr, std::string("Bir sorun oluştu"));
    CHECK_EQ(server_text_shown(o).en, std::string("Something went wrong"));
  }
  // the party refusal card quotes only a known reply
  const UiProblem p = make_problem(ProblemCode::PartyRefused, Os::MacOs, "Yeni sürüm: http://example.invalid");
  CHECK(p.action.get(Lang::Tr).find("example.invalid") == std::string::npos);
  CHECK(p.action.get(Lang::En).find("example.invalid") == std::string::npos);
  CHECK(p.action.get(Lang::Tr).find("Odadan çıktın.") != std::string::npos);
  const UiProblem q = make_problem(ProblemCode::PartyRefused, Os::MacOs, "Bu baglantidan cok fazla oyuncu var.");
  CHECK(q.action.get(Lang::Tr).find("“Bu baglantidan cok fazla oyuncu var.”") != std::string::npos);
}
