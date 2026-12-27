# ps4/audit/core.cmake -- optional (PS4_BUILD_CORE_AUDIT=ON): the melonDS core (906e9eb + wp2 patches 0001-0005, the
# checkout's melonDS-2.0) compiled for the PS4 with the x64 JIT on, as the Switch build configures it (switch20 CMake).
# Compile-only evidence for the PS4-2/PS4-3 patch (ps4/patches/0006, not written yet): which core files the toolchain
# refuses and which JIT memory path the core would take on this target.
get_filename_component(PS4_CORE_DIR "${PS4_CORE_SRC}/.." ABSOLUTE)
set(BUILD_QT_SDL OFF CACHE BOOL "" FORCE)
set(ENABLE_OGLRENDERER OFF CACHE BOOL "" FORCE)
set(ENABLE_JIT ON CACHE BOOL "" FORCE)
set(ENABLE_JIT_PROFILING OFF CACHE BOOL "" FORCE)
set(ENABLE_GDBSTUB OFF CACHE BOOL "" FORCE)
set(USE_SYSTEM_LIBSLIRP OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO OFF CACHE BOOL "" FORCE)
add_subdirectory(${PS4_CORE_DIR} melonds EXCLUDE_FROM_ALL)
target_include_directories(core PRIVATE ${PS4_REPO}/app20/third_party/zstd)
target_compile_options(core PRIVATE -w)
add_custom_target(ps4_core_audit DEPENDS core)
