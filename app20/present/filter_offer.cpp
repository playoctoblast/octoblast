// app20/present/filter_offer.cpp -- see filter_offer.h ([AND-15]).
#include "present/filter_offer.h"

#include <cctype>
#include <string>

namespace blt2::present {

namespace {

struct UnfitEntry {
  const char* renderer;   // a substring of GL_RENDERER
  uint8_t filters;        // filter_bit(...) | ...
};

// Filled from device measurements only (AND-15 phone step: Ayarlar check + 10 min of play per filter; a filter whose own
// frame cost stays over 16.8 ms or that fails the 59.5 FPS check goes here). Empty until a measurement says so.
constexpr UnfitEntry kUnfitTable[] = {
    {nullptr, 0},
};

std::string lower(std::string_view s) {
  std::string o(s);
  for (char& c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
  return o;
}

}  // namespace

uint8_t parse_filter_list(std::string_view list) {
  uint8_t out = 0;
  const std::string l = lower(list);
  size_t i = 0;
  while (i <= l.size()) {
    size_t j = l.find_first_of(", ;", i);
    if (j == std::string::npos) j = l.size();
    const std::string w = l.substr(i, j - i);
    if (w == "xbrz") out |= filter_bit(DisplayFilter::Xbrz);
    else if (w == "crt") out |= filter_bit(DisplayFilter::Crt);
    else if (w == "hqx") out |= filter_bit(DisplayFilter::Hqx);
    else if (w == "all")
      out |= uint8_t(filter_bit(DisplayFilter::Xbrz) | filter_bit(DisplayFilter::Crt) | filter_bit(DisplayFilter::Hqx));
    i = j + 1;
  }
  return out;
}

uint8_t unfit_filters_for_renderer(std::string_view gl_renderer) {
  if (gl_renderer.empty()) return 0;
  uint8_t out = 0;
  for (const UnfitEntry& e : kUnfitTable) {
    if (e.renderer != nullptr && gl_renderer.find(e.renderer) != std::string_view::npos) out |= e.filters;
  }
  return out;
}

FilterOffer filter_offer(const FilterOfferInput& in) {
  FilterOffer o;
  const uint8_t std_bit = filter_bit(DisplayFilter::Standard);
  if (!in.gl_possible || in.build_offered == 0) {
    o.offered = std_bit;   // the row shows Standart only, greyed, with the note (as before AND-15 on Android)
    return o;
  }
  o.offered = uint8_t(in.build_offered | std_bit);
  o.available = !in.gl_failed;
  o.unfit = uint8_t((unfit_filters_for_renderer(in.gl_renderer) | parse_filter_list(in.unfit_env)) & o.offered & ~std_bit);
  if (o.available && (o.offered & ~std_bit & ~o.unfit) == 0) o.available = false;   // every filter greyed: the row's note
  return o;
}

bool filter_selectable(const FilterOffer& o, DisplayFilter f) {
  if (f == DisplayFilter::Standard) return true;
  return o.available && (o.offered & filter_bit(f)) != 0 && (o.unfit & filter_bit(f)) == 0;
}

DisplayFilter startup_filter(DisplayFilter saved, const FilterOffer& o) {
  return filter_selectable(o, saved) ? saved : DisplayFilter::Standard;
}

}  // namespace blt2::present
