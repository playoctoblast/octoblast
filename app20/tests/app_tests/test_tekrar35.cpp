// app20/tests/app_tests/test_tekrar35.cpp -- [E-FREEBIOS] 3.6 refuses 3.5's recordings (7 Dec 2026: with 3.6 out the
// 3.5 recordings may go, and no real BIOS is needed; ruling 283). TEKRAR-35-AC (6 Dec) is reverted: a
// device recording or a stored server match of the 3.5 release's simulation is another version ("Uyumsuz sürüm" on the
// device list, hidden in the Sunucu list), and no recording is ever "another BIOS" any more (FreeBIOS is the only BIOS).
// docs/v36/E-FREEBIOS.md.
#include <filesystem>
#include <string>
#include <vector>

#include "app/replay/replay_format.h"
#include "app/replay/replay_io.h"
#include "app/replay/replay_seam.h"
#include "app/replay/replay_store.h"
#include "app/replay/server_replays.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::replay;
namespace fs = std::filesystem;

namespace {

// the real 3.5 sim static (dist/release-3.5/docs/paket/identity-*.txt) and placeholders for the rest
const std::string kSim35 = "6be7a1f9f5e6d9a5e7413f00b91f6314caed999d7872c24c0cbf5500b822d298";
const std::string kSimOwn(64, '1'), kSimUnknown(64, '2');
const std::string kClassOwn(64, '3'), kClass35(64, '4'), kClass35Bios(64, '5');
const std::string kStatic35(64, 'a'), kStaticOwn(64, 'b'), kRoomClass35(64, 'c'), kRoomClassOwn(64, 'd');

ReplayHeader hdr(const std::string& st, const std::string& cl, const std::string& ss, const std::string& sc) {
  ReplayHeader h;
  h.app_version = "3.5.0";
  h.static_id = st;
  h.class_id = cl;
  h.engine = "jit";
  h.channel = "live";
  h.created_unix = 1796300000;
  h.room_name = "Oda";
  h.room_kind = "lan";
  h.local_slots = {0};
  h.players = {ReplayPlayer{0, "P1"}, ReplayPlayer{1, "P2"}};
  h.input_delay_L = 2;
  h.sim_static = ss;
  h.sim_class = sc;
  return h;
}

void write_rec(const fs::path& dir, const std::string& name, const ReplayHeader& h) {
  Recorder rec;
  std::string e;
  CHECK(rec.start((dir / name).u8string(), h, &e));
  SeedPoint p;
  p.ds_epoch = 1, p.next_n = 0, p.frame = 10;
  rec.put_seed(p, {SeedBlob{"melonds_state", std::vector<uint8_t>(4096, 0x5A)}});
  for (uint32_t n = 0; n < 20; ++n) {
    ReplayTick t;
    t.ds_epoch = 1, t.n = n, t.frame = 10 + n, t.recv_bitmap = 3, t.data_len = 2;
    t.data.assign(4, uint8_t(n));
    rec.put_tick(t);
  }
  CHECK(rec.finish(true, &e));
}

}  // namespace

TEST(tekrar35_device_refusal) {
  blt2::test::Scratch sc("tekrar35-store");
  ReplayStore st(sc.dir.u8string(), kStaticOwn, kRoomClassOwn);
  st.set_sim_identity(kSimOwn, kClassOwn);
  // own key: plays (whatever the room static)
  CHECK(st.compat_for(hdr(kStatic35, kRoomClass35, kSimOwn, kClassOwn)) == ReplayCompat::Ok);
  // own simulation, another class (a 3.5 real-BIOS class): Uyumsuz sürüm, never "Farklı BIOS"
  CHECK(st.compat_for(hdr(kStaticOwn, kRoomClassOwn, kSimOwn, kClass35)) == ReplayCompat::OtherVersion);
  // the 3.5 key, with any class: Uyumsuz sürüm
  CHECK(st.compat_for(hdr(kStatic35, kRoomClass35, kSim35, kClass35)) == ReplayCompat::OtherVersion);
  CHECK(st.compat_for(hdr(kStatic35, kRoomClass35, kSim35, kClass35Bios)) == ReplayCompat::OtherVersion);
  CHECK(st.compat_for(hdr(kStatic35, kRoomClass35, kSim35, kClassOwn)) == ReplayCompat::OtherVersion);
  CHECK(st.compat_for(hdr(kStatic35, kRoomClass35, kSimUnknown, kClass35)) == ReplayCompat::OtherVersion);
  // a file without sim keys (before REPLAY-SIMID) keeps the room-identity rule; another room class is another version
  CHECK(st.compat_for(hdr(kStatic35, kRoomClass35, "", "")) == ReplayCompat::OtherVersion);
  CHECK(st.compat_for(hdr(kStaticOwn, kRoomClass35, "", "")) == ReplayCompat::OtherVersion);
  CHECK(st.compat_for(hdr(kStaticOwn, kRoomClassOwn, "", "")) == ReplayCompat::Ok);
  // through real files and the list (the board's badge comes from this compat): only our own plays
  const fs::path dir = sc.dir / "replays";
  fs::create_directories(dir);
  write_rec(dir, "own.blt2rep", hdr(kStaticOwn, kRoomClassOwn, kSimOwn, kClassOwn));
  write_rec(dir, "v35.blt2rep", hdr(kStatic35, kRoomClass35, kSim35, kClass35));
  write_rec(dir, "v35bios.blt2rep", hdr(kStatic35, kRoomClass35, kSim35, kClass35Bios));
  write_rec(dir, "unknown.blt2rep", hdr(kStatic35, kRoomClass35, kSimUnknown, kClass35));
  int seen = 0;
  for (const ReplayInfo& r : st.list()) {
    const std::string n = fs::u8path(r.path).filename().u8string();
    ++seen;
    if (n == "own.blt2rep") CHECK(r.compat == ReplayCompat::Ok);
    else CHECK(r.compat == ReplayCompat::OtherVersion);
    CHECK(r.compat != ReplayCompat::OtherBios);
  }
  CHECK_EQ(seen, 4);
}

TEST(tekrar35_server_refusal) {
  namespace srep = app::srep;
  const std::string w = "b12ecbfed8451c64", w35 = "8a690963694b936d";   // watch8 of 3.6 / of 3.5 (they differ)
  const std::string own = "b1b24b3e4cb01f8a", v35 = "84e646573558b940", unknown = "0123456789abcdef";
  CHECK(srep::playable(w35, own, w, own));        // own key
  CHECK(!srep::playable(w35, v35, w, own));       // the 3.5 key (the 4 Dec live files carry it): hidden
  CHECK(!srep::playable(w, v35, w, own));         // even with this build's watch8: the simulation decides
  CHECK(!srep::playable(w35, unknown, w, own));   // any other key: hidden
  CHECK(srep::playable(w, "", w, own));           // a file without sim (format 1, rev 1): watch8 as before
  CHECK(!srep::playable(w35, "", w, own));        // ... and 3.5's watch8 is not ours
}
