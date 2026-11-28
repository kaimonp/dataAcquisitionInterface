# Module K - Test Harness.
#   dai_test_support    header-only test library (TestHarness.h, TestTargetLayout.h,
#                       TestStructures.h, TestLayouts.h). Test code only.
#   TestTarget          controlled target process (target/TestTarget.cpp).
#   HarnessSelfTests    verifies TestTarget and TargetSession themselves.
# Builds as part of the root project, or standalone:
#   cmake -S testing/harness -B build/harness -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dai_test_harness LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    enable_testing()
endif()

if(NOT TARGET dai_common)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../common ${CMAKE_BINARY_DIR}/common)
endif()

add_library(dai_test_support INTERFACE)
target_include_directories(dai_test_support INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(dai_test_support INTERFACE dai_common)
target_sources(dai_test_support INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include/dai/testing/TestHarness.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/dai/testing/TestTargetLayout.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/dai/testing/TestStructures.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/dai/testing/TestLayouts.h # needs dai_interpretation
)

# The target uses only the layout and structure headers; it links no module code.
add_executable(TestTarget target/TestTarget.cpp)
target_link_libraries(TestTarget PRIVATE dai_test_support winmm) # winmm: timeBeginPeriod for "live start"

add_executable(HarnessSelfTests tests/HarnessSelfTests.cpp)
target_link_libraries(HarnessSelfTests PRIVATE dai_test_support)
add_dependencies(HarnessSelfTests TestTarget)
add_test(NAME HarnessSelfTests COMMAND HarnessSelfTests)
