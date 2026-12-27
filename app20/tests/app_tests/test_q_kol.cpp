// app20/tests/app_tests/test_q_kol.cpp -- [3.7 Q-KOL] H-474: the SDL-free decisions about a game controller:
//   * host/common/input_kind.h pad_words (which words a pad gets) and mfi_nintendo_by_position (iOS:
//     Apple names a Nintendo pad's buttons by their letter; the mapping is turned round by position, once, for these pads and that driver only);
//   * ui/pad_hint.h: the right button confirms and the bottom one goes back on every pad, and the word is what is printed on that button;
//   * app/input_config.cpp: two pads of one make without a path (phones, tablets) are told apart by their place.
// The same decisions behind SDL's own driver, with every kind of pad: ios/tests/q_kol_pads_test.mm.
#include <string>

#include "app/app_api.h"
#include "app/json.h"
#include "host/common/input_kind.h"
#include "test_main.h"
#include "ui/pad_hint.h"

using namespace blt2;
using namespace blt2::app;

TEST(q_kol_pad_words) {
  auto is = [](host::PadWords w, int ps, int family) { return int(w.ps) == ps && int(w.family) == family; };
  CHECK(is(host::pad_words(4, 0x054c, "PS4 Controller"), 4, 0));
  CHECK(is(host::pad_words(7, 0x054c, "PS5 Controller"), 5, 0));
  CHECK(is(host::pad_words(2, 0x045e, "Xbox Series X Controller"), 0, 1));
  CHECK(is(host::pad_words(1, 0x045e, "Xbox 360 Controller"), 0, 3));
  CHECK(is(host::pad_words(5, 0x057e, "Nintendo Switch Pro Controller"), 0, 2));
  CHECK(is(host::pad_words(13, 0x057e, "Nintendo Switch Joy-Con (L/R)"), 0, 2));
  // Backbone One: SDL gives the PlayStation edition type 7 on iOS; elsewhere its name tells
  CHECK(is(host::pad_words(0, 0x358a, "Backbone One"), 0, 0));
  CHECK(is(host::pad_words(7, 0x358a, "Backbone One"), 5, 0));
  CHECK(is(host::pad_words(0, 0x358a, "Backbone One PlayStation Edition"), 5, 0));
  CHECK(is(host::pad_words(0, 0x1234, "Some PlayStation pad"), 0, 0));
}

TEST(q_kol_nintendo_mapping_by_position) {
  const std::string by_letter = "05000000,Pro Controller,a:b0,b:b1,x:b14,y:b15,back:b3,dpup:b7,leftx:a6,lefty:a7~,platform:iOS,";
  const std::string by_place = "05000000,Pro Controller,a:b1,b:b0,x:b15,y:b14,back:b3,dpup:b7,leftx:a6,lefty:a7~,platform:iOS,";
  const auto r = host::mfi_nintendo_by_position(by_letter, 0x057e, 0x2009, 'm');
  CHECK(r.has_value());
  if (r) CHECK_EQ(*r, by_place);
  CHECK(host::mfi_nintendo_by_position(by_letter, 0x057e, 0x2008, 'm').has_value());        // a pair of Joy-Cons
  CHECK(!host::mfi_nintendo_by_position(by_place, 0x057e, 0x2009, 'm').has_value());        // turned round already
  CHECK(!host::mfi_nintendo_by_position(by_letter, 0x057e, 0x2009, 'h').has_value());       // HIDAPI (Mac, Windows): follows the hint itself
  CHECK(!host::mfi_nintendo_by_position(by_letter, 0x057e, 0x2006, 'm').has_value());       // one Joy-Con: SDL has it by position
  CHECK(!host::mfi_nintendo_by_position(by_letter, 0x054c, 0x0ce6, 'm').has_value());       // a DualSense
  CHECK(!host::mfi_nintendo_by_position("05000000,Pro Controller,a:b0,b:b1,", 0x057e, 0x2009, 'm').has_value());
}

TEST(q_kol_words_are_the_buttons_that_do_it) {
  UiFrameInput in;
  in.platform.kind = PlatformKind::Mac;
  in.input.last_device = InputDevice::Pad;
  auto words = [&] { return std::string(ui::confirm_name(in)) + " " + ui::back_name(in) + " " + ui::select_name(in, Lang::Tr) + " " + ui::confirm_press_tr(in); };
  CHECK_EQ(words(), std::string("B A Menü tuşu B'ye"));   // a pad of an unknown make: Xbox letters; [3.7 T-CILASON 3] KOL-3: no "−" is printed on it
  for (PlatformKind k : {PlatformKind::Mac, PlatformKind::Windows, PlatformKind::Android, PlatformKind::IOS}) {
    in.platform.kind = k;
    in.input.pad_ps = 0, in.input.pad_family = 1;
    CHECK_EQ(words(), std::string("B A {VIEW} B'ye"));
    in.input.pad_family = 3;
    CHECK_EQ(words(), std::string("B A {BACK} B'ye"));
    in.input.pad_family = 2;
    CHECK_EQ(words(), std::string("A B \xE2\x88\x92 A'ya"));
    in.input.pad_family = 0, in.input.pad_ps = 5;
    CHECK_EQ(words(), std::string("\xE2\x97\x8B \xE2\x9C\x95 {CREATE} \xE2\x97\x8B tuşuna"));
  }
  in.input.pad_ps = 0;
  in.platform.kind = PlatformKind::Switch, in.platform.is_switch = true;
  CHECK_EQ(words(), std::string("A B \xE2\x88\x92 A'ya"));
  in.platform.kind = PlatformKind::Ps4, in.platform.is_switch = false;
  CHECK_EQ(words(), std::string("\xE2\x97\x8B \xE2\x9C\x95 {PAD} \xE2\x97\x8B tuşuna"));
}

// [3.7 T-CILASON 3] KOL-6: "Devam etmek için …" names what the player presses: the button or the key he chose for the game's A, else "A" for a finger
TEST(t_cilason_the_games_a_is_named_by_what_is_in_the_hand) {
  UiFrameInput in;
  auto words = [&] { return ui::game_a_name(in, Lang::Tr) + "|" + ui::game_a_press_tr(in) + "|" + ui::game_a_name(in, Lang::En); };
  in.input.game_a_key = "Z";
  in.input.game_a_pad_label = UiText("Sağ tuş", "Right button");
  for (PlatformKind k : {PlatformKind::Mac, PlatformKind::Windows}) {
    in.platform.kind = k;
    for (InputDevice d : {InputDevice::Keyboard, InputDevice::Mouse}) {
      in.input.last_device = d;
      CHECK_EQ(words(), std::string("Z|Z tuşuna|Z"));
    }
  }
  in.input.game_a_key = "A";   // the key A is a key, not the DS button
  CHECK_EQ(words(), std::string("A|A tuşuna|A"));
  in.input.game_a_key = "Z";
  in.platform.kind = PlatformKind::Android;   // a tablet with a keyboard: what was used last
  in.input.last_device = InputDevice::Keyboard;
  CHECK_EQ(words(), std::string("Z|Z tuşuna|Z"));
  in.input.last_device = InputDevice::Touch;
  CHECK_EQ(words(), std::string("A|A'ya|A"));
  in.platform.has_keyboard = false;
  in.input.last_device = InputDevice::Keyboard;
  CHECK_EQ(words(), std::string("A|A'ya|A"));
  // a pad: the button the player chose
  in.platform = UiPlatform{};
  in.input.last_device = InputDevice::Pad;
  in.input.pad_family = 1;
  CHECK_EQ(words(), std::string("B|B'ye|B"));
  in.input.game_a_pad = "a";
  CHECK_EQ(words(), std::string("A|A'ya|A"));
  in.input.game_a_pad = "x";
  CHECK_EQ(words(), std::string("X|X tuşuna|X"));
  in.input.pad_ps = 5;
  CHECK_EQ(words(), std::string("\xE2\x96\xA1|\xE2\x96\xA1 tuşuna|\xE2\x96\xA1"));
  in.input.game_a_pad = "rightshoulder";
  in.input.game_a_pad_label = UiText("Sağ omuz", "Right shoulder");
  CHECK_EQ(words(), std::string("{R1}|{R1} tuşuna|{R1}"));
  in.input.pad_ps = 0;
  CHECK_EQ(words(), std::string("Sağ omuz|Sağ omuz tuşuna|Right shoulder"));
  in.input.game_a_pad = "leftstick";
  CHECK_EQ(words(), std::string("L3|L3 tuşuna|L3"));
}

TEST(t_cilason_the_menu_button_of_an_unknown_pad) {
  UiFrameInput in;
  in.platform.kind = PlatformKind::IOS;
  in.input.last_device = InputDevice::Pad;
  CHECK_EQ(ui::hold_select(in, Lang::Tr), std::string("Menü tuşunu basılı tut"));
  CHECK_EQ(ui::hold_select(in, Lang::En), std::string("Hold the menu button"));
  CHECK_EQ(ui::select_name(in, Lang::En), std::string("Menu button"));
  in.input.pad_family = 2;
  CHECK_EQ(ui::hold_select(in, Lang::Tr), std::string("\xE2\x88\x92 basılı tut"));
  in.input.pad_family = 1;
  CHECK_EQ(ui::hold_select(in, Lang::En), std::string("Hold {VIEW}"));
}

TEST(q_kol_twin_pads_are_told_apart_by_their_place) {
  std::vector<PartyMember> members(3);
  auto pad = [](PartyMember& m, int id, int index, const char* path, const char* guid) {
    m.pad_id = id, m.pad_index = index, m.pad_path = path, m.pad_guid = guid, m.pad_name = "DualSense";
  };
  pad(members[1], 11, 1, "", "g");   // P2 took the pad that was connected second
  pad(members[2], 10, 0, "", "g");
  auto match = [&](size_t i, const PadInfo* first = nullptr) {
    json::Value j;
    CHECK(json::parse(input_config_json("K", PlayerPads{}, members, first, {}), j));
    const auto& m = j["players"].items()[i]["pad"]["match"];
    return m["guid"].as_string() + "|" + m["name"].as_string() + "|" + (m.has("index") ? std::to_string(m["index"].as_int()) : "-");
  };
  CHECK_EQ(match(1), std::string("||1"));
  CHECK_EQ(match(2), std::string("||0"));
  members[2].pad_guid = "other";   // two makes: by GUID and name, as before
  CHECK_EQ(match(1), std::string("g|DualSense|-"));
  members[2].pad_guid = "g";
  members[1].pad_path = "/dev/1", members[2].pad_path = "/dev/2";   // a Mac: the path tells them apart
  CHECK_EQ(match(1), std::string("g|DualSense|-"));
  members[1].pad_path = members[2].pad_path = "";
  members[1].pad_index = members[2].pad_index = -1;                 // the place is not known: as before
  CHECK_EQ(match(1), std::string("g|DualSense|-"));
  // P1's own pad is one of the two
  members[2] = PartyMember{};
  members[1].pad_index = 1;
  PadInfo first;
  first.name = "DualSense", first.guid = "g", first.index = 0;
  CHECK_EQ(match(0, &first), std::string("||0"));
  CHECK_EQ(match(1, &first), std::string("||1"));
}
