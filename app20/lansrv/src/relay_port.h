// app20/lansrv/src/relay_port.h -- the seam between the lobby / IO shell and the relay core of the in-process LAN
// server (ruling 69 F4; docs/V3_LANSRV.md "Seams").
//
// server.rs's RelayCmd (OpenRoom, CloseRoom, SetVirtuals, Snapshot) and RelayEvent (RoomEmpty, MemberState, ...) as
// a plain interface: lobby and relay share the one server thread, so the lobby calls the relay directly instead
// of a channel with a 2 s reply wait. Commit 5 implements RelayCore with the port of relay.rs (relay_core.h, F2's host
// statue and V22's virtual stations included). StubRelay stays for the lobby's unit tests: it keeps the lobby's side
// complete (room ids, tickets, closes) and drops every B2W/2 datagram.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "lan_limits.h"
#include "wm_net_crypto.h"

namespace lansrv {

// Relay constants the relay core (commit 5) uses; ctest lansrv_dsseq checks them against stage 2's golden vectors.
constexpr uint64_t K1_DROP_US = 4500000;  // a silent member is dropped after this (K1; F2: the parent's drop)
constexpr size_t HOSTMIG_MIN_LIVE = 2;    // F2: a host statue needs at least this many live children (plan §11)

// V22: one virtual station of a room (vstation::VirtualSpec), sent right after the room's open.
struct VirtualSpec {
  uint8_t slot = 0, owner_slot = 0;
  std::string name;  // MBUserInfo name, game_name-cleaned
  uint8_t color = 0;
};

struct RelayMember {
  wmnet::Ticket ticket;
  uint8_t slot = 0;
  uint8_t role = 1;  // wmnet::role::PARENT (0) / CHILD (1)
};

// Per-room options of an open (F2: the lobby passes the room's host-migration activation in-process, plan
// finding 2; no wire change).
struct RoomOptions {
  bool hostmig = false;
};

struct RelayEvent {
  enum class Kind : uint8_t {
    RoomEmpty,    // every runner of the relay room is gone
    MemberState,  // a slot's relay session state ("connected" | "stalled" | "gone") and RTT
    MemberLeft,   // 3.5 VI-1 (relay.rs RelayEvent::MemberLeft): the slot's session ended with its own BYE; sent just BEFORE the
                  // events that report the same drop (HostStatue, ParentLost, MemberState "gone")
    HostStatue,   // F2 (stage 2): the parent became a host statue; the match goes on
    ParentLost,   // F2 (stage 2): the parent was lost and no statue was made
    DsSlots,      // 3.7 X-GIRIS (relay.rs RelayEvent::DsSlots): `slot` = the bitmap of the lobby slots in the open DataSharing session
                  // (0 = none); sent when it changes (RelayConfig::seat_map)
    SeatMap,      // v3.1 NAME-SEAT (RelayConfig::seat_map): `aids` changed (relay.rs RelayEvent::SeatMap)
    MatchLcap,    // v3.1 B10 (relay.rs RelayEvent::MatchLcap): a finished match's summary (3.5 LANSRV-OZET: made by
                  // the C++ relay core with RelayConfig::match_summary; relay_slow.h)
    SlowMark,     // v3.1 B9 (relay.rs RelayEvent::SlowMark): the slow-mark level of every lobby slot, `marks`; sent when it
                  // changes (3.5 LANSRV-OZET: made with RelayConfig::slow_mark; all zero when the session ends)
    SpectState,   // 3.5 LANSRV-PAR (relay.rs RelayEvent::SpectState): spectator index `slot` of the room is "bound" | "gone"
                  // (a returning station's UDP session; RelayConfig::spectate only)
    SpectRtt,     // 3.6 A-YERINE-GEC (H-120, relay.rs RelayEvent::SpectRtt): spectator index `slot` drives a seat; `rtt_ms`
                  // is its session's round trip, every stats period
  };
  Kind kind = Kind::RoomEmpty;
  uint32_t room = 0;
  uint8_t slot = 0;
  std::string state;
  uint32_t rtt_ms = 0;
  // SeatMap: the DS aid of every lobby slot, aids[slot] (0xFF = none): aid 0 for the parent's slot, the association's
  // aid for a child or a V22 virtual station, kept while it stands as a K1 statue. The game draws bomber aid n in
  // colour n; the aids follow the association order, not the slots.
  std::array<uint8_t, 8> aids{{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
  // SlowMark: the level (0, 1, 2) of every lobby slot, marks[slot]
  std::array<uint8_t, 8> marks{};
  // MatchLcap (proto/lobby.rs MatchLcap without names, lcap::SlotRtt): the summary and the members' round trips
  struct LcapRtt {
    uint8_t slot = 0;
    uint32_t p50_ms = 0, q_ms = 0, hist_s = 0, match_s = 0;
  };
  uint32_t secs = 0, slow_pct = 0, l_used = 0, l_max = 0, wanted_l = 0, rec_l = 0;
  std::string cause;
  std::vector<uint8_t> slots;
  bool late_fill = false;
  std::vector<LcapRtt> rtt;
};

struct Outgoing {
  Ip4 dst_ip = 0;
  uint16_t dst_port = 0;
  std::vector<uint8_t> bytes;
  uint64_t origin_us = 0;
};

// What the lobby needs from the relay (RelayCmd).
class RelayPort {
 public:
  virtual ~RelayPort() = default;
  virtual std::optional<uint32_t> open_room(uint64_t now, const std::string& name,
                                            const std::vector<RelayMember>& members, uint64_t ttl_us, bool dev,
                                            const RoomOptions& opt) = 0;
  virtual void close_room(uint32_t room) = 0;
  virtual void set_virtuals(uint32_t room, const std::vector<VirtualSpec>& v) = 0;
  // v3.1 LCAP (RelayCmd::SetRoomLMax, sent right after the open and its virtuals when below the server's bound): the
  // relay room's own key-delay ceiling. Nothing by default (a relay without per-room ceilings).
  virtual void set_room_l_max(uint32_t room, uint32_t l_max) {
    (void)room;
    (void)l_max;
  }
  // V22: the relay plays virtual stations (vstation). The lobby advertises and takes SetLocalPlayers only
  // when this is true AND the server runs with --party on.
  virtual bool party_supported() const = 0;
  // 3.5 LANSRV-PAR, REJOIN-1 on a LAN room (relay_spect.rs set_spect / add_rejoiner / remove_spectator; RelayCmd
  // SetSpect, AddRejoiner, RemoveSpectator): make the relay room's set store live (the match parent's watch8 and
  // engine), add a returning station's ticket that may drive seat `aid`, forget a ticket. Nothing by default.
  virtual bool set_spect(uint32_t room, const std::array<uint8_t, 8>& watch8, uint8_t engine) {
    (void)room;
    (void)watch8;
    (void)engine;
    return false;
  }
  // 3.7 P-YEREL-LANSRV (relay_spect.rs set_spect_sim; RelayCmd SetSpectSim, REPLAY-SIMID): the match parent's sim8, which
  // the recorded match of the room carries (key "sim8"). Nothing by default (the vector generator's fake relay logs nothing).
  virtual bool set_spect_sim(uint32_t room, const std::array<uint8_t, 8>& sim8) {
    (void)room;
    (void)sim8;
    return false;
  }
  virtual bool add_rejoiner(uint32_t room, uint8_t spect, const wmnet::Ticket& ticket, uint8_t aid) {
    (void)room;
    (void)spect;
    (void)ticket;
    (void)aid;
    return false;
  }
  virtual void remove_spectator(uint32_t room, uint8_t spect) {
    (void)room;
    (void)spect;
  }
  // 3.6 DURUM-LANSRV (relay_spect.rs add_spectator, relay_seed.rs seed_role / seed_answer; RelayCmd AddSpectator, SeedRole,
  // SeedAnswer): the match parent's uploader ticket (a plain spectator ticket), the seed role of a ticket (seed::seed_role),
  // the host's answer for a newcomer. Nothing by default.
  virtual bool add_spectator(uint32_t room, uint8_t spect, const wmnet::Ticket& ticket) {
    (void)room;
    (void)spect;
    (void)ticket;
    return false;
  }
  virtual bool seed_role(uint32_t room, uint8_t spect, uint8_t role) {
    (void)room;
    (void)spect;
    (void)role;
    return false;
  }
  virtual bool seed_answer(uint32_t room, uint8_t spect, bool accept) {
    (void)room;
    (void)spect;
    (void)accept;
    return false;
  }
};

// What the IO shell needs from the relay (Relay::on_datagram / poll / flush / take_out, the snapshot).
class RelayCore : public RelayPort {
 public:
  virtual void on_datagram(uint64_t now, Ip4 src_ip, uint16_t src_port, const uint8_t* data, size_t n) = 0;
  virtual void poll(uint64_t now) = 0;
  virtual void flush(uint64_t now) = 0;
  virtual uint64_t next_wakeup(uint64_t now) const = 0;
  virtual std::vector<Outgoing> take_out() = 0;
  virtual std::vector<RelayEvent> take_events() = 0;
  virtual size_t sessions() const = 0;
  virtual size_t rooms() const = 0;
  // Background bookkeeping once per IO-shell step (commit 5's relay: automatic-L jobs to the low-priority worker
  // every 1 s and its results back, as server.rs's relay loop does). Nothing by default.
  virtual void background(uint64_t now) { (void)now; }
  // The IO layer reports how long after its receive each datagram with an origin went out (added latency) and how
  // long a received datagram took to process (relay.rs record_latency / record_processing). Nothing by default.
  virtual void record_latency(uint64_t us) { (void)us; }
  virtual void record_processing(uint64_t us) { (void)us; }
};

// Commit 4's relay core: rooms and tickets only (see the file header).
class StubRelay final : public RelayCore {
 public:
  std::optional<uint32_t> open_room(uint64_t now, const std::string& name, const std::vector<RelayMember>& members,
                                    uint64_t ttl_us, bool dev, const RoomOptions& opt) override;
  void close_room(uint32_t room) override;
  void set_virtuals(uint32_t room, const std::vector<VirtualSpec>& v) override;
  void set_room_l_max(uint32_t room, uint32_t l_max) override;
  // 3.5 LANSRV-PAR: logged like the Rust vector generator's fake relay ("spect", "rejoin", "unspect")
  bool set_spect(uint32_t room, const std::array<uint8_t, 8>& watch8, uint8_t engine) override;
  bool add_rejoiner(uint32_t room, uint8_t spect, const wmnet::Ticket& ticket, uint8_t aid) override;
  void remove_spectator(uint32_t room, uint8_t spect) override;
  // 3.6 DURUM-LANSRV: logged like the Rust vector generator's fake relay ("addspect", "seedrole", "seedanswer")
  bool add_spectator(uint32_t room, uint8_t spect, const wmnet::Ticket& ticket) override;
  bool seed_role(uint32_t room, uint8_t spect, uint8_t role) override;
  bool seed_answer(uint32_t room, uint8_t spect, bool accept) override;
  bool party_supported() const override { return party_; }
  void on_datagram(uint64_t, Ip4, uint16_t, const uint8_t*, size_t) override { ++dropped_; }
  void poll(uint64_t) override {}
  void flush(uint64_t) override {}
  uint64_t next_wakeup(uint64_t now) const override { return now + 50000; }
  std::vector<Outgoing> take_out() override { return {}; }
  std::vector<RelayEvent> take_events() override;
  size_t sessions() const override { return 0; }
  size_t rooms() const override { return open_.size(); }

  // tests: pretend the relay plays virtual stations; queue an event for the lobby
  void set_party_supported(bool on) { party_ = on; }
  void push_event(const RelayEvent& e) { events_.push_back(e); }
  uint64_t dropped() const { return dropped_; }
  struct Opened {
    uint32_t id;
    std::string name;
    std::vector<RelayMember> members;
    RoomOptions opt;
    std::vector<VirtualSpec> virtuals;
  };
  const std::vector<Opened>& open_rooms() const { return open_; }
  std::vector<std::string> log;  // "open <name> <slot:role,...>", "close <id>", "virtuals <id> ..."

 private:
  uint32_t next_id_ = 1;
  std::vector<Opened> open_;
  std::vector<RelayEvent> events_;
  bool party_ = false;
  uint64_t dropped_ = 0;
};

}  // namespace lansrv
