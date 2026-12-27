// app20/tests/app_tests/test_vers35.cpp -- [3.5 VERS-35] the version texts say 3.5 and a 3.1 app and a 3.5 app never share a lobby.
//
//  * AppConfig::version and the `client_build` of CreateRoom / JoinRoom (through the real LobbyService with a recording fake
//    client) name 3.5 (3.7 since VERS-37: see kBuild and the version check) in a v3 build; a 2.x build keeps 2.2.0.
//  * 3.1 client -> 3.5 server: the plaintext lines of a 3.1 app get the fixed refusal (lobby_chan.cpp legacy_refusal): a list with
//    ONE row whose net_proto is not the app's own (the 3.1 app draws "Farkli surum") and an Error for everything else. The row and
//    the error name 3.5. The card a 3.1 or 3.5 app raises from that list is OldVersion, which carries the SURUM-BILDIRIM hint flag.
//  * 3.5 client -> live 3.1 relay (a plaintext JSON line server): everything the 3.5 app sends first is a B2L3 frame, never a
//    JSON line, and no byte of it names the app ("client_build", "u3-app"): a 3.1 relay answers one "Gecersiz istek." and has
//    nothing to list. The app maps that to the ServerOld card (no version number, 3.7) and one "Eski surum sunucu" row.
// No network beyond 127.0.0.1, no ROM, no timing.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/lobby_chan.h"
#include "app/lobby_chan_client.h"
#include "app/net_sock.h"
#include "test_main.h"

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

using namespace blt2;
using namespace blt2::app;

namespace {

const std::string kBuild = kV3Setup ? "u3-app-3.7" : "u3-app-2.2.0";

class FakePlatform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  std::string local_ip() const override { return "127.0.0.2"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

// records every request the service sends and answers with an Error (the job ends, nothing is joined)
class RecordingClient final : public LobbyClient {
 public:
  LobbyResult request(const std::string&, int, const ClientRequest& req, int) override {
    {
      std::lock_guard<std::mutex> l(mu);
      seen.push_back(req);
    }
    cv.notify_all();
    LobbyResult r;
    r.ok = true;
    r.response.kind = ServerResponse::Kind::Error;
    r.response.message = "test";
    return r;
  }
  bool wait_for(size_t n) {
    std::unique_lock<std::mutex> l(mu);
    return cv.wait_for(l, std::chrono::seconds(5), [&] { return seen.size() >= n; });
  }
  std::mutex mu;
  std::condition_variable cv;
  std::vector<ClientRequest> seen;
};

}  // namespace

TEST(vers35_version_and_client_build_say_35) {
  AppConfig cfg;
  CHECK_EQ(cfg.version, std::string(kV3Setup ? "3.7" : "2.2.0"));   // [VERS-37]
  FakePlatform plat;
  RecordingClient client;
  {
    auto svc = make_lobby_service(client, plat);
    svc->create_room("127.0.0.1:1", "Oda", "Ali");
    svc->join_room("127.0.0.1:1", "ODA-001", "Veli");
    CHECK(client.wait_for(2));
  }
  size_t created = 0, joined = 0;
  for (const ClientRequest& q : client.seen) {
    if (q.kind == ClientRequest::Kind::CreateRoom) ++created;
    if (q.kind == ClientRequest::Kind::JoinRoom) ++joined;
    if (q.kind != ClientRequest::Kind::CreateRoom && q.kind != ClientRequest::Kind::JoinRoom) continue;
    CHECK_EQ(q.client_build.value_or(""), kBuild);
    CHECK(q.net_proto == std::optional<int>(kNetProto));
    const std::string line = to_json_line(q);
    CHECK(line.find("\"client_build\":\"" + kBuild + "\"") != std::string::npos);
    CHECK(line.find("u3-app-3.1") == std::string::npos);   // no 3.1 build text in the line
  }
  CHECK_EQ(created, size_t(1));
  CHECK_EQ(joined, size_t(1));
  // the server's sentinel texts and the app's own refusal texts name 3.5 / 3.1 as they should
  // [3.7 SUNUCU-ESKI-KART-35] the refusal text names no version number (it never goes stale)
  CHECK(std::string(kChanMsgOldServer).find("3.5") == std::string::npos);
  CHECK(std::string(kChanMsgOldServer).find("3.1") == std::string::npos);
  // [3.7 T-CILA4] ruling 312: the room-list row names no version number either (TR and EN)
  CHECK(std::string(kChanOldServerRoom).find("3.") == std::string::npos);
  CHECK(std::string(kChanOldServerRoomEn).find("3.") == std::string::npos);
  CHECK_EQ(std::string(kChanOldServerRoom), std::string("Eski sürüm sunucu"));
}

TEST(vers35_31_client_against_35_server_gets_the_refusal) {
  for (bool dedicated : {true, false}) {
    // what a 3.1 app sends first: its plaintext list request
    ServerResponse list;
    std::string err;
    CHECK(parse_response(lchan::legacy_refusal("\"ListRooms\"", dedicated), list, &err));
    CHECK(list.kind == ServerResponse::Kind::RoomList);
    CHECK_EQ(list.rooms.size(), size_t(1));
    if (list.rooms.size() != 1) return;
    const RoomSummary& row = list.rooms[0];
    CHECK(row.net_proto != std::optional<int>(kNetProto));   // a 3.1 app (kNetProto 2) draws "Farkli surum"
    CHECK(row.room_name.find("3.5") != std::string::npos);
    CHECK(!row.in_game);
    // the 3.1 app's rule (app_state.cpp: every room of another net_proto) leads to the OldVersion card
    CHECK(std::all_of(list.rooms.begin(), list.rooms.end(), [](const RoomSummary& x) { return x.net_proto != kNetProto; }));
    const UiProblem card = make_problem(ProblemCode::OldVersion, Os::MacOs, "", "", "");
    CHECK(card.version_refusal);   // SURUM-BILDIRIM adds "Yeni sürüm var: ..." under its action when the server announced one
    // anything else a 3.1 app sends (CreateRoom, JoinRoom, ...) gets one Error naming 3.5
    for (const char* line : {"{\"CreateRoom\":{}}", "{\"JoinRoom\":{}}", "\"Quit\""}) {
      ServerResponse e;
      CHECK(parse_response(lchan::legacy_refusal(line, dedicated), e, &err));
      CHECK(e.kind == ServerResponse::Kind::Error);
      CHECK(e.message.find("3.5") != std::string::npos);
    }
  }
}

#if !defined(_WIN32)
namespace {

// A "live 3.1 relay": a plaintext JSON-line lobby. It records every byte it receives until the first line feed (the 3.1 server
// reads a line), then answers its own "Gecersiz istek." line, as the 3.1 relay does to anything it cannot parse.
struct Relay31 {
  int fd = -1;
  uint16_t port = 0;
  std::thread th;
  std::atomic<bool> stop{false};
  std::mutex mu;
  std::vector<std::string> received;   // one entry per connection
  Relay31() {
    fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    CHECK(bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t len = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    port = ntohs(a.sin_port);
    listen(fd, 16);
    th = std::thread([this] { run(); });
  }
  ~Relay31() {
    stop = true;
    shutdown(fd, SHUT_RDWR);
    close(fd);
    if (th.joinable()) th.join();
  }
  void run() {
    while (!stop) {
      const int c = accept(fd, nullptr, nullptr);
      if (c < 0) return;
      timeval tv{2, 0};
      setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      std::string line;
      char ch;
      while (recv(c, &ch, 1, 0) == 1) {
        line.push_back(ch);
        if (ch == '\n') break;
      }
      const std::string a = "{\"Error\":{\"message\":\"Gecersiz istek.\"}}\n";
      send(c, a.data(), a.size(), 0);
      close(c);
      std::lock_guard<std::mutex> l(mu);
      received.push_back(line);
    }
  }
};

}  // namespace

TEST(vers35_35_client_against_a_31_relay_sends_nothing_a_31_lobby_would_list) {
  net::init();
  Relay31 relay;
  auto client = make_tcp_lobby_client();
  const std::string addr = "127.0.0.1:" + std::to_string(relay.port);
  ClientRequest list;
  list.kind = ClientRequest::Kind::ListRooms;
  LobbyResult lr = client->request(addr, relay.port, list, 0);
  // the list: one other-version row (net_proto differs, kChanOldServerRoom)
  CHECK(lr.ok && lr.response.kind == ServerResponse::Kind::RoomList && lr.response.rooms.size() == 1);
  if (lr.response.rooms.size() == 1) {
    CHECK(lr.response.rooms[0].net_proto != std::optional<int>(kNetProto));
    CHECK_EQ(lr.response.rooms[0].room_name, std::string(kChanOldServerRoom));
  }
  // a room creation: the ServerOld card
  ClientRequest create;
  create.kind = ClientRequest::Kind::CreateRoom;
  create.room_name = "Oda";
  create.player_name = "Ali";
  create.client_build = kBuild;
  create.net_proto = kNetProto;
  lr = client->request(addr, relay.port, create, 0);
  CHECK(lr.ok && lr.response.kind == ServerResponse::Kind::Error);
  CHECK(problem_from_lobby_message(lr.response.message) == ProblemCode::ServerOld);
  // [3.7 SUNUCU-ESKI-KART-35] no version number in the text or in the card (both languages)
  CHECK(lr.response.message.find("3.5") == std::string::npos);
  {
    const UiProblem c = make_problem(ProblemCode::ServerOld, Os::MacOs, lr.response.message, "", "");
    for (const std::string* t : {&c.title.tr, &c.title.en, &c.action.tr, &c.action.en})
      CHECK(t->find("3.") == std::string::npos && !t->empty());
    const UiText row = server_reply_text(lr.response.message);
    CHECK(row.tr.find("3.") == std::string::npos && row.en.find("3.") == std::string::npos && !row.en.empty());
  }
  // the wire: nothing the 3.1 relay received is a JSON line or names the app
  std::lock_guard<std::mutex> l(relay.mu);
  CHECK(!relay.received.empty());
  for (const std::string& got : relay.received) {
    CHECK(!got.empty());
    if (got.empty()) continue;
    CHECK(got[0] != '{' && got[0] != '"');                           // a 3.1 lobby parses lines starting with these
    CHECK(got.compare(0, lchan::kMagicLen, lchan::kMagic) == 0);     // the B2L3 magic: no request a 3.1 relay would act on
    CHECK(got.find("client_build") == std::string::npos);
    CHECK(got.find("u3-app") == std::string::npos);
    CHECK(got.find("CreateRoom") == std::string::npos);
    CHECK(got.find("Oda") == std::string::npos);
  }
}
#endif
