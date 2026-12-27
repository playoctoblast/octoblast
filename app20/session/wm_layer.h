// wm_layer.h -- the build switch BLT2_WM_LAYER at the session's call sites (research/cleanroom-net;
// design notes, not public).
//
// The session (adapter.cpp, emu_session.cpp, replay.cpp) calls layers A and C only through these macros:
//   WM_A(f)      a layer A call (configure, reset, on_arm9_word, ...)
//   WM_C(f)      a layer C call (register_title, start, end, step, pace_nudge, stats_json, ...)
//   WM_A_NET     true while layer A runs the network backend
//   WM_C_TITLE   the title descriptor type layer C's register_title takes
//
// BLT2_WM_LAYER=old (the default): the old layers, the files the project records as derived (owner's Mac only, never
// in git). The macros expand to exactly the names the session called before, so an old build compiles the same calls.
// BLT2_WM_LAYER=clean: the clean layers of wp2/net_src_clean (clean_layers.h), written from the design notes, not public
// in phase 2; until P2-2 / P2-3 an empty skeleton. Built without the derived files.
#pragma once

#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
#include "clean_layers.h"
#define WM_A(f) blt2_clean::station_##f
#define WM_C(f) blt2_clean::share_##f
#define WM_A_NET (blt2_clean::station_net())
#define WM_C_TITLE blt2_clean::ShareTitle
#else
#include "wm_ds_hle.h"
#include "wm_hle.h"
#define WM_A(f) nds_wm_hle_##f
#define WM_C(f) nds_wm_ds_##f
#define WM_A_NET g_nds_wm_hle_net
#define WM_C_TITLE NdsWmDsTitle
#endif
