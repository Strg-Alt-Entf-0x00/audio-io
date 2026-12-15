cmake_minimum_required(VERSION 3.20)

add_executable(audio-io-cli audio_converter.cpp)
target_link_libraries(audio-io-cli PRIVATE audio-io)
if(MINGW)
    target_link_options(audio-io-cli PRIVATE -municode)
endif()
audio_io_copy_runtime_dll(audio-io-cli)
if(APPLE)
    set_property(TARGET audio-io-cli PROPERTY
        INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
elseif(UNIX)
    set_property(TARGET audio-io-cli PROPERTY
        INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()

add_executable(audio-io-benchmark codec_benchmark.cpp)
target_link_libraries(audio-io-benchmark PRIVATE audio-io)
audio_io_copy_runtime_dll(audio-io-benchmark)

add_executable(audio-io-resampler-inspector resampler_inspector.cpp)
target_link_libraries(audio-io-resampler-inspector PRIVATE audio-io)
audio_io_copy_runtime_dll(audio-io-resampler-inspector)

add_executable(audio-io-mp3-decoder-probe
    mp3_decoder_probe.cpp
    ../src/mp3/mpeg_layer3_unity.c
)
target_include_directories(audio-io-mp3-decoder-probe PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/mp3/include
)

add_executable(audio-io-mp3-decoder-wav-probe
    mp3_decoder_probe_wav.cpp
    ../src/mp3/mpeg_layer3_unity.c
)
target_include_directories(audio-io-mp3-decoder-wav-probe PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/mp3/include
)

if(AUDIO_IO_NEON_ENABLED)
    target_sources(audio-io-mp3-decoder-probe PRIVATE
        ../src/mp3/simd/mpeg_layer3_simd_neon.c
    )
    target_compile_definitions(audio-io-mp3-decoder-probe PRIVATE
        AUDIO_IO_HAS_NEON=1
    )
    target_sources(audio-io-mp3-decoder-wav-probe PRIVATE
        ../src/mp3/simd/mpeg_layer3_simd_neon.c
    )
    target_compile_definitions(audio-io-mp3-decoder-wav-probe PRIVATE
        AUDIO_IO_HAS_NEON=1
    )
endif()

if(UNIX)
    target_link_libraries(audio-io-mp3-decoder-probe PRIVATE m)
    target_link_libraries(audio-io-mp3-decoder-wav-probe PRIVATE m)
endif()

install(TARGETS audio-io-cli
    RUNTIME DESTINATION bin COMPONENT Tools
)
