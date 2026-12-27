// app20/tests/ds_trace/ds_trace_test.cpp -- [3.6 H-IZ-GUNLUK] the clean layer's NDS_WMNET_DS_TRACE (session/ds_trace.cpp) on synthetic
// sets: no ROM, no emulator, no network. Checks the file's lines and the image layout the gates' readers rely on
// (app20/tools/ds_trace_check.py runs the same file through those readers). argv[1] = keep the trace of the main case there.
#include "session/ds_trace.h"

#include "wm_net.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

namespace dt = blt2::session::ds_trace;

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::string slurp(const std::string& p) {
  std::ifstream f(p);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static std::vector<std::string> lines(const std::string& s) {
  std::vector<std::string> out;
  std::istringstream in(s);
  for (std::string l; std::getline(in, l);) out.push_back(l);
  return out;
}
static int count_prefix(const std::vector<std::string>& v, const char* pre) {
  int n = 0;
  for (const auto& l : v) n += l.rfind(pre, 0) == 0;
  return n;
}
static std::vector<uint8_t> unhex(const std::string& h) {
  std::vector<uint8_t> b;
  for (size_t i = 0; i + 1 < h.size(); i += 2) b.push_back(uint8_t(std::stoi(h.substr(i, 2), nullptr, 16)));
  return b;
}

// a set of `dl`-byte slots for the aids of `recv`, slot k filled with (0x10 * aid + n)
static std::vector<uint8_t> slots(uint16_t recv, uint16_t dl, uint32_t n) {
  std::vector<uint8_t> d;
  for (unsigned aid = 0; aid < 16; ++aid)
    if (recv >> aid & 1u)
      for (unsigned i = 0; i < dl; ++i) d.push_back(uint8_t(0x10u * aid + n + i));
  return d;
}

int main(int argc, char** argv) {
  const std::string tmp = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/ds_trace_test_" + std::to_string(::getpid()) + ".trace";
  std::string err;

  // 1. no variable: nothing opens, every call is inert
  ::unsetenv("NDS_WMNET_DS_TRACE");
  CHECK(dt::open_from_env(&err));
  CHECK(!dt::active());
  dt::note_step_entry();
  dt::note_consumed(1, 1, 1, 4, std::vector<uint8_t>(4, 1));
  dt::close();

#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
  // 2. a session of three stations (aids 0, 1, 3 in the session; a set where aid 3 is missing), an input per set
  ::setenv("NDS_WMNET_DS_TRACE", tmp.c_str(), 1);
  CHECK(dt::open_from_env(&err));
  CHECK(dt::active());
  wmnet::DsOpen o;
  o.ds_epoch = 7; o.bss_epoch = 2; o.port = 14; o.aid = 1; o.aid_bitmap = 0x000B; o.data_len = 32; o.l = 3; o.flags = 1; o.k = 5; o.j = 8;
  dt::note_open(o);
  const uint16_t dl = 32;   // the game's slot size (the gates' readers assume it)
  const uint16_t recvs[3] = {0x000B, 0x0003, 0x000B};
  for (uint32_t n = 5; n < 8; ++n) {
    dt::note_step_entry();
    dt::note_consumed(7, n, recvs[n - 5], dl, slots(recvs[n - 5], dl, n));
  }
  // the file is readable before close (every consumed set is flushed: a killed station keeps its sets)
  {
    const auto v = lines(slurp(tmp));
    CHECK(v.size() >= 6);
    CHECK(v[0] == "# wm_ds trace v1 mode=seq layer=clean");
    CHECK(count_prefix(v, "C ") == 3);
    CHECK(count_prefix(v, "O seq ") == 1);
    CHECK(count_prefix(v, "B ") == 1);
  }
  // an epoch change writes new O / B lines (no DS_OPEN known for 9: the set's own shape stands in)
  dt::note_step_entry();
  dt::note_consumed(9, 1, 0x0003, dl, slots(0x0003, dl, 1));
  // a malformed set (slot bytes that do not match the bitmap) is dropped, not written
  dt::note_consumed(9, 2, 0x0003, dl, std::vector<uint8_t>(3, 0));
  dt::close();
  const auto v = lines(slurp(tmp));
  CHECK(v.size() == 1 + 2 + 3 + 2 + 1 + 1);   // header, O+B, 3 C, O+B, 1 C, E
  CHECK(v[1] == "O seq 00000000 port=14 bitmap=000b dl=32 set_len=100 aid=1 epoch=7");
  CHECK(v[2] == "B 7 1 3 5 8 1 2");
  CHECK(v.back() == "E session_end 4 0");
  // C line: step, mono, n, seq, image
  {
    std::istringstream in(v[3]);
    std::string c, step, mono, n, seq, hex;
    in >> c >> step >> mono >> n >> seq >> hex;
    CHECK(c == "C" && step == "1" && n == "5" && seq == "0005");
    const auto img = unhex(hex);
    CHECK(img.size() == 100);
    CHECK(img[0] == 0x0B && img[1] == 0 && img[2] == 0x0B && img[3] == 0);   // session bitmap, received bitmap
    CHECK(img[4] == 0x00 + 5 && img[36] == 0x10 + 5 && img[68] == 0x30 + 5);    // slots of aids 0, 1, 3 in order
  }
  {   // the second set misses aid 3: its slot is zero, the received bitmap says so, the layout stays
    std::istringstream in(v[4]);
    std::string c, step, mono, n, seq, hex;
    in >> c >> step >> mono >> n >> seq >> hex;
    const auto img = unhex(hex);
    CHECK(n == "6" && img.size() == 100 && img[0] == 0x0B && img[2] == 0x03);
    CHECK(img[4] == 0x06 && img[36] == 0x16);
    bool zero = true;
    for (int i = 68; i < 100; ++i) zero = zero && img[i] == 0;
    CHECK(zero);
  }
  CHECK(v[7] == "B 9 0 0 0 0 0 0");
  CHECK(v[6].rfind("O seq 00000000 port=0 bitmap=0003 dl=32 set_len=68 aid=0 epoch=9", 0) == 0);
  if (argc > 1) {
    std::ofstream(argv[1]) << slurp(tmp);
  }
  ::unlink(tmp.c_str());

  // 3. the size cap: past it one note line, no more sets
  ::setenv("NDS_WMNET_DS_TRACE", tmp.c_str(), 1);
  ::setenv("NDS_WMNET_DS_TRACE_MAX_MB", "1", 1);
  CHECK(dt::open_from_env(&err));
  wmnet::DsOpen big = o;
  big.aid_bitmap = 0x00FF; big.data_len = 256;
  dt::note_open(big);
  for (uint32_t n = 1; n <= 1000; ++n) dt::note_consumed(7, n, 0x00FF, 256, slots(0x00FF, 256, n));   // ~4 KB a line
  dt::close();
  {
    const auto w = lines(slurp(tmp));
    CHECK(count_prefix(w, "# trace cap reached") == 1);
    CHECK(count_prefix(w, "C ") < 1000 && count_prefix(w, "C ") > 100);
    CHECK(w.back().rfind("E session_end", 0) == 0);
  }
  ::unlink(tmp.c_str());
  ::unsetenv("NDS_WMNET_DS_TRACE_MAX_MB");

  // 4. an unwritable path: a clear error, not a crash
  ::setenv("NDS_WMNET_DS_TRACE", "/nonexistent-dir/x.trace", 1);
  CHECK(!dt::open_from_env(&err) && err.find("cannot write") != std::string::npos);
  CHECK(!dt::active());
#else
  // an old-layer build: the derived layer C writes the file; this unit never opens it
  ::setenv("NDS_WMNET_DS_TRACE", tmp.c_str(), 1);
  CHECK(dt::open_from_env(&err));
  CHECK(!dt::active());
  struct stat_probe { static bool exists(const char* p) { std::FILE* f = std::fopen(p, "r"); if (f) std::fclose(f); return f != nullptr; } };
  CHECK(!stat_probe::exists(tmp.c_str()));
#endif
  // 5. [3.7 P-YEREL-PARTI] the Party recording's tap: installed at a session's open only for a Party session (a local peer), only
  // when the recorder says yes, never while BLT2_IFTRACE owns the tap; removed (end) at the close; the trace keeps working beside it
  {
    struct Peer : wmnet::LocalPeer {
      void start(const wmnet::Config&) override {}
      void stop() override {}
      uint64_t now_us() const override { return 0; }
      bool parent_state(const wmnet::ParentState&) override { return true; }
      bool publish_beacon(const wmnet::Beacon&) override { return true; }
      void withdraw_beacon() override {}
      bool assoc_respond(const wmnet::AssocResp&) override { return true; }
      bool send_round(const wmnet::WmRound&) override { return true; }
      bool disassoc(const wmnet::Disassoc&) override { return true; }
      void frame() override {}
      bool ds_open(const wmnet::DsOpen&) override { return true; }
      bool ds_close(const wmnet::DsClose&) override { return true; }
      bool ds_push_input(uint32_t, uint64_t, std::vector<uint8_t>) override { return true; }
      bool ds_take_set(wmnet::DsSet*) override { return false; }
      bool poll_event(wmnet::Event*) override { return false; }
      size_t pending_events() const override { return 0; }
      std::string stats_json() const override { return "{}"; }
    };
    static int begins = 0, ends = 0;
    static bool yes = true;
    static const dt::PartyTap tap{+[]() { ++begins; return yes; }, +[](const wmnet::ApiCall&) {}, +[]() { ++ends; }};
    ::unsetenv("NDS_WMNET_DS_TRACE");
    ::unsetenv("BLT2_IFTRACE");
    dt::set_party_tap(&tap);
    CHECK(dt::open_from_env(&err) && !dt::party_recording() && begins == 0);   // no local peer: not a Party session
    dt::close();
    wmnet::set_local_peer(std::make_shared<Peer>());
    CHECK(dt::open_from_env(&err) && dt::party_recording() && begins == 1);    // a Party session: armed recorder -> installed
    dt::close();
    CHECK(!dt::party_recording() && ends == 1);
    yes = false;
    CHECK(dt::open_from_env(&err) && !dt::party_recording() && begins == 2);   // the recorder declines (not armed): nothing installed
    dt::close();
    CHECK(ends == 1);
    yes = true;
    ::setenv("BLT2_IFTRACE", "1", 1);
    CHECK(dt::open_from_env(&err) && !dt::party_recording() && begins == 2);   // the interface tracer owns the single tap slot
    dt::close();
    ::unsetenv("BLT2_IFTRACE");
#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
    ::setenv("NDS_WMNET_DS_TRACE", tmp.c_str(), 1);
    CHECK(dt::open_from_env(&err) && dt::active() && dt::party_recording() && begins == 3);   // beside the trace
    dt::close();
    CHECK(!dt::active() && !dt::party_recording() && ends == 2);
    ::unlink(tmp.c_str());
    ::unsetenv("NDS_WMNET_DS_TRACE");
#endif
    wmnet::set_local_peer(nullptr);
    dt::set_party_tap(nullptr);
  }
  std::printf("ds_trace_test: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
