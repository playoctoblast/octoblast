// app20/host/switch/swkbd_bridge.h -- portable Dear ImGui input-queue bridge for Switch swkbd results (GÖREV 04, SW-1d).
// Includes only imgui.h (no SDL2, no libnx) so host-side tests can exercise it directly.
#pragma once

#include <string>

#include "imgui.h"

namespace blt2::sw_probe {

// Clamps (buf_capacity - 1) to the valid libnx swkbd string length range [1, 500].
int swkbd_clamp_max_len(int buf_capacity);

// [v3.1 CILA2-SW] W1-G04-255: the keyboards' character limit for a field. `field_max_chars` is the field's own limit
// (ui::text_field_max_chars: UTF-8 characters, 0 = none known); a field with a limit gets that limit, never above
// swkbd_clamp_max_len(buf_capacity); a field without one gets swkbd_clamp_max_len(buf_capacity) as before.
int swkbd_field_max_len(int field_max_chars, int buf_capacity);

// UTF-8 characters in `utf8` (continuation bytes 0x80..0xBF are not counted, as ui/widgets.cpp counts a field's text):
// a two-byte Turkish letter (ç ğ ı İ ö ş ü) is one character. nullptr counts 0.
int swkbd_utf8_chars(const char* utf8);

// `utf8` cut after its first `max_chars` UTF-8 characters, never inside a character; max_chars <= 0 leaves it whole.
std::string swkbd_clip_utf8(const char* utf8, int max_chars);

// Returns true when the active InputText flags request the numeric keypad.
bool swkbd_wants_numpad(ImGuiInputTextFlags flags);

// Feeds an accepted swkbd UTF-8 string into the active InputText via Dear ImGui's
// event queue: selects all existing text, replaces it with utf8_text, and submits
// with Enter so ActiveID is cleared.
void swkbd_feed_ok(ImGuiIO& io, const char* utf8_text);

// Feeds a cancelled swkbd result (Escape press+release) so the active InputText
// reverts any edit and clears ActiveID.
void swkbd_feed_cancel(ImGuiIO& io);

// Convenience dispatcher for swkbd_feed_ok / swkbd_feed_cancel.
void swkbd_feed_result(ImGuiIO& io, bool accepted, const char* utf8_text);

}  // namespace blt2::sw_probe
