/*
 * mpeg_layer3_unity.c
 *
 * Library translation unit. The algorithm stages remain header-local, while
 * this file provides the internal C ABI entry points used by the C++ wrapper.
 *
 * With LTO/IPO enabled (see CMakeLists.txt) the compiler sees across all
 * translation units anyway, so this file has zero impact on the generated code.
 */

#include "mpeg_layer3.h"
#include "mp3/encoder/mpeg_layer3_encoder.h"
#include "mp3/decoder/mpeg_layer3_decoder.h"

#ifdef AUDIO_IO_ENABLE_INTERNAL_TEST_HOOKS
void mpeg_layer3_decoder_set_simd_level_for_test(
    mpeg_layer3_decoder *decoder,
    int simd_level)
{
    if (decoder)
        mpeg_layer3_simd_table_init(&decoder->simd, simd_level);
}
#endif
