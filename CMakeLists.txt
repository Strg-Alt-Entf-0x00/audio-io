# ============================================================================
# Project Metadata
# ============================================================================
cmake_minimum_required(VERSION 3.21)
project(audio-io VERSION 1.0.0 LANGUAGES C CXX)

include(GNUInstallDirs)

# ============================================================================
# Language Standard
# ============================================================================
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ============================================================================
# Configuration Summary
# ============================================================================
message(STATUS "")
message(STATUS "========================================")
message(STATUS "audio-io Configuration")
message(STATUS "========================================")
message(STATUS "Version:        ${PROJECT_VERSION}")
message(STATUS "Build Type:     ${CMAKE_BUILD_TYPE}")
message(STATUS "C++ Standard:   C++${CMAKE_CXX_STANDARD}")
message(STATUS "Platform:       ${CMAKE_SYSTEM_NAME}")
if(MSVC)
    message(STATUS "Compiler:       MSVC ${MSVC_VERSION}")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(STATUS "Compiler:       Clang ${CMAKE_CXX_COMPILER_VERSION}")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    message(STATUS "Compiler:       GCC ${CMAKE_CXX_COMPILER_VERSION}")
else()
    message(STATUS "Compiler:       ${CMAKE_CXX_COMPILER_ID}")
endif()
message(STATUS "Codecs:         WAV, MP3, FLAC/Ogg-FLAC (decode + encode)")
message(STATUS "Features:       Resampling (Kaiser-Sinc), Channel Mix")
message(STATUS "Metadata:       ID3v2 (MP3), RIFF INFO (WAV), Vorbis comments/PICTURE (FLAC)")
message(STATUS "========================================")
message(STATUS "")

# ============================================================================
# Compiler and Linker Options
# ============================================================================
if(MSVC)
    # Windows/MSVC
    add_compile_options(
        /W4                     # Warning level 4
        /permissive-            # Standards conformance
        /Zc:__cplusplus         # Correct __cplusplus macro
        /utf-8                  # UTF-8 source files
        /MP                     # Multi-processor compilation
        $<$<CONFIG:Release>:/O2>     # Optimize for speed
        $<$<CONFIG:Release>:/GL>     # Whole program optimization
    )
    add_link_options(
        $<$<CONFIG:Release>:/LTCG>   # Link-time code generation
    )
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    # Linux/macOS with Clang or GCC
    add_compile_options(
        -Wall
        -Wextra
        -Wpedantic
        -Wno-unknown-pragmas
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-march=native>
    )
endif()

# ============================================================================
# Library Target and Sources
# ============================================================================
add_library(audio-io SHARED
    # Public API
    include/audio_io/audio_format.h
    include/audio_io/audio_reader.h
    include/audio_io/audio_writer.h
    include/audio_io/audio_metadata.h
    include/audio_io/flac.h
    include/audio_io/audio_stream.h
    include/audio_io/expected.h
    include/audio_io/export.h
    src/audio_reader.cpp
    src/audio_writer.cpp
    src/audio_stream.cpp
    
    # Platform-independent I/O
    src/io/file_reader.h
    src/io/file_reader.cpp
    src/io/file_writer.h
    src/io/file_writer.cpp
    src/io/std_file_reader.h
    src/io/std_file_reader.cpp
    src/io/std_file_writer.h
    src/io/std_file_writer.cpp
    
    # Core DSP
    src/resampler/sinc_resampler.h
    src/resampler/sinc_resampler.cpp
    
    # Metadata (readers + writers)
    src/metadata/id3v2_reader.h
    src/metadata/id3v2_reader.cpp
    src/metadata/id3v2_writer.h
    src/metadata/id3v2_writer.cpp
    src/metadata/riff_metadata_reader.h
    src/metadata/riff_metadata_reader.cpp
    src/metadata/riff_info_writer.h
    src/metadata/riff_info_writer.cpp
    src/metadata/flac_metadata_adapter.h
    src/metadata/flac_metadata_adapter.cpp
    
    # WAV decoder
    src/wave/wave_decoder.h
    src/wave/wave_decoder.cpp

    # FLAC codec
    src/flac/flac_codec.cpp
    
    # MP3 codec (encode + decode)
    src/mp3/mpeg_layer3_codec.h
    src/mp3/mpeg_layer3_codec.cpp
    src/mp3/mpeg_layer3_unity.c
)

# ============================================================================
# Platform-Specific Sources and Dependencies
# ============================================================================
if(WIN32)
    target_sources(audio-io PRIVATE
        src/io/win32_file_reader.h
        src/io/win32_file_reader.cpp
        src/io/win32_file_writer.h
        src/io/win32_file_writer.cpp
    )
endif()

target_include_directories(audio-io
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/mp3/include
)

# Platform-specific libraries
if(WIN32)
    target_link_libraries(audio-io PRIVATE kernel32)  # CreateFileW, ReadFile, etc.
else()
    # Linux/macOS: Use pthread for threading if needed
    find_package(Threads)
    if(Threads_FOUND)
        target_link_libraries(audio-io PRIVATE Threads::Threads)
    endif()
endif()

# ============================================================================
# Target Configuration
# ============================================================================
target_compile_definitions(audio-io
    PRIVATE
        AUDIO_IO_BUILDING_DLL
)

# ============================================================================
# Runtime DLL Handling
# ============================================================================
function(audio_io_copy_runtime_dll target)
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:audio-io>
                $<TARGET_FILE_DIR:${target}>
        )
    endif()
endfunction()

# ============================================================================
# Installation Rules
# ============================================================================
install(TARGETS audio-io
    EXPORT audio-io-targets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Runtime
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT Runtime NAMELINK_COMPONENT Development
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT Development
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    COMPONENT Development
)

if(MSVC)
    install(FILES "$<TARGET_PDB_FILE:audio-io>"
        DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT Runtime
        OPTIONAL
    )
endif()

install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/audio-io"
    COMPONENT Documentation
)

# ============================================================================
# CMake Package Configuration
# ============================================================================
install(EXPORT audio-io-targets
    FILE audio-io-targets.cmake
    NAMESPACE audio-io::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/audio-io
    COMPONENT Development
)

include(CMakePackageConfigHelpers)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/audio-io-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/audio-io-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/audio-io
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/audio-io-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/audio-io-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/audio-io-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/audio-io
    COMPONENT Development
)

# ============================================================================
# Optional Build Components
# ============================================================================
option(AUDIO_IO_BUILD_TESTS "Build audio-io tests" ${PROJECT_IS_TOP_LEVEL})

if(AUDIO_IO_BUILD_TESTS)
    message(STATUS "Building tests: ENABLED")
    enable_testing()
    add_subdirectory(tests)
else()
    message(STATUS "Building tests: DISABLED (not top-level project)")
endif()

# Optional: Build CLI tools (auto-disabled when used as subdirectory/FetchContent)
option(AUDIO_IO_BUILD_TOOLS "Build audio-io CLI tools" ${PROJECT_IS_TOP_LEVEL})

if(AUDIO_IO_BUILD_TOOLS)
    message(STATUS "Building tools: ENABLED")
    add_subdirectory(tools)
else()
    message(STATUS "Building tools: DISABLED (not top-level project)")
endif()

# Optional: Build usage examples
option(AUDIO_IO_BUILD_EXAMPLES "Build audio-io examples" ${PROJECT_IS_TOP_LEVEL})

if(AUDIO_IO_BUILD_EXAMPLES)
    message(STATUS "Building examples: ENABLED")
    add_subdirectory(examples)
else()
    message(STATUS "Building examples: DISABLED (not top-level project)")
endif()

# ============================================================================
# ZIP Package Configuration
# ============================================================================
if(PROJECT_IS_TOP_LEVEL)
    set(CPACK_PACKAGE_NAME "audio-io")
    set(CPACK_PACKAGE_VENDOR "Strg-Alt-Entf-0x00")
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "C++20 WAV, MP3, and FLAC audio I/O library")
    set(CPACK_PACKAGE_CONTACT "Strg-Alt-Entf-0x00")
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    set(CPACK_COMPONENTS_ALL Runtime Development Documentation Tools)
    set(CPACK_GENERATOR "ZIP")
    include(CPack)
endif()

