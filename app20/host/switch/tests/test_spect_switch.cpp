// app20/host/switch/tests/test_spect_switch.cpp -- [3.5 SEY-10] the Switch host's spectator pieces (spect_switch.h) and the
// clock rule for a spectator's catch-up (sw1200_policy.h catching_up):
//   * the memory guard's decision (over_cap) and BufferGuard::poll: fires once, never for a gone link, re-armed by a new link
//   * what the link's backlog costs in this process: a deque of session::ReplaySet exactly as spect_link.cpp keeps it, at the
//     guard's cap, for 8 stations with a 4-byte and a 16-byte record (desk malloc: the console's newlib heap is within a few
//     bytes per allocation of it; the numbers go into docs/v35/SEY-10.md)
//   * the clock: a catch-up holds 1785 MHz with the ladder off, whatever the filter, handheld or docked; a forced knob wins;
//     once live the ordinary table applies again (ruling 96-98)
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <string>

#include "spect_switch.h"
#include "sw1200_policy.h"

#if defined(__APPLE__)
#include <malloc/malloc.h>
#endif

// the desk host tests link no session library: the one function BufferGuard::start calls, answering as the real one does for
// an unusable configuration (nullptr + a text); the real one is covered by the session_spect test and the app gates
namespace blt2::session {
std::shared_ptr<SpectatorLink> spectator_link_start(const SpectatorConfig&, std::string* error) {
  if (error) *error = "stub: no session library in the host tests";
  return nullptr;
}
}  // namespace blt2::session

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using namespace blt2;
namespace sp = blt2::switch_host::spect;
namespace pol = blt2::switch_host::sw1200;

class FakeLink final : public session::SpectatorLink {
 public:
  session::SpectatorStatus status() const override {
    session::SpectatorStatus s;
    s.link = "bound";
    s.buffered = buffered;
    return s;
  }
  void stop() override { stopped = true; }
  uint64_t buffered = 0;
  bool stopped = false;
};

void test_decision() {
  CHECK(!sp::over_cap(0));
  CHECK(!sp::over_cap(sp::kBufferedMax));
  CHECK(sp::over_cap(sp::kBufferedMax + 1));
  CHECK(sp::kBufferedMax == 54000);   // 15 minutes at 60 sets/s
  CHECK(sp::over_cap(11, 10) && !sp::over_cap(10, 10));
}

void test_guard() {
  sp::BufferGuard g;
  CHECK(!g.poll());   // no link yet
  auto l = std::make_shared<FakeLink>();
  g.adopt(l);
  l->buffered = 100;
  CHECK(!g.poll());
  CHECK(g.last_buffered() == 100);
  l->buffered = 50000;
  CHECK(!g.poll());
  l->buffered = sp::kBufferedMax + 1;
  CHECK(g.poll());           // fires once
  CHECK(g.tripped());
  CHECK(!g.poll());          // not again for the same link
  CHECK(g.peak_buffered() == sp::kBufferedMax + 1);
  l.reset();                 // the app dropped the link (SpectateStop): nothing to poll
  CHECK(!g.poll());
  CHECK(g.last_buffered() == 0);
  auto l2 = std::make_shared<FakeLink>();
  g.adopt(l2);               // a new watch: armed again
  l2->buffered = sp::kBufferedMax + 5;
  CHECK(g.poll());
  // start() with an unusable configuration (the stub above): no link, nothing remembered
  sp::BufferGuard g2;
  session::SpectatorConfig bad;
  std::string err;
  auto none = g2.start(bad, &err);
  CHECK(!none && !err.empty());
  CHECK(!g2.poll());
}

// what the guard's cap costs: the deque exactly as spect_link.cpp keeps it (std::deque<session::ReplaySet>)
size_t heap_in_use() {
#if defined(__APPLE__)
  malloc_statistics_t st;
  malloc_zone_statistics(nullptr, &st);
  return st.size_in_use;
#else
  return 0;
#endif
}

void measure(size_t n, size_t stations, size_t rec, const char* label) {
  const size_t before = heap_in_use();
  std::deque<session::ReplaySet> q;
  for (size_t i = 0; i < n; ++i) {
    session::ReplaySet r;
    r.n = uint32_t(i);
    r.recv_bitmap = uint16_t((1u << stations) - 1);
    r.data_len = uint16_t(rec);
    r.data.assign(stations * rec, 0x5A);
    q.push_back(std::move(r));
  }
  const size_t after = heap_in_use();
  const double per = after > before ? double(after - before) / double(n) : 0.0;
  std::printf("[spect_switch] %s: %zu sets, %zu stations x %zu B -> heap in use +%.2f MiB (%.0f B per set); sizeof(ReplaySet) %zu\n",
              label, n, stations, rec, double(after - before) / (1024.0 * 1024.0), per, sizeof(session::ReplaySet));
#if defined(__APPLE__)
  CHECK(per > 0 && per < 400);                                       // not a leak-sized number
  CHECK(double(after - before) < 24.0 * 1024.0 * 1024.0);            // the cap stays under 24 MiB even at 16 B x 8
#endif
}

void test_memory() {
  measure(sp::kBufferedMax, 8, 4, "cap, 8 stations, 4-byte records");
  measure(sp::kBufferedMax, 8, 16, "cap, 8 stations, 16-byte records");
  measure(20000, 8, 4, "a whole 5-minute match unconsumed, 8 stations");
}

void test_clock() {
  pol::ClockInputs in;
  in.workers = 2;
  in.in_game = true;
  in.filter = DisplayFilter::Standard;
  // live: the ordinary table (handheld Standart 1224, ladder on)
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1224);
  CHECK(pol::ladder_applies(in));
  // catching up: 1785, no ladder, every filter
  in.catching_up = true;
  for (DisplayFilter f : {DisplayFilter::Standard, DisplayFilter::Crt, DisplayFilter::Hqx, DisplayFilter::Xbrz}) {
    in.filter = f;
    CHECK(pol::choose_play_hz(in) == pol::kPlayHz1785);
    CHECK(!pol::ladder_applies(in));
    CHECK(std::string(pol::clock_reason(in)).find("spectator") == 0);
  }
  // a floor the ladder learned earlier does not matter: still 1785; docked: 1785 (the dock reason wins the text)
  in.filter = DisplayFilter::Crt;
  in.floor_hz = pol::kPlayHz1428;
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1785);
  in.docked = true;
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1785);
  in.docked = false;
  // a forced knob wins over everything (measurement tokens)
  in.knob = pol::ClockKnob::Force1224;
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1224);
  in.knob = pol::ClockKnob::Auto;
  // back to live: the table again, per filter (ruling 96-98), the floor kept
  in.catching_up = false;
  in.floor_hz = 0;
  in.filter = DisplayFilter::Crt;
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1224 && pol::ladder_applies(in));
  in.filter = DisplayFilter::Hqx;
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1428 && !pol::ladder_applies(in));
  in.docked = true;
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1785);   // docked live: 1785 (docking while watching)
  // undocked live again
  in.docked = false;
  in.filter = DisplayFilter::Standard;
  CHECK(pol::choose_play_hz(in) == pol::kPlayHz1224);
}

}  // namespace

int main() {
  test_decision();
  test_guard();
  test_memory();
  test_clock();
  if (g_fail) {
    std::fprintf(stderr, "test_spect_switch: %d FAILED\n", g_fail);
    return 1;
  }
  std::printf("test_spect_switch: all passed\n");
  return 0;
}
