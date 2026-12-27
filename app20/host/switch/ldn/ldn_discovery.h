// app20/host/switch/ldn/ldn_discovery.h -- [v3.1 LDN-5] items (3), (4): the app's LAN discovery and lobby client over LDN
// (V31_LDN_PLAN §5 "Discovery" and "Join"; §6 point 3).
//
// LdnDiscovery replaces app::make_lan_discovery's UDP prober in LDN mode (NRO token "ldnlan"): a station has no address
// before it connects, so the room list comes from the filtered scans of the link (LCID + SceneId, every ~1.5 s while the
// LAN screen is open) and each network's advertise data (ldn_advert.h): FoundServer{169.254.X.1:port, rooms}. A network
// whose advert does not decode or carries another room-class prefix is left out (logged once). While this console hosts,
// its own server is listed on loopback (127.0.0.1:port, from its advert), as the Wi-Fi prober lists it today. The old
// prober never runs in LDN mode, so there is no "AP isolation" hint (hint stays empty).
//
// LdnLobbyClient wraps the app's TCP lobby client. A request to a 169.254/16 address this console is not connected to:
// JoinRoom / ListRooms first connect to that host's network (Link::connect: <= 5 s for StationConnected) and are then
// forwarded; any other request fails at once (not sent), so a lost host ends the room through the app's own rules; a
// lost network says why. LeaveRoom, a refused join and a ListRooms leave the network again (Disconnect). [3.7 Y-LANESIT]
// SpectateRoom ("Katıl / Yerine geç") and RejoinRoom ("Oyuna dön") connect as well; one that connected leaves the network
// at its refusal or at its LeaveSpectate (a station already connected keeps it). Every other
// address (127.0.0.1 = the host's own server, the internet server) goes to the inner client unchanged. `route` maps the
// address the TCP request really goes to (identity on the console; the desk tests reach the server on 127.0.0.1).
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "app/app_api.h"
#include "ldn_advert.h"
#include "ldn_link.h"

namespace blt2::switch_host::ldn {

// RoomSummary <-> the advert's rooms (net_proto / mode "lan" / features party, hostmig, [3.7 Y-LANESIT] takeover with
// free_seats / com_seats / l_max)
AdvertRoom advert_room_of(const app::RoomSummary& r);
app::RoomSummary room_summary_of(const AdvertRoom& r, int proto);

std::unique_ptr<app::LanDiscovery> make_discovery(Link& link, const ClassPrefix& own_class, std::function<double()> now_s);

using Route = std::function<std::string(const std::string& addr)>;
// [v3.1 LDN-7] `wireless` (the LAN screen's selector, ldn_mode.h): while it is false every request goes to the inner client
// unchanged, 169.254 addresses too (a Wi-Fi host without DHCP); empty = always on (LDN-5). A room poll to a host whose
// network was lost gets the answer "the room closed" at once (L5-1: the room ends now, not after 8 failed polls; in a match
// this ends the session as the relay's K1 timeout would, a few seconds sooner); every other request fails as before.
std::unique_ptr<app::LobbyClient> make_lobby_client(std::unique_ptr<app::LobbyClient> inner, Link& link, Route route = {},
                                                    std::function<bool()> wireless = {});

// [v3.1 LDN-7] the LAN screen's discovery with the "Wi-Fi | Kablosuz" selector: `wireless()` true = the LDN scans
// (`ldn`), false = the Wi-Fi LAN's UDP prober (`wifi`, app::make_lan_discovery). Only one runs. After Kablosuz the prober
// waits until ldn:u is closed and the internet is back (Link wifi_wait, at most kWifiHoldS): sent while the radio is still
// on LDN its broadcasts fail, which the app would show as a false "local network blocked" card.
constexpr double kWifiHoldS = 6.0;
std::unique_ptr<app::LanDiscovery> make_selectable_discovery(Link& link, std::unique_ptr<app::LanDiscovery> ldn,
                                                             std::unique_ptr<app::LanDiscovery> wifi,
                                                             std::function<bool()> wireless, std::function<double()> now_s);

// "169.254.X.Y[:port]" -> X.Y's address (host order); false for anything else
bool ldn_host_of(const std::string& addr, uint32_t* ip);

}  // namespace blt2::switch_host::ldn
