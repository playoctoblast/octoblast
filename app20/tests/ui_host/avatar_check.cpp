// app20/tests/ui_host/avatar_check.cpp -- [3.7 V-IKON] ui_host --avatar-check: the player avatar (ui/art.cpp paint_avatar) at every
// size the screens use, in all eight seat colours and at the scales of the devices: it stays inside the space the layouts keep for
// it, in one draw command, under a vertex limit for its level of detail.
#include "avatar_check.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "imgui.h"
#include "ui/fonts.h"
#include "ui/paint.h"

namespace blt2::tools {

int avatar_check() {
  using namespace blt2::ui;
  int fails = 0, cases = 0, most = 0;
  ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
  ImGui::NewFrame();   // the shared draw data (anti-aliasing, the font atlas) as in a real frame
  ImDrawList dl(ImGui::GetDrawListSharedData());
  // 18 the tight Party card, 22 the phone's Kontroller, 24 the name pill and Kontroller, 38 / 46 the phone's seats, 40 to 64 the room and
  // Party portraits, 70 the phone's P1 card
  for (const float scale : {0.5f, 0.9f, 1.0f, 1.5f, 2.0f, 3.0f})
    for (const float size : {18.0f, 22.0f, 24.0f, 38.0f, 40.0f, 44.0f, 46.0f, 64.0f, 70.0f})
      for (int slot = 0; slot < 8; ++slot) {
        dl._ResetForNewFrame();
        dl.PushTexture(ImGui::GetIO().Fonts->TexRef);
        dl.PushClipRect(ImVec2(0, 0), ImVec2(4096, 4096));
        Painter p;
        p.dl = &dl;
        p.S = scale;
        const ImVec2 c(300, 300);
        paint_avatar(p, c, size, slot);
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (const ImDrawVert& v : dl.VtxBuffer) {
          if ((v.col >> IM_COL32_A_SHIFT) == 0) continue;   // the outer rim of the anti-aliasing
          x0 = std::min(x0, v.pos.x), x1 = std::max(x1, v.pos.x);
          y0 = std::min(y0, v.pos.y), y1 = std::max(y1, v.pos.y);
        }
        const float px = size * scale, slack = 0.6f;   // pixels
        const bool inside = x0 >= (c.x * scale - 0.590f * px) - slack && x1 <= (c.x * scale + 0.590f * px) + slack &&
                            y0 >= (c.y * scale - 0.765f * px) - slack && y1 <= (c.y * scale + 0.530f * px) + slack;
        const int limit = px < 34 ? 460 : px < 56 ? 800 : px < 100 ? 1250 : 1900;
        const bool ok = inside && dl.VtxBuffer.Size <= limit && dl.CmdBuffer.Size == 1;
        if (!ok) {
          std::printf("[avatar] FAIL size %.0f scale %.1f slot %d: x %.3f..%.3f y %.3f..%.3f of the size, %d vertices (limit %d), %d commands\n", size, scale,
                      slot, (x0 / scale - c.x) / size, (x1 / scale - c.x) / size, (y0 / scale - c.y) / size, (y1 / scale - c.y) / size, dl.VtxBuffer.Size, limit,
                      dl.CmdBuffer.Size);
          ++fails;
        }
        most = std::max(most, dl.VtxBuffer.Size);
        ++cases;
      }
  ImGui::EndFrame();
  std::printf("[avatar] %s: %d cases, %d failed, at most %d vertices\n", fails ? "FAIL" : "OK", cases, fails, most);
  return fails ? 1 : 0;
}

}  // namespace blt2::tools
