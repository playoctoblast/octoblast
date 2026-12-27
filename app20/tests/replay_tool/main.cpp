// app20/tests/replay_tool/main.cpp -- blt2_replay_tool: a .blt2rep as text, for the replay gates
// (app20/tools/v22_replay_gate.py, docs/V22_REPLAY_WIRE.md). Uses the app's Reader (full validation at open).
//
//   blt2_replay_tool dump FILE [--ticks]     header, seeds (blob tags, sizes, the "meta" blob), marks, END, tick count;
//                                            --ticks: one line per tick "T <epoch> <n> <frame> <bitmap hex> <dl> <data hex>"
//   blt2_replay_tool tamper IN OUT MODE      a copy of IN with its first SEED chunk changed (every other byte copied):
//                                            seal  = a 32-byte "seal" blob added, as V1 builds wrote it (ruling 59: it
//                                                    must still play; the blob is ignored);
//                                            sched = a scheduled event of the melonDS state given an out-of-range
//                                                    FuncID (the session's scheduler check must refuse it);
//                                            crc   = one byte of the chunk's compressed payload flipped, the CRC left
//                                                    (the Reader must refuse the file).
//                                            seal and sched re-encode the chunk with valid CRCs (a hand-made file).
// Output is line-oriented "key value" text (the gate parses it). Exit 0 = the file opened; 2 = it did not.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "app/replay/spiker.h"
#include "app/replay/replay_format.h"
#include "app/replay/replay_seam.h"

using namespace blt2::replay;

namespace {

const char* kind_name(MarkKind k) {
  switch (k) {
    case MarkKind::RoundStart: return "round_start";
    case MarkKind::RoundEnd: return "round_end";
    case MarkKind::StationLeft: return "station_left";
    case MarkKind::MatchEnd: return "match_end";
  }
  return "unknown";
}

std::string hex(const std::vector<uint8_t>& b) {
  static const char* h = "0123456789abcdef";
  std::string s;
  s.reserve(b.size() * 2);
  for (uint8_t c : b) {
    s.push_back(h[c >> 4]);
    s.push_back(h[c & 15]);
  }
  return s;
}

uint32_t rd32(const std::vector<uint8_t>& b, size_t o) {
  return uint32_t(b[o]) | uint32_t(b[o + 1]) << 8 | uint32_t(b[o + 2]) << 16 | uint32_t(b[o + 3]) << 24;
}
uint64_t rd64(const std::vector<uint8_t>& b, size_t o) { return uint64_t(rd32(b, o)) | uint64_t(rd32(b, o + 4)) << 32; }

// The scheduler of a melonDS 906e9eb savestate (Savestate.cpp, NDS::DoSavestate): a 16-byte "MELN" header, then
// sections [magic][length incl. the 16-byte header][8 reserved][data]. In "NDSG" the fields before SchedList have fixed
// sizes (below); SchedList[Event_MAX] = {u64 Timestamp, u32 FuncID, u32 Param}, then SchedListMask, the ARM9/ARM7
// timestamps and targets, SysTimestamp. Event_MAX depends on our patch series, so it is found: the one count for which
// the mask fits and is not empty, SysTimestamp is not 0 and every scheduled event has FuncID < 3 (MaxEventFunctions) and
// a timestamp no earlier than SysTimestamp - 2^34 cycles. Returns the offset of SchedList[0] or 0 (not found or
// ambiguous); *mask_out = SchedListMask.
size_t find_sched(const std::vector<uint8_t>& st, unsigned* event_max, uint32_t* mask_out) {
  if (st.size() < 0x20 || std::memcmp(st.data(), "MELN", 4) != 0) return 0;
  size_t sec = 0x10, data = 0;
  while (sec + 16 <= st.size()) {
    const uint32_t len = rd32(st, sec + 4);
    if (std::memcmp(st.data() + sec, "NDSG", 4) == 0) {
      data = sec + 16;
      break;
    }
    if (len < 16) return 0;
    sec += len;
  }
  if (!data) return 0;
  const size_t fixed = 4 /*config*/ + 0x1000000 /*MainRAM*/ + 0x8000 /*SharedWRAM*/ + 0x10000 /*ARM7WRAM*/ + 4 /*ExMemCnt*/ +
                       2 /*WifiWaitCnt*/ + 24 /*IME IE IF*/ + 8 /*IE2 IF2*/ + 6 /*PostFlag9/7 PowerControl9/7*/ +
                       2 /*ARM7BIOSProt*/ + 8 /*IPCSync9/7 IPCFIFOCnt9/7*/ + 2 * (12 + 16 * 4) /*IPCFIFO9/7*/ +
                       4 /*DivCnt SqrtCnt*/ + 4 /*CPUStop*/ + 8 * 12 /*Timers*/ + 2 /*TimerCheckMask*/ +
                       16 /*TimerTimestamp*/ + 16 /*DMA9Fill*/;
  const size_t s0 = data + fixed;
  size_t found = 0;
  unsigned hits = 0;
  for (unsigned e = 8; e <= 31; ++e) {
    const size_t mo = s0 + 16 * size_t(e);
    if (mo + 4 + 5 * 8 > st.size()) break;
    const uint32_t mask = rd32(st, mo);
    const uint64_t sys = rd64(st, mo + 4 + 4 * 8);
    if ((mask >> e) != 0 || mask == 0 || sys == 0) continue;
    bool ok = true;
    for (unsigned i = 0; i < e && ok; ++i) {
      if (!(mask & (1u << i))) continue;
      const uint64_t ts = rd64(st, s0 + 16 * size_t(i));
      const uint32_t fid = rd32(st, s0 + 16 * size_t(i) + 8);
      ok = fid < 3 && ts + (uint64_t(1) << 34) >= sys;
    }
    if (ok) {
      ++hits;
      found = s0;
      *event_max = e;
      *mask_out = mask;
    }
  }
  return hits == 1 ? found : 0;
}

int tamper(const char* in_path, const char* out_path, const std::string& mode) {
  std::ifstream f(in_path, std::ios::binary);
  const std::vector<uint8_t> in((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  ReplayHeader h;
  size_t off = 0;
  if (fmt::decode_prefix(in.data(), in.size(), &h, &off) != fmt::HeaderResult::Ok) {
    std::printf("tamper_error header\n");
    return 2;
  }
  std::vector<uint8_t> out(in.begin(), in.begin() + std::ptrdiff_t(off));
  bool done = false;
  while (off + fmt::kChunkHead <= in.size()) {
    const fmt::ChunkHead ch = fmt::decode_chunk_head(in.data() + off);
    const size_t end = off + fmt::kChunkHead + ch.comp_len;
    if (!fmt::chunk_head_sane(ch) || end > in.size()) break;
    if (!done && ch.fourcc == fmt::kSeed) {
      fmt::Bytes raw;
      SeedPoint at;
      std::vector<SeedBlob> blobs;
      if (!fmt::decode_chunk_payload(ch, in.data() + off + fmt::kChunkHead, &raw) ||
          !fmt::decode_seed(raw.data(), raw.size(), &at, &blobs)) {
        std::printf("tamper_error seed\n");
        return 2;
      }
      bool changed = false;
      if (mode == "crc") {   // the stored chunk as it is, one payload byte flipped: the CRC no longer matches
        out.insert(out.end(), in.begin() + std::ptrdiff_t(off), in.begin() + std::ptrdiff_t(end));
        out[out.size() - ch.comp_len + ch.comp_len / 2] ^= 0x10;
        done = true;
        off = end;
        continue;
      }
      if (mode == "seal") {
        blobs.push_back(SeedBlob{"seal", std::vector<uint8_t>(32, 0xA5)});
        changed = true;
      }
      for (size_t i = 0; i < blobs.size() && mode == "sched"; ++i) {
        if (blobs[i].tag != "melonds_state") continue;
        unsigned emax = 0;
        uint32_t mask = 0;
        const size_t s0 = find_sched(blobs[i].bytes, &emax, &mask);
        // the victim: the lowest scheduled event except Event_Wifi (2: Wifi::SetPowerCnt may reschedule it while the
        // state loads) and the last one (Event_WMHLE: the session cancels it after every load)
        const uint32_t cand = mask & ~(1u << 2) & ~(1u << (emax - 1u));
        if (!s0 || !cand) {
          std::printf("tamper_error scheduler not found in the melonDS state\n");
          return 2;
        }
        unsigned ev = 0;
        while (!(cand & (1u << ev))) ++ev;
        const uint32_t bad = 0x7FFFFFFFu;   // MaxEventFunctions is 3
        std::memcpy(blobs[i].bytes.data() + s0 + 16 * size_t(ev) + 8, &bad, 4);
        std::printf("sched event_max %u mask %08x event %u offset %zu\n", emax, mask, ev, s0);
        changed = true;
      }
      if (!changed) {
        std::printf("tamper_error nothing to change (%s)\n", mode.c_str());
        return 2;
      }
      const fmt::Bytes payload = fmt::encode_seed(at, blobs);
      if (!fmt::encode_chunk(fmt::kSeed, payload.data(), payload.size(), fmt::kLevelSeed, out)) {
        std::printf("tamper_error encode\n");
        return 2;
      }
      done = true;
    } else {
      out.insert(out.end(), in.begin() + std::ptrdiff_t(off), in.begin() + std::ptrdiff_t(end));
    }
    off = end;
  }
  out.insert(out.end(), in.begin() + std::ptrdiff_t(std::min(off, in.size())), in.end());
  std::ofstream o(out_path, std::ios::binary | std::ios::trunc);
  o.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
  if (!o || !done) {
    std::printf("tamper_error write\n");
    return 2;
  }
  std::printf("tampered %s %s %zu\n", mode.c_str(), out_path, out.size());
  return 0;
}

// [h265] reident IN OUT STATIC CLASS: a copy of IN with the header's build identity replaced (every other byte copied). The
// export test uses it to play a replay recorded by another build of the same engine; the app's compatibility check
// (ReplayStore::compat_for) compares exactly these two strings. Not a way to make an incompatible replay play for real.
int reident(const char* in_path, const char* out_path, const std::string& sid, const std::string& cid) {
  std::ifstream f(in_path, std::ios::binary);
  const std::vector<uint8_t> in((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  ReplayHeader h;
  size_t off = 0;
  if (fmt::decode_prefix(in.data(), in.size(), &h, &off) != fmt::HeaderResult::Ok) {
    std::printf("reident_error header\n");
    return 2;
  }
  h.static_id = sid;
  h.class_id = cid;
  std::vector<uint8_t> out = fmt::encode_prefix(h);
  out.insert(out.end(), in.begin() + std::ptrdiff_t(off), in.end());
  std::ofstream o(out_path, std::ios::binary | std::ios::trunc);
  o.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
  if (!o) {
    std::printf("reident_error write\n");
    return 2;
  }
  std::printf("reident %s %zu\n", out_path, out.size());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 6 && std::strcmp(argv[1], "reident") == 0) return reident(argv[2], argv[3], argv[4], argv[5]);
  if (argc >= 5 && std::strcmp(argv[1], "tamper") == 0) return tamper(argv[2], argv[3], argv[4]);
  if (argc >= 3 && std::strcmp(argv[1], "match-id") == 0) {   // [3.7 Z-FILM] the server's id of the match(es) this device recording can be
    const blt2::replay::spiker::MatchIds m = blt2::replay::spiker::match_ids(argv[2]);
    std::printf("epoch %u\n", m.epoch);
    for (const std::string& id : m.ids) std::printf("id %s\n", id.c_str());
    return m.ids.empty() ? 1 : 0;
  }
  if (argc < 3 || std::strcmp(argv[1], "dump") != 0) {
    std::fprintf(stderr, "usage: blt2_replay_tool dump FILE [--ticks] | tamper IN OUT seal|sched|crc | reident IN OUT STATIC CLASS | match-id FILE\n");
    return 1;
  }
  const bool ticks = argc > 3 && std::strcmp(argv[3], "--ticks") == 0;
  Reader r;
  OpenError e = OpenError::None;
  std::string detail;
  if (!r.open(argv[2], &e, &detail)) {
    std::printf("open_error %d %s\n", int(e), detail.c_str());
    return 2;
  }
  const ReplayHeader& h = r.header();
  std::printf("format %d\napp_version %s\nstatic_id %s\nclass_id %s\nengine %s\nchannel %s\ncreated_unix %lld\n", h.format,
              h.app_version.c_str(), h.static_id.c_str(), h.class_id.c_str(), h.engine.c_str(), h.channel.c_str(),
              (long long)h.created_unix);
  std::printf("room_name %s\nroom_kind %s\ninput_delay_L %d\n", h.room_name.c_str(), h.room_kind.c_str(), h.input_delay_L);
  for (int s : h.local_slots) std::printf("local_slot %d\n", s);
  for (const ReplayPlayer& p : h.players) std::printf("player %d %s\n", p.slot, p.name.c_str());
  std::printf("partial %d\nvalid_bytes %llu\ntick_count %llu\n", r.partial() ? 1 : 0, (unsigned long long)r.valid_bytes(),
              (unsigned long long)r.tick_count());
  if (const ReplayEnd* end = r.end()) {
    std::printf("end_ticks %llu\nend_frames %llu\nend_duration_ms %u\nend_rounds %u\nend_clean %d\n", (unsigned long long)end->ticks,
                (unsigned long long)end->frames, end->duration_ms, unsigned(end->rounds), end->clean ? 1 : 0);
  }
  const auto& seeds = r.seeds();
  std::printf("seeds %zu\n", seeds.size());
  for (size_t k = 0; k < seeds.size(); ++k) {
    std::printf("seed %zu %u %u %u\n", k, seeds[k].ds_epoch, seeds[k].next_n, seeds[k].frame);
    std::vector<SeedBlob> blobs;
    if (!r.load_seed(k, &blobs)) {
      std::printf("seed_unreadable %zu\n", k);
      continue;
    }
    for (const SeedBlob& b : blobs) {
      std::printf("seed_blob %zu %s %zu\n", k, b.tag.c_str(), b.bytes.size());
      if (b.tag == "meta" || b.tag == "layerc_session") {
        std::string t(b.bytes.begin(), b.bytes.end());
        size_t pos = 0;
        while (pos < t.size()) {
          const size_t nl = t.find('\n', pos);
          const std::string line = t.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
          if (!line.empty()) std::printf("seed_%s %zu %s\n", b.tag == "meta" ? "meta" : "layerc", k, line.c_str());
          if (nl == std::string::npos) break;
          pos = nl + 1;
        }
      }
    }
  }
  for (const ReplayMark& m : r.marks()) std::printf("mark %u %u %s %u\n", m.ds_epoch, m.n, kind_name(m.kind), unsigned(m.slot));
  // [REPLAY-FMT] rev 2: the format revision, the SEAT chunks (aid slot name) and the merged seat map, what open() decompressed
  std::printf("format_rev %d\nopen_seed_chunks %u\nopen_raw_bytes %llu\n", h.format_rev, r.open_seed_chunks(),
              (unsigned long long)r.open_raw_bytes());
  // [REPLAY-SIMID] rev 3: the simulation identity ("-" = absent: the room-identity rule decides)
  std::printf("sim_static %s\nsim_class %s\n", h.sim_static.empty() ? "-" : h.sim_static.c_str(),
              h.sim_class.empty() ? "-" : h.sim_class.c_str());
  for (const SeatMap& sm : r.seat_maps()) {
    std::printf("seat_chunk %u %u", sm.ds_epoch, sm.n);
    for (const SeatEntry& e : sm.seats) std::printf(" %u:%u", unsigned(e.aid), unsigned(e.slot));
    std::printf("\n");
  }
  for (const SeatEntry& e : r.seats()) std::printf("seat %u %u %s\n", unsigned(e.aid), unsigned(e.slot), e.name.c_str());
  // [G-ONE-CIKAN-2] rev 6: the highlight primitives (what epoch n seat other) and the HLEV chunks left out
  for (const HlPrim& e : r.highlights())
    std::printf("hl %u %u %u %d %d\n", unsigned(e.what), e.ds_epoch, e.n, int(e.seat), int(e.other));
  std::printf("hl_refused %u\n", r.highlights_refused());
  if (ticks) {
    ReplayTick t;
    r.rewind();
    while (r.next(&t)) {
      std::printf("T %u %u %u %04x %u %s\n", t.ds_epoch, t.n, t.frame, unsigned(t.recv_bitmap), unsigned(t.data_len), hex(t.data).c_str());
    }
  }
  return 0;
}
