# Module B - Memory Region Inspection (dai_memory).
# Builds as part of the root project, or standalone:
#   cmake -S modules/memory -B build/memory -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dai_memory LANGUAGES CXX)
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

add_library(dai_memory STATIC
    include/dai/memory/MemoryTypes.h
    include/dai/memory/Protection.h
    include/dai/memory/RegionInspector.h
    src/Win32Support.h
    src/Protection.cpp
    src/RegionInspector.cpp
)
add_library(dai::memory ALIAS dai_memory)

target_include_directories(dai_memory
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
# No dependency on Module A: functions take a borrowed process handle.
# All Win32 APIs used live in kernel32, which MSVC links by default.
target_link_libraries(dai_memory PUBLIC dai_common PRIVATE dai_common_win32)

add_executable(MemoryModuleTests tests/MemoryModuleTests.cpp)
target_link_libraries(MemoryModuleTests PRIVATE dai_memory dai_test_support)
add_dependencies(MemoryModuleTests TestTarget)

add_test(NAME MemoryModuleTests COMMAND MemoryModuleTests)
