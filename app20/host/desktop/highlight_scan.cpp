// app20/host/desktop/highlight_scan.cpp -- see highlight_scan.h ([3.6 G-ONE-CIKAN]).
#include "host/desktop/highlight_scan.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "app/replay/replay_io.h"

namespace blt2::host {

namespace {

// a non-negative integer field of a flat JSON text (the debug answers: no nesting before these keys)
bool json_uint(const std::string& j, const char* key, uint64_t* out) {
  const std::string k = std::string("\"") + key + "\":";
  const size_t p = j.find(k);
  if (p == std::string::npos) return false;
  const char* c = j.c_str() + p + k.size();
  if (*c < '0' || *c > '9') return false;
  *out = std::strtoull(c, nullptr, 10);
  return true;
}
bool json_true(const std::string& j, const char* key) { return j.find(std::string("\"") + key + "\":true") != std::string::npos; }

std::vector<replay::TalkMark> read_talk_file(const std::string& path) {
  std::vector<replay::TalkMark> v;
  std::ifstream f(path);
  unsigned long long e = 0, n = 0, m = 0;
  std::string line;
  while (std::getline(f, line)) {
    if (std::sscanf(line.c_str(), "%llu %llu %llu", &e, &n, &m) != 3 || m > 0xFF) continue;
    replay::TalkMark t{uint32_t(e), uint32_t(n), uint8_t(m)};
    if (!v.empty() && replay::hl::key_less({t.ds_epoch, t.n}, {v.back().ds_epoch, v.back().n})) continue;   // keys never go back
    v.push_back(t);
  }
  return v;
}

}  // namespace

std::unique_ptr<HighlightScan> HighlightScan::from_env(const session::SessionConfig& cfg) {
  const char* p = std::getenv("BLT2_HIGHLIGHTS_DUMP");
  if (p == nullptr || *p == '\0') return nullptr;
  std::unique_ptr<HighlightScan> h(new HighlightScan);
  h->path_ = p;
  if (const char* t = std::getenv("BLT2_HIGHLIGHTS_TALK"); t && *t) h->talk_path_ = t;
  h->src_ = cfg.replay_source;
  if (auto* r = dynamic_cast<replay::ReaderSource*>(cfg.replay_source.get())) {
    const std::string& path = r->path();
    const size_t slash = path.find_last_of("/\\");
    h->source_ = slash == std::string::npos ? path : path.substr(slash + 1);
  } else {
    h->source_ = "spectator";
  }
  std::fprintf(stderr, "[highlights] scan on (%s)\n", h->source_.c_str());
  return h;
}

void HighlightScan::step(session::EngineSession& s) {
  if (done_) return;
  ++steps_;
  replay::hl::Key at;
  bool known = false;
  uint64_t e = 0, n = 0;
  const std::string rj = s.debug_command("{\"cmd\":\"replay\"}");
  if (json_true(rj, "playing") && json_uint(rj, "epoch", &e) && json_uint(rj, "n", &n)) {
    known = true;
  } else {
    const std::string sj = s.debug_command("{\"cmd\":\"spect\"}");
    if (json_true(sj, "on") && json_uint(sj, "session", &e) && json_uint(sj, "last_n", &n)) known = true;
  }
  if (!known) return;
  at = replay::hl::Key{uint32_t(e), uint32_t(n)};
  UiKarne k;
  s.read_karne(k);
  det_.update(k, at);
  ++fed_;
  last_ = at;
  have_ = true;
}

void HighlightScan::finish() {
  if (done_) return;
  done_ = true;
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<replay::TalkMark> marks;
  if (!talk_path_.empty()) marks = read_talk_file(talk_path_);
  else if (auto* r = dynamic_cast<replay::ReaderSource*>(src_.get())) marks = r->talk();
  const std::vector<replay::hl::Event> ev = replay::hl::detect(det_.prims());
  const std::vector<replay::hl::TalkPeak> peaks = replay::hl::talk_peaks(marks, last_);
  const std::vector<replay::hl::Clip> clips = replay::hl::rank(ev, peaks, det_.rounds());
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::string j = replay::hl::to_json(det_, ev, peaks, clips, marks, source_);
  char tail[160];
  std::snprintf(tail, sizeof tail, ",\"steps\":%llu,\"fed\":%llu,\"rank_ms\":%.1f}", (unsigned long long)steps_, (unsigned long long)fed_, ms);
  j.pop_back();
  j += tail;
  if (FILE* f = std::fopen(path_.c_str(), "wb")) {
    std::fwrite(j.data(), 1, j.size(), f);
    std::fputc('\n', f);
    std::fclose(f);
  }
  const std::string txt = replay::hl::to_text(ev, peaks, clips);
  if (FILE* f = std::fopen((path_ + ".txt").c_str(), "wb")) {
    std::fwrite(txt.data(), 1, txt.size(), f);
    std::fclose(f);
  }
  std::fprintf(stderr, "[highlights] %zu events, %zu talk peaks, %zu clips (%llu steps, %llu fed, %zu talk marks) -> %s\n", ev.size(),
               peaks.size(), clips.size(), (unsigned long long)steps_, (unsigned long long)fed_, marks.size(), path_.c_str());
}

}  // namespace blt2::host
