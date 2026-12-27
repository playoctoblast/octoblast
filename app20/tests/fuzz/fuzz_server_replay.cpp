// app20/tests/fuzz/fuzz_server_replay.cpp -- [SEC-4 r3] target server_replay: a server replay file (B5, "BLT2SRP1/2
// {json}\n" + spectator-lane records + trailer) as the app reads a download: srep::check_file (app/replay/
// server_replays.cpp), then every record through the strict decoders the spectator session plays it with
// (session/spect_link.h) and the SETS records' SPLR data through the decoder.
// byte 0 bit 0: 1 = wrap the rest in a well-formed shell (a valid header line from a fuzzed seed, the records as given,
// a correct trailer and SHA-256), so the checks behind the hash run; 0 = the bytes as a file.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "app/lobby_chan.h"
#include "app/replay/server_replays.h"
#include "fz.h"
#include "session/spect_link.h"
#include "spect/splr.h"

namespace srep = blt2::app::srep;
namespace sp = blt2::session::spect;

namespace {
std::vector<uint8_t> with_trailer(std::vector<uint8_t> body) {
  const blt2::app::lchan::Key32 h = blt2::app::lchan::sha256(std::string(body.begin(), body.end()));
  body.insert(body.end(), {0x00, 0x20, 0x00});
  body.insert(body.end(), h.begin(), h.end());
  return body;
}

const char kHead[] =
    "BLT2SRP2 {\"format\":2,\"rev\":2,\"key\":\"watch8\",\"match_id\":\"5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f\","
    "\"sets\":700,\"duration_ms\":11700,\"records\":%d,\"watch\":\"0011223344556677\",\"engine\":\"interp\",\"end\":\"close\","
    "\"players\":[{\"slot\":0,\"aid\":0,\"name\":\"Ali\"},{\"slot\":1,\"aid\":1,\"name\":\"Veli\"}]}\n";

void records(const std::vector<uint8_t>& b, size_t from, size_t end) {
  uint32_t ds = 0, at = 0;
  for (size_t i = from; i + 3 <= end;) {
    const uint8_t t = b[i];
    const size_t len = size_t(b[i + 1]) | size_t(b[i + 2]) << 8;
    if (i + 3 + len > end) break;
    std::vector<uint8_t> body(b.begin() + long(i + 3), b.begin() + long(i + 3 + len));   // its exact size
    switch (t) {
      case 0x0B: {
        sp::Open o;
        (void)sp::decode_open(body.data(), body.size(), &o);
        break;
      }
      case 0x0C: {
        std::vector<uint8_t> blk;
        (void)sp::decode_setup(body.data(), body.size(), &ds, &at, &blk);
        break;
      }
      case 0x0D: {
        sp::SetsHead s;
        if (sp::decode_sets(body.data(), body.size(), &s)) {
          blt2::spect::SplrDecoder d;
          std::vector<blt2::spect::SplrSet> out;
          std::vector<uint8_t> exact(s.data, s.data + s.data_len);
          (void)d.decode(exact.data(), exact.size(), s.count, out);
        }
        break;
      }
      case 0x0E: {
        sp::Event e;
        (void)sp::decode_event(body.data(), body.size(), &e);
        break;
      }
      case 0x0F: {
        std::vector<sp::AssocTable> tabs;
        (void)sp::decode_assoc(body.data(), body.size(), &ds, &at, &tabs);
        break;
      }
      default: break;
    }
    i += 3 + len;
  }
}
}  // namespace

FZ_TARGET(server_replay, 256 * 1024, nullptr) {
  if (size == 0) return;
  std::vector<uint8_t> file;
  if (data[0] & 1) {
    // the records count is the input's own count of [t][len] frames, so "record count" passes for well-framed records
    int n = 0;
    for (size_t i = 1; i + 3 <= size;) {
      const size_t len = size_t(data[i + 1]) | size_t(data[i + 2]) << 8;
      if (i + 3 + len > size) break;
      ++n;
      i += 3 + len;
    }
    char head[sizeof kHead + 16];
    std::snprintf(head, sizeof head, kHead, n);
    file.assign(head, head + std::strlen(head));
    file.insert(file.end(), data + 1, data + size);
    file = with_trailer(std::move(file));
  } else {
    file.assign(data + 1, data + size);
  }
  srep::FileHead h;
  std::string why;
  if (srep::check_file(file, std::string(), &h, &why)) {
    blt2::fz::note(true);
    FZ_CHECK("server_replay", h.records >= 2 && file.size() >= srep::kTrailerBytes);
    size_t nl = 9;
    while (nl < file.size() && file[nl] != 0x0A) ++nl;
    records(file, nl + 1, file.size() - srep::kTrailerBytes);
  }
}

FZ_SEEDS(server_replay) {
  using blt2::fz::Bytes;
  // SPEC_OPEN, SPEC_SETUP, SPEC_SETS (the first SPLR golden stream of 1 set), SPEC_EVENT CLOSE
  Bytes recs;
  auto rec = [&](uint8_t t, const Bytes& body) {
    recs.push_back(t);
    blt2::fz::put16(recs, uint32_t(body.size()));
    recs.insert(recs.end(), body.begin(), body.end());
  };
  {
    Bytes o;
    blt2::fz::put32(o, 1);
    blt2::fz::put32(o, 1);
    o.insert(o.end(), {15, 2});
    blt2::fz::put16(o, 0x03);
    blt2::fz::put16(o, 32);
    o.insert(o.end(), {0, 1, 0, 1});
    blt2::fz::put16(o, 600);
    blt2::fz::put16(o, 100);
    blt2::fz::put16(o, 0);
    blt2::fz::put32(o, 0);
    blt2::fz::put32(o, 0);
    rec(0x0B, o);
  }
  {
    Bytes s;
    blt2::fz::put32(s, 1);
    blt2::fz::put32(s, 0);
    blt2::fz::put16(s, 0x128);
    blt2::fz::put16(s, 0);
    s.resize(s.size() + 0x128, 0x11);
    rec(0x0C, s);
  }
  for (const std::string& l : blt2::fz::golden_lines("splr_v1_vectors.txt")) {
    if (l.rfind("ENCODED ", 0) != 0) continue;
    const Bytes enc = blt2::fz::unhex(l.substr(8));
    Bytes s;
    blt2::fz::put32(s, 1);
    blt2::fz::put32(s, 0);
    blt2::fz::put16(s, 1);
    s.push_back(1);
    s.push_back(1);
    blt2::fz::put64(s, 123456);
    blt2::fz::put32(s, 0);
    s.insert(s.end(), enc.begin(), enc.end());
    rec(0x0D, s);
    break;
  }
  {
    Bytes e;
    blt2::fz::put32(e, 1);
    blt2::fz::put32(e, 1);
    e.insert(e.end(), {1, 0xFF, 0, 0});
    blt2::fz::put32(e, 0);
    rec(0x0E, e);
  }
  Bytes wrapped{1};
  wrapped.insert(wrapped.end(), recs.begin(), recs.end());
  std::vector<Bytes> out{wrapped};
  // the same file whole (mode 0)
  char head[sizeof kHead + 16];
  std::snprintf(head, sizeof head, kHead, 4);
  Bytes f(head, head + std::strlen(head));
  f.insert(f.end(), recs.begin(), recs.end());
  f = with_trailer(f);
  Bytes whole{0};
  whole.insert(whole.end(), f.begin(), f.end());
  out.push_back(whole);
  return out;
}
