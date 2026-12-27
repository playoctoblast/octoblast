// app20/tests/fuzz/fuzz_ldn_advert.cpp -- [SEC-4 r3] target ldn_advert (SEC-1 harness g): the Switch local-play
// advert (host/switch/ldn/ldn_advert.*, std only), which any nearby console can broadcast (SEC1-06 / lead 9: the LDN
// passphrase is public). decode_advert with the re-encode round trip (an accepted advert encodes back to an advert
// that decodes to the same value), utf8_cut and the class prefix helpers on the same bytes.
#include <string>
#include <vector>

#include "fz.h"
#include "host/switch/ldn/ldn_advert.h"

namespace ldn = blt2::switch_host::ldn;

FZ_TARGET(ldn_advert, 1024, nullptr) {
  ldn::Advert a;
  std::string why;
  if (ldn::decode_advert(data, size, &a, &why)) {
    blt2::fz::note(true);
    FZ_CHECK("ldn_advert", size <= ldn::kAdvertMax && a.rooms.size() <= size_t(ldn::kAdvertRoomsMax));
    int dropped = 0;
    const std::vector<uint8_t> e = ldn::encode_advert(a, &dropped);
    FZ_CHECK("ldn_advert", e.size() <= ldn::kAdvertMax);
    ldn::Advert b;
    FZ_CHECK("ldn_advert", ldn::decode_advert(e, &b, &why));
    if (dropped == 0) FZ_CHECK("ldn_advert", b == a);
  }
  const std::string s = blt2::fz::str(data, size);
  for (size_t cap : {size_t(0), size_t(1), size_t(24), size_t(40), size_t(96), size}) {
    const std::string t = ldn::utf8_cut(s, cap);
    FZ_CHECK("ldn_advert", t.size() <= cap && s.compare(0, t.size(), t) == 0);
  }
  ldn::ClassPrefix cp{};
  (void)ldn::class_prefix_of(s, &cp);
  (void)ldn::scene_id_of(s);
}

FZ_SEEDS(ldn_advert) {
  std::vector<blt2::fz::Bytes> out;
  ldn::Advert a;
  a.proto = 3;
  for (size_t i = 0; i < a.class_prefix.size(); ++i) a.class_prefix[i] = uint8_t(0x8D + i);
  a.lobby_port = 26790;
  out.push_back(ldn::encode_advert(a));
  for (int k = 0; k < 3; ++k) {
    ldn::AdvertRoom r;
    r.room_id = "ODA-00" + std::to_string(k + 1);
    r.room_name = k == 1 ? "\xC4\xB0stanbul odas\xC4\xB1" : "Ali'nin odas\xC4\xB1";
    r.host_name = "Ali";
    r.players = k + 1;
    r.in_game = k == 2;
    r.party = k == 1;
    r.hostmig = true;
    r.l_max = k == 0 ? 0 : 5;
    a.rooms.push_back(r);
    out.push_back(ldn::encode_advert(a));
  }
  return out;
}
