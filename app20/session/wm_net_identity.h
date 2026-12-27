// app20/session copy of wp2/src/wm_net_identity.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// wm_net_identity.h -- 2.0 network identity v3 for layer A (E6-1 fix;
// blt2-2.0/docs/E12_IDENTITY.md).
//
// Layer A (net_src/wm_hle.cpp, byte-identical to 1.0) includes this header by
// name and builds the relay build hash from NDS_WM_NET_IDENTITY (first 8
// bytes, byte 7 XOR the layer-C mode salt). In 1.0 the macro is a string
// literal generated from the sources. In 2.0 it is a call to the runtime
// identity (net_identity.cpp): the static source identity plus the engine,
// JIT settings, guest-visible pins and BIOS/firmware hashes of this station.
// The frontend installs it before nds_wm_hle_configure(); a call before that
// aborts.
#pragma once
#include "blt2_static_identity.h"
const char* blt2_net_identity();
#define NDS_WM_NET_IDENTITY blt2_net_identity()
#define NDS_WM_NET_IDENTITY_FILES BLT2_STATIC_IDENTITY_FILES
