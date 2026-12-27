// app20/host/switch/voice_capture_owner.cpp -- see voice_capture_owner.h.
#include "voice_capture_owner.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace blt2::switch_host::voice_cap {

const char* mic_kind_name(MicKind k) {
  switch (k) {
    case MicKind::Unknown: return "unknown";
    case MicKind::Usb: return "usb";
    case MicKind::Headset: return "headset";
    case MicKind::Other: return "other";
    case MicKind::None: return "none";
  }
  return "?";
}

namespace {
std::string lower(const std::string& s) {
  std::string r = s;
  for (char& c : r) c = char(std::tolower(static_cast<unsigned char>(c)));
  return r;
}
}  // namespace

MicKind kind_of_name(const std::string& name) {
  const std::string l = lower(name);
  if (l.find("uac") != std::string::npos || l.find("usb") != std::string::npos) return MicKind::Usb;
  if (l.find("headset") != std::string::npos) return MicKind::Headset;   // "BuiltInHeadset": the 3.5 mm jack
  return MicKind::Other;
}

std::vector<std::string> candidates(const std::vector<std::string>& names) {
  std::vector<std::string> r;
  for (const std::string& n : names) {
    if (!n.empty() && kind_of_name(n) == MicKind::Usb && std::find(r.begin(), r.end(), n) == r.end()) r.push_back(n);
  }
  for (const std::string& n : names) {
    if (!n.empty() && std::find(r.begin(), r.end(), n) == r.end()) r.push_back(n);
  }
  return r;
}

MicKind kind_of_list(const std::vector<std::string>& names) {
  bool any = false, headset = false;
  for (const std::string& n : names) {
    if (n.empty()) continue;
    any = true;
    const MicKind k = kind_of_name(n);
    if (k == MicKind::Usb) return MicKind::Usb;
    if (k == MicKind::Headset) headset = true;
  }
  if (!any) return MicKind::None;
  return headset ? MicKind::Headset : MicKind::Other;
}

CaptureOwner::CaptureOwner(AudinApi& api, std::function<void(const int16_t*, size_t)> sink) : api_(api), sink_(std::move(sink)) {}

void CaptureOwner::set_want_open(bool on) {
  if (want_open_.exchange(on) != on) api_.wake();
}

void CaptureOwner::request_probe() {
  if (!want_probe_.exchange(true)) api_.wake();
}

void CaptureOwner::request_stop_at_resume() {
  want_resume_stop_.store(true);
  api_.wake();
}

void CaptureOwner::request_shutdown() {
  want_shutdown_.store(true);
  api_.wake();
}

CapState CaptureOwner::state() const {
  std::lock_guard<std::mutex> g(mu_);
  return st_;
}

std::array<bool, kSlots> CaptureOwner::slots_with_service() const { return with_service_; }

void CaptureOwner::run() {
  while (step()) {
  }
}

// ───────────────────────────────────────────── owner thread ─────────────────────────────────────────────

void CaptureOwner::do_list() {
  if (!mgr_tried_ || !mgr_ok_) {
    mgr_tried_ = true;
    const uint32_t rc = api_.mgr_open();
    mgr_ok_ = rc == 0;
    std::lock_guard<std::mutex> g(mu_);
    if (!mgr_ok_) {
      st_.last_rc = rc;
      st_.last_op = "audin:u";
      ++st_.errors;
    }
  }
  std::vector<std::string> names;
  uint32_t rc = 1;
  if (mgr_ok_) {
    // the filtered list when the system gives one with something in it (3.0.0+), else the full list
    rc = api_.list(true, &names);
    if (rc != 0 || names.empty()) {
      names.clear();
      rc = api_.list(false, &names);
    }
  }
  // a device that failed with every parameter set stays unusable only while it is listed (unplug, plug in = retry)
  unusable_.erase(std::remove_if(unusable_.begin(), unusable_.end(),
                                 [&](const std::string& u) { return std::find(names.begin(), names.end(), u) == names.end(); }),
                  unusable_.end());
  std::lock_guard<std::mutex> g(mu_);
  ++st_.probes;
  if (rc == 0) {
    st_.names = names;
    st_.listed = kind_of_list(names);
  } else {
    st_.last_rc = rc;
    st_.last_op = "list";
    ++st_.errors;
    st_.names.clear();
    st_.listed = MicKind::None;
  }
}

bool CaptureOwner::do_open() {
  do_list();
  std::vector<std::string> cands = candidates(state().names);
  cands.erase(std::remove_if(cands.begin(), cands.end(),
                             [&](const std::string& n) { return std::find(unusable_.begin(), unusable_.end(), n) != unusable_.end(); }),
              cands.end());
  struct Params {
    uint32_t rate, ch;
  };
  // libnx's own parameters first (48000, 0x20000), then plain ones; the spike's order
  static constexpr Params kTries[] = {{48000, 0x20000}, {48000, 2}, {48000, 1}, {0, 0}};
  uint32_t last_rc = 0;
  std::string last_op = cands.empty() ? "no input listed" : "";
  for (const std::string& name : cands) {
    bool any_ok = false;
    for (const Params& p : kTries) {
      DevInfo info;
      char op[160];
      std::snprintf(op, sizeof op, "open %s %u/0x%X", name.c_str(), unsigned(p.rate), unsigned(p.ch));
      const uint32_t rc = api_.open(name, p.rate, p.ch, &info);
      if (rc != 0) {
        last_rc = rc;
        last_op = op;
        continue;
      }
      any_ok = true;
      dev_open_ = true;
      // the device's 20 ms must fit a slot, in a format the converter reads
      const voice_pcm::Fmt fmt = voice_pcm::fmt_from_pcm(info.pcm_format);
      const size_t frames = std::max<size_t>(info.rate / 50u, 1);
      const size_t bytes = frames * info.channels * voice_pcm::fmt_bytes(fmt);
      if (!conv_.configure(info.rate, info.channels, fmt) || bytes == 0 || bytes > kSlotBytes) {
        last_rc = 0;
        last_op = std::string(op) + ": format not usable";
        api_.close();
        dev_open_ = false;
        continue;
      }
      slot_frames_ = frames;
      slot_data_bytes_ = bytes;
      out_.assign(conv_.max_out(frames) + 16, 0);
      bool ok = true;
      for (int s = 0; s < kSlots && ok; ++s) {
        const uint32_t arc = api_.append(s, slot_data_bytes_);
        if (arc == 0) {
          with_service_[size_t(s)] = true;
        } else {
          ok = false;
          last_rc = arc;
          last_op = "append";
        }
      }
      if (ok) {
        const uint32_t src = api_.start();
        if (src != 0) {
          ok = false;
          last_rc = src;
          last_op = "start";
        }
      }
      if (!ok) {   // close: the service lets go of what was appended; the slots are free again only after it
        api_.close();
        dev_open_ = false;
        with_service_.fill(false);
        continue;
      }
      const uint64_t now = api_.now_us();
      last_buf_us_ = now;
      last_signal_us_ = 0;
      zero_since_us_ = 0;
      have_failed_ = false;
      std::lock_guard<std::mutex> g(mu_);
      st_.open = true;
      st_.device = name;
      st_.info = info;
      st_.failed = false;
      st_.got_signal = false;
      st_.silent = false;
      st_.last_rc = 0;
      st_.last_op = op;
      ++st_.opens;
      return true;
    }
    if (!any_ok) unusable_.push_back(name);
  }
  have_failed_ = true;
  fail_us_ = api_.now_us();
  std::lock_guard<std::mutex> g(mu_);
  st_.failed = true;
  st_.last_rc = last_rc;
  st_.last_op = last_op;
  ++st_.errors;
  return false;
}

void CaptureOwner::do_close(const char* why) {
  if (!dev_open_) return;
  api_.stop();
  api_.close();   // the session is gone: the service holds no slot any more
  dev_open_ = false;
  with_service_.fill(false);
  std::lock_guard<std::mutex> g(mu_);
  st_.open = false;
  st_.silent = false;
  ++st_.closes;
  if (why && *why) st_.last_op = why;
}

void CaptureOwner::drain() {
  int rel[kSlots];
  size_t bytes[kSlots];
  int got = 0;
  const uint64_t now = api_.now_us();
  // bounded: a service that hands buffers straight back must not keep this thread spinning
  for (int round = 0; round < 2 * kSlots && dev_open_; ++round) {
    int n = 0;
    const uint32_t rc = api_.released(rel, bytes, kSlots, &n);
    if (rc != 0) {
      {
        std::lock_guard<std::mutex> g(mu_);
        st_.last_rc = rc;
        st_.last_op = "released";
        ++st_.errors;
      }
      do_close("released failed");
      have_failed_ = true;
      fail_us_ = now;
      std::lock_guard<std::mutex> g(mu_);
      st_.failed = true;
      return;
    }
    if (n <= 0) break;
    const size_t frame_bytes = size_t(conv_.channels()) * voice_pcm::fmt_bytes(conv_.fmt());
    for (int i = 0; i < n && i < kSlots; ++i) {
      const int s = rel[i];
      if (s < 0 || s >= kSlots || !with_service_[size_t(s)]) {   // not ours: never touch it
        std::lock_guard<std::mutex> g(mu_);
        ++st_.errors;
        continue;
      }
      with_service_[size_t(s)] = false;   // back with us: its memory is ours to read until it is appended again
      ++got;
      const size_t frames = frame_bytes ? std::min(bytes[i], slot_data_bytes_) / frame_bytes : 0;
      const size_t m = frames ? conv_.convert(api_.slot_data(s), frames, out_.data(), out_.size()) : 0;
      const bool zero = frames == 0 || conv_.last_all_zero();
      bool silent = false;
      if (!zero) {
        last_signal_us_ = now;
        zero_since_us_ = 0;
      } else {
        if (zero_since_us_ == 0) zero_since_us_ = now;
        silent = now - zero_since_us_ >= kSilentUs;
      }
      // exact zeros pass only while the device delivered a real sample in the last 2 s (an empty jack sends nothing)
      const bool pass = !zero || (last_signal_us_ != 0 && now - last_signal_us_ < kSilentUs);
      if (pass && m > 0 && sink_) sink_(out_.data(), m);
      const uint32_t arc = api_.append(s, slot_data_bytes_);
      if (arc == 0) with_service_[size_t(s)] = true;
      std::lock_guard<std::mutex> g(mu_);
      ++st_.buffers;
      if (pass) st_.samples_pushed += m;
      else ++st_.zero_buffers_dropped;
      if (!zero) st_.got_signal = true;
      st_.silent = silent;
      st_.level_db = conv_.channel_dbfs(0);
      if (arc != 0) {
        st_.last_rc = arc;
        st_.last_op = "append";
        ++st_.errors;
      }
    }
    last_buf_us_ = now;
  }
  if (got >= kSlots) {   // every slot was back with us at once: the service had nowhere to write (audio lost)
    std::lock_guard<std::mutex> g(mu_);
    ++st_.overruns;
  }
}

bool CaptureOwner::step() {
  if (done_.load()) return false;
  api_.wait(dev_open_ ? kWaitOpenUs : kWaitIdleUs);
  {
    // the owner's wait is at most 100 ms: a much later return means the process was suspended (HOME / sleep). What the
    // service captured before is stale: close and drop it here already, before the main thread's resume wish arrives.
    const uint64_t t = api_.now_us();
    if (last_step_us_ != 0 && t - last_step_us_ >= kSuspendGapUs && dev_open_) {
      want_resume_stop_.store(true);
      std::lock_guard<std::mutex> g(mu_);
      ++st_.suspends;
    }
    last_step_us_ = t;
  }
  if (want_shutdown_.load()) {
    do_close("shutdown");
    if (mgr_ok_) api_.mgr_close();
    mgr_ok_ = false;
    done_.store(true);
    return false;
  }
  if (want_resume_stop_.exchange(false)) {
    // HOME / sleep: whatever the service captured before the suspension is stale. Stop and close first (the slots come
    // back to the pool only after the close); a later wish reopens.
    do_close("resume");
    have_failed_ = false;
  }
  if (want_probe_.exchange(false) && !dev_open_) do_list();
  const bool want = want_open_.load();
  if (!want) {
    do_close("idle");
    have_failed_ = false;
    std::lock_guard<std::mutex> g(mu_);
    st_.failed = false;
  } else if (!dev_open_) {
    const uint64_t now = api_.now_us();
    if (!have_failed_ || now - fail_us_ >= kRetryUs) do_open();
  }
  if (dev_open_) {
    drain();
    const uint64_t now = api_.now_us();
    if (dev_open_ && now - last_buf_us_ >= kStallUs) {   // the stall rule: an unplug, or a UAC device that never answers
      do_close("stall");
      have_failed_ = true;
      fail_us_ = now;
      std::lock_guard<std::mutex> g(mu_);
      st_.failed = true;
      ++st_.stalls;
    }
  }
  return true;
}

}  // namespace blt2::switch_host::voice_cap
