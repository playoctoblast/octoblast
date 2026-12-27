// app20/app/lobby_chan_mono.cpp -- SEC-2 (3.5): Monocypher 4.0.2, vendored unmodified in third_party/monocypher
// (PIN.txt), compiled here as C++ so that every build that globs app/*.cpp (desktop, Switch, PS4, Android) and the
// lansrv link it with no build-file change. monocypher.h declares everything extern "C" under C++, so the
// definitions below get C linkage and match the declarations lobby_chan.cpp sees.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wunknown-warning-option"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wcast-align"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "../third_party/monocypher/monocypher.c"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
