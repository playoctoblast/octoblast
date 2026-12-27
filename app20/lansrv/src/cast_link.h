// app20/lansrv/src/cast_link.h -- [3.7 P-LANCAST] the cast forwarder's two sessions (owner ruling 354; docs/v37/P-LANCAST.md).
//
// The LAN room host's app (desktop: next to its Rust relay child; Switch / Android / PS4: next to the in-process lansrv relay) runs
// one of these per LAN match while the owner's cast switch is on:
//   * the LAN session: a spectator of the room's own LAN relay with the cast registration's ticket (CastHost / PollSpectate), one
//     SPEC_REQ FROM_START, then the relay's R records in order (net/blt2-net/src/relay_spect.rs, the REJOIN-LAN store);
//   * the uplink session: the cast source on the internet relay with CastState.launch's ticket (relay_cast.rs): no SPEC_REQ, the
//     records the forwarder keeps (cast_fwd.h) sent raw on its own R lane, at most kUpWindow unacknowledged.
// The datagram layer is the frozen runner link (wp2/net_src wm_net_link, wmnet::Link, used read-only as session/spect_link.cpp
// does); the spectator records are framed here. One thread owns both sockets. Nothing is written to disk, nothing is logged but
// counts. A session is not in the simulation identity (app20/cmake/blt2_sim_identity.cmake: app20/lansrv is OUT).
//
// The LAN match never waits for this: the LAN relay serves its spectators after its members, and what the uplink cannot take is
// dropped by the forwarder's rules (cast_fwd.h: 4 MiB, then the rest of that DataSharing session).
#pragma once

#include <memory>
#include <string>

#include "app/cast/cast_link_api.h"

namespace lansrv::cast {

constexpr size_t kUpWindow = 256;   // uplink records unacknowledged at most (the relay reorders 512)

// A started forwarder (its thread runs) or nullptr with `err` (a ticket that does not parse, an address that is not host:port, no
// socket). [3.7 P-CILA H-413 DNS] The relay host names are resolved on the forwarder's thread (sessions "resolve" until then).
std::shared_ptr<blt2::app::cast::Link> start_link(const blt2::app::cast::LinkConfig& c, std::string* err);

}  // namespace lansrv::cast
