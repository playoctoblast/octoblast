// app20/lansrv/src/lan_limits.h -- IPv4 addresses, token buckets, per-source rate tables and the strike table of the
// in-process LAN server (ruling 69 F4; docs/V3_LANSRV.md commit 4). Port of net/blt2-net/src/util.rs
// (bucket_take, RateTable, StrikeTable, limit_key) and relay::is_private for the LAN subset.
//
// The LAN server binds IPv4 only (as blt2-server's default 0.0.0.0 bind), so an address is a host-order uint32.
// RateTable/StrikeTable index their fixed slots with a keyed hash whose key is drawn from the OS at creation;
// Rust uses SipHash (std RandomState), this uses hash64 over (random key | address): which slot an address
// lands in differs, the limits themselves do not (docs/V3_LANSRV.md "Deviations").
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lansrv {

using Ip4 = uint32_t;  // host byte order

std::string ip4_str(Ip4 ip);
std::optional<Ip4> ip4_parse(const std::string& s);
inline bool ip4_is_loopback(Ip4 ip) { return (ip >> 24) == 127; }
// loopback, RFC 1918, link-local (relay::is_private for IPv4)
bool ip4_is_private(Ip4 ip);

// Token bucket (tokens, last_us): refill per_s up to burst, take one; last_us == 0 starts full (util::bucket_take).
bool bucket_take(std::pair<double, uint64_t>* b, uint64_t now, double burst, double per_s);

class RateTable {
 public:
  RateTable(size_t slots, double burst, double per_s);
  // A fixed slot-hash key instead of the OS one (the voice transcripts, docs/V3_LANSRV.md §17): which slot an
  // address lands in is then the same in every run.
  RateTable(size_t slots, double burst, double per_s, uint64_t key);
  bool allow(uint64_t now, Ip4 ip);
  size_t slots() const { return buckets_.size(); }

 private:
  std::vector<std::pair<double, uint64_t>> buckets_;
  uint64_t key_;
  double burst_, per_s_;
};

class StrikeTable {
 public:
  StrikeTable(size_t slots, uint32_t limit, uint64_t window_us, uint64_t ban_us);
  bool banned(uint64_t now, Ip4 ip) const;
  bool strike(uint64_t now, Ip4 ip);  // true when this strike started a ban
  uint32_t limit;
  uint64_t window_us, ban_us;
  uint64_t bans = 0;

 private:
  struct Slot {
    Ip4 ip;
    uint32_t count;
    uint64_t window_start, banned_until;
  };
  size_t index(Ip4 ip) const;
  std::vector<std::optional<Slot>> slots_;
  uint64_t key_;
};

}  // namespace lansrv
