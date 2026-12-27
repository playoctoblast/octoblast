// app20/app/replay/replay_share.h -- [3.7 P-YEREL] sharing a LAN match on the internet server (docs/v37/P-YEREL.md; protocol
// docs/v35/B5_PROTOCOL.md B.9).
//
// What is sent is NEVER the player's own replay file (<data>/replays/*.blt2rep: a savestate and the inputs). A desktop LAN room's
// server child (blt2-server --mode lan --rejoin on --replays on) writes the same server recording an internet room gets
// (`<data>/lan_replays/<id>.b5r`: sanitised, no tokens, stable virtual MACs); that file is what goes up. The server parses it
// strictly, recomputes its id and header and stores it beside its own recordings.
//
// Pure functions, std + app/json.h + server_replays.h only, no platform API. Every server field is hostile here (as server_replays.h).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace blt2::app::rshare {

constexpr size_t kPartMax = 16 * 1024;     // bytes of one ReplayUpPart (the server's PART_MAX; sent as hex: a 32 KiB line)
constexpr uint64_t kMinFile = 64;           // the server refuses anything shorter
constexpr size_t kHeadMax = 4096 + 9;       // the header line: magic + JSON (the server's own bound)
// the LAN child's folder caps (relay_child.cpp passes them): the newest 100 matches, at most 512 MiB
constexpr int kLanFilesCap = 100;
constexpr int kLanMbCap = 512;
// [3.7 Y-LANESIT] YUKLENEN-TEKRAR-NOKTA: the match's round points (`<id>.b5p` beside the file, written by the LAN child with
// --replay-points on) go up after the file to a server whose ReplayList says `upload_points`; at most this many bytes (the
// server's POINTS_MAX), a bigger one leaves the file to go alone. One upload is at most the file and its points.
constexpr uint64_t kPointsUpMax = 8ull << 20;
constexpr uint64_t kUploadMax = (8ull << 20) /* srep::kFileMax */ + kPointsUpMax;

// ---- the host's LAN recordings (and, 3.7 P-YEREL-PARTI, this device's Party recordings: the same files) ----
struct LanFile {
  std::string path;            // UTF-8
  std::string id;              // 64 lower-case hex (the header's match_id, equal to the file's name)
  int64_t created_unix = 0;    // when the child wrote it (the match's end)
  uint64_t duration_ms = 0;
  uint64_t bytes = 0;
  std::vector<std::string> names;   // the players' names (cleaned)
};
// The header line of one file (magic, JSON: match_id, created_unix, duration_ms, players); the whole file is checked when it is sent.
bool read_head(const std::string& path, LanFile* out, std::string* why);
// <dir>/<64 hex>.b5r, newest first; anything else in the folder is left alone. At most `cap` files are read.
std::vector<LanFile> scan(const std::string& dir, int cap = kLanFilesCap);
// The recording of a local replay: a LAN replay of this device (start `created_unix`, `duration_ms`, 0 = unknown) and the file
// whose span overlaps it most (at least half of the shorter span, or, when the replay's length is unknown, the first file that ended
// after its start within 2 hours), with at least one player name in common. -1 = none.
// [3.7 P-YEREL-PARTI] need_name false: the time alone (a Party match of this device, recorded in <data>/party_replays: one device
// plays one Party match at a time, and the game's names in the recording are not the names the Party board gives its seats).
int match_local(const std::vector<LanFile>& files, int64_t created_unix, uint64_t duration_ms, const std::vector<std::string>& names,
                bool need_name = true);

// ---- the lines (one JSON line each, no trailing newline) ----
// [3.7 Y-LANESIT] points: the bytes of round points at the end of the upload (0 = none: the line has no `points` key)
std::string begin_line(uint64_t total, const std::string& sha256, const std::string& src, const std::string& by, uint64_t points = 0);
// [3.7 Y-LANESIT] the round points beside a LAN recording (`<dir>/<id>.b5p`) when they are whole, at most kPointsUpMax and of
// this match (srep::parse_points with the id): their bytes; empty = none (the file goes alone, as before)
std::vector<uint8_t> read_points_beside(const std::string& file_path, const std::string& id);
std::string part_line(const std::string& up, uint64_t offset, const uint8_t* data, size_t n);
bool up_valid(const std::string& up);   // 32 lower-case hex

// ---- the answers ----
enum class Err : uint8_t {
  None,
  Off,       // REPLAY_UP_OFF, or a server that does not know the request (3.6): the button is greyed
  Bad,       // REPLAY_UP_BAD, or an answer that breaks a bound
  TooBig,    // REPLAY_UP_TOO_BIG
  Limit,     // REPLAY_UP_LIMIT: too many from this address in the last hour
  Busy,      // REPLAY_UP_BUSY: the server has enough uploads running; try later
  Invalid,   // REPLAY_UP_INVALID: the server did not take the file as a match
  Other
};
Err error_class(const std::optional<std::string>& code);
const char* err_note(Err e);   // "off" "bad" "too_big" "limit" "busy" "invalid" "other" (events and the log; never shown)
struct Ready {
  std::string up;
  uint32_t part_max = 0;
  uint64_t max_bytes = 0;
};
struct Done {
  std::string id;      // 64 hex: the server's id of the match
  bool stored = false; // false = the server already had it
  bool points = false; // [3.7 Y-LANESIT] the round points were kept with it
};
bool parse_ready(const std::string& raw, Ready* out, std::string* why);
bool parse_ack(const std::string& raw, const std::string& up, uint64_t* next, std::string* why);
bool parse_done(const std::string& raw, const std::string& up, Done* out, std::string* why);

}  // namespace blt2::app::rshare
