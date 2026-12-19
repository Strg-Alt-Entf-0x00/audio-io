# ============================================================================
# Project Metadata
# ============================================================================
cmake_minimum_required(VERSION 3.21)
project(audio-io VERSION 1.1.0 LANGUAGES C CXX)

include(GNUInstallDirs)
include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)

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
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(STATUS "Compiler:       Clang ${CMAKE_CXX_COMPILER_VERSION}")
elseif(MSVC)
    message(STATUS "Compiler:       MSVC ${MSVC_VERSION}")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    message(STATUS "Compiler:       GCC ${CMAKE_CXX_COMPILER_VERSION}")
else()
    message(STATUS "Compiler:       ${CMAKE_CXX_COMPILER_ID}")
endif()
message(STATUS "Codecs:         WAV/RF64, MP3, FLAC/Ogg-FLAC, Ogg-Vorbis (decode + encode), M4A/ADTS/Opus containers")
message(STATUS "Features:       Live Radio Streaming, ICY Demux, Resampling (Kaiser-Sinc), Channel Mix")
message(STATUS "Metadata:       ID3v2 (incl. SYLT), RIFF INFO/BWF, Vorbis comments/PICTURE, iTunes MP4")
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
        $<$<CONFIG:Release>:/O2>     # Optimize for speed
    )
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(
            /MP                         # Multi-processor compilation
            $<$<CONFIG:Release>:/GL>    # Whole program optimization
        )
        add_link_options(
            $<$<CONFIG:Release>:/LTCG>  # Link-time code generation
        )
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    # Linux/macOS with Clang or GCC
    add_compile_options(
        -Wall
        -Wextra
        -Wpedantic
        -Wno-unknown-pragmas
        $<$<CONFIG:Release>:-O3>
    )
endif()

# ============================================================================
# Library Target and Sources
# ============================================================================
option(AUDIO_IO_BUILD_SHARED "Build audio-io as a shared library (OFF = static)" ON)
option(AUDIO_IO_ENABLE_WMF "Enable optional Windows Media Foundation backend (AAC/HE-AAC/WMA)" OFF)

if(AUDIO_IO_BUILD_SHARED)
    set(AUDIO_IO_LIB_TYPE SHARED)
else()
    set(AUDIO_IO_LIB_TYPE STATIC)
endif()

add_library(audio-io ${AUDIO_IO_LIB_TYPE}
    # Public API
    include/audio_io/audio_format.h
    include/audio_io/audio_reader.h
    include/audio_io/audio_writer.h
    include/audio_io/audio_metadata.h
    include/audio_io/flac.h
    include/audio_io/ogg.h
    include/audio_io/vorbis.h
    include/audio_io/containers.h
    include/audio_io/codec_backend.h
    include/audio_io/live_stream.h
    include/audio_io/audio_stream.h
    include/audio_io/audio_transcoder.h
    include/audio_io/expected.h
    include/audio_io/export.h
    src/audio_reader.cpp
    src/audio_writer.cpp
    src/audio_stream.cpp
    src/audio_transcoder.cpp
    src/live_stream.cpp

    # Runtime CPU/SIMD dispatch
    src/common/cpu_features.h
    src/common/cpu_features.cpp
    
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
    
    # Metadata (readers + writers + lyrics utilities)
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
    src/metadata/lyrics_utils.cpp

    # Containers (Ogg, ADTS, ISO-BMFF MP4/M4A, ICY)
    src/container/ogg_container.cpp
    src/container/adts_framer.cpp
    src/container/mp4_container.cpp
    
    # WAV decoder
    src/wave/wave_decoder.h
    src/wave/wave_decoder.cpp

    # FLAC codec
    src/flac/flac_codec.cpp

    # Vorbis I codec (decode + encode)
    src/vorbis/vorbis_mdct.h
    src/vorbis/vorbis_mdct_simd.h
    src/vorbis/vorbis_decoder.cpp
    src/vorbis/vorbis_encoder.cpp
    
    # MP3 codec (encode + decode)
    src/mp3/mpeg_layer3_codec.h
    src/mp3/mpeg_layer3_codec.cpp
    src/mp3/mpeg_layer3_unity.c

    # Optional pluggable codec backend registry
    src/backend/codec_backend_registry.cpp
    src/backend/wmf_backend.cpp
)

option(AUDIO_IO_ENABLE_AVX2 "Build isolated AVX2/FMA kernels when supported" ON)

set(AUDIO_IO_AVX2_OPTIONS "")
set(AUDIO_IO_AVX2_FMA_OPTIONS "")
if(AUDIO_IO_ENABLE_AVX2 AND
   NOT CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64" AND
   (CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x64|X64|x86_64|i.86|x86|X86)$" OR
    CMAKE_VS_PLATFORM_NAME MATCHES "^(Win32|x64)$"))
    if(MSVC)
        check_c_compiler_flag("/arch:AVX2" AUDIO_IO_C_HAS_ARCH_AVX2)
        check_cxx_compiler_flag("/arch:AVX2" AUDIO_IO_CXX_HAS_ARCH_AVX2)
        if(AUDIO_IO_C_HAS_ARCH_AVX2 AND AUDIO_IO_CXX_HAS_ARCH_AVX2)
            set(AUDIO_IO_AVX2_OPTIONS "/arch:AVX2")
            set(AUDIO_IO_AVX2_FMA_OPTIONS "/arch:AVX2")
        endif()
    elseif(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        check_c_compiler_flag("-mavx2" AUDIO_IO_C_HAS_MAVX2)
        check_cxx_compiler_flag("-mavx2" AUDIO_IO_CXX_HAS_MAVX2)
        check_c_compiler_flag("-mfma" AUDIO_IO_C_HAS_MFMA)
        check_cxx_compiler_flag("-mfma" AUDIO_IO_CXX_HAS_MFMA)
        if(AUDIO_IO_C_HAS_MAVX2 AND AUDIO_IO_CXX_HAS_MAVX2)
            set(AUDIO_IO_AVX2_OPTIONS "-mavx2")
        endif()
        if(AUDIO_IO_C_HAS_MAVX2 AND AUDIO_IO_C_HAS_MFMA AND
           AUDIO_IO_CXX_HAS_MAVX2 AND AUDIO_IO_CXX_HAS_MFMA)
            set(AUDIO_IO_AVX2_FMA_OPTIONS "-mavx2;-mfma")
        endif()
    endif()
endif()

if(AUDIO_IO_AVX2_OPTIONS)
    target_sources(audio-io PRIVATE src/resampler/sinc_resampler_avx2.cpp)
    if(AUDIO_IO_AVX2_FMA_OPTIONS)
        set_source_files_properties(src/resampler/sinc_resampler_avx2.cpp
            PROPERTIES COMPILE_OPTIONS "${AUDIO_IO_AVX2_FMA_OPTIONS}")
    else()
        set_source_files_properties(src/resampler/sinc_resampler_avx2.cpp
            PROPERTIES COMPILE_OPTIONS "${AUDIO_IO_AVX2_OPTIONS}")
    endif()
    target_compile_definitions(audio-io PRIVATE AUDIO_IO_HAS_AVX2=1)
    message(STATUS "Resampler AVX2 kernel: enabled in isolated translation unit")
else()
    if(AUDIO_IO_ENABLE_AVX2)
        message(STATUS "Resampler AVX2 kernel: unavailable; runtime dispatch uses Scalar")
    else()
        message(STATUS "Resampler AVX2 kernel: disabled; runtime dispatch uses Scalar")
    endif()
endif()

if(AUDIO_IO_AVX2_FMA_OPTIONS)
    target_sources(audio-io PRIVATE
        src/mp3/simd/mpeg_layer3_simd_avx2_fma.c
        src/flac/flac_simd_avx2.cpp
        src/vorbis/vorbis_mdct_avx2.cpp
    )
    set_source_files_properties(
        src/mp3/simd/mpeg_layer3_simd_avx2_fma.c
        src/flac/flac_simd_avx2.cpp
        src/vorbis/vorbis_mdct_avx2.cpp
        PROPERTIES
            COMPILE_OPTIONS "${AUDIO_IO_AVX2_FMA_OPTIONS}"
            COMPILE_DEFINITIONS AUDIO_IO_HAS_AVX2_FMA=1
    )
    target_compile_definitions(audio-io PRIVATE AUDIO_IO_HAS_AVX2_FMA=1)
    message(STATUS "MP3, FLAC & Vorbis AVX2+FMA kernels: enabled in isolated translation units")
else()
    if(AUDIO_IO_ENABLE_AVX2)
        message(STATUS "MP3, FLAC & Vorbis AVX2+FMA kernels: unavailable; runtime dispatch uses portable fallback")
    else()
        message(STATUS "MP3, FLAC & Vorbis AVX2+FMA kernels: disabled; runtime dispatch uses portable fallback")
    endif()
endif()

option(AUDIO_IO_ENABLE_NEON "Build ARM64 AdvSIMD+FMA (NEON) kernels when supported" ON)
set(AUDIO_IO_NEON_ENABLED OFF)
if(AUDIO_IO_ENABLE_NEON AND
   (CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|AARCH64|aarch64)$" OR
    CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64"))
    set(AUDIO_IO_NEON_ENABLED ON)
    target_sources(audio-io PRIVATE
        src/resampler/sinc_resampler_neon.cpp
        src/mp3/simd/mpeg_layer3_simd_neon.c
        src/flac/flac_simd_neon.cpp
        src/vorbis/vorbis_mdct_neon.cpp
    )
    target_compile_definitions(audio-io PRIVATE AUDIO_IO_HAS_NEON=1)
    message(STATUS "Resampler, MP3, FLAC & Vorbis NEON kernels: enabled (ARM64 AdvSIMD+FMA)")
else()
    if(AUDIO_IO_ENABLE_NEON)
        message(STATUS "ARM64 NEON kernels: not applicable for ${CMAKE_SYSTEM_PROCESSOR}")
    else()
        message(STATUS "ARM64 NEON kernels: disabled; runtime dispatch uses portable fallback")
    endif()
endif()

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
target_compile_features(audio-io PUBLIC cxx_std_20)

# Platform-specific libraries
if(WIN32)
    target_link_libraries(audio-io PRIVATE kernel32)  # CreateFileW, ReadFile, etc.
    if(AUDIO_IO_ENABLE_WMF)
        target_compile_definitions(audio-io PRIVATE AUDIO_IO_ENABLE_WMF=1)
        target_link_libraries(audio-io PRIVATE mfplat mfuuid wmcodecdspuuid ole32)
        message(STATUS "Windows Media Foundation backend: ENABLED")
    endif()
else()
    # Linux/macOS: Use pthread for threading if needed
    find_package(Threads REQUIRED)
    target_link_libraries(audio-io PRIVATE Threads::Threads)
    target_link_libraries(audio-io PRIVATE m)
endif()

# ============================================================================
# Target Configuration
# ============================================================================
if(AUDIO_IO_BUILD_SHARED)
    target_compile_definitions(audio-io PRIVATE AUDIO_IO_BUILDING_DLL)
else()
    target_compile_definitions(audio-io PUBLIC AUDIO_IO_STATIC)
endif()

set_target_properties(audio-io PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# ============================================================================
# Runtime DLL Handling
# ============================================================================
function(audio_io_copy_runtime_dll target)
    if(WIN32 AND AUDIO_IO_BUILD_SHARED)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DAUDIO_IO_SOURCE=$<TARGET_FILE:audio-io>"
                "-DAUDIO_IO_DESTINATION=$<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_NAME:audio-io>"
                -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/cmake/copy_runtime_dll.cmake"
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

if(MSVC AND AUDIO_IO_BUILD_SHARED)
    install(FILES "$<TARGET_PDB_FILE:audio-io>"
        DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT Runtime
        OPTIONAL
    )
endif()

install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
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

# Optional performance benchmarks
option(AUDIO_IO_BUILD_BENCHMARKS "Build audio-io benchmarks" ${PROJECT_IS_TOP_LEVEL})

if(AUDIO_IO_BUILD_BENCHMARKS)
    message(STATUS "Building benchmarks: ENABLED")
    add_subdirectory(benchmarks)
else()
    message(STATUS "Building benchmarks: DISABLED")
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
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "C++20 WAV/RF64, MP3, FLAC, Ogg-Vorbis, and Live Streaming audio I/O library")
    set(CPACK_PACKAGE_CONTACT "Strg-Alt-Entf-0x00")
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    set(CPACK_COMPONENTS_ALL Runtime Development Documentation Tools)
    set(CPACK_GENERATOR "ZIP")
    if(WIN32)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|AARCH64|aarch64)$" OR
           CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64")
            set(CPACK_SYSTEM_NAME "win-arm64")
        elseif(CMAKE_VS_PLATFORM_NAME STREQUAL "Win32" OR
               CMAKE_SIZEOF_VOID_P EQUAL 4 OR
               CMAKE_SYSTEM_PROCESSOR MATCHES "^(i.86|x86|X86)$")
            set(CPACK_SYSTEM_NAME "win-x86")
        else()
            set(CPACK_SYSTEM_NAME "win-x64")
        endif()
    endif()
    include(CPack)
endif()

