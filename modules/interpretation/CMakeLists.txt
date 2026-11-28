# Module D - Data Interpretation (dai_interpretation).
# Builds as part of the root project, or standalone:
#   cmake -S modules/interpretation -B build/interpretation -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dai_interpretation LANGUAGES CXX)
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

add_library(dai_interpretation STATIC
    include/dai/interpretation/InterpretationTypes.h
    include/dai/interpretation/Primitive.h
    include/dai/interpretation/Value.h
    include/dai/interpretation/StructLayout.h
    include/dai/interpretation/Interpreter.h
    src/Primitive.cpp
    src/Value.cpp
    src/StructLayout.cpp
    src/Interpreter.cpp
)
add_library(dai::interpretation ALIAS dai_interpretation)

target_include_directories(dai_interpretation PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# Pure computation: no Windows API, no dependency on Modules A-C.
target_link_libraries(dai_interpretation PUBLIC dai_common)

# Unit tests need no target process (TestStructures.h provides the inputs).
add_executable(InterpretationModuleTests tests/InterpretationModuleTests.cpp)
target_link_libraries(InterpretationModuleTests PRIVATE dai_interpretation dai_test_support)

add_test(NAME InterpretationModuleTests COMMAND InterpretationModuleTests)
