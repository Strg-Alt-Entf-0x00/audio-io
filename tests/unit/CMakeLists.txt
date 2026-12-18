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
add_executable(audio-io-ogg-test
    ogg/test_ogg_container.cpp
)
add_executable(audio-io-vorbis-test
    vorbis/test_vorbis_codec.cpp
)
add_executable(audio-io-containers-test
    containers/test_adts_mp4_backend.cpp
)
add_executable(audio-io-live-streaming-test
    streaming/test_live_streaming.cpp
)
add_executable(audio-io-transcoder-test
    integration/test_audio_transcoder.cpp
)
add_executable(audio-io-fuzz-test
    fuzz/test_fuzz_hardening.cpp
)
add_executable(audio-io-mp3-roundtrip-test
    mp3/test_encoder_roundtrip.cpp
)
add_executable(audio-io-mp3-planar-test
    mp3/test_planar_conversion.cpp
)
add_executable(audio-io-mp3-stereo-test
    mp3/test_stereo_reconstruction.c
)
add_executable(audio-io-mp3-mixed-test
    mp3/test_mixed_blocks.c
    ${PROJECT_SOURCE_DIR}/src/mp3/mpeg_layer3_unity.c
)
target_include_directories(audio-io-mp3-mixed-test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/mp3/include
)
add_executable(audio-io-mp3-simd-test
    mp3/test_simd_kernels.c
    ${PROJECT_SOURCE_DIR}/src/mp3/mpeg_layer3_unity.c
)
target_include_directories(audio-io-mp3-simd-test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/mp3/include
)
target_compile_definitions(audio-io-mp3-simd-test PRIVATE
    AUDIO_IO_ENABLE_INTERNAL_TEST_HOOKS=1
)
add_executable(audio-io-mp3-portable-dispatch-test
    mp3/test_portable_simd_dispatch.c
)
if(WIN32)
    # Avoid Windows UAC installer-detection heuristic triggered by "patch" in "dispatch".
    set_target_properties(audio-io-mp3-portable-dispatch-test PROPERTIES
        OUTPUT_NAME "audio-io-mp3-portable-simd-test"
    )
endif()
target_compile_definitions(audio-io-mp3-portable-dispatch-test PRIVATE
    MPEG_LAYER3_TEST_FORCE_PORTABLE_DISPATCH=1
)
if(AUDIO_IO_AVX2_FMA_OPTIONS)
    target_sources(audio-io-mp3-simd-test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/mp3/simd/mpeg_layer3_simd_avx2_fma.c
    )
    set_source_files_properties(
        ${PROJECT_SOURCE_DIR}/src/mp3/simd/mpeg_layer3_simd_avx2_fma.c
        PROPERTIES COMPILE_OPTIONS "${AUDIO_IO_AVX2_FMA_OPTIONS}"
    )
    target_compile_definitions(audio-io-mp3-simd-test PRIVATE
        AUDIO_IO_HAS_AVX2_FMA=1
    )
endif()
add_executable(audio-io-mp3-config-test
    mp3/test_encoder_config.c
    ${PROJECT_SOURCE_DIR}/src/mp3/mpeg_layer3_unity.c
)
target_include_directories(audio-io-mp3-config-test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/mp3/include
)
add_executable(audio-io-mp3-crc-test
    mp3/test_encoder_crc.c
    ${PROJECT_SOURCE_DIR}/src/mp3/mpeg_layer3_unity.c
)
target_include_directories(audio-io-mp3-crc-test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/mp3/include
)
if(AUDIO_IO_NEON_ENABLED)
    foreach(neon_mp3_test IN ITEMS
        audio-io-mp3-simd-test
        audio-io-mp3-mixed-test
        audio-io-mp3-config-test
        audio-io-mp3-crc-test
    )
        target_sources(${neon_mp3_test} PRIVATE
            ${PROJECT_SOURCE_DIR}/src/mp3/simd/mpeg_layer3_simd_neon.c
        )
        target_compile_definitions(${neon_mp3_test} PRIVATE
            AUDIO_IO_HAS_NEON=1
        )
    endforeach()
endif()
add_executable(audio-io-resampler-test
    resampler/test_sinc_resampler.cpp
    ${PROJECT_SOURCE_DIR}/src/resampler/sinc_resampler.cpp
)
if(AUDIO_IO_AVX2_OPTIONS)
    target_sources(audio-io-resampler-test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/resampler/sinc_resampler_avx2.cpp
    )
    set_source_files_properties(
        ${PROJECT_SOURCE_DIR}/src/resampler/sinc_resampler_avx2.cpp
        PROPERTIES COMPILE_OPTIONS "${AUDIO_IO_AVX2_OPTIONS}"
    )
    target_compile_definitions(audio-io-resampler-test PRIVATE
        AUDIO_IO_HAS_AVX2=1
    )
endif()
if(AUDIO_IO_NEON_ENABLED)
    target_sources(audio-io-resampler-test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/resampler/sinc_resampler_neon.cpp
    )
    target_compile_definitions(audio-io-resampler-test PRIVATE
        AUDIO_IO_HAS_NEON=1
    )
endif()

if(UNIX)
    foreach(test_target IN ITEMS
        audio-io-mp3-simd-test
        audio-io-mp3-config-test
        audio-io-mp3-crc-test
        audio-io-mp3-stereo-test
        audio-io-mp3-mixed-test
    )
        target_link_libraries(${test_target} PRIVATE m)
    endforeach()
endif()

foreach(test_target IN ITEMS
    audio-io-test
    audio-io-mp3-test
    audio-io-streaming-test
    audio-io-integration-test
    audio-io-flac-test
    audio-io-flac-integration-test
    audio-io-ogg-test
    audio-io-vorbis-test
    audio-io-containers-test
    audio-io-live-streaming-test
    audio-io-transcoder-test
    audio-io-fuzz-test
    audio-io-mp3-roundtrip-test
    audio-io-mp3-planar-test
    audio-io-mp3-stereo-test
    audio-io-mp3-simd-test
)
    target_link_libraries(${test_target} PRIVATE audio-io)
    audio_io_copy_runtime_dll(${test_target})
endforeach()

add_test(NAME wav-codec COMMAND audio-io-test)
add_test(NAME mp3-encoder COMMAND audio-io-mp3-test)
add_test(
    NAME mp3-roundtrip
    COMMAND audio-io-mp3-roundtrip-test
        "${CMAKE_CURRENT_BINARY_DIR}/mp3-roundtrip-output"
)
add_test(NAME mp3-planar-layout COMMAND audio-io-mp3-planar-test)
add_test(NAME mp3-stereo-reconstruction COMMAND audio-io-mp3-stereo-test)
add_test(NAME mp3-mixed-blocks COMMAND audio-io-mp3-mixed-test)
add_test(NAME mp3-simd-kernels COMMAND audio-io-mp3-simd-test)
add_test(NAME mp3-portable-simd-dispatch COMMAND audio-io-mp3-portable-dispatch-test)
add_test(NAME mp3-encoder-config COMMAND audio-io-mp3-config-test)
add_test(NAME mp3-frame-crc COMMAND audio-io-mp3-crc-test)
add_test(NAME resampler-kernels COMMAND audio-io-resampler-test)
add_test(NAME streaming COMMAND audio-io-streaming-test)
add_test(NAME public-api-integration COMMAND audio-io-integration-test)
set(AUDIO_IO_CORPUS_DIR "" CACHE PATH
    "Directory of audio files used by the public API integration test")
set(_audio_io_test_corpus_dir "${AUDIO_IO_CORPUS_DIR}")
if(NOT _audio_io_test_corpus_dir AND
   DEFINED ENV{AUDIO_IO_CORPUS_DIR} AND
   NOT "$ENV{AUDIO_IO_CORPUS_DIR}" STREQUAL "")
    set(_audio_io_test_corpus_dir "$ENV{AUDIO_IO_CORPUS_DIR}")
endif()
if(NOT _audio_io_test_corpus_dir)
    foreach(_candidate IN ITEMS
        "${PROJECT_SOURCE_DIR}/.data/outputs"
        "${PROJECT_SOURCE_DIR}/.data/input_pcm")
        if(IS_DIRECTORY "${_candidate}")
            set(_audio_io_test_corpus_dir "${_candidate}")
            break()
        endif()
    endforeach()
endif()
if(_audio_io_test_corpus_dir)
    set_tests_properties(public-api-integration PROPERTIES
        ENVIRONMENT "AUDIO_IO_CORPUS_DIR=${_audio_io_test_corpus_dir}"
    )
endif()
set_tests_properties(public-api-integration PROPERTIES
    SKIP_RETURN_CODE 77
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
)
add_test(NAME flac-codec COMMAND audio-io-flac-test)
add_test(NAME flac-public-api COMMAND audio-io-flac-integration-test)
add_test(NAME ogg-container COMMAND audio-io-ogg-test)
add_test(NAME vorbis-codec COMMAND audio-io-vorbis-test)
add_test(NAME containers-and-backend COMMAND audio-io-containers-test)
add_test(NAME live-streaming COMMAND audio-io-live-streaming-test)
add_test(NAME audio-transcoder COMMAND audio-io-transcoder-test)
add_test(NAME fuzz-and-seek-hardening COMMAND audio-io-fuzz-test)
