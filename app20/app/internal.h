// app20/app/internal.h -- helpers shared by app/*.cpp that are not part of the seam (owner: track C).
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "app/app_api.h"

namespace blt2::app {

namespace json {
class Value;
}
// [v3.1 B10] proto/lobby.rs MatchLcap as JSON (lobby_proto.cpp): the lobby wire's object, also the settings file's
// "lcap_last". Reading is lenient: false = malformed.
json::Value match_lcap_value(const MatchLcap& m);
bool match_lcap_read(const json::Value& v, MatchLcap& m);
json::Value room_lcap_value(const RoomLcap& r);   // RoomDetailExt.lcap (also app20/lansrv lobby_wire.cpp)
json::Value bets_value(const std::vector<BetWire>& b);   // [v3.1 B13] RoomDetailExt.bets (also lobby_wire.cpp)
json::Value left_out_value(const LeftOut& l);   // [3.7 X-GIRIS] RoomDetailExt.left_out (also lobby_wire.cpp)
json::Value departed_value(const std::vector<Departed>& d);   // [3.5 VI-1] RoomDetailExt.departed (also lobby_wire.cpp)

inline double mono_s() {
  using clock = std::chrono::steady_clock;
  static const auto t0 = clock::now();
  return std::chrono::duration<double>(clock::now() - t0).count();
}

inline double wall_unix_s() {
  return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Ctl::spawn_job: run `fn` on a worker thread unless a job with the same tag is in flight. Finished threads
// are reaped on the next run(); the destructor joins everything (every job is bounded by the 3 s lobby
// timeouts and its retries).
class JobRunner {
 public:
  JobRunner() = default;
  JobRunner(const JobRunner&) = delete;
  JobRunner& operator=(const JobRunner&) = delete;
  ~JobRunner() { join_all(); }

  bool run(const std::string& tag, std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(mu_);
    reap_locked();
    if (!tag.empty() && busy_.count(tag)) return false;
    if (!tag.empty()) busy_.insert(tag);
    auto done = std::make_shared<std::atomic<bool>>(false);
    Job j;
    j.done = done;
    j.thread = std::thread([this, tag, fn = std::move(fn), done]() {
      fn();
      {
        std::lock_guard<std::mutex> l(mu_);
        if (!tag.empty()) busy_.erase(tag);
      }
      done->store(true);
    });
    jobs_.push_back(std::move(j));
    return true;
  }
  bool busy(const std::string& tag) const {
    std::lock_guard<std::mutex> lock(mu_);
    return busy_.count(tag) != 0;
  }
  void join_all() {
    std::vector<Job> jobs;
    {
      std::lock_guard<std::mutex> lock(mu_);
      jobs.swap(jobs_);
    }
    for (auto& j : jobs) {
      if (j.thread.joinable()) j.thread.join();
    }
  }

 private:
  struct Job {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
  };
  void reap_locked() {
    for (auto it = jobs_.begin(); it != jobs_.end();) {
      if (it->done->load()) {
        if (it->thread.joinable()) it->thread.join();
        it = jobs_.erase(it);
      } else {
        ++it;
      }
    }
  }
  mutable std::mutex mu_;
  std::set<std::string> busy_;
  std::vector<Job> jobs_;
};

// "İnternetten Oyna" poller (main.rs spawn_inet_poller): ListRooms on the internet server every ~2.5 s while
// enabled (that screen open, not in a room); `wake` polls at once. State is published as a value.
class InternetPoller {
 public:
  struct State {
    std::string addr;
    std::vector<RoomSummary> rooms;
    std::optional<float> rtt_ms;
    std::optional<bool> reachable;   // nullopt = not asked yet
    std::string detail;
    std::string code;   // [3.7 X-MASTER] the last Error answer's code ("" = none), e.g. SERVER_LOCKED / SERVER_PASSWORD
    uint64_t polls = 0;
    // [3.5 SURUM-BILDIRIM] the newest release any answer of this run announced (the highest build; kept across address changes)
    std::optional<LatestVersion> latest;
    std::optional<uint32_t> cast_rooms;   // [3.7 P-LANCAST] the newest RoomList's cast_rooms (absent: a server without casts)
  };
  explicit InternetPoller(LobbyClient& client);
  ~InternetPoller();
  void set_address(const std::string& addr);   // normalised "host:port" or "" (none)
  void set_enabled(bool on);
  void wake();
  State state() const;

 private:
  void loop();
  LobbyClient& client_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  State st_;
  std::optional<LatestVersion> latest_;   // [3.5 SURUM-BILDIRIM]
  std::string want_addr_;
  bool enabled_ = false;
  bool wake_ = false;
  bool stop_ = false;
  std::thread thread_;
};

// automation.cpp: one BLT2_AUTO_STATUS line {"t":..,"event":..,"detail":{..}}, appending it, and reading +
// removing the BLT2_AUTO_CMD file (non-empty trimmed lines).
std::string auto_event_line(const AutoEvent& e);
bool append_line(const std::string& path, const std::string& line);
std::vector<std::string> take_command_file(const std::string& path);

// The default PlatformServices for a host that has nothing better (desktop and tests): monotonic clock,
// detect_local_ip(), no folder/fix/clipboard side effects. The real host supplies its own.
std::unique_ptr<PlatformServices> make_basic_platform(Os os);

// [PKG-10, RV-PL1-1] app_tests only: when set, the v3 import of settings_store.cpp (resolve_data_dirs) calls this
// before each of its renames ([R1-CR-3] a copy's "<name>.blt2-import-part" to "<name>.blt2-import", and a temporary file
// into place): a test sets `ec` (that rename is then refused, not done) or throws (the import is cut off there, as by a
// crash: no clean-up runs). nullptr in the app.
using ImportRenameFn = void (*)(const std::string& from, const std::string& to, std::error_code& ec);
extern ImportRenameFn g_import_rename_for_tests;
// [RV2-1] how long a v3 import waits for the import lock that another start holds before it gives up (that start then
// runs with BundleSavesNotCopied: no save path, nothing touched). 10000 in the app; app_tests set 0 to see a held lock
extern int g_import_lock_wait_ms;
// [R2-CR-2] app_tests only: when set, the v3 import asks this before it checks what is at a path of the user folder (a
// copy's destination, the markers); true makes that check fail as by an I/O error (the state cannot be read).
// nullptr in the app.
using ImportStatusFn = bool (*)(const std::string& path);
extern ImportStatusFn g_import_status_fails_for_tests;
// [R2P-4] app_tests only: when set, the storage code of settings_store.cpp asks this each time it turns a path or a file
// name into text; true makes that throw filesystem_error, as MinGW's path::u8string() does for a Windows name that is not
// valid UTF-16. nullptr in the app.
extern ImportStatusFn g_path_text_fails_for_tests;

}  // namespace blt2::app
