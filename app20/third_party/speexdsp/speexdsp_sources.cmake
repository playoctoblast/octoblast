# app20/third_party/speexdsp/speexdsp_sources.cmake -- [v3-voice2] the SpeexDSP 1.2.1 sources app20 builds (written for
# app20, not part of the tarball). Only the echo canceller (mdf.c) and the preprocessor (preprocess.c: noise suppression,
# automatic gain, residual echo suppression) with what they need: the FFT wrapper on smallft (Vorbis's real FFT, the
# tarball's configure default) and the filter bank. Float build (the AGC exists only in float), no intrinsics, no
# resampler / jitter buffer / buffer. Defines the static target blt2_speexdsp. PLAN 8.1 ruling 72; PIN.txt.
set(BLT2_SPEEXDSP_DIR ${CMAKE_CURRENT_LIST_DIR})
set(BLT2_SPEEXDSP_SOURCES
  ${BLT2_SPEEXDSP_DIR}/libspeexdsp/mdf.c
  ${BLT2_SPEEXDSP_DIR}/libspeexdsp/preprocess.c
  ${BLT2_SPEEXDSP_DIR}/libspeexdsp/fftwrap.c
  ${BLT2_SPEEXDSP_DIR}/libspeexdsp/smallft.c
  ${BLT2_SPEEXDSP_DIR}/libspeexdsp/filterbank.c
)
add_library(blt2_speexdsp STATIC ${BLT2_SPEEXDSP_SOURCES})
target_include_directories(blt2_speexdsp PUBLIC ${BLT2_SPEEXDSP_DIR}/include PRIVATE ${BLT2_SPEEXDSP_DIR}/libspeexdsp)
# the defines configure would put in config.h for this configuration: float, smallft, no symbol export prefix (static);
# the library's stderr warnings and notifications off (the app has its own counters)
target_compile_definitions(blt2_speexdsp PRIVATE FLOATING_POINT USE_SMALLFT "EXPORT=" DISABLE_WARNINGS DISABLE_NOTIFICATIONS)
set_target_properties(blt2_speexdsp PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
  target_compile_options(blt2_speexdsp PRIVATE -w)   # third-party code: its warnings are not ours
  # VS-7: no build machine path in any binary (__FILE__ in os_support.h's speex_fatal): repo-relative names instead
  get_filename_component(BLT2_SPEEXDSP_REPO_ROOT "${BLT2_SPEEXDSP_DIR}/../../.." ABSOLUTE)
  target_compile_options(blt2_speexdsp PRIVATE "-ffile-prefix-map=${BLT2_SPEEXDSP_REPO_ROOT}/=")
  find_library(BLT2_LIBM m)
  if(BLT2_LIBM)
    target_link_libraries(blt2_speexdsp PRIVATE ${BLT2_LIBM})
  endif()
endif()
