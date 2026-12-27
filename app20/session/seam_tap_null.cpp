// seam_tap_null.cpp -- the inert debug tap (see seam_tap.h; 3.7 V-SABIT, ruling 353). Linked by every build that has no
// developer tracer: g_on never becomes true, so the session never calls the functions below.
#include "seam_tap.h"

namespace seam_tap {

bool g_on = false;

void open_from_env(melonDS::NDS*, int) {}
void close() {}
void act_fifo9(uint32_t) {}
void act_event() {}
void act_h1(int, const uint32_t*, uint32_t) {}
void act_h1_end(int, bool, uint32_t, uint32_t, uint32_t) {}
void act_end() {}
void mem(bool, uint32_t, uint32_t, uint32_t, bool) {}
void mem_block(uint32_t, const uint8_t*, uint32_t) {}
void inject7(uint32_t, bool) {}
void deadline(uint64_t) {}
void frame_digest(uint64_t) {}

}  // namespace seam_tap
