// app20/ui/build_stamp.cpp -- [3.5 SURUM-YAZI] the configure-time build number (see build_stamp.h, cmake/blt2_build_stamp.cmake).
#include "ui/build_stamp.h"

#if defined(__has_include)
#if __has_include("blt2_build_stamp.h")
#include "blt2_build_stamp.h"   // <build>/blt2_build_stamp/: generated, never tracked
#endif
#endif
#ifndef BLT2_BUILD_NUMBER
#define BLT2_BUILD_NUMBER ""
#define BLT2_BUILD_HASH ""
#endif

namespace blt2::ui {

std::string build_stamp_number() { return BLT2_BUILD_NUMBER; }
std::string build_stamp_hash() { return BLT2_BUILD_HASH; }

}  // namespace blt2::ui
