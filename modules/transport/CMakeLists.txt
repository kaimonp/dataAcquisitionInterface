# Module F - Data Transport (dai_transport).
# Header-only: SnapshotChannel<T> and Snapshot<T> are templates over the payload type.
# Builds as part of the root project, or standalone:
#   cmake -S modules/transport -B build/transport -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dai_transport LANGUAGES CXX)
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

add_library(dai_transport INTERFACE)
add_library(dai::transport ALIAS dai_transport)
target_include_directories(dai_transport INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_sources(dai_transport INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include/dai/transport/Snapshot.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/dai/transport/SnapshotChannel.h
)
# No dependency on Modules A-E or on the Windows API.
target_link_libraries(dai_transport INTERFACE dai_common)

add_executable(TransportModuleTests tests/TransportModuleTests.cpp)
target_link_libraries(TransportModuleTests PRIVATE dai_transport dai_test_support)

add_test(NAME TransportModuleTests COMMAND TransportModuleTests)
