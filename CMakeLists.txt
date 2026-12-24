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
    src/host/hot.cpp
    NATIVE_JSON "${CMAKE_CURRENT_SOURCE_DIR}/native.json")
target_include_directories(greeneye-adapter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/host"      # <greeneye/greeneye.h>, <greeneye/jumppatch.h>
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include")  # nlohmann/json.hpp

# Development only, until Kiln has "hosts" (R1): takes Greeneye Loader's claim in phase early, so that kiln-greeneye leaves
# the mods to the adapter.
kiln_plugin(greeneye-adapter-claim dev/claim/claim.cpp NATIVE_JSON "${CMAKE_CURRENT_SOURCE_DIR}/dev/claim/native.json")
