#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/mp3/decoder/mpeg_layer3_polyphase_synthesis_filter.h"

static int tests_failed = 0;

static void expect_close(const char *label, float got, float want, float tol) {
    float diff = fabsf(got - want);
    if (diff > tol) {
        printf("FAIL: %s got %.8f expected %.8f diff %.8f\n", label, got, want, diff);
        ++tests_failed;
    }
}

static void test_identity_basic(void) {
    float time_samples[32][18] = {{0}};
    for (int sb = 0; sb < 32; ++sb) {
        for (int i = 0; i < 18; ++i)
            time_samples[sb][i] = (float)((sb + 1) * 0.25 + (i + 1) * 0.125);
    }

    float synth_buf[1024] = {0};
    int synth_pos = 0;
    float pcm[576] = {0};
    mpeg_layer3_simd_table simd;
    mpeg_layer3_simd_table_init(&simd, MPEG_LAYER3_SIMD_SCALAR);

    mpeg_layer3_synthesis_filter_run(time_samples, synth_buf, &synth_pos, pcm, 1, &simd);

    /* The output should be finite and non-trivial, not a constant zero. */
    float energy = 0.0f;
    for (int i = 0; i < 576; ++i) energy += pcm[i] * pcm[i];
    if (!isfinite(energy) || energy < 1e-6f) {
        printf("FAIL: synthesis_filter_run produced degenerate output (energy=%f)\n", energy);
        ++tests_failed;
    }
}

int main(void) {
    printf("=== test_synthesis_filter ===\n");
    test_identity_basic();
    printf("%d/%d tests passed.\n", 1 - tests_failed, 1);
    return tests_failed ? 1 : 0;
}
