// app20/tests/app_tests/test_controls.cpp -- launcher/src/controls.rs tests, ported one-to-one (names kept).
#include <algorithm>

#include "app/app_api.h"
#include "app/json.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

TEST(default_pad_layout_is_positional) {
  const PadBindings b;
  CHECK_EQ(b.get("A"), std::string("b"));
  CHECK_EQ(b.get("B"), std::string("a"));
  CHECK_EQ(b.get("X"), std::string("y"));
  CHECK_EQ(b.get("Y"), std::string("x"));
  CHECK_EQ(b.movement, std::string("both"));
  for (const char* t : kPadTargets) {
    const std::string v = b.get(t);
    CHECK(std::any_of(std::begin(kSdlButtons), std::end(kSdlButtons), [&](const char* s) { return v == s; }));
  }
}

TEST(input_config_has_one_entry_per_player) {
  PlayerPads pads;
  pads.pads[1].set("R", "x");
  auto m = [](const std::string& n) {
    PartyMember p;
    p.pad_id = 1;
    p.pad_name = n;
    p.pad_path = "/p/" + n;
    return p;
  };
  const std::vector<PartyMember> members = {m(""), m("Pad2"), m("Pad3")};
  const std::string text = input_config_json("UP=Up", pads, members, nullptr, {"Ayse", "Oyuncu 2"});
  json::Value j;
  CHECK(json::parse(text, j));
  CHECK_EQ(j["schema"].as_string(), std::string("blt2-input/1"));
  CHECK_EQ(j["players"].items()[0]["name"].as_string(), std::string("Ayse"));
  CHECK_EQ(j["players"].items()[2]["name"].as_string(), std::string("P3"));
  const auto& pl = j["players"].items();
  CHECK_EQ(pl.size(), static_cast<size_t>(3));
  CHECK_EQ(pl[0]["keyboard"].as_string(), std::string("UP=Up"));
  CHECK(!pl[1].has("keyboard"));
  CHECK_EQ(pl[1]["pad"]["buttons"]["R"].as_string(), std::string("x"));
  CHECK_EQ(pl[2]["pad"]["match"]["name"].as_string(), std::string("Pad3"));
  CHECK_EQ(pl[2]["player"].as_int(), static_cast<int64_t>(3));
}

TEST(pad_hints_equal_the_runner_party_hints) {
  // INTEG (U2-1): wp2/src/party.cpp kPadSdlHints must hold exactly kPadSdlHints (same order). Skipped when the
  // runner sources are not in the checkout.
  const auto src = test::repo_root() / "wp2" / "src" / "party.cpp";
  const std::string cpp = test::read_file(src);
  if (cpp.empty()) {
    std::fprintf(stderr, "  (%s not found: skipped)\n", src.u8string().c_str());
    return;
  }
  const auto start = cpp.find("kPadSdlHints[][2] = {");
  CHECK(start != std::string::npos);
  if (start == std::string::npos) return;
  const auto end = cpp.find("};", start);
  const std::string body = cpp.substr(start, end - start);
  std::vector<std::pair<std::string, std::string>> got;
  std::istringstream lines(body);
  std::string line;
  std::getline(lines, line);   // skip the declaration line
  while (std::getline(lines, line)) {
    std::vector<std::string> q;
    size_t pos = 0;
    std::string part;
    for (char c : line) {
      if (c == '"') {
        q.push_back(part);
        part.clear();
      } else {
        part.push_back(c);
      }
    }
    q.push_back(part);
    (void)pos;
    if (q.size() >= 5) got.emplace_back(q[1], q[3]);
  }
  std::vector<std::pair<std::string, std::string>> want;
  for (const auto& h : kPadSdlHints) want.emplace_back(h[0], h[1]);
  CHECK(got == want);
}

TEST(labels_name_both_pad_families) {
  CHECK_EQ(pad_button_label("b").first.get(Lang::Tr), std::string("Sağ tuş"));
  CHECK(pad_button_label("b").second.find("PS ○") != std::string::npos);
  CHECK_EQ(pad_button_label("leftshoulder").first.get(Lang::En), std::string("Left shoulder"));
}

// ---- U3 additions ----

TEST(u3_keymap_env_string_is_the_runner_format) {
  const KeyBindings k;
  CHECK_EQ(k.to_env_string(), std::string("UP=Up,DOWN=Down,LEFT=Left,RIGHT=Right,A=Z,B=X,X=S,Y=A,L=Q,R=W,START=Return,SELECT=Backspace"));
}

TEST(u3_first_pad_goes_to_p1_and_unseen_pads_stay_empty) {
  PadInfo first;
  first.name = "Xbox";
  first.path = "/dev/a";
  first.guid = "g1";
  std::vector<PartyMember> members(3);   // P2, P3 added by automation: no pad seen
  const std::string text = input_config_json("K", PlayerPads{}, members, &first, {"Ali"});
  json::Value j;
  CHECK(json::parse(text, j));
  const auto& pl = j["players"].items();
  CHECK_EQ(pl[0]["pad"]["match"]["path"].as_string(), std::string("/dev/a"));
  CHECK_EQ(pl[1]["pad"]["match"]["path"].as_string(), std::string(""));
  CHECK_EQ(pl[1]["name"].as_string(), std::string("P2"));
  test::Scratch s("inputcfg");
  const std::string path = (s.dir / "sub" / "input_config.json").u8string();
  std::string err;
  CHECK(write_input_config(path, text, &err));
  CHECK_EQ(test::read_file(s.dir / "sub" / "input_config.json"), text);
}
