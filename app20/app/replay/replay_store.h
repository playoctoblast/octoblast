// app20/app/replay/replay_store.h -- the replay folder: names, list, pin, prune, compatibility (task H). Owner: task H.
//
//   <DataDirs.root>/replays/YYYYMMDD-HHMMSS_<room-slug>.blt2rep        automatic (the newest `keep` AND within the disk cap
//                                                                      are kept, oldest deleted first: see Retention below;
//                                                                      the name sorts by evening and match order)
//   <DataDirs.root>/replays/kept/<same name>                           "Kaydet": kept for good, never pruned
//   <...>.blt2rep.part                                                 being recorded; a stale one (a crash) is renamed
//                                                                      to .blt2rep on the next list() and shows as partial
// File names are ASCII only: the room name is slugged with the Turkish letters folded (ç ğ ı İ ö ş ü -> c g i i o s u),
// so no path the app writes contains a non-ASCII byte of its own (the Windows 2.0.1 path bug; the data root itself may
// still be "Masaüstü", every path goes through std::filesystem::u8path).
//
// Threading: one store per app, used from the app thread. list() reads headers and walks chunk heads (no decompression
// except END), so it is cheap; full validation happens when a replay is opened for playback (Reader).
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/replay/replay_seam.h"
#include "ui/ui_input.h"

namespace blt2::replay {

// Against the running build: static_id first, then class_id; either differing is other_version ([E-FREEBIOS] other_bios
// was "same build, other BIOS": FreeBIOS only since 3.6, so it is no longer produced; the value stays for the UI enum).
// damaged = no readable header or no seed. A future format counts as other_version.
enum class ReplayCompat : uint8_t { Ok, OtherVersion, OtherBios, Damaged };
const char* to_string(ReplayCompat c);   // "ok" "other_version" "other_bios" "damaged"

struct ReplayInfo {
  std::string path;              // UTF-8, absolute or as given by the root
  std::string file_name;
  // header
  int64_t created_unix = 0;
  std::string room_name;
  std::string room_kind;         // "lan" | "internet" | "party"
  std::vector<ReplayPlayer> players;
  std::vector<int> local_slots;
  std::string app_version;
  int input_delay_L = -1;
  // END (zero when partial)
  uint32_t duration_ms = 0;
  uint64_t ticks = 0;
  uint16_t rounds = 0;
  bool clean = false;
  // file
  uint64_t size_bytes = 0;
  bool pinned = false;           // in kept/, or asked to be kept while it is still being recorded
  bool foreign = false;          // [v31 replaykeep] not ours: bytes present but no "BLT2RPL" magic; prune() never deletes it
  bool partial = false;          // no END chunk or a cut tail
  int seeds = 0;
  ReplayCompat compat = ReplayCompat::Damaged;
};

// [v31 replaykeep] How many automatic replays (one file per match) and how many MB they may take together. Measured sizes
// (docs/V31_REPLAYKEEP.md): ~1.5 MB per round, 3 to 12 MB per match, a 33 minute match ~25 MB; 50 x ~10 MB = ~0.5 GB
// typical, 2 GB covers 50 very long matches. The Switch keeps fewer: 20 matches, 512 MB of the SD card.
struct Retention {
  int keep_matches;
  uint64_t cap_mb;
};
constexpr Retention kDesktopRetention{50, 2000};
constexpr Retention kSwitchRetention{20, 512};
constexpr int kMaxKeepMatches = 1000;            // a settings-file override above this reads as "unset"
constexpr uint64_t kMaxCapMb = 100000;           // 100 GB
// The retention of a platform; the settings file may override it with "replay_keep_matches" (1..kMaxKeepMatches) and
// "replay_cap_mb" (50..kMaxCapMb). 0 or out of range = the platform default.
Retention resolve_retention(bool is_switch, int keep_override, int cap_mb_override);

class ReplayStore {
 public:
  // `data_root` = DataDirs::root; the ids = IdentityProbe::static_id / id of the running build.
  ReplayStore(std::string data_root, std::string static_id, std::string class_id);
  // [v22-replay wire] the running build's ids after a change (a BIOS folder that appeared or went: a new class identity)
  void set_identity(std::string static_id, std::string class_id);
  // [REPLAY-SIMID] the running build's simulation identity (session::sim_identity_for; "" = none: every file keeps the
  // room-identity rule). A file that carries one is playable when its sim static and sim class are this build's, whatever
  // its room identity; a file without one (rev 1 and 2, before REPLAY-SIMID) keeps the room-identity rule.
  void set_sim_identity(std::string sim_static, std::string sim_class);
  // [3.7 P-ANALIZ] the (sim static, sim class) pairs of released older builds whose room / Party recordings this build plays too
  // (AppConfig::sim_older); a single-player file of theirs stays OtherVersion
  void set_sim_older(std::vector<std::pair<std::string, std::string>> older) { sim_older_ = std::move(older); }

  std::string dir() const;        // <root>/replays
  std::string kept_dir() const;   // <root>/replays/kept
  bool ensure_dirs(std::string* error = nullptr) const;

  // A free name for a new recording (the Recorder writes it + ".part").
  std::string new_path(int64_t created_unix, const std::string& room_name) const;

  // The file being recorded or played: list() hides it while it is a .part, prune() and remove() never touch it,
  // pin() on it is remembered and done by release() (a file being written or read is not moved).
  void set_active(const std::string& path);
  void release(const std::string& path);

  std::vector<ReplayInfo> list();     // newest first (created_unix, then name)
  bool pin(const std::string& path, std::string* error = nullptr);
  bool unpin(const std::string& path, std::string* error = nullptr);
  bool remove(const std::string& path, std::string* error = nullptr);
  // Deletes automatic replays beyond the newest `keep_auto`, then the oldest ones while the automatic ones together
  // (plus the files in use, which count but are never deleted) exceed `cap_mb` (decimal MB; the newest automatic one
  // always stays). Never pinned ones (kept/), never an active (recording / playing) one, never a foreign file (no
  // BLT2RPL magic) and nothing that is not a .blt2rep / stale .part in this folder. Partial and damaged replays that
  // carry the magic (or are empty: a crash leftover) are ordinary automatic ones and age out by the same count and size
  // rules ([REPLAY-IDX]: never deleted just for being damaged; the board asks the player). Returns how many it deleted;
  // `deleted` (optional) gets their paths (oldest last).
  int prune(int keep_auto = kDesktopRetention.keep_matches, uint64_t cap_mb = kDesktopRetention.cap_mb,
            std::vector<std::string>* deleted = nullptr);

  ReplayCompat compat_for(const ReplayHeader& h) const;
  ReplayInfo info(const std::string& path) const;   // one file (list() uses it)

  // Recording needs 50 MB free; below that `reason` says why (Turkish + English).
  static constexpr uint64_t kMinFreeBytes = 50ull * 1000 * 1000;
  static bool can_record(uint64_t free_bytes, UiText* reason = nullptr);
  uint64_t free_bytes() const;        // on the volume of dir(); 0 when unknown

 private:
  std::string root_, static_id_, class_id_;
  std::string sim_static_, sim_class_;   // [REPLAY-SIMID] "" = this build has none
  std::vector<std::pair<std::string, std::string>> sim_older_;   // [3.7 P-ANALIZ]
  std::set<std::string> active_;
  std::set<std::string> pending_pin_;
};

// The ASCII slug of a room name: Turkish letters folded, lower case, [a-z0-9-], <= 40 characters, "mac" when empty.
std::string slug(const std::string& room_name);
// "YYYYMMDD-HHMMSS_<slug>.blt2rep" at local time (tz_offset_s = seconds east of UTC).
std::string file_name_for(int64_t unix, const std::string& room_name, int tz_offset_s);
int local_tz_offset(int64_t unix);
// "21 Eki 23:40" / "21 Oct 23:40" at local time, or at an explicit offset (tests).
std::string when_text(int64_t unix, Lang lang);
std::string when_text(int64_t unix, Lang lang, int tz_offset_s);
// "12:34" (minutes:seconds; "1:02:03" from an hour up)
std::string duration_text(uint32_t duration_ms);

}  // namespace blt2::replay
