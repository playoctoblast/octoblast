// app20/tests/fuzz/fuzz_spect_link.cpp -- [SEC-4 r3] target spect_link: the spectator lane's record bodies as
// session/spect_link.cpp reads them after the tag (SPEC_OPEN, SPEC_ASSOC, SPEC_SETUP, SPEC_SETS, SPEC_EVENT), and the
// sets of an accepted SPEC_SETS through the SPLR decoder as the spectator session does. byte 0 = record (mod 5).
#include <cstring>
#include <string>
#include <vector>

#include "fz.h"
#include "session/spect_link.h"
#include "spect/splr.h"

namespace sp = blt2::session::spect;

FZ_TARGET(spect_link, 4096, nullptr) {
  if (size == 0) return;
  const uint8_t* b = data + 1;
  const size_t n = size - 1;
  switch (data[0] % 5) {
    case 0: {
      sp::Open o;
      blt2::fz::note(sp::decode_open(b, n, &o));
      if (sp::decode_open(b, n, &o)) FZ_CHECK("spect_link", o.port < 16 && o.aid_bitmap <= 0xFF);
      break;
    }
    case 1: {
      uint32_t e = 0, at = 0;
      std::vector<sp::AssocTable> t;
      blt2::fz::note(sp::decode_assoc(b, n, &e, &at, &t));
      if (sp::decode_assoc(b, n, &e, &at, &t)) FZ_CHECK("spect_link", t.size() >= 1 && t.size() <= 2);
      break;
    }
    case 2: {
      uint32_t e = 0, at = 0;
      std::vector<uint8_t> blk;
      (void)sp::decode_setup(b, n, &e, &at, &blk);
      break;
    }
    case 3: {
      sp::SetsHead s;
      if (!sp::decode_sets(b, n, &s)) break;
      blt2::fz::note(true);
      FZ_CHECK("spect_link", s.data >= b && s.data + s.data_len == b + n);
      blt2::spect::SplrDecoder d;
      std::vector<blt2::spect::SplrSet> out;
      std::vector<uint8_t> exact(s.data, s.data + s.data_len);   // a heap block of exactly the record's size
      if (d.decode(exact.data(), exact.size(), s.count, out) == blt2::spect::SplrError::Ok)
        FZ_CHECK("spect_link", out.size() == s.count);
      break;
    }
    default: {
      sp::Event e;
      blt2::fz::note(sp::decode_event(b, n, &e));
      if (sp::decode_event(b, n, &e)) FZ_CHECK("spect_link", e.aid <= 7 || e.aid == 0xFF);
      break;
    }
  }
}

FZ_SEEDS(spect_link) {
  using blt2::fz::Bytes;
  std::vector<Bytes> out;
  {   // SPEC_OPEN: epoch 1, bss 1, port 15, L 2, aids 0x03, data_len 32, codec 1, chunk 600, batch 100
    Bytes o{0};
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
    out.push_back(o);
  }
  {   // SPEC_ASSOC: one MATCH table, aid 0 present
    Bytes a{1};
    blt2::fz::put32(a, 1);
    blt2::fz::put32(a, 0);
    a.insert(a.end(), {1, 0, 0, 0});
    blt2::fz::put32(a, 1);
    a.insert(a.end(), {0x01, 2, 0, 0});
    Bytes e(36 * 8, 0);
    for (int k = 0; k < 36; ++k) e[size_t(k)] = uint8_t(k + 1);
    a.insert(a.end(), e.begin(), e.end());
    out.push_back(a);
  }
  {   // SPEC_SETUP
    Bytes s{2};
    blt2::fz::put32(s, 1);
    blt2::fz::put32(s, 0);
    blt2::fz::put16(s, 0x128);
    blt2::fz::put16(s, 0);
    s.resize(s.size() + 0x128, 0x11);
    out.push_back(s);
  }
  {   // SPEC_SETS around the first SPLR golden stream
    size_t sets = 0;
    for (const std::string& l : blt2::fz::golden_lines("splr_v1_vectors.txt")) {
      if (l.rfind("SETS ", 0) == 0) sets = std::strtoul(l.c_str() + 5, nullptr, 10);
      if (l.rfind("ENCODED ", 0) != 0 || sets < 1 || sets > 600) continue;
      const Bytes enc = blt2::fz::unhex(l.substr(8));
      Bytes s{3};
      blt2::fz::put32(s, 1);
      blt2::fz::put32(s, 0);
      blt2::fz::put16(s, uint32_t(sets));
      s.push_back(sets == 600 ? 3 : 1);
      s.push_back(1);
      blt2::fz::put64(s, 123456);
      blt2::fz::put32(s, uint32_t(sets - 1));
      s.insert(s.end(), enc.begin(), enc.end());
      if (enc.size() <= 1052) out.push_back(s);
    }
  }
  {   // SPEC_EVENT: JOIN aid 2
    Bytes e{4};
    blt2::fz::put32(e, 1);
    blt2::fz::put32(e, 5);
    e.insert(e.end(), {2, 2, 0, 0});
    blt2::fz::put32(e, 0);
    out.push_back(e);
  }
  return out;
}
