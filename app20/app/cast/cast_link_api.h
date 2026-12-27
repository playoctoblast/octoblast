// app20/app/cast/cast_link_api.h -- [3.7 P-LANCAST] the app's view of the cast forwarder (owner ruling 354; docs/v37/P-LANCAST.md).
//
// The LAN room's host app watches its own LAN relay as a spectator (the room's cast registration, CastHost) and sends every record a
// watcher needs, unchanged, up to the internet relay on a second spectator-lane session (the cast source, CastState.launch). The
// forwarder itself lives with the in-app LAN server code (app20/lansrv/src/cast_link.{h,cpp}: the frozen B2W/2 link, sockets and a
// thread); the host program hands it to the app as AppConfig::cast_link (host/common/app_config_fill.h). Empty = this build cannot
// cast (the desktop stub, iOS): the room screen then offers no switch.
//
// The LAN match never waits for the cast: the forwarder is one more spectator of the LAN relay (served after the members) and drops
// what the uplink cannot take (lansrv/src/cast_fwd.h). Pure std: every client builds it.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace blt2::app::cast {

struct LinkConfig {
  std::string lan_relay, lan_ticket;   // the LAN relay ("ip:port") and the cast registration's ticket of this match
  std::string up_relay, up_ticket;     // the internet relay and the cast source's ticket (CastState.launch)
  std::string watch;                   // this build's watch identity (64 hex): both HELLOs carry its watch8
  std::string rom_path;                // the game file: the host's fill computes its SHA-1 into rom_sha1 (once per path)
  std::array<uint8_t, 20> rom_sha1{};  // the game file's SHA-1 (both HELLOs; the internet room takes the source's build)
};

struct LinkStatus {
  // "hello" | "bound" | "rejected" | "closed" | "failed" | "stopped" (each session); [3.7 P-CILA] "resolve": the relay names are looked up
  std::string lan = "hello", up = "hello";
  uint64_t records_in = 0, records_up = 0, bytes_up = 0, dropped = 0, overflows = 0, skipped = 0;
  uint64_t up_rebinds = 0, lan_rebinds = 0;
  size_t pending_bytes = 0;
  std::string error;
};

class Link {
 public:
  virtual ~Link() = default;
  virtual LinkStatus status() const = 0;
  virtual void stop() = 0;   // both sessions say BYE; the thread ends (idempotent)
};

using LinkFn = std::function<std::shared_ptr<Link>(const LinkConfig&, std::string*)>;

}  // namespace blt2::app::cast
