// vorbis_mdct_neon.cpp - Isolated ARM64 AdvSIMD+FMA (NEON) radix-2 FFT kernel for Vorbis MDCT/IMDCT
// Part of audio-io

#include "vorbis/vorbis_mdct_simd.h"

#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif

namespace audio_io::vorbis::detail::simd {

void fftRadix2Neon(
    float* re,
    float* im,
    size_t n4,
    const float* stageCos,
    const float* stageSin) noexcept
{
    if (n4 < 2) return;

    // Stage 1: half = 1 (twiddle = 1 + 0j, multiply-free)
    for (size_t base = 0; base < n4; base += 2) {
        const float ur = re[base];
        const float ui = im[base];
        const float vr = re[base + 1];
        const float vi = im[base + 1];
        re[base]     = ur + vr;
        im[base]     = ui + vi;
        re[base + 1] = ur - vr;
        im[base + 1] = ui - vi;
    }

    if (n4 < 4) return;

    // Stage 2: half = 2 (j=0: w=1, j=1: w=-j, multiply-free)
    for (size_t base = 0; base < n4; base += 4) {
        const float ur0 = re[base + 0];
        const float ui0 = im[base + 0];
        const float vr0 = re[base + 2];
        const float vi0 = im[base + 2];
        re[base + 0] = ur0 + vr0;
        im[base + 0] = ui0 + vi0;
        re[base + 2] = ur0 - vr0;
        im[base + 2] = ui0 - vi0;

        const float ur1 = re[base + 1];
        const float ui1 = im[base + 1];
        const float vr1 = re[base + 3];
        const float vi1 = im[base + 3];
        re[base + 1] = ur1 + vi1;
        im[base + 1] = ui1 - vr1;
        re[base + 3] = ur1 - vi1;
        im[base + 3] = ui1 + vr1;
    }

    if (n4 < 8) return;

    // Stage 3: half = 4 (4-wide NEON FMA, constant twiddle load outside loop)
    {
        const float32x4_t vc = vld1q_f32(stageCos + 3);
        const float32x4_t vs = vld1q_f32(stageSin + 3);
        for (size_t base = 0; base < n4; base += 8) {
            float* urPtr = re + base;
            float* uiPtr = im + base;
            float* vrPtr = urPtr + 4;
            float* viPtr = uiPtr + 4;

            const float32x4_t ur = vld1q_f32(urPtr);
            const float32x4_t ui = vld1q_f32(uiPtr);
            const float32x4_t vr = vld1q_f32(vrPtr);
            const float32x4_t vi = vld1q_f32(viPtr);

            const float32x4_t tr = vfmaq_f32(vmulq_f32(vr, vc), vi, vs);
            const float32x4_t ti = vfmsq_f32(vmulq_f32(vi, vc), vr, vs);

            vst1q_f32(urPtr, vaddq_f32(ur, tr));
            vst1q_f32(uiPtr, vaddq_f32(ui, ti));
            vst1q_f32(vrPtr, vsubq_f32(ur, tr));
            vst1q_f32(viPtr, vsubq_f32(ui, ti));
        }
    }

    // Stages 4+: half >= 8 (4-wide NEON FMA, exact power-of-two width with zero tail)
    for (size_t len = 16; len <= n4; len <<= 1) {
        const size_t half = len >> 1;
        const float* twCos = stageCos + (half - 1);
        const float* twSin = stageSin + (half - 1);

        for (size_t base = 0; base < n4; base += len) {
            float* urBase = re + base;
            float* uiBase = im + base;
            float* vrBase = urBase + half;
            float* viBase = uiBase + half;

            for (size_t j = 0; j < half; j += 4) {
                const float32x4_t vc = vld1q_f32(twCos + j);
                const float32x4_t vs = vld1q_f32(twSin + j);

                const float32x4_t ur = vld1q_f32(urBase + j);
                const float32x4_t ui = vld1q_f32(uiBase + j);
                const float32x4_t vr = vld1q_f32(vrBase + j);
                const float32x4_t vi = vld1q_f32(viBase + j);

                const float32x4_t tr = vfmaq_f32(vmulq_f32(vr, vc), vi, vs);
                const float32x4_t ti = vfmsq_f32(vmulq_f32(vi, vc), vr, vs);

                vst1q_f32(urBase + j, vaddq_f32(ur, tr));
                vst1q_f32(uiBase + j, vaddq_f32(ui, ti));
                vst1q_f32(vrBase + j, vsubq_f32(ur, tr));
                vst1q_f32(viBase + j, vsubq_f32(ui, ti));
            }
        }
    }
}

} // namespace audio_io::vorbis::detail::simd
