// app20/tests/app_tests/test_bios.cpp -- [E-FREEBIOS] ruling 283: the real DS BIOS is gone. What is left of track D: the
// SHA-1 the Kurulum's ROM check uses, the firmware size rule it turns files away with, and the proof that a 3.5 settings
// file naming the player's bios7.bin / bios9.bin still loads (the keys are ignored and dropped at the next save). Every
// file here is SYNTHETIC; no BIOS dump is used or needed.
#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

bool contains(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

}  // namespace

TEST(bios_sha1_known_vectors) {
  CHECK_EQ(sha1_hex("", 0), std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
  CHECK_EQ(sha1_hex("abc", 3), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
  const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";   // 56 bytes: the padding edge
  CHECK_EQ(sha1_hex(two.data(), two.size()), std::string("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
  const std::string million(1000000, 'a');
  CHECK_EQ(sha1_hex(million.data(), million.size()), std::string("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
}

TEST(bios_firmware_sizes) {
  CHECK(bios_firmware_size_ok(128 * 1024) && bios_firmware_size_ok(256 * 1024) && bios_firmware_size_ok(512 * 1024));
  CHECK(!bios_firmware_size_ok(0) && !bios_firmware_size_ok(64 * 1024) && !bios_firmware_size_ok(256 * 1024 + 1));
}

// A 3.5 settings file names the player's bios7.bin / bios9.bin: it loads on every platform (the keys are not read), the
// game file stays, and the next save writes no BIOS key.
TEST(freebios_35_settings_with_bios_paths_load) {
  const std::string v35 =
      "{\"player_name\":\"Ali\",\"rom_path\":\"/x/oyun.nds\",\"bios7_path\":\"/x/bios/bios7.bin\","
      "\"bios9_path\":\"/x/bios/bios9.bin\",\"rom_stamp\":\"123:456\"}";
  Settings s;
  std::string err;
  CHECK(settings_from_json(v35, s, &err));
  CHECK_EQ(s.player_name, std::string("Ali"));
  CHECK_EQ(s.rom_path, std::string("/x/oyun.nds"));
  CHECK_EQ(s.rom_stamp, std::string("123:456"));
  const std::string out = settings_to_json(s);
  CHECK(!contains(out, "bios7_path") && !contains(out, "bios9_path"));
  CHECK(contains(out, "\"rom_path\"") && contains(out, "\"rom_stamp\""));
  // the same through a file, as the app loads it at start
  test::Scratch sc("freebios-settings");
  const fs::path f = sc.dir / "launcher_settings.json";
  test::write_file(f, v35);
  Settings l;
  CHECK(load_settings(f.u8string(), l, &err));
  CHECK_EQ(l.rom_path, std::string("/x/oyun.nds"));
  // a BIOS key of a wrong type is ignored like any unknown key (never a reason to drop the whole file)
  Settings odd;
  CHECK(settings_from_json("{\"player_name\":\"Ali\",\"bios7_path\":5,\"bios9_path\":null}", odd, &err));
  CHECK_EQ(odd.player_name, std::string("Ali"));
}
