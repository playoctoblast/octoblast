// app20/lansrv/src/lan_limits.cpp -- see lan_limits.h (port of net/blt2-net util.rs rate limiting, relay::is_private).
#include "lan_limits.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "rng.h"

namespace lansrv {

std::string ip4_str(Ip4 ip) {
  char b[16];
  std::snprintf(b, sizeof b, "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
  return b;
}

std::optional<Ip4> ip4_parse(const std::string& s) {
  Ip4 v = 0;
  int parts = 0;
  size_t i = 0;
  while (parts < 4) {
    if (i >= s.size() || s[i] < '0' || s[i] > '9') return std::nullopt;
    uint32_t x = 0;
    size_t digits = 0;
    const size_t start = i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
      x = x * 10 + static_cast<uint32_t>(s[i] - '0');
      ++i;
      if (++digits > 3) return std::nullopt;
    }
    if (x > 255 || (digits > 1 && s[start] == '0')) return std::nullopt;  // Rust Ipv4Addr: no leading zeros
    v = (v << 8) | x;
    ++parts;
    if (parts < 4) {
      if (i >= s.size() || s[i] != '.') return std::nullopt;
      ++i;
    }
  }
  if (i != s.size()) return std::nullopt;
  return v;
}

bool ip4_is_private(Ip4 ip) {
  const uint32_t a = ip >> 24, b = (ip >> 16) & 255;
  return a == 127 || a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

bool bucket_take(std::pair<double, uint64_t>* b, uint64_t now, double burst, double per_s) {
  if (b->second == 0) {
    b->first = burst;
  } else {
    const double dt = static_cast<double>(now > b->second ? now - b->second : 0) / 1e6;
    b->first = std::fmin(b->first + dt * per_s, burst);  // f64::min: a NaN operand yields the other one
  }
  b->second = std::max<uint64_t>(now, 1);
  if (b->first >= 1.0) {
    b->first -= 1.0;
    return true;
  }
  return false;
}

namespace {
size_t slot_of(uint64_t key, Ip4 ip, size_t n) {
  uint8_t b[12];
  for (int i = 0; i < 8; ++i) b[i] = static_cast<uint8_t>(key >> (8 * i));
  for (int i = 0; i < 4; ++i) b[8 + i] = static_cast<uint8_t>(ip >> (8 * i));
  return static_cast<size_t>(hash64(b, sizeof b) % n);
}

// The slot-hash key of a table. R-2: without an OS random source (os_random never aborts) the key comes from the
// steady clock and the table's address instead. It only decides which slot an address lands in, it guards no
// secret; the lobby refuses tokens and tickets on the same failure.
uint64_t table_key(const void* self) {
  uint64_t k = 0;
  if (os_random_u64(&k)) return k;
  uint64_t x = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
               static_cast<uint64_t>(reinterpret_cast<uintptr_t>(self));
  return splitmix64(&x);
}
}  // namespace

RateTable::RateTable(size_t slots, double burst, double per_s)
    : buckets_(std::max<size_t>(slots, 1), {0.0, 0}), key_(table_key(this)), burst_(burst), per_s_(per_s) {}

RateTable::RateTable(size_t slots, double burst, double per_s, uint64_t key)
    : buckets_(std::max<size_t>(slots, 1), {0.0, 0}), key_(key), burst_(burst), per_s_(per_s) {}

bool RateTable::allow(uint64_t now, Ip4 ip) {
  return bucket_take(&buckets_[slot_of(key_, ip, buckets_.size())], now, burst_, per_s_);
}

StrikeTable::StrikeTable(size_t slots, uint32_t limit_, uint64_t window, uint64_t ban)
    : limit(limit_), window_us(window), ban_us(ban), slots_(std::max<size_t>(slots, 1)), key_(table_key(this)) {}

size_t StrikeTable::index(Ip4 ip) const { return slot_of(key_, ip, slots_.size()); }

bool StrikeTable::banned(uint64_t now, Ip4 ip) const {
  if (limit == 0) return false;
  const auto& s = slots_[index(ip)];
  return s && s->ip == ip && now < s->banned_until;
}

bool StrikeTable::strike(uint64_t now, Ip4 ip) {
  if (limit == 0) return false;
  const size_t i = index(ip);
  Slot s{ip, 0, now, 0};
  if (slots_[i]) {
    if (slots_[i]->ip == ip) {
      s = *slots_[i];
    } else if (now < slots_[i]->banned_until) {
      return false;  // the slot belongs to another, banned source
    }
  }
  if (now < s.banned_until) return false;  // already banned
  if (now - std::min(now, s.window_start) > window_us) {
    s.count = 0;
    s.window_start = now;
  }
  ++s.count;
  const bool ban = s.count >= limit;
  if (ban) {
    s.banned_until = std::max(now + ban_us, now + 1);
    s.count = 0;
    s.window_start = now;
    ++bans;
  }
  slots_[i] = s;
  return ban;
}

}  // namespace lansrv
