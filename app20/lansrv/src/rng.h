// app20/lansrv/src/rng.h -- deterministic PRNG, set hash and OS randomness for the in-process LAN server
// (ruling 69 F4, docs/V3_HOST_ROUNDOK_PLAN.md §3 F4; docs/V3_LANSRV.md).
//
// Port of net/blt2-net/src/rng.rs (xoshiro256** seeded by SplitMix64, FNV-1a + SplitMix finaliser for set
// hashes): the same seed gives the same stream and the same hash in Rust and here, which the drift vectors
// (vectors/rng.txt, ctest lansrv_rng) pin. `Rng` is for simulation, test payloads and the replay of automatic L;
// it is never used for secrets. Secrets (lobby tokens, relay tickets, session ids) come from `os_random`:
// getentropy on macOS/Linux, BCryptGenRandom on Windows, csrngGetRandomBytes on the Switch (commit 7: the
// in-process server calls csrngInitialize first; if the service still fails, libnx's randomGet, a ChaCha20
// stream seeded from the kernel's entropy, never a weak source). When the OS source fails, os_random reports
// it and the caller refuses the operation; nothing here aborts (R-2).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "wm_net_crypto.h"

namespace lansrv {

class Rng {
 public:
  explicit Rng(uint64_t seed);
  // An independent stream from a seed and a label (Rust Rng::derive).
  static Rng derive(uint64_t seed, uint64_t label);

  uint64_t next_u64();
  uint32_t next_u32() { return static_cast<uint32_t>(next_u64() >> 32); }
  double f64();                       // uniform in [0, 1)
  bool chance(double p) { return p > 0.0 && f64() < p; }
  double uniform(double lo, double hi) { return lo + (hi - lo) * f64(); }
  uint64_t below(uint64_t n) { return n == 0 ? 0 : next_u64() % n; }
  double exp(double mean);            // exponential with the given mean
  double normal();                    // standard normal (Box-Muller)
  void fill(uint8_t* out, size_t n);

 private:
  uint64_t s_[4];
};

uint64_t splitmix64(uint64_t* x);
// FNV-1a then a SplitMix finaliser (Rust rng::hash64). Not cryptographic.
uint64_t hash64(const uint8_t* data, size_t n);
// The hash of a composed DataSharing set: hash64(u64le(n) | u16le(recv_bitmap) | data) (Rust dsseq::set_hash).
uint64_t set_hash(uint64_t n, uint16_t recv_bitmap, const uint8_t* data, size_t len);

// Cryptographically secure bytes from the OS. Returns false (and zeroes `out`) when no source works; the caller
// then refuses what needed them (CreateRoom/JoinRoom without a token, StartGame without tickets): a server must
// never hand out guessable tokens or tickets. Rust's os_random panics instead; this never aborts, because in the
// Switch's in-process server (commit 7) an abort would kill the host's game (R-2, stage 2 review). On the Switch
// csrngGetRandomBytes fails every time when csrngInitialize was skipped; commit 7 then takes randomGet.
[[nodiscard]] bool os_random(uint8_t* out, size_t n);
[[nodiscard]] bool os_random_u64(uint64_t* out);
std::string hex(const uint8_t* p, size_t n);
// Lobby player token: 16 random bytes as 32 lowercase hex characters (Rust lobby::token). False: no OS source.
[[nodiscard]] bool random_token(std::string* out);
// Relay ticket: 16 random id bytes, 32 random secret bytes (Rust Ticket::random). False: no OS source.
[[nodiscard]] bool random_ticket(wmnet::Ticket* out);

namespace testing {
// Tests only: make every os_random call fail as an unavailable OS source would (R-2 regression tests).
void force_os_random_failure(bool on);
}  // namespace testing

}  // namespace lansrv
