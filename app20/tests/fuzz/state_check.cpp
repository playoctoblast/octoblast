// app20/tests/fuzz/state_check.cpp -- [3.7 X-GUVENLIK] local tool: real state containers ("B2DZ") against the header rules
// (session/durum_box.*) and the state validator (session/state_guard.*). A validator rule that refuses a state a console really
// made is a bug, and the synthetic states of the ctests cannot show that.
//   state_check ROM SAVE OUTDIR|- LIST      LIST = a text file, one path per line (a container, or a raw seed *.state); "-" = write no raw states
// For every container: it opens (identity not compared), its state passes the validator and the code comparison; the same bytes
// with the point byte changed, and the state with one bit of the program changed, are refused. A delta needs its base in the list before it. OUTDIR gets the raw states (ROM-derived: outside git).
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "FreeBIOS.h"
#include "NDS.h"
#include "NDSCart.h"
#include "durum_box.h"
#include "state_guard.h"

using namespace melonDS;
namespace dz = blt2::session::durum;

namespace {
std::vector<u8> read_all(const std::string& p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<u8>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 5) {
    std::fprintf(stderr, "usage: state_check ROM SAVE OUTDIR|- LIST\n");
    return 2;
  }
  NDSArgs args;
  args.Firmware = Firmware(0);
  args.JIT = std::nullopt;
  args.GDB = std::nullopt;
  args.Renderer = nullptr;
  void* mem = ::operator new(sizeof(NDS), std::align_val_t(alignof(NDS)));
  std::memset(mem, 0, sizeof(NDS));
  NDS* g = new (mem) NDS(std::move(args), nullptr);
  const std::vector<u8> rom = read_all(argv[1]), save = read_all(argv[2]);
  NDSCart::NDSCartArgs ca;
  ca.SRAM = std::make_unique<u8[]>(save.size());
  std::memcpy(ca.SRAM.get(), save.data(), save.size());
  ca.SRAMLength = u32(save.size());
  auto cart = NDSCart::ParseROM(rom.data(), u32(rom.size()), nullptr, std::move(ca));
  if (!cart) {
    std::fprintf(stderr, "the game file was refused\n");
    return 2;
  }
  g->SetNDSCart(std::move(cart));
  g->RegisterEventFuncs(Event_WMHLE, nullptr, {+[](void*, u32) {}});   // as session/adapter.cpp e6_attach does
  g->Reset();
  const blt2::state_guard::Env env = blt2::state_guard::env_from(*g);
  std::fprintf(stderr, "cartridge checksum %08x (the validator's: %08x)\n", env.cart_checksum, blt2::state_guard::game_code().cart);
  std::map<std::string, std::vector<uint8_t>> states;
  std::ifstream list(argv[4]);
  std::string path;
  int n = 0, bad = 0, with_digest = 0, point_kept = 0, out_n = 0, seeds = 0, seeds_code = 0;
  while (std::getline(list, path)) {
    if (path.empty()) continue;
    ++n;
    const std::vector<u8> b = read_all(path);
    if (path.size() > 6 && path.compare(path.size() - 6, 6, ".state") == 0) {   // a replay's seed (fuzz_seed_extract): the validator only
      std::string e;
      const bool code = blt2::state_guard::check_code(b.data(), b.size(), env, blt2::state_guard::game_code(), &e);
      seeds_code += code ? 1 : 0;
      ++seeds;
      if (blt2::state_guard::check(b.data(), b.size(), env, &e)) continue;
      std::fprintf(stderr, "seed %d refused: %s\n", n, e.c_str());
      ++bad;
      continue;
    }
    dz::Header h;
    dz::Opened o;
    std::string err;
    const std::vector<uint8_t>* base = nullptr;
    bool ok = dz::check_header(b.data(), b.size(), dz::Expect{}, &h, &err);
    if (ok && h.kind == dz::Kind::Delta) {
      const auto it = states.find(dz::hex(h.base_sha));
      if (it == states.end()) {
        std::fprintf(stderr, "container %d: its base is not in the list before it\n", n);
        ++bad;
        continue;
      }
      base = &it->second;
    }
    ok = ok && dz::open(b.data(), b.size(), dz::Expect{}, base, &o, &err);
    if (ok) ok = blt2::state_guard::check(o.state.data(), o.state.size(), env, &err);
    if (ok) ok = blt2::state_guard::check_code(o.state.data(), o.state.size(), env, blt2::state_guard::game_code(), &err);
    if (!ok) {
      std::fprintf(stderr, "container %d refused: %s\n", n, err.c_str());
      ++bad;
      continue;
    }
    std::vector<uint8_t> t = o.state;   // one bit of the ARM9 program changed: refused
    t[16 + 16 + 4 + 0x1000] ^= 1;
    if (blt2::state_guard::check_code(t.data(), t.size(), env, blt2::state_guard::game_code(), &err)) {
      std::fprintf(stderr, "container %d: passes with changed code\n", n);
      ++point_kept;
    }
    if (!dz::meta_get(o.meta, dz::kHeadKey).empty()) ++with_digest;
    std::vector<u8> x = b;
    x[9] ^= 3;
    dz::Opened o2;
    if (dz::open(x.data(), x.size(), dz::Expect{}, base, &o2, &err)) {
      std::fprintf(stderr, "container %d: opens with another point\n", n);
      ++point_kept;
    }
    if (std::strcmp(argv[3], "-") != 0) {
      char f[32];
      std::snprintf(f, sizeof f, "/s%04d.state", ++out_n);
      std::ofstream(std::string(argv[3]) + f, std::ios::binary).write(reinterpret_cast<const char*>(o.state.data()), std::streamsize(o.state.size()));
    }
    if (h.kind == dz::Kind::Full || states.size() < 64) states[dz::hex(h.state_sha)] = std::move(o.state);
  }
  std::printf("%d files (%d replay seeds, %d of them with the program in place): %d refused, %d pass changed, %d carry the header digest\n", n,
              seeds, seeds_code, bad, point_kept, with_digest);
  return bad || point_kept ? 1 : 0;
}
