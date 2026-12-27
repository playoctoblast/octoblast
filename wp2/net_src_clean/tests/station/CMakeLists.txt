# Unit tests of the clean station (layer A; design notes, not public). Standalone, no ROM, no emulator:
#   cmake -S wp2/net_src_clean/tests/station -B build-station-tests && cmake --build build-station-tests
#   build-station-tests/station_tests
cmake_minimum_required(VERSION 3.16)
project(station_tests CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(CLEAN ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
get_filename_component(NET ${CLEAN}/../net_src ABSOLUTE)
add_executable(station_tests
  station_tests.cpp
  ${CLEAN}/station_core.cpp
  ${CLEAN}/station_parent.cpp
  ${CLEAN}/station_child.cpp
  ${CLEAN}/station_frame.cpp)
target_include_directories(station_tests PRIVATE ${CLEAN} ${NET})
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(station_tests PRIVATE -Wall -Wextra -O1)
endif()

# open-loop check against a hand-over trace (station_trace.cpp)
add_executable(station_trace
  station_trace.cpp
  ${CLEAN}/station_core.cpp
  ${CLEAN}/station_parent.cpp
  ${CLEAN}/station_child.cpp
  ${CLEAN}/station_frame.cpp)
target_include_directories(station_trace PRIVATE ${CLEAN} ${NET})
