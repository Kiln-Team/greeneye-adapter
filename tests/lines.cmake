# SPDX-License-Identifier: MIT
# Hidden chat lines (src/chat/lines.* + hot::ModOfAddress) under Wine with stand-in Kiln services and stand-in mod DLLs
# (tests/lines.sh, -DGREENEYE_TESTS=ON). UBSan in trap mode matches tests/hooks.cmake.
set(root "${CMAKE_CURRENT_SOURCE_DIR}")
add_executable(lines_test
    ${root}/tests/lines_test.cpp
    ${root}/src/chat/lines.cpp
    ${root}/src/host/hot.cpp
    ${root}/src/kiln/callgraph.cpp
    ${root}/src/kiln/module_start.cpp
    ${root}/src/kiln/names.cpp
    ${root}/src/kiln/place.cpp
    ${root}/src/kiln/same_code.cpp
    ${root}/src/record.cpp)
target_compile_definitions(lines_test PRIVATE GREENEYE_LINES_TEST)
add_library(lines_mod SHARED ${root}/tests/lines_mod.cpp)
add_library(lines_mod2 SHARED ${root}/tests/lines_mod.cpp)
target_compile_definitions(lines_mod2 PRIVATE LINES_MOD_GEN2=1)
foreach(t lines_test lines_mod lines_mod2)
    target_include_directories(${t} PRIVATE ${root}/src ${root}/src/host ${root}/sdk/include)
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    target_compile_options(${t} PRIVATE /EHsc /W3 /Zi /clang:-fsanitize=undefined /clang:-fsanitize-trap=undefined
        /clang:-fno-sanitize=function)
    target_link_options(${t} PRIVATE /DEBUG)
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()
