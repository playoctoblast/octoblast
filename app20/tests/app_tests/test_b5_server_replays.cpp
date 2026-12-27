// [B5-2] the client side of the server's stored replays (docs/v35/B5-2.md): the request lines byte for byte as
// net/blt2-net/tests/golden/lobby_replays.txt (B5-1) has them, the answer parsers with hostile input, the file check and the
// bounded download cache (resume, oldest-first eviction, foreign files left alone).
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/replay/server_replays.h"
#include "app/utf8.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

std::vector<std::string> golden(const char* prefix) {
  std::vector<std::string> out;
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return out;
  const std::string file = blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_replays.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string line = file.substr(i, j - i);
    if (line.rfind(prefix, 0) == 0) {
      std::string rest = line.substr(std::string(prefix).size());
      while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
      out.push_back(rest);
    }
    i = j + 1;
  }
  return out;
}
std::string gid() {   // the id the golden lines use
  const std::vector<std::string> r = golden("REQ");
  if (r.size() < 3) return std::string();
  const size_t k = r[2].find("\"id\":\"");
  return k == std::string::npos ? std::string() : r[2].substr(k + 6, 64);
}

std::string item_json(const std::string& id, const std::string& extra = "") {
  return "{\"id\":\"" + id + "\",\"created_unix\":1795000000,\"duration_ms\":412345,\"sets\":24669,\"players\":[{\"aid\":0,\"name\":\"Ali\"}]," +
         "\"bytes\":54321,\"watch\":\"b12ecbfed8451c64\",\"engine\":\"jit-a64\"" + extra + "}";
}
std::string list_json(const std::string& items, int page = 0, const std::string& more = "false", int total = 1) {
  return "{\"ReplayList\":{\"items\":[" + items + "],\"page\":" + std::to_string(page) + ",\"more\":" + more + ",\"total\":" + std::to_string(total) + "}}";
}
std::string hex_of(const std::string& b) {
  static const char* d = "0123456789abcdef";
  std::string o;
  for (unsigned char c : b) {
    o += d[c >> 4];
    o += d[c & 15];
  }
  return o;
}
std::string part_json(const std::string& id, uint64_t off, uint64_t total, const std::string& data_hex, const std::string& sha = std::string(64, 'a')) {
  return "{\"ReplayPart\":{\"id\":\"" + id + "\",\"offset\":" + std::to_string(off) + ",\"total\":" + std::to_string(total) + ",\"sha256\":\"" + sha +
         "\",\"data\":\"" + data_hex + "\"}}";
}

// a structurally valid stored file: "BLT2SRP1 {json}\n", an OPEN (0x0B), an ASSOC (0x0F), a SETUP (0x0C), `sets` SETS (0x0D) and the trailer
std::vector<uint8_t> make_file(const std::string& id, size_t extra_records = 3, const std::string& watch = "b12ecbfed8451c64", bool bad_type = false) {
  std::vector<uint8_t> body;
  auto rec = [&](uint8_t t, size_t len) {
    body.push_back(t);
    body.push_back(uint8_t(len));
    body.push_back(uint8_t(len >> 8));
    for (size_t i = 0; i < len; ++i) body.push_back(uint8_t(i * 7 + t));
  };
  rec(0x0B, 40);
  rec(0x0F, 24);
  rec(0x0C, 30);
  for (size_t i = 0; i < extra_records; ++i) rec(0x0D, 50);
  if (bad_type) rec(0x0A, 12);
  const size_t records = 3 + extra_records + (bad_type ? 1 : 0);
  const std::string head = "BLT2SRP1 {\"format\":1,\"match_id\":\"" + id + "\",\"created_unix\":1795000000,\"ds_epoch\":7,\"sets\":700,\"duration_ms\":11700," +
                           "\"sets_sha256\":\"" + std::string(64, '1') + "\",\"players\":[{\"aid\":0,\"name\":\"Ali\"},{\"aid\":1,\"name\":\"Bea\"}],\"watch\":\"" + watch +
                           "\",\"engine\":\"jit-a64\",\"end\":\"close\",\"records\":" + std::to_string(records) + "}\n";
  std::vector<uint8_t> f(head.begin(), head.end());
  f.insert(f.end(), body.begin(), body.end());
  const lchan::Key32 d = lchan::sha256(std::string(f.begin(), f.end()));
  f.push_back(0x00);
  f.push_back(0x20);
  f.push_back(0x00);
  f.insert(f.end(), d.begin(), d.end());
  return f;
}
std::string trailer_hex(const std::vector<uint8_t>& f) { return srep::sha256_hex(f.data(), f.size() - srep::kTrailerBytes); }
std::string id_of(char c) { return std::string(64, c); }

void touch_back(const fs::path& p, int secs_ago) {
  std::error_code ec;
  fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::seconds(secs_ago), ec);
}
}  // namespace

TEST(b5_request_lines_are_the_golden_lines) {
  const std::vector<std::string> req = golden("REQ");
  CHECK(req.size() == 4);
  if (req.size() < 4) return;
  const std::string id = gid();
  CHECK(srep::id_valid(id));
  CHECK_EQ(srep::list_request(0), req[0]);
  CHECK_EQ(srep::list_request(3), req[1]);
  CHECK_EQ(srep::get_request(id, 0), req[2]);
  CHECK_EQ(srep::get_request(id, 12288), req[3]);
  // and the lobby codec writes the same lines
  ClientRequest a;
  a.kind = ClientRequest::Kind::ListReplays;
  a.replay_page = 3;
  CHECK_EQ(to_json_line(a), req[1]);
  ClientRequest b;
  b.kind = ClientRequest::Kind::GetReplay;
  b.replay_id = id;
  b.replay_offset = 12288;
  CHECK_EQ(to_json_line(b), req[3]);
}

TEST(b5_golden_answers_parse) {
  const std::vector<std::string> resp = golden("RESP");
  CHECK(resp.size() == 7);
  if (resp.size() < 7) return;
  const std::string id = gid();
  srep::List l;
  std::string why;
  CHECK(srep::parse_list(resp[0], 0, &l, &why) == srep::Err::None);
  CHECK_EQ(l.items.size(), size_t(1));
  if (!l.items.empty()) {
    CHECK_EQ(l.items[0].id, id);
    CHECK_EQ(l.items[0].players.size(), size_t(2));
    CHECK_EQ(l.items[0].players[1].name, std::string("Bea"));
    CHECK_EQ(l.items[0].bytes, uint64_t(54321));
    CHECK_EQ(l.items[0].watch, std::string("b12ecbfed8451c64"));
  }
  CHECK(!l.more);
  CHECK(srep::parse_list(resp[1], 3, &l, &why) == srep::Err::None);
  CHECK(l.items.empty());
  CHECK(srep::parse_list(resp[1], 0, &l, &why) == srep::Err::Bad);   // the answer is for another page
  srep::Part p;
  CHECK(srep::parse_part(resp[2], id, 0, &p, &why) == srep::Err::None);
  CHECK_EQ(p.data.size(), size_t(10));
  CHECK_EQ(p.total, uint64_t(54321));
  CHECK(srep::parse_part(resp[2], id, 12288, &p, &why) == srep::Err::Bad);   // not the offset asked for
  CHECK(srep::parse_part(resp[2], id_of('1'), 0, &p, &why) == srep::Err::Bad);   // not the id asked for
  CHECK(srep::parse_list(resp[3], 0, &l, &why) == srep::Err::Off);
  CHECK(srep::parse_part(resp[4], id, 0, &p, &why) == srep::Err::NotFound);
  CHECK(srep::parse_part(resp[5], id, 0, &p, &why) == srep::Err::Busy);
  CHECK(srep::parse_part(resp[6], id, 0, &p, &why) == srep::Err::Bad);
  CHECK(srep::error_class(resp[3]) == srep::Err::Off);
  CHECK(srep::error_class(resp[0]) == srep::Err::None);
  // an older server: it does not know the request ("Gecersiz istek.", no code) or the line is no JSON
  CHECK(srep::error_class("{\"Error\":{\"message\":\"Gecersiz istek.\"}}") == srep::Err::Other);
  CHECK(srep::parse_list("not json", 0, &l, &why) == srep::Err::Other);
  CHECK(srep::parse_list("\"LeftRoom\"", 0, &l, &why) == srep::Err::Other);
  // the lobby codec keeps the whole line for them
  ServerResponse r;
  std::string err;
  CHECK(parse_response(resp[0], r, &err));
  CHECK(r.kind == ServerResponse::Kind::ReplayList);
  CHECK_EQ(r.raw, resp[0]);
  CHECK(parse_response(resp[2], r, &err));
  CHECK(r.kind == ServerResponse::Kind::ReplayPart);
  CHECK(parse_response(resp[3], r, &err));
  CHECK(r.kind == ServerResponse::Kind::Error);
  CHECK_EQ(r.code.value_or(""), std::string("REPLAY_OFF"));
}

TEST(b5_hostile_list_answers_are_refused) {
  srep::List l;
  std::string why;
  const std::string ok = id_of('a');
  CHECK(srep::parse_list(list_json(item_json(ok)), 0, &l, &why) == srep::Err::None);
  // ids: only 64 lower-case hex digits
  for (const std::string& bad : {std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'), std::string("../../etc/passwd"), std::string(),
                                 std::string(60, 'a') + "%2e%2e", std::string(63, 'a') + "/", std::string(63, 'a') + "g", std::string(64, ' ')})
    CHECK(srep::parse_list(list_json(item_json(bad)), 0, &l, &why) == srep::Err::Bad);
  // more than a page, a player count over 8, an aid out of range, a negative or fractional number, a wrong type
  std::string many;
  for (int i = 0; i < 25; ++i) many += (i ? "," : "") + item_json(ok);
  CHECK(srep::parse_list(list_json(many), 0, &l, &why) == srep::Err::Bad);
  std::string nine = "[";
  for (int i = 0; i < 9; ++i) nine += std::string(i ? "," : "") + "{\"aid\":" + std::to_string(i % 8) + ",\"name\":\"x\"}";
  nine += "]";
  std::string it = item_json(ok);
  it.replace(it.find("[{\"aid\":0,\"name\":\"Ali\"}]"), std::string("[{\"aid\":0,\"name\":\"Ali\"}]").size(), nine);
  CHECK(srep::parse_list(list_json(it), 0, &l, &why) == srep::Err::Bad);
  for (const char* from_to : {"\"aid\":0|\"aid\":8", "\"aid\":0|\"aid\":-1", "\"bytes\":54321|\"bytes\":-5", "\"bytes\":54321|\"bytes\":0",
                              "\"bytes\":54321|\"bytes\":4294967296", "\"bytes\":54321|\"bytes\":1e99", "\"bytes\":54321|\"bytes\":\"54321\"",
                              "\"sets\":24669|\"sets\":2.5", "\"duration_ms\":412345|\"duration_ms\":99999999999", "\"created_unix\":1795000000|\"created_unix\":-1",
                              "\"watch\":\"b12ecbfed8451c64\"|\"watch\":\"B12ECBFED8451C64\"", "\"watch\":\"b12ecbfed8451c64\"|\"watch\":\"b12e\"",
                              "\"engine\":\"jit-a64\"|\"engine\":\"jit-a65\"", "\"engine\":\"jit-a64\"|\"engine\":7"}) {
    std::string spec = from_to;
    const size_t bar = spec.find('|');
    std::string j = item_json(ok);
    const size_t at = j.find(spec.substr(0, bar));
    CHECK(at != std::string::npos);
    if (at == std::string::npos) continue;
    j.replace(at, bar, spec.substr(bar + 1));
    CHECK(srep::parse_list(list_json(j), 0, &l, &why) == srep::Err::Bad);
  }
  CHECK(srep::parse_list(list_json(item_json(ok), 0, "false", 10001), 0, &l, &why) == srep::Err::Bad);   // total over the server's own cap
  CHECK(srep::parse_list(list_json(item_json(ok), 0, "1", 1), 0, &l, &why) == srep::Err::Bad);          // `more` of the wrong type
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":[],\"page\":0}}", 0, &l, &why) == srep::Err::Bad);   // missing fields
  CHECK(srep::parse_list("{\"ReplayList\":{\"items\":{},\"page\":0,\"more\":false,\"total\":0}}", 0, &l, &why) == srep::Err::Bad);
  CHECK(srep::parse_list("{\"ReplayList\":{},\"Other\":1}", 0, &l, &why) == srep::Err::Other);   // not a single-key variant
  CHECK(srep::parse_list(std::string(70000, ' ') + list_json(""), 0, &l, &why) == srep::Err::Other);   // a line over 64 KiB
  // a name: control characters, bad UTF-8, a leading bracket and the length are cleaned before it reaches the screen
  std::string weird = item_json(ok);
  weird.replace(weird.find("\"Ali\""), 5, "\"[Sistem\\u0007\\u001b[31mAbcdefghijklmnop\"");
  CHECK(srep::parse_list(list_json(weird), 0, &l, &why) == srep::Err::None);
  if (!l.items.empty() && !l.items[0].players.empty()) {
    const std::string& n = l.items[0].players[0].name;
    CHECK(n.size() <= 40);
    CHECK(n.find('[') != 0);
    for (unsigned char c : n) CHECK(c >= 0x20 && c != 0x7f);
    CHECK_EQ(blt2::app::utf8::decode(n).size() <= 10, true);
  }
  CHECK_EQ(srep::clean_name(std::string("\xff\xfe" "ab\x01" "c")), std::string("abc"));
  CHECK_EQ(srep::clean_name("[[x"), std::string("x"));
  CHECK_EQ(srep::clean_name("Ayşe"), std::string("Ayşe"));
}

TEST(b5_hostile_part_answers_are_refused) {
  const std::string id = id_of('b');
  srep::Part p;
  std::string why;
  const std::string good = hex_of("hello");
  CHECK(srep::parse_part(part_json(id, 0, 100, good), id, 0, &p, &why) == srep::Err::None);
  CHECK_EQ(p.data.size(), size_t(5));
  CHECK(srep::parse_part(part_json(id, 5, 100, good), id, 0, &p, &why) == srep::Err::Bad);           // another offset
  CHECK(srep::parse_part(part_json(id, 0, 100, good), id_of('c'), 0, &p, &why) == srep::Err::Bad);   // another id
  CHECK(srep::parse_part(part_json(id, 0, 100, good.substr(0, 9)), id, 0, &p, &why) == srep::Err::Bad);   // odd hex length
  CHECK(srep::parse_part(part_json(id, 0, 100, "zz"), id, 0, &p, &why) == srep::Err::Bad);          // not hex
  CHECK(srep::parse_part(part_json(id, 0, 100, "AB"), id, 0, &p, &why) == srep::Err::Bad);          // upper case is not the protocol
  CHECK(srep::parse_part(part_json(id, 0, 100, ""), id, 0, &p, &why) == srep::Err::Bad);            // empty
  CHECK(srep::parse_part(part_json(id, 0, 3, good), id, 0, &p, &why) == srep::Err::Bad);            // more data than the file has
  CHECK(srep::parse_part(part_json(id, 0, 0, good), id, 0, &p, &why) == srep::Err::Bad);            // a total of 0
  CHECK(srep::parse_part(part_json(id, 0, 5, good), id, 0, &p, &why) == srep::Err::None);           // the part is the whole file
  CHECK(srep::parse_part(part_json(id, 0, 100, std::string(2 * 12289, 'a')), id, 0, &p, &why) == srep::Err::Bad);   // over 12 KiB
  CHECK(srep::parse_part(part_json(id, 0, 100, good, std::string(63, 'a')), id, 0, &p, &why) == srep::Err::Bad);    // a short hash
  CHECK(srep::parse_part(part_json(id, 0, 99999999999ull, good), id, 0, &p, &why) == srep::Err::Bad);               // total over the file cap
  CHECK(srep::parse_part("{\"ReplayPart\":{\"id\":\"" + id + "\",\"offset\":-1,\"total\":9,\"sha256\":\"" + std::string(64, 'a') + "\",\"data\":\"aa\"}}", id, 0, &p, &why) ==
        srep::Err::Bad);
  // a part of exactly 12 KiB is fine
  CHECK(srep::parse_part(part_json(id, 0, 20000, std::string(2 * 12288, 'a')), id, 0, &p, &why) == srep::Err::None);
}

TEST(b5_file_check_is_strict) {
  const std::string id = id_of('c');
  std::vector<uint8_t> f = make_file(id);
  srep::FileHead h;
  std::string why;
  CHECK(srep::check_file(f, id, &h, &why));
  CHECK_EQ(h.sets, uint32_t(700));
  CHECK_EQ(h.players.size(), size_t(2));
  CHECK_EQ(h.watch, std::string("b12ecbfed8451c64"));
  CHECK_EQ(h.records, uint32_t(6));
  CHECK(!srep::check_file(f, id_of('d'), &h, &why));   // another id than the one asked for
  // every byte covered: a flip anywhere breaks it (the trailer hash), and so do cuts and additions
  for (size_t i = 0; i < f.size(); i += 5) {
    std::vector<uint8_t> g = f;
    g[i] ^= 0x01;
    CHECK(!srep::check_file(g, id, nullptr, &why));
  }
  for (size_t cut : {size_t(1), size_t(34), size_t(35), size_t(36), size_t(120)}) {
    std::vector<uint8_t> g(f.begin(), f.end() - long(cut));
    CHECK(!srep::check_file(g, id, nullptr, &why));
  }
  std::vector<uint8_t> g = f;
  g.push_back(0);
  CHECK(!srep::check_file(g, id, nullptr, &why));
  // a record type outside the allowlist, even with a good trailer
  CHECK(!srep::check_file(make_file(id, 3, "b12ecbfed8451c64", true), id, nullptr, &why));
  // a missing magic, an empty file, a size over the cap
  CHECK(!srep::check_file({}, id, nullptr, &why));
  CHECK(!srep::check_file(std::vector<uint8_t>(srep::kFileMax + 70000, 'x'), id, nullptr, &why));
  std::vector<uint8_t> m = f;
  m[0] = 'X';
  CHECK(!srep::check_file(m, id, nullptr, &why));
}

TEST(b5_cache_download_resume_and_finish) {
  blt2::test::Scratch sc("b5-cache-1");
  const std::string dir = (sc.dir / "server_replays").u8string();
  srep::Cache c(dir, 1000000, 10);
  const std::string id = id_of('e');
  const std::vector<uint8_t> f = make_file(id, 40);
  CHECK(c.path_of("../x").empty());
  CHECK(c.path_of(std::string(64, 'E')).empty());
  CHECK(!c.has(id));
  CHECK_EQ(c.partial_size(id), uint64_t(0));
  // parts of 100 bytes; an offset that is not the partial file's size is refused; resume after the object is dropped
  size_t off = 0;
  std::string why;
  const size_t half = f.size() / 2;
  while (off < half) {
    const size_t n = std::min<size_t>(100, half - off);
    CHECK(c.append(id, off, std::vector<uint8_t>(f.begin() + long(off), f.begin() + long(off + n)), &why));
    off += n;
  }
  CHECK_EQ(c.partial_size(id), uint64_t(half));
  CHECK(!c.append(id, half + 7, std::vector<uint8_t>(10, 1), &why));
  CHECK(!c.append(id, 0, std::vector<uint8_t>(), &why));
  srep::Cache again(dir, 1000000, 10);   // the app was closed and opened: the partial file is still there
  CHECK_EQ(again.partial_size(id), uint64_t(half));
  off = half;
  while (off < f.size()) {
    const size_t n = std::min<size_t>(100, f.size() - off);
    CHECK(again.append(id, off, std::vector<uint8_t>(f.begin() + long(off), f.begin() + long(off + n)), &why));
    off += n;
  }
  // a wrong announced hash drops the partial file, the right one renames it
  CHECK(!again.finish(id, std::string(64, '0'), nullptr, &why));
  CHECK_EQ(again.partial_size(id), uint64_t(0));
  CHECK(!again.has(id));
  for (size_t o = 0; o < f.size(); o += 100)
    CHECK(again.append(id, o, std::vector<uint8_t>(f.begin() + long(o), f.begin() + long(std::min(f.size(), o + 100))), &why));
  srep::FileHead h;
  CHECK(again.finish(id, trailer_hex(f), &h, &why));
  CHECK(again.has(id));
  CHECK_EQ(again.partial_size(id), uint64_t(0));
  CHECK_EQ(h.sets, uint32_t(700));
  CHECK_EQ(blt2::test::read_file(again.path_of(id)), std::string(f.begin(), f.end()));
  // a file that is not a replay never gets its final name, even with the matching hash of its own bytes
  const std::string id2 = id_of('f');
  std::vector<uint8_t> junk(200, 'j');
  const std::string jh = srep::sha256_hex(junk.data(), junk.size() - 32);
  CHECK(again.append(id2, 0, junk, &why));
  CHECK(!again.finish(id2, jh, nullptr, &why));
  CHECK(!again.has(id2));
  // the whole folder holds only <64 hex>.b5r files
  for (const std::string& n : blt2::test::entries(dir)) CHECK(n.size() == 68 && n.substr(64) == ".b5r");
}

TEST(b5_cache_caps_evict_the_oldest_and_leave_foreign_files) {
  blt2::test::Scratch sc("b5-cache-2");
  const std::string dir = (sc.dir / "server_replays").u8string();
  fs::create_directories(dir);
  // foreign files in the folder (a note, a short name, an upper-case id, a nested folder): never listed, counted or removed
  blt2::test::write_file(fs::path(dir) / "notes.txt", std::string(5000, 'n'));
  blt2::test::write_file(fs::path(dir) / (std::string(64, 'A') + ".b5r"), std::string(5000, 'A'));
  blt2::test::write_file(fs::path(dir) / (std::string(64, 'a') + ".bak"), std::string(5000, 'a'));
  fs::create_directories(fs::path(dir) / "sub");
  srep::Cache c(dir, 3000, 100);   // 3000 bytes: files of 1000 bytes
  std::string why;
  auto add = [&](char ch, int age_s) {
    const std::string id = id_of(ch);
    CHECK(c.append(id, 0, std::vector<uint8_t>(1000, uint8_t(ch)), &why));
    fs::rename(fs::path(c.part_path_of(id)), fs::path(c.path_of(id)));
    touch_back(c.path_of(id), age_s);
  };
  add('1', 500);
  add('2', 400);
  add('3', 300);
  CHECK_EQ(c.stats().files, 3);
  CHECK_EQ(c.stats().bytes, uint64_t(3000));
  // a fourth part: the oldest whole file goes first, the cap is never exceeded after a write
  CHECK(c.append(id_of('4'), 0, std::vector<uint8_t>(1000, 4), &why));
  CHECK(!c.has(id_of('1')));
  CHECK(c.has(id_of('2')) && c.has(id_of('3')));
  CHECK(c.stats().bytes <= 3000);
  // the file being kept is never the one removed, even when it is the oldest
  c.evict(id_of('2'));
  CHECK(c.has(id_of('2')));
  // the file cap
  srep::Cache few(dir, 1000000, 1);
  few.evict(id_of('3'));
  CHECK(few.has(id_of('3')));
  CHECK(!few.has(id_of('2')));
  // foreign files are all still there, untouched
  CHECK_EQ(blt2::test::read_file(fs::path(dir) / "notes.txt").size(), size_t(5000));
  CHECK(fs::exists(fs::path(dir) / (std::string(64, 'A') + ".b5r")));
  CHECK(fs::exists(fs::path(dir) / (std::string(64, 'a') + ".bak")));
  CHECK(fs::is_directory(fs::path(dir) / "sub"));
  // old partial downloads are swept at the start; a fresh one stays
  const std::string old_id = id_of('7'), new_id = id_of('8');
  CHECK(few.append(old_id, 0, std::vector<uint8_t>(10, 1), &why));
  CHECK(few.append(new_id, 0, std::vector<uint8_t>(10, 1), &why));
  touch_back(few.part_path_of(old_id), 3 * 24 * 3600);
  few.sweep(0);
  CHECK_EQ(few.partial_size(old_id), uint64_t(0));
  CHECK_EQ(few.partial_size(new_id), uint64_t(10));
  // a part over the protocol's size, or a file growing past the cap, is refused
  CHECK(!few.append(id_of('9'), 0, std::vector<uint8_t>(srep::kPartMax + 1, 1), &why));
  CHECK(!few.append(id_of('9'), srep::kFileMax + 70000, std::vector<uint8_t>(10, 1), &why));
}

TEST(b5_the_players_own_replays_are_never_touched) {
  blt2::test::Scratch sc("b5-cache-3");
  const fs::path replays = sc.dir / "replays";
  fs::create_directories(replays);
  blt2::test::write_file(replays / "20261120-1.blt2rep", std::string(3000, 'r'));
  blt2::test::write_file(replays / (std::string(64, 'a') + ".b5r"), std::string(3000, 'q'));   // even a look-alike name in another folder
  srep::Cache c((sc.dir / "server_replays").u8string(), 1500, 1);
  std::string why;
  for (char ch : {'1', '2', '3'}) {
    CHECK(c.append(id_of(ch), 0, std::vector<uint8_t>(1000, 1), &why));
    fs::rename(fs::path(c.part_path_of(id_of(ch))), fs::path(c.path_of(id_of(ch))));
  }
  c.sweep(0);
  CHECK_EQ(blt2::test::entries(replays).size(), size_t(2));
  CHECK_EQ(blt2::test::read_file(replays / "20261120-1.blt2rep").size(), size_t(3000));
  CHECK(c.stats().bytes <= 1500);
}

// [B5-FMT2] format 2 (B5_PROTOCOL.md B.8): BLT2SRP2 with "format":2, "rev" >= 1 and the key "watch8"; format 1 still checks; a key this
// build does not know, a missing or zero rev, a mixed magic are refused; the per-file cap is 8 MiB (list items, parts, the file)
namespace {
std::vector<uint8_t> refile(std::vector<uint8_t> f, const std::string& magic, const std::string& from, const std::string& to) {
  std::string s(f.begin(), f.end() - long(srep::kTrailerBytes));
  std::memcpy(&s[0], magic.data(), 9);
  if (!from.empty()) {
    const size_t k = s.find(from);
    if (k != std::string::npos) s.replace(k, from.size(), to);
  }
  std::vector<uint8_t> g(s.begin(), s.end());
  const lchan::Key32 d = lchan::sha256(s);
  g.push_back(0x00);
  g.push_back(0x20);
  g.push_back(0x00);
  g.insert(g.end(), d.begin(), d.end());
  return g;
}
}  // namespace

TEST(b5fmt2_file_check_both_formats_and_the_versioned_header) {
  const std::string id = id_of('c');
  const std::vector<uint8_t> f1 = make_file(id);
  srep::FileHead h;
  std::string why;
  CHECK(srep::check_file(f1, id, &h, &why));
  CHECK_EQ(h.format, 1);
  const std::vector<uint8_t> f2 = refile(f1, "BLT2SRP2 ", "\"format\":1,", "\"format\":2,\"rev\":1,\"key\":\"watch8\",");
  CHECK(srep::check_file(f2, id, &h, &why));
  CHECK_EQ(h.format, 2);
  CHECK_EQ(h.sets, uint32_t(700));
  CHECK_EQ(h.watch, std::string("b12ecbfed8451c64"));
  // a later revision (additive keys) of format 2 with the same key: read
  CHECK(srep::check_file(refile(f2, "BLT2SRP2 ", "\"rev\":1,", "\"rev\":7,\"sim\":\"x\","), id, &h, &why));
  // refused: another key (REPLAY-SIMID's, not known to this build), no key, rev 0, no rev, a fraction
  for (const auto& ft : std::vector<std::pair<std::string, std::string>>{{"\"key\":\"watch8\"", "\"key\":\"sim1\""},
                                                                        {"\"key\":\"watch8\",", ""},
                                                                        {"\"rev\":1,", "\"rev\":0,"},
                                                                        {"\"rev\":1,", ""},
                                                                        {"\"rev\":1,", "\"rev\":1.5,"},
                                                                        {"\"key\":\"watch8\"", "\"key\":8"}}) {
    CHECK(!srep::check_file(refile(f2, "BLT2SRP2 ", ft.first, ft.second), id, nullptr, &why));
  }
  // mixed: SRP1 with a format-2 header, SRP2 with a format-1 header, format 1 with a key
  CHECK(!srep::check_file(refile(f2, "BLT2SRP1 ", "", ""), id, nullptr, &why));
  CHECK(!srep::check_file(refile(f1, "BLT2SRP2 ", "", ""), id, nullptr, &why));
  CHECK(!srep::check_file(refile(f1, "BLT2SRP1 ", "\"format\":1,", "\"format\":1,\"key\":\"watch8\","), id, nullptr, &why));
  CHECK(!srep::check_file(refile(f1, "BLT2SRP3 ", "\"format\":1,", "\"format\":3,"), id, nullptr, &why));
}

TEST(b5fmt2_the_per_file_cap_is_8_mib) {
  CHECK_EQ(srep::kFileMax, uint64_t(8) << 20);
  srep::List l;
  std::string why;
  const std::string ok = id_of('a');
  auto with_bytes = [&](uint64_t b) {
    std::string j = item_json(ok);
    j.replace(j.find("\"bytes\":54321"), 13, "\"bytes\":" + std::to_string(b));
    return srep::parse_list(list_json(j), 0, &l, &why);
  };
  CHECK(with_bytes(5u << 20) == srep::Err::None);                         // over B5-1's 4 MiB
  CHECK(with_bytes((8u << 20) + 65536) == srep::Err::None);               // the cap and its margin
  CHECK(with_bytes((8u << 20) + 65537) == srep::Err::Bad);
  srep::Part p;
  const std::string id = id_of('b');
  CHECK(srep::parse_part(part_json(id, (7u << 20), (8u << 20), hex_of("abc")), id, (7u << 20), &p, &why) == srep::Err::None);
  CHECK(srep::parse_part(part_json(id, 0, (8u << 20) + 65537, hex_of("abc")), id, 0, &p, &why) == srep::Err::Bad);
  // a file of 6 MiB (over B5-1's cap) passes the file check; one over the cap does not
  std::vector<uint8_t> big = make_file(id_of('d'), 6u * 1024 * 1024 / 53);
  CHECK(big.size() > (5u << 20) && big.size() < (8u << 20));
  CHECK(srep::check_file(big, id_of('d'), nullptr, &why));
  std::vector<uint8_t> over = make_file(id_of('d'), (8u << 20) / 53 + 2000);
  CHECK(over.size() > (8u << 20) + 65536);
  CHECK(!srep::check_file(over, id_of('d'), nullptr, &why));
}
