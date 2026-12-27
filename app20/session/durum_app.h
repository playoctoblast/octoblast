// app20/session/durum_app.h -- [3.6 DURUM-UYGULAMA, H-146] the app blob of a round-start state container (blob tag 4 of
// "B2DZ" v1, session/durum_box.h; docs/v36/DURUM-UYGULAMA.md §4).
//
// The host puts it into every J (Results entry) container it builds; a station that loads that J puts its parts back, so its
// Maç Karnesi, its kill matrix, its rounds' results and its bets' board go on exactly from the host's (a container without
// the blob: the station keeps its own, as before this job).
//
//   offset  bytes  field
//   0       4      magic "B2DA"
//   4       2      version (1)
//   6       2      flags (0)
//   8       4      karne_len: the Maç Karnesi tally (session/karne_ram.h Tracker::save, its own versioned layout)
//   12      4      app_len: the app's part (UTF-8 text; the bets' board, ui/bahis.h BahisBoard::save)
//   16      ..     karne bytes, then app bytes; nothing after them
//
// The whole blob is at most durum::kCapAppBlob (64 KiB); the app part at most kAppPartMax. Pure std; decode() is safe on
// any input (the bytes come from the network) and strict (exact length, version, flags zero).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace blt2::session::durum_app {

constexpr uint16_t kVersion = 1;
constexpr size_t kHead = 16;
constexpr size_t kMax = size_t(64) << 10;       // = durum::kCapAppBlob
constexpr size_t kAppPartMax = size_t(32) << 10;

struct Parts {
  std::vector<uint8_t> karne;
  std::string app;
};

// false when the parts do not fit (the caller then builds the J without the blob)
bool encode(const Parts& p, std::vector<uint8_t>* out);
bool decode(const uint8_t* b, size_t n, Parts* out);
// FNV-1a 64 of some bytes (the log lines the gates compare)
uint64_t fnv(const void* p, size_t n);

}  // namespace blt2::session::durum_app
