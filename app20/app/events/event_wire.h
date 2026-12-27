// app20/app/events/event_wire.h -- [EVT-SRV] the client's wire code for the dedicated server's event calendar (ruling 164;
// protocol docs/v35/EVT-SRV.md §3; byte-exact lines net/blt2-net/tests/golden/lobby_events.txt, cleaning vectors
// net/blt2-net/tests/golden/events_clean.txt). No UI: EVT-UI builds the screens on top of this.
//
// Pure functions, std + app/json.h + app/utf8.h only, no platform API (every client builds it: Mac, Windows, Windows 7,
// Switch, PS4, Android, iOS). The calendar exists only on a dedicated (internet) server: an app sends these lines to its
// internet server address only, never to a LAN room's server (the C++ LAN server and the app's embedded LAN server do not
// know them; see the report §5). EVERY field of a server answer is hostile here:
//  * ids are 16 lower-case hex digits, tokens and answer keys 32; nothing else is accepted or sent;
//  * texts and names are cleaned with the server's own rule (clean_text / clean_name) before they are sent AND again when
//    they arrive, so no control character, bidi override or zero-width character reaches the screen;
//  * counts and times are range-checked before anything is allocated (at most kPageItems events, kAnswersMax answers each).
// The device keeps two secrets (EVT-UI stores them in its settings, never on the server and never in a log):
//  * its answer key (32 hex, random once per installation; secret_from_bytes over 16 random bytes);
//  * the owner token of each event it created (32 hex, from the CreateEvent answer): only with it can it edit or delete.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace blt2::app::evt {

// ---- protocol bounds (EVT-SRV.md §4; the server's net/blt2-net/src/event_store.rs) ----
constexpr size_t kTitleMax = 40;              // characters (Unicode scalar values) after cleaning; never empty
constexpr size_t kRoomMax = 32;               // may be empty
constexpr size_t kTextMax = 200;              // may be empty; one line
constexpr size_t kNameMax = 10;               // creator and answer names; never empty; no leading '['
constexpr size_t kPageItems = 6;              // events per ListEvents page
constexpr size_t kAnswersMax = 32;            // answers per event
constexpr uint32_t kEventsBound = 256;        // the most events a server can hold (--events-max bound)
constexpr int64_t kAheadSecs = 90 * 86400;    // a start time at most this far ahead of the server's clock ...
constexpr int64_t kPastSlackSecs = 300;       // ... and at most this far behind it
constexpr int64_t kKeepAfterSecs = 6 * 3600;  // an event stays listed until this long after its start

// ---- text cleaning: the server's rule, byte for byte (vectors: events_clean.txt) ----
std::string clean_text(const std::string& raw, size_t max);
std::string clean_name(const std::string& raw);
bool id_valid(const std::string& id);          // 16 lower-case hex
bool secret_valid(const std::string& s);       // 32 lower-case hex (owner token, answer key)
std::string secret_from_bytes(const uint8_t bytes[16]);   // 32 lower-case hex
// The start time the server will accept for a new event, by the server's clock (EventList.now_unix).
bool start_ok(int64_t start_unix, int64_t server_now);

// ---- the requests: one JSON line each, no newline; "" when a field breaks the format (nothing hostile is sent) ----
enum class Answer : uint8_t { Yes, No, None /* withdraw */, Maybe /* EVT-BELKI */ };
struct Draft {
  std::string title;
  int64_t start_unix = 0;     // UTC seconds
  std::string room, text;
  std::string name;           // this device's display name
};
// `maybe` (EVT-BELKI): this app knows the answer "belki"; the line then carries `"maybe":true` and the server answers with the same field
// (List.maybe) when it knows it too. Without it (false) the line is byte for byte the EVT-SRV line and an older or newer server leaves the
// "maybe" answers out of every answer.
std::string list_request(uint32_t page, const std::string& key /* "" = no key; else 32 hex: marks own answers */, bool maybe = false);
std::string create_request(const Draft& d);
std::string edit_request(const std::string& id, const std::string& token, const Draft& d);
std::string delete_request(const std::string& id, const std::string& token);
// Answer::Maybe needs `maybe` (the server refuses it otherwise); "" when it is asked without.
std::string answer_request(const std::string& id, const std::string& key, const std::string& name, Answer a, bool maybe = false);

// ---- the answers ----
enum class Err : uint8_t {
  None,
  Off,           // EVENT_OFF: this server has no calendar (also: an older server, or one that does not know the request)
  Bad,           // EVENT_BAD, or a line that breaks a bound: never retried
  Time,          // EVENT_TIME: the start is in the past or more than 90 days ahead
  NotFound,      // EVENT_NOT_FOUND: deleted, swept or never there
  Denied,        // EVENT_DENIED: not this device's event (wrong token)
  Full,          // EVENT_FULL: the calendar is full
  AnswersFull,   // EVENT_ANSWERS_FULL: this event's answer list is full
  Limit,         // EVENT_LIMIT: this connection created too many events (per day / at once)
  Busy,          // EVENT_BUSY: too many changes right now; wait a few seconds, ask again
  Other          // any other Error line or an unreadable line
};
struct AnswerEntry {
  std::string name;   // cleaned
  bool yes = false;
  bool maybe = false; // EVT-BELKI: "belki" (yes false, maybe true); both false = "gelemiyorum"
  bool me = false;    // the key of the request's own answer
};
struct Event {
  std::string id;              // 16 hex
  std::string title, room, text, creator;   // cleaned
  int64_t start_unix = 0, created_unix = 0;
  uint32_t rev = 0;
  std::vector<AnswerEntry> answers;   // in the order of the first answer
  int yes_count() const;
  int maybe_count() const;
  int no_count() const;
};
struct List {
  std::vector<Event> items;
  uint32_t page = 0;
  bool more = false;
  uint32_t total = 0;
  int64_t now_unix = 0;        // the server's clock
  bool maybe = false;          // EVT-BELKI: this server knows "belki" (it said so because the request did)
};
// Err::None + the typed answer, or the error class (+ *why: a short English reason for the log, never shown).
Err parse_list(const std::string& line, uint32_t want_page, List* out, std::string* why);
// EventSaved (CreateEvent: *token = the owner token, 32 hex; Edit/Answer: *token = ""); token may be null.
Err parse_saved(const std::string& line, Event* out, std::string* token, std::string* why);
Err parse_deleted(const std::string& line, const std::string& want_id, std::string* why);
// The Error line's class only (a line that is not an Error line: None).
Err error_class(const std::string& line);
// The EVENT_* code of a class ("" for None / Other), and the class of a code.
const char* code_of(Err e);
Err class_of(const std::string& code);

}  // namespace blt2::app::evt
