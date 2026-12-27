// app20/host/switch/swkbd_bridge.cpp -- Dear ImGui input-queue bridge for Switch swkbd results (GÖREV 04, SW-1d).
#include "swkbd_bridge.h"

namespace blt2::sw_probe {

int swkbd_clamp_max_len(int buf_capacity) {
  int max_chars = buf_capacity - 1;
  if (max_chars < 1) max_chars = 1;
  if (max_chars > 500) max_chars = 500;
  return max_chars;
}

int swkbd_field_max_len(int field_max_chars, int buf_capacity) {
  const int cap = swkbd_clamp_max_len(buf_capacity);
  if (field_max_chars <= 0) return cap;
  return field_max_chars < cap ? field_max_chars : cap;
}

int swkbd_utf8_chars(const char* utf8) {
  int n = 0;
  if (utf8 == nullptr) return 0;
  for (const char* p = utf8; *p; ++p) n += (static_cast<unsigned char>(*p) & 0xC0) != 0x80;
  return n;
}

std::string swkbd_clip_utf8(const char* utf8, int max_chars) {
  if (utf8 == nullptr) return std::string();
  std::string s(utf8);
  if (max_chars <= 0) return s;
  int n = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
      if (n == max_chars) {
        s.resize(i);
        break;
      }
      ++n;
    }
  }
  return s;
}

bool swkbd_wants_numpad(ImGuiInputTextFlags flags) {
  return (flags & ImGuiInputTextFlags_CharsDecimal) != 0;
}

void swkbd_feed_ok(ImGuiIO& io, const char* utf8_text) {
  // In Dear ImGui 1.92+, InputTextEx skips its Shortcut() polling block on the
  // activation frame (g.ActiveIdIsJustActivated == true), and Shortcut() grants
  // routing on the frame after SetShortcutRouting() is first called. A harmless
  // Shift press+release trickles one frame ahead so InputTextEx registers its
  // Ctrl+A and Enter routes before Ctrl+A arrives on the next frame.
  io.AddKeyEvent(ImGuiMod_Shift, true);
  io.AddKeyEvent(ImGuiMod_Shift, false);

  // Select all existing text (Ctrl+A). Note: ImGuiIO::AddKeyAnalogEvent swaps
  // ImGuiMod_Ctrl and ImGuiMod_Super when io.ConfigMacOSXBehaviors is true
  // (the default on macOS hosts running unit tests), while InputTextEx always
  // checks Shortcut(ImGuiMod_Ctrl | ImGuiKey_A).
  const ImGuiKey ctrl_mod =
      io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
  io.AddKeyEvent(ctrl_mod, true);
  io.AddKeyEvent(ImGuiKey_A, true);
  io.AddKeyEvent(ImGuiKey_A, false);
  io.AddKeyEvent(ctrl_mod, false);

  if (utf8_text != nullptr && utf8_text[0] != '\0') {
    io.AddInputCharactersUTF8(utf8_text);
  } else {
    // If the user accepted an empty string, delete the selected text before Enter.
    io.AddKeyEvent(ImGuiKey_Backspace, true);
    io.AddKeyEvent(ImGuiKey_Backspace, false);
  }

  // Commit the edit and clear ActiveID.
  io.AddKeyEvent(ImGuiKey_Enter, true);
  io.AddKeyEvent(ImGuiKey_Enter, false);
}

void swkbd_feed_cancel(ImGuiIO& io) {
  // Let InputTextEx run one frame after activation so Shortcut(ImGuiKey_Escape)
  // has its route registered before Escape Down is evaluated.
  io.AddKeyEvent(ImGuiMod_Shift, true);
  io.AddKeyEvent(ImGuiMod_Shift, false);

  io.AddKeyEvent(ImGuiKey_Escape, true);
  io.AddKeyEvent(ImGuiKey_Escape, false);
}

void swkbd_feed_result(ImGuiIO& io, bool accepted, const char* utf8_text) {
  if (accepted) {
    swkbd_feed_ok(io, utf8_text);
  } else {
    swkbd_feed_cancel(io);
  }
}

}  // namespace blt2::sw_probe
