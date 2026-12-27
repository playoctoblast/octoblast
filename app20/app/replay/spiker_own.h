// app20/app/replay/spiker_own.h -- [3.7 Z-ANAHTAR] the commentator with the player's own Claude key (rulings 455-457; docs/v37/Z-ANAHTAR.md,
// docs/v37/SPIKER_PROTOCOL.md §5, §6): the request's text and body and the reading of Claude's answer. Pure logic: no network, no key, no drawing.
//
// The twin of net/spiker/blt2_spiker.py (the server's program). Everything that is not code comes from the one file both use unchanged,
// net/spiker/istem.json; the golden vectors of both are net/blt2-net/tests/golden/spiker_prompt.txt (list, names, style -> the text) and
// spiker_answer.txt (Claude's answer -> the lines that stay).
#pragma once

#include <map>
#include <string>
#include <vector>

#include "app/json.h"
#include "app/replay/spiker.h"

namespace blt2::replay::spiker {

struct Istem {
  app::json::Value v;
  std::vector<std::string> styles;     // the file's order
  std::string model() const { return v["model"].str_or(""); }
};
bool read_istem(const std::string& text, Istem* out);      // false: not the format this code knows

using Names = std::map<int, std::string>;                  // seat 0..7 -> the name the match knows; a seat without one is a computer
Names clean_names(const Names& names);                     // without the characters of event_store::is_dropped; an empty one goes
std::string user_text(const Istem& is, const std::string& style, const Names& names, const std::vector<Moment>& m);
std::string request_body(const Istem& is, const std::string& text);       // the JSON of POST /v1/messages

// The body of a 200: only a finished answer (`end_turn`) counts, of it the list's keys, the first of each, both texts good (nothing is repaired); a
// speaker the scene does not show, or in a style without speakers, goes and its line stays. Empty: `why` = one word
struct Reading {
  std::vector<Line> lines;
  const char* why = "";                // "" | refusal | half | no_json | no_lines
};
Reading read_message(const Istem& is, const std::string& style, const Names& names, const std::vector<Moment>& m, const std::string& body);

}  // namespace blt2::replay::spiker
