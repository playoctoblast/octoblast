// app20/tests/app_tests/test_durum_box.cpp -- [DURUM-CEKIRDEK] the round-start state container (session/durum_box.*):
// sha256 known answers, a full and a delta round trip, every refusal of design §3.6 items 1-3 (identity, caps before any
// decompression, sha256), and the golden vectors under tests/golden/durum/ (synthetic bytes: no ROM, no player data).
//
// Regenerate the golden files (only when the layout version changes): BLT2_DURUM_GOLDEN_WRITE=<dir> ./app_tests durum_box
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

#include "session/durum_box.h"
#include "test_main.h"

using namespace blt2::session::durum;

namespace {

std::vector<uint8_t> bytes_of(const char* s) { return std::vector<uint8_t>(s, s + std::strlen(s)); }

// a synthetic "state": mostly a repeating pattern with a pseudo-random sprinkle, so zstd has work and a delta is small
std::vector<uint8_t> synth_state(size_t n, uint32_t seed) {
  std::vector<uint8_t> v(n);
  uint32_t x = 0x9E3779B9u;
  for (size_t i = 0; i < n; ++i) {
    x = x * 1664525u + 1013904223u;
    v[i] = (i % 61 == 0) ? uint8_t(x >> 24) : uint8_t(i * 7);
  }
  for (size_t i = seed % 97; i < n; i += 4093) v[i] ^= uint8_t(seed + i);   // the "next round" differs here and there
  return v;
}

struct Fix {
  std::vector<uint8_t> base, state, layerc, meta, app;
  Header h;
};

Header header_for(const std::vector<uint8_t>& st, Kind k, Point p, uint32_t e, uint32_t n) {
  Header h;
  h.kind = k;
  h.point = p;
  h.ds_epoch = e;
  h.n = n;
  h.state_len = uint32_t(st.size());
  h.state_sha = sha256(st.data(), st.size());
  h.ss_major = 14;
  h.ss_minor = 0;
  h.engine_flags = 1;
  h.static_id = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
  h.class_id = "v3test";
  h.game_sha1 = "0123456789abcdef0123456789abcdef01234567";
  return h;
}

Expect expect_for(const Header& h) {
  Expect w;
  w.static_id = h.static_id;
  w.class_id = h.class_id;
  w.game_sha1 = h.game_sha1;
  w.ss_major = h.ss_major;
  w.ss_minor = h.ss_minor;
  w.state_len = h.state_len;
  return w;
}

bool make_full(const std::vector<uint8_t>& st, const std::vector<uint8_t>& lc, const std::vector<uint8_t>& meta,
               std::vector<uint8_t>* out, Header* hout = nullptr) {
  Header h = header_for(st, Kind::Full, Point::R, 7, 1200);
  std::string err;
  const bool ok = build(h, {{Tag::State, Codec::Zstd, 1, &st}, {Tag::LayerC, Codec::Raw, 1, &lc}, {Tag::Meta, Codec::Raw, 1, &meta}},
                        nullptr, out, &err);
  if (!ok) std::fprintf(stderr, "make_full: %s\n", err.c_str());
  if (hout) *hout = h;
  return ok;
}

bool make_delta(const std::vector<uint8_t>& base, const std::vector<uint8_t>& st, const std::vector<uint8_t>& lc,
                const std::vector<uint8_t>& meta, const std::vector<uint8_t>* app, std::vector<uint8_t>* out,
                Header* hout = nullptr) {
  Header h = header_for(st, Kind::Delta, Point::J, 7, 4321);
  h.base_epoch = 7;
  h.base_n = 1200;
  h.base_sha = sha256(base.data(), base.size());
  h.flags = kFlagCartSaveBlank;
  std::vector<BlobIn> in = {{Tag::State, Codec::ZstdPatch, 1, &st}, {Tag::LayerC, Codec::Raw, 1, &lc}, {Tag::Meta, Codec::Raw, 1, &meta}};
  if (app) in.push_back({Tag::App, Codec::Zstd, 1, app});
  std::string err;
  const bool ok = build(h, in, &base, out, &err);
  if (!ok) std::fprintf(stderr, "make_delta: %s\n", err.c_str());
  if (hout) *hout = h;
  return ok;
}

// refused with a reason that contains `why`
bool refused(const std::vector<uint8_t>& c, const Expect& w, const std::vector<uint8_t>* base, const char* why) {
  Opened o;
  std::string err;
  if (open(c.data(), c.size(), w, base, &o, &err)) {
    std::fprintf(stderr, "expected a refusal (%s), it opened\n", why);
    return false;
  }
  if (err.find(why) == std::string::npos) {
    std::fprintf(stderr, "refused for \"%s\", wanted \"%s\"\n", err.c_str(), why);
    return false;
  }
  return true;
}

void put32(std::vector<uint8_t>* v, size_t at, uint32_t x) {
  for (int i = 0; i < 4; ++i) (*v)[at + i] = uint8_t(x >> (8 * i));
}

}  // namespace

TEST(durum_box_sha256_known_answers) {
  // FIPS 180-4 / NIST CAVP short messages
  CHECK_EQ(hex(sha256(nullptr, 0)), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  const auto abc = bytes_of("abc");
  CHECK_EQ(hex(sha256(abc.data(), abc.size())), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  const auto two = bytes_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");
  CHECK_EQ(hex(sha256(two.data(), two.size())), std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
  std::vector<uint8_t> mil(1000000, 'a');
  CHECK_EQ(hex(sha256(mil.data(), mil.size())), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

TEST(durum_box_full_and_delta_round_trip) {
  const auto base = synth_state(300000, 1), st = synth_state(300000, 2);
  const auto lc = bytes_of("share v1\nepoch 7\nnext_n 4322\n"), meta = bytes_of("ram_fnv 0123456789abcdef\nframe 9000\n");
  const auto app = bytes_of("{\"karne\":[]}");
  std::vector<uint8_t> full, delta;
  Header hf, hd;
  CHECK(make_full(base, lc, meta, &full, &hf));
  CHECK(make_delta(base, st, lc, meta, &app, &delta, &hd));
  CHECK(full.size() < base.size());
  CHECK(delta.size() < full.size());
  Opened o;
  std::string err;
  CHECK(open(full.data(), full.size(), expect_for(hf), nullptr, &o, &err));
  CHECK(o.state == base);
  CHECK(o.layerc == lc);
  CHECK(o.meta == meta);
  CHECK(o.app.empty());
  CHECK(o.h.kind == Kind::Full && o.h.point == Point::R && o.h.ds_epoch == 7 && o.h.n == 1200);
  Opened d;
  CHECK(open(delta.data(), delta.size(), expect_for(hd), &base, &d, &err));
  CHECK(d.state == st);
  CHECK(d.app == app);
  CHECK(d.h.flags == kFlagCartSaveBlank);
  CHECK(d.h.base_n == 1200 && d.h.n == 4321);
  CHECK_EQ(meta_get(d.meta, "ram_fnv"), std::string("0123456789abcdef"));
  CHECK_EQ(meta_get(d.meta, "frame"), std::string("9000"));
  CHECK_EQ(meta_get(d.meta, "fram"), std::string());
  // the empty Expect checks nothing; the header alone parses the same
  Header only;
  CHECK(check_header(delta.data(), delta.size(), Expect{}, &only, &err));
  CHECK_EQ(only.blobs.size(), size_t(4));
}

TEST(durum_box_refusals_identity) {
  const auto st = synth_state(50000, 3);
  const auto lc = bytes_of("share v1\n"), meta = bytes_of("ram_fnv 1\n");
  std::vector<uint8_t> c;
  Header h;
  CHECK(make_full(st, lc, meta, &c, &h));
  Expect w = expect_for(h);
  w.static_id[0] = 'f';
  CHECK(refused(c, w, nullptr, "static identity"));
  w = expect_for(h);
  w.class_id = "v3other";
  CHECK(refused(c, w, nullptr, "room class"));
  w = expect_for(h);
  w.game_sha1[3] = 'x';
  CHECK(refused(c, w, nullptr, "game file"));
  w = expect_for(h);
  w.ss_minor = 1;
  CHECK(refused(c, w, nullptr, "savestate version"));
  w = expect_for(h);
  w.state_len += 1;
  CHECK(refused(c, w, nullptr, "this build's"));
}

TEST(durum_box_refusals_structure_and_caps) {
  const auto st = synth_state(50000, 4);
  const auto lc = bytes_of("share v1\n"), meta = bytes_of("ram_fnv 1\n");
  std::vector<uint8_t> c;
  Header h;
  CHECK(make_full(st, lc, meta, &c, &h));
  const Expect w = expect_for(h);
  CHECK(refused(std::vector<uint8_t>(c.begin(), c.begin() + 50), w, nullptr, "too short"));
  auto x = c;
  x[0] = 'X';
  CHECK(refused(x, w, nullptr, "not a state container"));
  x = c;
  x[4] = 2;
  CHECK(refused(x, w, nullptr, "version"));
  x = c;
  x[8] = 9;
  CHECK(refused(x, w, nullptr, "kind"));
  x = c;
  x[10] = 0x80;
  CHECK(refused(x, w, nullptr, "flags"));
  x = c;
  x.push_back(0);   // a trailing byte: the length field no longer matches
  CHECK(refused(x, w, nullptr, "length field"));
  x = c;
  put32(&x, 108, uint32_t(x.size() + 1));
  CHECK(refused(x, w, nullptr, "length field"));
  x = c;
  put32(&x, 12, 0);
  CHECK(refused(x, w, nullptr, "no session"));
  x = c;
  put32(&x, 20, uint32_t(kCapStateRaw + 1));
  CHECK(refused(x, Expect{}, nullptr, "raw state length"));
  x = c;
  put32(&x, 56, 3);   // a full state that names a base
  CHECK(refused(x, w, nullptr, "names a base"));
  // the cap of its kind, checked before any decompression: a container just over 4 MiB with a valid length field
  x = c;
  x.resize(kCapFullBytes + 1);
  put32(&x, 108, uint32_t(x.size()));
  CHECK(refused(x, w, nullptr, "cap"));
  // a delta's cap is 1 MiB
  x = c;
  x[8] = uint8_t(Kind::Delta);
  x.resize(kCapDeltaBytes + 1);
  put32(&x, 108, uint32_t(x.size()));
  CHECK(refused(x, w, nullptr, "cap"));
  // the blob table: tag, codec, reserved, a second Meta, a blob past the end
  const size_t t0 = kFixedHeader + h.static_id.size() + h.class_id.size() + h.game_sha1.size();
  x = c;
  x[t0] = 9;
  CHECK(refused(x, w, nullptr, "blob tag"));
  x = c;
  x[t0 + 1] = 7;
  CHECK(refused(x, w, nullptr, "codec"));
  x = c;
  x[t0 + 12] = 1;
  CHECK(refused(x, w, nullptr, "reserved"));
  x = c;
  x[t0 + kBlobEntry] = uint8_t(Tag::Meta);   // the LayerC entry says Meta: a second Meta
  CHECK(refused(x, w, nullptr, "second"));
  x = c;
  put32(&x, t0 + 8, 0x7FFFFFFF);   // the state's encoded length runs past the end
  CHECK(refused(x, w, nullptr, "past the end"));
  x = c;
  x[t0 + 1] = uint8_t(Codec::ZstdPatch);   // a full state that claims to be a patch
  CHECK(refused(x, w, nullptr, "full state is a patch"));
  // a text blob over the text cap, built by hand (build() would refuse it too)
  std::vector<uint8_t> big(kCapText + 1, 'a');
  std::vector<uint8_t> out;
  std::string err;
  Header hb = header_for(st, Kind::Full, Point::J, 7, 9);
  CHECK(build(hb, {{Tag::State, Codec::Zstd, 1, &st}, {Tag::LayerC, Codec::Raw, 1, &big}, {Tag::Meta, Codec::Raw, 1, &meta}},
              nullptr, &out, &err) == false);
  CHECK(out.empty());
  // a missing required blob
  CHECK(build(hb, {{Tag::State, Codec::Zstd, 1, &st}, {Tag::Meta, Codec::Raw, 1, &meta}}, nullptr, &out, &err) == false);
  // the app blob cap
  std::vector<uint8_t> bigapp(kCapAppBlob + 1, 'b');
  CHECK(build(hb, {{Tag::State, Codec::Zstd, 1, &st}, {Tag::LayerC, Codec::Raw, 1, &lc}, {Tag::Meta, Codec::Raw, 1, &meta},
                   {Tag::App, Codec::Zstd, 1, &bigapp}},
              nullptr, &out, &err) == false);
  // the header must describe the state blob
  Header hw = hb;
  hw.state_sha[0] ^= 1;
  CHECK(build(hw, {{Tag::State, Codec::Zstd, 1, &st}, {Tag::LayerC, Codec::Raw, 1, &lc}, {Tag::Meta, Codec::Raw, 1, &meta}},
              nullptr, &out, &err) == false);
}

TEST(durum_box_refusals_sha_and_zstd) {
  const auto base = synth_state(200000, 5), st = synth_state(200000, 6);
  const auto lc = bytes_of("share v1\n"), meta = bytes_of("ram_fnv 1\n");
  std::vector<uint8_t> c, d;
  Header hf, hd;
  CHECK(make_full(base, lc, meta, &c, &hf));
  CHECK(make_delta(base, st, lc, meta, nullptr, &d, &hd));
  const Expect wf = expect_for(hf), wd = expect_for(hd);
  // one flipped byte in the layer C text: its sha256 differs
  auto x = c;
  const size_t lc_at = x.size() - meta.size() - lc.size();
  x[lc_at + 2] ^= 0x20;
  CHECK(refused(x, wf, nullptr, "sha256"));
  // one flipped byte in the state's zstd frame body: zstd's own check or the sha256 refuses it
  x = c;
  const size_t head = kFixedHeader + hf.static_id.size() + hf.class_id.size() + hf.game_sha1.size() + 3 * kBlobEntry;
  x[head + 200] ^= 0x55;
  {
    Opened o;
    std::string err;
    CHECK(!open(x.data(), x.size(), wf, nullptr, &o, &err));
    CHECK(!err.empty());
  }
  // the zstd helper: a frame that announces another length, or bytes after the frame
  {
    std::vector<uint8_t> enc, back;
    std::string err;
    CHECK(zcompress(st.data(), st.size(), nullptr, &enc, &err));
    CHECK(!zdecompress(enc.data(), enc.size(), st.size() + 1, nullptr, &back, &err));
    CHECK(err.find("expected length") != std::string::npos);
    enc.push_back(0);
    CHECK(!zdecompress(enc.data(), enc.size(), st.size(), nullptr, &back, &err));
    CHECK(err.find("one frame") != std::string::npos);
  }
  // a delta without its base, or with another base
  CHECK(refused(d, wd, nullptr, "base is not here"));
  const auto other = synth_state(200000, 9);
  CHECK(refused(d, wd, &other, "not the delta's base"));
  // a delta whose state is not a patch
  x = d;
  const size_t t0 = kFixedHeader + hd.static_id.size() + hd.class_id.size() + hd.game_sha1.size();
  x[t0 + 1] = uint8_t(Codec::Zstd);
  CHECK(refused(x, wd, &base, "not a patch"));
  // a delta that names no base
  x = d;
  std::memset(x.data() + 64, 0, 32);
  CHECK(refused(x, wd, &base, "names no base"));
}

TEST(durum_box_fuzz_truncations) {
  // every prefix and a set of single-byte flips of a small delta: never a crash, never an open
  const auto base = synth_state(20000, 7), st = synth_state(20000, 8);
  const auto lc = bytes_of("share v1\n"), meta = bytes_of("ram_fnv 1\n");
  std::vector<uint8_t> d;
  Header hd;
  CHECK(make_delta(base, st, lc, meta, nullptr, &d, &hd));
  const Expect w = expect_for(hd);
  int opened = 0;
  for (size_t n = 0; n < d.size(); ++n) {
    Opened o;
    std::string err;
    if (open(d.data(), n, w, &base, &o, &err)) ++opened;
  }
  CHECK_EQ(opened, 0);
  // a flip may land on a field no check covers (engine_flags, a blob's version, the set key: the loader cross-checks the
  // key against layer C's text); then the payload must still be exactly what was sent -- never a corrupt state
  int bad = 0;
  for (size_t i = 0; i < d.size(); ++i) {
    auto x = d;
    x[i] ^= 0xA5;
    Opened o;
    std::string err;
    if (open(x.data(), x.size(), w, &base, &o, &err) && (o.state != st || o.layerc != lc || o.meta != meta)) ++bad;
  }
  CHECK_EQ(bad, 0);
}

// the golden vectors: the build of this tree must reproduce them byte for byte, and open them
TEST(durum_box_golden_vectors) {
  const auto base = synth_state(65536, 11), st = synth_state(65536, 12);
  const auto lc = bytes_of("share v1\nepoch 7\nnext_n 4322\n"), meta = bytes_of("ram_fnv 0123456789abcdef\nframe 9000\n");
  const auto app = bytes_of("{\"v\":1}");
  std::vector<uint8_t> full, delta;
  Header hf, hd;
  CHECK(make_full(base, lc, meta, &full, &hf));
  CHECK(make_delta(base, st, lc, meta, &app, &delta, &hd));
  // vectors.txt: "name hex" lines (the repository takes no binary files): full_R, delta_J, base_state_sha256, j_state_sha256
  auto hexs = [](const std::vector<uint8_t>& v) {
    static const char* d = "0123456789abcdef";
    std::string o;
    for (uint8_t b : v) o += d[b >> 4], o += d[b & 15];
    return o;
  };
  if (const char* out = std::getenv("BLT2_DURUM_GOLDEN_WRITE")) {
    namespace fs = std::filesystem;
    fs::create_directories(out);
    std::ofstream f(fs::path(out) / "vectors.txt");
    f << "# B2DZ v1 golden vectors (synthetic bytes; README.md). name hex\n";
    f << "full_R " << hexs(full) << "\n";
    f << "delta_J " << hexs(delta) << "\n";
    f << "base_state_sha256 " << hex(sha256(base.data(), base.size())) << "\n";
    f << "j_state_sha256 " << hex(sha256(st.data(), st.size())) << "\n";
  }
#ifdef BLT2_DURUM_GOLDEN_DIR
  std::map<std::string, std::vector<uint8_t>> vec;
  {
    std::ifstream f(std::string(BLT2_DURUM_GOLDEN_DIR) + "/vectors.txt");
    std::string name, hx;
    while (f >> name) {
      if (name[0] == '#') {
        std::getline(f, hx);
        continue;
      }
      f >> hx;
      std::vector<uint8_t> b;
      for (size_t i = 0; i + 1 < hx.size(); i += 2) b.push_back(uint8_t(std::stoul(hx.substr(i, 2), nullptr, 16)));
      vec[name] = b;
    }
  }
  const auto gf = vec["full_R"], gd = vec["delta_J"];
  CHECK(hexs(vec["base_state_sha256"]) == hex(sha256(base.data(), base.size())));
  CHECK(!gf.empty() && !gd.empty());
  CHECK(gf == full);
  // [DURUM-CIHAZ H-296] the delta's state blob is zstd --patch-from output, whose bytes are not the same on every
  // architecture (measured: 6 bytes differ between arm64 and x86-64 Windows; both open to the same state). So the delta is
  // judged by what a reader sees: the golden file's header equals this build's (every field but the blobs' stored sizes),
  // and the golden delta AND this build's delta both open to exactly the J state and app blob (below). The full container
  // (plain zstd) stays byte for byte.
  {
    Header g, b;
    std::string e1, e2;
    CHECK(check_header(gd.data(), gd.size(), expect_for(hd), &g, &e1));
    CHECK(check_header(delta.data(), delta.size(), expect_for(hd), &b, &e2));
    CHECK(g.kind == b.kind && g.point == b.point && g.flags == b.flags && g.ds_epoch == b.ds_epoch && g.n == b.n);
    CHECK(g.state_len == b.state_len && g.state_sha == b.state_sha && g.base_epoch == b.base_epoch && g.base_n == b.base_n);
    CHECK(g.base_sha == b.base_sha && g.ss_major == b.ss_major && g.ss_minor == b.ss_minor && g.engine_flags == b.engine_flags);
    CHECK(g.static_id == b.static_id && g.class_id == b.class_id && g.game_sha1 == b.game_sha1);
    CHECK_EQ(g.blobs.size(), b.blobs.size());
    for (size_t i = 0; i < g.blobs.size() && i < b.blobs.size(); ++i)   // the same blobs with the same raw bytes (sha), any encoded size
      CHECK(g.blobs[i].tag == b.blobs[i].tag && g.blobs[i].codec == b.blobs[i].codec && g.blobs[i].version == b.blobs[i].version &&
            g.blobs[i].raw_len == b.blobs[i].raw_len && g.blobs[i].sha == b.blobs[i].sha);
    if (gd != delta) std::fprintf(stderr, "durum_box_golden_vectors: this build's delta bytes differ from the golden file (%zu vs %zu bytes; "
                                          "zstd patch-from on another architecture): judged by the decoded state\n", delta.size(), gd.size());
  }
  Opened o, p;
  std::string err;
  {   // this build's own delta opens to the J state too
    Opened ob, pb;
    CHECK(open(full.data(), full.size(), expect_for(hf), nullptr, &ob, &err));
    CHECK(open(delta.data(), delta.size(), expect_for(hd), &ob.state, &pb, &err));
    CHECK(pb.state == st);
    CHECK(pb.app == app);
  }
  CHECK(open(gf.data(), gf.size(), expect_for(hf), nullptr, &o, &err));
  CHECK(o.state == base);
  CHECK(open(gd.data(), gd.size(), expect_for(hd), &o.state, &p, &err));
  CHECK(p.state == st);
  CHECK(p.app == app);
#endif
}

// [3.7 X-GUVENLIK] H-291: the header's fields are covered by a digest in the meta blob (a container whose point byte was
// changed used to open as the other point), and a container without that line is compared with its meta's own words
namespace {
std::vector<uint8_t> meta_with_head(const Header& h, const std::vector<BlobIn>& in, const std::string& text) {
  const std::string t = text + kHeadKey + " " + head_digest(h, in) + "\n";
  return std::vector<uint8_t>(t.begin(), t.end());
}
}  // namespace

TEST(durum_box_header_digest) {
  const auto base = synth_state(20000, 21), st = synth_state(20000, 22);
  const auto lc = bytes_of("share v1\n"), app = bytes_of("{\"v\":1}");
  for (const bool delta : {false, true}) {
    Header h = header_for(st, delta ? Kind::Delta : Kind::Full, delta ? Point::J : Point::R, 7, 4321);
    if (delta) {
      h.base_epoch = 7;
      h.base_n = 1200;
      h.base_sha = sha256(base.data(), base.size());
    }
    std::vector<uint8_t> meta;
    const std::vector<BlobIn> in = {{Tag::State, delta ? Codec::ZstdPatch : Codec::Zstd, 1, &st}, {Tag::LayerC, Codec::Raw, 1, &lc},
                                    {Tag::Meta, Codec::Raw, 1, &meta}, {Tag::App, Codec::Zstd, 2, &app}};
    meta = meta_with_head(h, in, delta ? "epoch 7\nmark_n 4321\nrng=1 tick=2 scene=13 recs=3\n" : "epoch 7\nmark_n 4321\nrng=1 tick=2 scene=18 recs=3\n");
    std::vector<uint8_t> c;
    std::string err;
    CHECK(build(h, in, &base, &c, &err));
    Expect w = expect_for(h);
    w.need_head = true;
    Opened o;
    CHECK(open(c.data(), c.size(), w, &base, &o, &err));
    CHECK(o.state == st && o.app == app);
    // the finding itself
    auto x = c;
    x[9] ^= 3;
    CHECK(refused(x, w, &base, "digest"));
    x = c;
    put32(&x, 16, 4322);
    CHECK(refused(x, w, &base, "digest"));
    x = c;
    x[100] ^= 2;   // the engine flags: nothing else ever compared them
    CHECK(refused(x, w, &base, "digest"));
    // the names are not in the digest: point_for_build gives a recording's point another build's names
    Header renamed = h;
    renamed.static_id = "ff" + h.static_id.substr(2);
    renamed.class_id = "v3other";
    CHECK_EQ(head_digest(renamed, in), head_digest(h, in));
    // every byte of the container: a change of any of them is refused
    int opened = 0;
    for (size_t i = 0; i < c.size(); ++i)
      for (const uint8_t m : {uint8_t(0x01), uint8_t(0xA5)}) {
        x = c;
        x[i] ^= m;
        Opened ob;
        if (open(x.data(), x.size(), w, &base, &ob, &err)) ++opened, std::fprintf(stderr, "byte %zu ^ %02x opened\n", i, m);
      }
    CHECK_EQ(opened, 0);
  }
}

TEST(durum_box_header_without_digest) {
  // a 3.6 recording: no digest line, but the meta names the session, the set and the scene
  const auto st = synth_state(20000, 23);
  const auto lc = bytes_of("share v1\n");
  const auto meta = bytes_of("blt2-durum-meta 1\nepoch 7\nmark_n 1200\nnext_n 1201\nrng=01 tick=5 scene=18 recs=0 objs=0 wl=0\n");
  std::vector<uint8_t> c;
  Header h;
  CHECK(make_full(st, lc, meta, &c, &h));
  Expect w = expect_for(h);
  Opened o;
  std::string err;
  CHECK(open(c.data(), c.size(), w, nullptr, &o, &err));
  auto x = c;
  x[9] = uint8_t(Point::J);
  CHECK(refused(x, w, nullptr, "another point"));
  x = c;
  put32(&x, 12, 8);
  CHECK(refused(x, w, nullptr, "another session"));
  x = c;
  put32(&x, 16, 1201);
  CHECK(refused(x, w, nullptr, "another set"));
  w.need_head = true;   // a room's container must carry it
  CHECK(refused(c, w, nullptr, "no digest"));
}
