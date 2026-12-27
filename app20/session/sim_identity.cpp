// app20/session/sim_identity.cpp -- see sim_identity.h ([REPLAY-SIMID], docs/v35/REPLAY-SIMID.md).
#include "session/sim_identity.h"

#include <map>
#include <mutex>

#include "net_identity.h"
#include "session/session_api.h"

#if defined(__has_include)
#if __has_include("blt2_sim_identity.h")
#include "blt2_sim_identity.h"   // generated: app20/cmake/blt2_sim_identity.cmake
#endif
#endif
#ifndef BLT2_SIM_STATIC
#define BLT2_SIM_STATIC ""
#endif

namespace blt2::session {

namespace {

std::mutex g_mu;
std::map<std::string, SimIds> g_by_class;   // class id -> its ids (a process sees one class: FreeBIOS, E-FREEBIOS)

std::string sha_hex(const std::string& t) {
  const auto h = blt2id::sha256(t.data(), t.size());
  return blt2id::hex(h.data(), h.size());
}

bool hex64(const std::string& s) {
  if (s.size() != 64) return false;
  for (char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

}  // namespace

const std::string& sim_static_identity() {
  static const std::string s = hex64(BLT2_SIM_STATIC) ? std::string(BLT2_SIM_STATIC) : std::string();
  return s;
}

std::string sim_text_of(const std::string& canonical, const std::string& rom_sha1) {
  std::string t = "blt2 simulation identity v1\nsim_static=" + sim_static_identity() + "\nrom=" + rom_sha1 + "\n";
  size_t i = canonical.find('\n');   // the first line names the room identity's version: not a guest line
  i = i == std::string::npos ? canonical.size() : i + 1;
  while (i < canonical.size()) {
    const size_t j = canonical.find('\n', i);
    const size_t end = j == std::string::npos ? canonical.size() : j + 1;
    if (canonical.compare(i, 7, "static=") != 0) t.append(canonical, i, end - i);
    i = end;
  }
  return t;
}

SimIds sim_ids_of(const std::string& class_id, const std::string& canonical, const std::string& rom_sha1) {
  SimIds r;
  if (sim_static_identity().empty() || !hex64(class_id) || canonical.empty() || rom_sha1.empty()) return r;
  const std::string text = sim_text_of(canonical, rom_sha1);
  std::string watch = "blt2 simulation watch v1\n";
  for (size_t i = 0; i < text.size();) {
    const size_t j = text.find('\n', i);
    const size_t end = j == std::string::npos ? text.size() : j + 1;
    if (text.compare(i, 6, "bios9=") != 0 && text.compare(i, 6, "bios7=") != 0) watch.append(text, i, end - i);
    i = end;
  }
  r.sim_static = sim_static_identity();
  r.sim_class = sha_hex(text);
  r.sim_watch = sha_hex(watch);
  std::lock_guard<std::mutex> l(g_mu);
  if (g_by_class.size() >= 16) g_by_class.clear();
  g_by_class[class_id] = r;
  return r;
}

// session_api.h: what the app asks for its replay list (the class it shows) and its server list
bool sim_identity_for(const std::string& class_id, std::string* sim_static, std::string* sim_class, std::string* sim_watch) {
  std::lock_guard<std::mutex> l(g_mu);
  auto it = g_by_class.find(class_id);
  if (it == g_by_class.end()) return false;
  if (sim_static) *sim_static = it->second.sim_static;
  if (sim_class) *sim_class = it->second.sim_class;
  if (sim_watch) *sim_watch = it->second.sim_watch;
  return true;
}

}  // namespace blt2::session
