/* [3.5 PS4-KOL] force-included into the Mac build of the console joystick driver (host_tests.sh): SDL 2.0.18's SDL_stdinc.h calls
   memset_pattern4 on Apple, which the PS4 configuration (no string.h) never declares. Not part of any shipped build. */
#ifndef SDL_BYTEORDER
#define SDL_BYTEORDER 1234   /* SDL_LIL_ENDIAN: the PS4 configuration would include <endian.h> */
#endif
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#ifdef __cplusplus
extern "C"
#endif
void memset_pattern4(void *b, const void *pattern4, size_t len);
