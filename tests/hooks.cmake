# SPDX-License-Identifier: MIT
# hot.cpp's tests, built like the mod and run under Wine (tests/hooks.sh, -DGREENEYE_TESTS=ON). UBSan in trap mode: clang-cl
# has no Windows sanitizer runtimes here.
set(root "${CMAKE_CURRENT_SOURCE_DIR}")
add_library(hooks_parts OBJECT
    ${root}/src/kiln/callgraph.cpp ${root}/src/kiln/module_start.cpp ${root}/src/kiln/names.cpp ${root}/src/kiln/place.cpp
    ${root}/src/kiln/same_code.cpp ${root}/src/record.cpp)
add_executable(hooks_hot_test ${root}/tests/hooks_hot_test.cpp $<TARGET_OBJECTS:hooks_parts>)
add_executable(hooks_retire_test ${root}/tests/hooks_retire_test.cpp $<TARGET_OBJECTS:hooks_parts>)
add_library(hooks_test_dll SHARED ${root}/tests/hooks_test_dll.cpp)
add_library(hooks_test_dll2 SHARED ${root}/tests/hooks_test_dll.cpp)
foreach(t hooks_parts hooks_hot_test hooks_retire_test hooks_test_dll hooks_test_dll2)
    target_include_directories(${t} PRIVATE ${root}/src ${root}/src/host ${root}/sdk/include)
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    target_compile_options(${t} PRIVATE /EHsc /Zi /clang:-fsanitize=undefined /clang:-fsanitize-trap=undefined
        /clang:-fno-sanitize=function)  # it reads a signature before every called pointer: thunks have none
    if(NOT t STREQUAL "hooks_parts")
        target_link_options(${t} PRIVATE /DEBUG)  # names for the address of a crash
    endif()
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()
