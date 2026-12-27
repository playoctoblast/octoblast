// app20/host/switch/ldn/ldn_cards.cpp -- see ldn_cards.h. Every string here is the owner's final text (PLAN 8.1 ruling 139:
// docs/release/ldn_metin_onay/final_metinler.json t14..t29; docs/v31/w1_LDN7T.md); test_ldn checks them byte for byte.
// The "[3.5 LDN-KART]" ones (LK-1..LK-8) were approved by the owner on 6 Dec 2026 (informal "sen" voice, "oyun" never "maç");
// the seven cards of 3.1 (Identity, Full, JoinFailed, CreateFailed, Mitm, SignalLost, Other) moved to the same "sen" voice on
// that day (3.6 LK-TEXT-APPROVAL; same meaning, the English is unchanged).
#include "ldn_cards.h"

namespace blt2::switch_host::ldn {

namespace {
struct CardName {
  Card c;
  const char* n;
};
constexpr CardName kCards[] = {{Card::Identity, "identity"},     {Card::Lost, "lost"},
                               {Card::Full, "full"},             {Card::JoinFailed, "join_failed"},
                               {Card::CreateFailed, "create_failed"}, {Card::Mitm, "mitm"},
                               {Card::Controllers, "controllers"}};
struct LostName {
  LostWhy w;
  const char* n;
};
constexpr LostName kLost[] = {{LostWhy::HostClosed, "host_closed"}, {LostWhy::HostSlept, "host_slept"},
                              {LostWhy::SignalLost, "signal_lost"}, {LostWhy::ThisConsole, "this_console"},
                              {LostWhy::Other, "other"}};
}  // namespace

const char* card_name(Card c) {
  for (const auto& k : kCards) {
    if (k.c == c) return k.n;
  }
  return "?";
}

const char* lost_name(LostWhy w) {
  for (const auto& k : kLost) {
    if (k.w == w) return k.n;
  }
  return "?";
}

bool card_from_name(const std::string& s, Card* c) {
  for (const auto& k : kCards) {
    if (s == k.n) {
      if (c) *c = k.c;
      return true;
    }
  }
  return false;
}

bool lost_from_name(const std::string& s, LostWhy* w) {
  for (const auto& k : kLost) {
    if (s == k.n) {
      if (w) *w = k.w;
      return true;
    }
  }
  return false;
}

UiProblem make_card(Card c, LostWhy why, const std::string& detail) {
  UiProblem p;
  p.detail = detail;
  switch (c) {
    case Card::Identity:
      p.code = ProblemCode::Other;
      p.title = UiText("Lokal oyun kullanılamıyor!", "Local play is not available!");
      p.action = UiText("Lokal oyun için Octoblast'ı ana menü simgesinden aç.",
                        "To use local play rooms, start Octoblast from its HOME menu icon.");
      break;
    case Card::Lost:
      p.code = ProblemCode::ConnectionLost;
      p.title = UiText("Lokal oyun bağlantısı koptu!", "The local play connection was lost!");
      switch (why) {
        case LostWhy::HostClosed:   // [3.5 LDN-KART] LK-1 title, LK-2 action
          p.title = UiText("Odayı kuran konsol ayrıldı", "The console that created the room left");
          p.action = UiText("Oda kapandı. Listeden başka bir oda seç ya da kendi odanı kur.",
                            "The room is closed. Pick another room from the list or create your own.");
          break;
        case LostWhy::HostSlept:    // [3.5 LDN-KART] LK-1 title, LK-3 action
          p.title = UiText("Odayı kuran konsol ayrıldı", "The console that created the room left");
          p.action = UiText("Konsol uyumuş ya da oyunu kapatmış olabilir. Geri gelince odası listede yeniden görünür.",
                            "It may have gone to sleep or closed the game. Its room shows up in the list again once it is back.");
          break;
        case LostWhy::SignalLost:
          p.action = UiText("Sinyal kesildi. Konsolları birbirine yaklaştırıp listeden yeniden katıl.",
                            "The signal was lost. Move the consoles closer together and join again from the list.");
          break;
        case LostWhy::ThisConsole:  // [3.5 LDN-KART] LK-4 title, LK-5 action
          p.title = UiText("Bu konsol oyundan düştü", "This console dropped from the game");
          p.action = UiText("Bu konsol uykuya geçmiş ya da HOME'a basılmış olabilir. Listeden yeniden katıl.",
                            "This console may have gone to sleep or HOME may have been pressed. Join again from the list.");
          break;
        case LostWhy::Other:
          p.action = UiText("Lokal oyun ağı kapandı. Listeden yeniden katıl.", "The local play network closed. Join again from the list.");
          break;
      }
      break;
    case Card::Full:
      p.code = ProblemCode::RoomFull;
      p.title = UiText("Lokal oyun odası dolu (8/8)", "The local play room is full (8/8)");
      p.action = UiText("Bir lokal oyun odasına en çok 8 konsol katılabilir. Başka bir oda seç ya da kendi odanı kur.",
                        "At most 8 consoles can join one local play room. Pick another room or create your own.");
      break;
    case Card::JoinFailed:
      p.code = ProblemCode::HostUnreachable;
      p.title = UiText("Lokal oyun odasına bağlanılamadı", "Could not join the local play room");
      p.action = UiText("Odayı kuran konsol açık ve yakında olmalı. Listeden tekrar dene.",
                        "The host console must be on and nearby. Try again from the list.");
      break;
    case Card::CreateFailed:
      p.code = ProblemCode::Other;
      p.title = UiText("Lokal oyun odası kurulamadı", "Could not create the local play room");
      p.action = UiText("Tekrar dene. Olmazsa oyunu kapatıp ana menü simgesinden yeniden aç.",
                        "Try again. If it still fails, close the game and start it again from its HOME menu icon.");
      break;
    case Card::Controllers:   // [3.5 LDN-KART] LK-6 title, LK-7 action; the "2" is the record's (KONSOL-31F-B)
      p.code = ProblemCode::Other;
      p.title = UiText("Lokal oyun için çok fazla kablosuz kumanda var", "Too many wireless controllers for local play");
      p.action = UiText("Lokal oyunda her konsola en çok 2 kablosuz kumanda bağlanabilir. Bağlı kumanda sayısını 2'ye indirip "
                        "tekrar dene. Kumandaları lokal oyuna girmeden önce eşleştir.",
                        "Local play allows at most 2 wireless controllers per console. Bring the number of connected controllers "
                        "down to 2 and try again. Pair controllers before you enter local play.");
      break;
    case Card::Mitm:
      p.code = ProblemCode::Other;
      p.title = UiText("ldn_mitm açık görünüyor", "ldn_mitm looks active");
      p.action = UiText("Lokal oyun odaları ldn_mitm ile çalışmaz. ldn_mitm'i kapatıp konsolu yeniden başlat.",
                        "Local play rooms do not work with ldn_mitm. Turn ldn_mitm off and restart the console.");
      break;
  }
  return p;
}

}  // namespace blt2::switch_host::ldn
