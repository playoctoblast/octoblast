// app20/app/problems.cpp -- the Sorun card texts, problem classification, chat lines (owner: track C).
//
// Texts are launcher/src/ui.rs Problem::{title, action, steps, fix} VERBATIM, with the per-platform
// variants chosen by `Os` instead of cfg!(). U3 additions: Firewall (the Windows variant of LocalNetwork as
// its own code, same texts) and Crashed (the crash-marker card, U3_PLAN 2.1). PartyNotReady is gone (one
// binary: party mode is always there).
#include "app/app_api.h"
#include "app/lobby_chan_client.h"
#include "app/strings.h"

namespace blt2::app {

namespace {

struct ProblemName {
  ProblemCode code;
  const char* name;
};

constexpr ProblemName kNames[] = {
    {ProblemCode::LocalNetwork, "local_network"},
    {ProblemCode::Firewall, "firewall"},
    {ProblemCode::RoomFull, "room_full"},
    {ProblemCode::RoomInGame, "room_in_game"},
    {ProblemCode::RoomClosed, "room_closed"},
    {ProblemCode::ConnectionLost, "connection_lost"},
    {ProblemCode::HostUnreachable, "host_unreachable"},
    {ProblemCode::NoOpenRoom, "no_open_room"},
    {ProblemCode::OldVersion, "old_version"},
    {ProblemCode::PortInUse, "port_in_use"},
    {ProblemCode::FilesMissing, "files_missing"},
    {ProblemCode::LaunchFailed, "launch_failed"},
    {ProblemCode::ServerFull, "server_full"},
    {ProblemCode::InternetDown, "internet_down"},
    {ProblemCode::InternetNotReady, "internet_not_ready"},
    {ProblemCode::BuildMismatch, "build_mismatch"},
    {ProblemCode::Crashed, "crashed"},
    {ProblemCode::Other, "other"},
    {ProblemCode::BiosMissing, "bios_missing"},   // [track D]
    {ProblemCode::BiosInvalid, "bios_invalid"},
    {ProblemCode::PartyRefused, "party_refused"},   // [v22-party]
    {ProblemCode::RendererStopped, "renderer_stopped"},   // [SW-2D S2]
    {ProblemCode::RateLimited, "rate_limited"},           // [v3 app polish, V3P-8]
    {ProblemCode::ServerOld, "server_old"},               // [SEC-2]
    {ProblemCode::ServerKeyChanged, "server_key_changed"},
    {ProblemCode::ServerUnverified, "server_unverified"},
    {ProblemCode::RoomCodeWrong, "room_code_wrong"},               // [3.5 SEC-8]
    {ProblemCode::RoomCodeThrottled, "room_code_throttled"},
    {ProblemCode::Kicked, "kicked"},
    {ProblemCode::SpeedGate, "speed_gate"},   // [3.5 HIZ-KAPI]
    {ProblemCode::KickBanned, "kick_banned"},   // [3.5 ODA-AT]
};

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

bool contains(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

bool starts_with(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool ends_with(const std::string& s, const std::string& p) {
  return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

UiText firewall_title() {
  return UiText("Windows Güvenlik Duvarı bağlantıyı engelliyor olabilir", "Windows Firewall may be blocking the connection");
}
UiText firewall_action() {
  if (kPublicBrand) {   // [v3 polish 1] the app's own name (also the exe's FileDescription: cmake/windows/blt2.rc)
    const std::string n = kAppTitle;
    return UiText("Windows Güvenlik Duvarı > \"Bir uygulamaya izin ver\" bölümünde " + n + " için \"Özel\" ağa izin verin.",
                  "In Windows Firewall > \"Allow an app\", allow " + n + " on \"Private\" networks.");
  }
  return UiText(
      "Windows Güvenlik Duvarı > \"Bir uygulamaya izin ver\" bölümünde Bomberman Land Touch! 2 için \"Özel\" ağa izin verin.",
      "In Windows Firewall > \"Allow an app\", allow Bomberman Land Touch! 2 on \"Private\" networks.");
}

}  // namespace

const char* problem_code(ProblemCode p) {
  for (const auto& n : kNames) {
    if (n.code == p) return n.name;
  }
  return "other";
}

std::optional<ProblemCode> problem_from_code(const std::string& code) {
  std::string c = code;
  while (!c.empty() && (c.back() == ' ' || c.back() == '\t' || c.back() == '\n' || c.back() == '\r')) c.pop_back();
  while (!c.empty() && (c.front() == ' ' || c.front() == '\t')) c.erase(0, 1);
  for (const auto& n : kNames) {
    if (c == n.name) return n.code;
  }
  return std::nullopt;
}

ProblemCode problem_from_lobby_message(const std::string& message) {
  // [SEC-2] the lobby channel's own refusals (app/lobby_chan_client.h), exact texts
  if (message == kChanMsgOldServer) return ProblemCode::ServerOld;
  if (message == kChanMsgKeyChanged) return ProblemCode::ServerKeyChanged;
  if (message == kChanMsgUnverified) return ProblemCode::ServerUnverified;
  const std::string l = lower_ascii(message);
  // [v3 app polish, V3P-8] the v3 server's rate refusals ("Cok sik oda kuruluyor ...", "Cok sik katilma istegi ...",
  // "Cok hizli yaziyorsun ..."); a 2.x server never sends them
  if (contains(l, "cok sik") || contains(l, "cok hizli")) return ProblemCode::RateLimited;
  if (contains(l, "sunucu dolu")) return ProblemCode::ServerFull;
  if (contains(l, "dolu") || contains(l, "bos slot kalmadi")) return ProblemCode::RoomFull;
  if (contains(l, "mac suruyor")) return ProblemCode::RoomInGame;
  if (contains(l, "bulunamadi")) return ProblemCode::RoomClosed;
  if (contains(l, "yetkisiz") || contains(l, "slot odada degil")) return ProblemCode::ConnectionLost;
  return ProblemCode::Other;
}

ProblemCode problem_from_lobby_error(const std::string& message, const std::optional<std::string>& code) {
  if (code) {   // [SEC-8] the server's own codes (net/blt2-net proto/lobby.rs ROOM_CODE, ROOM_CODE_RATE, KICKED)
    if (*code == "ROOM_CODE") return ProblemCode::RoomCodeWrong;
    if (*code == "ROOM_CODE_RATE") return ProblemCode::RoomCodeThrottled;
    if (*code == "KICKED") return ProblemCode::Kicked;
    if (*code == "KICK_BANNED") return ProblemCode::KickBanned;   // [3.5 ODA-AT] ruling 254
    if (*code == "SPEED_GATE") return ProblemCode::SpeedGate;   // [3.5 HIZ-KAPI] net/blt2-net lobby_speed.rs
  }
  return problem_from_lobby_message(message);
}

ProblemCode net_problem(const NetError& e, bool in_session) {
  if (e.hint == NetHint::LocalNetwork) return ProblemCode::LocalNetwork;   // make_problem picks the Windows texts
  return in_session ? ProblemCode::ConnectionLost : ProblemCode::HostUnreachable;
}

ProblemCode launch_problem(const std::string& session_error) {
  return contains(session_error, "bulunamadi") ? ProblemCode::FilesMissing : ProblemCode::LaunchFailed;
}

UiProblem make_problem(ProblemCode code, Os os, const std::string& detail, const std::string& own_identity,
                       const std::string& room_identity) {
  UiProblem p;
  p.code = code;
  p.detail = detail;
  p.own_identity = own_identity;
  p.room_identity = room_identity;
  const bool windows = os == Os::Windows;
  const bool macos = os == Os::MacOs;
  const bool ios = os == Os::IOS;
  switch (code) {
    case ProblemCode::LocalNetwork:
      if (windows) {
        p.title = firewall_title();
        p.action = firewall_action();
        p.fix = FixKind::OpenFirewallSettings;
      } else if (macos) {
        p.title = UiText("Yerel ağa erişim izni yok", "No permission to use the local network");
        p.action = UiText(
            "Odaları görmek için oyuna yerel ağ izni vermelisin. İzni açınca oyunu yeniden başlatman gerekmez; liste kendiliğinden dolar.",
            "Give the game local network access to see the rooms. No restart is needed once it is on; the list fills by itself.");
        p.steps = {UiText("Sistem Ayarları", "System Settings"), UiText("Gizlilik ve Güvenlik", "Privacy & Security"),
                   UiText("Yerel Ağ", "Local Network"), UiText::same(kAppTitle)};
        p.fix = FixKind::OpenLocalNetworkSettings;
      } else if (ios) {   // [3.7 Q-IOS2] iOS never tells an app the answer to its question: "may be"
        p.title = UiText("Yerel ağ izni kapalı olabilir", "Local network access may be off");
        p.action = UiText(
            "Aynı Wi-Fi'daki odaları görmek ve oda kurmak için Ayarlar'da Yerel Ağ iznini aç. İnternetten Oyna bu izin olmadan da çalışır.",
            "To see rooms on the same Wi-Fi and to create one, turn on Local Network in Settings. Play Online works without it.");
        p.steps = {UiText::same(kAppTitle), UiText("Yerel Ağ", "Local Network")};   // the button opens the app's own page; three chips are too wide for a phone
        p.fix = FixKind::OpenLocalNetworkSettings;
      } else {
        p.title = UiText("Yerel ağa erişilemiyor", "Cannot reach the local network");
        const std::string port = std::to_string(kDefaultLobbyPort);
        p.action = UiText("Güvenlik duvarında TCP ve UDP " + port + " bağlantı noktasına izin verin" + (kLiveChannel ? "." : " (TEST sürümü)."),
                          "Allow TCP and UDP port " + port + " in your firewall" + (kLiveChannel ? "." : " (TEST build)."));
      }
      break;
    case ProblemCode::Firewall:
      p.title = firewall_title();
      p.action = firewall_action();
      p.fix = windows ? FixKind::OpenFirewallSettings : FixKind::None;
      break;
    case ProblemCode::RoomFull:
      p.title = UiText("Oda dolu (8/8)", "The room is full (8/8)");
      p.action = UiText("Başka bir oda seçin ya da kendi odanızı kurun.", "Pick another room or create your own.");
      break;
    case ProblemCode::RoomInGame:
      p.title = UiText("Bu odada oyun başladı", "A game is already running in this room");
      p.action = UiText("Oyun bitince tekrar deneyin ya da başka bir oda seçin.", "Try again when the game ends, or pick another room.");
      break;
    case ProblemCode::RoomClosed:
      p.title = UiText("Oda kapandı", "The room was closed");
      p.action = UiText("Listeden başka bir oda seçin ya da kendi odanızı kurun.", "Pick another room from the list or create your own.");
      break;
    case ProblemCode::ConnectionLost:
      p.title = UiText("Bağlantı koptu", "Connection lost");
      p.action = UiText("Odayı kuran cihaz açık ve aynı ağda olmalı. Odaya yeniden katılın.",   // polish 2: "cihaz", not "bilgisayar"
                        "The host's device must be on and on the same network. Join the room again.");
      break;
    case ProblemCode::HostUnreachable:
      p.title = UiText("Bu adrese ulaşılamadı", "Cannot reach this address");
      p.action = UiText("Adresi kontrol edin ve odayı kuran kişinin \"Oda Kur\"a bastığından emin olun.",
                        "Check the address and make sure the host pressed \"Create Room\".");
      break;
    case ProblemCode::NoOpenRoom:
      p.title = UiText("Bu adreste açık oda yok", "No open room at this address");
      p.action = UiText("Odayı kuracak kişiden \"LAN'da Oyna > Oda Kur\"a basmasını isteyin.",
                        "Ask the host to press \"Play on LAN > Create Room\".");
      break;
    case ProblemCode::OldVersion:
      p.title = UiText("Bu oda oyunun farklı bir sürümüyle kurulmuş", "This room was created with a different version of the game");
      p.action = UiText("İki cihazda da oyunun aynı sürümünü kullanın.", "Use the same version of the game on both devices.");
      p.version_refusal = true;   // [3.5 SURUM-BILDIRIM]
      break;
    case ProblemCode::PortInUse:
      p.title = UiText("Oda kurulamadı: bağlantı noktası kullanımda", "Cannot create a room: the network port is in use");
      p.action = UiText("Oyunun başka bir kopyası açıksa kapatıp tekrar deneyin.",
                        "If another copy of the game is open, close it and try again.");
      break;
    case ProblemCode::FilesMissing:
      p.title = UiText("Oyun dosyaları eksik", "Game files are missing");
      // [SEC-7, SEC1-13] no "download it again" from anywhere: the player gets the game again from whoever first sent it
      p.action = UiText("Oyunu size ilk gönderen kişiden yeniden isteyip onu açın. Başka bir yerden ya da başkasının paylaştığı bir bağlantıdan indirmeyin.",
                        "Ask the person who first sent you the game for it again and open that copy. Do not download it from anywhere else or from a link someone else shares.");
      break;
    case ProblemCode::LaunchFailed:
      p.title = UiText("Oyun açılamadı", "The game could not start");
      p.action = UiText("Tekrar deneyin; olmazsa oyunu size ilk gönderen kişiden yeniden isteyip onu açın. Başka bir yerden ya da başkasının paylaştığı bir bağlantıdan indirmeyin.",
                        "Try again; if it still fails, ask the person who first sent you the game for it again and open that copy. Do not download it from anywhere else or from a link someone else shares.");
      break;
    case ProblemCode::ServerFull:
      p.title = UiText("Sunucu dolu", "The server is full");
      p.action = UiText("Biraz sonra tekrar deneyin.", "Try again in a moment.");
      break;
    case ProblemCode::InternetDown:
      p.title = UiText("İnternet sunucusuna şu an ulaşılamıyor", "The internet server cannot be reached right now");
      p.action = UiText(
          "İnternet bağlantınızı kontrol edip biraz sonra tekrar deneyin. Sunucu değiştiyse \"Adresi değiştir\" ile yeni adresi girin.",
          "Check your internet connection and try again in a moment. If the server changed, use \"Change address\" to enter the new one.");
      break;
    case ProblemCode::InternetNotReady:
      p.title = UiText("Sunucu adresi girilmedi", "No server address yet");
      p.action = UiText("Arkadaşınızdan aldığınız sunucu adresini \"İnternetten Oyna\" ekranında yazıp Kaydet'e basın.",
                        "Type the server address your friend gave you on the \"Play Online\" screen and press Save.");
      break;
    case ProblemCode::BuildMismatch:   // [E-FREEBIOS] PROPOSAL: the BIOS sentence is gone (FreeBIOS for everyone)
      p.title = UiText("Sunucu bu oyunu odaya almadı: sürümler farklı",
                       "The server did not let this game into the room: different versions");
      p.action = UiText(
          kLiveChannel
              ? "Odadaki herkes aynı sürümü kullanmalı. Aşağıdaki kimliği odadakilerle karşılaştırın (Ayarlar > Gelişmiş); farklıysa oyunu size ilk gönderen kişiden yeniden isteyin (başka bir yerden indirmeyin), sonra odaya yeniden katılın. Bu oyun penceresi ağa bağlanmaz; kapatabilirsiniz."
              : "Odadaki herkes aynı TEST sürümünü kullanmalı. Aşağıdaki kimliği odadakilerle karşılaştırın (Ayarlar > Gelişmiş); farklıysa TEST sürümünü size gönderen kişiden yeniden isteyin (başka bir yerden indirmeyin), sonra odaya yeniden katılın. Bu oyun penceresi ağa bağlanmaz; kapatabilirsiniz.",
          kLiveChannel
              ? "Everyone in the room must use the same version. Compare the identity below with the others (Settings > Advanced); if it differs, ask the person who first sent you the game for it again (do not download it from anywhere else), then join the room again. This game window stays offline; you can close it."
              : "Everyone in the room must use the same TEST build. Compare the identity below with the others (Settings > Advanced); if it differs, ask the person who sent you the TEST build for it again (do not download it from anywhere else), then join the room again. This game window stays offline; you can close it.");
      p.detail_always_visible = true;
      p.version_refusal = true;   // [3.5 SURUM-BILDIRIM]
      break;
    case ProblemCode::Crashed:   // U3: crash marker found at start (no separate game window any more)
      p.title = UiText("Oyun beklenmedik şekilde kapandı", "The game closed unexpectedly");
      p.action = UiText("Tekrar deneyin; olmazsa oyunu size ilk gönderen kişiden yeniden isteyip onu açın. Başka bir yerden ya da başkasının paylaştığı bir bağlantıdan indirmeyin.",
                        "Try again; if it still fails, ask the person who first sent you the game for it again and open that copy. Do not download it from anywhere else or from a link someone else shares.");
      break;
    case ProblemCode::RateLimited:   // [v3 app polish, V3P-8] `detail` is the server's own sentence (under "Ayrıntı")
      p.title = UiText("Sunucu biraz beklemeni istiyor", "The server asks you to wait a moment");
      p.action = UiText("Kısa sürede çok fazla oda kurma ya da katılma isteği gitti. Birkaç saniye bekleyip tekrar dene.",
                        "Too many requests to create or join a room in a short time. Wait a few seconds and try again.");
      break;
    case ProblemCode::Other:
      p.title = UiText("Bir sorun oluştu", "Something went wrong");
      p.action = UiText("Tekrar deneyin.", "Try again.");
      break;
    case ProblemCode::PartyRefused: {   // [v22-party] V22 online party: `detail` is the server's own text (ASCII Turkish)
      p.title = UiText("Yerel oyuncular odaya alınamadı", "Your local players could not join the room");
      // [v3-r-app] a known v3 reply (server_reply_text) in the reader's language; any other text as the server wrote it
      // [SEC-4 SEC1-13] only a known reply is quoted as the server's: other text is never shown with the server's
      // authority (a fake-update lure); the card then keeps its own sentences and the detail line its generic one
      if (server_reply_known(detail)) {
        const UiText reply = server_reply_text(detail);
        p.action = UiText("Sunucunun cevabı: “" + reply.tr + "” Odadan çıktın. Başka bir oda seç ya da yerel oyuncular olmadan katıl.",
                          "The server said: “" + reply.en + "” You left the room. Pick another room or join without your local players.");
      } else {
        p.action = UiText("Odadan çıktın. Başka bir oda seç ya da yerel oyuncular olmadan katıl.",
                          "You left the room. Pick another room or join without your local players.");
      }
      break;
    }
    case ProblemCode::RendererStopped:   // [SW-2D S2] the GL renderer's capture tripwire: `detail` is the core's message
      p.title = UiText("Oyun durduruldu: görüntü çizici bu sahneyi desteklemiyor",
                       "The game was stopped: the graphics renderer does not support this scene");
      p.action = UiText(
          "Oyun, GPU görüntü çizicisinin desteklemediği bir ekran özelliği (ekran yakalama) kullandı. Herkeste aynı "
          "kalması için oyun hemen durduruldu ve odadan çıktın. Lütfen bunu \"Ayrıntı\" satırıyla birlikte bildir.",
          "The game used a screen feature the GPU renderer does not support (display capture). To keep play the same "
          "for everyone, the game was stopped at once and you left the room. Please report this with the \"Details\" line.");
      break;
    // [SEC-2] the B2L/3 lobby channel (app/lobby_chan_client.h; docs/v35/SEC-2.md lists these texts for the owner)
    case ProblemCode::ServerOld:
      p.title = UiText("Sunucu oyunun eski sürümünü kullanıyor", "The server runs an older version of the game");
      p.action = UiText(
          "Bu sunucu, bu uygulamadan daha eski bir sürümde. Sunucuyu kuran kişinin de güncel sürüme geçmesi gerekiyor; o zamana kadar bu sunucuda oda kurulamaz ve odalara katılınamaz.",
          "This server runs an older version than this app. The person who runs the server must update it too; until then no room can be created or joined on this server.");
      break;
    case ProblemCode::ServerKeyChanged:
      p.title = UiText("Sunucunun kimliği değişti", "The server's identity changed");
      p.action = UiText(
          "Bu adresteki sunucu, ilk bağlandığınızdakinden farklı bir anahtar gösteriyor. Sunucuyu kuran kişi sunucuyu yeniden kurduysa adresi \"Adresi değiştir\" ile yeniden kaydedin. Kurmadıysa bağlanmayın: araya biri girmiş olabilir.",
          "The server at this address shows a different key than when you first connected. If its owner set the server up again, save the address again with \"Change address\". If not, do not connect: someone may be in the middle.");
      break;
    case ProblemCode::ServerUnverified:
      p.title = UiText("Sunucu doğrulanamadı", "The server could not be verified");
      p.action = UiText(
          "Bu adresteki sunucu, oyunun tanıdığı sunucu olduğunu kanıtlayamadı; bağlantı güvenli kurulamadı. Başka bir ağ deneyin (örneğin telefonun internet paylaşımı) ve biraz sonra tekrar deneyin.",
          "The server at this address could not prove it is the server the game knows, so no safe connection was made. Try another network (for example your phone's hotspot) and try again in a moment.");
      break;
    // [3.5 SEC-8] texts approved by the owner on 27 Nov 2026 (TEXT-35; docs/v35/SEC-8.md lists them)
    case ProblemCode::RoomCodeWrong:
      p.title = UiText("Oda kodu yanlış", "The room code is wrong");
      p.action = UiText("Bu oda özel. Odayı kuran kişiden kodu tekrar iste ve doğru gir.",
                        "This room is private. Ask the person who made it for the code again and enter it correctly.");
      break;
    case ProblemCode::RoomCodeThrottled:
      p.title = UiText("Çok fazla yanlış kod", "Too many wrong codes");
      p.action = UiText("Biraz bekleyip tekrar dene.", "Wait a little and try again.");
      break;
    case ProblemCode::Kicked:
      p.title = UiText("Oda sahibi seni odadan attı", "The room owner kicked you from the room");
      // [3.5 ODA-AT] ruling 254: the first and the second kick let the player back in (PROPOSED text, docs/v35/ODA-AT.md)
      p.action = UiText("İstersen odaya yeniden katılabilirsin. Başka bir oda da seçebilir ya da kendi odanı kurabilirsin.",
                        "You can join the room again if you like. You can also pick another room or make your own.");
      break;
    case ProblemCode::KickBanned:   // [3.5 ODA-AT] ruling 254: the third kick (PROPOSED texts, docs/v35/ODA-AT.md)
      p.title = UiText("Bu odaya geri dönemezsin", "You cannot return to this room");
      p.action = UiText("Bu odadan çıkarıldın ve geri dönemezsin. Başka bir oda seçebilir ya da kendi odanı kurabilirsin.",
                        "You were removed from this room and cannot come back. You can pick another room or make your own.");
      break;
    case ProblemCode::SpeedGate:   // [3.5 HIZ-KAPI] texts approved by the owner on 27 Nov 2026 (docs/v35/HIZ-KAPI.md); the app normally shows the speed card instead of this one
      p.title = UiText("Bu cihaz sunucu odaları için yeterince hızlı değil", "This device is not fast enough for server rooms");
      p.action = UiText("Hız denemesini yapıp geçersen girebilirsin. LAN odaları her zaman açık.",
                        "Pass the speed test to join. LAN rooms are always open.");
      break;
    // [E-FREEBIOS] ruling 283: the built-in FreeBIOS for everyone; the app raises neither card any more (the UI enum keeps
    // the values), so they read as the generic card
    case ProblemCode::BiosMissing:
    case ProblemCode::BiosInvalid:
      p.title = UiText("Bir sorun oluştu", "Something went wrong");
      p.action = UiText("Tekrar deneyin.", "Try again.");
      break;
  }
  switch (p.fix) {
    case FixKind::OpenLocalNetworkSettings: p.fix_label = UiText("Ayarları Aç", "Open Settings"); break;
    case FixKind::OpenFirewallSettings: p.fix_label = UiText("Güvenlik Duvarını Aç", "Open Firewall"); break;
    case FixKind::OpenBiosFolder: p.fix_label = UiText("Klasörü aç", "Open folder"); break;
    case FixKind::None: break;
  }
  return p;
}

// "[Sistem] Ayse odaya katildi (Slot 1)." in plain words (screens.rs chat_system_text), plus the other lines
// blt2-net's lobby writes; anything unknown is shown as it came.
UiText chat_system_text(const std::string& s) {
  const std::string join_mark = " odaya katildi (Slot ";
  if (ends_with(s, ").") && contains(s, " odaya katildi (")) {
    const std::string n = s.substr(0, s.find(join_mark) == std::string::npos ? s.find(" odaya katildi (") : s.find(join_mark));
    return UiText(n + " odaya katıldı.", n + " joined the room.");
  }
  if (ends_with(s, " oda sahibi tarafindan cikarildi.")) {   // [3.5 SEC-8] text approved by the owner on 27 Nov 2026 (TEXT-35)
    const std::string n = s.substr(0, s.size() - std::string(" oda sahibi tarafindan cikarildi.").size());
    return UiText(n + " odadan atıldı.", n + " was kicked from the room.");
  }
  if (ends_with(s, " odadan ayrildi.")) {
    const std::string n = s.substr(0, s.size() - std::string(" odadan ayrildi.").size());
    return UiText(n + " odadan ayrıldı.", n + " left the room.");
  }
  if (contains(s, "tarafindan kuruldu")) {
    return UiText("Oda kuruldu. Arkadaşların odanı listede görecek.", "Room created. Your friends will see it in the list.");
  }
  // [3.7 X-GIRIS2] the start line (ruling 459; a server before 3.7 writes the old sentence) and the other lines a player could only read
  // without Turkish letters. The two that name a failed start keep their ASCII on the wire: app_state.cpp reads them
  if (s == "Oyun başladı." || starts_with(s, "HOST OYUNU BASLATTI")) return UiText("Oyun başladı.", "The game started.");   // EN: PROPOSAL
  if (s == "Oyun baslatilamadi (kimse baglanmadi), oda tekrar hazir.")
    return UiText("Oyun başlatılamadı (kimse bağlanmadı), oda tekrar hazır.", str::start_undone_nobody().en);
  const std::string host_nobind = " oyuna baglanamadi (host); oyun iptal edildi, oda tekrar hazir.";
  if (ends_with(s, host_nobind) && s.size() > host_nobind.size()) {
    const std::string n = s.substr(0, s.size() - host_nobind.size());
    return UiText(n + " oyuna bağlanamadı (host); oyun iptal edildi, oda tekrar hazır.",
                  n + " (host) could not connect to the game; it was cancelled and the room is ready again.");   // EN: PROPOSAL
  }
  for (const char* mark : {" oyuna bağlanamadı; oyun onsuz sürüyor.", " oyuna baglanamadi; oyun onsuz suruyor."}) {
    const std::string m = mark;
    if (ends_with(s, m) && s.size() > m.size()) return str::member_nobind(s.substr(0, s.size() - m.size()));
  }
  for (const char* mark : {" zaman aşımı nedeniyle ayrıldı.", " zaman asimi nedeniyle ayrildi."}) {
    const std::string m = mark;
    if (ends_with(s, m) && s.size() > m.size()) {
      const std::string n = s.substr(0, s.size() - m.size());
      return UiText(n + " zaman aşımı nedeniyle ayrıldı.", n + " timed out and left.");   // EN: PROPOSAL
    }
  }
  if (starts_with(s, "Mac bitti")) {
    return UiText("Oyun bitti, oda tekrar hazır.", "The game ended; the room is ready again.");
  }
  // [v22-party] the lobby's party lines (lobby_party.rs): "<owner> ile ayni cihazdan: A, B." / "<owner> yerel oyunculari cikardi."
  if (contains(s, " ile ayni cihazdan: ") && ends_with(s, ".")) {
    const size_t at = s.find(" ile ayni cihazdan: ");
    const std::string owner = s.substr(0, at);
    const std::string list = s.substr(at + std::string(" ile ayni cihazdan: ").size());
    return UiText(owner + " ile aynı cihazdan: " + list, "From " + owner + "'s device: " + list);
  }
  if (ends_with(s, " yerel oyunculari cikardi.")) {
    const std::string owner = s.substr(0, s.size() - std::string(" yerel oyunculari cikardi.").size());
    return UiText(owner + " yerel oyuncularını çıkardı.", owner + " removed their local players.");
  }
  // [v3-r-app] the v3 relay's host-migration lines (net/blt2-net lobby.rs: elect_host, RelayEvent::HostStatue and
  // ParentLost; V3_METIN_ONAYI rows 197-199). The relay keeps writing them in ASCII Turkish (2.2.1 apps show them as they
  // come); here they read with Turkish letters and in English, "Oda sahibi" for its "Host"
  const std::string owner_mark = "Oda sahibi artik ";
  if (starts_with(s, owner_mark) && ends_with(s, ".") && s.size() > owner_mark.size() + 1) {
    const std::string n = s.substr(owner_mark.size(), s.size() - owner_mark.size() - 1);
    return UiText("Oda sahibi artık " + n + ".", "The room owner is now " + n + ".");
  }
  if (s == "Host koptu; mac bitti.") return UiText("Oda sahibi koptu; oyun bitti.", "The room owner dropped; the game is over.");
  // [TEXT-OYUN-2 TO-R1] 3.5 VI-1: a player who left the room on purpose ("odadan ayrildi") rather than dropped
  if (s == "Host odadan ayrildi; mac bitti.")
    return UiText("Oda sahibi odadan çıktı; oyun bitti.", "The room owner left the room; the game is over.");
  const std::string left_mark = " odadan ayrildi; mac suruyor.";
  if (ends_with(s, left_mark) && s.size() > left_mark.size()) {
    const std::string n = s.substr(0, s.size() - left_mark.size());
    if (n == "Host") return UiText("Oda sahibi odadan çıktı; oyun sürüyor.", "The room owner left the room; the game goes on.");
    return UiText(n + " odadan çıktı; oyun sürüyor.", n + " left the room; the game goes on.");
  }
  const std::string statue_mark = " koptu; mac suruyor.";
  if (ends_with(s, statue_mark) && s.size() > statue_mark.size()) {
    const std::string n = s.substr(0, s.size() - statue_mark.size());
    // "Host": the relay's stand-in when the statue's seat has no name (the statue is always the match's host)
    if (n == "Host") return UiText("Oda sahibi koptu; oyun sürüyor.", "The room owner dropped; the game goes on.");
    return UiText(n + " koptu; oyun sürüyor.", n + " dropped; the game goes on.");
  }
  return UiText::same(s);
}

// [v3-r-app] the v3 server's ASCII Turkish replies a player can read (net/blt2-net lobby.rs ERR_ROOM_MOVED,
// ERR_CREATE_RATE, ERR_JOIN_RATE, ERR_CHAT_RATE; V3_METIN_ONAYI rows 200-203), as chat_system_text does for the chat
// lines: with Turkish letters and in English. The reply alone, or at the end of one of the app's technical lines
// ("Oda kapandi / room closed: <reply>"), whose own part stays as it is. Anything else comes back as it came.
namespace {
struct ReplyRow {
  const char* wire;
  const char* tr;
  const char* en;
};
const ReplyRow kReplyRows[] = {
      {"Oda tasindi: sunucu bir sure durdu.", "Oda taşındı: sunucu bir süre durdu.", "The room moved: the server stopped for a while."},
      {"Cok sik oda kuruluyor; biraz bekleyip tekrar dene.", "Çok sık oda kuruluyor; biraz bekleyip tekrar dene.",
       "Rooms are being created too often; wait a little and try again."},
      {"Cok sik katilma istegi; biraz bekleyip tekrar dene.", "Çok sık katılma isteği; biraz bekleyip tekrar dene.",
       "Too many join requests; wait a little and try again."},
      // [v3.1 B11] the refusals of SetLocalPlayers (lobby_party.rs / lansrv lobby.cpp), shown as a toast on the room screen
      {"Odada yeterli yer yok.", "Odada yeterli yer yok.", "There is not enough space in the room."},
      {"Mac suruyor; yerel oyuncular mactan sonra eklenir.", "Oyun sürüyor; yerel oyuncular oyundan sonra eklenir.",
       "A game is running; local players can be added after it."},
      // [TEXT-OYUN-2 TO-R2] three more refusals that named the "mac" (wire keys unchanged)
      {"Bu odada mac suruyor.", "Bu odada oyun sürüyor.", "A game is running in this room."},
      {"Bahis sadece mac suruyorken yapilir.", "Bahis yalnız oyun sürerken yapılır.",
       "Bets can be placed only while a game is running."},
      {"Mac suruyor: tavan mac bitince degistirilebilir.", "Oyun sürüyor: tavan oyun bitince değiştirilebilir.",
       "A game is running: the cap can be changed when it ends."},
      {"Cok hizli yaziyorsun; biraz bekle.", "Çok hızlı yazıyorsun; biraz bekle.", "You are typing too fast; wait a moment."},
      // [KARNE-2, B11-R5, 22 Nov] a server without the party feature refuses the device's extra local players; the
      // wire text stays ASCII Turkish (the 3.1 relays and lansrv write it so), the app shows the approved text in both languages
      {"Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor.", "Bu sunucu aynı cihazdan birden fazla oyuncuyu desteklemiyor.",
       "This server does not support more than one player from the same device."},
      // [SEC-2] the lobby channel's refusals (app/lobby_chan_client.h kChanMsg*), as the internet screen's detail line
      {"Sunucu eski surumde; bu uygulamayla calismaz.", "Sunucu eski sürümde; bu uygulamayla çalışmaz.",
       "The server runs an older version; it does not work with this app."},
      {"Sunucunun kimligi degisti.", "Sunucunun kimliği değişti.", "The server's identity changed."},
      {"Sunucu dogrulanamadi.", "Sunucu doğrulanamadı.", "The server could not be verified."},
};
// [SEC-4 SEC1-13 r1] the other genuine refusals of our servers (blt2-net lobby.rs, lobby_party.rs, lobby_bets.rs,
// lobby_lcap.rs; lansrv lobby.cpp, server.cpp). They have no translated row, so they keep showing as the server wrote
// them, exactly as in 3.1; only text outside both lists is replaced by the generic line.
const char* const kVerbatimReplies[] = {
    "Bu baglantidan cok fazla oyuncu var.",
    "Bu baglantidan cok fazla oda/oyuncu var.",
    "Sunucu dolu: oda kurulamiyor.",
    "Bu oda dolu (8/8)!",
    "Bos slot kalmadi!",
    "Sadece oda sahibi (Host) oyunu baslatabilir!",
    "Yetkisiz istek.",
    "Oda bulunamadi.",
    "Bu slot odada degil.",
    "Istek cok uzun.",
    "Gecersiz istek.",
    "Yanit cok buyuk.",
    "Sunucu kilit hatasi",
    "Sunucu hatasi: guvenli rastgele sayi uretilemedi; tekrar dene.",
    "Bahis bu sunucuda kapali.",
    "Gecersiz bahis.",
    "Seciminiz elendi; bu turda yeniden secilemez.",
    "Bu sunucu gecikme tavani secimini desteklemiyor.",
    "Gecikme tavanini yalnizca oda sahibi degistirebilir.",
};

// lobby.rs: format!("Oda bulunamadi: {}", first 16 chars of the room id); the echoed id is limited to id characters
bool room_not_found_reply(const std::string& s) {
  const std::string head = "Oda bulunamadi: ";
  if (s.size() <= head.size() || s.size() > head.size() + 16 || s.compare(0, head.size(), head) != 0) return false;
  for (size_t i = head.size(); i < s.size(); ++i) {
    const char c = s[i];
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    if (!ok) return false;
  }
  return true;
}
}  // namespace

bool server_reply_known(const std::string& s) {
  for (const ReplyRow& r : kReplyRows)
    if (s == r.wire) return true;
  for (const char* v : kVerbatimReplies)
    if (s == v) return true;
  return room_not_found_reply(s);
}

UiText server_text_shown(const std::string& s) {
  if (server_reply_known(s)) return server_reply_text(s);
  return UiText("Bir sorun oluştu", "Something went wrong");   // [SEC-4 SEC1-13] approved copy (ProblemCode::Other)
}

UiText server_reply_text(const std::string& s) {
  for (const ReplyRow& r : kReplyRows) {
    if (s == r.wire) return UiText(r.tr, r.en);
    const std::string tail = std::string(": ") + r.wire;
    if (s.size() > tail.size() && ends_with(s, tail)) {
      const std::string head = s.substr(0, s.size() - tail.size() + 2);   // up to and with the ": "
      return UiText(head + r.tr, head + r.en);
    }
  }
  return UiText::same(s);
}

UiChatLine parse_chat_line(const std::string& raw, const std::vector<std::pair<std::string, int>>& names_by_slot) {
  UiChatLine line;
  const std::string sys = "[Sistem] ";
  if (starts_with(raw, sys)) {
    line.system = true;
    line.text = chat_system_text(raw.substr(sys.size()));
    return line;
  }
  const auto colon = raw.find(": ");
  if (colon != std::string::npos) {
    line.author = raw.substr(0, colon);
    line.text = UiText::same(raw.substr(colon + 2));
    for (const auto& n : names_by_slot) {
      if (n.first == line.author) {
        line.slot = n.second;
        break;
      }
    }
    return line;
  }
  line.text = UiText::same(raw);
  return line;
}

std::optional<int> relay_reject_reason(const std::string& line) {
  const std::string mark = kRelayRejectMark;
  const auto at = line.find(mark);
  if (at == std::string::npos) return std::nullopt;
  size_t i = at + mark.size();
  std::string digits;
  while (i < line.size() && line[i] >= '0' && line[i] <= '9' && digits.size() < 3) digits.push_back(line[i++]);
  if (digits.empty()) return std::nullopt;
  const int v = std::stoi(digits);
  if (v > 255) return std::nullopt;   // Rust parsed a u8
  return v;
}

}  // namespace blt2::app
