# SPDX-License-Identifier: MIT
# Controller input capture tests (LANE-3C-PAD), built like the mod and run under Wine (tests/pad.sh, -DGREENEYE_TESTS=ON).
set(root "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(pad_test
    ${root}/tests/pad_test.cpp
    ${root}/src/input/keys.cpp
    ${root}/src/input/pad.cpp
    ${root}/src/input/state.cpp
    ${root}/src/input/window.cpp
    ${root}/src/imports/bind.cpp
    ${root}/src/imports/patches.cpp
    ${root}/src/imports/pe_imports.cpp
    ${root}/src/kiln/callgraph.cpp
    ${root}/src/kiln/module_start.cpp
    ${root}/src/kiln/names.cpp
    ${root}/src/kiln/place.cpp
    ${root}/src/kiln/same_code.cpp
    ${root}/src/record.cpp)
target_link_libraries(pad_test PRIVATE user32)
add_dependencies(pad_test greeneye-adapter)

add_library(pad_xinput SHARED ${root}/tests/pad_xinput_dll.cpp ${root}/tests/pad_xinput.def)
set_target_properties(pad_xinput PROPERTIES OUTPUT_NAME "xinput1_4")

add_library(pad_winmm SHARED ${root}/tests/pad_winmm_dll.cpp ${root}/tests/pad_winmm.def)

add_library(pad_mod_a SHARED ${root}/tests/pad_mod.cpp)
target_compile_definitions(pad_mod_a PRIVATE PAD_MOD_TAG=1 PAD_MOD_FILTER=0x1000)

add_library(pad_mod_b SHARED ${root}/tests/pad_mod.cpp)
target_compile_definitions(pad_mod_b PRIVATE PAD_MOD_TAG=2 PAD_MOD_FILTER=0x4000)

add_library(pad_mod_c SHARED ${root}/tests/pad_mod.cpp)
target_compile_definitions(pad_mod_c PRIVATE PAD_MOD_TAG=3 PAD_MOD_FILTER=0x0001)

add_library(pad_mod_v2 SHARED ${root}/tests/pad_mod.cpp)
target_compile_definitions(pad_mod_v2 PRIVATE PAD_MOD_TAG=20 PAD_MOD_FILTER=0x8000)

add_library(pad_mod_decline SHARED ${root}/tests/pad_mod.cpp)
target_compile_definitions(pad_mod_decline PRIVATE PAD_MOD_TAG=30 PAD_MOD_DECLINE=1)

add_library(pad_mod_drop SHARED ${root}/tests/pad_mod.cpp)
target_compile_definitions(pad_mod_drop PRIVATE PAD_MOD_TAG=40 PAD_MOD_DROP=1)

foreach(t pad_test pad_xinput pad_winmm pad_mod_a pad_mod_b pad_mod_c pad_mod_v2 pad_mod_decline pad_mod_drop)
    target_include_directories(${t} PRIVATE ${root}/src ${root}/src/host ${root}/sdk/include)
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    target_compile_options(${t} PRIVATE /EHsc /Zi /clang:-fsanitize=undefined /clang:-fsanitize-trap=undefined
        /clang:-fno-sanitize=function)
    target_link_options(${t} PRIVATE /DEBUG)
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()
