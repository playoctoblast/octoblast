// app20/ui/texture.cpp -- the background painting (assets/background.png, the user's own art) as an ImGui-managed
// texture (owner: track B). ui/ knows no renderer: the PNG is decoded here with stb_image and handed to ImGui as an
// ImTextureData; the host's renderer backend (ImGuiBackendFlags_RendererHasTextures, imgui_impl_sdlrenderer2 in 1.92)
// creates the GPU texture on the first frame, exactly like the font atlas.
#include "ui/texture.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "imgui_internal.h"  // RegisterUserTexture

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_ASSERT(x) ((void)0)
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "third_party/stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace blt2::ui {

namespace {
ImTextureData* g_bg = nullptr;
}

bool load_background(const std::string& assets_dir, std::string* error) {
  const std::string path = (assets_dir.empty() ? std::string(".") : assets_dir) + "/background.png";
  std::ifstream f(path, std::ios::binary);
  std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  int w = 0, h = 0, n = 0;
  unsigned char* px = bytes.empty() ? nullptr : stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &n, 4);
  if (px == nullptr) {
    if (error != nullptr) *error = "cannot read " + path;
    return false;
  }
  g_bg = IM_NEW(ImTextureData)();
  g_bg->Create(ImTextureFormat_RGBA32, w, h);
  std::memcpy(g_bg->GetPixels(), px, size_t(w) * size_t(h) * 4);
  stbi_image_free(px);
  g_bg->UseColors = true;
  ImGui::RegisterUserTexture(g_bg);  // Status = WantCreate: the backend uploads it on the next RenderDrawData
  return true;
}

bool has_background() { return g_bg != nullptr && g_bg->Status != ImTextureStatus_Destroyed; }
ImTextureRef background_tex() {
  ImTextureRef r;
  r._TexData = g_bg;  // resolved to the backend's id at render time, after the upload
  return r;
}
ImVec2 background_size() { return g_bg != nullptr ? ImVec2(float(g_bg->Width), float(g_bg->Height)) : ImVec2(1, 1); }

void release_background() {
  if (g_bg == nullptr) return;
  ImGui::UnregisterUserTexture(g_bg);
  g_bg->DestroyPixels();
  IM_DELETE(g_bg);
  g_bg = nullptr;
}

}  // namespace blt2::ui
