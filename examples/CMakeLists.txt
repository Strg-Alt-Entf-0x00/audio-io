cmake_minimum_required(VERSION 3.20)

add_executable(audio-io-example-read read_audio_file.cpp)
target_link_libraries(audio-io-example-read PRIVATE audio-io)
if(MINGW)
    target_link_options(audio-io-example-read PRIVATE -municode)
endif()
audio_io_copy_runtime_dll(audio-io-example-read)

add_executable(audio-io-example-stream-resample stream_and_resample.cpp)
target_link_libraries(audio-io-example-stream-resample PRIVATE audio-io)
audio_io_copy_runtime_dll(audio-io-example-stream-resample)
