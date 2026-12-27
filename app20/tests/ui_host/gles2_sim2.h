// gles2_sim2.h -- [3.5 PS4-CIZIM-2] ui_host desk model of the PS4's vertex uploads with a HARD per-upload limit and a
// shrinking driver memory budget (docs/v35/PS4-CIZIM-2.md). Only used under UI_HOST_GLES2_SIM_SCHEME; the default ui_host draw
// path and every PNG without that variable are unchanged.
//
// The PS4 (PacBrew SDL 2.0.18, GLES2 over Piglet) uploads everything queued since the last flush as one array of 20-byte
// vertices (one per index). Schemes:
//   orphan  the 03.55 path: a flush BETWEEN ImGui commands once 256 KiB are queued (a single command is never split), every
//           upload a glBufferData into fresh storage of exactly its size, in a ring of 64 buffers (a buffer's old storage is
//           freed when the ring comes back to it);
//   ring    the PS4-CIZIM-2 path (ps4/src/ps4_draw.h + ps4/patches/sdl_gles2_vbo_patch.py): at most ps4draw::kPieceBytes
//           of ImGui vertices per upload, a command bigger than that split by index range into pieces of ps4draw::kPieceIdx
//           indices; 16 slots of 256 KiB allocated once; every upload rewrites its WHOLE slot (vertices + zero padding).
// Driver model (env):
//   UI_HOST_GLES2_SIM_HARD=N    an upload of more than N bytes fails (GL error 0x505: its draws do not happen)
//   UI_HOST_GLES2_SIM_BUDGET=N  bytes of vertex storage the driver can hold; an allocation past it fails (0x505)
//   UI_HOST_GLES2_SIM_SHRINK=N  the budget shrinks by N bytes per frame (what a game and the other uploads leave)
//   UI_HOST_GLES2_SIM_LIMIT=N   ring + glBufferSubData: only the first N bytes of a slot write land (the PS4-CIZIM cut model)
//   UI_HOST_GLES2_SIM_UPLOAD=data  ring: glBufferData of the slot size (fresh storage: what does not land is zeros, not old)
//   UI_HOST_GLES2_SIM_IN / _OUT  the ring's slots (and next index) read before the first frame / written after the last
// One line per frame: "[gles2sim2] frame F scheme S uploads U failed X max_upload M split_cmds C held H budget B".
#pragma once

#include <SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../../../ps4/src/ps4_draw.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#include "imgui.h"

namespace gles2sim2 {

struct Rec {
  float x, y;
  ImU32 col;
  float u, v;
};
static_assert(sizeof(Rec) == 20, "SDL 2.0.18 GLES2 textured vertex");
struct Piece {
  size_t first, count;   // records of the frame's stream
  SDL_Texture* tex;
  SDL_Rect clip;
};
struct Upload {
  std::vector<Piece> pieces;
  size_t first = 0, count = 0;
};

constexpr int kRing = 16;
constexpr size_t kSlotBytes = 256 * 1024;
constexpr size_t kSlotRecs = kSlotBytes / sizeof(Rec);
constexpr int kOrphanRing = 64;
constexpr long long kOrphanFlush = 256 * 1024;

inline long long env_ll(const char* n, long long d) {
  const char* s = std::getenv(n);
  return s ? std::atoll(s) : d;
}

struct State {
  bool init = false, ring_ok = true;
  std::vector<std::vector<Rec>> slots;
  long long orphan_size[kOrphanRing] = {};
  int next = 0;
  long long held = 0, budget = 0;
};
inline State& st() {
  static State s;
  return s;
}

// one frame; last = the run's last frame (UI_HOST_GLES2_SIM_OUT)
inline void frame(ImDrawData* dd, SDL_Renderer* renderer, int frame_no, bool last) {
  const std::string scheme = std::getenv("UI_HOST_GLES2_SIM_SCHEME");
  const bool ring = scheme == "ring";
  const long long hard = env_ll("UI_HOST_GLES2_SIM_HARD", 0);
  const long long shrink = env_ll("UI_HOST_GLES2_SIM_SHRINK", 0);
  const long long limit = env_ll("UI_HOST_GLES2_SIM_LIMIT", 0);
  const char* up_s = std::getenv("UI_HOST_GLES2_SIM_UPLOAD");
  const bool data_mode = up_s != nullptr && std::string(up_s) == "data";
  State& S = st();
  if (!S.init) {
    S.init = true;
    S.budget = env_ll("UI_HOST_GLES2_SIM_BUDGET", 0);
    if (ring) {
      S.slots.assign(kRing, std::vector<Rec>(kSlotRecs, Rec{0, 0, 0, 0, 0}));
      if (const char* in_f = std::getenv("UI_HOST_GLES2_SIM_IN")) {
        std::ifstream f(in_f, std::ios::binary);
        for (auto& sl : S.slots) f.read(reinterpret_cast<char*>(sl.data()), std::streamsize(kSlotBytes));
        f.read(reinterpret_cast<char*>(&S.next), sizeof S.next);
        if (!f) S.next = 0;
      }
      S.held = (long long)kRing * (long long)kSlotBytes;   // allocated once, here
      S.ring_ok = S.budget <= 0 || S.held <= S.budget;
    }
  }
  if (dd->Textures != nullptr)
    for (ImTextureData* tex : *dd->Textures)
      if (tex->Status != ImTextureStatus_OK) ImGui_ImplSDLRenderer2_UpdateTexture(tex);

  // the stream and the uploads, as the PS4 draw plans them
  std::vector<Rec> stream;
  std::vector<Upload> ups(1);
  long long chunk = 0;
  int split_cmds = 0;
  constexpr long long kBpi = 20;
  for (ImDrawList* l : dd->CmdLists)
    for (ImDrawCmd& c : l->CmdBuffer) {
      if (c.UserCallback != nullptr || c.ElemCount < 3) continue;
      ImVec4 cr = c.ClipRect;
      cr.x = std::max(cr.x, 0.0f), cr.y = std::max(cr.y, 0.0f);
      cr.z = std::min(cr.z, dd->DisplaySize.x), cr.w = std::min(cr.w, dd->DisplaySize.y);
      if (cr.z <= cr.x || cr.w <= cr.y) continue;
      const SDL_Rect clip{int(cr.x), int(cr.y), int(cr.z - cr.x), int(cr.w - cr.y)};
      const unsigned total = c.ElemCount / 3u * 3u;
      const unsigned step = ring ? ps4draw::kPieceIdx : total;
      const long long limit_chunk = ring ? ps4draw::kPieceBytes : kOrphanFlush;
      if (ring && total > step) ++split_cmds;
      const ImDrawIdx* ix = l->IdxBuffer.Data + c.IdxOffset;
      for (unsigned first = 0, count = 0; first < total; first += count) {
        count = ring ? ps4draw::piece_count(ix, first, total) : std::min(step, total - first);
        const long long bytes = (long long)count * kBpi;
        if (chunk > 0 && chunk + bytes > limit_chunk) {
          ups.emplace_back();
          ups.back().first = stream.size();
          chunk = 0;
        }
        Piece p{stream.size(), count, (SDL_Texture*)c.GetTexID(), clip};
        for (unsigned i = first; i < first + count; ++i) {
          const ImDrawVert& v = l->VtxBuffer[int(c.VtxOffset + ix[i])];
          stream.push_back(Rec{v.pos.x, v.pos.y, v.col, v.uv.x, v.uv.y});
        }
        ups.back().pieces.push_back(p);
        ups.back().count += count;
        chunk += bytes;
      }
    }

  // the uploads through the driver model; drawn = what the draws read
  std::vector<Rec> drawn(stream.size(), Rec{0, 0, 0, 0, 0});
  std::vector<char> ok(ups.size(), 0);
  int failed = 0;
  long long max_up = 0;
  for (size_t u = 0; u < ups.size(); ++u) {
    const Upload& up = ups[u];
    if (up.count == 0) continue;
    const long long bytes = (long long)up.count * kBpi;
    max_up = std::max(max_up, bytes);
    bool fail = hard > 0 && bytes > hard;
    if (ring) {
      fail = fail || !S.ring_ok || bytes > (long long)kSlotBytes;   // (the PS4 SDL would use its extra buffer: never needed here)
      std::vector<Rec>& sl = S.slots[size_t(S.next)];
      S.next = (S.next + 1) % kRing;
      if (!fail) {
        std::vector<Rec> block(kSlotRecs, Rec{0, 0, 0, 0, 0});   // the staging block: the vertices, zero beyond them
        std::copy(stream.begin() + std::ptrdiff_t(up.first), stream.begin() + std::ptrdiff_t(up.first + up.count), block.begin());
        const size_t land = limit > 0 ? std::min(kSlotRecs, size_t(limit) / sizeof(Rec)) : kSlotRecs;
        if (data_mode) std::fill(sl.begin(), sl.end(), Rec{0, 0, 0, 0, 0});   // fresh storage of the slot size
        std::copy(block.begin(), block.begin() + std::ptrdiff_t(land), sl.begin());
        std::copy(sl.begin(), sl.begin() + std::ptrdiff_t(up.count), drawn.begin() + std::ptrdiff_t(up.first));
      }
    } else {
      const int slot = S.next;
      S.next = (S.next + 1) % kOrphanRing;
      const long long live = S.held - S.orphan_size[slot] + bytes;
      fail = fail || (S.budget > 0 && live > S.budget);
      if (!fail) {
        S.held = live;
        S.orphan_size[slot] = bytes;
        std::copy(stream.begin() + std::ptrdiff_t(up.first), stream.begin() + std::ptrdiff_t(up.first + up.count), drawn.begin() + std::ptrdiff_t(up.first));
      }
    }
    ok[u] = fail ? 0 : 1;
    failed += fail ? 1 : 0;
  }
  if (S.budget > 0) S.budget = std::max(0LL, S.budget - shrink);

  SDL_RenderSetViewport(renderer, nullptr);
  std::vector<SDL_Vertex> sv;
  for (size_t u = 0; u < ups.size(); ++u) {
    if (!ok[u]) continue;
    for (const Piece& p : ups[u].pieces) {
      sv.clear();
      for (size_t i = p.first; i < p.first + p.count; ++i) {
        const Rec& q = drawn[i];
        SDL_Vertex t;
        t.position = SDL_FPoint{q.x, q.y};
        t.color = SDL_Color{Uint8(q.col), Uint8(q.col >> 8), Uint8(q.col >> 16), Uint8(q.col >> 24)};
        t.tex_coord = SDL_FPoint{std::clamp(q.u, 0.0f, 1.0f), std::clamp(q.v, 0.0f, 1.0f)};
        sv.push_back(t);
      }
      SDL_RenderSetClipRect(renderer, &p.clip);
      SDL_RenderGeometry(renderer, p.tex, sv.data(), int(sv.size()), nullptr, 0);
    }
  }
  SDL_RenderSetClipRect(renderer, nullptr);
  if (last && ring)
    if (const char* out_f = std::getenv("UI_HOST_GLES2_SIM_OUT")) {
      std::ofstream f(out_f, std::ios::binary);
      for (const auto& sl : S.slots) f.write(reinterpret_cast<const char*>(sl.data()), std::streamsize(kSlotBytes));
      f.write(reinterpret_cast<const char*>(&S.next), sizeof S.next);
    }
  std::printf("[gles2sim2] frame %d scheme %s uploads %zu failed %d max_upload %lld split_cmds %d held %lld budget %lld stream %zu\n", frame_no,
              scheme.c_str(), ups.size(), failed, max_up, split_cmds, S.held, S.budget, stream.size() * sizeof(Rec));
}

}  // namespace gles2sim2
