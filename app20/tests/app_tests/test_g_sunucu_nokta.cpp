// [G-SUNUCU-NOKTA] the client side of the server replay's round points (docs/v36/G-SUNUCU-NOKTA.md): the `.b5p` v2 reader
// (net/blt2-net/src/replay_points.rs's layout, strict), the chain a jump loads, the cache keeping the points with their
// replay (eviction, removal, orphans, the cap), the optional list field and the request's `"points":true`, the SeedHost
// answer's `view.points`.
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/lobby_chan.h"
#include "app/replay/server_replays.h"
#include "session/durum_box.h"
#include "spect/lobby_spect.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

void p16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
  b[at] = uint8_t(v);
  b[at + 1] = uint8_t(v >> 8);
}
void p32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + size_t(i)] = uint8_t(v >> (8 * i));
}
std::array<uint8_t, 32> sha(const std::vector<uint8_t>& b, size_t from, size_t n) {
  const lchan::Key32 d = lchan::sha256(std::string(reinterpret_cast<const char*>(b.data()) + from, n));
  std::array<uint8_t, 32> o{};
  std::memcpy(o.data(), d.data(), 32);
  return o;
}
struct Pt {
  uint32_t n;
  int base;   // -1 = full
};
// A "B2DZ" v1 round-start container: only what the reader checks (magic, version, kind, point R, key, the state SHA-256,
// the delta's base key and base state SHA-256, the length); the rest is filler.
std::vector<uint8_t> box(uint32_t e, uint32_t n, bool delta, uint32_t bn, const std::array<uint8_t, 32>& base_state, size_t extra) {
  std::vector<uint8_t> c(112 + extra, 0);
  std::memcpy(c.data(), "B2DZ", 4);
  p16(c, 4, 1);
  c[8] = delta ? 2 : 1;
  c[9] = 2;
  p32(c, 12, e);
  p32(c, 16, n);
  for (int i = 0; i < 32; ++i) c[24 + size_t(i)] = uint8_t(n * 7 + uint32_t(i));   // the state's "SHA-256", one per key
  if (delta) {
    p32(c, 56, e);
    p32(c, 60, bn);
    std::memcpy(&c[64], base_state.data(), 32);
  }
  p32(c, 108, uint32_t(c.size()));
  for (size_t i = 112; i < c.size(); ++i) c[i] = uint8_t(i ^ n);
  return c;
}
std::array<uint8_t, 32> state_of(const std::vector<uint8_t>& c) {
  std::array<uint8_t, 32> o{};
  std::memcpy(o.data(), &c[24], 32);
  return o;
}
std::vector<uint8_t> unhex(const std::string& h) {
  std::vector<uint8_t> o;
  for (size_t i = 0; i + 1 < h.size(); i += 2) o.push_back(uint8_t(std::stoi(h.substr(i, 2), nullptr, 16)));
  return o;
}
std::vector<uint8_t> make_points(const std::string& id, uint32_t e, const std::vector<Pt>& pts, size_t extra = 300) {
  std::vector<uint8_t> f(16, 0);
  std::memcpy(f.data(), "BLT2SRPT", 8);
  p16(f, 8, 2);
  p32(f, 12, e);
  std::vector<std::vector<uint8_t>> boxes;
  for (size_t i = 0; i < pts.size(); ++i) {
    const Pt& p = pts[i];
    std::array<uint8_t, 32> bs{};
    uint32_t bn = 0;
    if (p.base >= 0) {
      bs = state_of(boxes[size_t(p.base)]);
      bn = pts[size_t(p.base)].n;
    }
    boxes.push_back(box(e, p.n, p.base >= 0, bn, bs, extra + i));
    const std::vector<uint8_t>& c = boxes.back();
    std::vector<uint8_t> r(64, 0);
    std::memcpy(r.data(), "PNT2", 4);
    p32(r, 4, p.n);
    r[8] = p.base >= 0 ? 2 : 1;
    p32(r, 12, p.base >= 0 ? uint32_t(p.base) : 0xFFFFFFFFu);
    p32(r, 16, uint32_t(c.size()));
    p32(r, 20, uint32_t(i));
    const auto h = sha(c, 0, c.size());
    std::memcpy(&r[28], h.data(), 32);
    f.insert(f.end(), r.begin(), r.end());
    f.insert(f.end(), c.begin(), c.end());
  }
  std::vector<uint8_t> t(48, 0);
  std::memcpy(t.data(), "BLT2SRPE", 8);
  p32(t, 8, uint32_t(pts.size()));
  const std::vector<uint8_t> mid = unhex(id);
  std::memcpy(&t[16], mid.data(), 32);
  f.insert(f.end(), t.begin(), t.end());
  const auto all = sha(f, 0, f.size());
  f.insert(f.end(), all.begin(), all.end());
  return f;
}
void reseal(std::vector<uint8_t>& f) {   // the trailer hash again after an edit (so only the edited rule can refuse it)
  const auto all = sha(f, 0, f.size() - 32);
  std::memcpy(&f[f.size() - 32], all.data(), 32);
}
std::string id_of(char c) { return std::string(64, c); }
std::string tail_hex(const std::vector<uint8_t>& f) { return lchan::hex(f.data() + f.size() - 32, 32); }
// the usual shape: fulls at 0 and 8, deltas against the point before
std::vector<Pt> shape(size_t n) {
  std::vector<Pt> v;
  for (size_t i = 0; i < n; ++i) v.push_back(Pt{uint32_t(1000 + 2000 * i), (i % 8 == 0) ? -1 : int(i) - 1});
  return v;
}
void put_file(srep::Cache& c, const std::string& id, size_t bytes) {   // a cached ".b5r" stand-in (the cache never parses it again)
  std::string why;
  for (size_t o = 0; o < bytes; o += srep::kPartMax)
    CHECK(c.append(id, o, std::vector<uint8_t>(std::min(srep::kPartMax, bytes - o), 7), &why));
  fs::rename(fs::path(c.part_path_of(id)), fs::path(c.path_of(id)));
}
void touch_back(const std::string& p, int secs_ago) {
  std::error_code ec;
  fs::last_write_time(fs::path(p), fs::file_time_type::clock::now() - std::chrono::seconds(secs_ago), ec);
}
}  // namespace

TEST(gnokta_points_file_parses_and_chains) {
  const std::string id = id_of('c');
  const std::vector<uint8_t> f = make_points(id, 9, shape(12));
  srep::Points p;
  std::string why;
  CHECK(srep::parse_points(f, id, &p, &why));
  CHECK_EQ(why, std::string());
  CHECK_EQ(p.ds_epoch, uint32_t(9));
  CHECK_EQ(p.entries.size(), size_t(12));
  CHECK_EQ(p.entries[0].kind, uint8_t(1));
  CHECK_EQ(p.entries[8].kind, uint8_t(1));
  CHECK_EQ(p.entries[5].base, 4);
  // the chain of a point: the newest full one first, then each delta to it
  CHECK(p.chain(0) == std::vector<int>({0}));
  CHECK(p.chain(5) == std::vector<int>({0, 1, 2, 3, 4, 5}));
  CHECK(p.chain(10) == std::vector<int>({8, 9, 10}));
  CHECK(p.chain(12).empty());
  // the view's set -> the point it stands in, the next one
  CHECK_EQ(p.at_or_before(999), -1);
  CHECK_EQ(p.at_or_before(1000), 0);
  CHECK_EQ(p.at_or_before(1001), 0);
  CHECK_EQ(p.at_or_before(5000), 2);
  CHECK_EQ(p.after(0), 0);
  CHECK_EQ(p.after(1001), 1);
  CHECK_EQ(p.after(1000 + 2000 * 11), -1);
  // the containers in the file are the bytes the host built
  const srep::PointEntry& e = p.entries[3];
  CHECK_EQ(std::memcmp(&f[e.offset], "B2DZ", 4), 0);
  CHECK_EQ(e.len, size_t(112 + 300 + 3));
}

// [3.7 P-ANLAR] the file «Analiz» writes: byte for byte what the server's writer makes of the same containers
TEST(anlar_points_file_made_on_the_device) {
  const std::string id = id_of('c');
  const std::vector<uint8_t> f = make_points(id, 9, shape(12));
  srep::Points p;
  std::string why;
  CHECK(srep::parse_points(f, id, &p, &why));
  std::vector<srep::PointBox> v;
  for (const srep::PointEntry& e : p.entries)
    v.push_back({e.n, e.kind == 1, std::vector<uint8_t>(f.begin() + std::ptrdiff_t(e.offset), f.begin() + std::ptrdiff_t(e.offset + e.len))});
  CHECK(srep::build_points(id, 9, v) == f);
  CHECK(srep::build_points(id, 8, v).empty());    // another session's states
  CHECK(srep::build_points("x", 9, v).empty());
  CHECK(srep::build_points(id, 9, {}).empty());
  std::vector<srep::PointBox> gone = v;           // a missing round start: the next delta stands on nothing
  gone.erase(gone.begin() + 3);
  CHECK(srep::build_points(id, 9, gone).empty());
  gone = v;
  gone.erase(gone.begin());
  CHECK(srep::build_points(id, 9, gone).empty());
}

// [3.7 P-ANLAR] a point made by another build of the same simulation under this build's names: the session's own reader takes it, with
// the same state, and refuses it under the old names
TEST(anlar_point_under_this_builds_names) {
  namespace dz = blt2::session::durum;
  std::vector<uint8_t> state(70000), lc(300, 'l'), meta(120, 'm');
  for (size_t i = 0; i < state.size(); ++i) state[i] = uint8_t(i * i >> 5);
  dz::Header h;
  h.point = dz::Point::R;
  h.ds_epoch = 4;
  h.n = 777;
  h.state_len = uint32_t(state.size());
  h.state_sha = dz::sha256(state.data(), state.size());
  h.static_id = std::string(64, '3');
  h.class_id = std::string(64, '6');
  h.game_sha1 = std::string(40, 'a');
  std::vector<uint8_t> box;
  std::string err;
  CHECK(dz::build(h, {{dz::Tag::State, dz::Codec::Zstd, 1, &state}, {dz::Tag::LayerC, dz::Codec::Raw, 1, &lc}, {dz::Tag::Meta, dz::Codec::Raw, 1, &meta}}, nullptr, &box, &err));
  CHECK_EQ(srep::point_static(box.data(), box.size()), h.static_id);
  dz::Expect want;
  want.game_sha1 = h.game_sha1;
  want.state_len = h.state_len;
  for (const std::string& stat : {std::string(64, '7'), std::string(20, '7')}) {   // also names of another length
    want.static_id = stat;
    want.class_id = std::string(64, '8');
    dz::Opened o;
    CHECK(!dz::open(box.data(), box.size(), want, nullptr, &o, &err));
    std::vector<uint8_t> mine;
    CHECK(srep::point_for_build(box, want.static_id, want.class_id, &mine));
    CHECK_EQ(srep::point_static(mine.data(), mine.size()), want.static_id);
    CHECK(dz::open(mine.data(), mine.size(), want, nullptr, &o, &err));
    CHECK(o.state == state && o.layerc == lc && o.meta == meta && o.h.n == 777u);
    mine[mine.size() / 2] ^= 1;   // a damaged state is still found
    CHECK(!dz::open(mine.data(), mine.size(), want, nullptr, &o, &err));
  }
  std::vector<uint8_t> out, cut(box.begin(), box.end() - 1), other = box;
  other[0] = 'X';
  CHECK(!srep::point_for_build(cut, "a", "b", &out) && !srep::point_for_build(other, "a", "b", &out) && !srep::point_for_build({}, "a", "b", &out));
  CHECK(!srep::point_for_build(box, "", "b", &out) && !srep::point_for_build(box, "a", std::string(300, 'x'), &out));
}

TEST(gnokta_points_reader_is_strict) {
  const std::string id = id_of('d');
  const std::vector<uint8_t> good = make_points(id, 4, shape(5));
  srep::Points p;
  std::string why;
  CHECK(!srep::parse_points(good, id_of('e'), &p, &why));   // another match's points
  CHECK_EQ(why, std::string("match id"));
  {
    std::vector<uint8_t> f = good;
    f[200] ^= 1;   // one byte: the trailer hash
    CHECK(!srep::parse_points(f, id, &p, &why));
    CHECK_EQ(why, std::string("hash"));
    reseal(f);   // the hash fixed: the container's own hash in its record refuses it
    CHECK(!srep::parse_points(f, id, &p, &why));
  }
  {
    std::vector<uint8_t> f = good;
    f.resize(f.size() - 1);
    CHECK(!srep::parse_points(f, id, &p, &why));
  }
  {   // a delta naming the right base key with another base state
    srep::Points q;
    CHECK(srep::parse_points(good, id, &q, nullptr));
    std::vector<uint8_t> f = good;
    const size_t c = q.entries[2].offset;
    f[c + 64] ^= 0xFF;
    const auto h = sha(f, c, q.entries[2].len);   // the record's container hash follows, so only the base rule refuses it
    std::memcpy(&f[c - 64 + 28], h.data(), 32);
    reseal(f);
    CHECK(!srep::parse_points(f, id, &p, &why));
    CHECK_EQ(why, std::string("base"));
  }
  {   // keys that do not increase
    std::vector<Pt> s = shape(3);
    s[2].n = s[1].n;
    CHECK(!srep::parse_points(make_points(id, 4, s), id, &p, &why));
    CHECK_EQ(why, std::string("order"));
  }
  {   // a delta whose base is a later point
    std::vector<Pt> s = {{10, -1}, {20, 0}, {30, 1}};
    std::vector<uint8_t> f = make_points(id, 4, s);
    srep::Points q;
    CHECK(srep::parse_points(f, id, &q, nullptr));
    p32(f, q.entries[1].offset - 64 + 12, 2);   // record 1 names record 2 as its base
    reseal(f);
    CHECK(!srep::parse_points(f, id, &p, &why));
  }
  {   // a points file that starts with a delta has no base
    std::vector<uint8_t> f = make_points(id, 4, {{10, -1}});
    f[16 + 8] = 2;   // the record's kind
    reseal(f);
    CHECK(!srep::parse_points(f, id, &p, &why));
  }
  CHECK(!srep::parse_points(std::vector<uint8_t>(20, 0), id, &p, &why));
  // nothing was written into `p` by a refusal
  CHECK(p.entries.empty());
}

TEST(gnokta_cache_keeps_the_points_with_their_replay) {
  blt2::test::Scratch sc("gnokta-cache");
  const std::string dir = (sc.dir / "server_replays").u8string();
  srep::Cache c(dir, 100000, 10);
  CHECK_EQ(c.points_cap(), uint64_t(50000));   // half the cache (the replay and its points must both fit)
  CHECK_EQ(srep::Cache(dir, 1ull << 30, 10).points_cap(), srep::kPointsMax);
  const std::string id = id_of('a');
  const std::vector<uint8_t> f = make_points(id, 3, shape(10));
  std::string why;
  // no replay file: no points
  CHECK(!c.append_points(id, 0, std::vector<uint8_t>(f.begin(), f.begin() + 100), &why));
  put_file(c, id, 1000);
  // in parts, resumable; a wrong hash drops the partial points
  for (size_t o = 0; o < f.size(); o += 700)
    CHECK(c.append_points(id, o, std::vector<uint8_t>(f.begin() + long(o), f.begin() + long(std::min(f.size(), o + 700))), &why));
  CHECK_EQ(c.points_partial_size(id), uint64_t(f.size()));
  CHECK(!c.append_points(id, f.size() + 3, std::vector<uint8_t>(5, 1), &why));
  CHECK(!c.finish_points(id, std::string(64, '0'), nullptr, &why));
  CHECK_EQ(c.points_partial_size(id), uint64_t(0));
  CHECK(!c.has_points(id));
  for (size_t o = 0; o < f.size(); o += 700)
    CHECK(c.append_points(id, o, std::vector<uint8_t>(f.begin() + long(o), f.begin() + long(std::min(f.size(), o + 700))), &why));
  srep::Points p;
  CHECK(c.finish_points(id, tail_hex(f), &p, &why));
  CHECK(c.has_points(id));
  CHECK_EQ(p.entries.size(), size_t(10));
  srep::Points q;
  std::vector<uint8_t> bytes;
  CHECK(c.read_points(id, &q, &bytes));
  CHECK(bytes == f);
  // the points count in the bytes, never as a file
  CHECK_EQ(c.stats().files, 1);
  CHECK_EQ(c.stats().bytes, uint64_t(1000 + f.size()));
  // a points part over the cap is refused
  CHECK(!c.append_points(id, 0, std::vector<uint8_t>(srep::kPartMax + 1, 1), &why));
  // removing the replay removes its points
  c.remove(id);
  CHECK(!c.has(id));
  CHECK(!c.has_points(id));
  // the oldest replay leaves with its points; the kept one keeps its own
  const std::string old_id = id_of('1'), new_id = id_of('2');
  const std::vector<uint8_t> fo = make_points(old_id, 3, shape(4)), fn = make_points(new_id, 3, shape(4));
  put_file(c, old_id, 40000);
  CHECK(c.append_points(old_id, 0, fo, &why) && c.finish_points(old_id, tail_hex(fo), nullptr, &why));
  touch_back(c.path_of(old_id), 600);
  touch_back(c.points_path_of(old_id), 10);   // newer than its replay: still goes with it
  put_file(c, new_id, 40000);
  CHECK(c.append_points(new_id, 0, fn, &why) && c.finish_points(new_id, tail_hex(fn), nullptr, &why));
  put_file(c, id_of('3'), 40000);   // over 100000: the oldest replay goes, with its points
  c.evict(id_of('3'));
  CHECK(!c.has(old_id));
  CHECK(!c.has_points(old_id));
  CHECK(c.has(new_id) && c.has_points(new_id));
  // points left without their replay (a replay removed by an older build) go at the next eviction
  const std::string orphan = id_of('4');
  blt2::test::write_file(fs::path(c.points_path_of(orphan)), std::string(10, 'o'));
  c.evict(new_id);
  CHECK(!fs::exists(fs::path(c.points_path_of(orphan))));
  CHECK(c.has_points(new_id));
  // a points file that does not parse is removed when read
  blt2::test::write_file(fs::path(c.points_path_of(new_id)), std::string(500, 'x'));
  CHECK(!c.read_points(new_id, nullptr, nullptr));
  CHECK(!c.has_points(new_id));
}

TEST(gnokta_list_field_and_request_line) {
  const std::string id = id_of('b');
  // absent: the 3.5 line, byte for byte
  CHECK_EQ(srep::get_request(id, 5), "{\"GetReplay\":{\"id\":\"" + id + "\",\"offset\":5}}");
  CHECK_EQ(srep::get_request(id, 5, true), "{\"GetReplay\":{\"id\":\"" + id + "\",\"offset\":5,\"points\":true}}");
  ClientRequest r;
  r.kind = ClientRequest::Kind::GetReplay;
  r.replay_id = id;
  r.replay_offset = 5;
  CHECK_EQ(to_json_line(r), srep::get_request(id, 5));
  r.replay_points = true;
  CHECK_EQ(to_json_line(r), srep::get_request(id, 5, true));
  auto item = [&](const std::string& extra) {
    return "{\"ReplayList\":{\"items\":[{\"id\":\"" + id +
           "\",\"created_unix\":1795000000,\"duration_ms\":412345,\"sets\":24669,\"players\":[{\"aid\":0,\"name\":\"Ali\"}],\"bytes\":54321,"
           "\"watch\":\"b12ecbfed8451c64\",\"engine\":\"jit-a64\"" +
           extra + "}],\"page\":0,\"more\":false,\"total\":1}}";
  };
  srep::List l;
  std::string why;
  CHECK(srep::parse_list(item(""), 0, &l, &why) == srep::Err::None);
  CHECK(l.items.size() == 1 && l.items[0].points == 0);
  CHECK(srep::parse_list(item(",\"points\":1234567"), 0, &l, &why) == srep::Err::None);
  CHECK(l.items.size() == 1 && l.items[0].points == 1234567);
  CHECK(srep::parse_list(item(",\"points\":0"), 0, &l, &why) == srep::Err::Bad);
  CHECK(srep::parse_list(item(",\"points\":104857601"), 0, &l, &why) == srep::Err::Bad);
  CHECK(srep::parse_list(item(",\"points\":\"x\""), 0, &l, &why) == srep::Err::Bad);
  // a points part may be up to 100 MiB in all; a replay part stays at the file cap
  const std::string big = "{\"ReplayPart\":{\"id\":\"" + id + "\",\"offset\":0,\"total\":50000000,\"sha256\":\"" + std::string(64, 'a') +
                          "\",\"data\":\"0102\"}}";
  srep::Part part;
  CHECK(srep::parse_part(big, id, 0, &part, &why) == srep::Err::Bad);
  CHECK(srep::parse_part(big, id, 0, &part, &why, srep::kPointsMax) == srep::Err::None);
}

TEST(gnokta_seed_host_answer_carries_points) {
  namespace sl = blt2::spect::lobby;
  sl::Spectating s;
  s.room_id = "r1";
  s.spect = 0;
  s.spect_token = std::string(32, 'a');
  s.view.state = "waiting";
  const std::string off = sl::to_json_line(s);
  CHECK(off.find("\"points\"") == std::string::npos);   // absent when false: the 3.5 answer
  sl::Spectating x;
  std::string err;
  CHECK(sl::parse_spectating(off, x, &err));
  CHECK(!x.view.points);
  s.view.points = true;
  const std::string on = sl::to_json_line(s);
  CHECK(on.find("\"points\":true") != std::string::npos);
  CHECK(sl::parse_spectating(on, x, &err));
  CHECK(x.view.points);
}
