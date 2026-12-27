// app20/lansrv/src/vstation.h -- V22 online party, relay side: the virtual stations of a room (ruling 69 F4, owner
// answer 4: Switch-hosted LAN rooms take online-party guests; docs/V3_LANSRV.md commit 5).
//
// Port of net/blt2-net/src/vstation.rs (the sans-IO part; the relay glue is in relay_party.cpp), decision for
// decision. Players 2..8 of one device join as virtual stations driven by its pads: the relay plays each one as
// Y1's in-process peer did (app20/session/party.cpp VChild), and the owner's runner only sends its keys
// (PARTY_INPUT, PROTOCOL.md §7 item 12):
//   * VStation: one frame = 16.715 ms of relay time; the MB lobby on port 1 (zeros until "send your request",
//     request pieces 7/1..4,0 with MBUserInfo{color, playerNo 1, name}, type 8 after DL_FILEINFO, 10 after the
//     first DATA block, 11 once after BOOTREQ, then it leaves), the match (tgid + 1; port-14 "begin" answered once
//     with 00 00 03 00 01 00 00 00), MAC 02:B1:2F:5A:00:<slot>;
//   * PartyRoom: the room's virtual stations and what Y1's PartyPeer kept about the host (BSS, entry, lobby or
//     match, the association pace: 20 frames after the entry opens, 10 after a match STARTED, one per frame,
//     retries after 60). A virtual station associates only after its owner has associated in that bss_epoch and
//     leaves with its owner.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "relay_port.h"
#include "wm_net_codec.h"

namespace lansrv {

// Y1 pacing, in frames (party.cpp kLobbyDelay, kMatchDelay, kRetryFrames)
constexpr uint64_t LOBBY_DELAY_FRAMES = 20;
constexpr uint64_t MATCH_DELAY_FRAMES = 10;
constexpr uint64_t RETRY_FRAMES = 60;

// The in-game name of a virtual station: printable ASCII, at most 10 characters, trailing spaces trimmed;
// nothing left -> "P<slot+1>" (vstation::game_name).
std::string vstation_game_name(const std::string& name, uint8_t slot);
std::array<uint8_t, 6> vstation_mac(uint8_t slot);

struct VCounters {
  uint64_t assocs = 0, replies = 0;
  std::array<uint64_t, 16> mb_msgs{};
  uint64_t p14_begin = 0, p14_setup = 0, p14_end = 0, acks = 0, kicked = 0, left = 0, refused = 0;
};

class VStation {
 public:
  enum class St : uint8_t { Idle, Requested, Assoc, Statue };
  enum class Mb : uint8_t { Fresh, Request, Accept, Done, Boot };

  explicit VStation(VirtualSpec spec);
  uint8_t slot() const { return spec.slot; }
  const std::array<uint8_t, 30>& request_data() const { return req_; }

  VirtualSpec spec;
  std::array<uint8_t, 6> mac{};
  St st = St::Idle;
  uint16_t req_id = 0;
  uint32_t bss = 0, ae = 0;
  uint8_t aid = 0;
  bool is_match = false;
  bool mb_done = false;
  Mb mb = Mb::Fresh;
  size_t piece = 1;
  std::array<uint8_t, 8> last{};
  bool leave_after_reply = false;
  bool ack_pending = false;
  uint16_t p14_seq = 1;
  std::array<uint16_t, 16> rx_seq{};
  uint64_t retry_frame = 0;
  uint32_t booted_bss = 0;
  VCounters c;

  wmnet::Disassoc leave();
  std::optional<wmnet::Disassoc> handle_frame(const std::vector<uint8_t>& f, uint64_t frame);
  std::optional<wmnet::Disassoc> on_packet(uint8_t port, const uint8_t* p, size_t n, uint64_t frame);
  std::array<uint8_t, 8> mb_message();
  std::vector<uint8_t> reply_frame();

 private:
  std::array<uint8_t, 30> req_{};
};

struct RoundOut {
  std::optional<std::vector<wmnet::Packet>> reply;  // nullopt: it does not answer this round
  std::optional<wmnet::Disassoc> leave;
};

struct PartySnap {
  uint8_t slot = 0, owner_slot = 0;
  std::string state;
  std::optional<uint8_t> aid;
  bool mb_done = false;
  VCounters c;
};

class PartyRoom {
 public:
  explicit PartyRoom(const std::vector<VirtualSpec>& specs);  // ascending slot, duplicates dropped

  std::vector<VStation> stations;
  uint32_t bss = 0;
  bool bss_started = false;
  bool entry = false;
  bool mp_started = false;

  bool is_virtual(uint8_t slot) const;
  const VStation* station(uint8_t slot) const;
  std::vector<uint8_t> virtuals_of(uint8_t owner) const;
  std::optional<std::pair<uint8_t, uint8_t>> key_of(uint8_t slot) const;  // (owner slot, key index)
  bool session_is_lobby() const;
  void on_parent_state(uint64_t now, const wmnet::ParentState& ps);
  void on_beacon(const wmnet::Beacon& b);
  bool on_assoc_resp(uint64_t now, const wmnet::AssocResp& r);
  void on_parent_disassoc(uint64_t now, uint8_t slot, const wmnet::Disassoc& d);
  RoundOut on_round(uint64_t now, uint8_t slot, const wmnet::WmRound& r);
  template <class F>
  std::optional<wmnet::AssocReq> poll(uint64_t now, F owner_ok);
  std::vector<wmnet::Disassoc> owner_left(uint8_t owner);
  void set_statue(uint8_t slot);
  void reset_station(uint8_t slot);
  static const char* st_name(VStation::St s);

 private:
  void tick(uint64_t now);
  VStation* station_mut(uint8_t slot);
  uint64_t started_frame_ = 0;
  uint16_t child_max_ = 0;
  bool lobby_ = false, lobby_known_ = false;
  uint64_t assoc_due_ = 0;
  uint16_t req_id_ = 0;
  uint64_t frame_ = 0;
  std::optional<uint64_t> last_frame_;
};

// ---- template body (PartyRoom::poll, party.cpp on_frame): at most one association request per frame, from a
// station whose owner is ready (owner_ok(owner_slot)).
template <class F>
std::optional<wmnet::AssocReq> PartyRoom::poll(uint64_t now, F owner_ok) {
  tick(now);
  if (last_frame_ && *last_frame_ == frame_) return std::nullopt;
  last_frame_ = frame_;
  if (!bss_started || !entry || frame_ < assoc_due_) return std::nullopt;
  const bool lobby = session_is_lobby();
  const uint64_t frame = frame_, started = started_frame_;
  const uint32_t b = bss;
  for (auto& c : stations) {
    if (c.st != VStation::St::Idle || frame < c.retry_frame) continue;
    if (!owner_ok(c.spec.owner_slot)) continue;
    if (lobby && c.mb_done && c.booted_bss == b) continue;  // booted: wait for the match parent
    if (lobby && c.mb_done) c.mb_done = false;               // a fresh room: MB again
    if (!lobby && !c.mb_done) continue;                      // cannot join a match it did not boot into
    // the host accepts the re-association only in comm state 6; a refused child retries after RETRY_FRAMES
    if (!lobby && frame < started + MATCH_DELAY_FRAMES) continue;
    c.is_match = !lobby;
    c.st = VStation::St::Requested;
    req_id_ = static_cast<uint16_t>(req_id_ + 1);
    c.req_id = req_id_;
    wmnet::AssocReq a;
    a.bss_epoch = b;
    a.assoc_epoch = 0;
    a.req_id = c.req_id;
    a.child_slot = c.spec.slot;
    a.mac = c.mac;
    a.ssid = {};
    // the association's token bytes: as the code sets them (the host keeps its own entry)
    if (c.is_match) a.ssid[12] = 2;
    assoc_due_ = frame + 1;  // one association per frame
    return a;
  }
  return std::nullopt;
}

}  // namespace lansrv
