// app20/lansrv/src/party_rec.h -- 3.7 P-YEREL-PARTI: the server recording of a same-device Party match (docs/v37/P-YEREL-PARTI.md).
//
// A LAN room's server child records its matches as B5 files (<data>/lan_replays, relay_b5.cpp + replay_rec.cpp) that the host can
// send to the internet server ("Sunucuya gönder"). A Party match (Y1: one device, the other players are virtual stations of
// session/party.cpp) has no server, so this file builds the same recording from what the station's own wmnet client sees: the game's
// calls into the client and what the client hands back (wm_net.h ApiCall, the observer tap every Client method reports to). The
// Party peer plays the relay's role (it composes the sets, answers the associations), so the calls carry exactly what the relay's
// spectator store is fed in a LAN room:
//
//   relay (relay_core.cpp / relay_ds.cpp)          here (the host's client calls)
//   PARENT_STATE STARTED  -> spect_parent_started  parent_state(STARTED)
//   ASSOC_RESP OK         -> spect_assoc           poll_event(AssocReq) + assoc_respond(OK)
//   the parent's WM_ROUND -> spect_round           send_round (the port-14 setup block)
//   DS_OPEN (parent)      -> spect_ds_open         ds_open + poll_event(DsOpen: the Party's L)
//   a composed set        -> push_ring/spect_drain ds_take_set (the set the game takes, n 0, 1, ...)
//   a late member         -> spect_join            the first set that carries a member not associated at the open
//   DISASSOC of a member  -> spect_aid_left        disassoc (the host's) / poll_event(Disassoc) (a virtual child's)
//   DS_CLOSE / RESET      -> spect_ds_close        ds_close / parent_state(RESET, ENDED, a new STARTED)
//   the room closing      -> b5_room_closing       the session's end (end())
//
// The store, its batching (SPLR v1) and the capture are the relay's own code (relay_spect.h SessStore / SpectRoom, replay_rec.h
// sanitising, Writer and Store), so the file is the format a LAN room's recording has and the rebuild plays (spect_session.cpp: a
// Party session as the host seat, the virtual children under the recorded association tables). Only the parent's MAC is the
// host's own and every MAC becomes a stable virtual one (B5-FMT2) before anything leaves the store; friend tokens are zeroed.
//
// Observation only: nothing here changes a call, its arguments or its result, and nothing here feeds anything back to the
// emulation; a recorder that fails (a set the codec cannot carry, the memory bound) stops recording, never the match. One
// Recorder per session, used from the thread the client calls come from (the emulation thread); the capture is handed to the
// Writer's own thread at the session's end (Writer::offer never blocks).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "relay_spect.h"
#include "replay_points.h"
#include "replay_rec.h"
#include "wm_net.h"

namespace lansrv::party_rec {

// what the recording is keyed by: the build's watch identity (first 8 bytes), its simulation identity (REPLAY-SIMID) and the
// engine byte of SEY_PROTOCOL §4.2 (0 jit-a64, 1 interp, 2 jit-x64)
struct Identity {
  std::array<uint8_t, 8> watch8{};
  std::optional<std::array<uint8_t, 8>> sim8;
  uint8_t host_engine = 0;
};

struct Stats {
  uint64_t calls = 0, sets = 0, sessions = 0, captures = 0, incomplete = 0, dropped = 0, over_bound = 0;
  uint64_t points_sent = 0, points_dropped = 0;   // 3.7 Y-NOKTA: round points handed to the writer, not kept
};

// the store's bound for one session (memory): past it the session is not recorded (a Party match is far below it: a 2-player
// 78-second match was 3.4 KB on disk, docs/v37/P-YEREL-PARTI.md 1.3; the relay's per-room bound)
constexpr size_t SESSION_BYTES_MAX = spect::STORE_ROOM_MAX;
constexpr uint8_t PARTY_L_DEFAULT = 2;   // session/party.cpp kDsLag, until the client's DsOpen answer says the Party's L

class Recorder {
 public:
  using Offer = std::function<bool(b5::Capture&&)>;
  Recorder(const Identity& id, Offer offer, std::function<size_t()> queued_bytes = {});
  // one client call (the api tap); now_us = a monotonic clock in µs (the batches' times)
  void on_call(const wmnet::ApiCall& c, uint64_t now_us);
  // the session ends: a DataSharing session still open is handed over as the relay does when its room closes (END_ROOM_CLOSED)
  void end();
  // 3.7 Y-NOKTA (YUKLENEN-TEKRAR-NOKTA, H-410): the round points beside the recording (`<id>.b5p`, the LAN room's file): the
  // host's state capture (session/durum.h latest) gives every round start (replay = false: the full container R) and its replay
  // point (replay = true: the same round start as a delta against the previous one); the relay's policy (rpnt::Track) picks
  // what goes to the writer (`offer`, the writer's point queue, stream key `room`), and the session's capture finishes it.
  // Without set_points nothing is kept (the recording as before).
  void set_points(std::function<bool(b5::PointMsg&&)> offer, uint32_t room);
  void on_point(bool replay, uint32_t ds_epoch, uint32_t n, const rpnt::Bytes& data);
  const Stats& stats() const { return stats_; }
  bool open() const { return st_.has_value(); }

 private:
  void parent_state(const wmnet::ParentState& p);
  void assoc_req(const wmnet::AssocReq& a);
  void assoc_respond(const wmnet::AssocResp& a);
  void round(const wmnet::WmRound& r);
  void ds_open_call(const wmnet::DsOpen& d, uint64_t now);
  void ds_open_answer(const wmnet::DsOpen& d);
  void take_set(const wmnet::DsSet& s, uint64_t now);
  void left(uint8_t aid, uint8_t origin);
  void ds_close(uint8_t reason);
  void event(uint8_t kind, uint8_t aid, uint8_t reason, uint32_t arg);
  void cut();
  void push(spect::Item it);
  void bound();
  bool capture(uint8_t end);
  std::optional<uint32_t> points_close(std::optional<uint32_t> ds_epoch);   // 3.7 Y-NOKTA
  rpnt::Track::Emit points_emit();

  Identity id_;
  Offer offer_;
  std::function<size_t()> queued_;
  Stats stats_;
  spect::SpectCounters ctr_;
  spect::SpectRoom room_;                 // the BSS tables (parent MAC, the children's MACs and SSIDs) and a setup before the open
  std::optional<spect::SessStore> st_;    // the open DataSharing session
  uint32_t bss_ = 0;
  bool started_ = false;
  std::map<uint16_t, wmnet::AssocReq> reqs_;   // association requests waiting for the host's answer (by req_id)
  uint8_t members_ = 0;                   // the open session's members (associated at the open, or joined since)
  std::vector<b5::Mac> macs_;             // B5-FMT2: the session's real MACs in first-seen order (memory only)
  // 3.7 Y-NOKTA: the round points of the open DataSharing session (relay_b5.cpp's per-room track)
  std::function<bool(b5::PointMsg&&)> offer_point_;
  uint32_t points_room_ = 0;
  std::optional<rpnt::Track> track_;
};

// ---- the process-wide part (the host's glue: host/common/app_config_fill.h, session/ds_trace.h) ----
// The app arms the recorder for the next Party session it starts (Tekrarlar' "Maçları kaydet" on): the folder
// (<data>/party_replays), the build's watch8 / sim8 (16 hex each; sim8 may be empty) and engine name ("jit-a64" | "interp" |
// "jit-x64"). An empty folder or watch8 disarms. The folder's store opens once (its sweep runs then: 100 files, 512 MiB on a
// desktop, 256 MiB on a phone or console, 90 days) and its writer thread stays for the process. False + *err: not armed.
// 3.7 Y-CILA: only the folder is created on the caller's thread; the stored files are read (and swept) on the writer's thread
// (PP-2). Another folder while a session still records is refused (REV-3: the recorder holds the writer).
bool arm(const std::string& dir, const std::string& watch8_hex, const std::string& sim8_hex, const std::string& engine,
         std::string* err);
// The session's hooks (ds_trace's PartyTap): begin = a Party session starts (true: record it; consumes the arm), call = every client
// call while recording, end = the session ends. The emulation thread's; never blocks on the file.
bool session_begin();
void session_call(const wmnet::ApiCall& c);
void session_end();
// 3.7 Y-NOKTA: a round point of the recording session (the glue polls session/durum.h latest on the emulation thread; see
// Recorder::on_point); nothing while no session records
void session_point(bool replay, uint32_t ds_epoch, uint32_t n, const std::vector<uint8_t>& data);
// the folder's limits on this platform
uint64_t store_max_mb();
size_t store_max_files();

}  // namespace lansrv::party_rec
