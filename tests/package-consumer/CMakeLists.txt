cmake_minimum_required(VERSION 3.21)

project(audio_io_package_consumer LANGUAGES CXX)

find_package(audio-io CONFIG REQUIRED)

add_executable(audio-io-package-consumer main.cpp)
target_link_libraries(audio-io-package-consumer PRIVATE audio-io::audio-io)
