cmake_minimum_required(VERSION 3.20)

# WAV decoder test
add_executable(audio-io-test
    test_wave_decoder.cpp
)

# MP3 encoder test
add_executable(audio-io-mp3-test
    test_mp3_encoder.cpp
)

# Streaming and roundtrip tests
add_executable(audio-io-streaming-test
    test_streaming.cpp
)

# Benchmark tool
add_executable(audio-io-benchmark
    benchmark_codec.cpp
)

# Integration test (comprehensive tests with real audio)
add_executable(audio-io-integration-test
    test_integration.cpp
)

# Manual test (simple real-world test with actual audio files)
add_executable(audio-io-manual-test
    manual_test.cpp
)

# Debug MP3 noise issue
add_executable(debug-mp3-noise
    debug_mp3_noise.cpp
)

# Inspect resampler output
add_executable(inspect-resampler
    inspect_resampler.cpp
)

# Test encode/decode to isolate bug
add_executable(test-encode-decode
    test_encode_decode.cpp
)

# Debug decoder in detail
add_executable(debug-decoder-detail
    debug_decoder_detail.cpp
)

# Test planar conversion
add_executable(test-planar-conversion
    test_planar_conversion.cpp
)

# Test existing MP3 decode
add_executable(test-existing-mp3
    test_existing_mp3.cpp
)

# Test decoder directly
add_executable(test-decoder-direct
    test_decoder_direct.cpp
)

# ISOLATED test - NO audio-io dependency, raw minimp3 only
add_executable(test-isolated-decoder
    ../test_isolated_decoder.cpp
)
# No target_link_libraries needed - standalone, header-only decoder

target_link_libraries(audio-io-test
    PRIVATE
        audio-io
)

target_link_libraries(audio-io-mp3-test
    PRIVATE
        audio-io
)

target_link_libraries(audio-io-streaming-test
    PRIVATE
        audio-io
)

target_link_libraries(audio-io-benchmark
    PRIVATE
        audio-io
)

target_link_libraries(audio-io-integration-test
    PRIVATE
        audio-io
)

target_link_libraries(audio-io-manual-test
    PRIVATE
        audio-io
)

target_link_libraries(debug-mp3-noise
    PRIVATE
        audio-io
)

target_link_libraries(inspect-resampler
    PRIVATE
        audio-io
)

target_link_libraries(test-encode-decode
    PRIVATE
        audio-io
)

target_link_libraries(debug-decoder-detail
    PRIVATE
        audio-io
)

target_link_libraries(test-existing-mp3
    PRIVATE
        audio-io
)

# Set correct path to find audio-io.lib
target_link_directories(audio-io-test
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(audio-io-mp3-test
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(audio-io-streaming-test
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(audio-io-benchmark
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(audio-io-integration-test
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(audio-io-manual-test
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(debug-mp3-noise
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(inspect-resampler
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(test-encode-decode
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(debug-decoder-detail
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

target_link_directories(test-existing-mp3
    PRIVATE
        ${CMAKE_BINARY_DIR}/Release
)

# Copy test files to build directory
file(GLOB TEST_AUDIO_FILES "${CMAKE_CURRENT_SOURCE_DIR}/test_files/*.wav")
file(COPY ${TEST_AUDIO_FILES} DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/test_files)

# Installation
install(TARGETS audio-io-test audio-io-mp3-test audio-io-streaming-test audio-io-integration-test audio-io-manual-test
    RUNTIME DESTINATION bin/tests
)
