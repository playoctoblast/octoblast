// [T-CILA3] "Sunucuya gönder" on the Tekrarlar board (docs/v37/T-CILA3.md; the feature: docs/v37/P-YEREL.md):
//   KI-5  a match the server's ListReplays already holds reads "Sunucuda" when the board opens (after a restart too: nothing of
//         the earlier run is needed), and only on the server that said so;
//   KI-9  an upload goes on while the player is elsewhere, and the board shows where it is when the player comes back.
// Offline: a local LAN replay (the recorder), the host's LAN recording beside it (a structurally valid format-2 file), a fake
// lobby client for ListReplays / ReplayUpBegin / ReplayUpPart. Synthetic names and files only; no socket is opened.
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/replay/replay_io.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

const std::string kStatic(64, 'a');
const std::string kClass(64, 'c');
const std::string kUp = "0123456789abcdef0123456789abcdef";
const std::string kServer = "127.0.0.1:26790";   // only a name for the fake client: nothing connects
const int64_t kT0 = 1795000000;
std::string hid(char c) { return std::string(64, c); }

class SharePlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class ShareLobby final : public LobbyService {
 public:
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override {}
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return std::nullopt; }
  std::vector<LobbyEvent> take_events() override { return {}; }
};

// the internet server: its list (the ids it holds, whether it takes uploads) and an upload that ends in ReplayUpDone
class ShareClient final : public LobbyClient {
 public:
  std::mutex mu;
  std::vector<std::string> reqs;
  std::vector<std::string> listed;
  bool takes = true;
  int part_delay_ms = 0;
  uint64_t total = 0;
  std::atomic<bool> list_fails{false};   // [3.7 T-CILA4] KI5-STALE-LIST: the server does not answer the list
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    LobbyResult r;
    r.ok = true;
    if (q.kind == ClientRequest::Kind::ListReplays) {
      std::lock_guard<std::mutex> lock(mu);
      reqs.push_back("List");
      if (list_fails) {
        r.ok = false;
        r.error.message = "timeout";
        return r;
      }
      std::string items;
      for (const std::string& id : listed)
        items += std::string(items.empty() ? "" : ",") + "{\"id\":\"" + id +
                 "\",\"created_unix\":1795000001,\"duration_ms\":1000,\"sets\":60,\"players\":[{\"aid\":0,\"name\":\"Ali\"}],\"bytes\":500,"
                 "\"watch\":\"7777777777777777\",\"engine\":\"jit-a64\",\"src\":\"lan\",\"by\":\"Ali\"}";
      r.response.kind = ServerResponse::Kind::ReplayList;
      r.response.raw = "{\"ReplayList\":{\"items\":[" + items + "],\"page\":0,\"more\":false,\"total\":" + std::to_string(listed.size()) +
                       (takes ? ",\"upload\":true" : "") + "}}";
      return r;
    }
    if (q.kind != ClientRequest::Kind::ReplayUp) {
      r.ok = false;
      r.error.message = "unexpected";
      return r;
    }
    json::Value v;
    if (!json::parse(q.log_line, v, nullptr)) {
      r.ok = false;
      return r;
    }
    if (const json::Value* b = v.find("ReplayUpBegin")) {
      std::lock_guard<std::mutex> lock(mu);
      reqs.push_back("Begin");
      total = uint64_t(b->find("total")->as_int());
      r.response.kind = ServerResponse::Kind::ReplayUpReady;
      r.response.raw = "{\"ReplayUpReady\":{\"up\":\"" + kUp + "\",\"part_max\":1024,\"max_bytes\":8388608}}";
      return r;
    }
    const json::Value* p = v.find("ReplayUpPart");
    if (!p) {
      r.ok = false;
      return r;
    }
    if (part_delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(part_delay_ms));
    std::lock_guard<std::mutex> lock(mu);
    reqs.push_back("Part");
    const uint64_t next = uint64_t(p->find("offset")->as_int()) + p->find("data")->as_string().size() / 2;
    if (next >= total) {
      r.response.kind = ServerResponse::Kind::ReplayUpDone;
      r.response.raw = "{\"ReplayUpDone\":{\"up\":\"" + kUp + "\",\"id\":\"" + hid('1') + "\",\"stored\":true}}";
    } else {
      r.response.kind = ServerResponse::Kind::ReplayUpAck;
      r.response.raw = "{\"ReplayUpAck\":{\"up\":\"" + kUp + "\",\"next\":" + std::to_string(next) + "}}";
    }
    return r;
  }
  size_t count(const std::string& what) {
    std::lock_guard<std::mutex> lock(mu);
    size_t n = 0;
    for (const auto& x : reqs) n += x == what;
    return n;
  }
};

// the host's LAN recording (<data>/lan_replays/<id>.b5r): a structurally valid format-2 file (header line, records, sha trailer)
void write_lan_recording(const fs::path& dir, const std::string& id) {
  std::vector<uint8_t> body;
  auto rec = [&](uint8_t t, size_t len) {
    body.push_back(t);
    body.push_back(uint8_t(len));
    body.push_back(uint8_t(len >> 8));
    for (size_t i = 0; i < len; ++i) body.push_back(uint8_t(i * 3 + t));
  };
  rec(0x0B, 40);
  rec(0x0F, 24);
  rec(0x0C, 30);
  rec(0x0D, 50);
  const std::string head = "BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",\"match_id\":\"" + id + "\",\"created_unix\":" + std::to_string(kT0 + 1) +
                           ",\"ds_epoch\":7,\"sets\":700,\"duration_ms\":1000,\"sets_sha256\":\"" + std::string(64, '1') +
                           "\",\"players\":[{\"aid\":0,\"name\":\"Ali\"},{\"aid\":1,\"name\":\"Bea\"}],\"watch\":\"" + std::string(16, '7') +
                           "\",\"engine\":\"jit-a64\",\"end\":\"close\",\"records\":4}\n";
  std::vector<uint8_t> f(head.begin(), head.end());
  f.insert(f.end(), body.begin(), body.end());
  const lchan::Key32 d = lchan::sha256(std::string(f.begin(), f.end()));
  f.push_back(0x00);
  f.push_back(0x20);
  f.push_back(0x00);
  f.insert(f.end(), d.begin(), d.end());
  fs::create_directories(dir);
  test::write_file(dir / (id + ".b5r"), std::string(f.begin(), f.end()));
}

session::ReplaySet set_of(uint32_t n) {
  session::ReplaySet s;
  s.ds_epoch = 7;
  s.n = n;
  s.frame = 95 + n;
  s.recv_bitmap = 0x3;
  s.data_len = 4;
  s.data = {uint8_t(n), 1, 2, 3, uint8_t(n >> 8), 5, 6, 7};
  return s;
}

// this device's own replay of the same LAN match (Ali hosted it, Bea played): the recorder writes it as a room match does
void write_local_replay(const fs::path& replays, const std::string& kind = "lan") {
  fs::create_directories(replays);
  replay::ReplayHeader h;
  h.room_name = "Ali'nin odası";
  h.room_kind = kind;
  h.created_unix = kT0;
  h.local_slots = {0};
  replay::ReplayPlayer a, b;
  a.slot = 0, a.name = "Ali";
  b.slot = 1, b.name = "Bea";
  h.players = {a, b};
  auto sink = std::make_shared<replay::RecorderSink>((replays / "lan-match.blt2rep").u8string(), h);
  sink->identity(kStatic, kClass, "jit");
  sink->set(set_of(3));
  sink->set(set_of(4));
  session::ReplaySeedPoint at;
  at.ds_epoch = 7;
  at.next_n = 5;
  at.frame = 100;
  std::vector<session::ReplayBlob> blobs(1);
  blobs[0].tag = "melonds_state";
  blobs[0].bytes.assign(512, 0x5A);
  sink->seed(at, blobs);
  for (uint32_t n = 5; n <= 60; ++n) sink->set(set_of(n));
  std::string err;
  CHECK(sink->finish(true, &err));
}

struct ShareRig {
  test::Scratch dir;
  SharePlatform plat;
  ShareLobby lobby;
  ShareClient client;
  std::unique_ptr<AppMachine> m;
  std::string kind = "lan";
  // party: [3.7 T-CILA4] a Party match's replay and its recording in party_replays (lan_replays stays empty)
  explicit ShareRig(const std::string& name, bool server = true, bool party = false) : dir(name), kind(party ? "party" : "lan") {
    write_local_replay(dir.dir / "data" / "replays", kind);
    write_lan_recording(dir.dir / "data" / (party ? "party_replays" : "lan_replays"), hid('1'));
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    if (server) env["BLT2_INTERNET_SERVER"] = kServer;
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = kStatic;
    cfg.long_identity = kClass + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = true;
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lobby_client = &client;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  void tick() { m->tick(plat.t += 0.1); }
  bool wait_for(const std::function<bool()>& f) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (;;) {
      tick();
      if (f()) return true;
      if (std::chrono::steady_clock::now() >= end) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  std::optional<UiReplayEntry> row() {
    const UiFrameInput in = m->snapshot();
    for (const UiReplayEntry& e : in.replay.list.entries)
      if (e.room_kind == kind) return e;
    return std::nullopt;
  }
  UiShareState share() {
    const auto e = row();
    return e ? e->share : UiShareState::None;
  }
};

}  // namespace

// KI-5: the server's list holds the match (an earlier run sent it): the row reads "Sunucuda" at once, no upload is offered
TEST(t_cila3_a_match_the_server_lists_reads_on_the_server) {
  ShareRig r("tc3-listed");
  r.client.listed = {hid('9'), hid('1')};
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Done; }));
  const auto e = r.row();
  CHECK(e && e->share_note == "exists");
  CHECK_EQ(r.client.count("Begin"), size_t(0));
}

// the control: the list does not hold it, the button is ready (as before)
TEST(t_cila3_a_match_the_server_does_not_list_is_ready_to_send) {
  ShareRig r("tc3-unlisted");
  r.client.listed = {hid('9')};
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Ready; }));
  for (int i = 0; i < 10; ++i) r.tick();
  CHECK(r.share() == UiShareState::Ready);
}

// [3.7 T-CILA4] KI5-STALE-LIST: the list said "held", then the server stops answering: the old list no longer marks the row
TEST(t_cila4_a_failed_list_answer_forgets_the_listed_ids) {
  ShareRig r("tc4-stale");
  r.client.listed = {hid('1')};
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Done; }));
  r.client.list_fails = true;
  r.m->apply(nav_action(AppState::Home));
  r.plat.t += 400.0;   // past the probe's 300 s rest for a server that takes uploads
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] {
    const auto e = r.row();
    return e && e->share == UiShareState::Off && e->share_note == "net";
  }));
  const auto e = r.row();
  CHECK(e && e->share_note != "exists");
}

// [3.7 T-CILA4] a Party match's row is matched in party_replays: the server's list is read against that list's own entry (the index
// once went into lan_replays, which is empty here: out of range)
TEST(t_cila4_a_party_row_the_server_lists_reads_on_the_server) {
  ShareRig r("tc4-party", true, true);
  r.client.listed = {hid('1')};
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Done; }));
  const auto e = r.row();
  CHECK(e && e->share_note == "exists");
  CHECK_EQ(r.client.count("Begin"), size_t(0));
}

// KI-9: the player leaves the board while the upload runs; it goes on, and the board shows it (sending, then sent) on return
TEST(t_cila3_an_upload_goes_on_while_the_player_is_elsewhere) {
  ShareRig r("tc3-away");
  r.client.part_delay_ms = 1500;   // the file is one part: its answer comes this late
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Ready; }));
  const auto e = r.row();
  CHECK(e.has_value());
  if (!e) return;
  r.m->apply(make_action(UiActionKind::ReplayShare, e->path));
  const bool begun = r.wait_for([&] { return r.client.count("Begin") == 1; });
  CHECK(begun);
  if (!begun)
    for (const auto& ev : r.m->take_events())
      if (ev.event.rfind("rep_up", 0) == 0) std::fprintf(stderr, "  %s %s\n", ev.event.c_str(), ev.detail_json.c_str());
  r.m->apply(nav_action(AppState::Home));   // the player goes elsewhere while the part is on its way
  for (int i = 0; i < 3; ++i) r.tick();
  CHECK(r.m->state() == AppState::Home);
  r.m->apply(nav_action(AppState::Replays));   // back at once: the row says it is sending
  r.tick();
  CHECK(r.share() == UiShareState::Sending);
  r.m->apply(nav_action(AppState::Home));   // away again: the upload ends there
  CHECK(r.wait_for([&] { return r.client.count("Part") == 1; }));
  for (int i = 0; i < 5; ++i) r.tick();
  CHECK(r.m->state() == AppState::Home);
  r.m->apply(nav_action(AppState::Replays));   // back: sent
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Done; }));
  const auto done = r.row();
  CHECK(done && done->share_note == "stored");
  CHECK_EQ(r.client.count("Begin"), size_t(1));
}

// [3.7 T-CILA6] ruling 355: an upload that finishes while the player is on another screen gives ONE toast (TR «Tekrar sunucuya
// gönderildi.» / EN «The replay was sent to the server.»); one that finishes on Tekrarlar gives none (the row says it)
namespace {
size_t sent_toasts(const UiFrameInput& in) {
  size_t n = 0;
  for (const UiToast& t : in.toasts)
    n += t.text.get(Lang::Tr) == "Tekrar sunucuya gönderildi." && t.text.get(Lang::En) == "The replay was sent to the server." && t.kind == ToastKind::Good;
  return n;
}
}  // namespace

TEST(t_cila6_an_upload_finished_elsewhere_says_so_once) {
  ShareRig r("tc6-toast");
  r.client.part_delay_ms = 1200;
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Ready; }));
  const auto e = r.row();
  CHECK(e.has_value());
  if (!e) return;
  r.m->apply(make_action(UiActionKind::ReplayShare, e->path));
  CHECK(r.wait_for([&] { return r.client.count("Begin") == 1; }));
  r.m->apply(nav_action(AppState::Home));   // elsewhere while the part is on its way
  CHECK(r.wait_for([&] { return sent_toasts(r.m->snapshot()) == 1; }));
  for (int i = 0; i < 5; ++i) r.tick();
  CHECK_EQ(sent_toasts(r.m->snapshot()), size_t(1));   // once per upload
  bool toast_event = false;
  for (const auto& ev : r.m->take_events())
    if (ev.event == "rep_up_done") toast_event = ev.detail_json.find("\"toast\":true") != std::string::npos;
  CHECK(toast_event);
}

TEST(t_cila6_an_upload_finished_on_tekrarlar_gives_no_toast) {
  ShareRig r("tc6-notoast");
  r.m->apply(nav_action(AppState::Replays));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Ready; }));
  const auto e = r.row();
  CHECK(e.has_value());
  if (!e) return;
  r.m->apply(make_action(UiActionKind::ReplayShare, e->path));
  CHECK(r.wait_for([&] { return r.share() == UiShareState::Done; }));
  for (int i = 0; i < 5; ++i) r.tick();
  CHECK(r.m->state() == AppState::Replays);
  CHECK_EQ(sent_toasts(r.m->snapshot()), size_t(0));
}
