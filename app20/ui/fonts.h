// app20/ui/fonts.h -- the shipped faces (assets/fonts, fetch_fonts.sh) and their metrics. Owner: track B.
//
// Sizes in ui/ are CSS-style em sizes in design points, as in the canvas and the U2 egui code (ui.rs heavy/body).
// ImGui's own "size" is the ascent-to-descent box (stbtt_ScaleForPixelHeight), so every face carries its box factor
// `k` (box / em) and the ascent / cap height in em; paint.cpp converts.
#pragma once

#include <string>

#include "imgui.h"

namespace blt2::ui {

enum class Face : int {
  Display,  // Baloo 2 ExtraBold (canvas class .d): titles, panel heads, big buttons
  Black,    // Nunito Black (900): small bold labels, names, chips
  Bold,     // Nunito Bold (700): body text
  Logo,     // Luckiest Guy: the ASCII word mark only
  Mono,     // ImGui's embedded vector font: technical details, the log
  Count
};

struct FaceInfo {
  ImFont* font = nullptr;
  float k = 1.0f;     // ImGui size / em size
  float asc = 0.8f;   // ascent / em
  float cap = 0.7f;   // cap height / em
  bool shipped = false;
};

// Loads the faces from `assets_dir`/fonts into the current ImGui context's atlas. Missing files fall back to ImGui's
// default font (a readable screen instead of a crash) and are listed in `error`. Returns true when all were found.
bool load_fonts(const std::string& assets_dir, std::string* error);
const FaceInfo& face(Face f);

// U2's heavy(size): the display face from 22 points up (the canvas uses Baloo 2 from 22 px), Nunito Black below.
inline Face heavy_face(float size) { return size >= 21.5f ? Face::Display : Face::Black; }

}  // namespace blt2::ui
