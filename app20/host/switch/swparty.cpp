// app20/host/switch/swparty.cpp -- [v3.1 SWPARTY] the Switch online party's portable host part (swparty.h).
#include "swparty.h"

#include <cstdio>

namespace blt2::switch_host::swparty {

const char* npad_name(int i) {
  static const char* const kNames[kNpadCount] = {"No1", "No2", "No3", "No4", "No5", "No6", "No7", "No8", "Handheld"};
  return (i >= 0 && i < kNpadCount) ? kNames[i] : "?";
}

bool handheld_merge(const NpadSnapshot& s) { return s.e[0].connected && s.e[kNpadHandheld].connected; }

int connected_count(const NpadSnapshot& s) {
  int n = 0;
  for (const NpadEntry& x : s.e) n += x.connected ? 1 : 0;
  return n;
}

std::string npad_line(const NpadSnapshot& s, const char* why) {
  char buf[96];
  std::snprintf(buf, sizeof buf, "[swparty][npad] %s connected=%d merge=%d", why ? why : "?", connected_count(s),
                handheld_merge(s) ? 1 : 0);
  std::string out = buf;
  for (int i = 0; i < kNpadCount; ++i) {
    const NpadEntry& x = s.e[size_t(i)];
    const bool always = i == 0 || i == kNpadHandheld;
    if (!always && x.style == 0 && x.device == 0 && !x.connected) continue;
    std::snprintf(buf, sizeof buf, " %s style=0x%x dev=0x%x conn=%d", npad_name(i), unsigned(x.style), unsigned(x.device),
                  x.connected ? 1 : 0);
    out += buf;
  }
  out += '\n';
  return out;
}

bool NpadWatch::update(const NpadSnapshot& s, std::string* line) {
  if (seen_ && s == last_) return false;
  const char* why = seen_ ? "change" : "start";
  if (seen_) ++changes_;
  seen_ = true;
  last_ = s;
  if (line) *line = npad_line(s, why);
  return true;
}

std::string pump_line(double ms, const char* screen, bool session, const char* focus, int total) {
  char buf[160];
  std::snprintf(buf, sizeof buf, "[swparty][pump] blocked %.0f ms (screen=%s session=%d focus=%s total=%d)\n", ms,
                screen ? screen : "?", session ? 1 : 0, focus ? focus : "?", total);
  return buf;
}

}  // namespace blt2::switch_host::swparty
