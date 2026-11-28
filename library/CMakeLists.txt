# Module G - Unified library (dai.lib).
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
    project(dai LANGUAGES CXX VERSION 1.0.0)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    enable_testing()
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
set_target_properties(dai PROPERTIES OUTPUT_NAME dai)

set(DAI_PUBLIC_INCLUDE_DIRS ${DAI_ROOT}/common/include ${CMAKE_CURRENT_SOURCE_DIR}/include)
foreach(module IN LISTS DAI_MODULES)
    list(APPEND DAI_PUBLIC_INCLUDE_DIRS ${DAI_ROOT}/modules/${module}/include)
endforeach()
target_include_directories(dai
    PUBLIC  "$<BUILD_INTERFACE:${DAI_PUBLIC_INCLUDE_DIRS}>" $<INSTALL_INTERFACE:include>
    PRIVATE ${DAI_ROOT}/common/win32/include)
# winmm: timeBeginPeriod (Module E). Everything else is in kernel32.
target_link_libraries(dai PUBLIC dai_common PRIVATE dai_common_win32 winmm)

# The tests link ONLY the unified library (plus header-only test support),
# proving dai.lib is self-contained.
add_executable(UnifiedLibraryTests tests/UnifiedLibraryTests.cpp)
target_link_libraries(UnifiedLibraryTests PRIVATE dai dai_test_support)
add_dependencies(UnifiedLibraryTests TestTarget)
add_test(NAME UnifiedLibraryTests COMMAND UnifiedLibraryTests)

# Example application (also links only dai).
add_executable(MonitorTelemetry examples/MonitorTelemetry.cpp)
target_link_libraries(MonitorTelemetry PRIVATE dai)

# cmake --install <build> --prefix <dir> --config Release
#   <dir>/lib/dai.lib, <dir>/include/dai/... (public headers only; no <windows.h> needed)
install(TARGETS dai ARCHIVE DESTINATION lib)
install(DIRECTORY ${DAI_ROOT}/common/include/ ${CMAKE_CURRENT_SOURCE_DIR}/include/ DESTINATION include)
foreach(module IN LISTS DAI_MODULES)
    install(DIRECTORY ${DAI_ROOT}/modules/${module}/include/ DESTINATION include)
endforeach()
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/README.md DESTINATION .)
