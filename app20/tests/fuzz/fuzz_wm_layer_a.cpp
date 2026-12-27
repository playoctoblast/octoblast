// app20/tests/fuzz/fuzz_wm_layer_a.cpp -- [3.7 K-ARAC, SEC4-K9] target wm_layer_a: layer A (the WM layer the session
// calls through app20/session/wm_layer.h) driven through its public entry points only (design notes, not public):
// configure, reset, on_arm9_word, run_events, next_event_time and the service / pacing / stats queries, with the
// network side played by a scripted wmnet::LocalPeer (the Y1 party seam of wp2/net_src/wm_net.h) that hands layer A
// fuzzed relay events.
//
// One source, two programs (WM_A() of wm_layer.h picks the layer):
//   sec4_fuzz_wm_layer_a / fz_wm_layer_a  the old layer A (wp2/net_src/wm_hle.cpp: frozen, Nintendo-derived, owner's Mac
//       only, never in git). Built only where that file exists. Its configure refuses the network backend unless the
//       ROM's ARM7 binary is the one it was written for, so it needs BLT2_FUZZ_ROM=<the game ROM> at run time (read,
//       never copied; only the header and the ARM7 binary are kept in memory). Layer C answers from stubs.
//   sec4_fuzz_wm_station / fz_wm_station  the clean station (wp2/net_src_clean/station*.cpp, -DBLT2_WM_LAYER_CLEAN=1),
//       the layer 3.5+ ships (ruling 266). Needs nothing outside git; a ctest in every host test build.
// This file contains none of the old layer's code and was written without reading it: from our own documents
// (the design notes), our own tracked headers (wm_net*.h, wp2/shim/*.h, wm_ds_hle.h, clean_layers.h) and what
// the layer did in this harness (its reads, its callbacks, its stats). The stubs below stand in for the runner and the
// core, so neither program can share a binary with the app (tests/fuzz/sec4_seeded.cmake, tests/fuzz/CMakeLists.txt).
// The game's side follows the design notes: two system words the ARM9's libraries keep in main RAM (the FIFO tag-10 "ready"
// bit and the console MAC), request 0x00 first and its callback awaited, 0x02's callback awaited before a new 0x00.
// Diagnostics: BLT2_FZ_WMA_DEBUG=1 traces the ops, callbacks and a summary per input (use with --replay <crash file>);
// BLT2_FZ_WMA_READS=1 lists the layer's guest reads outside the harness's buffers.
//
// Threat model: the network is untrusted, the game (the ROM's ARM9 code) is trusted. The input is a program (op % 12):
//   0 REQ    a request block of the catalogue (design notes) in one of ten slots, then its FIFO word
//   1 WORD   a raw tag-10 FIFO word (any address)                                           -> "untrusted game"
//   2 POKE   bytes into one of the game's buffers (parent parameters, game info, send / scan buffers, shared buffer)
//   3 TIME   advance system time and fire every deadline layer A asks for (the scheduler, seam S3)
//   4 EVENT  one relay event: a record body decoded with wm_net_codec and kept only when record_valid (what a
//            malicious relay or LAN host can deliver through wmnet::Client), or a value event (Rejected, Bye, ...)
//   5 ACK    the ARM9 takes the callback: busy flag 0x027FFF96 back to 0, the ARM7->ARM9 FIFO drained
//   6 FIFO   the ARM7->ARM9 FIFO full / not full
//   7 QUERY  the service and pacing calls of layer A (service_wanted, note_service, child_round_phase, ...)
//   8 RESET  reset()
//   9 RECONF teardown (reset + configure "lle") and configure "net" again (the session's teardown)
//  10 FRAME  the frame counter + the peer's frame() + due deadlines
//  11 STATS  stats_json(), session_active(), relay_session_active(), the savestate eligibility hooks
// Bit 7 of REQ's flags byte (or any WORD op) marks the input as an "untrusted game": pointer fields and sizes are then
// left as fuzzed. Otherwise pointers point into the game's own buffers and sizes stay in the documented ranges.
// Invariants (crash, sanitizer report or FZ_CHECK = finding): no write outside main RAM and every ARM7->ARM9 word is
// the mailbox word while the game is trusted; the busy flag reads 1 at every injection; a pump of the scheduler ends
// (no deadline storm); teardown leaves layer A without a session.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "fz.h"
#include "io.h"
#include "runtime_arm.h"
#include "savestate.h"
#include "scheduler.h"
#include "state.h"
#if !(defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN)
#include "wm_ds_hle.h"   // the old layer C's header: only the old program (3.7 V-EKSIK: the public tree does not carry it)
#endif
#include "session/wm_layer.h"
#include "wm_net.h"
#include "wm_net_codec.h"

using namespace wmnet;

#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
#define WMA_NAME "wm_station"
#else
#define WMA_NAME "wm_layer_a"
#endif

// ── the guest and the runner, as layer A sees them (wp2/shim/*.h) ────────────────────────────────────────────────────
namespace {
constexpr uint32_t kRamBase = 0x02000000u, kRamMask = 0x003FFFFFu;   // 4 MiB main RAM, mirrored up to 0x02FFFFFF
constexpr uint32_t kBusy = 0x027FFF96u;                               // the busy flag
// system words the ARM9's own libraries keep in main RAM, seen as layer A's reads in this harness: the ARM9's FIFO
// callback-ready bits (bit 10 = the WM tag registered) and the console's MAC in the firmware user settings
constexpr uint32_t kFifoReady = 0x027FFF88u, kOwnMac = 0x027FFCF4u;
// the game's buffers (our own choice of addresses: layer A follows the pointers)
constexpr uint32_t kSlots = 0x0203AE00u;   // ten request slots, 0x100 apart
constexpr uint32_t kWork = 0x02100000u, kStatus = 0x02100300u, kMailbox = 0x02100C00u;   // §3: 0x300 + 0x900 + rest
constexpr uint32_t kPparam = 0x02101000u, kGinfo = 0x02101100u, kScan = 0x02101200u;
constexpr uint32_t kRx = 0x02102000u, kTx = 0x02103000u, kTx2 = 0x02103800u;

std::vector<uint8_t> g_ram(kRamMask + 1);
uint64_t g_now = 0;
NdsEventCounts g_counts{};
bool g_fifo_full = false;
size_t g_fifo_n = 0;
bool g_trusted = true;        // the game behaves (see the header)
// A trusted game sends request 0x00 first (after every console reset and after 0x02) and waits for its callback; it
// waits for 0x02's callback before it starts over (the WM library's own sequencing)
enum class Init : uint8_t { None, Waiting, Ready, Ending };
Init g_init = Init::None;
uint64_t g_outside_writes = 0, g_injections = 0, g_bad_words = 0, g_busy_not_set = 0;
// the receive buffer of the last 0x0E (kRx, two halves of g_rx_size bytes): a layer write between its end and kTx is
// an overflow of the game's buffer (network data larger than the game asked for)
uint32_t g_rx_size = 0;
uint64_t g_rx_overflow = 0;
struct Hook { NdsSavestateEligibilityHook fn; void* ctx; };
std::vector<Hook> g_hooks;

bool debug_on() {   // BLT2_FZ_WMA_DEBUG: a trace of the ops and of the layer's callbacks on stderr (replay a crash file)
  static const bool on = std::getenv("BLT2_FZ_WMA_DEBUG") != nullptr;
  return on;
}

inline bool in_ram(uint32_t a) { return a >= kRamBase && a < 0x03000000u; }
inline uint8_t& ram(uint32_t a) { return g_ram[a & kRamMask]; }
void wr8(uint32_t a, uint8_t v) { ram(a) = v; }
void wr16(uint32_t a, uint16_t v) { wr8(a, uint8_t(v)); wr8(a + 1, uint8_t(v >> 8)); }
void wr32(uint32_t a, uint32_t v) { wr16(a, uint16_t(v)); wr16(a + 2, uint16_t(v >> 16)); }
uint16_t rd16(uint32_t a) { return uint16_t(ram(a) | (ram(a + 1) << 8)); }
}  // namespace

NdsCpu g_nds_active = NDS_ARM7;
void bus_write_u8_slow(uint32_t a, uint8_t v) {
  if (!in_ram(a)) {
    if (g_outside_writes++ == 0 && debug_on()) std::fprintf(stderr, WMA_NAME ": write outside main RAM %08x\n", a);
    return;
  }
  if (g_rx_size && a >= kRx + 2u * g_rx_size && a < kTx && g_rx_overflow++ == 0 && debug_on())
    std::fprintf(stderr, WMA_NAME ": write past the receive buffer %08x (half size %#x)\n", a, g_rx_size);
  wr8(a, v);
}
void bus_write_u16_slow(uint32_t a, uint16_t v) { bus_write_u8_slow(a, uint8_t(v)); bus_write_u8_slow(a + 1, uint8_t(v >> 8)); }
void bus_write_u32_slow(uint32_t a, uint32_t v) { bus_write_u16_slow(a, uint16_t(v)); bus_write_u16_slow(a + 2, uint16_t(v >> 16)); }
bool bus_debug_copy(int cpu, uint32_t addr, uint8_t* dst, uint32_t size) {
  bool ok = true;
  if (std::getenv("BLT2_FZ_WMA_READS") && (addr < 0x02100000u || addr >= 0x02104000u) && (addr < kSlots || addr >= kSlots + 0xA00u))
    std::fprintf(stderr, WMA_NAME ": read cpu%d %08x (%u bytes)\n", cpu, addr, size);
  for (uint32_t i = 0; i < size; ++i) {
    const uint32_t a = addr + i;
    if (in_ram(a)) dst[i] = ram(a);
    else {
      dst[i] = 0;
      ok = false;
      if (debug_on() && i == 0) std::fprintf(stderr, WMA_NAME ": read outside main RAM %08x (%u bytes)\n", addr, size);
    }
  }
  return ok;
}
uint64_t scheduler_system_timestamp() { return g_now; }
const NdsEventCounts& nds_event_counts() { return g_counts; }
bool nds_ipc_wm_fifo7to9_ready() { return !g_fifo_full && g_fifo_n < 16; }
bool nds_ipc_wm_inject7to9(uint32_t word) {
  if (!nds_ipc_wm_fifo7to9_ready()) return false;
  ++g_fifo_n;
  ++g_injections;
  if (word != ((kMailbox << 6) | 10u)) ++g_bad_words;
  if (rd16(kBusy) != 1) ++g_busy_not_set;
  if (g_init == Init::Waiting && rd16(kMailbox) == 0x0000) g_init = Init::Ready;
  if (g_init == Init::Ending && rd16(kMailbox) == 0x0002) g_init = Init::None;
  if (debug_on())
    std::fprintf(stderr, WMA_NAME ": t=%llu callback %04x %04x %04x %04x\n", (unsigned long long)g_now, rd16(kMailbox), rd16(kMailbox + 2),
                 rd16(kMailbox + 4), rd16(kMailbox + 6));
  return true;
}
void nds_savestate_add_eligibility_hook(NdsSavestateEligibilityHook hook, void* context) {
  g_hooks.push_back(Hook{hook, context});
}
// the runtime identity (session/wm_net_identity.h): a fixed synthetic value, installed as the session does
const char* blt2_net_identity() { return "f0e1d2c3b4a5968778695a4b3c2d1e0f00112233445566778899aabbccddeeff"; }

#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
// the clean station reads the guest with the plain bus reads and tells the clean share layer its role (clean_layers.h);
// the share layer is not part of this program
uint8_t bus_read_u8(uint32_t a) { return in_ram(a) ? ram(a) : 0; }
uint16_t bus_read_u16(uint32_t a) { return uint16_t(bus_read_u8(a) | (bus_read_u8(a + 1) << 8)); }
uint32_t bus_read_u32(uint32_t a) { return uint32_t(bus_read_u16(a)) | (uint32_t(bus_read_u16(a + 2)) << 16); }
namespace blt2_clean {
void share_note_station(bool, uint8_t, uint32_t) {}
void share_note_relay_open(const wmnet::DsOpen&) {}
void share_note_relay_close(const wmnet::DsClose&) {}
}  // namespace blt2_clean
#else
// ── layer C as layer A calls it (wm_ds_hle.h): the native mode, nothing bound ─────────────────────────────────────────
// Layer C is a target of its own (the H1 handlers need the ARM9 register view); here it only answers.
bool nds_wm_ds_configure(bool, std::string*, std::string* desc) {
  if (desc) *desc = "native (fuzz stub)";
  return true;
}
int nds_wm_ds_mode() { return NDS_WM_DS_NATIVE; }
const char* nds_wm_ds_mode_name() { return "native"; }
uint8_t nds_wm_ds_build_salt() { return 0; }
void nds_wm_ds_check_set_mp_data(uint32_t, uint16_t, uint32_t) {}
void nds_wm_ds_note_port_recv(uint16_t) {}
void nds_wm_ds_on_event(const wmnet::Event&) {}
void nds_wm_ds_on_assoc_change() {}
bool nds_wm_ds_close_hold(unsigned*) { return false; }
void nds_wm_ds_reset() {}
uint32_t nds_wm_ds_info_addr() { return 0; }
std::string nds_wm_ds_stats_json() { return "{}"; }
#endif

// ── the relay: a scripted in-process peer ────────────────────────────────────────────────────────────────────────────
namespace {
class FuzzPeer final : public LocalPeer {
public:
  std::deque<Event> q;
  uint64_t sent = 0;
  void start(const Config&) override {}
  void stop() override {}
  uint64_t now_us() const override { return g_now * 1000000ull / 33513982ull; }
  bool parent_state(const ParentState&) override { ++sent; return true; }
  bool publish_beacon(const Beacon&) override { ++sent; return true; }
  void withdraw_beacon() override { ++sent; }
  bool assoc_respond(const AssocResp&) override { ++sent; return true; }
  bool send_round(const WmRound&) override { ++sent; return true; }
  bool disassoc(const Disassoc&) override { ++sent; return true; }
  void frame() override {}
  bool ds_open(const DsOpen&) override { return true; }
  bool ds_close(const DsClose&) override { return true; }
  bool ds_push_input(uint32_t, uint64_t, std::vector<uint8_t>) override { return true; }
  bool ds_take_set(DsSet*) override { return false; }
  bool poll_event(Event* out) override {
    if (q.empty()) return false;
    *out = std::move(q.front());
    q.pop_front();
    return true;
  }
  size_t pending_events() const override { return q.size(); }
  std::string stats_json() const override { return "{}"; }
};

std::shared_ptr<FuzzPeer> g_peer;

// What layer A last told the relay (seen through wmnet's API tap): a relay that answers in the session's own terms
// (EVENT flag bit 6) fills these into the record, so that fuzzed events reach the paths behind the epoch checks.
struct Live {
  uint32_t bss = 0, assoc = 0, round = 0;
  uint16_t req = 0;
  uint8_t aid = 0, slot = 0;
  uint64_t calls = 0;
} g_live;

void tap(const ApiCall& c) {
  ++g_live.calls;
  const std::string n = c.name;
  if (!c.rec) return;
  if (n == "parent_state") { if (auto* r = std::get_if<ParentState>(c.rec)) g_live.bss = r->bss_epoch; }
  else if (n == "publish_beacon") { if (auto* r = std::get_if<Beacon>(c.rec)) g_live.bss = r->bss_epoch; }
  else if (n == "assoc_respond") {
    if (auto* r = std::get_if<AssocResp>(c.rec)) { g_live.assoc = r->assoc_epoch; g_live.aid = r->aid; g_live.slot = r->child_slot; }
  } else if (n == "send_round") { if (auto* r = std::get_if<WmRound>(c.rec)) { g_live.round = r->round; g_live.bss = r->bss_epoch; } }
  else if (n == "assoc_request") { if (auto* r = std::get_if<AssocReq>(c.rec)) { g_live.req = r->req_id; g_live.bss = r->bss_epoch; } }
}

void fill_live(Record& rec) {
  const Live& L = g_live;
  if (auto* r = std::get_if<AssocReq>(&rec)) { r->bss_epoch = L.bss; }
  else if (auto* r = std::get_if<AssocResp>(&rec)) { r->bss_epoch = L.bss; r->req_id = L.req; g_live.assoc = r->assoc_epoch; g_live.aid = r->aid; }
  else if (auto* r = std::get_if<Disassoc>(&rec)) { r->bss_epoch = L.bss; r->assoc_epoch = L.assoc; r->aid = L.aid; }
  else if (auto* r = std::get_if<ParentState>(&rec)) { r->bss_epoch = L.bss; }
  else if (auto* r = std::get_if<MemberEvent>(&rec)) { r->assoc_epoch = L.assoc; r->aid = L.aid; r->slot = L.slot; }
  else if (auto* r = std::get_if<WmRound>(&rec)) { r->bss_epoch = L.bss; r->assoc_epoch = L.assoc; r->round = ++g_live.round; }
  else if (auto* r = std::get_if<WmReply>(&rec)) { r->bss_epoch = L.bss; r->assoc_epoch = L.assoc; r->round = L.round; r->aid = L.aid; }
  else if (auto* r = std::get_if<Beacon>(&rec)) { if (L.bss) r->bss_epoch = L.bss; else g_live.bss = r->bss_epoch; }
  else if (auto* r = std::get_if<DsOpen>(&rec)) { r->bss_epoch = L.bss; r->aid = L.aid; }
  else if (auto* r = std::get_if<DsClose>(&rec)) { r->aid = L.aid; }
}
constexpr const char* kT = WMA_NAME;
constexpr size_t kMaxPump = 20000;   // deadlines fired in one pump before it counts as a storm

// value events and record events, in EventKind order (wm_net.h); rtype 0xFF = no record
struct KindRow { EventKind kind; uint8_t rtype; };
constexpr KindRow kKinds[] = {
    {EventKind::Welcome, rt::WELCOME},      {EventKind::Rejected, 0xFF},
    {EventKind::Bye, 0xFF},                    {EventKind::Stalled, 0xFF},
    {EventKind::Resumed, 0xFF},                {EventKind::Disconnected, 0xFF},
    {EventKind::AssocReq, rt::ASSOC_REQ},   {EventKind::AssocResp, rt::ASSOC_RESP},
    {EventKind::Disassoc, rt::DISASSOC},    {EventKind::ParentState, rt::PARENT_STATE},
    {EventKind::MemberEvent, rt::MEMBER_EVENT}, {EventKind::Round, rt::WM_ROUND},
    {EventKind::Reply, rt::WM_REPLY},       {EventKind::RoundSent, 0xFF},
    {EventKind::Beacon, rt::BEACON},        {EventKind::DsOpen, rt::DS_OPEN},
    {EventKind::DsClose, rt::DS_CLOSE},     {EventKind::Stats, rt::STATS},
    {EventKind::EchoReply, 0xFF},              {EventKind::Marker, 0xFF},
};
constexpr size_t kNumKinds = sizeof(kKinds) / sizeof(kKinds[0]);

// the request catalogue (the ids a trusted game sends)
constexpr uint8_t kIds[] = {0x00, 0x01, 0x02, 0x07, 0x08, 0x0A, 0x0B, 0x0C, 0x0D,
                            0x0E, 0x0F, 0x10, 0x18, 0x19, 0x1D, 0x1E, 0x21, 0x23};

void ack() {
  wr16(kBusy, 0);
  g_fifo_n = 0;
}

// Fire every deadline up to `until` (seam S3). acking: the ARM9 takes each callback right after the event that
// injected it (it clears the busy flag before the next injection).
void pump(uint64_t until, bool acking = false) {
  size_t n = 0;
  for (;;) {
    const uint64_t t = WM_A(next_event_time)();
    if (t == UINT64_MAX || t > until) break;
    FZ_CHECK(kT, ++n <= kMaxPump);
    if (t > g_now) g_now = t;
    g_nds_active = NDS_ARM7;
    WM_A(run_events)(g_now);
    if (acking) ack();
  }
  if (until > g_now) g_now = until;
}

void send_word(uint32_t word) {
  g_nds_active = NDS_ARM9;
  WM_A(on_arm9_word)(word, g_now);
  g_nds_active = NDS_ARM7;
}

// REQ: [slot][id][flags][n][n parameter bytes from +0x02]
void op_req(blt2::fz::Cursor& c) {
  const uint32_t slot = kSlots + 0x100u * (c.u8() % 10);
  const uint8_t idb = c.u8(), flags = c.u8();
  const bool raw = (flags & 0x80) != 0;
  if (raw) g_trusted = false;
  uint16_t id = raw ? uint16_t(idb | ((flags & 0x40) ? 0x100 : 0)) : kIds[idb % sizeof(kIds)];
  if (!raw) {
    if (g_init == Init::Waiting || g_init == Init::Ending) { (void)c.take(c.u8() % 0x3F); return; }   // the game waits
    if (g_init == Init::None) id = 0x00;
    g_init = id == 0x00 ? Init::Waiting : id == 0x02 ? Init::Ending : Init::Ready;
  }
  if (debug_on()) std::fprintf(stderr, WMA_NAME ": request %02x slot %08x%s\n", id, slot, raw ? " (raw)" : "");
  const blt2::fz::Bytes p = c.take(c.u8() % 0x3F);
  wr16(slot, id);
  for (size_t i = 0; i < p.size(); ++i) wr8(slot + 2 + uint32_t(i), p[i]);
  if (!raw) {   // the game's own pointers, and sizes inside the documented ranges
    auto clamp16 = [&](uint32_t off, uint16_t max) { if (rd16(slot + off) > max) wr16(slot + off, uint16_t(rd16(slot + off) % (max + 1))); };
    auto clamp32 = [&](uint32_t off, uint16_t max) { clamp16(off, max); wr16(slot + off + 2, 0); };
    switch (id) {
      case 0x00: wr32(slot + 4, kWork); wr32(slot + 8, kStatus); wr32(slot + 12, kMailbox); break;
      case 0x07: wr32(slot + 4, kPparam); break;
      case 0x0A: wr32(slot + 4, kScan); break;
      case 0x0C: wr32(slot + 4, kScan + (flags & 0x0Cu)); break;
      case 0x0E:
        wr32(slot + 4, kRx); wr32(slot + 12, kTx);
        clamp32(8, 0x400); clamp32(16, 0x400);   // u32 sizes (the station reads +08 / +10 whole)
        g_rx_size = rd16(slot + 8);
        break;
      case 0x0F:
        wr32(slot + 4, (flags & 1) ? kTx2 : kTx);
        clamp16(8, 0x200);
        break;
      case 0x18: wr32(slot + 4, kGinfo); clamp16(8, 0x80); break;
      default: break;
    }
  }
  send_word((slot << 6) | 10u);
}

// EVENT: [kind][len lo][len hi][len body bytes][value u32][reply info: flags, seq u32]
void op_event(blt2::fz::Cursor& c) {
  const KindRow& row = kKinds[c.u8() % kNumKinds];
  const size_t len = c.u16() % 1100;
  const blt2::fz::Bytes body = c.take(len);
  Event ev;
  ev.kind = row.kind;
  ev.value = c.u32();
  const uint8_t rf = c.u8();
  ev.reply.replied = rf & 1;
  ev.reply.from_queue = rf & 2;
  ev.reply.null_reply = rf & 4;
  ev.reply.not_replied = uint8_t((rf >> 3) & 3);
  ev.reply.reply_seq = c.u32();
  ev.reply.discarded_seq = (rf & 0x20) ? ev.reply.reply_seq : 0;
  ev.t_us = g_peer->now_us();
  if (row.rtype != 0xFF) {
    Record r;
    if (decode_body(row.rtype, body.data(), body.size(), &r) != WireError::None || !record_valid(r)) return;
    if (rf & 0x40) {
      fill_live(r);
      if (!record_valid(r)) return;
    }
    ev.rec = std::move(r);
  }
  blt2::fz::note(true);
  g_peer->q.push_back(std::move(ev));
}

void op_poke(blt2::fz::Cursor& c) {
  static constexpr uint32_t kRegions[] = {kPparam, kGinfo, kScan, kTx, kTx2, kWork, kStatus, kMailbox};
  const uint32_t base = kRegions[c.u8() % 8];
  const uint32_t off = c.u8();
  const blt2::fz::Bytes b = c.take(c.u8());
  for (size_t i = 0; i < b.size(); ++i) wr8(base + off + uint32_t(i), b[i]);
}

void op_query(blt2::fz::Cursor& c) {
  const uint8_t m = c.u8();
  if (m & 1) {
    if (WM_A(service_wanted)()) {
      WM_A(note_service)(2130);
      pump(g_now + 2130);
    }
  }
  if (m & 2) {
    uint64_t age = 0;
    uint32_t arr = 0;
    (void)WM_A(child_round_phase)(&age, &arr);
  }
  if (m & 4) (void)WM_A(blocks_turbo)();
  if (m & 8) {
    if (Client* cl = WM_A(relay_client)()) (void)cl->stats();
  }
  if (m & 16) WM_A(note_service)(c.u16());
}

// The game ROM (BLT2_FUZZ_ROM, owner's Mac; read at run time, never copied anywhere): layer A refuses the network
// backend unless the ROM's ARM7 binary is the one it was written for. Without it every input ends at configure.
const std::vector<uint8_t>& rom() {
  static const std::vector<uint8_t> r = [] {
    std::vector<uint8_t> v;
    if (const char* path = std::getenv("BLT2_FUZZ_ROM")) {
      std::ifstream f(path, std::ios::binary);
      v.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    // keep only the header and the ARM7 binary (header +0x30 offset, +0x3C size), moved to +0x200 in this in-memory
    // copy: layer A identifies the ROM by that binary, and hashing all 64 MiB at every configure would dominate
    if (v.size() >= 0x200) {
      auto le32 = [&](size_t o) { return uint32_t(v[o] | (v[o + 1] << 8) | (v[o + 2] << 16) | (uint32_t(v[o + 3]) << 24)); };
      const uint64_t off = le32(0x30), len = le32(0x3C);
      if (off >= 0x200 && off + len <= v.size()) {
        std::vector<uint8_t> small(v.begin(), v.begin() + 0x200);
        small.insert(small.end(), v.begin() + std::ptrdiff_t(off), v.begin() + std::ptrdiff_t(off + len));
        small[0x30] = 0x00; small[0x31] = 0x02; small[0x32] = 0x00; small[0x33] = 0x00;
        v.swap(small);
      }
    }
#if !(defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN)
    if (v.empty()) std::fprintf(stderr, WMA_NAME ": BLT2_FUZZ_ROM unset or unreadable: layer A refuses to configure, every input ends there\n");
#endif
    return v;
  }();
  return r;
}

bool configure_net() {
  std::string err;
  const bool ok = WM_A(configure)(rom(), "net", false, &err);
  if (!ok && debug_on()) std::fprintf(stderr, WMA_NAME ": configure refused: %s\n", err.c_str());
  return ok;
}

void teardown() {
  WM_A(reset)();
  std::string e;
  (void)WM_A(configure)({}, "lle", false, &e);
  FZ_CHECK(kT, !WM_A(session_active)());
}

struct Once {
  Once() {
    // the old layer's own log, one line per session event: quiet unless the caller asked for it (or for the trace)
    if (!debug_on() && !std::getenv("NDS_WMHLE_LOG")) {
#ifdef _WIN32
      _putenv_s("NDS_WMHLE_LOG", "0");
#else
      setenv("NDS_WMHLE_LOG", "0", 0);
#endif
    }
    g_peer = std::make_shared<FuzzPeer>();
    set_local_peer(g_peer);
    set_api_tap(tap);
  }
};
}  // namespace

static void run_one(const uint8_t* data, size_t size) {
  static Once once;
  std::fill(g_ram.begin(), g_ram.end(), uint8_t(0));
  g_now = 1000000;
  g_counts = NdsEventCounts{};
  g_fifo_full = false;
  g_fifo_n = 0;
  g_trusted = true;
  g_init = Init::None;
  g_outside_writes = g_injections = g_bad_words = g_busy_not_set = g_rx_overflow = 0;
  g_rx_size = 0;
  g_peer->q.clear();
  g_live = Live{};
  if (!configure_net()) {
    teardown();
    return;
  }
  wr32(kFifoReady, 1u << 10);
  for (uint32_t i = 0; i < 6; ++i) wr8(kOwnMac + i, uint8_t(0x10 + i));
  WM_A(reset)();
  blt2::fz::Cursor c(data, size);
  while (c.more()) {
    const uint8_t op = uint8_t(c.u8() % 12);
    if (debug_on()) std::fprintf(stderr, WMA_NAME ": op %u at byte %zu, t=%llu\n", op, c.p - 1, (unsigned long long)g_now);
    switch (op) {
      case 0: op_req(c); break;
      case 1: g_trusted = false; send_word((c.u32() & ~0x3Fu) | 10u); break;
      case 2: op_poke(c); break;
      case 3: {
        const uint8_t mode = c.u8();
        const uint32_t d = (mode & 2) ? c.u32() % 3000000u : uint32_t(c.u16()) * 16u;
        pump(g_now + d, (mode & 1) != 0);
        break;
      }
      case 4: op_event(c); break;
      case 5: ack(); break;
      case 6: {
        const uint8_t f = c.u8();
        g_fifo_full = (f & 1) != 0;
        if (f & 2) wr32(kFifoReady, (f & 4) ? 0u : (1u << 10));   // the ARM9 unregisters / registers the WM tag
        break;
      }
      case 7: op_query(c); break;
      case 8: WM_A(reset)(); g_init = Init::None; break;   // a console reset: the game starts over
      case 9:
        teardown();
        if (!configure_net()) { teardown(); return; }
        wr32(kFifoReady, 1u << 10);
        WM_A(reset)();
        g_init = Init::None;
        break;
      case 10: {
        ++g_counts.vblank9;
        ++g_counts.vblank7;
        g_peer->frame();
        pump(g_now + 560190);   // one frame of system time
        break;
      }
      case 11: {
        (void)WM_A(stats_json)();
        (void)WM_A(session_active)();
        (void)WM_A(relay_session_active)();
        for (const Hook& h : g_hooks) { std::string why; (void)h.fn(h.ctx, &why); }
        break;
      }
    }
    if (g_trusted) {
      FZ_CHECK(kT, g_outside_writes == 0);
      FZ_CHECK(kT, g_rx_overflow == 0);
      FZ_CHECK(kT, g_bad_words == 0);
    }
    FZ_CHECK(kT, g_busy_not_set == 0);
  }
  if (debug_on())
    std::fprintf(stderr, WMA_NAME ": %zu bytes, trusted %d, injections %llu, peer sends %llu, client calls %llu, events left %zu, net %d, outside writes %llu\n",
                 size, int(g_trusted), (unsigned long long)g_injections, (unsigned long long)g_peer->sent,
                 (unsigned long long)g_live.calls, g_peer->q.size(),
                 int(WM_A_NET), (unsigned long long)g_outside_writes);
  if (debug_on()) std::fprintf(stderr, WMA_NAME ": stats %s\n", WM_A(stats_json)().c_str());
  teardown();
}

// ── seeds: two sessions in the documented order (a parent and a child), built with our own codec ───────────────────
namespace {
struct Prog {
  blt2::fz::Bytes b;
  void req(uint8_t slot, uint8_t id, std::initializer_list<uint8_t> params, uint8_t flags = 0) {
    uint8_t idx = 0;
    for (uint8_t i = 0; i < sizeof(kIds); ++i) if (kIds[i] == id) idx = i;
    b.insert(b.end(), {0, slot, idx, flags, uint8_t(params.size())});
    b.insert(b.end(), params);
  }
  void time(uint32_t cycles, bool acking = true) {
    b.push_back(3);
    b.push_back(uint8_t(2 | (acking ? 1 : 0)));
    blt2::fz::put32(b, cycles);
  }
  void frames(int n) { for (int i = 0; i < n; ++i) { b.push_back(10); b.push_back(5); } }
  void event(uint8_t kind_index, const Record* r, uint32_t value = 0) {
    blt2::fz::Bytes body;
    if (r) { Writer w(body); encode_body(*r, w); }
    b.push_back(4);
    b.push_back(kind_index);
    blt2::fz::put16(b, uint32_t(body.size()));
    b.insert(b.end(), body.begin(), body.end());
    blt2::fz::put32(b, value);
    b.push_back(0x41);   // replied, the session's own epochs
    blt2::fz::put32(b, 1);
  }
  void poke(uint8_t region, uint8_t off, const blt2::fz::Bytes& v) {
    b.insert(b.end(), {2, region, off, uint8_t(v.size())});
    b.insert(b.end(), v.begin(), v.end());
  }
  void query() { b.insert(b.end(), {7, 0x1F, 0x52, 0x08}); b.push_back(11); }
};

constexpr std::array<uint8_t, 6> kMacP{0x00, 0x09, 0xBF, 0x11, 0x22, 0x01}, kMacC{0x00, 0x09, 0xBF, 0x11, 0x22, 0x02};

// a parent parameter block with lobby / match values (no ROM bytes)
blt2::fz::Bytes pparam_bytes(bool match) {
  blt2::fz::Bytes v(0x40, 0);
  auto w16 = [&](size_t o, uint16_t x) { v[o] = uint8_t(x); v[o + 1] = uint8_t(x >> 8); };
  w16(0x08, 0x0700);                  // ggid
  w16(0x0C, match ? 0x29 : 0x28);     // tgid
  w16(0x0E, match ? 1 : 0);           // entry open at the start
  w16(0x10, match ? 7 : 15);          // the most children
  w16(0x16, match ? 0 : 1);           // the MB-lobby flag
  w16(0x18, match ? 0xDB : 0xCF);     // beacon period (1 024 us units)
  w16(0x32, 7);                       // channel
  w16(0x34, match ? 0x200 : 0x100);   // parent MP size
  w16(0x36, match ? 0x30 : 0x08);     // child MP size
  return v;
}

blt2::fz::Bytes parent_seed(bool match) {
  Prog p;
  p.req(0, 0x00, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  p.time(3000);
  for (uint8_t ch : {1, 7, 13}) { p.req(1, 0x1E, {3, 0, 0x11, 0, ch, 0, 30, 0}); p.time(1010000); }
  p.req(2, 0x1D, {0, 0, 0xFF, 0xFF, 0, 0, 0x28, 0, 0, 0, 5, 0, 0, 0, 0x28, 0, 0, 0});
  p.time(3000);
  p.poke(0, 0, pparam_bytes(match));
  p.req(3, 0x07, {0, 0, 0, 0, 0, 0});
  p.time(3000);
  p.req(4, 0x19, {0, 0, 1, 0});
  p.time(3000);
  p.req(5, 0x08, {0, 0, 1, 0});
  Welcome w; w.role = 0; w.slot = 0; w.mode = 0; w.t_drop_ms = 4500;
  Record rw = w;
  p.event(0, &rw);
  p.time(6000);
  AssocReq a; a.bss_epoch = 1; a.assoc_epoch = 7; a.req_id = 1; a.child_slot = 1; a.mac = kMacC;
  Record ra = a;
  p.event(6, &ra);
  p.time(20000);
  p.req(6, 0x0E, match ? std::initializer_list<uint8_t>{0, 0, 0, 0, 0, 0, 0xC0, 0x01, 0, 0, 0, 0, 0, 0, 0x20, 0x02, 0, 0, 3, 0x1E}
                       : std::initializer_list<uint8_t>{0, 0, 0, 0, 0, 0, 0x60, 0x01, 0, 0, 0, 0, 0, 0, 0x20, 0x01, 0, 0, 7, 0x1E});
  p.time(3000);
  for (int r = 0; r < 6; ++r) {
    p.poke(3, 0, {uint8_t(r), 1, 2, 3, 4, 5, 6, 7});
    p.req(uint8_t(7 + (r & 1)), 0x0F, {0, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0xFE, 0xFF, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0, 0x10, 0x20, 0x00, 0x02, 0, 0, 0, 0});
    WmReply rep; rep.bss_epoch = 1; rep.assoc_epoch = 7; rep.round = uint32_t(r + 1); rep.aid = 1;
    Packet pk; pk.dest = 1; pk.port = 1; pk.prio = 3; pk.data = {uint8_t(r), 9, 9, 9};
    rep.pkts.push_back(pk);
    Record rr = rep;
    p.event(12, &rr);
    p.frames(1);
    p.query();
  }
  p.poke(1, 0, blt2::fz::Bytes(0x70, 0x5A));
  p.req(9, 0x18, {0, 0, 0, 0, 0, 0, 0x70, 0, 0, 0, 0, 0x07, 0, 0, 0x28, 0, 0, 0, 0x0B, 0});
  p.time(6000);
  p.req(0, 0x23, {0, 0, 3, 0, 0, 0, 1, 0, 1, 0});
  p.time(3000);
  p.req(1, 0x21, {0, 0, 0, 0});
  p.time(3000);
  MemberEvent me; me.slot = 1; me.aid = 1; me.event = member_event::GONE; me.assoc_epoch = 7;
  Record rme = me;
  p.event(10, &rme);
  Disassoc d; d.bss_epoch = 1; d.assoc_epoch = 7; d.aid = 1; d.origin = disassoc_origin::RELAY_TIMEOUT; d.child_slot = 1;
  Record rd = d;
  p.event(8, &rd);
  p.frames(3);
  p.req(2, 0x01, {});
  p.time(3000);
  p.req(3, 0x02, {});
  p.time(3000);
  return p.b;
}

blt2::fz::Bytes child_seed() {
  Prog p;
  p.req(0, 0x00, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  p.time(3000);
  Welcome w; w.role = 1; w.slot = 1; w.t_drop_ms = 4500;
  Record rw = w;
  p.event(0, &rw);
  // the beacon a lobby parent publishes: pparam = block[0..0x38) + MAC + 2 zero bytes; ginfo = the
  // 16-byte game-info record header + 0x70 bytes of (synthetic) game info
  Beacon bc; bc.bss_epoch = 1; bc.version = 1; bc.flags = 3; bc.pparam = pparam_bytes(false);
  std::copy(kMacP.begin(), kMacP.end(), bc.pparam.begin() + 0x38);
  bc.ginfo = {1, 0, 1, 0, 0x00, 0x07, 0, 0, 0x28, 0, 0x70, 0x03, 0x00, 0x01, 0x08, 0x00};
  bc.ginfo.resize(16 + 0x70, 0x5A);
  Record rb = bc;
  p.event(14, &rb);
  for (uint8_t ch : {7, 13, 1}) {
    p.req(1, 0x0A, {ch, 0, 0, 0, 0, 0, 0x0A, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    p.time(600000);   // scan answers come 0-13 frames later
  }
  p.req(2, 0x0B, {});
  p.time(600000);
  p.req(3, 0x0C, {0, 0, 0, 0, 0, 0});
  p.time(600000);
  AssocResp ar; ar.bss_epoch = 1; ar.assoc_epoch = 7; ar.req_id = 1; ar.child_slot = 1; ar.result = assoc_result::OK; ar.aid = 1;
  ar.parent_max = 0x100; ar.child_max = 8;
  Record rar = ar;
  p.time(5000);
  p.event(7, &rar);
  p.time(20000);
  ParentState ps; ps.bss_epoch = 1; ps.state = parent_state::MP_STARTED; ps.entry_open = true; ps.max_entry = 7;
  ps.parent_max = 0x100; ps.child_max = 8; ps.mac = kMacP;
  Record rps = ps;
  p.event(9, &rps);
  p.req(4, 0x0E, {0, 0, 0, 0, 0, 0, 0x40, 0x01, 0, 0, 0, 0, 0, 0, 0x20, 0, 0, 0, 7, 0x1E});
  p.time(3000);
  for (int r = 0; r < 6; ++r) {
    WmRound wr; wr.bss_epoch = 1; wr.assoc_epoch = 7; wr.round = uint32_t(r + 1);
    Packet pk; pk.dest = 0xFE; pk.port = 1; pk.prio = 3; pk.data.assign(8, uint8_t(r));
    wr.pkts.push_back(pk);
    Record rr = wr;
    p.event(11, &rr);
    p.poke(3, 0, {uint8_t(r), 1, 2, 3, 4, 5});
    p.req(uint8_t(5 + (r & 1)), 0x0F, {0, 0, 0, 0, 0, 0, 6, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0, 0x10, 0x20, 0x00, 0x02, 0, 0, 0, 0});
    p.frames(1);
    p.query();
  }
  DsOpen o; o.ds_epoch = 1; o.bss_epoch = 1; o.port = 14; o.aid = 1; o.aid_bitmap = 0x3; o.data_len = 8; o.l = 2;
  Record ro = o;
  p.event(15, &ro);
  ps.state = parent_state::ENDED;
  rps = ps;
  p.event(9, &rps);
  p.frames(3);
  p.req(7, 0x10, {});
  p.time(3000);
  p.req(8, 0x0D, {0, 0, 1, 0});
  p.time(6000);
  p.event(2, nullptr, 0);
  p.req(9, 0x01, {});
  p.time(3000);
  p.req(0, 0x02, {});
  p.time(3000);
  return p.b;
}
}  // namespace


// one source, two programs: the old layer A (frozen; owner's Mac) and the clean station (wp2/net_src_clean)
#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
FZ_TARGET(wm_station, 4096, nullptr) { run_one(data, size); }
FZ_SEEDS(wm_station) { return {parent_seed(false), parent_seed(true), child_seed()}; }
#else
FZ_TARGET(wm_layer_a, 4096, nullptr) { run_one(data, size); }
FZ_SEEDS(wm_layer_a) { return {parent_seed(false), parent_seed(true), child_seed()}; }
#endif
