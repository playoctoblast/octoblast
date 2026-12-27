// app20/ui/fonts.cpp -- loads the four shipped faces (owner: track B). Runs once, inside ui::init; the files stay in
// memory for the atlas' lifetime (ImGui 1.92 rasterises glyphs on demand from the TTF data).
#include "ui/fonts.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace blt2::ui {

namespace {

FaceInfo g_faces[int(Face::Count)];
std::vector<unsigned char> g_files[8];  // TTF bytes, owned here (FontDataOwnedByAtlas = false)
int g_nfiles = 0;

const std::vector<unsigned char>* read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f || g_nfiles >= int(sizeof g_files / sizeof g_files[0])) return nullptr;
  std::vector<unsigned char>& v = g_files[g_nfiles];
  v.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  if (v.size() < 1024) return nullptr;
  ++g_nfiles;
  return &v;
}

// Metrics of the pinned files (hhea ascent/descent, OS/2 sCapHeight, unitsPerEm; fetch_fonts.sh pins the bytes).
struct Metrics {
  float upm, asc, desc, cap;
};
constexpr Metrics kBaloo{1000, 1050, -524, 607};
constexpr Metrics kNunito{1000, 1011, -353, 705};
constexpr Metrics kLuckiest{2048, 1440, -608, 1424};

void set_metrics(FaceInfo& fi, const Metrics& m) {
  fi.k = (m.asc - m.desc) / m.upm;
  fi.asc = m.asc / m.upm;
  fi.cap = m.cap / m.upm;
}

ImFont* add(const std::vector<unsigned char>* data, const char* name, ImFont* merge_into = nullptr, float extra_scale = 1.0f) {
  ImFontConfig cfg;
  cfg.ExtraSizeScale = extra_scale;
  cfg.FontDataOwnedByAtlas = false;
  cfg.OversampleH = 2;
  cfg.OversampleV = 1;
  cfg.PixelSnapH = false;
  if (merge_into != nullptr) {
    cfg.MergeMode = true;
    cfg.DstFont = merge_into;
  }
  std::snprintf(cfg.Name, sizeof cfg.Name, "%s", name);
  return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(data->data()), int(data->size()), 0.0f, &cfg);
}

}  // namespace

const FaceInfo& face(Face f) { return g_faces[int(f)]; }

bool load_fonts(const std::string& assets_dir, std::string* error) {
  ImFontAtlas* atlas = ImGui::GetIO().Fonts;
  const std::string dir = assets_dir.empty() ? std::string("fonts/") : assets_dir + "/fonts/";
  const auto* baloo = read_file(dir + "Baloo2-ExtraBold.ttf");
  const auto* bold = read_file(dir + "Nunito-Bold.ttf");
  const auto* black = read_file(dir + "Nunito-Black.ttf");
  const auto* lucky = read_file(dir + "LuckiestGuy-Regular.ttf");
  std::string missing;
  if (baloo == nullptr) missing += " Baloo2-ExtraBold.ttf";
  if (bold == nullptr) missing += " Nunito-Bold.ttf";
  if (black == nullptr) missing += " Nunito-Black.ttf";
  if (lucky == nullptr) missing += " LuckiestGuy-Regular.ttf";

  // The default face first: ImGui's own widgets (and a broken asset folder) use it.
  ImFont* fallback = nullptr;
  if (bold != nullptr) {
    fallback = add(bold, "Nunito Bold");
    if (baloo != nullptr) add(baloo, "Baloo 2 (arrows)", fallback);  // arrows and the few symbols Nunito lacks
  } else {
    fallback = atlas->AddFontDefaultVector();
  }
  FaceInfo base;
  base.font = fallback;
  if (bold != nullptr) {
    set_metrics(base, kNunito);
    base.shipped = true;
  } else {
    base.k = 1.0f, base.asc = 0.8f, base.cap = 0.62f;  // ProggyVector
  }
  g_faces[int(Face::Bold)] = base;

  auto make = [&](Face f, const std::vector<unsigned char>* data, const char* name, const Metrics& m) {
    if (data == nullptr) {
      g_faces[int(f)] = base;
      return;
    }
    FaceInfo fi;
    fi.font = add(data, name);
    if (baloo != nullptr && data != baloo) add(baloo, "Baloo 2 (fallback)", fi.font);
    if (bold != nullptr && data != bold) add(bold, "Nunito (fallback)", fi.font);
    set_metrics(fi, m);
    fi.shipped = true;
    g_faces[int(f)] = fi;
  };
  make(Face::Display, baloo, "Baloo 2 ExtraBold", kBaloo);
  make(Face::Black, black, "Nunito Black", kNunito);
  make(Face::Logo, lucky, "Luckiest Guy", kLuckiest);

  FaceInfo mono;
  mono.font = atlas->AddFontDefaultVector();
  // Turkish letters in technical lines (paths, identities): ProggyVector covers Latin-1 only, so Ğ ğ İ ı Ş ş come from
  // Nunito. [v3 app polish, F5] At the same size Nunito's capitals are ~1/5 smaller than Proggy's (cap height 0.517 vs
  // 0.62 of the size: Nunito's ascent - descent is 1.364 em), so a capital İ read as a lower-case i ("Kurulum İçin" ->
  // "için"). The fallback is scaled to Proggy's cap height (merged glyphs share the line's baseline).
  constexpr float kNunitoInMono = 0.62f / (705.0f / 1364.0f);
  if (bold != nullptr) add(bold, "Nunito (mono fallback)", mono.font, kNunitoInMono);
  mono.k = 1.0f, mono.asc = 0.8f, mono.cap = 0.62f;
  g_faces[int(Face::Mono)] = mono;

  ImGui::GetIO().FontDefault = fallback;
  if (!missing.empty() && error != nullptr) *error = "missing fonts in " + dir + ":" + missing;
  return missing.empty();
}

}  // namespace blt2::ui
