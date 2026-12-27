/* app20/third_party/speexdsp/include/speex/speexdsp_config_types.h -- [v3-voice2] ours, not from the tarball: the file
   SpeexDSP's configure script generates from speexdsp_config_types.h.in (its @SIZE16@ ... placeholders), written by
   hand for the platforms app20 builds that reach the generic branch of speexdsp_types.h (Linux, the Switch's newlib).
   macOS and MinGW take their own branches of speexdsp_types.h and never include this file. */
#ifndef __SPEEX_TYPES_H__
#define __SPEEX_TYPES_H__

#include <stdint.h>

typedef int16_t spx_int16_t;
typedef uint16_t spx_uint16_t;
typedef int32_t spx_int32_t;
typedef uint32_t spx_uint32_t;

#endif
