cmake_minimum_required(VERSION 3.20)

# ---------------------------------------------------------------
# Test targets for mpeg_layer3
# ---------------------------------------------------------------

# ---------------------------------------------------------------
# Bit reader/writer unit tests
# ---------------------------------------------------------------
add_executable(test_bit_io
    mp3/test_bit_io.c
)
target_include_directories(test_bit_io PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME bit_io COMMAND test_bit_io)

# Huffman pair decoder vectors
add_executable(test_huffman
    mp3/test_huffman.c
)
target_include_directories(test_huffman PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME huffman COMMAND test_huffman)

add_executable(test_side_info
    mp3/test_side_info.c
)
target_include_directories(test_side_info PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME side_info COMMAND test_side_info)

# ---------------------------------------------------------------
# Frame header parser unit tests
# ---------------------------------------------------------------
add_executable(test_frame_header
    mp3/test_frame_header.c
)
target_include_directories(test_frame_header PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME frame_header COMMAND test_frame_header)

# ---------------------------------------------------------------
# Window functions unit tests
# ---------------------------------------------------------------
add_executable(test_windows
    mp3/test_windows.c
)
target_include_directories(test_windows PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME windows COMMAND test_windows)

# ---------------------------------------------------------------
# Antialias reduction unit tests
# ---------------------------------------------------------------
add_executable(test_antialias
    mp3/test_antialias.c
)
target_include_directories(test_antialias PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME antialias COMMAND test_antialias)

# ---------------------------------------------------------------
# Full encode-decode round-trip golden test
# ---------------------------------------------------------------
add_executable(test_roundtrip
    mp3/test_roundtrip.c
)
target_include_directories(test_roundtrip PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(test_roundtrip PRIVATE mpeg_layer3)
add_test(NAME roundtrip COMMAND test_roundtrip)
add_test(NAME roundtrip_48k COMMAND test_roundtrip 48000)
add_test(NAME roundtrip_22k COMMAND test_roundtrip 22050)
add_test(NAME roundtrip_16k COMMAND test_roundtrip 16000)
add_test(NAME roundtrip_8k COMMAND test_roundtrip 8000)
add_test(NAME roundtrip_44k_32k COMMAND test_roundtrip 44100 32)
add_test(NAME roundtrip_44k_192k COMMAND test_roundtrip 44100 192)
add_test(NAME roundtrip_16k_64k COMMAND test_roundtrip 16000 64)
add_test(NAME roundtrip_16k_80k COMMAND test_roundtrip 16000 80)
add_test(NAME roundtrip_16k_128k COMMAND test_roundtrip 16000 128)

add_executable(test_wav_corpus
    mp3/test_wav_corpus.c
)
target_include_directories(test_wav_corpus PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(test_wav_corpus PRIVATE mpeg_layer3)

add_executable(test_encoder_signal
    mp3/test_encoder_signal.c
)
target_include_directories(test_encoder_signal PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME encoder_signal COMMAND test_encoder_signal)

add_executable(test_synthesis_filter
    mp3/test_synthesis_filter.c
)
target_include_directories(test_synthesis_filter PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME synthesis_filter COMMAND test_synthesis_filter)

add_executable(test_quantizer
    mp3/test_quantizer.c
)
target_include_directories(test_quantizer PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME quantizer COMMAND test_quantizer)

add_executable(test_mp3_corpus
    mp3/test_mp3_corpus.c
)
target_include_directories(test_mp3_corpus PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(test_mp3_corpus PRIVATE mpeg_layer3)
if(MPEG_LAYER3_ENABLE_ASAN AND MSVC)
    target_compile_options(test_mp3_corpus PRIVATE /fsanitize=address /Zi)
    target_link_options(test_mp3_corpus PRIVATE /fsanitize=address)
endif()

# ---------------------------------------------------------------
# Decoder fuzz harness (builds but is run via libfuzzer externally)
# ---------------------------------------------------------------
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    add_executable(fuzz_decoder
        fuzz/fuzz_decoder.c
    )
    target_include_directories(fuzz_decoder PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_compile_options(fuzz_decoder PRIVATE -fsanitize=fuzzer,address)
    target_link_options(fuzz_decoder PRIVATE -fsanitize=fuzzer,address)
endif()
