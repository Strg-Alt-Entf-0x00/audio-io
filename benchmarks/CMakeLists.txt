cmake_minimum_required(VERSION 3.20)

add_executable(audio-io-benchmark benchmark_audio_io_codec.cpp)
target_link_libraries(audio-io-benchmark PRIVATE audio-io)
audio_io_copy_runtime_dll(audio-io-benchmark)
