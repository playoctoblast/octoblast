// app20/host/common/server_replay_link.h -- [3.7 P-ANLAR] a stored server replay for a headless job (the analysis, the clip, the video):
// the spectator rebuild over a file link, as the app's player runs it. The link reads the file on a thread of its own, so the open waits
// (at most 30 s, `cancel` ends it) until its session is ready, then fills the Party session that rebuilds it. Both jobs' threads call it.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include "session/session_api.h"

namespace blt2::host {

// nullptr + *err (empty after a cancel). `sc` = the app's configuration of the file (file_path, watch, sim_watch, rom_path and, for a view
// that starts at a round point, its chain).
inline std::shared_ptr<session::SpectatorLink> open_server_replay(session::SpectatorConfig sc, const std::atomic<bool>& cancel,
                                                                  session::SessionConfig* cfg, std::string* err) {
  using Clock = std::chrono::steady_clock;
  sc.next_session = false;
  sc.seed = 0;
  sc.watch_round_only = false;
  std::string why;
  std::shared_ptr<session::SpectatorLink> link = session::spectator_link_start(sc, &why);
  if (!link) {
    *err = "the server replay could not be opened: " + why;
    return nullptr;
  }
  const Clock::time_point w0 = Clock::now();
  session::SpectatorStatus st = link->status();
  while (!st.ready && st.link != "failed" && st.link != "rejected" && !cancel.load() &&
         std::chrono::duration<double>(Clock::now() - w0).count() < 30.0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    st = link->status();
  }
  if (cancel.load() || !st.ready) {
    link->stop();
    *err = cancel.load() ? std::string() : "the server replay did not open (" + st.link + (st.error.empty() ? "" : ": " + st.error) + ")";
    return nullptr;
  }
  cfg->kind = session::SessionKind::Party;
  cfg->party_players = std::max(2, st.players);
  cfg->spectator = link;
  cfg->replay_source = nullptr;
  cfg->rejoin_aid = -1;
  cfg->take_seat = false;
  cfg->durum = sc.point_chain != nullptr;   // the core loads the round point, as in the player (without it the view runs from set 0)
  cfg->auto_battle_walk = true;   // the host walk to Recruiting; the rebuild presses the host's A (as the app's player)
  cfg->input_config_path.clear();
  return link;
}

// a view's end that is the recording's own (SessionEventKind::SpectateEnd's text)
inline bool server_replay_done(const std::string& why) { return why == "closed" || why == "result" || why == "room_end"; }

}  // namespace blt2::host
