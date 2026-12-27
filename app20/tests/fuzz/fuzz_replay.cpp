// app20/tests/fuzz/fuzz_replay.cpp -- [SEC-4] target replay (harness b): the .blt2rep container (SEC-1 report section 6).
// decode_prefix, parse_header_json, decode_chunk_payload, decode_seed/ticks/marks/seats/end, Reader::open_bytes + next +
// seek + load_seed. A file is attacker bytes (replays are shared); every path must refuse, never crash or overrun.
// Seeds: synthetic files written with the app's own encoders (a tiny opaque blob in place of a savestate: the state
// itself is target savestate's business). Real replays carry ROM-derived savestates and never enter git.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "app/replay/replay_format.h"
#include "app/replay/replay_seam.h"
#include "fz.h"

using namespace blt2::replay;

namespace {
// Walks a Reader over a buffer as playback does.
void walk(std::vector<uint8_t> bytes) {
  Reader r;
  OpenError err = OpenError::None;
  std::string detail;
  if (!r.open_bytes(std::move(bytes), &err, &detail)) return;
  blt2::fz::note(true);
  (void)r.header();
  (void)r.partial();
  (void)r.end();
  (void)r.valid_bytes();
  (void)r.marks();
  (void)r.tick_count();
  ReplayTick t;
  for (int i = 0; i < 4096 && r.next(&t); ++i) {
    FZ_CHECK("replay", fmt::tick_valid(t));
  }
  const size_t ns = r.seeds().size();
  for (size_t k = 0; k < ns && k < 8; ++k) {
    std::vector<SeedBlob> blobs;
    (void)r.load_seed(k, &blobs);
    if (r.seek_to_seed(k))
      for (int i = 0; i < 64 && r.next(&t); ++i) {
      }
  }
  (void)r.seek(0, 0);
  (void)r.seek(0xFFFFFFFFu, 0xFFFFFFFFu);
  r.rewind();
  (void)r.next(&t);
}

ReplayHeader fuzz_header() {
  ReplayHeader h;
  h.app_version = "fuzz";
  h.static_id = std::string(64, 'a');
  h.class_id = std::string(64, 'b');
  h.engine = "interp";
  h.channel = "test";
  h.room_kind = "lan";
  h.room_name = "Oda";
  h.players.push_back(ReplayPlayer{0, "Ali", 0});
  h.players.push_back(ReplayPlayer{1, "Veli", 1});
  h.local_slots = {0};
  h.input_delay_L = 2;
  return h;
}

const char* const kDict[] = {"BLT2RPL1", "SEED", "TICK", "MARK", "END ", "SEAT", "melonds_state", "layerc_session",
                             "\x28\xB5\x2F\xFD", "{\"format\":", "\"players\":[", nullptr};
}  // namespace

FZ_TARGET(replay, 256 * 1024, kDict) {
  // 1. the prefix and the header JSON
  {
    ReplayHeader h;
    size_t plen = 0;
    std::string detail;
    (void)fmt::decode_prefix(data, size, &h, &plen, &detail);
    uint32_t hl = 0;
    (void)fmt::peek_prefix(data, size, &hl);
    ReplayHeader h2;
    bool future = false;
    (void)fmt::parse_header_json(std::string(reinterpret_cast<const char*>(data), size), &h2, &future, &detail);
  }
  // 2. one chunk: head + payload, then each payload decoder on the raw bytes as they come
  if (size >= fmt::kChunkHead) {
    const fmt::ChunkHead ch = fmt::decode_chunk_head(data);
    if (fmt::chunk_head_sane(ch) && ch.comp_len <= size - fmt::kChunkHead) {
      fmt::Bytes raw;
      (void)fmt::decode_chunk_payload(ch, data + fmt::kChunkHead, &raw);
    }
  }
  {
    SeedPoint at;
    std::vector<SeedBlob> blobs;
    (void)fmt::decode_seed(data, size, &at, &blobs);
    ReplayTick prev;
    bool have_prev = false;
    std::vector<ReplayTick> ticks;
    uint32_t count = 0;
    if (fmt::decode_ticks(data, size, &prev, &have_prev, &ticks, &count)) {
      FZ_CHECK("replay", ticks.size() == count);
      for (const ReplayTick& t : ticks) FZ_CHECK("replay", fmt::tick_valid(t));
    }
    std::vector<ReplayMark> marks;
    (void)fmt::decode_marks(data, size, &marks);
    SeatMap seats;
    if (fmt::decode_seats(data, size, &seats)) (void)fmt::clean_seats(seats.seats);
    ReplayEnd e;
    (void)fmt::decode_end(data, size, &e);
  }
  // 3. the whole file through the Reader, as playback walks it
  walk(std::vector<uint8_t>(data, data + size));
  // 4. a well-formed container around fuzzed payloads: a valid prefix, then chunks [u8 type][u16 len][len bytes] with
  // correct CRCs, so the payload decoders and the Reader's index run past the CRC check
  {
    fmt::Bytes file = fmt::encode_prefix(fuzz_header());
    static const uint32_t kTypes[] = {fmt::kSeed, fmt::kTick, fmt::kMark, fmt::kEnd, fmt::kSeat, fmt::fourcc('X', 'Y', 'Z', 'W')};
    size_t i = 0;
    for (int c = 0; c < 16 && i + 3 <= size; ++c) {
      const uint32_t type = kTypes[data[i] % 6];
      const size_t n = size_t(data[i + 1]) | size_t(data[i + 2]) << 8;
      i += 3;
      const size_t take = n <= size - i ? n : size - i;
      (void)fmt::encode_chunk(type, data + i, take, 1, file);
      i += take;
    }
    walk(std::move(file));
  }
}

FZ_SEEDS(replay) {
  std::vector<blt2::fz::Bytes> out;
  fmt::Bytes file = fmt::encode_prefix(fuzz_header());
  out.push_back(file);   // a prefix alone (a partial file)
  SeedPoint sp{1, 10, 100};
  std::vector<SeedBlob> blobs{{"melonds_state", fmt::Bytes(96, 0x5A)}, {"layerc_session", blt2::fz::bytes("{\"lead\":2}")}};
  const fmt::Bytes seed = fmt::encode_seed(sp, blobs);
  fmt::TickEncoder te;
  fmt::Bytes body;
  for (uint32_t k = 0; k < 24; ++k) {
    ReplayTick t;
    t.ds_epoch = 1;
    t.n = 10 + k;
    t.frame = 100 + k;
    t.recv_bitmap = k % 5 == 4 ? 0x05 : 0x07;
    t.data_len = 4;
    t.data.assign(size_t(__builtin_popcount(t.recv_bitmap)) * 4, uint8_t(k));
    te.add(t, body);
  }
  const fmt::Bytes ticks = fmt::tick_payload(te.count(), body);
  const fmt::Bytes marks = fmt::encode_marks({{1, 10, MarkKind::RoundStart, 0}, {1, 20, MarkKind::StationLeft, 1}});
  SeatMap sm;
  sm.ds_epoch = 1;
  sm.n = 10;
  sm.seats = {{0, 0, "Ali"}, {1, 1, "Veli"}};
  const fmt::Bytes seats = fmt::encode_seats(sm);
  ReplayEnd e;
  e.ticks = 24;
  e.frames = 23;
  e.duration_ms = fmt::duration_ms_for_frames(23);
  e.rounds = 1;
  e.clean = true;
  const fmt::Bytes end = fmt::encode_end(e);
  for (int level : {1, 9}) {
    fmt::Bytes f = file;
    fmt::encode_chunk(fmt::kSeed, seed.data(), seed.size(), level, f);
    fmt::encode_chunk(fmt::kSeat, seats.data(), seats.size(), level, f);
    fmt::encode_chunk(fmt::kTick, ticks.data(), ticks.size(), level, f);
    fmt::encode_chunk(fmt::kMark, marks.data(), marks.size(), level, f);
    fmt::encode_chunk(fmt::kEnd, end.data(), end.size(), level, f);
    out.push_back(f);
  }
  out.push_back(seed);
  out.push_back(ticks);
  out.push_back(marks);
  out.push_back(seats);
  out.push_back(end);
  return out;
}
