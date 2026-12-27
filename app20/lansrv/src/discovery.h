// app20/lansrv/src/discovery.h -- LAN discovery on the server's UDP port (ruling 69 F4; docs/V3_LANSRV.md commit 4).
//
// Port of net/blt2-net/src/discovery.rs: datagrams starting with "BLT2_DISCOVER" (B2W/2 starts 0xB2 0x57, voice
// B2V/1 0xB2 0x56) get
//   V1  "BLT2_DISCOVER_V1"          -> "BLT2_SERVER=<advertise ip>:<port>"
//   V2  "BLT2_DISCOVER_V2 <nonce>"  -> {"v":2,"nonce":"..","lobby":p,"relay":p,"proto":2,"mode":"lan","rooms":n}
// only to loopback/private sources, at most 5 burst / 5 per second per source. Sans-IO.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "lan_limits.h"

namespace lansrv {

bool is_discovery(const uint8_t* data, size_t n);

class Discovery {
 public:
  Discovery(std::string advertise_ip, uint16_t port);
  std::string advertise_ip;
  uint16_t port;
  uint64_t replies = 0, refused = 0;
  std::optional<std::string> handle(uint64_t now, Ip4 src, const uint8_t* data, size_t n, size_t rooms);

 private:
  RateTable limit_;
};

// Best-effort local IPv4 (the default-route trick: a UDP connect, no packet sent). nullopt when offline.
std::optional<std::string> detect_local_ip();

}  // namespace lansrv
