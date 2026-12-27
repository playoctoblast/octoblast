// app20/app/replay/sim_older.cpp -- see sim_older.h ([3.7 P-ANALIZ], docs/v37/P-ANALIZ.md).
#include "app/replay/sim_older.h"

#include "app/lobby_chan.h"

namespace blt2::replay {
namespace lchan = app::lchan;
namespace {

constexpr const char* kOlderRoomSims[] = {
    "aeda387f756e908bc9698c01070d3f2b8323e8962afa6ce704a7888e3b0f392a",   // 3.6.0 (14 Dec 2026)
};

std::string sha_hex(const std::string& t) {
  const lchan::Key32 d = lchan::sha256(t);
  return lchan::hex(d.data(), d.size());
}

}  // namespace

SimOlder sim_older_ids(const std::string& sim_static, const std::string& canonical, const std::string& rom_sha1) {
  std::string text = "blt2 simulation identity v1\nsim_static=" + sim_static + "\nrom=" + rom_sha1 + "\n";
  std::string watch = "blt2 simulation watch v1\n" + text;
  size_t i = canonical.find('\n');   // the first line names the room identity's version
  i = i == std::string::npos ? canonical.size() : i + 1;
  while (i < canonical.size()) {
    const size_t j = canonical.find('\n', i);
    const size_t end = j == std::string::npos ? canonical.size() : j + 1;
    const std::string line = canonical.substr(i, end - i);
    if (line.rfind("static=", 0) != 0) {
      text += line;
      if (line.rfind("bios9=", 0) != 0 && line.rfind("bios7=", 0) != 0) watch += line;
    }
    i = end;
  }
  return SimOlder{sim_static, sha_hex(text), sha_hex(watch)};
}

std::vector<SimOlder> sim_older(const std::string& canonical, const std::string& rom_sha1, const SimOlder& mine) {
  std::vector<SimOlder> out;
  if (canonical.empty() || mine.sim_static.empty()) return out;
  const SimOlder me = sim_older_ids(mine.sim_static, canonical, rom_sha1);
  if (me.sim_class != mine.sim_class || me.sim_watch != mine.sim_watch) return out;   // the session's text rule changed: claim nothing
  for (const char* s : kOlderRoomSims)
    if (mine.sim_static != s) out.push_back(sim_older_ids(s, canonical, rom_sha1));
  return out;
}

}  // namespace blt2::replay
