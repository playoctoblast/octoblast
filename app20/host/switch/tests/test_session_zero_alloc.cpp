// app20/host/switch/tests/test_session_zero_alloc.cpp -- RC 2.2 console fix: the session zeroing window
// (session_zero_alloc.cpp) on the host. The host has no link wraps; the test calls the wrapper halves (Nest, on_alloc)
// the way the Switch wrappers do.
#include "session_zero_alloc.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace za = blt2::switch_host::zero_alloc;

namespace {

// a recycled block: what newlib's malloc hands the second session (the first one's GPU capture flags, 0x8080)
std::vector<unsigned char> dirty(size_t n) { return std::vector<unsigned char>(n, 0x80); }

bool all_zero(const std::vector<unsigned char>& v) {
  for (unsigned char c : v) if (c != 0) return false;
  return true;
}
bool all_dirty(const std::vector<unsigned char>& v) {
  for (unsigned char c : v) if (c != 0x80) return false;
  return true;
}

// the Switch wrapper's shape: Nest around the real call, on_alloc after it
void* wrapped(void* p, size_t n, void (*inner)() = nullptr) {
  {
    za::Nest nest;
    if (inner) inner();
  }
  return za::on_alloc(p, n);
}

}  // namespace

int main() {
  {   // no window: blocks are left as the allocator gave them
    auto b = dirty(4096);
    CHECK(za::on_alloc(b.data(), b.size()) == b.data(), "returns p");
    CHECK(all_dirty(b), "no window, no zeroing");
  }
  {   // window open: zeroed and counted, the NDS-sized block included
    za::Window w;
    auto a = dirty(32);
    auto big = dirty(94130984);   // sizeof(melonDS::NDS) on arm64 (docs/evidence/console_rc22/repro)
    CHECK(wrapped(a.data(), a.size()) == a.data(), "returns p");
    wrapped(big.data(), big.size());
    CHECK(all_zero(a) && all_zero(big), "window: zeroed");
    CHECK(w.stats().allocations == 2 && w.stats().bytes == 32 + 94130984, "window: counted");
    CHECK(za::on_alloc(nullptr, 64) == nullptr && w.stats().allocations == 2, "a failed (nothrow) allocation: nothing");
  }
  {   // nested operator new (libsupc++'s new[] -> new): the inner call is neither zeroed nor counted, the outer one is
    za::Window w;
    static std::vector<unsigned char>* inner_block;
    auto inner = dirty(48);
    inner_block = &inner;
    auto outer = dirty(48);
    wrapped(outer.data(), outer.size(), [] { za::on_alloc(inner_block->data(), inner_block->size()); });
    CHECK(all_dirty(inner), "nested call left alone");
    CHECK(all_zero(outer), "outer call zeroed");
    CHECK(w.stats().allocations == 1 && w.stats().bytes == 48, "counted once");
  }
  {   // another thread is never zeroed, even while the main thread's window is open
    za::Window w;
    auto t_block = dirty(256);
    std::thread t([&] { za::on_alloc(t_block.data(), t_block.size()); });
    t.join();
    CHECK(all_dirty(t_block), "other thread left alone");
    CHECK(w.stats().allocations == 0, "other thread not counted");
  }
  {   // closed again after the window
    auto b = dirty(128);
    za::on_alloc(b.data(), b.size());
    CHECK(all_dirty(b), "window closed: no zeroing");
  }
  std::printf("session zero alloc tests passed\n");
  return 0;
}
