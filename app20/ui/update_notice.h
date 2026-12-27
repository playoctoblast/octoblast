// app20/ui/update_notice.h -- [3.5 SURUM-BILDIRIM] the "Yeni sürüm var" notice (docs/v35/SURUM-BILDIRIM.md, ruling 265): std only.
//
// UiFrameInput::update carries the newest release an internet server announced, already checked by app/ (app/latest_text.h).
// update_is_newer: only a build number above this app's own one counts (equal or older = nothing; an app without a build number,
// a tree without git, never shows the notice). UpdateNoticeOnce: the card comes once per app start and never again after it was
// closed. Nothing here is an identity input (ui/ is outside both identity lists).
#pragma once

#include <cstdint>
#include <string>

namespace blt2::ui {

constexpr uint32_t kUpdateBuildMax = 0x7fffffffu;

// "1234" -> 1234; false for "", non-digits, a leading '+' / '-', more than 10 digits or a value above kUpdateBuildMax
inline bool update_parse_build(const std::string& s, uint32_t* out) {
  if (s.empty() || s.size() > 10) return false;
  uint64_t v = 0;
  for (const char ch : s) {
    if (ch < '0' || ch > '9') return false;
    v = v * 10 + uint64_t(ch - '0');
  }
  if (v > kUpdateBuildMax) return false;
  *out = uint32_t(v);
  return true;
}

// a newer release than this app: the announced build is above this app's own build number ("" or garbage = never)
inline bool update_is_newer(uint32_t latest_build, const std::string& own_build) {
  uint32_t own = 0;
  if (!update_parse_build(own_build, &own) || own == 0) return false;
  return latest_build > own && latest_build <= kUpdateBuildMax;
}

// once per app start: show(newer) is asked every frame; the card is up from the first frame a newer version is known until
// close(), and never again afterwards (another server, a later poll, a still newer build: nothing in this run)
class UpdateNoticeOnce {
 public:
  bool show(bool newer) const { return newer && !closed_; }
  void close() { closed_ = true; }
  bool closed() const { return closed_; }
  void reset_for_tests() { closed_ = false; }

 private:
  bool closed_ = false;
};

}  // namespace blt2::ui
