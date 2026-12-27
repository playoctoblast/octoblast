// app20/ui/texture.h -- the background painting as an ImGui-managed texture (owner: track B).
#pragma once

#include <string>

#include "imgui.h"

namespace blt2::ui {

bool load_background(const std::string& assets_dir, std::string* error);  // ui::init; needs the ImGui context
bool has_background();
ImTextureRef background_tex();
ImVec2 background_size();
void release_background();  // ui::shutdown, before the context goes

}  // namespace blt2::ui
