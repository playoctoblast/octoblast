// app20/host/switch/ldn/ldn_api.cpp -- see ldn_api.h.
#include "ldn_api.h"

#include <cstdio>

namespace blt2::switch_host::ldn {

const char* state_name(State s) {
  static const char* const n[] = {"None", "Initialized", "AccessPoint", "AccessPointCreated", "Station",
                                  "StationConnected", "Error"};
  const int i = static_cast<int>(s);
  return i >= 0 && i <= 6 ? n[i] : "?";
}

const char* reason_name(Reason r) {
  static const char* const n[] = {"None", "DisconnectedByUser", "DisconnectedBySystem", "DestroyedByUser",
                                  "DestroyedBySystem", "Rejected", "SignalLost"};
  const int i = static_cast<int>(r);
  return i >= 0 && i <= 6 ? n[i] : "?";
}

std::string rc_text(Rc rc) {
  if (rc == 0) return "ok";
  char b[16];
  std::snprintf(b, sizeof b, "%04u-%04u", 2000u + (rc & 0x1FFu), (rc >> 9) & 0x1FFFu);
  return b;
}

std::string ip_str(uint32_t ip) {
  char b[16];
  std::snprintf(b, sizeof b, "%u.%u.%u.%u", (ip >> 24) & 255u, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u);
  return b;
}

bool parse_ip(const std::string& s, uint32_t* ip) {
  unsigned a = 0, b = 0, c = 0, d = 0;
  char tail = 0;
  if (std::sscanf(s.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return false;
  if (a > 255 || b > 255 || c > 255 || d > 255) return false;
  if (ip) *ip = (a << 24) | (b << 16) | (c << 8) | d;
  return true;
}

}  // namespace blt2::switch_host::ldn
