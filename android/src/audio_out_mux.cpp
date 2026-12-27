// android/src/audio_out_mux.cpp -- see audio_out_mux.h (AND-SES-1).
#include "audio_out_mux.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <system_error>
#include <thread>

namespace octo_audio {

namespace {
uint64_t steady_ms() {
  using namespace std::chrono;
  return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
constexpr uint64_t kRetryMinMs = 1000, kRetryMaxMs = 5000;
constexpr uint64_t kOpenFastFailMs = 250;   // a real open failed this recently: a client open fails without a new try
constexpr uint64_t kStatsEveryMs = 10000;
constexpr int kMaxPullsPerRender = 16;
}  // namespace

// [3.7 Q-ARKAPLAN] SDL_CloseAudioDevice waits for SDL's audio thread without a limit, and that thread waits without a limit for the
// system to finish a buffer. The device is given back before the system can stop it (set_hidden), so this limit is the second line:
// whatever else silences the audio system, no session end and no quit hangs on it (the Switch has the same, sdl_audio_guard.h).
struct OutputMux::CloseJob {
  std::mutex m;
  std::condition_variable cv;
  bool done = false;
};

void OutputMux::close_real_locked() {
  const uint32_t id = real_;
  real_ = 0;
  real_running_ = false;
  if (id == 0) return;
  auto job = std::make_shared<CloseJob>();
  try {
    std::thread([job, id, port = &port_] {
      port->close(id);
      std::lock_guard<std::mutex> l(job->m);
      job->done = true;
      job->cv.notify_all();
    }).detach();
  } catch (const std::system_error&) {   // no thread to be had: the device is left open rather than waited for
    stuck_ = job;
    port_.log("shared output: the device could not be closed (no thread)");
    return;
  }
  std::unique_lock<std::mutex> l(job->m);
  if (job->cv.wait_for(l, std::chrono::milliseconds(kCloseMaxMs), [&] { return job->done; })) return;
  l.unlock();
  stuck_ = job;
  port_.log("shared output: the device did not close within " + std::to_string(kCloseMaxMs) +
            " ms (the audio system does not answer); the app goes on without sound until it does");
}

bool OutputMux::stuck_locked() {
  if (!stuck_) return false;
  {
    std::lock_guard<std::mutex> l(stuck_->m);
    if (!stuck_->done) return true;
  }
  stuck_.reset();
  port_.log("shared output: the late close is through");
  return false;
}

bool OutputMux::close_stuck() const {
  std::lock_guard<std::mutex> d(dev_mu_);
  if (!stuck_) return false;
  std::lock_guard<std::mutex> l(stuck_->m);
  return !stuck_->done;
}

OutputMux::~OutputMux() {
  std::vector<uint32_t> ids;
  {
    std::lock_guard<std::mutex> g(reg_mu_);
    for (const auto& c : clients_) ids.push_back(c->id);
  }
  for (uint32_t id : ids) close(id);
  std::lock_guard<std::mutex> d(dev_mu_);
  close_real_locked();
}

std::shared_ptr<OutputMux::Client> OutputMux::find(uint32_t id) const {
  std::lock_guard<std::mutex> g(reg_mu_);
  for (const auto& c : clients_) {
    if (c->id == id) return c;
  }
  return nullptr;
}

bool OutputMux::owns(uint32_t id) const { return find(id) != nullptr; }

void OutputMux::quiesce(bool final_stop) {
  {
    std::lock_guard<std::mutex> d(dev_mu_);   // serialises with service() / open() / update_running(): none is inside SDL after this
    stopped_.store(true);
    if (final_stop) final_.store(true);
    close_real_locked();   // the ONE place that closes the real device while the app runs down (SDL_AudioQuit would otherwise do it)
  }
  if (final_stop) {   // clients detached: a callback of theirs never runs again, a later close / pause of their ids is a no-op
    {
      std::lock_guard<std::mutex> g(reg_mu_);
      clients_.clear();
    }
    std::lock_guard<std::mutex> r(render_mu_);   // a render that had taken a client has finished
  }
  port_.log(final_stop ? "shared output: stopped for the app's exit (the device is closed here, before SDL quits)"
                       : "shared output: paused for an SDL audio subsystem quit");
}

void OutputMux::resume() {
  std::lock_guard<std::mutex> d(dev_mu_);
  if (final_.load() || !stopped_.load()) return;
  stopped_.store(false);
  next_try_ms_ = 0;
  retry_ms_ = kRetryMinMs;
  last_fail_ms_ = 0;
}

bool OutputMux::ensure_real_locked(std::string* err) {
  if (stopped_.load()) {
    if (err) *err = "octoblast: the shared audio output is stopped (the app is quitting)";
    return false;
  }
  if (real_ != 0 && !port_.alive(real_)) {   // lost since the last service() (or the audio subsystem was quit: SDL closed it)
    real_lost_.fetch_add(1);
    port_.log("shared output: the device was gone at an open; it is opened again");
    close_real_locked();
  }
  if (real_ != 0) return true;
  if (stuck_locked()) {   // [3.7 Q-ARKAPLAN] SDL still holds the old one
    if (err) *err = "octoblast: the audio system has not given the last output device back yet";
    return false;
  }
  const uint64_t now = steady_ms();
  if (last_fail_ms_ != 0 && now - last_fail_ms_ < kOpenFastFailMs) {
    if (err) *err = "octoblast: the shared audio output could not be opened a moment ago; it is tried again shortly";
    return false;
  }
  std::string e;
  real_ = port_.open(&OutputMux::real_cb, this, &e);
  if (real_ == 0) {
    const uint64_t n = real_open_fails_.fetch_add(1) + 1;
    last_fail_ms_ = now;
    next_try_ms_ = now + retry_ms_;
    retry_ms_ = std::min(retry_ms_ * 2, kRetryMaxMs);
    if (n <= 3 || n % 10 == 0)
      port_.log("shared output: open failed (" + e + "), try " + std::to_string(n) + "; it is tried again");
    if (err) *err = "octoblast: the shared audio output could not be opened: " + e;
    return false;
  }
  real_opens_.fetch_add(1);
  real_running_ = false;   // a fresh device is paused (SDL); update_running() starts it when a client plays
  retry_ms_ = kRetryMinMs;
  next_try_ms_ = 0;
  last_fail_ms_ = 0;
  return true;
}

uint32_t OutputMux::open(const ClientSpec& s, std::string* err) {
  if (s.cb == nullptr || s.freq <= 0 || s.samples <= 0 || s.channels != kOutChannels) {
    client_open_fails_.fetch_add(1);
    if (err) *err = "octoblast: the shared audio output takes stereo int16 devices with a callback";
    return 0;
  }
  std::unique_lock<std::mutex> d(dev_mu_);
  // [3.7 Q-ARKAPLAN] hidden: the client is taken, the device comes when the app is back (service())
  if ((stopped_.load() || !hidden_.load()) && !ensure_real_locked(err)) {
    client_open_fails_.fetch_add(1);
    return 0;
  }
  auto c = std::make_shared<Client>();
  c->spec = s;
  c->conv = port_.converter(s.freq);
  if (!c->conv) {
    client_open_fails_.fetch_add(1);
    if (err) *err = "octoblast: no rate converter for the shared audio output";
    return 0;
  }
  c->pull.assign(size_t(s.samples) * kOutChannels, 0);
  c->mixbuf.assign(size_t(kOutSamples) * kOutChannels, 0);
  size_t n = 0;
  {
    std::lock_guard<std::mutex> g(reg_mu_);
    for (;;) {   // a free id (ids are never reused while open)
      const uint32_t id = next_id_;
      next_id_ = next_id_ >= 0x7FFFu ? kFirstClientId : next_id_ + 1;
      bool used = false;
      for (const auto& o : clients_) used = used || o->id == id;
      if (!used) {
        c->id = id;
        break;
      }
    }
    clients_.push_back(c);
    n = clients_.size();
  }
  d.unlock();
  client_opens_.fetch_add(1);
  char b[160];
  std::snprintf(b, sizeof b, "shared output: client %u (%s) opened (%d Hz, %d frames); %zu client(s) on the one device", c->id,
                s.role ? s.role : "other", s.freq, s.samples, n);
  port_.log(b);
  return c->id;
}

bool OutputMux::close(uint32_t id) {
  std::shared_ptr<Client> c;
  size_t n = 0;
  {
    std::lock_guard<std::mutex> g(reg_mu_);
    auto it = std::find_if(clients_.begin(), clients_.end(), [&](const std::shared_ptr<Client>& x) { return x->id == id; });
    if (it == clients_.end()) return false;
    c = *it;
    clients_.erase(it);
    n = clients_.size();
  }
  { std::lock_guard<std::mutex> r(render_mu_); }   // a render that took this client before the erase has finished
  update_running();
  char b[120];
  std::snprintf(b, sizeof b, "shared output: client %u closed; %zu client(s) left (the device stays open)", id, n);
  port_.log(b);
  return true;
}

bool OutputMux::pause(uint32_t id, bool paused) {
  const auto c = find(id);
  if (!c) return false;
  c->paused.store(paused);
  update_running();
  return true;
}

bool OutputMux::lock(uint32_t id) {
  const auto c = find(id);
  if (!c) return false;
  c->mu.lock();
  return true;
}

bool OutputMux::unlock(uint32_t id) {
  const auto c = find(id);
  if (!c) return false;
  c->mu.unlock();
  return true;
}

void OutputMux::update_running() {
  bool any = false;
  {
    std::lock_guard<std::mutex> g(reg_mu_);
    for (const auto& c : clients_) any = any || !c->paused.load();
  }
  std::lock_guard<std::mutex> d(dev_mu_);
  if (real_ == 0 || any == real_running_) return;
  port_.pause(real_, !any);   // runs only while a client plays: an idle app holds no audio hardware running
  real_running_ = any;
}

void OutputMux::real_cb(void* user, int16_t* out, uint32_t frames) { static_cast<OutputMux*>(user)->render(out, frames); }

void OutputMux::render(int16_t* out, uint32_t frames) {
  std::lock_guard<std::mutex> r(render_mu_);
  std::memset(out, 0, size_t(frames) * kOutChannels * sizeof(int16_t));
  std::shared_ptr<Client> run[8];
  size_t nrun = 0;
  {
    // newest client first: the session's game device opens after the voice room output (which lives for the whole room), so the
    // game's callback runs first in a render and marks "the game carries voice and menu sounds now" before the older own
    // devices ask; they stay silent from the very first buffer (no voice heard twice at the hand-over)
    std::lock_guard<std::mutex> g(reg_mu_);
    for (auto it = clients_.rbegin(); it != clients_.rend(); ++it) {
      if (nrun < 8 && !(*it)->paused.load()) run[nrun++] = *it;
    }
  }
  int audible_clients = 0;
  for (size_t k = 0; k < nrun; ++k) {
    Client& c = *run[k];
    uint32_t done = 0;
    bool audible = false;
    while (done < frames) {
      const uint32_t want = std::min<uint32_t>(frames - done, uint32_t(c.mixbuf.size() / kOutChannels));
      int pulls = 0;
      while (c.conv->available() < want && pulls++ < kMaxPullsPerRender) {
        {
          std::lock_guard<std::recursive_mutex> g(c.mu);
          c.spec.cb(c.spec.user, reinterpret_cast<uint8_t*>(c.pull.data()), int(c.pull.size() * sizeof(int16_t)));
        }
        c.calls.fetch_add(1, std::memory_order_relaxed);
        c.conv->put(c.pull.data(), uint32_t(c.spec.samples));
      }
      const uint32_t got = c.conv->get(c.mixbuf.data(), want);
      if (got == 0) break;
      int16_t* o = out + size_t(done) * kOutChannels;
      for (size_t i = 0; i < size_t(got) * kOutChannels; ++i) {
        const int v = int(o[i]) + int(c.mixbuf[i]);
        o[i] = int16_t(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
        audible = audible || c.mixbuf[i] != 0;
      }
      done += got;
      if (got < want) break;
    }
    c.frames.fetch_add(done, std::memory_order_relaxed);
    if (audible) {
      c.audible.fetch_add(done, std::memory_order_relaxed);
      ++audible_clients;
    }
  }
  if (audible_clients >= 2) together_.fetch_add(1, std::memory_order_relaxed);
  renders_.fetch_add(1, std::memory_order_relaxed);
}

void OutputMux::service(uint64_t now_ms) {
  bool reopened = false;
  bool have_clients = false;
  {
    std::lock_guard<std::mutex> g(reg_mu_);
    have_clients = !clients_.empty();
  }
  {
    std::lock_guard<std::mutex> d(dev_mu_);
    if (stopped_.load()) return;   // [3.5 AND-KAPANIS] the device is closed for SDL's quit: SDL's device is not touched from here
    const bool hidden = hidden_.load();
    if (hidden && real_ != 0) {   // [3.7 Q-ARKAPLAN]
      close_real_locked();
      port_.log("shared output: the app is hidden: the device is given back");
      next_try_ms_ = 0;   // back on screen: opened at once
      retry_ms_ = kRetryMinMs;
    }
    if (real_ != 0 && !port_.alive(real_)) {
      real_lost_.fetch_add(1);
      port_.log("shared output: the system lost the device; it is opened again");
      close_real_locked();
      next_try_ms_ = 0;
      retry_ms_ = kRetryMinMs;
    }
    if (!hidden && real_ == 0 && have_clients && steady_ms() >= next_try_ms_ && !stuck_locked()) {
      std::string e;
      if (ensure_real_locked(&e)) {
        reopened = true;
        port_.log("shared output: the device is open again; every client plays on it");
      }
    }
  }
  if (reopened) update_running();
  const uint64_t renders = renders_.load();
  if (have_clients && now_ms - stats_at_ms_ >= kStatsEveryMs && renders != stats_renders_) {   // only while the device plays
    stats_at_ms_ = now_ms;
    stats_renders_ = renders;
    port_.log(stats_line());
  }
}

MuxStats OutputMux::stats() const {
  MuxStats s;
  s.renders = renders_.load();
  s.real_opens = real_opens_.load();
  s.real_open_fails = real_open_fails_.load();
  s.real_lost = real_lost_.load();
  s.client_opens = client_opens_.load();
  s.client_open_fails = client_open_fails_.load();
  s.together = together_.load();
  {
    std::lock_guard<std::mutex> d(dev_mu_);
    s.real_open = real_ != 0;
    s.real_running = real_running_;
  }
  std::lock_guard<std::mutex> g(reg_mu_);
  for (const auto& c : clients_) {
    ClientInfo i;
    i.id = c->id;
    i.role = c->spec.role ? c->spec.role : "other";
    i.freq = c->spec.freq;
    i.samples = c->spec.samples;
    i.paused = c->paused.load();
    i.calls = c->calls.load();
    i.frames = c->frames.load();
    i.audible = c->audible.load();
    s.clients.push_back(i);
  }
  return s;
}

std::string OutputMux::stats_line() const {
  const MuxStats s = stats();
  char b[256];
  std::snprintf(b, sizeof b,
                "shared output: device %s%s, renders %llu, together %llu, opens %llu (failed %llu), device opens %llu (failed %llu, "
                "lost %llu); clients:",
                s.real_open ? "open" : "CLOSED", s.real_open ? (s.real_running ? " running" : " paused") : "",
                (unsigned long long)s.renders, (unsigned long long)s.together, (unsigned long long)s.client_opens,
                (unsigned long long)s.client_open_fails, (unsigned long long)s.real_opens, (unsigned long long)s.real_open_fails,
                (unsigned long long)s.real_lost);
  std::string line = b;
  for (const auto& c : s.clients) {
    std::snprintf(b, sizeof b, " [%u %s %d Hz %s calls %llu frames %llu audible %llu]", c.id, c.role, c.freq, c.paused ? "paused" : "playing",
                  (unsigned long long)c.calls, (unsigned long long)c.frames, (unsigned long long)c.audible);
    line += b;
  }
  if (s.clients.empty()) line += " none";
  return line;
}

}  // namespace octo_audio
