// app20/host/switch/ldn/ldn_advert.cpp -- see ldn_advert.h.
#include "ldn_advert.h"

#include <algorithm>
#include <cstring>

namespace blt2::switch_host::ldn {

namespace {

constexpr uint8_t kMagic[4] = {'O', 'B', 'L', 'D'};
constexpr uint8_t kFlagInGame = 1, kFlagParty = 2, kFlagHostmig = 4;
constexpr uint8_t kFlagTake = 8, kTakeSeatsShift = 4, kTakeSeatsMask = 7, kFlagTakeEmpty = 0x80;   // [3.7 Y-LANESIT]

int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// a well-formed UTF-8 sequence (no overlong 2-byte leads, no lead above U+10FFFF, continuation bytes in place)
bool utf8_ok(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n;) {
    const uint8_t c = p[i];
    size_t len = 0;
    if (c < 0x80) len = 1;
    else if (c >= 0xC2 && c <= 0xDF) len = 2;
    else if (c >= 0xE0 && c <= 0xEF) len = 3;
    else if (c >= 0xF0 && c <= 0xF4) len = 4;
    else return false;
    if (i + len > n) return false;
    for (size_t k = 1; k < len; ++k) {
      if ((p[i + k] & 0xC0) != 0x80) return false;
    }
    i += len;
  }
  return true;
}

int clampi(int v, int lo, int hi) { return std::max(lo, std::min(hi, v)); }

size_t room_size(const AdvertRoom& r) {
  return 4 + 3 + utf8_cut(r.room_id, kRoomIdCap).size() + utf8_cut(r.room_name, kRoomNameCap).size() +
         utf8_cut(r.host_name, kHostNameCap).size();
}

void put_str(std::vector<uint8_t>& o, const std::string& s, size_t cap) {
  const std::string c = utf8_cut(s, cap);
  o.push_back(static_cast<uint8_t>(c.size()));
  o.insert(o.end(), c.begin(), c.end());
}

}  // namespace

bool AdvertRoom::operator==(const AdvertRoom& o) const {
  return room_id == o.room_id && room_name == o.room_name && host_name == o.host_name && players == o.players &&
         max_players == o.max_players && in_game == o.in_game && party == o.party && hostmig == o.hostmig && l_max == o.l_max &&
         take == o.take && take_seats == o.take_seats && take_empty == o.take_empty;
}

bool Advert::operator==(const Advert& o) const {
  return proto == o.proto && class_prefix == o.class_prefix && lobby_port == o.lobby_port && rooms == o.rooms;
}

bool class_prefix_of(const std::string& static_hex, ClassPrefix* out) {
  if (static_hex.size() < 2 * kClassPrefixBytes) return false;
  ClassPrefix p{};
  for (size_t i = 0; i < kClassPrefixBytes; ++i) {
    const int hi = hexval(static_hex[2 * i]), lo = hexval(static_hex[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    p[i] = static_cast<uint8_t>(hi * 16 + lo);
  }
  if (out) *out = p;
  return true;
}

uint16_t scene_id_of(const std::string& static_hex) {
  ClassPrefix p{};
  if (!class_prefix_of(static_hex, &p)) return 0;
  return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

std::string utf8_cut(const std::string& s, size_t cap) {
  if (s.size() <= cap) return s;
  size_t n = cap;
  // step back over continuation bytes, then drop the lead whose sequence the cut broke
  while (n > 0 && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) --n;
  return s.substr(0, n);
}

std::vector<uint8_t> encode_advert(const Advert& a, int* dropped) {
  std::vector<uint8_t> o;
  o.reserve(kAdvertMax);
  o.insert(o.end(), kMagic, kMagic + 4);
  o.push_back(kAdvertVersion);
  o.push_back(static_cast<uint8_t>(clampi(a.proto, 0, 255)));
  o.insert(o.end(), a.class_prefix.begin(), a.class_prefix.end());
  o.push_back(static_cast<uint8_t>(a.lobby_port & 0xFF));
  o.push_back(static_cast<uint8_t>(a.lobby_port >> 8));
  const size_t count_at = o.size();
  o.push_back(0);
  int n = 0, skipped = 0;
  for (const AdvertRoom& r : a.rooms) {
    if (n >= kAdvertRoomsMax || o.size() + room_size(r) > kAdvertMax) {
      ++skipped;
      continue;
    }
    uint8_t f = 0;
    if (r.in_game) f |= kFlagInGame;
    if (r.party) f |= kFlagParty;
    if (r.hostmig) f |= kFlagHostmig;
    if (r.take) {   // [3.7 Y-LANESIT] the seats only with the take (a room without it offers none)
      f |= kFlagTake;
      f |= static_cast<uint8_t>(clampi(r.take_seats, 0, int(kTakeSeatsMask)) << kTakeSeatsShift);
      if (r.take_empty) f |= kFlagTakeEmpty;
    }
    o.push_back(f);
    o.push_back(static_cast<uint8_t>(clampi(r.players, 0, 8)));
    o.push_back(static_cast<uint8_t>(clampi(r.max_players, 1, 8)));
    o.push_back(static_cast<uint8_t>(r.l_max >= 2 && r.l_max <= 9 ? r.l_max : 0));
    put_str(o, r.room_id, kRoomIdCap);
    put_str(o, r.room_name, kRoomNameCap);
    put_str(o, r.host_name, kHostNameCap);
    ++n;
  }
  o[count_at] = static_cast<uint8_t>(n);
  if (dropped) *dropped = skipped;
  return o;
}

bool decode_advert(const uint8_t* d, size_t size, Advert* out, std::string* why) {
  auto fail = [&](const char* w) {
    if (why) *why = w;
    return false;
  };
  if (size > kAdvertMax) return fail("larger than 384 bytes");
  if (size < kAdvertHeader || d == nullptr) return fail("shorter than the header");
  if (std::memcmp(d, kMagic, 4) != 0) return fail("not an Octoblast advert (magic)");
  if (d[4] != kAdvertVersion) return fail("unknown advert version");
  Advert a;
  a.proto = d[5];
  std::memcpy(a.class_prefix.data(), d + 6, kClassPrefixBytes);
  a.lobby_port = static_cast<uint16_t>(d[14] | (d[15] << 8));
  const int n = d[16];
  if (n > kAdvertRoomsMax) return fail("more than 8 rooms");
  size_t at = kAdvertHeader;
  auto str = [&](std::string* s, size_t cap) {
    if (at >= size) return false;
    const size_t len = d[at++];
    if (len > cap || at + len > size || !utf8_ok(d + at, len)) return false;
    s->assign(reinterpret_cast<const char*>(d + at), len);
    at += len;
    return true;
  };
  for (int i = 0; i < n; ++i) {
    if (at + 4 > size) return fail("a room is cut off");
    AdvertRoom r;
    const uint8_t f = d[at];
    r.in_game = (f & kFlagInGame) != 0;
    r.party = (f & kFlagParty) != 0;
    r.hostmig = (f & kFlagHostmig) != 0;
    r.take = (f & kFlagTake) != 0;   // [3.7 Y-LANESIT] seats are read only with the take bit
    r.take_seats = r.take ? (f >> kTakeSeatsShift) & kTakeSeatsMask : 0;
    r.take_empty = r.take && (f & kFlagTakeEmpty) != 0;
    r.players = d[at + 1];
    r.max_players = d[at + 2];
    r.l_max = d[at + 3];
    at += 4;
    if (r.players > 8 || r.max_players < 1 || r.max_players > 8) return fail("a player count out of range");
    if (r.l_max != 0 && (r.l_max < 2 || r.l_max > 9)) return fail("a ceiling out of range");
    if (!str(&r.room_id, kRoomIdCap) || !str(&r.room_name, kRoomNameCap) || !str(&r.host_name, kHostNameCap)) {
      return fail("a string is cut off, too long or not UTF-8");
    }
    if (r.room_id.empty()) return fail("a room without an id");
    a.rooms.push_back(std::move(r));
  }
  if (out) *out = std::move(a);
  return true;
}

}  // namespace blt2::switch_host::ldn
