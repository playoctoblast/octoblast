// app20/app/replay/server_replays.h -- [B5-2] the client side of the server's stored replays (docs/v35/B5-2.md;
// protocol docs/v35/B5_PROTOCOL.md B.2, B.4; byte-exact lines net/blt2-net/tests/golden/lobby_replays.txt).
//
// Pure functions and one small disk cache, std + app/json.h + app/lobby_chan.h's sha256 only, no platform API (the Switch
// builds it too). EVERY field of a server answer is hostile here:
//  * ids are 64 lower-case hex digits and nothing else; a file name is built from a valid id only, never from any other
//    server string (names, dates, texts never reach a path);
//  * counts, sizes, offsets and lengths are range-checked against the protocol's own bounds before anything is allocated;
//  * names are cleaned (no control characters, no invalid UTF-8, at most 10 characters) before they reach the screen;
//  * a download is accepted only when its total and sha256 never change between parts, its last 35 bytes are the trailer
//    and SHA-256 of the rest is the sha256 the server announced (B.4).
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace blt2::app::srep {

// ---- protocol bounds (B_PROTOCOL B.4, B.6) ----
constexpr int kPageItems = 24;                      // items per page
constexpr size_t kPartMax = 12288;                  // bytes per ReplayPart
constexpr uint64_t kFileMax = 8ull << 20;           // one stored file (the server's own cap; B5-FMT2: 8 MiB, was 4)
constexpr uint32_t kTotalMax = 10000;               // the server's file cap
constexpr int kPagesMax = 10;                       // pages the client reads (240 newest)
constexpr size_t kTrailerBytes = 35;                // 00 20 00 + SHA-256
// [G-SUNUCU-NOKTA] a match's round points (`<id>.b5p`, net/blt2-net/src/replay_points.rs v2; ruling 291: at most 100 MiB)
constexpr uint64_t kPointsMax = 100ull << 20;
constexpr size_t kPointsHead = 16, kPointsRecord = 64, kPointsTrailer = 80, kBoxHead = 112;
constexpr size_t kPointsCount = 1024;
// [G-ONE-CIKAN-2] a match's voice activity markers (`<id>.b5t`, net/blt2-net/src/replay_talk.rs v1)
constexpr size_t kTalkHead = 52, kTalkEntry = 5, kTalkTail = 32, kTalkEntries = 16384;
constexpr uint64_t kTalkMax = kTalkHead + kTalkEntry * kTalkEntries + kTalkTail;

// ---- the requests (the lines the server reads; one JSON line each, no trailing newline) ----
std::string list_request(uint32_t page);
std::string get_request(const std::string& id, uint64_t offset, bool points = false,
                        bool talk = false);   // [G-SUNUCU-NOKTA] points: the .b5p; [G-ONE-CIKAN-2] talk: the .b5t

// ---- the answers ----
enum class Err : uint8_t {
  None,
  Off,        // REPLAY_OFF: this server keeps no replays (also: a server that does not know the request, an older build)
  NotFound,   // REPLAY_NOT_FOUND: deleted or swept meanwhile
  Busy,       // REPLAY_BUSY: wait at least 1 s, ask again for the same offset
  Bad,        // REPLAY_BAD, or a line that breaks a bound: never retried
  Other       // any other Error line or an unreadable line
};
struct Player {
  int aid = 0;
  std::string name;   // cleaned
};
struct Item {
  std::string id;            // 64 lower-case hex
  int64_t created_unix = 0;
  uint64_t duration_ms = 0;
  uint32_t sets = 0;
  std::vector<Player> players;
  uint64_t bytes = 0;        // the whole file
  std::string watch;         // 16 lower-case hex (the match parent's watch8)
  std::string engine;        // "jit-a64" | "interp" | "jit-x64"
  std::string sim;           // [REPLAY-SIMID] 16 lower-case hex (the match parent's sim8), "" when the file has none
  uint64_t points = 0;       // [G-SUNUCU-NOKTA] bytes of the match's round points (0 = the server kept none)
  uint64_t talk = 0;         // [G-ONE-CIKAN-2] bytes of the match's talk markers (0 = none, or a server before 3.6)
  std::string src;           // [3.7 P-YEREL] "lan" | "party": an uploaded match (B5_PROTOCOL B.9); "" = the server recorded it
  std::string by;            // [3.7 P-YEREL] the uploader's name (cleaned), "" when none
};
// [REPLAY-SIMID] may this build play a stored match? Its own watch8 (16 hex) and sim8 (16 hex, "" = this build has no
// simulation identity): the simulation identity decides when both sides have one, else the watch identity (B5_PROTOCOL B.4).
bool playable(const std::string& item_watch, const std::string& item_sim, const std::string& own_watch8, const std::string& own_sim8);
struct List {
  std::vector<Item> items;
  uint32_t page = 0;
  bool more = false;
  uint32_t total = 0;
  bool upload = false;       // [3.7 P-YEREL] the server takes uploads of LAN matches (`"upload":true`; a 3.6 server never says it)
  int spiker = 0;            // [3.7 Z-FILM] the commentator's list version this server takes (`"spiker":1`; 0 = it has none: never ask it)
  bool upload_points = false;   // [3.7 Y-LANESIT] an upload may carry the match's round points (`"upload_points":true`)
};
struct Part {
  std::string id;
  uint64_t offset = 0, total = 0;
  std::string sha256;        // 64 lower-case hex
  std::vector<uint8_t> data;
};

bool id_valid(const std::string& id);        // 64 lower-case hex digits
bool hex_valid(const std::string& h, size_t n);   // exactly n lower-case hex digits
std::string clean_name(const std::string& raw);   // control characters out, invalid UTF-8 out, <= 10 characters, no leading '['

// Err::None + the typed answer, or the error class (+ *why: a short English reason for the log, never shown).
// `want_page` / `want_id` / `want_offset` are what this request asked for: an answer for anything else is Bad.
Err parse_list(const std::string& line, uint32_t want_page, List* out, std::string* why);
Err parse_part(const std::string& line, const std::string& want_id, uint64_t want_offset, Part* out, std::string* why,
               uint64_t total_max = kFileMax + 65536);   // [G-SUNUCU-NOKTA] the points' parts: kPointsMax
// the Error line's class only (a line that is not an Error line: None)
Err error_class(const std::string& line);

// ---- the file ----
struct FileHead {
  int format = 0;            // [B5-FMT2] 1 = BLT2SRP1 (B5-1), 2 = BLT2SRP2 (stable MACs, versioned header)
  std::string id;            // the header's match_id
  uint32_t sets = 0;
  uint64_t duration_ms = 0;
  std::string watch;         // 16 hex
  std::string sim;           // [REPLAY-SIMID] 16 hex (format 2, rev >= 2, key "sim8"), "" otherwise
  std::string engine;
  std::string end;           // "close" | "room_closed"
  uint32_t records = 0;
  std::vector<Player> players;
  int64_t created_unix = 0;  // [3.7 P-YEREL] when the file was written (the match's end)
  uint32_t ds_epoch = 0;     // [3.7 P-YEREL]
  std::string src;           // [3.7 P-YEREL] "lan" | "party" | "" (the header's optional `src`)
};
// [REPLAY-SIMID] or, from rev 2, "key":"sim8" with the 16-hex "sim" field (the match parent's simulation watch identity).
// A whole file: "BLT2SRP1 {json}\n" (format 1) or "BLT2SRP2 {json}\n" (format 2: "format":2, "rev" >= 1, "key":"watch8"; a key this
// build does not know is refused: B5_PROTOCOL.md B.8), records (type u8, len u16le, body: only the five spectator-lane types, SPEC_OPEN first and
// once), the trailer, its SHA-256 equal to SHA-256 of every byte before it; the header's match_id equal to `want_id` when given.
// Cheap structural check (the session re-checks every record with its strict decoders when the file plays).
bool check_file(const std::vector<uint8_t>& bytes, const std::string& want_id, FileHead* head, std::string* why);
// SHA-256 (lower-case hex) of a byte range
std::string sha256_hex(const uint8_t* p, size_t n);

// ---- [G-SUNUCU-NOKTA] the round points (`<id>.b5p`) ----
// One point: a round-start state container ("B2DZ") as the match host uploaded it, full or a delta against an earlier
// point (`base`, an index). The session checks every container again when it loads one (identity, sizes, SHA-256).
struct PointEntry {
  uint32_t n = 0;            // the round start's set
  uint8_t kind = 0;          // 1 full, 2 delta
  int base = -1;             // the delta's base (entry index), -1 for a full point
  size_t offset = 0, len = 0;   // the container in the file
};
struct Points {
  uint32_t ds_epoch = 0;
  std::vector<PointEntry> entries;   // keys strictly increasing
  // the newest entry at or before set n (-1 = none)
  int at_or_before(uint32_t n) const;
  // the first entry after set n (-1 = none)
  int after(uint32_t n) const;
  // the containers to load for entry i, the full one first (empty = a broken chain)
  std::vector<int> chain(int i) const;
};
// A whole file: head, records (index, length, SHA-256 of each container, keys increasing, a delta's base an earlier record),
// the trailer (count, match id == `want_id`, SHA-256 of every byte before the hash == the hash).
bool parse_points(const std::vector<uint8_t>& b, const std::string& want_id, Points* out, std::string* why);
// [3.7 P-ANLAR] the same file made on this device («Analiz»: the round starts of a replay that came without points, or with another
// build's), byte for byte what net/blt2-net/src/replay_points.rs build() writes for the same containers. `full` = a whole state, else a
// delta against the container before it. Empty when a container does not fit the file's rules (parse_points reads the result back).
struct PointBox {
  uint32_t n = 0;
  bool full = true;
  std::vector<uint8_t> box;
};
std::vector<uint8_t> build_points(const std::string& id, uint32_t ds_epoch, const std::vector<PointBox>& v);
// [3.7 P-ANLAR] a round point names the build that made it (its static and class identity), and the session loads only its own build's.
// A recording is keyed by the SIMULATION identity instead (REPLAY-SIMID, sim_older.h), so the points of a replay whose simulation is this
// build's, or a checked older one's, hold this build's states too: the container with this build's two names in it. Its states, sizes
// and hashes stay as they are and the session checks every one of them when it loads. False: not a container, or names that do not fit.
bool point_for_build(const std::vector<uint8_t>& box, const std::string& static_id, const std::string& class_id, std::vector<uint8_t>* out);
// the static identity a container names ("" = not a container)
std::string point_static(const uint8_t* box, size_t len);

// ---- [G-ONE-CIKAN-2] the talk markers (`<id>.b5t`) ----
// "BLT2STLK" | u16 version (1) | u16 0 | u32 ds_epoch | 32-byte match id | u32 count (1..kTalkEntries) | count x (u32 n | u8 mask)
// | SHA-256 of every byte before it. Keys never go back. Strict: anything else is refused.
struct Talk {
  uint32_t ds_epoch = 0;
  std::vector<std::pair<uint32_t, uint8_t>> entries;   // (set, mask by DS aid)
};
bool parse_talk(const std::vector<uint8_t>& b, const std::string& want_id, Talk* out, std::string* why);

// ---- the download cache: <root>/server_replays/<id>.b5r, a partial one <id>.part ----
// Only files named by a valid id are ever listed, read, written or removed; anything else in the folder is left alone. The
// player's own replays (<data>/replays) are another folder and never touched.
struct CacheStats {
  uint64_t bytes = 0;
  int files = 0, parts = 0;
};
class Cache {
 public:
  // `dir` = <data>/server_replays (created on first write). caps: bytes of whole files, number of whole files; a partial
  // download counts against the bytes cap.
  Cache(std::string dir, uint64_t cap_bytes, int cap_files);
  std::string path_of(const std::string& id) const;         // "" for an invalid id
  std::string part_path_of(const std::string& id) const;
  bool has(const std::string& id) const;                    // a whole, checked file of this id is stored
  uint64_t partial_size(const std::string& id) const;       // bytes of an unfinished download (0 = none)
  // Append the bytes at `offset` to the partial file: offset must equal its size (0 starts it anew). False + *why otherwise
  // (a wrong offset, a file over kFileMax, no id, a disk error). Evicts the oldest whole files first when the cap needs it.
  bool append(const std::string& id, uint64_t offset, const std::vector<uint8_t>& data, std::string* why);
  // The partial file is complete: check it (check_file with the id, trailer, sha256 == `sha256` the server announced), rename it
  // to its final name and evict the oldest others beyond the caps. False + *why: the partial file is removed.
  bool finish(const std::string& id, const std::string& sha256, FileHead* head, std::string* why);
  void drop_partial(const std::string& id);
  void remove(const std::string& id);
  // [G-SUNUCU-NOKTA] the match's round points beside its file: <id>.b5p, a partial download <id>.b5q. They count in the
  // bytes cap and leave with their file (eviction, remove); a points file without its replay goes at the next eviction.
  std::string points_path_of(const std::string& id) const;
  std::string points_part_path_of(const std::string& id) const;
  bool has_points(const std::string& id) const;
  uint64_t points_partial_size(const std::string& id) const;
  // at most this many bytes of points are taken (half the cache: the replay and its points must both fit)
  uint64_t points_cap() const { return std::min<uint64_t>(kPointsMax, cap_bytes_ / 2); }
  bool append_points(const std::string& id, uint64_t offset, const std::vector<uint8_t>& data, std::string* why);
  // The partial points are complete: the announced hash, parse_points with the id; renamed to <id>.b5p. False: removed.
  bool finish_points(const std::string& id, const std::string& sha256, Points* out, std::string* why);
  void drop_points(const std::string& id);
  // the stored points of `id`, parsed and checked (false: none, or a bad file, which is removed)
  bool read_points(const std::string& id, Points* out, std::vector<uint8_t>* bytes) const;
  // [G-ONE-CIKAN-2] the match's talk markers beside its file: <id>.b5t (small: written whole, never partial). Counted in the
  // bytes cap and gone with their file, as the points.
  std::string talk_path_of(const std::string& id) const;
  bool has_talk(const std::string& id) const;
  // the whole download: its last 32 bytes == the announced hash, parse_talk with the id; written as <id>.b5t (false: nothing kept)
  bool store_talk(const std::string& id, const std::string& sha256, const std::vector<uint8_t>& bytes, Talk* out, std::string* why);
  bool read_talk(const std::string& id, Talk* out) const;   // false: none, or a bad file (removed)
  void drop_talk(const std::string& id);
  // Oldest-first (mtime) eviction of whole files until bytes <= cap and files <= cap_files; `keep` is never removed.
  void evict(const std::string& keep);
  // At start: partial downloads older than a day go, and the caps are enforced.
  void sweep(int64_t now_unix);
  CacheStats stats() const;
  void touch(const std::string& id) const;   // a played file is the newest

 private:
  std::string dir_;
  uint64_t cap_bytes_;
  int cap_files_;
};

}  // namespace blt2::app::srep
