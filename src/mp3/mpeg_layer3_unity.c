/*
 * mpeg_layer3_unity.c
 *
 * Library translation unit.  The algorithm stages remain header-local, while
 * this file provides the exported public ABI entry points.
 *
 * With LTO/IPO enabled (see CMakeLists.txt) the compiler sees across all
 * translation units anyway, so this file has zero impact on the generated code.
 */

#include "mpeg_layer3.h"
#include "mp3/encoder/mpeg_layer3_encoder.h"
#include "mp3/decoder/mpeg_layer3_decoder.h"
