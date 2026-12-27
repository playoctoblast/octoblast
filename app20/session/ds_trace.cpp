// app20/session/ds_trace.cpp -- see ds_trace.h ([3.6 H-IZ-GUNLUK], the clean layer's NDS_WMNET_DS_TRACE).
#include "session/ds_trace.h"

#include "wm_net.h"

#include <chrono>
#include <cstdarg>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

namespace blt2::session::ds_trace {

// ---- [3.7 P-YEREL-PARTI] the Party recording's tap (both layers; see ds_trace.h PartyTap)
namespace {
const PartyTap* g_ptap = nullptr;
bool g_pon = false;
wmnet::ApiTapFn g_trace_fn = nullptr;   // the trace's own api tap while installed (clean layer, NDS_WMNET_DS_TRACE)

void party_dispatch(const wmnet::ApiCall& c) {
  if (g_ptap && g_ptap->call) g_ptap->call(c);
  if (g_trace_fn) g_trace_fn(c);
}
void party_open() {
  if (g_pon || !g_ptap || !g_ptap->begin || !g_ptap->call) return;
  if (const char* it = std::getenv("BLT2_IFTRACE"); it && *it) return;   // the interface tracer owns the single tap slot
  if (!wmnet::local_peer()) return;   // a Party session (Y1; begin() leaves out a spectator's rebuild, whose peer wraps the Party's)
  if (!g_ptap->begin()) return;
  g_pon = true;
  wmnet::set_api_tap(party_dispatch);
}
void party_close() {
  if (!g_pon) return;
  wmnet::set_api_tap(g_trace_fn);
  g_pon = false;
  if (g_ptap && g_ptap->end) g_ptap->end();
}
}  // namespace

void set_party_tap(const PartyTap* tap) { g_ptap = tap; }
bool party_recording() { return g_pon; }

#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN

namespace {

constexpr uint64_t kDefaultCapMb = 512;
constexpr size_t kOpensKept = 16;   // DS_OPENs remembered by epoch (a room has one or two at a time)

struct OpenInfo {
  wmnet::DsOpen o;
};

struct Tr {
  std::FILE* f = nullptr;
  uint64_t cap = 0, bytes = 0;
  bool capped = false;
  uint64_t steps = 0, consumed = 0, inputs = 0, dropped = 0;
  bool epoch_written = false;
  uint32_t cur_epoch = 0;
  std::map<uint32_t, wmnet::DsOpen> opens;
  // the input the layer pushed during the current Step (the api tap), attached to the set that Step consumed
  bool in_valid = false;
  uint64_t in_index = 0;
  bool in_has_index = false;
  std::vector<uint8_t> in_data;
  bool tap_installed = false;
};
Tr g;

int popcount16(uint32_t v) {
  int c = 0;
  for (v &= 0xFFFFu; v; v &= v - 1u) ++c;
  return c;
}

uint64_t mono_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

void put(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void put(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  const int n = std::vfprintf(g.f, fmt, ap);
  va_end(ap);
  if (n > 0) g.bytes += uint64_t(n);
}

void put_hex(const uint8_t* p, size_t n) {
  static const char hx[] = "0123456789abcdef";
  char buf[512];
  size_t at = 0;
  for (size_t i = 0; i < n; ++i) {
    buf[at++] = hx[p[i] >> 4];
    buf[at++] = hx[p[i] & 15];
    if (at + 2 > sizeof buf) {
      std::fwrite(buf, 1, at, g.f);
      g.bytes += at;
      at = 0;
    }
  }
  if (at) {
    std::fwrite(buf, 1, at, g.f);
    g.bytes += at;
  }
}

// the api tap: only the station's own input pushes are of interest (ds_push_input; a = ds_epoch, b = index, UINT64_MAX = none)
void api_tap(const wmnet::ApiCall& c) {
  if (!g.f || !c.name || std::strcmp(c.name, "ds_push_input") != 0 || !c.data) return;
  g.in_valid = true;
  g.in_has_index = c.b != UINT64_MAX;
  g.in_index = c.b;
  g.in_data = *c.data;
}

// the O and B lines of an epoch whose first set is about to be written
void write_bind(uint32_t epoch, uint16_t recv_bitmap, uint16_t data_len) {
  auto it = g.opens.find(epoch);
  if (it != g.opens.end()) {
    const wmnet::DsOpen& o = it->second;
    const uint32_t set_len = 4u + uint32_t(o.data_len) * uint32_t(popcount16(o.aid_bitmap));
    put("O seq 00000000 port=%u bitmap=%04x dl=%u set_len=%u aid=%u epoch=%u\n", unsigned(o.port), unsigned(o.aid_bitmap),
        unsigned(o.data_len), set_len, unsigned(o.aid), unsigned(o.ds_epoch));
    const unsigned kids = (o.flags & 1u) ? unsigned(popcount16(o.aid_bitmap & ~1u)) : 0u;
    put("B %u %u %u %" PRIu64 " %" PRIu64 " %u %u\n", unsigned(o.ds_epoch), unsigned(o.aid), unsigned(o.l), uint64_t(o.k),
        uint64_t(o.j), unsigned(o.flags), kids);
  } else {
    // no DS_OPEN seen (a replay session, or tracing began late): the set's own shape stands in; the own aid is not known
    const uint32_t set_len = 4u + uint32_t(data_len) * uint32_t(popcount16(recv_bitmap));
    put("O seq 00000000 port=0 bitmap=%04x dl=%u set_len=%u aid=0 epoch=%u\n", unsigned(recv_bitmap), unsigned(data_len), set_len,
        unsigned(epoch));
    put("B %u 0 0 0 0 0 0\n", unsigned(epoch));
  }
  g.epoch_written = true;
  g.cur_epoch = epoch;
}

bool trace_open(std::string* err) {
  const char* p = std::getenv("NDS_WMNET_DS_TRACE");
  if (!p || !*p) return true;
  g = Tr{};
  g.f = std::fopen(p, "w");
  if (!g.f) {
    if (err) *err = std::string("cannot write the DataSharing trace ") + p;
    return false;
  }
  std::setvbuf(g.f, nullptr, _IOFBF, 1 << 16);
  uint64_t mb = kDefaultCapMb;
  if (const char* m = std::getenv("NDS_WMNET_DS_TRACE_MAX_MB"); m && *m) {
    char* end = nullptr;
    const unsigned long long v = std::strtoull(m, &end, 10);
    if (end != m && v > 0) mb = v;
  }
  g.cap = mb * 1024ull * 1024ull;
  put("# wm_ds trace v1 mode=seq layer=clean\n");
  // the station's own input pushes come through the wmnet api tap; the clean-room interface tracer owns that single slot
  // while BLT2_IFTRACE is set (then no I lines)
  const char* it = std::getenv("BLT2_IFTRACE");
  if (!it || !*it) {
    wmnet::set_api_tap(api_tap);
    g.tap_installed = true;
    g_trace_fn = api_tap;
  }
  std::fflush(g.f);
  return true;
}

}  // namespace

bool open_from_env(std::string* err) {
  close();
  const bool ok = trace_open(err);
  party_open();   // [3.7 P-YEREL-PARTI]
  return ok;
}

bool active() { return g.f != nullptr; }

void note_step_entry() {
  if (!g.f) return;
  ++g.steps;
}

void note_open(const wmnet::DsOpen& o) {
  if (!g.f) return;
  if (g.opens.size() >= kOpensKept && g.opens.find(o.ds_epoch) == g.opens.end()) g.opens.erase(g.opens.begin());
  g.opens[o.ds_epoch] = o;
}

void note_consumed(uint32_t epoch, uint32_t n, uint16_t recv_bitmap, uint16_t data_len, const std::vector<uint8_t>& data) {
  if (!g.f || g.capped) return;
  if (g.bytes >= g.cap) {
    g.capped = true;
    put("# trace cap reached (%" PRIu64 " bytes): no more C / I lines\n", g.bytes);
    std::fflush(g.f);
    return;
  }
  const int have = popcount16(recv_bitmap);
  if (data_len == 0 || data.size() != size_t(have) * size_t(data_len)) {
    ++g.dropped;   // not a set the codec would have accepted; nothing sensible to write
    return;
  }
  if (!g.epoch_written || g.cur_epoch != epoch) write_bind(epoch, recv_bitmap, data_len);
  uint16_t bitmap = recv_bitmap;
  uint32_t dl = data_len;
  if (auto it = g.opens.find(epoch); it != g.opens.end() && it->second.data_len == data_len) bitmap = uint16_t(it->second.aid_bitmap | recv_bitmap);
  const size_t set_len = 4u + size_t(dl) * size_t(popcount16(bitmap));
  std::vector<uint8_t> img(set_len, 0);
  img[0] = uint8_t(bitmap & 0xFF);
  img[1] = uint8_t(bitmap >> 8);
  img[2] = uint8_t(recv_bitmap & 0xFF);
  img[3] = uint8_t(recv_bitmap >> 8);
  size_t from = 0;
  size_t slot = 0;
  for (unsigned aid = 0; aid < 16; ++aid) {
    const bool in_session = (bitmap >> aid) & 1u, got = (recv_bitmap >> aid) & 1u;
    if (in_session) {
      if (got) std::memcpy(img.data() + 4 + slot * dl, data.data() + from, dl);
      ++slot;
    }
    if (got) from += dl;
  }
  put("C %" PRIu64 " %" PRIu64 " %u %04x ", g.steps, mono_us(), unsigned(n), unsigned(n & 0xFFFFu));
  put_hex(img.data(), img.size());
  std::fputc('\n', g.f);
  ++g.bytes;
  ++g.consumed;
  if (g.in_valid) {
    put("I %" PRIu64 " %u %" PRIu64 " ", g.steps, unsigned(n), g.in_has_index ? g.in_index : uint64_t(n));
    put_hex(g.in_data.data(), g.in_data.size());
    std::fputc('\n', g.f);
    ++g.bytes;
    ++g.inputs;
    g.in_valid = false;
  }
  std::fflush(g.f);   // FROZEN-NET E6-3: a killed station keeps the sets it consumed
}

void close() {
  party_close();   // [3.7 P-YEREL-PARTI] first: the tap goes back to the trace's own (or none)
  if (g.tap_installed) wmnet::set_api_tap(nullptr);
  g_trace_fn = nullptr;
  if (g.f) {
    std::fprintf(g.f, "E session_end %" PRIu64 " %" PRIu64 "\n", g.consumed, g.inputs);
    std::fclose(g.f);
  }
  g = Tr{};
}

#else  // an old-layer build: the derived layer C writes NDS_WMNET_DS_TRACE itself

bool open_from_env(std::string*) {
  party_close();
  party_open();   // [3.7 P-YEREL-PARTI] the Party recording does not depend on the layer
  return true;
}
bool active() { return false; }
void note_step_entry() {}
void note_open(const wmnet::DsOpen&) {}
void note_consumed(uint32_t, uint32_t, uint16_t, uint16_t, const std::vector<uint8_t>&) {}
void close() { party_close(); }

#endif

}  // namespace blt2::session::ds_trace
