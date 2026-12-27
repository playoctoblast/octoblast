// [3.6 B-DOKU-STANDART, ruling 280] the display filter the "Görüntü filtresi" row SHOWS as selected (pure; ui/ is not hashed by the room identity).
//
// One source for two screens: Ayarlar > Ekran's filter row and Gelişmiş > "Doku yumuşatma". On the Switch the texture smoothing only
// acts while the filter is Standart (xBRZ, HQx and CRT ignore it), so the Doku row is shown only then. While a check runs the row shows
// the filter being tried; a saved choice this device cannot run (greyed, `unfit`) shows as Standart, as on the filter row.
#pragma once

#include "ui/ui_input.h"

namespace blt2 {

inline bool ui_filter_greyed(const UiDisplayFilter& df, DisplayFilter f) {
  return f != DisplayFilter::Standard && (df.unfit & (1u << unsigned(f))) != 0;
}

inline DisplayFilter ui_filter_shown(const UiDisplayFilter& df) {
  return df.checking ? df.checking_filter : ui_filter_greyed(df, df.chosen) ? DisplayFilter::Standard : df.chosen;
}

}  // namespace blt2
