// app20/app/logs/log_upload.h -- [3.6 H-GUNLUK-YUKLE] a player's own app log to the dedicated server (docs/v36/H-GUNLUK-YUKLE.md).
//
// Pure code, std + app/json.h + app/lobby_chan.h's sha256 + the vendored zstd, no platform API (every client builds it: Mac, Windows,
// Switch, PS4, Android, iOS). Three parts:
//  1. the SCRUBBER: the log text leaves the device only after home paths (the account name in them), account and device names, local and
//     public network addresses, MAC addresses, 32-hex keys / tickets and "token=..." style secrets are replaced by fixed markers; the
//     counts of what was replaced travel with the upload (LogBegin.strip), never the values;
//  2. the PACKAGER: the files named by the platform (oldest first) are read from their tail, scrubbed, joined, compressed with zstd and
//     shrunk from the old end until the result fits the server's per-upload cap;
//  3. the WIRE: the request lines (net/blt2-net/tests/golden/lobby_logs.txt, byte for byte) and the answer readers (hostile input: every
//     field is checked before it is used).
// The server never reads the file back to anyone: there is no list, download or delete request (the owner reads it over SSH).
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace blt2::app::logup {

// ---- bounds (the server's net/blt2-net/src/log_store.rs; LogReady carries the live values, these are the app's own ceilings) ----
constexpr size_t kPartMax = 16 * 1024;              // bytes of one LogPart (sent as hex: a 32 KiB line)
constexpr uint64_t kMaxUpload = 4ull << 20;         // the compressed upload
constexpr size_t kReadTail = 8u << 20;              // at most this much of each file's end is read (the desktop log is capped at 8 MiB per file)
constexpr size_t kRawMax = 16u << 20;               // the scrubbed text before compression
constexpr size_t kPlayerMax = 10;
constexpr int kZstdLevel = 9;
constexpr size_t kFilesMax = 8;

using Strip = std::map<std::string, uint32_t>;      // what was replaced: kind -> count (sorted: the wire order)

// What the scrubber must know besides the patterns it finds itself.
struct ScrubCtx {
  std::vector<std::string> users;      // account names of this device (USER, USERNAME, LOGNAME); names found in home paths are added
  std::vector<std::string> devices;    // the device / host name (and its first label)
  std::vector<std::string> keep_ips;   // address texts that stay (the lobby server's own address: it is not the player's)
};

// Marker texts (never produced by the game itself in this exact form).
constexpr char kMarkUser[] = "<user>";
constexpr char kMarkDevice[] = "<device>";
constexpr char kMarkLanIp[] = "<lan-ip>";
constexpr char kMarkIp[] = "<ip>";
constexpr char kMarkIp6[] = "<ipv6>";
constexpr char kMarkMac[] = "<mac>";
constexpr char kMarkKey[] = "<key>";
constexpr char kMarkSecret[] = "<secret>";

// Strip keys: "home" (a home path's account name), "user" and "device" (names elsewhere), "lan_ip", "ip", "ipv6", "mac", "key", "secret".
std::string scrub(const std::string& text, const ScrubCtx& ctx, Strip* strip);

// ---- the packager ----
struct Input {
  std::string name;       // the file's name as sent ("app20.log"); kept to [A-Za-z0-9._-]
  std::string text;       // the file's tail, as read
  int64_t mtime = 0;      // unix seconds, 0 = unknown
};
struct Packed {
  std::string zst;        // the upload: one zstd frame
  std::string sha256;     // 64 hex of `zst`
  uint64_t raw = 0;       // the scrubbed text's size before compression
  Strip strip;
  std::vector<std::string> files;   // the names that went in (oldest first)
  int64_t t0 = 0, t1 = 0;           // the span the log covers (the oldest file's mtime minus a margin .. `now`)
  bool shrunk = false;              // older lines were dropped to fit
};
// Scrub, join (oldest first), compress, shrink from the old end until zst.size() <= max_zst. false (with `why`): nothing to send, a
// compressor failure, or no part of the log fits.
bool package(const std::vector<Input>& files, const ScrubCtx& ctx, int64_t now, Packed* out, std::string* why, uint64_t max_zst = kMaxUpload);
// The end of `path` (at most `max` bytes, from a line start when it cut) and its mtime; false when the file is missing or empty.
bool read_tail(const std::string& path, size_t max, std::string* text, int64_t* mtime);

// The device's own host name from the OS where std-free POSIX has it (Mac, Linux; "" elsewhere: Windows reads COMPUTERNAME from the
// environment, the consoles and phones have no user-visible one the log could hold).
std::string host_name();

// ---- the wire ----
struct Meta {
  std::string player;     // the display name (cleaned like the lobby's)
  std::string room;       // the lobby room id the app was in last ("" = none)
  std::string dev;        // 32 hex: a hash of this installation's key (dev_id)
  std::string os;         // macos windows linux android ios switch ps4 other
  std::string build;      // "3.6.0 (2250)"
  std::string net;        // the first 16 hex of the build's room identity, or ""
};
// 32 hex: a one-way hash of the installation key (the server limits per device by it and never learns the key).
std::string dev_id(const std::string& installation_key);
// The request lines (no newline).
std::string begin_line(const Packed& p, const Meta& m);
std::string part_line(const std::string& up, uint64_t offset, const uint8_t* data, size_t n);
bool up_valid(const std::string& up);   // 32 lower-case hex

enum class Err : uint8_t { None, Off, Bad, TooBig, Limit, Full, Busy, Old /* no code: a 3.5 server */, Other };
Err error_class(const std::optional<std::string>& code);
const char* err_note(Err e);   // "off" "bad" "too_big" "limit" "full" "busy" "old" "other"

struct Ready { std::string up; uint32_t part_max = 0; uint64_t max_bytes = 0; };
struct Done { std::string id; uint64_t bytes = 0; };
bool parse_ready(const std::string& raw, Ready* out, std::string* why);
bool parse_ack(const std::string& raw, const std::string& up, uint64_t* next, std::string* why);
bool parse_done(const std::string& raw, const std::string& up, Done* out, std::string* why);

}  // namespace blt2::app::logup
