cmake_minimum_required(VERSION 3.20)
project(mpeg_layer3 VERSION 0.1.0 LANGUAGES C CXX)

include(GNUInstallDirs)
option(MPEG_LAYER3_ENABLE_ASAN "Enable AddressSanitizer for corpus tests" OFF)

# ---------------------------------------------------------------
# Language standard
# ---------------------------------------------------------------
set(CMAKE_C_STANDARD   11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED   ON)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------
# Build type default
# ---------------------------------------------------------------
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------
# Compiler flags
# ---------------------------------------------------------------
if(MSVC)
    add_compile_options(
        /W4          # high warning level
        /WX          # warnings as errors
        /arch:SSE2   # baseline SIMD (runtime dispatch handles AVX2)
        /fp:fast     # fast floating-point
    )
    add_compile_options("$<$<CONFIG:Release>:/O2;/GL>")   # full optimisation + LTO via /GL
    add_link_options("$<$<CONFIG:Release>:/LTCG>")
else()
    add_compile_options(
        -Wall -Wextra -Werror
        -msse2       # baseline; AVX2 only in the avx2_fma kernel
        -ffast-math
    )
    add_compile_options("$<$<CONFIG:Release>:-O3>")
endif()

# ---------------------------------------------------------------
# Main library target (header-only, static linkage)
# The library consists entirely of static-inline headers.
# A thin .c file just #includes the public header so CMake has
# at least one translation unit to compile.
# ---------------------------------------------------------------
add_library(mpeg_layer3 STATIC
    src/mpeg_layer3_unity.c   # thin unity stub — see that file
)

target_include_directories(mpeg_layer3
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE src
)

set_target_properties(mpeg_layer3 PROPERTIES
    EXPORT_NAME mpeg_layer3
    PUBLIC_HEADER include/mpeg_layer3.h
)

# LTO / IPO — mandatory per spec section 3a
# "many small, clearly named files" == identical machine code to one big file
set_property(TARGET mpeg_layer3 PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)

# ---------------------------------------------------------------
# Tests
# ---------------------------------------------------------------
enable_testing()
add_subdirectory(tests)

add_executable(minimp3_decode tools/minimp3_decode.c)
if(MSVC)
    target_compile_options(minimp3_decode PRIVATE /WX- /wd4244 /wd4996)
endif()

install(TARGETS mpeg_layer3
    EXPORT mpeg_layer3Targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT mpeg_layer3Targets
    FILE mpeg_layer3Targets.cmake
    NAMESPACE mpeg_layer3::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mpeg_layer3
)
install(FILES NOTICE.md UNLICENSE
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/mpeg_layer3
)

# ---------------------------------------------------------------
# Table-generation helper (Python script, not a CMake target)
# Run manually: python tools/gen_tables/gen_tables.py
# ---------------------------------------------------------------
message(STATUS "To regenerate tables: python tools/gen_tables/gen_tables.py")
