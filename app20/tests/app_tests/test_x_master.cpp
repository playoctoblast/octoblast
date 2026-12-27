// [3.7 X-MASTER] the client side of the server list and of a password server (docs/v37/X-MASTER.md): the request lines byte for byte as
// net/blt2-net/tests/golden/master_list.txt has them (the Rust server wrote them), the password's key and proof against the same vector,
// the answers (Servers, PwNonce, PwOk, the codes) with every golden line and with hostile input, where the list lives, the order by ping,
// the lobby protocol plumbing and the three settings keys.
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/lobby_chan.h"
#include "app/master/master_wire.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2::app;

namespace {

std::string golden_file(const char* name) {
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return std::string();
  return blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/" + name);
}

std::vector<std::string> golden(const char* prefix) {
  std::vector<std::string> out;
  const std::string file = golden_file("master_list.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string l = file.substr(i, j - i);
    i = j + 1;
    if (l.rfind(prefix, 0) != 0) continue;
    std::string rest = l.substr(std::string(prefix).size());
    while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
    out.push_back(rest);
  }
  return out;
}

// "k=v k=v ..." of the PW line (the password holds a space: it runs up to " sid=")
std::string pw_field(const std::string& line, const std::string& k) {
  const std::string tag = k + "=";
  const auto a = line.find(tag);
  if (a == std::string::npos) return std::string();
  const auto start = a + tag.size();
  const std::string stop = k == "password" ? " sid=" : " ";
  const auto b = line.find(stop, start);
  return line.substr(start, b == std::string::npos ? std::string::npos : b - start);
}

std::string servers_line(const std::string& entries, int total = 1, int pages = 1) {
  return "{\"Servers\":{\"servers\":[" + entries + "],\"total\":" + std::to_string(total) + ",\"page\":0,\"pages\":" + std::to_string(pages) + "}}";
}
std::string entry(const std::string& host, int port, const std::string& name, int proto = 2, bool pw = false, int players = 1) {
  return "{\"host\":\"" + host + "\",\"port\":" + std::to_string(port) + ",\"key\":\"" + std::string(64, 'a') + "\",\"name\":\"" + name +
         "\",\"version\":\"3.7.0\",\"proto\":" + std::to_string(proto) + ",\"players\":" + std::to_string(players) + ",\"rooms\":1,\"password\":" +
         (pw ? "true" : "false") + "}";
}

}  // namespace

TEST(x_master_request_lines_are_the_golden_lines) {
  const auto req = golden("REQ");
  CHECK_EQ(req.size(), size_t(3));
  if (req.size() != 3) return;
  CHECK_EQ(master::list_request(0), req[0]);
  CHECK_EQ(master::challenge_request(), req[1]);
  const auto pw = golden("PW");
  CHECK_EQ(pw.size(), size_t(1));
  if (pw.empty()) return;
  std::string raw;
  CHECK(lchan::unhex(pw_field(pw[0], "proof"), &raw) && raw.size() == 32);
  std::array<uint8_t, 32> proof{};
  std::copy(raw.begin(), raw.end(), proof.begin());
  CHECK_EQ(master::prove_request(proof), req[2]);
  // through the lobby protocol's ClientRequest, as the app sends it
  ClientRequest r;
  r.kind = ClientRequest::Kind::Master;
  r.log_line = master::list_request(0);
  CHECK_EQ(to_json_line(r), req[0]);
}

TEST(x_master_password_key_and_proof_match_the_server) {
  const auto pw = golden("PW");
  CHECK_EQ(pw.size(), size_t(1));
  if (pw.empty()) return;
  const std::string password = pw_field(pw[0], "password");
  CHECK_EQ(password, std::string("Parola-123 ş"));
  const auto key = master::derive_key(password);
  CHECK_EQ(lchan::hex(key.data(), key.size()), pw_field(pw[0], "key"));
  std::array<uint8_t, 16> sid{}, nonce{};
  std::string s, n;
  CHECK(lchan::unhex(pw_field(pw[0], "sid"), &s) && s.size() == 16);
  CHECK(lchan::unhex(pw_field(pw[0], "nonce"), &n) && n.size() == 16);
  std::copy(s.begin(), s.end(), sid.begin());
  std::copy(n.begin(), n.end(), nonce.begin());
  const auto proof = master::proof_of(key, sid, nonce);
  CHECK_EQ(lchan::hex(proof.data(), proof.size()), pw_field(pw[0], "proof"));
  // another session or another nonce: another proof (a replayed proof opens nothing)
  sid[0] ^= 1;
  CHECK(master::proof_of(key, sid, nonce) != proof);
  // the server's password-file rule
  CHECK(master::password_ok("a"));
  CHECK(master::password_ok(std::string(64, 'x')));
  CHECK(!master::password_ok(""));
  CHECK(!master::password_ok(std::string(65, 'x')));
  CHECK(!master::password_ok("tab\there"));
  CHECK(!master::password_ok("bad\xff"));
  CHECK(!master::password_ok("c1\xc2\x85"));   // U+0085 is a control character
  CHECK(master::password_ok("şifre ğüİ"));
}

TEST(x_master_answers_golden_lines) {
  const auto resp = golden("RESP");
  CHECK(resp.size() >= 9);
  if (resp.size() < 9) return;
  master::Page p;
  std::string why;
  CHECK(master::parse_servers(resp[0], &p, &why));
  CHECK_EQ(p.servers.size(), size_t(1));   // the IPv6 entry is skipped (the app's lobby client is IPv4)
  CHECK_EQ(p.skipped, size_t(1));
  CHECK_EQ(p.total, uint32_t(2));
  if (!p.servers.empty()) {
    const auto& e = p.servers[0];
    CHECK_EQ(e.addr(), std::string("198.51.100.20:26700"));
    CHECK_EQ(e.name, std::string("Sunucu \"A\" ş"));
    CHECK_EQ(e.version, std::string("3.7.0"));
    CHECK_EQ(e.proto, 2);
    CHECK_EQ(e.players, uint32_t(5));
    CHECK_EQ(e.rooms, uint32_t(2));
    CHECK(!e.password);
    CHECK_EQ(e.key, std::string("abababababababababababababababababababababababababababababababab"));
  }
  CHECK(master::parse_servers(resp[1], &p, &why));
  CHECK(p.servers.empty());
  std::array<uint8_t, 16> nonce{};
  CHECK(master::parse_nonce(resp[2], &nonce));
  CHECK_EQ(lchan::hex(nonce.data(), nonce.size()), std::string(32, '2'));
  CHECK(master::is_pw_ok(resp[3]));
  CHECK(!master::is_pw_ok(resp[2]));
  CHECK_EQ(master::error_code(resp[4]), std::string(master::kCodeLocked));
  CHECK_EQ(master::error_code(resp[5]), std::string(master::kCodeWrong));
  CHECK_EQ(master::error_code(resp[6]), std::string(master::kCodeRate));
  CHECK_EQ(master::error_code(resp[7]), std::string(master::kCodeListLimit));
  CHECK_EQ(master::error_code(resp[8]), std::string(master::kCodeNotServer));
  for (size_t i = 4; i < 9; ++i) CHECK(!master::parse_servers(resp[i], &p, &why));
  // the lobby protocol reads a Servers answer as its own kind with the whole line
  ServerResponse r;
  CHECK(parse_response(resp[0], r, &why));
  CHECK(r.kind == ServerResponse::Kind::Servers);
  CHECK_EQ(r.raw, resp[0]);
  CHECK(parse_response(resp[4], r, &why) && r.kind == ServerResponse::Kind::Error && r.code && *r.code == "SERVER_LOCKED");
}

TEST(x_master_hostile_lists) {
  master::Page p;
  std::string why;
  // more than a page: the whole answer is refused
  std::string many;
  for (int i = 0; i < 51; ++i) many += (i ? "," : "") + entry("198.51.100." + std::to_string(i + 1), 26700, "S");
  CHECK(!master::parse_servers(servers_line(many, 51), &p, &why));
  // a broken entry is dropped, not the list
  const std::string mixed = entry("198.51.100.1", 26700, "Iyi") + "," + entry("198.51.100.2", 0, "Port0") + "," +
                            entry("not-an-ip", 26700, "Ad") + "," + entry("198.51.100.3", 26700, "Iyi") + "," +
                            entry("198.51.100.1", 26700, "Kopya") + "," +
                            "{\"host\":\"198.51.100.4\",\"port\":26700,\"key\":\"XYZ\",\"name\":\"K\",\"version\":\"3.7.0\",\"proto\":2,\"players\":1,\"rooms\":1,\"password\":false}" +
                            "," + entry("198.51.100.5", 26700, "Cok", 2, false, 100000) + ",7";
  CHECK(master::parse_servers(servers_line(mixed, 8), &p, &why));
  CHECK_EQ(p.servers.size(), size_t(2));
  CHECK_EQ(p.skipped, size_t(6));
  // names are cleaned again; a version that is not digits and dots reads "?"
  const std::string odd = "{\"host\":\"198.51.100.9\",\"port\":26700,\"key\":\"" + std::string(64, 'b') +
                          "\",\"name\":\"A\\u0007B\\nC\",\"version\":\"3.7 beta\",\"proto\":2,\"players\":0,\"rooms\":0,\"password\":true}";
  CHECK(master::parse_servers(servers_line(odd), &p, &why));
  CHECK_EQ(p.servers.size(), size_t(1));
  if (!p.servers.empty()) {
    CHECK(p.servers[0].name.find('\n') == std::string::npos && p.servers[0].name.find('\x07') == std::string::npos);
    CHECK_EQ(p.servers[0].version, std::string("?"));
    CHECK(p.servers[0].password);
  }
  CHECK(!master::parse_servers("not json", &p, &why));
  CHECK(!master::parse_servers("{\"Servers\":{\"servers\":[],\"total\":0,\"page\":0,\"pages\":0}}", &p, &why));
  std::array<uint8_t, 16> n{};
  CHECK(!master::parse_nonce("{\"PwNonce\":{\"nonce\":\"zz\"}}", &n));
  CHECK(!master::parse_nonce("{\"PwNonce\":{\"nonce\":\"" + std::string(32, 'A') + "\"}}", &n));
}

TEST(x_master_pick_keeps_the_lists_master) {
  // XR-1: the list came from the master derived from the internet server; picking a row on another host must not move the master there
  const int mp = 26701;
  std::string inet = "203.0.113.7:26700", typed;                    // the project server, nothing typed
  const std::string from = master::master_addr(inet, typed, mp);    // ml.from: where the list came from
  std::string cache_from = from;                                    // settings.master_cache_from after the answer
  CHECK_EQ(from, std::string("203.0.113.7:26701"));
  const std::string picked = "198.51.100.9:27000";                  // a community server on another host
  const std::string pin = master::master_pin_on_pick(from, typed, picked, mp);
  CHECK_EQ(pin, from);
  inet = picked;                                                    // save_server_address
  if (!pin.empty()) typed = pin;                                    // settings.master_server
  // the next visit: the same master is asked and the cached list is still the one for it
  CHECK_EQ(master::master_addr(inet, typed, mp), from);
  CHECK(cache_from == master::master_addr(inet, typed, mp));
  // without the pin (the defect) the next master would be the picked host, where no master runs
  CHECK_EQ(master::master_addr(picked, "", mp), std::string("198.51.100.9:26701"));
  // a second pick from the same list: the typed master stays, nothing new is stored
  CHECK_EQ(master::master_pin_on_pick(from, typed, "192.0.2.4:26700", mp), std::string());
  // a row on the master's own host: the derived master does not move, nothing is stored (the default stays the default)
  CHECK_EQ(master::master_pin_on_pick(from, "", "203.0.113.7:26800", mp), std::string());
  // a typed "Liste adresi" (or BLT2_MASTER_SERVER) already wins: nothing is stored
  CHECK_EQ(master::master_pin_on_pick("192.0.2.50:5000", "192.0.2.50:5000", picked, mp), std::string());
  // no list source known: nothing is stored
  CHECK_EQ(master::master_pin_on_pick("", "", picked, mp), std::string());
}

TEST(x_master_address_and_order) {
  // no address ships: the internet server's host on the master port, or what the player typed
  CHECK_EQ(master::master_addr("", "", 26701), std::string());
  CHECK_EQ(master::master_addr("203.0.113.7:26700", "", 26701), std::string("203.0.113.7:26701"));
  CHECK_EQ(master::master_addr("oyun.ornek.net:27000", "", 26701), std::string("oyun.ornek.net:26701"));
  CHECK_EQ(master::master_addr("203.0.113.7:26700", "198.51.100.1:5000", 26701), std::string("198.51.100.1:5000"));
  std::vector<master::Entry> v(4);
  v[0].name = "yok";
  v[0].players = 8;
  v[1].name = "uzak";
  v[2].name = "yakin";
  v[3].name = "yok2";
  v[3].players = 1;
  std::vector<float> ping = {-1, 120, 20, -1};
  master::sort_by_ping(v, ping);
  CHECK_EQ(v[0].name, std::string("yakin"));
  CHECK_EQ(v[1].name, std::string("uzak"));
  CHECK_EQ(v[2].name, std::string("yok"));   // no answer: more players first
  CHECK_EQ(v[3].name, std::string("yok2"));
  CHECK(ping[0] == 20.0f && ping[1] == 120.0f && ping[2] < 0 && ping[3] < 0);
}

TEST(x_master_settings_keys) {
  Settings s;
  s.master_server = "198.51.100.1:26701";
  s.server_pw.emplace_back("203.0.113.7:26700", std::string(64, 'c'));
  master::Entry e;
  e.host = "198.51.100.20";
  e.port = 26700;
  e.key = std::string(64, 'd');
  e.name = "Sunucu A";
  e.version = "3.7.0";
  e.proto = 2;
  e.players = 3;
  e.rooms = 1;
  e.password = true;
  s.master_cache.push_back(e);
  s.master_cache_from = "198.51.100.1:26701";
  const std::string j = settings_to_json(s);
  CHECK(j.find("Parola") == std::string::npos);
  Settings back;
  std::string err;
  CHECK(settings_from_json(j, back, &err));
  CHECK_EQ(back.master_server, s.master_server);
  CHECK_EQ(back.server_pw.size(), size_t(1));
  if (!back.server_pw.empty()) CHECK(back.server_pw[0] == s.server_pw[0]);
  CHECK_EQ(back.master_cache.size(), size_t(1));
  if (!back.master_cache.empty()) {
    CHECK_EQ(back.master_cache[0].addr(), e.addr());
    CHECK(back.master_cache[0].password);
    CHECK_EQ(back.master_cache[0].players, uint32_t(3));
  }
  CHECK_EQ(back.master_cache_from, s.master_cache_from);
  // a default file has none of the keys (an older file stays byte-identical)
  const std::string d = settings_to_json(Settings{});
  CHECK(d.find("master_server") == std::string::npos && d.find("server_pw") == std::string::npos && d.find("master_cache") == std::string::npos);
  // hostile values are dropped, the rest of the file stays
  Settings h;
  CHECK(settings_from_json("{\"server_pw\":[{\"addr\":\"203.0.113.7\",\"key\":\"ABC\"},{\"addr\":\"bad addr\",\"key\":\"" + std::string(64, 'e') +
                               "\"},{\"addr\":\"203.0.113.8\",\"key\":\"" + std::string(64, 'E') + "\"},{\"addr\":\"203.0.113.9\",\"key\":\"" +
                               std::string(64, 'f') + "\"}],\"master_server\":\"x y\",\"player_name\":\"Bomber1\"}",
                           h, &err));
  CHECK_EQ(h.server_pw.size(), size_t(1));
  if (!h.server_pw.empty()) CHECK_EQ(h.server_pw[0].first, std::string("203.0.113.9:") + std::to_string(kDefaultLobbyPort));
  CHECK(h.master_server.empty());
  CHECK_EQ(h.player_name, std::string("Bomber1"));
}
