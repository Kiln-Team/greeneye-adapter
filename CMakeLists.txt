# SPDX-License-Identifier: MIT
# Greeneye Adapter: a Kiln native mod (Windows x64 DLL). On Linux:
#   cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PWD/sdk/cmake/clang-cl-xwin.cmake -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
# The mod folder is staged in build/mod/greeneye-adapter/. sdk/ is a snapshot of Kiln's native SDK (tools/sync-kiln.sh).
cmake_minimum_required(VERSION 3.24)
project(GreeneyeAdapter LANGUAGES C CXX)

# The snapshot has the package's layout (include/, cmake/). -DKILN_SDK_DIR=<Kiln.Sdk package>/native uses a real package.
set(KILN_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/sdk" CACHE PATH "Kiln native SDK")
include("${KILN_SDK_DIR}/cmake/KilnPlugin.cmake")

kiln_plugin(greeneye-adapter
    src/main.cpp
    src/record.cpp
    src/host/crash_guard.cpp
    src/host/hot.cpp
    src/kiln/callgraph.cpp
    src/kiln/module_start.cpp
    src/kiln/names.cpp
    src/kiln/place.cpp
    src/kiln/same_code.cpp
    NATIVE_JSON "${CMAKE_CURRENT_SOURCE_DIR}/native.json")
target_include_directories(greeneye-adapter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/host"      # <greeneye/greeneye.h>, <greeneye/jumppatch.h>
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")  # nlohmann/json.hpp

# Development only, until Kiln has "hosts" (R1): takes Greeneye Loader's claim in phase early, so that kiln-greeneye leaves
# the mods to the adapter. Built by hand: kiln_plugin() makes one mod per project (its "deploy" target).
add_library(greeneye-adapter-claim SHARED dev/claim/claim.cpp)
target_include_directories(greeneye-adapter-claim PRIVATE "${KILN_INCLUDE_DIR}")
target_compile_features(greeneye-adapter-claim PRIVATE cxx_std_20)
target_compile_definitions(greeneye-adapter-claim PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
set_target_properties(greeneye-adapter-claim PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mod/greeneye-adapter-claim")
configure_file(dev/claim/native.json "${CMAKE_BINARY_DIR}/mod/greeneye-adapter-claim/native.json" COPYONLY)

# What the mods do: their imports and code changes (src/imports/), and the report (src/report/).
target_sources(greeneye-adapter PRIVATE
    src/imports/bind.cpp
    src/imports/patches.cpp
    src/imports/pe_imports.cpp
    src/report/live.cpp
    src/report/report.cpp)
# What is known about each mod (knowledge/, made by tools/knowledge.py) inside the DLL, as one JSON array.
file(GLOB _knowledge CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/knowledge/*.json")
list(SORT _knowledge)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_knowledge})
set(_bytes "0x5b,")
set(_between "")
foreach(_file IN LISTS _knowledge)
    file(READ "${_file}" _hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _hex "${_hex}")
    string(APPEND _bytes "${_between}${_hex}")
    set(_between "0x2c,")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/knowledge_data.h.new"
    "// Made by CMake from knowledge/*.json.\ninline constexpr unsigned char kKnowledge[] = {${_bytes}0x5d};\n")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/gen/knowledge_data.h.new" "${CMAKE_CURRENT_BINARY_DIR}/gen/knowledge_data.h" COPYONLY)
target_include_directories(greeneye-adapter PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/gen")

option(GREENEYE_TESTS "Build the Windows tests (tests/hooks.sh)" OFF)
if(GREENEYE_TESTS)
    include(tests/hooks.cmake)
    include(tests/record_win.cmake)
    include(tests/e2e.cmake)
endif()
