// app20/session/durum_link.h -- [3.6 DURUM-UYGULAMA] the seed agent: the app's side of the round-start state transfer on
// the relay (O-033; docs/v36/DURUM-UYGULAMA.md, design docs/v36/E-DURUM-TASARIM.md §6 row 4, protocol docs/v36/DURUM-ROLE.md).
// Session-internal; the app reaches it only through session_api.h (seed_link_start, SpectatorLink::seed_status).
//
// One spectator-lane session (session/spect_link.h, SpectatorConfig::seed) and a thread that moves containers:
//   * the UPLOADER (seed 1; lobby SeedHost, the match parent's registration): every container this station's core builds
//     (durum_rt::latest: R at a round start, J at the Results entry) goes up as SPEC_SEED OPEN / DATA / END, one at a time,
//     each waiting for the relay's STATUS; a newer round start makes what is still waiting stale (dropped);
//   * the NEWCOMER (seed 2; lobby SpectateRoom "take" + seed, or RejoinRoom + seed): it waits for GRANTED / REFUSED, takes
//     the round's base (R, full) and the J (its delta), checks size and sha256 (as durum_bridge.rs received()), hands both
//     to this station's core (durum_rt::offer: the base, then the J), asks for the set stream from J on (SPEC_REQ
//     FROM_START, resume = J's key) and sends READY once the core LOADED that J. MISSED: what it holds is forgotten and it
//     waits for the next round's pair; REFUSED / FAILED / MATCH_END / HOST_GONE end it (the app falls back to today's path).
// The sets the relay streams to a newcomer are counted and dropped here (the gates' newcomer). [DURUM-YOLLAR] A rebuild's
// newcomer (SpectatorConfig::seed_rebuild: the real "Oyuna dön" / "Yerine geç") leaves them to its rebuild, which also
// loads the J (durum_rt::rebuild_load) and says when READY may go (durum_rt::allow_ready: its seat is live or given).
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "session/session_api.h"
#include "session/spect_link.h"

namespace blt2::session::seedlink {

class Agent final : public SpectatorLink {
 public:
  explicit Agent(const SpectatorConfig& c);
  ~Agent() override;
  bool start(std::string* err);
  SpectatorStatus status() const override { return link_->status(); }
  void stop() override;
  SeedStatus seed_status() const override;
  void seed_give_up() override { give_up_ = true; }   // [3.7 N-CILA]
  // [DURUM-YOLLAR] the spectator lane under the agent: a rebuild's newcomer (SpectatorConfig::seed_rebuild) is the rebuild's
  // link too (spect_session.cpp prepare), which reads its sets, events and tables there
  spect::Link* lane() const { return link_.get(); }
  bool welcomed_seed() const { return link_->seed_welcomed(); }

  static constexpr uint64_t kStatusWaitUs = 90000000;   // an upload whose STATUS never comes is given up
  static constexpr uint32_t kRecordData = uint32_t(spect::seed::kDataMax);

 private:
  struct Box {   // one container to upload
    std::vector<uint8_t> bytes;
    uint8_t kind = 0, point = 0;
    uint32_t e = 0, n = 0, base_e = 0, base_n = 0;
  };
  struct Held {  // one container a newcomer received and checked
    bool have = false;
    spect::SeedRec open;
    std::vector<uint8_t> bytes;
  };
  void run();
  void up_step(uint64_t now);
  void nc_step(uint64_t now);
  void set_phase(const char* p);

  SpectatorConfig cfg_;
  std::shared_ptr<spect::Link> link_;
  std::thread th_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> give_up_{false};   // [3.7 N-CILA] seed_give_up
  mutable std::mutex mu_;
  SeedStatus st_;
  std::array<uint8_t, 8> watch8_{};
  // uploader (agent thread)
  uint64_t serial_ = 0, rebinds_ = 0;
  uint64_t base_fnv_ = 0, delta_fnv_ = 0, point_fnv_ = 0;   // [G-SUNUCU-NOKTA] point: the replay point
  std::deque<Box> queue_;
  bool cur_on_ = false;
  Box cur_;
  uint32_t xfer_ = 0;
  uint64_t cur_t_ = 0, cur_records_ = 0;
  // newcomer (agent thread)
  Held r_, j_;
  bool offered_ = false, ready_sent_ = false;
  uint32_t off_e_ = 0, off_n_ = 0;
  uint64_t loads_at_offer_ = 0;
  uint64_t sets_seen_ = 0;
  // test hook (tools/durum_role_gate.py --app-slow): BLT2_DURUM_TEST_NC_DELAY_S holds the FIRST newcomer of the process that
  // long before it hands the pair to its core (a newcomer slower than the relay's 1-minute cap: MISSED, then the next round)
  uint64_t slow_us_ = 0, slow_until_ = 0;
};

}  // namespace blt2::session::seedlink
