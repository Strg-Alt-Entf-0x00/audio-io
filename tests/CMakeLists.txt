cmake_minimum_required(VERSION 3.20)

add_executable(audio-io-test
    wave/test_wav_codec.cpp
)
add_executable(audio-io-mp3-test
    mp3/test_encoder.cpp
)
add_executable(audio-io-streaming-test
    integration/test_streaming.cpp
)
add_executable(audio-io-integration-test
    integration/test_public_api.cpp
)
add_executable(audio-io-flac-test
    flac/test_flac_codec.cpp
)
add_executable(audio-io-flac-integration-test
    flac/test_flac_integration.cpp
)
add_executable(audio-io-mp3-roundtrip-test
    mp3/test_encoder_roundtrip.cpp
)
add_executable(audio-io-mp3-planar-test
    mp3/test_planar_conversion.cpp
)

foreach(test_target IN ITEMS
    audio-io-test
    audio-io-mp3-test
    audio-io-streaming-test
    audio-io-integration-test
    audio-io-flac-test
    audio-io-flac-integration-test
    audio-io-mp3-roundtrip-test
    audio-io-mp3-planar-test
)
    target_link_libraries(${test_target} PRIVATE audio-io)
    audio_io_copy_runtime_dll(${test_target})
endforeach()

add_test(NAME wav-codec COMMAND audio-io-test)
add_test(NAME mp3-encoder COMMAND audio-io-mp3-test)
add_test(NAME mp3-roundtrip COMMAND audio-io-mp3-roundtrip-test)
add_test(NAME mp3-planar-layout COMMAND audio-io-mp3-planar-test)
add_test(NAME streaming COMMAND audio-io-streaming-test)
add_test(NAME public-api-integration COMMAND audio-io-integration-test)
set_tests_properties(public-api-integration PROPERTIES
    SKIP_RETURN_CODE 77
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
)
add_test(NAME flac-codec COMMAND audio-io-flac-test)
add_test(NAME flac-public-api COMMAND audio-io-flac-integration-test)
