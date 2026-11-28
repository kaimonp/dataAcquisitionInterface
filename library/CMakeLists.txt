# Module G - Unified library (dai.lib) and its installable package.
#
# One static library containing Modules A-F plus the AcquisitionSession facade.
# The sources are collected from the module targets themselves, so the unified
# library always contains exactly the code the module tests verified; the
# modules remain independently buildable and testable.
#
# Builds as part of the root project, or standalone:
#   cmake -S library -B build/library -G "Visual Studio 17 2022" -A x64
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    if(POLICY CMP0141)
        cmake_policy(SET CMP0141 NEW)
    endif()
    include(${CMAKE_CURRENT_LIST_DIR}/../cmake/DaiVersion.cmake)
    project(dai LANGUAGES CXX VERSION ${DAI_VERSION})
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    enable_testing()
elseif(NOT DEFINED DAI_VERSION)
    include(${CMAKE_CURRENT_LIST_DIR}/../cmake/DaiVersion.cmake)
endif()

set(DAI_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
set(DAI_MODULES process memory acquisition interpretation scheduling transport)

if(NOT TARGET dai_common)
    add_subdirectory(${DAI_ROOT}/common ${CMAKE_BINARY_DIR}/common)
endif()
if(NOT TARGET dai_test_support)
    add_subdirectory(${DAI_ROOT}/testing/harness ${CMAKE_BINARY_DIR}/harness)
endif()
foreach(module IN LISTS DAI_MODULES)
    if(NOT TARGET dai_${module})
        add_subdirectory(${DAI_ROOT}/modules/${module} ${CMAKE_BINARY_DIR}/modules/${module})
    endif()
endforeach()

# Collect every .cpp of the compiled modules (Module F is header-only).
set(DAI_UNIFIED_SOURCES)
foreach(module IN ITEMS process memory acquisition interpretation scheduling)
    get_target_property(module_sources dai_${module} SOURCES)
    get_target_property(module_dir dai_${module} SOURCE_DIR)
    foreach(source IN LISTS module_sources)
        if(source MATCHES "\\.cpp$")
            if(NOT IS_ABSOLUTE "${source}")
                set(source "${module_dir}/${source}")
            endif()
            list(APPEND DAI_UNIFIED_SOURCES "${source}")
        endif()
    endforeach()
endforeach()

add_library(dai STATIC
    ${DAI_UNIFIED_SOURCES}
    src/AcquisitionSession.cpp
    include/dai/AcquisitionSession.h
    include/dai/Version.h
    include/dai/dai.h
)
add_library(dai::dai ALIAS dai)
# dai.lib (Release) and daid.lib (Debug) can live side by side in one package.
# Debug information is embedded in the library (/Z7), so consumers get full
# symbols for dai code and there is no separate .pdb to ship or lose.
set_target_properties(dai PROPERTIES OUTPUT_NAME dai DEBUG_POSTFIX d
                      MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")

# Generated dai/BuildConfig.h: records the compiler that built the library so
# an older (incompatible) toolset fails with a clear message, not link errors.
set(DAI_GENERATED_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
configure_file(${DAI_ROOT}/cmake/BuildConfig.h.in ${DAI_GENERATED_INCLUDE_DIR}/dai/BuildConfig.h @ONLY)

set(DAI_PUBLIC_INCLUDE_DIRS ${DAI_ROOT}/common/include ${CMAKE_CURRENT_SOURCE_DIR}/include ${DAI_GENERATED_INCLUDE_DIR})
foreach(module IN LISTS DAI_MODULES)
    list(APPEND DAI_PUBLIC_INCLUDE_DIRS ${DAI_ROOT}/modules/${module}/include)
endforeach()
target_include_directories(dai
    PUBLIC  "$<BUILD_INTERFACE:${DAI_PUBLIC_INCLUDE_DIRS}>" $<INSTALL_INTERFACE:include>
    PRIVATE ${DAI_ROOT}/common/win32/include)
target_compile_features(dai PUBLIC cxx_std_17)
# The project's build settings (dai_common) and private helpers apply inside
# this build only; installed consumers get just headers, C++17 and winmm.
# winmm: timeBeginPeriod (Module E). Everything else is in kernel32.
# (The private Win32 helpers are reached through the PRIVATE include directory above.)
target_link_libraries(dai
    PUBLIC  $<BUILD_INTERFACE:dai_common>
    PRIVATE winmm)

# ------------------------------------------------------------------ public header checks
# Compiled the way an outside consumer compiles: public include directories
# only, none of this project's definitions (no NOMINMAX, UNICODE, ...).
#   - every public header on its own (self-contained),
#   - dai/dai.h after a raw <windows.h> (min/max macros active), ANSI and UNICODE,
#   - dai/dai.h before <windows.h>.
set(DAI_HEADER_CHECK_DIR ${CMAKE_CURRENT_BINARY_DIR}/header_check)
set(DAI_HEADER_CHECK_SOURCES)
foreach(include_dir IN LISTS DAI_PUBLIC_INCLUDE_DIRS)
    file(GLOB_RECURSE headers RELATIVE ${include_dir} CONFIGURE_DEPENDS ${include_dir}/dai/*.h)
    foreach(header IN LISTS headers)
        string(MAKE_C_IDENTIFIER "${header}" header_id)
        set(check_file ${DAI_HEADER_CHECK_DIR}/self_${header_id}.cpp)
        file(CONFIGURE OUTPUT ${check_file} CONTENT "#include \"${header}\"\n#include \"${header}\" // include guard\n")
        list(APPEND DAI_HEADER_CHECK_SOURCES ${check_file})
    endforeach()
endforeach()
file(CONFIGURE OUTPUT ${DAI_HEADER_CHECK_DIR}/windows_first_ansi.cpp
     CONTENT "#include <windows.h>\n#include \"dai/dai.h\"\n")
file(CONFIGURE OUTPUT ${DAI_HEADER_CHECK_DIR}/windows_first_unicode.cpp
     CONTENT "#define UNICODE\n#define _UNICODE\n#include <windows.h>\n#include \"dai/dai.h\"\n")
file(CONFIGURE OUTPUT ${DAI_HEADER_CHECK_DIR}/windows_after.cpp
     CONTENT "#include \"dai/dai.h\"\n#include <windows.h>\n")
list(APPEND DAI_HEADER_CHECK_SOURCES ${DAI_HEADER_CHECK_DIR}/windows_first_ansi.cpp
     ${DAI_HEADER_CHECK_DIR}/windows_first_unicode.cpp ${DAI_HEADER_CHECK_DIR}/windows_after.cpp)

add_library(dai_header_check OBJECT ${DAI_HEADER_CHECK_SOURCES})
target_include_directories(dai_header_check PRIVATE ${DAI_PUBLIC_INCLUDE_DIRS})
target_compile_features(dai_header_check PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(dai_header_check PRIVATE /W4 /permissive- /utf-8 $<$<BOOL:${DAI_WARNINGS_AS_ERRORS}>:/WX>)
endif()

# ------------------------------------------------------------------ tests and example
# The tests link ONLY the unified library (plus header-only test support),
# proving dai.lib is self-contained.
add_executable(UnifiedLibraryTests tests/UnifiedLibraryTests.cpp)
target_link_libraries(UnifiedLibraryTests PRIVATE dai dai_test_support)
add_dependencies(UnifiedLibraryTests TestTarget)
add_test(NAME UnifiedLibraryTests COMMAND UnifiedLibraryTests)

add_executable(MonitorTelemetry examples/MonitorTelemetry.cpp)
target_link_libraries(MonitorTelemetry PRIVATE dai)

# ------------------------------------------------------------------ install / package
# cmake --install <build> --config Release --prefix <dir>   (and again with --config Debug)
#   <dir>/include/dai/...                 public headers only
#   <dir>/lib/dai.lib, <dir>/lib/daid.lib Release (/MD), Debug (/MDd)
#   <dir>/lib/cmake/dai/                  find_package(dai) support
#   <dir>/README.md, BUILDINFO.txt        (LICENSE when the repository has one)
include(CMakePackageConfigHelpers)

install(TARGETS dai EXPORT daiTargets ARCHIVE DESTINATION lib)
install(DIRECTORY ${DAI_ROOT}/common/include/ ${CMAKE_CURRENT_SOURCE_DIR}/include/ ${DAI_GENERATED_INCLUDE_DIR}/
        DESTINATION include)
foreach(module IN LISTS DAI_MODULES)
    install(DIRECTORY ${DAI_ROOT}/modules/${module}/include/ DESTINATION include)
endforeach()

install(EXPORT daiTargets NAMESPACE dai:: DESTINATION lib/cmake/dai FILE daiTargets.cmake)
configure_package_config_file(${DAI_ROOT}/cmake/daiConfig.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/daiConfig.cmake
                              INSTALL_DESTINATION lib/cmake/dai)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/daiConfigVersion.cmake
                                 VERSION ${DAI_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/daiConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/daiConfigVersion.cmake
        DESTINATION lib/cmake/dai)

configure_file(${DAI_ROOT}/cmake/BUILDINFO.txt.in ${CMAKE_CURRENT_BINARY_DIR}/BUILDINFO.txt @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/BUILDINFO.txt DESTINATION .)
install(FILES ${DAI_ROOT}/packaging/README.md DESTINATION .)
if(EXISTS ${DAI_ROOT}/LICENSE)
    install(FILES ${DAI_ROOT}/LICENSE DESTINATION .)
endif()
