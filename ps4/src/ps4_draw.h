// ps4_draw.h -- [3.5 PS4-CIZIM, PS4-CIZIM-2] the PS4 host's ImGui draw (in place of ImGui_ImplSDLRenderer2_RenderDrawData)
// and its log line.
//
// Why: the PS4's SDL is PacBrew SDL 2.0.18 (GLES2 over Piglet). It queues draws and uploads everything queued since the last
// flush as ONE vertex array (every INDEX its own 20-byte vertex). PS4-CIZIM (03.55) fixed vertices of an older frame showing
// (missing Tab-menu rows, Parti board pieces over the quit card) by flushing between ImGui commands every 256 KiB, into fresh
// buffer storage. The console then (1 Dec 2026 evening) showed "GL error 0x505" (out of memory) on the room board whenever ONE
// command (the board, a single ImGui command) went up as 880-940 KB, and after one game already at 790 KB with the 4 MiB
// Piglet buffers: the whole UI vanished on those frames (flicker). docs/v35/PS4-CIZIM-2.md has the numbers.
//
// This draw:
//   1. passes SDL only the vertices a command references (SDL 2.0.18 walks num_vertices for its UV check on every call);
//   2. never queues more than kPieceBytes (192 KiB) of ImGui vertices between two flushes: it flushes BEFORE a command that
//      would pass it, and splits a single command bigger than that by index range into pieces of at most kPieceIdx indices
//      (whole triangles; every piece repeats the command's texture and clip rectangle, so the pixels are the same draws in the
//      same order). With the SDL patch ps4/patches/sdl_gles2_vbo_patch.py every upload then fits one 256 KiB slot of a fixed
//      ring of 16 buffers allocated once (4 MiB, constant for the whole session) and rewrites that whole slot;
//   3. counts SDL render calls that fail and keeps the first error text; a flush that fails (with SDL_PS4_GL_CHECK=1 a GL error
//      after the upload or its draws, e.g. 0x505) is retried ONCE: the pieces of that upload are queued again and flushed
//      again. If that fails too, Report::frame_failed is set and the host keeps the previous good frame on screen (it skips
//      this frame's present) instead of showing the background only.
// Pixels: on a GPU that takes the whole frame these are the same triangles in the same order with the same states (a flush only
// ends a batch, a piece only ends a draw call between two whole triangles), so the picture is unchanged; the desk twin (desktop
// SDL) and the ui_host model (UI_HOST_GLES2_SIM_*, docs/v35/PS4-CIZIM-2.md) draw byte-identical frames.
#pragma once

#include <SDL.h>

#include <cstdio>
#include <string>
#include <vector>

#include "backends/imgui_impl_sdlrenderer2.h"
#include "imgui.h"
#include "ui/draw_audit.h"

#ifdef __ORBIS__
// ps4/patches/sdl_gles2_vbo_patch.py: the GLES2 renderer's vertex ring (the PS4's patched SDL only)
extern "C" void SDL_PS4_VboStats(int* ring, unsigned* slot_bytes, unsigned* held_bytes, unsigned* uploads, unsigned* oversize,
                                 unsigned* max_upload, int* mode);
#endif

namespace ps4draw {

// vertex bytes (SDL 2.0.18 GLES2: 20 per index) queued for ImGui before a flush; the SDL ring slot is 256 KiB, the 64 KiB above
// this leave room for the few non-ImGui quads (the DS screens, the clear) queued in the same upload
constexpr long long kPieceBytes = 192 * 1024;
constexpr unsigned kPieceIdx = unsigned(kPieceBytes / blt2::ui::draw_audit::kGles2BytesPerIndex) / 3u * 3u;   // 9828 indices

// The index count of the next piece of a command: at most kPieceIdx, and a cut never falls between the two triangles of an ImGui
// quad ((a,b,c),(a,c,d): the triangle after the cut shares two indices with the one before it): then the piece ends one triangle
// earlier. The GPU draws a triangle the same whichever call carries it; SDL's SOFTWARE renderer (the desk twin, ui_host) turns two
// consecutive triangles that form a rectangle into one rect copy, so keeping quads whole keeps those pictures byte-identical too.
inline unsigned piece_count(const ImDrawIdx* idx, unsigned first, unsigned total) {
  const unsigned left = total - first;
  if (left <= kPieceIdx) return left;
  const unsigned k = first + kPieceIdx;   // the first index of the next piece (a multiple of 3 from the command start)
  const ImDrawIdx* a = idx + k - 3;       // the last triangle of this piece
  const ImDrawIdx* b = idx + k;           // the first triangle of the next one
  int shared = 0;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) shared += (a[i] == b[j]) ? 1 : 0;
  return shared >= 2 ? kPieceIdx - 3 : kPieceIdx;
}

struct Report {
  int geometry_calls = 0;
  int sdl_errors = 0;               // SDL_RenderGeometryRaw / SDL_RenderFlush returned < 0
  std::string first_error;          // SDL_GetError() of the first one (this frame)
  int flushes = 0;                  // SDL_RenderFlush calls this frame (the present adds one more)
  long long gles2_bytes = 0;        // vertex bytes queued for ImGui this frame (20 per index)
  long long max_chunk_bytes = 0;    // the largest run between two flushes
  int split_cmds = 0;               // ImGui commands bigger than kPieceBytes, drawn in pieces
  int pieces = 0;                   // draw calls those commands became
  int retries = 0;                  // failed flushes whose pieces were queued and flushed once more
  int retries_ok = 0;               // ... and went through the second time
  bool frame_failed = false;        // a flush failed twice (or a geometry call failed): the host keeps the previous frame
};

// the SDL vertex ring (patched PS4 SDL); zeros on the desk twin
struct Ring {
  int ring = 0, mode = -1;
  unsigned slot = 0, held = 0, uploads = 0, oversize = 0, max_upload = 0;
};
inline Ring ring_stats() {
  Ring r;
#ifdef __ORBIS__
  SDL_PS4_VboStats(&r.ring, &r.slot, &r.held, &r.uploads, &r.oversize, &r.max_upload, &r.mode);
#endif
  return r;
}

inline void note_error(Report* r, const char* what) {
  ++r->sdl_errors;
  if (r->first_error.empty()) r->first_error = std::string(what) + ": " + SDL_GetError();
}

// one draw call: indices [first, first + count) of a command, with the command's texture and clip
struct Piece {
  const ImDrawList* list;
  const ImDrawCmd* cmd;
  unsigned first, count;
  int span;
  SDL_Rect clip;
};

inline bool issue(SDL_Renderer* renderer, const Piece& p, Report* rep) {
  const ImDrawCmd* c = p.cmd;
  SDL_RenderSetClipRect(renderer, &p.clip);
  const ImDrawVert* base = p.list->VtxBuffer.Data + c->VtxOffset;
  const float* xy = (const float*)(const void*)((const char*)base + offsetof(ImDrawVert, pos));
  const float* uv = (const float*)(const void*)((const char*)base + offsetof(ImDrawVert, uv));
#if SDL_VERSION_ATLEAST(2, 0, 19)
  const SDL_Color* col = (const SDL_Color*)(const void*)((const char*)base + offsetof(ImDrawVert, col));
#else
  const int* col = (const int*)(const void*)((const char*)base + offsetof(ImDrawVert, col));
#endif
  SDL_Texture* tex = (SDL_Texture*)c->GetTexID();
  ++rep->geometry_calls;
  if (SDL_RenderGeometryRaw(renderer, tex, xy, int(sizeof(ImDrawVert)), col, int(sizeof(ImDrawVert)), uv, int(sizeof(ImDrawVert)), p.span,
                            p.list->IdxBuffer.Data + c->IdxOffset + p.first, int(p.count), int(sizeof(ImDrawIdx))) < 0) {
    note_error(rep, "SDL_RenderGeometryRaw");
    rep->frame_failed = true;
    return false;
  }
  return true;
}

// SDL_RenderFlush of the queued pieces; on failure the same pieces once more (after the failed flush the driver may have
// freed what the failed upload took)
inline void flush(SDL_Renderer* renderer, std::vector<Piece>* pending, Report* rep) {
  ++rep->flushes;
  if (SDL_RenderFlush(renderer) >= 0) {
    pending->clear();
    return;
  }
  note_error(rep, "SDL_RenderFlush");
  if (pending->empty()) {
    rep->frame_failed = true;
    return;
  }
  ++rep->retries;
  for (const Piece& p : *pending) issue(renderer, p, rep);
  ++rep->flushes;
  if (SDL_RenderFlush(renderer) >= 0) {
    ++rep->retries_ok;
  } else {
    note_error(rep, "SDL_RenderFlush retry");
    rep->frame_failed = true;
  }
  pending->clear();
}

inline void render(ImDrawData* dd, SDL_Renderer* renderer, Report* rep) {
  *rep = Report{};
  if (dd == nullptr) return;
  // the backend's own scale rule (SDL_RenderSetScale unused on the PS4: render_scale = FramebufferScale = 1)
  float rsx = 1.0f, rsy = 1.0f;
  SDL_RenderGetScale(renderer, &rsx, &rsy);
  const ImVec2 scale((rsx == 1.0f) ? dd->FramebufferScale.x : 1.0f, (rsy == 1.0f) ? dd->FramebufferScale.y : 1.0f);
  const int fb_w = int(dd->DisplaySize.x * scale.x), fb_h = int(dd->DisplaySize.y * scale.y);
  if (fb_w == 0 || fb_h == 0) return;
  if (dd->Textures != nullptr)
    for (ImTextureData* tex : *dd->Textures)
      if (tex->Status != ImTextureStatus_OK) ImGui_ImplSDLRenderer2_UpdateTexture(tex);

  SDL_Rect old_vp;
  SDL_Rect old_clip;
  const bool old_clip_on = SDL_RenderIsClipEnabled(renderer) == SDL_TRUE;
  SDL_RenderGetViewport(renderer, &old_vp);
  SDL_RenderGetClipRect(renderer, &old_clip);
  SDL_RenderSetViewport(renderer, nullptr);
  SDL_RenderSetClipRect(renderer, nullptr);

  ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
  const ImVec2 off = dd->DisplayPos;
  constexpr long long kBpi = blt2::ui::draw_audit::kGles2BytesPerIndex;
  std::vector<Piece> pending;
  long long chunk = 0;
  for (const ImDrawList* l : dd->CmdLists) {
    for (int ci = 0; ci < l->CmdBuffer.Size; ++ci) {
      const ImDrawCmd* c = &l->CmdBuffer[ci];
      if (c->UserCallback != nullptr) {
        if (c->UserCallback == pio.DrawCallback_ResetRenderState) {
          SDL_RenderSetViewport(renderer, nullptr);
          SDL_RenderSetClipRect(renderer, nullptr);
        } else {
          c->UserCallback(l, c);
        }
        continue;
      }
      ImVec2 mn((c->ClipRect.x - off.x) * scale.x, (c->ClipRect.y - off.y) * scale.y);
      ImVec2 mx((c->ClipRect.z - off.x) * scale.x, (c->ClipRect.w - off.y) * scale.y);
      if (mn.x < 0.0f) mn.x = 0.0f;
      if (mn.y < 0.0f) mn.y = 0.0f;
      if (mx.x > float(fb_w)) mx.x = float(fb_w);
      if (mx.y > float(fb_h)) mx.y = float(fb_h);
      if (mx.x <= mn.x || mx.y <= mn.y) continue;
      const int span = blt2::ui::draw_audit::cmd_vertex_span(l, *c);
      if (span < 3 || c->ElemCount < 3) continue;
      const SDL_Rect r = {int(mn.x), int(mn.y), int(mx.x - mn.x), int(mx.y - mn.y)};
      const unsigned total = c->ElemCount / 3u * 3u;
      if (total > kPieceIdx) ++rep->split_cmds;
      const ImDrawIdx* cidx = l->IdxBuffer.Data + c->IdxOffset;
      for (unsigned first = 0, count = 0; first < total; first += count) {
        count = piece_count(cidx, first, total);
        const long long bytes = (long long)count * kBpi;
        if (chunk > 0 && chunk + bytes > kPieceBytes) {
          flush(renderer, &pending, rep);
          chunk = 0;
        }
        const Piece p{l, c, first, count, span, r};
        if (total > kPieceIdx) ++rep->pieces;
        issue(renderer, p, rep);
        pending.push_back(p);
        chunk += bytes;
        rep->gles2_bytes += bytes;
        if (chunk > rep->max_chunk_bytes) rep->max_chunk_bytes = chunk;
      }
    }
  }
  SDL_RenderSetViewport(renderer, &old_vp);
  SDL_RenderSetClipRect(renderer, old_clip_on ? &old_clip : nullptr);
  // the last chunk now (not inside SDL_RenderPresent, which drops the result), so its GL error is counted and retried too
  flush(renderer, &pending, rep);
  if (rep->retries > 0) {   // a retry of the last upload set the pieces' clip again
    SDL_RenderSetViewport(renderer, &old_vp);
    SDL_RenderSetClipRect(renderer, old_clip_on ? &old_clip : nullptr);
  }
}

// One ps4_host.log line (TEST builds, once per second while a menu, board or card is up): what ImGui handed over, what SDL did
// with it and the vertex ring. Read it in docs/v35/PS4-CIZIM-2.md ("draw:" lines).
inline std::string line(const ImDrawData* dd, const Report& r, long long frame) {
  const blt2::ui::draw_audit::Totals t = blt2::ui::draw_audit::measure(dd);
  const Ring g = ring_stats();
  char b[1024];
  std::snprintf(b, sizeof b,
                "draw: frame %lld lists %d cmds %d vtx %d idx %d max_list_vtx %d (%s) max_cmd_idx %u vtxoff_cmds %d uv_out %d disp %.0fx%.0f "
                "fbscale %.2f,%.2f last_clip %.0f,%.0f,%.0f,%.0f bytes %lld flushes %d max_chunk %lld split_cmds %d pieces %d calls %d "
                "ring %d x %u held %u upload %s uploads %u oversize %u max_upload %u retries %d retries_ok %d frame_failed %d sdl_errors %d%s%s",
                frame, t.lists, t.cmds, t.vtx, t.idx, t.max_list_vtx, t.max_list_name, t.max_cmd_idx, t.vtx_offset_cmds, t.uv_out, t.disp_w, t.disp_h,
                t.fb_sx, t.fb_sy, t.last_clip.x, t.last_clip.y, t.last_clip.z, t.last_clip.w, r.gles2_bytes, r.flushes, r.max_chunk_bytes,
                r.split_cmds, r.pieces, r.geometry_calls, g.ring, g.slot, g.held, g.mode == 1 ? "data" : (g.mode == 0 ? "sub" : "-"), g.uploads,
                g.oversize, g.max_upload, r.retries, r.retries_ok, int(r.frame_failed), r.sdl_errors, r.first_error.empty() ? "" : " first_error ",
                r.first_error.c_str());
  return b;
}

}  // namespace ps4draw
