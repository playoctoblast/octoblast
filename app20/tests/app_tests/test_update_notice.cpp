// app20/tests/app_tests/test_update_notice.cpp -- [3.5 SURUM-BILDIRIM] "Yeni sürüm var" (ruling 265; docs/v35/SURUM-BILDIRIM.md).
//
// * net/blt2-net/tests/golden/lobby_latest.txt (tests/surum_bildirim.rs latest_lines_for_the_cpp_app, serde's lines) parsed and re-emitted
//   byte for byte: RoomList.latest after rooms, with and without a download line, and the line of a server without the feature.
// * The server's text is untrusted: a hostile or malformed `latest` never breaks the room list; a bad version or build drops the notice, a
//   bad download line drops only the line (control characters, escapes, line breaks, bidi overrides, zero-width characters, invalid
//   UTF-8, overlong forms, more than 120 characters).
// * ui/update_notice.h: the build comparison (only a higher build counts; no own build = never) and once per start.
// * The İnternetten Oyna poller keeps the highest announced build of the run, across polls without it and across address changes.
#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"
#include "test_main.h"
#include "app/latest_text.h"
#include "ui/update_notice.h"

using namespace blt2;
using namespace blt2::app;

namespace {

// net/blt2-net/tests/golden/lobby_latest.txt; compared with the file when the source tree is next to the build
const char* kGoldenLatest = R"GOLDEN(RESP {"RoomList":{"rooms":[{"room_id":"ODA-001","room_name":"Cuma Aksami","host_name":"Ali","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"dedicated"}],"latest":{"version":"3.6","build":2001,"download":"octoblast.example/indir"}}}
RESP {"RoomList":{"rooms":[],"latest":{"version":"3.6","build":2001,"download":"İndir: örnek.org/sürüm"}}}
RESP {"RoomList":{"rooms":[{"room_id":"ODA-002","room_name":"Cuma Aksami","host_name":"Ali","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"dedicated"}],"latest":{"version":"3.5.1","build":1950}}}
RESP {"RoomList":{"rooms":[{"room_id":"ODA-003","room_name":"Cuma Aksami","host_name":"Ali","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"dedicated"}]}}
)GOLDEN";

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// a RoomList line with `latest` = the given JSON text
ServerResponse list_with(const std::string& latest_json, bool* ok = nullptr) {
  ServerResponse r;
  std::string err;
  const bool k = parse_response(R"({"RoomList":{"rooms":[],"latest":)" + latest_json + "}}", r, &err);
  if (!k) std::fprintf(stderr, "  parse failed: %s\n", err.c_str());
  if (ok) *ok = k;
  return r;
}

}  // namespace

TEST(update_notice_golden_lines_round_trip_byte_identical) {
  std::istringstream in(kGoldenLatest);
  std::string line;
  std::vector<std::string> lines;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    lines.push_back(line);
    CHECK(line.rfind("RESP ", 0) == 0);
    ServerResponse r;
    std::string err;
    const bool ok = parse_response(line.substr(5), r, &err);
    if (!ok) std::fprintf(stderr, "  parse_response failed (%s): %s\n", err.c_str(), line.c_str());
    CHECK(ok);
    CHECK_EQ(to_json_line(r), line.substr(5));
  }
  CHECK_EQ(lines.size(), size_t(4));
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut != std::string::npos) {
    const std::string file = read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_latest.txt");
    if (!file.empty()) CHECK_EQ(file, std::string(kGoldenLatest));
  }
  ServerResponse r;
  std::string err;
  CHECK(parse_response(lines[0].substr(5), r, &err));
  CHECK(r.rooms.size() == 1 && r.latest && r.latest->version == "3.6" && r.latest->build == 2001u &&
        r.latest->download == std::optional<std::string>("octoblast.example/indir"));
  CHECK(parse_response(lines[1].substr(5), r, &err));
  CHECK(r.rooms.empty() && r.latest && r.latest->download == std::optional<std::string>("İndir: örnek.org/sürüm"));
  CHECK(parse_response(lines[2].substr(5), r, &err));
  CHECK(r.latest && r.latest->version == "3.5.1" && !r.latest->download);
  CHECK(parse_response(lines[3].substr(5), r, &err));   // a server without the feature
  CHECK(r.rooms.size() == 1 && !r.latest);
}

TEST(update_notice_hostile_latest_never_breaks_the_list) {
  bool ok = false;
  // wrong types: absent, never an error
  for (const char* j : {R"("3.6")", "7", "[]", "null", "true", R"({"version":3.6,"build":5})", R"({"version":"3.6","build":"5"})",
                        R"({"version":"3.6","build":5.5})", R"({"version":"3.6"})", R"({"build":5})", "{}"}) {
    const ServerResponse r = list_with(j, &ok);
    CHECK(ok);
    if (r.latest) std::fprintf(stderr, "  kept: %s\n", j);
    CHECK(!r.latest);
  }
  // bad builds
  for (const char* j : {R"({"version":"3.6","build":0})", R"({"version":"3.6","build":-1})", R"({"version":"3.6","build":2147483648})",
                        R"({"version":"3.6","build":99999999999999})"}) {
    CHECK(!list_with(j, &ok).latest);
    CHECK(ok);
  }
  // bad versions: the whole notice goes
  for (const char* v : {"", " 3.6", "3.6 ", "3.6\\n", "3.6\\u0000", "3.6\\u202e", "3.6;rm -rf", "../3.6", "<b>3.6</b>", "sürüm", "12345678901234567",
                        "3.6\\t1", "%s%n"}) {
    const ServerResponse r = list_with(std::string(R"({"version":")") + v + R"(","build":5})", &ok);
    CHECK(ok);
    if (r.latest) std::fprintf(stderr, "  version kept: %s\n", v);
    CHECK(!r.latest);
  }
  // bad download lines: the notice stays, the line goes
  const std::string long_ok(120, 'x'), long_bad(121, 'x');
  for (const std::string& d : {std::string("a\\nb"), std::string("a\\rb"), std::string("a\\tb"), std::string("\\u001b[31mred"), std::string("a\\u007f"),
                              std::string("a\\u0085b"), std::string("a\\u2028b"), std::string("a\\u2029b"), std::string("evil\\u202egpj.exe"),
                              std::string("a\\u2066b"), std::string("a\\u200bb"), std::string("a\\ufeff"), std::string("a\\u0000b"),
                              long_bad}) {   // (a lone surrogate escape fails the whole line in json.cpp: the list is unreadable, as with any broken JSON)
    const ServerResponse r = list_with(R"({"version":"3.6","build":5,"download":")" + d + R"("})", &ok);
    CHECK(ok);
    CHECK(r.latest && r.latest->version == "3.6" && r.latest->build == 5u);
    if (r.latest && r.latest->download) std::fprintf(stderr, "  download kept: %s\n", d.c_str());
    CHECK(r.latest && !r.latest->download);
  }
  // good lines (trimmed; Turkish letters; the longest)
  CHECK(list_with(R"({"version":"3.6","build":5,"download":"  https://example.org/oyun  "})").latest->download ==
        std::optional<std::string>("https://example.org/oyun"));
  CHECK(list_with(R"({"version":"3.6","build":5,"download":")" + long_ok + R"("})").latest->download == std::optional<std::string>(long_ok));
  CHECK(!list_with(R"({"version":"3.6","build":5,"download":"   "})").latest->download);
  CHECK(!list_with(R"({"version":"3.6","build":5,"download":7})").latest->download);
  // unknown fields inside latest are ignored
  CHECK(list_with(R"({"version":"3.6","build":5,"url":"x","open":true})").latest.has_value());
}

TEST(update_notice_download_clean_raw_bytes) {
  std::string out;
  CHECK(app::update_download_clean("örnek.org/sürüm", &out) && out == "örnek.org/sürüm");
  CHECK(!app::update_download_clean("a\xff" "b", &out) && out.empty());        // not UTF-8
  CHECK(!app::update_download_clean("a\x80" "b", &out));                        // a stray continuation byte
  CHECK(!app::update_download_clean("a\xc3", &out));                            // cut off
  CHECK(!app::update_download_clean("\xc0\xaf", &out));                         // overlong '/'
  CHECK(!app::update_download_clean("\xe0\x80\xaf", &out));                     // overlong '/'
  CHECK(!app::update_download_clean("\xed\xa0\x80", &out));                     // a surrogate
  CHECK(!app::update_download_clean("\xf4\x90\x80\x80", &out));                 // above U+10FFFF
  CHECK(!app::update_download_clean("a\xe2\x80\xae" "b", &out));                // U+202E
  CHECK(!app::update_download_clean("a\xc2\x9b" "b", &out));                    // C1 CSI
  CHECK(app::update_download_clean("😀 ok", &out) && out == "😀 ok");           // drawn as text (a missing glyph shows '?')
  std::string s119;
  for (int i = 0; i < 120; ++i) s119 += "ş";                                    // 120 code points, 240 bytes
  CHECK(app::update_download_clean(s119, &out));
  CHECK(!app::update_download_clean(s119 + "ş", &out));
}

TEST(update_notice_build_comparison) {
  CHECK(ui::update_is_newer(1235, "1234"));
  CHECK(!ui::update_is_newer(1234, "1234"));   // equal: nothing
  CHECK(!ui::update_is_newer(1000, "1234"));   // older: nothing
  CHECK(!ui::update_is_newer(99999, ""));      // no own build number (a tree without git): never
  CHECK(!ui::update_is_newer(99999, "12a"));
  CHECK(!ui::update_is_newer(99999, "-5"));
  CHECK(!ui::update_is_newer(99999, "0"));
  CHECK(!ui::update_is_newer(99999, "99999999999"));
  CHECK(!ui::update_is_newer(0x80000000u, "1234"));   // out of range
  uint32_t b = 0;
  CHECK(ui::update_parse_build("2147483647", &b) && b == 2147483647u);
  CHECK(!ui::update_parse_build("2147483648", &b));
  CHECK(!ui::update_parse_build("+5", &b));
}

TEST(update_notice_once_per_start) {
  ui::UpdateNoticeOnce o;
  CHECK(!o.show(false));
  CHECK(o.show(true));
  CHECK(o.show(true));    // stays up until closed
  CHECK(!o.show(false));  // hidden while nothing newer is known (it never is again once known: the poller keeps the highest)
  CHECK(o.show(true));
  o.close();
  CHECK(o.closed());
  CHECK(!o.show(true));   // never again in this run
  CHECK(!o.show(true));
}

namespace {

// a lobby client that answers ListRooms with the line set last (no network)
class FakeListClient final : public LobbyClient {
 public:
  void set(const std::string& line) {
    std::lock_guard<std::mutex> l(mu_);
    line_ = line;
  }
  LobbyResult request(const std::string&, int, const ClientRequest&, int) override {
    LobbyResult r;
    std::lock_guard<std::mutex> l(mu_);
    r.ok = parse_response(line_, r.response, nullptr);
    calls_ += 1;
    return r;
  }
  int calls() const { return calls_.load(); }

 private:
  std::mutex mu_;
  std::string line_ = R"({"RoomList":{"rooms":[]}})";
  std::atomic<int> calls_{0};
};

bool wait_until(const std::function<bool()>& f, int ms) {
  const auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(ms)) {
    if (f()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return f();
}

}  // namespace

TEST(update_notice_poller_keeps_the_highest_build_of_the_run) {
  FakeListClient client;
  InternetPoller poller(client);
  poller.set_address("198.51.100.7:26790");
  poller.set_enabled(true);
  auto poll = [&](const std::string& line) {
    client.set(line);
    const int n = client.calls();
    poller.wake();
    return wait_until([&] { return client.calls() > n && poller.state().polls > 0; }, 3000) &&
           wait_until([&] { return poller.state().reachable == std::optional<bool>(true); }, 3000);
  };
  CHECK(poll(R"({"RoomList":{"rooms":[]}})"));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(!poller.state().latest);   // a server without the feature: nothing
  CHECK(poll(R"({"RoomList":{"rooms":[],"latest":{"version":"3.6","build":2001,"download":"x"}}})"));
  CHECK(wait_until([&] { return poller.state().latest.has_value(); }, 3000));
  CHECK(poll(R"({"RoomList":{"rooms":[],"latest":{"version":"3.5","build":1900}}})"));   // a lower build does not replace it
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(poller.state().latest && poller.state().latest->build == 2001u && poller.state().latest->version == "3.6");
  CHECK(poll(R"({"RoomList":{"rooms":[]}})"));   // a later answer without it keeps it
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(poller.state().latest && poller.state().latest->build == 2001u);
  poller.set_address("198.51.100.8:26790");      // another server: still known
  CHECK(poll(R"({"RoomList":{"rooms":[],"latest":{"version":"3.7","build":2100}}})"));
  CHECK(wait_until([&] { return poller.state().latest && poller.state().latest->build == 2100u; }, 3000));
  CHECK(poller.state().latest && !poller.state().latest->download);
  poller.set_enabled(false);
}
