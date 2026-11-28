# dai consumer check - an independent application that uses ONLY an installed
# or downloaded dai package, through find_package. Nothing from the dai
# repository's build (targets, definitions, settings) is used.
#
#   cmake -S packaging/consumer-check -B <dir> -G "Visual Studio 17 2022" -A x64 -DCMAKE_PREFIX_PATH=<dai package>
#   cmake --build <dir> --config Release        (and/or Debug)
#   <dir>\Release\dai_consumer_check.exe        exit code 0 = PASS
cmake_minimum_required(VERSION 3.21)
project(dai_consumer_check LANGUAGES CXX)

find_package(dai 1.0 CONFIG REQUIRED)
message(STATUS "Using dai ${dai_VERSION} from ${dai_DIR}")

add_executable(dai_consumer_check main.cpp)
target_link_libraries(dai_consumer_check PRIVATE dai::dai)
# The application checks it got the version that find_package reported.
target_compile_definitions(dai_consumer_check PRIVATE EXPECTED_DAI_VERSION="${dai_VERSION}")
if(MSVC)
    target_compile_options(dai_consumer_check PRIVATE /W4 /permissive-)
endif()
