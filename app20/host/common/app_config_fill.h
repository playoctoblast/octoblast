// app20/host/common/app_config_fill.h -- [3.6 UC-ANA-PROGRAM] the AppConfig fields every main program fills the same way.
//
// One place for what the three main programs (host/desktop/main_desktop.cpp for Mac, Windows, Android and iOS;
// host/switch/main_switch.cpp; ps4/src/main_ps4.cpp) used to write three times: the room identity the app shows and checks
// (short / long identity, the room engine, the replays' static identity, the watch identity), the identity probe the app
// runs at start, and the session capabilities (replay playback, the simulation identity of recordings, the spectator link,
// the round-start state transfer's link).
// A new host-filled AppConfig field or callback that is the same on every platform goes into fill_common() below, so every
// platform gets it at once. Platform policy (which OS, which folders, voice, keyboard, hosting knobs, the speed test) stays
// in each main program.
//
// Header only (no build file changes on any platform: every main program already has app20/ on its include path). Pure
// std + app/ + session/ declarations: no SDL, no OS call. probe_once() and identity_probe_fn() call session::probe_identity,
// which only the real session links (the desktop stub build never calls them, so they are never emitted there).
#pragma once

#include <cstdio>
#include <functional>
#include <memory>
#include <string>

#include "app/app_api.h"
#include "session/session_api.h"
// [3.7 P-YEREL-PARTI] the Party match's server recording: only in builds that link the in-app LAN server code (app20/lansrv) and
// define BLT2_PARTY_REC=1 (the desktop app, Android, the Switch, the PS4; not iOS, not the stub)
#if defined(BLT2_PARTY_REC) && BLT2_PARTY_REC
#include "lansrv/src/party_rec.h"
#include "lansrv/src/cast_link.h"   // [3.7 P-LANCAST]
#include "sha1.h"                   // [3.7 P-LANCAST] the game file's SHA-1 for the cast's HELLOs (wp2/net_src, read-only)
#include <fstream>
#include <iterator>
#include <mutex>
#include <vector>
#include "session/ds_trace.h"
#include "session/durum.h"          // [3.7 Y-NOKTA] the Party recording's round points (durum_rt::latest)
#include "session/spect_session.h"
#include <cstring>
#include <utility>
#endif

namespace blt2::host::common {

#if defined(BLT2_PARTY_REC) && BLT2_PARTY_REC
// [3.7 Y-NOKTA] (YUKLENEN-TEKRAR-NOKTA, H-410) the round points of a recorded Party match (`<id>.b5p` beside its `.b5r`, the file a
// LAN room's server writes): the host's state capture (session/durum.h; on in a Party session the app records) builds every round
// start and, asked here, its replay point; once per set the game takes, a new container goes to the recorder (party_rec.h
// session_point), which keeps what a LAN room's relay keeps. The emulation thread's; reset at each recorded session's start.
struct PartyPointPoll {
  uint64_t serial = 0;
  std::pair<uint32_t, uint32_t> r{0, 0}, p{0, 0};
  bool have_r = false, have_p = false;
  void reset() { *this = PartyPointPoll(); }
  void poll() {
    session::durum_rt::set_points_wanted(true);   // durum's begin (after the tap's begin) turns it off: asked every set
    const uint64_t s = session::durum_rt::latest_serial();
    if (s == serial) return;
    serial = s;
    session::durum_rt::Latest l;
    if (!session::durum_rt::latest(&l)) return;
    const std::pair<uint32_t, uint32_t> rk{l.base_epoch, l.base_n};
    if (!l.base.empty() && (!have_r || rk != r)) {
      r = rk;
      have_r = true;
      lansrv::party_rec::session_point(false, rk.first, rk.second, l.base);
    }
    const std::pair<uint32_t, uint32_t> pk{l.point_epoch, l.point_n};
    if (!l.point.empty() && have_r && pk == r && (!have_p || pk != p)) {
      p = pk;
      have_p = true;
      lansrv::party_rec::session_point(true, pk.first, pk.second, l.point);
    }
  }
};
inline PartyPointPoll& party_point_poll() {
  static PartyPointPoll s;
  return s;
}
#endif

// The result of one session::probe_identity call (a failed one keeps the error).
struct IdentityResult {
  bool ok = false;
  session::IdentityProbe probe;
  std::string error;
};

// One identity probe (session::probe_identity). Real session builds only.
inline IdentityResult probe_once() {
  IdentityResult r;
  r.ok = session::probe_identity(&r.probe, &r.error);
  return r;
}

// The app's short / long identity and room-engine flag of a probe: short = the first 8 hex, long = "<id> (static <8 hex>,
// JIT|interpreter)". Any pointer may be null.
inline void identity_texts(const session::IdentityProbe& p, std::string* short_id, std::string* long_id, bool* room_jit) {
  if (short_id) *short_id = app::short_identity(p.id);
  if (long_id) *long_id = p.id + " (static " + p.static_id.substr(0, 8) + ", " + (p.room_jit ? "JIT" : "interpreter") + ")";
  if (room_jit) *room_jit = p.room_jit;
}

// cfg.identity_probe: the callback the app runs once at start ([E-FREEBIOS] FreeBIOS + the generated firmware, one class).
// A failed probe is written to stderr as "<log_prefix> identity probe failed: <why>". Real session builds only.
inline std::function<bool(std::string*, std::string*, bool*)> identity_probe_fn(std::string log_prefix) {
  return [log_prefix](std::string* short_id, std::string* long_id, bool* room_jit) {
    session::IdentityProbe p;
    std::string e;
    if (!session::probe_identity(&p, &e)) {
      std::fprintf(stderr, "%s identity probe failed: %s\n", log_prefix.c_str(), e.c_str());
      return false;
    }
    identity_texts(p, short_id, long_id, room_jit);
    return true;
  };
}

// What differs between the platforms in the common fill (everything else is the same on every platform).
struct CommonFill {
  // The identity of this build (probe_once(), or a probe the platform already ran at boot, as the Switch does).
  IdentityResult identity;
  // A failed probe: long_identity = "identity unavailable" and, when true, ": <error>" (the desktop has always named the
  // error on Gelişmiş; the consoles have not: kept as it was, no text changes).
  bool name_probe_error = false;
  // The spectator link (İzle / Yerine geç). Empty = this platform cannot watch (the PS4 until its spectator gate passes);
  // spectator_link_direct() = the shared session path; the Switch passes its guarded link (spect_switch.h).
  std::function<std::shared_ptr<session::SpectatorLink>(const session::SpectatorConfig&, std::string*)> spectator_link;
};

// session::spectator_link_start as the AppConfig callback (the desktop's, Android's and iOS's link).
inline std::function<std::shared_ptr<session::SpectatorLink>(const session::SpectatorConfig&, std::string*)> spectator_link_direct() {
  return [](const session::SpectatorConfig& c, std::string* e) { return session::spectator_link_start(c, e); };
}

// Fills, the same way on every platform: short_identity, long_identity, jit_available, static_identity, watch_identity
// (from f.identity; on a failed probe "?" / "identity unavailable" and nothing else), replay_playback
// (session::replay_playback_supported), sim_identity (session::sim_identity_for), spectator_link (f.spectator_link) and the
// state transfer's durum_link / durum_join.
// The platform sets identity_probe itself (identity_probe_fn above; the desktop stub build has none).
inline void fill_common(app::AppConfig& cfg, const CommonFill& f) {
  if (f.identity.ok) {
    identity_texts(f.identity.probe, &cfg.short_identity, &cfg.long_identity, &cfg.jit_available);
    cfg.static_identity = f.identity.probe.static_id;   // [v22-replay] the replays' compatibility check
    // [SEY-8] the watch identity: spectators of this build are admitted by it, and a room this device hosts sends it with
    // its engine, so its relay makes return keys ([LANSRV-PAR] RV-2, [3.5 REJOIN-SW])
    cfg.watch_identity = f.identity.probe.watch;
  } else {
    cfg.short_identity = "?";
    cfg.long_identity = f.name_probe_error ? "identity unavailable: " + f.identity.error : std::string("identity unavailable");
  }
  cfg.replay_playback = session::replay_playback_supported();   // [v22-replay] playback needs layer C's hook
  cfg.sim_identity = session::sim_identity_for;                 // [REPLAY-SIMID] what recordings are keyed by
  if (f.identity.ok) {   // [3.7 P-ANALIZ] 3.6's room and server recordings play here (app/replay/sim_older.h)
    cfg.sim_older = [id = f.identity.probe.id, text = f.identity.probe.text](const std::string& class_id) {
      replay::SimOlder mine;
      if (class_id != id || !session::sim_identity_for(class_id, &mine.sim_static, &mine.sim_class, &mine.sim_watch)) return std::vector<replay::SimOlder>{};
      return replay::sim_older(text, app::kRomSha1, mine);
    };
  }
  cfg.spectator_link = f.spectator_link;                        // [SEY-8] empty = this platform cannot watch
  // [3.6 DURUM-UYGULAMA, DURUM-CIHAZ H-332] the state transfer's seed sessions on every real build (the desktop stub never
  // calls fill_common: none there). On by default (ruling 288; BLT2_DURUM=0 in the environment is the code's kill switch).
  // The link alone makes this station the room host's uploader (SeedHost, the captures) and lets its device room carry the
  // seed with the return; it does NOT depend on the spectator link, so a platform that cannot watch (the PS4) still sends
  // its state. Taking a state as a newcomer (Oyuna dön, Katıl, Şimdi izle) goes through the watch machinery, so durum_join
  // follows the spectator link: those entry points stay gated on it (app_state.cpp spect_available()).
  cfg.durum_link = [](const session::SpectatorConfig& c, std::string* e) { return session::seed_link_start(c, e); };
  cfg.durum_join = static_cast<bool>(f.spectator_link);
#if defined(BLT2_PARTY_REC) && BLT2_PARTY_REC
  // [3.7 P-YEREL-PARTI] (docs/v37/P-YEREL-PARTI.md) a Party match the app armed is recorded the way a LAN room's server records
  // its match (<data>/party_replays), for "Sunucuya gönder": the session's api tap (ds_trace.h PartyTap) feeds lansrv's recorder.
  // A spectator's rebuild (a Party session wrapped by the rebuild's peer) is never recorded.
  static const session::ds_trace::PartyTap party_tap{
      +[]() {
        party_point_poll().reset();   // [3.7 Y-NOKTA]
        return !session::spect_rt::active() && lansrv::party_rec::session_begin();
      },
      +[](const wmnet::ApiCall& c) {
        lansrv::party_rec::session_call(c);
        // [3.7 Y-NOKTA] the round points: a new container of the state capture, at most once per set the game takes
        if (c.name && std::strcmp(c.name, "ds_take_set") == 0) party_point_poll().poll();
      },
      &lansrv::party_rec::session_end};
  session::ds_trace::set_party_tap(&party_tap);
  cfg.party_rec_arm = [](const app::AppConfig::PartyRecArm& a, std::string* err) {
    return lansrv::party_rec::arm(a.dir, a.watch8, a.sim8, a.engine, err);
  };
  // [3.7 P-LANCAST] (docs/v37/P-LANCAST.md) the LAN room owner's internet cast: the forwarder of one LAN match (lansrv/src/cast_link.h).
  // The game file's SHA-1 (both HELLOs carry it) is read once per path.
  cfg.cast_link = [](const app::cast::LinkConfig& c0, std::string* err) -> std::shared_ptr<app::cast::Link> {
    static std::mutex mu;
    static std::string sha_path;
    static std::array<uint8_t, 20> sha{};
    app::cast::LinkConfig c = c0;
    {
      std::lock_guard<std::mutex> lk(mu);
      if (sha_path.empty() || sha_path != c.rom_path) {
        std::ifstream f(c.rom_path, std::ios::binary);
        if (!f) {
          if (err) *err = "cannot read the game file for its SHA-1";
          return nullptr;
        }
        const std::vector<char> rom((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        sha = gba::sha1(rom.data(), rom.size()).bytes;
        sha_path = c.rom_path;
      }
      c.rom_sha1 = sha;
    }
    return lansrv::cast::start_link(c, err);
  };
#endif
}

}  // namespace blt2::host::common
