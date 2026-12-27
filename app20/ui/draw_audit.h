// draw_audit.h -- [3.5 PS4-CIZIM] totals of one frame's ImDrawData and the vertex stream SDL 2.0.18's GLES2 renderer
// (the PS4's PacBrew SDL) builds from it. Header only, no state, no SDL: the PS4 host logs it once per second while a menu
// or card is open, ui_host prints it (UI_HOST_DRAWAUDIT=1) and emulates a cut vertex upload (UI_HOST_GLES2_LIMIT).
#pragma once

#include <imgui.h>

namespace blt2::ui::draw_audit {

// SDL 2.0.18 GLES2_QueueGeometry turns every INDEX of an indexed, textured draw into its own vertex (x, y, colour, u, v):
// 20 bytes per index. Every ImGui command is textured (the font atlas), so the frame's upload is TotalIdxCount * 20 bytes
// plus a few small SDL_RenderCopy quads (the DS screens).
constexpr long long kGles2BytesPerIndex = 20;

struct Totals {
  int lists = 0, cmds = 0, vtx = 0, idx = 0;
  int max_list_vtx = 0;
  const char* max_list_name = "";
  unsigned max_cmd_idx = 0;        // the largest single command (indices)
  int vtx_offset_cmds = 0;         // commands with VtxOffset != 0 (a list over 65535 vertices, 16-bit indices)
  int uv_out = 0;                  // vertices with a UV outside [0, 1] (SDL 2.0.18 refuses every command whose range holds one)
  float disp_w = 0, disp_h = 0, fb_sx = 0, fb_sy = 0;
  ImVec4 last_clip{0, 0, 0, 0};
  long long gles2_bytes = 0;       // TotalIdxCount * 20: the vertex bytes the GLES2 renderer uploads for ImGui this frame
};

inline Totals measure(const ImDrawData* dd) {
  Totals t;
  if (dd == nullptr || !dd->Valid) return t;
  t.lists = dd->CmdLists.Size;
  t.vtx = dd->TotalVtxCount;
  t.idx = dd->TotalIdxCount;
  t.disp_w = dd->DisplaySize.x;
  t.disp_h = dd->DisplaySize.y;
  t.fb_sx = dd->FramebufferScale.x;
  t.fb_sy = dd->FramebufferScale.y;
  for (const ImDrawList* l : dd->CmdLists) {
    if (l->VtxBuffer.Size > t.max_list_vtx) {
      t.max_list_vtx = l->VtxBuffer.Size;
      t.max_list_name = l->_OwnerName ? l->_OwnerName : "?";
    }
    for (const ImDrawVert& v : l->VtxBuffer)
      if (v.uv.x < 0.0f || v.uv.y < 0.0f || v.uv.x > 1.0f || v.uv.y > 1.0f) ++t.uv_out;
    for (const ImDrawCmd& c : l->CmdBuffer) {
      if (c.UserCallback != nullptr) continue;
      ++t.cmds;
      if (c.VtxOffset != 0) ++t.vtx_offset_cmds;
      if (c.ElemCount > t.max_cmd_idx) t.max_cmd_idx = c.ElemCount;
      t.last_clip = c.ClipRect;
      t.gles2_bytes += (long long)c.ElemCount * kGles2BytesPerIndex;
    }
  }
  return t;
}

// The vertices one command really references: highest index + 1 (relative to its VtxOffset). The stock SDL_Renderer
// backend passes "every vertex from VtxOffset to the end of the list" instead, which SDL 2.0.18 walks in full for its
// UV check on every command (quadratic in the list length).
inline int cmd_vertex_span(const ImDrawList* l, const ImDrawCmd& c) {
  unsigned hi = 0;
  const ImDrawIdx* idx = l->IdxBuffer.Data + c.IdxOffset;
  for (unsigned i = 0; i < c.ElemCount; ++i)
    if (idx[i] > hi) hi = idx[i];
  return c.ElemCount ? int(hi) + 1 : 0;
}

}  // namespace blt2::ui::draw_audit
