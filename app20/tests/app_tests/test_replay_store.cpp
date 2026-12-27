// app20/tests/app_tests/test_replay_store.cpp -- the replay folder: names, list, pin, prune, stale .part, compatibility
// (task H). Every replay is a small synthetic one written into a Scratch folder by the test.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <thread>

#include "app/replay/replay_format.h"
#include "app/replay/replay_store.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::replay;
namespace fs = std::filesystem;

namespace {

const std::string kStatic(64, 'a'), kClass(64, 'b');

ReplayHeader header_at(int64_t unix, const std::string& room, const std::string& static_id = kStatic, const std::string& class_id = kClass) {
  ReplayHeader h;
  h.app_version = "2.2.0";
  h.static_id = static_id;
  h.class_id = class_id;
  h.engine = "interp";
  h.channel = "test";
  h.created_unix = unix;
  h.room_name = room;
  h.room_kind = "lan";
  h.local_slots = {0};
  h.players = {ReplayPlayer{0, "Ayşe"}, ReplayPlayer{1, "Mert"}, ReplayPlayer{2, "Can"}};
  h.input_delay_L = 2;
  return h;
}

// A small replay: one seed, `ticks` ticks of 3 stations, finished unless `finish` is false (then the .part stays).
void write_replay(const std::string& final_path, const ReplayHeader& h, uint32_t ticks, bool finish = true, bool seed = true) {
  Recorder rec;
  CHECK(rec.start(final_path, h));
  for (uint32_t i = 0; i < ticks; ++i) {
    ReplayTick t;
    t.ds_epoch = 1, t.n = i, t.frame = 100 + i, t.recv_bitmap = 0x07, t.data_len = 4;
    t.data.assign(12, uint8_t(i / 30));
    rec.put_tick(t);
    if (i == 0 && seed) rec.put_seed(SeedPoint{1, 1, 100}, {SeedBlob{"melonds_state", std::vector<uint8_t>(4096, 0)}});
  }
  if (finish) {
    CHECK(rec.finish(true));
    return;
  }
  // a crash: copy the .part while the recorder is still open, then let the copy be the only file
  for (int k = 0; k < 100 && rec.bytes_written() < 200; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  std::error_code ec;
  fs::copy_file(fs::u8path(rec.part_path()), fs::u8path(final_path + ".crash"), ec);
  CHECK(!ec);
  rec.finish(false);
  fs::remove(fs::u8path(final_path), ec);
  fs::rename(fs::u8path(final_path + ".crash"), fs::u8path(final_path + ".part"), ec);
  CHECK(!ec);
}

bool ascii_only(const std::string& s) {
  for (unsigned char c : s) {
    if (c >= 0x80) return false;
  }
  return true;
}

}  // namespace

TEST(replay_slug_folds_turkish_letters) {
  CHECK_EQ(slug("Ayşe'nin Odası"), std::string("ayse-nin-odasi"));
  CHECK_EQ(slug("ÇĞİÖŞÜ çğıöşü âîû"), std::string("cgiosu-cgiosu-aiu"));
  CHECK_EQ(slug("  Oda 1  "), std::string("oda-1"));
  CHECK_EQ(slug(""), std::string("mac"));
  CHECK_EQ(slug("!!! ??? 日本"), std::string("mac"));
  const std::string long_name = slug("Çok çok çok uzun bir oda adı ki dosya adına sığmasın diye yazıldı");
  CHECK(long_name.size() <= 40 && long_name.back() != '-' && ascii_only(long_name));
}

TEST(replay_file_names_and_when_text) {
  // 2026-10-21 20:40:00 UTC = 23:40 in Türkiye (UTC+3)
  CHECK_EQ(file_name_for(1792615200, "Ayşe'nin Odası", 3 * 3600), std::string("20261021-234000_ayse-nin-odasi.blt2rep"));
  CHECK_EQ(file_name_for(1792615200, "", 0), std::string("20261021-204000_mac.blt2rep"));
  CHECK_EQ(when_text(1792615200, Lang::Tr, 3 * 3600), std::string("21 Eki 23:40"));
  CHECK_EQ(when_text(1792615200, Lang::En, 3 * 3600), std::string("21 Oct 23:40"));
  CHECK_EQ(when_text(1801616523, Lang::Tr, 0), std::string("3 Şub 01:02"));
  CHECK_EQ(when_text(1801616523, Lang::Tr, -3 * 3600), std::string("2 Şub 22:02"));   // across midnight, west of UTC
  CHECK_EQ(duration_text(0), std::string("0:00"));
  CHECK_EQ(duration_text(754000), std::string("12:34"));
  CHECK_EQ(duration_text(3723000), std::string("1:02:03"));
  const int off = local_tz_offset(1792615200);
  CHECK(off > -14 * 3600 && off < 15 * 3600);
}

TEST(replay_store_list_pin_unpin_remove) {
  test::Scratch sc("replay_store");
  // a data root with Turkish letters (the Windows "Masaüstü" case); the names the store makes stay ASCII
  const std::string root = (sc.dir / fs::u8path("Masaüstü Deneme ğış")).u8string();
  ReplayStore st(root, kStatic, kClass);
  CHECK(st.ensure_dirs());
  CHECK(st.list().empty());
  std::vector<std::string> paths;
  for (int i = 0; i < 3; ++i) {
    const int64_t t = 1792615200 + i * 600;
    const std::string p = st.new_path(t, i == 1 ? "Ayşe'nin Odası" : "Oda");
    CHECK(ascii_only(fs::u8path(p).filename().u8string()));
    write_replay(p, header_at(t, i == 1 ? "Ayşe'nin Odası" : "Oda"), 400 + uint32_t(i) * 100);
    paths.push_back(p);
  }
  std::vector<ReplayInfo> l = st.list();
  CHECK_EQ(l.size(), size_t(3));
  if (l.size() == 3) {
    CHECK_EQ(l[0].path, paths[2]);   // newest first
    CHECK_EQ(l[1].room_name, std::string("Ayşe'nin Odası"));
    CHECK_EQ(l[1].players.size(), size_t(3));
    CHECK_EQ(l[1].players[0].name, std::string("Ayşe"));
    CHECK(l[1].compat == ReplayCompat::Ok);
    CHECK(!l[1].partial && !l[1].pinned && l[1].clean);
    CHECK_EQ(l[1].ticks, uint64_t(500));
    CHECK_EQ(l[1].duration_ms, uint32_t(8341));   // 499 frames at 59.8261 Hz
    CHECK_EQ(l[1].seeds, 1);
    CHECK(l[1].size_bytes > 0);
  }
  // pin -> kept/, unpin -> back
  CHECK(st.pin(paths[1]));
  l = st.list();
  CHECK_EQ(l.size(), size_t(3));
  std::string kept_path;
  for (const ReplayInfo& r : l) {
    if (r.room_name == "Ayşe'nin Odası") {
      CHECK(r.pinned);
      CHECK(fs::u8path(r.path).parent_path().filename() == "kept");
      kept_path = r.path;
    }
  }
  CHECK(!fs::exists(fs::u8path(paths[1])));
  CHECK(st.unpin(kept_path));
  CHECK(fs::exists(fs::u8path(paths[1])));
  CHECK(st.remove(paths[0]));
  CHECK_EQ(st.list().size(), size_t(2));
  CHECK(!st.remove(paths[0]));   // gone already
}

TEST(replay_store_prune) {
  test::Scratch sc("replay_prune");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  std::vector<std::string> paths;
  for (int i = 0; i < 10; ++i) {
    const int64_t t = 1792615200 + i * 600;
    const std::string p = st.new_path(t, "Oda");
    write_replay(p, header_at(t, "Oda"), 300);
    paths.push_back(p);
  }
  CHECK(st.pin(paths[0]));   // the oldest two are kept for good
  CHECK(st.pin(paths[1]));
  st.set_active(paths[2]);   // being played: never touched
  CHECK_EQ(st.prune(5, 200), 2);   // 7 automatic (+1 active): the newest 5 stay, paths[3] and paths[4] go
  CHECK(fs::exists(fs::u8path(paths[2])));
  CHECK(!fs::exists(fs::u8path(paths[3])) && !fs::exists(fs::u8path(paths[4])));
  for (int i = 5; i < 10; ++i) CHECK(fs::exists(fs::u8path(paths[size_t(i)])));
  // the size cap: 0 MB deletes oldest first but the newest automatic one always stays
  CHECK_EQ(st.prune(5, 0), 4);
  CHECK(fs::exists(fs::u8path(paths[9])));
  CHECK(!fs::exists(fs::u8path(paths[8])));
  int pinned = 0;
  for (const ReplayInfo& r : st.list()) pinned += r.pinned ? 1 : 0;
  CHECK_EQ(pinned, 2);
  CHECK(fs::exists(fs::u8path(paths[2])));
  CHECK(!st.remove(paths[2]));   // active
  st.release(paths[2]);
  CHECK(st.remove(paths[2]));
}

// ───────────────────────── [v31 replaykeep] retention: count AND disk cap, oldest first ─────────────────────────

namespace {

// A finished replay of about `approx_bytes` (an incompressible seed blob pads it), created at `unix`.
std::string write_sized(ReplayStore& st, int64_t unix, size_t approx_bytes, const std::string& room = "Oda") {
  const std::string p = st.new_path(unix, room);
  Recorder rec;
  CHECK(rec.start(p, header_at(unix, room)));
  std::vector<uint8_t> noise(approx_bytes, 0);
  uint32_t x = uint32_t(unix) * 2654435761u + 12345u;
  for (uint8_t& b : noise) {
    x = x * 1664525u + 1013904223u;
    b = uint8_t(x >> 24);
  }
  ReplayTick t;
  t.ds_epoch = 1, t.n = 0, t.frame = 100, t.recv_bitmap = 0x07, t.data_len = 4;
  t.data.assign(12, 0);
  rec.put_tick(t);
  rec.put_seed(SeedPoint{1, 1, 100}, {SeedBlob{"melonds_state", noise}});
  CHECK(rec.finish(true));
  return p;
}

bool exists(const std::string& p) { return fs::exists(fs::u8path(p)); }

size_t autos_in(ReplayStore& st) {
  size_t n = 0;
  for (const ReplayInfo& r : st.list()) n += r.pinned ? 0 : 1;
  return n;
}

}  // namespace

TEST(replay_retention_defaults_and_overrides) {
  const Retention d = resolve_retention(false, 0, 0);
  CHECK(d.keep_matches == 50 && d.cap_mb == 2000);
  const Retention sw = resolve_retention(true, 0, 0);
  CHECK(sw.keep_matches == 20 && sw.cap_mb == 512);
  const Retention o = resolve_retention(false, 7, 300);
  CHECK(o.keep_matches == 7 && o.cap_mb == 300);
  // out of range reads as unset
  const Retention bad = resolve_retention(true, -3, 10);
  CHECK(bad.keep_matches == 20 && bad.cap_mb == 512);
  const Retention huge = resolve_retention(false, 5000, 999999);
  CHECK(huge.keep_matches == 50 && huge.cap_mb == 2000);
  // each override is independent
  const Retention one = resolve_retention(true, 12, 0);
  CHECK(one.keep_matches == 12 && one.cap_mb == 512);
}

TEST(replay_prune_count_cap_oldest_first) {
  test::Scratch sc("replay_keep_count");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  std::vector<std::string> paths;
  for (int i = 0; i < 55; ++i) paths.push_back(write_sized(st, 1792615200 + i * 90, 2000));
  CHECK_EQ(autos_in(st), size_t(55));
  std::vector<std::string> gone;
  CHECK_EQ(st.prune(kDesktopRetention.keep_matches, kDesktopRetention.cap_mb, &gone), 5);
  CHECK_EQ(gone.size(), size_t(5));
  for (int i = 0; i < 5; ++i) CHECK(!exists(paths[size_t(i)]));   // the five oldest
  for (int i = 5; i < 55; ++i) CHECK(exists(paths[size_t(i)]));
  CHECK_EQ(autos_in(st), size_t(50));
  // nothing to do the second time
  CHECK_EQ(st.prune(kDesktopRetention.keep_matches, kDesktopRetention.cap_mb), 0);
  // the Switch rule on the same folder: 20 matches
  CHECK_EQ(st.prune(kSwitchRetention.keep_matches, kSwitchRetention.cap_mb), 30);
  CHECK_EQ(autos_in(st), size_t(20));
  CHECK(exists(paths[54]) && exists(paths[35]) && !exists(paths[34]));
}

TEST(replay_prune_size_cap_oldest_first) {
  test::Scratch sc("replay_keep_size");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  std::vector<std::string> paths;
  for (int i = 0; i < 6; ++i) paths.push_back(write_sized(st, 1792615200 + i * 90, 400000));   // ~0.4 MB each
  // 50 matches allowed, but 1 MB of disk: only the newest two (~0.8 MB) fit
  CHECK_EQ(st.prune(50, 1), 4);
  CHECK(!exists(paths[0]) && !exists(paths[1]) && !exists(paths[2]) && !exists(paths[3]));
  CHECK(exists(paths[4]) && exists(paths[5]));
  // an impossible cap still leaves the newest match
  CHECK_EQ(st.prune(50, 0), 1);
  CHECK(!exists(paths[4]) && exists(paths[5]));
  // the count cap and the size cap together: the stricter one wins
  for (int i = 6; i < 12; ++i) paths.push_back(write_sized(st, 1792615200 + i * 90, 100000));
  CHECK_EQ(st.prune(3, 100), 4);   // 7 files -> newest 3 by count; 0.3 MB is under 100 MB
  CHECK_EQ(autos_in(st), size_t(3));
  CHECK(exists(paths[11]) && exists(paths[10]) && exists(paths[9]));
}

TEST(replay_prune_leaves_foreign_files_and_pinned_alone) {
  test::Scratch sc("replay_keep_foreign");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  const fs::path d = fs::u8path(st.dir());
  // things that live in the folder but are not replays we wrote
  test::write_file(d / "notes.txt", "hello");
  test::write_file(d / "settings.json", "{}");
  test::write_file(d / ".DS_Store", "x");
  test::write_file(d / "seal.key", "k");
  test::write_file(d / "photo.blt2rep", "this is not a replay, only called one");   // wrong magic
  test::write_file(d / "photo2.blt2rep.bak", "backup");
  fs::create_directories(d / "other");
  test::write_file(d / "other" / "20200101-000000_old.blt2rep", "folder the app never made");
  test::write_file(d.parent_path() / "blt2_slot0.sav", "SAVE");   // a save next to the replays folder
  test::write_file(d.parent_path() / "settings.json", "{\"volume\":50}");
  std::vector<std::string> paths;
  for (int i = 0; i < 6; ++i) paths.push_back(write_sized(st, 1792615200 + i * 90, 2000));
  CHECK(st.pin(paths[0]));   // kept for good, even though it is the oldest
  CHECK_EQ(st.prune(1, 0), 4);   // 5 automatic -> only the newest stays
  CHECK(exists(paths[5]));
  for (int i = 1; i < 5; ++i) CHECK(!exists(paths[size_t(i)]));
  CHECK(fs::exists(fs::u8path(st.kept_dir()) / fs::u8path(paths[0]).filename()));
  for (const char* n : {"notes.txt", "settings.json", ".DS_Store", "seal.key", "photo.blt2rep", "photo2.blt2rep.bak"}) {
    CHECK(fs::exists(d / n));
  }
  CHECK(fs::exists(d / "other" / "20200101-000000_old.blt2rep"));
  CHECK(fs::exists(d.parent_path() / "blt2_slot0.sav") && fs::exists(d.parent_path() / "settings.json"));
  CHECK_EQ(test::read_file(d / "photo.blt2rep"), std::string("this is not a replay, only called one"));
  bool saw_foreign = false;
  for (const ReplayInfo& r : st.list()) saw_foreign = saw_foreign || (r.file_name == "photo.blt2rep" && r.foreign);
  CHECK(saw_foreign);
  // the foreign file does not take a count slot or any of the disk cap either
  CHECK_EQ(st.prune(1, 0), 0);
}

TEST(replay_prune_partial_and_damaged_files) {
  test::Scratch sc("replay_keep_damaged");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  const fs::path d = fs::u8path(st.dir());
  const std::string a = write_sized(st, 1792615200, 2000);
  const std::string b = write_sized(st, 1792615300, 2000);
  const std::string c = write_sized(st, 1792615400, 2000);
  // a crash left a .part: it becomes a partial replay, an ordinary automatic one dated by its header
  const std::string crashed = st.new_path(1792615350, "Çökme");
  write_replay(crashed, header_at(1792615350, "Çökme"), 2000, false);
  // an empty file and a cut header: ours (the magic, or nothing), unreadable -> they sort as the oldest
  test::write_file(d / "20200101-000000_empty.blt2rep", "");
  {
    fmt::Bytes pre = fmt::encode_prefix(header_at(1792615000, "cut"));
    pre.resize(pre.size() / 2);
    std::ofstream f(d / "20200101-000001_cut.blt2rep", std::ios::binary);
    f.write(reinterpret_cast<const char*>(pre.data()), std::streamsize(pre.size()));
  }
  // a corrupt body behind a good header, no END
  {
    const std::string x = write_sized(st, 1792615500, 20000);
    std::vector<char> raw;
    {
      std::ifstream in(fs::u8path(x), std::ios::binary);
      raw.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    raw.resize(raw.size() - 700);   // a cut tail
    std::ofstream o(fs::u8path(x), std::ios::binary | std::ios::trunc);
    o.write(raw.data(), std::streamsize(raw.size()));
  }
  // under the cap everything stays, damaged and partial included (they are listed, the player may Delete them)
  std::vector<ReplayInfo> l = st.list();
  CHECK_EQ(l.size(), size_t(7));
  int damaged = 0, partial = 0;
  for (const ReplayInfo& r : l) {
    damaged += r.compat == ReplayCompat::Damaged ? 1 : 0;
    partial += r.partial ? 1 : 0;
    CHECK(!r.foreign);
  }
  CHECK(damaged >= 2 && partial >= 4);
  // [REPLAY-IDX] (owner, 22 Nov 2026) a damaged automatic replay is not deleted for being damaged (REPLAY-FMT's RK-3 is
  // undone): under the caps every file stays, the damaged ones included (the board asks the player)
  CHECK_EQ(st.prune(50, 2000), 0);
  CHECK(fs::exists(d / "20200101-000000_empty.blt2rep") && fs::exists(d / "20200101-000001_cut.blt2rep"));
  CHECK_EQ(st.list().size(), size_t(7));
  // over the count the unreadable ones go first (they have no date), then the oldest by header time, partial ones too
  CHECK_EQ(st.prune(5, 2000), 2);
  CHECK(!fs::exists(d / "20200101-000000_empty.blt2rep") && !fs::exists(d / "20200101-000001_cut.blt2rep"));
  CHECK(exists(a) && exists(b) && exists(c) && exists(crashed));
  // the 3 newest by header time stay: the cut-tail one (500), c (400), the crashed one (350); b (300) and a (200) go
  CHECK_EQ(st.prune(3, 2000), 2);
  CHECK(!exists(a) && !exists(b) && exists(c) && exists(crashed));
}

TEST(replay_prune_never_touches_files_in_use) {
  test::Scratch sc("replay_keep_inuse");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  std::vector<std::string> paths;
  for (int i = 0; i < 4; ++i) paths.push_back(write_sized(st, 1792615200 + i * 90, 400000));
  // being played: the oldest one; being recorded: a .part that is not listed
  st.set_active(paths[0]);
  const std::string rec = st.new_path(1792615200 + 10 * 90, "Oda");
  {
    const std::string tmp = write_sized(st, 1792615200 + 11 * 90, 700000);
    std::error_code ec;
    fs::rename(fs::u8path(tmp), fs::u8path(rec + ".part"), ec);
    CHECK(!ec);
  }
  st.set_active(rec);
  CHECK_EQ(st.list().size(), size_t(4));   // the .part is hidden
  // a very strict count: the played and recorded files stay anyway; the others go but the newest automatic one
  CHECK_EQ(st.prune(1, 2000), 2);
  CHECK(exists(paths[0]) && exists(rec + ".part"));
  CHECK(!exists(paths[1]) && !exists(paths[2]) && exists(paths[3]));
  // the disk cap counts what is in use: 0.4 (played) + 0.7 (recording) + 0.4 (newest) > 1 MB, but the newest stays
  CHECK_EQ(st.prune(50, 1), 0);
  CHECK(exists(paths[0]) && exists(rec + ".part") && exists(paths[3]));
  // the in-use bytes use up the cap: 1.1 MB in use + 3 files of 0.4 MB = 2.3 MB > 2 MB, so the oldest automatic one goes
  // (without the in-use bytes 1.2 MB would have fitted)
  const std::string x = write_sized(st, 1792615200 + 20 * 90, 400000);
  const std::string y = write_sized(st, 1792615200 + 21 * 90, 400000);
  CHECK_EQ(st.prune(50, 2), 1);
  CHECK(!exists(paths[3]) && exists(x) && exists(y));
  // released: the recording finished (renamed to its final name by the recorder), the player left
  st.release(paths[0]);
  st.release(rec);
  std::error_code ec;
  fs::rename(fs::u8path(rec + ".part"), fs::u8path(rec), ec);
  CHECK_EQ(st.prune(1, 2000), 3);   // y is the newest; x, the finished recording and the played one are ordinary now
  CHECK_EQ(autos_in(st), size_t(1));
  CHECK(exists(y));
}

TEST(replay_store_stale_part_and_active) {
  test::Scratch sc("replay_part");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  const std::string a = st.new_path(1792615200, "Çökme");
  write_replay(a, header_at(1792615200, "Çökme"), 2000, false);   // leaves a.part only
  CHECK(fs::exists(fs::u8path(a + ".part")) && !fs::exists(fs::u8path(a)));
  // while it is the active recording it is hidden and left alone
  st.set_active(a);
  CHECK(st.list().empty());
  CHECK(fs::exists(fs::u8path(a + ".part")));
  // not active any more (the app restarted after a crash): it becomes a partial replay
  st.release(a);
  std::vector<ReplayInfo> l = st.list();
  CHECK_EQ(l.size(), size_t(1));
  if (!l.empty()) {
    CHECK_EQ(l[0].path, a);
    CHECK(l[0].partial);
    CHECK(l[0].compat == ReplayCompat::Ok);   // it plays, up to its last chunk
    CHECK_EQ(l[0].duration_ms, uint32_t(0));  // no END
  }
  CHECK(!fs::exists(fs::u8path(a + ".part")));
  Reader r;
  CHECK(r.open(a));
  CHECK(r.partial());
  CHECK(r.tick_count() >= 1);
  // "Tekrarı kaydet" during a match pins the file being recorded: done when the recording is released
  const std::string b = st.new_path(1792616000, "Oda");
  st.set_active(b);
  write_replay(b, header_at(1792616000, "Oda"), 100);
  CHECK(st.pin(b));
  CHECK(fs::exists(fs::u8path(b)));   // not moved while in use
  bool shown_pinned = false;
  for (const ReplayInfo& x : st.list()) shown_pinned = shown_pinned || (x.path == b && x.pinned);
  CHECK(shown_pinned);
  st.release(b);
  CHECK(!fs::exists(fs::u8path(b)));
  CHECK(fs::exists(fs::u8path(st.kept_dir()) / fs::u8path(b).filename()));
}

// [v3 win] F3-3: a file in the replays folder whose name is not valid UTF-16 (made through the wide API, as only an
// unusual tool can) never ends the list; the replays around it are listed. Windows only: APFS and ext4 names are bytes.
TEST(replay_store_list_skips_a_name_that_is_not_utf16) {
#if defined(_WIN32)
  test::Scratch sc("replay_badname");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  const std::string a = st.new_path(1792615200, "Oda");
  write_replay(a, header_at(1792615200, "Oda"), 300);
  for (const fs::path& d : {fs::u8path(st.dir()), fs::u8path(st.kept_dir())}) {
    std::wstring bad = d.wstring() + L"\\x";
    bad += wchar_t(0xD800);
    bad += L".blt2rep";
    std::FILE* f = _wfopen(bad.c_str(), L"wb");
    CHECK(f != nullptr);
    if (f != nullptr) {
      std::fputs("x", f);
      std::fclose(f);
    }
  }
  bool threw = false;
  std::vector<ReplayInfo> l;
  try {
    l = st.list();
  } catch (const std::exception&) {
    threw = true;
  }
  CHECK(!threw);
  CHECK_EQ(l.size(), size_t(1));
  if (!l.empty()) CHECK_EQ(l[0].path, a);
  CHECK_EQ(st.prune(5, 200), 0);   // prune lists the same way
#endif
}

TEST(replay_store_compat) {
  test::Scratch sc("replay_compat");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.ensure_dirs());
  const fs::path d = fs::u8path(st.dir());
  write_replay((d / "a_ok.blt2rep").u8string(), header_at(1, "ok"), 50);
  write_replay((d / "b_version.blt2rep").u8string(), header_at(2, "v", std::string(64, 'c')), 50);
  write_replay((d / "c_bios.blt2rep").u8string(), header_at(3, "b", kStatic, std::string(64, 'd')), 50);
  write_replay((d / "d_noseed.blt2rep").u8string(), header_at(4, "n"), 50, true, false);
  {
    std::ofstream f(d / "e_garbage.blt2rep", std::ios::binary);
    f << "not a replay at all";
  }
  {
    std::ofstream f(d / "f_future.blt2rep", std::ios::binary);
    f << "BLT2RPL2" << std::string(64, '\0');
  }
  {
    std::ofstream f(d / "notes.txt", std::ios::binary);   // other files are ignored
    f << "x";
  }
  std::map<std::string, ReplayCompat> got;
  for (const ReplayInfo& r : st.list()) got[r.file_name] = r.compat;
  CHECK_EQ(got.size(), size_t(6));
  CHECK(got["a_ok.blt2rep"] == ReplayCompat::Ok);
  CHECK(got["b_version.blt2rep"] == ReplayCompat::OtherVersion);
  CHECK(got["c_bios.blt2rep"] == ReplayCompat::OtherVersion);   // [E-FREEBIOS] no "another BIOS" any more
  CHECK(got["d_noseed.blt2rep"] == ReplayCompat::Damaged);
  CHECK(got["e_garbage.blt2rep"] == ReplayCompat::Damaged);
  CHECK(got["f_future.blt2rep"] == ReplayCompat::OtherVersion);
  CHECK_EQ(std::string(to_string(ReplayCompat::OtherBios)), std::string("other_bios"));
}

TEST(replay_store_can_record) {
  UiText why;
  CHECK(!ReplayStore::can_record(49ull * 1000 * 1000, &why));
  CHECK(!why.tr.empty() && !why.en.empty());
  CHECK(ReplayStore::can_record(50ull * 1000 * 1000));
  test::Scratch sc("replay_free");
  ReplayStore st(sc.dir.u8string(), kStatic, kClass);
  CHECK(st.free_bytes() > 0);
}
