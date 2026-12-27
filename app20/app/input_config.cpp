// app20/app/input_config.cpp -- controls model and the blt2-input/1 writer (owner: track C).
//
// launcher/src/controls.rs (model part) and main.rs KeyBindings::to_env_string, one-to-one. The SDL pad
// watcher of the Rust launcher is gone: the app runs in the game's own SDL instance and the host forwards pad
// events as RawInput (U2-1 cannot recur). Document layout: docs/WP4_U2.md 5, read by wp2/src/party.cpp
// load_config. Keys are written in sorted order, as serde_json's default (BTreeMap) json! object did.
#include <filesystem>
#include <fstream>

#include "app/app_api.h"
#include "app/json.h"

namespace blt2::app {

namespace fs = std::filesystem;

const std::string& PadBindings::get(const std::string& ds) const {
  if (ds == "A") return a;
  if (ds == "B") return b;
  if (ds == "X") return x;
  if (ds == "Y") return y;
  if (ds == "L") return l;
  if (ds == "R") return r;
  if (ds == "START") return start;
  return select;
}

void PadBindings::set(const std::string& ds, const std::string& sdl) {
  if (ds == "A") a = sdl;
  else if (ds == "B") b = sdl;
  else if (ds == "X") x = sdl;
  else if (ds == "Y") y = sdl;
  else if (ds == "L") l = sdl;
  else if (ds == "R") r = sdl;
  else if (ds == "START") start = sdl;
  else select = sdl;
}

std::string KeyBindings::to_env_string() const {
  return "UP=" + up + ",DOWN=" + down + ",LEFT=" + left + ",RIGHT=" + right + ",A=" + a + ",B=" + b + ",X=" + x +
         ",Y=" + y + ",L=" + l + ",R=" + r + ",START=" + start + ",SELECT=" + select;
}

std::string input_config_json(const std::string& keyboard_env, const PlayerPads& pads, const std::vector<PartyMember>& members,
                              const PadInfo* first_pad, const std::vector<std::string>& names, bool match_by_index) {
  using json::Value;
  // [3.7 Q-KOL] on a phone or a tablet SDL gives no pad a path, so two pads of one make have the same GUID and name: those are told apart by their
  // place among the connected pads (`pad_index`), or the first of the two players would take the other's pad
  auto twin = [&](size_t i) {
    auto guid_of = [&](size_t k) -> std::string {
      if (k == 0) return first_pad && first_pad->path.empty() ? first_pad->guid : std::string();
      return members[k].pad_id && members[k].pad_path.empty() ? members[k].pad_guid : std::string();
    };
    const std::string own = guid_of(i);
    if (own.empty() || (i == 0 ? first_pad->index : members[i].pad_index) < 0) return false;
    for (size_t k = 0; k < members.size() && k < 8; ++k)
      if (k != i && guid_of(k) == own) return true;
    return false;
  };
  Value players = Value::array();
  for (size_t i = 0; i < members.size() && i < 8; ++i) {
    const PartyMember& m = members[i];
    const PadBindings b = i < pads.pads.size() ? pads.pads[i] : PadBindings{};
    std::string name, path, guid;
    if (i == 0) {
      if (first_pad) {
        name = first_pad->name;
        path = first_pad->path;
        guid = first_pad->guid;
      }
    } else if (m.pad_id) {
      name = m.pad_name;
      path = m.pad_path;
      guid = m.pad_guid;
    }
    // else: no pad seen by the app; the session gives this player the next free pad in connection order
    Value match = Value::object();
    if (match_by_index || twin(i)) {
      // [v3-r-app] V3-SWPARTY C1: the Switch's pads are told apart by their slot only (one GUID, one name, no path for all
      // eight); empty path / GUID / name, so the session's index pass is the first that can match (-1: no match)
      const int index = i == 0 ? (first_pad ? first_pad->index : -1) : m.pad_index;
      match.set("guid", "");
      match.set("index", index < 0 ? -1 : index);
      match.set("name", i == 0 && name == kTouchPadDeviceName ? name : "");   // [3.7 Q-TABLETKOL] P1's second choice on a tablet: the touch controller
      match.set("path", "");
    } else {
      match.set("guid", guid);
      match.set("name", name);
      match.set("path", path);
    }
    Value buttons = Value::object();
    for (const char* t : {"A", "B", "L", "R", "SELECT", "START", "X", "Y"}) buttons.set(t, b.get(t));
    Value pad = Value::object();
    pad.set("buttons", std::move(buttons));
    pad.set("match", std::move(match));
    pad.set("movement", b.movement);
    Value pl = Value::object();
    if (i == 0) pl.set("keyboard", keyboard_env);
    pl.set("name", i < names.size() ? names[i] : "P" + std::to_string(i + 1));
    pl.set("pad", std::move(pad));
    pl.set("player", static_cast<int>(i + 1));
    players.push(std::move(pl));
  }
  Value doc = Value::object();
  doc.set("players", std::move(players));
  doc.set("schema", "blt2-input/1");
  doc.set("written_by", "U3 app (docs/U3_C_APP.md, format docs/WP4_U2.md 5)");
  return json::dump_pretty(doc);
}

bool write_input_config(const std::string& path, const std::string& text, std::string* err) {
  const fs::path p = fs::u8path(path);
  std::error_code ec;
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (!f) {
    if (err) *err = "cannot write " + path;
    return false;
  }
  f << text;
  if (!f.good()) {
    if (err) *err = "write failed: " + path;
    return false;
  }
  return true;
}

std::pair<UiText, std::string> pad_button_label(const std::string& sdl) {
  struct Row {
    const char* sdl;
    const char* tr;
    const char* en;
    const char* hint;
  };
  static const Row rows[] = {
      {"a", "Alt tuş", "Bottom button", "Xbox A / PS ×"},
      {"b", "Sağ tuş", "Right button", "Xbox B / PS ○"},
      {"x", "Sol tuş", "Left button", "Xbox X / PS □"},
      {"y", "Üst tuş", "Top button", "Xbox Y / PS △"},
      {"leftshoulder", "Sol omuz", "Left shoulder", "Xbox LB / PS L1"},
      {"rightshoulder", "Sağ omuz", "Right shoulder", "Xbox RB / PS R1"},
      {"start", "Start", "Start", "Xbox Menü / PS Options"},
      {"back", "Select", "Select", "Xbox Görünüm / PS Share"},
      {"guide", "Ana tuş", "Home button", "Xbox / PS"},
      {"leftstick", "Sol çubuğa bas", "Left stick click", "L3"},
      {"rightstick", "Sağ çubuğa bas", "Right stick click", "R3"},
      {"dpup", "Yön yukarı", "D-pad up", ""},
      {"dpdown", "Yön aşağı", "D-pad down", ""},
      {"dpleft", "Yön sol", "D-pad left", ""},
      {"dpright", "Yön sağ", "D-pad right", ""},
  };
  for (const auto& r : rows) {
    if (sdl == r.sdl) return {UiText(r.tr, r.en), r.hint};
  }
  return {UiText::same(sdl), ""};
}

}  // namespace blt2::app
