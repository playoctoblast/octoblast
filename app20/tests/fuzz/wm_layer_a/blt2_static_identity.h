// app20/tests/fuzz/wm_layer_a/blt2_static_identity.h -- [3.7 K-ARAC] synthetic stand-in for the build's generated
// identity header (<build>/identity/blt2_static_identity.h), so that session/wm_net_identity.h compiles inside the
// wm_layer_a fuzz program (fuzz_wm_layer_a.cpp). Never on the include path of the app; the values mean nothing.
#pragma once
#define BLT2_STATIC_IDENTITY "fuzz-wm-layer-a"
#define BLT2_STATIC_IDENTITY_FILES 0
#define BLT2_CORE_NAME "melonDS"
#define BLT2_CORE_COMMIT "fuzz"
#define BLT2_CORE_VERIFIED "no (fuzz program)"
#define BLT2_ENGINE_POLICY_NAME "fuzz"
