cmake_minimum_required(VERSION 4.5)

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -pthread")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_MODULE_STD 1)

project(WM VERSION 0.1 LANGUAGES C CXX)

set(CMAKE_CXX_SCAN_FOR_MODULES ON)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -march=native")
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
add_link_options("LINKER:-Bsymbolic-functions" "LINKER:--exclude-libs,ALL")

set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
# thin LTO does not inline some functions across TUs that should ideally be
# inlined, haven't benchmarked for other differences though
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(CMAKE_C_COMPILE_OPTIONS_IPO "-flto=full")
    set(CMAKE_C_LINK_OPTIONS_IPO "-flto=full")
    set(CMAKE_CXX_COMPILE_OPTIONS_IPO "-flto=full")
    set(CMAKE_CXX_LINK_OPTIONS_IPO "-flto=full")
endif()

include(GNUInstallDirs)

list(PREPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

include(AddWM)

include(generate_modules)

include_directories("${CMAKE_SOURCE_DIR}/include")

set(SWITCHER_MOD KEY_LEFTMETA CACHE STRING "The modifier key for switching apps and windows")
option(DEBUG_LOGS "Debug logs" OFF)
option(HASH_CHECK "Check hash" ON)
option(BETTER_FLOATING_BEHAVIOR "Read Hooks.cpp to figure out why" ON)
option(BETTER_DRAG_BEHAVIOR "Unfullscreen a window if needed before dragging" ON)

if(DEBUG_LOGS)
    add_compile_definitions(DEBUG_LOGS)
endif()
if(BETTER_FLOATING_BEHAVIOR)
    add_compile_definitions(BETTER_FLOATING_BEHAVIOR)
endif()

block()
    # setting this globally results in a lot of warnings due to slop in hyprland
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wpedantic -Wextra")
    add_subdirectory(lib)
    add_subdirectory(plugin)
    add_subdirectory(tests)
endblock()
