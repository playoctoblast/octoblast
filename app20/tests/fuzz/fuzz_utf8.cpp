// app20/tests/fuzz/fuzz_utf8.cpp -- [SEC-4] target names (harness h): the text other players and servers send that
// the app cuts, cleans or shows: utf8::decode, trim, take_chars (app/utf8.h); parse_chat_line (names by slot);
// chat_system_text; server_reply_text / server_text_shown; the event and server-replay name cleaners.
// The first byte of an input chooses the slot table the chat line is read against; the rest is the text.
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "app/app_api.h"
#include "app/events/event_wire.h"
#include "app/replay/server_replays.h"
#include "app/utf8.h"
#include "fz.h"

using namespace blt2::app;

namespace {
const char* const kDict[] = {"[Sistem] ", ": ", "\xC4\xB1", "\xC5\x9F", "\xC4\x9F", "\xC4\xB0", "\xE2\x80\xAE", "\xEF\xBB\xBF",
                             "\xF0\x9F\x92\xA3", "\xED\xA0\x80", "\xC0\x80", "\xF4\x90\x80\x80", "\xE3\x80\x80", "\x1B[31m",
                             "\r\n", "\t", "Ali", "Veli", "odaya girdi", "odadan cikti", nullptr};
}

FZ_TARGET(names, 8 * 1024, kDict) {
  if (size == 0) return;
  const uint8_t sel = data[0];
  const std::string s = blt2::fz::str(data + 1, size - 1);
  (void)utf8::decode(s);
  (void)utf8::trim(s);
  const size_t ns[] = {0, 1, 7, 10, 16, 40, 64, s.size()};
  for (size_t n : ns) {
    const std::string t = utf8::take_chars(s, n);
    FZ_CHECK("names", utf8::decode(t).size() <= n);
  }
  std::vector<std::pair<std::string, int>> by_slot;
  for (int k = 0; k < (sel & 7); ++k) by_slot.emplace_back(utf8::take_chars(s, size_t(k + 1)), (sel >> 3) & 1 ? k : 7 - k);
  if (sel & 0x80) by_slot.emplace_back(std::string(), -1);
  blt2::fz::note(parse_chat_line(s, by_slot).slot >= 0);
  (void)chat_system_text(s);
  (void)server_reply_text(s);
  (void)server_text_shown(s);
  (void)evt::clean_text(s, size_t(sel));
  (void)evt::clean_name(s);
  (void)srep::clean_name(s);
}

FZ_SEEDS(names) {
  std::vector<blt2::fz::Bytes> out;
  for (const std::string& l : blt2::fz::golden_lines("events_clean.txt")) out.push_back(blt2::fz::bytes("\x03" + l));
  for (const char* t : {"\x02" "Ali: merhaba", "\x05[Sistem] Veli odaya girdi", "\x83\xC4\xB0stanbul \xF0\x9F\x92\xA3",
                        "\x01Oda bulunamadi: ODA-001", "\x07\xED\xA0\x80\xC0\x80\xFF"})
    out.push_back(blt2::fz::bytes(t));
  return out;
}
