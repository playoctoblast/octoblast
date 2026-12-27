// app20/app/strings.h -- TR/EN texts that app/ composes from state (owner: track C). Internal to app/.
//
// Status lines and toasts of the Rust launcher's control layer (main.rs Ctl::set_status, screens.rs), kept
// VERBATIM (the Turkish copy is approved). Static board labels are track B's (ui/); problem-card texts are in
// problems.cpp (make_problem). Never put a server address here.
#pragma once

#include <string>

#include "ui/ui_input.h"

namespace blt2::app::str {

inline UiText creating_room() { return UiText("Oda kuruluyor...", "Creating the room..."); }
inline UiText room_created_lan() {
  return UiText("Oda kuruldu. Arkadaşların bu odayı listede görecek.", "Room created. Your friends will see it in their list.");
}
inline UiText room_created_internet() {
  return UiText("Oda kuruldu. Arkadaşların bu odayı \"İnternetten Oyna\" listesinde görecek.",
                "Room created. Your friends will see it under \"Play online\".");
}
inline UiText connecting() { return UiText("Bağlanılıyor...", "Connecting..."); }
inline UiText joined_room() { return UiText("Odaya katıldın.", "You joined the room."); }
inline UiText game_open() { return UiText("Oyun açıldı. İyi eğlenceler!", "The game is open. Have fun!"); }
inline UiText starting_game() { return UiText("Oyun başlatılıyor...", "Starting the game..."); }
inline UiText send_failed() { return UiText("Gönderilemedi, tekrar dene.", "Could not send, try again."); }
// [v3 app polish, V3P-8] the v3 server refused a chat line by its rate limit (lobby.rs ERR_CHAT_RATE)
inline UiText chat_too_fast() { return UiText("Çok hızlı yazıyorsun; biraz bekle.", "You are typing too fast; wait a moment."); }
inline UiText left_room() { return UiText("Odadan çıktın.", "You left the room."); }
// [3.5 ODA-YETKI] PROPOSED (docs/v35/ODA-YETKI.md): the owner closed its internet room
inline UiText closed_room() { return UiText("Odayı kapattın.", "You closed the room."); }
inline UiText already_open() { return UiText("Oyun zaten açık.", "The game is already open."); }
inline UiText address_copied() { return UiText("Adres kopyalandı.", "Address copied."); }
inline UiText rooms_at_address(int n) {
  return UiText("Bu adreste " + std::to_string(n) + " oda var, birini seç.", std::to_string(n) + " rooms at this address, pick one.");
}
// K1 drop (SPEC overlay toast): "<isim> koptu, karakteri yerinde duruyor"
inline UiText member_dropped(const std::string& name) {
  return UiText(name + " koptu, karakteri yerinde duruyor.", name + " dropped, their bomber stays in place.");
}
// [3.5 VI-1] texts approved by the owner on 27 Nov 2026 (TEXT-35): the player pressed "Odadan çık" (the relay saw its clean BYE)
// instead of losing the connection. Same style as member_dropped / host_statue / the lobby's "odadan ayrildi" chat line.
inline UiText member_left_match(const std::string& name) {
  return UiText(name + " odadan çıktı, karakteri yerinde duruyor.", name + " left the room, their bomber stays in place.");
}
inline UiText host_left_statue(const std::string& name) {
  return UiText(name + " (host) odadan çıktı; oyun sürüyor, karakteri yerinde duruyor.",
                name + " (host) left the room; the game goes on, their bomber stays in place.");
}
inline UiText member_left_lobby(const std::string& name) { return UiText(name + " odadan çıktı.", name + " left the room."); }
inline UiText member_lost_lobby(const std::string& name) { return UiText(name + " koptu.", name + " dropped."); }
// [v3 T2] ruling 69 F2 (host migration; the lobby's chat lines say the same in ASCII)
inline UiText owner_changed(const std::string& name) {
  return UiText("Oda sahibi artık " + name + ".", "The room owner is now " + name + ".");
}
inline UiText owner_is_me() {
  return UiText("Oda sahibi artık sensin. Yeni oyunu sen başlatırsın.", "You own the room now. You start the next game.");
}
inline UiText host_statue(const std::string& name) {
  return UiText(name + " (host) koptu; oyun sürüyor, karakteri yerinde duruyor.",
                name + " (host) dropped; the game goes on, their bomber stays in place.");
}
inline UiText match_over_host_left(const std::string& owner, bool me) {
  if (me) return UiText("Oyun bitti: host ayrıldı. Yeni oyunu sen başlatırsın.", "Game over: the host left. You start the next game.");
  if (owner.empty()) return UiText("Oyun bitti: host ayrıldı.", "Game over: the host left.");
  return UiText("Oyun bitti: host ayrıldı. Yeni oyunu " + owner + " başlatır.", "Game over: the host left. " + owner + " starts the next game.");
}
inline UiText match_left_for_you() {
  return UiText("Oyun senin için bitti; diğerleri için sürüyor.", "The game is over for you; it goes on for the others.");
}
// [LDN-KART] LK-8, approved by the owner on 6 Dec 2026: this device was dropped from a running game (K1) and is back in the room
inline UiText match_dropped_for_you() {
  return UiText("Oyundan düştün.", "You dropped from the game.");
}
// [3.6 A-BAGLANAMAYAN, H-110] approved by the owner (ruling 278, 7 Dec 2026; docs/v36/A-BAGLANAMAYAN.md): a member's relay session never came up
// when the match started (an old version, a blocked network): the room dropped it from the starting match and the game goes on
inline UiText member_nobind(const std::string& name) {
  return UiText(name + " oyuna bağlanamadı; oyun onsuz sürüyor.", name + " could not connect to the game; it goes on without them.");
}
// ... and the same for this device: its own session did not come up in time (the card says what to check)
inline UiText you_nobind() {
  return UiText("Oyuna bağlanamadın, oyun sensiz sürüyor. Uygulamanın sürümünü ve ağını kontrol et.",
                "You could not connect to the game, it goes on without you. Check your app version and network.");
}
// [3.7 X-GIRIS H-125] approved by the owner (ruling 459): the room's match opened without this device (it was still on its way)
inline UiText left_out() {
  return UiText("Oyuna yetişemedin, oyun sensiz başladı.", "You did not make it in time, the game started without you.");
}
// [3.6 A-BAGLANAMAYAN] text approved by the owner (ruling 278): the host's own session never came up, so the lobby undid the start
inline UiText start_undone() {
  return UiText("Oyun başlatılamadı: oda sahibi oyuna bağlanamadı. Oda tekrar hazır.",
                "The game could not start: the room's owner could not connect to it. The room is ready again.");
}
// [3.7 X-ODA H-214] text approved by the owner (ruling 446): the start was undone because no station connected
inline UiText start_undone_nobody() {
  return UiText("Oyun başlatılamadı: kimse oyuna bağlanamadı. Oda tekrar hazır.",
                "The game could not start: nobody could connect to it. The room is ready again.");
}
inline UiText room_moved() { return UiText("Oda taşındı; yeni oyunu oda sahibi başlatır.", "The room moved; its owner starts the next game."); }
inline UiText booting() { return UiText("Açılıyor…", "Opening…"); }
inline UiText lan_server_stopped() { return UiText("LAN sunucusu kapatıldı.", "The LAN server was stopped."); }

// BuildMismatch detail line (main.rs sync_shared, REJECT 4)
inline UiText build_mismatch_detail(const std::string& short_id, bool jit) {
  return UiText("Senin kimliğin: " + short_id + " · oda motoru " + (jit ? "JIT" : "yorumlayıcı") +
                    " · sunucu yanıtı: REJECT 4 (farklı sürüm)",
                "Your identity: " + short_id + " · room engine " + (jit ? "JIT" : "interpreter") +
                    " · server: REJECT 4 (different build)");
}

// [v22-replay] match replays (docs/V22_REPLAY.md 8; the ones V22_REPLAY_WIRE.md marks NEW are proposals)
inline UiText replay_kept() { return UiText("Bu oyun kalıcı olarak saklanacak.", "This game will be kept for good."); }
inline UiText replay_failed() { return UiText("Bu oyun kaydedilemedi.", "This game could not be recorded."); }
inline UiText replay_cannot_play() { return UiText("Bu sürüm tekrar oynatamıyor.", "This version cannot play replays."); }   // NEW
inline UiText replay_open_failed() { return UiText("Tekrar açılamadı.", "The replay could not be opened."); }   // NEW
inline UiText replay_stopped() { return UiText("Tekrar yarıda kaldı.", "The replay stopped early."); }   // NEW
// [h265] "Videoya çevir" (docs/v31/w1_H265.md; approved by the owner: the TEXT-35 list, 27 Nov 2026)
inline UiText video_cannot() { return UiText("Bu bilgisayar videoya çeviremiyor.", "This computer cannot make videos."); }
inline UiText video_leave_room() { return UiText("Önce odadan çık, sonra videoya çevir.", "Leave the room first, then make the video."); }
inline UiText video_busy() { return UiText("Bir video zaten hazırlanıyor.", "A video is already being made."); }
inline UiText video_cancelled() { return UiText("Video iptal edildi.", "The video was cancelled."); }
// [3.7 P-KLIP] the replay player's «Klip» (docs/v37/P-KLIP.md; approved: ruling 426)
inline UiText clip_cannot() { return UiText("Bu cihaz klip yapamıyor.", "This device cannot make clips."); }
inline UiText clip_cancelled() { return UiText("Klip iptal edildi.", "The clip was cancelled."); }
// [3.7 Q-IOS4] iOS: the app went to the background while it was made (docs/v37/Q-IOS4.md; approved: ruling 424)
inline UiText clip_stopped_hidden() { return UiText("Uygulama arka plana geçtiği için klip durdu. Yeniden yapabilirsin.", "The clip stopped because the app went to the background. You can make it again."); }
// [3.7 Q-IOS4] iOS: the expiry card (TR: the approved IOS-PLAN text 11; EN: ruling 424)
inline UiText ios_expiry(int days) {
  const std::string n = std::to_string(days);
  return UiText("Bu kopyanın süresi " + n + " gün sonra doluyor. Kayıtların kalır; uygulamayı bilgisayardan yeniden yükle.",
                "This copy expires in " + n + (days == 1 ? " day" : " days") + ". Your saves stay; install the app again from the computer.");
}
inline UiText video_stopped_hidden() { return UiText("Uygulama arka plana geçtiği için video durdu. Yeniden yapabilirsin.", "The video stopped because the app went to the background. You can make it again."); }
inline UiText clip_saved() { return UiText("Klip kaydedildi.", "Clip saved."); }
inline UiText clip_share_failed() { return UiText("Paylaşım açılamadı. Klip kaydedildi.", "Sharing could not be opened. The clip was saved."); }
// [3.7 P-VIDEO1] the video of the marked moments (docs/v37/P-VIDEO1.md; approved: ruling 426)
inline UiText video_saved() { return UiText("Video kaydedildi.", "Video saved."); }
inline UiText video_share_failed() { return UiText("Paylaşım açılamadı. Video kaydedildi.", "Sharing could not be opened. The video was saved."); }
inline UiText video_device_cannot() { return UiText("Bu cihaz video yapamıyor.", "This device cannot make videos."); }
// [3.7 P-VIDEO2] the encoder failed at Yüksek and the video was made at Normal (docs/v37/P-VIDEO2.md; approved: ruling 426)
inline UiText video_lowered() { return UiText("Yüksek kalite bu cihazda olmadı. Video normal kalitede yapıldı.", "High quality did not work on this device. The video was made in normal quality."); }
// [3.7 P-TELEFON] «Videoya çevir» does not start on a disk that is too full (docs/v37/P-TELEFON.md; approved: ruling 434)
inline UiText video_no_space(uint64_t missing_bytes) {
  const uint64_t mb = missing_bytes / 1000000 + 1;
  const std::string t = std::to_string((mb + 99) / 1000), d = std::to_string((mb + 99) / 100 % 10);
  const std::string tr = mb >= 1000 ? t + "," + d + " GB" : std::to_string(mb) + " MB", en = mb >= 1000 ? t + "." + d + " GB" : std::to_string(mb) + " MB";
  return UiText("Yer yetmiyor: bu video için yaklaşık " + tr + " daha boş yer gerekiyor.", "Not enough space: this video needs about " + en + " more free space.");
}
// [3.7 P-GALERI] where a phone's finished video is (docs/v37/P-GALERI.md; approved: ruling 436)
inline UiText video_in_gallery() { return UiText("Galeriye kaydedildi.", "Saved to your gallery."); }
inline UiText video_in_photos() { return UiText("Fotoğraflar'a kaydedildi.", "Saved to Photos."); }
inline UiText video_to_photos() { return UiText("Fotoğraflar'a kaydediliyor…", "Saving to Photos…"); }
inline UiText video_in_files(const std::string& app) { return UiText("Dosyalar uygulamasında: " + app + " › clips", "In the Files app: " + app + " › clips"); }
inline UiText video_gallery_refused() {
  return UiText("Galeriye kaydetme izni verilmedi, video yapılmadı. İzni telefonun ayarlarından verebilirsin.",
                "No permission to save to the gallery, so no video was made. You can allow it in the phone's settings.");
}
inline UiText videos_moved() { return UiText("Eski videoların galeriye taşındı.", "Your older videos were moved to the gallery."); }
inline UiText video_moments(int n) { return UiText(std::to_string(n) + " an", std::to_string(n) + (n == 1 ? " moment" : " moments")); }
// [3.7 P-OZET] «Maç özeti» (docs/v37/P-OZET.md; approved: ruling 426)
inline UiText summary_title() { return UiText("Maç özeti", "Match summary"); }
inline UiText summary_none() { return UiText("Bu maçta öne çıkan an yok. Özet yapılamadı.", "This match has no highlights. No summary was made."); }
inline UiText summary_analyse_first() { return UiText("Önce analiz et, sonra özet yap.", "Analyse first, then make the summary."); }
// [3.7 P-ANALIZ] «Analiz» (docs/v37/P-ANALIZ.md; approved: ruling 426)
inline UiText analysis_leave_room() { return UiText("Önce odadan çık, sonra analiz et.", "Leave the room first, then analyse."); }
inline UiText analysis_busy() { return UiText("Analiz sürüyor. Bitmesini bekle ya da iptal et.", "An analysis is running. Wait for it to end or cancel it."); }
inline UiText analysis_cancelled() { return UiText("Analiz iptal edildi.", "The analysis was cancelled."); }
// [3.7 P-ANLAR] «Kaydet» on a server replay (docs/v37/P-ANLAR.md; approved: ruling 426)
inline UiText srep_kept() { return UiText("Tekrar bu cihaza kaydedildi.", "The replay is kept on this device."); }
inline UiText srep_not_kept() { return UiText("Tekrar kaydedilemedi.", "The replay could not be kept."); }
inline UiText analysis_cannot() { return UiText("Bu tekrar analiz edilemiyor.", "This replay cannot be analysed."); }

// [3.5 BOT-1] a newcomer takes a computer player's seat at the next round start (docs/v35/BOT-1.md §5; approved by the
// owner 23 Nov 2026, BOT-2). The app has two languages (Lang::Tr, Lang::En): every text is its TR / EN pair, as above.
// [3.5 GEC-1] one button "Katıl" (owner, 24 Nov 2026: an empty seat if any, else a computer player's); was "Yerine geç".
inline UiText take_button() { return UiText("Katıl", "Join"); }   // [3.5 GEC-1]
// [3.5 GEC-1] a newcomer joins an EMPTY seat (docs/v35/GEC-1.md; texts approved by the owner 24 Nov 2026)
inline UiText join_row_seats(int n) {   // [3.5 GEC-1] the room row's host line
  return UiText(" \xC2\xB7 " + std::to_string(n) + " boş yer", " \xC2\xB7 " + std::to_string(n) + " free seat" + (n == 1 ? "" : "s"));
}
inline UiText join_impossible_none() { return UiText("Bu oyunda boş yer kalmadı.", "No free seat is left in this game."); }   // [3.5 GEC-1]
inline UiText join_room_line(const std::string& name, int bomber) {   // [3.5 GEC-1] the room screen of the players
  return UiText(name + ", " + std::to_string(bomber) + ". bombacı olarak oyuna katıldı.", name + " joined the game as bomber " + std::to_string(bomber) + ".");
}
inline UiText take_row_seats(int n) {   // [3.5 BOT-1] the room row's host line
  return UiText(" \xC2\xB7 " + std::to_string(n) + " bilgisayar yeri boş", " \xC2\xB7 " + std::to_string(n) + " computer seat" + (n == 1 ? "" : "s") + " free");
}
inline UiText take_wait_title() { return UiText("Bu turu izliyorsun.", "You are watching this round."); }   // [3.5 BOT-1]
inline UiText take_wait_line() {   // [3.5 BOT-1]
  return UiText("Tur bitince bir bilgisayar oyuncusunun yerine geçeceksin.", "When the round ends you take a computer player's seat.");
}
inline UiText take_wait_seat(int bomber) {   // [3.5 BOT-1] the relay gave the seat (bomber 2..8)
  return UiText("Tur bitince " + std::to_string(bomber) + ". bombacı senin.", "When the round ends bomber " + std::to_string(bomber) + " is yours.");
}
inline UiText take_now_playing(int bomber) {   // [3.5 BOT-1] the toast at the round start
  return UiText("Artık oyundasın! " + std::to_string(bomber) + ". bombacı senin.", "You are in! Bomber " + std::to_string(bomber) + " is yours.");
}
inline UiText take_impossible_title() { return UiText("Bilgisayar oyuncusunun yerine geçilemedi.", "Could not take a computer player's seat."); }   // [3.5 BOT-1]
inline UiText take_impossible_none() { return UiText("Bu oyunda boş bilgisayar oyuncusu yeri kalmadı.", "No computer player's seat is left in this game."); }   // [3.5 BOT-1]
inline UiText take_impossible_host() { return UiText("Odayı kuran oyundan ayrıldı.", "The room host left the game."); }   // [3.5 BOT-1]
inline UiText take_impossible_other() { return UiText("Bu oyunda yer alınamıyor. Yeni bir oyuna odalardan katılabilirsin.", "You cannot take a seat in this game. You can join a new game from the rooms."); }   // [3.5 BOT-1]
inline UiText take_room_line(const std::string& name, int bomber) {   // [3.5 BOT-1] the room screen of the players
  return UiText(name + ", " + std::to_string(bomber) + ". bombacıda bilgisayar oyuncusunun yerine geçti.", name + " took the computer player's seat of bomber " + std::to_string(bomber) + ".");
}
inline UiText take_room_waiting(const std::string& name) {   // [3.5 BOT-1]
  return UiText(name + " tur bitince bir bilgisayar oyuncusunun yerine geçecek.", name + " takes a computer player's seat when the round ends.");
}

// [3.5 SEC-8] texts approved by the owner on 27 Nov 2026 (docs/v35/SEC-8.md lists every new string): the host removed a player.
inline UiText member_kicked_lobby(const std::string& name) {
  return UiText(name + " odadan atıldı.", name + " was kicked from the room.");
}

inline UiText code_copied() { return UiText("Oda kodu kopyalandı.", "Room code copied."); }   // [3.5 SEC-8] approved 27 Nov 2026

}  // namespace blt2::app::str
