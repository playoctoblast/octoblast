# SW30-CUR: renders the docked-stylus cursor candidates (stylus_cursor.h) over synthetic, ROM-free DS-like screens to PNG.
# Standalone (ImGui core only, no SDL, no GL):
#   cmake -S app20/host/switch/tools/cursor_sheet -B <t>/cursor_sheet -DCMAKE_BUILD_TYPE=Release && cmake --build <t>/cursor_sheet
#   <t>/cursor_sheet/cursor_sheet <out_dir>
cmake_minimum_required(VERSION 3.16)
project(cursor_sheet CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(IMGUI "${CMAKE_CURRENT_LIST_DIR}/../../../../third_party/imgui")
add_executable(cursor_sheet main.cpp "${CMAKE_CURRENT_LIST_DIR}/../../docked_stylus.cpp"
  "${IMGUI}/imgui.cpp" "${IMGUI}/imgui_draw.cpp" "${IMGUI}/imgui_tables.cpp" "${IMGUI}/imgui_widgets.cpp")
target_include_directories(cursor_sheet PRIVATE "${IMGUI}" "${CMAKE_CURRENT_LIST_DIR}/../.." "${CMAKE_CURRENT_LIST_DIR}/../../../../tests/ui_host")
enable_testing()
add_test(NAME cursor_sheet_selftest COMMAND cursor_sheet --selftest)
