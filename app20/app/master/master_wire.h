// app20/app/master/master_wire.h -- [3.7 X-MASTER] the app's wire code for the server list (the master server) and a password
// server (docs/v37/X-MASTER.md; byte-exact lines net/blt2-net/tests/golden/master_list.txt; server side net/blt2-net/src/master.rs and
// src/srv_password.rs).
//
// Pure functions, std + app/json.h + app/lobby_chan.h (SHA-256 / HMAC) + app/events/event_wire.h (text cleaning) only: every client builds
// it. The app holds no server or master address (PLAN 8.1; test_launcher.cpp no_server_address_in_the_source): the master is the typed
// internet server's host on kDefaultLobbyPort + 1, or an address the player typed for the list. Every field of a master's answer is
// hostile: counts are bounded before anything is allocated, names are cleaned again, an entry that breaks a bound is dropped (not the
// whole list), an IPv6 host is skipped (the app's lobby client is IPv4).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace blt2::app::master {

constexpr size_t kPageMax = 50;          // servers per page (master.rs PAGE_MAX)
constexpr size_t kPagesRead = 4;         // the most pages the app reads (200 servers)
constexpr size_t kNameMax = 32;          // characters (master.rs NAME_MAX)
constexpr size_t kVersionMax = 16;       // master.rs VERSION_MAX
constexpr uint32_t kPlayersMax = 8 * 64;
constexpr uint32_t kRoomsMax = 1000;
constexpr size_t kPasswordMax = 64;      // bytes (srv_password.rs PASSWORD_MAX)

// the codes a master / a password server answers with
constexpr const char* kCodeLocked = "SERVER_LOCKED";
constexpr const char* kCodeWrong = "SERVER_PASSWORD";
constexpr const char* kCodeRate = "SERVER_PASSWORD_RATE";
constexpr const char* kCodeListLimit = "LIST_LIMIT";
constexpr const char* kCodeNotServer = "NOT_A_SERVER";

struct Entry {
  std::string host;         // dotted IPv4
  int port = 0;
  std::string key;          // 64 lower-case hex: the server's lobby key (the master proved it)
  std::string name, version;
  int proto = 0;
  uint32_t players = 0, rooms = 0;
  bool password = false;
  std::string addr() const { return host + ":" + std::to_string(port); }
};
struct Page {
  std::vector<Entry> servers;
  uint32_t total = 0, page = 0, pages = 1;
  size_t skipped = 0;       // entries dropped (IPv6, a broken bound)
};

// ---- the requests: one JSON line each, no newline ----
std::string list_request(uint32_t page);
std::string challenge_request();
std::string prove_request(const std::array<uint8_t, 32>& proof);

// ---- the answers ----
// a `Servers` answer; false (why set) for anything else, an Error line included
bool parse_servers(const std::string& line, Page* out, std::string* why);
// a `PwNonce` answer: 16 bytes
bool parse_nonce(const std::string& line, std::array<uint8_t, 16>* out);
bool is_pw_ok(const std::string& line);
// the `code` of an Error line ("" = not an Error line or no code)
std::string error_code(const std::string& line);

// ---- the password (never sent; srv_password.rs) ----
// key = SHA-256("blt2-srvpw/1\0" | password bytes); proof = HMAC-SHA256(key, "blt2-srvpw/1 prove" | sid | nonce)
bool password_ok(const std::string& pw);   // 1..kPasswordMax bytes, no control character (the server's file rule)
std::array<uint8_t, 32> derive_key(const std::string& pw);
std::array<uint8_t, 32> proof_of(const std::array<uint8_t, 32>& key, const std::array<uint8_t, 16>& sid, const std::array<uint8_t, 16>& nonce);

// ---- where the list lives ----
// `override_addr` (the player's "Liste adresi", or BLT2_MASTER_SERVER) wins; else the internet server's host on `master_port`; "" = none
std::string master_addr(const std::string& internet_addr, const std::string& override_addr, int master_port);
// [XR-1] picking a row makes it the internet server, which would move the derived master to that row's host (no master runs there,
// and the cached list is keyed by the master). So when nothing is typed (`typed` = the player's "Liste adresi" or BLT2_MASTER_SERVER)
// and the derived master after the pick differs from `list_from` (the master the list came from), the pick keeps `list_from` as the
// typed master: the next visit asks the same list. Returns the address to store as the typed master, "" = leave it as it is.
std::string master_pin_on_pick(const std::string& list_from, const std::string& typed, const std::string& picked_addr, int master_port);
// sort for the board: reachable first by ping, then the rest by players (more first), then name
void sort_by_ping(std::vector<Entry>& v, std::vector<float>& ping_ms);

}  // namespace blt2::app::master
