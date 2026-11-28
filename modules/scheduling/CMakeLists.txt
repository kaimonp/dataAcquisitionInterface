# Module E - Acquisition Scheduling (dai_scheduling).
# Builds as part of the root project, or standalone:
#   cmake -S modules/scheduling -B build/scheduling -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dai_scheduling LANGUAGES CXX)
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

add_library(dai_scheduling STATIC
    include/dai/scheduling/Cancellation.h
    include/dai/scheduling/ExclusionGroup.h
    include/dai/scheduling/PeriodicTask.h
    include/dai/scheduling/SchedulePlanner.h
    include/dai/scheduling/SchedulingTypes.h
    src/Cancellation.cpp
    src/PeriodicTask.cpp
    src/SchedulePlanner.cpp
)
add_library(dai::scheduling ALIAS dai_scheduling)

target_include_directories(dai_scheduling PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# No dependency on Modules A-D: tasks are arbitrary functions.
# winmm: timeBeginPeriod for TaskConfig::highResolutionTimer.
target_link_libraries(dai_scheduling PUBLIC dai_common PRIVATE winmm)

add_executable(SchedulingModuleTests tests/SchedulingModuleTests.cpp)
target_link_libraries(SchedulingModuleTests PRIVATE dai_scheduling dai_test_support)

add_test(NAME SchedulingModuleTests COMMAND SchedulingModuleTests)
