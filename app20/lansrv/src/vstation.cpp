// app20/lansrv/src/vstation.cpp -- see vstation.h (port of net/blt2-net/src/vstation.rs, the sans-IO part).
#include "vstation.h"

#include <algorithm>

#include "relay_link.h"

namespace lansrv {

namespace {
uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
void put16(std::vector<uint8_t>& v, uint16_t x) {
  v.push_back(static_cast<uint8_t>(x));
  v.push_back(static_cast<uint8_t>(x >> 8));
}

// Rust's char iteration over a UTF-8 String: the code points (the lobby sends valid UTF-8; an invalid byte counts as
// one non-ASCII code point, which the printable filter drops anyway)
std::vector<uint32_t> code_points(const std::string& s) {
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    const uint8_t b = static_cast<uint8_t>(s[i]);
    size_t len = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
    if (i + len > s.size()) len = 1;
    uint32_t cp = b;
    if (len > 1) {
      cp = b & (0xFF >> (len + 1));
      for (size_t k = 1; k < len; ++k) cp = (cp << 6) | (static_cast<uint8_t>(s[i + k]) & 0x3F);
    } else if (b >= 0x80) {
      cp = 0xFFFD;
    }
    out.push_back(cp);
    i += len;
  }
  return out;
}
}  // namespace

std::string vstation_game_name(const std::string& name, uint8_t slot) {
  std::string o;
  for (uint32_t c : code_points(name)) {
    if (o.size() >= 10) break;
    if (c >= 0x20 && c <= 0x7E) o.push_back(static_cast<char>(c));
  }
  while (!o.empty() && o.back() == ' ') o.pop_back();
  if (o.empty()) return "P" + std::to_string(static_cast<uint32_t>(slot) + 1);
  return o;
}

std::array<uint8_t, 6> vstation_mac(uint8_t slot) { return {0x02, 0xB1, 0x2F, 0x5A, 0x00, slot}; }

// ------------------------------------------------------------------ VStation

VStation::VStation(VirtualSpec s) : spec(std::move(s)) {
  const std::string name = vstation_game_name(spec.name, spec.slot);  // ASCII: one char = one u16
  // request data (golden L4): game id, player info {colour | player number 1 << 4, name length,
  // name, 10 units}, version, file id
  req_[0] = 0x00;
  req_[1] = 0x07;
  req_[4] = static_cast<uint8_t>((spec.color & 0x0F) | 0x10);
  req_[5] = static_cast<uint8_t>(std::min<size_t>(name.size(), 10));
  for (size_t i = 0; i < 10; ++i) {
    const uint16_t ch = i < name.size() ? static_cast<uint8_t>(name[i]) : 0;
    req_[6 + 2 * i] = static_cast<uint8_t>(ch);
    req_[7 + 2 * i] = static_cast<uint8_t>(ch >> 8);
  }
  req_[26] = 0x01;  // version 1
  mac = vstation_mac(spec.slot);
  rx_seq.fill(1);
}

wmnet::Disassoc VStation::leave() {
  wmnet::Disassoc d;
  d.bss_epoch = bss;
  d.assoc_epoch = ae;
  d.aid = aid;
  d.origin = wmnet::disassoc_origin::CHILD;
  d.reason = 3;
  d.child_slot = spec.slot;
  st = St::Idle;
  ++c.left;
  return d;
}

std::optional<wmnet::Disassoc> VStation::handle_frame(const std::vector<uint8_t>& f, uint64_t frame) {
  if (f.size() < 2) return std::nullopt;
  const uint16_t wmh = le16(f.data());
  const uint8_t* d = f.data() + 2;
  const int64_t length = static_cast<int64_t>(f.size()) - 2;
  int64_t rest = length, pos = 0;
  bool first = true;
  while (rest > 0) {
    uint16_t hdr;
    if (first) {
      first = false;
      hdr = wmh;
    } else {
      if (pos + 2 > length) return std::nullopt;
      hdr = le16(d + pos);
      pos += 2;
      rest -= 2;
    }
    int64_t len = static_cast<int64_t>(hdr & 0xFF) << 1;
    if (len == 0) len = 512;
    const bool dstf = (hdr & 0x1000) != 0, seqf = (hdr & 0x800) != 0;
    const int64_t plen = len + (seqf ? 2 : 0) + (dstf ? 2 : 0);
    rest -= plen;
    if (rest < 0) return std::nullopt;
    const size_t port = (hdr >> 8) & 0xF;
    const int64_t contents = pos;
    const int64_t footer = pos + len;
    pos += plen;
    if (dstf && (le16(d + footer + (seqf ? 2 : 0)) & (1u << aid)) == 0) continue;
    if (seqf) {
      const uint16_t seq2 = static_cast<uint16_t>(le16(d + footer) * 2);
      uint16_t& cur = rx_seq[port];
      if (cur & 1) {
        cur = seq2;
      } else {
        if (static_cast<uint16_t>(cur - seq2) < 0x100) continue;  // duplicate
        cur = seq2;
      }
    }
    if (auto dis = on_packet(static_cast<uint8_t>(port), d + contents, static_cast<size_t>(len), frame)) return dis;
  }
  return std::nullopt;
}

std::optional<wmnet::Disassoc> VStation::on_packet(uint8_t port, const uint8_t* p, size_t n, uint64_t frame) {
  if (!is_match && port == 1 && n > 0) {
    const uint8_t t = p[0];
    if (t < 16) ++c.mb_msgs[t];
    switch (t) {
      case 1:  // "send your request"
        if (mb == Mb::Fresh || mb == Mb::Accept || mb == Mb::Done) mb = Mb::Request;
        break;
      case 2: {  // kick
        ++c.kicked;
        leave_after_reply = false;
        wmnet::Disassoc d = leave();
        retry_frame = frame + RETRY_FRAMES;
        return d;
      }
      case 3:  // DL_FILEINFO: accept it
        if (mb == Mb::Fresh || mb == Mb::Request) mb = Mb::Accept;
        break;
      case 4:  // DATA block: no download, report finished (§4.1)
        if (mb != Mb::Boot) mb = Mb::Done;
        break;
      case 5:  // BOOTREQ
        mb = Mb::Boot;
        break;
      case 6: {  // MEMBER_FULL
        wmnet::Disassoc d = leave();
        retry_frame = UINT64_MAX;
        return d;
      }
      default:
        break;
    }
  } else if (is_match && port == 14 && n >= 8) {
    const uint16_t t = le16(p);
    const uint32_t value = wmnet::rd32(p + 4);
    if (t == 0 && value == 1) {
      ++c.p14_begin;
      ack_pending = true;
    } else if (t == 1) {
      ++c.p14_setup;
    } else if (t == 0 && value == 0) {
      ++c.p14_end;
    }
  }
  return std::nullopt;
}

std::array<uint8_t, 8> VStation::mb_message() {
  std::array<uint8_t, 8> m{};
  switch (mb) {
    case Mb::Fresh:  // all zero (sent before the first poll is answered)
      break;
    case Mb::Request:
      m[0] = 7;
      m[1] = static_cast<uint8_t>(piece);
      for (size_t k = 0; k < 6; ++k) m[2 + k] = req_[6 * piece + k];
      piece = (piece + 1) % 5;
      break;
    case Mb::Accept:
      m = last;
      m[0] = 8;
      break;
    case Mb::Done:
      m = last;
      m[0] = 10;
      break;
    case Mb::Boot:
      m = last;
      m[0] = 11;
      leave_after_reply = true;
      break;
  }
  last = m;
  return m;
}

std::vector<uint8_t> VStation::reply_frame() {
  std::vector<uint8_t> f;
  if (!is_match) {
    const auto m = mb_message();
    put16(f, 0x8104);  // VSync bit + port 1 + 4 halfwords
    f.insert(f.end(), m.begin(), m.end());
  } else if (ack_pending) {
    ack_pending = false;
    ++c.acks;
    // port 14 is sequential: 8 bytes + a sequence number
    put16(f, 0x8E04);
    const uint8_t body[8] = {0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00};
    f.insert(f.end(), body, body + 8);
    put16(f, static_cast<uint16_t>(p14_seq & 0x7FFF));
    p14_seq = static_cast<uint16_t>(p14_seq + 1);
  }
  return f;
}

// ------------------------------------------------------------------ PartyRoom

PartyRoom::PartyRoom(const std::vector<VirtualSpec>& specs) {
  std::vector<VirtualSpec> v = specs;
  std::stable_sort(v.begin(), v.end(), [](const VirtualSpec& a, const VirtualSpec& b) { return a.slot < b.slot; });
  for (const auto& s : v) {
    if (!stations.empty() && stations.back().spec.slot == s.slot) continue;  // dedup_by_key: the first stays
    stations.emplace_back(s);
  }
}

void PartyRoom::tick(uint64_t now) { frame_ = now / FRAME_US; }

bool PartyRoom::is_virtual(uint8_t slot) const {
  return std::any_of(stations.begin(), stations.end(), [&](const VStation& s) { return s.spec.slot == slot; });
}

const VStation* PartyRoom::station(uint8_t slot) const {
  for (const auto& s : stations)
    if (s.spec.slot == slot) return &s;
  return nullptr;
}

VStation* PartyRoom::station_mut(uint8_t slot) {
  for (auto& s : stations)
    if (s.spec.slot == slot) return &s;
  return nullptr;
}

std::vector<uint8_t> PartyRoom::virtuals_of(uint8_t owner) const {
  std::vector<uint8_t> v;
  for (const auto& s : stations)
    if (s.spec.owner_slot == owner) v.push_back(s.spec.slot);
  return v;
}

std::optional<std::pair<uint8_t, uint8_t>> PartyRoom::key_of(uint8_t slot) const {
  const VStation* st = station(slot);
  if (!st) return std::nullopt;
  const uint8_t owner = st->spec.owner_slot;
  const auto v = virtuals_of(owner);
  auto it = std::find(v.begin(), v.end(), slot);
  if (it == v.end()) return std::nullopt;
  return std::make_pair(owner, static_cast<uint8_t>(it - v.begin()));
}

bool PartyRoom::session_is_lobby() const { return lobby_known_ ? lobby_ : child_max_ <= 16; }

void PartyRoom::on_parent_state(uint64_t now, const wmnet::ParentState& ps) {
  namespace pst = wmnet::parent_state;
  tick(now);
  switch (ps.state) {
    case pst::STARTED:
      bss = ps.bss_epoch;
      bss_started = true;
      started_frame_ = frame_;
      entry = ps.entry_open;
      mp_started = false;
      child_max_ = ps.child_max;
      lobby_ = false;
      lobby_known_ = false;
      for (auto& c : stations) c.st = VStation::St::Idle;  // an older epoch's association is gone
      if (entry) assoc_due_ = frame_ + LOBBY_DELAY_FRAMES;
      break;
    case pst::ENTRY:
      if (ps.bss_epoch != bss) return;
      if (ps.entry_open && !entry) assoc_due_ = std::max(assoc_due_, frame_ + LOBBY_DELAY_FRAMES);
      entry = ps.entry_open;
      break;
    case pst::MP_STARTED:
      if (ps.bss_epoch == bss) mp_started = true;
      break;
    case pst::MP_ENDED:
      if (ps.bss_epoch == bss) mp_started = false;
      break;
    case pst::ENDED:
    case pst::RESET:
    case pst::LOST: {
      if (ps.bss_epoch != bss && ps.state != pst::LOST) return;
      const bool was_lobby = session_is_lobby();
      for (auto& c : stations) {
        // a match session ended (next room = MB again), or still in the MB lobby: not booted
        if (!was_lobby || c.st != VStation::St::Idle) c.mb_done = false;
        c.st = VStation::St::Idle;
      }
      bss_started = false;
      entry = false;
      mp_started = false;
      break;
    }
    default:
      break;
  }
}

void PartyRoom::on_beacon(const wmnet::Beacon& b) {
  if (b.bss_epoch == bss && b.pparam.size() >= 0x14) {
    lobby_ = le16(b.pparam.data() + 0x12) != 0;
    lobby_known_ = true;
  }
}

bool PartyRoom::on_assoc_resp(uint64_t now, const wmnet::AssocResp& r) {
  tick(now);
  const uint64_t frame = frame_;
  VStation* c = station_mut(r.child_slot);
  if (!c || c->req_id != r.req_id) return false;
  if (c->st == VStation::St::Requested && r.result == wmnet::assoc_result::OK) {
    c->st = VStation::St::Assoc;
    c->aid = r.aid;
    c->ae = r.assoc_epoch;
    c->bss = r.bss_epoch;
    c->rx_seq.fill(1);
    c->ack_pending = false;
    c->leave_after_reply = false;
    c->p14_seq = 1;
    c->mb = VStation::Mb::Fresh;
    c->piece = 1;
    c->last = {};
    ++c->c.assocs;
    return true;
  }
  if (r.result != wmnet::assoc_result::OK) {
    if (c->st != VStation::St::Idle) ++c->c.refused;
    c->st = VStation::St::Idle;
    c->retry_frame = frame + RETRY_FRAMES;
  }
  return false;
}

void PartyRoom::on_parent_disassoc(uint64_t now, uint8_t slot, const wmnet::Disassoc& d) {
  tick(now);
  const uint64_t frame = frame_;
  VStation* c = station_mut(slot);
  if (!c) return;
  if (c->st == VStation::St::Idle || c->aid != d.aid || (d.assoc_epoch != 0 && d.assoc_epoch != c->ae)) return;
  c->st = VStation::St::Idle;
  c->retry_frame = frame + RETRY_FRAMES;
  if (!c->is_match) c->mb_done = false;
}

RoundOut PartyRoom::on_round(uint64_t now, uint8_t slot, const wmnet::WmRound& r) {
  tick(now);
  const uint64_t frame = frame_;
  RoundOut out;
  if (r.pkts.empty()) return out;
  const wmnet::Packet& f = r.pkts.front();
  VStation* c = station_mut(slot);
  if (!c) return out;
  if (c->st != VStation::St::Assoc || c->bss != r.bss_epoch || c->aid > wmnet::MAX_AID ||
      (f.dest & (1u << c->aid)) == 0)
    return out;
  if (auto d = c->handle_frame(f.data, frame)) {
    out.leave = d;  // kicked / room full: it left in this round
    return out;
  }
  const std::vector<uint8_t> fr = c->reply_frame();
  std::vector<wmnet::Packet> pkts;
  if (!fr.empty()) {
    wmnet::Packet p;
    p.dest = 1;
    p.port = 0;
    p.prio = 0;
    p.data = fr;
    pkts.push_back(std::move(p));
  }
  ++c->c.replies;
  out.reply = std::move(pkts);
  if (c->leave_after_reply) {
    // the MB child disconnects after its BOOTREQ answer; the host counts a disconnect after SEND_COMPLETE as booted
    c->leave_after_reply = false;
    out.leave = c->leave();
    c->mb_done = true;
    c->booted_bss = c->bss;
  }
  return out;
}

std::vector<wmnet::Disassoc> PartyRoom::owner_left(uint8_t owner) {
  std::vector<wmnet::Disassoc> v;
  for (auto& c : stations) {
    if (c.spec.owner_slot != owner) continue;
    switch (c.st) {
      case VStation::St::Assoc: {
        const bool booted = !c.is_match && c.mb == VStation::Mb::Boot;
        v.push_back(c.leave());
        if (booted) {
          c.mb_done = true;
          c.booted_bss = c.bss;
        } else if (!c.is_match) {
          c.mb_done = false;
        }
        break;
      }
      case VStation::St::Requested:
        c.st = VStation::St::Idle;
        break;
      default:
        break;
    }
  }
  return v;
}

void PartyRoom::set_statue(uint8_t slot) {
  if (VStation* c = station_mut(slot)) c->st = VStation::St::Statue;
}

void PartyRoom::reset_station(uint8_t slot) {
  if (VStation* c = station_mut(slot)) c->st = VStation::St::Idle;
}

const char* PartyRoom::st_name(VStation::St s) {
  switch (s) {
    case VStation::St::Idle:
      return "idle";
    case VStation::St::Requested:
      return "requested";
    case VStation::St::Assoc:
      return "assoc";
    case VStation::St::Statue:
      return "statue";
  }
  return "idle";
}

}  // namespace lansrv
