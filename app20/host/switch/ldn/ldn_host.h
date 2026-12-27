// app20/host/switch/ldn/ldn_host.h -- [v3.1 LDN-5] item (5): the relay child's LDN mode (lan_host_switch.h LdnHooks).
//
// open(): Link::host_open with an advert of no rooms (the app sends CreateRoom right after the server answers), before
// the in-process server opens a socket; the server then advertises that LDN address (no 8.8.8.8 trick) with host
// migration off. started(): a small pump asks the own server for its rooms over loopback once a second (ListRooms, as
// lan_host_switch.cpp's own readiness probe does) and hands the encoded advert to the link, which calls SetAdvertiseData
// only when the bytes changed (a room created, a player joined or left, the match started or ended). When the server has
// stopped (its idle exit, kLdnIdleExitS) the pump closes the network. closed(): the pump stops, then Link::host_close
// (DestroyNetwork -> CloseAccessPoint -> ldnExit when nothing else wants LDN). The pump never takes the relay child's lock,
// so closed() from the relay child joins it without a deadlock.
#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "lan_host_switch.h"
#include "ldn_advert.h"
#include "ldn_link.h"

namespace blt2::switch_host::ldn {

class LdnHost final : public lan_host::LdnHooks {
 public:
  using ClientFactory = std::function<std::unique_ptr<app::LobbyClient>()>;
  LdnHost(Link& link, int proto, const ClassPrefix& cls, ClientFactory make_client, std::function<void()> thread_start = {},
          int period_ms = 1000);
  ~LdnHost() override;
  bool open(int lobby_port, std::string* ip, std::string* error) override;
  void started(int lobby_port, std::function<bool()> running) override;
  void closed() override;
  // [v3.1 LDN-7] the LAN screen's selector (ldn_mode.h LdnMode::wireless): without a gate always true (LDN-5)
  bool wanted() const override { return gate_ ? gate_() : true; }
  void set_gate(std::function<bool()> gate) { gate_ = std::move(gate); }
  // the advert of `rooms` on `lobby_port` (what the pump hands the link)
  std::vector<uint8_t> advert_for(int lobby_port, const std::vector<app::RoomSummary>& rooms, int* dropped = nullptr) const;

 private:
  void stop_pump();
  void pump(int port, std::function<bool()> running);
  Link& link_;
  int proto_;
  ClassPrefix cls_;
  ClientFactory make_client_;
  std::function<void()> thread_start_;
  int period_ms_;
  std::function<bool()> gate_;   // [v3.1 LDN-7] set once before any server starts
  std::mutex mu_;
  std::condition_variable cv_;
  bool stop_ = false;
  std::thread th_;
};

}  // namespace blt2::switch_host::ldn
