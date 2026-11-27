/*
 * test_windows.c
 * Unit tests for MDCT window functions and antialias coefficients.
 * Verifies correctness of formula-derived windows (not table lookups).
 */

#include <stdio.h>
#include <math.h>
#include "../../src/mp3/common/mpeg_layer3_window_functions.h"
#include "../../src/mp3/encoder/mpeg_layer3_mdct_forward.h"

static int tests_run = 0, tests_failed = 0;

#define ASSERT_NEAR(a, b, tol, msg) do { \
    ++tests_run; \
    float diff = (float)fabs((a) - (b)); \
    if (diff > (tol)) { \
        printf("FAIL: %s — got %.6f, expected %.6f (diff %.2e)\n", msg, (float)(a), (float)(b), (double)diff); \
        ++tests_failed; \
    } else { \
        printf("ok:   %s\n", msg); \
    } \
} while(0)

static void test_long_window_endpoints(void) {
    float w[36];
    mpeg_layer3_window_long(w);
    /* w[0] = sin(π/36 * 0.5) */
    float expected_0  = (float)sin(M_PI / 36.0 * 0.5);
    /* w[35] = sin(π/36 * 35.5) */
    float expected_35 = (float)sin(M_PI / 36.0 * 35.5);
    ASSERT_NEAR(w[0],  expected_0,  1e-6f, "long window: w[0]");
    ASSERT_NEAR(w[35], expected_35, 1e-6f, "long window: w[35]");
}

static void test_long_window_symmetry(void) {
    float w[36];
    mpeg_layer3_window_long(w);
    /* Long window is symmetric: w[i] == w[35-i] */
    for (int i = 0; i < 18; ++i) {
        float diff = (float)fabs(w[i] - w[35 - i]);
        if (diff > 1e-6f) {
            printf("FAIL: long window symmetry at i=%d (diff %.2e)\n", i, (double)diff);
            ++tests_failed;
        }
    }
    ++tests_run;
    printf("ok:   long window: symmetric\n");
}

static void test_short_window(void) {
    float w[12];
    mpeg_layer3_window_short(w);
    float expected_0 = (float)sin(M_PI / 12.0 * 0.5);
    ASSERT_NEAR(w[0], expected_0, 1e-6f, "short window: w[0]");
    /* Also symmetric */
    for (int i = 0; i < 6; ++i) {
        float diff = (float)fabs(w[i] - w[11 - i]);
        if (diff > 1e-6f) {
            printf("FAIL: short window symmetry at i=%d\n", i);
            ++tests_failed;
        }
    }
    ++tests_run;
    printf("ok:   short window: symmetric\n");
}

static void test_start_window_flat_and_zero(void) {
    float w[36];
    mpeg_layer3_window_start(w);
    /* Samples 18-23 must be 1.0 */
    for (int i = 18; i < 24; ++i)
        ASSERT_NEAR(w[i], 1.0f, 1e-6f, "start window: flat region = 1.0");
    /* Samples 30-35 must be 0.0 */
    for (int i = 30; i < 36; ++i)
        ASSERT_NEAR(w[i], 0.0f, 1e-6f, "start window: tail region = 0.0");
}

static void test_stop_window_zero_and_flat(void) {
    float w[36];
    mpeg_layer3_window_stop(w);
    /* Samples 0-5 must be 0.0 */
    for (int i = 0; i < 6; ++i)
        ASSERT_NEAR(w[i], 0.0f, 1e-6f, "stop window: leading region = 0.0");
    /* Samples 12-17 must be 1.0 */
    for (int i = 12; i < 18; ++i)
        ASSERT_NEAR(w[i], 1.0f, 1e-6f, "stop window: flat region = 1.0");
}

static void test_antialias_coeffs(void) {
    float cs[8], ca[8];
    mpeg_layer3_antialias_coeffs(cs, ca);
    /* cs[i]^2 + ca[i]^2 must equal 1 (orthonormality) */
    for (int i = 0; i < 8; ++i) {
        float norm = cs[i]*cs[i] + ca[i]*ca[i];
        ASSERT_NEAR(norm, 1.0f, 1e-5f, "antialias: cs[i]^2 + ca[i]^2 = 1");
    }
}

static void test_mdct36_matches_reference_formula(void) {
    float in[36];
    float out[18];
    float ref[18];
    float w[36];
    mpeg_layer3_window_long(w);

    for (int n = 0; n < 36; ++n)
        in[n] = (float)(0.25 * sin((double)(n + 1) * 0.73) + 0.5 * cos((double)(n + 3) * 0.31));

    mpeg_layer3_mdct36_forward_scalar(in, w, out);
    for (int k = 0; k < 18; ++k) {
        double s = 0.0;
        for (int n = 0; n < 36; ++n) {
            double win = sin(M_PI / 36.0 * (n + 0.5));
            double c = cos(M_PI / 72.0 * (2.0 * n + 19.0) * (2.0 * k + 1.0));
            s += (double)in[n] * win * c;
        }
        ref[k] = (float)(s / 9.0);
    }

    for (int k = 0; k < 18; ++k) {
        float diff = fabsf(out[k] - ref[k]);
        if (diff > 1e-5f) {
            printf("FAIL: MDCT36 mismatch at k=%d (got %.8f expected %.8f diff %.2e)\n",
                   k, out[k], ref[k], (double)diff);
            ++tests_failed;
        }
    }
    ++tests_run;
    printf("ok:   MDCT36 matches ISO formula\n");
}

static void test_mdct12_matches_reference_formula(void) {
    float in[12];
    float out[6];
    float ref[6];

    for (int n = 0; n < 12; ++n)
        in[n] = (float)(0.25 * sin((double)(n + 1) * 0.61) +
                       0.5 * cos((double)(n + 2) * 0.37));

    mpeg_layer3_mdct12_forward_scalar(in, out);
    for (int k = 0; k < 6; ++k) {
        double s = 0.0;
        for (int n = 0; n < 12; ++n)
            s += (double)in[n] * sin(M_PI / 12.0 * (n + 0.5)) *
                cos(M_PI / 24.0 * (2.0 * n + 7.0) * (2.0 * k + 1.0));
        ref[k] = (float)s;
    }

    for (int k = 0; k < 6; ++k) {
        float diff = fabsf(out[k] - ref[k]);
        if (diff > 1e-5f) {
            printf("FAIL: MDCT12 mismatch at k=%d (got %.8f expected %.8f diff %.2e)\n",
                   k, out[k], ref[k], (double)diff);
            ++tests_failed;
        }
    }
    ++tests_run;
    printf("ok:   MDCT12 matches ISO formula\n");
}

int main(void) {
    printf("=== test_windows ===\n");
    test_long_window_endpoints();
    test_long_window_symmetry();
    test_short_window();
    test_start_window_flat_and_zero();
    test_stop_window_zero_and_flat();
    test_antialias_coeffs();
    test_mdct36_matches_reference_formula();
    test_mdct12_matches_reference_formula();

    printf("\n%d/%d tests passed.\n", tests_run - tests_failed, tests_run);
    return tests_failed > 0 ? 1 : 0;
}
