/*
 * fuzz_decoder.c
 * libFuzzer harness for the MPEG Layer III decoder.
 *
 * Feeds arbitrary/adversarial byte sequences into the decoder.
 * The decoder must NEVER crash, read out of bounds, or loop infinitely.
 *
 * Build (Clang only):
 *   clang -fsanitize=fuzzer,address -O1 fuzz_decoder.c -I../../include -I../../src -o fuzz_decoder
 *
 * Run:
 *   ./fuzz_decoder [corpus_dir] -max_len=4096 -timeout=5
 */

#include <stdint.h>
#include <stddef.h>
#include "../../include/mpeg_layer3.h"

/* libFuzzer entry point */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static mpeg_layer3_decoder *dec = NULL;

    /* Lazy-init decoder (reuse across invocations for speed) */
    if (!dec) {
        dec = mpeg_layer3_decoder_create();
        if (!dec) return 0;
    }

    /* Reset state to avoid contamination between inputs */
    mpeg_layer3_decoder_reset(dec);

    float  pcm[2304];
    size_t pos = 0;
    int    guard = 0;

    while (pos < size && guard < 1000) {
        size_t consumed = 0;
        int channels = 0, rate = 0;

        int n = mpeg_layer3_decoder_decode(
            dec, data + pos, size - pos,
            &consumed, pcm, &channels, &rate);

        (void)n;

        /* Always advance — never loop on zero-consumed */
        if (consumed == 0) { ++pos; } else { pos += consumed; }
        ++guard;
    }

    return 0;
}
