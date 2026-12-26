# SPDX-License-Identifier: MIT
# Stand-in Kiln and rehearsal.dll for running real Greeneye mods against the client exe's bytes under Wine (-DGREENEYE_TESTS=ON).
set(root "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(rehearsal SHARED
    ${root}/tests/rehearsal_kiln.cpp
    ${root}/tests/rehearsal_dll.cpp
    ${root}/src/imports/pe_imports.cpp)
add_dependencies(rehearsal greeneye-adapter)

add_executable(rehearsal_kiln_test
    ${root}/tests/rehearsal_kiln_test.cpp
    ${root}/tests/rehearsal_kiln.cpp
    ${root}/src/imports/pe_imports.cpp)

foreach(t rehearsal rehearsal_kiln_test)
    target_include_directories(${t} PRIVATE
        ${root}/src
        ${root}/src/host
        ${root}/sdk/include
        ${root}/tests)
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    target_compile_options(${t} PRIVATE /EHsc /W3)
    set_target_properties(${t} PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()
