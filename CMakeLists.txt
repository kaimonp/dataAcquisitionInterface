cmake_minimum_required(VERSION 3.21)
# Lets targets choose how MSVC stores debug information (dai.lib embeds it).
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
endif()
include(cmake/DaiVersion.cmake) # DAI_VERSION from library/include/dai/Version.h
project(DataAcquisitionInterface LANGUAGES CXX VERSION ${DAI_VERSION})

if(NOT WIN32)
    message(FATAL_ERROR "DataAcquisitionInterface targets Windows only.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "DataAcquisitionInterface targets x64 only. Configure with -A x64.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Put every executable in one folder so tests find TestTarget.exe next to themselves.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

enable_testing()

add_subdirectory(common)
add_subdirectory(testing/harness)
add_subdirectory(modules/process)
add_subdirectory(modules/memory)
add_subdirectory(modules/acquisition)
add_subdirectory(modules/interpretation)
add_subdirectory(modules/scheduling)
add_subdirectory(modules/transport)
add_subdirectory(library)
add_subdirectory(testing/integration)
