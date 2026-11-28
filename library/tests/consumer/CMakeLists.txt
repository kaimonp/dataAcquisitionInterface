# Package smoke test: an out-of-tree project that uses ONLY an installed dai
# package (include/ + lib/dai.lib) - no targets, definitions or settings from
# this repository. Run by CI after `cmake --install`.
#
#   cmake -S library/tests/consumer -B <dir> -G "Visual Studio 17 2022" -A x64 -DDAI_PREFIX=<install prefix>
#   cmake --build <dir> --config Release
#   <dir>\Release\consumer.exe        (exit code 0 = pass)
cmake_minimum_required(VERSION 3.21)
project(dai_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(DAI_PREFIX "" CACHE PATH "dai install prefix")
if(NOT EXISTS "${DAI_PREFIX}/lib/dai.lib")
    message(FATAL_ERROR "DAI_PREFIX must point to a dai install (missing ${DAI_PREFIX}/lib/dai.lib)")
endif()

add_executable(consumer main.cpp)
target_include_directories(consumer PRIVATE ${DAI_PREFIX}/include)
target_link_libraries(consumer PRIVATE ${DAI_PREFIX}/lib/dai.lib winmm)
