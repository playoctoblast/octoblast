// app20/tests/app_tests/test_device_lang.cpp -- [3.7 S-DIL] ruling 489: a new install starts in the device's language (Turkish or, for every
// other device, English), once; a settings file that is there is never changed by it (app/device_lang.h, app_state.cpp).
#include "../../../ps4/src/device_lang_ps4.h"
#include "app/app_api.h"
#include "app/device_lang.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {
// One start of the app on `data` by a device that answers `device`; the language the app runs in.
std::string start(const fs::path& data, const std::string& device, Os os = Os::Linux, std::optional<Lang> choose = std::nullopt) {
  AppConfig cfg;
  cfg.os = os;
  cfg.short_identity = "73ee1ba6";
  cfg.device_language = device;
  cfg.env = test::env_of({{"BLT2_CONFIG_DIR", data.u8string()}});
  AppMachine m(cfg, AppServices{});
  if (choose) m.apply(make_action(UiActionKind::SetLanguage, {}, static_cast<int>(*choose)));   // Ayarlar > Dil
  return m.settings().language;
}
std::string saved(const fs::path& data) {
  Settings s;
  s.language = "?";
  std::string err;
  return load_settings((data / "launcher_settings.json").u8string(), s, &err) ? s.language : "error: " + err;
}
}  // namespace

TEST(device_lang_rule) {
  for (const char* tr : {"tr", "tr-TR", "tr_TR.UTF-8", "TR", "tr-CY", "tr,en", "tr-TR,sv-SE", " tr"}) CHECK_EQ(first_language(tr), std::string("tr"));
  for (const char* en : {"en-GB", "en", "de", "de-DE", "sv", "sv,tr", "sv-SE,tr-TR", "", ",tr", "C", "trv", "t", "az", "ja"}) CHECK_EQ(first_language(en), std::string("en"));
}

TEST(device_lang_ps4_values) {
  CHECK_EQ(first_language(ps4lang::tag(0, 19)), std::string("tr"));
  for (int32_t v : {0, 1, 4, 13, 18, 20, -1, 1000}) CHECK_EQ(first_language(ps4lang::tag(0, v)), std::string("en"));
  CHECK_EQ(std::string(ps4lang::tag(-1, 19)), std::string());   // the call failed: no answer
}

TEST(device_lang_first_start_is_saved_and_stays) {
  int n = 0;
  for (Os os : {Os::Linux, Os::MacOs, Os::Windows, Os::Android, Os::IOS, Os::Switch, Os::Ps4}) {
    test::Scratch d("devlang-first" + std::to_string(n++));
    const fs::path tr = d.dir / "tr", en = d.dir / "en", none = d.dir / "none";
    CHECK_EQ(start(tr, "tr-TR", os), std::string("tr"));
    CHECK_EQ(saved(tr), std::string("tr"));
    CHECK_EQ(start(tr, "en-GB", os), std::string("tr"));   // the device's language changed later: the app's does not
    CHECK_EQ(start(en, "sv,tr", os), std::string("en"));
    CHECK_EQ(saved(en), std::string("en"));
    CHECK_EQ(start(en, "tr-TR", os), std::string("en"));
    CHECK_EQ(start(none, "", os), std::string("en"));
  }
}

TEST(device_lang_existing_install_never_changes) {
  test::Scratch d("devlang-old");
  const auto with = [&](const char* name, const std::string& text) {
    fs::create_directories(d.dir / name);
    test::write_file(d.dir / name / "launcher_settings.json", text);
    return d.dir / name;
  };
  CHECK_EQ(start(with("nokey", "{\"player_name\": \"Bomber7\"}"), "en-GB"), std::string("tr"));   // an old version's file
  CHECK_EQ(saved(d.dir / "nokey"), std::string("tr"));
  CHECK_EQ(start(with("tr", "{\"language\": \"tr\"}"), "en-GB"), std::string("tr"));
  CHECK_EQ(start(with("en", "{\"language\": \"en\"}"), "tr-TR"), std::string("en"));
  CHECK_EQ(start(with("broken", "{\"language\": "), "en-GB"), std::string("tr"));   // unreadable: the defaults, as before
  CHECK_EQ(start(with("empty", ""), "en-GB"), std::string("tr"));
}

TEST(device_lang_players_choice_wins) {
  test::Scratch d("devlang-choice");
  CHECK_EQ(start(d.dir, "sv", Os::Linux, Lang::Tr), std::string("tr"));
  CHECK_EQ(saved(d.dir), std::string("tr"));
  CHECK_EQ(start(d.dir, "sv"), std::string("tr"));
}
