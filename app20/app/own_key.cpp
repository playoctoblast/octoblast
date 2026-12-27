// app20/app/own_key.cpp -- see own_key.h ([3.7 Z-ANAHTAR]).
#include "app/own_key.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <thread>

#include "app/json.h"
#include "app/lobby_chan.h"

namespace blt2::app {

namespace fs = std::filesystem;
namespace sp = blt2::replay::spiker;
using Kept = OwnKeyHost::Kept;

namespace {

void wipe(std::string* s) {   // best effort: the bytes this string holds
  volatile char* p = s->empty() ? nullptr : &(*s)[0];
  for (size_t i = 0; i < s->size(); ++i) p[i] = 0;
  s->clear();
}
struct Secret {               // a key on a worker's stack
  std::string s;
  ~Secret() { wipe(&s); }
};
std::string tail_of(const std::string& key) { return key.size() > 4 ? key.substr(key.size() - 4) : std::string(); }

bool wait_for(double s, const std::atomic<bool>& cancel) {   // false: cancelled
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(s);
  while (!cancel.load() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  return !cancel.load();
}

// ── which matches cost a request already: <replay_spiker>/own_sent.json {"format", "sent": [["<content>", sends, "cut" | "done"], ...]} ──
constexpr const char* kSentFormat = "blt2-spiker-own 1";
constexpr size_t kSentMax = 1000;
struct Sent {
  int n = 0;
  bool cut = false;           // the last one was cut off by the player
};
class SentBook {
 public:
  explicit SentBook(const std::string& dir) : dir_(fs::u8path(dir)), path_(dir_ / "own_sent.json") {
    std::error_code ec;
    if (!fs::exists(path_, ec)) return;
    std::ifstream f(path_, std::ios::binary);
    const std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    json::Value v;
    if (!json::parse(t, v, nullptr) || v["format"].str_or("") != kSentFormat) {
      bad_ = true;
      return;
    }
    for (const json::Value& e : v["sent"].items())
      if (e.size() == 3) rows_.push_back({e.items()[0].str_or(""), Sent{int(e.items()[1].as_int(0)), e.items()[2].str_or("") == "cut"}});
  }
  bool bad() const { return bad_; }    // an unreadable book is not an empty one
  Sent get(const std::string& content) const {
    for (const auto& r : rows_)
      if (r.first == content) return r.second;
    return {};
  }
  bool put(const std::string& content, const Sent& s) {
    rows_.erase(std::remove_if(rows_.begin(), rows_.end(), [&](const auto& r) { return r.first == content; }), rows_.end());
    if (s.n > 0) rows_.emplace_back(content, s);
    if (rows_.size() > kSentMax) rows_.erase(rows_.begin());
    json::Value v = json::Value::object(), a = json::Value::array();
    for (const auto& r : rows_) {
      json::Value e = json::Value::array();
      e.push(r.first);
      e.push(r.second.n);
      e.push(r.second.cut ? "cut" : "done");
      a.push(std::move(e));
    }
    v.set("format", kSentFormat);
    v.set("sent", std::move(a));
    std::error_code ec;
    fs::create_directories(dir_, ec);
    const fs::path tmp = dir_ / "own_sent.json.tmp";
    bool good = false;
    {
      std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
      if (f) f << json::dump(v) << "\n";
      f.flush();
      good = bool(f);
    }
    if (good) fs::rename(tmp, path_, ec);
    return good && !ec;
  }

 private:
  fs::path dir_, path_;
  bool bad_ = false;
  std::vector<std::pair<std::string, Sent>> rows_;
};

}  // namespace

const char* to_string(OwnKeyWhy w) {
  switch (w) {
    case OwnKeyWhy::Ok: return "ok";
    case OwnKeyWhy::None: return "no_key";
    case OwnKeyWhy::Locked: return "locked";
    case OwnKeyWhy::BadKey: return "bad_key";
    case OwnKeyWhy::NoCredit: return "no_credit";
    case OwnKeyWhy::NotAllowed: return "not_allowed";
    case OwnKeyWhy::NoNet: return "no_net";
    case OwnKeyWhy::Cert: return "certificate";
    case OwnKeyWhy::Busy: return "busy";
    case OwnKeyWhy::Unusable: return "unusable";
    case OwnKeyWhy::Lost: return "lost";
    case OwnKeyWhy::Cancelled: return "cancelled";
    case OwnKeyWhy::Asked: return "asked_before";
  }
  return "?";
}

UiText own_key_says(OwnKeyWhy w) {   // [3.7 Z-ANAHTAR] PROPOSED texts
  switch (w) {
    case OwnKeyWhy::Locked:
      return {"Sistem kayıtlı anahtarı uygulamaya vermiyor (güncellemeden sonra olabilir). Anahtarı bir kez daha yapıştır.",
              "The system does not give the stored key to the app (this can happen after an update). Paste the key once more."};
    case OwnKeyWhy::BadKey: return {"Claude bu anahtarı kabul etmedi. Yanlış, silinmiş ya da süresi dolmuş olabilir.", "Claude did not accept this key. It may be wrong, deleted or expired."};
    case OwnKeyWhy::NoCredit: return {"Claude hesabında kredi yok ya da harcama sınırı dolmuş.", "The Claude account has no credit left, or its spending limit is reached."};
    case OwnKeyWhy::NotAllowed: return {"Bu anahtarın buna izni yok. Claude Console'da tek bir çalışma alanına bağlı bir anahtar oluştur.", "This key is not allowed to do this. In the Claude Console, create a key that belongs to one workspace."};
    case OwnKeyWhy::NoNet: return {"İnternet yok ya da Claude'a ulaşılamıyor.", "No internet, or Claude cannot be reached."};
    case OwnKeyWhy::Cert: return {"Claude'a güvenli bağlantı kurulamadı; anahtar gönderilmedi. Başka bir ağda dene.", "No secure connection to Claude; the key was not sent. Try another network."};
    case OwnKeyWhy::Busy: return {"Claude şu an cevap veremiyor. Biraz sonra dene.", "Claude cannot answer right now. Try again later."};
    case OwnKeyWhy::Unusable: return {"Claude bu maça kullanılabilir satır yazmadı.", "Claude wrote no usable line for this match."};
    case OwnKeyWhy::Lost: return {"Claude'un cevabı yolda kaldı.", "Claude's answer got lost on the way."};
    default: return {};
  }
}

namespace {
struct Said {                 // an error answer: type, code, message (small letters; looked at, never shown or logged)
  std::string type, code, msg;
};
Said said(const OwnKeyReply& r) {
  json::Value v;
  Said e;
  if (!json::parse(r.body, v, nullptr)) return e;
  e.type = v["error"]["type"].str_or("");
  e.code = v["error"]["details"]["error_code"].str_or("");
  e.msg = v["error"]["message"].str_or("");
  for (char& c : e.msg) c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
  return e;
}
}  // namespace

OwnKeyWhy own_key_why(const OwnKeyReply& r) {
  switch (r.kind) {
    case OwnKeyReply::Kind::Unsent: return OwnKeyWhy::NoNet;
    case OwnKeyReply::Kind::Cert: return OwnKeyWhy::Cert;
    case OwnKeyReply::Kind::Lost: return OwnKeyWhy::Lost;
    case OwnKeyReply::Kind::Cancelled: return OwnKeyWhy::Cancelled;
    case OwnKeyReply::Kind::Http: break;
  }
  if (r.status == 200) return OwnKeyWhy::Ok;
  const Said e = said(r);
  // no money at Claude's side: a 402, the spend cap's code, or a 400 / 403 / 429 that only its message tells apart (as the server's program does)
  bool money = r.status == 402 || e.code == "enforced_spend_limit_reached" || e.type == "billing_error";
  if (r.status == 400 || r.status == 403 || r.status == 429)
    for (const char* w : {"credit balance", "usage limit", "spend limit", "spending limit"}) money = money || e.msg.find(w) != std::string::npos;
  if (money) return OwnKeyWhy::NoCredit;
  if (r.status == 401) return OwnKeyWhy::BadKey;
  if (r.status == 400 || r.status == 403 || r.status == 404) return OwnKeyWhy::NotAllowed;
  return OwnKeyWhy::Busy;   // 429, 5xx, a redirect that nobody follows, anything new
}

bool own_key_form_ok(const std::string& key) {
  return key.size() >= 20 && key.size() <= 512 && key.compare(0, 7, "sk-ant-") == 0 && std::all_of(key.begin(), key.end(), [](char c) { return c > ' ' && c < 127; });
}

std::string own_key_scope(const std::string& app_dir_name, const std::string& config_dir) {
  if (config_dir.empty()) return app_dir_name;
  const auto h = lchan::sha256(config_dir);   // a test's app never sees the player's key, nor the player a test's
  return app_dir_name + " " + lchan::hex(h.data(), 8);
}

struct OwnKeyDesk::Shared {
  std::shared_ptr<OwnKeyHost> host;
  std::string scope;
  std::mutex store;                                       // one store call at a time
  std::shared_ptr<std::atomic<bool>> stop_check = std::make_shared<std::atomic<bool>>(false), stop_write = std::make_shared<std::atomic<bool>>(false);

  Kept load(std::string* key) {
    std::lock_guard<std::mutex> g(store);
    const Kept k = host->load(scope, key);
    if (k == Kept::Here && !own_key_form_ok(*key)) return wipe(key), Kept::Error;
    return k;
  }
};

OwnKeyDesk::OwnKeyDesk(std::shared_ptr<OwnKeyHost> host, std::string scope, Wire wire) : host_(std::move(host)), sh_(std::make_shared<Shared>()), wire_(std::move(wire)) {
  sh_->host = host_;
  sh_->scope = std::move(scope);
  ui_.available = true;
}

void OwnKeyDesk::fill(UiOwnKey* u) const { *u = ui_; }

void OwnKeyDesk::note(const UiText& t, bool good) {
  ui_.note = t;
  ui_.note_good = good;
}

void OwnKeyDesk::kept(Kept k, const std::string& tail) {
  looked_ = true;
  ui_.kept = k == Kept::Here ? OwnKeyKept::Here : k == Kept::Locked ? OwnKeyKept::Locked : OwnKeyKept::None;
  ui_.tail = k == Kept::Here ? tail : std::string();
}

void OwnKeyDesk::look() {
  if (ui_.busy) return;
  note({}, true);
  if (looked_ && ui_.kept == OwnKeyKept::Here) return;
  wire_.work([this, sh = sh_, post = wire_.post]() {
    Secret key;
    const Kept k = sh->load(&key.s);
    const std::string tail = tail_of(key.s);
    post([this, k, tail]() {
      if (ui_.busy) return;                               // a save came first: its answer counts
      kept(k, tail);
      if (k == Kept::Locked) note(own_key_says(OwnKeyWhy::Locked), false);
      wire_.event("look", std::string(",\"kept\":") + (k == Kept::Here ? "true" : "false") + ",\"locked\":" + (k == Kept::Locked ? "true" : "false"));
    });
  });
}

void OwnKeyDesk::paste() {
  if (ui_.busy) return;
  Secret t;
  t.s = host_->clipboard();
  if (t.s.find_first_not_of(" \t\r\n") == std::string::npos)
    return note({"Panoda yazı yok. Önce anahtarı kopyala.", "Nothing to paste. Copy the key first."}, false);
  save(t.s);
}

void OwnKeyDesk::save(std::string typed) {
  if (ui_.busy) return wipe(&typed);
  auto key = std::make_shared<Secret>();
  const size_t a = typed.find_first_not_of(" \t\r\n"), b = typed.find_last_not_of(" \t\r\n");
  if (a != std::string::npos) key->s = typed.substr(a, b - a + 1);
  wipe(&typed);
  if (!own_key_form_ok(key->s)) {
    wire_.event("save", ",\"ok\":false,\"why\":\"form\"");
    return note({"Bu bir Claude anahtarına benzemiyor. Anahtar «sk-ant-» ile başlar.", "This does not look like a Claude key. A key starts with \"sk-ant-\"."}, false);
  }
  ui_.busy = true;
  note({}, true);
  wire_.work([this, sh = sh_, post = wire_.post, key]() {
    bool ok = false;
    {
      std::lock_guard<std::mutex> g(sh->store);
      ok = sh->host->save(sh->scope, key->s);
    }
    Secret back;
    ok = ok && sh->load(&back.s) == Kept::Here && back.s == key->s;   // what cannot be read again is not stored
    const std::string tail = tail_of(key->s);
    post([this, ok, tail]() {
      ui_.busy = false;
      if (ok) kept(Kept::Here, tail);
      else looked_ = false;
      note(ok ? UiText{"Anahtar kaydedildi. «Dene» çalışıp çalışmadığını söyler.", "The key is stored. \"Try it\" says whether it works."}
              : UiText{"Anahtar bu cihazda saklanamadı.", "The key could not be stored on this device."}, ok);
      wire_.event("save", std::string(",\"ok\":") + (ok ? "true" : "false"));
    });
  });
}

void OwnKeyDesk::erase() {
  if (ui_.busy) return;
  cancel();
  ui_.busy = true;
  wire_.work([this, sh = sh_, post = wire_.post]() {
    bool ok = false;
    Kept left = Kept::None;
    {
      std::lock_guard<std::mutex> g(sh->store);
      ok = sh->host->erase(sh->scope);
    }
    std::string tail;
    {
      Secret key;
      left = sh->load(&key.s);
      tail = tail_of(key.s);
    }
    ok = ok && left == Kept::None;
    post([this, ok, left, tail]() {
      ui_.busy = false;
      kept(left, tail);
      note(ok ? UiText{"Anahtar bu cihazdan silindi.", "The key was removed from this device."} : UiText{"Anahtar silinemedi.", "The key could not be removed."}, ok);
      wire_.event("erase", std::string(",\"ok\":") + (ok ? "true" : "false"));
    });
  });
}

// «Dene»: GET /v1/models/<the model of istem.json>. It says whether the key is accepted and may use the model, and costs nothing; whether there is
// credit only a paid request would tell
void OwnKeyDesk::check(bool in_match) {
  if (ui_.busy) return;
  if (in_match) return note({"Maç sürerken denenmez.", "Not while a match runs."}, false);
  ui_.busy = ui_.checking = true;
  note({}, true);
  sh_->stop_check->store(false);
  wire_.work([this, sh = sh_, post = wire_.post]() {
    OwnKeyWhy why = OwnKeyWhy::None;
    sp::Istem is;
    Secret key;
    const Kept k = sh->load(&key.s);
    if (k == Kept::Locked) why = OwnKeyWhy::Locked;
    if (k == Kept::Here && sp::read_istem(sh->host->istem(), &is))
      why = own_key_why(sh->host->call(OwnKeyAsk{"GET", "/v1/models/" + is.model(), {}, kOwnKeyCheckS}, key.s, *sh->stop_check));
    post([this, why, k]() {
      ui_.busy = ui_.checking = false;
      if (k != Kept::Here) kept(k, {});
      if (why == OwnKeyWhy::Ok) note({"Anahtar çalışıyor. Hesapta kredi olup olmadığı ilk maçta belli olur.", "The key works. Whether the account has credit shows with the first match."}, true);
      else note(own_key_says(why), false);
      wire_.event("check", std::string(",\"why\":\"") + to_string(why) + "\"");
    });
  });
}

void OwnKeyDesk::cancel() {
  sh_->stop_check->store(true);
  sh_->stop_write->store(true);
}

void OwnKeyDesk::write(Job job, std::function<void(Written)> done) {
  if (writing_ || job.list.empty() || job.content.empty() || job.dir.empty()) return done(Written{});
  writing_ = true;
  sh_->stop_write = std::make_shared<std::atomic<bool>>(false);
  auto j = std::make_shared<Job>(std::move(job));
  wire_.work([this, sh = sh_, stop = sh_->stop_write, post = wire_.post, j, done = std::move(done), scale = wait_scale]() {
    auto w = std::make_shared<Written>();
    int sends = 0;
    [&]() {
      Secret key;
      const Kept k = sh->load(&key.s);
      if (k != Kept::Here) return void(w->why = k == Kept::Locked ? OwnKeyWhy::Locked : OwnKeyWhy::None);
      sp::Istem is;
      if (!sp::read_istem(sh->host->istem(), &is)) return;
      SentBook book(j->dir);
      const Sent before = book.get(j->content);
      if (book.bad() || (before.n > 0 && (!before.cut || before.n >= kOwnKeySendsMax))) return void(w->why = OwnKeyWhy::Asked);
      const sp::Names names = sp::clean_names(j->names);
      std::random_device rd;
      const std::string style = is.styles[std::uniform_int_distribution<size_t>(0, is.styles.size() - 1)(rd)];
      const OwnKeyAsk ask{"POST", "/v1/messages", sp::request_body(is, sp::user_text(is, style, names, j->list)), kOwnKeyWriteS};
      // written down before a byte goes out: a crash or a kill in the middle leaves it as sent
      if (!book.put(j->content, Sent{before.n + 1, false})) return void(w->why = OwnKeyWhy::None);
      OwnKeyReply r;
      for (int at = 0;; ++at) {   // again only when nothing came of it for certain: no connection, or an error answer that says so
        r = sh->host->call(ask, key.s, *stop);
        if (r.kind != OwnKeyReply::Kind::Unsent && r.kind != OwnKeyReply::Kind::Cert) ++sends;
        const bool again = r.kind == OwnKeyReply::Kind::Unsent || (r.kind == OwnKeyReply::Kind::Http && (r.status == 500 || r.status == 503 || r.status == 529) && r.should_retry != "false" && said(r).type != "timeout_error");
        const double pause = std::max(at == 0 ? 2.0 : 6.0, std::strtod(r.retry_after.c_str(), nullptr));
        if (!again || at >= 2 || pause > 20.0) break;
        if (!wait_for(pause * scale, *stop)) {
          r.kind = OwnKeyReply::Kind::Cancelled;
          break;
        }
      }
      w->why = own_key_why(r);
      // (a time-out at Claude's side may have cost something)
      const bool free = r.kind == OwnKeyReply::Kind::Unsent || r.kind == OwnKeyReply::Kind::Cert ||
                        (r.kind == OwnKeyReply::Kind::Http && r.status != 200 && r.status != 504 && said(r).type != "timeout_error") ||
                        (r.kind == OwnKeyReply::Kind::Cancelled && sends == 0);
      if (free) book.put(j->content, before);             // no answer was made: the next film of this match may ask
      else if (r.kind == OwnKeyReply::Kind::Cancelled) book.put(j->content, Sent{before.n + 1, true});
      if (w->why != OwnKeyWhy::Ok) return;
      sp::Reading got = sp::read_message(is, style, names, j->list, r.body);
      if (got.lines.empty()) return void(w->why = OwnKeyWhy::Unusable);
      w->lines.style = style;
      w->lines.lines = std::move(got.lines);
    }();
    post([this, w, done, sends]() {
      writing_ = false;
      if (w->why == OwnKeyWhy::Locked) kept(Kept::Locked, {});
      wire_.event("write", std::string(",\"why\":\"") + to_string(w->why) + "\",\"sent\":" + std::to_string(sends) + ",\"lines\":" + std::to_string(w->lines.lines.size()));
      done(std::move(*w));
    });
  });
}

}  // namespace blt2::app
