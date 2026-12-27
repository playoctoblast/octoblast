// [3.6 H-GUNLUK-YUKLE] a player's own app log to the dedicated server (docs/v36/H-GUNLUK-YUKLE.md): the scrubber's vectors (synthetic logs;
// no real log, path or name of a person is in this file), the packager (compression, the cap, shrinking from the old end), the request
// lines byte for byte as net/blt2-net/tests/golden/lobby_logs.txt has them (the Rust server wrote them), the answer readers with hostile
// input, and the whole upload through AppMachine against a fake server that speaks the real lines (every platform's file names, an older
// server, a server without the feature, the limits, a lost connection).
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/logs/log_upload.h"
#include "test_main.h"
#include "test_util.h"
#include "zstd.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

std::string golden_file(const char* name) {
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return std::string();
  return blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/" + name);
}

std::vector<std::string> golden(const char* prefix) {
  std::vector<std::string> out;
  const std::string file = golden_file("lobby_logs.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string l = file.substr(i, j - i);
    i = j + 1;
    if (l.empty() || l[0] == '#' || l.rfind(prefix, 0) != 0) continue;
    std::string rest = l.substr(std::string(prefix).size());
    while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
    out.push_back(rest);
  }
  return out;
}

std::string unzstd(const std::string& z) {
  const unsigned long long n = ZSTD_getFrameContentSize(z.data(), z.size());
  if (n == ZSTD_CONTENTSIZE_ERROR || n == ZSTD_CONTENTSIZE_UNKNOWN) return std::string();
  std::string out(size_t(n), '\0');
  const size_t r = ZSTD_decompress(&out[0], out.size(), z.data(), z.size());
  if (ZSTD_isError(r)) return std::string();
  out.resize(r);
  return out;
}

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// pseudo-random hex lines (poorly compressible), each one unique
std::string noise_lines(size_t bytes, uint32_t seed) {
  std::string out;
  uint32_t x = seed * 2654435761u + 1;
  size_t line = 0;
  while (out.size() < bytes) {
    char b[64];
    x = x * 1664525u + 1013904223u;
    const uint32_t y = x * 2246822519u;
    std::snprintf(b, sizeof b, "[blt2] line %zu %08x%08x\n", line++, x, y);
    out += b;
  }
  return out;
}

}  // namespace

// ===================================================== the scrubber =====================================================

TEST(logup_paths_names_and_addresses_are_replaced) {
  logup::ScrubCtx ctx;
  ctx.users = {"deniz"};
  ctx.devices = {"Denizs-MacBook-Air.local", "Denizs-MacBook-Air"};
  ctx.keep_ips = {"198.51.100.7"};
  logup::Strip st;
  const std::string in =
      "[blt2] log file: /Users/deniz/Library/Application Support/Octoblast/logs/app20.log (previous run: app20.prev.log)\n"
      "[blt2] settings C:\\Users\\Ay\xC5\x9F" "e Y\xC4\xB1lmaz\\AppData\\Roaming\\Octoblast\\launcher_settings.json\n"
      "[blt2] data /home/bob/.local/share/Octoblast/ and /Users/Shared/x and /Users/deniz.\n"
      "[blt2] host Denizs-MacBook-Air.local says hi, deniz joined, denizali is another word\n"
      "[net] peer 10.0.0.149:26700 server 198.51.100.7:26700 other 8.8.8.8 loop 127.0.0.1 mask 255.255.255.0 build 3.6.0.2250 cgnat 100.64.3.4\n"
      "[net] v6 fe80::1c2a:3b4c:5d6e:7f80%en0 global 2001:db8::1 loop ::1 clock 12:34:56 std::string Foo::Bar\n"
      "[net] mac 00:1a:2b:3c:4d:5e other aa-bb-cc-dd-ee-ff time 12:34:56.789\n"
      "[lobby] player_token=0123456789abcdef0123456789abcdef static be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9 id 0011223344556677\n"
      "[lobby] {\"rejoin_key\":\"AbCdEfGhIjKlMnOpQrStUvWx\",\"token\":\"abc\"} password=hunter2hunter2hunter2 token=ok tokens: 12\n";
  const std::string out = logup::scrub(in, ctx, &st);
  CHECK(has(out, "/Users/<user>/Library/Application Support/Octoblast/logs/app20.log"));
  CHECK(has(out, "C:\\Users\\<user>\\AppData\\Roaming\\Octoblast\\launcher_settings.json"));
  CHECK(has(out, "/home/<user>/.local/share/Octoblast/"));
  CHECK(has(out, "/Users/Shared/x"));
  CHECK(has(out, "host <device> says hi, <user> joined, denizali is another word"));   // whole tokens only
  CHECK(has(out, "peer <lan-ip>:26700 server 198.51.100.7:26700 other <ip> loop 127.0.0.1 mask 255.255.255.0 build 3.6.0.2250 cgnat <lan-ip>"));
  CHECK(has(out, "v6 <ipv6> global <ipv6> loop ::1 clock 12:34:56 std::string Foo::Bar"));
  CHECK(has(out, "mac <mac> other <mac> time 12:34:56.789"));
  CHECK(has(out, "player_token=<key> static be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9 id 0011223344556677"));
  CHECK(has(out, "\"rejoin_key\":\"<secret>\",\"token\":\"abc\"} password=<secret> token=ok tokens: 12"));
  for (const char* leak : {"deniz/", "Ay\xC5\x9F" "e", "Y\xC4\xB1lmaz", "bob", "Denizs", "10.0.0.149", "8.8.8.8", "100.64.3.4", "1c2a", "2001:db8",
                           "00:1a:2b", "aa-bb-cc", "0123456789abcdef0123456789abcdef", "AbCdEfGh", "hunter2"})
    CHECK(!has(out, leak));
  CHECK_EQ(st["home"], 4u);   // deniz (in the Mac path and the path-like text at the end), the Windows name, bob
  CHECK_EQ(st["lan_ip"], 2u);
  CHECK_EQ(st["ip"], 1u);
  CHECK_EQ(st["ipv6"], 2u);
  CHECK_EQ(st["mac"], 2u);
  CHECK_EQ(st["key"], 1u);
  CHECK_EQ(st["secret"], 2u);
  CHECK_EQ(st["device"], 1u);
  CHECK_EQ(st["user"], 1u);
  // nothing left to replace: a second pass changes nothing and counts nothing
  logup::Strip st2;
  CHECK_EQ(logup::scrub(out, ctx, &st2), out);
  CHECK(st2.empty());
}

TEST(logup_plain_log_lines_stay_as_they_are) {
  logup::ScrubCtx ctx;
  ctx.users = {"root", "user", "admin"};   // common words are never replaced outside a path
  const std::string in =
      "[blt2] fps 60.0 frame 12345 lat 33 ms /tmp/x/y.log C++ std::vector<Foo::Bar> 3.6.0 (2250) 1.2.3 0.0.0.0\n"
      "[app] room_join ok room=ODA-005 slot 3 \"player\":\"Ali\" user admin root\n"
      "[net] static=be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9be8db8a9 identity 73ee1ba6\n";
  logup::Strip st;
  CHECK_EQ(logup::scrub(in, ctx, &st), in);
  CHECK(st.empty());
  logup::Strip st2;
  CHECK_EQ(logup::scrub("", ctx, &st2), std::string());
  // a user name of a path that is only a common word is still a person's folder: replaced there
  CHECK(has(logup::scrub("/home/user/x /Users/admin/y", ctx, &st2), "/home/<user>/x /Users/<user>/y"));
}

TEST(logup_scrub_is_bounded_on_hostile_text) {
  logup::ScrubCtx ctx;
  ctx.users = {"abc"};
  // one 3 MiB line of near-misses: dots, colons, hex runs and path starts must not blow up (quadratic loops)
  std::string s;
  for (int i = 0; i < 100000; ++i) s += "1.2.3." + std::to_string(i % 7) + "::/Users//home\\users:aa-bb-cc-dd-ee-0";
  const auto t0 = std::chrono::steady_clock::now();
  logup::Strip st;
  const std::string out = logup::scrub(s, ctx, &st);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK(ms < 4000);
  CHECK(!out.empty());
}

// ===================================================== the packager =====================================================

TEST(logup_package_compresses_hashes_and_shrinks_from_the_old_end) {
  logup::ScrubCtx ctx;
  ctx.users = {"deniz"};
  logup::Input a, b;
  a.name = "app20.prev.log";
  a.text = "[blt2] previous run, home /Users/deniz/x\n" + noise_lines(2000, 1);
  a.mtime = 1796000000;
  b.name = "app20.log";
  b.text = noise_lines(3000, 2) + "[blt2] LAST LINE\n";
  b.mtime = 1796003000;
  logup::Packed p;
  std::string why;
  CHECK(logup::package({a, b}, ctx, 1796003600, &p, &why));
  CHECK(!p.shrunk);
  CHECK_EQ(p.files.size(), size_t(2));
  CHECK_EQ(p.files[0], std::string("app20.prev.log"));
  const std::string text = unzstd(p.zst);
  CHECK(has(text, "# ---- app20.prev.log ----\n"));
  CHECK(has(text, "# ---- app20.log ----\n"));
  CHECK(has(text, "/Users/<user>/x"));
  CHECK(!has(text, "deniz"));
  CHECK(has(text, "[blt2] LAST LINE\n"));
  CHECK_EQ(p.raw, uint64_t(text.size()));
  CHECK_EQ(p.strip["home"], 1u);
  const lchan::Key32 h = lchan::sha256(p.zst);
  CHECK_EQ(p.sha256, lchan::hex(h.data(), h.size()));
  CHECK_EQ(p.t1, int64_t(1796003600));
  CHECK_EQ(p.t0, int64_t(1796000000 - 3 * 3600));
  CHECK(p.zst.size() >= 4 && (unsigned char)p.zst[0] == 0x28 && (unsigned char)p.zst[1] == 0xB5 && (unsigned char)p.zst[2] == 0x2F && (unsigned char)p.zst[3] == 0xFD);
  // a cap far below the size: the old end goes, the newest lines stay, the text says so
  logup::Input big;
  big.name = "app20.log";
  big.text = noise_lines(3u << 20, 3) + "[blt2] NEWEST\n";
  logup::Packed q;
  CHECK(logup::package({big}, ctx, 1796003600, &q, &why, 100 * 1024));
  CHECK(q.shrunk);
  CHECK(q.zst.size() <= 100 * 1024);
  const std::string t2 = unzstd(q.zst);
  CHECK(has(t2, "# older lines were left out"));
  CHECK(has(t2, "[blt2] NEWEST\n"));
  CHECK(!has(t2, "line 0 "));
  CHECK(t2.size() > 50 * 1024);   // most of the cap is used, not a token amount
  // nothing to send; a cap nothing fits
  CHECK(!logup::package({}, ctx, 1, &q, &why));
  CHECK_EQ(why, std::string("empty"));
  logup::Input tiny;
  tiny.name = "x.log";
  tiny.text = "a\n";
  CHECK(!logup::package({tiny}, ctx, 1, &q, &why, 4));
  CHECK_EQ(why, std::string("too_big"));
  // file names are cleaned
  logup::Input odd;
  odd.name = "../../etc/passwd\n";
  odd.text = "x\n";
  CHECK(logup::package({odd}, ctx, 1, &q, &why));
  CHECK_EQ(q.files[0], std::string("etcpasswd"));
}

TEST(logup_read_tail_cuts_at_a_line_start) {
  test::Scratch dir("logup_tail");
  const std::string path = (dir.dir / "app20.log").u8string();
  {
    std::ofstream f(path, std::ios::binary);
    f << "AAAA first line\nBBBB second line\nCCCC third line\n";
  }
  std::string t;
  int64_t mt = 0;
  CHECK(logup::read_tail(path, 1u << 20, &t, &mt));
  CHECK_EQ(t, std::string("AAAA first line\nBBBB second line\nCCCC third line\n"));
  CHECK(mt > 1600000000);
  CHECK(logup::read_tail(path, 25, &t, &mt));   // a cut mid-line starts at the next line
  CHECK_EQ(t, std::string("CCCC third line\n"));
  CHECK(!logup::read_tail((dir.dir / "none.log").u8string(), 100, &t, &mt));
  { std::ofstream f((dir.dir / "empty.log").u8string(), std::ios::binary); }
  CHECK(!logup::read_tail((dir.dir / "empty.log").u8string(), 100, &t, &mt));
}

// ===================================================== the wire =====================================================

TEST(logup_request_lines_are_the_golden_lines) {
  const std::vector<std::string> req = golden("REQ");
  CHECK_EQ(req.size(), size_t(4));
  if (req.size() < 4) return;
  logup::Packed p;
  p.zst = std::string(123456, 'x');
  p.sha256 = std::string(64, 'a');
  p.sha256 = "abababababababababababababababababababababababababababababababab";
  p.raw = 1234567;
  p.strip = {{"mac", 0}, {"lan_ip", 12}, {"home", 3}};   // sorted by the map: home, lan_ip, mac
  p.files = {"app20.log", "app20.prev.log"};
  p.t0 = 1796000000;
  p.t1 = 1796003600;
  logup::Meta m;
  m.player = "Ali";
  m.room = "ODA-005";
  m.dev = std::string(32, '5') ;
  m.dev = "5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f";
  m.os = "macos";
  m.build = "3.6.0 (2250)";
  m.net = "0123456789abcdef";
  CHECK_EQ(logup::begin_line(p, m), req[0]);
  logup::Packed q;
  q.zst = std::string(100, 'x');
  q.sha256 = std::string(64, '0');
  m.player = "\xC5\x9E\"\xC3\xA7 \xC4\x9F";
  m.room = "";
  m.dev = "a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0";
  m.os = "android";
  m.build = "";
  m.net = "";
  CHECK_EQ(logup::begin_line(q, m), req[1]);
  const std::string up = "00112233445566770011223344556677";
  const uint8_t d1[] = {0x28, 0xb5, 0x2f, 0xfd, 0x01, 0x23};
  const uint8_t d2[] = {0xff};
  CHECK_EQ(logup::part_line(up, 0, d1, sizeof d1), req[2]);
  CHECK_EQ(logup::part_line(up, 16384, d2, sizeof d2), req[3]);
  // fields that break the format are not sent as they are
  logup::Meta bad;
  bad.room = "../../x y";
  bad.dev = "nothex";
  bad.net = "zz";
  const std::string line = logup::begin_line(q, bad);
  CHECK(has(line, "\"room\":\"....x y\"") == false);
  CHECK(has(line, "\"room\":\"xy\""));
  CHECK(has(line, "\"dev\":\"00000000000000000000000000000000\""));
  CHECK(has(line, "\"net\":\"\""));
  // the lobby codec sends the line as it is, a 3.5-style parse of it fails like for the other new requests
  ClientRequest r;
  r.kind = ClientRequest::Kind::Log;
  r.log_line = req[2];
  CHECK_EQ(to_json_line(r), req[2]);
  for (const std::string& l : req) {
    ClientRequest parsed;
    std::string err;
    CHECK(!parse_request(l, parsed, &err));   // the C++ LAN server knows no log request: "Gecersiz istek."
  }
}

TEST(logup_answers_are_the_golden_lines_and_hostile_input_is_refused) {
  const std::vector<std::string> resp = golden("RESP");
  CHECK_EQ(resp.size(), size_t(10));
  if (resp.size() < 10) return;
  const std::string up = "00112233445566770011223344556677";
  ServerResponse r;
  std::string why;
  CHECK(parse_response(resp[0], r, &why));
  CHECK(r.kind == ServerResponse::Kind::LogReady);
  logup::Ready rd;
  CHECK(logup::parse_ready(r.raw, &rd, &why));
  CHECK_EQ(rd.up, up);
  CHECK_EQ(rd.part_max, 16384u);
  CHECK_EQ(rd.max_bytes, uint64_t(4194304));
  CHECK_EQ(to_json_line(r), resp[0]);
  CHECK(parse_response(resp[1], r, &why));
  CHECK(r.kind == ServerResponse::Kind::LogAck);
  uint64_t next = 0;
  CHECK(logup::parse_ack(r.raw, up, &next, &why));
  CHECK_EQ(next, uint64_t(16384));
  CHECK(!logup::parse_ack(r.raw, std::string(32, 'a'), &next, &why));   // another upload's answer
  CHECK(parse_response(resp[2], r, &why));
  CHECK(r.kind == ServerResponse::Kind::LogDone);
  logup::Done d;
  CHECK(logup::parse_done(r.raw, up, &d, &why));
  CHECK_EQ(d.id, std::string("00112233"));
  CHECK_EQ(d.bytes, uint64_t(123456));
  // the errors: each code its class; no code = an older server
  const logup::Err want[] = {logup::Err::Bad, logup::Err::TooBig, logup::Err::Limit, logup::Err::Full, logup::Err::Busy, logup::Err::Off, logup::Err::Old};
  for (size_t i = 0; i < 7; ++i) {
    CHECK(parse_response(resp[3 + i], r, &why));
    CHECK(r.kind == ServerResponse::Kind::Error);
    CHECK(logup::error_class(r.code) == want[i]);
  }
  CHECK(logup::error_class(std::string("SOMETHING")) == logup::Err::Other);
  // hostile answers
  logup::Ready x;
  CHECK(!logup::parse_ready("{\"LogReady\":{\"up\":\"XYZ\",\"part_max\":16384,\"max_bytes\":4194304}}", &x, &why));
  CHECK(!logup::parse_ready("{\"LogReady\":{\"up\":\"" + up + "\",\"part_max\":0,\"max_bytes\":4194304}}", &x, &why));
  CHECK(!logup::parse_ready("{\"LogReady\":{\"up\":\"" + up + "\",\"part_max\":999999999,\"max_bytes\":4194304}}", &x, &why));   // above the app's own part size
  CHECK(!logup::parse_ready("{\"LogReady\":{\"up\":\"" + up + "\",\"part_max\":16384,\"max_bytes\":-1}}", &x, &why));
  CHECK(!logup::parse_ready("{\"LogReady\":{\"up\":\"" + up + "\",\"part_max\":16384}}", &x, &why));
  CHECK(!logup::parse_ready("{\"LogAck\":{}}", &x, &why));
  CHECK(!logup::parse_ready("{\"LogReady\":{},\"x\":1}", &x, &why));
  CHECK(!logup::parse_ready("not json", &x, &why));
  CHECK(!logup::parse_ack("{\"LogAck\":{\"up\":\"" + up + "\",\"next\":-5}}", up, &next, &why));
  CHECK(!logup::parse_ack("{\"LogAck\":{\"up\":\"" + up + "\",\"next\":99999999999}}", up, &next, &why));
  CHECK(!logup::parse_done("{\"LogDone\":{\"up\":\"" + up + "\",\"id\":\"../../etc\",\"bytes\":5}}", up, &d, &why));
  CHECK(!logup::parse_done("{\"LogDone\":{\"up\":\"" + up + "\",\"id\":\"00112233\",\"bytes\":99999999999}}", up, &d, &why));
}

// ===================================================== the whole upload through AppMachine =====================================================

namespace {

// a fake internet server with the log store's behaviour, speaking the real lines
class LogServer final : public LobbyClient {
 public:
  std::mutex mu;
  std::string mode = "on";   // on | old | off | limit | busy | full | too_big_ready | down | flaky (one lost connection at the second part)
  std::vector<std::string> lines;
  std::string received, up;
  uint64_t total = 0, got = 0;
  std::string want_sha;
  std::string player, room, dev, os, build, net;
  json::Value strip, files;
  bool finished = false;
  int requests = 0, other = 0;
  size_t longest = 0;
  bool dropped_once = false;
  std::string stored_id = "a1b2c3d4";

  LobbyResult request(const std::string&, int, const ClientRequest& r, int) override {
    std::lock_guard<std::mutex> lock(mu);
    LobbyResult out;
    if (r.kind != ClientRequest::Kind::Log) {
      ++other;
      out.ok = true;
      out.response.kind = ServerResponse::Kind::RoomList;
      return out;
    }
    ++requests;
    lines.push_back(r.log_line);
    longest = std::max(longest, r.log_line.size());
    if (mode == "down") {
      out.error.message = "down";
      return out;
    }
    out.ok = true;
    auto err = [&](const std::string& msg, const std::optional<std::string>& code) {
      out.response.kind = ServerResponse::Kind::Error;
      out.response.message = msg;
      out.response.code = code;
      return out;
    };
    if (mode == "old") return err("Gecersiz istek.", std::nullopt);
    if (mode == "off") return err("Bu sunucu gunluk kabul etmiyor.", std::string("LOG_OFF"));
    json::Value v;
    if (!json::parse(r.log_line, v) || !v.is_object() || v.members().size() != 1) return err("Gecersiz istek.", std::nullopt);
    const std::string verb = v.members()[0].first;
    const json::Value& b = v.members()[0].second;
    auto str = [&](const char* k) { const json::Value* x = b.find(k); return x && x->is_string() ? x->as_string() : std::string(); };
    if (verb == "LogBegin") {
      if (mode == "limit") return err("Bu baglantidan cok fazla gunluk gonderildi; biraz sonra tekrar dene.", std::string("LOG_LIMIT"));
      if (mode == "busy") return err("Sunucu mesgul; biraz sonra tekrar dene.", std::string("LOG_BUSY"));
      if (mode == "full") return err("Sunucunun gunluk alani dolu.", std::string("LOG_FULL"));
      total = uint64_t(b.find("total")->as_int());
      want_sha = str("sha256");
      player = str("player");
      room = str("room");
      dev = str("dev");
      os = str("os");
      build = str("build");
      net = str("net");
      if (const json::Value* s = b.find("strip")) strip = *s;
      if (const json::Value* f = b.find("files")) files = *f;
      if (total > 4u << 20) return err("Gunluk cok buyuk.", std::string("LOG_TOO_BIG"));
      received.clear();
      got = 0;
      finished = false;
      up = "0123456789abcdef0123456789abcdef";
      out.response.kind = ServerResponse::Kind::LogReady;
      out.response.raw = "{\"LogReady\":{\"up\":\"" + up + "\",\"part_max\":" + (mode == "too_big_ready" ? "100" : "16384") + ",\"max_bytes\":" +
                         (mode == "too_big_ready" ? "10" : "4194304") + "}}";
      return out;
    }
    if (verb == "LogPart") {
      if (str("up") != up) return err("Gecersiz gunluk istegi.", std::string("LOG_BAD"));
      const uint64_t off = uint64_t(b.find("offset")->as_int());
      if (mode == "flaky" && !dropped_once && off > 0) {   // the connection is lost once, after the part was taken
        dropped_once = true;
        std::string data;
        const std::string hx = str("data");
        for (size_t i = 0; i + 1 < hx.size(); i += 2) data += char(std::stoi(hx.substr(i, 2), nullptr, 16));
        if (off == got) {
          received += data;
          got += data.size();
        }
        out.ok = false;
        out.error.message = "lost";
        return out;
      }
      std::string data;
      const std::string hx = str("data");
      for (size_t i = 0; i + 1 < hx.size(); i += 2) data += char(std::stoi(hx.substr(i, 2), nullptr, 16));
      if (off < got) {   // a resent part: where to go on
        out.response.kind = ServerResponse::Kind::LogAck;
        out.response.raw = "{\"LogAck\":{\"up\":\"" + up + "\",\"next\":" + std::to_string(got) + "}}";
        return out;
      }
      if (off != got) return err("Gecersiz gunluk istegi.", std::string("LOG_BAD"));
      received += data;
      got += data.size();
      if (got >= total) {
        const lchan::Key32 h = lchan::sha256(received);
        if (lchan::hex(h.data(), h.size()) != want_sha) return err("Gecersiz gunluk istegi.", std::string("LOG_BAD"));
        finished = true;
        out.response.kind = ServerResponse::Kind::LogDone;
        out.response.raw = "{\"LogDone\":{\"up\":\"" + up + "\",\"id\":\"" + stored_id + "\",\"bytes\":" + std::to_string(got) + "}}";
        return out;
      }
      out.response.kind = ServerResponse::Kind::LogAck;
      out.response.raw = "{\"LogAck\":{\"up\":\"" + up + "\",\"next\":" + std::to_string(got) + "}}";
      return out;
    }
    return err("Gecersiz istek.", std::nullopt);
  }
};

class FakePlatform final : public PlatformServices {
 public:
  Os os_ = Os::MacOs;
  double t = 100.0;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class FakeLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override { return {}; }
};

class FakeLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

struct Rig {
  test::Scratch dir;
  FakePlatform plat;
  FakeLobby lobby;
  FakeLan lan;
  LogServer srv;
  std::unique_ptr<AppMachine> m;
  std::string data;
  explicit Rig(const std::string& name, Os os = Os::MacOs, bool inet = true) : dir(name) {
    plat.os_ = os;
    data = (dir.dir / "data").u8string();
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = data;
    env["USER"] = "deniz";
    env["HOSTNAME"] = "Denizs-MacBook-Air";
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.static_identity = "be8db8a9" + std::string(56, '1');
    cfg.version = "3.6.0";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    svc.lobby_client = &srv;
    m = std::make_unique<AppMachine>(cfg, svc);
    if (inet) m->apply(make_action(UiActionKind::SaveServerAddress, "198.51.100.7"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  void cmd(const std::string& c) { m->post_command(c); tick(); }
  bool wait_for(const std::function<bool()>& f) {
    for (int i = 0; i < 600; ++i) {
      tick();
      if (f()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
  UiLogUpload ui() { return m->snapshot().advanced.log_upload; }
  bool finished() {
    const UiLogUpState s = ui().state;
    return s == UiLogUpState::Done || s == UiLogUpState::Failed;
  }
  void put(const std::string& name, const std::string& text, bool in_logs = true) {
    const DataDirs& d = m->data_dirs();
    const std::string base = in_logs && !d.logs.empty() ? d.logs : d.root;
    fs::create_directories(fs::u8path(base));
    std::ofstream f(fs::u8path(base) / name, std::ios::binary);
    f << text;
  }
};

std::string sample_log() {
  return "[blt2] log file: /Users/deniz/Library/Application Support/Octoblast/logs/app20.log\n"
         "[net] lobby 10.0.0.83 -> 198.51.100.7:26700 token=0123456789abcdef0123456789abcdef host Denizs-MacBook-Air\n"
         "[blt2] 8 players in ODA-005, fps 60.0\n";
}

}  // namespace

TEST(logup_upload_end_to_end_on_a_desktop) {
  Rig r("logup_e2e");
  r.put("app20.prev.log", sample_log() + noise_lines(300000, 4));
  r.put("app20.log", sample_log() + "[blt2] THE LAST LINE\n");
  CHECK(r.ui().available);
  CHECK(r.ui().state == UiLogUpState::Idle);
  r.cmd("log_upload");
  CHECK(r.wait_for([&] { return r.finished(); }));
  const UiLogUpload u = r.ui();
  CHECK(u.state == UiLogUpState::Done);
  CHECK_EQ(u.id, std::string("a1b2c3d4"));
  CHECK(u.bytes > 0);
  CHECK(r.srv.finished);
  CHECK(r.srv.requests >= 4);   // a begin and several 16 KiB parts
  CHECK(r.srv.longest < 40 * 1024);
  const std::string text = unzstd(r.srv.received);
  CHECK(has(text, "# ---- app20.prev.log ----\n"));
  CHECK(has(text, "# ---- app20.log ----\n"));
  CHECK(has(text, "THE LAST LINE"));
  CHECK(has(text, "/Users/<user>/Library"));
  CHECK(has(text, "<lan-ip> -> 198.51.100.7:26700"));   // the lobby server's own address stays
  CHECK(has(text, "token=<key>"));
  CHECK(has(text, "host <device>"));
  for (const char* leak : {"deniz", "Denizs", "10.0.0.83", "0123456789abcdef0123456789abcdef"}) CHECK(!has(text, leak));
  // what travelled with it
  CHECK_EQ(r.srv.os, std::string("macos"));
  CHECK_EQ(r.srv.build, std::string("3.6.0"));
  CHECK_EQ(r.srv.net, std::string("be8db8a911111111"));
  CHECK_EQ(r.srv.dev.size(), size_t(32));
  CHECK(r.srv.dev != std::string(32, '0'));
  CHECK(!r.srv.player.empty());
  CHECK(r.srv.strip.find("home") != nullptr);
  CHECK(r.srv.files.is_array() && r.srv.files.items().size() == 3);   // the two files and the app's own log lines
  CHECK(has(text, "# ---- app-ring.log ----\n"));
  // a second press sends again (a new upload id each time is the server's business)
  r.cmd("log_upload");
  CHECK(r.wait_for([&] { return r.ui().state == UiLogUpState::Done && r.srv.requests > 8; }));
}

TEST(logup_names_the_room_the_app_was_in) {
  Rig r("logup_room");
  r.put("app20.log", sample_log());
  LobbySnapshot s;
  s.in_session = true;
  s.room_id = "ODA-007";
  s.room.room_id = "ODA-007";
  r.lobby.snap = s;
  r.tick();   // the 2 s sample
  r.plat.t += 3;
  r.tick();
  r.lobby.snap.reset();   // the room was left: the last one stays named
  r.cmd("log_upload");
  CHECK(r.wait_for([&] { return r.finished(); }));
  CHECK(r.ui().state == UiLogUpState::Done);
  CHECK_EQ(r.srv.room, std::string("ODA-007"));
}

TEST(logup_every_platform_reads_its_own_files) {
  struct Row { Os os; const char* prev; const char* cur; bool logs_dir; };
  const Row rows[] = {{Os::MacOs, "app20.prev.log", "app20.log", true},      {Os::Windows, "app20.prev.log", "app20.log", true},
                      {Os::Switch, "app20.prev.log", "app20.log", false},    {Os::Ps4, "app20.prev.log", "app20.log", false},
                      {Os::Android, "octoblast.prev.log", "octoblast.log", false}, {Os::IOS, "octoblast.prev.log", "octoblast.log", false}};
  for (const Row& row : rows) {
    Rig r(std::string("logup_os_") + std::to_string(int(row.os)), row.os);
    r.put(row.prev, "[blt2] previous start\n", row.logs_dir);
    r.put(row.cur, "[blt2] this start\n", row.logs_dir);
    r.cmd("log_upload");
    CHECK(r.wait_for([&] { return r.finished(); }));
    CHECK(r.ui().state == UiLogUpState::Done);
    const std::string text = unzstd(r.srv.received);
    CHECK(has(text, std::string("# ---- ") + row.prev + " ----\n"));
    CHECK(has(text, std::string("# ---- ") + row.cur + " ----\n"));
    CHECK(has(text, "this start"));
    const char* os = row.os == Os::MacOs ? "macos" : row.os == Os::Windows ? "windows" : row.os == Os::Switch ? "switch" : row.os == Os::Ps4 ? "ps4" : row.os == Os::Android ? "android" : "ios";
    CHECK_EQ(r.srv.os, std::string(os));
  }
  // the other platform's name is not read: a Mac does not send octoblast.log, a phone does not send app20.log
  Rig mac("logup_os_wrong", Os::MacOs);
  mac.put("octoblast.log", "[blt2] not this one\n");
  mac.cmd("log_upload");
  CHECK(mac.wait_for([&] { return mac.finished(); }));
  CHECK(mac.ui().state == UiLogUpState::Failed);
  CHECK_EQ(mac.ui().note, std::string("empty"));
  CHECK_EQ(mac.srv.requests, 0);
}

TEST(logup_refusals_have_their_own_note) {
  struct Row { const char* mode; const char* note; int requests; };
  const Row rows[] = {{"old", "old", 1}, {"off", "off", 1}, {"limit", "limit", 1}, {"busy", "busy", 1}, {"full", "full", 1}, {"down", "net", 1}};
  for (const Row& row : rows) {
    Rig r(std::string("logup_ref_") + row.mode);
    r.srv.mode = row.mode;
    r.put("app20.log", sample_log());
    r.cmd("log_upload");
    CHECK(r.wait_for([&] { return r.finished(); }));
    CHECK(r.ui().state == UiLogUpState::Failed);
    CHECK_EQ(r.ui().note, std::string(row.note));
    CHECK_EQ(r.srv.requests, row.requests);   // a refused begin is not asked again by itself
  }
  // a server that cannot take the size it was told
  Rig big("logup_ref_small");
  big.srv.mode = "too_big_ready";
  big.put("app20.log", sample_log());
  big.cmd("log_upload");
  CHECK(big.wait_for([&] { return big.finished(); }));
  CHECK(big.ui().state == UiLogUpState::Failed);
  CHECK_EQ(big.ui().note, std::string("too_big"));
  // no internet server address: no button, and a pressed command says so
  Rig no("logup_ref_noaddr", Os::MacOs, false);
  no.put("app20.log", sample_log());
  CHECK(!no.ui().available);
  no.cmd("log_upload");
  CHECK(no.ui().state == UiLogUpState::Failed);
  CHECK_EQ(no.ui().note, std::string("noserver"));
  CHECK_EQ(no.srv.requests, 0);
  // no log files at all
  Rig none("logup_ref_nofiles");
  none.cmd("log_upload");
  CHECK(none.wait_for([&] { return none.finished(); }));
  CHECK_EQ(none.ui().note, std::string("empty"));
  CHECK_EQ(none.srv.requests, 0);
}

TEST(logup_a_lost_connection_asks_the_part_again) {
  Rig r("logup_flaky");
  r.srv.mode = "flaky";
  r.put("app20.log", noise_lines(200000, 9));
  r.cmd("log_upload");
  CHECK(r.wait_for([&] { return r.finished(); }));
  CHECK(r.ui().state == UiLogUpState::Done);
  CHECK(r.srv.dropped_once);
  CHECK(r.srv.finished);
  CHECK(has(unzstd(r.srv.received), "[blt2] line 0 "));
  // never more than a few lost connections: a dead server ends with "net"
  Rig d("logup_dead_midway");
  d.srv.mode = "down";
  d.put("app20.log", sample_log());
  d.cmd("log_upload");
  CHECK(d.wait_for([&] { return d.finished(); }));
  CHECK_EQ(d.ui().note, std::string("net"));
}

TEST(logup_a_running_upload_is_not_started_twice) {
  Rig r("logup_twice");
  r.put("app20.log", noise_lines(300000, 5));
  r.m->post_command("log_upload");   // three presses in one frame: one upload
  r.m->post_command("log_upload");
  r.m->post_command("log_upload");
  r.tick();
  CHECK(r.wait_for([&] { return r.finished(); }));
  CHECK(r.ui().state == UiLogUpState::Done);
  int begins = 0;
  for (const std::string& l : r.srv.lines)
    if (l.rfind("{\"LogBegin\"", 0) == 0) ++begins;
  CHECK_EQ(begins, 1);
  // the UI's own action does the same as the command
  r.srv.lines.clear();
  r.m->apply(make_action(UiActionKind::LogUpload));
  CHECK(r.wait_for([&] { return r.ui().state == UiLogUpState::Done && !r.srv.lines.empty(); }));
  CHECK(!r.srv.lines.empty() && r.srv.lines[0].rfind("{\"LogBegin\"", 0) == 0);
}
