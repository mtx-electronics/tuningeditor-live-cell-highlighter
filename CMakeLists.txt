# SPDX-License-Identifier: 0BSD
#
# Build for the Live Cell Highlighter example UI/extension plugin.
#
# Produces a single shared library (live_cell_highlighter.dll on Windows,
# liblive_cell_highlighter.so elsewhere) implementing the TuningEditor
# UI-plugin ABI (te_uiplugin.h).  Drop the built artifact into the host's
# <app>/plugins/ directory and use Help -> Installed Plugins -> Rescan.
#
# Standalone usage:
#     cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
#     cmake --build build
#
# Note: there is NO Qt dependency. The plugin is plain C++17 plus the standard
# library (std::thread for the sweep).

cmake_minimum_required(VERSION 3.16)
project(live_cell_highlighter LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

add_library(live_cell_highlighter MODULE
    src/live_cell_highlighter.cpp
    src/lch_picker_win32.cpp
)
set_target_properties(live_cell_highlighter PROPERTIES
    PREFIX ""
    OUTPUT_NAME "live_cell_highlighter")

# std::thread needs the platform threads library on POSIX.
find_package(Threads REQUIRED)
target_link_libraries(live_cell_highlighter PRIVATE Threads::Threads)

if(WIN32)
    # The multi-select map picker is native Win32 + common controls (ListView).
    target_link_libraries(live_cell_highlighter PRIVATE comctl32 user32 gdi32)
endif()

if(MSVC)
    target_compile_options(live_cell_highlighter PRIVATE /W4 /permissive-)
else()
    target_compile_options(live_cell_highlighter PRIVATE -Wall -Wextra)
endif()
