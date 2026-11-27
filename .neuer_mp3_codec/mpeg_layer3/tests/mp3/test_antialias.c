/*
 * test_antialias.c
 * Unit tests for the antialias reduction butterfly.
 * Verifies that the butterfly preserves energy (orthogonal).
 */

#include <stdio.h>
#include <math.h>
#include <string.h>
#include "../../src/mp3/decoder/mpeg_layer3_antialias_reduction.h"

static int tests_run = 0, tests_failed = 0;

#define ASSERT_NEAR(a, b, tol, msg) do { \
    ++tests_run; \
    float _d = (float)fabs((double)(a) - (double)(b)); \
    if (_d > (tol)) { \
        printf("FAIL: %s (got %.6f, exp %.6f)\n", msg, (float)(a), (float)(b)); \
        ++tests_failed; \
    } else printf("ok:   %s\n", msg); \
} while(0)

static void test_butterfly_orthogonality(void) {
    /* cs[i]^2 + ca[i]^2 == 1 guarantees energy preservation. */
    float cs[8], ca[8];
    mpeg_layer3_antialias_coeffs(cs, ca);

    float xr[576];
    for (int i = 0; i < 576; ++i)
        xr[i] = (float)(i % 13) - 6.0f;  /* arbitrary test values */

    float original[576];
    memcpy(original, xr, sizeof(xr));

    /* Build a minimal side_info with long block type */
    mpeg_layer3_parsed_side_info si;
    memset(&si, 0, sizeof(si));
    si.n_granules = 2;
    si.n_channels = 1;
    si.gr[0][0].window_switching = 0;  /* long block */

    float original_energy = 0.0f;
    for (int i = 0; i < 576; ++i)
        original_energy += original[i] * original[i];

    mpeg_layer3_antialias_apply(&si, 0, 0, xr);

    float transformed_energy = 0.0f;
    for (int i = 0; i < 576; ++i) {
        transformed_energy += xr[i] * xr[i];
    }
    ASSERT_NEAR(transformed_energy, original_energy, 1e-3f,
        "antialias: butterfly preserves energy");
}

static void test_short_block_skipped(void) {
    float xr[576];
    for (int i = 0; i < 576; ++i) xr[i] = (float)i;

    mpeg_layer3_parsed_side_info si;
    memset(&si, 0, sizeof(si));
    si.n_granules = 1;
    si.n_channels = 1;
    si.gr[0][0].window_switching = 1;
    si.gr[0][0].block_type       = 2;   /* short block */
    si.gr[0][0].mixed_block      = 0;

    float before[576];
    memcpy(before, xr, sizeof(xr));

    mpeg_layer3_antialias_apply(&si, 0, 0, xr);

    /* Pure short block: xr must be unchanged */
    int unchanged = 1;
    for (int i = 0; i < 576; ++i)
        if (xr[i] != before[i]) { unchanged = 0; break; }

    ++tests_run;
    if (unchanged) printf("ok:   antialias: pure short block skipped\n");
    else { printf("FAIL: antialias: pure short block was modified\n"); ++tests_failed; }
}

static void test_coefficients_match_iso_sign(void) {
    float cs[8], ca[8];
    mpeg_layer3_antialias_coeffs(cs, ca);
    ASSERT_NEAR(cs[0], 0.85749293f, 1e-6f,
        "antialias: cs[0] matches ISO Table B.9");
    ASSERT_NEAR(ca[0], 0.51449576f, 1e-6f,
        "antialias: ca[0] has ISO-positive sign");
}

int main(void) {
    printf("=== test_antialias ===\n");
    test_butterfly_orthogonality();
    test_short_block_skipped();
    test_coefficients_match_iso_sign();

    printf("\n%d/%d tests passed.\n", tests_run - tests_failed, tests_run);
    return tests_failed > 0 ? 1 : 0;
}
