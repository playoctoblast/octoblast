// app20/host/switch/ldn/ldn_advert.h -- [v3.1 LDN-5] the advertise data of an Octoblast LDN network (V31_LDN_PLAN §5:
// "ldnScan + advertise data -> FoundServer{169.254.X.1:port, rooms}"; LDN-5 item (2)).
//
// A station is outside the network's subnet until it connects, so it cannot ask the host's lobby for its rooms: the host
// puts them into its advertise data (at most 0x180 = 384 bytes, ldnSetAdvertiseData) and a scan returns them. Version 1,
// little-endian, every string a length byte + UTF-8:
//   0  4  magic "OBLD"
//   4  1  version (1)
//   5  1  the host lobby's NET_PROTO
//   6  8  room-class prefix: the first 8 bytes of the room-class static (incompatible builds; SceneId filters first)
//  14  2  lobby port (the relay's too)
//  16  1  room count n (0..8)
//  17     n rooms: flags (bit 0 in_game, bit 1 party, bit 2 hostmig, [3.7 Y-LANESIT] bit 3 take, bits 4-6 the take seats
//         0..7, bit 7 those seats are empty ones), players, max players (1..8), l_max (L 2..9, 0 = none), then room id
//         (<= 24 B), room name (<= 96 B), host name (<= 40 B)
//         [3.7 Y-LANESIT] LDN-KATIL-DURUM: bit 3 = the room takes a newcomer for a seat (features "takeover"); bits 4-6 = the
//         seats the room list's "Katıl / Yerine geç" offers, bit 7 set = empty seats (RoomSummary::free_seats, which the row
//         names first), clear = computer seats (com_seats). Same layout and version: a version-1 reader that predates them
//         ignores the bits (an advert of another build is filtered by its class prefix anyway).
// Bytes after the last room are ignored (room for later fields). Portable; host tests: tests/test_ldn.cpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace blt2::switch_host::ldn {

constexpr size_t kAdvertMax = 0x180;       // LdnNetworkInfo::advertise_data
constexpr uint8_t kAdvertVersion = 1;
constexpr size_t kClassPrefixBytes = 8;
constexpr size_t kAdvertHeader = 17;
constexpr size_t kRoomIdCap = 24, kRoomNameCap = 96, kHostNameCap = 40;   // bytes, cut at a UTF-8 boundary
constexpr int kAdvertRoomsMax = 8;

using ClassPrefix = std::array<uint8_t, kClassPrefixBytes>;

struct AdvertRoom {
  std::string room_id, room_name, host_name;
  int players = 0;
  int max_players = 8;
  bool in_game = false;
  bool party = false;
  bool hostmig = false;
  int l_max = 0;                            // the room's key-delay ceiling (L 2..9); 0 = the room has none
  // [3.7 Y-LANESIT] the take (flags bits 3-7): the room takes a newcomer for a seat; the seats offered (0..7); whether
  // they are empty seats (else computer seats)
  bool take = false;
  int take_seats = 0;
  bool take_empty = false;
  bool operator==(const AdvertRoom& o) const;
};

struct Advert {
  int proto = 0;
  ClassPrefix class_prefix{};
  uint16_t lobby_port = 0;
  std::vector<AdvertRoom> rooms;
  bool operator==(const Advert& o) const;
};

// The room-class static (64 hex digits) -> its first 8 bytes; false for a malformed string (out untouched).
bool class_prefix_of(const std::string& static_hex, ClassPrefix* out);
// The scan's SceneId: the static's first 16 bits ("8d6f8214..." -> 0x8D6F); 0 for a malformed string.
uint16_t scene_id_of(const std::string& static_hex);
// The longest prefix of `s` of at most `cap` bytes that ends on a UTF-8 character boundary.
std::string utf8_cut(const std::string& s, size_t cap);

// Never more than kAdvertMax bytes: strings are cut to their caps, numbers clamped to their ranges, and a room that does
// not fit any more is left out (`dropped` counts those).
std::vector<uint8_t> encode_advert(const Advert& a, int* dropped = nullptr);
// false (and `why`) for anything but a well-formed version-1 advert: size over kAdvertMax, wrong magic or version, a
// count over 8, a length past the end, a player count over 8, invalid UTF-8.
bool decode_advert(const uint8_t* data, size_t size, Advert* out, std::string* why = nullptr);
inline bool decode_advert(const std::vector<uint8_t>& d, Advert* out, std::string* why = nullptr) {
  return decode_advert(d.data(), d.size(), out, why);
}

}  // namespace blt2::switch_host::ldn
