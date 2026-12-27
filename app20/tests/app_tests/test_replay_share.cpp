// [3.7 P-YEREL] "Sunucuya gönder" (docs/v37/P-YEREL.md; B5_PROTOCOL.md B.9): the request lines as the Rust lobby reads them
// (net/blt2-net/src/proto/lobby.rs ReplayUpBegin / ReplayUpPart), the answer readers with hostile input, the error classes (a 3.6
// server's code-less answer greys the button), the ListReplays `upload` flag and the items' `src` / `by` (a 3.6 server sends neither:
// the list reads as before), and the host's LAN recordings: the folder scan (only <64 hex>.b5r, nothing else touched) and the match
// of a local replay to its recording. Synthetic names and files only.
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/replay/replay_share.h"
#include "app/replay/server_replays.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

const std::string kUp = "0123456789abcdef0123456789abcdef";
std::string hid(char c) { return std::string(64, c); }

// a recording's header line and some bytes after it (read_head reads the line only)
void put_rec(const fs::path& dir, const std::string& id, int64_t created, uint64_t dur_ms, const std::vector<std::string>& names) {
  std::string ps;
  for (size_t i = 0; i < names.size(); ++i) ps += std::string(i ? "," : "") + "{\"aid\":" + std::to_string(i) + ",\"name\":\"" + names[i] + "\"}";
  const std::string head = "BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",\"match_id\":\"" + id + "\",\"created_unix\":" + std::to_string(created) +
                           ",\"ds_epoch\":7,\"sets\":2000,\"duration_ms\":" + std::to_string(dur_ms) + ",\"sets_sha256\":\"" + hid('0') +
                           "\",\"players\":[" + ps + "],\"watch\":\"0011223344556677\",\"engine\":\"jit-a64\",\"end\":\"close\",\"records\":9}\n";
  test::write_file(dir / (id + ".b5r"), head + std::string(500, 'x'));
}

// [3.7 Y-LANESIT] a whole `.b5p` v2 of one full point (net/blt2-net/src/replay_points.rs; test_g_sunucu_nokta.cpp's builder, cut down)
void p32le(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + size_t(i)] = uint8_t(v >> (8 * i));
}
void put_sha(std::vector<uint8_t>& out, const std::vector<uint8_t>& b, size_t from, size_t n, size_t at) {
  const lchan::Key32 d = lchan::sha256(std::string(reinterpret_cast<const char*>(b.data()) + from, n));
  std::memcpy(&out[at], d.data(), 32);
}
std::vector<uint8_t> one_point_file(const std::string& id_hex, uint32_t e, uint32_t n) {
  std::vector<uint8_t> c(112 + 400, 0);
  std::memcpy(c.data(), "B2DZ", 4);
  c[4] = 1;
  c[8] = 1;   // full
  c[9] = 2;   // point R
  p32le(c, 12, e);
  p32le(c, 16, n);
  for (int i = 0; i < 32; ++i) c[24 + size_t(i)] = uint8_t(n + uint32_t(i));
  p32le(c, 108, uint32_t(c.size()));
  for (size_t i = 112; i < c.size(); ++i) c[i] = uint8_t(i);
  std::vector<uint8_t> f(16, 0);
  std::memcpy(f.data(), "BLT2SRPT", 8);
  f[8] = 2;
  p32le(f, 12, e);
  std::vector<uint8_t> r(64, 0);
  std::memcpy(r.data(), "PNT2", 4);
  p32le(r, 4, n);
  r[8] = 1;
  p32le(r, 12, 0xFFFFFFFFu);
  p32le(r, 16, uint32_t(c.size()));
  put_sha(r, c, 0, c.size(), 28);
  f.insert(f.end(), r.begin(), r.end());
  f.insert(f.end(), c.begin(), c.end());
  std::vector<uint8_t> t(48, 0);
  std::memcpy(t.data(), "BLT2SRPE", 8);
  p32le(t, 8, 1);
  for (size_t i = 0; i < 32; ++i) t[16 + i] = uint8_t(std::stoi(id_hex.substr(i * 2, 2), nullptr, 16));
  f.insert(f.end(), t.begin(), t.end());
  f.resize(f.size() + 32);
  put_sha(f, f, 0, f.size() - 32, f.size() - 32);
  return f;
}

}  // namespace

// [3.7 Y-LANESIT] YUKLENEN-TEKRAR-NOKTA: the begin line names the points only when there are some; the server's capability and
// the Done answer's `points` are additive (anything but true = no); ReplayUpReady / ReplayUpAck may go past 8 MiB (file + points)
// but not past kUploadMax; the points beside a recording are read only whole, of this match and within the cap.
TEST(rshare_round_points_go_up_with_the_recording) {
  CHECK(rshare::begin_line(70, hid('b'), "lan", "").find("points") == std::string::npos);
  const std::string b = rshare::begin_line(9000, hid('a'), "lan", "", 4000);
  json::Value v;
  CHECK(json::parse(b, v, nullptr));
  const json::Value* body = v.find("ReplayUpBegin");
  CHECK(body && body->find("points") && body->find("points")->as_int() == 4000);
  srep::List l;
  std::string why;
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[],\"page\":0,\"more\":false,\"total\":0,\"upload\":true}}", 0, &l, &why) == srep::Err::None);
  CHECK(l.upload && !l.upload_points);
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[],\"page\":0,\"more\":false,\"total\":0,\"upload\":true,\"upload_points\":true}}", 0, &l, &why) ==
        srep::Err::None);
  CHECK(l.upload && l.upload_points);
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[],\"page\":0,\"more\":false,\"total\":0,\"upload_points\":true}}", 0, &l, &why) == srep::Err::None);
  CHECK(!l.upload_points);   // never without uploads
  rshare::Ready rd;
  CHECK(rshare::parse_ready("{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":16384,\"max_bytes\":16777216}}", &rd, &why));
  CHECK(rd.max_bytes == rshare::kUploadMax);
  CHECK(!rshare::parse_ready("{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":16384,\"max_bytes\":16777217}}", &rd, &why));
  uint64_t next = 0;
  CHECK(rshare::parse_ack("{\"ReplayUpAck\":{\"up\":\"" + kUp + "\",\"next\":9000000}}", kUp, &next, &why) && next == 9000000);
  rshare::Done d;
  CHECK(rshare::parse_done("{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"" + hid('c') + "\",\"stored\":true}}", kUp, &d, &why));
  CHECK(d.stored && !d.points);
  CHECK(rshare::parse_done("{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"" + hid('c') + "\",\"stored\":true,\"points\":true}}", kUp, &d, &why));
  CHECK(d.points);
  CHECK(rshare::parse_done("{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"" + hid('c') + "\",\"stored\":true,\"points\":1}}", kUp, &d, &why));
  CHECK(!d.points);
  // the points beside a recording
  test::Scratch s("rshare-points");
  const std::string id = hid('7'), other = hid('8');
  const fs::path rec = s.dir / (id + ".b5r");
  test::write_file(rec, "x");
  CHECK(rshare::read_points_beside(test::S(rec), id).empty());   // none
  const std::vector<uint8_t> good = one_point_file(id, 5, 64);
  {
    std::ofstream o(s.dir / (id + ".b5p"), std::ios::binary);
    o.write(reinterpret_cast<const char*>(good.data()), std::streamsize(good.size()));
  }
  CHECK(rshare::read_points_beside(test::S(rec), id) == good);
  CHECK(rshare::read_points_beside(test::S(rec), "../" + id).empty());   // never a path from anything but a valid id
  std::vector<uint8_t> bad = good;
  bad[200] ^= 1;
  {
    std::ofstream o(s.dir / (id + ".b5p"), std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(bad.data()), std::streamsize(bad.size()));
  }
  CHECK(rshare::read_points_beside(test::S(rec), id).empty());   // damaged: the file goes alone
  const std::vector<uint8_t> foreign = one_point_file(other, 5, 64);
  {
    std::ofstream o(s.dir / (id + ".b5p"), std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(foreign.data()), std::streamsize(foreign.size()));
  }
  CHECK(rshare::read_points_beside(test::S(rec), id).empty());   // another match's points
}

TEST(rshare_lines_are_the_lobby_requests) {
  const std::string b = rshare::begin_line(123456, hid('a'), "lan", "Ay\xC5\x9F" "e");
  json::Value v;
  CHECK(json::parse(b, v, nullptr));
  const json::Value* body = v.find("ReplayUpBegin");
  CHECK(body && body->is_object());
  if (body) {
    CHECK_EQ(body->find("total")->as_int(), int64_t(123456));
    CHECK_EQ(body->find("sha256")->as_string(), hid('a'));
    CHECK_EQ(body->find("src")->as_string(), std::string("lan"));
    CHECK_EQ(body->find("by")->as_string(), std::string("Ay\xC5\x9F" "e"));
  }
  // no name: no `by` (the server's serde default)
  CHECK(rshare::begin_line(70, hid('b'), "lan", "").find("\"by\"") == std::string::npos);
  // a name is cleaned as the lobby's (no control characters, at most 10 characters)
  const std::string dirty = rshare::begin_line(70, hid('b'), "lan", "Ali\n\x01VeryLongNameHere");
  CHECK(dirty.find("\\n") == std::string::npos && dirty.find("\\u0001") == std::string::npos);
  const uint8_t data[3] = {0x00, 0xAB, 0xFF};
  CHECK_EQ(rshare::part_line(kUp, 16384, data, 3),
           std::string("{\"ReplayUpPart\":{\"up\":\"" + kUp + "\",\"offset\":16384,\"data\":\"00abff\"}}"));
}

TEST(rshare_answers_are_read_strictly) {
  rshare::Ready rd;
  std::string why;
  CHECK(rshare::parse_ready("{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":16384,\"max_bytes\":8388608}}", &rd, &why));
  CHECK_EQ(rd.up, kUp);
  CHECK_EQ(rd.part_max, uint32_t(16384));
  CHECK_EQ(rd.max_bytes, uint64_t(8388608));
  for (const std::string& bad : std::vector<std::string>{
           "{\"ReplayUpReady\":{\"up\":\"XYZ\",\"part_max\":16384,\"max_bytes\":8388608}}",
           "{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":0,\"max_bytes\":8388608}}",
           "{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":99999,\"max_bytes\":8388608}}",
           "{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":16384,\"max_bytes\":99999999999}}",
           "{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":16384.5,\"max_bytes\":8388608}}",
           "{\"LogReady\":{\"up\":\"" + kUp + "\",\"part_max\":16384,\"max_bytes\":8388608}}",
           "not json", "", std::string(5000, '{')}) {
    CHECK(!rshare::parse_ready(bad, &rd, &why));
  }
  uint64_t next = 0;
  CHECK(rshare::parse_ack("{\"ReplayUpAck\":{\"up\":\"" + kUp + "\",\"next\":32768}}", kUp, &next, &why));
  CHECK_EQ(next, uint64_t(32768));
  CHECK(!rshare::parse_ack("{\"ReplayUpAck\":{\"up\":\"" + std::string(32, 'f') + "\",\"next\":32768}}", kUp, &next, &why));   // another upload
  CHECK(!rshare::parse_ack("{\"ReplayUpAck\":{\"up\":\"" + kUp + "\",\"next\":-1}}", kUp, &next, &why));
  rshare::Done d;
  CHECK(rshare::parse_done("{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"" + hid('5') + "\",\"stored\":true}}", kUp, &d, &why));
  CHECK_EQ(d.id, hid('5'));
  CHECK(d.stored);
  CHECK(rshare::parse_done("{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"" + hid('5') + "\",\"stored\":false}}", kUp, &d, &why));
  CHECK(!d.stored);
  CHECK(!rshare::parse_done("{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"../x\",\"stored\":true}}", kUp, &d, &why));
  CHECK(!rshare::parse_done("{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"" + hid('5') + "\"}}", kUp, &d, &why));
  // the error classes: a 3.6 server answers an unknown request without a code (never sent one: the probe decides first)
  CHECK(rshare::error_class(std::nullopt) == rshare::Err::Off);
  CHECK(rshare::error_class(std::string("REPLAY_UP_OFF")) == rshare::Err::Off);
  CHECK(rshare::error_class(std::string("REPLAY_UP_LIMIT")) == rshare::Err::Limit);
  CHECK(rshare::error_class(std::string("REPLAY_UP_BUSY")) == rshare::Err::Busy);
  CHECK(rshare::error_class(std::string("REPLAY_UP_TOO_BIG")) == rshare::Err::TooBig);
  CHECK(rshare::error_class(std::string("REPLAY_UP_INVALID")) == rshare::Err::Invalid);
  CHECK(rshare::error_class(std::string("REPLAY_UP_BAD")) == rshare::Err::Bad);
  CHECK(rshare::error_class(std::string("SOMETHING")) == rshare::Err::Other);
  CHECK_EQ(std::string(rshare::err_note(rshare::Err::Limit)), std::string("limit"));
}

TEST(rshare_the_list_says_whether_the_server_takes_uploads) {
  srep::List l;
  std::string why;
  // a 3.6 server: no flag, no src / by: the list reads as before
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[],\"page\":0,\"more\":false,\"total\":0}}", 0, &l, &why) == srep::Err::None);
  CHECK(!l.upload);
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[],\"page\":0,\"more\":false,\"total\":0,\"upload\":true}}", 0, &l, &why) == srep::Err::None);
  CHECK(l.upload);
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[],\"page\":0,\"more\":false,\"total\":0,\"upload\":\"yes\"}}", 0, &l, &why) == srep::Err::None);
  CHECK(!l.upload);   // anything but true is no
  const std::string item = "{\"id\":\"" + hid('c') +
                           "\",\"created_unix\":1800000000,\"duration_ms\":60000,\"sets\":3600,\"players\":[{\"aid\":0,\"name\":\"Ali\"}],"
                           "\"bytes\":5000,\"watch\":\"0011223344556677\",\"engine\":\"jit-a64\"";
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[" + item + ",\"src\":\"lan\",\"by\":\"Ay\\n\\u202ese\"}],\"page\":0,\"more\":false,\"total\":1,\"upload\":true}}", 0,
                         &l, &why) == srep::Err::None);
  CHECK(l.items.size() == 1);
  if (!l.items.empty()) {
    CHECK_EQ(l.items[0].src, std::string("lan"));
    CHECK(!l.items[0].by.empty());
    CHECK(l.items[0].by.find('\n') == std::string::npos);
  }
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[" + item + ",\"src\":\"mars\",\"by\":\"X\"}],\"page\":0,\"more\":false,\"total\":1}}", 0, &l, &why) ==
        srep::Err::None);
  if (!l.items.empty()) CHECK_EQ(l.items[0].src, std::string("lan"));   // an unknown place shows as LAN
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[" + item + ",\"by\":\"X\"}],\"page\":0,\"more\":false,\"total\":1}}", 0, &l, &why) == srep::Err::None);
  if (!l.items.empty()) CHECK(l.items[0].src.empty() && l.items[0].by.empty());   // `by` without `src` is ignored
}

TEST(rshare_the_host_recordings_are_found_and_matched_to_local_replays) {
  test::Scratch s("rshare-scan");
  const fs::path dir = s.dir / "lan_replays";
  fs::create_directories(dir);
  // a match 21:00:00 - 21:05:00 (file written at its end), another 22:00:00 - 22:03:00
  const int64_t t0 = 1800000000;
  put_rec(dir, hid('1'), t0 + 300, 300000, {"Ali", "Bea", "Cem"});
  put_rec(dir, hid('2'), t0 + 3600 + 180, 180000, {"Ali", "Dov"});
  // things the scan leaves alone
  test::write_file(dir / "notes.txt", "x");
  test::write_file(dir / (hid('3') + ".b5p"), "x");
  test::write_file(dir / (std::string(64, 'G') + ".b5r"), "x");
  test::write_file(dir / (hid('4') + ".b5r"), "BLT2RPL1 not a recording");
  put_rec(dir, hid('5'), t0, 1000, {"Eve"});
  fs::rename(dir / (hid('5') + ".b5r"), dir / (hid('6') + ".b5r"));   // a name that is not its id
  const std::vector<rshare::LanFile> f = rshare::scan(dir.u8string());
  CHECK_EQ(f.size(), size_t(2));
  int i1 = -1, i2 = -1;
  for (size_t i = 0; i < f.size(); ++i) {
    if (f[i].id == hid('1')) i1 = int(i);
    if (f[i].id == hid('2')) i2 = int(i);
  }
  CHECK(i1 >= 0 && i2 >= 0);
  // the local replay of the first match (started 2 s later on this device, 4:56 long)
  CHECK_EQ(rshare::match_local(f, t0 + 2, 296000, {"Ali", "Bea"}), i1);
  CHECK_EQ(rshare::match_local(f, t0 + 3601, 178000, {"Dov"}), i2);
  // a partial replay (no length): the first recording that ended after its start
  CHECK_EQ(rshare::match_local(f, t0 + 3590, 0, {"Ali"}), i2);
  // no name in common, or no overlap: none
  CHECK_EQ(rshare::match_local(f, t0 + 2, 296000, {"Zed"}), -1);
  CHECK_EQ(rshare::match_local(f, t0 + 8000, 100000, {"Ali"}), -1);
  CHECK_EQ(rshare::match_local(f, 0, 100000, {"Ali"}), -1);
  // [3.7 P-YEREL-PARTI] a Party row (need_name false): the time alone, so the Party board's seat names need not be in the recording
  CHECK_EQ(rshare::match_local(f, t0 + 2, 296000, {"Zed"}, false), i1);
  CHECK_EQ(rshare::match_local(f, t0 + 2, 296000, {}, false), i1);
  CHECK_EQ(rshare::match_local(f, t0 + 8000, 100000, {}, false), -1);   // still no overlap: none
  // the folder's other files were not touched
  CHECK(fs::exists(dir / "notes.txt") && fs::exists(dir / (hid('3') + ".b5p")) && fs::exists(dir / (hid('4') + ".b5r")));
  // no folder: nothing
  CHECK(rshare::scan((s.dir / "none").u8string()).empty());
  CHECK(rshare::scan("").empty());
}
