// app20/tests/ui_host/ldn_cards_ui_host.cpp -- [v3.1 LDN-7] the Switch host's Kablosuz cards (host/switch/ldn/ldn_cards.cpp,
// pure: ui/ui_input.h only) built into ui_host through this file, because app20/CMakeLists.txt globs tests/ui_host/*.cpp
// and is a room identity input (it stays byte-identical). The state files' "ldn_card" key draws the same texts as the
// console (json_state.cpp).
#include "host/switch/ldn/ldn_cards.cpp"
