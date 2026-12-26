# SPDX-License-Identifier: MIT
# The whole adapter with a stand-in game, Kiln and mod, run under Wine (tests/e2e.sh, -DGREENEYE_TESTS=ON).
set(root "${CMAKE_CURRENT_SOURCE_DIR}")
add_executable(e2e_test ${root}/tests/e2e_test.cpp)
add_dependencies(e2e_test greeneye-adapter)
add_library(e2e_mod SHARED ${root}/tests/e2e_mod.cpp)
add_library(e2e_crash SHARED ${root}/tests/e2e_mod.cpp)
target_compile_definitions(e2e_crash PRIVATE E2E_CRASH)
add_library(e2e_fail SHARED ${root}/tests/e2e_mod.cpp)
target_compile_definitions(e2e_fail PRIVATE E2E_FAIL)
add_library(lab_reload SHARED ${root}/tests/lab_reload.cpp)  # the server lab only: a native mod Kiln reloads beside ours
foreach(t e2e_test e2e_mod e2e_crash e2e_fail lab_reload)
    target_include_directories(${t} PRIVATE ${root}/src/host ${root}/sdk/include)
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    target_compile_options(${t} PRIVATE /EHsc /W3)
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()
