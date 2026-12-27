// app20/ui/screens/room_list.cpp -- [3.6 I-EKRAN] the shared content of LAN'da Oyna / İnternetten Oyna (room_list.h).
#include "ui/screens/room_list.h"

#include "ui/net_activity.h"   // [AND-8] the host's Wi-Fi state

namespace blt2::ui::screens {

RoomListState room_list_state(const Ctx& c, bool internet) {
  RoomListState s;
  s.internet = internet;
  const UiLan& lan = c.in.lan;
  const UiInternet& net = c.in.internet;
  s.bios_lock = bios_blocks_rooms(c.in.bios);
  if (!internet) {
    // [AND-8] the host knows there is no Wi-Fi (or Ethernet) link: say that, not a permission or firewall card (a send with no LAN
    // fails like one), and at once instead of after the 10 s of the empty state
    s.no_link = ui_lan_link().load(std::memory_order_relaxed) == 0;
    s.local_problem = c.in.problem && (c.in.problem->code == ProblemCode::LocalNetwork || c.in.problem->code == ProblemCode::Firewall);
    s.local_blocked = s.local_problem && !s.no_link;
    s.wireless = c.in.platform.can_wireless && lan.wireless;
    if (s.local_blocked) s.blocked = c.T("Önce izni ver", "Allow access first");
    else if (!lan.create_blocked_reason.empty()) s.blocked = c.T(lan.create_blocked_reason);
    if (s.bios_lock) s.blocked = lan.create_blocked_reason.empty() ? std::string(c.T("BIOS gerekli", "BIOS needed")) : c.T(lan.create_blocked_reason);
    s.busy = lan.create_busy;
    s.join_busy = lan.join_busy;
    s.switch_note = !c.in.platform.can_host_lan;
    s.rooms = lan.rooms;
    s.create_focus = lan.rooms.empty();
    s.count = lan.rooms.size();
    if (lan.join_busy) s.status = c.T("Bağlanılıyor…", "Connecting…");
    else if (lan.rooms.empty() && lan.searching && !s.no_link) s.status = c.T("Aranıyor", "Searching");
    return s;
  }
  s.switch_note = !c.in.platform.can_host_internet;
  s.address_form = !net.has_address || state().inet_edit || net.address_rejected;
  if (s.address_form) {   // the form stands where the list would; Oda Kur waits for the address
    s.blocked = c.T("Önce sunucu adresini gir.", "Enter the server address first.");
    return s;
  }
  s.connecting = net.first_poll_pending || net.reach == Reach::Unknown;
  s.unreachable = net.reach == Reach::Unreachable;
  if (s.connecting) s.blocked = c.T("Sunucuya bağlanılıyor…", "Connecting to the server…");
  else if (s.unreachable) s.blocked = c.T("Sunucuya ulaşılamıyor.", "The server cannot be reached.");
  else if (!net.create_blocked_reason.empty()) s.blocked = c.T(net.create_blocked_reason);
  if (s.bios_lock) s.blocked = net.create_blocked_reason.empty() ? std::string(c.T("BIOS gerekli", "BIOS needed")) : c.T(net.create_blocked_reason);
  s.busy = net.create_busy;
  s.join_busy = net.join_busy;
  s.rooms = net.rooms;
  for (UiRoomRow& r : s.rooms)
    if (r.rtt_ms < 0) r.rtt_ms = net.rtt_ms;   // one server: its round trip stands for every room on it
  s.create_focus = net.rooms.empty() && net.reach == Reach::Reachable;
  s.count = net.reach == Reach::Reachable ? net.rooms.size() : 0;
  // only a join says so in the header; the first connection has its own spinner in the list
  if (net.join_busy) s.status = c.T("Bağlanılıyor…", "Connecting…");
  return s;
}

CreateView create_view(const Ctx& c, bool internet, const RoomListState& s) {
  CreateView v;
  const bool wireless = s.wireless;
  v.desc = internet ? c.T("Odan bu listede görünür. Arkadaşların nerede olursa olsun tek tıkla katılır.",
                          "Your room shows up in this list. Friends join with one click, wherever they are.")
           : wireless ? c.T("Yakındaki Switch'ler odanı bu listede görür ve tek tıkla katılır.",   // [v3.1 LDN-7]
                            "Switches nearby see your room in this list and join with one click.")
                      : c.T("Arkadaşların odanı bu listede görür ve tek tıkla katılır.", "Your friends see your room in this list and join with one click.");
  v.enabled = s.blocked.empty() && !s.busy && !s.join_busy && !s.switch_note;
  v.label = s.busy ? c.T("Kuruluyor…", "Creating…") : wireless ? c.T("Lokal Oyun Odası Kur", "Create Local Play Room") : c.T("Oda Kur", "Create Room");
  if (s.switch_note) {
    // PLAN 8.1 ruling 37: the Switch's own line; every build that cannot host says what it can do
    if (c.in.platform.is_switch)
      v.note_head = internet ? c.T("Switch odalara katılır", "The Switch joins rooms") : c.T("Switch'te sonraki sürümde", "Coming to the Switch in a later version");
    v.note_body = c.T("Bir bilgisayarın kurduğu odaya katılabilirsin.", "You can join a room a computer created.");
  }
  v.name_row = !s.switch_note && s.blocked.empty();
  v.lcap_row = !s.switch_note && s.blocked.empty();
  // [3.5 SEC-8] not for a local-play (LDN) room: it has no server to hold a code
  v.priv_row = v.lcap_row && !wireless;
  v.priv_on = internet ? c.in.internet.create_private : c.in.lan.create_private;
  if (v.priv_row && v.priv_on) v.priv_note = c.T("Odaya yalnızca kodu bilenler girer.", "Only people with the code can join.");
  const UiLcapAdvice& adv = c.in.settings.lcap_last;
  if (v.lcap_row && adv.present) v.lcap_advice = c.T(adv.text);
  if (c.in.platform.is_windows && !internet) v.win_note = c.T("Windows Güvenlik Duvarı izin sorarsa \"İzin ver\"e bas.", "If Windows Firewall asks, press \"Allow\".");
  return v;
}

void create_room(Ctx& c, bool internet) { c.emit(internet ? UiActionKind::HostInternetRoom : UiActionKind::HostLanRoom); }

const char* list_tips_title(const Ctx& c) { return c.T("Arkadaşının odası görünmüyor mu?", "Your friend's room does not show up?"); }
const char* list_title(const Ctx& c, bool internet) { return internet ? c.T("Açık odalar", "Open rooms") : c.T("Bulunan odalar", "Rooms found"); }

double lan_seconds_in_screen(const Ctx& c) {
  double secs = c.in.lan.seconds_in_screen;
  if (secs <= 0) {   // the app did not fill it: count from the board's own entry
    if (state().lan_entered_at < 0) state().lan_entered_at = c.time();
    secs = c.time() - state().lan_entered_at;
  }
  return secs;
}

ListEmpty list_empty(const Ctx& c, const RoomListState& s, double secs_in_screen) {
  ListEmpty e;
  if (!s.rooms.empty() || s.address_form || s.connecting || s.unreachable || s.local_blocked) return e;
  if (s.no_link) {   // [AND-8] texts approved by the owner (27 Nov 2026; AND-11: the second sentence in the informal singular)
    e.kind = ListEmpty::Kind::NoLink;
    e.title = c.T("Wi-Fi bağlı değil", "Not connected to Wi-Fi");
    e.body = c.T("Evdeki odaları görmek için cihazını Wi-Fi'a bağla. Farklı evlerdeysen İnternetten Oyna'yı kullan.",
                 "Connect your device to Wi-Fi to see the rooms at home. If you are in different homes, use Play Online.");
    return e;
  }
  if (s.internet) {
    e.kind = ListEmpty::Kind::Internet;
    e.title = c.T("Henüz oda yok", "No rooms yet");
    e.body = c.T("İlk odayı sen kur; arkadaşların listede görür.", "Create the first room; your friends see it in the list.");
    return e;
  }
  if (secs_in_screen <= 10.0 || c.in.problem) return e;   // the LAN message only after 10 s and under no problem card
  e.kind = ListEmpty::Kind::Lan;
  e.title = c.T("Henüz oda bulunamadı", "No rooms found yet");
  e.body = c.T("Arkadaşın oda kurduysa birkaç saniye içinde burada görünür. İlk odayı sen de kurabilirsin.",
               "If your friend created a room it shows up here in a few seconds. You can create the first room too.");
  if (s.wireless) {   // [v3.1 LDN-7]
    e.tips = {{Icon::Gamepad, c.T("Konsollar birbirine yakın olsun.", "Keep the consoles close to each other.")},
              {Icon::Info, c.T("Herkes Octoblast'ı ana menü simgesinden açmalı.", "Everyone should start Octoblast from its HOME menu icon.")},
              {Icon::Wifi, c.T("Diğer platformlarla da oynamak için Wi-Fi'ı seçin.", "To play with other platforms, pick Wi-Fi.")}};
  } else {
    e.tips = {{Icon::Wifi, c.T("Herkes aynı Wi-Fi ağında olsun. Misafir ağları odaları gizleyebilir.", "Everyone should be on the same Wi-Fi. Guest networks can hide rooms.")},
              {Icon::Globe, c.T("Farklı evlerdeyseniz İnternetten Oyna'yı kullanın.", "If you are in different homes, use Play Online.")}};
  }
  // [3.7 Q-IOS2] a silent refusal shows no card (iOS tells an app nothing): say where the permission is
  if (c.in.platform.kind == PlatformKind::IOS)
    e.tips.push_back({Icon::Shield, c.T("Oda hiç görünmüyorsa Ayarlar'da Octoblast'ın Yerel Ağ izni açık olsun.",
                                        "If no room ever shows up, check that Local Network is on for Octoblast in Settings.")});
  if (c.in.platform.is_windows) e.tips.push_back({Icon::Shield, c.T("Windows güvenlik duvarı izin sorarsa İzin ver'e bas.", "If Windows Firewall asks, press Allow.")});
  return e;
}

}  // namespace blt2::ui::screens
