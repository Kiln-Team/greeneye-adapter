# SPDX-License-Identifier: MIT
# Used-function binding (src/kiln/uses.*) and report output under Wine (tests/uses.sh, -DGREENEYE_TESTS=ON).
set(root "${CMAKE_CURRENT_SOURCE_DIR}")
add_executable(uses_test
    ${root}/tests/uses_test.cpp
    ${root}/src/kiln/uses.cpp
    ${root}/src/kiln/names.cpp
    ${root}/src/record.cpp
    ${root}/src/imports/bind.cpp
    ${root}/src/imports/patches.cpp
    ${root}/src/imports/pe_imports.cpp
    ${root}/src/report/live.cpp
    ${root}/src/report/report.cpp)
target_include_directories(uses_test PRIVATE
    ${root}/src ${root}/src/host ${root}/sdk/include "${CMAKE_CURRENT_BINARY_DIR}/gen")
target_compile_features(uses_test PRIVATE cxx_std_20)
target_compile_definitions(uses_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_definitions(uses_test PRIVATE GREENEYE_USES_TEST)
target_compile_options(uses_test PRIVATE /EHsc /W3)
set_target_properties(uses_test PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
