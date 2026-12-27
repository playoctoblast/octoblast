// app20/present/filter_offer.h -- [AND-15] which display filters a device offers in Ayarlar, as pure logic (no SDL, no GL).
//
// Ruling 161: the filters are on every platform; a device that cannot keep 60 FPS with one falls back to Standart. The
// 3-second check and the watchdog (present/filter_guard.h) do that at run time on every device. Two cases are known
// before any check runs, and there the choice is greyed out in Ayarlar instead of being refused after a check:
//
//   * the host cannot open the filter mode's GL context at all (Android: no OpenGL ES 3.0 context; a desktop: no OpenGL
//     3.3 core): every filter is greyed, the row keeps Standart and the existing note "Görüntü filtreleri bu cihazda
//     çalışmıyor." (`available` false);
//   * a filter was MEASURED on a GPU and never fits its budget there (cost > 1000 / 59.5 = 16.8 ms or < 59.5 FPS in the
//     check): that one choice is greyed on that GPU (`unfit`). The table is `kUnfitTable` in filter_offer.cpp, keyed by
//     the GL_RENDERER string; the phone measurement of AND-15 fills it. A TEST knob, BLT2_FILTER_UNFIT=<list>
//     ("xbrz,hqx", "crt", "all"), adds to it for tests on any device.
//
// A saved filter that is greyed on this device is not applied: the host starts in Standart (startup_filter) and the row
// shows Standart; the saved value stays in the settings file (the file format and its other readers are unchanged).
// Nothing here touches emulated state, sets, replays or anything another station sees.
#pragma once

#include <cstdint>
#include <string_view>

#include "ui/ui_input.h"   // DisplayFilter

namespace blt2::present {

inline constexpr uint8_t filter_bit(DisplayFilter f) { return uint8_t(1u << unsigned(f)); }

// "xbrz,hqx" / "crt" / "all" / "" -> filter bits (Standard is never in it); unknown words are ignored
uint8_t parse_filter_list(std::string_view list);

// the measured table: the filters that never fit on this GPU (GL_RENDERER as the driver reports it); 0 = none known
uint8_t unfit_filters_for_renderer(std::string_view gl_renderer);

struct FilterOfferInput {
  uint8_t build_offered = 0;        // present::offered_filters() of this build (0 = a build without the GL present mode)
  bool gl_possible = false;         // SdlHost::filters_possible(): a video driver that can open the filter mode at all
  bool gl_failed = false;           // the filter mode's context was tried and could not be opened (or was ES 2 only)
  std::string_view gl_renderer;     // GL_RENDERER of this device ("" = not known yet: no table match)
  std::string_view unfit_env;       // BLT2_FILTER_UNFIT (TEST knob; "" = unset)
};

struct FilterOffer {
  uint8_t offered = 0;              // UiDisplayFilter::offered (Standard always)
  uint8_t unfit = 0;                // UiDisplayFilter::unfit: offered but greyed on this device
  bool available = false;           // UiDisplayFilter::available
};

FilterOffer filter_offer(const FilterOfferInput& in);

// true when `f` can be turned on (checked) on this device
bool filter_selectable(const FilterOffer& o, DisplayFilter f);

// the filter the host applies at start for the saved choice: Standard when it is greyed / not possible here
DisplayFilter startup_filter(DisplayFilter saved, const FilterOffer& o);

}  // namespace blt2::present
