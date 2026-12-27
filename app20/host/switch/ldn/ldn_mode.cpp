// app20/host/switch/ldn/ldn_mode.cpp -- see ldn_mode.h (portable part).
#include "ldn_mode.h"

#include <cstdio>

namespace blt2::switch_host::ldn {

int64_t lcid_policy(uint64_t program_id, std::string* why) {
  char b[200];
  if ((program_id >> 56) == 0x05) {
    std::snprintf(b, sizeof b, "explicit 0x%016llX (the running program ID: a 0x05... forwarder title, plan §4)",
                  static_cast<unsigned long long>(program_id));
    if (why) *why = b;
    return static_cast<int64_t>(program_id);
  }
  std::snprintf(b, sizeof b, "-1 (program ID 0x%016llX is no 0x05... forwarder: title takeover, the game's first LCID; "
                "only consoles that start through the same game see each other)", static_cast<unsigned long long>(program_id));
  if (why) *why = b;
  return -1;
}

std::string passphrase_for(bool live) { return live ? "Octoblast LDN live v1" : "Octoblast LDN TEST v1"; }

LinkConfig link_config(const ModeConfig& m) {
  LinkConfig c;
  c.intent.lcid = m.lcid;
  c.intent.scene_id = scene_id_of(m.static_hex);
  c.sec.passphrase = passphrase_for(m.live);
  c.sec.user_name = "Octoblast";
  c.sec.lcv = m.net_proto >= 0 ? m.net_proto : 0;
  c.sec.node_count_max = 8;
  return c;
}

LdnMode::LdnMode(std::unique_ptr<Api> api, Sys sys, const ModeConfig& m, const LinkConfig& lc,
                 LdnHost::ClientFactory host_client, std::function<void()> cleanup)
    : mitm_(m.mitm_suspected), cleanup_(std::move(cleanup)) {
  class_prefix_of(m.static_hex, &cls_);
  std::function<void()> thread_start = sys.worker_start;
  link_ = std::make_unique<Link>(std::move(api), std::move(sys), lc);
  host_ = std::make_unique<LdnHost>(*link_, m.net_proto, cls_, std::move(host_client), std::move(thread_start));
  host_->set_gate([this] { return wireless(); });   // [v3.1 LDN-7]
}

LdnMode::~LdnMode() {
  host_.reset();
  link_.reset();
  if (cleanup_) cleanup_();
}

std::unique_ptr<app::LanDiscovery> LdnMode::make_discovery(std::function<double()> now_s) {
  return ldn::make_discovery(*link_, cls_, std::move(now_s));
}

std::unique_ptr<app::LanDiscovery> LdnMode::make_selectable_discovery(std::function<double()> now_s,
                                                                      std::unique_ptr<app::LanDiscovery> wifi) {
  return ldn::make_selectable_discovery(*link_, ldn::make_discovery(*link_, cls_, now_s), std::move(wifi),
                                        [this] { return wireless(); }, now_s);
}

std::unique_ptr<app::LobbyClient> LdnMode::wrap(std::unique_ptr<app::LobbyClient> inner, Route route) {
  return ldn::make_lobby_client(std::move(inner), *link_, std::move(route), [this] { return wireless(); });
}

std::string LdnMode::local_ip(const std::function<std::string()>& fallback) const {
  const LinkStatus s = link_->status();
  if (s.active) return s.ip ? ip_str(s.ip) : std::string();   // LDN in use: no 8.8.8.8 trick (item 6)
  return fallback ? fallback() : std::string();
}

}  // namespace blt2::switch_host::ldn
