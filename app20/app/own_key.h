// app20/app/own_key.h -- [3.7 Z-ANAHTAR] the player's own Claude key for the match commentator (rulings 455-457; docs/v37/Z-ANAHTAR.md).
//
// OwnKeyHost is what the system does: its safe store (macOS / iOS Keychain, Windows Credential Manager, Android Keystore), its own HTTPS, its
// clipboard. The address is the host's, not the app's: a release build knows https://api.anthropic.com alone (host/desktop/own_key_host.cpp).
// OwnKeyDesk is everything above it: what the page in Ayarlar shows and does, and the one request a match may cost.
//
// The key never leaves this file's workers: it is read from the store for one call and wiped. It is in no setting, no log line, no event, no error
// text; the page gets its last four characters. Nobody but Claude's address ever gets it, and the lines written with it stay on this device.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "app/replay/spiker_own.h"
#include "ui/ui_input.h"

namespace blt2::app {

struct OwnKeyAsk {
  std::string method, path, body;      // "GET" / "POST", "/v1/..."
  double timeout_s = 20;               // all of it
};
struct OwnKeyReply {
  enum class Kind : uint8_t {
    Http,        // a whole answer: status, body
    Lost,        // sent, or maybe sent, and no whole answer came: it may have cost something
    Unsent,      // no connection: not a byte of the request went out
    Cert,        // the system did not accept the other side's certificate: not a byte of the request went out
    Cancelled,   // *cancel became true
  } kind = Kind::Unsent;
  int status = 0;
  std::string body;
  std::string retry_after, should_retry;   // two response headers, "" = not there
};

class OwnKeyHost {
 public:
  enum class Kept : uint8_t { None, Here, Locked /* there, but the system does not give it to this copy of the app */, Error };
  virtual ~OwnKeyHost() = default;
  // the store; `scope` keeps apart the TEST app, the release and every test with a data folder of its own. Called on workers, one at a time
  virtual Kept load(const std::string& scope, std::string* key) = 0;
  virtual bool save(const std::string& scope, const std::string& key) = 0;
  virtual bool erase(const std::string& scope) = 0;
  virtual std::string clipboard() = 0;     // main thread, only when the player pressed «Yapıştır»
  // One HTTPS request with "Authorization: Bearer <key>". The system checks the certificate, no redirect is followed, nothing is sent twice.
  // Blocks (a worker); looks at `cancel` at least every 100 ms
  virtual OwnKeyReply call(const OwnKeyAsk& ask, const std::string& key, const std::atomic<bool>& cancel) = 0;
  virtual std::string istem() = 0;         // net/spiker/istem.json, as it is
};

enum class OwnKeyWhy : uint8_t { Ok, None, Locked, BadKey, NoCredit, NotAllowed, NoNet, Cert, Busy, Unusable, Lost, Cancelled, Asked };
const char* to_string(OwnKeyWhy w);        // for events: a word, never the key
UiText own_key_says(OwnKeyWhy w);          // for the player; empty for Ok, None, Cancelled, Asked
OwnKeyWhy own_key_why(const OwnKeyReply& r);     // what an answer that is no 200 means (Ok for a 200)
bool own_key_form_ok(const std::string& key);    // sk-ant-..., printable, no space, at most 512
std::string own_key_scope(const std::string& app_dir_name, const std::string& config_dir);   // config_dir "" = the player's own app

constexpr double kOwnKeyCheckS = 20, kOwnKeyWriteS = 240;
constexpr int kOwnKeySendsMax = 2;         // of one match, ever; the second only when the first was cut off by the player himself

class OwnKeyDesk {
 public:
  struct Wire {                            // the app's workers and its main thread
    std::function<void(std::function<void()>)> work, post;
    std::function<void(const char* step, const std::string& more)> event;   // more: ",\"k\":v" (numbers and words)
  };
  OwnKeyDesk(std::shared_ptr<OwnKeyHost> host, std::string scope, Wire wire);   // `host` is never null

  // the page (main thread)
  void look();                             // the page was opened: is a key there?
  void paste();
  void save(std::string key);
  void check(bool in_match);
  void erase();
  void fill(UiOwnKey* u) const;

  // the film (main thread). At most one request for a match (`content` = the replay file's SHA-256, `dir` = where its lines are kept), and none when one
  // was sent before. `done` comes on the main thread, also after cancel()
  struct Job {
    std::string content, dir;
    std::vector<replay::spiker::Moment> list;
    replay::spiker::Names names;
  };
  struct Written {
    OwnKeyWhy why = OwnKeyWhy::None;
    replay::spiker::Lines lines;           // Ok
  };
  void write(Job job, std::function<void(Written)> done);
  bool writing() const { return writing_; }
  void cancel();                           // the film was cancelled, a match starts, the app closes

  double wait_scale = 1;                   // tests: the pauses before a second try

 private:
  struct Shared;                           // what the workers use; lives as long as one of them does
  std::shared_ptr<OwnKeyHost> host_;
  std::shared_ptr<Shared> sh_;
  Wire wire_;
  UiOwnKey ui_;
  bool looked_ = false, writing_ = false;
  void note(const UiText& t, bool good);
  void kept(OwnKeyHost::Kept k, const std::string& tail);
};

}  // namespace blt2::app
