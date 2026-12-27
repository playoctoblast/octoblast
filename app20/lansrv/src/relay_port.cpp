// app20/lansrv/src/relay_port.cpp -- see relay_port.h (StubRelay: commit 4's relay core).
#include "relay_port.h"

#include <algorithm>

namespace lansrv {

std::optional<uint32_t> StubRelay::open_room(uint64_t, const std::string& name, const std::vector<RelayMember>& members,
                                             uint64_t, bool, const RoomOptions& opt) {
  Opened o;
  o.id = next_id_++;
  o.name = name;
  o.members = members;
  o.opt = opt;
  std::string m;
  for (const auto& x : members) m += (m.empty() ? "" : ",") + std::to_string(x.slot) + ":" + std::to_string(x.role);
  log.push_back("open " + name + " " + (m.empty() ? "-" : m) + (opt.hostmig ? " hostmig" : ""));
  open_.push_back(std::move(o));
  return open_.back().id;
}

void StubRelay::close_room(uint32_t room) {
  log.push_back("close " + std::to_string(room));
  open_.erase(std::remove_if(open_.begin(), open_.end(), [room](const Opened& o) { return o.id == room; }), open_.end());
}

void StubRelay::set_virtuals(uint32_t room, const std::vector<VirtualSpec>& v) {
  std::string s;
  for (const auto& x : v)
    s += (s.empty() ? "" : ",") + std::to_string(x.slot) + ":" + std::to_string(x.owner_slot) + ":" + x.name + ":" +
         std::to_string(x.color);
  log.push_back("virtuals " + std::to_string(room) + " " + (s.empty() ? "-" : s));
  for (auto& o : open_)
    if (o.id == room) o.virtuals = v;
}

void StubRelay::set_room_l_max(uint32_t room, uint32_t l_max) {   // v3.1 LCAP (gen lobby_vec.rs: "lmax <room> <L>")
  log.push_back("lmax " + std::to_string(room) + " " + std::to_string(l_max));
}

bool StubRelay::set_spect(uint32_t room, const std::array<uint8_t, 8>& watch8, uint8_t engine) {
  static const char* hx = "0123456789abcdef";
  std::string w;
  for (uint8_t b : watch8) {
    w += hx[b >> 4];
    w += hx[b & 15];
  }
  log.push_back("spect " + std::to_string(room) + " " + w + " " + std::to_string(unsigned(engine)));
  return true;
}

bool StubRelay::add_rejoiner(uint32_t room, uint8_t spect, const wmnet::Ticket&, uint8_t aid) {
  log.push_back("rejoin " + std::to_string(room) + " " + std::to_string(unsigned(spect)) + " " + std::to_string(unsigned(aid)));
  return true;
}

void StubRelay::remove_spectator(uint32_t room, uint8_t spect) {
  log.push_back("unspect " + std::to_string(room) + " " + std::to_string(unsigned(spect)));
}

// 3.6 DURUM-LANSRV (gen lobby_vec.rs: "addspect <room> <spect>", "seedrole <room> <spect> <role>",
// "seedanswer <room> <spect> <true|false>")
bool StubRelay::add_spectator(uint32_t room, uint8_t spect, const wmnet::Ticket&) {
  log.push_back("addspect " + std::to_string(room) + " " + std::to_string(unsigned(spect)));
  return true;
}

bool StubRelay::seed_role(uint32_t room, uint8_t spect, uint8_t role) {
  log.push_back("seedrole " + std::to_string(room) + " " + std::to_string(unsigned(spect)) + " " + std::to_string(unsigned(role)));
  return true;
}

bool StubRelay::seed_answer(uint32_t room, uint8_t spect, bool accept) {
  log.push_back("seedanswer " + std::to_string(room) + " " + std::to_string(unsigned(spect)) + " " + (accept ? "true" : "false"));
  return true;
}

std::vector<RelayEvent> StubRelay::take_events() {
  std::vector<RelayEvent> e;
  e.swap(events_);
  return e;
}

}  // namespace lansrv
