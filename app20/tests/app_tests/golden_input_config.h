// app20/tests/app_tests/golden_input_config.h -- [v3-r-app] V3-SWPARTY C1 (docs/V3_R_APP.md, V3_SWPARTY_PLAN.md §5.1): the
// desktop input_config.json bytes before C1, written by the b359b12 input_config_json from the inputs of
// test_v3_r_app.cpp v3_r_app_desktop_input_config_bytes_unchanged (distinct pads; two identical pads and a player without a
// pad). C1's match_by_index is the Switch's alone: the desktop document must stay exactly these bytes.
#pragma once

namespace blt2::test {

inline constexpr const char* kGoldenInputConfigDistinct = R"GOLDEN({
  "players": [
    {
      "keyboard": "UP=Up,DOWN=Down,LEFT=Left,RIGHT=Right,A=Z,B=X,X=S,Y=A,L=Q,R=W,START=Return,SELECT=Backspace",
      "name": "Ayse",
      "pad": {
        "buttons": {
          "A": "b",
          "B": "a",
          "L": "leftshoulder",
          "R": "rightshoulder",
          "SELECT": "back",
          "START": "start",
          "X": "y",
          "Y": "x"
        },
        "match": {
          "guid": "030000005e040000e002000000006800",
          "name": "Xbox Wireless Controller",
          "path": "/dev/hid/xbox-1"
        },
        "movement": "both"
      },
      "player": 1
    },
    {
      "name": "Oyuncu 2",
      "pad": {
        "buttons": {
          "A": "b",
          "B": "a",
          "L": "leftshoulder",
          "R": "x",
          "SELECT": "back",
          "START": "start",
          "X": "y",
          "Y": "x"
        },
        "match": {
          "guid": "050000004c050000e60c000000010000",
          "name": "DualSense Wireless Controller",
          "path": "/dev/hid/ds-2"
        },
        "movement": "both"
      },
      "player": 2
    },
    {
      "name": "Oyuncu 3",
      "pad": {
        "buttons": {
          "A": "b",
          "B": "a",
          "L": "leftshoulder",
          "R": "rightshoulder",
          "SELECT": "back",
          "START": "start",
          "X": "y",
          "Y": "x"
        },
        "match": {
          "guid": "05000000c82d00000660000000010000",
          "name": "8BitDo Pro 2",
          "path": "/dev/hid/8bd-3"
        },
        "movement": "lstick"
      },
      "player": 3
    }
  ],
  "schema": "blt2-input/1",
  "written_by": "U3 app (docs/U3_C_APP.md, format docs/WP4_U2.md 5)"
})GOLDEN";

inline constexpr const char* kGoldenInputConfigIdentical = R"GOLDEN({
  "players": [
    {
      "keyboard": "UP=Up,DOWN=Down,LEFT=Left,RIGHT=Right,A=Z,B=X,X=S,Y=A,L=Q,R=W,START=Return,SELECT=Backspace",
      "name": "Ali",
      "pad": {
        "buttons": {
          "A": "b",
          "B": "a",
          "L": "leftshoulder",
          "R": "rightshoulder",
          "SELECT": "back",
          "START": "start",
          "X": "y",
          "Y": "x"
        },
        "match": {
          "guid": "030000005e040000e002000000006800",
          "name": "Xbox Wireless Controller",
          "path": "/dev/hid/a"
        },
        "movement": "both"
      },
      "player": 1
    },
    {
      "name": "Oyuncu 2",
      "pad": {
        "buttons": {
          "A": "b",
          "B": "a",
          "L": "leftshoulder",
          "R": "rightshoulder",
          "SELECT": "back",
          "START": "start",
          "X": "y",
          "Y": "x"
        },
        "match": {
          "guid": "030000005e040000e002000000006800",
          "name": "Xbox Wireless Controller",
          "path": "/dev/hid/b"
        },
        "movement": "both"
      },
      "player": 2
    },
    {
      "name": "Oyuncu 3",
      "pad": {
        "buttons": {
          "A": "b",
          "B": "a",
          "L": "leftshoulder",
          "R": "rightshoulder",
          "SELECT": "back",
          "START": "start",
          "X": "y",
          "Y": "x"
        },
        "match": {
          "guid": "",
          "name": "",
          "path": ""
        },
        "movement": "both"
      },
      "player": 3
    }
  ],
  "schema": "blt2-input/1",
  "written_by": "U3 app (docs/U3_C_APP.md, format docs/WP4_U2.md 5)"
})GOLDEN";

}  // namespace blt2::test
