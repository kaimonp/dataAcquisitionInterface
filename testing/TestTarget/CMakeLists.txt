# TestTarget.exe: controlled process used by every module's tests.
# dai_test_target_layout: header describing the memory layout TestTarget builds
# in --serve mode, shared with the tests as their expected results.
cmake_minimum_required(VERSION 3.21)

if(NOT TARGET dai_common)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../common ${CMAKE_CURRENT_BINARY_DIR}/common)
endif()

add_library(dai_test_target_layout INTERFACE)
target_include_directories(dai_test_target_layout INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(TestTarget TestTarget.cpp include/dai/testing/TestTargetLayout.h)
target_link_libraries(TestTarget PRIVATE dai_common dai_test_target_layout) # Build settings only; no module code.
