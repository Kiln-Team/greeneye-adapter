# SPDX-License-Identifier: MIT
# The record side's test on real Windows calls, run under Wine (tests/record_win.sh, -DGREENEYE_TESTS=ON).
set(root "${CMAKE_CURRENT_SOURCE_DIR}")
add_executable(record_win_test ${root}/tests/record_win_test.cpp ${root}/src/record.cpp ${root}/src/imports/bind.cpp
    ${root}/src/imports/patches.cpp ${root}/src/imports/pe_imports.cpp ${root}/src/input/keys.cpp
    ${root}/src/input/state.cpp ${root}/src/input/window.cpp ${root}/src/kiln/names.cpp ${root}/src/report/live.cpp
    ${root}/src/report/report.cpp)
target_include_directories(record_win_test PRIVATE ${root}/src ${root}/src/host ${root}/sdk/include
    "${CMAKE_CURRENT_BINARY_DIR}/gen")  # knowledge_data.h
target_link_libraries(record_win_test PRIVATE user32)
add_library(record_win_dll SHARED ${root}/tests/record_win_dll.cpp)
target_link_libraries(record_win_dll PRIVATE user32)
foreach(t record_win_test record_win_dll)
    target_compile_features(${t} PRIVATE cxx_std_20)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    target_compile_options(${t} PRIVATE /EHsc /W3)
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()
