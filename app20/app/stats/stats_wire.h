// app20/app/stats/stats_wire.h -- [3.7 W-LIDER] the client's wire code for the internet server's leaderboard (rulings 328-331;
// docs/v37/W-LIDER.md; byte-exact lines net/blt2-net/tests/golden/lobby_stats.txt).
//
// Pure functions, std + app/json.h + app/events/event_wire.h (the server's text cleaning) only, no platform API: every client builds it.
// The leaderboard exists only on a dedicated (internet) server started with `--stats on`: the app sends these lines to its internet server
// only, and a StatsReport only to a room whose state carries `stats`. Every field of a server answer is hostile here: names and device
// labels are cleaned again on arrival, counts are bounded before anything is allocated, numbers are range-checked.
//
// The device's statistics key (32 hex, random once per installation, in the settings; never logged) is the only identity: the server keeps
// a one-way hash of it. No MAC address or other hardware identifier is ever read for it (ruling 328).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ui/ui_input.h"   // kStatsSeatCols, kStatsCols, kStatsColNames, kStatsSorts

namespace blt2::app::lider {

constexpr size_t kTopRows = 100;        // the most rows a StatsTable lists (stats_store.rs TOP_ROWS)
constexpr size_t kMineRows = 16;        // a device's own rows at most (ROWS_PER_DEV_MAX)
constexpr size_t kNameMax = 10;         // characters
constexpr size_t kLabelMax = 24;        // characters (STATS_LABEL_MAX)
constexpr uint64_t kValueMax = 1000000000ull;   // a stored number at most (stats_store.rs VALUE_MAX)

// a finished game's card as the UI wrote it (ui/stats_result.h stats_result_text: "W1 <game> <n> <rounds>" + n x kStatsSeatCols numbers)
struct Card {
  uint32_t game = 0;
  int n = 0;
  uint32_t rounds = 0;
  std::vector<std::array<uint32_t, kStatsSeatCols>> seats;
};
// strict: every bound of the server's check (lobby_stats.rs result_ok); false for anything else
bool parse_card(const std::string& text, Card* out);

bool key_valid(const std::string& k);   // 32 lower-case hex
// The device label (ruling 328): the platform, and the model where it is cheap ("Android Redmi A1"); cleaned, at most kLabelMax characters.
std::string device_label(const std::string& platform, const std::string& model);

// ---- the requests: one JSON line each, no newline; "" when a field breaks the format (nothing malformed is sent) ----
std::string report_request(const std::string& room_id, int slot, const std::optional<std::string>& token, const std::optional<bool>& on,
                           const Card& r);
std::string list_request(const std::string& sort, const std::string& key /* "" = none */);
std::string mine_request(const std::string& key, bool on, bool reset);

// ---- the answers ----
enum class Err : uint8_t { None, Off /* STATS_OFF, an older server (no code), a LAN server */, Bad, Limit, Busy, Other };
const char* code_of(Err e);
Err class_of(const std::string& code);
struct Row {
  uint32_t rank = 0;   // 0 = a hidden row of this device (not ranked)
  std::string name, device;
  bool guest = false, mine = false;
  std::array<uint64_t, kStatsCols> v{};   // kStatsColNames order (a column the server did not send reads 0)
};
struct Table {
  std::string sort;
  uint32_t total = 0;
  std::vector<Row> rows, mine;
};
Err parse_table(const std::string& line, Table* out, std::string* why);
Err parse_done(const std::string& line, bool* on, uint32_t* removed, std::string* why);
// the class of an Error line (None: not an Error)
Err error_class(const std::string& line);

}  // namespace blt2::app::lider
