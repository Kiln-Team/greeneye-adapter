# SPDX-License-Identifier: MIT
# Input filtering tests (asked keys, window procedures, message hooks) under Wine (tests/keys.sh, -DGREENEYE_TESTS=ON).
set(root "${CMAKE_CURRENT_SOURCE_DIR}")
add_executable(keys_test ${root}/tests/keys_test.cpp ${root}/src/record.cpp ${root}/src/imports/bind.cpp
    ${root}/src/imports/patches.cpp ${root}/src/imports/pe_imports.cpp ${root}/src/input/keys.cpp
    ${root}/src/input/state.cpp ${root}/src/input/window.cpp)
target_include_directories(keys_test PRIVATE ${root}/src ${root}/src/host ${root}/sdk/include)
target_link_libraries(keys_test PRIVATE user32)

# Four separate DLL copies of the stand-in mod: mod A, mod B, mod A's reloaded generation, and an unwatched mod (64).
foreach(m keys_mod_a keys_mod_b keys_mod_c keys_mod_d)
    add_library(${m} SHARED ${root}/tests/keys_mod.cpp)
    target_link_libraries(${m} PRIVATE user32)
endforeach()

foreach(t keys_test keys_mod_a keys_mod_b keys_mod_c keys_mod_d)
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    target_compile_options(${t} PRIVATE /EHsc /W3 /Zi /clang:-fsanitize=undefined /clang:-fsanitize-trap=undefined
        /clang:-fno-sanitize=function)
    target_link_options(${t} PRIVATE /DEBUG)
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()
