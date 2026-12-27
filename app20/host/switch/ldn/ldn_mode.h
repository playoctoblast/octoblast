// app20/host/switch/ldn/ldn_mode.h -- [v3.1 LDN-5] the Switch-only LDN layer behind the NRO token "ldnlan" (Phase B step 1
// of project LDN: bomberman-lt2/docs/release/V31_LDN_PLAN.md; PLAN 8.1 rulings 90, 92, 130, 131, 132; docs/v31/w1_LDN5.md).
//
// One object per app run, made by main_switch.cpp only with the token; without it nothing of this directory runs and the
// Wi-Fi LAN path, internet rooms, party mode and single player are exactly as before. With it, "LAN'da Oyna" discovers,
// joins and hosts over LDN instead of the Wi-Fi LAN (the UI selector is LDN-7, not this step):
//   * make_discovery()  -> the app's LanDiscovery (ldn_discovery.h; the UDP prober never runs, no AP-isolation hint)
//   * wrap()            -> the app's LobbyClient (169.254 hosts are connected to on the first join; LeaveRoom = Disconnect)
//   * host_hooks()      -> lan_host::Options::ldn (the relay child's LDN mode, ldn_host.h)
//   * local_ip()        -> SwitchPlatform::local_ip (item 6): while LDN is in use, its address or "" (no 8.8.8.8 trick);
//                          with LDN off (ldnExit'ed) the caller's fallback (detect_local_ip, Wi-Fi)
// Plan §4 LCID policy (item 11): lcid_policy() picks the running program ID when it is a 0x05... forwarder title (the
// TEST forwarder 056EC342EFC20000, the live 050C7B1A57660000) and -1 otherwise (title takeover: the hijacked game's first
// LCID); SceneId = the first 16 bits of the room-class static, local_communication_version = the net proto, the passphrase
// per channel (live / TEST). Voice stays on the relay's UDP; party pads are unchanged.
//
// [v3.1 LDN-7] (docs/v31/w1_LDN7.md) the LAN screen's "Wi-Fi | Kablosuz (yalnız Switch)" selector (ldn_ui.h) sets
// set_wireless(): the selectable discovery, the wrapped lobby client and the host hooks follow it, so with Wi-Fi picked the
// Wi-Fi LAN path runs exactly as without this object and ldn:u is never opened. A new object starts wireless (LDN-5's
// behaviour, the desk tests); main_switch.cpp sets the selector's start position at once.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "app/app_api.h"
#include "ldn_api.h"
#include "ldn_discovery.h"
#include "ldn_host.h"
#include "ldn_link.h"

namespace blt2::switch_host::ldn {

struct ModeConfig {
  std::string static_hex;       // the room-class static (BLT2_STATIC_IDENTITY, 64 hex)
  bool live = false;            // the channel (BLT2_CHANNEL_LIVE): the passphrase
  int net_proto = app::kNetProto;
  int64_t lcid = -1;            // lcid_policy()'s answer
  bool mitm_suspected = false;  // [v3.1 LDN-7] the start-up probe says ldn_mitm looks installed (the UI's card, L5-4)
};

// plan §4: the explicit program ID for a 0x05... forwarder title, else -1 (the fallback); `why` says which
int64_t lcid_policy(uint64_t program_id, std::string* why);
// 16..64 bytes, one per channel: TEST rooms never accept a live console's key and the other way round
std::string passphrase_for(bool live);
// the link's configuration for a mode (intent, security, the plan's timings)
LinkConfig link_config(const ModeConfig& m);

class LdnMode {
 public:
  LdnMode(std::unique_ptr<Api> api, Sys sys, const ModeConfig& m, const LinkConfig& lc,
          LdnHost::ClientFactory host_client = {}, std::function<void()> cleanup = {});
  ~LdnMode();   // the host pump, then the link (teardown + auto-sleep restored), then `cleanup` (nifm on the console)
  LdnMode(const LdnMode&) = delete;
  LdnMode& operator=(const LdnMode&) = delete;

  Link& link() { return *link_; }
  const ClassPrefix& class_prefix() const { return cls_; }
  std::unique_ptr<app::LanDiscovery> make_discovery(std::function<double()> now_s);
  // [v3.1 LDN-7] the LAN screen's discovery: the LDN scans while wireless(), else `wifi` (app::make_lan_discovery)
  std::unique_ptr<app::LanDiscovery> make_selectable_discovery(std::function<double()> now_s,
                                                               std::unique_ptr<app::LanDiscovery> wifi);
  std::unique_ptr<app::LobbyClient> wrap(std::unique_ptr<app::LobbyClient> inner, Route route = {});
  lan_host::LdnHooks* host_hooks() { return host_.get(); }
  std::string local_ip(const std::function<std::string()>& fallback) const;
  // [v3.1 LDN-7] the selector (any thread may read it; ldn_ui.h writes it on the main thread)
  void set_wireless(bool on) { wireless_.store(on); }
  bool wireless() const { return wireless_.load(); }
  bool mitm_suspected() const { return mitm_; }

 private:
  std::atomic<bool> wireless_{true};
  bool mitm_ = false;
  ClassPrefix cls_{};
  std::unique_ptr<Link> link_;
  std::unique_ptr<LdnHost> host_;
  std::function<void()> cleanup_;
};

// [__SWITCH__, ldn_nx.cpp] the console's mode: the libnx ldn:u backend, nifm, the applet's auto-sleep, the controller
// count, the worker threads off core 0, and the start-up facts in app20.log (firmware, Atmosphère, program ID, the LCID
// decision, ldn_mitm: a warning when it looks installed, item 7). `log` = one app20.log line.
std::unique_ptr<LdnMode> make_switch_mode(const std::string& static_hex, bool live, const std::function<void(const std::string&)>& log);

}  // namespace blt2::switch_host::ldn
