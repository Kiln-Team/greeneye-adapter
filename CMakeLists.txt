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
    src/chat/lines.cpp
    src/host/hot.cpp
    src/input/keys.cpp
    src/input/pad.cpp
    src/input/state.cpp
    src/input/window.cpp
    src/kiln/callgraph.cpp
    src/kiln/module_start.cpp
    src/kiln/names.cpp
    src/kiln/place.cpp
    src/kiln/same_code.cpp
    src/kiln/uses.cpp
    NATIVE_JSON "${CMAKE_CURRENT_SOURCE_DIR}/native.json")
# Into the mod folder too: the icon Kiln shows, and the licenses of what is in the DLL.
foreach(_file mod-icon.png LICENSE THIRD-PARTY-NOTICES.txt)
    configure_file("${_file}" "${CMAKE_BINARY_DIR}/mod/greeneye-adapter/${_file}" COPYONLY)
endforeach()
target_include_directories(greeneye-adapter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/host"      # <greeneye/greeneye.h>, <greeneye/jumppatch.h>
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")  # nlohmann/json.hpp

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
    foreach(_part uses keys pad lines rehearsal)
        include(tests/${_part}.cmake OPTIONAL)
    endforeach()
    # uses_test compiles the real import binder, including its keyboard and window hooks.
    if(TARGET uses_test)
        target_sources(uses_test PRIVATE src/input/keys.cpp src/input/state.cpp src/input/window.cpp)
        target_link_libraries(uses_test PRIVATE user32)
    endif()
endif()
