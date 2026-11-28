# dai_common: header-only shared types (Result<T>, Error) plus the Windows and
# compiler settings every DAI target uses. Linking it is the only cross-module
# dependency a module has.
cmake_minimum_required(VERSION 3.21)

add_library(dai_common INTERFACE)
add_library(dai::common ALIAS dai_common)

target_include_directories(dai_common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(dai_common INTERFACE cxx_std_17)

target_compile_definitions(dai_common INTERFACE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00        # Windows 10
    NTDDI_VERSION=0x0A000004   # Windows 10 1709 (needed for IsWow64Process2)
)

option(DAI_WARNINGS_AS_ERRORS "Treat compiler warnings as errors (CI turns this on)" OFF)

if(MSVC)
    target_compile_options(dai_common INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus)
    if(DAI_WARNINGS_AS_ERRORS)
        target_compile_options(dai_common INTERFACE /WX)
    endif()
endif()

# dai_common_win32: Win32 error helpers shared privately by Modules A-C
# (SystemError.h). Implementation detail; not part of the public API.
add_library(dai_common_win32 INTERFACE)
target_include_directories(dai_common_win32 INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/win32/include)
target_link_libraries(dai_common_win32 INTERFACE dai_common)
