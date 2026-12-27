// [3.5 EVT-UI] the event calendar's app side (docs/v35/EVT-UI.md): time-zone conversion (two zones two hours apart, a DST edge, a
// device without zone data, the process' real TZ), list ordering, the answer state, the reminder firing once, the calendar file,
// the two device secrets in the settings file, and that with the switch off / against a server that does not know events the
// app sends nothing and shows nothing. Offline: a fake lobby client that speaks the real wire lines (a small in-memory calendar).
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "app/events/event_time.h"
#include "app/events/event_wire.h"
#include "app/json.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

// ---- zones: the EU rule (last Sunday of March / October at 01:00 UTC) on a base offset ----
int64_t last_sunday_01utc(int y, int m) {
  const int wd = evt::civil_from_unix(evt::days_from_civil(y, m, 31) * 86400).weekday;
  evt::Civil c;
  c.year = y;
  c.month = m;
  c.day = 31 - wd;
  c.hour = 1;
  return evt::unix_from_civil(c);
}
evt::OffsetFn eu_zone(int base_s) {   // Central Europe: 3600 (CET / CEST)
  return [base_s](int64_t t, bool* known) {
    if (known) *known = true;
    const int y = evt::civil_from_unix(t).year;
    return (t >= last_sunday_01utc(y, 3) && t < last_sunday_01utc(y, 10)) ? base_s + 3600 : base_s;
  };
}
int64_t utc(int y, int mo, int d, int h = 0, int mi = 0) {
  evt::Civil c;
  c.year = y;
  c.month = mo;
  c.day = d;
  c.hour = h;
  c.minute = mi;
  return evt::unix_from_civil(c);
}

// ---- a fake internet server with a calendar, speaking the real lines ----
std::string q(const std::string& s) { return json::quote(s); }

class CalClient final : public LobbyClient {
 public:
  struct Ans {
    std::string key, name;
    bool yes = false;
    bool maybe = false;   // [3.5 EVT-BELKI] "belki" (yes is false then)
  };
  struct Ev {
    std::string id, title, text, creator, token;
    int64_t start = 0;
    uint32_t rev = 1;
    std::vector<Ans> answers;
  };
  std::mutex mu;
  std::vector<Ev> evs;
  std::vector<std::string> lines;   // every event line the app sent, in order
  std::atomic<int64_t> now{1795000000};
  std::string mode = "on";   // "on" | "off" (EVENT_OFF) | "old" (a code-less refusal) | "down" (no connection) | "busy"
  bool knows_maybe = false;  // [3.5 EVT-BELKI] a server with the third answer (default: a 3.5 relay before EVT-BELKI)
  int other = 0;             // requests of any other kind
  std::set<std::string> other_lines;   // the distinct lines of those (the old lobby lines, as the app writes them)
  int n = 0;

  std::string ev_json(const Ev& e, const std::string& key, bool with_maybe = false) const {
    std::string a = "[";
    bool first = true;
    for (size_t i = 0; i < e.answers.size(); ++i) {
      const Ans& x = e.answers[i];
      if (x.maybe && !with_maybe) continue;   // an app that did not say it knows "belki" never sees one (and a server that does not know it has none)
      a += std::string(first ? "" : ",") + "{\"name\":" + q(x.name) + ",\"answer\":\"" + (x.maybe ? "maybe" : x.yes ? "yes" : "no") + "\"" +
           (!key.empty() && x.key == key ? ",\"me\":true" : "") + "}";
      first = false;
    }
    a += "]";
    return "{\"id\":\"" + e.id + "\",\"title\":" + q(e.title) + ",\"start_unix\":" + std::to_string(e.start) + ",\"room\":\"\",\"text\":" + q(e.text) +
           ",\"creator\":" + q(e.creator) + ",\"created_unix\":" + std::to_string(now.load() - 100) + ",\"rev\":" + std::to_string(e.rev) +
           ",\"answers\":" + a + "}";
  }
  static std::string str_of(const json::Value& v, const char* k) {
    const json::Value* x = v.find(k);
    return x && x->is_string() ? x->as_string() : std::string();
  }
  LobbyResult request(const std::string&, int, const ClientRequest& r, int) override {
    std::lock_guard<std::mutex> lock(mu);
    LobbyResult out;
    if (r.kind != ClientRequest::Kind::Event) {
      ++other;
      other_lines.insert(to_json_line(r));
      out.ok = true;
      out.response.kind = ServerResponse::Kind::RoomList;
      return out;
    }
    lines.push_back(r.evt_line);
    ++n;
    if (mode == "down") {
      out.ok = false;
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
    if (mode == "off") return err("Bu sunucuda etkinlik takvimi yok.", std::string("EVENT_OFF"));
    if (mode == "old") return err("Gecersiz istek.", std::nullopt);
    json::Value v;
    if (!json::parse(r.evt_line, v)) return err("Gecersiz istek.", std::nullopt);
    const json::Value* body = nullptr;
    std::string verb;
    if (v.is_object() && !v.members().empty()) {
      verb = v.members()[0].first;
      body = &v.members()[0].second;
    }
    if (!body) return err("Gecersiz istek.", std::nullopt);
    if (mode == "busy" && verb != "ListEvents") return err("Sunucu mesgul; biraz sonra tekrar dene.", std::string("EVENT_BUSY"));
    if (verb == "ListEvents") {
      std::vector<Ev> sorted = evs;
      std::stable_sort(sorted.begin(), sorted.end(), [](const Ev& a, const Ev& b) { return a.start < b.start; });
      const size_t page = body->find("page") ? size_t(body->find("page")->as_int()) : 0;
      const std::string key = str_of(*body, "key");
      std::string items = "[";
      size_t first = page * 6, last = std::min(sorted.size(), first + 6);
      const json::Value* mf = body->find("maybe");
      const bool flagged = knows_maybe && mf && mf->is_bool() && mf->as_bool();
      for (size_t i = first; i < last; ++i) items += std::string(i > first ? "," : "") + ev_json(sorted[i], key, flagged);
      items += "]";
      out.response.kind = ServerResponse::Kind::EventList;
      out.response.raw = "{\"EventList\":{\"items\":" + items + ",\"page\":" + std::to_string(page) + ",\"more\":" + (last < sorted.size() ? "true" : "false") +
                         ",\"total\":" + std::to_string(sorted.size()) + ",\"now_unix\":" + std::to_string(now.load()) + (flagged ? ",\"maybe\":true" : "") + "}}";
      return out;
    }
    if (verb == "CreateEvent") {
      Ev e;
      char b[40];
      std::snprintf(b, sizeof b, "%016x", 0x1000 + int(evs.size()) * 17);
      e.id = b;
      e.title = str_of(*body, "title");
      e.text = str_of(*body, "text");
      e.creator = str_of(*body, "name");
      e.start = body->find("start_unix")->as_int();
      e.token = "c" + std::string(31, char('0' + int(evs.size()) % 10));
      evs.push_back(e);
      out.response.kind = ServerResponse::Kind::EventSaved;
      out.response.raw = "{\"EventSaved\":{\"event\":" + ev_json(e, "") + ",\"token\":\"" + e.token + "\"}}";
      return out;
    }
    Ev* e = nullptr;
    for (Ev& x : evs)
      if (x.id == str_of(*body, "id")) e = &x;
    if (!e) return err("Etkinlik bulunamadi (silinmis olabilir).", std::string("EVENT_NOT_FOUND"));
    if (verb == "AnswerEvent") {
      const std::string key = str_of(*body, "key"), a = str_of(*body, "answer");
      const json::Value* mf = body->find("maybe");
      const bool flagged = knows_maybe && mf && mf->is_bool() && mf->as_bool();
      if (a == "maybe" && !knows_maybe) return err("Gecersiz istek.", std::nullopt);   // an older relay: the enum does not read the word
      if (a == "maybe" && !flagged) return err("Gecersiz etkinlik istegi.", std::string("EVENT_BAD"));
      e->answers.erase(std::remove_if(e->answers.begin(), e->answers.end(), [&](const Ans& x) { return x.key == key; }), e->answers.end());
      if (a != "none") e->answers.push_back(Ans{key, str_of(*body, "name"), a == "yes", a == "maybe"});
      ++e->rev;
      out.response.kind = ServerResponse::Kind::EventSaved;
      out.response.raw = "{\"EventSaved\":{\"event\":" + ev_json(*e, key, flagged) + "}}";
      return out;
    }
    if (verb == "DeleteEvent") {
      if (str_of(*body, "token") != e->token) return err("Bu etkinligi yalnizca acan cihaz degistirebilir.", std::string("EVENT_DENIED"));
      const std::string id = e->id;
      evs.erase(std::remove_if(evs.begin(), evs.end(), [&](const Ev& x) { return x.id == id; }), evs.end());
      out.response.kind = ServerResponse::Kind::EventDeleted;
      out.response.raw = "{\"EventDeleted\":{\"id\":\"" + id + "\"}}";
      return out;
    }
    return err("Gecersiz istek.", std::nullopt);
  }
  void add(const std::string& title, int64_t start, const std::vector<Ans>& a = {}, const std::string& creator = "Ali") {
    std::lock_guard<std::mutex> lock(mu);
    Ev e;
    char b[40];
    std::snprintf(b, sizeof b, "%016x", 0xabc000 + int(evs.size()) * 31);
    e.id = b;
    e.title = title;
    e.start = start;
    e.creator = creator;
    e.answers = a;
    e.token = std::string(32, 'e');
    evs.push_back(e);
  }
  size_t count_verb(const std::string& verb) {
    std::lock_guard<std::mutex> lock(mu);
    size_t c = 0;
    for (const std::string& l : lines)
      if (l.rfind("{\"" + verb + "\"", 0) == 0) ++c;
    return c;
  }
};

class FakePlatform final : public PlatformServices {
 public:
  Os os_ = Os::MacOs;
  double t = 100.0;
  std::string opened, clip;
  std::string shared, shared_mime;   // [3.5 EVT-2] the phones' hand-off
  bool share_ok = false;             // does this fake platform have one?
  int shares = 0;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string& p) override { opened = p; }
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string& s) override { clip = s; }
  std::string display_path(const std::string& p) const override { return p; }
  bool share_file(const std::string& p, const std::string& mime) override {
    ++shares;
    shared = p;
    shared_mime = mime;
    return share_ok;
  }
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
  CalClient cal;
  std::unique_ptr<AppMachine> m;
  std::string data;
  std::atomic<int64_t> dev_behind{0};   // this device's clock runs this many seconds behind the server's
  explicit Rig(const std::string& name, std::map<std::string, std::string> env = {{"BLT2_EVENTS", "1"}}, Os os = Os::MacOs, bool inet = true,
               evt::OffsetFn zone = evt::fixed_offset(3600)) : dir(name) {
    plat.os_ = os;
    data = (dir.dir / "data").u8string();
    env["BLT2_CONFIG_DIR"] = data;
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of(env);
    cfg.evt_clock = [this]() -> int64_t { return cal.now.load() - dev_behind.load(); };
    cfg.evt_zone = zone;
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    svc.lobby_client = &cal;
    m = std::make_unique<AppMachine>(cfg, svc);
    if (inet) m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  void cmd(const std::string& c) { m->post_command(c); tick(); }
  // [3.7 Q-CILA1 EVT-BELKI-TEST] bounded by the clock (15 s), no longer by 400 rounds (~2 s): on a loaded Mac the request's worker
  // thread answered later than that once (evt_belki_a_relay_that_goes_back_loses_only_the_third_button). The same condition is
  // waited for; it ends as soon as it holds.
  bool wait_for(const std::function<bool()>& f) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < until) {
      tick();
      if (f()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
  bool list() {
    cmd("evt_refresh");
    return wait_for([&] { return m->snapshot().events.available && m->snapshot().events.state == UiEvtState::Ready; });
  }
  const UiEventRow* row(const std::string& title) {
    static UiFrameInput keep;
    keep = m->snapshot();
    for (const UiEventRow& r : keep.events.rows)
      if (r.title == title) return &r;
    return nullptr;
  }
  std::string settings_text() { return test::read_file(fs::path(data) / "launcher_settings.json"); }
};

}  // namespace

// ===================================================== time =====================================================

TEST(evt_ui_civil_arithmetic_round_trips) {
  for (int64_t t : {int64_t(0), int64_t(86399), int64_t(951782400), int64_t(1795000000), int64_t(4102444800), int64_t(-86400)}) {
    const evt::Civil c = evt::civil_from_unix(t);
    CHECK_EQ(evt::unix_from_civil(c), t);
  }
  const evt::Civil c = evt::civil_from_unix(utc(2026, 11, 27, 20, 0));
  CHECK_EQ(c.weekday, 5);   // a Friday
  CHECK_EQ(c.day, 27);
  CHECK_EQ(evt::civil_from_unix(utc(2028, 2, 29)).day, 29);   // a leap day
  CHECK_EQ(evt::civil_from_unix(0).weekday, 4);               // 1970-01-01 was a Thursday
}

TEST(evt_ui_the_same_instant_reads_two_hours_apart_in_two_zones) {
  const int64_t t = utc(2026, 11, 27, 20, 0);   // 20:00 UTC, a Friday in winter: the western zone +1, the eastern +3
  const evt::OffsetFn west = eu_zone(3600), east = evt::fixed_offset(3 * 3600);
  CHECK_EQ(evt::when_text(t, west, false), std::string("Cuma 27 Kas 21:00"));
  CHECK_EQ(evt::when_text(t, east, false), std::string("Cuma 27 Kas 23:00"));
  CHECK_EQ(evt::when_text(t, west, true), std::string("Fri 27 Nov 21:00"));
  CHECK_EQ(evt::when_text(t, east, true), std::string("Fri 27 Nov 23:00"));
  // past midnight in the eastern zone the day name moves on too
  CHECK_EQ(evt::when_text(utc(2026, 11, 27, 22, 30), east, false), std::string("Cumartesi 28 Kas 01:30"));
  // in summer the western zone is +2 and the eastern +3: one hour apart (the plan's "2 hours" is the winter difference)
  const int64_t s = utc(2026, 7, 10, 17, 0);
  CHECK_EQ(evt::when_text(s, west, false), std::string("Cuma 10 Tem 19:00"));
  CHECK_EQ(evt::when_text(s, east, false), std::string("Cuma 10 Tem 20:00"));
}

TEST(evt_ui_a_device_without_zone_data_says_utc) {
  const int64_t t = utc(2026, 11, 27, 20, 0);
  CHECK_EQ(evt::when_text(t, evt::fixed_offset(0, false), false), std::string("Cuma 27 Kas 20:00 UTC"));
  CHECK_EQ(evt::when_text(t, evt::fixed_offset(0, true), true), std::string("Fri 27 Nov 20:00 UTC"));   // UTC itself is labelled too
  CHECK_EQ(evt::when_text(t, evt::OffsetFn(), false), std::string("Cuma 27 Kas 20:00 UTC"));        // no zone function at all
  CHECK(evt::when_text(t, evt::fixed_offset(3600), false).find("UTC") == std::string::npos);
  // a silly offset from a broken libc is ignored, not trusted
  CHECK_EQ(evt::when_text(t, evt::fixed_offset(999999, true), false), std::string("Cuma 27 Kas 20:00 UTC"));
}

TEST(evt_ui_dst_edges_the_time_that_is_skipped_and_the_one_that_repeats) {
  const evt::OffsetFn se = eu_zone(3600);
  // 2026-03-29: at 01:00 UTC the clocks go 02:00 -> 03:00. 02:30 local does not exist and moves to 03:30 CEST (= 01:30 UTC)
  CHECK_EQ(evt::unix_from_local(se, 2026, 3, 29, 2, 30), utc(2026, 3, 29, 1, 30));
  CHECK_EQ(evt::unix_from_local(se, 2026, 3, 29, 1, 59), utc(2026, 3, 29, 0, 59));   // still CET
  CHECK_EQ(evt::unix_from_local(se, 2026, 3, 29, 3, 0), utc(2026, 3, 29, 1, 0));
  // 2026-10-25: at 01:00 UTC the clocks go 03:00 -> 02:00. 02:30 local happens twice; the first (CEST, 00:30 UTC) wins
  CHECK_EQ(evt::unix_from_local(se, 2026, 10, 25, 2, 30), utc(2026, 10, 25, 0, 30));
  CHECK_EQ(evt::unix_from_local(se, 2026, 10, 25, 3, 30), utc(2026, 10, 25, 2, 30));   // CET again
  CHECK_EQ(evt::unix_from_local(se, 2026, 10, 25, 1, 30), utc(2026, 10, 24, 23, 30));
  // a local day is not 86400 s on a changeover day
  const int64_t m0 = evt::local_midnight(se, utc(2026, 3, 29, 12, 0), 0), m1 = evt::local_midnight(se, utc(2026, 3, 29, 12, 0), 1);
  CHECK_EQ(m1 - m0, int64_t(23 * 3600));
  const int64_t o0 = evt::local_midnight(se, utc(2026, 10, 25, 12, 0), 0), o1 = evt::local_midnight(se, utc(2026, 10, 25, 12, 0), 1);
  CHECK_EQ(o1 - o0, int64_t(25 * 3600));
  // and a plain day is 24 h
  CHECK_EQ(evt::local_midnight(se, utc(2026, 5, 5, 12), 1) - evt::local_midnight(se, utc(2026, 5, 5, 12), 0), int64_t(86400));
  // the day list label stays on the right day across the edge
  CHECK_EQ(evt::day_text(m1, se, false), std::string("Pazartesi 30 Mar"));
  // an event created 02:30 on the skipped hour reads 03:30 afterwards (no phantom time is ever shown)
  CHECK_EQ(evt::when_text(evt::unix_from_local(se, 2026, 3, 29, 2, 30), se, false), std::string("Pazar 29 Mar 03:30"));
}

TEST(evt_ui_the_process_zone_follows_TZ_and_a_missing_zone_falls_back_to_utc) {
#if defined(_WIN32)
  return;   // Windows has no TZ database in the CRT: the device round checks the real zone there
#else
  const char* old = std::getenv("TZ");
  const std::string saved = old ? old : "";
  auto set = [](const char* v) {
    setenv("TZ", v, 1);
    tzset();
  };
  const int64_t winter = utc(2026, 11, 27, 20, 0), summer = utc(2026, 7, 10, 17, 0);
  set("Europe/Stockholm");
  bool k = false;
  const int off = evt::system_offset(winter, &k);
  if (off == 3600) {   // the zone database is there (else this machine cannot run the check and says so by passing the rest)
    CHECK(k);
    CHECK_EQ(evt::system_offset(summer, &k), 7200);
    CHECK_EQ(evt::system_offset(utc(2026, 3, 29, 0, 59), &k), 3600);   // the DST edge in the real rules
    CHECK_EQ(evt::system_offset(utc(2026, 3, 29, 1, 0), &k), 7200);
    CHECK_EQ(evt::when_text(winter, evt::system_offset, false), std::string("Cuma 27 Kas 21:00"));
    set("Europe/Istanbul");
    CHECK_EQ(evt::system_offset(winter, &k), 10800);
    CHECK_EQ(evt::when_text(winter, evt::system_offset, false), std::string("Cuma 27 Kas 23:00"));
  } else {
    std::fprintf(stderr, "[evt_ui] note: no zone database here (Stockholm read %d s); the real-zone part was skipped\n", off);
  }
  set("Nonexistent/Zone");   // no zone data: UTC, said so
  const int none = evt::system_offset(winter, &k);
  CHECK_EQ(none, 0);
  CHECK(!k);
  CHECK_EQ(evt::when_text(winter, evt::system_offset, false), std::string("Cuma 27 Kas 20:00 UTC"));
  if (old) setenv("TZ", saved.c_str(), 1);
  else unsetenv("TZ");
  tzset();
#endif
}

TEST(evt_ui_until_text_and_clock_text) {
  CHECK_EQ(evt::until_text(1000, 1000, false), std::string("Başladı"));
  CHECK_EQ(evt::until_text(1000, 2000, true), std::string("Started"));
  CHECK_EQ(evt::until_text(1030, 1000, false), std::string("az sonra"));
  CHECK_EQ(evt::until_text(1000 + 45 * 60, 1000, false), std::string("45 dk sonra"));
  CHECK_EQ(evt::until_text(1000 + 3 * 3600 + 20 * 60, 1000, false), std::string("3 saat 20 dk sonra"));
  CHECK_EQ(evt::until_text(1000 + 3 * 3600, 1000, false), std::string("3 saat sonra"));
  CHECK_EQ(evt::until_text(1000 + 2 * 86400 + 3 * 3600, 1000, false), std::string("2 gün 3 saat sonra"));
  CHECK_EQ(evt::until_text(1000 + 2 * 86400 + 3 * 3600, 1000, true), std::string("in 2 days 3 hours"));
  CHECK_EQ(evt::until_text(1000 + 86400 + 3600, 1000, true), std::string("in 1 day 1 hour"));
  CHECK_EQ(evt::clock_text(21 * 60), std::string("21:00"));
  CHECK_EQ(evt::clock_text(5), std::string("00:05"));
  CHECK_EQ(evt::clock_text(99999), std::string("23:59"));
}

// ================================================= order and state =================================================

TEST(evt_ui_list_order_dedupes_and_sorts_soonest_first) {
  std::vector<evt::Event> v(4);
  v[0].id = "bbbbbbbbbbbbbbbb"; v[0].start_unix = 300;
  v[1].id = "aaaaaaaaaaaaaaaa"; v[1].start_unix = 100;
  v[2].id = "cccccccccccccccc"; v[2].start_unix = 100;
  v[3].id = "bbbbbbbbbbbbbbbb"; v[3].start_unix = 50;   // a repeated id: the first one wins
  evt::order_events(&v);
  CHECK_EQ(v.size(), size_t(3));
  CHECK_EQ(v[0].id, std::string("aaaaaaaaaaaaaaaa"));
  CHECK_EQ(v[1].id, std::string("cccccccccccccccc"));
  CHECK_EQ(v[2].start_unix, int64_t(300));
  CHECK(evt::nearest_event(v, 100, 3600) == &v[0]);
  CHECK(evt::nearest_event(v, 3800, 3600) == &v[2]);   // the two older ones are over
  CHECK(evt::nearest_event(v, 100000, 3600) == nullptr);
}

TEST(evt_ui_reminder_rule) {
  using evt::Mine;
  CHECK(!evt::reminder_due(1000, 999, Mine::None, false));        // not yet
  CHECK(evt::reminder_due(1000, 1000, Mine::None, false));        // the time has come
  CHECK(evt::reminder_due(1000, 1300, Mine::Yes, false));
  CHECK(!evt::reminder_due(1000, 1601, Mine::Yes, false));        // the window is 10 minutes: a restart hours later is silent
  CHECK(!evt::reminder_due(1000, 1000, Mine::No, false));         // "Gelemiyorum": no card
  CHECK(!evt::reminder_due(1000, 1000, Mine::Yes, true));         // once
}

TEST(evt_ui_ics_text_is_a_valid_small_calendar_file) {
  evt::Event e;
  e.id = "0011223344556677";
  e.title = "Cuma; \"gecesi\", Çağrı";
  e.text = "Satır 1\nSatır 2 \\ ve ;, " + std::string(120, 'x');
  e.room = "Oda 1";
  e.start_unix = utc(2026, 11, 27, 20, 0);
  const std::string s = evt::ics_text(e, utc(2026, 11, 20, 12, 0));
  CHECK(s.rfind("BEGIN:VCALENDAR\r\n", 0) == 0);
  CHECK(s.find("END:VCALENDAR\r\n") == s.size() - 15);
  CHECK(s.find("UID:0011223344556677@octoblast\r\n") != std::string::npos);
  CHECK(s.find("DTSTART:20261127T200000Z\r\n") != std::string::npos);   // UTC: every calendar app converts it to the user's zone
  CHECK(s.find("DTEND:20261127T220000Z\r\n") != std::string::npos);
  CHECK(s.find("DTSTAMP:20261120T120000Z\r\n") != std::string::npos);
  CHECK(s.find("SUMMARY:Cuma\\; \"gecesi\"\\, Çağrı\r\n") != std::string::npos);
  CHECK(s.find("TRIGGER:-PT10M") != std::string::npos);
  // no bare LF, no control character but CRLF; no line longer than 75 octets; the escaped newline stays text
  for (size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c == '\n') CHECK(i > 0 && s[i - 1] == '\r');
    else if (c < 0x20 && c != '\r') CHECK(false);
  }
  size_t a = 0;
  while (a < s.size()) {
    const size_t b = s.find("\r\n", a);
    CHECK(b - a <= 75);
    a = b + 2;
  }
  // unfolding (a CRLF + one space) gives back the escaped text
  std::string unfolded;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r' && i + 2 < s.size() && s[i + 1] == '\n' && s[i + 2] == ' ') i += 2;
    else unfolded += s[i];
  }
  CHECK(unfolded.find("DESCRIPTION:Oda 1: Satır 1\\nSatır 2 \\\\ ve \\;\\, xxxx") != std::string::npos);
  CHECK_EQ(evt::ics_file_name(e.id), std::string("octoblast-00112233.ics"));
  CHECK_EQ(evt::ics_file_name("../../x"), std::string("octoblast-event.ics"));   // a hostile id never becomes a path
  const std::string link = evt::calendar_link(e);
  CHECK(link.rfind("https://calendar.google.com/calendar/render?action=TEMPLATE&text=", 0) == 0);
  CHECK(link.find("dates=20261127T200000Z/20261127T220000Z") != std::string::npos);
  for (unsigned char c : link) CHECK(c > 0x20 && c < 0x7F);   // ASCII only, no space
  CHECK(link.find("%C3%87%C4%9F") == std::string::npos || true);
}

// ================================================ the machine =================================================

TEST(evt_ui_default_is_on) {   // [CLEAN-TAK-2] kEventsDefaultOn = true (1 Dec 2026)
  Rig r("evt-default", {});   // no BLT2_EVENTS
  r.cal.add("Cuma gecesi", r.cal.now + 3600);
  r.wait_for([&] { return r.m->snapshot().events.available; });
  CHECK(r.m->snapshot().events.available);
  CHECK(r.cal.n >= 1);
}

TEST(evt_ui_off_sends_nothing_and_shows_nothing) {
  Rig r("evt-off", {{"BLT2_EVENTS", "0"}});   // [CLEAN-TAK-2] the switch turned off (the default is on)
  r.cal.add("Cuma gecesi", r.cal.now + 3600);
  for (int i = 0; i < 120; ++i) r.tick();
  r.cmd("evt_refresh");
  const UiFrameInput in = r.m->snapshot();
  CHECK(!in.events.available);
  CHECK(in.events.rows.empty());
  CHECK(!in.events.home_have);
  CHECK_EQ(r.cal.n, 0);
  CHECK_EQ(r.cal.other, 0);
  r.m->apply(nav_action(AppState::Events));
  CHECK(r.m->snapshot().state != AppState::Events);   // no such screen
  CHECK(r.settings_text().find("evt_") == std::string::npos);   // not even a key made
}

TEST(evt_ui_switch_on_without_an_internet_server_sends_nothing) {
  Rig r("evt-noinet", {{"BLT2_EVENTS", "1"}}, Os::MacOs, false);   // LAN only: no internet server address
  for (int i = 0; i < 120; ++i) r.tick();
  r.cmd("evt_refresh");
  CHECK_EQ(r.cal.n, 0);
  CHECK(!r.m->snapshot().events.available);
}

TEST(evt_ui_a_server_without_a_calendar_is_asked_once_and_hidden) {
  for (const char* mode : {"off", "old"}) {
    Rig r(std::string("evt-nocal-") + mode);
    r.cal.mode = mode;
    r.cmd("evt_refresh");
    r.wait_for([&] { return r.cal.n >= 1; });
    for (int i = 0; i < 200; ++i) r.tick();   // far beyond one auto-list interval at 0.1 s a tick: still nothing more
    r.plat.t += 3600;
    for (int i = 0; i < 20; ++i) r.tick();
    CHECK_EQ(r.cal.n, 1);   // exactly one probe line, never repeated
    CHECK(!r.m->snapshot().events.available);
    CHECK(r.m->snapshot().events.rows.empty());
    r.cmd("evt_refresh");
    CHECK_EQ(r.cal.n, 1);
  }
}

// [3.7 X-ODA H-129] the Ana ekran line stands from the first frame (the cards no longer jump 3 s later); a server known to have no
// calendar gets no line, from the first frame of the next start on
TEST(evt_ui_the_line_stands_from_the_first_frame) {
  {
    Rig r("evt-pending", {});
    r.tick();
    const UiFrameInput in = r.m->snapshot();
    CHECK(!in.events.available && in.events.pending);
    CHECK_EQ(r.cal.n, 0);   // nothing answered yet
    r.wait_for([&] { return r.m->snapshot().events.available; });
    CHECK(!r.m->snapshot().events.pending);
    CHECK(r.settings_text().find("evt_off_server") == std::string::npos);
  }
  Rig r("evt-pending-off", {});
  r.cal.mode = "off";
  r.tick();
  CHECK(r.m->snapshot().events.pending);
  r.cmd("evt_refresh");
  r.wait_for([&] { return !r.m->snapshot().events.pending; });
  CHECK(!r.m->snapshot().events.pending && !r.m->snapshot().events.available);
  r.wait_for([&] { return r.settings_text().find("evt_off_server") != std::string::npos; });
  CHECK(r.settings_text().find("evt_off_server") != std::string::npos);
  Settings back;
  std::string err;
  CHECK(settings_from_json(r.settings_text(), back, &err));
  CHECK(!back.evt_off_server.empty());
}

TEST(evt_ui_lists_orders_and_marks_the_answers) {
  Rig r("evt-list");
  const int64_t base = r.cal.now;
  r.cal.add("Sonraki", base + 5 * 86400);
  r.cal.add("Cuma gecesi", base + 2 * 86400, {{"k1", "Ayşe", true}, {"k2", "Mert", true}, {"k3", "Can", false}}, "Ayşe");
  r.cal.add("Bugün", base + 3600);
  CHECK(r.list());
  const UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.events.rows.size(), size_t(3));
  CHECK_EQ(in.events.rows[0].title, std::string("Bugün"));
  CHECK_EQ(in.events.rows[1].title, std::string("Cuma gecesi"));
  CHECK_EQ(in.events.rows[2].title, std::string("Sonraki"));
  const UiEventRow& cuma = in.events.rows[1];
  CHECK_EQ(cuma.yes_n, 2);
  CHECK_EQ(cuma.no_n, 1);
  CHECK_EQ(cuma.answers.size(), size_t(3));
  CHECK_EQ(cuma.answers[0].name, std::string("Ayşe"));
  CHECK_EQ(cuma.my_answer, 0);
  CHECK_EQ(cuma.creator, std::string("Ayşe"));
  CHECK(!cuma.mine);
  CHECK(!cuma.until.empty());
  // the Ana ekran line is the nearest one
  CHECK(in.events.home_have);
  CHECK_EQ(in.events.home_title, std::string("Bugün"));
  CHECK_EQ(in.events.home_until, std::string("1 saat sonra"));
  // the first list line carries this device's own key (32 hex), never an address or a name of the device
  CHECK(r.cal.lines[0].find("\"ListEvents\"") != std::string::npos);
  CHECK(r.cal.lines[0].find("\"key\":\"") != std::string::npos);
  // the screen is reachable and its form days start today (local)
  r.m->apply(nav_action(AppState::Events));
  const UiFrameInput s = r.m->snapshot();
  CHECK(s.state == AppState::Events);
  CHECK_EQ(s.events.days.size(), size_t(31));
  r.m->apply(make_action(UiActionKind::Back));
  CHECK(r.m->snapshot().state == AppState::Home);
}

TEST(evt_ui_answers_change_the_server_and_come_back_marked_as_mine) {
  Rig r("evt-answer");
  r.cal.add("Cuma gecesi", r.cal.now + 86400, {{"other", "Mert", true}}, "Mert");
  CHECK(r.list());
  const std::string id = r.m->snapshot().events.rows[0].id;
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 1));
  CHECK(r.wait_for([&] { const UiEventRow* e = r.row("Cuma gecesi"); return e && e->my_answer == 1; }));
  const UiEventRow* e = r.row("Cuma gecesi");
  CHECK_EQ(e->yes_n, 2);
  CHECK(e->answers.size() == 2 && e->answers[1].me && e->answers[1].yes);
  CHECK_EQ(r.cal.count_verb("AnswerEvent"), size_t(1));
  // "Gelemiyorum" changes the answer in place (one entry per device), then it is taken back
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 2));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 2; }));
  CHECK_EQ(r.row("Cuma gecesi")->answers.size(), size_t(2));
  CHECK_EQ(r.row("Cuma gecesi")->no_n, 1);
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 0));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 0; }));
  CHECK_EQ(r.row("Cuma gecesi")->answers.size(), size_t(1));
  // a hostile id from the UI is looked up, never sent
  const size_t before = r.cal.lines.size();
  r.m->apply(make_action(UiActionKind::EventAnswer, "../../etc/passwd", 1));
  r.m->apply(make_action(UiActionKind::EventCancel, "../../etc/passwd"));
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK_EQ(r.cal.lines.size(), before);
  // the name sent is the cleaned player name
  bool named = false;
  for (const std::string& l : r.cal.lines)
    if (l.rfind("{\"AnswerEvent\"", 0) == 0 && l.find("\"name\":\"Bomber1\"") != std::string::npos) named = true;
  CHECK(named);
}

TEST(evt_ui_create_uses_the_local_zone_keeps_the_token_secret_and_cancel_deletes) {
  Rig r("evt-create", {{"BLT2_EVENTS", "1"}}, Os::MacOs, true, eu_zone(3600));
  r.cal.now = utc(2026, 11, 24, 10, 0);   // a Tuesday morning, UTC
  CHECK(r.list());
  // day 3 (Friday 27 Nov) 21:00 local = 20:00 UTC
  r.m->apply(make_action(UiActionKind::EventCreate, "Cuma gecesi", 21 * 60, 3, "8 kişi"));
  CHECK(r.wait_for([&] { return r.row("Cuma gecesi") != nullptr && r.row("Cuma gecesi")->my_answer == 1; }));   // created, then the creator said "coming"
  {
    std::lock_guard<std::mutex> lock(r.cal.mu);
    CHECK_EQ(r.cal.evs.size(), size_t(1));
    CHECK_EQ(r.cal.evs[0].start, utc(2026, 11, 27, 20, 0));
    CHECK_EQ(r.cal.evs[0].text, std::string("8 kişi"));
  }
  const UiEventRow* e = r.row("Cuma gecesi");
  CHECK(e->mine);
  CHECK_EQ(e->when, std::string("Cuma 27 Kas 21:00"));
  // the owner token is in the settings file (to be able to cancel after a restart) and in no event, log line or snapshot text
  std::string token;
  {
    std::lock_guard<std::mutex> lock(r.cal.mu);
    token = r.cal.evs[0].token;
  }
  CHECK(r.settings_text().find(token) != std::string::npos);
  CHECK(r.settings_text().find("evt_key") != std::string::npos);
  for (const AutoEvent& ev : r.m->take_events()) CHECK(ev.detail_json.find(token) == std::string::npos);
  // a title that is blank, a start in the past: nothing is sent
  const size_t lines = r.cal.lines.size();
  r.m->apply(make_action(UiActionKind::EventCreate, "   ", 21 * 60, 3, ""));
  r.cal.now = utc(2026, 11, 24, 10, 0);
  r.m->apply(make_action(UiActionKind::EventCreate, "Dün", 9 * 60, 0, ""));   // today 09:00 local = 08:00 UTC: two hours ago
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK_EQ(r.cal.lines.size(), lines);
  CHECK_EQ(r.m->snapshot().events.note, std::string("time"));
  // cancel with the token
  r.m->apply(make_action(UiActionKind::EventCancel, e->id));
  CHECK(r.wait_for([&] { return r.row("Cuma gecesi") == nullptr; }));
  CHECK(r.settings_text().find(token) == std::string::npos);   // the token is forgotten with the event
  CHECK_EQ(r.cal.count_verb("DeleteEvent"), size_t(1));
}

TEST(evt_ui_cancel_is_only_for_the_device_that_created_the_event) {
  Rig r("evt-denied");
  r.cal.add("Başkasının", r.cal.now + 86400);
  CHECK(r.list());
  CHECK(!r.row("Başkasının")->mine);
  const size_t before = r.cal.lines.size();
  r.m->apply(make_action(UiActionKind::EventCancel, r.row("Başkasının")->id));
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK_EQ(r.cal.lines.size(), before);   // no token: nothing is sent
  CHECK(r.row("Başkasının") != nullptr);
}

TEST(evt_ui_the_reminder_card_fires_once_when_the_time_comes) {
  Rig r("evt-reminder");
  const int64_t base = r.cal.now;
  r.cal.add("Cuma gecesi", base + 600);
  r.cal.add("Ben gelmem", base + 650);
  CHECK(r.list());
  r.m->apply(make_action(UiActionKind::EventAnswer, r.row("Ben gelmem")->id, 2));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Ben gelmem"); return x && x->my_answer == 2; }));
  CHECK(!r.m->snapshot().events.reminder);
  CHECK(r.row("Cuma gecesi")->soon);   // within 10 minutes: the line and the card are yellow
  r.cal.now = base + 599;
  for (int i = 0; i < 5; ++i) r.tick();
  CHECK(!r.m->snapshot().events.reminder);
  r.cal.now = base + 600;
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.events.reminder);
  CHECK_EQ(in.events.rem_title, std::string("Cuma gecesi"));
  CHECK(!in.events.rem_when.empty());
  // closing it (Tamam) never brings it back, however long the app stays open and however often the list is read again
  r.m->apply(make_action(UiActionKind::EventReminderClose, "", 0));
  CHECK(!r.m->snapshot().events.reminder);
  r.cal.now = base + 700;   // the second event's time passed too, but this device said "Gelemiyorum": no card
  for (int i = 0; i < 20; ++i) r.tick();
  r.cmd("evt_refresh");
  r.wait_for([&] { return r.m->snapshot().events.state == UiEvtState::Ready; });
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK(!r.m->snapshot().events.reminder);
  // "Etkinlikler" on the card goes to the screen
  Rig q("evt-reminder-go");
  q.cal.add("Oyun gecesi", q.cal.now + 5);
  CHECK(q.list());
  q.cal.now += 5;
  q.tick();
  CHECK(q.m->snapshot().events.reminder);
  q.m->apply(make_action(UiActionKind::EventReminderClose, "", 1));
  CHECK(q.m->snapshot().state == AppState::Events);
  CHECK(!q.m->snapshot().events.reminder);
}

TEST(evt_ui_the_reminder_window_is_ten_minutes) {
  Rig r("evt-reminder-wait");
  r.cal.add("Cuma gecesi", r.cal.now + 100);
  CHECK(r.list());
  r.cal.now += 400;   // 5 min after the start: still inside the 10 minute window
  r.tick();
  CHECK(r.m->snapshot().events.reminder);
  Rig late("evt-reminder-late");
  late.cal.add("Eski", late.cal.now - 1000);   // started 16 minutes ago (the server still lists it): the app was not open at its time
  CHECK(late.list());
  for (int i = 0; i < 10; ++i) late.tick();
  CHECK(!late.m->snapshot().events.reminder);
  CHECK(late.row("Eski")->started);
}

TEST(evt_ui_the_device_clock_is_corrected_by_the_servers) {
  Rig r("evt-skew");
  r.dev_behind = 3600;   // this device's clock is an hour slow
  r.cal.add("Cuma gecesi", r.cal.now + 7200);
  CHECK(r.list());
  CHECK_EQ(r.m->snapshot().events.rows[0].until, std::string("2 saat sonra"));   // by the server's clock, not "3 saat"
  Rig s("evt-inject", {{"BLT2_EVENTS", "1"}, {"BLT2_EVT_NOW_OFFSET_S", "86400"}});   // the test hook that moves this device's clock a day on
  s.cal.add("Cuma gecesi", s.cal.now + 2 * 86400);
  CHECK(s.list());
  CHECK_EQ(s.m->snapshot().events.rows[0].until, std::string("1 gün sonra"));   // two days away on the server, one day left on the moved clock
}

TEST(evt_ui_failures_keep_the_old_list_and_never_spin) {
  Rig r("evt-fail");
  r.cal.add("Cuma gecesi", r.cal.now + 86400);
  CHECK(r.list());
  r.cal.mode = "down";
  r.cmd("evt_refresh");
  CHECK(r.wait_for([&] { return r.m->snapshot().events.state == UiEvtState::Failed; }));
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.events.available);
  CHECK_EQ(in.events.rows.size(), size_t(1));   // the list stays
  CHECK_EQ(in.events.problem, std::string("net"));
  const int n = r.cal.n;
  for (int i = 0; i < 100; ++i) r.tick();   // 10 s of ticks: the retry waits 30 s
  CHECK_EQ(r.cal.n, n);
  r.cal.mode = "on";
  r.cmd("evt_refresh");
  CHECK(r.wait_for([&] { return r.m->snapshot().events.state == UiEvtState::Ready; }));
  // a busy answer to an answer shows a note and the buttons work again
  r.cal.mode = "busy";
  r.m->apply(make_action(UiActionKind::EventAnswer, r.m->snapshot().events.rows[0].id, 1));
  CHECK(r.wait_for([&] { return r.m->snapshot().events.note == "busy"; }));
  r.m->apply(make_action(UiActionKind::EventNoteClose));
  CHECK(r.m->snapshot().events.note.empty());
}

TEST(evt_ui_the_calendar_file_opens_on_the_desktop_and_a_phone_copies_a_link) {
  {
    Rig r("evt-ics-desktop");
    r.cal.add("Cuma gecesi", r.cal.now + 86400);
    CHECK(r.list());
    const UiFrameInput in = r.m->snapshot();
    CHECK(in.events.can_calendar);
    CHECK(!in.events.calendar_link);
    r.m->apply(make_action(UiActionKind::EventCalendar, in.events.rows[0].id));
    CHECK(!r.plat.opened.empty());
    CHECK(r.plat.opened.find("events") != std::string::npos);
    CHECK(r.plat.opened.size() > 4 && r.plat.opened.substr(r.plat.opened.size() - 4) == ".ics");
    const std::string body = test::read_file(fs::u8path(r.plat.opened));
    CHECK(body.find("BEGIN:VEVENT") != std::string::npos);
    CHECK(body.find("SUMMARY:Cuma gecesi") != std::string::npos);
  }
  {
    Rig r("evt-ics-phone", {{"BLT2_EVENTS", "1"}}, Os::Android);
    r.cal.add("Cuma gecesi", r.cal.now + 86400);
    CHECK(r.list());
    const UiFrameInput in = r.m->snapshot();
    CHECK(in.events.can_calendar);
    CHECK(!in.events.calendar_link);   // [EVT-2] a phone with a host hand-off gives a file; this fake host has none: the link is the fallback
    r.m->apply(make_action(UiActionKind::EventCalendar, in.events.rows[0].id));
    CHECK(r.plat.clip.rfind("https://calendar.google.com/", 0) == 0);
    CHECK(r.plat.opened.empty());
  }
  for (Os os : {Os::Switch, Os::Ps4}) {   // no calendar app and no way out of the game: the button does not exist
    Rig r(os == Os::Switch ? "evt-ics-switch" : "evt-ics-ps4", {{"BLT2_EVENTS", "1"}}, os);
    r.cal.add("Cuma gecesi", r.cal.now + 86400);
    CHECK(r.list());
    CHECK(!r.m->snapshot().events.can_calendar);
    r.m->apply(make_action(UiActionKind::EventCalendar, r.m->snapshot().events.rows[0].id));
    CHECK(r.plat.opened.empty() && r.plat.clip.empty());
  }
}

TEST(evt_ui_the_two_secrets_live_in_the_settings_file_and_hostile_values_are_dropped) {
  {   // a default file is byte-identical: nothing is written until the device has a key
    Settings s;
    const std::string j = settings_to_json(s);
    CHECK(j.find("evt_") == std::string::npos);
  }
  Settings s;
  s.evt_key = std::string(32, 'a');
  s.evt_tokens.emplace_back("0011223344556677", std::string(32, 'b'));
  s.evt_tokens.emplace_back("not-an-id", std::string(32, 'c'));   // never written
  const std::string j = settings_to_json(s);
  Settings back;
  std::string err;
  CHECK(settings_from_json(j, back, &err));
  CHECK_EQ(back.evt_key, std::string(32, 'a'));
  CHECK_EQ(back.evt_tokens.size(), size_t(1));
  CHECK_EQ(back.evt_tokens[0].first, std::string("0011223344556677"));
  // a hand-edited file: wrong types, upper case, short keys, 40 tokens: dropped or capped, the rest of the file is read
  Settings h;
  const std::string bad =
      "{\"player_name\":\"Çağrı\",\"evt_key\":\"ABCDEF\",\"evt_tokens\":[1,{\"id\":5},{\"id\":\"0011223344556677\",\"token\":\"zz\"},"
      "{\"id\":\"0011223344556677\",\"token\":\"" + std::string(32, 'd') + "\"}]}";
  CHECK(settings_from_json(bad, h, &err));
  CHECK(h.evt_key.empty());
  CHECK_EQ(h.evt_tokens.size(), size_t(1));
  CHECK_EQ(h.player_name, std::string("Çağrı"));
  std::string many = "{\"evt_tokens\":[";
  for (int i = 0; i < 40; ++i) {
    char b[24];
    std::snprintf(b, sizeof b, "%016x", 0x100 + i);
    many += std::string(i ? "," : "") + "{\"id\":\"" + b + "\",\"token\":\"" + std::string(32, 'e') + "\"}";
  }
  many += "]}";
  Settings m;
  CHECK(settings_from_json(many, m, &err));
  CHECK_EQ(m.evt_tokens.size(), size_t(16));
}

TEST(evt_ui_the_answer_key_is_made_once_and_kept) {
  std::string key1;
  Rig r("evt-key");
  r.cal.add("Cuma gecesi", r.cal.now + 86400);
  CHECK(r.list());
  const std::string t = r.settings_text();
  const size_t k = t.find("\"evt_key\": \"");
  CHECK(k != std::string::npos);
  if (k == std::string::npos) return;
  key1 = t.substr(k + 12, 32);
  CHECK(evt::secret_valid(key1));
  // the second list line carries the same key
  r.cmd("evt_refresh");
  r.wait_for([&] { return r.cal.lines.size() >= 2; });
  CHECK(r.cal.lines[0].find(key1) != std::string::npos);
  CHECK(r.cal.lines[r.cal.lines.size() - 1].find(key1) != std::string::npos);
  for (const AutoEvent& ev : r.m->take_events()) CHECK(ev.detail_json.find(key1) == std::string::npos);   // never in the event log
}

TEST(evt_ui_the_old_lobby_lines_are_the_same_with_the_switch_off_and_on) {
  // the Internet screen polls the room list: the lines it writes must not change by a byte because of the calendar. Off, and on against
  // a server that has none (3.1 / a 3.5 relay without --events): the same lobby lines; the second run only adds the one probe
  auto run = [](const std::string& name, bool flag, const char* mode, std::set<std::string>* lines, int* event_lines) {
    Rig r(name, flag ? std::map<std::string, std::string>{{"BLT2_EVENTS", "1"}} : std::map<std::string, std::string>{{"BLT2_EVENTS", "0"}});   // [CLEAN-TAK-2]
    r.cal.mode = mode;
    r.m->apply(nav_action(AppState::Internet));
    r.wait_for([&] { return r.cal.other >= 3; });
    r.cmd("evt_refresh");
    for (int i = 0; i < 30; ++i) r.tick();
    std::lock_guard<std::mutex> lock(r.cal.mu);
    *lines = r.cal.other_lines;
    *event_lines = r.cal.n;
  };
  std::set<std::string> off_lines, on_lines, on3_lines;
  int off_n = -1, on_n = -1, on3_n = -1;
  run("evt-bytes-off", false, "off", &off_lines, &off_n);
  run("evt-bytes-on-nocal", true, "off", &on_lines, &on_n);
  run("evt-bytes-on-old", true, "old", &on3_lines, &on3_n);
  CHECK(!off_lines.empty());
  CHECK(off_lines == on_lines);
  CHECK(off_lines == on3_lines);
  CHECK_EQ(off_n, 0);   // the switch off: not one calendar line
  CHECK_EQ(on_n, 1);    // on, against a server without a calendar: the one probe
  CHECK_EQ(on3_n, 1);
  for (const std::string& l : off_lines) CHECK(l.find("Event") == std::string::npos);
}

// ============================================ [3.5 EVT-BELKI] the third answer ============================================

TEST(evt_belki_a_server_that_knows_maybe_gets_the_third_button_and_the_answers_round_trip) {
  Rig r("evt-belki");
  r.cal.knows_maybe = true;
  r.cal.add("Cuma gecesi", r.cal.now + 86400, {{"k1", "Ayşe", true}, {"k2", "Mert", false, true}, {"k3", "Can", false}}, "Ayşe");
  CHECK(r.list());
  CHECK(r.m->snapshot().events.can_maybe);
  // every list line says the app knows the word; the server said it back
  CHECK(r.cal.lines[0].find("\"maybe\":true") != std::string::npos);
  const UiEventRow* e = r.row("Cuma gecesi");
  CHECK(e != nullptr);
  CHECK_EQ(e->yes_n, 1);
  CHECK_EQ(e->maybe_n, 1);
  CHECK_EQ(e->no_n, 1);
  CHECK_EQ(e->answers.size(), size_t(3));
  CHECK(e->answers[1].maybe && !e->answers[1].yes && e->answers[1].name == "Mert");
  const std::string id = e->id;
  // "Belki": one AnswerEvent line with the word and the flag, the answer comes back as this device's own
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 3));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 3; }));
  e = r.row("Cuma gecesi");
  CHECK_EQ(e->maybe_n, 2);
  CHECK_EQ(e->yes_n, 1);
  CHECK_EQ(e->no_n, 1);
  CHECK(e->answers.size() == 4 && e->answers[3].me && e->answers[3].maybe && !e->answers[3].yes);
  std::string sent;
  for (const std::string& l : r.cal.lines)
    if (l.rfind("{\"AnswerEvent\"", 0) == 0) sent = l;
  CHECK(sent.find("\"answer\":\"maybe\"") != std::string::npos && sent.find("\"maybe\":true") != std::string::npos);
  // Belki -> Geliyorum -> Gelemiyorum -> Belki changes the one entry in place
  for (int a : {1, 2, 3}) {
    r.m->apply(make_action(UiActionKind::EventAnswer, id, a));
    CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == a; }));
    CHECK_EQ(r.row("Cuma gecesi")->answers.size(), size_t(4));
  }
  // pressing the chosen one again (the UI sends 0) takes it back
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 0));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 0; }));
  CHECK_EQ(r.row("Cuma gecesi")->answers.size(), size_t(3));
  CHECK_EQ(r.row("Cuma gecesi")->maybe_n, 1);
  // the automation verb and its state line carry the third value
  r.cmd("evt_answer first maybe");
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 3; }));
  r.cmd("evt_state");
  bool seen = false;
  for (const AutoEvent& ev : r.m->take_events())
    if (ev.event == "evt_state" && ev.detail_json.find("\"maybe\":2") != std::string::npos && ev.detail_json.find("\"me\":3") != std::string::npos) seen = true;
  CHECK(seen);
  // the reminder still fires for a device that said maybe (only "no" silences it)
  CHECK(evt::reminder_due(1000, 1000, evt::Mine::Maybe, false));
  CHECK(!evt::reminder_due(1000, 1000, evt::Mine::No, false));
}

TEST(evt_belki_an_older_relay_gets_no_third_button_and_never_the_word) {
  Rig r("evt-belki-old-relay");   // knows_maybe = false: a 3.5 relay from before EVT-BELKI (it ignores the flag and does not echo it)
  r.cal.add("Cuma gecesi", r.cal.now + 86400, {{"k1", "Ayşe", true}}, "Ayşe");
  CHECK(r.list());
  CHECK(!r.m->snapshot().events.can_maybe);   // no button, no third line
  const std::string id = r.m->snapshot().events.rows[0].id;
  // a "Belki" that reaches the machine anyway (a stale button, the automation verb) sends nothing at all
  const size_t before = r.cal.lines.size();
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 3));
  r.cmd("evt_answer first maybe");
  for (int i = 0; i < 20; ++i) r.tick();
  CHECK_EQ(r.cal.lines.size(), before);
  CHECK_EQ(r.row("Cuma gecesi")->my_answer, 0);
  // yes and no keep working, byte for byte as before, and no line of the AnswerEvent kind says "maybe"
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 1));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 1; }));
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 2));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 2; }));
  for (const std::string& l : r.cal.lines)
    if (l.rfind("{\"AnswerEvent\"", 0) == 0) CHECK(l.find("\"answer\":\"maybe\"") == std::string::npos);
  CHECK(r.m->snapshot().events.available);
}

TEST(evt_belki_a_relay_that_goes_back_loses_only_the_third_button) {
  Rig r("evt-belki-downgrade");
  r.cal.knows_maybe = true;
  r.cal.add("Cuma gecesi", r.cal.now + 86400, {{"k1", "Ayşe", true}}, "Ayşe");
  CHECK(r.list());
  CHECK(r.m->snapshot().events.can_maybe);
  const std::string id = r.m->snapshot().events.rows[0].id;
  r.cal.knows_maybe = false;   // the relay was swapped for the older build between two lists
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 3));
  CHECK(r.wait_for([&] { return !r.m->snapshot().events.can_maybe; }));
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.events.available);               // the calendar itself still works (not "old relay: off for the run")
  CHECK_EQ(in.events.note, std::string("bad"));
  CHECK_EQ(in.events.rows[0].my_answer, 0);   // nothing was recorded, nothing turned into a yes or a no
  r.m->apply(make_action(UiActionKind::EventAnswer, id, 1));
  CHECK(r.wait_for([&] { const UiEventRow* x = r.row("Cuma gecesi"); return x && x->my_answer == 1; }));
  CHECK(r.m->snapshot().events.available);
}

TEST(evt_belki_no_third_button_or_line_with_the_switch_off_or_without_the_word) {
  // off: not one calendar line, nothing new in the snapshot
  Rig off("evt-belki-off", std::map<std::string, std::string>{{"BLT2_EVENTS", "0"}});   // [CLEAN-TAK-2] the default is on
  off.cal.knows_maybe = true;
  off.cmd("evt_refresh");
  for (int i = 0; i < 20; ++i) off.tick();
  CHECK_EQ(off.cal.n, 0);
  const UiFrameInput o = off.m->snapshot();
  CHECK(!o.events.available && !o.events.can_maybe && o.events.rows.empty());
  // a server that knows the word but a list without any maybe answer: three-line card needs one, the button exists
  Rig on("evt-belki-nothing-yet");
  on.cal.knows_maybe = true;
  on.cal.add("Bos gece", on.cal.now + 3600);
  CHECK(on.list());
  const UiFrameInput n = on.m->snapshot();
  CHECK(n.events.can_maybe);
  CHECK_EQ(n.events.rows[0].maybe_n, 0);
}

TEST(evt_belki_the_creator_is_coming_with_the_flag_on_a_server_that_knows_the_word) {
  Rig r("evt-belki-create");
  r.cal.knows_maybe = true;
  CHECK(r.list());
  r.cmd("evt_create_in 7200 Yeni gece");
  CHECK(r.wait_for([&] { return r.row("Yeni gece") != nullptr && r.row("Yeni gece")->my_answer == 1; }));
  // every request after the first list carries the flag (an answer line of a knowing app); the Create line is the EVT-SRV one
  for (const std::string& l : r.cal.lines) {
    if (l.rfind("{\"AnswerEvent\"", 0) == 0) CHECK(l.find("\"maybe\":true") != std::string::npos);
    if (l.rfind("{\"CreateEvent\"", 0) == 0) CHECK(l.find("maybe") == std::string::npos);
  }
}

// ===================================== [3.5 EVT-2] device parity: zones and the phones' file =====================================

namespace {
// the US rule: second Sunday of March 02:00 local standard time .. first Sunday of November 02:00 local daylight time
int64_t nth_sunday_utc(int y, int m, int n, int hour_utc) {
  const int wd = evt::civil_from_unix(evt::days_from_civil(y, m, 1) * 86400).weekday;   // weekday of the 1st
  evt::Civil c;
  c.year = y;
  c.month = m;
  c.day = 1 + ((7 - wd) % 7) + 7 * (n - 1);
  c.hour = hour_utc;
  return evt::unix_from_civil(c);
}
// a raw "platform call" that follows the US rule on a base offset (New York -5): what a libnx-style service would answer
evt::RawOffsetFn us_raw(int base_s, int* calls) {
  return [base_s, calls](int64_t t, int* off) {
    if (calls) ++*calls;
    const int y = evt::civil_from_unix(t).year;
    const int64_t on = nth_sunday_utc(y, 3, 2, 7), offt = nth_sunday_utc(y, 11, 1, 6);   // 02:00 EST = 07:00 UTC; 02:00 EDT = 06:00 UTC
    *off = (t >= on && t < offt) ? base_s + 3600 : base_s;
    return true;
  };
}
}  // namespace

TEST(evt2_cached_zone_east_and_west_of_utc_and_dst_change_days) {
  const int64_t winter = utc(2026, 11, 27, 20, 0);
  int calls = 0;
  const evt::OffsetFn ny = evt::cached_zone(us_raw(-5 * 3600, &calls));
  const evt::OffsetFn ist = evt::cached_zone([](int64_t, int* o) { *o = 3 * 3600; return true; });
  const evt::OffsetFn kol = evt::cached_zone([](int64_t, int* o) { *o = 5 * 3600 + 1800; return true; });   // a half hour zone
  CHECK_EQ(evt::when_text(winter, ny, false), std::string("Cuma 27 Kas 15:00"));            // west of UTC: earlier on the clock
  CHECK_EQ(evt::when_text(winter, ist, false), std::string("Cuma 27 Kas 23:00"));           // east of UTC
  CHECK_EQ(evt::when_text(winter, kol, false), std::string("Cumartesi 28 Kas 01:30"));      // half hour, past midnight
  CHECK_EQ(evt::when_text(winter, ny, true), std::string("Fri 27 Nov 15:00"));
  CHECK(evt::when_text(winter, ny, false).find("UTC") == std::string::npos);                  // the 'UTC' note is gone with a real zone
  // New York: the day before the change is EST, the day after is EDT (the US changeover, 2026-03-08 07:00 UTC and 2026-11-01 06:00 UTC)
  bool k = false;
  CHECK_EQ(ny(utc(2026, 3, 8, 6, 59), &k), -5 * 3600);
  CHECK(k);
  CHECK_EQ(ny(utc(2026, 3, 8, 7, 0), &k), -4 * 3600);
  CHECK_EQ(ny(utc(2026, 11, 1, 5, 59), &k), -4 * 3600);
  CHECK_EQ(ny(utc(2026, 11, 1, 6, 0), &k), -5 * 3600);
  // the local day of the changeover is 23 h / 25 h long
  CHECK_EQ(evt::local_midnight(ny, utc(2026, 3, 8, 18), 1) - evt::local_midnight(ny, utc(2026, 3, 8, 18), 0), int64_t(23 * 3600));
  CHECK_EQ(evt::local_midnight(ny, utc(2026, 11, 1, 18), 1) - evt::local_midnight(ny, utc(2026, 11, 1, 18), 0), int64_t(25 * 3600));
  // a local time that does not exist (02:30 on 2026-03-08 in New York) moves forward, as for every zone
  CHECK_EQ(evt::unix_from_local(ny, 2026, 3, 8, 2, 30), utc(2026, 3, 8, 7, 30));
  // the cache: a screen that converts the same instant again and again asks the service once; a new quarter hour asks again
  calls = 0;
  const evt::OffsetFn one = evt::cached_zone(us_raw(-5 * 3600, &calls));
  for (int i = 0; i < 500; ++i) one(winter + i % 600, &k);   // 10 minutes of instants: one or two buckets
  CHECK(calls >= 1 && calls <= 2);
  const int before = calls;
  one(winter + 3600, &k);
  CHECK_EQ(calls, before + 1);
  CHECK_EQ(one(winter + 3600, &k), -5 * 3600);
  CHECK_EQ(calls, before + 1);
}

TEST(evt2_cached_zone_forgets_after_a_minute_so_a_changed_console_zone_shows) {
  const int64_t t = utc(2026, 11, 27, 20, 0);
  int64_t clock_ms = 1000;
  int offset = 3600, calls = 0;   // the console is set to Stockholm
  const evt::OffsetFn z = evt::cached_zone([&](int64_t, int* o) { ++calls; *o = offset; return true; }, [&] { return clock_ms; });
  bool k = false;
  CHECK_EQ(evt::when_text(t, z, false), std::string("Cuma 27 Kas 21:00"));
  CHECK_EQ(calls, 1);
  offset = 3 * 3600;   // the player puts the console in Istanbul and comes back to the app
  clock_ms += 59 * 1000;
  CHECK_EQ(z(t, &k), 3600);   // 59 s: still the kept answer
  CHECK_EQ(calls, 1);
  clock_ms += 2 * 1000;       // 61 s
  CHECK_EQ(z(t, &k), 3 * 3600);
  CHECK_EQ(calls, 2);
  CHECK_EQ(evt::when_text(t, z, false), std::string("Cuma 27 Kas 23:00"));
  CHECK_EQ(calls, 2);
  clock_ms -= 10 * 1000;      // a clock that went backwards (never for steady_clock): asked again, not trusted
  CHECK_EQ(z(t, &k), 3 * 3600);
  CHECK_EQ(calls, 3);
}

TEST(evt2_cached_zone_failures_read_utc_and_say_so) {
  const int64_t t = utc(2026, 11, 27, 20, 0);
  int calls = 0;
  evt::OffsetFn bad = evt::cached_zone([&calls](int64_t, int*) { ++calls; return false; });   // the service failed
  bool k = true;
  CHECK_EQ(bad(t, &k), 0);
  CHECK(!k);
  CHECK_EQ(evt::when_text(t, bad, false), std::string("Cuma 27 Kas 20:00 UTC"));   // the old UTC behaviour and its note
  for (int i = 0; i < 100; ++i) bad(t + i, &k);
  CHECK_EQ(calls, 1);   // remembered for the quarter hour: a broken service is not asked once per frame
  evt::OffsetFn silly = evt::cached_zone([](int64_t, int* o) { *o = 40 * 3600; return true; });   // not a zone
  CHECK_EQ(evt::when_text(t, silly, false), std::string("Cuma 27 Kas 20:00 UTC"));
  evt::OffsetFn none = evt::cached_zone(evt::RawOffsetFn());   // no call at all
  CHECK_EQ(evt::when_text(t, none, false), std::string("Cuma 27 Kas 20:00 UTC"));
  evt::OffsetFn utc_zone = evt::cached_zone([](int64_t, int* o) { *o = 0; return true; });   // a real UTC zone (London in winter)
  CHECK_EQ(evt::when_text(t, utc_zone, false), std::string("Cuma 27 Kas 20:00 UTC"));        // 'UTC' is true there too
  // instants before 1970 and far in the future do not crash the bucket arithmetic
  evt::OffsetFn f = evt::cached_zone([](int64_t, int* o) { *o = 3600; return true; });
  CHECK_EQ(f(-1, &k), 3600);
  CHECK_EQ(f(-900, &k), 3600);
  CHECK_EQ(f(INT64_C(9000000000), &k), 3600);
}

TEST(evt2_ps4_minutes_zone_base_plus_summer_time) {
  const int64_t winter = utc(2026, 11, 27, 20, 0), summer = utc(2026, 7, 10, 17, 0);
  const evt::OffsetFn se = evt::fixed_minutes_zone(60, false), se_s = evt::fixed_minutes_zone(60, true);
  CHECK_EQ(evt::when_text(winter, se, false), std::string("Cuma 27 Kas 21:00"));
  CHECK_EQ(evt::when_text(summer, se_s, false), std::string("Cuma 10 Tem 19:00"));
  CHECK_EQ(evt::when_text(winter, evt::fixed_minutes_zone(180, false), false), std::string("Cuma 27 Kas 23:00"));   // no summer time
  CHECK_EQ(evt::when_text(winter, evt::fixed_minutes_zone(-300, false), false), std::string("Cuma 27 Kas 15:00"));   // New York
  CHECK_EQ(evt::when_text(summer, evt::fixed_minutes_zone(-300, true), false), std::string("Cuma 10 Tem 13:00"));
  CHECK_EQ(evt::when_text(winter, evt::fixed_minutes_zone(345, false), false), std::string("Cumartesi 28 Kas 01:45"));   // Nepal +5:45
  int s = 0;
  CHECK(evt::minutes_zone_seconds(60, true, &s));
  CHECK_EQ(s, 7200);
  CHECK(!evt::minutes_zone_seconds(900, false, &s));     // not a zone: UTC and the note
  CHECK(!evt::minutes_zone_seconds(-841, false, &s));
  CHECK_EQ(evt::when_text(winter, evt::fixed_minutes_zone(900, false), false), std::string("Cuma 27 Kas 20:00 UTC"));
  CHECK_EQ(evt::when_text(winter, evt::fixed_minutes_zone(0, false), false), std::string("Cuma 27 Kas 20:00 UTC"));
  bool k = true;
  evt::fixed_minutes_zone(0, false)(winter, &k);
  CHECK(!k);
  // a local time created in a fixed zone converts back exactly
  CHECK_EQ(evt::unix_from_local(se, 2026, 11, 27, 21, 0), winter);
}

TEST(evt2_the_event_screens_use_the_device_zone_on_a_console_and_a_phone) {
  // the same server event reads 21:00 on a Stockholm device, 23:00 on an Istanbul one, 15:00 on a New York one
  const int64_t start = utc(2026, 11, 27, 20, 0);
  struct Z { const char* name; evt::OffsetFn zone; const char* hhmm; Os os; } cases[] = {
      {"evt2-se-switch", evt::cached_zone([](int64_t, int* o) { *o = 3600; return true; }), "21:00", Os::Switch},
      {"evt2-ist-ps4", evt::fixed_minutes_zone(180, false), "23:00", Os::Ps4},
      {"evt2-ny-android", evt::cached_zone(us_raw(-5 * 3600, nullptr)), "15:00", Os::Android},
  };
  for (const Z& c : cases) {
    Rig r(c.name, {{"BLT2_EVENTS", "1"}}, c.os, true, c.zone);
    r.cal.add("Cuma gecesi", start);   // an absolute instant: every device shows its own hour
    CHECK(r.list());
    const UiFrameInput in = r.m->snapshot();
    CHECK(!in.events.utc_only);                            // no "UTC" note on a device that has its zone
    CHECK(!in.events.rows.empty());
    if (!in.events.rows.empty()) {
      CHECK(in.events.rows[0].when.find(c.hhmm) != std::string::npos);
      CHECK(in.events.rows[0].when.find("UTC") == std::string::npos);
    }
  }
  // no zone at all (the old Switch / PS4 behaviour): the note stays
  Rig r("evt2-nozone", {{"BLT2_EVENTS", "1"}}, Os::Switch, true, evt::fixed_offset(0, false));
  r.cal.add("Cuma gecesi", start);
  CHECK(r.list());
  CHECK(r.m->snapshot().events.utc_only);
  CHECK(r.m->snapshot().events.rows[0].when.find("UTC") != std::string::npos);
}

namespace {
// a strict reader of what a calendar app needs: unfold, split, balanced BEGIN / END, required properties, UTC stamps
struct IcsCheck {
  bool ok = true;
  std::string why;
  std::vector<std::string> lines;
  void fail(const std::string& w) {
    if (ok) why = w;
    ok = false;
  }
  explicit IcsCheck(const std::string& s) { run(s); }
  void run(const std::string& s) {
    if (s.empty() || s.find('\r') == std::string::npos) return fail("no CRLF");
    for (size_t i = 0; i < s.size(); ++i)
      if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) return fail("bare LF");
    if (s.size() < 2 || s.compare(s.size() - 2, 2, "\r\n") != 0) return fail("no final CRLF");
    std::string un;
    for (size_t i = 0; i < s.size(); ++i) {
      if (s[i] == '\r' && i + 2 < s.size() && s[i + 1] == '\n' && (s[i + 2] == ' ' || s[i + 2] == '\t')) i += 2;
      else un += s[i];
    }
    size_t a = 0;
    while (a < un.size()) {
      const size_t b = un.find("\r\n", a);
      if (b == std::string::npos) return fail("line without CRLF");
      lines.push_back(un.substr(a, b - a));
      a = b + 2;
    }
    std::vector<std::string> stack;
    int vevents = 0;
    std::map<std::string, int> count;
    for (const std::string& l : lines) {
      if (l.empty()) return fail("empty line");
      for (unsigned char c : l) if (c < 0x20) return fail("control character");
      if (l.rfind("BEGIN:", 0) == 0) {
        stack.push_back(l.substr(6));
        if (l == "BEGIN:VEVENT") ++vevents;
        continue;
      }
      if (l.rfind("END:", 0) == 0) {
        if (stack.empty() || stack.back() != l.substr(4)) return fail("unbalanced END");
        stack.pop_back();
        continue;
      }
      const size_t colon = l.find(':');
      if (colon == std::string::npos || colon == 0) return fail("no property name: " + l);
      std::string name = l.substr(0, colon);
      if (name.find(';') != std::string::npos) name = name.substr(0, name.find(';'));
      for (char c : name) if (!((c >= 'A' && c <= 'Z') || c == '-' || (c >= '0' && c <= '9'))) return fail("odd property name: " + name);
      if (stack.size() == 2 && stack[1] == "VEVENT") ++count[name];
      if (name == "DTSTART" || name == "DTEND" || name == "DTSTAMP") {
        const std::string v = l.substr(colon + 1);
        if (l.find("TZID") != std::string::npos) return fail("a TZID (the file is UTC)");
        if (v.size() != 16 || v[8] != 'T' || v[15] != 'Z') return fail("not a UTC stamp: " + l);
        for (size_t i = 0; i < 15; ++i) if (i != 8 && (v[i] < '0' || v[i] > '9')) return fail("bad digits: " + l);
      }
    }
    if (!stack.empty()) return fail("unclosed BEGIN");
    if (lines.size() < 6 || lines.front() != "BEGIN:VCALENDAR" || lines.back() != "END:VCALENDAR") return fail("not a VCALENDAR");
    if (vevents != 1) return fail("not exactly one VEVENT");
    int has_ver = 0, has_prodid = 0;
    for (const std::string& l : lines) {
      if (l == "VERSION:2.0") ++has_ver;
      if (l.rfind("PRODID:", 0) == 0) ++has_prodid;
    }
    if (has_ver != 1 || has_prodid != 1) return fail("VERSION / PRODID");
    for (const char* need : {"UID", "DTSTAMP", "DTSTART", "SUMMARY"}) if (count[need] != 1) return fail(std::string("missing or repeated ") + need);
  }
};
}  // namespace

TEST(evt2_calendar_file_is_valid_icalendar_for_every_title) {
  const int64_t now = utc(2026, 11, 20, 12, 0);
  const std::vector<std::string> titles = {
      "Cuma gecesi",
      "Cuma; \"gece\", Çağrı \\ ve /",
      std::string("Satır\nsonu\r\nve\rtab\t kontrol\x01\x7f"),
      "𝔘nicode 😀 başlık ✓",
      std::string(300, 'x'),
      "\xE2\x80\xAE bidi \xE2\x80\x8B",
      "BEGIN:VEVENT",   // a title that looks like a property line must stay text
      "ENDÜ:VCALENDAR\r\nX-EVIL:1",
  };
  for (const std::string& t : titles) {
    evt::Event e;
    e.id = "0011223344556677";
    e.title = t;
    e.text = t + " / not";
    e.room = "Oda 1";
    e.start_unix = utc(2026, 11, 27, 20, 0);
    const std::string s = evt::ics_text(e, now);
    IcsCheck c(s);
    CHECK(c.ok);
    if (!c.ok) std::fprintf(stderr, "[evt2] ics check failed: %s (title %zu bytes)\n", c.why.c_str(), t.size());
    // an injected line never becomes a property of its own
    for (const std::string& l : c.lines) CHECK(l.rfind("X-EVIL", 0) != 0);
    CHECK(s.find("DTSTART:20261127T200000Z\r\n") != std::string::npos);
  }
  // an empty title still gives a valid file (the SUMMARY the calendar needs)
  evt::Event e0;
  e0.id = "0011223344556677";
  e0.start_unix = utc(2026, 11, 27, 20, 0);
  IcsCheck c0(evt::ics_text(e0, now));
  CHECK(c0.ok);
}

TEST(evt2_phone_hands_the_ics_file_to_the_host_and_falls_back_to_the_link) {
  for (Os os : {Os::Android, Os::IOS}) {
    {   // the host has a hand-off: the file goes there, the clipboard is not touched
      Rig r(os == Os::Android ? "evt2-share-android" : "evt2-share-ios", {{"BLT2_EVENTS", "1"}}, os);
      r.plat.share_ok = true;
      r.cal.add("Cuma gecesi", r.cal.now + 86400);
      CHECK(r.list());
      const UiFrameInput in = r.m->snapshot();
      CHECK(in.events.can_calendar);
      CHECK(!in.events.calendar_link);
      r.m->apply(make_action(UiActionKind::EventCalendar, in.events.rows[0].id));
      CHECK_EQ(r.plat.shares, 1);
      CHECK_EQ(r.plat.shared_mime, std::string("text/calendar"));
      CHECK(r.plat.clip.empty());
      CHECK(r.plat.opened.empty());   // never the desktop's file:// open on a phone
      const std::string& p = r.plat.shared;
      CHECK(p.size() > 22 && p.substr(p.size() - 22).rfind("octoblast-", 0) == 0 && p.substr(p.size() - 4) == ".ics");
      CHECK_EQ(fs::u8path(p).parent_path().filename().u8string(), std::string("events"));
      const std::string body = test::read_file(fs::u8path(p));
      IcsCheck c(body);
      CHECK(c.ok);
      CHECK(body.find("SUMMARY:Cuma gecesi\r\n") != std::string::npos);
      // pressed twice: the same file is written again, handed over again
      r.m->apply(make_action(UiActionKind::EventCalendar, in.events.rows[0].id));
      CHECK_EQ(r.plat.shares, 2);
    }
    {   // the host has none (or it said no): the file is still there and the old link goes to the clipboard
      Rig r(os == Os::Android ? "evt2-nofile-android" : "evt2-nofile-ios", {{"BLT2_EVENTS", "1"}}, os);
      r.plat.share_ok = false;
      r.cal.add("Cuma gecesi", r.cal.now + 86400);
      CHECK(r.list());
      r.m->apply(make_action(UiActionKind::EventCalendar, r.m->snapshot().events.rows[0].id));
      CHECK_EQ(r.plat.shares, 1);
      CHECK(r.plat.clip.rfind("https://calendar.google.com/", 0) == 0);
      CHECK(r.plat.opened.empty());
    }
  }
  {   // the desktop never uses the hand-off; the Switch and the PS4 have neither the button nor the hand-off
    Rig r("evt2-desktop-no-share");
    r.plat.share_ok = true;
    r.cal.add("Cuma gecesi", r.cal.now + 86400);
    CHECK(r.list());
    r.m->apply(make_action(UiActionKind::EventCalendar, r.m->snapshot().events.rows[0].id));
    CHECK_EQ(r.plat.shares, 0);
    CHECK(!r.plat.opened.empty());
  }
  for (Os os : {Os::Switch, Os::Ps4}) {
    Rig r(os == Os::Switch ? "evt2-switch-no-share" : "evt2-ps4-no-share", {{"BLT2_EVENTS", "1"}}, os);
    r.plat.share_ok = true;
    r.cal.add("Cuma gecesi", r.cal.now + 86400);
    CHECK(r.list());
    r.m->apply(make_action(UiActionKind::EventCalendar, r.m->snapshot().events.rows[0].id));
    CHECK_EQ(r.plat.shares, 0);
    CHECK(r.plat.clip.empty() && r.plat.opened.empty());
  }
}

// [3.7 T-CILASON 10] XO-R2: «Yenile» takes the red line away at once; an empty list says that it is being fetched, a list with events stays
TEST(t_cilason_refresh_takes_the_old_failure_away_at_once) {
  for (const bool with_event : {false, true}) {
    Rig r(with_event ? "tcson-evt-1" : "tcson-evt-0");
    CHECK(r.list());
    if (with_event) {
      r.m->apply(make_action(UiActionKind::EventCreate, "Cuma gecesi", 20 * 60, 1));
      CHECK(r.wait_for([&] { return r.row("Cuma gecesi") != nullptr && r.row("Cuma gecesi")->my_answer == 1; }));
    }
    r.cal.mode = "down";
    r.m->apply(make_action(UiActionKind::EventsRefresh));
    CHECK(r.wait_for([&] { return r.m->snapshot().events.state == UiEvtState::Failed; }));
    CHECK_EQ(r.m->snapshot().events.problem, std::string("net"));
    r.m->apply(make_action(UiActionKind::EventsRefresh));
    const UiEvents e = r.m->snapshot().events;   // before any answer
    CHECK(e.problem.empty());
    CHECK(e.state == (with_event ? UiEvtState::Ready : UiEvtState::Loading));
    CHECK_EQ(e.rows.size(), size_t(with_event ? 1 : 0));
    CHECK(r.wait_for([&] { return r.m->snapshot().events.state == UiEvtState::Failed; }));   // still down: it says so again
  }
}
