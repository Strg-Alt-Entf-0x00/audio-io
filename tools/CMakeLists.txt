cmake_minimum_required(VERSION 3.20)

add_executable(audio-io-cli audio_converter.cpp)
target_link_libraries(audio-io-cli PRIVATE audio-io)
audio_io_copy_runtime_dll(audio-io-cli)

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
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/mp3/include
)

add_executable(audio-io-mp3-decoder-wav-probe
    mp3_decoder_probe_wav.cpp
    ../src/mp3/mpeg_layer3_unity.c
)
target_include_directories(audio-io-mp3-decoder-wav-probe PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/mp3/include
)

install(TARGETS audio-io-cli
    RUNTIME DESTINATION bin COMPONENT Tools
)
