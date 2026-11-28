# Module C - Memory Acquisition (dai_acquisition).
# Builds as part of the root project, or standalone:
#   cmake -S modules/acquisition -B build/acquisition -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dai_acquisition LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    enable_testing()
endif()

if(NOT TARGET dai_common)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../common ${CMAKE_BINARY_DIR}/common)
endif()
if(NOT TARGET dai_test_support)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../testing/harness ${CMAKE_BINARY_DIR}/harness)
endif()

add_library(dai_acquisition STATIC
    include/dai/acquisition/AcquisitionTypes.h
    include/dai/acquisition/MemoryReader.h
    src/Win32Support.h
    src/MemoryReader.cpp
)
add_library(dai::acquisition ALIAS dai_acquisition)

target_include_directories(dai_acquisition
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
# No dependency on Modules A or B: the reader takes a borrowed process handle.
# All Win32 APIs used live in kernel32, which MSVC links by default.
target_link_libraries(dai_acquisition PUBLIC dai_common PRIVATE dai_common_win32)

add_executable(AcquisitionModuleTests tests/AcquisitionModuleTests.cpp)
target_link_libraries(AcquisitionModuleTests PRIVATE dai_acquisition dai_test_support)
add_dependencies(AcquisitionModuleTests TestTarget)

add_test(NAME AcquisitionModuleTests COMMAND AcquisitionModuleTests)
