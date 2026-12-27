// app20/tests/app_tests/test_qios6.cpp -- [3.7 Q-IOS6] the settings file is read with a size limit (docs/v37/Q-IOS6.md, area 2, round 1).
// On iOS <Documents>/launcher_settings.json is visible in the Files app, so anyone can put a file of any size there; the app used to read it
// whole at every start. Now at most kSettingsFileMax (1 MiB, the JSON parser's own limit) is read; a bigger file gets the defaults, as before
// (it never parsed), but without being read.
#include <chrono>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {
#if defined(_WIN32)
constexpr std::uintmax_t kHuge = std::uintmax_t(64) << 20;   // NTFS would allocate the clusters: 64 MiB there
#else
constexpr std::uintmax_t kHuge = std::uintmax_t(16) << 30;   // sparse on APFS / ext4: no disk used
#endif
// a valid settings file of exactly `size` bytes: a player name, then spaces up to the size
std::string padded_settings(size_t size) {
  const std::string head = "{\"player_name\": \"Planted\"";
  std::string t = head;
  t.append(size - head.size() - 1, ' ');
  t += "}";
  return t;
}
std::unique_ptr<AppMachine> machine_on(const fs::path& data) {
  AppConfig cfg;
  cfg.v3_setup = false;
  cfg.os = Os::Linux;
  cfg.rom_path = "/rom/game.nds";
  cfg.short_identity = "73ee1ba6";
  cfg.env = test::env_of({{"BLT2_CONFIG_DIR", data.u8string()}});
  return std::make_unique<AppMachine>(cfg, AppServices{});
}
}  // namespace

TEST(qios6_settings_reader_has_a_size_limit) {
  test::Scratch d("qios6-read");
  const fs::path p = d.dir / "launcher_settings.json";
  std::string t, err;
  CHECK_EQ(read_settings_text(p.u8string(), &t, &err), 0);   // missing
  test::write_file(p, padded_settings(kSettingsFileMax));     // exactly the limit: read
  CHECK_EQ(read_settings_text(p.u8string(), &t, &err), 1);
  CHECK_EQ(t.size(), kSettingsFileMax);
  Settings s;
  CHECK(load_settings(p.u8string(), s, &err));
  CHECK_EQ(s.player_name, std::string("Planted"));
  Settings over;   // the limit drops nothing that could load: one byte more never parsed (json.cpp's own text limit)
  CHECK(!settings_from_json(padded_settings(kSettingsFileMax + 1), over, &err));
  test::write_file(p, padded_settings(kSettingsFileMax + 1));   // one byte more: refused, defaults
  CHECK_EQ(read_settings_text(p.u8string(), &t, &err), -1);
  CHECK(t.empty());
  CHECK(err.find("bigger than") != std::string::npos);
  Settings big;
  big.player_name = "x";
  CHECK(!load_settings(p.u8string(), big, &err));
  CHECK_EQ(big.player_name, std::string("Bomber1"));
  // a huge file (sparse 16 GiB here, 64 MiB on Windows): refused at once, nothing big held
  {
    std::error_code ec;
    fs::resize_file(p, kHuge, ec);
    CHECK(!ec);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK_EQ(read_settings_text(p.u8string(), &t, &err), -1);
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 2.0);
    CHECK(t.empty());
  }
}

TEST(qios6_app_start_ignores_an_oversized_settings_file) {
  // within the limit: the app takes the file's settings
  {
    test::Scratch d("qios6-start-ok");
    fs::create_directories(d.dir / "data");
    test::write_file(d.dir / "data" / "launcher_settings.json", padded_settings(kSettingsFileMax));
    auto m = machine_on(d.dir / "data");
    CHECK_EQ(m->settings().player_name, std::string("Planted"));
  }
  // over the limit: defaults, as before (the parser refused it after reading it whole; now it is not read)
  {
    test::Scratch d("qios6-start-big");
    fs::create_directories(d.dir / "data");
    test::write_file(d.dir / "data" / "launcher_settings.json", padded_settings(kSettingsFileMax + 4096));
    auto m = machine_on(d.dir / "data");
    CHECK_EQ(m->settings().player_name, std::string("Bomber1"));
  }
  // a huge file: the start returns at once with the defaults (before: the whole file was read into memory at every start)
  {
    test::Scratch d("qios6-start-sparse");
    fs::create_directories(d.dir / "data");
    const fs::path p = d.dir / "data" / "launcher_settings.json";
    test::write_file(p, "{}");
    std::error_code ec;
    fs::resize_file(p, kHuge, ec);
    CHECK(!ec);
    const auto t0 = std::chrono::steady_clock::now();
    auto m = machine_on(d.dir / "data");
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 10.0);
    CHECK_EQ(m->settings().player_name, std::string("Bomber1"));
  }
}
