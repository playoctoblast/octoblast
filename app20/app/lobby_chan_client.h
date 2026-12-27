// app20/app/lobby_chan_client.h -- SEC-2 (3.5): the app's side of the B2L/3 lobby channel (owner: SEC-2).
//
// One lobby request = one TCP connection, as before; the session from one handshake serves every later request to
// the same server (docs/v35/SEC-2_PROTOCOL.md §5). Which server key the client trusts (§6):
//   * a LAN address (loopback, 10/8, 172.16/12, 192.168/16, 169.254/16, 100.64/10): the host makes a key per run;
//     the client asks for it (KEYQ) once per run and keeps it in memory only. No card, no fingerprint (ruling 166
//     s48); an active attacker on the same LAN is the accepted limit;
//   * any other address: the key remembered for it (file lobby_servers.txt in the app's data folder), else the
//     pinned keys of lobby_pins.h, else trust on first use (KEYQ, remembered). A remembered key that no longer
//     matches is the "Sunucunun kimliği değişti" card; saving the address again (Kaydet) forgets it.
// No plaintext fallback, ever: a server that answers with JSON is a 3.1 server (the OldServer result).
#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "app/lobby_chan.h"
#include "app/net_sock.h"

namespace blt2::app {

// The texts a channel refusal reaches the app's cards with (an Error answer made by the client itself;
// problems.cpp problem_from_lobby_message maps them to ServerOld / ServerKeyChanged / ServerUnverified and
// server_reply_text gives them Turkish letters and English).
inline constexpr const char* kChanMsgOldServer = "Sunucu eski surumde; bu uygulamayla calismaz.";
inline constexpr const char* kChanMsgKeyChanged = "Sunucunun kimligi degisti.";
inline constexpr const char* kChanMsgUnverified = "Sunucu dogrulanamadi.";
// The room list row of a 3.1 server (its net_proto differs: the list draws "Farklı sürüm"). [3.7 T-CILA4] ruling 312: no version
// number; the English UI draws kChanOldServerRoomEn (app_state.cpp row_of, keyed on kChanOldServerRoomId).
inline constexpr const char* kChanOldServerRoom = "Eski sürüm sunucu";
inline constexpr const char* kChanOldServerRoomEn = "Old version server";
inline constexpr const char* kChanOldServerRoomId = "surum-3.1";

enum class ChanFail : uint8_t {
  None,
  Io,          // connect / send / receive failed (io says which)
  OldServer,   // the server answered with a JSON line: a 3.1 (plaintext) lobby
  KeyChanged,  // a remembered (first-use) key no longer matches
  Unverified,  // the server did not prove a pinned key, or its handshake / answer did not verify
  Busy,        // ERR BUSY (the server could not make a session)
  Refused,     // another ERR code (detail)
  BadAnswer,   // a malformed frame
};

struct ChanReply {
  bool ok = false;
  std::string json;              // the response JSON text (no newline)
  ChanFail fail = ChanFail::None;
  std::string detail;            // English/technical, for logs and "Ayrıntı"
  net::IoErr io;
  bool not_sent = true;          // the request itself never left (safe to retry)
  lchan::Sid sid{};              // [3.7 X-MASTER] the session the answer came in (ok only)
};

class LobbyChannelClient {
 public:
  LobbyChannelClient();
  // The file that remembers first-use keys ("" = memory only). Loaded at once.
  void set_trust_file(const std::string& path);
  // Tests: replace the pinned keys of lobby_pins.h; treat every address as an internet one (loopback test servers).
  void set_pins(std::vector<lchan::Key32> pins);
  void set_all_public_for_tests(bool on);
  // Forget what is remembered for an address ("ip:port", the resolved IPv4 and port); "" = every first-use key
  // (pinned addresses stay pinned).
  void forget(const std::string& addr);
  // One request (a JSON text) to `to`; total time at most about timeout_ms per attempt.
  ChanReply request(const net::V4& to, const std::string& json, int timeout_ms);
  // [3.7 X-MASTER] a password server (net/blt2-net/src/srv_password.rs): the key derived from the password the player gave for an
  // address ("ip:port"; app/master/master_wire.h derive_key; the password itself is never kept or sent). When an answer is Error
  // SERVER_LOCKED and a key is known, request() proves it on the same session (PwChallenge, PwProve) and sends the request again; a
  // wrong password comes back as the server's Error SERVER_PASSWORD / SERVER_PASSWORD_RATE answer. nullopt forgets the key.
  void set_password_key(const std::string& addr, std::optional<lchan::Key32> key);
  bool has_password_key(const std::string& addr) const;
  // [3.7 X-MASTER] the key a master listed for an internet address (the master proved it): trusted like a first use when nothing is
  // remembered for the address yet (a remembered key always wins; a LAN address keeps its per-run KEYQ). true = taken.
  bool learn(const std::string& addr, const lchan::Key32& key);
  // Tests and logs.
  enum class Trust : uint8_t { None, Pinned, FirstUse };
  std::optional<std::pair<Trust, lchan::Key32>> trusted(const std::string& addr) const;
  static bool is_lan_address(uint32_t ip_host_order);

 private:
  struct Remembered {
    Trust trust = Trust::None;
    lchan::Key32 key{};
  };
  struct PerServer {
    std::optional<lchan::Key32> run_key;           // LAN: the key fetched this run
    std::optional<lchan::ClientSession> session;   // the current session (its server_pub says for which key)
    size_t pin_try = 0;                            // the pinned key being tried
  };
  enum class Step : uint8_t { Done, Retry, Fail };
  Step attempt(const net::V4& to, const std::string& json, int timeout_ms, ChanReply* out, bool last_try);
  ChanReply request_once(const net::V4& to, const std::string& json, int timeout_ms);
  void load_locked();
  void save_locked() const;

  mutable std::mutex mu_;
  std::string trust_file_;
  std::vector<lchan::Key32> pins_;
  bool all_public_ = false;
  std::map<std::string, Remembered> remembered_;
  std::map<std::string, PerServer> servers_;
  std::map<std::string, lchan::Key32> pw_keys_;   // [3.7 X-MASTER]
};

// The process-wide client (lobby_client.cpp's TCP lobby client uses it).
LobbyChannelClient& lobby_channel();
void lobby_trust_set_file(const std::string& path);
void lobby_trust_forget(const std::string& addr);

}  // namespace blt2::app
