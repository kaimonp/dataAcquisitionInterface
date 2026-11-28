# Module A - Process Management (dai_process).
# Builds as part of the root project, or standalone:
#   cmake -S modules/process -B build/process -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dai_process LANGUAGES CXX)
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

add_library(dai_process STATIC
    include/dai/process/ProcessTypes.h
    include/dai/process/UniqueHandle.h
    include/dai/process/ProcessEnumerator.h
    include/dai/process/ProcessQuery.h
    include/dai/process/ProcessConnection.h
    src/Win32Support.h
    src/UniqueHandle.cpp
    src/ProcessEnumerator.cpp
    src/ProcessQuery.cpp
    src/ProcessConnection.cpp
)
add_library(dai::process ALIAS dai_process)

target_include_directories(dai_process
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
# All Win32 APIs used live in kernel32, which MSVC links by default.
target_link_libraries(dai_process PUBLIC dai_common PRIVATE dai_common_win32)

add_executable(ProcessModuleTests tests/ProcessModuleTests.cpp)
target_link_libraries(ProcessModuleTests PRIVATE dai_process)
add_dependencies(ProcessModuleTests TestTarget)

add_test(NAME ProcessModuleTests COMMAND ProcessModuleTests)
